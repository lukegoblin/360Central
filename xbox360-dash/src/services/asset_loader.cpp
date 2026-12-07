#include "asset_loader.h"
#include "services/title_updates.h"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <set>

#if defined(_XBOX)
#include <xtl.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__XSDK__)
#include <pthread.h>
#include <unistd.h>
#include "xsdk/thread.h"
#else
#include <pthread.h>
#include <unistd.h>
#endif

namespace c360 {

AssetScraperConfig::AssetScraperConfig()
    : xboxunity_base_url("http://xboxunity.net"),
#ifdef C360_HAS_CURL
      libretro_base_url("https://thumbnails.libretro.com"),
#else
      libretro_base_url("http://thumbnails.libretro.com"),
#endif
      companion_host(""),
      companion_port(36001),
      companion_token(""),
      enabled(true) {}

std::string MapConsoleToLibretroSystem(const std::string& console_key) {
    struct MapRow {
        const char* key;
        const char* libretro_sys;
    };
    static const MapRow kMap[] = {
        { "xbox360",         "Microsoft - Xbox 360" },
        { "xbox_og",         "Microsoft - Xbox" },
        { "ps1",             "Sony - PlayStation" },
        { "snes",            "Nintendo - Super Nintendo Entertainment System" },
        { "nes",             "Nintendo - Nintendo Entertainment System" },
        { "n64",             "Nintendo - Nintendo 64" },
        { "gba",             "Nintendo - Game Boy Advance" },
        { "gb",              "Nintendo - Game Boy Color" },
        { "megadrive",       "Sega - Mega Drive - Genesis" },
        { "sega_cd",         "Sega - Mega-CD - Sega CD" },
        { "sega32x",         "Sega - 32X" },
        { "gamegear",        "Sega - Game Gear" },
        { "mastersystem",    "Sega - Master System - Mark III" },
        { "pce",             "NEC - PC Engine - TurboGrafx 16" },
        { "pce_cd",          "NEC - PC Engine CD - TurboGrafx-CD" },
        { "pcfx",            "NEC - PC-FX" },
        { "wonderswan",      "Bandai - WonderSwan Color" },
        { "virtualboy",      "Nintendo - Virtual Boy" },
        { "atarilynx",       "Atari - Lynx" },
        { "atari2600",       "Atari - 2600" },
        { "atari5200",       "Atari - 5200" },
        { "atari800",        "Atari - 8-bit" },
        { "c64",             "Commodore - 64" },
        { "amiga500",        "Commodore - Amiga" },
        { "amiga1200",       "Commodore - Amiga" },
        { "amigacd32",       "Commodore - CD32" },
        { "dos",             "DOS" },
        { "scummvm",         "ScummVM" },
        { "arcade",          "FBNeo - Arcade Games" },
        { "fbneo_megadrive", "Sega - Mega Drive - Genesis" },
        { "mame2003",        "MAME" },
        { "neo_geo_cd",      "SNK - Neo Geo CD" },
        { "msx",             "Microsoft - MSX" },
        { "msx2",            "Microsoft - MSX2" },
        { "ngp",             "SNK - Neo Geo Pocket Color" },
        { "ngp_beetle",      "SNK - Neo Geo Pocket Color" },
        { "spectrum",        "Sinclair - ZX Spectrum" },
        { "x68000",          "Sharp - X68000" },
        { "3do",             "The 3DO Company - 3DO" },
        { "cannonball",      "Cannonball" },
        { "prboom",          "DOOM" },
        { "quake",           "Quake" },
    };

    std::string k = ToLowerAscii(console_key);
    const size_t n = sizeof(kMap) / sizeof(kMap[0]);
    for (size_t i = 0; i < n; ++i) {
        if (k == kMap[i].key) return std::string(kMap[i].libretro_sys);
    }
    return "";
}

static std::string PercentEncodePathSeg(const std::string& raw) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(raw.size() * 2);
    for (size_t i = 0; i < raw.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(raw[i]);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

std::string EncodeLibretroFilenameUrl(const std::string& title) {
    std::string clean;
    clean.reserve(title.size());
    for (size_t i = 0; i < title.size(); ++i) {
        char c = title[i];
        if (c == '&' || c == '*' || c == '/' || c == ':' || c == '`' ||
            c == '<' || c == '>' || c == '?' || c == '\\' || c == '|' || c == '"') {
            clean.push_back('_');
        } else {
            clean.push_back(c);
        }
    }
    return PercentEncodePathSeg(TrimAscii(clean));
}

static std::string BuildAssetStemFromTitle(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(raw[i]);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out.push_back(static_cast<char>(c));
        } else if (c == ' ') {
            out.push_back('_');
        }
    }
    if (out.size() > 64) out.resize(64);
    return out;
}

