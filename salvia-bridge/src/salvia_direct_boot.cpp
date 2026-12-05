#include "salvia_direct_boot.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include <vector>

#ifdef _XBOX
#include <xtl.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace salvia_bridge {

// Volatile anchor prevents MSVC /OPT:REF & LTCG from discarding the signature string
static volatile const char g_c360_salvia_marker[] = "C360_SALVIA_DIRECT_BOOT_V1";

const char* GetDirectBootSignature() {
    return const_cast<const char*>(g_c360_salvia_marker);
}

namespace {

static std::string ToLower(const std::string& s) {
    std::string out = s;
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(out[i])));
    }
    return out;
}

static std::string NormalizeLocalPath(const std::string& p) {
    std::string out = p;
#if defined(_XBOX) || defined(_WIN32)
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i] == '/') out[i] = '\\';
    }
    while (out.size() > 3 && out[out.size() - 1] == '\\') out.erase(out.size() - 1);
#else
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i] == '\\') out[i] = '/';
    }
    while (out.size() > 1 && out[out.size() - 1] == '/') out.erase(out.size() - 1);
#endif
    return out;
}

static std::string JoinLocalPath(const std::string& base, const std::string& rel) {
    if (base.empty()) return NormalizeLocalPath(rel);
    if (rel.empty()) return NormalizeLocalPath(base);
    std::string b = NormalizeLocalPath(base);
    std::string r = NormalizeLocalPath(rel);
#if defined(_XBOX) || defined(_WIN32)
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    while (!b.empty() && b[b.size() - 1] == sep) b.erase(b.size() - 1);
    while (!r.empty() && r[0] == sep) r.erase(0, 1);
    return b + sep + r;
}

static std::string ParentDir(const std::string& path) {
    std::string n = NormalizeLocalPath(path);
    size_t pos = n.find_last_of("\\/");
    if (pos == std::string::npos) return "";
    return n.substr(0, pos);
}

