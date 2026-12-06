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

static const char* kTabKeys[8] = {
    "all", "xbox360", "xbla", "xbox_og", "retro", "homebrew", "favorites", "recent"
};
#if defined(_XBOX) || defined(__XSDK__)
static const char* kTabLabels[8] = {
    "All", "Xbox 360", "XBLA", "Xbox OG", "Retro", "Homebrew", "Favorites", "Recent"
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
    : active_tab_(0),
      retro_filter_(""),
      sort_mode_("title"),
      search_query_(""),
      layout_(LAYOUT_COVERFLOW),
      overlay_(OVERLAY_NONE),
      selected_index_(0),
      detail_btn_index_(0),
      quick_menu_index_(0),
      retro_pick_index_(0),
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
#endif
}

DashboardUI::~DashboardUI() {
#if defined(_XBOX) || defined(__XSDK__)
    ShutdownGraphics();
#endif
}

const std::string& DashboardUI::ActiveTabKey() const {
    static std::string s_keys[8] = {
        "all", "xbox360", "xbla", "xbox_og", "retro", "homebrew", "favorites", "recent"
    };
    int idx = active_tab_;
    if (idx < 0 || idx >= kTabCount) idx = 0;
    return s_keys[idx];
}

void DashboardUI::ApplySettings(const DashboardSettings& settings) {
    if (settings.layout_mode == "grid") layout_ = LAYOUT_GRID;
    else if (settings.layout_mode == "blades") layout_ = LAYOUT_BLADES;
    else layout_ = LAYOUT_COVERFLOW;
    sort_mode_ = settings.sort_mode.empty() ? std::string("title") : settings.sort_mode;
    salvia_auto_resume_ = settings.salvia_auto_resume;
    active_tab_ = 0;
    for (int i = 0; i < kTabCount; ++i) {
        if (settings.default_view == kTabKeys[i]) {
            active_tab_ = i;
            break;
        }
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
        else if (theme_.default_layout == "blades") layout_ = LAYOUT_BLADES;
        else layout_ = LAYOUT_COVERFLOW;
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
    u64 ftp_bytes
) {
    telemetry_ = telemetry;
    fan_policy_ = fan_policy;
    ftp_running_ = ftp_running;
    ftp_port_ = ftp_port;
    ftp_user_ = ftp_user;
    ftp_clients_ = ftp_clients;
    ftp_bytes_ = ftp_bytes;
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
    } else if (mode == OVERLAY_STREAMING) {
        stream_menu_index_ = 0;
    }
}

