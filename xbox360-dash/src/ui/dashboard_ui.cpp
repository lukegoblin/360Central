#include "dashboard_ui.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

#ifdef __XSDK__
#include "c360central_shaders.h"
#include "xsdk/log.h"
#include "xsdk/present.h"
#endif

namespace c360 {

// Active Theme Palette (ARGB) — updated live by DashboardUI::ApplyTheme() with zero reboot
static u32 kColBgPrimary    = 0xFF0D1117;
static u32 kColBgSecondary  = 0xFF161B22;
static u32 kColBgElevated   = 0xFF21262D;
static u32 kColBorder       = 0xFF30363D;
static u32 kColAccent       = 0xFF58A6FF;
static u32 kColAccentSoft   = 0xFF1F3B5C;
static u32 kColXboxGreen    = 0xFF3FB950;
static u32 kColWarning      = 0xFFD29922;
static u32 kColDanger       = 0xFFF85149;
static u32 kColTextPrimary  = 0xFFE6EDF3;
static u32 kColTextMuted    = 0xFF8B949E;
static u32 kColScrim        = 0xCC06090F;

static const int kQuickMenuCatCount = 5;
#if defined(_XBOX) || defined(__XSDK__)
static const char* kQuickMenuCatLabels[5] = {
    "View & Filters",
    "Library & Covers",
    "Audio, Video & PC",
    "System & Network",
    "Power & Exit"
};
#endif

static const int kDiscoverConsoleCount = 11;
#if defined(_XBOX) || defined(__XSDK__)
static const char* kDiscoverConsoleLabels[11] = {
    "All Systems", "N64", "SNES", "NES", "GBA", "PS1", "Xbox 360", "Xbox OG", "Genesis", "Sega CD", "Arcade"
};
#endif

static const int kAiPresetCount = 5;
static const char* kAiQuickPresets[5] = {
    "Get me 20 popular N64 games",
    "Get me 15 classic SNES platformers",
    "Sort Downloads",
    "Clean duplicates",
    "Check my Xbox 360 library storage"
};

DashboardUI::DashboardUI()
    : active_quick_slot_(0),
      filter_favorites_only_(false),
      filter_recent_only_(false),
      active_tab_key_cache_("all"),
      retro_filter_(""),
      sort_mode_("title"),
      search_query_(""),
      layout_(LAYOUT_COVERFLOW),
      overlay_(OVERLAY_NONE),
      selected_index_(0),
      detail_btn_index_(0),
      quick_menu_cat_(0),
      quick_menu_index_(0),
      filter_drawer_index_(0),
      hw_menu_index_(0),
      launch_ini_index_(0),
      theme_pick_index_(0),
      tu_dlc_section_(0),
      tu_dlc_index_(0),
      companion_configured_port_(kCompanionDefaultHttpPort),
      wishlist_count_(0),
      companion_host_index_(0),
      discover_console_idx_(0),
      discover_view_level_(0),
      discover_item_index_(0),
      discover_gate_active_(false),
      queue_item_index_(0),
      ai_preset_index_(0),
      tc_is_xbox360_mode_(true),
      tc_title_id_(0),
      tc_index_(0),
      sl_title_id_(0),
      sl_room_index_(0),
      stream_plugin_present_(false),
      stream_plugin2_registered_(false),
      stream_menu_index_(0),
      theme_mgr_(NULL),
      scraper_pending_(0),
      scraper_completed_(0),
      tu_title_id_(0),
      tu_media_id_(0),
      salvia_auto_resume_(false),
      welcome_seen_(false),
      welcome_step_(0),
      network_online_(true),
      remote_pad_active_(false),
      ftp_running_(false),
      ftp_port_(21),
      ftp_user_("xboxftp"),
      ftp_clients_(0),
      ftp_bytes_(0),
      file_manager_(NULL),
      launch_ini_(NULL),
      scroll_row_visual_(0.0f),
      coverflow_visual_idx_(0.0f),
      letter_hud_timer_(0),
      letter_hud_char_('A'),
      frame_count_(0)
#ifdef _XBOX
    , device_(NULL),
      vdecl_(NULL),
      vs_(NULL),
      ps_color_(NULL),
      ps_textured_(NULL),
      white_tex_(NULL)
#elif defined(__XSDK__)
    , gfx_ready_(false),
      disp_w_(1280),
      disp_h_(720),
      white_tex_ready_(false),
      vb_slot_(0),
      vb_cursor_(0),
      batch_tex_(NULL),
      batch_point_(false)
#endif
{
#ifdef __XSDK__
    std::memset(&vs_, 0, sizeof(vs_));
    std::memset(&ps_tex_, 0, sizeof(ps_tex_));
    std::memset(&white_tex_, 0, sizeof(white_tex_));
    std::memset(&blend_state_, 0, sizeof(blend_state_));
    std::memset(&sampler_linear_, 0, sizeof(sampler_linear_));
    std::memset(&sampler_point_, 0, sizeof(sampler_point_));
    vb_[0] = NULL;
    vb_[1] = NULL;
    vb_[2] = NULL;
#endif
}

DashboardUI::~DashboardUI() {
#if defined(_XBOX) || defined(__XSDK__)
    ShutdownGraphics();
#endif
}

const std::string& DashboardUI::ActiveTabKey() const {
    return active_tab_key_cache_;
}

int DashboardUI::QuickMenuCatItemCount(int cat) const {
    if (cat == 0) return 5; // Layout, Theme, Filter Consoles, Sort By, Controls & Quick Guide
    if (cat == 1) return 4; // Download Covers Online, Rescan Drives, Add Scan Path, Salvia Auto-Resume
    if (cat == 2) return 5; // PC Companion, Discover, Download Queue, AI Chat, LiNK System Link
    if (cat == 3) return 4; // Temps/Fan/FTP, File Manager, DashLaunch launch.ini, Audio/Video Stream
    return 1;               // Exit to System Dashboard
}

void DashboardUI::ApplySettings(const DashboardSettings& settings) {
    if (settings.layout_mode == "grid") layout_ = LAYOUT_GRID;
    else if (settings.layout_mode == "blades") layout_ = LAYOUT_BLADES;
    else layout_ = LAYOUT_COVERFLOW;
    sort_mode_ = settings.sort_mode.empty() ? std::string("title") : settings.sort_mode;
    salvia_auto_resume_ = settings.salvia_auto_resume;
    welcome_seen_ = settings.welcome_seen;

    enabled_consoles_.clear();
    filter_favorites_only_ = false;
    filter_recent_only_ = false;
    active_quick_slot_ = 0;
    std::string dv = ToLowerAscii(TrimAscii(settings.default_view));
    if (dv == "favorites") {
        filter_favorites_only_ = true;
        active_tab_key_cache_ = "favorites";
    } else if (dv == "recent") {
        filter_recent_only_ = true;
        active_tab_key_cache_ = "recent";
    } else if (!dv.empty() && dv != "all" && dv != "retro") {
        enabled_consoles_.insert(dv);
        active_tab_key_cache_ = dv;
    } else {
        active_tab_key_cache_ = "all";
    }

    if (theme_mgr_ && !settings.theme.empty()) {
        if (theme_mgr_->SelectThemeById(settings.theme)) {
            ApplyTheme(theme_mgr_->ActiveTheme(), false);
        }
    }
}

void DashboardUI::ExportSettings(DashboardSettings& settings) const {
    if (layout_ == LAYOUT_COVERFLOW) settings.layout_mode = "coverflow";
    else if (layout_ == LAYOUT_BLADES) settings.layout_mode = "blades";
    else settings.layout_mode = "grid";
    settings.theme = theme_.id;
    settings.sort_mode = sort_mode_;
    settings.default_view = ActiveTabKey();
    settings.salvia_auto_resume = salvia_auto_resume_;
    settings.welcome_seen = welcome_seen_;
}

void DashboardUI::ApplyTheme(const ThemeDefinition& theme, bool apply_layout) {
    theme_ = theme;
    kColBgPrimary    = theme_.col_bg_primary;
    kColBgSecondary  = theme_.col_bg_secondary;
    kColBgElevated   = theme_.col_bg_elevated;
    kColBorder       = theme_.col_border;
    kColAccent       = theme_.col_accent;
    kColAccentSoft   = theme_.col_accent_soft;
    kColXboxGreen    = theme_.col_xbox_green;
    kColWarning      = theme_.col_warning;
    kColDanger       = theme_.col_danger;
    kColTextPrimary  = theme_.col_text_primary;
    kColTextMuted    = theme_.col_text_muted;
    kColScrim        = theme_.col_scrim;

    if (apply_layout) {
        if (theme_.default_layout == "grid") layout_ = LAYOUT_GRID;
        else if (theme_.default_layout == "coverflow") layout_ = LAYOUT_COVERFLOW;
        else layout_ = LAYOUT_BLADES;
    }
}

void DashboardUI::SetTuDlcData(
    const std::string& item_id,
    const std::string& title,
    u32 title_id,
    u32 media_id,
    const std::vector<InstalledTitleUpdate>& installed_tus,
    const std::vector<InstalledDlcItem>& installed_dlcs,
    const std::vector<RemoteTitleUpdate>& remote_tus,
    const std::string& status_note
) {
    tu_item_id_ = item_id;
    tu_title_ = title;
    tu_title_id_ = title_id;
    tu_media_id_ = media_id;
    tu_installed_ = installed_tus;
    dlc_installed_ = installed_dlcs;
    tu_remote_ = remote_tus;
    tu_status_note_ = status_note;
    tu_dlc_index_ = 0;
}

void DashboardUI::SetScraperStatus(size_t pending, size_t completed) {
    scraper_pending_ = pending;
    scraper_completed_ = completed;
}

void DashboardUI::SetCompanionState(
    const CompanionStatus& status,
    const std::string& configured_host,
    int configured_port,
    int wishlist_count,
    const std::string& note
) {
    companion_status_ = status;
    companion_configured_host_ = configured_host;
    companion_configured_port_ = configured_port > 0 ? configured_port : kCompanionDefaultHttpPort;
    wishlist_count_ = wishlist_count < 0 ? 0 : wishlist_count;
    if (!note.empty()) companion_note_ = note;
}

void DashboardUI::SetDiscoveredHosts(
    const std::vector<DiscoveredCompanionHost>& hosts,
    const std::string& note
) {
    discovered_hosts_ = hosts;
    if (companion_host_index_ >= static_cast<int>(discovered_hosts_.size())) {
        companion_host_index_ = 0;
    }
    if (!note.empty()) companion_note_ = note;
}

void DashboardUI::SetDiscoverResults(
    int view_level,
    const std::string& query,
    const std::string& active_identifier,
    const std::string& active_archive,
    const std::vector<CompanionDiscoverItem>& items,
    const std::string& note
) {
    discover_view_level_ = view_level;
    discover_query_ = query;
    discover_active_id_ = active_identifier;
    discover_active_archive_ = active_archive;
    discover_items_ = items;
    discover_item_index_ = 0;
    discover_gate_active_ = false;
    if (!note.empty()) discover_note_ = note;
}

void DashboardUI::SetQueueSnapshot(const CompanionQueueSnapshot& snap, const std::string& note) {
    queue_snap_ = snap;
    if (queue_item_index_ >= static_cast<int>(queue_snap_.items.size())) {
        queue_item_index_ = 0;
    }
    if (!note.empty()) queue_note_ = note;
}

void DashboardUI::SetAiRunState(const CompanionAiRunState& state, const std::string& prompt) {
    ai_run_state_ = state;
    if (!prompt.empty()) ai_last_prompt_ = prompt;
}

void DashboardUI::SetTrainersData(
    const std::string& item_id,
    const std::string& title,
    u32 title_id,
    const std::vector<Xbox360TrainerEntry>& trainers,
    const std::string& note
) {
    tc_is_xbox360_mode_ = true;
    tc_item_id_ = item_id;
    tc_title_ = title;
    tc_title_id_ = title_id;
    tc_trainers_ = trainers;
    tc_note_ = note;
    if (tc_index_ >= static_cast<int>(tc_trainers_.size())) tc_index_ = 0;
}

void DashboardUI::SetSalviaCheatsData(
    const std::string& item_id,
    const std::string& title,
    const SalviaCheatDocument& cheat_doc,
    const std::string& note
) {
    tc_is_xbox360_mode_ = false;
    tc_item_id_ = item_id;
    tc_title_ = title;
    tc_title_id_ = 0;
    tc_cheat_doc_ = cheat_doc;
    tc_note_ = note;
    if (tc_index_ >= static_cast<int>(tc_cheat_doc_.entries.size())) tc_index_ = 0;
}

void DashboardUI::SetSystemLinkState(
    const SystemLinkReadiness& readiness,
    u32 title_id,
    const std::string& title_name,
    const std::vector<SystemLinkRoom>& rooms,
    const std::string& joined_room_name,
    const std::string& note
) {
    sl_readiness_ = readiness;
    sl_title_id_ = title_id;
    sl_title_name_ = title_name;
    sl_rooms_ = rooms;
    if (!joined_room_name.empty()) sl_joined_room_ = joined_room_name;
    if (!note.empty()) sl_note_ = note;
    if (sl_room_index_ >= static_cast<int>(sl_rooms_.size())) sl_room_index_ = 0;
}

void DashboardUI::SetStreamBridgeState(
    const StreamBridgeConfig& cfg,
    bool plugin_file_present,
    bool plugin2_registered,
    const std::string& note
) {
    stream_cfg_ = cfg;
    stream_plugin_present_ = plugin_file_present;
    stream_plugin2_registered_ = plugin2_registered;
    if (!note.empty()) stream_note_ = note;
}

const std::string& DashboardUI::DiscoverConsoleFilter() const {
    static std::string s_keys[11] = {
        "all", "n64", "snes", "nes", "gba", "ps1", "xbox360", "xbox_og", "megadrive", "sega_cd", "arcade"
    };
    int idx = discover_console_idx_;
    if (idx < 0 || idx >= kDiscoverConsoleCount) idx = 0;
    return s_keys[idx];
}

const CompanionDiscoverItem* DashboardUI::FocusedDiscoverItem() const {
    if (discover_items_.empty()) return NULL;
    if (discover_item_index_ < 0 || discover_item_index_ >= static_cast<int>(discover_items_.size())) return NULL;
    return &discover_items_[static_cast<size_t>(discover_item_index_)];
}

void DashboardUI::SetSalviaContext(const SalviaBackendInfo& backend, const std::vector<ConsoleDefinition>& consoles) {
    salvia_backend_ = backend;
    consoles_ = consoles;
}

void DashboardUI::SetSystemTelemetry(
    const HardwareTelemetry& telemetry,
    const FanPolicy& fan_policy,
    bool ftp_running,
    int ftp_port,
    const std::string& ftp_user,
    int ftp_clients,
    u64 ftp_bytes,
    const std::string& ftp_error
) {
    telemetry_ = telemetry;
    fan_policy_ = fan_policy;
    ftp_running_ = ftp_running;
    ftp_port_ = ftp_port;
    ftp_user_ = ftp_user;
    ftp_clients_ = ftp_clients;
    ftp_bytes_ = ftp_bytes;
    ftp_error_ = ftp_error;
}

void DashboardUI::BindServices(
    const std::vector<MountedDriveInfo>& drives,
    FileManager* file_manager,
    LaunchIniDocument* launch_ini,
    ThemeManager* theme_manager
) {
    bound_drives_ = drives;
    file_manager_ = file_manager;
    launch_ini_ = launch_ini;
    if (theme_manager) {
        theme_mgr_ = theme_manager;
        ApplyTheme(theme_mgr_->ActiveTheme(), false);
    }
}

void DashboardUI::OpenOverlay(OverlayMode mode) {
    overlay_ = mode;
    if (mode == OVERLAY_FILE_MANAGER && file_manager_) {
        file_manager_->RefreshBoth(bound_drives_);
    } else if (mode == OVERLAY_SYSTEM_HARDWARE) {
        hw_menu_index_ = 0;
    } else if (mode == OVERLAY_LAUNCH_INI) {
        launch_ini_index_ = 0;
    } else if (mode == OVERLAY_THEME_PICKER && theme_mgr_) {
        theme_pick_index_ = theme_mgr_->ActiveIndex();
    } else if (mode == OVERLAY_TITLE_UPDATES_DLC) {
        tu_dlc_section_ = 0;
        tu_dlc_index_ = 0;
    } else if (mode == OVERLAY_COMPANION) {
        companion_host_index_ = 0;
    } else if (mode == OVERLAY_DISCOVER) {
        discover_gate_active_ = false;
        if (discover_item_index_ >= static_cast<int>(discover_items_.size())) discover_item_index_ = 0;
    } else if (mode == OVERLAY_QUEUE) {
        queue_item_index_ = 0;
    } else if (mode == OVERLAY_AI_CHAT) {
        if (ai_preset_index_ < 0 || ai_preset_index_ >= kAiPresetCount) ai_preset_index_ = 0;
    } else if (mode == OVERLAY_TRAINERS_CHEATS) {
        tc_index_ = 0;
    } else if (mode == OVERLAY_SYSTEM_LINK) {
        sl_room_index_ = 0;
    } else if (mode == OVERLAY_CONSOLE_FILTERS) {
        filter_drawer_index_ = 0;
    } else if (mode == OVERLAY_QUICK_MENU) {
        quick_menu_cat_ = 0;
        quick_menu_index_ = 0;
    } else if (mode == OVERLAY_WELCOME_GUIDE) {
        welcome_step_ = 0;
    } else if (mode == OVERLAY_STREAMING) {
        stream_menu_index_ = 0;
    }
}

bool DashboardUI::FocusItemById(const LibraryDb& db, const std::string& item_id) {
    if (item_id.empty()) return false;
    RebuildFilteredList(db, item_id);
    const LibraryItem* cur = FocusedItem(db);
    if (cur && cur->id == item_id) return true;

    // Item wasn't visible under current console filter (e.g., returning from Salvia);
    // clear filters so focus lands cleanly on the returned game.
    enabled_consoles_.clear();
    filter_favorites_only_ = false;
    filter_recent_only_ = false;
    active_quick_slot_ = 0;
    active_tab_key_cache_ = "all";
    retro_filter_.clear();
    search_query_.clear();
    RebuildFilteredList(db, item_id);
    cur = FocusedItem(db);
    return (cur != NULL && cur->id == item_id);
}

void DashboardUI::ClampSelection() {
    if (filtered_indices_.empty()) {
        selected_index_ = 0;
    } else {
        if (selected_index_ < 0) selected_index_ = 0;
        if (selected_index_ >= static_cast<int>(filtered_indices_.size())) {
            selected_index_ = static_cast<int>(filtered_indices_.size()) - 1;
        }
    }
}

void DashboardUI::RebuildQuickSlots(const LibraryDb& db) {
    quick_slots_.clear();
    const std::vector<LibraryItem>& all = db.Items();

    size_t fav_cnt = 0;
    size_t rec_cnt = 0;
    for (size_t i = 0; i < all.size(); ++i) {
        if (all[i].favorite) ++fav_cnt;
        if (all[i].last_played_unix > 0) ++rec_cnt;
    }

    QuickFilterSlot s_all;
    s_all.key = "all";
    s_all.label = "All Games";
    s_all.count = all.size();
    quick_slots_.push_back(s_all);

    if (fav_cnt > 0) {
        QuickFilterSlot s_fav;
        s_fav.key = "favorites";
        s_fav.label = "Favorites";
        s_fav.count = fav_cnt;
        quick_slots_.push_back(s_fav);
    }
    if (rec_cnt > 0) {
        QuickFilterSlot s_rec;
        s_rec.key = "recent";
        s_rec.label = "Recent";
        s_rec.count = rec_cnt;
        quick_slots_.push_back(s_rec);
    }

    // Add every individual populated console directly (NO "Retro" bucket!)
    for (size_t i = 0; i < console_options_.size(); ++i) {
        QuickFilterSlot sc;
        sc.key = console_options_[i].key;
        sc.label = console_options_[i].name;
        sc.count = console_options_[i].count;
        quick_slots_.push_back(sc);
    }

    // Re-sync active_quick_slot_ with current checkbox/flag state
    active_quick_slot_ = -1;
    if (enabled_consoles_.empty() && !filter_favorites_only_ && !filter_recent_only_) {
        active_quick_slot_ = 0;
        active_tab_key_cache_ = "all";
    } else if (enabled_consoles_.empty() && filter_favorites_only_ && !filter_recent_only_) {
        active_tab_key_cache_ = "favorites";
        for (size_t i = 0; i < quick_slots_.size(); ++i) {
            if (quick_slots_[i].key == "favorites") { active_quick_slot_ = static_cast<int>(i); break; }
        }
    } else if (enabled_consoles_.empty() && !filter_favorites_only_ && filter_recent_only_) {
        active_tab_key_cache_ = "recent";
        for (size_t i = 0; i < quick_slots_.size(); ++i) {
            if (quick_slots_[i].key == "recent") { active_quick_slot_ = static_cast<int>(i); break; }
        }
    } else if (enabled_consoles_.size() == 1 && !filter_favorites_only_ && !filter_recent_only_) {
        std::string only_key = *enabled_consoles_.begin();
        active_tab_key_cache_ = only_key;
        for (size_t i = 0; i < quick_slots_.size(); ++i) {
            if (quick_slots_[i].key == only_key) { active_quick_slot_ = static_cast<int>(i); break; }
        }
    } else {
        active_tab_key_cache_ = "custom";
    }
}

void DashboardUI::ApplyQuickSlot(int slot_index, const LibraryDb& db) {
    if (quick_slots_.empty()) RebuildQuickSlots(db);
    if (quick_slots_.empty()) return;
    int n = static_cast<int>(quick_slots_.size());
    slot_index = ((slot_index % n) + n) % n;
    const QuickFilterSlot& sl = quick_slots_[static_cast<size_t>(slot_index)];

    enabled_consoles_.clear();
    filter_favorites_only_ = false;
    filter_recent_only_ = false;
    if (sl.key == "favorites") {
        filter_favorites_only_ = true;
    } else if (sl.key == "recent") {
        filter_recent_only_ = true;
    } else if (sl.key != "all") {
        enabled_consoles_.insert(sl.key);
    }
    active_quick_slot_ = slot_index;
    active_tab_key_cache_ = sl.key;
    RebuildFilteredList(db);
}

std::string DashboardUI::ActiveFilterSummary() const {
    if (enabled_consoles_.empty() && !filter_favorites_only_ && !filter_recent_only_) {
        return "All Consoles";
    }
    std::string out;
    if (enabled_consoles_.empty()) {
        out = "All Consoles";
    } else {
        size_t shown = 0;
        for (size_t i = 0; i < console_options_.size(); ++i) {
            if (enabled_consoles_.find(console_options_[i].key) != enabled_consoles_.end()) {
                if (!out.empty()) out += " + ";
                out += console_options_[i].name;
                ++shown;
                if (shown >= 3 && enabled_consoles_.size() > 3) {
                    char more[24];
                    C360_SNPRINTF(more, sizeof(more), " +%u",
                                  static_cast<unsigned int>(enabled_consoles_.size() - shown));
                    out += more;
                    break;
                }
            }
        }
        if (out.empty()) out = "Custom Filter";
    }
    if (filter_favorites_only_) out += " (Favorites)";
    if (filter_recent_only_)    out += " (Recent)";
    return out;
}

void DashboardUI::RebuildFilteredList(const LibraryDb& db, const std::string& preserve_item_id) {
    std::string target_id = preserve_item_id;
    if (target_id.empty()) {
        const LibraryItem* cur = FocusedItem(db);
        if (cur) target_id = cur->id;
    }

    db.GetPopulatedConsoles(console_options_);
    if (console_options_.empty()) {
        filter_drawer_index_ = 0;
    } else if (filter_drawer_index_ >= static_cast<int>(console_options_.size())) {
        filter_drawer_index_ = static_cast<int>(console_options_.size()) - 1;
    } else if (filter_drawer_index_ < 0) {
        filter_drawer_index_ = 0;
    }
    RebuildQuickSlots(db);
    db.QueryIndicesWithFilters(
        enabled_consoles_,
        filter_favorites_only_,
        filter_recent_only_,
        "",
        search_query_,
        sort_mode_,
        filtered_indices_
    );

    selected_index_ = 0;
    if (!target_id.empty()) {
        const std::vector<LibraryItem>& items = db.Items();
        for (size_t i = 0; i < filtered_indices_.size(); ++i) {
            if (items[filtered_indices_[i]].id == target_id) {
                selected_index_ = static_cast<int>(i);
                break;
            }
        }
    }
    ClampSelection();
    if (target_id.empty()) {
        scroll_row_visual_ = 0.0f;
    }
    coverflow_visual_idx_ = static_cast<float>(selected_index_);
}

void DashboardUI::SetSearchQuery(const std::string& query, const LibraryDb& db) {
    search_query_ = TrimAscii(query);
    RebuildFilteredList(db);
}

const LibraryItem* DashboardUI::FocusedItem(const LibraryDb& db) const {
    if (filtered_indices_.empty()) return NULL;
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(filtered_indices_.size())) return NULL;
    size_t real_idx = filtered_indices_[static_cast<size_t>(selected_index_)];
    if (real_idx >= db.Items().size()) return NULL;
    return &db.Items()[real_idx];
}

void DashboardUI::CycleSortMode(const LibraryDb& db) {
    if (sort_mode_ == "title") sort_mode_ = "recent";
    else if (sort_mode_ == "recent") sort_mode_ = "console";
    else if (sort_mode_ == "console") sort_mode_ = "size";
    else sort_mode_ = "title";
    RebuildFilteredList(db);
}

static char FirstTitleBucket(const std::string& title) {
    for (size_t i = 0; i < title.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(title[i]);
        if (std::isalpha(c)) return static_cast<char>(std::toupper(c));
        if (std::isdigit(c)) return '#';
    }
    return '#';
}

void DashboardUI::JumpToNextLetter(const LibraryDb& db, int dir) {
    if (filtered_indices_.empty()) return;
    const std::vector<LibraryItem>& items = db.Items();
    char cur_letter = FirstTitleBucket(items[filtered_indices_[static_cast<size_t>(selected_index_)]].title);

    int count = static_cast<int>(filtered_indices_.size());
    int step = (dir >= 0) ? 1 : -1;
    for (int offset = 1; offset <= count; ++offset) {
        int cand = (selected_index_ + offset * step) % count;
        if (cand < 0) cand += count;
        char c = FirstTitleBucket(items[filtered_indices_[static_cast<size_t>(cand)]].title);
        if (c != cur_letter) {
            // If moving backwards, snap to the first item of that target letter bucket
            if (step < 0) {
                while (cand > 0 && FirstTitleBucket(items[filtered_indices_[static_cast<size_t>(cand - 1)]].title) == c) {
                    --cand;
                }
            }
            selected_index_ = cand;
            letter_hud_char_ = c;
            letter_hud_timer_ = 75;
            return;
        }
    }
    letter_hud_char_ = cur_letter;
    letter_hud_timer_ = 45;
}