static bool FileExistsLocal(const std::string& path) {
    std::string n = NormalizeLocalPath(path);
#if defined(_XBOX) || defined(_WIN32)
    DWORD attr = GetFileAttributesA(n.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
#else
    struct stat st;
    return stat(n.c_str(), &st) == 0 && !S_ISDIR(st.st_mode);
#endif
}

static bool DeleteFileLocal(const std::string& path) {
    std::string n = NormalizeLocalPath(path);
    if (!FileExistsLocal(n)) return true;
#if defined(_XBOX) || defined(_WIN32)
    SetFileAttributesA(n.c_str(), FILE_ATTRIBUTE_NORMAL);
    return DeleteFileA(n.c_str()) != 0;
#else
    return std::remove(n.c_str()) == 0;
#endif
}

static bool ReadTextFile(const std::string& path, std::string& out_text) {
    std::string n = NormalizeLocalPath(path);
    std::ifstream ifs(n.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ostringstream ss;
    ss << ifs.rdbuf();
    out_text = ss.str();
    return true;
}

static bool WriteTextFileAtomic(const std::string& path, const std::string& content) {
    std::string n = NormalizeLocalPath(path);
    std::string tmp = n + ".tmp";
    {
        std::ofstream ofs(tmp.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            DeleteFileLocal(tmp);
            return false;
        }
    }
#if defined(_XBOX) || defined(_WIN32)
    if (FileExistsLocal(n)) DeleteFileLocal(n);
    if (MoveFileA(tmp.c_str(), n.c_str()) != 0) return true;
    DeleteFileLocal(tmp);
    std::ofstream fb(n.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
    if (!fb.is_open()) return false;
    fb.write(content.data(), static_cast<std::streamsize>(content.size()));
    return fb.good();
#else
    if (std::rename(tmp.c_str(), n.c_str()) == 0) return true;
    DeleteFileLocal(tmp);
    return false;
#endif
}

static std::string EscapeJson(const std::string& s) {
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

static bool ExtractJsonStr(const std::string& text, const char* key, std::string& out_val) {
    std::string pat = std::string("\"") + key + "\"";
    size_t pos = text.find(pat);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + pat.size());
    if (pos == std::string::npos) return false;
    size_t q1 = text.find('"', pos + 1);
    if (q1 == std::string::npos) return false;

    std::string res;
    for (size_t i = q1 + 1; i < text.size(); ++i) {
        char c = text[i];
        if (c == '\\' && i + 1 < text.size()) {
            char next = text[++i];
            if (next == '"' || next == '\\' || next == '/') res.push_back(next);
            else if (next == 'n') res.push_back('\n');
            else if (next == 't') res.push_back('\t');
            else res.push_back(next);
        } else if (c == '"') {
            out_val = res;
            return true;
        } else {
            res.push_back(c);
        }
    }
    return false;
}

static bool ExtractJsonBool(const std::string& text, const char* key, bool& out_val) {
    std::string pat = std::string("\"") + key + "\"";
    size_t pos = text.find(pat);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + pat.size());
    if (pos == std::string::npos) return false;
    size_t s = pos + 1;
    while (s < text.size() && std::isspace(static_cast<unsigned char>(text[s]))) ++s;
    if (text.compare(s, 4, "true") == 0) { out_val = true; return true; }
    if (text.compare(s, 5, "false") == 0) { out_val = false; return true; }
    return false;
}

static bool ExtractJsonInt(const std::string& text, const char* key, int& out_val) {
    std::string pat = std::string("\"") + key + "\"";
    size_t pos = text.find(pat);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + pat.size());
    if (pos == std::string::npos) return false;
    size_t s = pos + 1;
    while (s < text.size() && std::isspace(static_cast<unsigned char>(text[s]))) ++s;
    if (s >= text.size()) return false;
    char* endp = NULL;
    long v = std::strtol(text.c_str() + s, &endp, 10);
    if (endp == text.c_str() + s) return false;
    out_val = static_cast<int>(v);
    return true;
}

static unsigned long long NowUnix() {
    std::time_t t = std::time(NULL);
    return t > 0 ? static_cast<unsigned long long>(t) : 0ULL;
}

static bool ParseHandoff(const std::string& json_text, DirectBootSession& out_session, bool& out_auto_consume) {
    out_session = DirectBootSession();
    out_auto_consume = true;

    int ver = kDirectBootVersion;
    if (ExtractJsonInt(json_text, "version", ver)) out_session.version = ver;
    ExtractJsonStr(json_text, "console_key", out_session.console_key);
    ExtractJsonStr(json_text, "salvia_folder", out_session.salvia_folder);
    std::string explicit_core;
    ExtractJsonStr(json_text, "core", explicit_core);
    ExtractJsonStr(json_text, "rom_path", out_session.rom_path);
    ExtractJsonStr(json_text, "return_xex", out_session.return_xex);
    ExtractJsonStr(json_text, "return_item_id", out_session.return_item_id);
    ExtractJsonBool(json_text, "auto_resume_state", out_session.auto_resume_state);
    ExtractJsonBool(json_text, "auto_consume", out_auto_consume);

    if (out_session.rom_path.empty()) return false;
    out_session.resolved_core = ResolveCoreId(explicit_core, out_session.console_key, out_session.salvia_folder);
    out_session.started_unix = NowUnix();
    out_session.active = true;
    return true;
}

} // namespace

