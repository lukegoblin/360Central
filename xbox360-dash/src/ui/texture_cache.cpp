#include "texture_cache.h"
#include "parsers/stfs_parser.h"

#include <cstring>
#include <fstream>
#include <vector>

#ifdef __XSDK__
#include <deque>
#include <pthread.h>
#include <set>
#include "xsdk/gpu.h"
#include "xsdk/thread.h"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "stb_image.h"
#endif

namespace c360 {

static bool ReadWholeFileCapped(const std::string& path, size_t max_bytes, std::vector<u8>& out);

#ifdef __XSDK__
struct TextureCache::AsyncDecoder {
    struct Job {
        std::string item_id;
        std::string cover_path;
        std::string launch_path;
        bool has_embedded_icon;
        bool is_xbox_cover;
    };
    struct Decoded {
        std::string item_id;
        std::string loaded_path;
        std::vector<u32> argb;
        int width;
        int height;
        bool failed;
        Decoded() : width(0), height(0), failed(false) {}
    };

    pthread_mutex_t lock;
    pthread_t thread_handle;
    bool has_thread;
    volatile bool stop_requested;
    std::deque<Job> pending;
    std::set<std::string> queued_ids;
    std::deque<Decoded> ready;

    AsyncDecoder() : has_thread(false), stop_requested(false) {
        pthread_mutex_init(&lock, NULL);
    }

    ~AsyncDecoder() {
        Stop();
        pthread_mutex_destroy(&lock);
    }

    void Start() {
        if (has_thread) return;
        stop_requested = false;
        if (pthread_create(&thread_handle, NULL, ThreadProc, this) == 0) {
            has_thread = true;
            HANDLE th = xsdk_pthread_handle(thread_handle);
            if (th) {
                // Pin image decoder to hardware thread 3 (separate core from main UI thread 0)
                xsdk_thread_place(th, 3);
                xsdk_thread_set_priority(th, -2, NULL);
            }
        }
    }

    void Stop() {
        stop_requested = true;
        if (has_thread) {
            pthread_join(thread_handle, NULL);
            has_thread = false;
        }
        pthread_mutex_lock(&lock);
        pending.clear();
        queued_ids.clear();
        ready.clear();
        pthread_mutex_unlock(&lock);
    }

