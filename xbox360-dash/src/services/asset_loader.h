#ifndef C360_SERVICES_ASSET_LOADER_H
#define C360_SERVICES_ASSET_LOADER_H

#include "core/config.h"
#include "core/library_db.h"

#include <string>
#include <vector>

namespace c360 {

struct ScrapedAssetResult {
    std::string item_id;
    std::string cover_path;
    bool ok;

    ScrapedAssetResult() : ok(false) {}
};

struct AssetScraperConfig {
    std::string assets_cache_dir;      // Target folder (Apps/360Central/cache/assets)
    std::string target_drive;          // Used to enforce 42-char FATX filenames on Hdd1:
    std::string xboxunity_base_url;    // Default "http://xboxunity.net"
    std::string libretro_base_url;     // Default "http://thumbnails.libretro.com"
    std::string companion_host;        // Optional paired Windows/macOS PC Companion LAN IP
    int         companion_port;        // Default 36001
    std::string companion_token;       // Bearer token for /api/companion/asset/boxart
    bool enabled;

    AssetScraperConfig();
};

// Maps a 360Central console_key to its canonical Libretro Thumbnails system folder name.
std::string MapConsoleToLibretroSystem(const std::string& console_key);

// Sanitizes a title per Libretro Thumbnails rules (&*/:`<>?\| -> _) and percent-encodes for URLs.
std::string EncodeLibretroFilenameUrl(const std::string& title);

// Builds the deterministic cache filename inside Apps/360Central/cache/assets/
std::string BuildCoverCachePath(
    const std::string& assets_dir,
    const std::string& target_drive,
    const LibraryItem& item,
    const std::string& ext
);

// Asynchronous on-console cover scraper:
// When a cover is missing from Apps/360Central/cache/assets/, queues a background fetch
// from XboxUnity (Xbox 360 / XBLA / OG Xbox) or Libretro Thumbnails (40 Salvia systems)
// and writes validated JPEG/PNG boxart to disk without stalling the 60fps UI thread.
class AsyncAssetScraper {
public:
    AsyncAssetScraper();
    ~AsyncAssetScraper();

    void Start(const AssetScraperConfig& cfg);
    void UpdateConfig(const AssetScraperConfig& cfg);
    void Stop();

    // Enqueues a cover fetch if not already cached or previously queued this session
    bool RequestCover(const LibraryItem& item);

    // Moves an already-queued item to the front of the queue (or inserts at front) for immediate display
    bool PrioritizeCover(const LibraryItem& item);

    // Clears previous failure/seen memory so a manual re-scrape retries missing covers
    void ResetFailed();

    // Enqueues all items missing covers (capped per batch to stay polite on LAN/WAN)
    size_t EnqueueMissingCovers(const std::vector<LibraryItem>& items, size_t max_enqueue = 64);

    // Drains completed cover downloads so main loop can update LibraryDb + TextureCache live
    bool TakeCompleted(std::vector<ScrapedAssetResult>& out_results);

    // Waits until current queue is empty (primarily for unit tests / shutdown)
    void WaitUntilIdle();

    // Synchronous single-item scrape helper (also called by worker thread)
    static bool ScrapeSingleCover(
        const AssetScraperConfig& cfg,
        const LibraryItem& item,
        std::string& out_saved_path,
        std::string* out_error = NULL
    );

    size_t PendingCount() const;
    size_t CompletedCount() const;
    size_t FailedCount() const;
    std::string LastError() const;
    bool IsRunning() const;

private:
    struct Impl;
    static void WorkerLoop(Impl* impl);
#if defined(_XBOX) || defined(_WIN32)
    static unsigned long __stdcall ThreadProc(void* param);
#else
    static void* ThreadProc(void* param);
#endif
    Impl* impl_;

    AsyncAssetScraper(const AsyncAssetScraper&);
    AsyncAssetScraper& operator=(const AsyncAssetScraper&);
};

} // namespace c360

#endif // C360_SERVICES_ASSET_LOADER_H
