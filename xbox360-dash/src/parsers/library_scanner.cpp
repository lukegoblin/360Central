#include "library_scanner.h"
#include "launcher/multi_disc.h"
#include "stfs_parser.h"
#include "xex_xbe_parser.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <set>

#if defined(_XBOX)
#include <xtl.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__XSDK__)
#include <pthread.h>
#include "xsdk/thread.h"
#endif

namespace c360 {

ScanProgress::ScanProgress()
    : running(false),
      completed(false),
      items_found(0),
      folders_scanned(0) {}

typedef std::map<std::string, std::string> CoverIndex;

static void BuildCoverIndex(const std::string& dir_path, CoverIndex& out_index) {
    out_index.clear();
    if (dir_path.empty()) return;
    std::vector<DirEntry> entries;
    if (!ListDirectoryFast(dir_path, entries, false)) return;
    for (size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].is_dir || IsIgnorableDotfile(entries[i].name)) continue;
        std::string ext = GetExtensionLower(entries[i].name);
        if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".dds") {
            out_index[ToLowerAscii(entries[i].name)] = entries[i].full_path;
        }
    }
}

struct PartialPublishCtx {
    ScanProgress* progress_out;
    ScanProgressCallback on_progress;
    ScanPartialCallback on_partial;
    void* progress_ctx;
    size_t last_published_count;
    std::string active_stage;

    PartialPublishCtx()
        : progress_out(NULL),
          on_progress(NULL),
          on_partial(NULL),
          progress_ctx(NULL),
          last_published_count(0) {}
};

static void EmitScanProgress(
    ScanProgress* progress_out,
    ScanProgressCallback on_progress,
    void* progress_ctx,
    const std::string& stage,
    u32 items_found,
    bool bump_folder
) {
    if (!progress_out) return;
    progress_out->current_stage = stage;
    progress_out->items_found = items_found;
    if (bump_folder) progress_out->folders_scanned += 1;
    if (on_progress) on_progress(progress_ctx, *progress_out);
}

static void MaybeFlushPartialDelta(
    PartialPublishCtx* pctx,
    const std::vector<LibraryItem>& all_items,
    bool force
) {
    if (!pctx) return;
    size_t total = all_items.size();
    if (total <= pctx->last_published_count) return;
    size_t delta_count = total - pctx->last_published_count;
    size_t threshold = (pctx->last_published_count == 0) ? 12u : 50u;
    if (!force && delta_count < threshold) return;

    if (pctx->progress_out) {
        EmitScanProgress(
            pctx->progress_out, pctx->on_progress, pctx->progress_ctx,
            pctx->active_stage, static_cast<u32>(total), false
        );
    }
    if (pctx->on_partial) {
        std::vector<LibraryItem> delta(all_items.begin() + pctx->last_published_count, all_items.end());
        pctx->last_published_count = total;
        pctx->on_partial(pctx->progress_ctx, delta);
    } else {
        pctx->last_published_count = total;
    }
}

static std::string BuildAssetKeyFromTitle(const std::string& raw) {
    // Matches desktop asset key sanitation for Apps/360Central/cache/assets/
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(raw[i]);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out.push_back(static_cast<char>(c));
        } else if (c == ' ') {
            out.push_back('_');
        }
    }
    if (out.size() > 64) out.resize(64);
    return out;
}

static std::string BuildUnderscoreSanitizedKey(const std::string& raw) {
    // Matches desktop Python re.sub(r'[^0-9A-Za-z_-]', '_', s)[:64]
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(raw[i]);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    if (out.size() > 64) out.resize(64);
    return out;
}

static std::string StripRegionTagsSimple(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    int paren = 0, brack = 0;
    for (size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (c == '(') { ++paren; continue; }
        if (c == ')' && paren > 0) { --paren; continue; }
        if (c == '[') { ++brack; continue; }
        if (c == ']' && brack > 0) { --brack; continue; }
        if (paren == 0 && brack == 0) out.push_back(c);
    }
    return TrimAscii(out);
}

static std::string LookupCoverIndex(const CoverIndex& idx, const std::string& stem_lower, const char* const* exts, size_t ext_count) {
    if (idx.empty() || stem_lower.empty()) return "";
    for (size_t e = 0; e < ext_count; ++e) {
        CoverIndex::const_iterator it = idx.find(stem_lower + exts[e]);
        if (it != idx.end()) return it->second;
    }
    return "";
}

static std::string ResolveCachedCover(
    const CoverIndex& primary_cov,
    const CoverIndex& global_cov,
    const std::string& console_key,
    u32 title_id,
    const std::string& title,
    const CoverIndex* salvia_box2d_cov = NULL,
    const std::string& raw_filename_stem = ""
) {
    static const char* const kExts[] = { ".png", ".jpg", ".jpeg", ".bmp", ".dds" };

    if (!primary_cov.empty() || !global_cov.empty()) {
        std::vector<std::string> stems;
        stems.reserve(8);
        std::string con_lo = ToLowerAscii(console_key);
        if (title_id != 0) {
            std::string hex_lo = ToLowerAscii(FormatHexU32(title_id));
            stems.push_back(con_lo + "_" + hex_lo + "_boxart");
            stems.push_back(hex_lo + "_boxart");
            stems.push_back(hex_lo);
        }
        std::string clean_lo = ToLowerAscii(BuildAssetKeyFromTitle(title));
        if (!clean_lo.empty()) {
            stems.push_back(con_lo + "_" + clean_lo + "_boxart");
        }
        std::string us_lo = ToLowerAscii(BuildUnderscoreSanitizedKey(title));
        if (!us_lo.empty() && us_lo != clean_lo) {
            stems.push_back(con_lo + "_" + us_lo + "_boxart");
        }
        std::string stripped = StripRegionTagsSimple(title);
        if (!stripped.empty() && stripped != title) {
            std::string sk_lo = ToLowerAscii(BuildAssetKeyFromTitle(stripped));
            if (!sk_lo.empty() && sk_lo != clean_lo) {
                stems.push_back(con_lo + "_" + sk_lo + "_boxart");
            }
        }
        if (!raw_filename_stem.empty()) {
            std::string rk_lo = ToLowerAscii(BuildAssetKeyFromTitle(raw_filename_stem));
            if (!rk_lo.empty() && rk_lo != clean_lo) {
                stems.push_back(con_lo + "_" + rk_lo + "_boxart");
            }
        }

        if (!primary_cov.empty()) {
            for (size_t i = 0; i < stems.size(); ++i) {
                std::string hit = LookupCoverIndex(primary_cov, stems[i], kExts, 5);
                if (!hit.empty()) return hit;
            }
        }
        if (!global_cov.empty()) {
            for (size_t i = 0; i < stems.size(); ++i) {
                std::string hit = LookupCoverIndex(global_cov, stems[i], kExts, 5);
                if (!hit.empty()) return hit;
            }
        }
    }

    // Fallback: Salvia 360's own box2d artwork directory (in-RAM index, zero disk stat!)
    if (salvia_box2d_cov && !salvia_box2d_cov->empty() && !raw_filename_stem.empty()) {
        std::string hit = LookupCoverIndex(*salvia_box2d_cov, ToLowerAscii(raw_filename_stem), kExts, 3);
        if (!hit.empty()) return hit;
    }
    return "";
}

