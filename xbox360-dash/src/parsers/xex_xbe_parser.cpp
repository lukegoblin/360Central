#include "xex_xbe_parser.h"

#include <cstring>
#include <fstream>
#include <vector>

namespace c360 {

Xex2HeaderInfo::Xex2HeaderInfo()
    : valid(false),
      media_id(0),
      version(0),
      base_version(0),
      title_id(0),
      disc_number(1),
      disc_count(1) {}

XbeHeaderInfo::XbeHeaderInfo()
    : valid(false),
      title_id(0) {}

bool ParseXex2Bytes(const u8* data, size_t size, Xex2HeaderInfo& out_info) {
    out_info = Xex2HeaderInfo();
    if (!data || size < 24) return false;
    if (std::memcmp(data, "XEX2", 4) != 0) return false;

    out_info.valid = true;
    u32 opt_count = ReadBE32(data + 20);
    if (opt_count > 512) opt_count = 512;

    for (u32 i = 0; i < opt_count; ++i) {
        size_t entry_off = 24 + static_cast<size_t>(i) * 8;
        if (entry_off + 8 > size) break;

        u32 key = ReadBE32(data + entry_off);
        u32 val = ReadBE32(data + entry_off + 4);

        // Execution ID optional header (0x00040006)
        if (key == 0x00040006) {
            if (static_cast<size_t>(val) + 24 <= size) {
                const u8* exec = data + val;
                out_info.media_id     = ReadBE32(exec + 0);
                out_info.version      = ReadBE32(exec + 4);
                out_info.base_version = ReadBE32(exec + 8);
                out_info.title_id     = ReadBE32(exec + 12);
                u8 dnum = exec[18];
                u8 dcnt = exec[19];
                out_info.disc_number = (dnum == 0) ? 1 : dnum;
                out_info.disc_count  = (dcnt == 0) ? 1 : dcnt;
            }
            break;
        }
    }
    return true;
}

bool ParseXex2File(const std::string& filepath, Xex2HeaderInfo& out_info) {
    out_info = Xex2HeaderInfo();
    std::ifstream ifs(filepath.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;

    const size_t kMaxRead = 65536;
    std::vector<u8> buf(kMaxRead);
    ifs.read(reinterpret_cast<char*>(&buf[0]), static_cast<std::streamsize>(kMaxRead));
    size_t got = static_cast<size_t>(ifs.gcount());
    if (got < 24) return false;
    return ParseXex2Bytes(&buf[0], got, out_info);
}

static std::string DecodeUtf16LE(const u8* data, size_t max_bytes) {
    std::string out;
    out.reserve(max_bytes / 2);
    for (size_t i = 0; i + 1 < max_bytes; i += 2) {
        u16 ch = ReadLE16(data + i);
        if (ch == 0) break;
        if (ch >= 32 && ch <= 126) {
            out.push_back(static_cast<char>(ch));
        } else if (ch == 0x2019 || ch == 0x2018) {
            out.push_back('\'');
        } else if (ch == 0x2013 || ch == 0x2014) {
            out.push_back('-');
        }
    }
    return TrimAscii(out);
}

bool ParseXbeBytes(const u8* data, size_t size, XbeHeaderInfo& out_info) {
    out_info = XbeHeaderInfo();
    if (!data || size < 0x180) return false;
    if (std::memcmp(data, "XBEH", 4) != 0) return false;

    out_info.valid = true;
    u32 base_addr = ReadLE32(data + 0x104);
    u32 cert_addr = ReadLE32(data + 0x118);
    if (cert_addr >= base_addr) {
        u32 cert_off = cert_addr - base_addr;
        if (static_cast<size_t>(cert_off) + 0x5C <= size) {
            out_info.title_id   = ReadLE32(data + cert_off + 0x08);
            out_info.title_name = DecodeUtf16LE(data + cert_off + 0x0C, 80); // 40 UTF-16LE chars
        }
    }
    return true;
}

bool ParseXbeFile(const std::string& filepath, XbeHeaderInfo& out_info) {
    out_info = XbeHeaderInfo();
    std::ifstream ifs(filepath.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;

    const size_t kMaxRead = 32768;
    std::vector<u8> buf(kMaxRead);
    ifs.read(reinterpret_cast<char*>(&buf[0]), static_cast<std::streamsize>(kMaxRead));
    size_t got = static_cast<size_t>(ifs.gcount());
    if (got < 0x180) return false;
    return ParseXbeBytes(&buf[0], got, out_info);
}

} // namespace c360
