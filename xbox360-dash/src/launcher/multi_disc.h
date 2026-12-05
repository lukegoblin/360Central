#ifndef C360_LAUNCHER_MULTI_DISC_H
#define C360_LAUNCHER_MULTI_DISC_H

#include "core/config.h"
#include "core/library_db.h"

#include <string>
#include <vector>

namespace c360 {

// Extracts a 1-based disc number from a filename/title such as:
//   "Mass Effect 2 (Disc 1)", "Final Fantasy VII [CD2]", "Forza Motorsport 4 - Disk 2"
// Returns 0 if no disc marker is present. Populates out_base_title with the cleaned base title.
int ExtractDiscNumberFromTitle(const std::string& raw_title, std::string& out_base_title);

// Reads disc entries from a .m3u playlist file (skipping blank/comment lines).
bool ReadM3uDiscEntries(const std::string& m3u_path, std::vector<std::string>& out_abs_paths);

// Collapses multi-disc Xbox 360 games and multi-disc Retro games (.m3u or loose Disc 1..N)
// into single unified LibraryItem cards with ordered disc_paths & disc_labels.
void GroupMultiDiscItems(std::vector<LibraryItem>& items);

// Returns the concrete launch path for the item's currently selected active_disc_index.
std::string ResolveActiveDiscLaunchPath(const LibraryItem& item);

// For multi-disc retro games (PS1 / Sega CD / 3DO / Amiga), ensures a companion .m3u playlist
// exists so Salvia's libretro Disc Control swaps discs seamlessly in-game.
bool EnsureRetroM3uPlaylist(
    const LibraryItem& item,
    std::string& out_m3u_path
);

// Writes DashLaunch / swap.xex compatible multi.ini mapping [TitleID] disk1..diskN
// so multi-disc Xbox 360 games auto-swap cleanly in-game.
bool PrepareXbox360MultiDiscSwap(
    const LibraryItem& item,
    const TxbmConfig& txbm,
    const std::vector<MountedDriveInfo>& drives,
    std::string& out_swap_ini_path,
    std::string& out_note
);

} // namespace c360

#endif // C360_LAUNCHER_MULTI_DISC_H
