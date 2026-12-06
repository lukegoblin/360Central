#include "library_db.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>

namespace c360 {

static const char kDbMagic[8] = { 'C', '3', '6', '0', 'D', 'B', '0', '1' };
static const u32  kDbVersion  = 2;

struct PreservedUserMeta {
    bool favorite;
    u32 play_count;
    u64 last_played;
    u8 active_disc_index;
    std::string custom_category;
    std::string cover_path;
};

LibraryItem::LibraryItem()
    : category(CAT_XBOX360),
      launch_kind(LAUNCH_XEX_DIRECT),
      title_id(0),
      media_id(0),
      content_type(0),
      disc_number(1),
      disc_count(1),
      active_disc_index(0),
      dlc_count(0),
      tu_count(0),
      size_bytes(0),
      mtime_unix(0),
      last_played_unix(0),
      play_count(0),
      favorite(false),
      has_embedded_icon(false) {}

const char* CategoryToString(TitleCategory cat) {
    switch (cat) {
        case CAT_XBOX360:  return "Xbox 360";
        case CAT_XBLA:     return "XBLA";
        case CAT_XBOX_OG:  return "Xbox OG";
        case CAT_RETRO:    return "Retro";
        case CAT_HOMEBREW: return "Homebrew";
        default:           return "Other";
    }
}

const char* LaunchKindToString(LaunchKind kind) {
    switch (kind) {
        case LAUNCH_STFS_GOD:   return "GOD";
        case LAUNCH_STFS_XBLA:  return "XBLA";
        case LAUNCH_XEX_DIRECT: return "XEX";
        case LAUNCH_XBE_OG:     return "XBE";
        case LAUNCH_SALVIA_ROM: return "Salvia";
        default:                return "Unknown";
    }
}

LibraryDb::LibraryDb() {}

static void AppendU16(std::vector<u8>& buf, u16 v) {
    u8 b[2];
    WriteLE16(b, v);
    buf.push_back(b[0]);
    buf.push_back(b[1]);
}

static void AppendU32(std::vector<u8>& buf, u32 v) {
    u8 b[4];
    WriteLE32(b, v);
    for (int i = 0; i < 4; ++i) buf.push_back(b[i]);
}

static void AppendU64(std::vector<u8>& buf, u64 v) {
    u8 b[8];
    WriteLE64(b, v);
    for (int i = 0; i < 8; ++i) buf.push_back(b[i]);
}

static void AppendStr(std::vector<u8>& buf, const std::string& s) {
    u16 len = static_cast<u16>(s.size() > 65535 ? 65535 : s.size());
    AppendU16(buf, len);
    for (u16 i = 0; i < len; ++i) {
        buf.push_back(static_cast<u8>(s[i]));
    }
}

static bool ReadU16Safe(const std::vector<u8>& buf, size_t& pos, u16& out) {
    if (pos + 2 > buf.size()) return false;
    out = ReadLE16(&buf[pos]);
    pos += 2;
    return true;
}

static bool ReadU32Safe(const std::vector<u8>& buf, size_t& pos, u32& out) {
    if (pos + 4 > buf.size()) return false;
    out = ReadLE32(&buf[pos]);
    pos += 4;
    return true;
}

static bool ReadU64Safe(const std::vector<u8>& buf, size_t& pos, u64& out) {
    if (pos + 8 > buf.size()) return false;
    out = ReadLE64(&buf[pos]);
    pos += 8;
    return true;
}

static bool ReadStrSafe(const std::vector<u8>& buf, size_t& pos, std::string& out) {
    u16 len = 0;
    if (!ReadU16Safe(buf, pos, len)) return false;
    if (pos + len > buf.size()) return false;
    out.assign(reinterpret_cast<const char*>(&buf[pos]), len);
    pos += len;
    return true;
}

bool LibraryDb::Save(const std::string& db_path) const {
    std::string parent = DirName(db_path);
    if (!parent.empty()) EnsureDir(parent);

    std::vector<u8> buf;
    buf.reserve(64 + items_.size() * 192);

    for (int i = 0; i < 8; ++i) buf.push_back(static_cast<u8>(kDbMagic[i]));
    AppendU32(buf, kDbVersion);
    AppendU32(buf, static_cast<u32>(items_.size()));

    for (size_t i = 0; i < items_.size(); ++i) {
        const LibraryItem& it = items_[i];
        AppendStr(buf, it.id);
        AppendStr(buf, it.title);
        AppendStr(buf, it.console_key);
        AppendStr(buf, it.console_name);
        AppendStr(buf, it.launch_path);
        AppendStr(buf, it.drive_root);
        AppendStr(buf, it.cover_path);

        buf.push_back(static_cast<u8>(it.category));
        buf.push_back(static_cast<u8>(it.launch_kind));
        buf.push_back(it.disc_number);
        buf.push_back(it.disc_count);

        u8 flags = 0;
        if (it.favorite) flags |= 0x01;
        if (it.has_embedded_icon) flags |= 0x02;
        buf.push_back(flags);

        AppendU16(buf, it.dlc_count);
        AppendU16(buf, it.tu_count);
        AppendU32(buf, it.title_id);
        AppendU32(buf, it.media_id);
        AppendU32(buf, it.content_type);
        AppendU32(buf, it.play_count);
        AppendU64(buf, it.size_bytes);
        AppendU64(buf, it.mtime_unix);
        AppendU64(buf, it.last_played_unix);

        // v2 extensions: active_disc_index, custom_category, multi-disc paths & labels
        buf.push_back(it.active_disc_index);
        AppendStr(buf, it.custom_category);
        u8 dcount = static_cast<u8>(it.disc_paths.size() > 32 ? 32 : it.disc_paths.size());
        buf.push_back(dcount);
        for (u8 d = 0; d < dcount; ++d) {
            AppendStr(buf, it.disc_paths[d]);
            AppendStr(buf, d < it.disc_labels.size() ? it.disc_labels[d] : std::string(""));
        }
    }

    // Write to temporary file first, then swap atomically
    std::string tmp_path = db_path + ".tmp";
    {
        std::ofstream ofs(tmp_path.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        if (!buf.empty()) {
            ofs.write(reinterpret_cast<const char*>(&buf[0]), static_cast<std::streamsize>(buf.size()));
        }
        ofs.flush();
        if (!ofs.good()) return false;
    }

    std::remove(db_path.c_str());
    if (std::rename(tmp_path.c_str(), db_path.c_str()) != 0) {
        // Fallback direct write if rename across FATX quirks fails
        std::ofstream ofs(db_path.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        if (!buf.empty()) {
            ofs.write(reinterpret_cast<const char*>(&buf[0]), static_cast<std::streamsize>(buf.size()));
        }
        std::remove(tmp_path.c_str());
        return ofs.good();
    }
    return true;
}

bool LibraryDb::Load(const std::string& db_path) {
    items_.clear();
    std::ifstream ifs(db_path.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;

    ifs.seekg(0, std::ios::end);
    std::streamoff sz = ifs.tellg();
    if (sz < 16 || sz > 64 * 1024 * 1024) return false;
    ifs.seekg(0, std::ios::beg);

    std::vector<u8> buf(static_cast<size_t>(sz));
    ifs.read(reinterpret_cast<char*>(&buf[0]), sz);
    if (!ifs) return false;

    if (std::memcmp(&buf[0], kDbMagic, 8) != 0) return false;
    size_t pos = 8;
    u32 version = 0;
    u32 count = 0;
    if (!ReadU32Safe(buf, pos, version) || (version != 1 && version != kDbVersion)) return false;
    if (!ReadU32Safe(buf, pos, count) || count > 200000) return false;

    items_.reserve(count);
    for (u32 i = 0; i < count; ++i) {
        LibraryItem it;
        if (!ReadStrSafe(buf, pos, it.id)) return false;
        if (!ReadStrSafe(buf, pos, it.title)) return false;
        if (!ReadStrSafe(buf, pos, it.console_key)) return false;
        if (!ReadStrSafe(buf, pos, it.console_name)) return false;
        if (!ReadStrSafe(buf, pos, it.launch_path)) return false;
        if (!ReadStrSafe(buf, pos, it.drive_root)) return false;
        if (!ReadStrSafe(buf, pos, it.cover_path)) return false;

        if (pos + 5 > buf.size()) return false;
        it.category = static_cast<TitleCategory>(buf[pos++]);
        it.launch_kind = static_cast<LaunchKind>(buf[pos++]);
        it.disc_number = buf[pos++];
        it.disc_count = buf[pos++];
        u8 flags = buf[pos++];
        it.favorite = (flags & 0x01) != 0;
        it.has_embedded_icon = (flags & 0x02) != 0;

        if (!ReadU16Safe(buf, pos, it.dlc_count)) return false;
        if (!ReadU16Safe(buf, pos, it.tu_count)) return false;
        if (!ReadU32Safe(buf, pos, it.title_id)) return false;
        if (!ReadU32Safe(buf, pos, it.media_id)) return false;
        if (!ReadU32Safe(buf, pos, it.content_type)) return false;
        if (!ReadU32Safe(buf, pos, it.play_count)) return false;
        if (!ReadU64Safe(buf, pos, it.size_bytes)) return false;
        if (!ReadU64Safe(buf, pos, it.mtime_unix)) return false;
        if (!ReadU64Safe(buf, pos, it.last_played_unix)) return false;

        if (version >= 2) {
            if (pos >= buf.size()) return false;
            it.active_disc_index = buf[pos++];
            if (!ReadStrSafe(buf, pos, it.custom_category)) return false;
            if (pos >= buf.size()) return false;
            u8 dcount = buf[pos++];
            it.disc_paths.clear();
            it.disc_labels.clear();
            for (u8 d = 0; d < dcount; ++d) {
                std::string dp, dl;
                if (!ReadStrSafe(buf, pos, dp)) return false;
                if (!ReadStrSafe(buf, pos, dl)) return false;
                it.disc_paths.push_back(dp);
                it.disc_labels.push_back(dl);
            }
        }

        items_.push_back(it);
    }
    return true;
}

void LibraryDb::MergeScannedItems(const std::vector<LibraryItem>& scanned) {
    std::map<std::string, PreservedUserMeta> preserved;
    for (size_t i = 0; i < items_.size(); ++i) {
        PreservedUserMeta m;
        m.favorite = items_[i].favorite;
        m.play_count = items_[i].play_count;
        m.last_played = items_[i].last_played_unix;
        m.active_disc_index = items_[i].active_disc_index;
        m.custom_category = items_[i].custom_category;
        m.cover_path = items_[i].cover_path;
        preserved[items_[i].id] = m;
    }

    items_.clear();
    items_.reserve(scanned.size());
    std::map<std::string, bool> seen;
    for (size_t i = 0; i < scanned.size(); ++i) {
        if (seen.find(scanned[i].id) != seen.end()) continue;
        seen[scanned[i].id] = true;
        LibraryItem copy = scanned[i];
        std::map<std::string, PreservedUserMeta>::const_iterator mit = preserved.find(copy.id);
        if (mit != preserved.end()) {
            copy.favorite = mit->second.favorite;
            copy.play_count = mit->second.play_count;
            copy.last_played_unix = mit->second.last_played;
            if (mit->second.active_disc_index < copy.disc_count) {
                copy.active_disc_index = mit->second.active_disc_index;
            }
            copy.custom_category = mit->second.custom_category;
            if (copy.cover_path.empty() && !mit->second.cover_path.empty()) {
                copy.cover_path = mit->second.cover_path;
            }
        }
        items_.push_back(copy);
    }
}

bool LibraryDb::MergeIncrementalItems(const std::vector<LibraryItem>& delta_batch) {
    if (delta_batch.empty()) return false;
    std::map<std::string, size_t> id_to_idx;
    for (size_t i = 0; i < items_.size(); ++i) {
        id_to_idx[items_[i].id] = i;
    }

    bool changed = false;
    items_.reserve(items_.size() + delta_batch.size());
    for (size_t i = 0; i < delta_batch.size(); ++i) {
        const LibraryItem& inc = delta_batch[i];
        if (inc.id.empty()) continue;
        std::map<std::string, size_t>::iterator it = id_to_idx.find(inc.id);
        if (it != id_to_idx.end()) {
            LibraryItem& dst = items_[it->second];
            bool fav = dst.favorite;
            u32 pc = dst.play_count;
            u64 lp = dst.last_played_unix;
            u8 ad = dst.active_disc_index;
            std::string cc = dst.custom_category;
            std::string cov = dst.cover_path;

            dst = inc;
            dst.favorite = fav;
            dst.play_count = pc;
            dst.last_played_unix = lp;
            if (ad < dst.disc_count) dst.active_disc_index = ad;
            dst.custom_category = cc;
            if (dst.cover_path.empty() && !cov.empty()) {
                dst.cover_path = cov;
            }
            changed = true;
        } else {
            id_to_idx[inc.id] = items_.size();
            items_.push_back(inc);
            changed = true;
        }
    }
    return changed;
}

LibraryItem* LibraryDb::FindById(const std::string& id) {
    for (size_t i = 0; i < items_.size(); ++i) {
        if (items_[i].id == id) return &items_[i];
    }
    return NULL;
}

const LibraryItem* LibraryDb::FindById(const std::string& id) const {
    for (size_t i = 0; i < items_.size(); ++i) {
        if (items_[i].id == id) return &items_[i];
    }
    return NULL;
}

bool LibraryDb::ToggleFavorite(const std::string& id) {
    LibraryItem* it = FindById(id);
    if (!it) return false;
    it->favorite = !it->favorite;
    return true;
}

bool LibraryDb::SetActiveDisc(const std::string& id, u8 disc_index) {
    LibraryItem* it = FindById(id);
    if (!it) return false;
    u8 limit = !it->disc_paths.empty()
        ? static_cast<u8>(it->disc_paths.size())
        : (it->disc_count > 0 ? it->disc_count : 1);
    it->active_disc_index = (disc_index < limit) ? disc_index : 0;
    return true;
}

bool LibraryDb::SetCustomCategory(const std::string& id, const std::string& category_name) {
    LibraryItem* it = FindById(id);
    if (!it) return false;
    it->custom_category = TrimAscii(category_name);
    return true;
}

bool LibraryDb::RecordLaunch(const std::string& id, u64 now_unix) {
    LibraryItem* it = FindById(id);
    if (!it) return false;
    it->last_played_unix = now_unix;
    it->play_count += 1;
    return true;
}

static int CompareAsciiNoCase(const std::string& a, const std::string& b) {
    const size_t n = a.size() < b.size() ? a.size() : b.size();
    for (size_t i = 0; i < n; ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb + 32);
        if (ca != cb) return (ca < cb) ? -1 : 1;
    }
    if (a.size() != b.size()) return (a.size() < b.size()) ? -1 : 1;
    return 0;
}

struct ItemComparator {
    const std::vector<LibraryItem>* items;
    std::string mode;

    bool operator()(size_t a, size_t b) const {
        const LibraryItem& ia = (*items)[a];
        const LibraryItem& ib = (*items)[b];

        if (mode == "recent") {
            if (ia.last_played_unix != ib.last_played_unix) {
                return ia.last_played_unix > ib.last_played_unix;
            }
            if (ia.play_count != ib.play_count) {
                return ia.play_count > ib.play_count;
            }
        } else if (mode == "size") {
            if (ia.size_bytes != ib.size_bytes) {
                return ia.size_bytes > ib.size_bytes;
            }
        } else if (mode == "console") {
            int cc = CompareAsciiNoCase(ia.console_name, ib.console_name);
            if (cc != 0) return cc < 0;
        }
        int tc = CompareAsciiNoCase(ia.title, ib.title);
        if (tc != 0) return tc < 0;
        return ia.id < ib.id;
    }
};

void LibraryDb::QueryIndices(
    const std::string& filter_tab,
    const std::string& retro_console_filter,
    const std::string& search_query,
    const std::string& sort_mode,
    std::vector<size_t>& out_indices
) const {
    out_indices.clear();
    std::string q = ToLowerAscii(TrimAscii(search_query));
    std::string tab = ToLowerAscii(filter_tab);
    std::string rc = ToLowerAscii(retro_console_filter);

    for (size_t i = 0; i < items_.size(); ++i) {
        const LibraryItem& it = items_[i];

        if (tab == "xbox360" && it.category != CAT_XBOX360) continue;
        if (tab == "xbla" && it.category != CAT_XBLA) continue;
        if (tab == "xbox_og" && it.category != CAT_XBOX_OG) continue;
        if (tab == "homebrew" && it.category != CAT_HOMEBREW) continue;
        if (tab == "favorites" && !it.favorite) continue;
        if (tab == "recent" && it.last_played_unix == 0) continue;
        if (tab == "retro") {
            if (it.category != CAT_RETRO) continue;
            if (!rc.empty() && rc != "all" && ToLowerAscii(it.console_key) != rc) continue;
        }
        if (tab.compare(0, 4, "cat:") == 0) {
            std::string want_cat = tab.substr(4);
            if (ToLowerAscii(it.custom_category) != want_cat) continue;
        }

        if (!q.empty()) {
            std::string hay = ToLowerAscii(it.title + " " + it.console_name + " " + it.console_key + " " + it.custom_category);
            if (it.title_id != 0) {
                hay += " " + ToLowerAscii(FormatHexU32(it.title_id));
            }
            if (hay.find(q) == std::string::npos) continue;
        }

        out_indices.push_back(i);
    }

    ItemComparator cmp;
    cmp.items = &items_;
    cmp.mode = (tab == "recent") ? std::string("recent") : sort_mode;
    std::sort(out_indices.begin(), out_indices.end(), cmp);
}

std::string ItemConsoleFilterKey(const LibraryItem& it) {
    if (it.category == CAT_XBLA) return "xbla";
    if (it.category == CAT_HOMEBREW) return "homebrew";
    if (!it.console_key.empty()) return ToLowerAscii(it.console_key);
    if (it.category == CAT_XBOX_OG) return "xbox_og";
    return "xbox360";
}

std::string ItemConsoleFilterName(const LibraryItem& it) {
    if (it.category == CAT_XBLA) return "Xbox Live Arcade";
    if (it.category == CAT_HOMEBREW) return "Homebrew";
    if (!it.console_name.empty()) return it.console_name;
    if (it.category == CAT_XBOX_OG) return "Original Xbox";
    return "Xbox 360";
}

struct ConsoleOptionSortPred {
    static int Priority(const std::string& key) {
        if (key == "xbox360") return 0;
        if (key == "xbla") return 1;
        if (key == "xbox_og") return 2;
        if (key == "homebrew") return 99;
        return 10;
    }
    bool operator()(const ConsoleFilterOption& a, const ConsoleFilterOption& b) const {
        int pa = Priority(a.key);
        int pb = Priority(b.key);
        if (pa != pb) return pa < pb;
        return ToLowerAscii(a.name) < ToLowerAscii(b.name);
    }
};

void LibraryDb::QueryIndicesWithFilters(
    const std::set<std::string>& enabled_consoles,
    bool favorites_only,
    bool recent_only,
    const std::string& custom_category_filter,
    const std::string& search_query,
    const std::string& sort_mode,
    std::vector<size_t>& out_indices
) const {
    out_indices.clear();
    std::string q = ToLowerAscii(TrimAscii(search_query));
    std::string ccat = ToLowerAscii(TrimAscii(custom_category_filter));

    for (size_t i = 0; i < items_.size(); ++i) {
        const LibraryItem& it = items_[i];

        if (!enabled_consoles.empty()) {
            std::string key = ItemConsoleFilterKey(it);
            if (enabled_consoles.find(key) == enabled_consoles.end()) continue;
        }
        if (favorites_only && !it.favorite) continue;
        if (recent_only && it.last_played_unix == 0) continue;
        if (!ccat.empty() && ToLowerAscii(it.custom_category) != ccat) continue;

        if (!q.empty()) {
            std::string hay = ToLowerAscii(it.title + " " + it.console_name + " " + it.console_key + " " + it.custom_category);
            if (it.title_id != 0) {
                hay += " " + ToLowerAscii(FormatHexU32(it.title_id));
            }
            if (hay.find(q) == std::string::npos) continue;
        }

        out_indices.push_back(i);
    }

    ItemComparator cmp;
    cmp.items = &items_;
    cmp.mode = recent_only ? std::string("recent") : sort_mode;
    std::sort(out_indices.begin(), out_indices.end(), cmp);
}

void LibraryDb::GetPopulatedConsoles(std::vector<ConsoleFilterOption>& out_consoles) const {
    out_consoles.clear();
    std::map<std::string, ConsoleFilterOption> by_key;
    for (size_t i = 0; i < items_.size(); ++i) {
        std::string key = ItemConsoleFilterKey(items_[i]);
        std::map<std::string, ConsoleFilterOption>::iterator mit = by_key.find(key);
        if (mit == by_key.end()) {
            ConsoleFilterOption opt;
            opt.key = key;
            opt.name = ItemConsoleFilterName(items_[i]);
            opt.count = 1;
            by_key[key] = opt;
        } else {
            mit->second.count += 1;
        }
    }
    for (std::map<std::string, ConsoleFilterOption>::const_iterator it = by_key.begin(); it != by_key.end(); ++it) {
        out_consoles.push_back(it->second);
    }
    std::sort(out_consoles.begin(), out_consoles.end(), ConsoleOptionSortPred());
}

void LibraryDb::GetPopulatedRetroConsoles(std::vector<std::string>& out_keys) const {
    out_keys.clear();
    std::map<std::string, bool> seen;
    for (size_t i = 0; i < items_.size(); ++i) {
        if (items_[i].category == CAT_RETRO && !items_[i].console_key.empty()) {
            seen[items_[i].console_key] = true;
        }
    }
    for (std::map<std::string, bool>::const_iterator it = seen.begin(); it != seen.end(); ++it) {
        out_keys.push_back(it->first);
    }
}

void LibraryDb::GetPopulatedCustomCategories(std::vector<std::string>& out_cats) const {
    out_cats.clear();
    std::map<std::string, bool> seen;
    for (size_t i = 0; i < items_.size(); ++i) {
        if (!items_[i].custom_category.empty()) {
            seen[items_[i].custom_category] = true;
        }
    }
    for (std::map<std::string, bool>::const_iterator it = seen.begin(); it != seen.end(); ++it) {
        out_cats.push_back(it->first);
    }
}

} // namespace c360