static std::string CleanRomDisplayTitle(const std::string& filename) {
    std::string stem = StripExtension(filename);
    // Trim trailing noisy tags only if desired — keep region/disc readable, clean underscores
    for (size_t i = 0; i < stem.size(); ++i) {
        if (stem[i] == '_') stem[i] = ' ';
    }
    return TrimAscii(stem);
}

static bool HasSupportedExtension(const std::string& filename, const std::vector<std::string>& exts) {
    std::string ext = GetExtensionLower(filename);
    if (ext.empty()) return false;
    for (size_t i = 0; i < exts.size(); ++i) {
        if (exts[i] == ext) return true;
    }
    return false;
}

static void ScanStfsContentTree(
    const std::string& drive_root,
    const std::string& content_dir,
    const CoverIndex& primary_cov,
    const CoverIndex& global_cov,
    std::vector<LibraryItem>& out_items,
    std::map<u32, u16>& dlc_counts,
    std::map<u32, u16>& tu_counts,
    PartialPublishCtx* pctx
) {
    if (!DirExists(content_dir)) return;

    std::vector<DirEntry> tid_dirs;
    if (!ListDirectoryFast(content_dir, tid_dirs, false)) return;

    for (size_t i = 0; i < tid_dirs.size(); ++i) {
        if (!tid_dirs[i].is_dir || IsIgnorableDotfile(tid_dirs[i].name)) continue;
        if (tid_dirs[i].name.size() != 8) continue;

        std::vector<DirEntry> type_dirs;
        if (!ListDirectoryFast(tid_dirs[i].full_path, type_dirs, false)) continue;

        for (size_t t = 0; t < type_dirs.size(); ++t) {
            if (!type_dirs[t].is_dir) continue;
            std::string type_low = ToLowerAscii(type_dirs[t].name);

            std::vector<DirEntry> files;
            if (!ListDirectoryFast(type_dirs[t].full_path, files, false)) continue;

            for (size_t f = 0; f < files.size(); ++f) {
                if (files[f].is_dir || IsIgnorableDotfile(files[f].name)) continue;
                // Skip .data folders' internal parts; STFS headers are top-level files inside 00007000/000D0000/etc.
                StfsHeaderInfo stfs;
                if (!ParseStfsFile(files[f].full_path, stfs)) continue;

                u32 tid = stfs.title_id;
                if (type_low == "00000002" || stfs.content_type == kContentTypeMarketplace) {
                    if (tid != 0) dlc_counts[tid] += 1;
                    continue;
                }
                if (type_low == "000b0000" || stfs.content_type == kContentTypeTitleUpdate) {
                    if (tid != 0) tu_counts[tid] += 1;
                    continue;
                }
                if (type_low != "00007000" && type_low != "000d0000" &&
                    stfs.content_type != kContentTypeGamesOnDemand &&
                    stfs.content_type != kContentTypeArcadeTitle) {
                    continue;
                }

                LibraryItem it;
                bool is_xbla = (type_low == "000d0000" || stfs.content_type == kContentTypeArcadeTitle);
                it.category = is_xbla ? CAT_XBLA : CAT_XBOX360;
                it.launch_kind = is_xbla ? LAUNCH_STFS_XBLA : LAUNCH_STFS_GOD;
                it.console_key = "xbox360";
                it.console_name = is_xbla ? "Xbox Live Arcade" : "Xbox 360";
                it.title_id = tid;
                it.media_id = stfs.media_id;
                it.content_type = stfs.content_type;
                it.disc_number = stfs.disc_number;
                it.disc_count = stfs.disc_count;
                it.title = !stfs.display_name.empty() ? stfs.display_name : tid_dirs[i].name;
                it.launch_path = files[f].full_path;
                it.drive_root = drive_root;
                it.mtime_unix = files[f].mtime_unix;
                it.has_embedded_icon = stfs.has_thumbnail_png;
                it.size_bytes = files[f].size_bytes;
                it.id = std::string(is_xbla ? "xbla:" : "god:") + FormatHexU32(tid) + ":" + files[f].name;
                it.cover_path = ResolveCachedCover(primary_cov, global_cov, "xbox360", tid, it.title);

                out_items.push_back(it);
                MaybeFlushPartialDelta(pctx, out_items, false);
            }
        }
    }
}

static bool IsEightCharHexDir(const std::string& name) {
    if (name.size() != 8) return false;
    for (size_t i = 0; i < 8; ++i) {
        char c = name[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok) return false;
    }
    return true;
}