DashboardAction DashboardUI::Update(const InputFrame& in, LibraryDb& db) {
    DashboardAction act;
    ++frame_count_;
    if (letter_hud_timer_ > 0) --letter_hud_timer_;

    if (in.exit_chord) {
        act.type = ACTION_EXIT_DASHBOARD;
        return act;
    }

    // 0. Concise 4-Step New-User Walkthrough Tour (spotlights live dashboard regions)
    if (overlay_ == OVERLAY_WELCOME_GUIDE) {
        static const int kTourSteps = 4;
        if (in.btn_b || in.btn_back) {
            overlay_ = OVERLAY_NONE;
            if (!welcome_seen_) {
                welcome_seen_ = true;
                act.type = ACTION_SAVE_SETTINGS;
            }
            return act;
        }
        if (in.btn_lb || in.nav_left) {
            if (welcome_step_ > 0) --welcome_step_;
            return act;
        }
        if (in.btn_a || in.btn_rb || in.nav_right || in.btn_start) {
            if (welcome_step_ + 1 < kTourSteps) {
                ++welcome_step_;
            } else {
                overlay_ = OVERLAY_NONE;
                welcome_step_ = 0;
                if (!welcome_seen_) {
                    welcome_seen_ = true;
                    act.type = ACTION_SAVE_SETTINGS;
                }
            }
            return act;
        }
        return act;
    }

    // 1. Game Detail Sheet overlay
    if (overlay_ == OVERLAY_DETAIL) {
        if (in.btn_b || in.btn_x) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        if (in.nav_left)  detail_btn_index_ = (detail_btn_index_ + 3) % 4;
        if (in.nav_right) detail_btn_index_ = (detail_btn_index_ + 1) % 4;
        // LB / RB cycles active disc for multi-disc Xbox 360 & Retro games
        if (in.btn_lb || in.btn_rb) {
            const LibraryItem* it = FocusedItem(db);
            if (it && it->disc_count > 1) {
                int count = !it->disc_paths.empty()
                    ? static_cast<int>(it->disc_paths.size())
                    : static_cast<int>(it->disc_count);
                int cur = static_cast<int>(it->active_disc_index);
                int next = (cur + (in.btn_rb ? 1 : (count - 1))) % count;
                db.SetActiveDisc(it->id, static_cast<u8>(next));
                act.type = ACTION_SAVE_SETTINGS;
                char dbuf[64];
                C360_SNPRINTF(dbuf, sizeof(dbuf), "Selected Disc %d of %d", next + 1, count);
                act.message = dbuf;
            }
            return act;
        }
        // Y assigns a custom user category to this title
        if (in.btn_y) {
            const LibraryItem* it = FocusedItem(db);
            if (it) {
                act.type = ACTION_SET_CUSTOM_CAT_OSK;
                act.item_id = it->id;
            }
            return act;
        }
        // LT opens Trainers (Xbox 360) or Salvia .cht Cheat Browser (Retro)
        if (in.btn_lt) {
            const LibraryItem* it = FocusedItem(db);
            if (it) {
                act.type = ACTION_OPEN_TRAINERS_CHEATS;
                act.item_id = it->id;
            }
            return act;
        }
        // RT opens LiNK / XLink Kai System Link lobby browser
        if (in.btn_rt) {
            const LibraryItem* it = FocusedItem(db);
            if (it) {
                act.type = ACTION_OPEN_SYSTEM_LINK;
                act.item_id = it->id;
            }
            return act;
        }
        if (in.btn_start) {
            const LibraryItem* it = FocusedItem(db);
            if (it) {
                std::string prev_id = it->id;
                db.ToggleFavorite(prev_id);
                if (filter_favorites_only_ || ActiveTabKey() == "favorites") {
                    RebuildFilteredList(db, prev_id);
                    const LibraryItem* after = FocusedItem(db);
                    if (!after || after->id != prev_id) overlay_ = OVERLAY_NONE;
                }
                act.type = ACTION_SAVE_SETTINGS;
            }
            return act;
        }
        if (in.btn_a) {
            const LibraryItem* it = FocusedItem(db);
            if (detail_btn_index_ == 0 && it) {
                act.type = ACTION_LAUNCH_ITEM;
                act.item_id = it->id;
            } else if (detail_btn_index_ == 1 && it) {
                std::string prev_id = it->id;
                db.ToggleFavorite(prev_id);
                if (filter_favorites_only_ || ActiveTabKey() == "favorites") {
                    RebuildFilteredList(db, prev_id);
                    const LibraryItem* after = FocusedItem(db);
                    if (!after || after->id != prev_id) overlay_ = OVERLAY_NONE;
                }
                act.type = ACTION_SAVE_SETTINGS;
            } else if (detail_btn_index_ == 2 && it) {
                if (it->title_id != 0 && (it->category == CAT_XBOX360 || it->category == CAT_XBLA)) {
                    act.type = ACTION_OPEN_TU_DLC;
                    act.item_id = it->id;
                } else {
                    act.type = ACTION_SCRAPE_COVERS;
                    act.item_id = it->id;
                }
            } else {
                overlay_ = OVERLAY_NONE;
            }
        }
        return act;
    }

    // 1b. Title Updates & DLC Manager overlay
    if (overlay_ == OVERLAY_TITLE_UPDATES_DLC) {
        if (in.btn_b || in.btn_back) {
            overlay_ = OVERLAY_DETAIL;
            return act;
        }
        if (in.btn_lb || in.nav_left) {
            tu_dlc_section_ = (tu_dlc_section_ + 2) % 3;
            tu_dlc_index_ = 0;
            return act;
        }
        if (in.btn_rb || in.nav_right) {
            tu_dlc_section_ = (tu_dlc_section_ + 1) % 3;
            tu_dlc_index_ = 0;
            return act;
        }
        int cur_len = 0;
        if (tu_dlc_section_ == 0) cur_len = static_cast<int>(tu_installed_.size());
        else if (tu_dlc_section_ == 1) cur_len = static_cast<int>(tu_remote_.size());
        else cur_len = static_cast<int>(dlc_installed_.size());

        if (cur_len > 0) {
            if (in.nav_up)   tu_dlc_index_ = (tu_dlc_index_ + cur_len - 1) % cur_len;
            if (in.nav_down) tu_dlc_index_ = (tu_dlc_index_ + 1) % cur_len;
        }
        if (in.btn_x) {
            act.type = ACTION_QUERY_UNITY_TU;
            act.item_id = tu_item_id_;
            return act;
        }
        if (in.btn_a && cur_len > 0) {
            if (tu_dlc_section_ == 0) {
                act.type = ACTION_TOGGLE_TU_ENABLED;
                act.item_id = tu_item_id_;
                act.aux_index = tu_dlc_index_;
            } else if (tu_dlc_section_ == 1) {
                act.type = ACTION_DOWNLOAD_UNITY_TU;
                act.item_id = tu_item_id_;
                act.aux_index = tu_dlc_index_;
            }
            return act;
        }
        return act;
    }

    // 1c. Live JSON Theme & Layout Picker overlay
    if (overlay_ == OVERLAY_THEME_PICKER) {
        if (in.btn_b || in.btn_back) {
            if (theme_mgr_) ApplyTheme(theme_mgr_->ActiveTheme(), false);
            overlay_ = OVERLAY_NONE;
            return act;
        }
        if (theme_mgr_ && !theme_mgr_->Themes().empty()) {
            int n = static_cast<int>(theme_mgr_->Themes().size());
            if (in.nav_up) {
                theme_pick_index_ = (theme_pick_index_ + n - 1) % n;
                ApplyTheme(theme_mgr_->Themes()[static_cast<size_t>(theme_pick_index_)], true);
            }
            if (in.nav_down) {
                theme_pick_index_ = (theme_pick_index_ + 1) % n;
                ApplyTheme(theme_mgr_->Themes()[static_cast<size_t>(theme_pick_index_)], true);
            }
            if (in.btn_a) {
                theme_mgr_->SelectThemeByIndex(theme_pick_index_);
                ApplyTheme(theme_mgr_->ActiveTheme(), true);
                overlay_ = OVERLAY_NONE;
                act.type = ACTION_APPLY_THEME;
                act.item_id = theme_mgr_->ActiveTheme().id;
                act.message = "Theme applied live: " + theme_mgr_->ActiveTheme().name;
            }
        }
        return act;
    }

    // 2. Aurora-style Per-Console Checkboxes & Sort Filter Drawer ([Y] from main screen)
    if (overlay_ == OVERLAY_CONSOLE_FILTERS) {
        if (in.btn_b || in.btn_back) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        int n = static_cast<int>(console_options_.size());
        if (n > 0) {
            if (in.nav_up)   filter_drawer_index_ = (filter_drawer_index_ + n - 1) % n;
            if (in.nav_down) filter_drawer_index_ = (filter_drawer_index_ + 1) % n;
        }
        if (in.btn_a && n > 0 && filter_drawer_index_ >= 0 && filter_drawer_index_ < n) {
            // Toggle this console's checkbox live!
            // Note: empty enabled_consoles_ means "all checked". When unchecking one from "all",
            // materialize all other consoles into enabled_consoles_ so the unchecked one disappears.
            const std::string& key = console_options_[static_cast<size_t>(filter_drawer_index_)].key;
            if (enabled_consoles_.empty()) {
                for (size_t i = 0; i < console_options_.size(); ++i) {
                    if (console_options_[i].key != key) {
                        enabled_consoles_.insert(console_options_[i].key);
                    }
                }
            } else if (enabled_consoles_.find(key) != enabled_consoles_.end()) {
                enabled_consoles_.erase(key);
                // If user unchecked the very last checked console, select just none -> keep empty?
                // Actually if they uncheck the last one, reset to "all" so library never silently looks broken,
                // OR allow cycling. Better: if size becomes 0, reset to All and show a helpful toast!
                if (enabled_consoles_.empty()) {
                    act.message = "All consoles shown (use [X] to clear or select individual consoles)";
                }
            } else {
                enabled_consoles_.insert(key);
                if (enabled_consoles_.size() >= console_options_.size()) {
                    enabled_consoles_.clear(); // Normalized "all checked"
                }
            }
            RebuildFilteredList(db);
            return act;
        }
        // [X]: Toggle between "Show Only Focused Console" / "Check All Consoles"
        if (in.btn_x && n > 0 && filter_drawer_index_ >= 0 && filter_drawer_index_ < n) {
            if (enabled_consoles_.empty()) {
                // Quick-isolate the currently highlighted console!
                const std::string& key = console_options_[static_cast<size_t>(filter_drawer_index_)].key;
                enabled_consoles_.insert(key);
            } else {
                // Re-check all consoles
                enabled_consoles_.clear();
            }
            RebuildFilteredList(db);
            return act;
        }
        if (in.btn_lb || in.btn_rb) {
            CycleSortMode(db);
            act.type = ACTION_SAVE_SETTINGS;
            return act;
        }
        if (in.btn_lt) {
            filter_favorites_only_ = !filter_favorites_only_;
            RebuildFilteredList(db);
            return act;
        }
        if (in.btn_rt) {
            filter_recent_only_ = !filter_recent_only_;
            RebuildFilteredList(db);
            return act;
        }
        if (in.btn_y) {
            overlay_ = OVERLAY_NONE;
            act.type = ACTION_OPEN_SEARCH_OSK;
            return act;
        }
        if (in.btn_start) {
            enabled_consoles_.clear();
            filter_favorites_only_ = false;
            filter_recent_only_ = false;
            search_query_.clear();
            RebuildFilteredList(db);
            act.message = "Cleared all console filters and search.";
            return act;
        }
        return act;
    }

    // 3. Aurora-style 2-Column System Menu overlay ([Start] or [Back])
    if (overlay_ == OVERLAY_QUICK_MENU) {
        if (in.btn_b || in.btn_back || in.btn_start) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        if (in.btn_lb || in.nav_left) {
            quick_menu_cat_ = (quick_menu_cat_ + kQuickMenuCatCount - 1) % kQuickMenuCatCount;
            quick_menu_index_ = 0;
            return act;
        }
        if (in.btn_rb || in.nav_right) {
            quick_menu_cat_ = (quick_menu_cat_ + 1) % kQuickMenuCatCount;
            quick_menu_index_ = 0;
            return act;
        }
        int cat_items = QuickMenuCatItemCount(quick_menu_cat_);
        if (cat_items > 0) {
            if (in.nav_up)   quick_menu_index_ = (quick_menu_index_ + cat_items - 1) % cat_items;
            if (in.nav_down) quick_menu_index_ = (quick_menu_index_ + 1) % cat_items;
        }
        if (in.btn_a) {
            if (quick_menu_cat_ == 0) {
                // Category 0: View & Filters
                if (quick_menu_index_ == 0) {
                    if (layout_ == LAYOUT_COVERFLOW) layout_ = LAYOUT_GRID;
                    else if (layout_ == LAYOUT_GRID) layout_ = LAYOUT_BLADES;
                    else layout_ = LAYOUT_COVERFLOW;
                    overlay_ = OVERLAY_NONE;
                    act.type = ACTION_SAVE_SETTINGS;
                } else if (quick_menu_index_ == 1) {
                    OpenOverlay(OVERLAY_THEME_PICKER);
                } else if (quick_menu_index_ == 2) {
                    OpenOverlay(OVERLAY_CONSOLE_FILTERS);
                } else if (quick_menu_index_ == 3) {
                    CycleSortMode(db);
                    act.type = ACTION_SAVE_SETTINGS;
                } else if (quick_menu_index_ == 4) {
                    OpenOverlay(OVERLAY_WELCOME_GUIDE);
                }
            } else if (quick_menu_cat_ == 1) {
                // Category 1: Library & Covers
                if (quick_menu_index_ == 0) {
                    overlay_ = OVERLAY_NONE;
                    act.type = ACTION_SCRAPE_COVERS;
                } else if (quick_menu_index_ == 1) {
                    overlay_ = OVERLAY_NONE;
                    act.type = ACTION_RESCAN_LIBRARY;
                } else if (quick_menu_index_ == 2) {
                    overlay_ = OVERLAY_NONE;
                    act.type = ACTION_ADD_SCAN_PATH_OSK;
                } else if (quick_menu_index_ == 3) {
                    salvia_auto_resume_ = !salvia_auto_resume_;
                    act.type = ACTION_SAVE_SETTINGS;
                }
            } else if (quick_menu_cat_ == 2) {
                // Category 2: Audio, Video & PC Link (Audio/Video right at the top!)
                if (quick_menu_index_ == 0) {
                    OpenOverlay(OVERLAY_STREAMING);
                } else if (quick_menu_index_ == 1) {
                    OpenOverlay(OVERLAY_COMPANION);
                } else if (quick_menu_index_ == 2) {
                    OpenOverlay(OVERLAY_DISCOVER);
                } else if (quick_menu_index_ == 3) {
                    OpenOverlay(OVERLAY_QUEUE);
                    act.type = ACTION_QUEUE_REFRESH;
                } else if (quick_menu_index_ == 4) {
                    OpenOverlay(OVERLAY_AI_CHAT);
                }
            } else if (quick_menu_cat_ == 3) {
                // Category 3: System & Network
                if (quick_menu_index_ == 0) {
                    OpenOverlay(OVERLAY_SYSTEM_HARDWARE);
                } else if (quick_menu_index_ == 1) {
                    const LibraryItem* cur = FocusedItem(db);
                    act.type = ACTION_OPEN_SYSTEM_LINK;
                    if (cur) act.item_id = cur->id;
                } else if (quick_menu_index_ == 2) {
                    OpenOverlay(OVERLAY_FILE_MANAGER);
                } else if (quick_menu_index_ == 3) {
                    OpenOverlay(OVERLAY_LAUNCH_INI);
                }
            } else {
                // Category 4: Power & Exit
                act.type = ACTION_EXIT_DASHBOARD;
            }
        }
        return act;
    }

    // 3e. Phase 5: PC Companion Pairing & Wishlist Sync overlay
    if (overlay_ == OVERLAY_COMPANION) {
        if (in.btn_b || in.btn_back) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        if (!discovered_hosts_.empty()) {
            int n = static_cast<int>(discovered_hosts_.size());
            if (in.nav_up)   companion_host_index_ = (companion_host_index_ + n - 1) % n;
            if (in.nav_down) companion_host_index_ = (companion_host_index_ + 1) % n;
        }
        if (in.btn_x) {
            act.type = ACTION_COMPANION_DISCOVER_LAN;
            return act;
        }
        if (in.btn_y) {
            act.type = ACTION_COMPANION_MANUAL_IP_OSK;
            return act;
        }
        if (in.btn_a) {
            act.type = ACTION_COMPANION_PAIR_PIN_OSK;
            act.aux_index = companion_host_index_;
            if (!discovered_hosts_.empty() &&
                companion_host_index_ >= 0 &&
                companion_host_index_ < static_cast<int>(discovered_hosts_.size())) {
                act.item_id = discovered_hosts_[static_cast<size_t>(companion_host_index_)].host_ip;
            } else {
                act.item_id = companion_configured_host_;
            }
            return act;
        }
        if (in.btn_lb) {
            act.type = ACTION_COMPANION_SYNC_WISHLIST;
            return act;
        }
        if (in.btn_start) {
            act.type = ACTION_COMPANION_UNPAIR;
            return act;
        }
        return act;
    }

    // 3f. Phase 5: On-Console Discover (Internet Archive) + Heavy-File Gate & Offline PC Wishlist
    if (overlay_ == OVERLAY_DISCOVER) {
        if (discover_gate_active_) {
            if (in.btn_b || in.btn_back) {
                discover_gate_active_ = false;
                return act;
            }
            if (in.btn_a) {
                act.type = ACTION_DISCOVER_SAVE_WISHLIST;
                act.item_id = discover_gate_item_.identifier;
                act.message = discover_gate_item_.filename;
                discover_gate_active_ = false;
                return act;
            }
            if (in.btn_x) {
                discover_gate_active_ = false;
                OpenOverlay(OVERLAY_COMPANION);
                return act;
            }
            return act;
        }

        if (in.btn_back) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        if (in.btn_b) {
            if (discover_view_level_ > 0) {
                discover_view_level_ = 0;
                discover_active_id_.clear();
                discover_active_archive_.clear();
                act.type = ACTION_DISCOVER_SEARCH_OSK;
                act.aux_index = 1; // 1 = re-run existing query without prompting OSK
            } else {
                overlay_ = OVERLAY_NONE;
            }
            return act;
        }
        if (in.btn_lb) {
            discover_console_idx_ = (discover_console_idx_ + kDiscoverConsoleCount - 1) % kDiscoverConsoleCount;
            return act;
        }
        if (in.btn_rb) {
            discover_console_idx_ = (discover_console_idx_ + 1) % kDiscoverConsoleCount;
            return act;
        }
        if (in.btn_y) {
            act.type = ACTION_DISCOVER_SEARCH_OSK;
            act.aux_index = 0;
            return act;
        }

        int n = static_cast<int>(discover_items_.size());
        if (n > 0) {
            if (in.nav_up)   discover_item_index_ = (discover_item_index_ + n - 1) % n;
            if (in.nav_down) discover_item_index_ = (discover_item_index_ + 1) % n;
        }

        const CompanionDiscoverItem* sel = FocusedDiscoverItem();
        if (sel && (in.btn_a || in.btn_x)) {
            bool force_download = in.btn_x;
            if (!force_download && discover_view_level_ == 0 && !sel->is_file_entry) {
                act.type = ACTION_DISCOVER_OPEN_ITEM;
                act.item_id = sel->identifier;
                return act;
            }
            if (!force_download && discover_view_level_ == 1 && sel->is_archive_pack) {
                act.type = ACTION_DISCOVER_OPEN_ARCHIVE;
                act.item_id = sel->identifier;
                act.message = sel->filename;
                return act;
            }

            // Evaluate heavy-file gate (Xbox 360 ISO, OG Xbox ISO, .7z/.rar, or >= 150 MB)
            std::string eff_console = !sel->console_key.empty()
                ? sel->console_key
                : (DiscoverConsoleFilter() == "all" ? std::string("") : DiscoverConsoleFilter());
            std::string eff_filename = !sel->filename.empty() ? sel->filename : sel->title;
            DownloadGateDecision gate = EvaluateDownloadGate(
                eff_console, eff_filename, sel->size_bytes, companion_status_.connected
            );
            if (gate.requires_pc) {
                discover_gate_active_ = true;
                discover_gate_decision_ = gate;
                discover_gate_item_ = *sel;
                if (discover_gate_item_.console_key.empty()) discover_gate_item_.console_key = eff_console;
                if (discover_gate_item_.filename.empty()) discover_gate_item_.filename = eff_filename;
                return act;
            }

            if (companion_status_.connected) {
                act.type = ACTION_DISCOVER_ENQUEUE_PC;
                act.item_id = sel->identifier;
                act.message = eff_filename;
                act.aux_index = discover_item_index_;
            } else {
                // Phase 6: Check if lightweight (< 150 MB) directly playable retro ROM for standalone download
                DownloadGateDecision standalone_gate = CheckStandaloneEligibility(
                    eff_console, eff_filename, sel->size_bytes
                );
                if (!standalone_gate.requires_pc) {
                    act.type = ACTION_DISCOVER_DIRECT_DOWNLOAD;
                    act.item_id = sel->identifier;
                    act.message = eff_filename;
                    act.aux_index = discover_item_index_;
                } else {
                    discover_gate_active_ = true;
                    discover_gate_decision_ = standalone_gate;
                    discover_gate_item_ = *sel;
                    if (discover_gate_item_.console_key.empty()) discover_gate_item_.console_key = eff_console;
                    if (discover_gate_item_.filename.empty()) discover_gate_item_.filename = eff_filename;
                }
            }
            return act;
        }
        return act;
    }

    // 3g. Phase 5: Live Download Queue monitor overlay
    if (overlay_ == OVERLAY_QUEUE) {
        if (in.btn_b || in.btn_back) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        int n = static_cast<int>(queue_snap_.items.size());
        if (n > 0) {
            if (in.nav_up)   queue_item_index_ = (queue_item_index_ + n - 1) % n;
            if (in.nav_down) queue_item_index_ = (queue_item_index_ + 1) % n;
        }
        if (in.btn_a) {
            act.type = ACTION_QUEUE_TOGGLE_PAUSE;
            return act;
        }
        if (in.btn_x) {
            act.type = ACTION_QUEUE_REFRESH;
            return act;
        }
        return act;
    }

    // 3h. Phase 5: On-Console AI Chat Assistant overlay
    if (overlay_ == OVERLAY_AI_CHAT) {
        if (in.btn_b || in.btn_back) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        if (in.nav_up)   ai_preset_index_ = (ai_preset_index_ + kAiPresetCount - 1) % kAiPresetCount;
        if (in.nav_down) ai_preset_index_ = (ai_preset_index_ + 1) % kAiPresetCount;
        if (in.btn_x && !companion_status_.connected) {
            OpenOverlay(OVERLAY_COMPANION);
            return act;
        }
        if (in.btn_a) {
            if (!companion_status_.connected) {
                act.message = "Pair a Windows/macOS PC Companion first (press [X]) to run AI Chat.";
                return act;
            }
            act.type = ACTION_AI_RUN_PRESET;
            act.item_id = kAiQuickPresets[ai_preset_index_];
            act.aux_index = ai_preset_index_;
            return act;
        }
        if (in.btn_y) {
            if (!companion_status_.connected) {
                act.message = "Pair a Windows/macOS PC Companion first (press [X]) to run AI Chat.";
                return act;
            }
            act.type = ACTION_AI_PROMPT_OSK;
            return act;
        }
        return act;
    }

    // 3i. Phase 6: Xbox 360 Trainers & Salvia .cht Cheat Browser overlay
    if (overlay_ == OVERLAY_TRAINERS_CHEATS) {
        if (in.btn_b || in.btn_back) {
            overlay_ = OVERLAY_DETAIL;
            return act;
        }
        int n = tc_is_xbox360_mode_
            ? static_cast<int>(tc_trainers_.size())
            : static_cast<int>(tc_cheat_doc_.entries.size());
        if (n > 0) {
            if (in.nav_up)   tc_index_ = (tc_index_ + n - 1) % n;
            if (in.nav_down) tc_index_ = (tc_index_ + 1) % n;
            if (in.btn_a) {
                act.type = ACTION_TOGGLE_TRAINER_OR_CHEAT;
                act.item_id = tc_item_id_;
                act.aux_index = tc_index_;
                return act;
            }
        }
        return act;
    }

    // 3j. Phase 6: LiNK / XLink Kai System Link Lobby Browser overlay
    if (overlay_ == OVERLAY_SYSTEM_LINK) {
        if (in.btn_b || in.btn_back) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        int n = static_cast<int>(sl_rooms_.size());
        if (n > 0) {
            if (in.nav_up)   sl_room_index_ = (sl_room_index_ + n - 1) % n;
            if (in.nav_down) sl_room_index_ = (sl_room_index_ + 1) % n;
        }
        if (in.btn_x) {
            if (!sl_readiness_.ping_patch_enabled) {
                act.type = ACTION_SYSTEM_LINK_ENABLE_PINGPATCH;
            } else {
                act.type = ACTION_SYSTEM_LINK_SCAN_KAI;
            }
            return act;
        }
        if (in.btn_y) {
            act.type = ACTION_SYSTEM_LINK_QUERY_ROOMS;
            return act;
        }
        if (in.btn_lb) {
            act.type = ACTION_SYSTEM_LINK_SCAN_KAI;
            return act;
        }
        if (in.btn_a && n > 0) {
            act.type = ACTION_SYSTEM_LINK_JOIN_ROOM;
            act.aux_index = sl_room_index_;
            act.item_id = sl_rooms_[static_cast<size_t>(sl_room_index_)].name;
            return act;
        }
        return act;
    }

    // 3k. Plain-English Audio & Video Streaming + 5.1 Surround + PC Auto-Find overlay
    if (overlay_ == OVERLAY_STREAMING) {
        static const int kStreamRows = 9;
        if (in.btn_b || in.btn_back) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        if (in.nav_up)   stream_menu_index_ = (stream_menu_index_ + kStreamRows - 1) % kStreamRows;
        if (in.nav_down) stream_menu_index_ = (stream_menu_index_ + 1) % kStreamRows;
        if (in.btn_x) {
            act.type = ACTION_STREAM_TEST_TONE;
            return act;
        }
        if (in.btn_y) {
            act.type = ACTION_STREAM_AUTO_FIND_PC;
            return act;
        }
        if (in.btn_a || in.nav_left || in.nav_right) {
            if (stream_menu_index_ == 0) {
                stream_cfg_.audio_enabled = !stream_cfg_.audio_enabled;
                act.type = ACTION_STREAM_SAVE_CONFIG;
            } else if (stream_menu_index_ == 1) {
                stream_cfg_.hdmi_audio_enabled = !stream_cfg_.hdmi_audio_enabled;
                act.type = ACTION_STREAM_SAVE_CONFIG;
            } else if (stream_menu_index_ == 2) {
                stream_cfg_.audio_surround = !stream_cfg_.audio_surround;
                act.type = ACTION_STREAM_SAVE_CONFIG;
            } else if (stream_menu_index_ == 3) {
                stream_cfg_.video_enabled = !stream_cfg_.video_enabled;
                act.type = ACTION_STREAM_SAVE_CONFIG;
            } else if (stream_menu_index_ == 4) {
                if (stream_cfg_.video_width <= 640 && stream_cfg_.video_fps >= 28) {
                    stream_cfg_.video_width = 800; stream_cfg_.video_height = 448; stream_cfg_.video_fps = 30;
                } else if (stream_cfg_.video_width <= 800 && stream_cfg_.video_width > 640) {
                    stream_cfg_.video_width = 960; stream_cfg_.video_height = 544; stream_cfg_.video_fps = 30;
                } else if (stream_cfg_.video_width <= 960 && stream_cfg_.video_width > 640) {
                    stream_cfg_.video_width = 1280; stream_cfg_.video_height = 720; stream_cfg_.video_fps = 24;
                } else if (stream_cfg_.video_width >= 1280) {
                    stream_cfg_.video_width = 640; stream_cfg_.video_height = 360; stream_cfg_.video_fps = 20;
                } else {
                    stream_cfg_.video_width = 640; stream_cfg_.video_height = 360; stream_cfg_.video_fps = 30;
                }
                act.type = ACTION_STREAM_SAVE_CONFIG;
            } else if (stream_menu_index_ == 5 && in.btn_a) {
                act.type = ACTION_STREAM_SET_IP_OSK;
            } else if (stream_menu_index_ == 6 && in.btn_a) {
                act.type = ACTION_STREAM_TEST_TONE;
            } else if (stream_menu_index_ == 7) {
                stream_cfg_.guide_home_branding = !stream_cfg_.guide_home_branding;
                act.type = ACTION_STREAM_SAVE_CONFIG;
            } else if (stream_menu_index_ == 8 && in.btn_a) {
                act.type = ACTION_STREAM_TOGGLE_PLUGIN2;
            }
        }
        return act;
    }

    // 3b. Dual-Pane File Manager overlay
    if (overlay_ == OVERLAY_FILE_MANAGER) {
        if (in.btn_back) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        if (!file_manager_) {
            if (in.btn_b) overlay_ = OVERLAY_NONE;
            return act;
        }
        if (in.btn_lb || in.btn_rb || in.nav_left || in.nav_right) {
            file_manager_->SwitchPane();
            return act;
        }
        if (in.nav_up)   file_manager_->MoveSelection(-1, 12);
        if (in.nav_down) file_manager_->MoveSelection(+1, 12);
        if (in.btn_b) {
            if (!file_manager_->NavigateUp(bound_drives_)) {
                overlay_ = OVERLAY_NONE;
            }
            return act;
        }
        if (in.btn_a) {
            std::string launch_xex;
            if (file_manager_->EnterSelected(bound_drives_, launch_xex) && !launch_xex.empty()) {
                act.type = ACTION_LAUNCH_RAW_XEX;
                act.item_id = launch_xex;
                act.message = "Launching " + BaseName(launch_xex);
            }
            return act;
        }
        if (in.btn_x) {
            file_manager_->CopySelectedToOtherPane(bound_drives_, act.message);
            return act;
        }
        if (in.btn_y) {
            file_manager_->MoveSelectedToOtherPane(bound_drives_, act.message);
            return act;
        }
        if (in.btn_start) {
            file_manager_->DeleteSelected(bound_drives_, act.message);
            return act;
        }
        if (in.btn_lt) {
            const DirEntry* sel = file_manager_->SelectedEntry();
            if (sel && !file_manager_->ActivePane().current_dir.empty()) {
                act.type = ACTION_FM_RENAME_OSK;
                act.item_id = sel->name;
            } else {
                act.message = "Select a file or folder inside a drive to rename.";
            }
            return act;
        }
        if (in.btn_rt) {
            if (!file_manager_->ActivePane().current_dir.empty()) {
                act.type = ACTION_FM_MKDIR_OSK;
            } else {
                act.message = "Open a drive first to create a new folder.";
            }
            return act;
        }
        return act;
    }

    // 3c. SMC Hardware Telemetry, Fan Control & FTP Server overlay
    if (overlay_ == OVERLAY_SYSTEM_HARDWARE) {
        static const int kHwRows = 6;
        if (in.btn_b || in.btn_back) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        if (in.nav_up)   hw_menu_index_ = (hw_menu_index_ + kHwRows - 1) % kHwRows;
        if (in.nav_down) hw_menu_index_ = (hw_menu_index_ + 1) % kHwRows;

        int delta = in.nav_right ? +1 : (in.nav_left ? -1 : 0);
        if (hw_menu_index_ == 0 && (in.btn_a || delta != 0)) {
            fan_policy_.manual_override = !fan_policy_.manual_override;
            act.type = ACTION_APPLY_FAN_POLICY;
        } else if (hw_menu_index_ == 1 && delta != 0) {
            fan_policy_.manual_override = true;
            fan_policy_.manual_percent = SmcHardwareMonitor::ClampSafeFanPercent(fan_policy_.manual_percent + delta * 5);
            act.type = ACTION_APPLY_FAN_POLICY;
        } else if (hw_menu_index_ == 2 && delta != 0) {
            fan_policy_.target_cpu_c = SmcHardwareMonitor::ClampTargetTempC(fan_policy_.target_cpu_c + delta);
            act.type = ACTION_APPLY_FAN_POLICY;
        } else if (hw_menu_index_ == 3 && delta != 0) {
            fan_policy_.target_gpu_c = SmcHardwareMonitor::ClampTargetTempC(fan_policy_.target_gpu_c + delta);
            act.type = ACTION_APPLY_FAN_POLICY;
        } else if (hw_menu_index_ == 4 && delta != 0) {
            fan_policy_.target_edram_c = SmcHardwareMonitor::ClampTargetTempC(fan_policy_.target_edram_c + delta);
            act.type = ACTION_APPLY_FAN_POLICY;
        } else if (hw_menu_index_ == 5 && (in.btn_a || delta != 0)) {
            act.type = ACTION_TOGGLE_FTP;
        }
        return act;
    }

    // 3d. DashLaunch launch.ini Safe Editor overlay (Full Aurora/DashLaunch Parity + Live Anti-Ban Guard)
    if (overlay_ == OVERLAY_LAUNCH_INI) {
        static const int kIniRows = 15;
        if (in.btn_b || in.btn_back) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        if (in.nav_up)   launch_ini_index_ = (launch_ini_index_ + kIniRows - 1) % kIniRows;
        if (in.nav_down) launch_ini_index_ = (launch_ini_index_ + 1) % kIniRows;
        if (launch_ini_ && in.btn_y) {
            launch_ini_->ApplyHardenedAntiBanDefaults();
            act.type = ACTION_SAVE_LAUNCH_INI;
            act.message = "Hardened Anti-Ban defaults applied (liveblock + noupdater = true, livestrong = false)!";
            return act;
        }
        if (launch_ini_ && (in.btn_a || in.nav_left || in.nav_right)) {
            if (launch_ini_index_ == 0) {
                static const char* kBootPresets[] = {
                    "Usb:\\Apps\\360Central\\360Central.xex",
                    "Hdd:\\Apps\\360Central\\360Central.xex",
                    "Usb:\\Apps\\Aurora\\Aurora.xex",
                    "Hdd:\\Apps\\Aurora\\Aurora.xex",
                    "Usb:\\Apps\\Salvia\\Salvia.xex"
                };
                const int n_presets = 5;
                std::string cur = ToLowerAscii(launch_ini_->DefaultBootPath());
                int idx = 0;
                for (int i = 0; i < n_presets; ++i) {
                    if (cur == ToLowerAscii(kBootPresets[i])) {
                        idx = i;
                        break;
                    }
                }
                int dir = in.nav_left ? -1 : +1;
                idx = (idx + n_presets + dir) % n_presets;
                launch_ini_->SetDefaultBootPath(kBootPresets[idx]);
            } else if (launch_ini_index_ == 1) {
                std::string p1 = launch_ini_->GetPlugin(1);
                launch_ini_->SetPlugin(1, p1.empty() ? "Usb:\\Apps\\Salvia\\plugins\\hidmouse.xex" : "");
            } else if (launch_ini_index_ == 2) {
                launch_ini_->SetLiveBlock(!launch_ini_->LiveBlock());
                if (!launch_ini_->LiveBlock()) act.message = "WARNING: Disabling liveblock risks an immediate Xbox Live ban!";
            } else if (launch_ini_index_ == 3) {
                launch_ini_->SetLiveStrong(!launch_ini_->LiveStrong());
                if (launch_ini_->LiveStrong()) act.message = "Note: livestrong=true blocks extra HTTP hosts and may block covers/XboxUnity (liveblock already blocks Live).";
            } else if (launch_ini_index_ == 4) {
                launch_ini_->SetNoUpdater(!launch_ini_->NoUpdater());
                if (!launch_ini_->NoUpdater()) act.message = "WARNING: Disabling noupdater allows retail updates that can break RGH/BadUpdate!";
            } else if (launch_ini_index_ == 5) {
                launch_ini_->SetXHttp(!launch_ini_->XHttp());
            } else if (launch_ini_index_ == 6) {
                launch_ini_->SetContPatch(!launch_ini_->ContPatch());
            } else if (launch_ini_index_ == 7) {
                launch_ini_->SetXblaPatch(!launch_ini_->XblaPatch());
            } else if (launch_ini_index_ == 8) {
                launch_ini_->SetLicPatch(!launch_ini_->LicPatch());
            } else if (launch_ini_index_ == 9) {
                launch_ini_->SetFakeLive(!launch_ini_->FakeLive());
            } else if (launch_ini_index_ == 10) {
                launch_ini_->SetPingPatch(!launch_ini_->PingPatch());
            } else if (launch_ini_index_ == 11) {
                launch_ini_->SetAutoSwap(!launch_ini_->AutoSwap());
            } else if (launch_ini_index_ == 12) {
                launch_ini_->SetSignNotice(!launch_ini_->SignNotice());
            } else if (launch_ini_index_ == 13) {
                launch_ini_->SetFatalReboot(!launch_ini_->FatalReboot());
            } else if (launch_ini_index_ == 14 && in.btn_a) {
                act.type = ACTION_SAVE_LAUNCH_INI;
            }
        }
        return act;
    }

    // 4. Main Library View controls (Aurora-style intuitive controls)
    if (in.btn_lb) {
        int cur = (active_quick_slot_ < 0) ? 0 : active_quick_slot_;
        ApplyQuickSlot(cur - 1, db);
        return act;
    }
    if (in.btn_rb) {
        int cur = (active_quick_slot_ < 0) ? 0 : active_quick_slot_;
        ApplyQuickSlot(cur + 1, db);
        return act;
    }
    if (in.btn_lt) {
        JumpToNextLetter(db, -1);
        return act;
    }
    if (in.btn_rt) {
        JumpToNextLetter(db, +1);
        return act;
    }
    if (in.btn_back || in.btn_start) {
        OpenOverlay(OVERLAY_QUICK_MENU);
        return act;
    }
    if (in.btn_y) {
        OpenOverlay(OVERLAY_CONSOLE_FILTERS);
        return act;
    }

    int count = static_cast<int>(filtered_indices_.size());
    if (count > 0) {
        if (layout_ == LAYOUT_GRID) {
            if (in.nav_left && selected_index_ > 0) --selected_index_;
            if (in.nav_right && selected_index_ + 1 < count) ++selected_index_;
            if (in.nav_up && selected_index_ - kGridCols >= 0) selected_index_ -= kGridCols;
            if (in.nav_down) {
                int next = selected_index_ + kGridCols;
                selected_index_ = (next < count) ? next : (count - 1);
            }
        } else if (layout_ == LAYOUT_BLADES) {
            if (in.nav_up && selected_index_ > 0) --selected_index_;
            if (in.nav_down && selected_index_ + 1 < count) ++selected_index_;
            if (in.nav_left) {
                int cur = (active_quick_slot_ < 0) ? 0 : active_quick_slot_;
                ApplyQuickSlot(cur - 1, db);
                return act;
            }
            if (in.nav_right) {
                int cur = (active_quick_slot_ < 0) ? 0 : active_quick_slot_;
                ApplyQuickSlot(cur + 1, db);
                return act;
            }
        } else {
            // 3D Rotating Plane horizontal navigation
            if (in.nav_left && selected_index_ > 0) --selected_index_;
            if (in.nav_right && selected_index_ + 1 < count) ++selected_index_;
            if (in.nav_up)   selected_index_ = (selected_index_ - 5 >= 0) ? (selected_index_ - 5) : 0;
            if (in.nav_down) selected_index_ = (selected_index_ + 5 < count) ? (selected_index_ + 5) : (count - 1);
        }

        if (in.btn_x) {
            overlay_ = OVERLAY_DETAIL;
            detail_btn_index_ = 0;
            return act;
        }
        if (in.btn_a) {
            const LibraryItem* it = FocusedItem(db);
            if (it) {
                act.type = ACTION_LAUNCH_ITEM;
                act.item_id = it->id;
            }
            return act;
        }
    }

    // Smooth visual interpolation toward selected row / coverflow index
    int target_row = (kGridCols > 0) ? (selected_index_ / kGridCols) : 0;
    float desired_scroll = static_cast<float>(target_row > 0 ? target_row - 0 : 0);
    if (target_row >= kGridRowsVisible) {
        desired_scroll = static_cast<float>(target_row - (kGridRowsVisible - 1));
    } else {
        desired_scroll = 0.0f;
    }
    scroll_row_visual_ += (desired_scroll - scroll_row_visual_) * 0.24f;
    coverflow_visual_idx_ += (static_cast<float>(selected_index_) - coverflow_visual_idx_) * 0.22f;

    return act;
}

