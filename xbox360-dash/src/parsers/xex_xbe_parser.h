#ifndef C360_PARSERS_XEX_XBE_PARSER_H
#define C360_PARSERS_XEX_XBE_PARSER_H

#include "core/config.h"

#include <string>

namespace c360 {

struct Xex2HeaderInfo {
    bool valid;
    u32 media_id;
    u32 version;
    u32 base_version;
    u32 title_id;
    u8  disc_number;
    u8  disc_count;

    Xex2HeaderInfo();
};

struct XbeHeaderInfo {
    bool valid;
    u32 title_id;
    std::string title_name;

    XbeHeaderInfo();
};

// Parse Big-Endian Xbox 360 XEX2 header (Execution ID optional header 0x00040006)
bool ParseXex2File(const std::string& filepath, Xex2HeaderInfo& out_info);
bool ParseXex2Bytes(const u8* data, size_t size, Xex2HeaderInfo& out_info);

// Parse Little-Endian Original Xbox XBE ("XBEH") certificate header
bool ParseXbeFile(const std::string& filepath, XbeHeaderInfo& out_info);
bool ParseXbeBytes(const u8* data, size_t size, XbeHeaderInfo& out_info);

} // namespace c360

#endif // C360_PARSERS_XEX_XBE_PARSER_H
