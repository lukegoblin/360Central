#ifndef C360_UI_TEXTURE_CACHE_H
#define C360_UI_TEXTURE_CACHE_H

#include "core/config.h"
#include "core/library_db.h"

#include <map>
#include <string>

#ifdef _XBOX
#include <xtl.h>
#include <d3d9.h>
#include <d3dx9.h>
#elif defined(__XSDK__)
#include "xsdk/texture.h"
#endif

namespace c360 {

#ifdef _XBOX
typedef IDirect3DTexture9* TextureHandle;
#elif defined(__XSDK__)
typedef const XsdkTexture* TextureHandle;
#endif

// Virtualized LRU cover-art texture cache with strict memory budget (default 24 MB)
// and per-frame decode throttling so scrolling 5,000+ games never drops below 60fps or OOMs.
class TextureCache {
public:
    TextureCache();
    ~TextureCache();

#ifdef _XBOX
    void Init(IDirect3DDevice9* device, size_t max_budget_bytes = 24 * 1024 * 1024);
    TextureHandle GetOrLoadCover(const LibraryItem& item);
#elif defined(__XSDK__)
    void Init(size_t max_budget_bytes = 24 * 1024 * 1024);
    TextureHandle GetOrLoadCover(const LibraryItem& item);
#else
    void Init(size_t max_budget_bytes = 24 * 1024 * 1024);
    bool SimulateLoadCover(const LibraryItem& item);
#endif

    void BeginFrame();
    void Invalidate(const std::string& item_id);
    void Clear();

    // Returns cached cover width/height aspect ratio (w/h) if loaded, or 0.0f if unavailable.
    float GetCoverAspect(const std::string& item_id) const;

    size_t CurrentBytes() const { return current_bytes_; }
    size_t MaxBudgetBytes() const { return max_budget_bytes_; }
    size_t CachedCount() const { return entries_.size(); }
    u32 EvictionCount() const { return evictions_; }

private:
    struct Entry {
#ifdef _XBOX
        IDirect3DTexture9* texture;
#elif defined(__XSDK__)
        XsdkTexture* texture;
#endif
        size_t bytes;
        u64 last_used_frame;
        int width;
        int height;
        bool load_failed;
        std::string loaded_path;

        Entry()
#if defined(_XBOX) || defined(__XSDK__)
            : texture(NULL),
#else
            :
#endif
              bytes(0),
              last_used_frame(0),
              width(0),
              height(0),
              load_failed(false) {}
    };

#ifdef _XBOX
    IDirect3DDevice9* device_;
#elif defined(__XSDK__)
    struct AsyncDecoder;
    AsyncDecoder* decoder_;
    struct DeferredFree {
        XsdkTexture* tex;
        u64 free_after_frame;
    };
    std::vector<DeferredFree> deferred_free_;
    void StartAsyncDecoder();
    void StopAsyncDecoder();
    void DrainReadyUploads();
    void DrainDeferredFrees(bool force_all);
#endif
    std::map<std::string, Entry> entries_;
    size_t max_budget_bytes_;
    size_t current_bytes_;
    u64 frame_counter_;
    int loads_this_frame_;
    int max_loads_per_frame_;
    u32 evictions_;

    void EvictUntilWithinBudget();
};

} // namespace c360

#endif // C360_UI_TEXTURE_CACHE_H
