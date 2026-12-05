#include "texture_cache.h"
#include "parsers/stfs_parser.h"

#include <fstream>
#include <vector>

namespace c360 {

TextureCache::TextureCache()
#ifdef _XBOX
    : device_(NULL),
#else
    :
#endif
      max_budget_bytes_(24 * 1024 * 1024),
      current_bytes_(0),
      frame_counter_(0),
      loads_this_frame_(0),
      max_loads_per_frame_(2),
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

void TextureCache::Invalidate(const std::string& item_id) {
    std::map<std::string, Entry>::iterator it = entries_.find(item_id);
    if (it == entries_.end()) return;
    current_bytes_ -= it->second.bytes;
#ifdef _XBOX
    if (it->second.texture) {
        it->second.texture->Release();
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
IDirect3DTexture9* TextureCache::GetOrLoadCover(const LibraryItem& item) {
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
