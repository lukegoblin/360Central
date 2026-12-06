#ifndef C360_CORE_LIBRARY_DB_H
#define C360_CORE_LIBRARY_DB_H

#include "config.h"

#include <set>
#include <string>
#include <vector>

namespace c360 {

// Unified game/title categories across Xbox 360, Original Xbox, Homebrew, and Salvia Retro
enum TitleCategory {
    CAT_XBOX360  = 0,
    CAT_XBLA     = 1,
    CAT_XBOX_OG  = 2,
    CAT_RETRO    = 3,
    CAT_HOMEBREW = 4
};

// Concrete launch mechanism used by src/launcher/launcher.cpp
enum LaunchKind {
    LAUNCH_STFS_GOD    = 0, // Xbox 360 GOD container (Content/.../00007000/...)
    LAUNCH_STFS_XBLA   = 1, // Xbox 360 XBLA container (Content/.../000D0000/...)
    LAUNCH_XEX_DIRECT  = 2, // Loose default.xex or Homebrew .xex
    LAUNCH_XBE_OG      = 3, // Original Xbox default.xbe
    LAUNCH_SALVIA_ROM  = 4  // Retro ROM handed off to Apps/Salvia/Salvia.xex
};

struct LibraryItem {
    std::string id;            // Stable unique key (e.g. "x360:4D5307E6", "salvia:snes:Super Metroid.sfc")
    std::string title;         // Human-readable display title
    std::string console_key;   // Matches shared/consoles.json key ("xbox360", "xbox_og", "snes", "n64", "homebrew")
    std::string console_name;  // Display badge ("Xbox 360", "SNES", "Nintendo 64", "Homebrew")
    TitleCategory category;
    LaunchKind launch_kind;

    std::string launch_path;   // Full Xbox device path to GOD file, default.xex, default.xbe, or ROM
    std::string drive_root;    // Mounted drive prefix ("Usb0:", "Hdd1:", etc.)
    std::string cover_path;    // Cached boxart path if present on disk (empty if none)

    u32 title_id;              // Xbox 360 / OG Title ID (0 for retro ROMs)
    u32 media_id;              // Xbox 360 Media ID
    u32 content_type;          // STFS content type (0x00007000, 0x000D0000, etc.)
    u8  disc_number;           // 1-based disc number
    u8  disc_count;            // Total discs
    u8  active_disc_index;     // 0-based active disc index when disc_count > 1
    u16 dlc_count;             // Detected DLC packages for this Title ID
    u16 tu_count;              // Detected Title Updates for this Title ID

    std::vector<std::string> disc_paths;   // Ordered launch paths for multi-disc titles (Disc 1..N)
    std::vector<std::string> disc_labels;  // Display labels ("Disc 1", "Disc 2", ...)
    std::string custom_category;           // Optional user-assigned category ("Co-op", "Backlog", ...)

    u64 size_bytes;
    u64 mtime_unix;
    u64 last_played_unix;
    u32 play_count;
    bool favorite;
    bool has_embedded_icon;    // True when STFS container has an embedded PNG thumbnail

    LibraryItem();
};

struct ConsoleFilterOption {
    std::string key;
    std::string name;
    size_t count;

    ConsoleFilterOption() : count(0) {}
};

// Canonical per-console filter key for an item (e.g. "xbox360", "xbla", "xbox_og", "n64", "snes", "ps1", "homebrew")
std::string ItemConsoleFilterKey(const LibraryItem& it);
std::string ItemConsoleFilterName(const LibraryItem& it);
// High-speed, zero-dependency, endian-safe binary library cache ("Apps/360Central/library.db").
// Loads 5,000+ entries in < 30ms on Xbox 360 while preserving favorites and play history across rescans.
class LibraryDb {
public:
    LibraryDb();

    bool Load(const std::string& db_path);
    bool Save(const std::string& db_path) const;

    const std::vector<LibraryItem>& Items() const { return items_; }
    std::vector<LibraryItem>& MutableItems() { return items_; }

    // Merge freshly scanned items while preserving user metadata (favorites, play_count, last_played)
    void MergeScannedItems(const std::vector<LibraryItem>& scanned);

    // Incrementally add/update a partial scan batch WITHOUT clearing already-cached items
    bool MergeIncrementalItems(const std::vector<LibraryItem>& delta_batch);

    // Lookup / mutate helpers
    LibraryItem* FindById(const std::string& id);
    const LibraryItem* FindById(const std::string& id) const;
    bool ToggleFavorite(const std::string& id);
    bool SetActiveDisc(const std::string& id, u8 disc_index);
    bool SetCustomCategory(const std::string& id, const std::string& category_name);
    bool RecordLaunch(const std::string& id, u64 now_unix);

    // Filter & sort views for the 60fps UI
    // filter_tab: "all", "xbox360", "xbla", "xbox_og", "retro", "homebrew", "favorites", "recent"
    // retro_console_filter: "" (all retro) or a specific console_key like "snes", "n64"
    // search_query: case-insensitive substring match against title/console_name/title_id
    // sort_mode: "title", "recent", "console", "size"
    void QueryIndices(
        const std::string& filter_tab,
        const std::string& retro_console_filter,
        const std::string& search_query,
        const std::string& sort_mode,
        std::vector<size_t>& out_indices
    ) const;

    // Per-console multi-checkbox filter query (Aurora-style, zero generic "Retro" bucket):
    // enabled_consoles: empty = all consoles; non-empty = only checked console keys ("xbox360", "n64", "snes", ...)
    void QueryIndicesWithFilters(
        const std::set<std::string>& enabled_consoles,
        bool favorites_only,
        bool recent_only,
        const std::string& custom_category_filter,
        const std::string& search_query,
        const std::string& sort_mode,
        std::vector<size_t>& out_indices
    ) const;

    // Collect every distinct populated console (Xbox 360, XBLA, OG Xbox, N64, SNES, PS1, GBA, etc.)
    void GetPopulatedConsoles(std::vector<ConsoleFilterOption>& out_consoles) const;

    // Collect distinct retro console keys present in the library (sorted alphabetically)
    void GetPopulatedRetroConsoles(std::vector<std::string>& out_keys) const;

    // Collect distinct user-assigned custom categories present in the library (sorted alphabetically)
    void GetPopulatedCustomCategories(std::vector<std::string>& out_cats) const;

private:
    std::vector<LibraryItem> items_;
};

const char* CategoryToString(TitleCategory cat);
const char* LaunchKindToString(LaunchKind kind);

} // namespace c360

#endif // C360_CORE_LIBRARY_DB_H
