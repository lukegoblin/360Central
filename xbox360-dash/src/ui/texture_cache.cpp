#include "texture_cache.h"
#include "parsers/stfs_parser.h"

#include <cstring>
#include <fstream>
#include <vector>

#ifdef __XSDK__
#include "xsdk/gpu.h"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "stb_image.h"
#endif

namespace c360 {

TextureCache::TextureCache()
#ifdef _XBOX
    : device_(NULL),
#else
    :
#endif
      max_budget_bytes_(32 * 1024 * 1024),
      current_bytes_(0),
      frame_counter_(0),
      loads_this_frame_(0),
      max_loads_per_frame_(3),
      evictions_(0) {}

TextureCache::~TextureCache() {
    Clear();
}

#ifdef _XBOX
void TextureCache::Init(IDirect3DDevice9* device, size_t max_budget_bytes) {
    Clear();
    device_ = device;
    max_budget_bytes_ = max_budget_bytes;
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
        xsdk_gpu_wait(xsdk_gpu_fence(), 500);
        xsdk_texture_free(it->second.texture);
        delete it->second.texture;
        it->second.texture = NULL;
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
    bool any_tex = false;
    for (std::map<std::string, Entry>::iterator it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->second.texture) {
            any_tex = true;
            break;
        }
    }
    if (any_tex) {
        xsdk_gpu_wait(xsdk_gpu_fence(), 500);
        for (std::map<std::string, Entry>::iterator it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->second.texture) {
                xsdk_texture_free(it->second.texture);
                delete it->second.texture;
                it->second.texture = NULL;
            }
        }
    }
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
            xsdk_gpu_wait(xsdk_gpu_fence(), 500);
            xsdk_texture_free(oldest->second.texture);
            delete oldest->second.texture;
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
        found->second.last_used_frame = frame_counter_;
        return found->second.texture;
    }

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

    if (loaded_bytes && !img_bytes.empty()) {
        int src_w = 0, src_h = 0, comp = 0;
        unsigned char* rgba = stbi_load_from_memory(
            &img_bytes[0],
            static_cast<int>(img_bytes.size()),
            &src_w, &src_h, &comp, 4
        );
        if (rgba && src_w > 0 && src_h > 0) {
            int dst_w = src_w;
            int dst_h = src_h;
            const int kMaxDim = 384;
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

            std::vector<u32> argb(static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h));
            for (int y = 0; y < dst_h; ++y) {
                int sy = (y * src_h) / dst_h;
                const unsigned char* src_row = rgba + static_cast<size_t>(sy) * static_cast<size_t>(src_w) * 4;
                u32* dst_row = &argb[static_cast<size_t>(y) * static_cast<size_t>(dst_w)];
                for (int x = 0; x < dst_w; ++x) {
                    int sx = (x * src_w) / dst_w;
                    const unsigned char* p = src_row + static_cast<size_t>(sx) * 4;
                    dst_row[x] = (static_cast<u32>(p[3]) << 24) |
                                 (static_cast<u32>(p[0]) << 16) |
                                 (static_cast<u32>(p[1]) << 8)  |
                                 static_cast<u32>(p[2]);
                }
            }
            stbi_image_free(rgba);

            XsdkTexture* tex = new XsdkTexture();
            std::memset(tex, 0, sizeof(*tex));
            if (NT_SUCCESS(xsdk_texture_create(tex, XSDK_FORMAT_A8R8G8B8,
                                               static_cast<uint32_t>(dst_w),
                                               static_cast<uint32_t>(dst_h), 1, false))) {
                xsdk_texture_upload(tex, 0, &argb[0], static_cast<uint32_t>(dst_w) * 4u);
                xsdk_gpu_invalidate(tex->address, tex->size_bytes);
                e.texture = tex;
                e.bytes = tex->size_bytes;
                e.width = dst_w;
                e.height = dst_h;
                current_bytes_ += e.bytes;
            } else {
                delete tex;
                e.load_failed = true;
            }
        } else {
            if (rgba) stbi_image_free(rgba);
            e.load_failed = true;
        }
    } else {
        e.load_failed = true;
    }

    entries_[item.id] = e;
    EvictUntilWithinBudget();
    return e.texture;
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
