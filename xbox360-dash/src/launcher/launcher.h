#ifndef C360_LAUNCHER_LAUNCHER_H
#define C360_LAUNCHER_LAUNCHER_H

#include "core/config.h"
#include "core/library_db.h"
#include "launcher/salvia_handoff.h"

#include <string>
#include <vector>

namespace c360 {

struct LaunchResult {
    bool ok;
    bool salvia_direct_boot;
    bool salvia_stock_fallback;
    std::string salvia_core;
    std::string resolved_target;
    std::string handoff_file;
    std::string message;

    LaunchResult()
        : ok(false),
          salvia_direct_boot(false),
          salvia_stock_fallback(false) {}
};

// Converts symbolic drive paths (e.g. "Usb0:\Content\...") to kernel device paths ("\Device\Mass0\Content\...")
std::string MapDrivePathToKernelDevice(const std::string& xbox_path);

// Launches Xbox 360 GOD, XBLA, loose .xex, Original Xbox default.xbe, Homebrew, or Salvia retro ROM.
// For Salvia retro ROMs, writes Apps/Salvia/salvia_handoff.json with the resolved libretro core,
// auto-detects Direct-Boot vs. stock Salvia fallback, and launches Salvia.xex cleanly.
// On non-Xbox hosts (or when dry_run=true), prepares handoff files and validates targets without Xbox kernel calls.
LaunchResult LaunchLibraryItem(
    const LibraryItem& item,
    const TxbmConfig& txbm,
    const std::string& self_xex_path,
    const std::vector<ConsoleDefinition>& consoles,
    const SalviaBackendInfo* salvia_backend = NULL,
    bool salvia_auto_resume = false,
    bool dry_run = false
);

} // namespace c360

#endif // C360_LAUNCHER_LAUNCHER_H