// ============ XBOX 360 GPU 2D RENDERER (D3D9 XDK & xsdk) ============

#if defined(_XBOX) || defined(__XSDK__)

#ifdef _XBOX

static const char* kUiVertexShaderHlsl =
    "struct VS_IN {\n"
    "    float3 pos : POSITION;\n"
    "    float4 col : COLOR0;\n"
    "    float2 uv  : TEXCOORD0;\n"
    "};\n"
    "struct VS_OUT {\n"
    "    float4 pos : POSITION;\n"
    "    float4 col : COLOR0;\n"
    "    float2 uv  : TEXCOORD0;\n"
    "};\n"
    "VS_OUT main(VS_IN i) {\n"
    "    VS_OUT o;\n"
    "    // Convert 1280x720 pixel coordinates to clip space [-1..1]\n"
    "    o.pos.x = (i.pos.x / 640.0f) - 1.0f;\n"
    "    o.pos.y = 1.0f - (i.pos.y / 360.0f);\n"
    "    o.pos.z = i.pos.z;\n"
    "    o.pos.w = 1.0f;\n"
    "    o.col = i.col;\n"
    "    o.uv  = i.uv;\n"
    "    return o;\n"
    "}\n";

static const char* kUiPixelShaderColorHlsl =
    "float4 main(float4 col : COLOR0) : COLOR0 {\n"
    "    return col;\n"
    "}\n";

static const char* kUiPixelShaderTexHlsl =
    "sampler2D sTex : register(s0);\n"
    "float4 main(float4 col : COLOR0, float2 uv : TEXCOORD0) : COLOR0 {\n"
    "    return tex2D(sTex, uv) * col;\n"
    "}\n";

bool DashboardUI::InitGraphics(IDirect3DDevice9* device) {
    ShutdownGraphics();
    device_ = device;
    if (!device_) return false;

    static const D3DVERTEXELEMENT9 kElems[] = {
        { 0, 0,  D3DDECLTYPE_FLOAT3,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 12, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,    0 },
        { 0, 16, D3DDECLTYPE_FLOAT2,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        D3DDECL_END()
    };
    if (FAILED(device_->CreateVertexDeclaration(kElems, &vdecl_))) return false;

    ID3DXBuffer* code = NULL;
    ID3DXBuffer* errs = NULL;
    if (FAILED(D3DXCompileShader(kUiVertexShaderHlsl, static_cast<UINT>(strlen(kUiVertexShaderHlsl)),
                                 NULL, NULL, "main", "vs_3_0", 0, &code, &errs, NULL))) {
        if (errs) errs->Release();
        return false;
    }
    HRESULT hr = device_->CreateVertexShader(reinterpret_cast<const DWORD*>(code->GetBufferPointer()), &vs_);
    code->Release();
    if (errs) errs->Release();
    if (FAILED(hr)) return false;

    if (FAILED(D3DXCompileShader(kUiPixelShaderColorHlsl, static_cast<UINT>(strlen(kUiPixelShaderColorHlsl)),
                                 NULL, NULL, "main", "ps_3_0", 0, &code, &errs, NULL))) {
        if (errs) errs->Release();
        return false;
    }
    hr = device_->CreatePixelShader(reinterpret_cast<const DWORD*>(code->GetBufferPointer()), &ps_color_);
    code->Release();
    if (errs) errs->Release();
    if (FAILED(hr)) return false;

    if (FAILED(D3DXCompileShader(kUiPixelShaderTexHlsl, static_cast<UINT>(strlen(kUiPixelShaderTexHlsl)),
                                 NULL, NULL, "main", "ps_3_0", 0, &code, &errs, NULL))) {
        if (errs) errs->Release();
        return false;
    }
    hr = device_->CreatePixelShader(reinterpret_cast<const DWORD*>(code->GetBufferPointer()), &ps_textured_);
    code->Release();
    if (errs) errs->Release();
    if (FAILED(hr)) return false;

    // 1x1 white fallback texture
    if (SUCCEEDED(device_->CreateTexture(1, 1, 1, 0, D3DFMT_LIN_A8R8G8B8, D3DPOOL_DEFAULT, &white_tex_, NULL))) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(white_tex_->LockRect(0, &lr, NULL, 0))) {
            *reinterpret_cast<u32*>(lr.pBits) = 0xFFFFFFFF;
            white_tex_->UnlockRect(0);
        }
    }

    font_.Init(device_);
    tex_cache_.Init(device_, 32 * 1024 * 1024);
    return true;
}

void DashboardUI::ShutdownGraphics() {
    tex_cache_.Clear();
    font_.Shutdown();
    if (white_tex_)   { white_tex_->Release();   white_tex_ = NULL; }
    if (ps_textured_) { ps_textured_->Release(); ps_textured_ = NULL; }
    if (ps_color_)    { ps_color_->Release();    ps_color_ = NULL; }
    if (vs_)          { vs_->Release();          vs_ = NULL; }
    if (vdecl_)       { vdecl_->Release();       vdecl_ = NULL; }
    device_ = NULL;
}

void DashboardUI::Begin2D() {
    device_->SetVertexDeclaration(vdecl_);
    device_->SetVertexShader(vs_);
    device_->SetRenderState(D3DRS_ZENABLE, FALSE);
    device_->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device_->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device_->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    device_->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device_->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    device_->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    device_->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    device_->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
}

void DashboardUI::DrawRect(float x, float y, float w, float h, u32 color) {
    DrawRectGradientV(x, y, w, h, color, color);
}

void DashboardUI::DrawRectGradientV(float x, float y, float w, float h, u32 top_col, u32 bot_col) {
    QuadVertex v[4] = {
        { x,     y,     0.0f, top_col, 0.0f, 0.0f },
        { x + w, y,     0.0f, top_col, 1.0f, 0.0f },
        { x,     y + h, 0.0f, bot_col, 0.0f, 1.0f },
        { x + w, y + h, 0.0f, bot_col, 1.0f, 1.0f },
    };
    device_->SetPixelShader(ps_color_);
    device_->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(QuadVertex));
}

void DashboardUI::DrawRectOutline(float x, float y, float w, float h, float t, u32 color) {
    DrawRect(x, y, w, t, color);
    DrawRect(x, y + h - t, w, t, color);
    DrawRect(x, y + t, t, h - 2.0f * t, color);
    DrawRect(x + w - t, y + t, t, h - 2.0f * t, color);
}

void DashboardUI::DrawTexturedQuad(float x, float y, float w, float h, TextureHandle tex, u32 tint) {
    DrawSkewedQuad(x, y, x + w, y, x, y + h, x + w, y + h, tex, tint);
}

void DashboardUI::DrawSkewedQuad(
    float x0, float y0, float x1, float y1,
    float x2, float y2, float x3, float y3,
    TextureHandle tex, u32 tint
) {
    DrawSkewedQuadUV(x0, y0, x1, y1, x2, y2, x3, y3, 0.0f, 0.0f, 1.0f, 1.0f, tex, tint);
}

void DashboardUI::DrawSkewedQuadUV(
    float x0, float y0, float x1, float y1,
    float x2, float y2, float x3, float y3,
    float u0, float v0, float u1, float v1,
    TextureHandle tex, u32 tint
) {
    QuadVertex v[4] = {
        { x0, y0, 0.0f, tint, u0, v0 },
        { x1, y1, 0.0f, tint, u1, v0 },
        { x2, y2, 0.0f, tint, u0, v1 },
        { x3, y3, 0.0f, tint, u1, v1 },
    };
    device_->SetTexture(0, tex ? tex : white_tex_);
    device_->SetPixelShader(ps_textured_);
    device_->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(QuadVertex));
}

void DashboardUI::DrawSkewedQuadColors(
    float x0, float y0, u32 c0,
    float x1, float y1, u32 c1,
    float x2, float y2, u32 c2,
    float x3, float y3, u32 c3
) {
    QuadVertex v[4] = {
        { x0, y0, 0.0f, c0, 0.0f, 0.0f },
        { x1, y1, 0.0f, c1, 1.0f, 0.0f },
        { x2, y2, 0.0f, c2, 0.0f, 1.0f },
        { x3, y3, 0.0f, c3, 1.0f, 1.0f },
    };
    device_->SetPixelShader(ps_color_);
    device_->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(QuadVertex));
}

void DashboardUI::DrawClipQuadUV(
    const ClipPt& p0, const ClipPt& p1, const ClipPt& p2, const ClipPt& p3,
    float u0, float v0, float u1, float v1,
    TextureHandle tex, u32 c0, u32 c1, u32 c2, u32 c3
) {
    float x0, y0, x1, y1, x2, y2, x3, y3;
    ClipToScreen(p0, x0, y0);
    ClipToScreen(p1, x1, y1);
    ClipToScreen(p2, x2, y2);
    ClipToScreen(p3, x3, y3);
    QuadVertex v[4] = {
        { x0, y0, 0.0f, c0, u0, v0 },
        { x1, y1, 0.0f, c1, u1, v0 },
        { x2, y2, 0.0f, c2, u0, v1 },
        { x3, y3, 0.0f, c3, u1, v1 },
    };
    device_->SetTexture(0, tex ? tex : white_tex_);
    device_->SetPixelShader(ps_textured_);
    device_->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(QuadVertex));
}

void DashboardUI::DrawClipQuadColors(
    const ClipPt& p0, u32 c0,
    const ClipPt& p1, u32 c1,
    const ClipPt& p2, u32 c2,
    const ClipPt& p3, u32 c3
) {
    float x0, y0, x1, y1, x2, y2, x3, y3;
    ClipToScreen(p0, x0, y0);
    ClipToScreen(p1, x1, y1);
    ClipToScreen(p2, x2, y2);
    ClipToScreen(p3, x3, y3);
    DrawSkewedQuadColors(x0, y0, c0, x1, y1, c1, x2, y2, c2, x3, y3, c3);
}

void DashboardUI::DrawText(float x, float y, const std::string& text, float scale, u32 color) {
    TextureHandle atlas = font_.AtlasTexture();
    if (!atlas || text.empty()) return;

    device_->SetTexture(0, atlas);
    device_->SetPixelShader(ps_textured_);
    device_->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    device_->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);

    float adv = 8.0f * scale;
    float cx = x;
    for (size_t i = 0; i < text.size(); ++i) {
        float u0, v0, u1, v1;
        BitmapFont::GetGlyphUV(text[i], u0, v0, u1, v1);
        QuadVertex v[4] = {
            { cx,       y,       0.0f, color, u0, v0 },
            { cx + adv, y,       0.0f, color, u1, v0 },
            { cx,       y + adv, 0.0f, color, u0, v1 },
            { cx + adv, y + adv, 0.0f, color, u1, v1 },
        };
        device_->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(QuadVertex));
        cx += adv;
    }

    device_->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    device_->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
}

#else // __XSDK__

bool DashboardUI::InitGraphics(uint32_t display_width, uint32_t display_height) {
    ShutdownGraphics();
    disp_w_ = display_width ? display_width : 1280u;
    disp_h_ = display_height ? display_height : 720u;

    static const XsdkVertexElement kLayout[] = {
        { XSDK_USAGE_POSITION, 0, XSDK_VERTEX_FLOAT4, 0, 0,  { 0, 0, 0, 0 }, false },
        { XSDK_USAGE_COLOR,    0, XSDK_VERTEX_FLOAT4, 0, 16, { 0, 0, 0, 0 }, false },
        { XSDK_USAGE_TEXCOORD, 0, XSDK_VERTEX_FLOAT2, 0, 32, { 0, 0, 0, 0 }, false },
    };
    const uint32_t stride = sizeof(XsdkUiVertex);

    NTSTATUS st = xsdk_shader_load(&vs_, ui_quad_vert.container, ui_quad_vert.container_bytes);
    if (NT_SUCCESS(st)) {
        st = xsdk_shader_load(&ps_tex_, ui_tex_frag.container, ui_tex_frag.container_bytes);
    }
    if (NT_SUCCESS(st)) {
        st = xsdk_shader_set_vertex_layout(&vs_, kLayout, 3, &stride);
    }
    if (!NT_SUCCESS(st)) {
        xsdk_log_write("360Central: shader load failed: 0x%08X", static_cast<unsigned>(st));
        ShutdownGraphics();
        return false;
    }

    if (!NT_SUCCESS(xsdk_texture_create(&white_tex_, XSDK_FORMAT_A8R8G8B8, 1, 1, 1, false))) {
        xsdk_log_write("360Central: white texture alloc failed");
        ShutdownGraphics();
        return false;
    }
    uint32_t white_px = 0xFFFFFFFFu;
    xsdk_texture_upload(&white_tex_, 0, &white_px, 4);
    xsdk_gpu_invalidate(white_tex_.address, white_tex_.size_bytes);
    white_tex_ready_ = true;

    const uint32_t vb_bytes = kXsdkMaxVertsPerFrame * sizeof(XsdkUiVertex);
    vb_[0] = xsdk_gpu_alloc(vb_bytes);
    vb_[1] = xsdk_gpu_alloc(vb_bytes);
    vb_[2] = xsdk_gpu_alloc(vb_bytes);
    if (!vb_[0] || !vb_[1] || !vb_[2]) {
        xsdk_log_write("360Central: vertex buffer alloc failed");
        ShutdownGraphics();
        return false;
    }

    XsdkBlend blend;
    std::memset(&blend, 0, sizeof(blend));
    blend.color_source = XSDK_BLEND_SRC_ALPHA;
    blend.color_dest   = XSDK_BLEND_ONE_MINUS_SRC_ALPHA;
    blend.color_op     = XSDK_BLEND_OP_ADD;
    blend.alpha_source = XSDK_BLEND_ONE;
    blend.alpha_dest   = XSDK_BLEND_ONE_MINUS_SRC_ALPHA;
    blend.alpha_op     = XSDK_BLEND_OP_ADD;
    blend.write_mask   = XSDK_WRITE_ALL;
    xsdk_gpu_blend_state(&blend_state_, &blend);

    XsdkSampler sl;
    std::memset(&sl, 0, sizeof(sl));
    sl.mag_filter = XSDK_FILTER_LINEAR;
    sl.min_filter = XSDK_FILTER_LINEAR;
    sl.mip_filter = XSDK_FILTER_POINT;
    sl.address_u  = XSDK_ADDRESS_CLAMP;
    sl.address_v  = XSDK_ADDRESS_CLAMP;
    sl.address_w  = XSDK_ADDRESS_CLAMP;
    xsdk_texture_sampler_state(&sampler_linear_, &sl);

    XsdkSampler sp = sl;
    sp.mag_filter = XSDK_FILTER_POINT;
    sp.min_filter = XSDK_FILTER_POINT;
    xsdk_texture_sampler_state(&sampler_point_, &sp);

    if (!font_.Init()) {
        xsdk_log_write("360Central: bitmap font init failed");
        ShutdownGraphics();
        return false;
    }
    tex_cache_.Init(32 * 1024 * 1024);
    cpu_batch_.reserve(1024);
    vb_slot_ = 0;
    vb_cursor_ = 0;
    batch_tex_ = &white_tex_;
    batch_point_ = true;
    gfx_ready_ = true;
    return true;
}

void DashboardUI::ShutdownGraphics() {
    if (gfx_ready_) {
        xsdk_gpu_wait(xsdk_gpu_fence(), 1000);
    }
    tex_cache_.Clear();
    font_.Shutdown();
    for (int i = 0; i < 3; ++i) {
        if (vb_[i]) {
            xsdk_gpu_free(vb_[i]);
            vb_[i] = NULL;
        }
    }
    if (white_tex_ready_) {
        xsdk_texture_free(&white_tex_);
        std::memset(&white_tex_, 0, sizeof(white_tex_));
        white_tex_ready_ = false;
    }
    if (ps_tex_.microcode) {
        xsdk_shader_free(&ps_tex_);
        std::memset(&ps_tex_, 0, sizeof(ps_tex_));
    }
    if (vs_.microcode) {
        xsdk_shader_free(&vs_);
        std::memset(&vs_, 0, sizeof(vs_));
    }
    cpu_batch_.clear();
    gfx_ready_ = false;
}

void DashboardUI::SetBatchState(const XsdkTexture* tex, bool point_filter) {
    const XsdkTexture* eff = tex ? tex : &white_tex_;
    if (eff != batch_tex_ || point_filter != batch_point_) {
        FlushBatch();
        batch_tex_ = eff;
        batch_point_ = point_filter;
    }
}

void DashboardUI::FlushBatch() {
    if (cpu_batch_.empty() || !gfx_ready_) return;
    uint32_t vcount = static_cast<uint32_t>(cpu_batch_.size());
    if (vb_cursor_ + vcount > kXsdkMaxVertsPerFrame) {
        if (vb_cursor_ >= kXsdkMaxVertsPerFrame) {
            cpu_batch_.clear();
            return;
        }
        vcount = ((kXsdkMaxVertsPerFrame - vb_cursor_) / 3u) * 3u;
        if (vcount == 0) {
            cpu_batch_.clear();
            return;
        }
    }

    const uint32_t dwords_per_vert = sizeof(XsdkUiVertex) / 4u;
    volatile uint32_t* dst = vb_[vb_slot_] + (vb_cursor_ * dwords_per_vert);
    const uint32_t* src = reinterpret_cast<const uint32_t*>(&cpu_batch_[0]);
    const uint32_t total_dwords = vcount * dwords_per_vert;
    for (uint32_t k = 0; k < total_dwords; ++k) {
        dst[k] = src[k];
    }

    const uint32_t byte_off = vb_cursor_ * sizeof(XsdkUiVertex);
    const uint32_t byte_len = vcount * sizeof(XsdkUiVertex);
    const uint32_t gpu_addr = xsdk_gpu_address(vb_[vb_slot_]) + byte_off;

    xsdk_gpu_invalidate(gpu_addr, byte_len);
    xsdk_gpu_set_texture(0, batch_tex_ ? batch_tex_ : &white_tex_,
                         batch_point_ ? &sampler_point_ : &sampler_linear_);
    xsdk_gpu_set_vertices(0, gpu_addr, byte_len);
    xsdk_gpu_draw(XSDK_PRIMITIVE_TRIANGLE_LIST, vcount);

    vb_cursor_ += vcount;
    cpu_batch_.clear();
}

static inline void UnpackArgb(u32 argb, float& r, float& g, float& b, float& a) {
    a = static_cast<float>((argb >> 24) & 0xFFu) * (1.0f / 255.0f);
    r = static_cast<float>((argb >> 16) & 0xFFu) * (1.0f / 255.0f);
    g = static_cast<float>((argb >> 8)  & 0xFFu) * (1.0f / 255.0f);
    b = static_cast<float>( argb        & 0xFFu) * (1.0f / 255.0f);
}

void DashboardUI::PushQuadVerts(
    float x0, float y0, u32 c0, float u0, float v0,
    float x1, float y1, u32 c1, float u1, float v1,
    float x2, float y2, u32 c2, float u2, float v2,
    float x3, float y3, u32 c3, float u3, float v3
) {
    XsdkUiVertex q0, q1, q2, q3;
    q0.x = (x0 / 640.0f) - 1.0f; q0.y = 1.0f - (y0 / 360.0f); q0.z = 0.0f; q0.w = 1.0f; q0.u = u0; q0.v = v0;
    q1.x = (x1 / 640.0f) - 1.0f; q1.y = 1.0f - (y1 / 360.0f); q1.z = 0.0f; q1.w = 1.0f; q1.u = u1; q1.v = v1;
    q2.x = (x2 / 640.0f) - 1.0f; q2.y = 1.0f - (y2 / 360.0f); q2.z = 0.0f; q2.w = 1.0f; q2.u = u2; q2.v = v2;
    q3.x = (x3 / 640.0f) - 1.0f; q3.y = 1.0f - (y3 / 360.0f); q3.z = 0.0f; q3.w = 1.0f; q3.u = u3; q3.v = v3;
    UnpackArgb(c0, q0.r, q0.g, q0.b, q0.a);
    UnpackArgb(c1, q1.r, q1.g, q1.b, q1.a);
    UnpackArgb(c2, q2.r, q2.g, q2.b, q2.a);
    UnpackArgb(c3, q3.r, q3.g, q3.b, q3.a);

    cpu_batch_.push_back(q0);
    cpu_batch_.push_back(q1);
    cpu_batch_.push_back(q2);
    cpu_batch_.push_back(q1);
    cpu_batch_.push_back(q3);
    cpu_batch_.push_back(q2);
}

void DashboardUI::PushClipQuadVerts(
    const ClipPt& p0, u32 c0, float u0, float v0,
    const ClipPt& p1, u32 c1, float u1, float v1,
    const ClipPt& p2, u32 c2, float u2, float v2,
    const ClipPt& p3, u32 c3, float u3, float v3
) {
    XsdkUiVertex q0, q1, q2, q3;
    q0.x = p0.x; q0.y = p0.y; q0.z = p0.z; q0.w = p0.w; q0.u = u0; q0.v = v0;
    q1.x = p1.x; q1.y = p1.y; q1.z = p1.z; q1.w = p1.w; q1.u = u1; q1.v = v1;
    q2.x = p2.x; q2.y = p2.y; q2.z = p2.z; q2.w = p2.w; q2.u = u2; q2.v = v2;
    q3.x = p3.x; q3.y = p3.y; q3.z = p3.z; q3.w = p3.w; q3.u = u3; q3.v = v3;
    UnpackArgb(c0, q0.r, q0.g, q0.b, q0.a);
    UnpackArgb(c1, q1.r, q1.g, q1.b, q1.a);
    UnpackArgb(c2, q2.r, q2.g, q2.b, q2.a);
    UnpackArgb(c3, q3.r, q3.g, q3.b, q3.a);

    cpu_batch_.push_back(q0);
    cpu_batch_.push_back(q1);
    cpu_batch_.push_back(q2);
    cpu_batch_.push_back(q1);
    cpu_batch_.push_back(q3);
    cpu_batch_.push_back(q2);
}

void DashboardUI::Begin2D() {
    xsdk_gpu_set_target(disp_w_, disp_h_);
    xsdk_gpu_set_blend(&blend_state_);
    xsdk_gpu_set_shaders(&vs_, &ps_tex_);
    xsdk_built_shader_set_literals(&ui_quad_vert);
    xsdk_built_shader_set_literals(&ui_tex_frag);
    batch_tex_ = &white_tex_;
    batch_point_ = true;
    // Clear frame 0 and guarantee consistent theme background fill
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColBgPrimary);
}

void DashboardUI::DrawRect(float x, float y, float w, float h, u32 color) {
    DrawRectGradientV(x, y, w, h, color, color);
}

void DashboardUI::DrawRectGradientV(float x, float y, float w, float h, u32 top_col, u32 bot_col) {
    SetBatchState(&white_tex_, true);
    PushQuadVerts(
        x,     y,     top_col, 0.0f, 0.0f,
        x + w, y,     top_col, 1.0f, 0.0f,
        x,     y + h, bot_col, 0.0f, 1.0f,
        x + w, y + h, bot_col, 1.0f, 1.0f
    );
}

void DashboardUI::DrawRectOutline(float x, float y, float w, float h, float t, u32 color) {
    DrawRect(x, y, w, t, color);
    DrawRect(x, y + h - t, w, t, color);
    DrawRect(x, y + t, t, h - 2.0f * t, color);
    DrawRect(x + w - t, y + t, t, h - 2.0f * t, color);
}

void DashboardUI::DrawTexturedQuad(float x, float y, float w, float h, TextureHandle tex, u32 tint) {
    DrawSkewedQuad(x, y, x + w, y, x, y + h, x + w, y + h, tex, tint);
}

void DashboardUI::DrawSkewedQuad(
    float x0, float y0, float x1, float y1,
    float x2, float y2, float x3, float y3,
    TextureHandle tex, u32 tint
) {
    DrawSkewedQuadUV(x0, y0, x1, y1, x2, y2, x3, y3, 0.0f, 0.0f, 1.0f, 1.0f, tex, tint);
}

void DashboardUI::DrawSkewedQuadUV(
    float x0, float y0, float x1, float y1,
    float x2, float y2, float x3, float y3,
    float u0, float v0, float u1, float v1,
    TextureHandle tex, u32 tint
) {
    SetBatchState(tex ? tex : &white_tex_, tex == NULL);
    PushQuadVerts(
        x0, y0, tint, u0, v0,
        x1, y1, tint, u1, v0,
        x2, y2, tint, u0, v1,
        x3, y3, tint, u1, v1
    );
}

void DashboardUI::DrawSkewedQuadColors(
    float x0, float y0, u32 c0,
    float x1, float y1, u32 c1,
    float x2, float y2, u32 c2,
    float x3, float y3, u32 c3
) {
    SetBatchState(&white_tex_, true);
    PushQuadVerts(
        x0, y0, c0, 0.0f, 0.0f,
        x1, y1, c1, 1.0f, 0.0f,
        x2, y2, c2, 0.0f, 1.0f,
        x3, y3, c3, 1.0f, 1.0f
    );
}

void DashboardUI::DrawClipQuadUV(
    const ClipPt& p0, const ClipPt& p1, const ClipPt& p2, const ClipPt& p3,
    float u0, float v0, float u1, float v1,
    TextureHandle tex, u32 c0, u32 c1, u32 c2, u32 c3
) {
    SetBatchState(tex ? tex : &white_tex_, tex == NULL);
    PushClipQuadVerts(
        p0, c0, u0, v0,
        p1, c1, u1, v0,
        p2, c2, u0, v1,
        p3, c3, u1, v1
    );
}