    static void* ThreadProc(void* param) {
        AsyncDecoder* self = reinterpret_cast<AsyncDecoder*>(param);
        while (!self->stop_requested) {
            Job job;
            bool got_job = false;
            pthread_mutex_lock(&self->lock);
            if (!self->pending.empty()) {
                job = self->pending.front();
                self->pending.pop_front();
                got_job = true;
            }
            pthread_mutex_unlock(&self->lock);

            if (!got_job) {
                xsdk_thread_sleep(16);
                continue;
            }

            Decoded out;
            out.item_id = job.item_id;
            out.loaded_path = job.cover_path;
            std::vector<u8> img_bytes;
            bool loaded_bytes = false;
            if (!job.cover_path.empty() && FileExists(job.cover_path)) {
                loaded_bytes = ReadWholeFileCapped(job.cover_path, 4 * 1024 * 1024, img_bytes);
            }
            if (!loaded_bytes && job.has_embedded_icon && !job.launch_path.empty()) {
                loaded_bytes = ExtractStfsThumbnailPng(job.launch_path, img_bytes);
            }

            if (loaded_bytes && !img_bytes.empty()) {
                int src_w = 0, src_h = 0, comp = 0;
                unsigned char* rgba = stbi_load_from_memory(
                    &img_bytes[0],
                    static_cast<int>(img_bytes.size()),
                    &src_w, &src_h, &comp, 4
                );
                if (rgba && src_w > 0 && src_h > 0) {
                    // XboxUnity full-wrap DVD sleeves are 900x600 / 180x120 (aspect ~1.50 = [back|spine|front]).
                    // Automatically crop the right 47.4% (front box art) so 3D disc cases look crisp and authentic!
                    int crop_x0 = 0;
                    int crop_w = src_w;
                    float src_aspect = static_cast<float>(src_w) / static_cast<float>(src_h);
                    if (job.is_xbox_cover && src_w >= 160 && src_h >= 100 &&
                        src_aspect >= 1.40f && src_aspect <= 1.65f) {
                        crop_x0 = (src_w * 526) / 1000;
                        crop_w = src_w - crop_x0;
                        if (crop_w < 32) {
                            crop_x0 = 0;
                            crop_w = src_w;
                        }
                    }

                    int dst_w = crop_w;
                    int dst_h = src_h;
                    const int kMaxDim = 320;
                    if (dst_w > kMaxDim || dst_h > kMaxDim) {
                        if (dst_w >= dst_h) {
                            dst_h = (dst_h * kMaxDim) / dst_w;
                            dst_w = kMaxDim;
                        } else {
                            dst_w = (dst_w * kMaxDim) / dst_h;
                            dst_h = kMaxDim;
                        }
                        if (dst_w < 1) dst_w = 1;
                        if (dst_h < 1) dst_h = 1;
                    }
                    out.width = dst_w;
                    out.height = dst_h;
                    out.argb.resize(static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h));
                    for (int y = 0; y < dst_h; ++y) {
                        int sy = (y * src_h) / dst_h;
                        const unsigned char* src_row = rgba + static_cast<size_t>(sy) * static_cast<size_t>(src_w) * 4;
                        u32* dst_row = &out.argb[static_cast<size_t>(y) * static_cast<size_t>(dst_w)];
                        for (int x = 0; x < dst_w; ++x) {
                            int sx = crop_x0 + (x * crop_w) / dst_w;
                            const unsigned char* p = src_row + static_cast<size_t>(sx) * 4;
                            dst_row[x] = (static_cast<u32>(p[3]) << 24) |
                                         (static_cast<u32>(p[0]) << 16) |
                                         (static_cast<u32>(p[1]) << 8)  |
                                         static_cast<u32>(p[2]);
                        }
                    }
                    stbi_image_free(rgba);
                } else {
                    if (rgba) stbi_image_free(rgba);
                    out.failed = true;
                }
            } else {
                out.failed = true;
            }

            pthread_mutex_lock(&self->lock);
            self->ready.push_back(out);
            pthread_mutex_unlock(&self->lock);
        }
        return NULL;
    }
};
#endif

TextureCache::TextureCache()
#ifdef _XBOX
    : device_(NULL),
#elif defined(__XSDK__)
    : decoder_(NULL),
#else
    :
#endif
      max_budget_bytes_(32 * 1024 * 1024),
      current_bytes_(0),
      frame_counter_(0),
      loads_this_frame_(0),
      max_loads_per_frame_(2),
      evictions_(0) {}

TextureCache::~TextureCache() {
    Clear();
#ifdef __XSDK__
    StopAsyncDecoder();
#endif
}

#ifdef _XBOX
void TextureCache::Init(IDirect3DDevice9* device, size_t max_budget_bytes) {
    Clear();
    device_ = device;
    max_budget_bytes_ = max_budget_bytes;
}
#elif defined(__XSDK__)
void TextureCache::StartAsyncDecoder() {
    if (!decoder_) decoder_ = new AsyncDecoder();
    decoder_->Start();
}

void TextureCache::StopAsyncDecoder() {
    if (decoder_) {
        decoder_->Stop();
        delete decoder_;
        decoder_ = NULL;
    }
}

void TextureCache::DrainDeferredFrees(bool force_all) {
    if (deferred_free_.empty()) return;
    if (force_all) {
        xsdk_gpu_wait(xsdk_gpu_fence(), 500);
        for (size_t i = 0; i < deferred_free_.size(); ++i) {
            if (deferred_free_[i].tex) {
                xsdk_texture_free(deferred_free_[i].tex);
                delete deferred_free_[i].tex;
            }
        }
        deferred_free_.clear();
        return;
    }
    size_t write_idx = 0;
    for (size_t i = 0; i < deferred_free_.size(); ++i) {
        if (frame_counter_ >= deferred_free_[i].free_after_frame) {
            if (deferred_free_[i].tex) {
                xsdk_texture_free(deferred_free_[i].tex);
                delete deferred_free_[i].tex;
            }
        } else {
            deferred_free_[write_idx++] = deferred_free_[i];
        }
    }
    deferred_free_.resize(write_idx);
}