static void ScanXbox360GamesFolder(
    const std::string& drive_root,
    const std::string& games_dir,
    const CoverIndex& primary_cov,
    const CoverIndex& global_cov,
    std::vector<LibraryItem>& out_items,
    std::map<u32, u16>& dlc_counts,
    std::map<u32, u16>& tu_counts,
    PartialPublishCtx* pctx
) {
    if (!DirExists(games_dir)) return;

    std::vector<DirEntry> entries;
    if (!ListDirectoryFast(games_dir, entries, false)) return;

    for (size_t i = 0; i < entries.size(); ++i) {
        if (IsIgnorableDotfile(entries[i].name)) continue;

        if (!entries[i].is_dir) {
            // Direct STFS GOD header placed in Games Xbox360/
            StfsHeaderInfo stfs;
            if (ParseStfsFile(entries[i].full_path, stfs) &&
                (stfs.content_type == kContentTypeGamesOnDemand || stfs.content_type == kContentTypeArcadeTitle)) {
                LibraryItem it;
                bool is_xbla = (stfs.content_type == kContentTypeArcadeTitle);
                it.category = is_xbla ? CAT_XBLA : CAT_XBOX360;
                it.launch_kind = is_xbla ? LAUNCH_STFS_XBLA : LAUNCH_STFS_GOD;
                it.console_key = "xbox360";
                it.console_name = is_xbla ? "Xbox Live Arcade" : "Xbox 360";
                it.title_id = stfs.title_id;
                it.media_id = stfs.media_id;
                it.content_type = stfs.content_type;
                it.disc_number = stfs.disc_number;
                it.disc_count = stfs.disc_count;
                it.title = !stfs.display_name.empty() ? stfs.display_name : entries[i].name;
                it.launch_path = entries[i].full_path;
                it.drive_root = drive_root;
                it.mtime_unix = entries[i].mtime_unix;
                it.has_embedded_icon = stfs.has_thumbnail_png;
                it.size_bytes = entries[i].size_bytes;
                it.id = "god360:" + FormatHexU32(stfs.title_id) + ":" + entries[i].name;
                it.cover_path = ResolveCachedCover(primary_cov, global_cov, "xbox360", stfs.title_id, it.title);
                out_items.push_back(it);
                MaybeFlushPartialDelta(pctx, out_items, false);
            }
            continue;
        }

        // Check for extracted loose default.xex inside subfolder
        std::string default_xex = JoinPath(entries[i].full_path, "default.xex");
        if (FileExists(default_xex)) {
            Xex2HeaderInfo xex;
            ParseXex2File(default_xex, xex);
            LibraryItem it;
            it.category = CAT_XBOX360;
            it.launch_kind = LAUNCH_XEX_DIRECT;
            it.console_key = "xbox360";
            it.console_name = "Xbox 360";
            it.title = entries[i].name;
            it.title_id = xex.valid ? xex.title_id : 0;
            it.media_id = xex.valid ? xex.media_id : 0;
            it.disc_number = xex.valid ? xex.disc_number : 1;
            it.disc_count = xex.valid ? xex.disc_count : 1;
            it.launch_path = default_xex;
            it.drive_root = drive_root;
            it.mtime_unix = entries[i].mtime_unix;
            it.size_bytes = 0;
            it.id = "xex:" + (it.title_id ? FormatHexU32(it.title_id) : ToLowerAscii(entries[i].name)) + ":" + entries[i].name;
            it.cover_path = ResolveCachedCover(primary_cov, global_cov, "xbox360", it.title_id, it.title);
            out_items.push_back(it);
            MaybeFlushPartialDelta(pctx, out_items, false);
            continue;
        }

        // Also check nested GOD / iso2god folder layouts:
        //  (a) Games/<GameName>/<GOD_file>
        //  (b) Games/<GameName>/<8-char TitleID>/00007000/<GOD_file> (standard iso2god output!)
        std::vector<DirEntry> sub;
        if (ListDirectoryFast(entries[i].full_path, sub, false)) {
            bool found_nested_tid_dir = false;
            for (size_t s = 0; s < sub.size(); ++s) {
                if (sub[s].is_dir && IsEightCharHexDir(sub[s].name)) {
                    found_nested_tid_dir = true;
                } else if (!sub[s].is_dir && !IsIgnorableDotfile(sub[s].name)) {
                    StfsHeaderInfo stfs;
                    if (ParseStfsFile(sub[s].full_path, stfs) &&
                        (stfs.content_type == kContentTypeGamesOnDemand || stfs.content_type == kContentTypeArcadeTitle)) {
                        LibraryItem it;
                        bool is_xbla = (stfs.content_type == kContentTypeArcadeTitle);
                        it.category = is_xbla ? CAT_XBLA : CAT_XBOX360;
                        it.launch_kind = is_xbla ? LAUNCH_STFS_XBLA : LAUNCH_STFS_GOD;
                        it.console_key = "xbox360";
                        it.console_name = is_xbla ? "Xbox Live Arcade" : "Xbox 360";
                        it.title_id = stfs.title_id;
                        it.media_id = stfs.media_id;
                        it.content_type = stfs.content_type;
                        it.disc_number = stfs.disc_number;
                        it.disc_count = stfs.disc_count;
                        it.title = !stfs.display_name.empty() ? stfs.display_name : entries[i].name;
                        it.launch_path = sub[s].full_path;
                        it.drive_root = drive_root;
                        it.mtime_unix = sub[s].mtime_unix;
                        it.has_embedded_icon = stfs.has_thumbnail_png;
                        it.size_bytes = sub[s].size_bytes;
                        it.id = "godfolder:" + FormatHexU32(stfs.title_id) + ":" + sub[s].name;
                        it.cover_path = ResolveCachedCover(primary_cov, global_cov, "xbox360", stfs.title_id, it.title);
                        out_items.push_back(it);
                        MaybeFlushPartialDelta(pctx, out_items, false);
                    }
                }
            }
            if (found_nested_tid_dir) {
                ScanStfsContentTree(drive_root, entries[i].full_path, primary_cov, global_cov,
                                    out_items, dlc_counts, tu_counts, pctx);
            }
        }
    }
}

static void ScanXboxOgFolder(
    const std::string& drive_root,
    const std::string& og_dir,
    const CoverIndex& primary_cov,
    const CoverIndex& global_cov,
    std::vector<LibraryItem>& out_items,
    PartialPublishCtx* pctx
) {
    if (!DirExists(og_dir)) return;

    std::vector<DirEntry> entries;
    if (!ListDirectoryFast(og_dir, entries, false)) return;

    for (size_t i = 0; i < entries.size(); ++i) {
        if (!entries[i].is_dir || IsIgnorableDotfile(entries[i].name)) continue;

        std::string xbe_path = JoinPath(entries[i].full_path, "default.xbe");
        if (!FileExists(xbe_path)) continue;

        XbeHeaderInfo xbe;
        ParseXbeFile(xbe_path, xbe);

        LibraryItem it;
        it.category = CAT_XBOX_OG;
        it.launch_kind = LAUNCH_XBE_OG;
        it.console_key = "xbox_og";
        it.console_name = "Original Xbox";
        it.title_id = xbe.valid ? xbe.title_id : 0;
        it.title = (xbe.valid && !xbe.title_name.empty()) ? xbe.title_name : entries[i].name;
        it.launch_path = xbe_path;
        it.drive_root = drive_root;
        it.mtime_unix = entries[i].mtime_unix;
        it.size_bytes = 0;
        it.id = "xog:" + (it.title_id ? FormatHexU32(it.title_id) : ToLowerAscii(entries[i].name)) + ":" + entries[i].name;
        it.cover_path = ResolveCachedCover(primary_cov, global_cov, "xbox_og", it.title_id, it.title);
        out_items.push_back(it);
        MaybeFlushPartialDelta(pctx, out_items, false);
    }
}

