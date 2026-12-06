#ifndef C360_LAUNCHER_SALVIA_HANDOFF_H
#define C360_LAUNCHER_SALVIA_HANDOFF_H

#include "core/config.h"
#include "core/library_db.h"

#include <string>
#include <vector>

namespace c360 {

// Embedded ASCII signature inside direct-boot-patched Salvia.xex binaries
static const char* const kSalviaDirectBootMarker = "C360_SALVIA_DIRECT_BOOT_V1";
static const char* const kSalviaBridgeManifest   = "salvia_bridge.json";
static const char* const kSalviaHandoffFilename  = "salvia_handoff.json";
static const char* const kSalviaReturnFilename   = "salvia_return.json";
static const int         kSalviaHandoffVersion   = 1;

enum SalviaBackendStatus {
    SALVIA_STATUS_MISSING         = 0,
    SALVIA_STATUS_STOCK_UNPATCHED = 1,
    SALVIA_STATUS_DIRECT_BOOT     = 2
};

struct SalviaBackendInfo {
    SalviaBackendStatus status;
    std::string salvia_drive;
    std::string salvia_dir;
    std::string salvia_xex_path;
    int bridge_version;
    bool has_bridge_manifest;
    bool has_binary_marker;
    bool has_native_cores;
    bool stale_handoff_detected;
    std::string stale_item_id;
    std::string status_label;
    std::string status_detail;

    SalviaBackendInfo();
};

struct SalviaHandoffPayload {
    int version;
    std::string console_key;
    std::string salvia_folder;
    std::string core;
    std::string rom_path;
    std::string return_xex;
    std::string return_item_id;
    bool auto_resume_state;
    bool auto_consume;
    u64 created_unix;

    SalviaHandoffPayload();
};

struct SalviaReturnState {
    bool valid;
    std::string return_item_id;
    std::string console_key;
    std::string rom_path;
    std::string exit_reason;
    u32 play_seconds;
    int direct_boot_version;
    u64 returned_unix;

    SalviaReturnState();
};

// Resolves canonical libretro core ID (e.g. "snes9x_libretro") & Salvia folder for a console_key
std::string ResolveSalviaCoreForConsole(
    const std::string& console_key,
    const std::vector<ConsoleDefinition>& consoles
);

std::string ResolveSalviaFolderForConsole(
    const std::string& console_key,
    const std::vector<ConsoleDefinition>& consoles
);

// Resolves the exact native Salvia 360 per-core .xex (e.g. "Usb0:\Apps\Salvia\xbox64.xex")
// by reading Apps/Salvia/config/<console>.cfg and falling back to Salvia v1.1.2 defaults.
std::string ResolveSalviaCoreXexForConsole(
    const std::string& salvia_dir,
    const std::string& console_key,
    const std::vector<ConsoleDefinition>& consoles
);

// Formats a ROM path into the drive-letter syntax Salvia 360's loadGameAtStart() expects
// (e.g. "game:\roms\n64\..." when inside Apps/Salvia, or "Hdd:\..." / "Usb0:\..." otherwise).
std::string FormatRomPathForSalvia(
    const std::string& rom_path,
    const std::string& salvia_dir
);

// Streams a binary file in small chunks (Xbox 360 RAM-safe) looking for an ASCII capability marker
bool ScanFileForAsciiMarker(
    const std::string& file_path,
    const char* marker,
    size_t max_scan_bytes = 24 * 1024 * 1024
);

// Probes mounted drives for Apps/Salvia/Salvia.xex, salvia_bridge.json, and binary marker
SalviaBackendInfo DetectSalviaBackend(
    const std::vector<MountedDriveInfo>& drives,
    const TxbmConfig& txbm,
    const std::string& preferred_drive = ""
);

// Serializes & parses salvia_handoff.json (v1 direct-boot contract)
std::string SerializeSalviaHandoffJson(const SalviaHandoffPayload& payload);
bool ParseSalviaHandoffJson(const std::string& json_text, SalviaHandoffPayload& out_payload);

// Atomically writes Apps/Salvia/salvia_handoff.json prior to launching Salvia.xex
bool WriteSalviaHandoff(
    const LibraryItem& rom_item,
    const TxbmConfig& txbm,
    const std::vector<ConsoleDefinition>& consoles,
    const SalviaBackendInfo& backend,
    const std::string& return_xex_path,
    bool auto_resume_state,
    SalviaHandoffPayload& out_payload,
    std::string& out_handoff_path
);

// Checks for and deletes any leftover unconsumed salvia_handoff.json on 360Central startup
// (crash-loop guard + stock unpatched Salvia detection signal).
bool CleanupStaleSalviaHandoff(
    const std::string& salvia_dir,
    std::string& out_stale_item_id
);

// Consumes Apps/360Central/salvia_return.json (and optional Xbox launch data) on 360Central startup
// to restore focus onto the retro game that was just played.
bool ConsumeSalviaReturnState(
    const std::string& dash_dir,
    SalviaReturnState& out_state
);

// Builds a concise status toast when returning from Salvia 360
std::string FormatSalviaReturnToast(
    const SalviaReturnState& state,
    const std::string& title_name
);

// Human-readable backend status label
const char* SalviaStatusToString(SalviaBackendStatus status);

} // namespace c360

#endif // C360_LAUNCHER_SALVIA_HANDOFF_H