std::string BuildCoverCachePath(
    const std::string& assets_dir,
    const std::string& target_drive,
    const LibraryItem& item,
    const std::string& ext
) {
    std::string stem;
    if (item.title_id != 0) {
        stem = item.console_key + "_" + FormatHexU32(item.title_id) + "_boxart";
    } else {
        std::string clean = BuildAssetStemFromTitle(item.title);
        if (clean.empty()) clean = "rom";
        stem = item.console_key + "_" + clean + "_boxart";
    }

    std::string filename = stem + ext;
    if (ToLowerAscii(target_drive).compare(0, 3, "hdd") == 0) {
        filename = SanitizeFatxName(filename);
        // Reserve 5 chars for temporary ".part" suffix so FATX 42-char limit is never exceeded
        if (filename.size() > 36) {
            size_t stem_max = (ext.size() < 10) ? (36 - ext.size()) : 36;
            filename = filename.substr(0, stem_max) + ext;
        }
    }
    return JoinPath(assets_dir, filename);
}

static std::string DetectImageExtension(const std::vector<u8>& bytes) {
    if (bytes.size() < 8) return "";
    if (bytes[0] == 0x89 && bytes[1] == 0x50 && bytes[2] == 0x4E && bytes[3] == 0x47) return ".png";
    if (bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[2] == 0xFF) return ".jpg";
    if (bytes[0] == 'B' && bytes[1] == 'M') return ".bmp";
    if (bytes[0] == 'D' && bytes[1] == 'D' && bytes[2] == 'S' && bytes[3] == ' ') return ".dds";
    return "";
}

static bool SaveValidatedImage(
    const std::vector<u8>& bytes,
    const AssetScraperConfig& cfg,
    const LibraryItem& item,
    std::string& out_saved_path
) {
    std::string ext = DetectImageExtension(bytes);
    if (ext.empty()) return false;

    EnsureDir(cfg.assets_cache_dir);
    std::string dest = BuildCoverCachePath(cfg.assets_cache_dir, cfg.target_drive, item, ext);
    std::string tmp = dest + ".part";
    bool wrote_tmp = false;
    {
        std::ofstream ofs(tmp.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
        if (ofs.is_open()) {
            ofs.write(reinterpret_cast<const char*>(&bytes[0]), static_cast<std::streamsize>(bytes.size()));
            ofs.flush();
            if (ofs.good()) {
                wrote_tmp = true;
            } else {
                ofs.close();
                DeleteFilePath(tmp);
            }
        }
    }
    if (wrote_tmp) {
        if (FileExists(dest)) DeleteFilePath(dest);
        if (std::rename(tmp.c_str(), dest.c_str()) == 0) {
            out_saved_path = dest;
            return true;
        }
        DeleteFilePath(tmp);
    }
    // Direct write fallback (handles FATX path length or rename quirks cleanly)
    std::ofstream fb(dest.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
    if (!fb.is_open()) return false;
    fb.write(reinterpret_cast<const char*>(&bytes[0]), static_cast<std::streamsize>(bytes.size()));
    fb.flush();
    if (!fb.good()) return false;
    out_saved_path = dest;
    return true;
}

static std::string StripRegionTagsForCover(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    int paren = 0;
    int brack = 0;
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

#ifdef C360_HAS_CURL
static std::string MapSystemToLibretroGitHubRepo(const std::string& sys_name) {
    // Matches Libretro Thumbnails GitHub repo naming (e.g. "Nintendo - Nintendo 64" -> "Nintendo_-_Nintendo_64")
    std::string out;
    out.reserve(sys_name.size());
    for (size_t i = 0; i < sys_name.size(); ++i) {
        char c = sys_name[i];
        if (c == ' ') out.push_back('_');
        else out.push_back(c);
    }
    return out;
}
#endif

static void PushUniqueCandidate(std::vector<std::string>& list, const std::string& cand) {
    if (cand.empty()) return;
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i] == cand) return;
    }
    list.push_back(cand);
}

