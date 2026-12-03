#ifndef C360_LAUNCHER_LAUNCHER_H
#define C360_LAUNCHER_LAUNCHER_H

#include "core/config.h"
#include "core/library_db.h"

#include <string>

namespace c360 {

struct LaunchResult {
    bool ok;
    std::string resolved_target;
    std::string handoff_file;
    std::string message;

    LaunchResult() : ok(false) {}
};

// Converts symbolic drive paths (e.g. "Usb0:\Content\...") to kernel device paths ("\Device\Mass0\Content\...")
std::string MapDrivePathToKernelDevice(const std::string& xbox_path);

// Writes Apps/Salvia/salvia_handoff.json (v1 direct-boot contract) before launching Salvia.xex
bool WriteSalviaHandoffFile(
    const LibraryItem& rom_item,
    const TxbmConfig& txbm,
    const std::string& return_xex_path,
    std::string& out_handoff_path
);

// Launches Xbox 360 GOD, XBLA, loose .xex, Original Xbox default.xbe, Homebrew, or Salvia retro ROM.
// On Win32 (or when dry_run=true), prepares handoff files and validates targets without invoking Xbox kernel calls.
LaunchResult LaunchLibraryItem(
    const LibraryItem& item,
    const TxbmConfig& txbm,
    const std::string& self_xex_path,
    bool dry_run = false
);

} // namespace c360

#endif // C360_LAUNCHER_LAUNCHER_H
