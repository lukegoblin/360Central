#ifndef C360_CORE_CONFIG_H
#define C360_CORE_CONFIG_H

#include <string>
#include <vector>

namespace c360 {

// Fixed-width integer typedefs safe across VS2010/XDK (C++03), Win32 MSVC, and POSIX host tests
typedef unsigned char      u8;
typedef unsigned short     u16;
typedef unsigned int       u32;
typedef signed int         s32;
#if defined(_MSC_VER)
typedef unsigned __int64   u64;
typedef signed __int64     s64;
#define C360_SNPRINTF(buf, sz, ...) _snprintf_s((buf), (sz), _TRUNCATE, __VA_ARGS__)
#define C360_PRIu64 "%I64u"
#else
typedef unsigned long long u64;
typedef signed long long   s64;
#define C360_SNPRINTF(buf, sz, ...) std::snprintf((buf), (sz), __VA_ARGS__)
#define C360_PRIu64 "%llu"
#endif

// Endian-independent binary helpers (Xbox 360 PPC is Big-Endian, Win32 x86 is Little-Endian)
inline u16 ReadBE16(const u8* p) {
    return static_cast<u16>((static_cast<u16>(p[0]) << 8) | static_cast<u16>(p[1]));
}

inline u32 ReadBE32(const u8* p) {
    return (static_cast<u32>(p[0]) << 24) |
           (static_cast<u32>(p[1]) << 16) |
           (static_cast<u32>(p[2]) << 8)  |
           static_cast<u32>(p[3]);
}

inline u16 ReadLE16(const u8* p) {
    return static_cast<u16>(static_cast<u16>(p[0]) | (static_cast<u16>(p[1]) << 8));
}

inline u32 ReadLE32(const u8* p) {
    return static_cast<u32>(p[0]) |
           (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) |
           (static_cast<u32>(p[3]) << 24);
}

inline u64 ReadLE64(const u8* p) {
    u64 lo = static_cast<u64>(ReadLE32(p));
    u64 hi = static_cast<u64>(ReadLE32(p + 4));
    return lo | (hi << 32);
}

inline void WriteLE16(u8* p, u16 v) {
    p[0] = static_cast<u8>(v & 0xFF);
    p[1] = static_cast<u8>((v >> 8) & 0xFF);
}

inline void WriteLE32(u8* p, u32 v) {
    p[0] = static_cast<u8>(v & 0xFF);
    p[1] = static_cast<u8>((v >> 8) & 0xFF);
    p[2] = static_cast<u8>((v >> 16) & 0xFF);
    p[3] = static_cast<u8>((v >> 24) & 0xFF);
}

inline void WriteLE64(u8* p, u64 v) {
    WriteLE32(p, static_cast<u32>(v & 0xFFFFFFFFULL));
    WriteLE32(p + 4, static_cast<u32>((v >> 32) & 0xFFFFFFFFULL));
}

struct TxbmConfig {
    int version;
    std::string apps_path;
    std::string dashboard_path;
    std::string default_dashboard;
    std::string assets_cache_path;
    std::string aurora_path;
    std::string salvia_path;
    std::string roms_path;
    std::string xbox360_games_path;
    std::string xbox_og_path;
    std::string content_path;
    std::string homebrew_path;
    std::string downloads_path;
    bool loaded_from_disk;
    std::string source_drive;

    TxbmConfig();
};

struct DashboardSettings {
    int schema_version;
    std::string theme;
    std::string default_view;        // "all", "xbox360", "xbla", "xbox_og", "retro", "homebrew", "favorites", "recent"
    std::string layout_mode;         // "grid", "coverflow", or "blades"
    std::string sort_mode;           // "title", "recent", "console", "size"
    std::string last_item_id;
    std::string salvia_handoff_path;
    bool salvia_auto_resume;
    bool auto_scrape_covers;
    bool welcome_seen;
    std::vector<std::string> custom_scan_paths;
    std::vector<std::string> custom_categories;
    bool ftp_enabled;
    int ftp_port;
    std::string ftp_user;
    std::string ftp_pass;
    bool fan_manual_override;
    int fan_manual_percent;
    int fan_target_cpu_c;
    int fan_target_gpu_c;
    int fan_target_edram_c;
    bool companion_enabled;
    std::string companion_host;
    int companion_port;
    std::string companion_token;