static std::string MoveLeadingTheForLibretro(const std::string& base_title) {
    // Libretro Thumbnails names "The Legend of Zelda - Ocarina of Time" as
    // "Legend of Zelda, The - Ocarina of Time", and "The Simpsons" as "Simpsons, The".
    if (base_title.size() <= 4) return "";
    std::string pfx = ToLowerAscii(base_title.substr(0, 4));
    if (pfx != "the ") return "";
    std::string rest = TrimAscii(base_title.substr(4));
    if (rest.empty()) return "";
    size_t dash = rest.find(" - ");
    if (dash != std::string::npos) {
        return rest.substr(0, dash) + ", The" + rest.substr(dash);
    }
    return rest + ", The";
}

static std::string PickBestXboxUnityCoverId(const std::string& json_txt) {
    // Parse CoverInfo.php JSON: {"Covers":[{"CoverID":"225","Official":"1",...}, ...]}
    // Prefer an official cover ("Official":"1"), falling back to the first numeric CoverID.
    std::string first_cid;
    size_t pos = 0;
    while (pos < json_txt.size()) {
        size_t obj_open = json_txt.find('{', pos);
        if (obj_open == std::string::npos) break;
        size_t obj_close = json_txt.find('}', obj_open + 1);
        if (obj_close == std::string::npos) break;
        std::string blk = json_txt.substr(obj_open, obj_close - obj_open + 1);
        std::string cid;
        if (!ExtractJsonStringField(blk, "CoverID", cid)) {
            int cid_i = 0;
            if (ExtractJsonIntField(blk, "CoverID", cid_i) && cid_i > 0) {
                char cbuf[32];
                C360_SNPRINTF(cbuf, sizeof(cbuf), "%d", cid_i);
                cid = cbuf;
            }
        }
        if (!cid.empty()) {
            if (first_cid.empty()) first_cid = cid;
            std::string official;
            int off_i = 0;
            if ((ExtractJsonStringField(blk, "Official", official) && official == "1") ||
                (ExtractJsonIntField(blk, "Official", off_i) && off_i == 1)) {
                return cid;
            }
        }
        pos = obj_close + 1;
    }
    return first_cid;
}

static std::string NormalizeTitleForLibretro(const std::string& raw) {
    // Clean common ROM filename artifacts (_ -> space, ": " -> " - ", collapse spaces)
    std::string tmp;
    tmp.reserve(raw.size() + 4);
    for (size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (c == '_') {
            tmp.push_back(' ');
        } else if (c == ':' && i + 1 < raw.size() && raw[i + 1] == ' ') {
            tmp += " - ";
            ++i;
        } else {
            tmp.push_back(c);
        }
    }
    std::string out;
    out.reserve(tmp.size());
    bool prev_sp = false;
    for (size_t i = 0; i < tmp.size(); ++i) {
        char c = tmp[i];
        if (c == ' ' || c == '\t') {
            if (!prev_sp && !out.empty()) out.push_back(' ');
            prev_sp = true;
        } else {
            out.push_back(c);
            prev_sp = false;
        }
    }
    return TrimAscii(out);
}