void TextureCache::DrainReadyUploads() {
    if (!decoder_) return;
    // Upload at most 1 pre-decoded cover texture per frame (~0.25ms pure memcpy -> locked 60fps!)
    // Use trylock so the main 60fps UI thread never waits on background stbi decoding.
    AsyncDecoder::Decoded dec;
    bool has_one = false;
    if (pthread_mutex_trylock(&decoder_->lock) != 0) return;
    if (!decoder_->ready.empty()) {
        dec = decoder_->ready.front();
        decoder_->ready.pop_front();
        decoder_->queued_ids.erase(dec.item_id);
        has_one = true;
    }
    pthread_mutex_unlock(&decoder_->lock);
    if (!has_one) return;

    Entry e;
    e.last_used_frame = frame_counter_;
    e.loaded_path = dec.loaded_path;
    if (!dec.failed && dec.width > 0 && dec.height > 0 && !dec.argb.empty()) {
        XsdkTexture* tex = new XsdkTexture();
        std::memset(tex, 0, sizeof(*tex));
        if (NT_SUCCESS(xsdk_texture_create(tex, XSDK_FORMAT_A8R8G8B8,
                                           static_cast<uint32_t>(dec.width),
                                           static_cast<uint32_t>(dec.height), 1, false))) {
            xsdk_texture_upload(tex, 0, &dec.argb[0], static_cast<uint32_t>(dec.width) * 4u);
            xsdk_gpu_invalidate(tex->address, tex->size_bytes);
            e.texture = tex;
            e.bytes = tex->size_bytes;
            e.width = dec.width;
            e.height = dec.height;
            current_bytes_ += e.bytes;
        } else {
            delete tex;
            e.load_failed = true;
        }
    } else {
        e.load_failed = true;
    }

    // Replace any stale entry safely via deferred free
    std::map<std::string, Entry>::iterator old_it = entries_.find(dec.item_id);
    if (old_it != entries_.end()) {
        current_bytes_ -= old_it->second.bytes;
        if (old_it->second.texture) {
            DeferredFree df;
            df.tex = old_it->second.texture;
            df.free_after_frame = frame_counter_ + 4;
            deferred_free_.push_back(df);
        }
    }
    entries_[dec.item_id] = e;
    EvictUntilWithinBudget();
}

void TextureCache::Init(size_t max_budget_bytes) {
    Clear();
    max_budget_bytes_ = max_budget_bytes;
    StartAsyncDecoder();
}
#else
void TextureCache::Init(size_t max_budget_bytes) {
    Clear();
    max_budget_bytes_ = max_budget_bytes;
}
#endif

void TextureCache::BeginFrame() {
    ++frame_counter_;
    loads_this_frame_ = 0;
#ifdef __XSDK__
    DrainDeferredFrees(false);
    DrainReadyUploads();
#endif
}

float TextureCache::GetCoverAspect(const std::string& item_id) const {
    std::map<std::string, Entry>::const_iterator it = entries_.find(item_id);
    if (it == entries_.end() || it->second.width <= 0 || it->second.height <= 0) {
        return 0.0f;
    }
    return static_cast<float>(it->second.width) / static_cast<float>(it->second.height);
}

void TextureCache::Invalidate(const std::string& item_id) {
    std::map<std::string, Entry>::iterator it = entries_.find(item_id);
    if (it == entries_.end()) return;
    current_bytes_ -= it->second.bytes;
#ifdef _XBOX
    if (it->second.texture) {
        it->second.texture->Release();
        it->second.texture = NULL;
    }
#elif defined(__XSDK__)
    if (it->second.texture) {
        DeferredFree df;
        df.tex = it->second.texture;
        df.free_after_frame = frame_counter_ + 4;
        deferred_free_.push_back(df);
        it->second.texture = NULL;
    }
    if (decoder_) {
        pthread_mutex_lock(&decoder_->lock);
        decoder_->queued_ids.erase(item_id);
        pthread_mutex_unlock(&decoder_->lock);
    }
#endif
    entries_.erase(it);
}