    DashboardSettings();
};

struct ConsoleDefinition {
    std::string key;
    std::string name;
    std::string folder;              // e.g. "snes", "n64", "xbox360"
    std::string roms_subdir;         // sub-folder under Apps/Salvia/roms/ (empty for xbox360/xbox_og)
    std::string salvia_core;         // canonical libretro core name (e.g. "snes9x_libretro")
    bool is_salvia;
    bool keep_zip_as_rom;
    std::vector<std::string> readable_extensions; // lowercase ".sfc", ".z64", etc.

    ConsoleDefinition();
};

struct MountedDriveInfo {
    std::string mount_name;   // e.g. "Usb0:", "Hdd1:", "HddX:"
    std::string device_path;  // e.g. "\\Device\\Mass0" or host test directory on Win32
    bool available;
    bool has_txbm;
    u64 free_bytes;
    u64 total_bytes;

    MountedDriveInfo();
};

struct DirEntry {
    std::string name;
    std::string full_path;
    bool is_dir;
    u64 size_bytes;
    u64 mtime_unix;

    DirEntry();
};

// Mounts standard Xbox 360 storage partitions (Hdd1, Usb0..2, HddX, IntMu) safely.
// On Win32 host preview/tests, optional override_root mounts that directory as "Usb0:".
void MountStandardDrives(std::vector<MountedDriveInfo>& out_drives, const std::string& win32_override_root = "");

// Loads .txbm v5 (or migrates v1-v4 fields) from the first mounted drive that contains it.
bool LoadTxbmFromDrives(const std::vector<MountedDriveInfo>& drives, TxbmConfig& out_cfg);

// Loads/saves Apps/360Central/dashboard.json from the active drive.
bool LoadDashboardSettings(const std::string& dash_dir, DashboardSettings& out_settings);
bool SaveDashboardSettings(const std::string& dash_dir, const DashboardSettings& settings);

// Loads all 42 console definitions from consoles.json (with built-in fallback if missing).
bool LoadConsoleManifest(const std::string& consoles_json_path, std::vector<ConsoleDefinition>& out_consoles);
void PopulateFallbackConsoles(std::vector<ConsoleDefinition>& out_consoles);

// Filesystem & string utilities (cross-platform Xbox 360 / Win32 / POSIX host tests)
bool FileExists(const std::string& path);
bool DirExists(const std::string& path);
bool EnsureDir(const std::string& path);
bool DeleteFilePath(const std::string& path);
bool AtomicWriteTextFile(const std::string& path, const std::string& content);
std::string JoinPath(const std::string& base, const std::string& rel);
std::string NormalizeSlashes(const std::string& path);
std::string NormalizeXboxSlashes(const std::string& path);
std::string ToLowerAscii(const std::string& s);
std::string TrimAscii(const std::string& s);
std::string StripExtension(const std::string& filename);
std::string GetExtensionLower(const std::string& filename);
std::string BaseName(const std::string& path);
std::string DirName(const std::string& path);
std::string SanitizeFatxName(const std::string& name);
bool IsIgnorableDotfile(const std::string& name);
std::string FormatSizeHuman(u64 bytes);
std::string FormatHexU32(u32 value);
u64 CurrentUnixTimestamp();

// Lists immediate children of a directory (excluding "." and "..")
bool ListDirectory(const std::string& dir_path, std::vector<DirEntry>& out_entries);

// Fast directory listing that skips per-file stat() syscalls when fetch_stats is false
// (uses dirent d_type on POSIX/xsdk; drastically faster on FAT32 USB with thousands of ROMs)
bool ListDirectoryFast(const std::string& dir_path, std::vector<DirEntry>& out_entries, bool fetch_stats = false);

// Ensures XAM XNet is initialized with XNET_STARTUP_BYPASS_SECURITY (0x01) on Xbox 360 xsdk
// so insecure LAN/HTTP/UDP sockets work on both RGH and retail/ABadAvatar consoles.
bool EnsureXsdkInsecureSocketsReady(bool force_reinit = false);

// Minimal, zero-dependency JSON helpers (C++03 / VS2010 safe)
bool ExtractJsonStringField(const std::string& json_text, const char* key, std::string& out_value);
bool ExtractJsonIntField(const std::string& json_text, const char* key, int& out_value);
bool ExtractJsonU64Field(const std::string& json_text, const char* key, u64& out_value);
bool ExtractJsonBoolField(const std::string& json_text, const char* key, bool& out_value);
std::string EscapeJsonString(const std::string& s);

} // namespace c360

#endif // C360_CORE_CONFIG_H
