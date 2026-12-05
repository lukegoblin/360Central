#include "multi_disc.h"
#include "launcher/launcher.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace c360 {

namespace {

static std::string NormalizeMatchKey(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool last_space = true;
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
            last_space = false;
        } else if (!last_space) {
            out.push_back(' ');
            last_space = true;
        }
    }
    return TrimAscii(out);
}

struct DiscEntrySort {
    u8 disc_num;
    std::string path;
    std::string label;
    u64 size_bytes;
};

static bool DiscEntrySortPred(const DiscEntrySort& a, const DiscEntrySort& b) {
    if (a.disc_num != b.disc_num) return a.disc_num < b.disc_num;
    return ToLowerAscii(a.path) < ToLowerAscii(b.path);
}

static bool IsMultiDiscRetroConsole(const std::string& console_key) {
    std::string k = ToLowerAscii(console_key);
    return k == "ps1" || k == "sega_cd" || k == "3do" || k == "pce_cd" ||
           k == "neo_geo_cd" || k == "amiga500" || k == "amiga1200" ||
           k == "amigacd32" || k == "c64" || k == "x68000" || k == "dos";
}

} // namespace

int ExtractDiscNumberFromTitle(const std::string& raw_title, std::string& out_base_title) {
    out_base_title = TrimAscii(raw_title);
    std::string lo = ToLowerAscii(out_base_title);

    static const char* kTokens[] = { "disc", "disk", "dvd", "cd" };
    for (size_t t = 0; t < 4; ++t) {
        std::string tok(kTokens[t]);
        size_t pos = 0;
        while ((pos = lo.find(tok, pos)) != std::string::npos) {
            // Ensure word boundary before token
            if (pos > 0 && std::isalnum(static_cast<unsigned char>(lo[pos - 1]))) {
                pos += tok.size();
                continue;
            }
            size_t p = pos + tok.size();
            while (p < lo.size() && (lo[p] == ' ' || lo[p] == '_' || lo[p] == '-' || lo[p] == '.')) {
                ++p;
            }
            if (p < lo.size() && std::isdigit(static_cast<unsigned char>(lo[p]))) {
                int num = lo[p] - '0';
                size_t num_end = p + 1;
                if (num_end < lo.size() && std::isdigit(static_cast<unsigned char>(lo[num_end]))) {
                    num = num * 10 + (lo[num_end] - '0');
                    ++num_end;
                }
                if (num >= 1 && num <= 16) {
                    // Strip surrounding delimiters like "(Disc 1)", "[Disc 2]", " - Disc 1"
                    size_t strip_start = pos;
                    size_t strip_end = num_end;
                    // Handle optional " of N" suffix inside parentheses
                    size_t peek = strip_end;
                    while (peek < lo.size() && lo[peek] == ' ') ++peek;
                    if (peek + 3 < lo.size() && lo.compare(peek, 3, "of ") == 0) {
                        peek += 3;
                        while (peek < lo.size() && std::isdigit(static_cast<unsigned char>(lo[peek]))) ++peek;
                        strip_end = peek;
                    }
                    if (strip_start > 0 && (out_base_title[strip_start - 1] == '(' || out_base_title[strip_start - 1] == '[')) {
                        --strip_start;
                        if (strip_end < out_base_title.size() &&
                            (out_base_title[strip_end] == ')' || out_base_title[strip_end] == ']')) {
                            ++strip_end;
                        }
                    }
                    while (strip_start > 0 && (out_base_title[strip_start - 1] == ' ' ||
                                               out_base_title[strip_start - 1] == '-' ||
                                               out_base_title[strip_start - 1] == '_')) {
                        --strip_start;
                    }

                    std::string cleaned = out_base_title.substr(0, strip_start);
                    if (strip_end < out_base_title.size()) {
                        std::string tail = TrimAscii(out_base_title.substr(strip_end));
                        if (!tail.empty()) {
                            if (!cleaned.empty()) cleaned += " ";
                            cleaned += tail;
                        }
                    }
                    out_base_title = TrimAscii(cleaned);
                    if (out_base_title.empty()) out_base_title = TrimAscii(raw_title);
                    return num;
                }
            }
            pos += tok.size();
        }
    }
    return 0;
}