std::string ResolveCoreId(
    const std::string& explicit_core,
    const std::string& console_key,
    const std::string& salvia_folder
) {
    if (!explicit_core.empty()) return explicit_core;

    struct CoreRow {
        const char* alias;
        const char* core;
    };
    static const CoreRow kTable[] = {
        { "3do",             "opera_libretro" },
        { "amiga500",        "puae_libretro" },
        { "amiga1200",       "puae_libretro" },
        { "amigacd32",       "puae_libretro" },
        { "atari800",        "atari800_libretro" },
        { "atari2600",       "stella2014_libretro" },
        { "atari5200",       "atari800_libretro" },
        { "atarilynx",       "handy_libretro" },
        { "c64",             "vice_x64_libretro" },
        { "cannonball",      "cannonball_libretro" },
        { "dos",             "dosbox_pure_libretro" },
        { "arcade",          "fbneo_libretro" },
        { "fbneo",           "fbneo_libretro" },
        { "neo_geo_cd",      "fbneo_libretro" },
        { "fbneo/neocd",     "fbneo_libretro" },
        { "fbneo_megadrive", "fbneo_libretro" },
        { "fbneo/megadrive", "fbneo_libretro" },
        { "gb",              "gambatte_libretro" },
        { "gba",             "vba_next_libretro" },
        { "megadrive",       "genesis_plus_gx_libretro" },
        { "genesis",         "genesis_plus_gx_libretro" },
        { "gamegear",        "genesis_plus_gx_libretro" },
        { "gg",              "genesis_plus_gx_libretro" },
        { "mame2003",        "mame2003_plus_libretro" },
        { "mame2003/roms",   "mame2003_plus_libretro" },
        { "sega_cd",         "genesis_plus_gx_libretro" },
        { "megacd",          "genesis_plus_gx_libretro" },
        { "msx",             "fbneo_libretro" },
        { "msx2",            "bluemsx_libretro" },
        { "n64",             "mupen64plus_next_libretro" },
        { "nes",             "fceumm_libretro" },
        { "ngp",             "fbneo_libretro" },
        { "ngp_beetle",      "mednafen_ngp_libretro" },
        { "ngp-beetle",      "mednafen_ngp_libretro" },
        { "pce",             "mednafen_pce_fast_libretro" },
        { "pce_cd",          "mednafen_pce_fast_libretro" },
        { "pcecd",           "mednafen_pce_fast_libretro" },
        { "pcfx",            "mednafen_supergrafx_libretro" },
        { "prboom",          "prboom_libretro" },
        { "ps1",             "pcsx_rearmed_libretro" },
        { "psx",             "pcsx_rearmed_libretro" },
        { "quake",           "tyrquake_libretro" },
        { "scummvm",         "scummvm_libretro" },
        { "sega32x",         "picodrive_libretro" },
        { "mastersystem",    "genesis_plus_gx_libretro" },
        { "sms",             "genesis_plus_gx_libretro" },
        { "snes",            "snes9x_libretro" },
        { "spectrum",        "fbneo_libretro" },
        { "virtualboy",      "mednafen_vb_libretro" },
        { "wonderswan",      "mednafen_wswan_libretro" },
        { "x68000",          "px68k_libretro" },
    };

    const std::string key_lo = ToLower(console_key);
    const std::string dir_lo = ToLower(salvia_folder);
    const size_t n = sizeof(kTable) / sizeof(kTable[0]);
    for (size_t i = 0; i < n; ++i) {
        if (!key_lo.empty() && key_lo == kTable[i].alias) return std::string(kTable[i].core);
    }
    for (size_t i = 0; i < n; ++i) {
        if (!dir_lo.empty() && dir_lo == kTable[i].alias) return std::string(kTable[i].core);
    }
    return "";
}

bool EnsureBridgeManifest(const std::string& salvia_root_dir) {
    if (salvia_root_dir.empty()) return false;
    std::string manifest_path = JoinLocalPath(salvia_root_dir, "salvia_bridge.json");
    if (FileExistsLocal(manifest_path)) return true;

    std::ostringstream ss;
    ss << "{\n";
    ss << "  \"direct_boot\": true,\n";
    ss << "  \"bridge_version\": " << kDirectBootVersion << ",\n";
    ss << "  \"protocol\": \"salvia_handoff_v1\",\n";
    ss << "  \"signature\": \"" << GetDirectBootSignature() << "\"\n";
    ss << "}\n";
    return WriteTextFileAtomic(manifest_path, ss.str());
}

