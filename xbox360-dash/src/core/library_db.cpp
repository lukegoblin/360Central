#include "library_db.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>

namespace c360 {

static const char kDbMagic[8] = { 'C', '3', '6', '0', 'D', 'B', '0', '1' };
static const u32  kDbVersion  = 1;

LibraryItem::LibraryItem()
    : category(CAT_XBOX360),
      launch_kind(LAUNCH_XEX_DIRECT),
      title_id(0),
      media_id(0),
      content_type(0),
      disc_number(1),
      disc_count(1),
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
    if (!ReadU32Safe(buf, pos, version) || version != kDbVersion) return false;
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

        items_.push_back(it);
    }
    return true;
}

void LibraryDb::MergeScannedItems(const std::vector<LibraryItem>& scanned) {
    struct UserMeta {
        bool favorite;
        u32 play_count;
        u64 last_played;
    };
    std::map<std::string, UserMeta> preserved;
    for (size_t i = 0; i < items_.size(); ++i) {
        UserMeta m;
        m.favorite = items_[i].favorite;
        m.play_count = items_[i].play_count;
        m.last_played = items_[i].last_played_unix;
        preserved[items_[i].id] = m;
    }

    items_.clear();
    items_.reserve(scanned.size());
    std::map<std::string, bool> seen;
    for (size_t i = 0; i < scanned.size(); ++i) {
        if (seen.find(scanned[i].id) != seen.end()) continue;
        seen[scanned[i].id] = true;
        LibraryItem copy = scanned[i];
        std::map<std::string, UserMeta>::const_iterator mit = preserved.find(copy.id);
        if (mit != preserved.end()) {
            copy.favorite = mit->second.favorite;
            copy.play_count = mit->second.play_count;
            copy.last_played_unix = mit->second.last_played;
        }
        items_.push_back(copy);
    }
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

bool LibraryDb::RecordLaunch(const std::string& id, u64 now_unix) {
    LibraryItem* it = FindById(id);
    if (!it) return false;
    it->last_played_unix = now_unix;
    it->play_count += 1;
    return true;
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
            std::string ca = ToLowerAscii(ia.console_name);
            std::string cb = ToLowerAscii(ib.console_name);
            if (ca != cb) return ca < cb;
        }
        std::string ta = ToLowerAscii(ia.title);
        std::string tb = ToLowerAscii(ib.title);
        if (ta != tb) return ta < tb;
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

        if (!q.empty()) {
            std::string hay = ToLowerAscii(it.title + " " + it.console_name + " " + it.console_key);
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

} // namespace c360