bool DashboardUI::FocusItemById(const LibraryDb& db, const std::string& item_id) {
    if (item_id.empty()) return false;
    RebuildFilteredList(db, item_id);
    const LibraryItem* cur = FocusedItem(db);
    if (cur && cur->id == item_id) return true;

    // Item wasn't visible under current tab/filter (e.g., returning from Salvia);
    // switch to All and clear filters so focus lands cleanly on the returned game.
    active_tab_ = 0;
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

void DashboardUI::RebuildFilteredList(const LibraryDb& db, const std::string& preserve_item_id) {
    std::string target_id = preserve_item_id;
    if (target_id.empty()) {
        const LibraryItem* cur = FocusedItem(db);
        if (cur) target_id = cur->id;
    }

    db.GetPopulatedRetroConsoles(retro_console_keys_);
    db.QueryIndices(ActiveTabKey(), retro_filter_, search_query_, sort_mode_, filtered_indices_);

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
                db.ToggleFavorite(it->id);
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
                db.ToggleFavorite(it->id);
                if (ActiveTabKey() == "favorites") RebuildFilteredList(db);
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

    // 2. Retro Console Sub-Picker overlay
    if (overlay_ == OVERLAY_RETRO_PICK) {
        int total_opts = 1 + static_cast<int>(retro_console_keys_.size()); // 0 = All Retro
        if (in.btn_b) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        if (in.nav_up)   retro_pick_index_ = (retro_pick_index_ + total_opts - 1) % total_opts;
        if (in.nav_down) retro_pick_index_ = (retro_pick_index_ + 1) % total_opts;
        if (in.btn_a) {
            active_tab_ = 4; // "retro"
            if (retro_pick_index_ <= 0) {
                retro_filter_ = "";
            } else {
                retro_filter_ = retro_console_keys_[static_cast<size_t>(retro_pick_index_ - 1)];
            }
            overlay_ = OVERLAY_NONE;
            RebuildFilteredList(db);
        }
        return act;
    }

    // 3. Quick Menu overlay (Back button)
    if (overlay_ == OVERLAY_QUICK_MENU) {
        static const int kMenuCount = 18;
        if (in.btn_b || in.btn_back) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        if (in.nav_up)   quick_menu_index_ = (quick_menu_index_ + kMenuCount - 1) % kMenuCount;
        if (in.nav_down) quick_menu_index_ = (quick_menu_index_ + 1) % kMenuCount;
        if (in.btn_a) {
            if (quick_menu_index_ == 0) {
                if (layout_ == LAYOUT_COVERFLOW) layout_ = LAYOUT_GRID;
                else if (layout_ == LAYOUT_GRID) layout_ = LAYOUT_BLADES;
                else layout_ = LAYOUT_COVERFLOW;
                overlay_ = OVERLAY_NONE;
                act.type = ACTION_SAVE_SETTINGS;
            } else if (quick_menu_index_ == 1) {
                OpenOverlay(OVERLAY_THEME_PICKER);
            } else if (quick_menu_index_ == 2) {
                CycleSortMode(db);
                act.type = ACTION_SAVE_SETTINGS;
            } else if (quick_menu_index_ == 3) {
                overlay_ = OVERLAY_RETRO_PICK;
                retro_pick_index_ = 0;
            } else if (quick_menu_index_ == 4) {
                OpenOverlay(OVERLAY_COMPANION);
            } else if (quick_menu_index_ == 5) {
                OpenOverlay(OVERLAY_DISCOVER);
            } else if (quick_menu_index_ == 6) {
                OpenOverlay(OVERLAY_QUEUE);
                act.type = ACTION_QUEUE_REFRESH;
            } else if (quick_menu_index_ == 7) {
                OpenOverlay(OVERLAY_AI_CHAT);
            } else if (quick_menu_index_ == 8) {
                OpenOverlay(OVERLAY_STREAMING);
            } else if (quick_menu_index_ == 9) {
                const LibraryItem* cur = FocusedItem(db);
                act.type = ACTION_OPEN_SYSTEM_LINK;
                if (cur) act.item_id = cur->id;
            } else if (quick_menu_index_ == 10) {
                salvia_auto_resume_ = !salvia_auto_resume_;
                act.type = ACTION_SAVE_SETTINGS;
            } else if (quick_menu_index_ == 11) {
                OpenOverlay(OVERLAY_FILE_MANAGER);
            } else if (quick_menu_index_ == 12) {
                OpenOverlay(OVERLAY_SYSTEM_HARDWARE);
            } else if (quick_menu_index_ == 13) {
                OpenOverlay(OVERLAY_LAUNCH_INI);
            } else if (quick_menu_index_ == 14) {
                overlay_ = OVERLAY_NONE;
                act.type = ACTION_SCRAPE_COVERS;
            } else if (quick_menu_index_ == 15) {
                overlay_ = OVERLAY_NONE;
                act.type = ACTION_ADD_SCAN_PATH_OSK;
            } else if (quick_menu_index_ == 16) {
                overlay_ = OVERLAY_NONE;
                act.type = ACTION_RESCAN_LIBRARY;
            } else if (quick_menu_index_ == 17) {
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

    // 3k. Network Audio (Bluetooth Bridge) & Video Stream + Guide Home Branding overlay
    if (overlay_ == OVERLAY_STREAMING) {
        static const int kStreamRows = 7;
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
        if (in.btn_a || in.nav_left || in.nav_right) {
            if (stream_menu_index_ == 0) {
                stream_cfg_.audio_enabled = !stream_cfg_.audio_enabled;
                act.type = ACTION_STREAM_SAVE_CONFIG;
            } else if (stream_menu_index_ == 1) {
                stream_cfg_.video_enabled = !stream_cfg_.video_enabled;
                act.type = ACTION_STREAM_SAVE_CONFIG;
            } else if (stream_menu_index_ == 2) {
                if (stream_cfg_.video_width == 480) {
                    stream_cfg_.video_width = 640; stream_cfg_.video_height = 360; stream_cfg_.video_fps = 15;
                } else if (stream_cfg_.video_fps == 15) {
                    stream_cfg_.video_width = 640; stream_cfg_.video_height = 360; stream_cfg_.video_fps = 30;
                } else {
                    stream_cfg_.video_width = 480; stream_cfg_.video_height = 270; stream_cfg_.video_fps = 15;
                }
                act.type = ACTION_STREAM_SAVE_CONFIG;
            } else if (stream_menu_index_ == 3) {
                stream_cfg_.guide_home_branding = !stream_cfg_.guide_home_branding;
                act.type = ACTION_STREAM_SAVE_CONFIG;
            } else if (stream_menu_index_ == 4 && in.btn_a) {
                act.type = ACTION_STREAM_SET_IP_OSK;
            } else if (stream_menu_index_ == 5 && in.btn_a) {
                act.type = ACTION_STREAM_TOGGLE_PLUGIN2;
            } else if (stream_menu_index_ == 6 && in.btn_a) {
                act.type = ACTION_STREAM_TEST_TONE;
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
            act.message = "Hardened Xbox Live Anti-Ban defaults (liveblock + livestrong + noupdater = true)!";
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
                if (!launch_ini_->LiveStrong()) act.message = "WARNING: Disabling livestrong exposes Xbox Live telemetry endpoints!";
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

    // 4. Main Library View controls
    if (in.btn_lb) {
        active_tab_ = (active_tab_ + kTabCount - 1) % kTabCount;
        RebuildFilteredList(db);
        return act;
    }
    if (in.btn_rb) {
        active_tab_ = (active_tab_ + 1) % kTabCount;
        RebuildFilteredList(db);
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
    if (in.btn_back) {
        overlay_ = OVERLAY_QUICK_MENU;
        quick_menu_index_ = 0;
        return act;
    }
    if (in.btn_y) {
        act.type = ACTION_OPEN_SEARCH_OSK;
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
        } else {
            // Coverflow horizontal navigation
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
        if (in.btn_start) {
            const LibraryItem* it = FocusedItem(db);
            if (it) {
                db.ToggleFavorite(it->id);
                if (ActiveTabKey() == "favorites") RebuildFilteredList(db);
                act.type = ACTION_SAVE_SETTINGS;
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
        { XSDK_USAGE_POSITION, 0, XSDK_VERTEX_FLOAT2, 0, 0,  { 0, 0, 0, 0 }, false },
        { XSDK_USAGE_COLOR,    0, XSDK_VERTEX_FLOAT4, 0, 8,  { 0, 0, 0, 0 }, false },
        { XSDK_USAGE_TEXCOORD, 0, XSDK_VERTEX_FLOAT2, 0, 24, { 0, 0, 0, 0 }, false },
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
    if (!vb_[0] || !vb_[1]) {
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
    for (int i = 0; i < 2; ++i) {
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
    for (uint32_t i = 0; i < vcount; ++i) {
        uint32_t words[8];
        std::memcpy(words, &cpu_batch_[i], sizeof(words));
        volatile uint32_t* out = dst + (i * dwords_per_vert);
        for (uint32_t k = 0; k < 8u; ++k) {
            out[k] = words[k];
        }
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

static inline void MakeXsdkVert(
    float px, float py, u32 argb, float u, float v,
    float& ox, float& oy, float& r, float& g, float& b, float& a, float& ou, float& ov
) {
    ox = (px / 640.0f) - 1.0f;
    oy = 1.0f - (py / 360.0f);
    a  = static_cast<float>((argb >> 24) & 0xFFu) * (1.0f / 255.0f);
    r  = static_cast<float>((argb >> 16) & 0xFFu) * (1.0f / 255.0f);
    g  = static_cast<float>((argb >> 8)  & 0xFFu) * (1.0f / 255.0f);
    b  = static_cast<float>( argb        & 0xFFu) * (1.0f / 255.0f);
    ou = u;
    ov = v;
}

void DashboardUI::PushQuadVerts(
    float x0, float y0, u32 c0, float u0, float v0,
    float x1, float y1, u32 c1, float u1, float v1,
    float x2, float y2, u32 c2, float u2, float v2,
    float x3, float y3, u32 c3, float u3, float v3
) {
    XsdkUiVertex q0, q1, q2, q3;
    MakeXsdkVert(x0, y0, c0, u0, v0, q0.x, q0.y, q0.r, q0.g, q0.b, q0.a, q0.u, q0.v);
    MakeXsdkVert(x1, y1, c1, u1, v1, q1.x, q1.y, q1.r, q1.g, q1.b, q1.a, q1.u, q1.v);
    MakeXsdkVert(x2, y2, c2, u2, v2, q2.x, q2.y, q2.r, q2.g, q2.b, q2.a, q2.u, q2.v);
    MakeXsdkVert(x3, y3, c3, u3, v3, q3.x, q3.y, q3.r, q3.g, q3.b, q3.a, q3.u, q3.v);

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

u32 DashboardUI::ConsoleAccentColor(const LibraryItem& it) {
    if (it.category == CAT_XBOX360)  return kColXboxGreen;
    if (it.category == CAT_XBLA)     return 0xFF4ADE80;
    if (it.category == CAT_XBOX_OG)  return 0xFF2EA043;
    if (it.category == CAT_HOMEBREW) return 0xFFA371F7;

    std::string ck = ToLowerAscii(it.console_key);
    if (ck == "n64")         return 0xFF60A5FA;
    if (ck == "snes")        return 0xFFA78BFA;
    if (ck == "nes")         return 0xFFF87171;
    if (ck == "ps1")         return 0xFF38BDF8;
    if (ck == "gba")         return 0xFF818CF8;
    if (ck == "gb")          return 0xFF34D399;
    if (ck == "megadrive" || ck == "sega_cd" || ck == "sega32x" || ck == "mastersystem" || ck == "gamegear") {
        return 0xFF3B82F6;
    }
    if (ck == "arcade" || ck == "mame2003" || ck == "neo_geo_cd") return 0xFFFBBF24;
    if (ck == "pce" || ck == "pce_cd" || ck == "pcfx")            return 0xFFFB923C;
    return kColAccent;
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
    DrawRect(0.0f, 0.0f, 1280.0f, 66.0f, kColBgSecondary);
    DrawRect(0.0f, 66.0f, 1280.0f, 2.0f, kColBorder);

    // Left: Crisp pixel brand emblem
    DrawRect(48.0f, 18.0f, 30.0f, 30.0f, kColXboxGreen);
    DrawText(54.0f, 25.0f, "36", 1.85f, kColBgPrimary);
    DrawText(88.0f, 22.0f, "360Central", 2.4f, kColTextPrimary);

    // Center-Left: Active Console Top Bar (describes the focused game's console, matching desktop app)
    const LibraryItem* cur = FocusedItem(db);
    if (cur) {
        u32 con_bg = ConsoleBannerColor(*cur);
        u32 con_ac = ConsoleAccentColor(*cur);
        std::string con_lbl = ConsoleBannerLabel(*cur);
        char idx_buf[32];
        C360_SNPRINTF(idx_buf, sizeof(idx_buf), "%d / %u",
                      selected_index_ + 1,
                      static_cast<unsigned int>(filtered_indices_.size()));

        float bar_x = 304.0f;
        float lbl_w = BitmapFont::MeasureWidth(con_lbl, 1.55f);
        float cnt_w = BitmapFont::MeasureWidth(idx_buf, 1.35f);
        float bar_w = lbl_w + cnt_w + 54.0f;
        if (bar_w > 540.0f) bar_w = 540.0f;

        DrawRect(bar_x, 16.0f, bar_w, 34.0f, WithAlphaArgb(con_bg, 0xCCu));
        DrawRect(bar_x, 16.0f, 5.0f, 34.0f, con_ac);
        DrawRectOutline(bar_x, 16.0f, bar_w, 34.0f, 1.0f, WithAlphaArgb(con_ac, 0x99u));
        DrawText(bar_x + 16.0f, 26.0f,
                 BitmapFont::Truncate(con_lbl, bar_w - cnt_w - 42.0f, 1.55f),
                 1.55f, kColTextPrimary);
        DrawText(bar_x + bar_w - cnt_w - 14.0f, 27.0f, idx_buf, 1.35f, WithAlphaArgb(kColTextPrimary, 0xBBu));
    } else {
        char count_buf[48];
        C360_SNPRINTF(count_buf, sizeof(count_buf), "%u titles", static_cast<unsigned int>(filtered_indices_.size()));
        DrawPill(304.0f, 19.0f, count_buf, 1.45f, kColBgElevated, kColTextMuted);
    }

    // Right: Spacious minimal status (max 2 clean pills — never overcrowded)
    if (scan.running) {
        std::string st = BitmapFont::Truncate("Scanning: " + scan.current_stage, 340.0f, 1.4f);
        float pw = BitmapFont::MeasureWidth(st, 1.4f) + 18.0f;
        DrawPill(1232.0f - pw, 20.0f, st, 1.4f, kColAccentSoft, kColAccent);
    } else {
        float dx = 1232.0f;
        int pills_drawn = 0;

        if (launch_ini_) {
            LiveSafetyReport lsr = launch_ini_->EvaluateLiveSafety();
            if (!lsr.is_safe) {
                float pw = BitmapFont::MeasureWidth(lsr.badge_text, 1.35f) + 16.0f;
                dx -= pw;
                DrawPill(dx, 20.0f, lsr.badge_text, 1.35f, 0xFF4A1515, kColDanger);
                dx -= 12.0f;
                ++pills_drawn;
            }
        }
        if (pills_drawn < 2 && telemetry_.sensors_valid) {
            char tbuf[32];
            C360_SNPRINTF(tbuf, sizeof(tbuf), "CPU %.0fC", telemetry_.cpu_temp_c);
            u32 tcol = (telemetry_.cpu_temp_c >= 75.0f || telemetry_.gpu_temp_c >= 75.0f)
                ? kColDanger
                : ((telemetry_.cpu_temp_c >= 65.0f || telemetry_.gpu_temp_c >= 65.0f) ? kColWarning : kColXboxGreen);
            float pw = BitmapFont::MeasureWidth(tbuf, 1.35f) + 16.0f;
            dx -= pw;
            DrawPill(dx, 20.0f, tbuf, 1.35f, kColBgElevated, tcol);
            dx -= 12.0f;
            ++pills_drawn;
        }
        if (pills_drawn < 2 && companion_status_.connected) {
            const char* lbl = "PC Online";
            float pw = BitmapFont::MeasureWidth(lbl, 1.35f) + 16.0f;
            dx -= pw;
            DrawPill(dx, 20.0f, lbl, 1.35f, 0xFF193524, kColXboxGreen);
            dx -= 12.0f;
            ++pills_drawn;
        } else if (pills_drawn < 2 && ftp_running_) {
            char fbuf[48];
            C360_SNPRINTF(fbuf, sizeof(fbuf), "FTP %s", telemetry_.ip_address.c_str());
            float pw = BitmapFont::MeasureWidth(fbuf, 1.35f) + 16.0f;
            dx -= pw;
            DrawPill(dx, 20.0f, fbuf, 1.35f, kColAccentSoft, kColAccent);
            dx -= 12.0f;
            ++pills_drawn;
        }
    }
}

void DashboardUI::RenderFilterBar() {
    DrawRect(0.0f, 68.0f, 1280.0f, 46.0f, kColBgPrimary);
    DrawRect(0.0f, 114.0f, 1280.0f, 1.0f, kColBorder);

    float tx = 48.0f;
    for (int i = 0; i < kTabCount; ++i) {
        std::string lbl = kTabLabels[i];
        if (i == 4 && !retro_filter_.empty()) {
            lbl += ": " + retro_filter_;
        }
        float w = BitmapFont::MeasureWidth(lbl, 1.55f) + 26.0f;
        bool active = (i == active_tab_);
        if (active) {
            DrawRect(tx, 75.0f, w, 34.0f, kColAccentSoft);
            DrawRect(tx, 110.0f, w, 4.0f, kColAccent);
        }
        DrawText(tx + 13.0f, 86.0f, lbl, 1.55f, active ? kColTextPrimary : kColTextMuted);
        tx += w + 12.0f;
    }

    if (!search_query_.empty()) {
        std::string sq = "Search: " + search_query_;
        float sw = BitmapFont::MeasureWidth(sq, 1.45f) + 18.0f;
        DrawPill(1232.0f - sw, 78.0f, sq, 1.45f, 0xFF3A2D12, kColWarning);
    }
}

void DashboardUI::RenderGrid(const LibraryDb& db) {
    const std::vector<LibraryItem>& items = db.Items();
    if (filtered_indices_.empty()) {
        DrawTextCentered(640.0f, 325.0f, "No titles found in this category.", 2.2f, kColTextMuted);
        DrawTextCentered(640.0f, 368.0f, "Press LB/RB to switch tabs or Back -> Rescan Drives.", 1.5f, kColTextMuted);
        return;
    }

    // Spacious 4-column box grid with console top bar + aspect-fitted cover art
    const float kMarginX = 48.0f;
    const float kStartY  = 134.0f;
    const float kGapX    = 28.0f;
    const float kGapY    = 24.0f;
    const float kCardW   = 275.0f;
    const float kCardH   = 246.0f;

    int first_row = static_cast<int>(scroll_row_visual_);
    if (first_row < 0) first_row = 0;
    int last_row = first_row + kGridRowsVisible + 1;

    for (int row = first_row; row <= last_row; ++row) {
        float y = kStartY + (static_cast<float>(row) - scroll_row_visual_) * (kCardH + kGapY);
        if (y + kCardH < 114.0f || y > 668.0f) continue;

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

void DashboardUI::DrawGameBox3D(const LibraryItem& it, float rel, bool is_focused) {
    float abs_rel = std::fabs(rel);
    if (abs_rel > 2.65f) return;

    // Smooth continuous interpolation across box size, spacing, tilt, and depth brightness
    float t = abs_rel;
    float focus_blend = (t < 1.0f) ? (1.0f - t) : 0.0f; // 1.0 at center, 0.0 at |rel| >= 1

    const float center_x = 640.0f;
    const float stage_y  = 342.0f - focus_blend * 10.0f; // Gentle heroic lift for center box

    // Generous horizontal spacing so 5 3D game disc boxes breathe with zero crowding
    float sign = (rel > 0.001f) ? 1.0f : ((rel < -0.001f) ? -1.0f : 0.0f);
    float offset_x = 0.0f;
    if (abs_rel <= 1.0f) {
        offset_x = sign * (abs_rel * 292.0f);
    } else {
        offset_x = sign * (292.0f + (abs_rel - 1.0f) * 212.0f);
    }

    float box_w = 248.0f * focus_blend + (196.0f - (t > 1.0f ? (t - 1.0f) * 32.0f : 0.0f)) * (1.0f - focus_blend);
    float box_h = 338.0f * focus_blend + (278.0f - (t > 1.0f ? (t - 1.0f) * 40.0f : 0.0f)) * (1.0f - focus_blend);
    if (box_w < 130.0f) box_w = 130.0f;
    if (box_h < 185.0f) box_h = 185.0f;

    float cx = center_x + offset_x;
    float top_y = stage_y - box_h * 0.5f;

    // True 3D perspective foreshortening: outer edge taller, inner edge shorter (angled inward toward viewer)
    float angle_strength = (abs_rel < 1.0f) ? abs_rel : (1.0f + (abs_rel - 1.0f) * 0.25f);
    float persp_y = angle_strength * 20.0f;

    float x_left  = cx - box_w * 0.5f;
    float x_right = cx + box_w * 0.5f;

    // Front cover face corners: (tl, tr, bl, br)
    float fx0 = x_left,  fx1 = x_right;
    float fy0 = top_y + (rel < 0.0f ? -persp_y * 0.45f :  persp_y * 0.75f);
    float fy1 = top_y + (rel > 0.0f ? -persp_y * 0.45f :  persp_y * 0.75f);
    float fy2 = top_y + box_h - (rel < 0.0f ? -persp_y * 0.45f :  persp_y * 0.75f);
    float fy3 = top_y + box_h - (rel > 0.0f ? -persp_y * 0.45f :  persp_y * 0.75f);

    float bright = 1.0f - (abs_rel * 0.22f);
    if (bright < 0.48f) bright = 0.48f;
    u32 cover_tint  = ModulateArgb(0xFFFFFFFFu, bright);
    u32 banner_col  = ModulateArgb(ConsoleBannerColor(it), bright);
    u32 accent_col  = ModulateArgb(ConsoleAccentColor(it), bright);
    u32 spine_col   = ModulateArgb(ConsoleSpineColor(it), bright);
    u32 spine_dark  = ModulateArgb(spine_col, 0.58f);
    u32 plastic_top = ModulateArgb(ConsoleBannerColor(it), bright * 1.15f);

    // 1. Soft floor shadow & subtle mirror reflection directly beneath the 3D box
    float sh_pad = is_focused ? 16.0f : 10.0f;
    DrawSkewedQuadColors(
        fx0 - sh_pad * 0.5f, fy2 + 8.0f,  0x00000000u,
        fx1 + sh_pad * 0.5f, fy3 + 8.0f,  0x00000000u,
        fx0 - sh_pad,        fy2 + 24.0f, 0x5A000000u,
        fx1 + sh_pad,        fy3 + 24.0f, 0x5A000000u
    );
    float refl_h = is_focused ? 44.0f : 30.0f;
    u32 refl_top = WithAlphaArgb(ConsoleBannerColor(it), is_focused ? 0x36u : 0x20u);
    DrawSkewedQuadColors(
        fx0, fy2 + 5.0f,          refl_top,
        fx1, fy3 + 5.0f,          refl_top,
        fx0, fy2 + 5.0f + refl_h, 0x00000000u,
        fx1, fy3 + 5.0f + refl_h, 0x00000000u
    );

    // 2. 3D Plastic Game Disc Case Spine (visible on outer-left for left/center boxes, outer-right for right boxes)
    bool spine_on_left = (rel <= 0.05f);
    float spine_w = is_focused ? 13.0f : (14.0f + angle_strength * 11.0f);
    float spine_dy = is_focused ? 4.0f : (persp_y * 0.35f + 4.0f);

    if (spine_on_left) {
        float sx0 = fx0 - spine_w;
        float sy0 = fy0 + spine_dy;
        float sy2 = fy2 - spine_dy;
        // Spine main body (shaded front-to-back)
        DrawSkewedQuadColors(
            sx0, sy0, spine_dark,
            fx0, fy0, spine_col,
            sx0, sy2, spine_dark,
            fx0, fy2, spine_col
        );
        // Spine top console color cap (matches the front console header bar!)
        float st0 = sy0 + (sy2 - sy0) * 0.145f;
        float ft0 = fy0 + (fy2 - fy0) * 0.145f;
        DrawSkewedQuadColors(
            sx0, sy0, ModulateArgb(banner_col, 0.72f),
            fx0, fy0, banner_col,
            sx0, st0, ModulateArgb(banner_col, 0.65f),
            fx0, ft0, banner_col
        );
        // Crisp plastic hinge highlight strip between spine and front face
        DrawSkewedQuadColors(
            fx0 - 2.0f, fy0, WithAlphaArgb(0xFFFFFFFFu, 0x48u),
            fx0 + 1.0f, fy0, WithAlphaArgb(0xFFFFFFFFu, 0x18u),
            fx0 - 2.0f, fy2, WithAlphaArgb(0xFFFFFFFFu, 0x30u),
            fx0 + 1.0f, fy2, WithAlphaArgb(0xFFFFFFFFu, 0x10u)
        );
        // 3D top plastic case lip
        float lip_h = is_focused ? 6.0f : 5.0f;
        DrawSkewedQuadColors(
            sx0 + 1.0f, sy0 - lip_h + 2.0f, ModulateArgb(plastic_top, 0.75f),
            fx1 - 2.0f, fy1 - lip_h,        ModulateArgb(plastic_top, 0.85f),
            fx0,        fy0,                plastic_top,
            fx1,        fy1,                plastic_top
        );
    } else {
        float sx1 = fx1 + spine_w;
        float sy1 = fy1 + spine_dy;
        float sy3 = fy3 - spine_dy;
        DrawSkewedQuadColors(
            fx1, fy1, spine_col,
            sx1, sy1, spine_dark,
            fx1, fy3, spine_col,
            sx1, sy3, spine_dark
        );
        float ft1 = fy1 + (fy3 - fy1) * 0.145f;
        float st1 = sy1 + (sy3 - sy1) * 0.145f;
        DrawSkewedQuadColors(
            fx1, fy1, banner_col,
            sx1, sy1, ModulateArgb(banner_col, 0.72f),
            fx1, ft1, banner_col,
            sx1, st1, ModulateArgb(banner_col, 0.65f)
        );
        DrawSkewedQuadColors(
            fx1 - 1.0f, fy1, WithAlphaArgb(0xFFFFFFFFu, 0x18u),
            fx1 + 2.0f, fy1, WithAlphaArgb(0xFFFFFFFFu, 0x48u),
            fx1 - 1.0f, fy3, WithAlphaArgb(0xFFFFFFFFu, 0x10u),
            fx1 + 2.0f, fy3, WithAlphaArgb(0xFFFFFFFFu, 0x30u)
        );
        float lip_h = 5.0f;
        DrawSkewedQuadColors(
            fx0 + 2.0f, fy0 - lip_h,        ModulateArgb(plastic_top, 0.85f),
            sx1 - 1.0f, sy1 - lip_h + 2.0f, ModulateArgb(plastic_top, 0.75f),
            fx0,        fy0,                plastic_top,
            fx1,        fy1,                plastic_top
        );
    }

    // 3. Front Case Plastic Frame Base
    DrawSkewedQuadColors(
        fx0, fy0, ModulateArgb(0xFF141A22u, bright),
        fx1, fy1, ModulateArgb(0xFF141A22u, bright),
        fx0, fy2, ModulateArgb(0xFF0B0F15u, bright),
        fx1, fy3, ModulateArgb(0xFF0B0F15u, bright)
    );

    // 4. Console Branded Top Banner Bar across top 14.5% of the front box face (matching desktop app & retail cases)
    const float kBannerFrac = 0.145f;
    float b_yl = fy0 + (fy2 - fy0) * kBannerFrac;
    float b_yr = fy1 + (fy3 - fy1) * kBannerFrac;
    DrawSkewedQuadColors(
        fx0, fy0, ModulateArgb(banner_col, 1.15f),
        fx1, fy1, ModulateArgb(banner_col, 1.15f),
        fx0, b_yl, banner_col,
        fx1, b_yr, banner_col
    );
    // Crisp bright console accent stripe separating top banner from artwork sleeve
    float stripe_h = is_focused ? 3.5f : 2.5f;
    DrawSkewedQuadColors(
        fx0, b_yl - stripe_h, accent_col,
        fx1, b_yr - stripe_h, accent_col,
        fx0, b_yl,            accent_col,
        fx1, b_yr,            accent_col
    );

    // 5. Fitted Cover Art Sleeve (lower 85.5% of front face with crisp case inset)
    float inset_x = is_focused ? 5.0f : 3.5f;
    float inset_b = is_focused ? 5.0f : 3.5f;
    float ax0 = fx0 + inset_x;
    float ax1 = fx1 - inset_x;
    float t_l = inset_x / (fx1 - fx0);
    float t_r = 1.0f - t_l;
    float ay0 = b_yl + (b_yr - b_yl) * t_l + 2.0f;
    float ay1 = b_yl + (b_yr - b_yl) * t_r + 2.0f;
    float ay2 = fy2 + (fy3 - fy2) * t_l - inset_b;
    float ay3 = fy2 + (fy3 - fy2) * t_r - inset_b;

    TextureHandle cover = tex_cache_.GetOrLoadCover(it);
    if (cover) {
        float sleeve_w = (ax1 - ax0);
        float sleeve_h = ((ay2 - ay0) + (ay3 - ay1)) * 0.5f;
        float u0, v0, u1, v1;
        ComputeCoverFitUV(tex_cache_.GetCoverAspect(it.id), sleeve_w / (sleeve_h > 1.0f ? sleeve_h : 1.0f),
                          u0, v0, u1, v1);
        DrawSkewedQuadUV(ax0, ay0, ax1, ay1, ax0, ay2, ax1, ay3, u0, v0, u1, v1, cover, cover_tint);
    } else {
        // Crisp retro-pixel disc-box placeholder sleeve while cover art is loading
        DrawSkewedQuadColors(
            ax0, ay0, ModulateArgb(0xFF1B2330u, bright),
            ax1, ay1, ModulateArgb(0xFF151C27u, bright),
            ax0, ay2, ModulateArgb(0xFF0E131Bu, bright),
            ax1, ay3, ModulateArgb(0xFF0A0E14u, bright)
        );
        // Subtle pixel disc emblem in center of sleeve
        float mid_x = (ax0 + ax1) * 0.5f;
        float mid_y = (ay0 + ay1 + ay2 + ay3) * 0.25f;
        float disc_r = is_focused ? 34.0f : 22.0f;
        DrawRectOutline(mid_x - disc_r, mid_y - disc_r - 12.0f, disc_r * 2.0f, disc_r * 2.0f, 2.0f,
                        WithAlphaArgb(accent_col, 0x55u));
        DrawRectOutline(mid_x - 8.0f, mid_y - 20.0f, 16.0f, 16.0f, 2.0f,
                        WithAlphaArgb(accent_col, 0x66u));
        if (abs_rel < 1.35f) {
            float ts = is_focused ? 1.55f : 1.15f;
            DrawTextCentered(mid_x, mid_y + disc_r + 6.0f,
                             BitmapFont::Truncate(it.title, (ax1 - ax0) - 20.0f, ts),
                             ts, is_focused ? kColTextPrimary : kColTextMuted);
        }
    }

    // 6. Subtle glossy plastic case diagonal sheen on top-left of front face
    DrawSkewedQuadColors(
        fx0, fy0,                          0x1EFFFFFFu,
        fx0 + (fx1 - fx0) * 0.55f, fy0 + (fy1 - fy0) * 0.55f, 0x05FFFFFFu,
        fx0, fy0 + (fy2 - fy0) * 0.36f,    0x00FFFFFFu,
        fx0 + (fx1 - fx0) * 0.25f, fy0 + (fy2 - fy0) * 0.22f, 0x00FFFFFFu
    );

    // 7. Crisp pixel Console Name centered inside the top banner bar (center & inner boxes)
    if (abs_rel < 1.35f) {
        float banner_mid_y = ((fy0 + fy1) * 0.5f + (b_yl + b_yr) * 0.5f) * 0.5f;
        float txt_scale = is_focused ? 1.45f : 1.05f;
        float text_y = banner_mid_y - BitmapFont::LineHeight(txt_scale) * 0.5f - 1.0f;
        DrawTextCentered(cx, text_y,
                         BitmapFont::Truncate(ConsoleBannerLabel(it), box_w - 22.0f, txt_scale),
                         txt_scale, is_focused ? 0xFFFFFFFFu : ModulateArgb(0xFFE6EDF3u, bright));
    }

    // 8. Favorite badge & crisp focus highlight rim on center hero box
    if (is_focused) {
        if (it.favorite) {
            DrawPill(fx1 - 30.0f, fy1 + 8.0f, "*", 1.35f, 0xCC0D1117u, kColWarning);
        }
        DrawRectOutline(fx0 - 2.0f, fy0 - 2.0f, (fx1 - fx0) + 4.0f, (fy2 - fy0) + 4.0f, 3.0f, accent_col);
    }
}

void DashboardUI::RenderCoverflow(const LibraryDb& db) {
    const std::vector<LibraryItem>& items = db.Items();
    if (filtered_indices_.empty()) {
        DrawTextCentered(640.0f, 330.0f, "No titles found in this category.", 2.2f, kColTextMuted);
        DrawTextCentered(640.0f, 372.0f, "Press LB/RB to switch categories or Back -> Rescan Drives.", 1.5f, kColTextMuted);
        return;
    }

    // Subtle open stage floor horizon gradient behind the 3D game boxes
    DrawRectGradientV(0.0f, 445.0f, 1280.0f, 223.0f, kColBgPrimary, 0xFF090D12u);
    DrawRect(80.0f, 524.0f, 1120.0f, 1.0f, WithAlphaArgb(kColBorder, 0x66u));

    const int count = static_cast<int>(filtered_indices_.size());
    int anchor = static_cast<int>(coverflow_visual_idx_ + 0.5f);
    if (anchor < 0) anchor = 0;
    if (anchor >= count) anchor = count - 1;

    // Render spacious 3D game disc boxes back-to-front around interpolated anchor (zero pop-in while scrolling)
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

    // Spacious focused title caption & shelf progress indicator below center 3D box
    const LibraryItem* cur = FocusedItem(db);
    if (cur) {
        DrawTextCentered(640.0f, 554.0f, BitmapFont::Truncate(cur->title, 980.0f, 2.35f), 2.35f, kColTextPrimary);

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
        DrawTextCentered(640.0f, 594.0f, meta, 1.45f, kColTextMuted);

        // Minimal pixel shelf scroll bar
        if (count > 1) {
            const float track_w = 340.0f;
            const float track_x = 640.0f - track_w * 0.5f;
            const float track_y = 632.0f;
            DrawRect(track_x, track_y, track_w, 4.0f, kColBgElevated);
            float frac = static_cast<float>(selected_index_) / static_cast<float>(count - 1);
            float thumb_w = track_w / static_cast<float>(count < 10 ? count : 10);
            if (thumb_w < 24.0f) thumb_w = 24.0f;
            float thumb_x = track_x + frac * (track_w - thumb_w);
            DrawRect(thumb_x, track_y - 1.0f, thumb_w, 6.0f, ConsoleAccentColor(*cur));
        }
    }
}

void DashboardUI::RenderBlades(const LibraryDb& db) {
    const std::vector<LibraryItem>& items = db.Items();
    // Classic Xbox 360 Blades-Inspired split: left vertical blade rail + right active title blade
    const float rail_x = 36.0f, rail_y = 114.0f, rail_w = 240.0f, rail_h = 540.0f;
    DrawRect(rail_x, rail_y, rail_w, rail_h, kColBgSecondary);
    DrawRectOutline(rail_x, rail_y, rail_w, rail_h, 2.0f, kColBorder);
    DrawRect(rail_x, rail_y, 6.0f, rail_h, kColAccent);

    for (int t = 0; t < kTabCount; ++t) {
        float by = rail_y + 18.0f + t * 58.0f;
        bool active = (t == active_tab_);
        DrawRect(rail_x + 14.0f, by, rail_w - 28.0f, 46.0f, active ? kColAccentSoft : kColBgElevated);
        if (active) DrawRect(rail_x + 14.0f, by, 5.0f, 46.0f, kColAccent);
        DrawText(rail_x + 28.0f, by + 15.0f, kTabLabels[t], 1.65f, active ? kColTextPrimary : kColTextMuted);
    }

    const float stage_x = 294.0f, stage_y = 114.0f, stage_w = 950.0f, stage_h = 540.0f;
    DrawRect(stage_x, stage_y, stage_w, stage_h, kColBgSecondary);
    DrawRectOutline(stage_x, stage_y, stage_w, stage_h, 2.0f, kColAccent);

    if (filtered_indices_.empty()) {
        DrawTextCentered(stage_x + stage_w * 0.5f, stage_y + 240.0f, "No titles in this blade.", 2.1f, kColTextMuted);
        return;
    }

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
        if (sel) DrawRect(stage_x + 18.0f, ry, 5.0f, 42.0f, kColAccent);
        DrawText(stage_x + 32.0f, ry + 13.0f, BitmapFont::Truncate(it.title, 390.0f, 1.55f),
                 1.55f, sel ? kColTextPrimary : kColTextMuted);
        DrawText(stage_x + 432.0f, ry + 14.0f, BitmapFont::Truncate(it.console_name, 98.0f, 1.2f),
                 1.2f, ConsoleAccentColor(it));
    }

    // Right half of blade: focused boxart spotlight + quick specs
    const LibraryItem* cur = FocusedItem(db);
    if (cur) {
        const float px = stage_x + 566.0f, py = stage_y + 24.0f;
        TextureHandle cover = tex_cache_.GetOrLoadCover(*cur);
        if (cover) {
            DrawTexturedQuad(px + 48.0f, py, 260.0f, 345.0f, cover, 0xFFFFFFFF);
        } else {
            DrawRectGradientV(px + 48.0f, py, 260.0f, 345.0f, kColBgElevated, kColBgPrimary);
            DrawRectOutline(px + 48.0f, py, 260.0f, 345.0f, 2.0f, kColAccent);
            DrawTextCentered(px + 178.0f, py + 150.0f, cur->console_name, 1.7f, ConsoleAccentColor(*cur));
        }
        DrawTextCentered(px + 178.0f, py + 368.0f, BitmapFont::Truncate(cur->title, 340.0f, 1.9f), 1.9f, kColTextPrimary);
        std::string info = cur->console_name + "  |  " + FormatSizeHuman(cur->size_bytes);
        if (cur->disc_count > 1) {
            char dbuf[32];
            C360_SNPRINTF(dbuf, sizeof(dbuf), "  |  %u Discs", static_cast<unsigned int>(cur->disc_count));
            info += dbuf;
        }
        DrawTextCentered(px + 178.0f, py + 402.0f, info, 1.35f, kColTextMuted);
        if (!cur->custom_category.empty()) {
            DrawPill(px + 112.0f, py + 432.0f, "Category: " + cur->custom_category, 1.3f, kColAccentSoft, kColAccent);
        }
    }
}

void DashboardUI::RenderDetailSheet(const LibraryDb& db) {
    const LibraryItem* it = FocusedItem(db);
    if (!it) return;

    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);

    const float mx = 190.0f, my = 115.0f, mw = 900.0f, mh = 490.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    // Left cover art box preview with console top banner bar
    const float cov_x = mx + 32.0f, cov_y = my + 32.0f, cov_w = 236.0f, cov_h = 326.0f;
    u32 d_banner = ConsoleBannerColor(*it);
    u32 d_accent = ConsoleAccentColor(*it);
    DrawRect(cov_x, cov_y, cov_w, 36.0f, d_banner);
    DrawRect(cov_x, cov_y + 33.0f, cov_w, 3.0f, d_accent);
    DrawTextCentered(cov_x + cov_w * 0.5f, cov_y + 11.0f,
                     BitmapFont::Truncate(ConsoleBannerLabel(*it), cov_w - 16.0f, 1.35f),
                     1.35f, kColTextPrimary);
    TextureHandle cover = tex_cache_.GetOrLoadCover(*it);
    if (cover) {
        float u0, v0, u1, v1;
        ComputeCoverFitUV(tex_cache_.GetCoverAspect(it->id), cov_w / (cov_h - 36.0f), u0, v0, u1, v1);
        DrawSkewedQuadUV(cov_x, cov_y + 36.0f, cov_x + cov_w, cov_y + 36.0f,
                         cov_x, cov_y + cov_h, cov_x + cov_w, cov_y + cov_h, u0, v0, u1, v1, cover, 0xFFFFFFFF);
    } else {
        DrawRectGradientV(cov_x, cov_y + 36.0f, cov_w, cov_h - 36.0f, kColBgElevated, kColBgPrimary);
        DrawTextCentered(cov_x + cov_w * 0.5f, cov_y + 180.0f, it->console_name, 1.55f, d_accent);
    }
    DrawRectOutline(cov_x, cov_y, cov_w, cov_h, 2.0f, d_accent);

    // Right metadata column
    float rx = mx + 296.0f;
    DrawText(rx, my + 32.0f, BitmapFont::Truncate(it->title, 570.0f, 2.3f), 2.3f, kColTextPrimary);
    DrawPill(rx, my + 70.0f, it->console_name, 1.5f, kColBgElevated, ConsoleAccentColor(*it));
    DrawPill(rx + 180.0f, my + 70.0f, LaunchKindToString(it->launch_kind), 1.5f, kColBgElevated, kColTextMuted);
    if (it->launch_kind == LAUNCH_SALVIA_ROM) {
        u32 badge_col = (salvia_backend_.status == SALVIA_STATUS_DIRECT_BOOT)
            ? kColXboxGreen
            : (salvia_backend_.status == SALVIA_STATUS_STOCK_UNPATCHED ? kColWarning : kColDanger);
        DrawPill(rx + 280.0f, my + 70.0f, salvia_backend_.status_label, 1.4f, kColBgElevated, badge_col);
    }

    char line[256];
    float ly = my + 122.0f;
    if (it->title_id != 0) {
        C360_SNPRINTF(line, sizeof(line), "Title ID : %08X   Media ID : %08X", it->title_id, it->media_id);
        DrawText(rx, ly, line, 1.5f, kColTextPrimary);
        ly += 28.0f;
    }
    if (it->launch_kind == LAUNCH_SALVIA_ROM) {
        std::string core_name = ResolveSalviaCoreForConsole(it->console_key, consoles_);
        if (core_name.empty()) core_name = "Salvia Default";
        C360_SNPRINTF(line, sizeof(line), "Core     : %s   Auto-Resume: %s",
                      core_name.c_str(), salvia_auto_resume_ ? "On" : "Off");
        DrawText(rx, ly, line, 1.45f, kColTextPrimary);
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
    DrawText(rx, ly, line, 1.5f, it->disc_count > 1 ? kColAccent : kColTextMuted);
    ly += 28.0f;

    if (it->dlc_count > 0 || it->tu_count > 0) {
        C360_SNPRINTF(line, sizeof(line), "Add-ons  : %u DLC   |   %u Title Update(s)",
                      static_cast<unsigned int>(it->dlc_count),
                      static_cast<unsigned int>(it->tu_count));
        DrawText(rx, ly, line, 1.5f, kColXboxGreen);
        ly += 28.0f;
    }

    C360_SNPRINTF(line, sizeof(line), "Played   : %u time(s)   Favorite: %s   Cat: %s [Y]",
                  static_cast<unsigned int>(it->play_count),
                  it->favorite ? "Yes" : "No",
                  it->custom_category.empty() ? "None" : it->custom_category.c_str());
    DrawText(rx, ly, line, 1.45f, kColTextMuted);
    ly += 30.0f;

    if (it->launch_kind == LAUNCH_SALVIA_ROM && salvia_backend_.status != SALVIA_STATUS_DIRECT_BOOT) {
        DrawText(rx, ly, BitmapFont::Truncate(salvia_backend_.status_detail, 570.0f, 1.25f),
                 1.25f, salvia_backend_.status == SALVIA_STATUS_MISSING ? kColDanger : kColWarning);
        ly += 24.0f;
    }

    DrawText(rx, ly, "Path:", 1.35f, kColTextMuted);
    DrawText(rx, ly + 22.0f, BitmapFont::Truncate(it->launch_path, 570.0f, 1.35f), 1.35f, kColAccent);
    DrawText(rx, my + mh - 102.0f,
             "[LT] Trainers / Salvia Cheats   |   [RT] LiNK / XLink Kai System Link",
             1.3f, kColTextMuted);

    // Interactive action buttons at bottom of sheet
    bool is_tu_capable = (it->title_id != 0 && (it->category == CAT_XBOX360 || it->category == CAT_XBLA));
    const char* btn_labels[4] = {
        "Play Title",
        it->favorite ? "Unfavorite" : "Favorite",
        is_tu_capable ? "Updates/DLC" : "Scrape Art",
        "Close"
    };
    for (int i = 0; i < 4; ++i) {
        float bx = rx + i * 145.0f;
        float by = my + mh - 74.0f;
        bool active = (i == detail_btn_index_);
        u32 bg = active ? (i == 0 ? kColXboxGreen : kColAccent) : kColBgElevated;
        u32 fg = active ? kColBgPrimary : kColTextPrimary;
        DrawRect(bx, by, 134.0f, 44.0f, bg);
        DrawTextCentered(bx + 67.0f, by + 15.0f, btn_labels[i], 1.45f, fg);
    }
}

void DashboardUI::RenderQuickMenu() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);

    const float mx = 350.0f, my = 28.0f, mw = 580.0f, mh = 636.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);
    DrawText(mx + 22.0f, my + 14.0f, "System & Quick Menu", 1.9f, kColTextPrimary);

    const char* next_layout = (layout_ == LAYOUT_COVERFLOW) ? "3D Boxes -> Grid"
        : (layout_ == LAYOUT_GRID ? "Grid -> Blades" : "Blades -> 3D Boxes");

    std::string pc_tag = companion_status_.connected
        ? (" [" + (companion_status_.os_name.empty() ? std::string("Online") : companion_status_.os_name) + "]")
        : (wishlist_count_ > 0 ? " [Offline / Wishlist]" : " [Offline]");

    char q_tag[48];
    C360_SNPRINTF(q_tag, sizeof(q_tag), " [%d active, %d queued]",
                  queue_snap_.active_count, queue_snap_.queued_count);

    std::string stream_tag = (stream_cfg_.audio_enabled || stream_cfg_.video_enabled) ? " [LIVE]" : "";

    std::string labels[18];
    labels[0]  = std::string("Layout: ") + next_layout;
    labels[1]  = "Theme & Skin: " + theme_.name;
    labels[2]  = "Sort By: " + sort_mode_;
    labels[3]  = "Filter Retro Console...";
    labels[4]  = "PC Companion Pairing (Win/macOS)..." + pc_tag;
    labels[5]  = "Discover (Internet Archive & Packs)...";
    labels[6]  = std::string("Download Queue...") + q_tag;
    labels[7]  = "AI Chat Assistant (PC Companion)...";
    labels[8]  = "Audio (Bluetooth Bridge) & Video Stream..." + stream_tag;
    labels[9]  = "LiNK / XLink Kai System Link...";
    labels[10] = std::string("Salvia Auto-Resume State: ") + (salvia_auto_resume_ ? "On" : "Off");
    labels[11] = "File Manager (Dual-Pane)...";
    labels[12] = "Hardware Temps, Fan & FTP...";
    labels[13] = "DashLaunch (launch.ini) Editor...";
    labels[14] = "Scrape Missing Covers (XboxUnity/Libretro)";
    labels[15] = "Add Custom Scan Path...";
    labels[16] = "Rescan All Drives";
    labels[17] = "Exit to System Dashboard";

    const int visible_menu = 15;
    int menu_start = (quick_menu_index_ >= visible_menu) ? (quick_menu_index_ - visible_menu + 1) : 0;
    for (int r = 0; r < visible_menu && (menu_start + r) < 18; ++r) {
        int i = menu_start + r;
        float iy = my + 46.0f + r * 35.0f;
        bool sel = (i == quick_menu_index_);
        DrawRect(mx + 18.0f, iy, mw - 36.0f, 30.0f, sel ? kColAccentSoft : kColBgElevated);
        if (sel) DrawRect(mx + 18.0f, iy, 4.0f, 30.0f, kColAccent);
        DrawText(mx + 32.0f, iy + 8.0f, BitmapFont::Truncate(labels[i], mw - 64.0f, 1.35f),
                 1.35f, sel ? kColTextPrimary : kColTextMuted);
    }

    // Salvia + PC Companion status footer inside Quick Menu
    u32 s_col = (salvia_backend_.status == SALVIA_STATUS_DIRECT_BOOT)
        ? kColXboxGreen
        : (salvia_backend_.status == SALVIA_STATUS_STOCK_UNPATCHED ? kColWarning : kColDanger);
    DrawRect(mx + 18.0f, my + mh - 40.0f, mw - 36.0f, 28.0f, kColBgPrimary);
    std::string footer_info = "Salvia: " + salvia_backend_.status_label + "   |   " +
        (companion_status_.connected ? companion_status_.badge_text : std::string("PC Companion: Offline"));
    DrawText(mx + 28.0f, my + mh - 31.0f, BitmapFont::Truncate(footer_info, mw - 56.0f, 1.25f), 1.25f, s_col);
}

void DashboardUI::RenderFileManager() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    const float mx = 48.0f, my = 56.0f, mw = 1184.0f, mh = 594.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);
    DrawText(mx + 22.0f, my + 16.0f, "Dual-Pane File Manager", 2.0f, kColTextPrimary);
    DrawText(mx + 340.0f, my + 22.0f,
             "[A] Open/XEX [B] Up [LB/RB] Pane [X] Copy [Y] Move [LT] Ren [RT] Mkdir [Start] Del [Back] Close",
             1.2f, kColTextMuted);

    if (!file_manager_) return;

    const float pane_w = 564.0f;
    const float pane_h = 516.0f;
    for (int p = 0; p < 2; ++p) {
        const FilePane& pane = file_manager_->Pane(p);
        bool active = (file_manager_->ActivePaneIndex() == p);
        float px = mx + 18.0f + p * (pane_w + 20.0f);
        float py = my + 58.0f;

        DrawRect(px, py, pane_w, pane_h, kColBgPrimary);
        DrawRectOutline(px, py, pane_w, pane_h, active ? 2.5f : 1.0f, active ? kColAccent : kColBorder);

        DrawRect(px, py, pane_w, 38.0f, active ? kColAccentSoft : kColBgElevated);
        std::string hdr = BitmapFont::Truncate(pane.drive_label, 380.0f, 1.4f);
        DrawText(px + 12.0f, py + 11.0f, hdr, 1.4f, active ? kColTextPrimary : kColTextMuted);
        if (pane.drive_total_bytes > 0) {
            std::string sp = FormatSizeHuman(pane.drive_free_bytes) + " free";
            DrawText(px + pane_w - 150.0f, py + 12.0f, sp, 1.3f, kColXboxGreen);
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
            DrawText(px + 14.0f, ry + 10.0f,
                     BitmapFont::Truncate(prefix + e.name, 410.0f, 1.4f),
                     1.4f, e.is_dir ? kColAccent : kColTextPrimary);
            if (!e.is_dir) {
                DrawText(px + pane_w - 120.0f, ry + 10.0f, FormatSizeHuman(e.size_bytes), 1.3f, kColTextMuted);
            }
        }
    }
}

void DashboardUI::RenderSystemHardware() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    const float mx = 220.0f, my = 86.0f, mw = 840.0f, mh = 540.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);
    DrawText(mx + 26.0f, my + 22.0f, "Hardware Monitor, SMC Fan Control & FTP Server", 2.0f, kColTextPrimary);

    // Live telemetry readout grid
    char buf[160];
    C360_SNPRINTF(
        buf, sizeof(buf),
        "CPU: %.1f C    GPU: %.1f C    eDRAM: %.1f C    Case: %.1f C",
        telemetry_.cpu_temp_c, telemetry_.gpu_temp_c, telemetry_.edram_temp_c, telemetry_.case_temp_c
    );
    DrawRect(mx + 24.0f, my + 66.0f, mw - 48.0f, 44.0f, kColBgPrimary);
    DrawText(mx + 38.0f, my + 80.0f, buf, 1.55f, kColXboxGreen);

    C360_SNPRINTF(
        buf, sizeof(buf),
        "RAM Free: %u / %u MB    IP: %s    Active Fan: %d%%    FTP Clients: %d (%s)",
        static_cast<unsigned int>(telemetry_.ram_free_mb),
        static_cast<unsigned int>(telemetry_.ram_total_mb),
        telemetry_.ip_address.c_str(),
        telemetry_.active_fan_percent,
        ftp_clients_,
        FormatSizeHuman(ftp_bytes_).c_str()
    );
    DrawRect(mx + 24.0f, my + 118.0f, mw - 48.0f, 38.0f, kColBgPrimary);
    DrawText(mx + 38.0f, my + 130.0f, buf, 1.38f, kColTextMuted);

    std::string rows[6];
    rows[0] = std::string("Fan Control Mode       : ") + (fan_policy_.manual_override ? "Manual Override" : "Target Temp Curve");
    C360_SNPRINTF(buf, sizeof(buf), "Manual Fan Speed       : %d%%  (safe min %d%%)", fan_policy_.manual_percent, kSmcMinSafeFanPercent);
    rows[1] = buf;
    C360_SNPRINTF(buf, sizeof(buf), "Target CPU Temp        : %d C", fan_policy_.target_cpu_c);
    rows[2] = buf;
    C360_SNPRINTF(buf, sizeof(buf), "Target GPU Temp        : %d C", fan_policy_.target_gpu_c);
    rows[3] = buf;
    C360_SNPRINTF(buf, sizeof(buf), "Target eDRAM Temp      : %d C", fan_policy_.target_edram_c);
    rows[4] = buf;
    C360_SNPRINTF(buf, sizeof(buf), "Built-in FTP Server    : %s  (port %d, user %s)",
                  ftp_running_ ? "RUNNING" : "STOPPED", ftp_port_, ftp_user_.c_str());
    rows[5] = buf;

    for (int i = 0; i < 6; ++i) {
        float iy = my + 176.0f + i * 50.0f;
        bool sel = (i == hw_menu_index_);
        DrawRect(mx + 24.0f, iy, mw - 48.0f, 42.0f, sel ? kColAccentSoft : kColBgElevated);
        if (sel) DrawRect(mx + 24.0f, iy, 4.0f, 42.0f, kColAccent);
        DrawText(mx + 40.0f, iy + 13.0f, rows[i], 1.55f, sel ? kColTextPrimary : kColTextMuted);
    }

    DrawText(mx + 26.0f, my + mh - 36.0f,
             "[Left/Right] Adjust Value   [A] Toggle   [B] Close (settings auto-saved)",
             1.35f, kColTextMuted);
}

void DashboardUI::RenderLaunchIniEditor() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    const float mx = 160.0f, my = 56.0f, mw = 960.0f, mh = 594.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);
    DrawText(mx + 26.0f, my + 18.0f, "DashLaunch (launch.ini) & Live Anti-Ban Editor", 1.95f, kColTextPrimary);

    if (!launch_ini_) return;
    LiveSafetyReport lsr = launch_ini_->EvaluateLiveSafety();
    DrawPill(mx + mw - 220.0f, my + 18.0f, lsr.badge_text, 1.35f,
             lsr.is_safe ? 0xFF193524 : 0xFF4A1515,
             lsr.is_safe ? kColXboxGreen : kColDanger);

    DrawText(mx + 26.0f, my + 52.0f,
             BitmapFont::Truncate(lsr.summary + "  (" + launch_ini_->SourcePath() + ")", mw - 52.0f, 1.32f),
             1.32f, lsr.is_safe ? kColXboxGreen : kColDanger);

    std::string rows[15];
    rows[0]  = "Default Boot     : " + launch_ini_->DefaultBootPath();
    std::string p1 = launch_ini_->GetPlugin(1);
    rows[1]  = "plugin1          : " + (p1.empty() ? std::string("(none — press A for hidmouse.xex)") : p1);
    rows[2]  = std::string("liveblock        : ") + (launch_ini_->LiveBlock()   ? "true  (Anti-Ban ON)" : "FALSE (BAN RISK!)");
    rows[3]  = std::string("livestrong       : ") + (launch_ini_->LiveStrong()  ? "true  (Telemetry Blocked)" : "FALSE (BAN RISK!)");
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
                         (i == 3 && !launch_ini_->LiveStrong()) ||
                         (i == 4 && !launch_ini_->NoUpdater());
        u32 bg = sel ? (i == 14 ? kColXboxGreen : (is_danger ? 0xFF5A1D1D : kColAccentSoft)) : kColBgElevated;
        u32 fg = sel ? (i == 14 ? kColBgPrimary : kColTextPrimary) : (is_danger ? kColDanger : kColTextMuted);
        DrawRect(mx + 24.0f, iy, mw - 48.0f, 38.0f, bg);
        if (sel && i != 14) DrawRect(mx + 24.0f, iy, 4.0f, 38.0f, is_danger ? kColDanger : kColAccent);
        DrawText(mx + 40.0f, iy + 11.0f, BitmapFont::Truncate(rows[i], mw - 96.0f, 1.42f), 1.42f, fg);
    }

    DrawText(mx + 26.0f, my + mh - 36.0f,
             "[A / Left / Right] Toggle   [Y] Harden Anti-Ban Defaults & Save   [B] Close",
             1.35f, kColTextMuted);
}

void DashboardUI::RenderRetroPicker() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);

    const float mx = 420.0f, my = 120.0f, mw = 440.0f, mh = 470.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);
    DrawText(mx + 24.0f, my + 20.0f, "Select Retro System", 2.0f, kColTextPrimary);

    int total = 1 + static_cast<int>(retro_console_keys_.size());
    int visible = 9;
    int start = (retro_pick_index_ >= visible) ? (retro_pick_index_ - visible + 1) : 0;

    for (int row = 0; row < visible && (start + row) < total; ++row) {
        int idx = start + row;
        std::string label = (idx == 0) ? "All Retro Consoles" : retro_console_keys_[static_cast<size_t>(idx - 1)];
        float iy = my + 66.0f + row * 42.0f;
        bool sel = (idx == retro_pick_index_);
        DrawRect(mx + 20.0f, iy, mw - 40.0f, 36.0f, sel ? kColAccentSoft : kColBgElevated);
        DrawText(mx + 34.0f, iy + 11.0f, label, 1.55f, sel ? kColTextPrimary : kColTextMuted);
    }
}

void DashboardUI::RenderThemePicker() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    const float mx = 340.0f, my = 110.0f, mw = 600.0f, mh = 480.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);
    DrawText(mx + 24.0f, my + 20.0f, "Themes & Layouts (Live Preview)", 2.0f, kColTextPrimary);
    DrawText(mx + 24.0f, my + 50.0f, "Apps/360Central/themes/*.json   |   [A] Apply   [B] Cancel", 1.3f, kColTextMuted);

    if (!theme_mgr_) return;
    const std::vector<ThemeDefinition>& list = theme_mgr_->Themes();
    for (size_t i = 0; i < list.size() && i < 8; ++i) {
        float iy = my + 86.0f + static_cast<float>(i) * 46.0f;
        bool sel = (static_cast<int>(i) == theme_pick_index_);
        DrawRect(mx + 20.0f, iy, mw - 40.0f, 40.0f, sel ? kColAccentSoft : kColBgElevated);
        if (sel) DrawRect(mx + 20.0f, iy, 4.0f, 40.0f, kColAccent);
        DrawRect(mx + 34.0f, iy + 10.0f, 20.0f, 20.0f, list[i].col_accent);
        DrawRect(mx + 58.0f, iy + 10.0f, 20.0f, 20.0f, list[i].col_bg_primary);
        std::string line = list[i].name + "   [" + list[i].default_layout + "]";
        DrawText(mx + 90.0f, iy + 13.0f, BitmapFont::Truncate(line, 460.0f, 1.5f),
                 1.5f, sel ? kColTextPrimary : kColTextMuted);
    }
}

void DashboardUI::RenderTitleUpdatesDlc() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    const float mx = 140.0f, my = 72.0f, mw = 1000.0f, mh = 568.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    char hdr[160];
    C360_SNPRINTF(hdr, sizeof(hdr), "Title Updates & DLC — %s (%08X / %08X)",
                  tu_title_.c_str(), tu_title_id_, tu_media_id_);
    DrawText(mx + 24.0f, my + 18.0f, BitmapFont::Truncate(hdr, mw - 48.0f, 1.85f), 1.85f, kColTextPrimary);

    const char* sec_labels[3] = {
        "Installed TUs (000B0000)",
        "XboxUnity Online TUs",
        "Installed DLC (00000002)"
    };
    for (int s = 0; s < 3; ++s) {
        float sx = mx + 24.0f + s * 316.0f;
        bool active = (s == tu_dlc_section_);
        DrawRect(sx, my + 56.0f, 304.0f, 36.0f, active ? kColAccentSoft : kColBgElevated);
        if (active) DrawRect(sx, my + 89.0f, 304.0f, 3.0f, kColAccent);
        DrawTextCentered(sx + 152.0f, my + 67.0f, sec_labels[s], 1.4f, active ? kColTextPrimary : kColTextMuted);
    }

    const float list_y = my + 106.0f;
    if (tu_dlc_section_ == 0) {
        if (tu_installed_.empty()) {
            DrawTextCentered(mx + mw * 0.5f, list_y + 140.0f, "No installed Title Updates found. Press [X] to query XboxUnity.", 1.55f, kColTextMuted);
        } else {
            for (size_t i = 0; i < tu_installed_.size() && i < 9; ++i) {
                const InstalledTitleUpdate& tu = tu_installed_[i];
                float ry = list_y + static_cast<float>(i) * 42.0f;
                bool sel = (static_cast<int>(i) == tu_dlc_index_);
                DrawRect(mx + 24.0f, ry, mw - 48.0f, 36.0f, sel ? kColAccentSoft : kColBgElevated);
                DrawPill(mx + 34.0f, ry + 6.0f, tu.enabled ? "ACTIVE" : "OFF", 1.2f,
                         kColBgPrimary, tu.enabled ? kColXboxGreen : kColWarning);
                std::string label = tu.display_name + " (" + tu.filename + ")  " + FormatSizeHuman(tu.size_bytes);
                DrawText(mx + 122.0f, ry + 11.0f, BitmapFont::Truncate(label, mw - 160.0f, 1.4f),
                         1.4f, sel ? kColTextPrimary : kColTextMuted);
            }
        }
    } else if (tu_dlc_section_ == 1) {
        if (tu_remote_.empty()) {
            DrawTextCentered(mx + mw * 0.5f, list_y + 140.0f, "Press [X] to fetch available Title Updates from XboxUnity.", 1.55f, kColTextMuted);
        } else {
            for (size_t i = 0; i < tu_remote_.size() && i < 9; ++i) {
                const RemoteTitleUpdate& rtu = tu_remote_[i];
                float ry = list_y + static_cast<float>(i) * 42.0f;
                bool sel = (static_cast<int>(i) == tu_dlc_index_);
                DrawRect(mx + 24.0f, ry, mw - 48.0f, 36.0f, sel ? kColAccentSoft : kColBgElevated);
                DrawPill(mx + 34.0f, ry + 6.0f, rtu.media_id_match ? "MATCH" : "OTHER", 1.2f,
                         kColBgPrimary, rtu.media_id_match ? kColXboxGreen : kColTextMuted);
                std::string label = rtu.display_name + "  v" + rtu.version + "  " + FormatSizeHuman(rtu.size_bytes);
                DrawText(mx + 122.0f, ry + 11.0f, BitmapFont::Truncate(label, mw - 160.0f, 1.4f),
                         1.4f, sel ? kColTextPrimary : kColTextMuted);
            }
        }
    } else {
        if (dlc_installed_.empty()) {
            DrawTextCentered(mx + mw * 0.5f, list_y + 140.0f, "No installed DLC packages found in 00000002.", 1.55f, kColTextMuted);
        } else {
            for (size_t i = 0; i < dlc_installed_.size() && i < 9; ++i) {
                const InstalledDlcItem& dlc = dlc_installed_[i];
                float ry = list_y + static_cast<float>(i) * 42.0f;
                bool sel = (static_cast<int>(i) == tu_dlc_index_);
                DrawRect(mx + 24.0f, ry, mw - 48.0f, 36.0f, sel ? kColAccentSoft : kColBgElevated);
                std::string label = dlc.display_name + "   (" + FormatSizeHuman(dlc.size_bytes) + ")";
                DrawText(mx + 36.0f, ry + 11.0f, BitmapFont::Truncate(label, mw - 72.0f, 1.45f),
                         1.45f, sel ? kColTextPrimary : kColTextMuted);
            }
        }
    }

    if (!tu_status_note_.empty()) {
        DrawText(mx + 24.0f, my + mh - 68.0f, BitmapFont::Truncate(tu_status_note_, mw - 48.0f, 1.35f), 1.35f, kColXboxGreen);
    }
    DrawText(mx + 24.0f, my + mh - 38.0f,
             "[LB/RB] Switch Tab   [X] Query XboxUnity   [A] Toggle / Download & Install   [B] Back",
             1.35f, kColTextMuted);
}

void DashboardUI::RenderCompanionOverlay() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    const float mx = 140.0f, my = 66.0f, mw = 1000.0f, mh = 576.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    DrawText(mx + 26.0f, my + 18.0f, "Windows & macOS PC Companion Bridge", 2.0f, kColTextPrimary);
    std::string state_badge = companion_status_.connected
        ? (companion_status_.badge_text.empty() ? std::string("PC Connected") : companion_status_.badge_text)
        : "Not Connected";
    DrawPill(mx + mw - 280.0f, my + 18.0f, state_badge, 1.4f,
             companion_status_.connected ? 0xFF193524 : kColBgElevated,
             companion_status_.connected ? kColXboxGreen : kColWarning);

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
        DrawText(mx + 38.0f, my + 74.0f, BitmapFont::Truncate(info, mw - 80.0f, 1.45f), 1.45f, kColXboxGreen);
    } else {
        C360_SNPRINTF(
            info, sizeof(info),
            "Configured Host: %s:%d   (Enable Companion Server on Windows/macOS 360Central & press [X] to scan LAN)",
            companion_configured_host_.empty() ? "(none)" : companion_configured_host_.c_str(),
            companion_configured_port_
        );
        DrawText(mx + 38.0f, my + 74.0f, BitmapFont::Truncate(info, mw - 80.0f, 1.38f), 1.38f, kColTextMuted);
    }

    char wline[160];
    C360_SNPRINTF(
        wline, sizeof(wline),
        "Offline PC Wishlist (pending_pc_queue.json): %d queued item(s)   |   Press [LB] to Sync & Start on PC",
        wishlist_count_
    );
    DrawText(mx + 38.0f, my + 108.0f, wline, 1.4f, wishlist_count_ > 0 ? kColWarning : kColTextMuted);

    // Discovered LAN hosts list
    DrawText(mx + 26.0f, my + 160.0f, "Discovered 360Central PC/Mac Hosts on LAN (UDP 36000):", 1.55f, kColTextPrimary);
    const float list_y = my + 194.0f;
    if (discovered_hosts_.empty()) {
        DrawRect(mx + 24.0f, list_y, mw - 48.0f, 250.0f, kColBgPrimary);
        DrawTextCentered(mx + mw * 0.5f, list_y + 92.0f,
                         "No LAN hosts scanned yet. Press [X] to Auto-Discover or [Y] for Manual IP.",
                         1.5f, kColTextMuted);
        DrawTextCentered(mx + mw * 0.5f, list_y + 128.0f,
                         "Then press [A] and enter the 6-digit PIN shown in 360Central on your Windows or macOS PC.",
                         1.35f, kColAccent);
    } else {
        for (size_t i = 0; i < discovered_hosts_.size() && i < 6; ++i) {
            const DiscoveredCompanionHost& h = discovered_hosts_[i];
            float ry = list_y + static_cast<float>(i) * 44.0f;
            bool sel = (static_cast<int>(i) == companion_host_index_);
            DrawRect(mx + 24.0f, ry, mw - 48.0f, 38.0f, sel ? kColAccentSoft : kColBgElevated);
            if (sel) DrawRect(mx + 24.0f, ry, 4.0f, 38.0f, kColAccent);
            DrawPill(mx + 36.0f, ry + 7.0f, h.os_name.empty() ? "PC" : h.os_name, 1.25f, kColBgPrimary, kColXboxGreen);
            char hline[200];
            C360_SNPRINTF(hline, sizeof(hline), "%s   (%s:%d)   AI: %s",
                          h.name.c_str(), h.host_ip.c_str(), h.http_port,
                          h.ai_enabled ? h.ai_model.c_str() : "Off");
            DrawText(mx + 148.0f, ry + 11.0f, BitmapFont::Truncate(hline, mw - 188.0f, 1.45f),
                     1.45f, sel ? kColTextPrimary : kColTextMuted);
        }
    }

    if (!companion_note_.empty()) {
        DrawText(mx + 26.0f, my + mh - 70.0f, BitmapFont::Truncate(companion_note_, mw - 52.0f, 1.38f), 1.38f, kColAccent);
    }
    DrawText(mx + 26.0f, my + mh - 36.0f,
             "[X] Scan LAN   [Y] Manual IP   [A] Pair 6-Digit PIN   [LB] Sync Wishlist   [Start] Unpair   [B] Close",
             1.32f, kColTextMuted);
}

