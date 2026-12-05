#include "trainers_cheats.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>

#ifdef _XBOX
#include <xtl.h>
extern "C" {
    DWORD WINAPI XexLoadImage(LPCSTR szXexName, DWORD dwModuleTypeFlags, DWORD dwMinimumVersion, PHANDLE pHandle);
}
#elif defined(__XSDK__)
#include "xsdk/kernel.h"
typedef uint32_t (*PFN_XexLoadImage)(const char* xex_name, uint32_t module_type_flags, uint32_t min_version, HANDLE* out_handle);
#endif

namespace c360 {

namespace {

static std::string StripQuotes(const std::string& s) {
    std::string t = TrimAscii(s);
    if (t.size() >= 2 && t[0] == '"' && t[t.size() - 1] == '"') {
        return t.substr(1, t.size() - 2);
    }
    return t;
}

static std::string NormalizeMatchStem(const std::string& name) {
    std::string stem = ToLowerAscii(StripExtension(name));
    std::string out;
    out.reserve(stem.size());
    for (size_t i = 0; i < stem.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(stem[i]);
        if (std::isalnum(c)) out.push_back(static_cast<char>(c));
    }
    return out;
}

static std::string ActiveTrainersJsonPath(const std::string& dash_dir) {
    return JoinPath(JoinPath(dash_dir, "trainers"), "active_trainers.json");
}

static void ReadTrainerSidecarMetadata(
    const std::string& xex_path,
    std::string& out_name,
    std::string& out_author,
    std::string& out_desc
) {
    std::string dir = DirName(xex_path);
    std::string stem = StripExtension(xex_path);
    std::string candidates[3];
    candidates[0] = JoinPath(dir, stem + ".ini");
    candidates[1] = JoinPath(dir, stem + ".txt");
    candidates[2] = JoinPath(dir, "trainer.ini");

    for (int c = 0; c < 3; ++c) {
        if (!FileExists(candidates[c])) continue;
        std::ifstream ifs(candidates[c].c_str(), std::ios::in | std::ios::binary);
        if (!ifs.is_open()) continue;
        std::string line;
        while (std::getline(ifs, line)) {
            if (!line.empty() && line[line.size() - 1] == '\r') line.erase(line.size() - 1);
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = ToLowerAscii(TrimAscii(line.substr(0, eq)));
            std::string v = StripQuotes(line.substr(eq + 1));
            if (k == "name" || k == "title") out_name = v;
            else if (k == "author" || k == "creator") out_author = v;
            else if (k == "description" || k == "desc" || k == "options") out_desc = v;
        }
        return;
    }
}

static void ScanTrainersInDir(
    const std::string& dir_path,
    u32 target_tid,
    const std::string& tid_hex_lower,
    bool dir_matches_tid,
    const std::string& active_path_lower,
    std::vector<Xbox360TrainerEntry>& out_trainers
) {
    if (!DirExists(dir_path)) return;
    std::vector<DirEntry> entries;
    if (!ListDirectory(dir_path, entries)) return;

    for (size_t i = 0; i < entries.size(); ++i) {
        if (IsIgnorableDotfile(entries[i].name)) continue;
        std::string name_lo = ToLowerAscii(entries[i].name);
        if (entries[i].is_dir) {
            bool sub_matches = dir_matches_tid || (!tid_hex_lower.empty() && name_lo.find(tid_hex_lower) != std::string::npos);
            if (sub_matches) {
                ScanTrainersInDir(entries[i].full_path, target_tid, tid_hex_lower, true, active_path_lower, out_trainers);
            }
            continue;
        }
        if (GetExtensionLower(entries[i].name) != ".xex") continue;
        bool file_matches = dir_matches_tid ||
                            (!tid_hex_lower.empty() && name_lo.find(tid_hex_lower) != std::string::npos);
        if (!file_matches) continue;

        Xbox360TrainerEntry tr;
        tr.id = entries[i].full_path;
        tr.xex_path = entries[i].full_path;
        tr.title_id = target_tid;
        tr.name = StripExtension(entries[i].name);
        tr.author = "Community";
        tr.description = "Xbox 360 Trainer XEX (" + FormatSizeHuman(entries[i].size_bytes) + ")";
        ReadTrainerSidecarMetadata(entries[i].full_path, tr.name, tr.author, tr.description);
        tr.enabled = (!active_path_lower.empty() && ToLowerAscii(NormalizeSlashes(tr.xex_path)) == active_path_lower);

        bool dup = false;
        for (size_t k = 0; k < out_trainers.size(); ++k) {
            if (ToLowerAscii(out_trainers[k].xex_path) == ToLowerAscii(tr.xex_path)) {
                dup = true;
                break;
            }
        }
        if (!dup) out_trainers.push_back(tr);
    }
}

static void ParseActiveTrainerMap(const std::string& json_text, std::map<std::string, std::string>& out_map) {
    out_map.clear();
    size_t pos = 0;
    while (pos < json_text.size()) {
        size_t q1 = json_text.find('"', pos);
        if (q1 == std::string::npos) break;
        size_t q2 = json_text.find('"', q1 + 1);
        if (q2 == std::string::npos) break;
        std::string key = json_text.substr(q1 + 1, q2 - q1 - 1);
        size_t colon = json_text.find(':', q2 + 1);
        if (colon == std::string::npos) break;
        size_t vq1 = json_text.find('"', colon + 1);
        if (vq1 == std::string::npos) break;
        std::string val;
        size_t i = vq1 + 1;
        for (; i < json_text.size(); ++i) {
            char c = json_text[i];
            if (c == '\\' && i + 1 < json_text.size()) {
                val.push_back(json_text[++i]);
            } else if (c == '"') {
                break;
            } else {
                val.push_back(c);
            }
        }
        if (key.size() == 8) {
            out_map[ToLowerAscii(key)] = val;
        }
        pos = i + 1;
    }
}

} // namespace

int SalviaCheatDocument::EnabledCount() const {
    int n = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].enabled) ++n;
    }
    return n;
}