static void ScanHomebrewFolder(
    const std::string& drive_root,
    const std::string& hb_dir,
    const CoverIndex& primary_cov,
    const CoverIndex& global_cov,
    std::vector<LibraryItem>& out_items,
    PartialPublishCtx* pctx
) {
    if (!DirExists(hb_dir)) return;

    std::vector<DirEntry> entries;
    if (!ListDirectoryFast(hb_dir, entries, false)) return;

    for (size_t i = 0; i < entries.size(); ++i) {
        if (!entries[i].is_dir || IsIgnorableDotfile(entries[i].name)) continue;

        std::string found_xex = JoinPath(entries[i].full_path, "default.xex");
        if (!FileExists(found_xex)) {
            found_xex = "";
            std::vector<DirEntry> sub;
            if (ListDirectoryFast(entries[i].full_path, sub, false)) {
                for (size_t s = 0; s < sub.size(); ++s) {
                    if (!sub[s].is_dir && GetExtensionLower(sub[s].name) == ".xex") {
                        found_xex = sub[s].full_path;
                        break;
                    }
                }
            }
        }
        if (found_xex.empty()) continue;

        Xex2HeaderInfo xex;
        ParseXex2File(found_xex, xex);

        LibraryItem it;
        it.category = CAT_HOMEBREW;
        it.launch_kind = LAUNCH_XEX_DIRECT;
        it.console_key = "homebrew";
        it.console_name = "Homebrew";
        it.title = entries[i].name;
        it.title_id = xex.valid ? xex.title_id : 0;
        it.launch_path = found_xex;
        it.drive_root = drive_root;
        it.mtime_unix = entries[i].mtime_unix;
        it.size_bytes = 0;
        it.id = "hb:" + ToLowerAscii(entries[i].name);
        it.cover_path = ResolveCachedCover(primary_cov, global_cov, "homebrew", it.title_id, it.title);
        out_items.push_back(it);
        MaybeFlushPartialDelta(pctx, out_items, false);
    }
}

static bool IsBiosOrSystemRomFile(const std::string& filename) {
    if (filename.empty()) return true;
    // Skip Salvia / BIOS Updater marker files such as "@bios-only" or "@bios-only.txt"
    if (filename[0] == '@') return true;

    std::string lo_full = ToLowerAscii(filename);
    std::string lo_stem = ToLowerAscii(StripExtension(filename));
    if (lo_stem.empty()) return true;

    // Explicit BIOS-only marker / token checks
    if (lo_full.find("@bios") != std::string::npos ||
        lo_full.find("bios-only") != std::string::npos ||
        lo_full.find("bios_only") != std::string::npos ||
        lo_full.find("[bios]") != std::string::npos ||
        lo_full.find("(bios)") != std::string::npos ||
        lo_stem == "bios" ||
        lo_stem.compare(0, 5, "bios_") == 0 ||
        lo_stem.compare(0, 5, "bios-") == 0 ||
        lo_stem.compare(0, 4, "scph") == 0 ||
        lo_stem.compare(0, 7, "syscard") == 0 ||
        lo_stem.compare(0, 6, "panafz") == 0 ||
        lo_stem.compare(0, 8, "uni-bios") == 0) {
        return true;
    }
    if (lo_stem.size() >= 5 &&
        (lo_stem.compare(lo_stem.size() - 5, 5, "_bios") == 0 ||
         lo_stem.compare(lo_stem.size() - 5, 5, "-bios") == 0 ||
         lo_stem.compare(lo_stem.size() - 4, 4, "bios") == 0)) {
        // Common arcade BIOS archives end with "bios" (stvbios, awbios, galgbios, macsbios, etc.)
        if (lo_stem == "stvbios" || lo_stem == "awbios" || lo_stem == "galgbios" ||
            lo_stem == "macsbios" || lo_stem == "gba_bios" || lo_stem == "gb_bios" ||
            lo_stem == "gbc_bios" || lo_stem == "sgb_bios" || lo_stem == "cd_bios" ||
            lo_stem.compare(lo_stem.size() - 5, 5, "_bios") == 0 ||
            lo_stem.compare(lo_stem.size() - 5, 5, "-bios") == 0) {
            return true;
        }
    }

    // Standard FBNeo / MAME / Neo Geo / console BIOS archive stems installed by Salvia BIOS Updater
    static const char* kBiosStems[] = {
        "neogeo", "neocdz", "neocd", "neogeocd",
        "pgm", "skns", "qsound", "qsound_hle",
        "decocass", "isgsm", "midssio", "namcoc69", "namcoc70", "namcoc75",
        "ym2608", "cchip", "bubsys", "acpsx", "cpzn1", "cpzn2",
        "taitofx1", "tps", "konamigv", "konamigx", "sys573",
        "hng64", "naomi", "chihiro", "megaplay", "megatech",
        "nss", "playch10", "disksys", "sp-s2", "sfix", "000-lo"
    };
    const size_t n = sizeof(kBiosStems) / sizeof(kBiosStems[0]);
    for (size_t i = 0; i < n; ++i) {
        if (lo_stem == kBiosStems[i]) return true;
    }
    return false;
}

