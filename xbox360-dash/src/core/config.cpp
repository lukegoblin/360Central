#include "config.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>

#ifdef _XBOX
#include <xtl.h>

typedef struct _C360_STRING {
    USHORT Length;
    USHORT MaximumLength;
    PCHAR  Buffer;
} C360_STRING, *PC360_STRING;

extern "C" {
    LONG WINAPI ObCreateSymbolicLink(PC360_STRING SymbolicLinkName, PC360_STRING DeviceName);
    LONG WINAPI ObDeleteSymbolicLink(PC360_STRING SymbolicLinkName);
}

static void MountSymbolicLink(const char* drive_link, const char* device_path) {
    char link_buf[64];
    char dev_buf[128];
    _snprintf_s(link_buf, sizeof(link_buf), _TRUNCATE, "\\??\\%s", drive_link);
    _snprintf_s(dev_buf, sizeof(dev_buf), _TRUNCATE, "%s", device_path);

    C360_STRING s_link = { (USHORT)strlen(link_buf), (USHORT)(strlen(link_buf) + 1), link_buf };
    C360_STRING s_dev  = { (USHORT)strlen(dev_buf),  (USHORT)(strlen(dev_buf) + 1),  dev_buf };
    ObCreateSymbolicLink(&s_link, &s_dev);
}
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

namespace c360 {

TxbmConfig::TxbmConfig()
    : version(5),
      apps_path("Apps"),
      dashboard_path("Apps/360Central"),
      default_dashboard("360central"),
      assets_cache_path("Apps/360Central/cache/assets"),
      aurora_path("Apps/Aurora"),
      salvia_path("Apps/Salvia"),
      roms_path("Apps/Salvia/roms"),
      xbox360_games_path("Games Xbox360"),
      xbox_og_path("Games Xbox"),
      content_path("Content/0000000000000000"),
      homebrew_path("Homebrew"),
      downloads_path("Downloads"),
      loaded_from_disk(false),
      source_drive("") {}

DashboardSettings::DashboardSettings()
    : schema_version(1),
      theme("github-dark"),
      default_view("all"),
      layout_mode("grid"),
      sort_mode("title"),
      last_item_id(""),
      salvia_handoff_path("Apps/Salvia/salvia_handoff.json"),
      companion_enabled(true),
      companion_host(""),
      companion_port(5050),
      companion_token("") {}

ConsoleDefinition::ConsoleDefinition()
    : is_salvia(false),
      keep_zip_as_rom(false) {}

MountedDriveInfo::MountedDriveInfo()
    : available(false),
      has_txbm(false),
      free_bytes(0),
      total_bytes(0) {}

DirEntry::DirEntry()
    : is_dir(false),
      size_bytes(0),
      mtime_unix(0) {}

std::string NormalizeSlashes(const std::string& path) {
    std::string out = path;
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i] == '/') out[i] = '\\';
    }
    while (out.size() > 3 && out[out.size() - 1] == '\\') {
        out.erase(out.size() - 1);
    }
    return out;
}

std::string JoinPath(const std::string& base, const std::string& rel) {
    if (base.empty()) return NormalizeSlashes(rel);
    if (rel.empty()) return NormalizeSlashes(base);
    std::string b = NormalizeSlashes(base);
    std::string r = NormalizeSlashes(rel);
    while (!b.empty() && b[b.size() - 1] == '\\') b.erase(b.size() - 1);
    while (!r.empty() && r[0] == '\\') r.erase(0, 1);
    return b + "\\" + r;
}

std::string ToLowerAscii(const std::string& s) {
    std::string out = s;
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(out[i])));
    }
    return out;
}

std::string TrimAscii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

std::string BaseName(const std::string& path) {
    std::string n = NormalizeSlashes(path);
    size_t pos = n.find_last_of('\\');
    if (pos == std::string::npos) return n;
    return n.substr(pos + 1);
}

std::string DirName(const std::string& path) {
    std::string n = NormalizeSlashes(path);
    size_t pos = n.find_last_of('\\');
    if (pos == std::string::npos) return "";
    return n.substr(0, pos);
}