void DashboardUI::RenderDiscoverOverlay() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    const float mx = 90.0f, my = 56.0f, mw = 1100.0f, mh = 594.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    std::string mode_lbl = (discover_view_level_ == 0) ? "Search"
        : (discover_view_level_ == 1 ? ("Files: " + discover_active_id_)
                                     : ("ZIP Pack: " + discover_active_archive_));
    DrawText(mx + 24.0f, my + 16.0f, "Discover (Internet Archive) - " + BitmapFont::Truncate(mode_lbl, 520.0f, 1.85f),
             1.85f, kColTextPrimary);

    std::string sys_pill = std::string("Console [LB/RB]: ") + kDiscoverConsoleLabels[discover_console_idx_];
    DrawPill(mx + mw - 310.0f, my + 16.0f, sys_pill, 1.35f, kColAccentSoft, kColAccent);

    std::string qline = "Query: " + (discover_query_.empty() ? std::string("(Press [Y] to search)") : discover_query_);
    DrawText(mx + 24.0f, my + 52.0f, BitmapFont::Truncate(qline, 700.0f, 1.4f), 1.4f, kColTextMuted);
    DrawPill(mx + mw - 270.0f, my + 48.0f,
             companion_status_.connected ? "PC Companion Ready" : "PC Offline (Heavy Files Gated)",
             1.25f,
             companion_status_.connected ? 0xFF193524 : 0xFF3A2D12,
             companion_status_.connected ? kColXboxGreen : kColWarning);

    const float list_y = my + 88.0f;
    if (discover_items_.empty()) {
        DrawRect(mx + 24.0f, list_y, mw - 48.0f, 410.0f, kColBgPrimary);
        DrawTextCentered(mx + mw * 0.5f, list_y + 165.0f,
                         "Press [Y] to search Internet Archive titles, ROM packs & ISOs.",
                         1.65f, kColTextMuted);
        DrawTextCentered(mx + mw * 0.5f, list_y + 205.0f,
                         "Heavy Xbox 360 / OG Xbox ISOs, .7z/.rar & >= 150 MB files require a Windows/macOS PC Companion (or Save to Wishlist).",
                         1.32f, kColAccent);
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
            DrawPill(mx + 34.0f, ry + 6.0f, badge, 1.15f, kColBgPrimary, bcol);

            std::string name = !it.filename.empty() ? it.filename : it.title;
            DrawText(mx + 132.0f, ry + 11.0f, BitmapFont::Truncate(name, mw - 310.0f, 1.42f),
                     1.42f, sel ? kColTextPrimary : kColTextMuted);
            if (it.size_bytes > 0) {
                DrawText(mx + mw - 155.0f, ry + 11.0f, FormatSizeHuman(it.size_bytes), 1.32f, kColTextMuted);
            }
        }
    }

    if (!discover_note_.empty()) {
        DrawText(mx + 24.0f, my + mh - 68.0f, BitmapFont::Truncate(discover_note_, mw - 48.0f, 1.35f), 1.35f, kColXboxGreen);
    }
    DrawText(mx + 24.0f, my + mh - 36.0f,
             "[Y] Search   [LB/RB] Console   [A] Open / Browse Pack / Download   [X] Queue/Wishlist   [B] Back",
             1.32f, kColTextMuted);

    // Heavy-File Gate modal overlay when a heavy ISO / .7z / >= 150 MB file is selected without a PC Companion
    if (discover_gate_active_) {
        const float gx = 210.0f, gy = 190.0f, gw = 860.0f, gh = 300.0f;
        DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, 0xBB06090F);
        DrawRect(gx, gy, gw, gh, kColBgSecondary);
        DrawRectOutline(gx, gy, gw, gh, 3.0f, kColWarning);
        DrawText(gx + 26.0f, gy + 22.0f, "Windows / macOS PC Companion Required", 2.0f, kColWarning);
        DrawText(gx + 26.0f, gy + 66.0f,
                 BitmapFont::Truncate(discover_gate_item_.filename + " (" + FormatSizeHuman(discover_gate_item_.size_bytes) + ")", gw - 52.0f, 1.5f),
                 1.5f, kColTextPrimary);
        DrawText(gx + 26.0f, gy + 106.0f,
                 BitmapFont::Truncate(discover_gate_decision_.reason, gw - 52.0f, 1.38f),
                 1.38f, kColTextMuted);
        DrawText(gx + 26.0f, gy + 144.0f,
                 "Save this title to your Xbox 360 PC Wishlist so 360Central on Windows/macOS downloads, converts & pushes it automatically next time it connects.",
                 1.32f, kColAccent);

        DrawRect(gx + 26.0f, gy + gh - 74.0f, 280.0f, 44.0f, kColXboxGreen);
        DrawTextCentered(gx + 166.0f, gy + gh - 58.0f, "[A] Save to PC Wishlist", 1.5f, kColBgPrimary);
        DrawRect(gx + 324.0f, gy + gh - 74.0f, 280.0f, 44.0f, kColAccent);
        DrawTextCentered(gx + 464.0f, gy + gh - 58.0f, "[X] Pair PC Companion", 1.5f, kColBgPrimary);
        DrawRect(gx + 622.0f, gy + gh - 74.0f, 212.0f, 44.0f, kColBgElevated);
        DrawTextCentered(gx + 728.0f, gy + gh - 58.0f, "[B] Cancel", 1.5f, kColTextPrimary);
    }
}