static bool TryDownloadLibretroBoxart(
    const AssetScraperConfig& cfg,
    const LibraryItem& item,
    const std::string& sys_name,
    std::string& out_saved_path,
    std::string* out_error
) {
    if (sys_name.empty()) return false;
#ifdef C360_HAS_CURL
    std::string gh_repo = PercentEncodePathSeg(MapSystemToLibretroGitHubRepo(sys_name));
#else
    std::string base = cfg.libretro_base_url;
    while (!base.empty() && base[base.size() - 1] == '/') base.erase(base.size() - 1);
    std::string sys_enc = PercentEncodePathSeg(sys_name);
#endif

    std::vector<std::string> candidate_titles;
    std::string norm_full = NormalizeTitleForLibretro(item.title);
    PushUniqueCandidate(candidate_titles, TrimAscii(item.title));
    PushUniqueCandidate(candidate_titles, norm_full);

    std::string base_title = StripRegionTagsForCover(norm_full);
    std::string the_swapped = MoveLeadingTheForLibretro(base_title);
    static const char* kSuffixes[] = { " (USA)", " (USA, Europe)", " (World)", " (Europe)", " (Japan)", "" };

    if (!base_title.empty()) {
        for (int s = 0; s < 6; ++s) {
            PushUniqueCandidate(candidate_titles, base_title + kSuffixes[s]);
        }
    }
    if (!the_swapped.empty()) {
        for (int s = 0; s < 4; ++s) {
            PushUniqueCandidate(candidate_titles, the_swapped + kSuffixes[s]);
        }
    }

    int net_failures = 0;
    for (size_t i = 0; i < candidate_titles.size(); ++i) {
        std::string fn_enc = EncodeLibretroFilenameUrl(candidate_titles[i]) + ".png";
        std::vector<u8> img_bytes;
        int http_status = 0;
        std::string req_err;
#ifdef C360_HAS_CURL
        // Primary: Fast GitHub raw CDN over native Xbox 360 HTTPS TLS 1.2 (same as desktop app!)
        std::string gh_url = "https://raw.githubusercontent.com/libretro-thumbnails/" + gh_repo +
                             "/master/Named_Boxarts/" + fn_enc;
        if (HttpGetBytes(gh_url, img_bytes, &http_status, &req_err, 4 * 1024 * 1024, 12000)) {
            if (SaveValidatedImage(img_bytes, cfg, item, out_saved_path)) {
                return true;
            }
        } else if (http_status == 0) {
            if (out_error && !req_err.empty()) *out_error = req_err;
            ++net_failures;
            if (net_failures >= 2) return false; // Host/network unreachable; stop immediately
        }
#else
        http_status = 0;
        std::string url = base + "/" + sys_enc + "/Named_Boxarts/" + fn_enc;
        if (HttpGetBytes(url, img_bytes, &http_status, &req_err, 4 * 1024 * 1024, 12000)) {
            if (SaveValidatedImage(img_bytes, cfg, item, out_saved_path)) {
                return true;
            }
        } else if (http_status == 0) {
            if (out_error && !req_err.empty()) *out_error = req_err;
            ++net_failures;
            if (net_failures >= 2) return false;
        }
#endif
    }
    return false;
}

