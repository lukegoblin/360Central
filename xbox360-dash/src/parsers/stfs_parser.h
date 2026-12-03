#ifndef C360_PARSERS_STFS_PARSER_H
#define C360_PARSERS_STFS_PARSER_H

#include "core/config.h"

#include <string>
#include <vector>

namespace c360 {

// Standard Xbox 360 STFS Content Type constants
static const u32 kContentTypeMarketplace   = 0x00000002; // DLC
static const u32 kContentTypeInstalledGame = 0x00004000;
static const u32 kContentTypeGamesOnDemand = 0x00007000; // GOD
static const u32 kContentTypeTitleUpdate   = 0x000B0000; // TU
static const u32 kContentTypeArcadeTitle   = 0x000D0000; // XBLA

struct StfsHeaderInfo {
    bool valid;
    std::string magic;         // "CON ", "LIVE", "PIRS"
    u32 content_type;
    u32 media_id;
    u32 title_id;
    u8  disc_number;
    u8  disc_count;
    std::string display_name;
    std::string title_name;
    u32 thumbnail_size;
    bool has_thumbnail_png;

    StfsHeaderInfo();
};

// Parse an STFS container header directly from a file path (reads <= 40 KB)
bool ParseStfsFile(const std::string& filepath, StfsHeaderInfo& out_info);

// Parse an STFS container header from an in-memory buffer
bool ParseStfsBytes(const u8* data, size_t size, StfsHeaderInfo& out_info);

// Extract the embedded PNG thumbnail (0x171A, max 16 KB) for on-console icon fallback
bool ExtractStfsThumbnailPng(const std::string& filepath, std::vector<u8>& out_png);

} // namespace c360

#endif // C360_PARSERS_STFS_PARSER_H