void DashboardUI::RenderQueueOverlay() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    const float mx = 120.0f, my = 66.0f, mw = 1040.0f, mh = 576.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    DrawText(mx + 26.0f, my + 18.0f, "Live PC Download, Conversion & FTP Queue", 2.0f, kColTextPrimary);
    DrawPill(mx + mw - 210.0f, my + 18.0f,
             queue_snap_.paused ? "QUEUE PAUSED" : "QUEUE ACTIVE",
             1.4f,
             queue_snap_.paused ? 0xFF3A2D12 : 0xFF193524,
             queue_snap_.paused ? kColWarning : kColXboxGreen);

    char summary[160];
    C360_SNPRINTF(
        summary, sizeof(summary),
        "Active: %d   |   Queued: %d   |   Completed: %d   |   Errors: %d   |   Offline Wishlist: %d",
        queue_snap_.active_count, queue_snap_.queued_count,
        queue_snap_.completed_count, queue_snap_.error_count, wishlist_count_
    );
    DrawText(mx + 26.0f, my + 58.0f, summary, 1.42f, kColTextMuted);

    const float list_y = my + 94.0f;
    if (queue_snap_.items.empty()) {
        DrawRect(mx + 24.0f, list_y, mw - 48.0f, 380.0f, kColBgPrimary);
        DrawTextCentered(mx + mw * 0.5f, list_y + 165.0f,
                         companion_status_.connected
                             ? "PC Companion download queue is empty. Use Discover or AI Chat to enqueue titles!"
                             : "Not connected to a Windows/macOS PC Companion. Pair via Quick Menu -> PC Companion.",
                         1.5f, kColTextMuted);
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
            DrawPill(mx + 34.0f, ry + 7.0f, qi.status.empty() ? "queued" : qi.status, 1.2f, kColBgPrimary, scol);
            DrawText(mx + 148.0f, ry + 11.0f, BitmapFont::Truncate(qi.display_name, 490.0f, 1.42f),
                     1.42f, sel ? kColTextPrimary : kColTextMuted);
            std::string right_txt = qi.stage;
            if (qi.bytes_total > 0) {
                int pct = static_cast<int>((qi.bytes_done * 100ULL) / qi.bytes_total);
                char pbuf[64];
                C360_SNPRINTF(pbuf, sizeof(pbuf), " %d%% (%s)", pct, FormatSizeHuman(qi.bytes_total).c_str());
                right_txt += pbuf;
            }
            DrawText(mx + mw - 350.0f, ry + 11.0f, BitmapFont::Truncate(right_txt, 315.0f, 1.3f), 1.3f, scol);
        }
    }

    if (!queue_note_.empty()) {
        DrawText(mx + 26.0f, my + mh - 68.0f, BitmapFont::Truncate(queue_note_, mw - 52.0f, 1.35f), 1.35f, kColAccent);
    }
    DrawText(mx + 26.0f, my + mh - 36.0f,
             "[A] Pause / Resume Queue   [X] Refresh Queue   [B] Close",
             1.38f, kColTextMuted);
}