bool AsyncAssetScraper::ScrapeSingleCover(
    const AssetScraperConfig& cfg,
    const LibraryItem& item,
    std::string& out_saved_path,
    std::string* out_error
) {
    out_saved_path.clear();
    if (out_error) out_error->clear();
    if (cfg.assets_cache_dir.empty()) return false;

    // 1. Xbox 360 / XBLA / Original Xbox -> Direct XboxUnity CoverInfo.php + Assets CDN (just like Aurora!)
    if (item.title_id != 0 &&
        (item.category == CAT_XBOX360 || item.category == CAT_XBLA || item.category == CAT_XBOX_OG)) {
        std::string base = cfg.xboxunity_base_url;
        while (!base.empty() && base[base.size() - 1] == '/') base.erase(base.size() - 1);
        std::string tid_hex = FormatHexU32(item.title_id);

        std::vector<u8> info_body;
        std::string req_err;
        if (HttpGetBytes(base + "/Resources/Lib/CoverInfo.php?titleid=" + tid_hex,
                         info_body, NULL, &req_err, 512 * 1024, 12000) &&
            !info_body.empty()) {
            std::string json_txt(reinterpret_cast<const char*>(&info_body[0]), info_body.size());
            std::string cover_id = PickBestXboxUnityCoverId(json_txt);
            if (!cover_id.empty()) {
                // Use assets.xboxunity.net directly (Cover.php's 301 has a malformed single-slash "http:/assets...")
                std::string cdn_base = "http://assets.xboxunity.net/web/Covers/" + tid_hex + "/" + cover_id;
                static const char* kAssetFiles[3] = { "/Cover.jpg", "/Site.jpg", "/Thumb.jpg" };
                for (int fi = 0; fi < 3; ++fi) {
                    std::vector<u8> img_bytes;
                    if (HttpGetBytes(cdn_base + kAssetFiles[fi], img_bytes, NULL, &req_err, 4 * 1024 * 1024, 15000)) {
                        if (SaveValidatedImage(img_bytes, cfg, item, out_saved_path)) {
                            return true;
                        }
                    }
                }
            }
        } else if (out_error && !req_err.empty()) {
            *out_error = req_err;
        }

        // Fallback: Libretro boxart (especially helpful for Original Xbox titles)
        if (TryDownloadLibretroBoxart(cfg, item, MapConsoleToLibretroSystem(item.console_key), out_saved_path, out_error)) {
            return true;
        }

        // Fallback: XboxUnity Title Icon endpoint
        std::vector<u8> icon_bytes;
        if (HttpGetBytes(base + "/Resources/Lib/Icon.php?tid=" + tid_hex,
                         icon_bytes, NULL, &req_err, 1024 * 1024, 12000)) {
            if (SaveValidatedImage(icon_bytes, cfg, item, out_saved_path)) {
                return true;
            }
        }
    }

    // 2. Retro Consoles -> Direct Online HTTPS Libretro Thumbnails (standalone on Xbox 360!)
    if (item.category == CAT_RETRO) {
        if (TryDownloadLibretroBoxart(cfg, item, MapConsoleToLibretroSystem(item.console_key), out_saved_path, out_error)) {
            return true;
        }
    }

    // 3. Optional Fallback: Paired PC/Mac Companion LAN HTTP Proxy (fuzzy index match for edge-case ROM names)
    if (!cfg.companion_host.empty() && !cfg.companion_token.empty() && cfg.companion_port > 0) {
        char pbuf[16];
        C360_SNPRINTF(pbuf, sizeof(pbuf), "%d", cfg.companion_port);
        std::string comp_url = "http://" + cfg.companion_host + ":" + pbuf +
            "/api/companion/asset/boxart?console=" + PercentEncodePathSeg(item.console_key) +
            "&title=" + PercentEncodePathSeg(item.title) +
            "&token=" + PercentEncodePathSeg(cfg.companion_token);
        if (item.title_id != 0) {
            comp_url += "&title_id=" + FormatHexU32(item.title_id);
        }
        std::vector<u8> comp_bytes;
        if (HttpGetBytes(comp_url, comp_bytes, NULL, out_error, 4 * 1024 * 1024, 12000)) {
            if (SaveValidatedImage(comp_bytes, cfg, item, out_saved_path)) {
                return true;
            }
        }
    }

    return false;
}

// ============ AsyncAssetScraper Worker Thread ============

struct AsyncAssetScraper::Impl {
    AssetScraperConfig cfg;
    std::deque<LibraryItem> queue;
    std::set<std::string> seen_ids;
    std::vector<ScrapedAssetResult> completed;
    size_t completed_count;
    size_t failed_count;
    std::string last_error;
    volatile bool running;
    volatile bool stop_requested;
    volatile bool busy;

#if defined(_XBOX) || defined(_WIN32)
    CRITICAL_SECTION lock;
    HANDLE thread_handle;
#else
    pthread_mutex_t lock;
    pthread_t thread_handle;
    bool has_thread;
#endif

    Impl()
        : completed_count(0),
          failed_count(0),
          running(false),
          stop_requested(false),
          busy(false)
#if defined(_XBOX) || defined(_WIN32)
        , thread_handle(NULL)
#else
        , has_thread(false)
#endif
    {
#if defined(_XBOX) || defined(_WIN32)
        InitializeCriticalSection(&lock);
#else
        pthread_mutex_init(&lock, NULL);
#endif
    }

    ~Impl() {
#if defined(_XBOX) || defined(_WIN32)
        DeleteCriticalSection(&lock);
#else
        pthread_mutex_destroy(&lock);
#endif
    }

    void Lock() {
#if defined(_XBOX) || defined(_WIN32)
        EnterCriticalSection(&lock);
#else
        pthread_mutex_lock(&lock);
#endif
    }

    void Unlock() {
#if defined(_XBOX) || defined(_WIN32)
        LeaveCriticalSection(&lock);
#else
        pthread_mutex_unlock(&lock);
#endif
    }
};

