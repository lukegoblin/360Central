#include "stfs_parser.h"

#include <cstring>
#include <fstream>

namespace c360 {

StfsHeaderInfo::StfsHeaderInfo()
    : valid(false),
      content_type(0),
      media_id(0),
      title_id(0),
      disc_number(1),
      disc_count(1),
      thumbnail_size(0),
      has_thumbnail_png(false) {}

static std::string DecodeUtf16BE(const u8* data, size_t max_bytes) {
    std::string out;
    out.reserve(max_bytes / 2);
    for (size_t i = 0; i + 1 < max_bytes; i += 2) {
        u16 ch = ReadBE16(data + i);
        if (ch == 0) break;
        if (ch >= 32 && ch <= 126) {
            out.push_back(static_cast<char>(ch));
        } else if (ch == 0x2122) {
            // Skip TM symbol for cleaner titles
        } else if (ch == 0x00AE) {
            // Skip (R) symbol
        } else if (ch == 0x2019 || ch == 0x2018) {
            out.push_back('\'');
        } else if (ch == 0x2013 || ch == 0x2014) {
            out.push_back('-');
        } else if (ch > 126) {
            // Map common Latin-1 accented letters or skip
            if (ch == 0x00E9 || ch == 0x00E8) out.push_back('e');
            else if (ch == 0x00C9) out.push_back('E');
            else if (ch == 0x00F1) out.push_back('n');
            else if (ch == 0x00FC) out.push_back('u');
            else out.push_back(' ');
        }
    }
    return TrimAscii(out);
}

bool ParseStfsBytes(const u8* data, size_t size, StfsHeaderInfo& out_info) {
    out_info = StfsHeaderInfo();
    if (!data || size < 0x420) return false;

    bool magic_ok = (std::memcmp(data, "CON ", 4) == 0) ||
                    (std::memcmp(data, "LIVE", 4) == 0) ||
                    (std::memcmp(data, "PIRS", 4) == 0);
    if (!magic_ok) return false;

    out_info.valid = true;
    out_info.magic.assign(reinterpret_cast<const char*>(data), 4);
    out_info.content_type = ReadBE32(data + 0x344);
    out_info.media_id     = ReadBE32(data + 0x354);
    out_info.title_id     = ReadBE32(data + 0x360);

    if (size >= 0x36A) {
        u8 dnum = data[0x368];
        u8 dcnt = data[0x369];
        out_info.disc_number = (dnum == 0) ? 1 : dnum;
        out_info.disc_count  = (dcnt == 0) ? 1 : dcnt;
    }

    if (size >= 0x411 + 0x100) {
        out_info.display_name = DecodeUtf16BE(data + 0x411, 0x100);
    }
    if (size >= 0x1691 + 0x80) {
        out_info.title_name = DecodeUtf16BE(data + 0x1691, 0x80);
    }
    if (out_info.display_name.empty()) {
        out_info.display_name = out_info.title_name;
    }
    if (out_info.title_name.empty()) {
        out_info.title_name = out_info.display_name;
    }

    if (size >= 0x171A + 8) {
        u32 thumb_sz = ReadBE32(data + 0x1712);
        if (thumb_sz > 8 && thumb_sz <= 0x4000 && (0x171A + thumb_sz) <= size) {
            static const u8 kPngSig[4] = { 0x89, 0x50, 0x4E, 0x47 };
            if (std::memcmp(data + 0x171A, kPngSig, 4) == 0) {
                out_info.thumbnail_size = thumb_sz;
                out_info.has_thumbnail_png = true;
            }
        }
    }
    return true;
}

bool ParseStfsFile(const std::string& filepath, StfsHeaderInfo& out_info) {
    out_info = StfsHeaderInfo();
    std::ifstream ifs(filepath.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;

    const size_t kMaxRead = 0x6000; // 24 KB covers metadata + embedded 16 KB thumbnail
    std::vector<u8> buf(kMaxRead);
    ifs.read(reinterpret_cast<char*>(&buf[0]), static_cast<std::streamsize>(kMaxRead));
    std::streamsize got = ifs.gcount();
    if (got < 0x420) return false;
    return ParseStfsBytes(&buf[0], static_cast<size_t>(got), out_info);
}

bool ExtractStfsThumbnailPng(const std::string& filepath, std::vector<u8>& out_png) {
    out_png.clear();
    std::ifstream ifs(filepath.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;

    const size_t kMaxRead = 0x6000;
    std::vector<u8> buf(kMaxRead);
    ifs.read(reinterpret_cast<char*>(&buf[0]), static_cast<std::streamsize>(kMaxRead));
    size_t got = static_cast<size_t>(ifs.gcount());
    if (got < 0x1722) return false;

    StfsHeaderInfo info;
    if (!ParseStfsBytes(&buf[0], got, info) || !info.has_thumbnail_png) return false;

    out_png.assign(buf.begin() + 0x171A, buf.begin() + 0x171A + info.thumbnail_size);
    return !out_png.empty();
}

} // namespace c360