void DashboardUI::DrawClipQuadColors(
    const ClipPt& p0, u32 c0,
    const ClipPt& p1, u32 c1,
    const ClipPt& p2, u32 c2,
    const ClipPt& p3, u32 c3
) {
    SetBatchState(&white_tex_, true);
    PushClipQuadVerts(
        p0, c0, 0.0f, 0.0f,
        p1, c1, 1.0f, 0.0f,
        p2, c2, 0.0f, 1.0f,
        p3, c3, 1.0f, 1.0f
    );
}

void DashboardUI::DrawText(float x, float y, const std::string& text, float scale, u32 color) {
    TextureHandle atlas = font_.AtlasTexture();
    if (!atlas || text.empty()) return;

    SetBatchState(atlas, true);
    float adv = 8.0f * scale;
    float cx = x;
    for (size_t i = 0; i < text.size(); ++i) {
        float u0, v0, u1, v1;
        BitmapFont::GetGlyphUV(text[i], u0, v0, u1, v1);
        PushQuadVerts(
            cx,       y,       color, u0, v0,
            cx + adv, y,       color, u1, v0,
            cx,       y + adv, color, u0, v1,
            cx + adv, y + adv, color, u1, v1
        );
        cx += adv;
    }
}

#endif // _XBOX vs __XSDK__

DashboardUI::ClipPt DashboardUI::Project3D(float wx, float wy, float wz) {
    // Elevated Aurora-style 3D stage camera:
    // eye = (0, 1.25, 4.55), looking slightly down at (0, -0.10, 0)
    // fwd = (0, -0.28445, -0.95869), up = (0, +0.95869, -0.28445)
    // fovY = 38 deg -> fy = 2.9042, fx = 2.9042 / (1280/720) = 1.6336
    const float dx = wx;
    const float dy = wy - 1.25f;
    const float dz = wz - 4.55f;

    const float vx = dx;
    const float vy = dy * 0.95869f - dz * 0.28445f;
    float depth    = -dy * 0.28445f - dz * 0.95869f;
    if (depth < 0.20f) depth = 0.20f;

    ClipPt out;
    out.x = vx * 1.6336f;
    out.y = vy * 2.9042f;
    out.w = depth;
    out.z = 0.5f * depth; // Keep safely inside [0..w] depth clip range (painter's order)
    return out;
}

void DashboardUI::ClipToScreen(const ClipPt& p, float& sx, float& sy) {
    float inv_w = (p.w > 0.001f) ? (1.0f / p.w) : 1.0f;
    sx = (p.x * inv_w + 1.0f) * 640.0f;
    sy = (1.0f - p.y * inv_w) * 360.0f;
}

void DashboardUI::DrawTextCentered(float cx, float y, const std::string& text, float scale, u32 color) {
    float w = BitmapFont::MeasureWidth(text, scale);
    DrawText(cx - w * 0.5f, y, text, scale, color);
}

void DashboardUI::DrawPill(float x, float y, const std::string& label, float scale, u32 bg_col, u32 fg_col) {
    float tw = BitmapFont::MeasureWidth(label, scale);
    float th = BitmapFont::LineHeight(scale);
    DrawRect(x, y, tw + 14.0f, th + 8.0f, bg_col);
    DrawText(x + 7.0f, y + 4.0f, label, scale, fg_col);
}

float DashboardUI::ScreenTextFactor() const {
#ifdef __XSDK__
    // Adapt text scale slightly on 4:3 SDTV / narrower aspect screens so nothing cramps or overflows
    if (disp_w_ > 0u && disp_h_ > 0u) {
        float aspect = static_cast<float>(disp_w_) / static_cast<float>(disp_h_);
        if (disp_w_ <= 720u || aspect < 1.50f) return 0.90f;
        if (disp_w_ >= 1920u) return 1.00f;
    }
#endif
    return 1.00f;
}

void DashboardUI::ComputeModalBox(float pref_w, float pref_h, float& out_x, float& out_y, float& out_w, float& out_h) const {
    // Respect TV overscan safe-area per display resolution (tighter margins on 4:3 SD, crisp on 720p/1080p)
    float margin_x = 48.0f;
    float margin_y = 44.0f;
#ifdef __XSDK__
    if (disp_w_ > 0u && disp_h_ > 0u) {
        float aspect = static_cast<float>(disp_w_) / static_cast<float>(disp_h_);
        if (disp_w_ <= 720u || aspect < 1.50f) {
            margin_x = 72.0f;
            margin_y = 54.0f;
        } else if (disp_w_ >= 1920u) {
            margin_x = 42.0f;
            margin_y = 40.0f;
        }
    }
#endif
    float max_w = 1280.0f - margin_x * 2.0f;
    float max_h = 720.0f - margin_y * 2.0f;
    out_w = (pref_w > max_w) ? max_w : pref_w;
    out_h = (pref_h > max_h) ? max_h : pref_h;
    out_x = (1280.0f - out_w) * 0.5f;
    out_y = (720.0f - out_h) * 0.5f;
    if (out_y < margin_y) out_y = margin_y;
}

void DashboardUI::DrawTextFitted(float x, float y, const std::string& text, float max_w, float scale, u32 color) {
    if (text.empty() || max_w <= 8.0f) return;
    float s = scale * ScreenTextFactor();
    float w = BitmapFont::MeasureWidth(text, s);
    if (w > max_w) {
        float ratio = max_w / w;
        float min_scale = s * 0.72f;
        if (min_scale < 0.95f) min_scale = 0.95f;
        float shrunk = s * ratio;
        if (shrunk >= min_scale) {
            // Fits completely with mild scale-down (zero ellipses!)
            DrawText(x, y + (BitmapFont::LineHeight(s) - BitmapFont::LineHeight(shrunk)) * 0.5f, text, shrunk, color);
            return;
        }
        s = min_scale;
    }
    std::string clipped = BitmapFont::Truncate(text, max_w, s);
    DrawText(x, y, clipped, s, color);
}

void DashboardUI::DrawTextCenteredFitted(float cx, float y, const std::string& text, float max_w, float scale, u32 color) {
    if (text.empty() || max_w <= 8.0f) return;
    float s = scale * ScreenTextFactor();
    float w = BitmapFont::MeasureWidth(text, s);
    if (w > max_w) {
        float ratio = max_w / w;
        float min_scale = s * 0.72f;
        if (min_scale < 0.95f) min_scale = 0.95f;
        float shrunk = s * ratio;
        if (shrunk >= min_scale) {
            float fy = y + (BitmapFont::LineHeight(s) - BitmapFont::LineHeight(shrunk)) * 0.5f;
            DrawTextCentered(cx, fy, text, shrunk, color);
            return;
        }
        s = min_scale;
    }
    std::string clipped = BitmapFont::Truncate(text, max_w, s);
    DrawTextCentered(cx, y, clipped, s, color);
}

void DashboardUI::DrawPillFitted(float x, float y, const std::string& label, float max_w, float scale, u32 bg_col, u32 fg_col) {
    if (max_w <= 18.0f) return;
    float s = scale * ScreenTextFactor();
    float inner_max = max_w - 14.0f;
    float tw = BitmapFont::MeasureWidth(label, s);
    std::string out = label;
    if (tw > inner_max) {
        float ratio = inner_max / tw;
        float min_s = s * 0.74f;
        if (min_s < 0.95f) min_s = 0.95f;
        if (s * ratio >= min_s) {
            s *= ratio;
        } else {
            s = min_s;
            out = BitmapFont::Truncate(label, inner_max, s);
        }
    }
    DrawPill(x, y, out, s, bg_col, fg_col);
}

float DashboardUI::DrawPillRightAligned(float right_x, float y, const std::string& label, float max_w, float scale, u32 bg_col, u32 fg_col) {
    if (max_w <= 18.0f) return 0.0f;
    float s = scale * ScreenTextFactor();
    float inner_max = max_w - 14.0f;
    float tw = BitmapFont::MeasureWidth(label, s);
    std::string out = label;
    if (tw > inner_max) {
        float ratio = inner_max / tw;
        float min_s = s * 0.74f;
        if (min_s < 0.95f) min_s = 0.95f;
        if (s * ratio >= min_s) {
            s *= ratio;
        } else {
            s = min_s;
            out = BitmapFont::Truncate(label, inner_max, s);
        }
        tw = BitmapFont::MeasureWidth(out, s);
    }
    float total_w = tw + 14.0f;
    DrawPill(right_x - total_w, y, out, s, bg_col, fg_col);
    return total_w;
}

static u32 ModulateArgb(u32 argb, float factor) {
    if (factor < 0.0f) factor = 0.0f;
    u32 a = (argb >> 24) & 0xFFu;
    u32 r = static_cast<u32>(static_cast<float>((argb >> 16) & 0xFFu) * factor);
    u32 g = static_cast<u32>(static_cast<float>((argb >> 8)  & 0xFFu) * factor);
    u32 b = static_cast<u32>(static_cast<float>( argb        & 0xFFu) * factor);
    if (r > 255u) r = 255u;
    if (g > 255u) g = 255u;
    if (b > 255u) b = 255u;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

static u32 WithAlphaArgb(u32 argb, u32 alpha_byte) {
    return ((alpha_byte & 0xFFu) << 24) | (argb & 0x00FFFFFFu);
}

static void ComputeCoverFitUV(
    float img_aspect, float box_aspect,
    float& out_u0, float& out_v0, float& out_u1, float& out_v1
) {
    out_u0 = 0.0f; out_v0 = 0.0f;
    out_u1 = 1.0f; out_v1 = 1.0f;
    if (img_aspect <= 0.05f || box_aspect <= 0.05f) return;

    if (img_aspect > box_aspect * 1.03f) {
        // Image is wider than sleeve: crop left/right like CSS object-fit: cover
        float keep = box_aspect / img_aspect;
        if (keep < 0.50f) keep = 0.50f;
        float pad = (1.0f - keep) * 0.5f;
        out_u0 = pad;
        out_u1 = 1.0f - pad;
    } else if (img_aspect < box_aspect * 0.97f) {
        // Image is taller than sleeve: crop top/bottom slightly, biased slightly upward so logos stay visible
        float keep = img_aspect / box_aspect;
        if (keep < 0.50f) keep = 0.50f;
        float pad = (1.0f - keep) * 0.42f;
        out_v0 = pad;
        out_v1 = pad + keep;
    }
}

u32 DashboardUI::ConsoleAccentColorByKey(const std::string& console_key) {
    std::string ck = ToLowerAscii(console_key);
    if (ck == "xbox360")     return kColXboxGreen;
    if (ck == "xbla")        return 0xFF4ADE80;
    if (ck == "xbox_og")     return 0xFF2EA043;
    if (ck == "homebrew")    return 0xFFA371F7;
    if (ck == "n64")         return 0xFF60A5FA;
    if (ck == "snes")        return 0xFFA78BFA;
    if (ck == "nes")         return 0xFFF87171;
    if (ck == "ps1")         return 0xFF38BDF8;
    if (ck == "gba")         return 0xFF818CF8;
    if (ck == "gb" || ck == "gbc") return 0xFF34D399;
    if (ck == "megadrive" || ck == "sega_cd" || ck == "sega32x" || ck == "mastersystem" || ck == "gamegear") {
        return 0xFF3B82F6;
    }
    if (ck == "arcade" || ck == "mame2003" || ck == "neo_geo_cd") return 0xFFFBBF24;
    if (ck == "pce" || ck == "pce_cd" || ck == "pcfx")            return 0xFFFB923C;
    return kColAccent;
}

u32 DashboardUI::ConsoleAccentColor(const LibraryItem& it) {
    if (it.category == CAT_XBOX360)  return kColXboxGreen;
    if (it.category == CAT_XBLA)     return 0xFF4ADE80;
    if (it.category == CAT_XBOX_OG)  return 0xFF2EA043;
    if (it.category == CAT_HOMEBREW) return 0xFFA371F7;
    return ConsoleAccentColorByKey(it.console_key);
}

u32 DashboardUI::ConsoleBannerColor(const LibraryItem& it) {
    if (it.category == CAT_XBOX360)  return 0xFF1A6B2A;
    if (it.category == CAT_XBLA)     return 0xFF1F7A38;
    if (it.category == CAT_XBOX_OG)  return 0xFF14532D;
    if (it.category == CAT_HOMEBREW) return 0xFF4C2889;

    std::string ck = ToLowerAscii(it.console_key);
    if (ck == "n64")         return 0xFF1E3A8A;
    if (ck == "snes")        return 0xFF4C1D95;
    if (ck == "nes")         return 0xFF991B1B;
    if (ck == "ps1")         return 0xFF1E293B;
    if (ck == "gba")         return 0xFF312E81;
    if (ck == "gb")          return 0xFF115E59;
    if (ck == "megadrive" || ck == "sega_cd" || ck == "sega32x" || ck == "mastersystem" || ck == "gamegear") {
        return 0xFF1D4ED8;
    }
    if (ck == "arcade" || ck == "mame2003" || ck == "neo_geo_cd") return 0xFF92400E;
    if (ck == "pce" || ck == "pce_cd" || ck == "pcfx")            return 0xFF9A3412;
    return 0xFF1E3A5F;
}

u32 DashboardUI::ConsoleSpineColor(const LibraryItem& it) {
    return ModulateArgb(ConsoleBannerColor(it), 0.72f);
}

std::string DashboardUI::ConsoleBannerLabel(const LibraryItem& it) {
    std::string s = !it.console_name.empty() ? it.console_name : it.console_key;
    for (size_t i = 0; i < s.size(); ++i) {
        s[i] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[i])));
    }
    return s;
}

void DashboardUI::RenderHeader(
    const LibraryDb& db,
    const std::vector<MountedDriveInfo>& drives,
    const ScanProgress& scan
) {
    (void)drives;
    DrawRect(0.0f, 0.0f, 1280.0f, 56.0f, kColBgSecondary);
    DrawRect(0.0f, 56.0f, 1280.0f, 2.0f, kColBorder);

    // Left: Crisp "360Central" brand with Xbox green strictly behind "360" (zero overlap)
    DrawRect(40.0f, 11.0f, 58.0f, 34.0f, kColXboxGreen);
    DrawText(45.0f, 20.0f, "360", 2.0f, kColBgPrimary);
    DrawText(104.0f, 20.0f, "Central", 2.0f, kColTextPrimary);

    // Center-Left: Active Console Top Bar (shows focused game's console, matching desktop app)
    const LibraryItem* cur = FocusedItem(db);
    if (cur) {
        u32 con_bg = ConsoleBannerColor(*cur);
        u32 con_ac = ConsoleAccentColor(*cur);
        std::string con_lbl = ConsoleBannerLabel(*cur);
        char idx_buf[32];
        C360_SNPRINTF(idx_buf, sizeof(idx_buf), "%d / %u",
                      selected_index_ + 1,
                      static_cast<unsigned int>(filtered_indices_.size()));

        float bar_x = 252.0f;
        float lbl_w = BitmapFont::MeasureWidth(con_lbl, 1.48f);
        float cnt_w = BitmapFont::MeasureWidth(idx_buf, 1.32f);
        float bar_w = lbl_w + cnt_w + 52.0f;
        if (bar_w > 500.0f) bar_w = 500.0f;

        DrawRect(bar_x, 12.0f, bar_w, 32.0f, WithAlphaArgb(con_bg, 0xCCu));
        DrawRect(bar_x, 12.0f, 5.0f, 32.0f, con_ac);
        DrawRectOutline(bar_x, 12.0f, bar_w, 32.0f, 1.0f, WithAlphaArgb(con_ac, 0x99u));
        DrawText(bar_x + 15.0f, 21.0f,
                 BitmapFont::Truncate(con_lbl, bar_w - cnt_w - 40.0f, 1.48f),
                 1.48f, kColTextPrimary);
        DrawText(bar_x + bar_w - cnt_w - 14.0f, 22.0f, idx_buf, 1.32f, WithAlphaArgb(kColTextPrimary, 0xC8u));
    } else {
        char count_buf[48];
        C360_SNPRINTF(count_buf, sizeof(count_buf), "%u titles", static_cast<unsigned int>(filtered_indices_.size()));
        DrawPill(252.0f, 15.0f, count_buf, 1.4f, kColBgElevated, kColTextMuted);
    }

    // Right: Spacious minimal Aurora telemetry (max 2 clean pills)
    if (scan.running) {
        std::string raw_st = "Scanning: " + scan.current_stage;
        if (scan.items_found > 0) {
            char fbuf[32];
            C360_SNPRINTF(fbuf, sizeof(fbuf), " (%u)", static_cast<unsigned int>(scan.items_found));
            raw_st += fbuf;
        }
        std::string st = BitmapFont::Truncate(raw_st, 420.0f, 1.35f);
        float pw = BitmapFont::MeasureWidth(st, 1.35f) + 18.0f;
        DrawPill(1238.0f - pw, 16.0f, st, 1.35f, kColAccentSoft, kColAccent);
    } else {
        float dx = 1238.0f;
        int pills_drawn = 0;

        if (launch_ini_) {
            LiveSafetyReport lsr = launch_ini_->EvaluateLiveSafety();
            if (!lsr.is_safe) {
                float pw = BitmapFont::MeasureWidth(lsr.badge_text, 1.3f) + 16.0f;
                dx -= pw;
                DrawPill(dx, 16.0f, lsr.badge_text, 1.3f, 0xFF4A1515, kColDanger);
                dx -= 10.0f;
                ++pills_drawn;
            }
        }
        if (pills_drawn < 2 && telemetry_.sensors_valid) {
            char tbuf[32];
            C360_SNPRINTF(tbuf, sizeof(tbuf), "CPU %.0fC", telemetry_.cpu_temp_c);
            u32 tcol = (telemetry_.cpu_temp_c >= 80.0f || telemetry_.gpu_temp_c >= 80.0f)
                ? kColDanger
                : ((telemetry_.cpu_temp_c >= 74.0f || telemetry_.gpu_temp_c >= 74.0f) ? kColWarning : kColXboxGreen);
            float pw = BitmapFont::MeasureWidth(tbuf, 1.3f) + 16.0f;
            dx -= pw;
            DrawPill(dx, 16.0f, tbuf, 1.3f, kColBgElevated, tcol);
            dx -= 10.0f;
            ++pills_drawn;
        }
        if (pills_drawn < 2 && scraper_pending_ > 0 && network_online_) {
            char cbuf[48];
            C360_SNPRINTF(cbuf, sizeof(cbuf), "Covers: %u", static_cast<unsigned int>(scraper_pending_));
            float pw = BitmapFont::MeasureWidth(cbuf, 1.3f) + 16.0f;
            dx -= pw;
            DrawPill(dx, 16.0f, cbuf, 1.3f, kColAccentSoft, kColAccent);
            dx -= 10.0f;
            ++pills_drawn;
        } else if (pills_drawn < 2 && ftp_running_) {
            char fbuf[48];
            C360_SNPRINTF(fbuf, sizeof(fbuf), "FTP %s", telemetry_.ip_address.c_str());
            float pw = BitmapFont::MeasureWidth(fbuf, 1.3f) + 16.0f;
            dx -= pw;
            DrawPill(dx, 16.0f, fbuf, 1.3f, kColAccentSoft, kColAccent);
            dx -= 10.0f;
            ++pills_drawn;
        } else if (pills_drawn < 2 && !network_online_) {
            const char* obuf = "Offline";
            float pw = BitmapFont::MeasureWidth(obuf, 1.3f) + 16.0f;
            dx -= pw;
            DrawPill(dx, 16.0f, obuf, 1.3f, 0xFF3A2D12, kColWarning);
            dx -= 10.0f;
            ++pills_drawn;
        }
    }
}

void DashboardUI::RenderFilterBar() {
    // Clean, spacious Aurora-style per-console filter bar (NO generic "Retro" tab!)
    DrawRect(0.0f, 58.0f, 1280.0f, 40.0f, kColBgPrimary);
    DrawRect(0.0f, 98.0f, 1280.0f, 1.0f, WithAlphaArgb(kColBorder, 0xAAu));

    float tx = 42.0f;
    // Right: Search chip (if active) + [Y] Filter Consoles callout + Sort badge (draw first so left carousel never overlaps)
    float rx = 1238.0f;
    bool has_custom_filter = (!enabled_consoles_.empty() || filter_favorites_only_ || filter_recent_only_ || !search_query_.empty());
    std::string flt_btn = "[Y] Filter Consoles";
    float fw = BitmapFont::MeasureWidth(flt_btn, 1.32f) + 18.0f;
    rx -= fw;
    DrawPill(rx, 66.0f, flt_btn, 1.32f,
             has_custom_filter ? kColAccentSoft : kColBgElevated,
             has_custom_filter ? kColAccent : kColTextPrimary);
    rx -= 10.0f;

    std::string sort_lbl = "Sort: " + sort_mode_;
    float sw = BitmapFont::MeasureWidth(sort_lbl, 1.28f) + 16.0f;
    rx -= sw;
    DrawPill(rx, 66.0f, sort_lbl, 1.28f, kColBgElevated, kColTextMuted);

    if (!search_query_.empty()) {
        rx -= 10.0f;
        std::string sq = "\"" + BitmapFont::Truncate(search_query_, 140.0f, 1.28f) + "\"";
        float qw = BitmapFont::MeasureWidth(sq, 1.28f) + 16.0f;
        rx -= qw;
        DrawPill(rx, 66.0f, sq, 1.28f, 0xFF3A2D12, kColWarning);
    }

    const float max_right = (rx - 18.0f > 420.0f) ? (rx - 18.0f) : 420.0f;

    // Left LB/RB quick-console carousel pills (shows All Games, Favorites, Recent, + each individual console)
    if (active_quick_slot_ < 0 || (!enabled_consoles_.empty() && enabled_consoles_.size() > 1)) {
        std::string custom_lbl = "Filtered: " + ActiveFilterSummary();
        float max_w = (max_right - tx > 160.0f) ? (max_right - tx) : 160.0f;
        float cw = BitmapFont::MeasureWidth(custom_lbl, 1.4f) + 24.0f;
        if (cw > max_w) {
            custom_lbl = BitmapFont::Truncate(custom_lbl, max_w - 24.0f, 1.4f);
            cw = max_w;
        }
        DrawRect(tx, 64.0f, cw, 28.0f, kColAccentSoft);
        DrawRect(tx, 90.0f, cw, 3.0f, kColAccent);
        DrawText(tx + 12.0f, 72.0f, custom_lbl, 1.4f, kColTextPrimary);
    } else if (!quick_slots_.empty()) {
        // Window around active_quick_slot_ so pills never crowd or overflow
        int total = static_cast<int>(quick_slots_.size());
        int start = active_quick_slot_ - 2;
        if (start < 0) start = 0;
        if (start > 0) {
            DrawText(tx, 73.0f, "<", 1.4f, kColTextMuted);
            tx += 18.0f;
        }
        for (int i = start; i < total; ++i) {
            const QuickFilterSlot& sl = quick_slots_[static_cast<size_t>(i)];
            char lbl_buf[80];
            C360_SNPRINTF(lbl_buf, sizeof(lbl_buf), "%s (%u)",
                          sl.label.c_str(), static_cast<unsigned int>(sl.count));
            std::string lbl(lbl_buf);
            float w = BitmapFont::MeasureWidth(lbl, 1.38f) + 22.0f;
            if (tx + w > max_right) {
                DrawText(tx + 2.0f, 73.0f, ">", 1.4f, kColTextMuted);
                break;
            }
            bool active = (i == active_quick_slot_);
            u32 accent = (sl.key == "all" || sl.key == "favorites" || sl.key == "recent")
                ? kColAccent
                : ConsoleAccentColorByKey(sl.key);
            if (active) {
                DrawRect(tx, 64.0f, w, 28.0f, kColAccentSoft);
                DrawRect(tx, 90.0f, w, 3.0f, accent);
            }
            DrawText(tx + 11.0f, 72.0f, lbl, 1.38f, active ? kColTextPrimary : kColTextMuted);
            tx += w + 8.0f;
        }
    }
}

void DashboardUI::RenderEmptyOrScanningState(
    const LibraryDb& db,
    const std::vector<MountedDriveInfo>& drives,
    const ScanProgress& scan
) {
    if (scan.running) {
        // Reassuring Aurora-style live scanning card on first boot / drive rescan
        const float cx = 240.0f, cy = 205.0f, cw = 800.0f, ch = 264.0f;
        DrawRect(cx, cy, cw, ch, kColBgSecondary);
        DrawRectOutline(cx, cy, cw, ch, 2.0f, kColAccent);
        DrawRect(cx, cy, cw, 5.0f, kColAccent);

        DrawTextCentered(640.0f, cy + 32.0f, "Scanning Your Storage Drives...", 2.35f, kColTextPrimary);

        std::string stage = scan.current_stage.empty() ? std::string("Looking for Xbox 360 & retro games...") : scan.current_stage;
        DrawTextCentered(640.0f, cy + 84.0f, BitmapFont::Truncate(stage, 720.0f, 1.55f), 1.55f, kColAccent);

        // Smooth animated pixel progress bar
        const float bar_x = cx + 90.0f, bar_y = cy + 128.0f, bar_w = cw - 180.0f, bar_h = 12.0f;
        DrawRect(bar_x, bar_y, bar_w, bar_h, kColBgElevated);
        float phase = static_cast<float>(frame_count_ % 90u) / 90.0f;
        float seg_w = bar_w * 0.28f;
        float seg_x = bar_x + phase * (bar_w - seg_w);
        DrawRect(seg_x, bar_y, seg_w, bar_h, kColXboxGreen);

        char found_buf[96];
        C360_SNPRINTF(found_buf, sizeof(found_buf), "%u game%s discovered so far...",
                      static_cast<unsigned int>(scan.items_found),
                      scan.items_found == 1 ? "" : "s");
        DrawTextCentered(640.0f, cy + 166.0f, found_buf, 1.55f, kColXboxGreen);
        DrawTextCentered(640.0f, cy + 210.0f,
                         BitmapFont::Truncate(
                             network_online_
                                 ? "Covers download automatically over HTTPS once scanning finishes."
                                 : "Offline: connect Ethernet/Wi-Fi anytime to auto-download covers.",
                             cw - 80.0f, 1.25f),
                         1.25f, kColTextMuted);
        return;
    }

    if (!db.Items().empty()) {
        // Games exist on disk, just hidden by the active console checkbox / search filter
        const float cx = 230.0f, cy = 230.0f, cw = 820.0f, ch = 200.0f;
        DrawRect(cx, cy, cw, ch, kColBgSecondary);
        DrawRectOutline(cx, cy, cw, ch, 2.0f, kColBorder);
        DrawTextCentered(640.0f, cy + 44.0f, "No games match your current console filter.", 2.0f, kColTextPrimary);
        DrawTextCentered(640.0f, cy + 94.0f,
                         BitmapFont::Truncate("Active filter: " + ActiveFilterSummary(), cw - 60.0f, 1.4f),
                         1.4f, kColTextMuted);
        DrawTextCentered(640.0f, cy + 140.0f,
                         BitmapFont::Truncate("Press [Y] to check consoles or [LB/RB] for All Games.", cw - 60.0f, 1.38f),
                         1.38f, kColAccent);
        return;
    }

    // Truly empty library on a brand-new drive -> friendly New-User Setup Guide!
    const float cx = 140.0f, cy = 144.0f, cw = 1000.0f, ch = 456.0f;
    DrawRect(cx, cy, cw, ch, kColBgSecondary);
    DrawRectOutline(cx, cy, cw, ch, 2.0f, kColXboxGreen);
    DrawRect(cx, cy, cw, 5.0f, kColXboxGreen);

    DrawTextCentered(640.0f, cy + 26.0f, "Welcome to 360Central! Ready to Add Games", 2.15f, kColTextPrimary);
    DrawTextCentered(640.0f, cy + 64.0f,
                     BitmapFont::Truncate("No games found yet. Drop games into any of these folders:", cw - 64.0f, 1.35f),
                     1.35f, kColTextMuted);

    // Mounted Drives summary strip
    std::string drv_summary = "Detected Drives: ";
    int avail_count = 0;
    for (size_t i = 0; i < drives.size(); ++i) {
        if (!drives[i].available || ToLowerAscii(drives[i].mount_name) == "hddx:") continue;
        if (avail_count > 0) drv_summary += "   |   ";
        drv_summary += drives[i].mount_name;
        if (drives[i].total_bytes > 0) {
            drv_summary += " (" + FormatSizeHuman(drives[i].free_bytes) + " free)";
        }
        ++avail_count;
    }
    if (avail_count == 0) drv_summary += "None detected (plug in a FAT32 USB drive or HDD)";
    DrawRect(cx + 30.0f, cy + 100.0f, cw - 60.0f, 36.0f, kColBgPrimary);
    DrawText(cx + 46.0f, cy + 111.0f, BitmapFont::Truncate(drv_summary, cw - 92.0f, 1.32f),
             1.32f, avail_count > 0 ? kColXboxGreen : kColWarning);

    // Folder guide rows (strictly bounded inside card width)
    const float ly = cy + 156.0f;
    const float path_max_w = cw - 280.0f;
    DrawText(cx + 36.0f, ly,         "Xbox 360 / XBLA :", 1.38f, kColXboxGreen);
    DrawText(cx + 244.0f, ly,        BitmapFont::Truncate("Games/  or  Games Xbox360/  or  Content/0000000000000000/", path_max_w, 1.32f), 1.32f, kColTextPrimary);

    DrawText(cx + 36.0f, ly + 36.0f, "Original Xbox   :", 1.38f, 0xFF2EA043u);
    DrawText(cx + 244.0f, ly + 36.0f, BitmapFont::Truncate("Games Xbox/<Game>/default.xbe  or  Xbox1/<Game>/", path_max_w, 1.32f), 1.32f, kColTextPrimary);

    DrawText(cx + 36.0f, ly + 72.0f, "Retro ROMs      :", 1.38f, 0xFF60A5FAu);
    DrawText(cx + 244.0f, ly + 72.0f, BitmapFont::Truncate("Apps/Salvia/roms/<console>/  (n64, snes, nes, ps1, gba...)", path_max_w, 1.32f), 1.32f, kColTextPrimary);

    DrawText(cx + 36.0f, ly + 108.0f, "Homebrew Apps   :", 1.38f, 0xFFA371F7u);
    DrawText(cx + 244.0f, ly + 108.0f, BitmapFont::Truncate("Homebrew/<AppName>/default.xex", path_max_w, 1.32f), 1.32f, kColTextPrimary);

    // Live transfer tip (FTP / PC Companion)
    DrawRect(cx + 30.0f, cy + 318.0f, cw - 60.0f, 52.0f, kColBgElevated);
    if (ftp_running_ && !telemetry_.ip_address.empty() && telemetry_.ip_address != "0.0.0.0" && telemetry_.ip_address != "No Link") {
        char ftip[160];
        C360_SNPRINTF(ftip, sizeof(ftip),
                      "Tip: Transfer games over FTP at  ftp://%s:%d  (user: %s)",
                      telemetry_.ip_address.c_str(), ftp_port_, ftp_user_.c_str());
        DrawText(cx + 46.0f, cy + 336.0f, BitmapFont::Truncate(ftip, cw - 92.0f, 1.32f), 1.32f, kColAccent);
    } else {
        DrawText(cx + 46.0f, cy + 336.0f,
                 BitmapFont::Truncate("Tip: Connect Ethernet/Wi-Fi for FTP & auto-covers, or use 360Central on PC/Mac.", cw - 92.0f, 1.3f),
                 1.3f, kColAccent);
    }

    DrawTextCentered(640.0f, cy + 402.0f,
                     BitmapFont::Truncate("Press [Start/Back] -> Library & Covers -> Rescan All Drives", cw - 60.0f, 1.38f),
                     1.38f, kColTextPrimary);
}