static void SleepMsLocal(int ms) {
#if defined(_XBOX) || defined(_WIN32)
    Sleep(static_cast<DWORD>(ms));
#elif defined(__XSDK__)
    xsdk_thread_sleep(static_cast<uint32_t>(ms > 0 ? ms : 1));
#else
    usleep(static_cast<useconds_t>(ms * 1000));
#endif
}

void AsyncAssetScraper::WorkerLoop(AsyncAssetScraper::Impl* impl) {
    while (!impl->stop_requested) {
        // When offline on Xbox 360, pause politely without burning timeouts or losing queued covers!
        if (!IsNetworkOnline()) {
            SleepMsLocal(500);
            continue;
        }

        LibraryItem next_item;
        bool has_job = false;
        AssetScraperConfig cfg_copy;

        impl->Lock();
        if (!impl->queue.empty()) {
            next_item = impl->queue.front();
            impl->queue.pop_front();
            cfg_copy = impl->cfg;
            impl->busy = true;
            has_job = true;
        }
        impl->Unlock();

        if (!has_job) {
            SleepMsLocal(40);
            continue;
        }

        if (!next_item.cover_path.empty() && FileExists(next_item.cover_path)) {
            impl->Lock();
            impl->busy = false;
            impl->Unlock();
            continue;
        }

        std::string saved_path;
        std::string err_msg;
        bool ok = AsyncAssetScraper::ScrapeSingleCover(cfg_copy, next_item, saved_path, &err_msg);

        impl->Lock();
        if (ok && !saved_path.empty()) {
            ScrapedAssetResult res;
            res.item_id = next_item.id;
            res.cover_path = saved_path;
            res.ok = true;
            impl->completed.push_back(res);
            ++impl->completed_count;
            impl->last_error.clear();
        } else {
            ++impl->failed_count;
            if (!err_msg.empty()) impl->last_error = err_msg;
        }
        impl->busy = false;
        impl->Unlock();
    }
    impl->running = false;
}

#if defined(_XBOX) || defined(_WIN32)
unsigned long __stdcall AsyncAssetScraper::ThreadProc(void* param) {
    WorkerLoop(reinterpret_cast<AsyncAssetScraper::Impl*>(param));
    return 0;
}
#else
void* AsyncAssetScraper::ThreadProc(void* param) {
    WorkerLoop(reinterpret_cast<AsyncAssetScraper::Impl*>(param));
    return NULL;
}
#endif

AsyncAssetScraper::AsyncAssetScraper() : impl_(new Impl()) {}

AsyncAssetScraper::~AsyncAssetScraper() {
    Stop();
    delete impl_;
}

void AsyncAssetScraper::Start(const AssetScraperConfig& cfg) {
    Stop();
    impl_->Lock();
    impl_->cfg = cfg;
    impl_->stop_requested = false;
    impl_->running = cfg.enabled;
    impl_->Unlock();

    if (!cfg.enabled) return;

#if defined(_XBOX) || defined(_WIN32)
    DWORD tid = 0;
    impl_->thread_handle = CreateThread(NULL, 128 * 1024, AsyncAssetScraper::ThreadProc, impl_, 0, &tid);
#ifdef _XBOX
    if (impl_->thread_handle) {
        XSetThreadProcessor(impl_->thread_handle, 5);
        SetThreadPriority(impl_->thread_handle, THREAD_PRIORITY_BELOW_NORMAL);
    }
#endif
    if (!impl_->thread_handle) {
        impl_->running = false;
    }
#else
    if (pthread_create(&impl_->thread_handle, NULL, AsyncAssetScraper::ThreadProc, impl_) == 0) {
        impl_->has_thread = true;
#ifdef __XSDK__
        HANDLE th = xsdk_pthread_handle(impl_->thread_handle);
        if (th) {
            xsdk_thread_place(th, 5);
            xsdk_thread_set_priority(th, -2, NULL);
        }
#endif
    } else {
        impl_->running = false;
    }
#endif
}

void AsyncAssetScraper::UpdateConfig(const AssetScraperConfig& cfg) {
    impl_->Lock();
    impl_->cfg = cfg;
    impl_->Unlock();
    if (cfg.enabled && !impl_->running) {
        Start(cfg);
    }
}