bool TryConsumeDirectBootHandoff(
    const std::string& salvia_root_dir,
    DirectBootSession& out_session
) {
    out_session = DirectBootSession();
    // Keep signature referenced on every boot
    (void)GetDirectBootSignature();

    if (!salvia_root_dir.empty()) {
        EnsureBridgeManifest(salvia_root_dir);
    }

    // Build ordered candidate paths for salvia_handoff.json
    std::vector<std::string> candidates;
    if (!salvia_root_dir.empty()) {
        candidates.push_back(JoinLocalPath(salvia_root_dir, "salvia_handoff.json"));
    }
#ifdef _XBOX
    candidates.push_back("game:\\salvia_handoff.json");
    candidates.push_back("Usb0:\\Apps\\Salvia\\salvia_handoff.json");
    candidates.push_back("Hdd1:\\Apps\\Salvia\\salvia_handoff.json");
    candidates.push_back("Usb1:\\Apps\\Salvia\\salvia_handoff.json");
#endif

    for (size_t i = 0; i < candidates.size(); ++i) {
        if (!FileExistsLocal(candidates[i])) continue;

        std::string json_text;
        bool read_ok = ReadTextFile(candidates[i], json_text);

        // CRITICAL CRASH-LOOP SAFEGUARD:
        // Parse auto_consume flag (defaults to true) and delete salvia_handoff.json IMMEDIATELY
        // BEFORE loading any libretro core or ROM. Even if the core hard-crashes the console,
        // rebooting can NEVER enter an infinite boot loop.
        bool auto_consume = true;
        if (read_ok) {
            ExtractJsonBool(json_text, "auto_consume", auto_consume);
        }
        if (auto_consume) {
            DeleteFileLocal(candidates[i]);
        }

        if (read_ok && ParseHandoff(json_text, out_session, auto_consume)) {
            return true;
        }
    }

#ifdef _XBOX
    // Secondary zero-disk fallback: read compact handoff payload from XGetLaunchData
    DWORD ld_size = 0;
    if (XGetLaunchDataSize(&ld_size) == ERROR_SUCCESS && ld_size > 0 && ld_size <= 2048) {
        std::vector<char> buf(ld_size + 1, '\0');
        if (XGetLaunchData(&buf[0], ld_size) == ERROR_SUCCESS) {
            std::string json_text(&buf[0], ld_size);
            bool auto_consume = true;
            if (ParseHandoff(json_text, out_session, auto_consume)) {
                return true;
            }
        }
    }
#endif

    return false;
}

bool ReturnToCallerDashboard(
    const DirectBootSession& session,
    const char* exit_reason,
    bool dry_run
) {
    if (!session.active || session.return_xex.empty()) {
        return false;
    }

    unsigned long long now = NowUnix();
    unsigned long long elapsed = (now >= session.started_unix && session.started_unix > 0)
        ? (now - session.started_unix)
        : 0ULL;

    const char* reason = (exit_reason && exit_reason[0] != '\0') ? exit_reason : "user_quit";

    std::ostringstream ss;
    ss << "{\n";
    ss << "  \"version\": 1,\n";
    ss << "  \"return_item_id\": \"" << EscapeJson(session.return_item_id) << "\",\n";
    ss << "  \"console_key\": \"" << EscapeJson(session.console_key) << "\",\n";
    ss << "  \"rom_path\": \"" << EscapeJson(session.rom_path) << "\",\n";
    ss << "  \"exit_reason\": \"" << EscapeJson(reason) << "\",\n";
    ss << "  \"play_seconds\": " << elapsed << ",\n";
    ss << "  \"direct_boot_version\": " << kDirectBootVersion << ",\n";
    ss << "  \"returned_unix\": " << now << "\n";
    ss << "}\n";
    std::string return_json = ss.str();

    std::string dash_dir = ParentDir(session.return_xex);
    if (!dash_dir.empty()) {
        std::string return_file = JoinLocalPath(dash_dir, "salvia_return.json");
        WriteTextFileAtomic(return_file, return_json);
    }

#ifdef _XBOX
    if (!dry_run) {
        if (return_json.size() < 1024) {
            XSetLaunchData(return_json.c_str(), static_cast<DWORD>(return_json.size()));
        }
        XLaunchNewImage(session.return_xex.c_str(), 0);
    }
#else
    (void)dry_run;
#endif
    return true;
}

} // namespace salvia_bridge
