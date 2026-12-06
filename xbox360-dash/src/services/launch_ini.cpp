#include "launch_ini.h"

#include <cstdio>
#include <fstream>
#include <sstream>

namespace c360 {

LaunchIniDocument::LaunchIniDocument()
    : loaded_from_disk_(false) {}

std::string LaunchIniDocument::PluginKeyName(int slot_1_to_5) {
    if (slot_1_to_5 < 1) slot_1_to_5 = 1;
    if (slot_1_to_5 > 5) slot_1_to_5 = 5;
    char buf[16];
    C360_SNPRINTF(buf, sizeof(buf), "plugin%d", slot_1_to_5);
    return std::string(buf);
}

std::string LaunchIniDocument::FindLaunchIniOnDrives(const std::vector<MountedDriveInfo>& drives) {
    // Prefer drive with .txbm first, then Usb0/Hdd1/other mounted drives
    for (size_t pass = 0; pass < 2; ++pass) {
        for (size_t i = 0; i < drives.size(); ++i) {
            if (!drives[i].available) continue;
            if (ToLowerAscii(drives[i].mount_name) == "hddx:") continue;
            if (pass == 0 && !drives[i].has_txbm) continue;
            std::string cand = JoinPath(drives[i].mount_name, "launch.ini");
            if (FileExists(cand)) return cand;
        }
    }
    for (size_t i = 0; i < drives.size(); ++i) {
        if (drives[i].available && ToLowerAscii(drives[i].mount_name) != "hddx:") {
            return JoinPath(drives[i].mount_name, "launch.ini");
        }
    }
    return "launch.ini";
}

bool LaunchIniDocument::Load(const std::string& path) {
    source_path_ = path;
    loaded_from_disk_ = false;
    lines_.clear();

    std::ifstream ifs(path.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) {
        // Initialize perfected anti-ban & full Aurora-parity DashLaunch skeleton if file does not exist yet
        ParseText(
            "[Paths]\n"
            "Default = Usb:\\Apps\\360Central\\360Central.xex\n"
            "\n"
            "[Plugins]\n"
            "; plugin1 = Usb:\\Apps\\Salvia\\plugins\\hidmouse.xex\n"
            "\n"
            "[Settings]\n"
            "; Perfected Xbox Live anti-ban protection (livestrong=false enables online covers & LiNK)\n"
            "liveblock = true\n"
            "livestrong = false\n"
            "noupdater = true\n"
            "signnotice = true\n"
            "xhttp = true\n"
            "sockpatch = true\n"
            "; Full Aurora / DashLaunch game & content patches\n"
            "contpatch = true\n"
            "xblapatch = true\n"
            "licpatch = true\n"
            "fakelive = false\n"
            "pingpatch = true\n"
            "autoswap = true\n"
            "devlink = false\n"
            "nxemini = true\n"
            "fatalfreeze = false\n"
            "fatalreboot = true\n"
        );
        return false;
    }

    std::ostringstream ss;
    ss << ifs.rdbuf();
    loaded_from_disk_ = true;
    return ParseText(ss.str());
}

bool LaunchIniDocument::ParseText(const std::string& text) {
    lines_.clear();
    std::string cur_section;

    size_t start = 0;
    while (start <= text.size()) {
        size_t nl = text.find('\n', start);
        std::string line;
        if (nl == std::string::npos) {
            line = text.substr(start);
            start = text.size() + 1;
        } else {
            line = text.substr(start, nl - start);
            start = nl + 1;
        }
        if (!line.empty() && line[line.size() - 1] == '\r') {
            line.erase(line.size() - 1);
        }

        // Handle trailing newline gracefully without duplicating blank line
        if (start > text.size() && line.empty() && !lines_.empty()) {
            break;
        }

        std::string trimmed = TrimAscii(line);
        IniLine rec;
        rec.raw = line;

        if (trimmed.empty() || trimmed[0] == ';' || trimmed[0] == '#') {
            rec.kind = IniLine::LINE_RAW;
            rec.section_lower = cur_section;
        } else if (trimmed[0] == '[' && trimmed[trimmed.size() - 1] == ']') {
            rec.kind = IniLine::LINE_SECTION;
            cur_section = ToLowerAscii(TrimAscii(trimmed.substr(1, trimmed.size() - 2)));
            rec.section_lower = cur_section;
        } else {
            size_t eq = line.find('=');
            if (eq != std::string::npos) {
                rec.kind = IniLine::LINE_KV;
                rec.section_lower = cur_section;
                rec.key = TrimAscii(line.substr(0, eq));
                rec.key_lower = ToLowerAscii(rec.key);
                rec.value = TrimAscii(line.substr(eq + 1));
            } else {
                rec.kind = IniLine::LINE_RAW;
                rec.section_lower = cur_section;
            }
        }
        lines_.push_back(rec);
    }
    return true;
}

std::string LaunchIniDocument::Serialize() const {
    std::ostringstream out;
    for (size_t i = 0; i < lines_.size(); ++i) {
        if (lines_[i].kind == IniLine::LINE_KV) {
            out << lines_[i].key << " = " << lines_[i].value << "\r\n";
        } else {
            out << lines_[i].raw << "\r\n";
        }
    }
    return out.str();
}

bool LaunchIniDocument::Save(const std::string& path, std::string& out_backup_path) const {
    out_backup_path.clear();
    std::string target = path.empty() ? source_path_ : path;
    if (target.empty()) return false;

    // Always create launch.ini.bak backup before overwriting an existing launch.ini
    if (FileExists(target)) {
        std::string bak = target + ".bak";
        std::ifstream src(target.c_str(), std::ios::in | std::ios::binary);
        if (src.is_open()) {
            std::ostringstream ss;
            ss << src.rdbuf();
            src.close();
            if (AtomicWriteTextFile(bak, ss.str())) {
                out_backup_path = bak;
            }
        }
    }

    return AtomicWriteTextFile(target, Serialize());
}

std::string LaunchIniDocument::GetValue(
    const std::string& section,
    const std::string& key,
    const std::string& default_val
) const {
    std::string sec_lo = ToLowerAscii(section);
    std::string key_lo = ToLowerAscii(key);
    for (size_t i = 0; i < lines_.size(); ++i) {
        if (lines_[i].kind == IniLine::LINE_KV &&
            lines_[i].section_lower == sec_lo &&
            lines_[i].key_lower == key_lo) {
            return lines_[i].value;
        }
    }
    return default_val;
}

bool LaunchIniDocument::GetBool(const std::string& section, const std::string& key, bool default_val) const {
    std::string val = ToLowerAscii(TrimAscii(GetValue(section, key, "")));
    if (val == "true" || val == "1" || val == "yes") return true;
    if (val == "false" || val == "0" || val == "no") return false;
    return default_val;
}

void LaunchIniDocument::SetValue(const std::string& section, const std::string& key, const std::string& value) {
    std::string sec_lo = ToLowerAscii(section);
    std::string key_lo = ToLowerAscii(key);

    // 1. Update in-place if key already exists in section
    for (size_t i = 0; i < lines_.size(); ++i) {
        if (lines_[i].kind == IniLine::LINE_KV &&
            lines_[i].section_lower == sec_lo &&
            lines_[i].key_lower == key_lo) {
            lines_[i].value = value;
            lines_[i].raw = lines_[i].key + " = " + value;
            return;
        }
    }

    IniLine new_kv;
    new_kv.kind = IniLine::LINE_KV;
    new_kv.section_lower = sec_lo;
    new_kv.key = key;
    new_kv.key_lower = key_lo;
    new_kv.value = value;
    new_kv.raw = key + " = " + value;

    // 2. Insert at end of existing matching section (before next section header or trailing blank)
    size_t sec_idx = std::string::npos;
    for (size_t i = 0; i < lines_.size(); ++i) {
        if (lines_[i].kind == IniLine::LINE_SECTION && lines_[i].section_lower == sec_lo) {
            sec_idx = i;
            break;
        }
    }

    if (sec_idx != std::string::npos) {
        size_t insert_at = sec_idx + 1;
        while (insert_at < lines_.size() && lines_[insert_at].kind != IniLine::LINE_SECTION) {
            ++insert_at;
        }
        // Keep blank spacer lines before the next section header
        while (insert_at > sec_idx + 1 &&
               lines_[insert_at - 1].kind == IniLine::LINE_RAW &&
               TrimAscii(lines_[insert_at - 1].raw).empty()) {
            --insert_at;
        }
        lines_.insert(lines_.begin() + static_cast<std::ptrdiff_t>(insert_at), new_kv);
        return;
    }

    // 3. Section does not exist yet — append clean section + key
    if (!lines_.empty() && !TrimAscii(lines_.back().raw).empty()) {
        IniLine blank;
        blank.kind = IniLine::LINE_RAW;
        blank.raw = "";
        lines_.push_back(blank);
    }
    IniLine hdr;
    hdr.kind = IniLine::LINE_SECTION;
    hdr.raw = "[" + section + "]";
    hdr.section_lower = sec_lo;
    lines_.push_back(hdr);
    lines_.push_back(new_kv);
}

void LaunchIniDocument::SetBool(const std::string& section, const std::string& key, bool value) {
    SetValue(section, key, value ? "true" : "false");
}

std::string LaunchIniDocument::GetPlugin(int slot_1_to_5) const {
    return GetValue("Plugins", PluginKeyName(slot_1_to_5), "");
}

void LaunchIniDocument::SetPlugin(int slot_1_to_5, const std::string& path) {
    SetValue("Plugins", PluginKeyName(slot_1_to_5), path);
}

LiveSafetyReport LaunchIniDocument::EvaluateLiveSafety() const {
    LiveSafetyReport rep;
    // liveblock + noupdater keep Xbox Live & updates 100% blocked; livestrong=false is recommended
    // so XboxUnity/Libretro covers, Title Updates & LiNK work over Ethernet/Wi-Fi.
    rep.liveblock_ok  = GetBool("Settings", "liveblock", false);
    rep.livestrong_ok = GetBool("Settings", "livestrong", false);
    rep.noupdater_ok  = GetBool("Settings", "noupdater", false);
    rep.is_safe = (rep.liveblock_ok && rep.noupdater_ok);

    if (rep.is_safe) {
        rep.badge_text = "LIVE BLOCKED";
        rep.summary = rep.livestrong_ok
            ? "Anti-Ban Active (Note: set livestrong=false if online covers are blocked)."
            : "Anti-Ban Active: liveblock=true, noupdater=true (Online Covers & LiNK ready).";
    } else {
        rep.badge_text = "LIVE UNBLOCKED!";
        std::string missing;
        if (!rep.liveblock_ok)  missing += "liveblock ";
        if (!rep.noupdater_ok)  missing += "noupdater ";
        rep.summary = "BAN RISK! Disabled/missing in launch.ini: " + TrimAscii(missing) + "— press [Y] to Harden!";
    }
    return rep;
}

void LaunchIniDocument::ApplyHardenedAntiBanDefaults() {
    // Enforce perfected Xbox Live anti-ban protection while keeping online covers & LiNK unblocked
    SetLiveBlock(true);
    SetLiveStrong(false);
    SetNoUpdater(true);
    SetSignNotice(true);
    SetXHttp(true);
    SetBool("Settings", "sockpatch", true);

    // Ensure essential Aurora / DashLaunch game patches are explicitly configured
    if (GetValue("Settings", "contpatch", "").empty())   SetContPatch(true);
    if (GetValue("Settings", "xblapatch", "").empty())   SetXblaPatch(true);
    if (GetValue("Settings", "licpatch", "").empty())    SetLicPatch(true);
    if (GetValue("Settings", "fakelive", "").empty())    SetFakeLive(false);
    if (GetValue("Settings", "pingpatch", "").empty())   SetPingPatch(true);
    if (GetValue("Settings", "autoswap", "").empty())    SetAutoSwap(true);
    if (GetValue("Settings", "nxemini", "").empty())     SetNxeMini(true);
    if (GetValue("Settings", "fatalreboot", "").empty()) SetFatalReboot(true);
    if (GetValue("Settings", "fatalfreeze", "").empty()) SetFatalFreeze(false);
}

} // namespace c360