bool ReadM3uDiscEntries(const std::string& m3u_path, std::vector<std::string>& out_abs_paths) {
    out_abs_paths.clear();
    std::ifstream ifs(m3u_path.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;

    std::string dir = DirName(m3u_path);
    std::string line;
    while (std::getline(ifs, line)) {
        std::string trimmed = TrimAscii(line);
        if (trimmed.empty() || trimmed[0] == '#') continue;
        std::string resolved = JoinPath(dir, trimmed);
        out_abs_paths.push_back(resolved);
    }
    return !out_abs_paths.empty();
}

void GroupMultiDiscItems(std::vector<LibraryItem>& items) {
    if (items.empty()) return;

    // Pass 1: Process existing Retro .m3u playlists — attach their disc_paths and suppress duplicate child disc entries
    std::set<std::string> suppressed_paths_lower;
    for (size_t i = 0; i < items.size(); ++i) {
        LibraryItem& it = items[i];
        if (it.category != CAT_RETRO || it.launch_kind != LAUNCH_SALVIA_ROM) continue;
        if (GetExtensionLower(it.launch_path) != ".m3u") continue;

        std::vector<std::string> m3u_discs;
        if (ReadM3uDiscEntries(it.launch_path, m3u_discs)) {
            it.disc_paths = m3u_discs;
            it.disc_labels.clear();
            u64 total_sz = 0;
            for (size_t d = 0; d < m3u_discs.size(); ++d) {
                char lbuf[32];
                C360_SNPRINTF(lbuf, sizeof(lbuf), "Disc %u", static_cast<unsigned int>(d + 1));
                it.disc_labels.push_back(lbuf);
                suppressed_paths_lower.insert(ToLowerAscii(NormalizeSlashes(m3u_discs[d])));
                // Accumulate file size from matching items if present
                for (size_t j = 0; j < items.size(); ++j) {
                    if (ToLowerAscii(NormalizeSlashes(items[j].launch_path)) ==
                        ToLowerAscii(NormalizeSlashes(m3u_discs[d]))) {
                        total_sz += items[j].size_bytes;
                        break;
                    }
                }
            }
            it.disc_number = 1;
            it.disc_count = static_cast<u8>(m3u_discs.size() > 255 ? 255 : m3u_discs.size());
            it.active_disc_index = 0;
            if (total_sz > it.size_bytes) it.size_bytes = total_sz;
        }
    }

    // Filter out individual retro disc entries already represented by an .m3u playlist
    std::vector<LibraryItem> filtered;
    filtered.reserve(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        std::string norm_lo = ToLowerAscii(NormalizeSlashes(items[i].launch_path));
        if (items[i].category == CAT_RETRO &&
            GetExtensionLower(items[i].launch_path) != ".m3u" &&
            suppressed_paths_lower.find(norm_lo) != suppressed_paths_lower.end()) {
            continue;
        }
        filtered.push_back(items[i]);
    }

    // Pass 2: Group multi-disc Xbox 360 titles (same TitleID or matching base title + disc markers)
    // and loose multi-disc Retro ROMs (PS1/Sega CD/3DO/Amiga without .m3u) into single cards.
    std::map<std::string, std::vector<size_t> > groups;
    std::vector<std::string> group_order;

    for (size_t i = 0; i < filtered.size(); ++i) {
        const LibraryItem& it = filtered[i];
        std::string gkey;

        if (it.category == CAT_XBOX360 && it.title_id != 0) {
            gkey = "x360:" + FormatHexU32(it.title_id);
        } else if (it.category == CAT_RETRO &&
                   GetExtensionLower(it.launch_path) != ".m3u" &&
                   IsMultiDiscRetroConsole(it.console_key)) {
            std::string base_title;
            int dnum = ExtractDiscNumberFromTitle(it.title, base_title);
            if (dnum > 0) {
                gkey = "retro:" + ToLowerAscii(it.console_key) + ":" + NormalizeMatchKey(base_title);
            } else {
                gkey = "solo:" + it.id;
            }
        } else {
            gkey = "solo:" + it.id;
        }

        if (groups.find(gkey) == groups.end()) {
            group_order.push_back(gkey);
        }
        groups[gkey].push_back(i);
    }

    std::vector<LibraryItem> result;
    result.reserve(group_order.size());

    for (size_t g = 0; g < group_order.size(); ++g) {
        const std::vector<size_t>& idxs = groups[group_order[g]];
        if (idxs.size() == 1) {
            result.push_back(filtered[idxs[0]]);
            continue;
        }

        // Collapse multiple discs into one unified LibraryItem
        std::vector<DiscEntrySort> discs;
        u64 combined_size = 0;
        u16 max_dlc = 0;
        u16 max_tu = 0;
        std::string best_cover;
        std::string clean_base;

        for (size_t k = 0; k < idxs.size(); ++k) {
            const LibraryItem& src = filtered[idxs[k]];
            std::string base_t;
            int parsed_num = ExtractDiscNumberFromTitle(src.title, base_t);
            if (clean_base.empty() && !base_t.empty()) clean_base = base_t;

            u8 dnum = src.disc_number > 1 ? src.disc_number :
                      (parsed_num > 0 ? static_cast<u8>(parsed_num) : static_cast<u8>(k + 1));

            DiscEntrySort de;
            de.disc_num = dnum;
            de.path = src.launch_path;
            char lbuf[32];
            C360_SNPRINTF(lbuf, sizeof(lbuf), "Disc %u", static_cast<unsigned int>(dnum));
            de.label = lbuf;
            de.size_bytes = src.size_bytes;
            discs.push_back(de);

            combined_size += src.size_bytes;
            if (src.dlc_count > max_dlc) max_dlc = src.dlc_count;
            if (src.tu_count > max_tu) max_tu = src.tu_count;
            if (best_cover.empty() && !src.cover_path.empty()) best_cover = src.cover_path;
        }

        std::sort(discs.begin(), discs.end(), DiscEntrySortPred);

        LibraryItem merged = filtered[idxs[0]];
        if (!clean_base.empty()) merged.title = clean_base;
        merged.launch_path = discs[0].path;
        merged.disc_number = 1;
        merged.disc_count = static_cast<u8>(discs.size() > 255 ? 255 : discs.size());
        merged.active_disc_index = 0;
        merged.size_bytes = combined_size;
        merged.dlc_count = max_dlc;
        merged.tu_count = max_tu;
        if (!best_cover.empty()) merged.cover_path = best_cover;

        merged.disc_paths.clear();
        merged.disc_labels.clear();
        for (size_t k = 0; k < discs.size(); ++k) {
            merged.disc_paths.push_back(discs[k].path);
            merged.disc_labels.push_back(discs[k].label);
        }

        // Stable canonical ID for grouped retro multi-disc games
        if (merged.category == CAT_RETRO) {
            merged.id = "salvia:" + merged.console_key + ":multidisc:" + NormalizeMatchKey(merged.title);
        }

        result.push_back(merged);
    }

    items.swap(result);
}

std::string ResolveActiveDiscLaunchPath(const LibraryItem& item) {
    if (!item.disc_paths.empty()) {
        size_t idx = static_cast<size_t>(item.active_disc_index);
        if (idx >= item.disc_paths.size()) idx = 0;
        if (!item.disc_paths[idx].empty()) return item.disc_paths[idx];
    }
    return item.launch_path;
}

bool EnsureRetroM3uPlaylist(
    const LibraryItem& item,
    std::string& out_m3u_path
) {
    out_m3u_path.clear();
    if (item.category != CAT_RETRO || item.launch_kind != LAUNCH_SALVIA_ROM) return false;

    if (GetExtensionLower(item.launch_path) == ".m3u") {
        out_m3u_path = item.launch_path;
        return FileExists(out_m3u_path);
    }
    if (item.disc_paths.size() < 2) return false;

    std::string folder = DirName(item.disc_paths[0]);
    if (folder.empty()) return false;

    std::string safe_name = SanitizeFatxName(item.title + ".m3u");
    if (safe_name.empty()) safe_name = "multidisc.m3u";
    out_m3u_path = JoinPath(folder, safe_name);

    std::ostringstream ss;
    // Order discs starting with active_disc_index if user explicitly chose Disc 2+,
    // or standard Disc 1..N when starting from Disc 1.
    size_t start_idx = static_cast<size_t>(item.active_disc_index);
    if (start_idx >= item.disc_paths.size()) start_idx = 0;

    if (start_idx == 0) {
        for (size_t i = 0; i < item.disc_paths.size(); ++i) {
            ss << BaseName(item.disc_paths[i]) << "\n";
        }
    } else {
        // Put selected disc first so emulator boots directly into it, followed by remaining discs
        ss << BaseName(item.disc_paths[start_idx]) << "\n";
        for (size_t i = 0; i < item.disc_paths.size(); ++i) {
            if (i == start_idx) continue;
            ss << BaseName(item.disc_paths[i]) << "\n";
        }
    }

    return AtomicWriteTextFile(out_m3u_path, ss.str());
}

bool PrepareXbox360MultiDiscSwap(
    const LibraryItem& item,
    const TxbmConfig& txbm,
    const std::vector<MountedDriveInfo>& drives,
    std::string& out_swap_ini_path,
    std::string& out_note
) {
    out_swap_ini_path.clear();
    out_note.clear();

    if (item.category != CAT_XBOX360 || item.disc_paths.size() < 2 || item.title_id == 0) {
        return false;
    }

    std::string drive = !item.drive_root.empty() ? item.drive_root : txbm.source_drive;
    if (drive.empty()) {
        for (size_t i = 0; i < drives.size(); ++i) {
            if (drives[i].available && ToLowerAscii(drives[i].mount_name) != "hddx:") {
                drive = drives[i].mount_name;
                break;
            }
        }
    }
    if (drive.empty()) return false;

    std::string tid_hex = FormatHexU32(item.title_id);
    std::ostringstream ss;
    ss << "; Auto-generated by 360Central Dashboard Multi-Disc Swap\n";
    ss << "[" << tid_hex << "]\n";
    for (size_t i = 0; i < item.disc_paths.size(); ++i) {
        std::string dev_path = MapDrivePathToKernelDevice(item.disc_paths[i]);
        // Standard DashLaunch / swap.xex format uses disk1, disk2, ...
        ss << "disk" << (i + 1) << " = " << dev_path << "\n";
    }
    ss << "\n";

    std::string dash_dir = JoinPath(drive, txbm.dashboard_path);
    EnsureDir(dash_dir);
    std::string dash_multi = JoinPath(dash_dir, "multi.ini");
    bool ok = AtomicWriteTextFile(dash_multi, ss.str());

    // Also mirror to drive root multi.ini (default path read by DashLaunch swap.xex plugin)
    std::string root_multi = JoinPath(drive, "multi.ini");
    AtomicWriteTextFile(root_multi, ss.str());

    out_swap_ini_path = root_multi;
    char buf[128];
    C360_SNPRINTF(
        buf, sizeof(buf),
        "Prepared %u-disc auto-swap config (multi.ini) for %s [Disc %u]",
        static_cast<unsigned int>(item.disc_paths.size()),
        tid_hex.c_str(),
        static_cast<unsigned int>(item.active_disc_index + 1)
    );
    out_note = buf;
    return ok;
}

} // namespace c360
