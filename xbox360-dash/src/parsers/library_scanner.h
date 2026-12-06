#ifndef C360_PARSERS_LIBRARY_SCANNER_H
#define C360_PARSERS_LIBRARY_SCANNER_H

#include "core/config.h"
#include "core/library_db.h"

#include <string>
#include <vector>

namespace c360 {

struct ScanProgress {
    bool running;
    bool completed;
    u32  items_found;
    u32  folders_scanned;
    std::string current_stage;

    ScanProgress();
};

typedef void (*ScanProgressCallback)(void* ctx, const ScanProgress& progress);
typedef void (*ScanPartialCallback)(void* ctx, const std::vector<LibraryItem>& snapshot);

// Synchronous unified library scan across all mounted drives:
//  - Xbox 360 GOD & XBLA (Content/0000000000000000 + Games Xbox360 + Games/Xbox360/XBLA) + DLC/TU counts
//  - Loose Xbox 360 default.xex & nested iso2god folders
//  - Original Xbox default.xbe folders (Games Xbox + Xbox1)
//  - Homebrew .xex folders (Homebrew)
//  - All 40 Salvia 360 retro ROM folders (Apps/Salvia/roms/<console> + ROMS/<console>)
void ScanAllMountedDrives(
    const std::vector<MountedDriveInfo>& drives,
    const TxbmConfig& txbm,
    const std::vector<ConsoleDefinition>& consoles,
    std::vector<LibraryItem>& out_items,
    ScanProgress* progress_out = NULL,
    const std::vector<std::string>* custom_scan_paths = NULL,
    ScanProgressCallback on_progress = NULL,
    void* progress_ctx = NULL,
    ScanPartialCallback on_partial = NULL
);

// Non-blocking background library scanner so 60fps UI boots instantly from library.db
// and streams incremental batches + merges final results cleanly when complete.
class AsyncLibraryScanner {
public:
    AsyncLibraryScanner();
    ~AsyncLibraryScanner();

    void Start(
        const std::vector<MountedDriveInfo>& drives,
        const TxbmConfig& txbm,
        const std::vector<ConsoleDefinition>& consoles,
        const std::vector<std::string>* custom_scan_paths = NULL
    );

    bool IsRunning() const;
    bool HasFinishedResults() const;
    bool HasPartialResults() const;
    ScanProgress GetProgress() const;

    // Harvest intermediate scanned items while a massive scan is still running
    bool TakePartialResults(std::vector<LibraryItem>& out_items);

    // Harvest final scanned results into out_items (clears finished flag)
    bool TakeResults(std::vector<LibraryItem>& out_items);

    void WaitForCompletion();

private:
    struct Impl;
    Impl* impl_;

    AsyncLibraryScanner(const AsyncLibraryScanner&);
    AsyncLibraryScanner& operator=(const AsyncLibraryScanner&);
};

} // namespace c360

#endif // C360_PARSERS_LIBRARY_SCANNER_H