static void ScanSalviaConsoleDir(
    const std::string& drive_root,
    const std::string& dir_path,
    const ConsoleDefinition& con,
    const CoverIndex& primary_cov,
    const CoverIndex& global_cov,
    const CoverIndex& salvia_box2d_cov,
    int depth_left,
    std::vector<LibraryItem>& out_items,
    PartialPublishCtx* pctx
) {
    std::vector<DirEntry> entries;
    // Fast directory listing (no per-file stat syscalls on massive ROM folders!)
    if (!ListDirectoryFast(dir_path, entries, false)) return;

    // Detect if this folder contains .cue or .m3u sheets so we suppress duplicate companion .bin tracks
    bool has_cue_or_m3u = false;
    for (size_t i = 0; i < entries.size(); ++i) {
        if (!entries[i].is_dir) {
            std::string ext = GetExtensionLower(entries[i].name);
            if (ext == ".cue" || ext == ".m3u") {
                has_cue_or_m3u = true;
                break;
            }
        }
    }

    for (size_t i = 0; i < entries.size(); ++i) {
        if (IsIgnorableDotfile(entries[i].name)) continue;

        if (entries[i].is_dir) {
            if (entries[i].name[0] == '@') continue;
            if (depth_left > 0) {
                ScanSalviaConsoleDir(drive_root, entries[i].full_path, con, primary_cov, global_cov, salvia_box2d_cov, depth_left - 1, out_items, pctx);
            }
            continue;
        }

        if (IsBiosOrSystemRomFile(entries[i].name)) continue;

        std::string ext = GetExtensionLower(entries[i].name);
        if (has_cue_or_m3u && (ext == ".bin" || ext == ".img" || ext == ".wav")) {
            continue;
        }
        if (!HasSupportedExtension(entries[i].name, con.readable_extensions)) {
            continue;
        }

        LibraryItem it;
        it.category = CAT_RETRO;
        it.launch_kind = LAUNCH_SALVIA_ROM;
        it.console_key = con.key;
        it.console_name = con.name;
        it.title = CleanRomDisplayTitle(entries[i].name);
        it.launch_path = entries[i].full_path;
        it.drive_root = drive_root;
        it.size_bytes = entries[i].size_bytes;
        it.mtime_unix = entries[i].mtime_unix;
        it.id = "salvia:" + con.key + ":" + entries[i].name;
        it.cover_path = ResolveCachedCover(
            primary_cov, global_cov, con.key, 0, it.title, &salvia_box2d_cov, StripExtension(entries[i].name)
        );

        out_items.push_back(it);
        MaybeFlushPartialDelta(pctx, out_items, false);
    }
}