void TextureCache::Clear() {
#ifdef _XBOX
    for (std::map<std::string, Entry>::iterator it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->second.texture) {
            it->second.texture->Release();
            it->second.texture = NULL;
        }
    }
#elif defined(__XSDK__)
    if (decoder_) {
        pthread_mutex_lock(&decoder_->lock);
        decoder_->pending.clear();
        decoder_->queued_ids.clear();
        decoder_->ready.clear();
        pthread_mutex_unlock(&decoder_->lock);
    }
    for (std::map<std::string, Entry>::iterator it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->second.texture) {
            DeferredFree df;
            df.tex = it->second.texture;
            df.free_after_frame = 0;
            deferred_free_.push_back(df);
            it->second.texture = NULL;
        }
    }
    DrainDeferredFrees(true);
#endif
    entries_.clear();
    current_bytes_ = 0;
}

void TextureCache::EvictUntilWithinBudget() {
    while (current_bytes_ > max_budget_bytes_ && !entries_.empty()) {
        std::map<std::string, Entry>::iterator oldest = entries_.end();
        for (std::map<std::string, Entry>::iterator it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->second.bytes == 0) continue;
            if (oldest == entries_.end() || it->second.last_used_frame < oldest->second.last_used_frame) {
                oldest = it;
            }
        }
        if (oldest == entries_.end()) break;

        current_bytes_ -= oldest->second.bytes;
#ifdef _XBOX
        if (oldest->second.texture) {
            oldest->second.texture->Release();
            oldest->second.texture = NULL;
        }
#elif defined(__XSDK__)
        if (oldest->second.texture) {
            DeferredFree df;
            df.tex = oldest->second.texture;
            df.free_after_frame = frame_counter_ + 4;
            deferred_free_.push_back(df);
            oldest->second.texture = NULL;
        }
#endif
        entries_.erase(oldest);
        ++evictions_;
    }
}

static bool ReadWholeFileCapped(const std::string& path, size_t max_bytes, std::vector<u8>& out) {
    out.clear();
    std::ifstream ifs(path.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;
    ifs.seekg(0, std::ios::end);
    std::streamoff sz = ifs.tellg();
    if (sz <= 0 || static_cast<size_t>(sz) > max_bytes) return false;
    ifs.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(sz));
    ifs.read(reinterpret_cast<char*>(&out[0]), sz);
    return ifs.good() || ifs.gcount() == sz;
}

