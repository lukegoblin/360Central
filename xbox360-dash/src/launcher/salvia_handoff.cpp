#include "salvia_handoff.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

#ifdef _XBOX
#include <xtl.h>
#elif defined(__XSDK__)
#include "xsdk/xam.h"
#endif

namespace c360 {

SalviaBackendInfo::SalviaBackendInfo()
    : status(SALVIA_STATUS_MISSING),
      bridge_version(0),
      has_bridge_manifest(false),
      has_binary_marker(false),
      has_native_cores(false),
      stale_handoff_detected(false),
      status_label("Salvia Missing"),
      status_detail("Install Salvia 360 via Drive Builder to play retro ROMs.") {}

SalviaHandoffPayload::SalviaHandoffPayload()
    : version(kSalviaHandoffVersion),
      auto_resume_state(false),
      auto_consume(true),
      created_unix(0) {}

SalviaReturnState::SalviaReturnState()
    : valid(false),
      play_seconds(0),
      direct_boot_version(0),
      returned_unix(0) {}

const char* SalviaStatusToString(SalviaBackendStatus status) {
    switch (status) {
        case SALVIA_STATUS_DIRECT_BOOT:     return "Direct-Boot Ready";
        case SALVIA_STATUS_STOCK_UNPATCHED: return "Stock Salvia (Menu Mode)";
        case SALVIA_STATUS_MISSING:
        default:                            return "Not Installed";
    }
}

std::string ResolveSalviaCoreForConsole(
    const std::string& console_key,
    const std::vector<ConsoleDefinition>& consoles
) {
    std::string target = ToLowerAscii(console_key);
    for (size_t i = 0; i < consoles.size(); ++i) {
        if (ToLowerAscii(consoles[i].key) == target && !consoles[i].salvia_core.empty()) {
            return consoles[i].salvia_core;
        }
    }

    // Built-in fallback table covering all 40 Salvia 360 systems
    struct CoreEntry {
        const char* key;
        const char* core;
    };
    static const CoreEntry kCores[] = {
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
        { "neo_geo_cd",      "fbneo_libretro" },
        { "fbneo_megadrive", "fbneo_libretro" },
        { "gb",              "gambatte_libretro" },
        { "gba",             "vba_next_libretro" },
        { "megadrive",       "genesis_plus_gx_libretro" },
        { "gamegear",        "genesis_plus_gx_libretro" },
        { "mame2003",        "mame2003_plus_libretro" },
        { "sega_cd",         "genesis_plus_gx_libretro" },
        { "msx",             "fbneo_libretro" },
        { "msx2",            "bluemsx_libretro" },
        { "n64",             "xbox64_libretro" },
        { "nes",             "fceumm_libretro" },
        { "ngp",             "fbneo_libretro" },
        { "ngp_beetle",      "mednafen_ngp_libretro" },
        { "pce",             "mednafen_pce_fast_libretro" },
        { "pce_cd",          "mednafen_pce_fast_libretro" },
        { "pcfx",            "mednafen_supergrafx_libretro" },
        { "prboom",          "prboom_libretro" },
        { "ps1",             "pcsx_rearmed_libretro" },
        { "quake",           "tyrquake_libretro" },
        { "scummvm",         "scummvm_libretro" },
        { "sega32x",         "picodrive_libretro" },
        { "mastersystem",    "genesis_plus_gx_libretro" },
        { "snes",            "snes9x_libretro" },
        { "spectrum",        "fbneo_libretro" },
        { "virtualboy",      "mednafen_vb_libretro" },
        { "wonderswan",      "mednafen_wswan_libretro" },
        { "x68000",          "px68k_libretro" },
    };

    const size_t n = sizeof(kCores) / sizeof(kCores[0]);
    for (size_t i = 0; i < n; ++i) {
        if (target == kCores[i].key) {
            return std::string(kCores[i].core);
        }
    }
    return "";
}

std::string ResolveSalviaFolderForConsole(
    const std::string& console_key,
    const std::vector<ConsoleDefinition>& consoles
) {
    std::string target = ToLowerAscii(console_key);
    for (size_t i = 0; i < consoles.size(); ++i) {
        if (ToLowerAscii(consoles[i].key) == target) {
            if (!consoles[i].roms_subdir.empty()) return consoles[i].roms_subdir;
            if (!consoles[i].folder.empty()) return consoles[i].folder;
        }
    }
    return console_key;
}

static std::string ResolveExistingSalviaXex(const std::string& salvia_dir, const std::string& xex_name) {
    if (salvia_dir.empty() || xex_name.empty()) return "";
    std::string trimmed = TrimAscii(xex_name);
    if (trimmed.empty()) return "";
    std::string exact = JoinPath(salvia_dir, trimmed);
    if (FileExists(exact)) return exact;
    std::string lower = JoinPath(salvia_dir, ToLowerAscii(trimmed));
    if (lower != exact && FileExists(lower)) return lower;
    return "";
}

static std::string PickFirstExistingFromSemicolonList(const std::string& salvia_dir, const std::string& list_str) {
    size_t pos = 0;
    while (pos < list_str.size()) {
        size_t semi = list_str.find(';', pos);
        std::string tok = (semi == std::string::npos) ? list_str.substr(pos) : list_str.substr(pos, semi - pos);
        std::string found = ResolveExistingSalviaXex(salvia_dir, tok);
        if (!found.empty()) return found;
        if (semi == std::string::npos) break;
        pos = semi + 1;
    }
    return "";
}

static std::string ReadExecutableFromSalviaCfg(const std::string& cfg_path) {
    std::ifstream ifs(cfg_path.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return "";
    std::string line;
    while (std::getline(ifs, line)) {
        std::string t = TrimAscii(line);
        if (t.empty() || t[0] == '#' || t[0] == ';') continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = ToLowerAscii(TrimAscii(t.substr(0, eq)));
        if (key == "executable") {
            return TrimAscii(t.substr(eq + 1));
        }
    }
    return "";
}

std::string ResolveSalviaCoreXexForConsole(
    const std::string& salvia_dir,
    const std::string& console_key,
    const std::vector<ConsoleDefinition>& consoles
) {
    if (salvia_dir.empty()) return "";

    struct SalviaCoreMap {
        const char* key;
        const char* cfg_name;
        const char* default_xexs; // Semicolon-separated preference order from Salvia-360 v1.1.2
    };
    static const SalviaCoreMap kMap[] = {
        { "n64",             "n64.cfg",        "xbox64.xex" },
        { "snes",            "snes.cfg",       "Snes9x2010.xex;Snes9x.xex" },
        { "nes",             "nes.cfg",        "Nestopia.xex" },
        { "ps1",             "psx.cfg",        "pcsxr-360.xex" },
        { "gba",             "gba.cfg",        "vba-next.xex;mgba.xex" },
        { "gb",              "gameboy.cfg",    "Gambatte.xex" },
        { "megadrive",       "genesis.cfg",    "Genesis-Plus-GX.xex;picodrive.xex" },
        { "sega_cd",         "megacd.cfg",     "Genesis-Plus-GX.xex;picodrive.xex" },
        { "sega32x",         "32x.cfg",        "picodrive.xex" },
        { "mastersystem",    "master.cfg",     "Genesis-Plus-GX.xex;picodrive.xex" },
        { "gamegear",        "gamegear.cfg",   "Genesis-Plus-GX.xex" },
        { "arcade",          "fbn.cfg",        "fbneo.xex;fbanext.xex" },
        { "neo_geo_cd",      "fbn.cfg",        "fbneo.xex;fbanext.xex" },
        { "fbneo_megadrive", "fbn.cfg",        "fbneo.xex;fbanext.xex" },
        { "mame2003",        "mame.cfg",       "mame-2003-plus.xex" },
        { "3do",             "3do.cfg",        "3dox.xex" },
        { "amiga500",        "amiga500.cfg",   "puae2021.xex;puae.xex" },
        { "amiga1200",       "amiga1200.cfg",  "puae2021.xex;puae.xex" },
        { "amigacd32",       "amigacd32.cfg",  "puae2021.xex;puae.xex" },
        { "atari2600",       "atari2600.cfg",  "stella2014.xex" },
        { "atari5200",       "atari5200.cfg",  "atari-800.xex" },
        { "atari800",        "atari800.cfg",   "atari-800.xex" },
        { "atarilynx",       "lynx.cfg",       "beetle-lynx.xex" },
        { "c64",             "c64.cfg",        "frodo-c64_sc.xex;frodo-c64.xex" },
        { "cannonball",      "cannonball.cfg", "cannonball.xex" },
        { "dos",             "dos.cfg",        "dosbox-pure.xex" },
        { "msx",             "msx.cfg",        "fbneo.xex" },
        { "msx2",            "msx2.cfg",       "blueMSX.xex" },
        { "ngp",             "ngp.cfg",        "fbneo.xex" },
        { "ngp_beetle",      "ngp-beetle.cfg", "beetle-ngp.xex" },
        { "pce",             "pce.cfg",        "beetle-pce-fast.xex;beetle-pce.xex" },
        { "pce_cd",          "pcecd.cfg",      "beetle-pce-fast.xex;beetle-pce.xex" },
        { "pcfx",            "pcfx.cfg",       "beetle-pce-fx.xex" },
        { "prboom",          "prboom.cfg",     "prboom.xex" },
        { "quake",           "quake.cfg",      "tyrquake.xex" },
        { "scummvm",         "scummvm.cfg",    "scummvm.xex" },
        { "spectrum",        "spectrum.cfg",   "fbneo.xex" },
        { "virtualboy",      "virtualboy.cfg", "beetle-vb.xex" },
        { "wonderswan",      "wonderswan.cfg", "beetle-wswan.xex" },
        { "x68000",          "x68k.cfg",       "px68k.xex" },
    };

    std::string ck = ToLowerAscii(console_key);
    std::string cfg_dir = JoinPath(salvia_dir, "config");
    const size_t n = sizeof(kMap) / sizeof(kMap[0]);
    for (size_t i = 0; i < n; ++i) {
        if (ck == kMap[i].key) {
            // 1. Honor Salvia's own config/<emu>.cfg executable= order (respects user core preference)
            std::string cfg_path = JoinPath(cfg_dir, kMap[i].cfg_name);
            if (FileExists(cfg_path)) {
                std::string exe_list = ReadExecutableFromSalviaCfg(cfg_path);
                if (!exe_list.empty()) {
                    std::string found = PickFirstExistingFromSemicolonList(salvia_dir, exe_list);
                    if (!found.empty()) return found;
                }
            }
            // 2. Fall back to known Salvia-360 v1.1.2 core .xex names
            std::string found = PickFirstExistingFromSemicolonList(salvia_dir, kMap[i].default_xexs);
            if (!found.empty()) return found;
            break;
        }
    }

    // 3. Generic probe: check Apps/Salvia/config/<console_key>.cfg or <roms_subdir>.cfg
    std::string folder = ResolveSalviaFolderForConsole(console_key, consoles);
    std::string cand_cfgs[2] = { ck + ".cfg", ToLowerAscii(folder) + ".cfg" };
    for (int c = 0; c < 2; ++c) {
        std::string cfg_path = JoinPath(cfg_dir, cand_cfgs[c]);
        if (FileExists(cfg_path)) {
            std::string exe_list = ReadExecutableFromSalviaCfg(cfg_path);
            if (!exe_list.empty()) {
                std::string found = PickFirstExistingFromSemicolonList(salvia_dir, exe_list);
                if (!found.empty()) return found;
            }
        }
    }

    return "";
}

std::string FormatRomPathForSalvia(
    const std::string& rom_path,
    const std::string& salvia_dir
) {
    std::string rom_win = NormalizeXboxSlashes(rom_path);
    std::string sdir_win = NormalizeXboxSlashes(salvia_dir);
    while (!sdir_win.empty() && sdir_win[sdir_win.size() - 1] == '\\') {
        sdir_win.erase(sdir_win.size() - 1);
    }

    // Best & universal path on Xbox 360: if the ROM is inside Apps\Salvia\, use "game:\..."
    // because the Xbox 360 kernel always maps game: to the launched core .xex's folder.
    if (!sdir_win.empty()) {
        std::string rom_lo = ToLowerAscii(rom_win);
        std::string sdir_lo = ToLowerAscii(sdir_win) + "\\";
        if (rom_lo.size() > sdir_lo.size() && rom_lo.compare(0, sdir_lo.size(), sdir_lo) == 0) {
            return "game:\\" + rom_win.substr(sdir_lo.size());
        }
    }

    // Salvia's Launcher::initDrives() mounts "Hdd:" (not "Hdd1:"), "Usb0:", "Usb1:", "Usb2:".
    std::string rom_lo = ToLowerAscii(rom_win);
    if (rom_lo.compare(0, 5, "hdd1:") == 0) {
        return "Hdd:" + rom_win.substr(5);
    }
    return rom_win;
}

static bool HasNativeSalviaCoreXexes(const std::string& salvia_dir) {
    static const char* kProbeCores[] = {
        "xbox64.xex",
        "Snes9x2010.xex",
        "Snes9x.xex",
        "Nestopia.xex",
        "pcsxr-360.xex",
        "Genesis-Plus-GX.xex",
        "vba-next.xex",
        "mgba.xex",
        "Gambatte.xex",
        "fbneo.xex",
        "mame-2003-plus.xex",
        "picodrive.xex"
    };
    const size_t n = sizeof(kProbeCores) / sizeof(kProbeCores[0]);
    for (size_t i = 0; i < n; ++i) {
        if (!ResolveExistingSalviaXex(salvia_dir, kProbeCores[i]).empty()) {
            return true;
        }
    }
    return false;
}

bool ScanFileForAsciiMarker(
    const std::string& file_path,
    const char* marker,
    size_t max_scan_bytes
) {
    if (!marker || marker[0] == '\0') return false;
    const size_t marker_len = std::strlen(marker);
    std::ifstream ifs(file_path.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;

    const size_t kChunk = 65536;
    std::vector<char> buf(kChunk + marker_len);
    size_t carry = 0;
    size_t total_read = 0;

    while (ifs.good() && total_read < max_scan_bytes) {
        size_t want = kChunk;
        if (total_read + want > max_scan_bytes) {
            want = max_scan_bytes - total_read;
        }
        ifs.read(&buf[carry], static_cast<std::streamsize>(want));
        std::streamsize got = ifs.gcount();
        if (got <= 0) break;

        size_t valid = carry + static_cast<size_t>(got);
        total_read += static_cast<size_t>(got);

        if (valid >= marker_len) {
            for (size_t i = 0; i + marker_len <= valid; ++i) {
                if (buf[i] == marker[0] && std::memcmp(&buf[i], marker, marker_len) == 0) {
                    return true;
                }
            }
            carry = marker_len - 1;
            std::memmove(&buf[0], &buf[valid - carry], carry);
        } else {
            carry = valid;
        }
    }
    return false;
}

static std::string FindSalviaXexInDir(const std::string& salvia_dir) {
    static const char* kCandidates[] = {
        "Salvia.xex",
        "salvia.xex",
        "default.xex",
        "Default.xex"
    };
    for (size_t i = 0; i < 4; ++i) {
        std::string cand = JoinPath(salvia_dir, kCandidates[i]);
        if (FileExists(cand)) return cand;
    }
    return "";
}

SalviaBackendInfo DetectSalviaBackend(
    const std::vector<MountedDriveInfo>& drives,
    const TxbmConfig& txbm,
    const std::string& preferred_drive
) {
    SalviaBackendInfo info;

    // Build ordered candidate drive roots: preferred_drive -> txbm.source_drive -> all mounted drives
    std::vector<std::string> candidate_roots;
    if (!preferred_drive.empty()) candidate_roots.push_back(preferred_drive);
    if (!txbm.source_drive.empty() && txbm.source_drive != preferred_drive) {
        candidate_roots.push_back(txbm.source_drive);
    }
    for (size_t i = 0; i < drives.size(); ++i) {
        if (!drives[i].available) continue;
        if (ToLowerAscii(drives[i].mount_name) == "hddx:") continue;
        bool seen = false;
        for (size_t j = 0; j < candidate_roots.size(); ++j) {
            if (candidate_roots[j] == drives[i].mount_name) {
                seen = true;
                break;
            }
        }
        if (!seen) candidate_roots.push_back(drives[i].mount_name);
    }

    for (size_t i = 0; i < candidate_roots.size(); ++i) {
        std::string sdir = JoinPath(candidate_roots[i], txbm.salvia_path);
        std::string sxex = FindSalviaXexInDir(sdir);
        bool has_cores = DirExists(sdir) && HasNativeSalviaCoreXexes(sdir);
        if (sxex.empty() && !has_cores) continue;

        info.salvia_drive = candidate_roots[i];
        info.salvia_dir = sdir;
        info.salvia_xex_path = sxex;
        info.has_native_cores = has_cores;

        // 1. Check Apps/Salvia/salvia_bridge.json manifest
        bool manifest_direct_boot = false;
        bool manifest_has_flag = false;
        std::string manifest_path = JoinPath(sdir, kSalviaBridgeManifest);
        if (FileExists(manifest_path)) {
            std::ifstream ifs(manifest_path.c_str(), std::ios::in | std::ios::binary);
            if (ifs.is_open()) {
                std::ostringstream ss;
                ss << ifs.rdbuf();
                std::string text = ss.str();
                info.has_bridge_manifest = true;
                if (ExtractJsonBoolField(text, "direct_boot", manifest_direct_boot)) {
                    manifest_has_flag = true;
                }
                int bver = 1;
                if (ExtractJsonIntField(text, "bridge_version", bver)) {
                    info.bridge_version = bver;
                } else if (manifest_direct_boot) {
                    info.bridge_version = 1;
                }
            }
        }

        // 2. Binary capability marker probe inside Salvia.xex (optional custom bridge build)
        if (!sxex.empty()) {
            info.has_binary_marker = ScanFileForAsciiMarker(sxex, kSalviaDirectBootMarker);
        }

        if (info.has_native_cores || info.has_binary_marker || (manifest_has_flag && manifest_direct_boot)) {
            info.status = SALVIA_STATUS_DIRECT_BOOT;
            if (info.bridge_version <= 0) info.bridge_version = info.has_native_cores ? 2 : 1;
            info.status_label = "Direct-Boot Ready";
            info.status_detail = info.has_native_cores
                ? "Native Salvia 360 per-core direct-boot active (zero-menu ROM launch)."
                : "Zero-menu ROM handoff & auto-return to 360Central active.";
        } else {
            info.status = SALVIA_STATUS_STOCK_UNPATCHED;
            info.status_label = "Stock Salvia (Menu Mode)";
            info.status_detail =
                "Core .xex files not detected in Apps/Salvia/. Install full Salvia 360 in Drive Builder for 1-click ROM boot.";
        }
        return info;
    }

    // No Salvia.xex found on any mounted drive; still fill expected directory path
    if (!candidate_roots.empty()) {
        info.salvia_drive = candidate_roots[0];
        info.salvia_dir = JoinPath(candidate_roots[0], txbm.salvia_path);
        info.salvia_xex_path = JoinPath(info.salvia_dir, "Salvia.xex");
    }
    info.status = SALVIA_STATUS_MISSING;
    info.status_label = "Salvia Missing";
    info.status_detail = "Salvia.xex not found. Install Salvia 360 via 360Central Drive Builder.";
    return info;
}

std::string SerializeSalviaHandoffJson(const SalviaHandoffPayload& payload) {
    std::ostringstream ofs;
    ofs << "{\n";
    ofs << "  \"version\": " << payload.version << ",\n";
    ofs << "  \"console_key\": \"" << EscapeJsonString(payload.console_key) << "\",\n";
    ofs << "  \"salvia_folder\": \"" << EscapeJsonString(payload.salvia_folder) << "\",\n";
    ofs << "  \"core\": \"" << EscapeJsonString(payload.core) << "\",\n";
    ofs << "  \"rom_path\": \"" << EscapeJsonString(NormalizeXboxSlashes(payload.rom_path)) << "\",\n";
    ofs << "  \"return_xex\": \"" << EscapeJsonString(NormalizeXboxSlashes(payload.return_xex)) << "\",\n";
    ofs << "  \"return_item_id\": \"" << EscapeJsonString(payload.return_item_id) << "\",\n";
    ofs << "  \"auto_resume_state\": " << (payload.auto_resume_state ? "true" : "false") << ",\n";
    ofs << "  \"auto_consume\": " << (payload.auto_consume ? "true" : "false") << ",\n";
    ofs << "  \"created_unix\": " << static_cast<unsigned long long>(payload.created_unix) << ",\n";
    ofs << "  \"timestamp_utc\": " << static_cast<unsigned long long>(payload.created_unix) << "\n";
    ofs << "}\n";
    return ofs.str();
}

bool ParseSalviaHandoffJson(const std::string& json_text, SalviaHandoffPayload& out_payload) {
    out_payload = SalviaHandoffPayload();
    int ver = 1;
    if (ExtractJsonIntField(json_text, "version", ver)) out_payload.version = ver;
    ExtractJsonStringField(json_text, "console_key", out_payload.console_key);
    ExtractJsonStringField(json_text, "salvia_folder", out_payload.salvia_folder);
    ExtractJsonStringField(json_text, "core", out_payload.core);
    ExtractJsonStringField(json_text, "rom_path", out_payload.rom_path);
    ExtractJsonStringField(json_text, "return_xex", out_payload.return_xex);
    ExtractJsonStringField(json_text, "return_item_id", out_payload.return_item_id);
    ExtractJsonBoolField(json_text, "auto_resume_state", out_payload.auto_resume_state);
    ExtractJsonBoolField(json_text, "auto_consume", out_payload.auto_consume);
    if (!ExtractJsonU64Field(json_text, "created_unix", out_payload.created_unix)) {
        ExtractJsonU64Field(json_text, "timestamp_utc", out_payload.created_unix);
    }
    return !out_payload.rom_path.empty() && !out_payload.console_key.empty();
}

bool WriteSalviaHandoff(
    const LibraryItem& rom_item,
    const TxbmConfig& txbm,
    const std::vector<ConsoleDefinition>& consoles,
    const SalviaBackendInfo& backend,
    const std::string& return_xex_path,
    bool auto_resume_state,
    SalviaHandoffPayload& out_payload,
    std::string& out_handoff_path
) {
    std::string salvia_dir = backend.salvia_dir;
    if (salvia_dir.empty()) {
        std::string base_drive = rom_item.drive_root.empty() ? txbm.source_drive : rom_item.drive_root;
        salvia_dir = JoinPath(base_drive, txbm.salvia_path);
    }
    EnsureDir(salvia_dir);

    out_payload = SalviaHandoffPayload();
    out_payload.version = kSalviaHandoffVersion;
    out_payload.console_key = rom_item.console_key;
    out_payload.salvia_folder = ResolveSalviaFolderForConsole(rom_item.console_key, consoles);
    out_payload.core = ResolveSalviaCoreForConsole(rom_item.console_key, consoles);
    out_payload.rom_path = NormalizeXboxSlashes(rom_item.launch_path);
    out_payload.return_xex = NormalizeXboxSlashes(return_xex_path);
    out_payload.return_item_id = rom_item.id;
    out_payload.auto_resume_state = auto_resume_state;
    out_payload.auto_consume = true;
    out_payload.created_unix = CurrentUnixTimestamp();

    out_handoff_path = JoinPath(salvia_dir, kSalviaHandoffFilename);
    std::string json_content = SerializeSalviaHandoffJson(out_payload);
    if (!AtomicWriteTextFile(out_handoff_path, json_content)) {
        return false;
    }

#ifdef _XBOX
    // Secondary fast-path: attach compact launch data so patched Salvia can also read via XGetLaunchData
    // if game:\ mapping differs from Usb0:/Hdd1:.
    const size_t max_ld = 1024;
    if (json_content.size() < max_ld) {
        XSetLaunchData(json_content.c_str(), static_cast<DWORD>(json_content.size()));
    }
#endif
    return true;
}

bool CleanupStaleSalviaHandoff(
    const std::string& salvia_dir,
    std::string& out_stale_item_id
) {
    out_stale_item_id.clear();
    if (salvia_dir.empty()) return false;

    std::string handoff_path = JoinPath(salvia_dir, kSalviaHandoffFilename);
    if (!FileExists(handoff_path)) return false;

    std::ifstream ifs(handoff_path.c_str(), std::ios::in | std::ios::binary);
    if (ifs.is_open()) {
        std::ostringstream ss;
        ss << ifs.rdbuf();
        SalviaHandoffPayload stale;
        if (ParseSalviaHandoffJson(ss.str(), stale)) {
            out_stale_item_id = stale.return_item_id;
        }
        ifs.close();
    }

    // Delete immediately so a stale handoff file can never trigger an unexpected launch later
    DeleteFilePath(handoff_path);
    return true;
}

static bool ParseSalviaReturnJson(const std::string& json_text, SalviaReturnState& out_state) {
    out_state = SalviaReturnState();
    ExtractJsonStringField(json_text, "return_item_id", out_state.return_item_id);
    ExtractJsonStringField(json_text, "console_key", out_state.console_key);
    ExtractJsonStringField(json_text, "rom_path", out_state.rom_path);
    ExtractJsonStringField(json_text, "exit_reason", out_state.exit_reason);

    int play_sec = 0;
    if (ExtractJsonIntField(json_text, "play_seconds", play_sec) && play_sec > 0) {
        out_state.play_seconds = static_cast<u32>(play_sec);
    }
    int db_ver = 0;
    if (ExtractJsonIntField(json_text, "direct_boot_version", db_ver)) {
        out_state.direct_boot_version = db_ver;
    }
    ExtractJsonU64Field(json_text, "returned_unix", out_state.returned_unix);

    out_state.valid = !out_state.return_item_id.empty() || !out_state.rom_path.empty();
    return out_state.valid;
}

bool ConsumeSalviaReturnState(
    const std::string& dash_dir,
    SalviaReturnState& out_state
) {
    out_state = SalviaReturnState();

    // 1. Primary path: Apps/360Central/salvia_return.json
    if (!dash_dir.empty()) {
        std::string return_path = JoinPath(dash_dir, kSalviaReturnFilename);
        if (FileExists(return_path)) {
            std::string content;
            {
                std::ifstream ifs(return_path.c_str(), std::ios::in | std::ios::binary);
                if (ifs.is_open()) {
                    std::ostringstream ss;
                    ss << ifs.rdbuf();
                    content = ss.str();
                }
            }
            // Always remove immediately so subsequent normal boots don't replay stale return state
            DeleteFilePath(return_path);
            if (!content.empty() && ParseSalviaReturnJson(content, out_state)) {
                return true;
            }
        }
    }

#ifdef _XBOX
    // 2. Fallback path: Xbox 360 XGetLaunchData payload passed by patched Salvia on exit
    DWORD ld_size = 0;
    if (XGetLaunchDataSize(&ld_size) == ERROR_SUCCESS && ld_size > 0 && ld_size <= 2048) {
        std::vector<char> ld_buf(ld_size + 1, '\0');
        if (XGetLaunchData(&ld_buf[0], ld_size) == ERROR_SUCCESS) {
            std::string ld_str(&ld_buf[0], ld_size);
            if (ParseSalviaReturnJson(ld_str, out_state)) {
                return true;
            }
        }
    }
#elif defined(__XSDK__)
    // 2. Fallback path: xsdk launch data payload passed by patched Salvia on exit
    char ld_buf[XSDK_LAUNCH_DATA_MAX_BYTES + 1];
    std::memset(ld_buf, 0, sizeof(ld_buf));
    size_t got = xsdk_launch_data(ld_buf, XSDK_LAUNCH_DATA_MAX_BYTES);
    if (got > 0) {
        std::string ld_str(ld_buf, got);
        if (ParseSalviaReturnJson(ld_str, out_state)) {
            return true;
        }
    }
#endif

    return false;
}

std::string FormatSalviaReturnToast(
    const SalviaReturnState& state,
    const std::string& title_name
) {
    std::string name = title_name.empty() ? std::string("Salvia 360") : title_name;
    char buf[160];
    if (state.play_seconds >= 60) {
        unsigned int mins = static_cast<unsigned int>(state.play_seconds / 60);
        C360_SNPRINTF(buf, sizeof(buf), "Returned from %s (%um played)", name.c_str(), mins);
        return std::string(buf);
    }
    if (state.exit_reason == "core_error" || state.exit_reason == "rom_not_found") {
        C360_SNPRINTF(buf, sizeof(buf), "Salvia could not start %s (%s)", name.c_str(), state.exit_reason.c_str());
        return std::string(buf);
    }
    C360_SNPRINTF(buf, sizeof(buf), "Returned from %s", name.c_str());
    return std::string(buf);
}

} // namespace c360