void DashboardUI::RenderAiChatOverlay() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    const float mx = 100.0f, my = 56.0f, mw = 1080.0f, mh = 594.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    DrawText(mx + 26.0f, my + 18.0f, "360Central AI Chat Assistant (PC Companion)", 2.0f, kColTextPrimary);
    std::string ai_badge = !companion_status_.connected
        ? "PC Offline"
        : (companion_status_.ai_enabled ? ("AI: " + companion_status_.ai_model) : "AI Disabled on PC");
    DrawPill(mx + mw - 270.0f, my + 18.0f, ai_badge, 1.35f,
             (companion_status_.connected && companion_status_.ai_enabled) ? 0xFF193524 : 0xFF3A2D12,
             (companion_status_.connected && companion_status_.ai_enabled) ? kColXboxGreen : kColWarning);

    // Left column: Controller quick presets
    DrawText(mx + 26.0f, my + 64.0f, "Quick Controller Presets ([A] Run, [Y] Custom Prompt):", 1.42f, kColTextPrimary);
    for (int i = 0; i < kAiPresetCount; ++i) {
        float ry = my + 96.0f + i * 48.0f;
        bool sel = (i == ai_preset_index_);
        DrawRect(mx + 24.0f, ry, 460.0f, 40.0f, sel ? kColAccentSoft : kColBgElevated);
        if (sel) DrawRect(mx + 24.0f, ry, 4.0f, 40.0f, kColAccent);
        DrawText(mx + 38.0f, ry + 13.0f, BitmapFont::Truncate(kAiQuickPresets[i], 430.0f, 1.4f),
                 1.4f, sel ? kColTextPrimary : kColTextMuted);
    }

    // Right column: Live AI progress & TV-readable wrapped reply
    const float rx = mx + 510.0f, ry = my + 64.0f, rw = mw - 534.0f, rh = 456.0f;
    DrawRect(rx, ry, rw, rh, kColBgPrimary);
    DrawRectOutline(rx, ry, rw, rh, 1.5f, kColBorder);

    std::string st_hdr = "Status: " + (ai_run_state_.status.empty() ? std::string("Idle") : ai_run_state_.status);
    if (!ai_run_state_.stage.empty()) st_hdr += "  -  " + ai_run_state_.stage;
    DrawText(rx + 16.0f, ry + 14.0f, BitmapFont::Truncate(st_hdr, rw - 32.0f, 1.42f), 1.42f,
             ai_run_state_.status == "error" ? kColDanger : (ai_run_state_.status == "completed" ? kColXboxGreen : kColAccent));

    if (!ai_last_prompt_.empty()) {
        DrawText(rx + 16.0f, ry + 44.0f, BitmapFont::Truncate("You: " + ai_last_prompt_, rw - 32.0f, 1.35f), 1.35f, kColTextMuted);
    }

    std::string body = !ai_run_state_.error.empty() ? ai_run_state_.error : ai_run_state_.reply;
    if (body.empty()) {
        body = companion_status_.connected
            ? "Select a preset on the left or press [Y] to type a custom prompt with the Xbox keyboard. Downloads discovered by AI automatically queue on your PC & push to your Xbox 360."
            : "Connect a Windows or macOS PC running 360Central (press [X]) to use the AI assistant on your TV.";
    }

    // Simple word wrap for 10ft TV readability inside reply panel
    float ty = ry + 80.0f;
    size_t pos = 0;
    const size_t max_chars = 46;
    for (int line_i = 0; line_i < 13 && pos < body.size(); ++line_i) {
        size_t nl = body.find('\n', pos);
        size_t take = (nl != std::string::npos && nl - pos <= max_chars) ? (nl - pos) : max_chars;
        if (pos + take < body.size() && (nl == std::string::npos || pos + take < nl)) {
            size_t sp = body.rfind(' ', pos + take);
            if (sp != std::string::npos && sp > pos) take = sp - pos;
        }
        std::string seg = body.substr(pos, take);
        DrawText(rx + 16.0f, ty, seg, 1.4f, kColTextPrimary);
        ty += 25.0f;
        pos += take;
        while (pos < body.size() && (body[pos] == ' ' || body[pos] == '\n' || body[pos] == '\r')) ++pos;
    }

    if (ai_run_state_.download_batches > 0) {
        char bbuf[96];
        C360_SNPRINTF(bbuf, sizeof(bbuf), "AI started %d download batch(es) -> Check Download Queue", ai_run_state_.download_batches);
        DrawPill(rx + 16.0f, ry + rh - 44.0f, bbuf, 1.3f, 0xFF193524, kColXboxGreen);
    }

    DrawText(mx + 26.0f, my + mh - 36.0f,
             companion_status_.connected
                 ? "[A] Run Selected Preset   [Y] Custom Prompt (OSK)   [B] Close"
                 : "[X] Pair Windows/macOS PC Companion   [B] Close",
             1.38f, kColTextMuted);
}