#ifdef _XBOX
TextureHandle TextureCache::GetOrLoadCover(const LibraryItem& item) {
    if (!device_) return NULL;

    std::map<std::string, Entry>::iterator found = entries_.find(item.id);
    if (found != entries_.end()) {
        found->second.last_used_frame = frame_counter_;
        return found->second.texture;
    }

    // Throttle GPU decode uploads per frame to preserve rock-solid 60fps scrolling
    if (loads_this_frame_ >= max_loads_per_frame_) {
        return NULL;
    }
    ++loads_this_frame_;

    std::vector<u8> img_bytes;
    bool loaded_bytes = false;
    if (!item.cover_path.empty() && FileExists(item.cover_path)) {
        loaded_bytes = ReadWholeFileCapped(item.cover_path, 4 * 1024 * 1024, img_bytes);
    }
    if (!loaded_bytes && item.has_embedded_icon && !item.launch_path.empty()) {
        loaded_bytes = ExtractStfsThumbnailPng(item.launch_path, img_bytes);
    }

    Entry e;
    e.last_used_frame = frame_counter_;
    e.loaded_path = item.cover_path;

    if (loaded_bytes && !img_bytes.empty()) {
        D3DXIMAGE_INFO info;
        ZeroMemory(&info, sizeof(info));
        IDirect3DTexture9* tex = NULL;
        // Clamp cover textures to 256x256 RGBA (256 KB max per cover -> ~96 covers in 24 MB budget)
        HRESULT hr = D3DXCreateTextureFromFileInMemoryEx(
            device_,
            &img_bytes[0],
            static_cast<UINT>(img_bytes.size()),
            256,
            256,
            1,
            0,
            D3DFMT_A8R8G8B8,
            D3DPOOL_DEFAULT,
            D3DX_FILTER_LINEAR,
            D3DX_FILTER_NONE,
            0,
            &info,
            NULL,
            &tex
        );
        if (SUCCEEDED(hr) && tex) {
            e.texture = tex;
            e.bytes = 256 * 256 * 4;
            e.width = info.Width > 0 ? static_cast<int>(info.Width) : 256;
            e.height = info.Height > 0 ? static_cast<int>(info.Height) : 256;
            current_bytes_ += e.bytes;
        } else {
            e.load_failed = true;
        }
    } else {
        e.load_failed = true;
    }

    entries_[item.id] = e;
    EvictUntilWithinBudget();
    return e.texture;
}
#elif defined(__XSDK__)
TextureHandle TextureCache::GetOrLoadCover(const LibraryItem& item) {
    std::map<std::string, Entry>::iterator found = entries_.find(item.id);
    if (found != entries_.end()) {
        // If cover_path just became available (from background scrape or scan), reload automatically!
        bool path_upgraded = !item.cover_path.empty() && (found->second.loaded_path != item.cover_path);
        if (!path_upgraded) {
            found->second.last_used_frame = frame_counter_;
            return found->second.texture;
        }
    }

    // Zero-stall async path: enqueue file read + stbi decode onto background thread 3
    if (!decoder_) StartAsyncDecoder();
    if (!decoder_) return NULL;
    if (item.cover_path.empty() && !item.has_embedded_icon) {
        return NULL;
    }

    if (pthread_mutex_trylock(&decoder_->lock) == 0) {
        if (decoder_->queued_ids.find(item.id) == decoder_->queued_ids.end()) {
            // Keep pending queue tightly bounded so freshly visible items jump ahead of scrolled-past covers
            while (decoder_->pending.size() >= 18) {
                decoder_->queued_ids.erase(decoder_->pending.front().item_id);
                decoder_->pending.pop_front();
            }
            AsyncDecoder::Job job;
            job.item_id = item.id;
            job.cover_path = item.cover_path;
            job.launch_path = item.launch_path;
            job.has_embedded_icon = item.has_embedded_icon;
            job.is_xbox_cover = (item.category == CAT_XBOX360 || item.category == CAT_XBLA || item.category == CAT_XBOX_OG);
            decoder_->queued_ids.insert(item.id);
            decoder_->pending.push_back(job);
        }
        pthread_mutex_unlock(&decoder_->lock);
    }
    return (found != entries_.end()) ? found->second.texture : NULL;
}
#else
bool TextureCache::SimulateLoadCover(const LibraryItem& item) {
    std::map<std::string, Entry>::iterator found = entries_.find(item.id);
    if (found != entries_.end()) {
        found->second.last_used_frame = frame_counter_;
        return !found->second.load_failed;
    }
    if (loads_this_frame_ >= max_loads_per_frame_) return false;
    ++loads_this_frame_;

    Entry e;
    e.last_used_frame = frame_counter_;
    e.loaded_path = item.cover_path;
    std::vector<u8> bytes;
    bool ok = false;
    if (!item.cover_path.empty() && FileExists(item.cover_path)) {
        ok = ReadWholeFileCapped(item.cover_path, 4 * 1024 * 1024, bytes);
    }
    if (!ok && item.has_embedded_icon && !item.launch_path.empty()) {
        ok = ExtractStfsThumbnailPng(item.launch_path, bytes);
    }
    if (ok) {
        e.bytes = 256 * 256 * 4;
        current_bytes_ += e.bytes;
    } else {
        e.load_failed = true;
    }
    entries_[item.id] = e;
    EvictUntilWithinBudget();
    return ok;
}
#endif

} // namespace c360