std::string StripExtension(const std::string& filename) {
    std::string base = BaseName(filename);
    size_t dot = base.find_last_of('.');
    if (dot == std::string::npos || dot == 0) return base;
    return base.substr(0, dot);
}

std::string GetExtensionLower(const std::string& filename) {
    std::string base = BaseName(filename);
    size_t dot = base.find_last_of('.');
    if (dot == std::string::npos) return "";
    return ToLowerAscii(base.substr(dot));
}

bool IsIgnorableDotfile(const std::string& name) {
    if (name.empty()) return true;
    if (name == "." || name == "..") return true;
    if (name[0] == '.') return true;
    if (name.size() >= 2 && name[0] == '.' && name[1] == '_') return true;
    std::string low = ToLowerAscii(name);
    if (low == "thumbs.db" || low == "desktop.ini" || low == "__macosx") return true;
    return false;
}

std::string SanitizeFatxName(const std::string& name) {
    std::string clean;
    clean.reserve(name.size());
    for (size_t i = 0; i < name.size(); ++i) {
        unsigned char ch = static_cast<unsigned char>(name[i]);
        if (ch < 32 || ch > 126 || ch == '<' || ch == '>' || ch == ':' ||
            ch == '"' || ch == '/' || ch == '\\' || ch == '|' || ch == '?' || ch == '*') {
            clean.push_back('_');
        } else {
            clean.push_back(static_cast<char>(ch));
        }
    }
    if (clean.size() > 42) {
        std::string ext = GetExtensionLower(clean);
        if (!ext.empty() && ext.size() < 10) {
            size_t stem_max = 42 - ext.size();
            clean = clean.substr(0, stem_max) + ext;
        } else {
            clean = clean.substr(0, 42);
        }
    }
    return clean;
}

std::string FormatSizeHuman(u64 bytes) {
    char buf[64];
    double val = static_cast<double>(bytes);
    const char* units[] = { "B", "KB", "MB", "GB", "TB" };
    int idx = 0;
    while (val >= 1024.0 && idx < 4) {
        val /= 1024.0;
        ++idx;
    }
    if (idx >= 3) {
        _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%.2f %s", val, units[idx]);
    } else if (idx >= 1) {
        _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%.1f %s", val, units[idx]);
    } else {
        _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%llu B", static_cast<unsigned long long>(bytes));
    }
    return std::string(buf);
}

std::string FormatHexU32(u32 value) {
    char buf[16];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%08X", value);
    return std::string(buf);
}

u64 CurrentUnixTimestamp() {
    std::time_t now = std::time(NULL);
    return now > 0 ? static_cast<u64>(now) : 0ULL;
}