void DashboardUI::RenderTrainersCheatsOverlay() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    const float mx = 140.0f, my = 66.0f, mw = 1000.0f, mh = 576.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    std::string hdr = tc_is_xbox360_mode_
        ? ("Xbox 360 Trainers - " + tc_title_)
        : ("Salvia 360 Cheats (.cht) - " + tc_title_);
    DrawText(mx + 26.0f, my + 18.0f, BitmapFont::Truncate(hdr, mw - 220.0f, 1.9f), 1.9f, kColTextPrimary);

    const float list_y = my + 72.0f;
    if (tc_is_xbox360_mode_) {
        if (tc_trainers_.empty()) {
            DrawRect(mx + 24.0f, list_y, mw - 48.0f, 400.0f, kColBgPrimary);
            DrawTextCentered(mx + mw * 0.5f, list_y + 170.0f,
                             "No Xbox 360 trainers found for this Title ID.", 1.6f, kColTextMuted);
            DrawTextCentered(mx + mw * 0.5f, list_y + 206.0f,
                             "Place trainer .xex files in Trainers/<TitleID>/ or Apps/360Central/trainers/.",
                             1.35f, kColAccent);
        } else {
            const int visible = 9;
            int start = (tc_index_ >= visible) ? (tc_index_ - visible + 1) : 0;
            for (int r = 0; r < visible && (start + r) < static_cast<int>(tc_trainers_.size()); ++r) {
                int idx = start + r;
                const Xbox360TrainerEntry& tr = tc_trainers_[static_cast<size_t>(idx)];
                float ry = list_y + static_cast<float>(r) * 44.0f;
                bool sel = (idx == tc_index_);
                DrawRect(mx + 24.0f, ry, mw - 48.0f, 38.0f, sel ? kColAccentSoft : kColBgElevated);
                DrawPill(mx + 34.0f, ry + 7.0f, tr.enabled ? "ACTIVE" : "OFF", 1.2f,
                         kColBgPrimary, tr.enabled ? kColXboxGreen : kColTextMuted);
                std::string line = tr.name + "  (" + tr.author + ")  -  " + tr.description;
                DrawText(mx + 126.0f, ry + 11.0f, BitmapFont::Truncate(line, mw - 165.0f, 1.4f),
                         1.4f, sel ? kColTextPrimary : kColTextMuted);
            }
        }
    } else {
        if (tc_cheat_doc_.entries.empty()) {
            DrawRect(mx + 24.0f, list_y, mw - 48.0f, 400.0f, kColBgPrimary);
            DrawTextCentered(mx + mw * 0.5f, list_y + 170.0f,
                             "No Libretro .cht cheat file found for this ROM.", 1.6f, kColTextMuted);
            DrawTextCentered(mx + mw * 0.5f, list_y + 206.0f,
                             "Place <GameName>.cht inside Apps/Salvia/cheats/<console>/ to toggle cheats here.",
                             1.35f, kColAccent);
        } else {
            const int visible = 9;
            int start = (tc_index_ >= visible) ? (tc_index_ - visible + 1) : 0;
            for (int r = 0; r < visible && (start + r) < static_cast<int>(tc_cheat_doc_.entries.size()); ++r) {
                int idx = start + r;
                const SalviaCheatEntry& ce = tc_cheat_doc_.entries[static_cast<size_t>(idx)];
                float ry = list_y + static_cast<float>(r) * 44.0f;
                bool sel = (idx == tc_index_);
                DrawRect(mx + 24.0f, ry, mw - 48.0f, 38.0f, sel ? kColAccentSoft : kColBgElevated);
                DrawPill(mx + 34.0f, ry + 7.0f, ce.enabled ? "ON" : "OFF", 1.2f,
                         kColBgPrimary, ce.enabled ? kColXboxGreen : kColTextMuted);
                DrawText(mx + 112.0f, ry + 11.0f, BitmapFont::Truncate(ce.desc, 560.0f, 1.42f),
                         1.42f, sel ? kColTextPrimary : kColTextMuted);
                DrawText(mx + mw - 270.0f, ry + 12.0f, BitmapFont::Truncate(ce.code, 230.0f, 1.25f),
                         1.25f, kColTextMuted);
            }
        }
    }

    if (!tc_note_.empty()) {
        DrawText(mx + 26.0f, my + mh - 68.0f, BitmapFont::Truncate(tc_note_, mw - 52.0f, 1.35f), 1.35f, kColXboxGreen);
    }
    DrawText(mx + 26.0f, my + mh - 36.0f,
             "[A] Toggle Trainer / Cheat (Auto-Saved)   [B] Back to Details",
             1.38f, kColTextMuted);
}