void DashboardUI::RenderGrid(
    const LibraryDb& db,
    const std::vector<MountedDriveInfo>& drives,
    const ScanProgress& scan
) {
    const std::vector<LibraryItem>& items = db.Items();
    if (filtered_indices_.empty()) {
        RenderEmptyOrScanningState(db, drives, scan);
        return;
    }

    // Spacious 4-column box grid with console top bar + aspect-fitted cover art
    const float kMarginX = 48.0f;
    const float kStartY  = 118.0f;
    const float kGapX    = 28.0f;
    const float kGapY    = 24.0f;
    const float kCardW   = 275.0f;
    const float kCardH   = 254.0f;

    int first_row = static_cast<int>(scroll_row_visual_);
    if (first_row < 0) first_row = 0;
    int last_row = first_row + kGridRowsVisible + 1;

    for (int row = first_row; row <= last_row; ++row) {
        float y = kStartY + (static_cast<float>(row) - scroll_row_visual_) * (kCardH + kGapY);
        if (y + kCardH < 100.0f || y > 672.0f) continue;

        for (int col = 0; col < kGridCols; ++col) {
            int idx = row * kGridCols + col;
            if (idx < 0 || idx >= static_cast<int>(filtered_indices_.size())) continue;

            const LibraryItem& it = items[filtered_indices_[static_cast<size_t>(idx)]];
            bool focused = (idx == selected_index_);
            float x = kMarginX + col * (kCardW + kGapX);

            u32 accent = ConsoleAccentColor(it);
            u32 banner = ConsoleBannerColor(it);

            // Subtle drop shadow + box container
            DrawRect(x + 4.0f, y + 6.0f, kCardW, kCardH, 0x55000000);
            DrawRect(x, y, kCardW, kCardH, focused ? kColBgElevated : kColBgSecondary);

            // Console top banner bar (matches desktop app & physical disc cases)
            const float top_bar_h = 26.0f;
            DrawRect(x, y, kCardW, top_bar_h, banner);
            DrawRect(x, y + top_bar_h - 2.0f, kCardW, 2.0f, accent);
            DrawText(x + 10.0f, y + 7.0f,
                     BitmapFont::Truncate(ConsoleBannerLabel(it), kCardW - 36.0f, 1.25f),
                     1.25f, kColTextPrimary);
            if (it.favorite) {
                DrawText(x + kCardW - 20.0f, y + 6.0f, "*", 1.5f, kColWarning);
            }

            // Cover art sleeve (fitted via object-fit: cover UVs)
            const float art_x = x + 6.0f;
            const float art_y = y + top_bar_h + 4.0f;
            const float art_w = kCardW - 12.0f;
            const float art_h = 166.0f;

            TextureHandle cover = tex_cache_.GetOrLoadCover(it);
            if (cover) {
                float u0, v0, u1, v1;
                ComputeCoverFitUV(tex_cache_.GetCoverAspect(it.id), art_w / art_h, u0, v0, u1, v1);
                DrawSkewedQuadUV(
                    art_x, art_y, art_x + art_w, art_y,
                    art_x, art_y + art_h, art_x + art_w, art_y + art_h,
                    u0, v0, u1, v1, cover, 0xFFFFFFFF
                );
            } else {
                DrawRectGradientV(art_x, art_y, art_w, art_h, 0xFF1A222E, kColBgPrimary);
                DrawTextCentered(art_x + art_w * 0.5f, art_y + 72.0f,
                                 BitmapFont::Truncate(it.title, art_w - 20.0f, 1.4f),
                                 1.4f, kColTextMuted);
            }

            // Clean title line below artwork
            DrawText(x + 10.0f, y + 206.0f,
                     BitmapFont::Truncate(it.title, kCardW - 20.0f, 1.55f),
                     1.55f, focused ? kColTextPrimary : 0xFFC9D1D9);

            if (focused) {
                DrawRectOutline(x - 2.0f, y - 2.0f, kCardW + 4.0f, kCardH + 4.0f, 3.0f, accent);
            } else {
                DrawRectOutline(x, y, kCardW, kCardH, 1.0f, kColBorder);
            }
        }
    }
}

// Local-to-world 3D box corner transform (rotate around Y by yaw, translate to (bx, by, bz))
static inline void TransformBoxPt(
    float lx, float ly, float lz,
    float cy, float sy,
    float bx, float by, float bz,
    float& wx, float& wy, float& wz
) {
    wx = bx + lx * cy + lz * sy;
    wy = by + ly;
    wz = bz - lx * sy + lz * cy;
}

