#ifndef SALVIA_DIRECT_BOOT_H
#define SALVIA_DIRECT_BOOT_H

#include <string>

namespace salvia_bridge {

// Binary capability marker inspected by 360Central.xex and 360Central Desktop Drive Builder.
// Referenced via GetDirectBootSignature() so link-time optimization never strips it from Salvia.xex.
static const char* const kDirectBootSignature = "C360_SALVIA_DIRECT_BOOT_V1";
static const int         kDirectBootVersion   = 1;

struct DirectBootSession {
    bool active;
    int version;
    std::string console_key;
    std::string salvia_folder;
    std::string resolved_core;
    std::string rom_path;
    std::string return_xex;
    std::string return_item_id;
    bool auto_resume_state;
    unsigned long long started_unix;

    DirectBootSession()
        : active(false),
          version(kDirectBootVersion),
          auto_resume_state(false),
          started_unix(0) {}
};

// Returns the embedded capability signature (keeps marker anchored in .rdata of Salvia.xex).
const char* GetDirectBootSignature();

// Resolves canonical libretro core identifier from explicit core string, console_key, or salvia_folder.
std::string ResolveCoreId(
    const std::string& explicit_core,
    const std::string& console_key,
    const std::string& salvia_folder
);

// Writes Apps/Salvia/salvia_bridge.json if missing so frontends detect direct-boot readiness immediately.
bool EnsureBridgeManifest(const std::string& salvia_root_dir);

// Called at Salvia startup BEFORE initializing or rendering the main menu UI.
// Inspects salvia_handoff.json (and XGetLaunchData on Xbox 360).
// If present:
//   1. Immediately deletes salvia_handoff.json (crash-loop safety BEFORE core/ROM load).
//   2. Resolves core + ROM path and populates out_session with active=true.
// Returns true when Salvia should skip its main menu and boot directly into out_session.rom_path.
bool TryConsumeDirectBootHandoff(
    const std::string& salvia_root_dir,
    DirectBootSession& out_session
);

// Called when the user exits gameplay (Quick Menu -> Quit Game) or when direct-boot fails to start.
// Writes salvia_return.json next to session.return_xex (so 360Central restores focus on return_item_id)
// and launches session.return_xex via XLaunchNewImage on Xbox 360.
bool ReturnToCallerDashboard(
    const DirectBootSession& session,
    const char* exit_reason,
    bool dry_run = false
);

} // namespace salvia_bridge

#endif // SALVIA_DIRECT_BOOT_H