void ScanAllMountedDrives(
    const std::vector<MountedDriveInfo>& drives,
    const TxbmConfig& txbm,
    const std::vector<ConsoleDefinition>& consoles,
    std::vector<LibraryItem>& out_items,
    ScanProgress* progress_out,
    const std::vector<std::string>* custom_scan_paths,
    ScanProgressCallback on_progress,
    void* progress_ctx,
    ScanPartialCallback on_partial
) {
    out_items.clear();
    PartialPublishCtx pctx;
    pctx.progress_out = progress_out;
    pctx.on_progress = on_progress;
    pctx.on_partial = on_partial;
    pctx.progress_ctx = progress_ctx;
    pctx.last_published_count = 0;
    pctx.active_stage = "Scanning storage...";

    if (progress_out) {
        progress_out->running = true;
        progress_out->completed = false;
        progress_out->items_found = 0;
        progress_out->folders_scanned = 0;
        EmitScanProgress(progress_out, on_progress, progress_ctx, pctx.active_stage, 0, false);
    }

    // Build single-pass in-RAM cover index for primary shared cover-art cache (zero stat() per game!)
    std::string global_assets_dir;
    if (!txbm.source_drive.empty()) {
        global_assets_dir = JoinPath(txbm.source_drive, txbm.assets_cache_path);
    } else {
        for (size_t d = 0; d < drives.size(); ++d) {
            if (drives[d].available && ToLowerAscii(drives[d].mount_name) != "hddx:") {
                std::string cand = JoinPath(drives[d].mount_name, txbm.assets_cache_path);
                if (DirExists(cand)) { global_assets_dir = cand; break; }
            }
        }
    }
    CoverIndex global_cov;
    BuildCoverIndex(global_assets_dir, global_cov);

    std::map<u32, u16> dlc_counts;
    std::map<u32, u16> tu_counts;
    std::set<std::string> visited_dirs;

    for (size_t d = 0; d < drives.size(); ++d) {
        if (!drives[d].available) continue;
        // Skip HddX: (Original Xbox compatibility partition, never holds user games)
        if (ToLowerAscii(drives[d].mount_name) == "hddx:") continue;

        const std::string& root = drives[d].mount_name;
        std::string assets_dir = JoinPath(root, txbm.assets_cache_path);
        CoverIndex drive_cov;
        if (ToLowerAscii(NormalizeSlashes(assets_dir)) != ToLowerAscii(NormalizeSlashes(global_assets_dir))) {
            BuildCoverIndex(assets_dir, drive_cov);
        }
        const CoverIndex& primary_cov = drive_cov.empty() ? global_cov : drive_cov;

        // 1. Official STFS Content tree (GOD, XBLA, DLC, Title Updates)
        pctx.active_stage = "Xbox 360 Content (" + root + ")";
        EmitScanProgress(progress_out, on_progress, progress_ctx,
                         pctx.active_stage, static_cast<u32>(out_items.size()), true);
        std::string content_dir = JoinPath(root, txbm.content_path);
        visited_dirs.insert(ToLowerAscii(NormalizeSlashes(content_dir)));
        ScanStfsContentTree(root, content_dir, primary_cov, global_cov, out_items, dlc_counts, tu_counts, &pctx);

        // 2. Xbox 360 Games folders: TXBM default + standard Aurora / XeXMenu folders!
        pctx.active_stage = "Xbox 360 Games (" + root + ")";
        EmitScanProgress(progress_out, on_progress, progress_ctx,
                         pctx.active_stage, static_cast<u32>(out_items.size()), true);
        const char* kExtra360Folders[] = { "Games", "Xbox360", "Xbox 360", "XBLA" };
        std::vector<std::string> x360_dirs;
        x360_dirs.push_back(JoinPath(root, txbm.xbox360_games_path));
        for (size_t ef = 0; ef < 4; ++ef) {
            x360_dirs.push_back(JoinPath(root, kExtra360Folders[ef]));
        }
        for (size_t xi = 0; xi < x360_dirs.size(); ++xi) {
            std::string key = ToLowerAscii(NormalizeSlashes(x360_dirs[xi]));
            if (visited_dirs.find(key) != visited_dirs.end()) continue;
            if (!DirExists(x360_dirs[xi])) continue;
            visited_dirs.insert(key);
            ScanStfsContentTree(root, x360_dirs[xi], primary_cov, global_cov, out_items, dlc_counts, tu_counts, &pctx);
            ScanXbox360GamesFolder(root, x360_dirs[xi], primary_cov, global_cov, out_items, dlc_counts, tu_counts, &pctx);
        }

        // 3. Original Xbox folders: TXBM default + standard Aurora/Xbox1 folders
        pctx.active_stage = "Original Xbox (" + root + ")";
        EmitScanProgress(progress_out, on_progress, progress_ctx,
                         pctx.active_stage, static_cast<u32>(out_items.size()), true);
        const char* kExtraOgFolders[] = { "Xbox1", "Xbox" };
        std::vector<std::string> og_dirs;
        og_dirs.push_back(JoinPath(root, txbm.xbox_og_path));
        for (size_t ef = 0; ef < 2; ++ef) og_dirs.push_back(JoinPath(root, kExtraOgFolders[ef]));
        for (size_t oi = 0; oi < og_dirs.size(); ++oi) {
            std::string key = ToLowerAscii(NormalizeSlashes(og_dirs[oi]));
            if (visited_dirs.find(key) != visited_dirs.end()) continue;
            if (!DirExists(og_dirs[oi])) continue;
            visited_dirs.insert(key);
            ScanXboxOgFolder(root, og_dirs[oi], primary_cov, global_cov, out_items, &pctx);
        }

        // 4. Homebrew folder
        pctx.active_stage = "Homebrew (" + root + ")";
        EmitScanProgress(progress_out, on_progress, progress_ctx,
                         pctx.active_stage, static_cast<u32>(out_items.size()), true);
        std::string hb_dir = JoinPath(root, txbm.homebrew_path);
        visited_dirs.insert(ToLowerAscii(NormalizeSlashes(hb_dir)));
        ScanHomebrewFolder(root, hb_dir, primary_cov, global_cov, out_items, &pctx);

        // Publish Xbox 360 / OG / Homebrew immediately before walking retro ROM folders
        MaybeFlushPartialDelta(&pctx, out_items, true);

        // 5. Salvia 360 Retro ROMs (Apps/Salvia/roms/<console> + optional root ROMS/<console>)
        std::vector<std::string> rom_roots;
        rom_roots.push_back(JoinPath(root, txbm.roms_path));
        rom_roots.push_back(JoinPath(root, "ROMS"));
        for (size_t rr = 0; rr < rom_roots.size(); ++rr) {
            std::string rr_key = ToLowerAscii(NormalizeSlashes(rom_roots[rr]));
            if (visited_dirs.find(rr_key) != visited_dirs.end()) continue;
            if (!DirExists(rom_roots[rr])) continue;
            visited_dirs.insert(rr_key);

            for (size_t c = 0; c < consoles.size(); ++c) {
                if (!consoles[c].is_salvia || consoles[c].roms_subdir.empty()) continue;
                std::string cdir = JoinPath(rom_roots[rr], consoles[c].roms_subdir);
                if (!DirExists(cdir)) continue;

                pctx.active_stage = consoles[c].name;
                EmitScanProgress(progress_out, on_progress, progress_ctx,
                                 pctx.active_stage, static_cast<u32>(out_items.size()), true);
                std::string salvia_box2d = JoinPath(
                    JoinPath(JoinPath(root, txbm.salvia_path), "assets"),
                    JoinPath(consoles[c].roms_subdir, "box2d")
                );
                CoverIndex salvia_cov;
                BuildCoverIndex(salvia_box2d, salvia_cov);
                ScanSalviaConsoleDir(root, cdir, consoles[c], primary_cov, global_cov, salvia_cov, 2, out_items, &pctx);
                MaybeFlushPartialDelta(&pctx, out_items, true);
            }
        }

        EmitScanProgress(progress_out, on_progress, progress_ctx,
                         "Finished " + root, static_cast<u32>(out_items.size()), false);
    }

    // Scan user-configured custom scan paths (GOD / loose .xex / OG Xbox .xbe / homebrew)
    if (custom_scan_paths && !custom_scan_paths->empty()) {
        std::string fallback_root = !txbm.source_drive.empty()
            ? txbm.source_drive
            : (!drives.empty() ? drives[0].mount_name : "");
        for (size_t p = 0; p < custom_scan_paths->size(); ++p) {
            std::string cpath = TrimAscii((*custom_scan_paths)[p]);
            if (cpath.empty() || !DirExists(cpath)) continue;
            std::string ckey = ToLowerAscii(NormalizeSlashes(cpath));
            if (visited_dirs.find(ckey) != visited_dirs.end()) continue;
            visited_dirs.insert(ckey);
            pctx.active_stage = BaseName(cpath);
            EmitScanProgress(progress_out, on_progress, progress_ctx,
                             "Custom: " + pctx.active_stage, static_cast<u32>(out_items.size()), true);
            ScanStfsContentTree(fallback_root, cpath, global_cov, global_cov, out_items, dlc_counts, tu_counts, &pctx);
            ScanXbox360GamesFolder(fallback_root, cpath, global_cov, global_cov, out_items, dlc_counts, tu_counts, &pctx);
            ScanXboxOgFolder(fallback_root, cpath, global_cov, global_cov, out_items, &pctx);
            ScanHomebrewFolder(fallback_root, cpath, global_cov, global_cov, out_items, &pctx);
            MaybeFlushPartialDelta(&pctx, out_items, true);
        }
    }

    // Attach DLC and Title Update counts back onto their parent Xbox 360 / XBLA titles
    for (size_t i = 0; i < out_items.size(); ++i) {
        if (out_items[i].title_id != 0 &&
            (out_items[i].category == CAT_XBOX360 || out_items[i].category == CAT_XBLA)) {
            std::map<u32, u16>::const_iterator dit = dlc_counts.find(out_items[i].title_id);
            if (dit != dlc_counts.end()) out_items[i].dlc_count = dit->second;
            std::map<u32, u16>::const_iterator tit = tu_counts.find(out_items[i].title_id);
            if (tit != tu_counts.end()) out_items[i].tu_count = tit->second;
        }
    }

    // Collapse multi-disc Xbox 360 games and multi-disc Retro sets (.m3u or Disc 1..N) into single cards
    GroupMultiDiscItems(out_items);

    if (progress_out) {
        progress_out->items_found = static_cast<u32>(out_items.size());
        progress_out->running = false;
        progress_out->completed = true;
        progress_out->current_stage = "Scan complete";
    }
}