void DashboardUI::DrawGameBox3D(const LibraryItem& it, float rel, bool is_focused) {
    float abs_rel = std::fabs(rel);
    if (abs_rel > 3.25f) return;

    // Aurora-style sweeping 3D rotating turntable plane:
    // Center hero box sits large and commanding in front; flanking boxes curve smoothly back & rotate inward
    float focus_blend = (abs_rel < 1.0f) ? (1.0f - abs_rel) : 0.0f;
    float focus_smooth = focus_blend * focus_blend * (3.0f - 2.0f * focus_blend);

    const float theta = rel * 0.46f;
    const float bx = std::sin(theta) * 3.15f + rel * 0.16f;
    const float bz = 0.66f * std::exp(-rel * rel * 1.35f) - (1.0f - std::cos(theta)) * 1.95f;
    const float by = 0.24f + focus_smooth * 0.06f;

    // Real 3D Y-axis rotation on the curved plane + gentle living 3D idle sway on the hero box
    float idle_sway = std::sin(static_cast<float>(frame_count_) * 0.018f) * 0.14f * focus_smooth;
    float yaw = -std::atan(rel * 1.12f) * 0.72f + idle_sway;
    float cy = std::cos(yaw);
    float sy = std::sin(yaw);

    // Generous, large physical disc case dimensions (~300 x 400 px projected for center hero on 720p)
    const float scale = 0.90f + 0.13f * focus_smooth;
    const float hw = 0.56f * scale;
    const float hh = 0.76f * scale;
    const float hd = 0.095f * scale;
    const float floor_y = by - hh - 0.04f;

    // Depth-based atmospheric dimming so center hero pops dramatically
    float bright = 1.0f - (abs_rel * 0.18f);
    if (bright < 0.42f) bright = 0.42f;
    u32 cover_tint  = ModulateArgb(0xFFFFFFFFu, bright);
    u32 banner_col  = ModulateArgb(ConsoleBannerColor(it), bright);
    u32 accent_col  = ModulateArgb(ConsoleAccentColor(it), bright);
    u32 spine_col   = ModulateArgb(ConsoleSpineColor(it), bright);
    u32 spine_dark  = ModulateArgb(spine_col, 0.52f);
    u32 plastic_top = ModulateArgb(ConsoleBannerColor(it), bright * 1.18f);

    // Helper macro-free lambdas via inline projection of key 3D corners:
    float wx, wy, wz;
    // Front face 4 corners (z = +hd)
    TransformBoxPt(-hw, +hh, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt f_tl = Project3D(wx, wy, wz);
    TransformBoxPt(+hw, +hh, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt f_tr = Project3D(wx, wy, wz);
    TransformBoxPt(-hw, -hh, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt f_bl = Project3D(wx, wy, wz);
    TransformBoxPt(+hw, -hh, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt f_br = Project3D(wx, wy, wz);

    // Back face 4 corners (z = -hd)
    TransformBoxPt(-hw, +hh, -hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt b_tl = Project3D(wx, wy, wz);
    TransformBoxPt(+hw, +hh, -hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt b_tr = Project3D(wx, wy, wz);
    TransformBoxPt(-hw, -hh, -hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt b_bl = Project3D(wx, wy, wz);
    TransformBoxPt(+hw, -hh, -hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt b_br = Project3D(wx, wy, wz);

    // Fetch cover art (100% async non-blocking cache)
    TextureHandle cover = tex_cache_.GetOrLoadCover(it);
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
    if (cover) {
        const float sleeve_aspect = (hw * 2.0f) / (hh * 2.0f * 0.86f);
        ComputeCoverFitUV(tex_cache_.GetCoverAspect(it.id), sleeve_aspect, u0, v0, u1, v1);
    }

    // 1. 3D Floor Plane Contact Shadow & Mirrored Cover Art Reflection (pure Aurora polish!)
    {
        TransformBoxPt(-hw * 1.08f, -hh - 0.03f, +hd * 1.4f, cy, sy, bx, by, bz, wx, wy, wz); ClipPt sh_fl = Project3D(wx, floor_y, wz);
        TransformBoxPt(+hw * 1.08f, -hh - 0.03f, +hd * 1.4f, cy, sy, bx, by, bz, wx, wy, wz); ClipPt sh_fr = Project3D(wx, floor_y, wz);
        TransformBoxPt(-hw * 1.08f, -hh - 0.03f, -hd * 2.2f, cy, sy, bx, by, bz, wx, wy, wz); ClipPt sh_bl = Project3D(wx, floor_y, wz);
        TransformBoxPt(+hw * 1.08f, -hh - 0.03f, -hd * 2.2f, cy, sy, bx, by, bz, wx, wy, wz); ClipPt sh_br = Project3D(wx, floor_y, wz);
        DrawClipQuadColors(sh_bl, 0x18000000u, sh_br, 0x18000000u, sh_fl, 0x70000000u, sh_fr, 0x70000000u);

        // Mirrored vertical reflection descending below the rotating floor plane
        const float refl_drop = hh * 0.52f;
        TransformBoxPt(-hw, -hh - 0.04f,             +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt rf_tl = Project3D(wx, wy, wz);
        TransformBoxPt(+hw, -hh - 0.04f,             +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt rf_tr = Project3D(wx, wy, wz);
        TransformBoxPt(-hw, -hh - 0.04f - refl_drop, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt rf_bl = Project3D(wx, wy, wz);
        TransformBoxPt(+hw, -hh - 0.04f - refl_drop, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt rf_br = Project3D(wx, wy, wz);

        u32 refl_alpha = is_focused ? 0x48u : 0x28u;
        if (cover) {
            // Vertically flipped lower slice of cover art fading smoothly to transparent
            float rv_top = v1;
            float rv_bot = v1 - (v1 - v0) * 0.36f;
            u32 r_top_col = WithAlphaArgb(cover_tint, refl_alpha);
            u32 r_bot_col = WithAlphaArgb(cover_tint, 0x00u);
            DrawClipQuadUV(rf_tl, rf_tr, rf_bl, rf_br, u0, rv_top, u1, rv_bot, cover,
                           r_top_col, r_top_col, r_bot_col, r_bot_col);
        } else {
            u32 r_top_col = WithAlphaArgb(banner_col, refl_alpha);
            DrawClipQuadColors(rf_tl, r_top_col, rf_tr, r_top_col, rf_bl, 0x00000000u, rf_br, 0x00000000u);
        }
    }

    // 2. Exact 3D Camera-Space Visibility for Left Spine vs Right Edge
    // Camera at (0, 1.25, 4.55): view vector from box center to camera is (-bx, 4.55 - bz)
    const float view_x = -bx;
    const float view_z = 4.55f - bz;
    const float left_vis  = (-cy) * view_x + ( sy) * view_z;
    const float right_vis = ( cy) * view_x + (-sy) * view_z;
    const float kBannerFrac = 0.135f;
    const float banner_ly = hh - (2.0f * hh) * kBannerFrac;

    if (left_vis > 0.0f) {
        // Left 3D plastic disc case spine
        DrawClipQuadColors(b_tl, spine_dark, f_tl, spine_col, b_bl, spine_dark, f_bl, spine_col);
        // Matching top console cap on spine
        TransformBoxPt(-hw, banner_ly, -hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt sb_cap = Project3D(wx, wy, wz);
        TransformBoxPt(-hw, banner_ly, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt sf_cap = Project3D(wx, wy, wz);
        DrawClipQuadColors(b_tl, ModulateArgb(banner_col, 0.72f), f_tl, banner_col,
                           sb_cap, ModulateArgb(banner_col, 0.65f), sf_cap, banner_col);
        // Specular spine hinge ridge
        TransformBoxPt(-hw, +hh, +hd * 0.70f, cy, sy, bx, by, bz, wx, wy, wz); ClipPt hl_t = Project3D(wx, wy, wz);
        TransformBoxPt(-hw, -hh, +hd * 0.70f, cy, sy, bx, by, bz, wx, wy, wz); ClipPt hl_b = Project3D(wx, wy, wz);
        DrawClipQuadColors(hl_t, 0x10FFFFFFu, f_tl, 0x4CFFFFFFu, hl_b, 0x08FFFFFFu, f_bl, 0x34FFFFFFu);
    }
    if (right_vis > 0.0f) {
        // Right 3D plastic disc case opening edge
        DrawClipQuadColors(f_tr, spine_col, b_tr, spine_dark, f_br, spine_col, b_br, spine_dark);
        TransformBoxPt(+hw, banner_ly, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt sf_cap = Project3D(wx, wy, wz);
        TransformBoxPt(+hw, banner_ly, -hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt sb_cap = Project3D(wx, wy, wz);
        DrawClipQuadColors(f_tr, banner_col, b_tr, ModulateArgb(banner_col, 0.72f),
                           sf_cap, banner_col, sb_cap, ModulateArgb(banner_col, 0.65f));
        TransformBoxPt(+hw, +hh, +hd * 0.70f, cy, sy, bx, by, bz, wx, wy, wz); ClipPt hl_t = Project3D(wx, wy, wz);
        TransformBoxPt(+hw, -hh, +hd * 0.70f, cy, sy, bx, by, bz, wx, wy, wz); ClipPt hl_b = Project3D(wx, wy, wz);
        DrawClipQuadColors(f_tr, 0x4CFFFFFFu, hl_t, 0x10FFFFFFu, f_br, 0x34FFFFFFu, hl_b, 0x08FFFFFFu);
    }

    // 3. Real 3D Top Plastic Case Cap (naturally visible from elevated Aurora camera)
    DrawClipQuadColors(
        b_tl, ModulateArgb(plastic_top, 0.72f),
        b_tr, ModulateArgb(plastic_top, 0.72f),
        f_tl, plastic_top,
        f_tr, plastic_top
    );

    // 4. 3D Front Plastic Case Frame Base
    DrawClipQuadColors(
        f_tl, ModulateArgb(0xFF151C25u, bright),
        f_tr, ModulateArgb(0xFF151C25u, bright),
        f_bl, ModulateArgb(0xFF0A0E14u, bright),
        f_br, ModulateArgb(0xFF0A0E14u, bright)
    );

    // 5. Console Branded Top Header Bar (top 13.5% of front 3D face)
    TransformBoxPt(-hw, banner_ly, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt fb_l = Project3D(wx, wy, wz);
    TransformBoxPt(+hw, banner_ly, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt fb_r = Project3D(wx, wy, wz);
    DrawClipQuadColors(
        f_tl, ModulateArgb(banner_col, 1.18f),
        f_tr, ModulateArgb(banner_col, 1.18f),
        fb_l, banner_col,
        fb_r, banner_col
    );
    // Bright console accent stripe dividing banner & cover art
    const float stripe_ly = banner_ly + 0.018f * scale;
    TransformBoxPt(-hw, stripe_ly, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt fs_l = Project3D(wx, wy, wz);
    TransformBoxPt(+hw, stripe_ly, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt fs_r = Project3D(wx, wy, wz);
    DrawClipQuadColors(fs_l, accent_col, fs_r, accent_col, fb_l, accent_col, fb_r, accent_col);

    // 6. True Hardware Perspective-Correct Cover Art Sleeve (lower 86.5% of front face)
    const float inset = 0.022f * scale;
    TransformBoxPt(-hw + inset, banner_ly - 0.008f, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt a_tl = Project3D(wx, wy, wz);
    TransformBoxPt(+hw - inset, banner_ly - 0.008f, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt a_tr = Project3D(wx, wy, wz);
    TransformBoxPt(-hw + inset, -hh + inset,      +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt a_bl = Project3D(wx, wy, wz);
    TransformBoxPt(+hw - inset, -hh + inset,      +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt a_br = Project3D(wx, wy, wz);

    if (cover) {
        DrawClipQuadUV(a_tl, a_tr, a_bl, a_br, u0, v0, u1, v1, cover,
                       cover_tint, cover_tint, cover_tint, cover_tint);
    } else {
        // Crisp retro-pixel disc-box sleeve placeholder while online cover downloads
        DrawClipQuadColors(
            a_tl, ModulateArgb(0xFF1C2533u, bright),
            a_tr, ModulateArgb(0xFF151C28u, bright),
            a_bl, ModulateArgb(0xFF0E141Cu, bright),
            a_br, ModulateArgb(0xFF090D14u, bright)
        );
        float s_tl_x, s_tl_y, s_tr_x, s_tr_y, s_bl_x, s_bl_y, s_br_x, s_br_y;
        ClipToScreen(a_tl, s_tl_x, s_tl_y);
        ClipToScreen(a_tr, s_tr_x, s_tr_y);
        ClipToScreen(a_bl, s_bl_x, s_bl_y);
        ClipToScreen(a_br, s_br_x, s_br_y);
        float mid_x = (s_tl_x + s_tr_x + s_bl_x + s_br_x) * 0.25f;
        float mid_y = (s_tl_y + s_tr_y + s_bl_y + s_br_y) * 0.25f;
        float span_w = std::fabs(s_tr_x - s_tl_x);
        if (abs_rel < 1.5f && span_w > 70.0f) {
            float disc_r = is_focused ? 42.0f : 26.0f;
            DrawRectOutline(mid_x - disc_r, mid_y - disc_r - 16.0f, disc_r * 2.0f, disc_r * 2.0f, 2.0f,
                            WithAlphaArgb(accent_col, 0x60u));
            DrawRectOutline(mid_x - 9.0f, mid_y - 25.0f, 18.0f, 18.0f, 2.0f,
                            WithAlphaArgb(accent_col, 0x70u));
            float ts = is_focused ? 1.65f : 1.15f;
            DrawTextCentered(mid_x, mid_y + disc_r + 8.0f,
                             BitmapFont::Truncate(it.title, span_w - 22.0f, ts),
                             ts, is_focused ? kColTextPrimary : kColTextMuted);
        }
    }

    // 7. Glossy Plastic Disc-Case Diagonal Specular Sheen
    TransformBoxPt(-hw + 0.56f * (2.0f * hw), +hh, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt g_tr = Project3D(wx, wy, wz);
    TransformBoxPt(-hw, +hh - 0.38f * (2.0f * hh), +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt g_bl = Project3D(wx, wy, wz);
    TransformBoxPt(-hw + 0.26f * (2.0f * hw), +hh - 0.22f * (2.0f * hh), +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt g_br = Project3D(wx, wy, wz);
    DrawClipQuadColors(f_tl, 0x22FFFFFFu, g_tr, 0x06FFFFFFu, g_bl, 0x00FFFFFFu, g_br, 0x00FFFFFFu);

    // 8. Crisp Pixel Console Label Centered on Top Banner (center & immediate neighbors)
    if (abs_rel < 1.35f) {
        float tlx, tly, trx, try_, blx, bly, brx, bry;
        ClipToScreen(f_tl, tlx, tly);
        ClipToScreen(f_tr, trx, try_);
        ClipToScreen(fb_l, blx, bly);
        ClipToScreen(fb_r, brx, bry);
        float banner_cx = (tlx + trx) * 0.5f;
        float banner_cy = ((tly + try_) * 0.5f + (bly + bry) * 0.5f) * 0.5f;
        float banner_w = std::fabs(trx - tlx);
        if (banner_w > 64.0f) {
            float txt_scale = is_focused ? 1.55f : 1.05f;
            float text_y = banner_cy - BitmapFont::LineHeight(txt_scale) * 0.5f - 1.0f;
            DrawTextCentered(banner_cx, text_y,
                             BitmapFont::Truncate(ConsoleBannerLabel(it), banner_w - 20.0f, txt_scale),
                             txt_scale, is_focused ? 0xFFFFFFFFu : ModulateArgb(0xFFE6EDF3u, bright));
        }
    }

    // 9. Focus Rim Glow & Favorite Star on Center Hero 3D Box
    if (is_focused) {
        const float rim = 0.024f;
        TransformBoxPt(-hw - rim, +hh + rim, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt o_tl = Project3D(wx, wy, wz);
        TransformBoxPt(+hw + rim, +hh + rim, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt o_tr = Project3D(wx, wy, wz);
        TransformBoxPt(-hw - rim, -hh - rim, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt o_bl = Project3D(wx, wy, wz);
        TransformBoxPt(+hw + rim, -hh - rim, +hd, cy, sy, bx, by, bz, wx, wy, wz); ClipPt o_br = Project3D(wx, wy, wz);
        u32 glow = WithAlphaArgb(accent_col, 0xEEu);
        DrawClipQuadColors(o_tl, glow, o_tr, glow, f_tl, glow, f_tr, glow); // Top rim
        DrawClipQuadColors(f_bl, glow, f_br, glow, o_bl, glow, o_br, glow); // Bottom rim
        DrawClipQuadColors(o_tl, glow, f_tl, glow, o_bl, glow, f_bl, glow); // Left rim
        DrawClipQuadColors(f_tr, glow, o_tr, glow, f_br, glow, o_br, glow); // Right rim

        if (it.favorite) {
            float rx, ry;
            ClipToScreen(f_tr, rx, ry);
            DrawPill(rx - 30.0f, ry + 8.0f, "*", 1.4f, 0xCC0D1117u, kColWarning);
        }
    }
}

void DashboardUI::RenderCoverflow(
    const LibraryDb& db,
    const std::vector<MountedDriveInfo>& drives,
    const ScanProgress& scan
) {
    const std::vector<LibraryItem>& items = db.Items();
    if (filtered_indices_.empty()) {
        RenderEmptyOrScanningState(db, drives, scan);
        return;
    }

    const LibraryItem* cur = FocusedItem(db);
    u32 stage_accent = cur ? ConsoleAccentColor(*cur) : kColAccent;

    // 1. Aurora-style 3D Tilted Rotating Stage Plane beneath the 3D boxes
    {
        const float plane_y = -0.56f;
        ClipPt pl_bl = Project3D(-5.8f, plane_y, -2.6f);
        ClipPt pl_br = Project3D(+5.8f, plane_y, -2.6f);
        ClipPt pl_fl = Project3D(-5.8f, plane_y, +1.8f);
        ClipPt pl_fr = Project3D(+5.8f, plane_y, +1.8f);
        DrawClipQuadColors(
            pl_bl, 0x000A0F16u,
            pl_br, 0x000A0F16u,
            pl_fl, 0xDD070A10u,
            pl_fr, 0xDD070A10u
        );

        // Glowing 3D turntable arc lines projected directly on the rotating plane
        const int segs = 20;
        const float arc_r_inner = 2.65f;
        const float arc_r_outer = 2.72f;
        const float spin_phase = -coverflow_visual_idx_ * 0.46f;
        for (int s = 0; s < segs; ++s) {
            float a0 = -1.35f + (2.70f * static_cast<float>(s)) / static_cast<float>(segs);
            float a1 = -1.35f + (2.70f * static_cast<float>(s + 1)) / static_cast<float>(segs);
            float x0i = std::sin(a0) * arc_r_inner;
            float z0i = 0.66f - (1.0f - std::cos(a0)) * 2.1f - 0.15f;
            float x1i = std::sin(a1) * arc_r_inner;
            float z1i = 0.66f - (1.0f - std::cos(a1)) * 2.1f - 0.15f;
            float x0o = std::sin(a0) * arc_r_outer;
            float z0o = z0i + 0.08f;
            float x1o = std::sin(a1) * arc_r_outer;
            float z1o = z1i + 0.08f;
            float fade = 1.0f - std::fabs((a0 + a1) * 0.5f) / 1.45f;
            if (fade < 0.0f) fade = 0.0f;
            u32 col = WithAlphaArgb(stage_accent, static_cast<u32>(fade * 64.0f));
            DrawClipQuadColors(
                Project3D(x0i, plane_y + 0.005f, z0i), col,
                Project3D(x1i, plane_y + 0.005f, z1i), col,
                Project3D(x0o, plane_y + 0.005f, z0o), col,
                Project3D(x1o, plane_y + 0.005f, z1o), col
            );
            (void)spin_phase;
        }
    }

    const int count = static_cast<int>(filtered_indices_.size());
    int anchor = static_cast<int>(coverflow_visual_idx_ + 0.5f);
    if (anchor < 0) anchor = 0;
    if (anchor >= count) anchor = count - 1;

    // 2. Render large 3D game disc boxes back-to-front along the curved 3D plane (dist = 3..0)
    for (int dist = 3; dist >= 0; --dist) {
        for (int side = -1; side <= 1; side += 2) {
            if (dist == 0 && side == 1) continue;
            int idx = anchor + (dist * side);
            if (idx < 0 || idx >= count) continue;

            const LibraryItem& it = items[filtered_indices_[static_cast<size_t>(idx)]];
            float rel = static_cast<float>(idx) - coverflow_visual_idx_;
            bool is_focused = (idx == selected_index_ && std::fabs(rel) < 0.35f);
            DrawGameBox3D(it, rel, is_focused);
        }
    }

    // 3. Clean Aurora-style focused title caption & shelf progress scrubber below the 3D stage
    if (cur) {
        DrawTextCentered(640.0f, 566.0f, BitmapFont::Truncate(cur->title, 1020.0f, 2.4f), 2.4f, kColTextPrimary);

        std::string meta = cur->console_name + "   |   " + FormatSizeHuman(cur->size_bytes);
        if (cur->disc_count > 1) {
            char dbuf[32];
            C360_SNPRINTF(dbuf, sizeof(dbuf), "   |   Disc %u/%u",
                          static_cast<unsigned int>(cur->active_disc_index + 1),
                          static_cast<unsigned int>(cur->disc_count));
            meta += dbuf;
        }
        if (cur->dlc_count > 0 || cur->tu_count > 0) {
            char abuf[48];
            C360_SNPRINTF(abuf, sizeof(abuf), "   |   %u DLC  %u TU",
                          static_cast<unsigned int>(cur->dlc_count),
                          static_cast<unsigned int>(cur->tu_count));
            meta += abuf;
        }
        if (cur->favorite) meta += "   |   * Favorite";
        DrawTextCentered(640.0f, 608.0f, meta, 1.45f, kColTextMuted);

        if (count > 1) {
            const float track_w = 380.0f;
            const float track_x = 640.0f - track_w * 0.5f;
            const float track_y = 644.0f;
            DrawRect(track_x, track_y, track_w, 4.0f, kColBgElevated);
            float frac = static_cast<float>(selected_index_) / static_cast<float>(count - 1);
            float thumb_w = track_w / static_cast<float>(count < 12 ? count : 12);
            if (thumb_w < 26.0f) thumb_w = 26.0f;
            float thumb_x = track_x + frac * (track_w - thumb_w);
            DrawRect(thumb_x, track_y - 1.0f, thumb_w, 6.0f, stage_accent);
        }
    }
}

void DashboardUI::RenderBlades(
    const LibraryDb& db,
    const std::vector<MountedDriveInfo>& drives,
    const ScanProgress& scan
) {
    const std::vector<LibraryItem>& items = db.Items();
    if (filtered_indices_.empty()) {
        RenderEmptyOrScanningState(db, drives, scan);
        return;
    }

    // Classic Xbox 360 Blades-Inspired split: left per-console blade rail + right active title blade
    const float rail_x = 36.0f, rail_y = 110.0f, rail_w = 248.0f, rail_h = 548.0f;
    DrawRect(rail_x, rail_y, rail_w, rail_h, kColBgSecondary);
    DrawRectOutline(rail_x, rail_y, rail_w, rail_h, 2.0f, kColBorder);
    DrawRect(rail_x, rail_y, 6.0f, rail_h, kColAccent);

    int slot_total = static_cast<int>(quick_slots_.size());
    int max_rail = 9;
    int rail_start = (active_quick_slot_ >= max_rail) ? (active_quick_slot_ - max_rail + 1) : 0;
    for (int r = 0; r < max_rail && (rail_start + r) < slot_total; ++r) {
        int t = rail_start + r;
        float by = rail_y + 18.0f + r * 56.0f;
        bool active = (t == active_quick_slot_);
        const QuickFilterSlot& sl = quick_slots_[static_cast<size_t>(t)];
        u32 ac = (sl.key == "all" || sl.key == "favorites" || sl.key == "recent")
            ? kColAccent : ConsoleAccentColorByKey(sl.key);
        DrawRect(rail_x + 14.0f, by, rail_w - 28.0f, 44.0f, active ? kColAccentSoft : kColBgElevated);
        if (active) DrawRect(rail_x + 14.0f, by, 5.0f, 44.0f, ac);
        DrawText(rail_x + 26.0f, by + 14.0f,
                 BitmapFont::Truncate(sl.label, rail_w - 48.0f, 1.48f),
                 1.48f, active ? kColTextPrimary : kColTextMuted);
    }

    const float stage_x = 300.0f, stage_y = 110.0f, stage_w = 944.0f, stage_h = 548.0f;
    DrawRect(stage_x, stage_y, stage_w, stage_h, kColBgSecondary);
    DrawRectOutline(stage_x, stage_y, stage_w, stage_h, 2.0f, kColAccent);

    // Left half of blade: scrollable vertical list (10 visible titles)
    const int count = static_cast<int>(filtered_indices_.size());
    const int visible = 10;
    int start = (selected_index_ >= visible) ? (selected_index_ - visible + 1) : 0;
    for (int r = 0; r < visible && (start + r) < count; ++r) {
        int idx = start + r;
        const LibraryItem& it = items[filtered_indices_[static_cast<size_t>(idx)]];
        float ry = stage_y + 18.0f + r * 50.0f;
        bool sel = (idx == selected_index_);
        DrawRect(stage_x + 18.0f, ry, 520.0f, 42.0f, sel ? kColAccentSoft : kColBgElevated);
        if (sel) DrawRect(stage_x + 18.0f, ry, 5.0f, 42.0f, ConsoleAccentColor(it));
        DrawText(stage_x + 32.0f, ry + 13.0f, BitmapFont::Truncate(it.title, 384.0f, 1.5f),
                 1.5f, sel ? kColTextPrimary : kColTextMuted);
        DrawText(stage_x + 428.0f, ry + 14.0f, BitmapFont::Truncate(it.console_name, 102.0f, 1.18f),
                 1.18f, ConsoleAccentColor(it));
    }

    // Right half of blade: crisp console-branded cover box spotlight + metadata
    const LibraryItem* cur = FocusedItem(db);
    if (cur) {
        const float px = stage_x + 566.0f, py = stage_y + 24.0f;
        const float box_x = px + 46.0f, box_w = 264.0f, box_h = 356.0f, top_h = 36.0f;
        u32 b_banner = ConsoleBannerColor(*cur);
        u32 b_accent = ConsoleAccentColor(*cur);

        DrawRect(box_x, py, box_w, top_h, b_banner);
        DrawRect(box_x, py + top_h - 3.0f, box_w, 3.0f, b_accent);
        DrawTextCentered(box_x + box_w * 0.5f, py + 11.0f,
                         BitmapFont::Truncate(ConsoleBannerLabel(*cur), box_w - 20.0f, 1.35f),
                         1.35f, kColTextPrimary);

        TextureHandle cover = tex_cache_.GetOrLoadCover(*cur);
        if (cover) {
            float u0, v0, u1, v1;
            ComputeCoverFitUV(tex_cache_.GetCoverAspect(cur->id), box_w / (box_h - top_h), u0, v0, u1, v1);
            DrawSkewedQuadUV(box_x, py + top_h, box_x + box_w, py + top_h,
                             box_x, py + box_h, box_x + box_w, py + box_h,
                             u0, v0, u1, v1, cover, 0xFFFFFFFF);
        } else {
            DrawRectGradientV(box_x, py + top_h, box_w, box_h - top_h, kColBgElevated, kColBgPrimary);
            DrawTextCentered(box_x + box_w * 0.5f, py + 184.0f,
                             BitmapFont::Truncate(cur->console_name, box_w - 24.0f, 1.55f),
                             1.55f, b_accent);
        }
        DrawRectOutline(box_x, py, box_w, box_h, 2.0f, b_accent);

        DrawTextCentered(px + 178.0f, py + 378.0f, BitmapFont::Truncate(cur->title, 340.0f, 1.85f), 1.85f, kColTextPrimary);
        std::string info = cur->console_name + "  |  " + FormatSizeHuman(cur->size_bytes);
        if (cur->disc_count > 1) {
            char dbuf[32];
            C360_SNPRINTF(dbuf, sizeof(dbuf), "  |  %u Discs", static_cast<unsigned int>(cur->disc_count));
            info += dbuf;
        }
        DrawTextCentered(px + 178.0f, py + 412.0f, BitmapFont::Truncate(info, 340.0f, 1.3f), 1.3f, kColTextMuted);
        if (!cur->custom_category.empty()) {
            DrawPill(px + 106.0f, py + 444.0f,
                     BitmapFont::Truncate("Cat: " + cur->custom_category, 160.0f, 1.25f),
                     1.25f, kColAccentSoft, kColAccent);
        }
    }
}

void DashboardUI::RenderDetailSheet(const LibraryDb& db) {
    const LibraryItem* it = FocusedItem(db);
    if (!it) return;

    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);

    float mx, my, mw, mh;
    ComputeModalBox(920.0f, 496.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    // Left cover art box preview with console top banner bar
    const float cov_x = mx + 28.0f, cov_y = my + 28.0f, cov_w = 232.0f, cov_h = 322.0f;
    u32 d_banner = ConsoleBannerColor(*it);
    u32 d_accent = ConsoleAccentColor(*it);
    DrawRect(cov_x, cov_y, cov_w, 36.0f, d_banner);
    DrawRect(cov_x, cov_y + 33.0f, cov_w, 3.0f, d_accent);
    DrawTextCenteredFitted(cov_x + cov_w * 0.5f, cov_y + 11.0f,
                           ConsoleBannerLabel(*it), cov_w - 16.0f, 1.35f, kColTextPrimary);
    TextureHandle cover = tex_cache_.GetOrLoadCover(*it);
    if (cover) {
        float u0, v0, u1, v1;
        ComputeCoverFitUV(tex_cache_.GetCoverAspect(it->id), cov_w / (cov_h - 36.0f), u0, v0, u1, v1);
        DrawSkewedQuadUV(cov_x, cov_y + 36.0f, cov_x + cov_w, cov_y + 36.0f,
                         cov_x, cov_y + cov_h, cov_x + cov_w, cov_y + cov_h, u0, v0, u1, v1, cover, 0xFFFFFFFF);
    } else {
        DrawRectGradientV(cov_x, cov_y + 36.0f, cov_w, cov_h - 36.0f, kColBgElevated, kColBgPrimary);
        DrawTextCenteredFitted(cov_x + cov_w * 0.5f, cov_y + 180.0f, it->console_name, cov_w - 20.0f, 1.55f, d_accent);
    }
    DrawRectOutline(cov_x, cov_y, cov_w, cov_h, 2.0f, d_accent);

    // Right metadata column (strictly bounded to r_max_w inside modal!)
    const float rx = mx + 286.0f;
    const float r_max_w = mw - 314.0f;
    DrawTextFitted(rx, my + 28.0f, it->title, r_max_w, 2.2f, kColTextPrimary);

    // Non-overlapping auto-measured pills row
    float px = rx;
    float p_scale = 1.35f * ScreenTextFactor();
    std::string p1 = BitmapFont::Truncate(it->console_name, 190.0f, p_scale);
    float p1w = BitmapFont::MeasureWidth(p1, p_scale) + 14.0f;
    DrawPill(px, my + 68.0f, p1, p_scale, kColBgElevated, ConsoleAccentColor(*it));
    px += p1w + 10.0f;

    std::string p2 = LaunchKindToString(it->launch_kind);
    float p2w = BitmapFont::MeasureWidth(p2, p_scale) + 14.0f;
    if (px + p2w <= rx + r_max_w) {
        DrawPill(px, my + 68.0f, p2, p_scale, kColBgElevated, kColTextMuted);
        px += p2w + 10.0f;
    }
    if (it->launch_kind == LAUNCH_SALVIA_ROM && px + 60.0f < rx + r_max_w) {
        u32 badge_col = (salvia_backend_.status == SALVIA_STATUS_DIRECT_BOOT)
            ? kColXboxGreen
            : (salvia_backend_.status == SALVIA_STATUS_STOCK_UNPATCHED ? kColWarning : kColDanger);
        DrawPillFitted(px, my + 68.0f, salvia_backend_.status_label, (rx + r_max_w) - px, 1.32f, kColBgElevated, badge_col);
    }

    char line[256];
    float ly = my + 118.0f;
    if (it->title_id != 0) {
        C360_SNPRINTF(line, sizeof(line), "Title ID : %08X   Media ID : %08X", it->title_id, it->media_id);
        DrawTextFitted(rx, ly, line, r_max_w, 1.48f, kColTextPrimary);
        ly += 28.0f;
    }
    if (it->launch_kind == LAUNCH_SALVIA_ROM) {
        std::string core_name = ResolveSalviaCoreForConsole(it->console_key, consoles_);
        if (core_name.empty()) core_name = "Salvia Default";
        C360_SNPRINTF(line, sizeof(line), "Core     : %s   Auto-Resume: %s",
                      core_name.c_str(), salvia_auto_resume_ ? "On" : "Off");
        DrawTextFitted(rx, ly, line, r_max_w, 1.42f, kColTextPrimary);
        ly += 28.0f;
    }
    if (it->disc_count > 1) {
        C360_SNPRINTF(line, sizeof(line), "Size     : %s   Active Disc: %u / %u  [LB/RB Swap]",
                      FormatSizeHuman(it->size_bytes).c_str(),
                      static_cast<unsigned int>(it->active_disc_index + 1),
                      static_cast<unsigned int>(it->disc_count));
    } else {
        C360_SNPRINTF(line, sizeof(line), "Size     : %s   Disc %u/%u",
                      FormatSizeHuman(it->size_bytes).c_str(),
                      static_cast<unsigned int>(it->disc_number),
                      static_cast<unsigned int>(it->disc_count));
    }
    DrawTextFitted(rx, ly, line, r_max_w, 1.48f, it->disc_count > 1 ? kColAccent : kColTextMuted);
    ly += 28.0f;

    if (it->dlc_count > 0 || it->tu_count > 0) {
        C360_SNPRINTF(line, sizeof(line), "Add-ons  : %u DLC   |   %u Title Update(s)",
                      static_cast<unsigned int>(it->dlc_count),
                      static_cast<unsigned int>(it->tu_count));
        DrawTextFitted(rx, ly, line, r_max_w, 1.48f, kColXboxGreen);
        ly += 28.0f;
    }

    C360_SNPRINTF(line, sizeof(line), "Played   : %u time(s)   Favorite: %s   Cat: %s [Y]",
                  static_cast<unsigned int>(it->play_count),
                  it->favorite ? "Yes" : "No",
                  it->custom_category.empty() ? "None" : it->custom_category.c_str());
    DrawTextFitted(rx, ly, line, r_max_w, 1.42f, kColTextMuted);
    ly += 30.0f;

    if (it->launch_kind == LAUNCH_SALVIA_ROM && salvia_backend_.status != SALVIA_STATUS_DIRECT_BOOT) {
        DrawTextFitted(rx, ly, salvia_backend_.status_detail, r_max_w, 1.25f,
                       salvia_backend_.status == SALVIA_STATUS_MISSING ? kColDanger : kColWarning);
        ly += 24.0f;
    }

    DrawTextFitted(rx, ly, "Path:", r_max_w, 1.35f, kColTextMuted);
    DrawTextFitted(rx, ly + 22.0f, it->launch_path, r_max_w, 1.32f, kColAccent);
    DrawTextFitted(rx, my + mh - 102.0f,
                   "[LT] Trainers / Salvia Cheats   |   [RT] LiNK / XLink Kai System Link",
                   r_max_w, 1.28f, kColTextMuted);

    // Interactive action buttons at bottom of sheet (evenly fitted inside r_max_w)
    bool is_tu_capable = (it->title_id != 0 && (it->category == CAT_XBOX360 || it->category == CAT_XBLA));
    const char* btn_labels[4] = {
        "Play Title",
        it->favorite ? "Unfavorite" : "Favorite",
        is_tu_capable ? "Updates/DLC" : "Scrape Art",
        "Close"
    };
    const float btn_gap = 10.0f;
    const float btn_w = (r_max_w - btn_gap * 3.0f) * 0.25f;
    for (int i = 0; i < 4; ++i) {
        float bx = rx + i * (btn_w + btn_gap);
        float by = my + mh - 74.0f;
        bool active = (i == detail_btn_index_);
        u32 bg = active ? (i == 0 ? kColXboxGreen : kColAccent) : kColBgElevated;
        u32 fg = active ? kColBgPrimary : kColTextPrimary;
        DrawRect(bx, by, btn_w, 44.0f, bg);
        DrawTextCenteredFitted(bx + btn_w * 0.5f, by + 15.0f, btn_labels[i], btn_w - 12.0f, 1.4f, fg);
    }
}

void DashboardUI::RenderQuickMenu() {
    // Spacious Aurora-style 2-Column System Menu
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);

    float mx, my, mw, mh;
    ComputeModalBox(980.0f, 540.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    DrawTextFitted(mx + 28.0f, my + 22.0f, "360Central System Menu", mw * 0.45f, 2.05f, kColTextPrimary);
    DrawTextFitted(mx + mw * 0.52f, my + 28.0f, "[LB/RB] Category   [A] Open   [B] Close", mw * 0.45f, 1.3f, kColTextMuted);
    DrawRect(mx + 24.0f, my + 60.0f, mw - 48.0f, 1.0f, kColBorder);

    // Left Column: 5 Clean Categories
    const float left_x = mx + 24.0f, left_y = my + 78.0f, left_w = 266.0f;
    for (int c = 0; c < kQuickMenuCatCount; ++c) {
        float cy = left_y + c * 62.0f;
        bool sel = (c == quick_menu_cat_);
        DrawRect(left_x, cy, left_w, 50.0f, sel ? kColAccentSoft : kColBgElevated);
        if (sel) DrawRect(left_x, cy, 5.0f, 50.0f, kColAccent);
        DrawTextFitted(left_x + 18.0f, cy + 17.0f, kQuickMenuCatLabels[c], left_w - 28.0f, 1.5f, sel ? kColTextPrimary : kColTextMuted);
    }

    // Divider
    DrawRect(mx + 308.0f, my + 76.0f, 1.0f, mh - 140.0f, kColBorder);

    // Right Column: Spacious Action Cards for Active Category
    const float right_x = mx + 330.0f, right_y = my + 78.0f, right_w = mw - 354.0f;
    std::vector<std::string> titles;
    std::vector<std::string> descs;

    if (quick_menu_cat_ == 0) {
        const char* cur_lay = (layout_ == LAYOUT_COVERFLOW) ? "3D Rotating Boxes"
            : (layout_ == LAYOUT_GRID ? "Box Grid" : "Classic Blades");
        titles.push_back(std::string("Layout View: ") + cur_lay);
        descs.push_back("Switch between 3D Rotating Boxes, Box Grid, and Classic Blades");

        titles.push_back("Theme & Color Skin: " + theme_.name);
        descs.push_back("Live-preview dark/retro color palettes with zero reboot");

        titles.push_back("Console Filter Checkboxes (" + ActiveFilterSummary() + ")");
        descs.push_back("Check/uncheck individual consoles, favorites, or search (shortcut: [Y])");

        titles.push_back("Sort Games By: " + sort_mode_);
        descs.push_back("Cycle sorting between Title, Recently Played, Console, and File Size");

        titles.push_back("Controls & Quick Start Guide");
        descs.push_back("View controller shortcuts, storage status, and new-user tips");
    } else if (quick_menu_cat_ == 1) {
        char cov_buf[96];
        if (scraper_pending_ > 0) {
            C360_SNPRINTF(cov_buf, sizeof(cov_buf), "Download Missing Covers Online (%u queued)",
                          static_cast<unsigned int>(scraper_pending_));
        } else {
            C360_SNPRINTF(cov_buf, sizeof(cov_buf), "Download Missing Covers Online (XboxUnity & Libretro)");
        }
        titles.push_back(cov_buf);
        descs.push_back("Fetches boxart directly to Xbox 360 over HTTPS like Aurora");

        titles.push_back("Rescan All Storage Drives");
        descs.push_back("Scan USB, Internal HDD, and Salvia ROM folders for new titles");

        titles.push_back("Add Custom Game Scan Path...");
        descs.push_back("Add extra HDD/USB folders to scan for Xbox 360 or retro games");

        titles.push_back(std::string("Salvia Auto-Resume Save State: ") + (salvia_auto_resume_ ? "On" : "Off"));
        descs.push_back("Automatically resume last save state when launching retro ROMs");
    } else if (quick_menu_cat_ == 2) {
        std::string st_tag;
        if (stream_cfg_.audio_enabled && stream_cfg_.video_enabled) st_tag = " [Audio+Video ON]";
        else if (stream_cfg_.audio_enabled) st_tag = " [Audio ON]";
        else if (stream_cfg_.video_enabled) st_tag = " [Video ON]";
        titles.push_back("Audio & Video Streaming (PC / OBS)" + st_tag);
        descs.push_back("Send Xbox 360 sound to PC/Bluetooth headphones or video to Desktop & OBS");

        std::string pc_tag = companion_status_.connected ? " [Connected]" : " [Auto-Discover]";
        titles.push_back("PC Companion Pairing (Win/macOS)" + pc_tag);
        descs.push_back("Auto-find your PC on Wi-Fi/Ethernet and pair with a 6-digit PIN");

        titles.push_back("Discover Games (Internet Archive)");
        descs.push_back("Browse & queue Xbox 360 / retro titles or download lightweight ROMs");

        char q_tag[64];
        C360_SNPRINTF(q_tag, sizeof(q_tag), "Download Queue (%d active, %d queued)",
                      queue_snap_.active_count, queue_snap_.queued_count);
        titles.push_back(q_tag);
        descs.push_back("Monitor live transfers and PC companion download progress");

        titles.push_back("AI Chat Assistant");
        descs.push_back("Ask your paired PC Companion to find, sort, or organize games");
    } else if (quick_menu_cat_ == 3) {
        char hw_buf[96];
        C360_SNPRINTF(hw_buf, sizeof(hw_buf), "Hardware Temps, Fan & FTP Server (CPU %.0fC)",
                      telemetry_.cpu_temp_c);
        titles.push_back(hw_buf);
        descs.push_back("View CPU/GPU temps, fan mode (Stock Auto by default), and FTP server");

        titles.push_back("LiNK / XLink Kai Multiplayer");
        descs.push_back("Browse System Link multiplayer rooms and ping-patch status");

        titles.push_back("Dual-Pane File Manager");
        descs.push_back("Browse, copy, move, rename, or launch .xex files across drives");

        titles.push_back("DashLaunch (launch.ini) Editor");
        descs.push_back("Configure default boot path, liveblock anti-ban, and plugins");
    } else {
        titles.push_back("Exit to Xbox System Dashboard");
        descs.push_back("Save settings & library cache and return to stock Xbox 360 dashboard");
    }

    for (size_t i = 0; i < titles.size(); ++i) {
        float iy = right_y + static_cast<float>(i) * 76.0f;
        bool sel = (static_cast<int>(i) == quick_menu_index_);
        DrawRect(right_x, iy, right_w, 66.0f, sel ? kColAccentSoft : kColBgElevated);
        if (sel) DrawRect(right_x, iy, 5.0f, 66.0f, kColAccent);
        DrawTextFitted(right_x + 18.0f, iy + 13.0f, titles[i], right_w - 36.0f, 1.52f, sel ? kColTextPrimary : 0xFFC9D1D9);
        DrawTextFitted(right_x + 18.0f, iy + 40.0f, descs[i], right_w - 36.0f, 1.2f, sel ? 0xFFB8D4F8 : kColTextMuted);
    }

    // Bottom status bar inside System Menu
    u32 s_col = (salvia_backend_.status == SALVIA_STATUS_DIRECT_BOOT)
        ? kColXboxGreen
        : (salvia_backend_.status == SALVIA_STATUS_STOCK_UNPATCHED ? kColWarning : kColDanger);
    DrawRect(mx + 24.0f, my + mh - 46.0f, mw - 48.0f, 30.0f, kColBgPrimary);
    std::string footer_info = "Salvia: " + salvia_backend_.status_label + "   |   Fan: " +
        (fan_policy_.manual_override ? "Manual" : "Stock Auto (Quiet)") + "   |   " +
        (ftp_running_ ? ("FTP: " + telemetry_.ip_address) : std::string("FTP: Off"));
    DrawTextFitted(mx + 36.0f, my + mh - 36.0f, footer_info, mw - 72.0f, 1.28f, s_col);
}

void DashboardUI::RenderFileManager() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    float mx, my, mw, mh;
    ComputeModalBox(1184.0f, 594.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);
    DrawTextFitted(mx + 22.0f, my + 16.0f, "Dual-Pane File Manager", 310.0f, 1.95f, kColTextPrimary);
    DrawTextFitted(mx + 340.0f, my + 22.0f,
                   "[A] Open [B] Up [LB/RB] Pane [X] Copy [Y] Move [LT] Ren [RT] Mkdir [Start] Del [Back] Close",
                   mw - 364.0f, 1.2f, kColTextMuted);

    if (!file_manager_) return;

    const float pane_w = (mw - 56.0f) * 0.5f;
    const float pane_h = mh - 78.0f;
    for (int p = 0; p < 2; ++p) {
        const FilePane& pane = file_manager_->Pane(p);
        bool active = (file_manager_->ActivePaneIndex() == p);
        float px = mx + 18.0f + p * (pane_w + 20.0f);
        float py = my + 58.0f;

        DrawRect(px, py, pane_w, pane_h, kColBgPrimary);
        DrawRectOutline(px, py, pane_w, pane_h, active ? 2.5f : 1.0f, active ? kColAccent : kColBorder);

        DrawRect(px, py, pane_w, 38.0f, active ? kColAccentSoft : kColBgElevated);
        DrawTextFitted(px + 12.0f, py + 11.0f, pane.drive_label, pane_w - 170.0f, 1.4f, active ? kColTextPrimary : kColTextMuted);
        if (pane.drive_total_bytes > 0) {
            std::string sp = FormatSizeHuman(pane.drive_free_bytes) + " free";
            DrawTextFitted(px + pane_w - 148.0f, py + 12.0f, sp, 138.0f, 1.28f, kColXboxGreen);
        }

        const int visible_rows = 12;
        for (int r = 0; r < visible_rows; ++r) {
            int idx = pane.scroll_offset + r;
            if (idx >= static_cast<int>(pane.entries.size())) break;
            const DirEntry& e = pane.entries[static_cast<size_t>(idx)];
            float ry = py + 44.0f + r * 38.0f;
            bool sel = (idx == pane.selected_index);
            if (sel) {
                DrawRect(px + 6.0f, ry, pane_w - 12.0f, 34.0f, active ? kColAccentSoft : kColBgElevated);
            }
            std::string prefix = e.is_dir ? "[DIR] " : "      ";
            DrawTextFitted(px + 14.0f, ry + 10.0f, prefix + e.name, pane_w - 144.0f, 1.38f, e.is_dir ? kColAccent : kColTextPrimary);
            if (!e.is_dir) {
                DrawTextFitted(px + pane_w - 118.0f, ry + 10.0f, FormatSizeHuman(e.size_bytes), 106.0f, 1.28f, kColTextMuted);
            }
        }
    }
}

void DashboardUI::RenderSystemHardware() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    float mx, my, mw, mh;
    ComputeModalBox(920.0f, 540.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);
    DrawTextFitted(mx + 26.0f, my + 22.0f, "Hardware Monitor, SMC Fan Control & FTP Server", mw - 52.0f, 1.95f, kColTextPrimary);

    // Live telemetry readout grid (strictly fitted inside modal inner box!)
    char buf[192];
    C360_SNPRINTF(
        buf, sizeof(buf),
        "CPU: %.1f C   GPU: %.1f C   eDRAM: %.1f C   Case: %.1f C",
        telemetry_.cpu_temp_c, telemetry_.gpu_temp_c, telemetry_.edram_temp_c, telemetry_.case_temp_c
    );
    DrawRect(mx + 24.0f, my + 66.0f, mw - 48.0f, 44.0f, kColBgPrimary);
    DrawTextFitted(mx + 38.0f, my + 80.0f, buf, mw - 76.0f, 1.5f, kColXboxGreen);

    char fan_str[32];
    if (!fan_policy_.manual_override) {
        C360_SNPRINTF(fan_str, sizeof(fan_str), "Stock Auto");
    } else {
        C360_SNPRINTF(fan_str, sizeof(fan_str), "%d%%", telemetry_.active_fan_percent);
    }
    C360_SNPRINTF(
        buf, sizeof(buf),
        "RAM: %u/%u MB  |  IP: %s  |  Fan: %s  |  FTP: %d (%s)",
        static_cast<unsigned int>(telemetry_.ram_free_mb),
        static_cast<unsigned int>(telemetry_.ram_total_mb),
        telemetry_.ip_address.c_str(),
        fan_str,
        ftp_clients_,
        FormatSizeHuman(ftp_bytes_).c_str()
    );
    DrawRect(mx + 24.0f, my + 118.0f, mw - 48.0f, 38.0f, kColBgPrimary);
    DrawTextFitted(mx + 38.0f, my + 130.0f, buf, mw - 76.0f, 1.35f, kColTextMuted);

    std::string rows[6];
    rows[0] = std::string("Fan Control Mode       : ") + (fan_policy_.manual_override ? "Manual Override" : "Stock Xbox 360 Auto (Quiet)");
    C360_SNPRINTF(buf, sizeof(buf), "Manual Fan Speed       : %d%%  (safe min %d%%)", fan_policy_.manual_percent, kSmcMinSafeFanPercent);
    rows[1] = buf;
    C360_SNPRINTF(buf, sizeof(buf), "Target CPU Temp        : %d C", fan_policy_.target_cpu_c);
    rows[2] = buf;
    C360_SNPRINTF(buf, sizeof(buf), "Target GPU Temp        : %d C", fan_policy_.target_gpu_c);
    rows[3] = buf;
    C360_SNPRINTF(buf, sizeof(buf), "Target eDRAM Temp      : %d C", fan_policy_.target_edram_c);
    rows[4] = buf;
    if (ftp_running_) {
        C360_SNPRINTF(buf, sizeof(buf), "Built-in FTP Server    : RUNNING  (ftp://%s:%d, user %s)",
                      telemetry_.ip_address.c_str(), ftp_port_, ftp_user_.c_str());
    } else if (!network_online_) {
        C360_SNPRINTF(buf, sizeof(buf), "Built-in FTP Server    : WAITING FOR ETHERNET / WI-FI");
    } else if (!ftp_error_.empty()) {
        C360_SNPRINTF(buf, sizeof(buf), "Built-in FTP Server    : STOPPED (%s) - [A] Retry", ftp_error_.c_str());
    } else {
        C360_SNPRINTF(buf, sizeof(buf), "Built-in FTP Server    : STOPPED  (press A to start on port %d)", ftp_port_);
    }
    rows[5] = buf;

    for (int i = 0; i < 6; ++i) {
        float iy = my + 176.0f + i * 50.0f;
        bool sel = (i == hw_menu_index_);
        DrawRect(mx + 24.0f, iy, mw - 48.0f, 42.0f, sel ? kColAccentSoft : kColBgElevated);
        if (sel) DrawRect(mx + 24.0f, iy, 4.0f, 42.0f, kColAccent);
        DrawTextFitted(mx + 40.0f, iy + 13.0f, rows[i], mw - 84.0f, 1.44f, sel ? kColTextPrimary : kColTextMuted);
    }

    DrawTextFitted(mx + 26.0f, my + mh - 36.0f,
                   "[Left/Right] Adjust Value   [A] Toggle   [B] Close (settings auto-saved)",
                   mw - 52.0f, 1.32f, kColTextMuted);
}

void DashboardUI::RenderLaunchIniEditor() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    float mx, my, mw, mh;
    ComputeModalBox(980.0f, 594.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    if (!launch_ini_) return;
    LiveSafetyReport lsr = launch_ini_->EvaluateLiveSafety();
    float badge_w = DrawPillRightAligned(mx + mw - 24.0f, my + 18.0f, lsr.badge_text, 240.0f, 1.32f,
                                         lsr.is_safe ? 0xFF193524 : 0xFF4A1515,
                                         lsr.is_safe ? kColXboxGreen : kColDanger);
    DrawTextFitted(mx + 26.0f, my + 18.0f, "DashLaunch (launch.ini) & Live Anti-Ban Editor",
                   mw - badge_w - 64.0f, 1.9f, kColTextPrimary);

    DrawTextFitted(mx + 26.0f, my + 52.0f,
                   lsr.summary + "  (" + launch_ini_->SourcePath() + ")",
                   mw - 52.0f, 1.3f, lsr.is_safe ? kColXboxGreen : kColDanger);

    std::string rows[15];
    rows[0]  = "Default Boot     : " + launch_ini_->DefaultBootPath();
    std::string p1 = launch_ini_->GetPlugin(1);
    rows[1]  = "plugin1          : " + (p1.empty() ? std::string("(none - press A for hidmouse.xex)") : p1);
    rows[2]  = std::string("liveblock        : ") + (launch_ini_->LiveBlock()   ? "true  (Anti-Ban ON)" : "FALSE (BAN RISK!)");
    rows[3]  = std::string("livestrong       : ") + (launch_ini_->LiveStrong()  ? "true  (Blocks Online Covers/LiNK!)" : "false (Recommended - Covers & LiNK ON)");
    rows[4]  = std::string("noupdater        : ") + (launch_ini_->NoUpdater()   ? "true  (Updates Blocked)" : "FALSE (BRICK/UPDATE RISK!)");
    rows[5]  = std::string("xhttp            : ") + (launch_ini_->XHttp()       ? "true  (Allows XboxUnity/Homebrew HTTP)" : "false");
    rows[6]  = std::string("contpatch        : ") + (launch_ini_->ContPatch()   ? "true  (DLC & Content Patch)" : "false");
    rows[7]  = std::string("xblapatch        : ") + (launch_ini_->XblaPatch()   ? "true  (XBLA Full-Game Unlock)" : "false");
    rows[8]  = std::string("licpatch         : ") + (launch_ini_->LicPatch()    ? "true  (License Patch)" : "false");
    rows[9]  = std::string("fakelive         : ") + (launch_ini_->FakeLive()    ? "true  (Simulated Offline Live Profile)" : "false");
    rows[10] = std::string("pingpatch        : ") + (launch_ini_->PingPatch()   ? "true  (LiNK / XLink Kai >30ms)" : "false");
    rows[11] = std::string("autoswap         : ") + (launch_ini_->AutoSwap()    ? "true  (Multi-Disc Auto-Swap)" : "false");
    rows[12] = std::string("signnotice       : ") + (launch_ini_->SignNotice()  ? "true  (Suppress Live Sign-In Nags)" : "false");
    rows[13] = std::string("fatalreboot      : ") + (launch_ini_->FatalReboot() ? "true  (Auto-Reboot to Dash on Crash)" : "false");
    rows[14] = "Save launch.ini Now (backs up existing launch.ini -> launch.ini.bak)";

    const int visible = 10;
    int start = (launch_ini_index_ >= visible) ? (launch_ini_index_ - visible + 1) : 0;
    for (int r = 0; r < visible && (start + r) < 15; ++r) {
        int i = start + r;
        float iy = my + 84.0f + r * 43.0f;
        bool sel = (i == launch_ini_index_);
        bool is_danger = (i == 2 && !launch_ini_->LiveBlock()) ||
                         (i == 4 && !launch_ini_->NoUpdater());
        u32 bg = sel ? (i == 14 ? kColXboxGreen : (is_danger ? 0xFF5A1D1D : kColAccentSoft)) : kColBgElevated;
        u32 fg = sel ? (i == 14 ? kColBgPrimary : kColTextPrimary) : (is_danger ? kColDanger : kColTextMuted);
        DrawRect(mx + 24.0f, iy, mw - 48.0f, 38.0f, bg);
        if (sel && i != 14) DrawRect(mx + 24.0f, iy, 4.0f, 38.0f, is_danger ? kColDanger : kColAccent);
        DrawTextFitted(mx + 40.0f, iy + 11.0f, rows[i], mw - 88.0f, 1.4f, fg);
    }

    DrawTextFitted(mx + 26.0f, my + mh - 36.0f,
                   "[A / Left / Right] Toggle   [Y] Harden Anti-Ban Defaults & Save   [B] Close",
                   mw - 52.0f, 1.32f, kColTextMuted);
}

void DashboardUI::RenderConsoleFilters(const LibraryDb& db) {
    (void)db;
    // Aurora-style interactive Per-Console Checkboxes & Sort Filter Drawer
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, 0xA806090Fu);

    float mx, my, mw, mh;
    ComputeModalBox(780.0f, 568.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    char cnt_buf[64];
    C360_SNPRINTF(cnt_buf, sizeof(cnt_buf), "Showing %u title(s)",
                  static_cast<unsigned int>(filtered_indices_.size()));
    float cw = DrawPillRightAligned(mx + mw - 24.0f, my + 20.0f, cnt_buf, 220.0f, 1.38f, kColAccentSoft, kColAccent);
    DrawTextFitted(mx + 28.0f, my + 22.0f, "Filter Games by Console", mw - cw - 64.0f, 2.0f, kColTextPrimary);

    // Quick toggle chips row (Favorites, Recent, Sort) strictly fitted inside mw - 56
    const float chip_avail = (mw - 56.0f - 24.0f) / 3.0f;
    float qx = mx + 28.0f;
    std::string fav_chip = std::string(filter_favorites_only_ ? "[X] Favorites" : "[ ] Favorites") + " (LT)";
    DrawPillFitted(qx, my + 64.0f, fav_chip, chip_avail, 1.28f,
                   filter_favorites_only_ ? kColAccentSoft : kColBgElevated,
                   filter_favorites_only_ ? kColWarning : kColTextMuted);
    qx += chip_avail + 12.0f;

    std::string rec_chip = std::string(filter_recent_only_ ? "[X] Recent" : "[ ] Recent") + " (RT)";
    DrawPillFitted(qx, my + 64.0f, rec_chip, chip_avail, 1.28f,
                   filter_recent_only_ ? kColAccentSoft : kColBgElevated,
                   filter_recent_only_ ? kColAccent : kColTextMuted);
    qx += chip_avail + 12.0f;

    std::string sort_chip = "Sort: " + sort_mode_ + " (LB/RB)";
    DrawPillFitted(qx, my + 64.0f, sort_chip, chip_avail, 1.28f, kColBgElevated, kColTextPrimary);

    DrawRect(mx + 24.0f, my + 104.0f, mw - 48.0f, 1.0f, kColBorder);

    // Scrollable Per-Console Checkbox List
    int total = static_cast<int>(console_options_.size());
    if (total == 0) {
        DrawTextCenteredFitted(mx + mw * 0.5f, my + 270.0f, "No consoles scanned yet.", mw - 80.0f, 1.75f, kColTextMuted);
    } else {
        const int visible = 8;
        int start = (filter_drawer_index_ >= visible) ? (filter_drawer_index_ - visible + 1) : 0;
        for (int row = 0; row < visible && (start + row) < total; ++row) {
            int idx = start + row;
            const ConsoleFilterOption& opt = console_options_[static_cast<size_t>(idx)];
            bool checked = enabled_consoles_.empty() ||
                           (enabled_consoles_.find(opt.key) != enabled_consoles_.end());
            bool sel = (idx == filter_drawer_index_);
            float iy = my + 118.0f + row * 48.0f;
            u32 con_ac = ConsoleAccentColorByKey(opt.key);

            DrawRect(mx + 26.0f, iy, mw - 52.0f, 40.0f, sel ? kColAccentSoft : kColBgElevated);
            if (sel) DrawRect(mx + 26.0f, iy, 5.0f, 40.0f, con_ac);

            // Crisp pixel checkbox square
            float bx = mx + 44.0f, by = iy + 9.0f;
            DrawRect(bx, by, 22.0f, 22.0f, checked ? con_ac : kColBgPrimary);
            DrawRectOutline(bx, by, 22.0f, 22.0f, 2.0f, checked ? con_ac : kColBorder);
            if (checked) {
                DrawText(bx + 5.0f, by + 5.0f, "X", 1.5f, kColBgPrimary);
            }

            // Console color dot + full console name + count
            DrawTextFitted(mx + 80.0f, iy + 13.0f, opt.name, mw - 230.0f, 1.5f, checked ? kColTextPrimary : kColTextMuted);

            char nbuf[32];
            C360_SNPRINTF(nbuf, sizeof(nbuf), "%u game%s",
                          static_cast<unsigned int>(opt.count), opt.count == 1 ? "" : "s");
            float ns = 1.32f * ScreenTextFactor();
            float nw = BitmapFont::MeasureWidth(nbuf, ns);
            DrawText(mx + mw - 42.0f - nw, iy + 14.0f, nbuf, ns, checked ? con_ac : kColTextMuted);
        }
    }

    // Bottom hint strip inside drawer (strictly fitted!)
    DrawRect(mx + 24.0f, my + mh - 52.0f, mw - 48.0f, 34.0f, kColBgPrimary);
    DrawTextFitted(mx + 36.0f, my + mh - 40.0f,
                   "[A] Check/Uncheck   [X] Only This / All   [Y] Search   [Start] Reset   [B] Done",
                   mw - 72.0f, 1.22f, kColTextMuted);
}

void DashboardUI::RenderWelcomeGuide(const LibraryDb& db, const std::vector<MountedDriveInfo>& drives) {
    (void)db;
    (void)drives;
    // Clean, concise 4-Step Guided Tour (every line sized well inside the box so ZERO ellipses appear!)
    static const int kTotalSteps = 4;
    int step = welcome_step_;
    if (step < 0) step = 0;
    if (step >= kTotalSteps) step = kTotalSteps - 1;

    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, 0x8806090Fu);

    // Highlight the live dashboard region for each step
    if (step == 0) {
        DrawRectOutline(32.0f, 106.0f, 1216.0f, 556.0f, 4.0f, kColXboxGreen);
    } else if (step == 1) {
        DrawRectOutline(32.0f, 56.0f, 1216.0f, 46.0f, 4.0f, kColAccent);
    } else if (step == 2) {
        DrawRectOutline(750.0f, 4.0f, 500.0f, 52.0f, 4.0f, kColAccent);
    } else {
        DrawRectOutline(32.0f, 670.0f, 1216.0f, 48.0f, 4.0f, 0xFFA371F7u);
    }

    const float cw = 820.0f;
    const float ch = 326.0f;
    const float cx = (1280.0f - cw) * 0.5f;
    const float cy = (step == 1 || step == 2) ? 182.0f : 196.0f;

    DrawRect(cx, cy, cw, ch, kColBgSecondary);
    DrawRectOutline(cx, cy, cw, ch, 2.0f, kColXboxGreen);
    DrawRect(cx, cy, cw, 5.0f, kColXboxGreen);

    // Step indicator pill + progress dots
    char step_badge[32];
    C360_SNPRINTF(step_badge, sizeof(step_badge), "STEP %d OF %d", step + 1, kTotalSteps);
    DrawPill(cx + 28.0f, cy + 20.0f, step_badge, 1.3f, kColAccentSoft, kColAccent);

    for (int d = 0; d < kTotalSteps; ++d) {
        float dx = cx + cw - 126.0f + d * 24.0f;
        DrawRect(dx, cy + 26.0f, 16.0f, 8.0f, (d == step) ? kColXboxGreen : kColBgElevated);
    }

    const float tx = cx + 32.0f;
    const float max_w = cw - 64.0f;
    std::string title, line1, line2, line3, highlight;

    if (step == 0) {
        title = "Welcome to 360Central!";
        line1 = "Spin your 3D game boxes with D-Pad or Left Stick.";
        line2 = "Press [A] to play Xbox 360, OG Xbox, or Retro games.";
        line3 = "Press [X] on any game for Updates, DLC & Favorites.";
        highlight = "Retro ROMs boot straight into gameplay via Salvia 360.";
    } else if (step == 1) {
        title = "Console Filters & Quick Search";
        line1 = "Tap [LB] or [RB] to hop between individual consoles.";
        line2 = "Press [Y] to check any mix of systems or search.";
        line3 = "Use [LT] / [RT] to jump A-Z across your library.";
        highlight = "Xbox 360, N64, SNES, PS1 & more each get their own filter.";
    } else if (step == 2) {
        title = "Auto Covers, Built-In FTP & PC Link";
        line1 = "Connect Ethernet or Wi-Fi for automatic cover art.";
        line2 = "Built-in FTP auto-starts online for PC game transfers.";
        line3 = "Stream Xbox audio to PC Bluetooth or use a PC pad.";
        highlight = network_online_
            ? ("Online now (" + telemetry_.ip_address + ") - Covers & FTP ready.")
            : "Plug in Ethernet or Wi-Fi anytime to auto-connect.";
    } else {
        title = "Where to Find More";
        line1 = "Press [Start] for Layouts, Themes, FTP & Fan stats.";
        line2 = "[Start] -> Audio, Video & PC: Streaming & PC pairing.";
        line3 = "[Start] -> System & Network: File Manager & launch.ini.";
        highlight = "Replay this guide anytime in [Start] -> View & Filters.";
    }

    DrawText(tx, cy + 62.0f, BitmapFont::Truncate(title, max_w, 1.85f), 1.85f, kColTextPrimary);
    DrawText(tx, cy + 108.0f, BitmapFont::Truncate(line1, max_w, 1.38f), 1.38f, 0xFFC9D1D9);
    DrawText(tx, cy + 138.0f, BitmapFont::Truncate(line2, max_w, 1.38f), 1.38f, 0xFFC9D1D9);
    DrawText(tx, cy + 168.0f, BitmapFont::Truncate(line3, max_w, 1.38f), 1.38f, 0xFFC9D1D9);

    // Highlight callout box
    DrawRect(tx, cy + 206.0f, max_w, 38.0f, kColBgPrimary);
    DrawRect(tx, cy + 206.0f, 4.0f, 38.0f, kColXboxGreen);
    DrawText(tx + 14.0f, cy + 218.0f, BitmapFont::Truncate(highlight, max_w - 28.0f, 1.32f), 1.32f, kColXboxGreen);

    // Navigation buttons at bottom of tour card
    const float by = cy + ch - 56.0f;
    if (step > 0) {
        DrawRect(tx, by, 140.0f, 38.0f, kColBgElevated);
        DrawTextCentered(tx + 70.0f, by + 12.0f, "[LB] Back", 1.35f, kColTextPrimary);
    }
    DrawRect(tx + 156.0f, by, 150.0f, 38.0f, kColBgElevated);
    DrawTextCentered(tx + 231.0f, by + 12.0f, "[B] Skip Tour", 1.35f, kColTextMuted);

    const float next_w = 220.0f;
    DrawRect(cx + cw - 32.0f - next_w, by, next_w, 38.0f, kColXboxGreen);
    DrawTextCentered(cx + cw - 32.0f - next_w * 0.5f, by + 12.0f,
                     (step + 1 < kTotalSteps) ? "[A] Next" : "[A] Start Playing!",
                     1.42f, kColBgPrimary);
}

void DashboardUI::RenderThemePicker() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    float mx, my, mw, mh;
    ComputeModalBox(680.0f, 480.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);
    DrawTextFitted(mx + 24.0f, my + 20.0f, "Themes & Layouts (Live Preview)", mw - 48.0f, 1.95f, kColTextPrimary);
    DrawTextFitted(mx + 24.0f, my + 50.0f, "Apps/360Central/themes/*.json   |   [A] Apply   [B] Cancel", mw - 48.0f, 1.28f, kColTextMuted);

    if (!theme_mgr_) return;
    const std::vector<ThemeDefinition>& list = theme_mgr_->Themes();
    const int kVisThemes = 8;
    int t_start = 0;
    if (theme_pick_index_ >= kVisThemes) t_start = theme_pick_index_ - kVisThemes + 1;
    for (int row = 0; row < kVisThemes && (t_start + row) < static_cast<int>(list.size()); ++row) {
        size_t i = static_cast<size_t>(t_start + row);
        float iy = my + 86.0f + static_cast<float>(row) * 46.0f;
        bool sel = (static_cast<int>(i) == theme_pick_index_);
        DrawRect(mx + 20.0f, iy, mw - 40.0f, 40.0f, sel ? kColAccentSoft : kColBgElevated);
        if (sel) DrawRect(mx + 20.0f, iy, 4.0f, 40.0f, kColAccent);
        DrawRect(mx + 34.0f, iy + 10.0f, 20.0f, 20.0f, list[i].col_accent);
        DrawRect(mx + 58.0f, iy + 10.0f, 20.0f, 20.0f, list[i].col_bg_primary);
        std::string line = list[i].name + "   [" + list[i].default_layout + "]";
        DrawTextFitted(mx + 90.0f, iy + 13.0f, line, mw - 120.0f, 1.48f, sel ? kColTextPrimary : kColTextMuted);
    }
}

void DashboardUI::RenderTitleUpdatesDlc() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    float mx, my, mw, mh;
    ComputeModalBox(1000.0f, 568.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    char hdr[160];
    C360_SNPRINTF(hdr, sizeof(hdr), "Title Updates & DLC - %s (%08X / %08X)",
                  tu_title_.c_str(), tu_title_id_, tu_media_id_);
    DrawTextFitted(mx + 24.0f, my + 18.0f, hdr, mw - 48.0f, 1.82f, kColTextPrimary);

    const char* sec_labels[3] = {
        "Installed TUs (000B0000)",
        "XboxUnity Online TUs",
        "Installed DLC (00000002)"
    };
    const float tab_gap = 12.0f;
    const float tab_w = (mw - 48.0f - tab_gap * 2.0f) / 3.0f;
    for (int s = 0; s < 3; ++s) {
        float sx = mx + 24.0f + s * (tab_w + tab_gap);
        bool active = (s == tu_dlc_section_);
        DrawRect(sx, my + 56.0f, tab_w, 36.0f, active ? kColAccentSoft : kColBgElevated);
        if (active) DrawRect(sx, my + 89.0f, tab_w, 3.0f, kColAccent);
        DrawTextCenteredFitted(sx + tab_w * 0.5f, my + 67.0f, sec_labels[s], tab_w - 16.0f, 1.38f, active ? kColTextPrimary : kColTextMuted);
    }

    const float list_y = my + 106.0f;
    const int kVisTuRows = 9;
    int tu_start = (tu_dlc_index_ >= kVisTuRows) ? (tu_dlc_index_ - kVisTuRows + 1) : 0;
    if (tu_dlc_section_ == 0) {
        if (tu_installed_.empty()) {
            DrawTextCenteredFitted(mx + mw * 0.5f, list_y + 140.0f, "No installed Title Updates found. Press [X] to query XboxUnity.", mw - 64.0f, 1.52f, kColTextMuted);
        } else {
            for (int row = 0; row < kVisTuRows && (tu_start + row) < static_cast<int>(tu_installed_.size()); ++row) {
                size_t i = static_cast<size_t>(tu_start + row);
                const InstalledTitleUpdate& tu = tu_installed_[i];
                float ry = list_y + static_cast<float>(row) * 42.0f;
                bool sel = (static_cast<int>(i) == tu_dlc_index_);
                DrawRect(mx + 24.0f, ry, mw - 48.0f, 36.0f, sel ? kColAccentSoft : kColBgElevated);
                DrawPillFitted(mx + 34.0f, ry + 6.0f, tu.enabled ? "ACTIVE" : "OFF", 80.0f, 1.2f,
                               kColBgPrimary, tu.enabled ? kColXboxGreen : kColWarning);
                std::string label = tu.display_name + " (" + tu.filename + ")  " + FormatSizeHuman(tu.size_bytes);
                DrawTextFitted(mx + 122.0f, ry + 11.0f, label, mw - 160.0f, 1.4f, sel ? kColTextPrimary : kColTextMuted);
            }
        }
    } else if (tu_dlc_section_ == 1) {
        if (tu_remote_.empty()) {
            DrawTextCenteredFitted(mx + mw * 0.5f, list_y + 140.0f, "Press [X] to fetch available Title Updates from XboxUnity.", mw - 64.0f, 1.52f, kColTextMuted);
        } else {
            for (int row = 0; row < kVisTuRows && (tu_start + row) < static_cast<int>(tu_remote_.size()); ++row) {
                size_t i = static_cast<size_t>(tu_start + row);
                const RemoteTitleUpdate& rtu = tu_remote_[i];
                float ry = list_y + static_cast<float>(row) * 42.0f;
                bool sel = (static_cast<int>(i) == tu_dlc_index_);
                DrawRect(mx + 24.0f, ry, mw - 48.0f, 36.0f, sel ? kColAccentSoft : kColBgElevated);
                DrawPillFitted(mx + 34.0f, ry + 6.0f, rtu.media_id_match ? "MATCH" : "OTHER", 80.0f, 1.2f,
                               kColBgPrimary, rtu.media_id_match ? kColXboxGreen : kColTextMuted);
                std::string label = rtu.display_name + "  v" + rtu.version + "  " + FormatSizeHuman(rtu.size_bytes);
                DrawTextFitted(mx + 122.0f, ry + 11.0f, label, mw - 160.0f, 1.4f, sel ? kColTextPrimary : kColTextMuted);
            }
        }
    } else {
        if (dlc_installed_.empty()) {
            DrawTextCenteredFitted(mx + mw * 0.5f, list_y + 140.0f, "No installed DLC packages found in 00000002.", mw - 64.0f, 1.52f, kColTextMuted);
        } else {
            for (int row = 0; row < kVisTuRows && (tu_start + row) < static_cast<int>(dlc_installed_.size()); ++row) {
                size_t i = static_cast<size_t>(tu_start + row);
                const InstalledDlcItem& dlc = dlc_installed_[i];
                float ry = list_y + static_cast<float>(row) * 42.0f;
                bool sel = (static_cast<int>(i) == tu_dlc_index_);
                DrawRect(mx + 24.0f, ry, mw - 48.0f, 36.0f, sel ? kColAccentSoft : kColBgElevated);
                std::string label = dlc.display_name + "   (" + FormatSizeHuman(dlc.size_bytes) + ")";
                DrawTextFitted(mx + 36.0f, ry + 11.0f, label, mw - 72.0f, 1.42f, sel ? kColTextPrimary : kColTextMuted);
            }
        }
    }

    if (!tu_status_note_.empty()) {
        DrawTextFitted(mx + 24.0f, my + mh - 68.0f, tu_status_note_, mw - 48.0f, 1.32f, kColXboxGreen);
    }
    DrawTextFitted(mx + 24.0f, my + mh - 38.0f,
                   "[LB/RB] Switch Tab   [X] Query XboxUnity   [A] Toggle / Download & Install   [B] Back",
                   mw - 48.0f, 1.32f, kColTextMuted);
}

void DashboardUI::RenderCompanionOverlay() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    float mx, my, mw, mh;
    ComputeModalBox(1020.0f, 576.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    std::string state_badge = companion_status_.connected
        ? (companion_status_.badge_text.empty() ? std::string("PC Connected") : companion_status_.badge_text)
        : "Not Connected";
    float bw = DrawPillRightAligned(mx + mw - 24.0f, my + 18.0f, state_badge, 280.0f, 1.38f,
                                    companion_status_.connected ? 0xFF193524 : kColBgElevated,
                                    companion_status_.connected ? kColXboxGreen : kColWarning);
    DrawTextFitted(mx + 26.0f, my + 18.0f, "Windows & macOS PC Companion Bridge", mw - bw - 64.0f, 1.95f, kColTextPrimary);

    // Paired host status box
    DrawRect(mx + 24.0f, my + 62.0f, mw - 48.0f, 82.0f, kColBgPrimary);
    char info[256];
    if (companion_status_.connected) {
        C360_SNPRINTF(
            info, sizeof(info),
            "Host: %s (%s)  |  %s:%d  |  AI: %s (%s)",
            companion_status_.host_name.c_str(),
            companion_status_.os_name.c_str(),
            companion_configured_host_.c_str(),
            companion_configured_port_,
            companion_status_.ai_enabled ? "Ready" : "Off",
            companion_status_.ai_model.empty() ? "none" : companion_status_.ai_model.c_str()
        );
        DrawTextFitted(mx + 38.0f, my + 74.0f, info, mw - 76.0f, 1.42f, kColXboxGreen);
    } else {
        C360_SNPRINTF(
            info, sizeof(info),
            "Configured Host: %s:%d  (Enable Companion Server on PC & press [X] to scan LAN)",
            companion_configured_host_.empty() ? "(none)" : companion_configured_host_.c_str(),
            companion_configured_port_
        );
        DrawTextFitted(mx + 38.0f, my + 74.0f, info, mw - 76.0f, 1.35f, kColTextMuted);
    }

    char wline[160];
    C360_SNPRINTF(
        wline, sizeof(wline),
        "Offline PC Wishlist: %d queued item(s)  |  Press [LB] to Sync & Start on PC",
        wishlist_count_
    );
    DrawTextFitted(mx + 38.0f, my + 108.0f, wline, mw - 76.0f, 1.36f, wishlist_count_ > 0 ? kColWarning : kColTextMuted);

    // Discovered LAN hosts list
    DrawTextFitted(mx + 26.0f, my + 160.0f, "Discovered 360Central PC/Mac Hosts on LAN (UDP 36000):", mw - 52.0f, 1.5f, kColTextPrimary);
    const float list_y = my + 194.0f;
    if (discovered_hosts_.empty()) {
        DrawRect(mx + 24.0f, list_y, mw - 48.0f, 250.0f, kColBgPrimary);
        DrawTextCenteredFitted(mx + mw * 0.5f, list_y + 92.0f,
                               "No LAN hosts scanned yet. Press [X] to Auto-Discover or [Y] for Manual IP.",
                               mw - 84.0f, 1.48f, kColTextMuted);
        DrawTextCenteredFitted(mx + mw * 0.5f, list_y + 128.0f,
                               "Then press [A] and enter the 6-digit PIN shown in 360Central on your PC/Mac.",
                               mw - 84.0f, 1.34f, kColAccent);
    } else {
        const int kVisHosts = 6;
        int h_start = (companion_host_index_ >= kVisHosts) ? (companion_host_index_ - kVisHosts + 1) : 0;
        for (int row = 0; row < kVisHosts && (h_start + row) < static_cast<int>(discovered_hosts_.size()); ++row) {
            size_t i = static_cast<size_t>(h_start + row);
            const DiscoveredCompanionHost& h = discovered_hosts_[i];
            float ry = list_y + static_cast<float>(row) * 44.0f;
            bool sel = (static_cast<int>(i) == companion_host_index_);
            DrawRect(mx + 24.0f, ry, mw - 48.0f, 38.0f, sel ? kColAccentSoft : kColBgElevated);
            if (sel) DrawRect(mx + 24.0f, ry, 4.0f, 38.0f, kColAccent);
            DrawPillFitted(mx + 36.0f, ry + 7.0f, h.os_name.empty() ? "PC" : h.os_name, 102.0f, 1.22f, kColBgPrimary, kColXboxGreen);
            char hline[200];
            C360_SNPRINTF(hline, sizeof(hline), "%s   (%s:%d)   AI: %s",
                          h.name.c_str(), h.host_ip.c_str(), h.http_port,
                          h.ai_enabled ? h.ai_model.c_str() : "Off");
            DrawTextFitted(mx + 148.0f, ry + 11.0f, hline, mw - 188.0f, 1.42f, sel ? kColTextPrimary : kColTextMuted);
        }
    }

    if (!companion_note_.empty()) {
        DrawTextFitted(mx + 26.0f, my + mh - 70.0f, companion_note_, mw - 52.0f, 1.35f, kColAccent);
    }
    DrawTextFitted(mx + 26.0f, my + mh - 36.0f,
                   "[X] Scan LAN   [Y] Manual IP   [A] Pair 6-Digit PIN   [LB] Sync Wishlist   [Start] Unpair   [B] Close",
                   mw - 52.0f, 1.28f, kColTextMuted);
}

void DashboardUI::RenderDiscoverOverlay() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    float mx, my, mw, mh;
    ComputeModalBox(1100.0f, 594.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    std::string sys_pill = std::string("Console [LB/RB]: ") + kDiscoverConsoleLabels[discover_console_idx_];
    float sw = DrawPillRightAligned(mx + mw - 24.0f, my + 16.0f, sys_pill, 310.0f, 1.32f, kColAccentSoft, kColAccent);

    std::string mode_lbl = (discover_view_level_ == 0) ? "Search"
        : (discover_view_level_ == 1 ? ("Files: " + discover_active_id_)
                                     : ("ZIP Pack: " + discover_active_archive_));
    DrawTextFitted(mx + 24.0f, my + 16.0f, "Discover (Internet Archive) - " + mode_lbl,
                   mw - sw - 64.0f, 1.82f, kColTextPrimary);

    float pw = DrawPillRightAligned(mx + mw - 24.0f, my + 48.0f,
                                    companion_status_.connected ? "PC Companion Ready" : "PC Offline (Heavy Files Gated)",
                                    320.0f, 1.22f,
                                    companion_status_.connected ? 0xFF193524 : 0xFF3A2D12,
                                    companion_status_.connected ? kColXboxGreen : kColWarning);
    std::string qline = "Query: " + (discover_query_.empty() ? std::string("(Press [Y] to search)") : discover_query_);
    DrawTextFitted(mx + 24.0f, my + 52.0f, qline, mw - pw - 64.0f, 1.38f, kColTextMuted);

    const float list_y = my + 88.0f;
    if (discover_items_.empty()) {
        DrawRect(mx + 24.0f, list_y, mw - 48.0f, 410.0f, kColBgPrimary);
        DrawTextCenteredFitted(mx + mw * 0.5f, list_y + 165.0f,
                               "Press [Y] to search Internet Archive titles, ROM packs & ISOs.",
                               mw - 84.0f, 1.6f, kColTextMuted);
        DrawTextCenteredFitted(mx + mw * 0.5f, list_y + 205.0f,
                               "Heavy ISOs, .7z/.rar & >= 150 MB files use your PC Companion (or Save to Wishlist).",
                               mw - 84.0f, 1.32f, kColAccent);
    } else {
        const int visible = 10;
        int start = (discover_item_index_ >= visible) ? (discover_item_index_ - visible + 1) : 0;
        for (int r = 0; r < visible && (start + r) < static_cast<int>(discover_items_.size()); ++r) {
            int idx = start + r;
            const CompanionDiscoverItem& it = discover_items_[static_cast<size_t>(idx)];
            float ry = list_y + static_cast<float>(r) * 41.0f;
            bool sel = (idx == discover_item_index_);
            DrawRect(mx + 24.0f, ry, mw - 48.0f, 36.0f, sel ? kColAccentSoft : kColBgElevated);
            if (sel) DrawRect(mx + 24.0f, ry, 4.0f, 36.0f, kColAccent);

            std::string badge = it.is_archive_pack ? "ZIP PACK"
                : (it.is_file_entry ? (it.size_bytes >= kStandaloneMaxBytes ? "PC REQ" : "FILE") : "ITEM");
            u32 bcol = it.is_archive_pack ? kColAccent
                : ((it.size_bytes >= kStandaloneMaxBytes && !companion_status_.connected) ? kColWarning : kColXboxGreen);
            DrawPillFitted(mx + 34.0f, ry + 6.0f, badge, 90.0f, 1.15f, kColBgPrimary, bcol);

            std::string name = !it.filename.empty() ? it.filename : it.title;
            DrawTextFitted(mx + 132.0f, ry + 11.0f, name, mw - 310.0f, 1.4f, sel ? kColTextPrimary : kColTextMuted);
            if (it.size_bytes > 0) {
                DrawTextFitted(mx + mw - 155.0f, ry + 11.0f, FormatSizeHuman(it.size_bytes), 125.0f, 1.3f, kColTextMuted);
            }
        }
    }

    if (!discover_note_.empty()) {
        DrawTextFitted(mx + 24.0f, my + mh - 68.0f, discover_note_, mw - 48.0f, 1.32f, kColXboxGreen);
    }
    DrawTextFitted(mx + 24.0f, my + mh - 36.0f,
                   "[Y] Search   [LB/RB] Console   [A] Open / Browse Pack / Download   [X] Queue/Wishlist   [B] Back",
                   mw - 48.0f, 1.28f, kColTextMuted);

    // Heavy-File Gate modal overlay when a heavy ISO / .7z / >= 150 MB file is selected without a PC Companion
    if (discover_gate_active_) {
        float gx, gy, gw, gh;
        ComputeModalBox(860.0f, 300.0f, gx, gy, gw, gh);
        DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, 0xBB06090F);
        DrawRect(gx, gy, gw, gh, kColBgSecondary);
        DrawRectOutline(gx, gy, gw, gh, 3.0f, kColWarning);
        DrawTextFitted(gx + 26.0f, gy + 22.0f, "Windows / macOS PC Companion Required", gw - 52.0f, 1.95f, kColWarning);
        DrawTextFitted(gx + 26.0f, gy + 66.0f,
                       discover_gate_item_.filename + " (" + FormatSizeHuman(discover_gate_item_.size_bytes) + ")",
                       gw - 52.0f, 1.48f, kColTextPrimary);
        DrawTextFitted(gx + 26.0f, gy + 106.0f, discover_gate_decision_.reason, gw - 52.0f, 1.35f, kColTextMuted);
        DrawTextFitted(gx + 26.0f, gy + 144.0f,
                       "Save to PC Wishlist so 360Central on PC/Mac downloads, converts & pushes it automatically.",
                       gw - 52.0f, 1.32f, kColAccent);

        const float g_gap = 16.0f;
        const float gb1 = (gw - 52.0f - g_gap * 2.0f) * 0.36f;
        const float gb2 = gb1;
        const float gb3 = (gw - 52.0f - g_gap * 2.0f) - gb1 - gb2;
        DrawRect(gx + 26.0f, gy + gh - 74.0f, gb1, 44.0f, kColXboxGreen);
        DrawTextCenteredFitted(gx + 26.0f + gb1 * 0.5f, gy + gh - 58.0f, "[A] Save to PC Wishlist", gb1 - 14.0f, 1.45f, kColBgPrimary);
        DrawRect(gx + 26.0f + gb1 + g_gap, gy + gh - 74.0f, gb2, 44.0f, kColAccent);
        DrawTextCenteredFitted(gx + 26.0f + gb1 + g_gap + gb2 * 0.5f, gy + gh - 58.0f, "[X] Pair PC Companion", gb2 - 14.0f, 1.45f, kColBgPrimary);
        DrawRect(gx + 26.0f + gb1 + gb2 + g_gap * 2.0f, gy + gh - 74.0f, gb3, 44.0f, kColBgElevated);
        DrawTextCenteredFitted(gx + 26.0f + gb1 + gb2 + g_gap * 2.0f + gb3 * 0.5f, gy + gh - 58.0f, "[B] Cancel", gb3 - 14.0f, 1.45f, kColTextPrimary);
    }
}

void DashboardUI::RenderQueueOverlay() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    float mx, my, mw, mh;
    ComputeModalBox(1040.0f, 576.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    float bw = DrawPillRightAligned(mx + mw - 24.0f, my + 18.0f,
                                    queue_snap_.paused ? "QUEUE PAUSED" : "QUEUE ACTIVE",
                                    210.0f, 1.38f,
                                    queue_snap_.paused ? 0xFF3A2D12 : 0xFF193524,
                                    queue_snap_.paused ? kColWarning : kColXboxGreen);
    DrawTextFitted(mx + 26.0f, my + 18.0f, "Live PC Download, Conversion & FTP Queue", mw - bw - 64.0f, 1.95f, kColTextPrimary);

    char summary[160];
    C360_SNPRINTF(
        summary, sizeof(summary),
        "Active: %d   |   Queued: %d   |   Completed: %d   |   Errors: %d   |   Offline Wishlist: %d",
        queue_snap_.active_count, queue_snap_.queued_count,
        queue_snap_.completed_count, queue_snap_.error_count, wishlist_count_
    );
    DrawTextFitted(mx + 26.0f, my + 58.0f, summary, mw - 52.0f, 1.4f, kColTextMuted);

    const float list_y = my + 94.0f;
    if (queue_snap_.items.empty()) {
        DrawRect(mx + 24.0f, list_y, mw - 48.0f, 380.0f, kColBgPrimary);
        DrawTextCenteredFitted(mx + mw * 0.5f, list_y + 165.0f,
                               companion_status_.connected
                                   ? "PC Companion download queue is empty. Use Discover or AI Chat to enqueue titles!"
                                   : "Not connected to a Windows/macOS PC Companion. Pair via Quick Menu -> PC Companion.",
                               mw - 84.0f, 1.46f, kColTextMuted);
    } else {
        const int visible = 9;
        int start = (queue_item_index_ >= visible) ? (queue_item_index_ - visible + 1) : 0;
        for (int r = 0; r < visible && (start + r) < static_cast<int>(queue_snap_.items.size()); ++r) {
            int idx = start + r;
            const CompanionQueueItem& qi = queue_snap_.items[static_cast<size_t>(idx)];
            float ry = list_y + static_cast<float>(r) * 44.0f;
            bool sel = (idx == queue_item_index_);
            DrawRect(mx + 24.0f, ry, mw - 48.0f, 38.0f, sel ? kColAccentSoft : kColBgElevated);
            u32 scol = (qi.status == "done" || qi.status == "completed") ? kColXboxGreen
                : ((qi.status == "error" || qi.status == "failed") ? kColDanger : kColAccent);
            DrawPillFitted(mx + 34.0f, ry + 7.0f, qi.status.empty() ? "queued" : qi.status, 104.0f, 1.2f, kColBgPrimary, scol);
            DrawTextFitted(mx + 148.0f, ry + 11.0f, qi.display_name, mw - 510.0f, 1.4f, sel ? kColTextPrimary : kColTextMuted);
            std::string right_txt = qi.stage;
            if (qi.bytes_total > 0) {
                int pct = static_cast<int>((qi.bytes_done * 100ULL) / qi.bytes_total);
                char pbuf[64];
                C360_SNPRINTF(pbuf, sizeof(pbuf), " %d%% (%s)", pct, FormatSizeHuman(qi.bytes_total).c_str());
                right_txt += pbuf;
            }
            DrawTextFitted(mx + mw - 348.0f, ry + 11.0f, right_txt, 314.0f, 1.28f, scol);
        }
    }

    if (!queue_note_.empty()) {
        DrawTextFitted(mx + 26.0f, my + mh - 68.0f, queue_note_, mw - 52.0f, 1.32f, kColAccent);
    }
    DrawTextFitted(mx + 26.0f, my + mh - 36.0f,
                   "[A] Pause / Resume Queue   [X] Refresh Queue   [B] Close",
                   mw - 52.0f, 1.35f, kColTextMuted);
}

void DashboardUI::RenderAiChatOverlay() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    float mx, my, mw, mh;
    ComputeModalBox(1080.0f, 594.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    std::string ai_badge = !companion_status_.connected
        ? "PC Offline"
        : (companion_status_.ai_enabled ? ("AI: " + companion_status_.ai_model) : "AI Disabled on PC");
    float bw = DrawPillRightAligned(mx + mw - 24.0f, my + 18.0f, ai_badge, 290.0f, 1.32f,
                                    (companion_status_.connected && companion_status_.ai_enabled) ? 0xFF193524 : 0xFF3A2D12,
                                    (companion_status_.connected && companion_status_.ai_enabled) ? kColXboxGreen : kColWarning);
    DrawTextFitted(mx + 26.0f, my + 18.0f, "360Central AI Chat Assistant (PC Companion)", mw - bw - 64.0f, 1.95f, kColTextPrimary);

    // Left column: Controller quick presets
    const float left_w = (mw - 74.0f) * 0.44f;
    DrawTextFitted(mx + 26.0f, my + 64.0f, "Quick Presets ([A] Run, [Y] Custom Prompt):", left_w, 1.38f, kColTextPrimary);
    for (int i = 0; i < kAiPresetCount; ++i) {
        float ry = my + 96.0f + i * 48.0f;
        bool sel = (i == ai_preset_index_);
        DrawRect(mx + 24.0f, ry, left_w, 40.0f, sel ? kColAccentSoft : kColBgElevated);
        if (sel) DrawRect(mx + 24.0f, ry, 4.0f, 40.0f, kColAccent);
        DrawTextFitted(mx + 38.0f, ry + 13.0f, kAiQuickPresets[i], left_w - 28.0f, 1.38f, sel ? kColTextPrimary : kColTextMuted);
    }

    // Right column: Live AI progress & TV-readable wrapped reply
    const float rx = mx + 24.0f + left_w + 22.0f, ry = my + 64.0f, rw = mw - (rx - mx) - 24.0f, rh = mh - 138.0f;
    DrawRect(rx, ry, rw, rh, kColBgPrimary);
    DrawRectOutline(rx, ry, rw, rh, 1.5f, kColBorder);

    std::string st_hdr = "Status: " + (ai_run_state_.status.empty() ? std::string("Idle") : ai_run_state_.status);
    if (!ai_run_state_.stage.empty()) st_hdr += "  -  " + ai_run_state_.stage;
    DrawTextFitted(rx + 16.0f, ry + 14.0f, st_hdr, rw - 32.0f, 1.4f,
                   ai_run_state_.status == "error" ? kColDanger : (ai_run_state_.status == "completed" ? kColXboxGreen : kColAccent));

    if (!ai_last_prompt_.empty()) {
        DrawTextFitted(rx + 16.0f, ry + 44.0f, "You: " + ai_last_prompt_, rw - 32.0f, 1.32f, kColTextMuted);
    }

    std::string body = !ai_run_state_.error.empty() ? ai_run_state_.error : ai_run_state_.reply;
    if (body.empty()) {
        body = companion_status_.connected
            ? "Select a preset on the left or press [Y] to type a custom prompt with the Xbox keyboard. Downloads discovered by AI automatically queue on your PC & push to your Xbox 360."
            : "Connect a Windows or macOS PC running 360Central (press [X]) to use the AI assistant on your TV.";
    }

    // Dynamic width-based word wrap strictly bounded by rw - 32
    float ty = ry + 80.0f;
    size_t pos = 0;
    const float line_scale = 1.36f * ScreenTextFactor();
    size_t max_chars = static_cast<size_t>((rw - 36.0f) / (8.0f * line_scale));
    if (max_chars < 18) max_chars = 18;
    for (int line_i = 0; line_i < 13 && pos < body.size(); ++line_i) {
        size_t nl = body.find('\n', pos);
        size_t take = (nl != std::string::npos && nl - pos <= max_chars) ? (nl - pos) : max_chars;
        if (pos + take < body.size() && (nl == std::string::npos || pos + take < nl)) {
            size_t sp = body.rfind(' ', pos + take);
            if (sp != std::string::npos && sp > pos) take = sp - pos;
        }
        std::string seg = body.substr(pos, take);
        DrawTextFitted(rx + 16.0f, ty, seg, rw - 32.0f, 1.36f, kColTextPrimary);
        ty += 25.0f;
        pos += take;
        while (pos < body.size() && (body[pos] == ' ' || body[pos] == '\n' || body[pos] == '\r')) ++pos;
    }

    if (ai_run_state_.download_batches > 0) {
        char bbuf[96];
        C360_SNPRINTF(bbuf, sizeof(bbuf), "AI started %d download batch(es) -> Check Download Queue", ai_run_state_.download_batches);
        DrawPillFitted(rx + 16.0f, ry + rh - 44.0f, bbuf, rw - 32.0f, 1.28f, 0xFF193524, kColXboxGreen);
    }

    DrawTextFitted(mx + 26.0f, my + mh - 36.0f,
                   companion_status_.connected
                       ? "[A] Run Selected Preset   [Y] Custom Prompt (OSK)   [B] Close"
                       : "[X] Pair Windows/macOS PC Companion   [B] Close",
                   mw - 52.0f, 1.35f, kColTextMuted);
}

void DashboardUI::RenderTrainersCheatsOverlay() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    float mx, my, mw, mh;
    ComputeModalBox(1000.0f, 576.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    std::string hdr = tc_is_xbox360_mode_
        ? ("Xbox 360 Trainers - " + tc_title_)
        : ("Salvia 360 Cheats (.cht) - " + tc_title_);
    DrawTextFitted(mx + 26.0f, my + 18.0f, hdr, mw - 52.0f, 1.85f, kColTextPrimary);

    const float list_y = my + 72.0f;
    if (tc_is_xbox360_mode_) {
        if (tc_trainers_.empty()) {
            DrawRect(mx + 24.0f, list_y, mw - 48.0f, 400.0f, kColBgPrimary);
            DrawTextCenteredFitted(mx + mw * 0.5f, list_y + 170.0f,
                                   "No Xbox 360 trainers found for this Title ID.", mw - 84.0f, 1.58f, kColTextMuted);
            DrawTextCenteredFitted(mx + mw * 0.5f, list_y + 206.0f,
                                   "Place trainer .xex files in Trainers/<TitleID>/ or Apps/360Central/trainers/.",
                                   mw - 84.0f, 1.32f, kColAccent);
        } else {
            const int visible = 9;
            int start = (tc_index_ >= visible) ? (tc_index_ - visible + 1) : 0;
            for (int r = 0; r < visible && (start + r) < static_cast<int>(tc_trainers_.size()); ++r) {
                int idx = start + r;
                const Xbox360TrainerEntry& tr = tc_trainers_[static_cast<size_t>(idx)];
                float ry = list_y + static_cast<float>(r) * 44.0f;
                bool sel = (idx == tc_index_);
                DrawRect(mx + 24.0f, ry, mw - 48.0f, 38.0f, sel ? kColAccentSoft : kColBgElevated);
                DrawPillFitted(mx + 34.0f, ry + 7.0f, tr.enabled ? "ACTIVE" : "OFF", 84.0f, 1.2f,
                               kColBgPrimary, tr.enabled ? kColXboxGreen : kColTextMuted);
                std::string line = tr.name + "  (" + tr.author + ")  -  " + tr.description;
                DrawTextFitted(mx + 126.0f, ry + 11.0f, line, mw - 165.0f, 1.38f, sel ? kColTextPrimary : kColTextMuted);
            }
        }
    } else {
        if (tc_cheat_doc_.entries.empty()) {
            DrawRect(mx + 24.0f, list_y, mw - 48.0f, 400.0f, kColBgPrimary);
            DrawTextCenteredFitted(mx + mw * 0.5f, list_y + 170.0f,
                                   "No Libretro .cht cheat file found for this ROM.", mw - 84.0f, 1.58f, kColTextMuted);
            DrawTextCenteredFitted(mx + mw * 0.5f, list_y + 206.0f,
                                   "Place <GameName>.cht inside Apps/Salvia/cheats/<console>/ to toggle cheats here.",
                                   mw - 84.0f, 1.32f, kColAccent);
        } else {
            const int visible = 9;
            int start = (tc_index_ >= visible) ? (tc_index_ - visible + 1) : 0;
            for (int r = 0; r < visible && (start + r) < static_cast<int>(tc_cheat_doc_.entries.size()); ++r) {
                int idx = start + r;
                const SalviaCheatEntry& ce = tc_cheat_doc_.entries[static_cast<size_t>(idx)];
                float ry = list_y + static_cast<float>(r) * 44.0f;
                bool sel = (idx == tc_index_);
                DrawRect(mx + 24.0f, ry, mw - 48.0f, 38.0f, sel ? kColAccentSoft : kColBgElevated);
                DrawPillFitted(mx + 34.0f, ry + 7.0f, ce.enabled ? "ON" : "OFF", 68.0f, 1.2f,
                               kColBgPrimary, ce.enabled ? kColXboxGreen : kColTextMuted);
                DrawTextFitted(mx + 112.0f, ry + 11.0f, ce.desc, mw - 395.0f, 1.4f, sel ? kColTextPrimary : kColTextMuted);
                DrawTextFitted(mx + mw - 270.0f, ry + 12.0f, ce.code, 232.0f, 1.25f, kColTextMuted);
            }
        }
    }

    if (!tc_note_.empty()) {
        DrawTextFitted(mx + 26.0f, my + mh - 68.0f, tc_note_, mw - 52.0f, 1.32f, kColXboxGreen);
    }
    DrawTextFitted(mx + 26.0f, my + mh - 36.0f,
                   "[A] Toggle Trainer / Cheat (Auto-Saved)   [B] Back to Details",
                   mw - 52.0f, 1.35f, kColTextMuted);
}

void DashboardUI::RenderSystemLinkOverlay() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    float mx, my, mw, mh;
    ComputeModalBox(1080.0f, 594.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    float pw = DrawPillRightAligned(mx + mw - 24.0f, my + 16.0f,
                                    sl_readiness_.ping_patch_enabled ? "pingpatch: ON" : "pingpatch: OFF",
                                    210.0f, 1.28f,
                                    sl_readiness_.ping_patch_enabled ? 0xFF193524 : 0xFF3A2D12,
                                    sl_readiness_.ping_patch_enabled ? kColXboxGreen : kColWarning);
    std::string hdr = "LiNK & XLink Kai System Link";
    if (!sl_title_name_.empty()) hdr += " - " + sl_title_name_;
    DrawTextFitted(mx + 26.0f, my + 18.0f, hdr, mw - pw - 64.0f, 1.78f, kColTextPrimary);

    // Plain-English explainer for new users (what LiNK & XLink Kai actually do!)
    DrawRect(mx + 24.0f, my + 56.0f, mw - 48.0f, 56.0f, kColBgElevated);
    DrawRect(mx + 24.0f, my + 56.0f, 4.0f, 56.0f, kColAccent);
    DrawTextFitted(mx + 38.0f, my + 65.0f,
                   "What is this? Play System Link games (Halo, CoD, Gears...) online for FREE - no Xbox Live needed.",
                   mw - 80.0f, 1.24f, kColTextPrimary);
    DrawTextFitted(mx + 38.0f, my + 89.0f,
                   "LiNK joins XboxUnity rooms directly on Xbox 360; XLink Kai connects through the XLink Kai app on PC/Mac.",
                   mw - 80.0f, 1.2f, kColTextMuted);

    // Readiness & XLink Kai LAN Relay bar
    DrawRect(mx + 24.0f, my + 122.0f, mw - 48.0f, 66.0f, kColBgPrimary);
    DrawTextFitted(mx + 38.0f, my + 132.0f, sl_readiness_.summary, mw - 80.0f, 1.3f,
                   sl_readiness_.ping_patch_enabled ? kColXboxGreen : kColWarning);
    std::string kai_line = sl_readiness_.xlink_engine_found
        ? ("XLink Kai Relay: " + sl_readiness_.xlink_engine_name + " (" + sl_readiness_.xlink_host_ip + ")")
        : (network_online_
            ? "XLink Kai Relay: Not detected on LAN yet (press [LB] to scan UDP 34522)"
            : "Console is offline - connect Ethernet or Wi-Fi to browse online System Link rooms.");
    if (!sl_joined_room_.empty()) kai_line += "  |  Room: " + sl_joined_room_;
    DrawTextFitted(mx + 38.0f, my + 160.0f, kai_line, mw - 80.0f, 1.24f,
                   sl_readiness_.xlink_engine_found ? kColAccent : kColTextMuted);

    // Active LiNK Rooms list (clean non-overlapping 3-column layout)
    const float list_y = my + 200.0f;
    if (sl_rooms_.empty()) {
        DrawRect(mx + 24.0f, list_y, mw - 48.0f, 290.0f, kColBgPrimary);
        DrawTextCenteredFitted(mx + mw * 0.5f, list_y + 112.0f, "No rooms loaded yet.", mw - 96.0f, 1.62f, kColTextPrimary);
        DrawTextCenteredFitted(mx + mw * 0.5f, list_y + 150.0f,
                               "Press [Y] to load XboxUnity LiNK rooms or [LB] to scan for XLink Kai on LAN.",
                               mw - 96.0f, 1.3f, kColTextMuted);
    } else {
        const int visible = 6;
        int start = (sl_room_index_ >= visible) ? (sl_room_index_ - visible + 1) : 0;
        for (int r = 0; r < visible && (start + r) < static_cast<int>(sl_rooms_.size()); ++r) {
            int idx = start + r;
            const SystemLinkRoom& rm = sl_rooms_[static_cast<size_t>(idx)];
            float ry = list_y + static_cast<float>(r) * 46.0f;
            bool sel = (idx == sl_room_index_);
            DrawRect(mx + 24.0f, ry, mw - 48.0f, 40.0f, sel ? kColAccentSoft : kColBgElevated);
            DrawPillFitted(mx + 34.0f, ry + 8.0f, rm.backend, 100.0f, 1.15f, kColBgPrimary, kColAccent);
            DrawTextFitted(mx + 146.0f, ry + 13.0f, rm.name, mw - 590.0f, 1.36f, sel ? kColTextPrimary : kColTextMuted);
            char meta[128];
            C360_SNPRINTF(meta, sizeof(meta), "%s  |  %d/%d  |  %dms",
                          rm.host_gamertag.c_str(), rm.players_current, rm.players_max, rm.ping_ms);
            DrawTextFitted(mx + mw - 426.0f, ry + 13.0f, meta, 392.0f, 1.26f, kColXboxGreen);
        }
    }

    if (!sl_note_.empty()) {
        DrawTextFitted(mx + 26.0f, my + mh - 66.0f, sl_note_, mw - 52.0f, 1.26f, kColAccent);
    }
    DrawTextFitted(mx + 26.0f, my + mh - 36.0f,
                   sl_readiness_.ping_patch_enabled
                       ? "[Y] Query LiNK Rooms   [LB] Scan XLink Kai LAN   [A] Join Room   [B] Close"
                       : "[X] Enable pingpatch   [Y] Query LiNK Rooms   [LB] Scan XLink Kai   [B] Close",
                   mw - 52.0f, 1.26f, kColTextMuted);
}

void DashboardUI::RenderStreamingOverlay() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    float mx, my, mw, mh;
    ComputeModalBox(1040.0f, 616.0f, mx, my, mw, mh);
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    float bw = DrawPillRightAligned(mx + mw - 24.0f, my + 16.0f,
                                    (stream_cfg_.audio_enabled || stream_cfg_.video_enabled) ? "STREAMING ON" : "STREAM OFF",
                                    190.0f, 1.28f,
                                    (stream_cfg_.audio_enabled || stream_cfg_.video_enabled) ? 0xFF193524 : kColBgElevated,
                                    (stream_cfg_.audio_enabled || stream_cfg_.video_enabled) ? kColXboxGreen : kColTextMuted);
    DrawTextFitted(mx + 26.0f, my + 18.0f, "Audio & Video Streaming (PC / Bluetooth / OBS)",
                   mw - bw - 64.0f, 1.72f, kColTextPrimary);

    DrawRect(mx + 24.0f, my + 56.0f, mw - 48.0f, 54.0f, kColBgPrimary);
    char sinfo[240];
    if (stream_cfg_.target_ip.empty()) {
        C360_SNPRINTF(
            sinfo, sizeof(sinfo),
            "PC Address: Not Set (press [Y] to Auto-Find PC!)  |  BT Pad: %s",
            remote_pad_active_ ? "Connected" : (network_online_ ? "Ready" : "Offline")
        );
    } else {
        C360_SNPRINTF(
            sinfo, sizeof(sinfo),
            "PC Address: %s  |  Network: %s  |  BT Pad: %s",
            stream_cfg_.target_ip.c_str(),
            network_online_ ? "Online" : "Offline",
            remote_pad_active_ ? "Connected" : (network_online_ ? "Ready" : "Offline")
        );
    }
    DrawTextFitted(mx + 36.0f, my + 75.0f, sinfo, mw - 72.0f, 1.32f,
                   (!stream_cfg_.target_ip.empty() && network_online_) ? kColXboxGreen : kColWarning);

    const char* qual_label = "Crisp 720p PC-Upscale (640x360, 30 fps)";
    if (stream_cfg_.video_width >= 1280) qual_label = "Native 720p (1280x720, 24 fps LAN)";
    else if (stream_cfg_.video_width >= 960) qual_label = "Ultra HD (960x544, 30 fps LAN)";
    else if (stream_cfg_.video_width >= 800) qual_label = "Sharp HD (800x448, 30 fps LAN)";
    else if (stream_cfg_.video_fps <= 24) qual_label = "Wi-Fi Saver (640x360, 20 fps)";

    const bool plugin_live = IsResidentPluginLoaded();
    std::string rows[9];
    rows[0] = std::string("Send Game Audio to PC / OBS   : ") + (stream_cfg_.audio_enabled ? "ON  (Active in Games & Dash)" : "OFF");
    rows[1] = std::string("Xbox HDMI / TV Audio Output   : ") + (stream_cfg_.hdmi_audio_enabled ? "ON  (Play on TV/HDMI + Stream)" : "OFF (Mute TV while Streaming)");
    rows[2] = std::string("Audio Channels                : ") + (stream_cfg_.audio_surround ? "5.1 Surround Sound (6ch)" : "Stereo (2ch)");
    rows[3] = std::string("Send Game Video to PC / OBS   : ") + (stream_cfg_.video_enabled ? "ON  (Live Screen Active)" : "OFF");
    rows[4] = std::string("Video Quality                 : ") + qual_label;
    rows[5] = std::string("PC Address                    : ") + (stream_cfg_.target_ip.empty() ? std::string("Not set  ([Y] Auto-Find  |  [A] Type IP)") : (stream_cfg_.target_ip + "  ([A] Edit  |  [Y] Auto-Find)"));
    rows[6] = std::string("Test ") + (stream_cfg_.audio_surround ? "5.1 Surround" : "Stereo") + " Chime Now  [A or X]";
    rows[7] = std::string("Xbox Guide Button Name        : ") + (stream_cfg_.guide_home_branding ? "360Central Home (ON)" : "Stock Xbox Home (OFF)");
    rows[8] = std::string("In-Game Stream Plugin         : ") +
              (plugin_live
                   ? (stream_plugin2_registered_ ? "ACTIVE IN MEMORY + Boot Enabled" : "ACTIVE IN MEMORY (press A for auto-boot)")
                   : (stream_plugin2_registered_
                          ? "Enabled in launch.ini (reboot to activate)"
                          : (stream_plugin_present_
                                 ? "Ready on drive (press A to load & enable)"
                                 : "Missing (re-deploy 360Central-Xbox360.zip)")));

    for (int i = 0; i < 9; ++i) {
        float iy = my + 116.0f + i * 42.0f;
        bool sel = (i == stream_menu_index_);
        u32 bg = sel ? (i == 6 ? kColXboxGreen : kColAccentSoft) : kColBgElevated;
        u32 fg = sel ? (i == 6 ? kColBgPrimary : kColTextPrimary) : kColTextMuted;
        DrawRect(mx + 24.0f, iy, mw - 48.0f, 36.0f, bg);
        if (sel && i != 6) DrawRect(mx + 24.0f, iy, 4.0f, 36.0f, kColAccent);
        DrawTextFitted(mx + 40.0f, iy + 10.0f, rows[i], mw - 88.0f, 1.36f, fg);
    }

    if (!stream_note_.empty()) {
        DrawTextFitted(mx + 26.0f, my + mh - 74.0f, stream_note_, mw - 52.0f, 1.32f, kColXboxGreen);
    }
    DrawTextFitted(mx + 26.0f, my + mh - 36.0f,
                   "[A / Left / Right] Toggle   [Y] Auto-Find PC   [X] Test Audio Chime   [B] Close",
                   mw - 52.0f, 1.32f, kColTextMuted);
}

void DashboardUI::RenderFooter(const std::string& toast_message) {
    DrawRect(0.0f, 672.0f, 1280.0f, 48.0f, kColBgSecondary);
    DrawRect(0.0f, 672.0f, 1280.0f, 1.0f, kColBorder);

    if (!toast_message.empty()) {
        DrawTextFitted(42.0f, 690.0f, toast_message, 1196.0f, 1.48f, kColXboxGreen);
    } else {
        DrawTextFitted(
            42.0f, 690.0f,
            "[A] Play    [X] Details    [Y] Filter Consoles    [LB/RB] Console    [LT/RT] A-Z    [Start/Back] Menu",
            1196.0f, 1.38f, kColTextMuted
        );
    }

    if (letter_hud_timer_ > 0) {
        char buf[4] = { letter_hud_char_, '\0', '\0', '\0' };
        DrawRect(596.0f, 296.0f, 88.0f, 88.0f, 0xE6161B22);
        DrawRectOutline(596.0f, 296.0f, 88.0f, 88.0f, 3.0f, kColAccent);
        DrawTextCentered(640.0f, 322.0f, buf, 4.5f, kColTextPrimary);
    }
}

void DashboardUI::Render(
    const LibraryDb& db,
    const std::vector<MountedDriveInfo>& drives,
    const ScanProgress& scan_progress,
    const std::string& toast_message,
    StreamBridgeClient* video_capture_client
) {
#ifdef _XBOX
    if (!device_ || !vs_) return;
    tex_cache_.BeginFrame();

    device_->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, kColBgPrimary, 1.0f, 0);
    device_->BeginScene();
    Begin2D();
#else
    if (!gfx_ready_) return;
    uint32_t fb_addr = 0;
    if (!NT_SUCCESS(xsdk_present_begin(&fb_addr, 5000))) return;

    tex_cache_.BeginFrame();
    vb_slot_ = (vb_slot_ + 1u) % 3u;
    vb_cursor_ = 0;
    cpu_batch_.clear();
    Begin2D();
#endif

    // Draw library stage FIRST, then paint Header & Filter Bar on top so games can NEVER bleed/overlap over tabs!
    if (layout_ == LAYOUT_COVERFLOW) {
        RenderCoverflow(db, drives, scan_progress);
    } else if (layout_ == LAYOUT_BLADES) {
        RenderBlades(db, drives, scan_progress);
    } else {
        RenderGrid(db, drives, scan_progress);
    }

    RenderHeader(db, drives, scan_progress);
    RenderFilterBar();

    if (overlay_ == OVERLAY_WELCOME_GUIDE) {
        RenderWelcomeGuide(db, drives);
    } else if (overlay_ == OVERLAY_DETAIL) {
        RenderDetailSheet(db);
    } else if (overlay_ == OVERLAY_QUICK_MENU) {
        RenderQuickMenu();
    } else if (overlay_ == OVERLAY_CONSOLE_FILTERS) {
        RenderConsoleFilters(db);
    } else if (overlay_ == OVERLAY_FILE_MANAGER) {
        RenderFileManager();
    } else if (overlay_ == OVERLAY_SYSTEM_HARDWARE) {
        RenderSystemHardware();
    } else if (overlay_ == OVERLAY_LAUNCH_INI) {
        RenderLaunchIniEditor();
    } else if (overlay_ == OVERLAY_THEME_PICKER) {
        RenderThemePicker();
    } else if (overlay_ == OVERLAY_TITLE_UPDATES_DLC) {
        RenderTitleUpdatesDlc();
    } else if (overlay_ == OVERLAY_COMPANION) {
        RenderCompanionOverlay();
    } else if (overlay_ == OVERLAY_DISCOVER) {
        RenderDiscoverOverlay();
    } else if (overlay_ == OVERLAY_QUEUE) {
        RenderQueueOverlay();
    } else if (overlay_ == OVERLAY_AI_CHAT) {
        RenderAiChatOverlay();
    } else if (overlay_ == OVERLAY_TRAINERS_CHEATS) {
        RenderTrainersCheatsOverlay();
    } else if (overlay_ == OVERLAY_SYSTEM_LINK) {
        RenderSystemLinkOverlay();
    } else if (overlay_ == OVERLAY_STREAMING) {
        RenderStreamingOverlay();
    }

    RenderFooter(toast_message);

#ifdef _XBOX
    (void)video_capture_client;
    device_->EndScene();
    device_->Present(NULL, NULL, NULL, NULL);
#else
    FlushBatch();
    xsdk_gpu_resolve(fb_addr, disp_w_, disp_h_, kColBgPrimary);
    if (video_capture_client != NULL && disp_w_ > 0u && disp_h_ > 0u) {
        // Wait for resolve fence, then read downsampled 0xAARRGGBB rows straight from resolved tiled frontbuffer
        // and hand off to the async background TCP sender thread so 60fps UI never stutters!
        uint32_t cap_fence = xsdk_gpu_fence();
        xsdk_present_end();
        if (NT_SUCCESS(xsdk_gpu_wait(cap_fence, 25))) {
            XsdkTexture fb_tex;
            std::memset(&fb_tex, 0, sizeof(fb_tex));
            if (NT_SUCCESS(xsdk_texture_init(&fb_tex, XSDK_FORMAT_A8R8G8B8, disp_w_, disp_h_, 1, true))) {
                volatile uint32_t* px_ptr = xsdk_present_pixels(fb_addr);
                if (px_ptr != NULL) {
                    xsdk_texture_attach(&fb_tex, px_ptr);
                    u16 out_w = static_cast<u16>(video_capture_client->Config().video_width > 0 ? video_capture_client->Config().video_width : 480);
                    u16 out_h = static_cast<u16>(video_capture_client->Config().video_height > 0 ? video_capture_client->Config().video_height : 270);
                    if (out_w > 640) out_w = 640;
                    if (out_h > 360) out_h = 360;
                    static std::vector<u32> row_argb;
                    static std::vector<u8> rgb565;
                    if (row_argb.size() < static_cast<size_t>(disp_w_)) {
                        row_argb.resize(static_cast<size_t>(disp_w_));
                    }
                    const size_t rgb_bytes = static_cast<size_t>(out_w) * static_cast<size_t>(out_h) * 2u;
                    if (rgb565.size() != rgb_bytes) {
                        rgb565.resize(rgb_bytes);
                    }
                    for (u16 y = 0; y < out_h; ++y) {
                        uint32_t sy = (static_cast<uint32_t>(y) * disp_h_) / static_cast<uint32_t>(out_h);
                        if (sy >= disp_h_) sy = disp_h_ - 1u;
                        xsdk_texture_download_rows(&fb_tex, 0, sy, 1, &row_argb[0], disp_w_ * 4u);
                        for (u16 x = 0; x < out_w; ++x) {
                            uint32_t sx = (static_cast<uint32_t>(x) * disp_w_) / static_cast<uint32_t>(out_w);
                            if (sx >= disp_w_) sx = disp_w_ - 1u;
                            u32 argb = row_argb[sx];
                            u16 r5 = static_cast<u16>(((argb >> 16) & 0xFFu) >> 3);
                            u16 g6 = static_cast<u16>(((argb >> 8)  & 0xFFu) >> 2);
                            u16 b5 = static_cast<u16>((argb & 0xFFu) >> 3);
                            u16 px = static_cast<u16>((r5 << 11) | (g6 << 5) | b5);
                            const size_t di = (static_cast<size_t>(y) * static_cast<size_t>(out_w) + static_cast<size_t>(x)) * 2u;
                            rgb565[di]     = static_cast<u8>(px & 0xFFu);
                            rgb565[di + 1] = static_cast<u8>((px >> 8) & 0xFFu);
                        }
                    }
                    video_capture_client->QueueVideoFrame(
                        kStreamVideoCodecRgb565, out_w, out_h, &rgb565[0], static_cast<u32>(rgb565.size())
                    );
                }
            }
        }
    } else {
        xsdk_present_end();
    }
#endif
}
#endif

} // namespace c360
