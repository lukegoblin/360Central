#ifndef C360_SERVICES_TITLE_UPDATES_H
#define C360_SERVICES_TITLE_UPDATES_H

#include "core/config.h"

#include <string>
#include <vector>

namespace c360 {

// Initialize global HTTP/TLS subsystem once safely on the main thread before spawning worker threads.
void InitHttpSubsystem();

// Returns true when the Xbox 360 has an active Ethernet/Wi-Fi link and IPv4 address (always true on host).
bool IsNetworkOnline();

// Lightweight cross-platform HTTP/1.1 GET helper (Xbox 360 XNet / Win32 Winsock2 / POSIX sockets)
// Supports http://host[:port]/path (for XboxUnity, LAN companion/mirrors, and localhost unit tests).
bool HttpGetBytes(
    const std::string& url,
    std::vector<u8>& out_body,
    int* out_status_code = NULL,
    std::string* out_error = NULL,
    size_t max_bytes = 32 * 1024 * 1024,
    int timeout_ms = 10000
);

bool HttpDownloadToFile(
    const std::string& url,
    const std::string& dest_path,
    int* out_status_code = NULL,
    std::string* out_error = NULL,
    size_t max_bytes = 64 * 1024 * 1024,
    int timeout_ms = 15000
);

struct InstalledTitleUpdate {
    std::string filename;
    std::string full_path;
    std::string drive_root;
    std::string display_name;
    u32 title_id;
    u32 media_id;
    u64 size_bytes;
    bool enabled;              // false when suffixed with ".disabled"

    InstalledTitleUpdate()
        : title_id(0), media_id(0), size_bytes(0), enabled(true) {}
};

struct InstalledDlcItem {
    std::string filename;
    std::string full_path;
    std::string drive_root;
    std::string display_name;
    u32 title_id;
    u64 size_bytes;

    InstalledDlcItem() : title_id(0), size_bytes(0) {}
};

struct RemoteTitleUpdate {
    std::string update_id;     // XboxUnity TitleUpdateID
    std::string display_name;
    std::string filename;
    std::string version;
    u32 title_id;
    u32 media_id;
    u64 size_bytes;
    bool media_id_match;

    RemoteTitleUpdate()
        : title_id(0), media_id(0), size_bytes(0), media_id_match(false) {}
};

// Scans Content/0000000000000000/<TID>/000B0000/ (and optional Cache/tu*) across all mounted drives
void ScanInstalledTitleUpdates(
    const std::vector<MountedDriveInfo>& drives,
    const TxbmConfig& txbm,
    u32 title_id,
    std::vector<InstalledTitleUpdate>& out_tus
);

// Scans Content/0000000000000000/<TID>/00000002/ across all mounted drives
void ScanInstalledDlc(
    const std::vector<MountedDriveInfo>& drives,
    const TxbmConfig& txbm,
    u32 title_id,
    std::vector<InstalledDlcItem>& out_dlcs
);

// Enables or disables an installed Title Update safely by toggling a ".disabled" suffix
bool SetTitleUpdateEnabled(
    InstalledTitleUpdate& tu,
    bool enable,
    std::string& out_message
);

// Queries XboxUnity TU API (/Resources/Lib/TitleUpdateInfo.php?titleid=<HEX8>)
// api_base_url defaults to "http://xboxunity.net" and can be overridden for LAN mirror or tests.
bool QueryXboxUnityTitleUpdates(
    u32 title_id,
    u32 media_id,
    std::vector<RemoteTitleUpdate>& out_updates,
    std::string& out_error,
    const std::string& api_base_url = "http://xboxunity.net"
);

// Downloads a Title Update from XboxUnity and installs it into:
//   <target_drive>/Content/0000000000000000/<TID>/000B0000/<FATX-safe-filename>
// Validates STFS container magic before committing to disk.
bool DownloadAndInstallTitleUpdate(
    const RemoteTitleUpdate& remote_tu,
    const std::string& target_drive,
    const TxbmConfig& txbm,
    std::string& out_installed_path,
    std::string& out_message,
    const std::string& api_base_url = "http://xboxunity.net"
);

} // namespace c360

#endif // C360_SERVICES_TITLE_UPDATES_H