// ============ AsyncLibraryScanner (Windows/Xbox 360 Thread) ============

struct AsyncLibraryScanner::Impl {
    std::vector<MountedDriveInfo> drives;
    TxbmConfig txbm;
    std::vector<ConsoleDefinition> consoles;
    std::vector<std::string> custom_scan_paths;
    std::vector<LibraryItem> partial_results;
    std::vector<LibraryItem> results;
    ScanProgress progress;
    bool has_partial;
    bool has_results;
#if defined(_XBOX) || defined(_WIN32)
    CRITICAL_SECTION lock;
    HANDLE thread_handle;
#elif defined(__XSDK__)
    pthread_mutex_t lock;
    pthread_t thread_handle;
    bool has_thread;
#endif

    Impl() : has_partial(false), has_results(false)
#if defined(_XBOX) || defined(_WIN32)
        , thread_handle(NULL)
#elif defined(__XSDK__)
        , has_thread(false)
#endif
    {
#if defined(_XBOX) || defined(_WIN32)
        InitializeCriticalSection(&lock);
#elif defined(__XSDK__)
        pthread_mutex_init(&lock, NULL);
#endif
    }

    ~Impl() {
#if defined(_XBOX) || defined(_WIN32)
        if (thread_handle) {
            WaitForSingleObject(thread_handle, INFINITE);
            CloseHandle(thread_handle);
            thread_handle = NULL;
        }
        DeleteCriticalSection(&lock);
#elif defined(__XSDK__)
        if (has_thread) {
            pthread_join(thread_handle, NULL);
            has_thread = false;
        }
        pthread_mutex_destroy(&lock);
#endif
    }

#if defined(_XBOX) || defined(_WIN32)
    static void OnLiveProgress(void* ctx, const ScanProgress& p) {
        Impl* impl = reinterpret_cast<Impl*>(ctx);
        EnterCriticalSection(&impl->lock);
        impl->progress = p;
        LeaveCriticalSection(&impl->lock);
    }

    static void OnPartialSnapshot(void* ctx, const std::vector<LibraryItem>& delta) {
        if (delta.empty()) return;
        Impl* impl = reinterpret_cast<Impl*>(ctx);
        EnterCriticalSection(&impl->lock);
        impl->partial_results.insert(impl->partial_results.end(), delta.begin(), delta.end());
        impl->has_partial = true;
        LeaveCriticalSection(&impl->lock);
    }

    static DWORD WINAPI ThreadProc(LPVOID param) {
        Impl* impl = reinterpret_cast<Impl*>(param);
        std::vector<LibraryItem> found;
        ScanProgress local_prog;
        ScanAllMountedDrives(
            impl->drives, impl->txbm, impl->consoles, found, &local_prog,
            impl->custom_scan_paths.empty() ? NULL : &impl->custom_scan_paths,
            &Impl::OnLiveProgress, impl, &Impl::OnPartialSnapshot
        );

        EnterCriticalSection(&impl->lock);
        impl->results.swap(found);
        impl->partial_results.clear();
        impl->has_partial = false;
        impl->progress = local_prog;
        impl->progress.running = false;
        impl->progress.completed = true;
        impl->has_results = true;
        LeaveCriticalSection(&impl->lock);
        return 0;
    }
#elif defined(__XSDK__)
    static void OnLiveProgress(void* ctx, const ScanProgress& p) {
        Impl* impl = reinterpret_cast<Impl*>(ctx);
        pthread_mutex_lock(&impl->lock);
        impl->progress = p;
        pthread_mutex_unlock(&impl->lock);
    }

    static void OnPartialSnapshot(void* ctx, const std::vector<LibraryItem>& delta) {
        if (delta.empty()) return;
        Impl* impl = reinterpret_cast<Impl*>(ctx);
        pthread_mutex_lock(&impl->lock);
        impl->partial_results.insert(impl->partial_results.end(), delta.begin(), delta.end());
        impl->has_partial = true;
        pthread_mutex_unlock(&impl->lock);
    }

    static void* ThreadProc(void* param) {
        Impl* impl = reinterpret_cast<Impl*>(param);
        std::vector<LibraryItem> found;
        ScanProgress local_prog;
        ScanAllMountedDrives(
            impl->drives, impl->txbm, impl->consoles, found, &local_prog,
            impl->custom_scan_paths.empty() ? NULL : &impl->custom_scan_paths,
            &Impl::OnLiveProgress, impl, &Impl::OnPartialSnapshot
        );

        pthread_mutex_lock(&impl->lock);
        impl->results.swap(found);
        impl->partial_results.clear();
        impl->has_partial = false;
        impl->progress = local_prog;
        impl->progress.running = false;
        impl->progress.completed = true;
        impl->has_results = true;
        pthread_mutex_unlock(&impl->lock);
        return NULL;
    }
#endif
};

AsyncLibraryScanner::AsyncLibraryScanner() : impl_(new Impl()) {}

AsyncLibraryScanner::~AsyncLibraryScanner() {
    delete impl_;
}