bool FileExists(const std::string& path) {
#if defined(_XBOX) || defined(_WIN32)
    std::string norm = NormalizeSlashes(path);
    DWORD attr = GetFileAttributesA(norm.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
#else
    struct stat st;
    return stat(path.c_str(), &st) == 0 && !S_ISDIR(st.st_mode);
#endif
}

bool DirExists(const std::string& path) {
#if defined(_XBOX) || defined(_WIN32)
    std::string norm = NormalizeSlashes(path);
    DWORD attr = GetFileAttributesA(norm.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
#else
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

bool EnsureDir(const std::string& path) {
    std::string norm = NormalizeSlashes(path);
    if (norm.empty()) return false;
    if (DirExists(norm)) return true;

    std::string accum;
    for (size_t i = 0; i < norm.size(); ++i) {
        accum.push_back(norm[i]);
        if (norm[i] == '\\' && accum.size() > 3) {
            std::string sub = accum.substr(0, accum.size() - 1);
            if (!DirExists(sub)) {
#if defined(_XBOX) || defined(_WIN32)
                CreateDirectoryA(sub.c_str(), NULL);
#else
                mkdir(sub.c_str(), 0755);
#endif
            }
        }
    }
#if defined(_XBOX) || defined(_WIN32)
    CreateDirectoryA(norm.c_str(), NULL);
#else
    mkdir(norm.c_str(), 0755);
#endif
    return DirExists(norm);
}

#if defined(_XBOX) || defined(_WIN32)
static u64 FileTimeToUnix(const FILETIME& ft) {
    u64 v = (static_cast<u64>(ft.dwHighDateTime) << 32) | static_cast<u64>(ft.dwLowDateTime);
    const u64 kEpochDiff = 116444736000000000ULL;
    if (v <= kEpochDiff) return 0;
    return (v - kEpochDiff) / 10000000ULL;
}
#endif

bool ListDirectory(const std::string& dir_path, std::vector<DirEntry>& out_entries) {
    out_entries.clear();
#if defined(_XBOX) || defined(_WIN32)
    std::string base = NormalizeSlashes(dir_path);
    if (base.empty()) return false;
    std::string pattern = base;
    if (pattern[pattern.size() - 1] != '\\') pattern.push_back('\\');
    pattern.push_back('*');

    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;

    do {
        std::string name(fd.cFileName);
        if (name == "." || name == "..") continue;
        DirEntry e;
        e.name = name;
        e.full_path = JoinPath(base, name);
        e.is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        e.size_bytes = (static_cast<u64>(fd.nFileSizeHigh) << 32) | static_cast<u64>(fd.nFileSizeLow);
        e.mtime_unix = FileTimeToUnix(fd.ftLastWriteTime);
        out_entries.push_back(e);
    } while (FindNextFileA(h, &fd));

    FindClose(h);
    return true;
#else
    return false;
#endif
}

bool ExtractJsonStringField(const std::string& json_text, const char* key, std::string& out_value) {
    std::string pattern = std::string("\"") + key + "\"";
    size_t pos = json_text.find(pattern);
    if (pos == std::string::npos) return false;
    pos = json_text.find(':', pos + pattern.size());
    if (pos == std::string::npos) return false;
    size_t q1 = json_text.find('"', pos + 1);
    if (q1 == std::string::npos) return false;

    std::string result;
    for (size_t i = q1 + 1; i < json_text.size(); ++i) {
        char c = json_text[i];
        if (c == '\\' && i + 1 < json_text.size()) {
            char next = json_text[++i];
            if (next == '"' || next == '\\' || next == '/') result.push_back(next);
            else if (next == 'n') result.push_back('\n');
            else if (next == 't') result.push_back('\t');
            else result.push_back(next);
        } else if (c == '"') {
            out_value = result;
            return true;
        } else {
            result.push_back(c);
        }
    }
    return false;
}

bool ExtractJsonIntField(const std::string& json_text, const char* key, int& out_value) {
    std::string pattern = std::string("\"") + key + "\"";
    size_t pos = json_text.find(pattern);
    if (pos == std::string::npos) return false;
    pos = json_text.find(':', pos + pattern.size());
    if (pos == std::string::npos) return false;
    size_t start = pos + 1;
    while (start < json_text.size() && std::isspace(static_cast<unsigned char>(json_text[start]))) {
        ++start;
    }
    if (start >= json_text.size()) return false;
    char* endptr = NULL;
    long val = std::strtol(json_text.c_str() + start, &endptr, 10);
    if (endptr == json_text.c_str() + start) return false;
    out_value = static_cast<int>(val);
    return true;
}

bool ExtractJsonBoolField(const std::string& json_text, const char* key, bool& out_value) {
    std::string pattern = std::string("\"") + key + "\"";
    size_t pos = json_text.find(pattern);
    if (pos == std::string::npos) return false;
    pos = json_text.find(':', pos + pattern.size());
    if (pos == std::string::npos) return false;
    size_t start = pos + 1;
    while (start < json_text.size() && std::isspace(static_cast<unsigned char>(json_text[start]))) {
        ++start;
    }
    if (json_text.compare(start, 4, "true") == 0) {
        out_value = true;
        return true;
    }
    if (json_text.compare(start, 5, "false") == 0) {
        out_value = false;
        return true;
    }
    return false;
}

std::string EscapeJsonString(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (static_cast<unsigned char>(c) >= 32) out.push_back(c);
    }
    return out;
}

static void QueryDriveSpace(const std::string& root_path, u64& out_free, u64& out_total) {
    out_free = 0;
    out_total = 0;
#if defined(_XBOX) || defined(_WIN32)
    ULARGE_INTEGER avail, total, free_b;
    avail.QuadPart = 0;
    total.QuadPart = 0;
    free_b.QuadPart = 0;
    if (GetDiskFreeSpaceExA(root_path.c_str(), &avail, &total, &free_b)) {
        out_free = avail.QuadPart;
        out_total = total.QuadPart;
    }
#endif
}

void MountStandardDrives(std::vector<MountedDriveInfo>& out_drives, const std::string& win32_override_root) {
    out_drives.clear();

#ifdef _XBOX
    (void)win32_override_root;
    struct DriveMapping {
        const char* mount;
        const char* device;
    };
    static const DriveMapping kMappings[] = {
        { "Hdd1:",  "\\Device\\Harddisk0\\Partition1" },
        { "HddX:",  "\\Device\\Harddisk0\\Partition2" },
        { "Usb0:",  "\\Device\\Mass0" },
        { "Usb1:",  "\\Device\\Mass1" },
        { "Usb2:",  "\\Device\\Mass2" },
        { "IntMu:", "\\Device\\BuiltInMuSfc" },
    };

    const size_t count = sizeof(kMappings) / sizeof(kMappings[0]);
    for (size_t i = 0; i < count; ++i) {
        MountSymbolicLink(kMappings[i].mount, kMappings[i].device);
        MountedDriveInfo info;
        info.mount_name = kMappings[i].mount;
        info.device_path = kMappings[i].device;
        std::string probe_root = info.mount_name + "\\";
        info.available = DirExists(probe_root);
        info.has_txbm = info.available && FileExists(probe_root + ".txbm");
        if (info.available) {
            QueryDriveSpace(probe_root, info.free_bytes, info.total_bytes);
        }
        out_drives.push_back(info);
    }
#else
    MountedDriveInfo local_preview;
    std::string root = win32_override_root.empty() ? std::string(".") : NormalizeSlashes(win32_override_root);
    local_preview.mount_name = root;
    local_preview.device_path = root;
    local_preview.available = DirExists(root);
    local_preview.has_txbm = local_preview.available && FileExists(JoinPath(root, ".txbm"));
    if (local_preview.available) {
        QueryDriveSpace(root, local_preview.free_bytes, local_preview.total_bytes);
    }
    out_drives.push_back(local_preview);
#endif
}

bool LoadTxbmFromDrives(const std::vector<MountedDriveInfo>& drives, TxbmConfig& out_cfg) {
    out_cfg = TxbmConfig();
    for (size_t i = 0; i < drives.size(); ++i) {
        if (!drives[i].available || !drives[i].has_txbm) continue;
        std::string txbm_path = JoinPath(drives[i].mount_name, ".txbm");
        std::ifstream ifs(txbm_path.c_str(), std::ios::in | std::ios::binary);
        if (!ifs.is_open()) continue;
        std::ostringstream ss;
        ss << ifs.rdbuf();
        std::string text = ss.str();

        int ver = 5;
        if (ExtractJsonIntField(text, "version", ver)) out_cfg.version = ver;
        ExtractJsonStringField(text, "apps_path", out_cfg.apps_path);
        ExtractJsonStringField(text, "dashboard_path", out_cfg.dashboard_path);
        ExtractJsonStringField(text, "default_dashboard", out_cfg.default_dashboard);
        ExtractJsonStringField(text, "assets_cache_path", out_cfg.assets_cache_path);
        ExtractJsonStringField(text, "aurora_path", out_cfg.aurora_path);
        ExtractJsonStringField(text, "salvia_path", out_cfg.salvia_path);
        ExtractJsonStringField(text, "roms_path", out_cfg.roms_path);
        ExtractJsonStringField(text, "xbox360_games_path", out_cfg.xbox360_games_path);
        ExtractJsonStringField(text, "xbox_og_path", out_cfg.xbox_og_path);
        ExtractJsonStringField(text, "content_path", out_cfg.content_path);
        ExtractJsonStringField(text, "homebrew_path", out_cfg.homebrew_path);
        ExtractJsonStringField(text, "downloads_path", out_cfg.downloads_path);

        out_cfg.loaded_from_disk = true;
        out_cfg.source_drive = drives[i].mount_name;
        return true;
    }
    return false;
}

bool LoadDashboardSettings(const std::string& dash_dir, DashboardSettings& out_settings) {
    out_settings = DashboardSettings();
    std::string cfg_path = JoinPath(dash_dir, "dashboard.json");
    std::ifstream ifs(cfg_path.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ostringstream ss;
    ss << ifs.rdbuf();
    std::string text = ss.str();

    ExtractJsonIntField(text, "schema_version", out_settings.schema_version);
    ExtractJsonStringField(text, "theme", out_settings.theme);
    ExtractJsonStringField(text, "default_view", out_settings.default_view);
    ExtractJsonStringField(text, "layout_mode", out_settings.layout_mode);
    ExtractJsonStringField(text, "sort_mode", out_settings.sort_mode);
    ExtractJsonStringField(text, "last_item_id", out_settings.last_item_id);
    ExtractJsonStringField(text, "salvia_handoff_path", out_settings.salvia_handoff_path);
    ExtractJsonBoolField(text, "enabled", out_settings.companion_enabled);
    ExtractJsonStringField(text, "host", out_settings.companion_host);
    ExtractJsonIntField(text, "port", out_settings.companion_port);
    ExtractJsonStringField(text, "pair_token", out_settings.companion_token);
    return true;
}

bool SaveDashboardSettings(const std::string& dash_dir, const DashboardSettings& s) {
    EnsureDir(dash_dir);
    std::string cfg_path = JoinPath(dash_dir, "dashboard.json");
    std::ofstream ofs(cfg_path.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;

    ofs << "{\n";
    ofs << "  \"schema_version\": " << s.schema_version << ",\n";
    ofs << "  \"dashboard_name\": \"360Central\",\n";
    ofs << "  \"theme\": \"" << EscapeJsonString(s.theme) << "\",\n";
    ofs << "  \"default_view\": \"" << EscapeJsonString(s.default_view) << "\",\n";
    ofs << "  \"layout_mode\": \"" << EscapeJsonString(s.layout_mode) << "\",\n";
    ofs << "  \"sort_mode\": \"" << EscapeJsonString(s.sort_mode) << "\",\n";
    ofs << "  \"last_item_id\": \"" << EscapeJsonString(s.last_item_id) << "\",\n";
    ofs << "  \"salvia_handoff_path\": \"" << EscapeJsonString(s.salvia_handoff_path) << "\",\n";
    ofs << "  \"companion\": {\n";
    ofs << "    \"enabled\": " << (s.companion_enabled ? "true" : "false") << ",\n";
    ofs << "    \"host\": \"" << EscapeJsonString(s.companion_host) << "\",\n";
    ofs << "    \"port\": " << s.companion_port << ",\n";
    ofs << "    \"pair_token\": \"" << EscapeJsonString(s.companion_token) << "\"\n";
    ofs << "  }\n";
    ofs << "}\n";
    return ofs.good();
}

static size_t FindMatchingBrace(const std::string& text, size_t open_pos) {
    int depth = 0;
    bool in_str = false;
    for (size_t i = open_pos; i < text.size(); ++i) {
        char c = text[i];
        if (in_str) {
            if (c == '\\' && i + 1 < text.size()) ++i;
            else if (c == '"') in_str = false;
        } else {
            if (c == '"') in_str = true;
            else if (c == '{') ++depth;
            else if (c == '}') {
                --depth;
                if (depth == 0) return i;
            }
        }
    }
    return std::string::npos;
}

static void ExtractJsonStringArray(const std::string& obj_text, const char* key, std::vector<std::string>& out_arr) {
    out_arr.clear();
    std::string pattern = std::string("\"") + key + "\"";
    size_t pos = obj_text.find(pattern);
    if (pos == std::string::npos) return;
    size_t open_b = obj_text.find('[', pos + pattern.size());
    if (open_b == std::string::npos) return;
    size_t close_b = obj_text.find(']', open_b + 1);
    if (close_b == std::string::npos) return;

    size_t cur = open_b + 1;
    while (cur < close_b) {
        size_t q1 = obj_text.find('"', cur);
        if (q1 == std::string::npos || q1 >= close_b) break;
        size_t q2 = obj_text.find('"', q1 + 1);
        if (q2 == std::string::npos || q2 > close_b) break;
        out_arr.push_back(ToLowerAscii(obj_text.substr(q1 + 1, q2 - q1 - 1)));
        cur = q2 + 1;
    }
}

bool LoadConsoleManifest(const std::string& consoles_json_path, std::vector<ConsoleDefinition>& out_consoles) {
    out_consoles.clear();
    std::ifstream ifs(consoles_json_path.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) {
        PopulateFallbackConsoles(out_consoles);
        return false;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    std::string text = ss.str();

    size_t root_key = text.find("\"consoles\"");
    if (root_key == std::string::npos) {
        PopulateFallbackConsoles(out_consoles);
        return false;
    }
    size_t open_root = text.find('{', root_key);
    if (open_root == std::string::npos) {
        PopulateFallbackConsoles(out_consoles);
        return false;
    }
    size_t close_root = FindMatchingBrace(text, open_root);
    if (close_root == std::string::npos) {
        PopulateFallbackConsoles(out_consoles);
        return false;
    }

    size_t cur = open_root + 1;
    while (cur < close_root) {
        // Find next top-level key inside "consoles": { "<key>": { ... } }
        size_t q1 = text.find('"', cur);
        if (q1 == std::string::npos || q1 >= close_root) break;
        size_t q2 = text.find('"', q1 + 1);
        if (q2 == std::string::npos || q2 >= close_root) break;
        std::string key = text.substr(q1 + 1, q2 - q1 - 1);

        size_t obj_open = text.find('{', q2 + 1);
        if (obj_open == std::string::npos || obj_open >= close_root) break;
        size_t obj_close = FindMatchingBrace(text, obj_open);
        if (obj_close == std::string::npos || obj_close > close_root) break;

        std::string block = text.substr(obj_open, obj_close - obj_open + 1);
        ConsoleDefinition def;
        def.key = key;
        ExtractJsonStringField(block, "name", def.name);
        ExtractJsonStringField(block, "folder", def.folder);
        ExtractJsonBoolField(block, "keep_zip_as_rom", def.keep_zip_as_rom);

        std::string group;
        ExtractJsonStringField(block, "group", group);
        std::string salvia_dir;
        if (ExtractJsonStringField(block, "salvia_dir", salvia_dir) && !salvia_dir.empty()) {
            def.is_salvia = true;
            def.roms_subdir = salvia_dir;
        } else if (group == "salvia") {
            def.is_salvia = true;
            def.roms_subdir = def.folder.empty() ? key : def.folder;
        } else {
            std::string roms_sub;
            if (ExtractJsonStringField(block, "roms_subdir", roms_sub) && !roms_sub.empty()) {
                def.is_salvia = true;
                def.roms_subdir = roms_sub;
            } else if (key != "xbox360" && key != "xbox_og") {
                def.is_salvia = true;
                def.roms_subdir = def.folder.empty() ? key : def.folder;
            }
        }

        ExtractJsonStringArray(block, "readable_extensions", def.readable_extensions);
        if (def.readable_extensions.empty()) {
            ExtractJsonStringArray(block, "extensions", def.readable_extensions);
        }

        if (def.name.empty()) def.name = key;
        out_consoles.push_back(def);
        cur = obj_close + 1;
    }

    if (out_consoles.empty()) {
        PopulateFallbackConsoles(out_consoles);
        return false;
    }
    return true;
}

void PopulateFallbackConsoles(std::vector<ConsoleDefinition>& out_consoles) {
    out_consoles.clear();
    struct FallbackRow {
        const char* key;
        const char* name;
        const char* subdir;
        const char* exts;
        bool zip_rom;
    };
    static const FallbackRow kRows[] = {
        { "xbox360",    "Xbox 360",          "",           ".xex,.iso",              false },
        { "xbox_og",    "Original Xbox",     "",           ".xbe,.iso",              false },
        { "nes",        "NES",               "nes",        ".nes,.unf,.fds,.zip",    false },
        { "snes",       "SNES",              "snes",       ".sfc,.smc,.swc,.fig",    false },
        { "n64",        "Nintendo 64",       "n64",        ".z64,.n64,.v64",         false },
        { "gb",         "Game Boy / Color",  "gb",         ".gb,.gbc,.sgb",          false },
        { "gba",        "Game Boy Advance",  "gba",        ".gba",                   false },
        { "megadrive",  "Sega Genesis",      "megadrive",  ".md,.gen,.bin,.smd",     false },
        { "sega_cd",    "Sega CD",           "sega_cd",    ".cue,.chd,.iso",         false },
        { "sega32x",    "Sega 32X",          "sega32x",    ".32x,.bin",              false },
        { "mastersystem","Master System",    "mastersystem",".sms,.sg",              false },
        { "gamegear",   "Game Gear",         "gamegear",   ".gg",                    false },
        { "ps1",        "PlayStation 1",     "ps1",        ".cue,.chd,.pbp,.m3u,.iso",false },
        { "pce",        "PC Engine / TG-16", "pce",        ".pce,.sgx",              false },
        { "pce_cd",     "PC Engine CD",      "pce_cd",     ".cue,.chd",              false },
        { "arcade",     "Arcade (FBNeo)",    "arcade",     ".zip",                   true  },
        { "mame2003",   "MAME 2003-Plus",    "mame2003",   ".zip",                   true  },
        { "neo_geo_cd", "Neo Geo CD",        "neo_geo_cd", ".cue,.chd",              false },
        { "ngp_beetle", "Neo Geo Pocket",    "ngp_beetle", ".ngp,.ngc,.zip",         true  },
        { "atari2600",  "Atari 2600",        "atari2600",  ".a26,.bin",              false },
        { "atari7800",  "Atari 7800",        "atari7800",  ".a78,.bin",              false },
        { "atarilynx",  "Atari Lynx",        "atarilynx",  ".lnx",                   false },
        { "wonderswan", "WonderSwan",        "wonderswan", ".ws,.wsc",               false },
        { "virtualboy", "Virtual Boy",       "virtualboy", ".vb",                    false },
        { "coleco",     "ColecoVision",      "coleco",     ".col,.rom",              false },
        { "dos",        "MS-DOS",            "dos",        ".exe,.com,.bat,.zip",    true  },
        { "prboom",     "Doom (PrBoom)",     "prboom",     ".wad",                   false },
    };

    const size_t n = sizeof(kRows) / sizeof(kRows[0]);
    for (size_t i = 0; i < n; ++i) {
        ConsoleDefinition c;
        c.key = kRows[i].key;
        c.name = kRows[i].name;
        c.folder = kRows[i].subdir;
        c.roms_subdir = kRows[i].subdir;
        c.is_salvia = (kRows[i].subdir[0] != '\0');
        c.keep_zip_as_rom = kRows[i].zip_rom;

        std::string exts(kRows[i].exts);
        size_t start = 0;
        while (start < exts.size()) {
            size_t comma = exts.find(',', start);
            if (comma == std::string::npos) comma = exts.size();
            std::string tok = exts.substr(start, comma - start);
            if (!tok.empty()) c.readable_extensions.push_back(tok);
            start = comma + 1;
        }
        out_consoles.push_back(c);
    }
}

} // namespace c360