void DashboardUI::RenderSystemLinkOverlay() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    const float mx = 120.0f, my = 62.0f, mw = 1040.0f, mh = 582.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    std::string hdr = "LiNK & XLink Kai System Link";
    if (!sl_title_name_.empty()) hdr += " - " + sl_title_name_;
    DrawText(mx + 26.0f, my + 18.0f, BitmapFont::Truncate(hdr, mw - 280.0f, 1.9f), 1.9f, kColTextPrimary);
    DrawPill(mx + mw - 235.0f, my + 18.0f,
             sl_readiness_.ping_patch_enabled ? "pingpatch: ON" : "pingpatch: OFF",
             1.35f,
             sl_readiness_.ping_patch_enabled ? 0xFF193524 : 0xFF3A2D12,
             sl_readiness_.ping_patch_enabled ? kColXboxGreen : kColWarning);

    // Readiness & XLink Kai LAN Relay bar
    DrawRect(mx + 24.0f, my + 60.0f, mw - 48.0f, 74.0f, kColBgPrimary);
    DrawText(mx + 38.0f, my + 72.0f, BitmapFont::Truncate(sl_readiness_.summary, mw - 80.0f, 1.42f),
             1.42f, sl_readiness_.ping_patch_enabled ? kColXboxGreen : kColWarning);
    std::string kai_line = sl_readiness_.xlink_engine_found
        ? ("XLink Kai Relay: " + sl_readiness_.xlink_engine_name + " (" + sl_readiness_.xlink_host_ip + ")")
        : "XLink Kai Relay: Not detected on LAN yet (press [LB] to scan UDP 34522)";
    if (!sl_joined_room_.empty()) kai_line += "   |   Joined Room: " + sl_joined_room_;
    DrawText(mx + 38.0f, my + 102.0f, BitmapFont::Truncate(kai_line, mw - 80.0f, 1.35f),
             1.35f, sl_readiness_.xlink_engine_found ? kColAccent : kColTextMuted);

    // Active LiNK Rooms list
    const float list_y = my + 150.0f;
    if (sl_rooms_.empty()) {
        DrawRect(mx + 24.0f, list_y, mw - 48.0f, 330.0f, kColBgPrimary);
        DrawTextCentered(mx + mw * 0.5f, list_y + 135.0f,
                         "No LiNK rooms loaded yet. Press [Y] to query XboxUnity LiNK directory or [LB] for XLink Kai.",
                         1.45f, kColTextMuted);
    } else {
        const int visible = 7;
        int start = (sl_room_index_ >= visible) ? (sl_room_index_ - visible + 1) : 0;
        for (int r = 0; r < visible && (start + r) < static_cast<int>(sl_rooms_.size()); ++r) {
            int idx = start + r;
            const SystemLinkRoom& rm = sl_rooms_[static_cast<size_t>(idx)];
            float ry = list_y + static_cast<float>(r) * 46.0f;
            bool sel = (idx == sl_room_index_);
            DrawRect(mx + 24.0f, ry, mw - 48.0f, 40.0f, sel ? kColAccentSoft : kColBgElevated);
            DrawPill(mx + 34.0f, ry + 8.0f, rm.backend, 1.2f, kColBgPrimary, kColAccent);
            DrawText(mx + 140.0f, ry + 12.0f, BitmapFont::Truncate(rm.name, 450.0f, 1.45f),
                     1.45f, sel ? kColTextPrimary : kColTextMuted);
            char meta[128];
            C360_SNPRINTF(meta, sizeof(meta), "Host: %s   %d/%d players   %dms",
                          rm.host_gamertag.c_str(), rm.players_current, rm.players_max, rm.ping_ms);
            DrawText(mx + mw - 410.0f, ry + 12.0f, BitmapFont::Truncate(meta, 375.0f, 1.32f),
                     1.32f, kColXboxGreen);
        }
    }

    if (!sl_note_.empty()) {
        DrawText(mx + 26.0f, my + mh - 68.0f, BitmapFont::Truncate(sl_note_, mw - 52.0f, 1.35f), 1.35f, kColAccent);
    }
    DrawText(mx + 26.0f, my + mh - 36.0f,
             sl_readiness_.ping_patch_enabled
                 ? "[Y] Query LiNK Rooms   [LB] Scan XLink Kai LAN   [A] Join Room   [B] Close"
                 : "[X] Enable DashLaunch pingpatch   [Y] Query LiNK Rooms   [LB] Scan XLink Kai   [B] Close",
             1.32f, kColTextMuted);
}