std::string GetActiveTrainerForTitle(const std::string& dash_dir, u32 title_id) {
    if (title_id == 0) return "";
    std::string path = ActiveTrainersJsonPath(dash_dir);
    std::ifstream ifs(path.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return "";
    std::ostringstream ss;
    ss << ifs.rdbuf();
    std::map<std::string, std::string> mp;
    ParseActiveTrainerMap(ss.str(), mp);
    std::string key = ToLowerAscii(FormatHexU32(title_id));
    std::map<std::string, std::string>::const_iterator it = mp.find(key);
    return (it != mp.end()) ? it->second : std::string("");
}

bool SetActiveTrainerForTitle(
    const std::string& dash_dir,
    u32 title_id,
    const std::string& trainer_xex_path
) {
    if (title_id == 0) return false;
    std::string path = ActiveTrainersJsonPath(dash_dir);
    std::map<std::string, std::string> mp;
    {
        std::ifstream ifs(path.c_str(), std::ios::in | std::ios::binary);
        if (ifs.is_open()) {
            std::ostringstream ss;
            ss << ifs.rdbuf();
            ParseActiveTrainerMap(ss.str(), mp);
        }
    }

    std::string key = ToLowerAscii(FormatHexU32(title_id));
    if (trainer_xex_path.empty()) {
        mp.erase(key);
    } else {
        mp[key] = NormalizeSlashes(trainer_xex_path);
    }

    std::ostringstream out;
    out << "{\n";
    size_t idx = 0;
    for (std::map<std::string, std::string>::const_iterator it = mp.begin(); it != mp.end(); ++it, ++idx) {
        out << "  \"" << EscapeJsonString(it->first) << "\": \"" << EscapeJsonString(it->second) << "\"";
        if (idx + 1 < mp.size()) out << ",";
        out << "\n";
    }
    out << "}\n";
    return AtomicWriteTextFile(path, out.str());
}

bool ScanXbox360Trainers(
    const std::vector<MountedDriveInfo>& drives,
    const TxbmConfig& txbm,
    u32 title_id,
    const std::string& dash_dir,
    std::vector<Xbox360TrainerEntry>& out_trainers
) {
    out_trainers.clear();
    if (title_id == 0) return false;

    std::string tid_hex_lower = ToLowerAscii(FormatHexU32(title_id));
    std::string active_lower = ToLowerAscii(NormalizeSlashes(GetActiveTrainerForTitle(dash_dir, title_id)));

    for (size_t d = 0; d < drives.size(); ++d) {
        if (!drives[d].available || ToLowerAscii(drives[d].mount_name) == "hddx:") continue;
        std::string root = drives[d].mount_name;
        ScanTrainersInDir(JoinPath(JoinPath(root, txbm.dashboard_path), "trainers"), title_id, tid_hex_lower, false, active_lower, out_trainers);
        ScanTrainersInDir(JoinPath(root, "Trainers"), title_id, tid_hex_lower, false, active_lower, out_trainers);
        ScanTrainersInDir(JoinPath(JoinPath(root, txbm.aurora_path), "User/Trainers"), title_id, tid_hex_lower, false, active_lower, out_trainers);
    }
    return !out_trainers.empty();
}

bool LoadXbox360TrainerModule(
    const std::string& trainer_xex_path,
    std::string& out_message,
    bool dry_run
) {
    if (trainer_xex_path.empty() || !FileExists(trainer_xex_path)) {
        out_message = "Trainer file not found: " + trainer_xex_path;
        return false;
    }
    if (dry_run) {
        out_message = "Trainer staged (dry-run): " + BaseName(trainer_xex_path);
        return true;
    }
#ifdef _XBOX
    HANDLE h_mod = NULL;
    // Flag 8 = XEX_MODULE_FLAG_DLL / resident trainer image load
    DWORD res = XexLoadImage(NormalizeXboxSlashes(trainer_xex_path).c_str(), 8, 0, &h_mod);
    if (res != 0) {
        char buf[96];
        C360_SNPRINTF(buf, sizeof(buf), "XexLoadImage failed (0x%08X) for %s",
                      static_cast<unsigned int>(res), BaseName(trainer_xex_path).c_str());
        out_message = buf;
        return false;
    }
    out_message = "Loaded Xbox 360 trainer: " + BaseName(trainer_xex_path);
    return true;
#elif defined(__XSDK__)
    HANDLE krnl = 0;
    void* proc = NULL;
    if (XexGetModuleHandle("xboxkrnl.exe", &krnl) != 0 || !krnl ||
        !NT_SUCCESS(XexGetProcedureAddress(krnl, 0x199, &proc)) || !proc) {
        out_message = "XexLoadImage kernel export unavailable.";
        return false;
    }
    HANDLE h_mod = 0;
    PFN_XexLoadImage fn = reinterpret_cast<PFN_XexLoadImage>(proc);
    uint32_t res = fn(NormalizeXboxSlashes(trainer_xex_path).c_str(), 8, 0, &h_mod);
    if (res != 0) {
        char buf[96];
        C360_SNPRINTF(buf, sizeof(buf), "XexLoadImage failed (0x%08X) for %s",
                      static_cast<unsigned int>(res), BaseName(trainer_xex_path).c_str());
        out_message = buf;
        return false;
    }
    out_message = "Loaded Xbox 360 trainer: " + BaseName(trainer_xex_path);
    return true;
#else
    out_message = "Loaded Xbox 360 trainer (host preview): " + BaseName(trainer_xex_path);
    return true;
#endif
}

std::string FindSalviaCheatFile(
    const LibraryItem& item,
    const std::vector<MountedDriveInfo>& drives,
    const TxbmConfig& txbm
) {
    std::string rom_stem_norm = NormalizeMatchStem(BaseName(item.launch_path));
    std::string title_norm = NormalizeMatchStem(item.title);
    std::string ck = ToLowerAscii(item.console_key);

    for (size_t d = 0; d < drives.size(); ++d) {
        if (!drives[d].available || ToLowerAscii(drives[d].mount_name) == "hddx:") continue;
        std::string salvia_root = JoinPath(drives[d].mount_name, txbm.salvia_path);
        std::string search_dirs[2];
        search_dirs[0] = JoinPath(JoinPath(salvia_root, "cheats"), ck);
        search_dirs[1] = JoinPath(salvia_root, "cheats");

        for (int s = 0; s < 2; ++s) {
            if (!DirExists(search_dirs[s])) continue;
            std::vector<DirEntry> files;
            if (!ListDirectory(search_dirs[s], files)) continue;
            for (size_t i = 0; i < files.size(); ++i) {
                if (files[i].is_dir || GetExtensionLower(files[i].name) != ".cht") continue;
                std::string cand_norm = NormalizeMatchStem(files[i].name);
                if (cand_norm.empty()) continue;
                if (cand_norm == rom_stem_norm || cand_norm == title_norm ||
                    (!title_norm.empty() && cand_norm.find(title_norm) != std::string::npos) ||
                    (!rom_stem_norm.empty() && rom_stem_norm.find(cand_norm) != std::string::npos)) {
                    return files[i].full_path;
                }
            }
        }
    }
    return "";
}

bool LoadSalviaCheatDocument(const std::string& cht_path, SalviaCheatDocument& out_doc) {
    out_doc = SalviaCheatDocument();
    out_doc.cht_path = cht_path;
    out_doc.game_title = StripExtension(BaseName(cht_path));

    std::ifstream ifs(cht_path.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;

    std::map<int, SalviaCheatEntry> by_idx;
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line[line.size() - 1] == '\r') line.erase(line.size() - 1);
        std::string trimmed = TrimAscii(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';') continue;
        size_t eq = trimmed.find('=');
        if (eq == std::string::npos) continue;
        std::string key = ToLowerAscii(TrimAscii(trimmed.substr(0, eq)));
        std::string val = StripQuotes(trimmed.substr(eq + 1));

        if (key.compare(0, 5, "cheat") == 0 && key.size() > 6 && std::isdigit(static_cast<unsigned char>(key[5]))) {
            size_t us = key.find('_', 5);
            if (us == std::string::npos) continue;
            int idx = std::atoi(key.substr(5, us - 5).c_str());
            std::string prop = key.substr(us + 1);
            SalviaCheatEntry& ce = by_idx[idx];
            ce.index = idx;
            if (prop == "desc") {
                ce.desc = val;
            } else if (prop == "code") {
                ce.code = val;
            } else if (prop == "enable") {
                std::string lo = ToLowerAscii(val);
                ce.enabled = (lo == "true" || lo == "1" || lo == "yes");
            }
        }
    }

    for (std::map<int, SalviaCheatEntry>::const_iterator it = by_idx.begin(); it != by_idx.end(); ++it) {
        if (!it->second.desc.empty() || !it->second.code.empty()) {
            out_doc.entries.push_back(it->second);
        }
    }
    return true;
}

bool SaveSalviaCheatDocument(const SalviaCheatDocument& doc) {
    if (doc.cht_path.empty()) return false;
    std::ostringstream out;
    out << "cheats = " << doc.entries.size() << "\n\n";
    for (size_t i = 0; i < doc.entries.size(); ++i) {
        const SalviaCheatEntry& ce = doc.entries[i];
        out << "cheat" << i << "_desc = \"" << ce.desc << "\"\n";
        out << "cheat" << i << "_code = \"" << ce.code << "\"\n";
        out << "cheat" << i << "_enable = " << (ce.enabled ? "true" : "false") << "\n\n";
    }
    return AtomicWriteTextFile(doc.cht_path, out.str());
}

} // namespace c360