void AsyncAssetScraper::Stop() {
    impl_->stop_requested = true;
#if defined(_XBOX) || defined(_WIN32)
    if (impl_->thread_handle) {
        WaitForSingleObject(impl_->thread_handle, 5000);
        CloseHandle(impl_->thread_handle);
        impl_->thread_handle = NULL;
    }
#else
    if (impl_->has_thread) {
        pthread_join(impl_->thread_handle, NULL);
        impl_->has_thread = false;
    }
#endif
    impl_->running = false;
}

bool AsyncAssetScraper::RequestCover(const LibraryItem& item) {
    if (!impl_->running) return false;
    if (!item.cover_path.empty()) return false;
    if (item.category == CAT_HOMEBREW) return false;

    impl_->Lock();
    if (impl_->seen_ids.find(item.id) != impl_->seen_ids.end()) {
        impl_->Unlock();
        return false;
    }
    if (impl_->queue.size() >= 256) {
        impl_->Unlock();
        return false;
    }
    impl_->seen_ids.insert(item.id);
    impl_->queue.push_back(item);
    impl_->Unlock();
    return true;
}

bool AsyncAssetScraper::PrioritizeCover(const LibraryItem& item) {
    if (!impl_->running) return false;
    if (!item.cover_path.empty()) return false;
    if (item.category == CAT_HOMEBREW) return false;

    impl_->Lock();
    // If already queued, move directly to the front so the visible 3D box downloads next!
    for (std::deque<LibraryItem>::iterator it = impl_->queue.begin(); it != impl_->queue.end(); ++it) {
        if (it->id == item.id) {
            LibraryItem copy = *it;
            impl_->queue.erase(it);
            impl_->queue.push_front(copy);
            impl_->Unlock();
            return true;
        }
    }
    // If not already attempted this session, insert directly at the front
    if (impl_->seen_ids.find(item.id) != impl_->seen_ids.end()) {
        impl_->Unlock();
        return false;
    }
    impl_->seen_ids.insert(item.id);
    impl_->queue.push_front(item);
    impl_->Unlock();
    return true;
}

void AsyncAssetScraper::ResetFailed() {
    impl_->Lock();
    impl_->seen_ids.clear();
    for (size_t i = 0; i < impl_->queue.size(); ++i) {
        impl_->seen_ids.insert(impl_->queue[i].id);
    }
    impl_->failed_count = 0;
    impl_->Unlock();
}

size_t AsyncAssetScraper::EnqueueMissingCovers(const std::vector<LibraryItem>& items, size_t max_enqueue) {
    size_t added = 0;
    for (size_t i = 0; i < items.size() && added < max_enqueue; ++i) {
        if (RequestCover(items[i])) ++added;
    }
    return added;
}

bool AsyncAssetScraper::TakeCompleted(std::vector<ScrapedAssetResult>& out_results) {
    out_results.clear();
    impl_->Lock();
    if (!impl_->completed.empty()) {
        out_results.swap(impl_->completed);
    }
    impl_->Unlock();
    return !out_results.empty();
}

void AsyncAssetScraper::WaitUntilIdle() {
    for (int i = 0; i < 400; ++i) {
        impl_->Lock();
        bool idle = impl_->queue.empty() && !impl_->busy;
        impl_->Unlock();
        if (idle || !impl_->running) return;
        SleepMsLocal(25);
    }
}

size_t AsyncAssetScraper::PendingCount() const {
    impl_->Lock();
    size_t n = impl_->queue.size() + (impl_->busy ? 1 : 0);
    impl_->Unlock();
    return n;
}

size_t AsyncAssetScraper::CompletedCount() const {
    impl_->Lock();
    size_t n = impl_->completed_count;
    impl_->Unlock();
    return n;
}

size_t AsyncAssetScraper::FailedCount() const {
    impl_->Lock();
    size_t n = impl_->failed_count;
    impl_->Unlock();
    return n;
}

std::string AsyncAssetScraper::LastError() const {
    impl_->Lock();
    std::string e = impl_->last_error;
    impl_->Unlock();
    return e;
}

bool AsyncAssetScraper::IsRunning() const {
    return impl_->running;
}

} // namespace c360