void DashboardUI::RenderStreamingOverlay() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);
    const float mx = 140.0f, my = 62.0f, mw = 1000.0f, mh = 582.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    DrawText(mx + 26.0f, my + 18.0f, "Network Audio (PC Bluetooth Bridge), Video Stream & Guide Home", 1.85f, kColTextPrimary);
    DrawPill(mx + mw - 180.0f, my + 18.0f,
             (stream_cfg_.audio_enabled || stream_cfg_.video_enabled) ? "STREAMING ON" : "STREAM OFF",
             1.35f,
             (stream_cfg_.audio_enabled || stream_cfg_.video_enabled) ? 0xFF193524 : kColBgElevated,
             (stream_cfg_.audio_enabled || stream_cfg_.video_enabled) ? kColXboxGreen : kColTextMuted);

    DrawRect(mx + 24.0f, my + 58.0f, mw - 48.0f, 52.0f, kColBgPrimary);
    char sinfo[220];
    C360_SNPRINTF(
        sinfo, sizeof(sinfo),
        "Target PC/Mac: %s   |   Audio UDP: %d (48kHz Stereo)   |   Video TCP: %d   |   Plugin: %s",
        stream_cfg_.target_ip.empty() ? "(not set — pair PC or enter IP)" : stream_cfg_.target_ip.c_str(),
        stream_cfg_.audio_port,
        stream_cfg_.video_port,
        stream_plugin_present_ ? (stream_plugin2_registered_ ? "Active (plugin2)" : "Present (not registered)") : "Not installed yet"
    );
    DrawText(mx + 36.0f, my + 76.0f, BitmapFont::Truncate(sinfo, mw - 72.0f, 1.35f), 1.35f, kColAccent);

    char qbuf[64];
    C360_SNPRINTF(qbuf, sizeof(qbuf), "%dx%d @ %dfps (RGB565)", stream_cfg_.video_width, stream_cfg_.video_height, stream_cfg_.video_fps);

    std::string rows[7];
    rows[0] = std::string("Network Audio Stream (PC Bluetooth) : ") + (stream_cfg_.audio_enabled ? "ON  (48kHz Stereo -> PC)" : "OFF");
    rows[1] = std::string("Network Video Stream (PC Live View) : ") + (stream_cfg_.video_enabled ? "ON  (Live Preview)" : "OFF");
    rows[2] = std::string("Video Resolution / Frame Rate       : ") + qbuf;
    rows[3] = std::string("Xbox Guide Button Label             : ") + (stream_cfg_.guide_home_branding ? "360Central Home (ON)" : "Stock Xbox Home (OFF)");
    rows[4] = std::string("Target Windows/macOS PC IP          : ") + (stream_cfg_.target_ip.empty() ? std::string("(press A to enter IP)") : stream_cfg_.target_ip);
    rows[5] = std::string("Resident In-Game Plugin (plugin2)   : ") + (stream_plugin2_registered_ ? "Enabled in launch.ini (In-Game Audio + Guide HUD)" : "Disabled (press A to register in launch.ini)");
    rows[6] = "Send Audio Test Chime to PC Bluetooth Headphones Now [X]";

    for (int i = 0; i < 7; ++i) {
        float iy = my + 126.0f + i * 50.0f;
        bool sel = (i == stream_menu_index_);
        u32 bg = sel ? (i == 6 ? kColXboxGreen : kColAccentSoft) : kColBgElevated;
        u32 fg = sel ? (i == 6 ? kColBgPrimary : kColTextPrimary) : kColTextMuted;
        DrawRect(mx + 24.0f, iy, mw - 48.0f, 42.0f, bg);
        if (sel && i != 6) DrawRect(mx + 24.0f, iy, 4.0f, 42.0f, kColAccent);
        DrawText(mx + 40.0f, iy + 13.0f, BitmapFont::Truncate(rows[i], mw - 88.0f, 1.45f), 1.45f, fg);
    }

    if (!stream_note_.empty()) {
        DrawText(mx + 26.0f, my + mh - 68.0f, BitmapFont::Truncate(stream_note_, mw - 52.0f, 1.35f), 1.35f, kColXboxGreen);
    }
    DrawText(mx + 26.0f, my + mh - 36.0f,
             "[A / Left / Right] Toggle / Edit   [X] Send Audio Test Chime   [B] Close",
             1.35f, kColTextMuted);
}

void DashboardUI::RenderFooter(const std::string& toast_message) {
    DrawRect(0.0f, 668.0f, 1280.0f, 52.0f, kColBgSecondary);
    DrawRect(0.0f, 668.0f, 1280.0f, 1.0f, kColBorder);

    if (!toast_message.empty()) {
        DrawText(48.0f, 687.0f, BitmapFont::Truncate(toast_message, 1184.0f, 1.55f), 1.55f, kColXboxGreen);
    } else {
        DrawText(
            48.0f, 687.0f,
            "[A] Play     [X] Details     [Y] Search     [LB/RB] Category     [LT/RT] A-Z     [Back] Menu",
            1.45f, kColTextMuted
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
    const std::string& toast_message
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
    vb_slot_ ^= 1u;
    vb_cursor_ = 0;
    cpu_batch_.clear();
    Begin2D();
#endif

    RenderHeader(db, drives, scan_progress);
    RenderFilterBar();

    if (layout_ == LAYOUT_COVERFLOW) {
        RenderCoverflow(db);
    } else if (layout_ == LAYOUT_BLADES) {
        RenderBlades(db);
    } else {
        RenderGrid(db);
    }

    if (overlay_ == OVERLAY_DETAIL) {
        RenderDetailSheet(db);
    } else if (overlay_ == OVERLAY_QUICK_MENU) {
        RenderQuickMenu();
    } else if (overlay_ == OVERLAY_RETRO_PICK) {
        RenderRetroPicker();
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
    device_->EndScene();
    device_->Present(NULL, NULL, NULL, NULL);
#else
    FlushBatch();
    xsdk_gpu_resolve(fb_addr, disp_w_, disp_h_, kColBgPrimary);
    xsdk_present_end();
#endif
}
#endif

} // namespace c360