void AsyncLibraryScanner::Start(
    const std::vector<MountedDriveInfo>& drives,
    const TxbmConfig& txbm,
    const std::vector<ConsoleDefinition>& consoles,
    const std::vector<std::string>* custom_scan_paths
) {
    if (IsRunning()) return;

#if defined(_XBOX) || defined(_WIN32)
    if (impl_->thread_handle) {
        WaitForSingleObject(impl_->thread_handle, INFINITE);
        CloseHandle(impl_->thread_handle);
        impl_->thread_handle = NULL;
    }

    EnterCriticalSection(&impl_->lock);
    impl_->drives = drives;
    impl_->txbm = txbm;
    impl_->consoles = consoles;
    if (custom_scan_paths) impl_->custom_scan_paths = *custom_scan_paths;
    else impl_->custom_scan_paths.clear();
    impl_->partial_results.clear();
    impl_->has_partial = false;
    impl_->results.clear();
    impl_->has_results = false;
    impl_->progress = ScanProgress();
    impl_->progress.running = true;
    impl_->progress.current_stage = "Starting library scan...";
    LeaveCriticalSection(&impl_->lock);

    DWORD thread_id = 0;
    impl_->thread_handle = CreateThread(NULL, 128 * 1024, Impl::ThreadProc, impl_, 0, &thread_id);
#ifdef _XBOX
    if (impl_->thread_handle) {
        // Pin scanner to CPU hardware thread 4 so main UI thread (thread 0) stays locked at 60fps
        XSetThreadProcessor(impl_->thread_handle, 4);
        SetThreadPriority(impl_->thread_handle, THREAD_PRIORITY_BELOW_NORMAL);
    }
#endif
#elif defined(__XSDK__)
    if (impl_->has_thread) {
        pthread_join(impl_->thread_handle, NULL);
        impl_->has_thread = false;
    }

    pthread_mutex_lock(&impl_->lock);
    impl_->drives = drives;
    impl_->txbm = txbm;
    impl_->consoles = consoles;
    if (custom_scan_paths) impl_->custom_scan_paths = *custom_scan_paths;
    else impl_->custom_scan_paths.clear();
    impl_->partial_results.clear();
    impl_->has_partial = false;
    impl_->results.clear();
    impl_->has_results = false;
    impl_->progress = ScanProgress();
    impl_->progress.running = true;
    impl_->progress.current_stage = "Starting library scan...";
    pthread_mutex_unlock(&impl_->lock);

    if (pthread_create(&impl_->thread_handle, NULL, Impl::ThreadProc, impl_) == 0) {
        impl_->has_thread = true;
        // Pin scanner to CPU hardware thread 4 so main UI thread (thread 0) stays locked at 60fps
        HANDLE th = xsdk_pthread_handle(impl_->thread_handle);
        if (th) {
            xsdk_thread_place(th, 4);
            xsdk_thread_set_priority(th, -2, NULL);
        }
    } else {
        // Fallback synchronously if thread creation fails
        ScanAllMountedDrives(drives, txbm, consoles, impl_->results, &impl_->progress, custom_scan_paths);
        pthread_mutex_lock(&impl_->lock);
        impl_->progress.running = false;
        impl_->progress.completed = true;
        impl_->has_results = true;
        pthread_mutex_unlock(&impl_->lock);
    }
#else
    impl_->progress.running = true;
    ScanAllMountedDrives(drives, txbm, consoles, impl_->results, &impl_->progress, custom_scan_paths);
    impl_->has_results = true;
#endif
}

bool AsyncLibraryScanner::IsRunning() const {
    bool r = false;
#if defined(_XBOX) || defined(_WIN32)
    EnterCriticalSection(&impl_->lock);
    r = impl_->progress.running;
    LeaveCriticalSection(&impl_->lock);
#elif defined(__XSDK__)
    pthread_mutex_lock(&impl_->lock);
    r = impl_->progress.running;
    pthread_mutex_unlock(&impl_->lock);
#else
    r = impl_->progress.running;
#endif
    return r;
}

bool AsyncLibraryScanner::HasFinishedResults() const {
    bool h = false;
#if defined(_XBOX) || defined(_WIN32)
    EnterCriticalSection(&impl_->lock);
    h = impl_->has_results;
    LeaveCriticalSection(&impl_->lock);
#elif defined(__XSDK__)
    pthread_mutex_lock(&impl_->lock);
    h = impl_->has_results;
    pthread_mutex_unlock(&impl_->lock);
#else
    h = impl_->has_results;
#endif
    return h;
}

ScanProgress AsyncLibraryScanner::GetProgress() const {
    ScanProgress p;
#if defined(_XBOX) || defined(_WIN32)
    EnterCriticalSection(&impl_->lock);
    p = impl_->progress;
    LeaveCriticalSection(&impl_->lock);
#elif defined(__XSDK__)
    pthread_mutex_lock(&impl_->lock);
    p = impl_->progress;
    pthread_mutex_unlock(&impl_->lock);
#else
    p = impl_->progress;
#endif
    return p;
}

bool AsyncLibraryScanner::HasPartialResults() const {
    bool h = false;
#if defined(_XBOX) || defined(_WIN32)
    EnterCriticalSection(&impl_->lock);
    h = impl_->has_partial;
    LeaveCriticalSection(&impl_->lock);
#elif defined(__XSDK__)
    pthread_mutex_lock(&impl_->lock);
    h = impl_->has_partial;
    pthread_mutex_unlock(&impl_->lock);
#else
    h = impl_->has_partial;
#endif
    return h;
}

bool AsyncLibraryScanner::TakePartialResults(std::vector<LibraryItem>& out_items) {
    bool took = false;
#if defined(_XBOX) || defined(_WIN32)
    EnterCriticalSection(&impl_->lock);
    if (impl_->has_partial) {
        out_items.swap(impl_->partial_results);
        impl_->partial_results.clear();
        impl_->has_partial = false;
        took = true;
    }
    LeaveCriticalSection(&impl_->lock);
#elif defined(__XSDK__)
    pthread_mutex_lock(&impl_->lock);
    if (impl_->has_partial) {
        out_items.swap(impl_->partial_results);
        impl_->partial_results.clear();
        impl_->has_partial = false;
        took = true;
    }
    pthread_mutex_unlock(&impl_->lock);
#else
    if (impl_->has_partial) {
        out_items.swap(impl_->partial_results);
        impl_->partial_results.clear();
        impl_->has_partial = false;
        took = true;
    }
#endif
    return took;
}

bool AsyncLibraryScanner::TakeResults(std::vector<LibraryItem>& out_items) {
    bool took = false;
#if defined(_XBOX) || defined(_WIN32)
    EnterCriticalSection(&impl_->lock);
    if (impl_->has_results) {
        out_items.swap(impl_->results);
        impl_->has_results = false;
        took = true;
    }
    LeaveCriticalSection(&impl_->lock);
#elif defined(__XSDK__)
    pthread_mutex_lock(&impl_->lock);
    if (impl_->has_results) {
        out_items.swap(impl_->results);
        impl_->has_results = false;
        took = true;
    }
    pthread_mutex_unlock(&impl_->lock);
#else
    if (impl_->has_results) {
        out_items.swap(impl_->results);
        impl_->has_results = false;
        took = true;
    }
#endif
    return took;
}

void AsyncLibraryScanner::WaitForCompletion() {
#if defined(_XBOX) || defined(_WIN32)
    if (impl_->thread_handle) {
        WaitForSingleObject(impl_->thread_handle, INFINITE);
    }
#elif defined(__XSDK__)
    if (impl_->has_thread) {
        pthread_join(impl_->thread_handle, NULL);
        impl_->has_thread = false;
    }
#endif
}

} // namespace c360
