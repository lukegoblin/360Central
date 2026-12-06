#ifndef C360_UI_DASHBOARD_UI_H
#define C360_UI_DASHBOARD_UI_H

#include "core/config.h"
#include "core/library_db.h"
#include "launcher/salvia_handoff.h"
#include "parsers/library_scanner.h"
#include "services/companion_client.h"
#include "services/direct_download.h"
#include "services/file_manager.h"
#include "services/launch_ini.h"
#include "services/smc_hardware.h"
#include "services/stream_bridge.h"
#include "services/system_link.h"
#include "services/title_updates.h"
#include "services/trainers_cheats.h"
#include "ui/bitmap_font.h"
#include "ui/input.h"
#include "ui/texture_cache.h"
#include "ui/theme_engine.h"

#include <set>
#include <string>
#include <vector>

#ifdef _XBOX
#include <xtl.h>
#include <d3d9.h>
#include <d3dx9.h>
#elif defined(__XSDK__)
#include "xsdk/gpu.h"
#include "xsdk/shader.h"
#include "xsdk/texture.h"
#endif

namespace c360 {

enum LayoutMode {
    LAYOUT_GRID      = 0,
    LAYOUT_COVERFLOW = 1,
    LAYOUT_BLADES    = 2
};

enum OverlayMode {
    OVERLAY_NONE              = 0,
    OVERLAY_DETAIL            = 1,
    OVERLAY_QUICK_MENU        = 2,
    OVERLAY_CONSOLE_FILTERS   = 3,
    OVERLAY_RETRO_PICK        = 3, // Legacy alias for host tests
    OVERLAY_FILE_MANAGER      = 4,
    OVERLAY_SYSTEM_HARDWARE   = 5,
    OVERLAY_LAUNCH_INI        = 6,
    OVERLAY_THEME_PICKER      = 7,
    OVERLAY_TITLE_UPDATES_DLC = 8,
    OVERLAY_COMPANION         = 9,
    OVERLAY_DISCOVER          = 10,
    OVERLAY_QUEUE             = 11,
    OVERLAY_AI_CHAT           = 12,
    OVERLAY_TRAINERS_CHEATS   = 13,
    OVERLAY_SYSTEM_LINK       = 14,
    OVERLAY_STREAMING         = 15,
    OVERLAY_WELCOME_GUIDE     = 16
};

enum DashboardActionType {
    ACTION_NONE = 0,
    ACTION_LAUNCH_ITEM,
    ACTION_LAUNCH_RAW_XEX,
    ACTION_RESCAN_LIBRARY,
    ACTION_OPEN_SEARCH_OSK,
    ACTION_FM_RENAME_OSK,
    ACTION_FM_MKDIR_OSK,
    ACTION_ADD_SCAN_PATH_OSK,
    ACTION_SET_CUSTOM_CAT_OSK,
    ACTION_OPEN_TU_DLC,
    ACTION_QUERY_UNITY_TU,
    ACTION_DOWNLOAD_UNITY_TU,
    ACTION_TOGGLE_TU_ENABLED,
    ACTION_SCRAPE_COVERS,
    ACTION_APPLY_THEME,
    ACTION_SAVE_SETTINGS,
    ACTION_APPLY_FAN_POLICY,
    ACTION_TOGGLE_FTP,
    ACTION_SAVE_LAUNCH_INI,
    ACTION_COMPANION_DISCOVER_LAN,
    ACTION_COMPANION_MANUAL_IP_OSK,
    ACTION_COMPANION_PAIR_PIN_OSK,
    ACTION_COMPANION_SYNC_WISHLIST,
    ACTION_COMPANION_UNPAIR,
    ACTION_DISCOVER_SEARCH_OSK,
    ACTION_DISCOVER_OPEN_ITEM,
    ACTION_DISCOVER_OPEN_ARCHIVE,
    ACTION_DISCOVER_ENQUEUE_PC,
    ACTION_DISCOVER_DIRECT_DOWNLOAD,
    ACTION_DISCOVER_SAVE_WISHLIST,
    ACTION_QUEUE_REFRESH,
    ACTION_QUEUE_TOGGLE_PAUSE,
    ACTION_AI_RUN_PRESET,
    ACTION_AI_PROMPT_OSK,
    ACTION_OPEN_TRAINERS_CHEATS,
    ACTION_TOGGLE_TRAINER_OR_CHEAT,
    ACTION_OPEN_SYSTEM_LINK,
    ACTION_SYSTEM_LINK_SCAN_KAI,
    ACTION_SYSTEM_LINK_QUERY_ROOMS,
    ACTION_SYSTEM_LINK_ENABLE_PINGPATCH,
    ACTION_SYSTEM_LINK_JOIN_ROOM,
    ACTION_STREAM_SAVE_CONFIG,
    ACTION_STREAM_SET_IP_OSK,
    ACTION_STREAM_AUTO_FIND_PC,
    ACTION_STREAM_TOGGLE_PLUGIN2,
    ACTION_STREAM_TEST_TONE,
    ACTION_EXIT_DASHBOARD
};

struct DashboardAction {
    DashboardActionType type;
    std::string item_id;
    std::string message;
    int aux_index;

    DashboardAction() : type(ACTION_NONE), aux_index(0) {}
};

class DashboardUI {
public:
    DashboardUI();
    ~DashboardUI();

#ifdef _XBOX
    bool InitGraphics(IDirect3DDevice9* device);
    void ShutdownGraphics();
    void Render(
        const LibraryDb& db,
        const std::vector<MountedDriveInfo>& drives,
        const ScanProgress& scan_progress,
        const std::string& toast_message,
        StreamBridgeClient* video_capture_client = NULL
    );
#elif defined(__XSDK__)
    bool InitGraphics(uint32_t display_width, uint32_t display_height);
    void ShutdownGraphics();
    void Render(
        const LibraryDb& db,
        const std::vector<MountedDriveInfo>& drives,
        const ScanProgress& scan_progress,
        const std::string& toast_message,
        StreamBridgeClient* video_capture_client = NULL
    );
#endif

    // Apply persisted settings & refresh filtered view from LibraryDb
    void ApplySettings(const DashboardSettings& settings);
    void ExportSettings(DashboardSettings& settings) const;
    void SetSalviaContext(const SalviaBackendInfo& backend, const std::vector<ConsoleDefinition>& consoles);
    void SetSystemTelemetry(
        const HardwareTelemetry& telemetry,
        const FanPolicy& fan_policy,
        bool ftp_running,
        int ftp_port,
        const std::string& ftp_user,
        int ftp_clients,
        u64 ftp_bytes,
        const std::string& ftp_error = ""
    );
    void BindServices(
        const std::vector<MountedDriveInfo>& drives,
        FileManager* file_manager,
        LaunchIniDocument* launch_ini,
        ThemeManager* theme_manager = NULL
    );
    void ApplyTheme(const ThemeDefinition& theme, bool apply_layout = true);
    void SetTuDlcData(
        const std::string& item_id,
        const std::string& title,
        u32 title_id,
        u32 media_id,
        const std::vector<InstalledTitleUpdate>& installed_tus,
        const std::vector<InstalledDlcItem>& installed_dlcs,
        const std::vector<RemoteTitleUpdate>& remote_tus,
        const std::string& status_note = ""
    );
    void SetScraperStatus(size_t pending, size_t completed);
    void SetNetworkOnline(bool online) { network_online_ = online; }
    void SetRemotePadActive(bool active) { remote_pad_active_ = active; }
    bool WelcomeSeen() const { return welcome_seen_; }
    void SetWelcomeSeen(bool seen) { welcome_seen_ = seen; }
    int WelcomeStep() const { return welcome_step_; }

    // Phase 5 PC Companion, Discover, Queue & AI Chat data setters
    void SetCompanionState(
        const CompanionStatus& status,
        const std::string& configured_host,
        int configured_port,
        int wishlist_count,
        const std::string& note = ""
    );
    void SetDiscoveredHosts(const std::vector<DiscoveredCompanionHost>& hosts, const std::string& note = "");
    void SetDiscoverResults(
        int view_level,
        const std::string& query,
        const std::string& active_identifier,
        const std::string& active_archive,
        const std::vector<CompanionDiscoverItem>& items,
        const std::string& note = ""
    );
    void SetQueueSnapshot(const CompanionQueueSnapshot& snap, const std::string& note = "");
    void SetAiRunState(const CompanionAiRunState& state, const std::string& prompt = "");

    // Phase 6 Trainers/Cheats & System Link data setters
    void SetTrainersData(
        const std::string& item_id,
        const std::string& title,
        u32 title_id,
        const std::vector<Xbox360TrainerEntry>& trainers,
        const std::string& note = ""
    );
    void SetSalviaCheatsData(
        const std::string& item_id,
        const std::string& title,
        const SalviaCheatDocument& cheat_doc,
        const std::string& note = ""
    );
    void SetSystemLinkState(
        const SystemLinkReadiness& readiness,
        u32 title_id,
        const std::string& title_name,
        const std::vector<SystemLinkRoom>& rooms,
        const std::string& joined_room_name = "",
        const std::string& note = ""
    );

    // Phase 6 accessors
    bool IsTrainersMode() const { return tc_is_xbox360_mode_; }
    const std::string& ActiveTcItemId() const { return tc_item_id_; }
    const std::string& JoinedSystemLinkRoom() const { return sl_joined_room_; }

    // Audio (Bluetooth Bridge) & Video Streaming + Guide Home Branding
    void SetStreamBridgeState(
        const StreamBridgeConfig& cfg,
        bool plugin_file_present,
        bool plugin2_registered,
        const std::string& note = ""
    );
    const StreamBridgeConfig& EditedStreamConfig() const { return stream_cfg_; }

    // Phase 5 accessors
    const CompanionStatus& ActiveCompanionStatus() const { return companion_status_; }
    const std::vector<DiscoveredCompanionHost>& DiscoveredHosts() const { return discovered_hosts_; }
    const std::string& DiscoverConsoleFilter() const;
    const std::string& DiscoverQuery() const { return discover_query_; }
    const std::string& DiscoverActiveIdentifier() const { return discover_active_id_; }
    const std::string& DiscoverActiveArchive() const { return discover_active_archive_; }
    const CompanionDiscoverItem* FocusedDiscoverItem() const;
    bool IsDiscoverGateActive() const { return discover_gate_active_; }
    const DownloadGateDecision& ActiveDiscoverGate() const { return discover_gate_decision_; }
    const CompanionDiscoverItem& GatedDiscoverItem() const { return discover_gate_item_; }
    const CompanionQueueSnapshot& QueueSnapshot() const { return queue_snap_; }
    const CompanionAiRunState& AiRunState() const { return ai_run_state_; }

    void RebuildFilteredList(const LibraryDb& db, const std::string& preserve_item_id = "");
    bool FocusItemById(const LibraryDb& db, const std::string& item_id);
    void SetSearchQuery(const std::string& query, const LibraryDb& db);

    // Core per-frame controller state machine (100% portable & unit-testable)
    DashboardAction Update(const InputFrame& in, LibraryDb& db);

    // State accessors
    LayoutMode CurrentLayout() const { return layout_; }
    OverlayMode CurrentOverlay() const { return overlay_; }
    void OpenOverlay(OverlayMode mode);
    const std::string& ActiveTabKey() const;
    const std::string& ActiveRetroFilter() const { return retro_filter_; }
    const std::string& SortMode() const { return sort_mode_; }
    const std::string& SearchQuery() const { return search_query_; }
    bool SalviaAutoResume() const { return salvia_auto_resume_; }
    const FanPolicy& EditedFanPolicy() const { return fan_policy_; }
    const SalviaBackendInfo& SalviaBackend() const { return salvia_backend_; }
    const ThemeDefinition& ActiveTheme() const { return theme_; }
    size_t VisibleCount() const { return filtered_indices_.size(); }
    int SelectedIndex() const { return selected_index_; }
    const LibraryItem* FocusedItem(const LibraryDb& db) const;

    TextureCache& Cache() { return tex_cache_; }

private:
    struct QuickFilterSlot {
        std::string key;    // "all", "favorites", "recent", or specific console key ("xbox360", "n64", "snes", ...)
        std::string label;  // Human-readable name ("All Games", "Favorites", "Nintendo 64", ...)
        size_t count;
        QuickFilterSlot() : count(0) {}
    };

    static const int kGridCols = 4;
    static const int kGridRowsVisible = 2;

    // Aurora-style per-console filtering (NO generic "Retro" tab!)
    std::vector<ConsoleFilterOption> console_options_;  // Every distinct console in library
    std::vector<QuickFilterSlot> quick_slots_;          // All Games, Favorites, Recent, + each console
    int active_quick_slot_;                             // Index in quick_slots_ (-1 when custom multi-checkbox active)
    std::set<std::string> enabled_consoles_;            // Checked console keys (empty = all consoles)
    bool filter_favorites_only_;
    bool filter_recent_only_;
    std::string active_tab_key_cache_;
    std::string retro_filter_;                          // Legacy accessor compatibility
    std::string sort_mode_;                             // "title", "recent", "console", "size"
    std::string search_query_;
    LayoutMode layout_;
    OverlayMode overlay_;

    std::vector<size_t> filtered_indices_;
    int selected_index_;
    int detail_btn_index_;           // 0 = Play, 1 = Favorite, 2 = Updates/DLC (or Scrape), 3 = Close
    int quick_menu_cat_;             // 0..4 Aurora 2-column System Menu category
    int quick_menu_index_;           // Row index inside active System Menu category
    int filter_drawer_index_;        // Cursor inside OVERLAY_CONSOLE_FILTERS checkbox list
    int hw_menu_index_;              // 0..5 Hardware & FTP controls
    int launch_ini_index_;           // 0..14 launch.ini Editor rows
    int theme_pick_index_;
    int tu_dlc_section_;             // 0 = Installed TUs, 1 = XboxUnity Remote TUs, 2 = Installed DLC
    int tu_dlc_index_;

    // Phase 5 PC Companion, Discover, Queue & AI Chat state
    CompanionStatus companion_status_;
    std::string companion_configured_host_;
    int companion_configured_port_;
    int wishlist_count_;
    std::string companion_note_;
    std::vector<DiscoveredCompanionHost> discovered_hosts_;
    int companion_host_index_;

    int discover_console_idx_;
    int discover_view_level_;        // 0 = search items, 1 = item files, 2 = zip ROM pack entries
    std::string discover_query_;
    std::string discover_active_id_;
    std::string discover_active_archive_;
    std::string discover_note_;
    std::vector<CompanionDiscoverItem> discover_items_;
    int discover_item_index_;
    bool discover_gate_active_;
    DownloadGateDecision discover_gate_decision_;
    CompanionDiscoverItem discover_gate_item_;

    CompanionQueueSnapshot queue_snap_;
    std::string queue_note_;
    int queue_item_index_;

    int ai_preset_index_;
    std::string ai_last_prompt_;
    CompanionAiRunState ai_run_state_;

    // Phase 6 Trainers/Cheats & System Link state
    bool tc_is_xbox360_mode_;
    std::string tc_item_id_;
    std::string tc_title_;
    u32 tc_title_id_;
    std::string tc_note_;
    std::vector<Xbox360TrainerEntry> tc_trainers_;
    SalviaCheatDocument tc_cheat_doc_;
    int tc_index_;

    SystemLinkReadiness sl_readiness_;
    u32 sl_title_id_;
    std::string sl_title_name_;
    std::vector<SystemLinkRoom> sl_rooms_;
    std::string sl_joined_room_;
    std::string sl_note_;
    int sl_room_index_;

    // Audio/Video Streaming & Guide Home Branding overlay state
    StreamBridgeConfig stream_cfg_;
    bool stream_plugin_present_;
    bool stream_plugin2_registered_;
    std::string stream_note_;
    int stream_menu_index_;

    ThemeDefinition theme_;
    ThemeManager* theme_mgr_;
    size_t scraper_pending_;
    size_t scraper_completed_;

    std::string tu_item_id_;
    std::string tu_title_;
    u32 tu_title_id_;
    u32 tu_media_id_;
    std::string tu_status_note_;
    std::vector<InstalledTitleUpdate> tu_installed_;
    std::vector<InstalledDlcItem> dlc_installed_;
    std::vector<RemoteTitleUpdate> tu_remote_;

    bool salvia_auto_resume_;
    bool welcome_seen_;
    int welcome_step_;
    bool network_online_;
    bool remote_pad_active_;
    SalviaBackendInfo salvia_backend_;
    std::vector<ConsoleDefinition> consoles_;

    HardwareTelemetry telemetry_;
    FanPolicy fan_policy_;
    bool ftp_running_;
    int ftp_port_;
    std::string ftp_user_;
    int ftp_clients_;
    u64 ftp_bytes_;
    std::string ftp_error_;
    std::vector<MountedDriveInfo> bound_drives_;
    FileManager* file_manager_;
    LaunchIniDocument* launch_ini_;

    // Smooth visual interpolation state
    float scroll_row_visual_;
    float coverflow_visual_idx_;
    int letter_hud_timer_;
    char letter_hud_char_;
    u32 frame_count_;

    TextureCache tex_cache_;
    BitmapFont font_;

    void JumpToNextLetter(const LibraryDb& db, int dir);
    void CycleSortMode(const LibraryDb& db);
    void ClampSelection();
    void RebuildQuickSlots(const LibraryDb& db);
    void ApplyQuickSlot(int slot_index, const LibraryDb& db);
    int QuickMenuCatItemCount(int cat) const;
    std::string ActiveFilterSummary() const;

#if defined(_XBOX) || defined(__XSDK__)
    struct ClipPt {
        float x, y, z, w;
    };

#ifdef _XBOX
    struct QuadVertex {
        float x, y, z;
        u32 color;
        float u, v;
    };

    IDirect3DDevice9* device_;
    IDirect3DVertexDeclaration9* vdecl_;
    IDirect3DVertexShader9* vs_;
    IDirect3DPixelShader9* ps_color_;
    IDirect3DPixelShader9* ps_textured_;
    IDirect3DTexture9* white_tex_;
#else
    struct XsdkUiVertex {
        float x, y, z, w;
        float r, g, b, a;
        float u, v;
    };

    static const uint32_t kXsdkMaxVertsPerFrame = 32768;

    bool gfx_ready_;
    uint32_t disp_w_;
    uint32_t disp_h_;
    XsdkShader vs_;
    XsdkShader ps_tex_;
    XsdkTexture white_tex_;
    bool white_tex_ready_;
    XsdkBlendState blend_state_;
    XsdkSamplerState sampler_linear_;
    XsdkSamplerState sampler_point_;
    volatile uint32_t* vb_[3];
    uint32_t vb_slot_;
    uint32_t vb_cursor_;
    std::vector<XsdkUiVertex> cpu_batch_;
    const XsdkTexture* batch_tex_;
    bool batch_point_;

    void SetBatchState(const XsdkTexture* tex, bool point_filter);
    void PushQuadVerts(
        float x0, float y0, u32 c0, float u0, float v0,
        float x1, float y1, u32 c1, float u1, float v1,
        float x2, float y2, u32 c2, float u2, float v2,
        float x3, float y3, u32 c3, float u3, float v3
    );
    void PushClipQuadVerts(
        const ClipPt& p0, u32 c0, float u0, float v0,
        const ClipPt& p1, u32 c1, float u1, float v1,
        const ClipPt& p2, u32 c2, float u2, float v2,
        const ClipPt& p3, u32 c3, float u3, float v3
    );
    void FlushBatch();
#endif

    void Begin2D();
    void DrawRect(float x, float y, float w, float h, u32 color);
    void DrawRectGradientV(float x, float y, float w, float h, u32 top_col, u32 bot_col);
    void DrawRectOutline(float x, float y, float w, float h, float thickness, u32 color);
    void DrawTexturedQuad(float x, float y, float w, float h, TextureHandle tex, u32 tint = 0xFFFFFFFF);
    void DrawSkewedQuad(
        float x0, float y0, float x1, float y1,
        float x2, float y2, float x3, float y3,
        TextureHandle tex, u32 tint
    );
    void DrawSkewedQuadUV(
        float x0, float y0, float x1, float y1,
        float x2, float y2, float x3, float y3,
        float u0, float v0, float u1, float v1,
        TextureHandle tex, u32 tint
    );
    void DrawSkewedQuadColors(
        float x0, float y0, u32 c0,
        float x1, float y1, u32 c1,
        float x2, float y2, u32 c2,
        float x3, float y3, u32 c3
    );
    void DrawClipQuadUV(
        const ClipPt& p0, const ClipPt& p1, const ClipPt& p2, const ClipPt& p3,
        float u0, float v0, float u1, float v1,
        TextureHandle tex, u32 c0, u32 c1, u32 c2, u32 c3
    );
    void DrawClipQuadColors(
        const ClipPt& p0, u32 c0,
        const ClipPt& p1, u32 c1,
        const ClipPt& p2, u32 c2,
        const ClipPt& p3, u32 c3
    );
    static ClipPt Project3D(float wx, float wy, float wz);
    static void ClipToScreen(const ClipPt& p, float& sx, float& sy);
    void DrawText(float x, float y, const std::string& text, float scale, u32 color);
    void DrawTextCentered(float cx, float y, const std::string& text, float scale, u32 color);
    void DrawPill(float x, float y, const std::string& label, float scale, u32 bg_col, u32 fg_col);
    float ScreenTextFactor() const;
    void ComputeModalBox(float pref_w, float pref_h, float& out_x, float& out_y, float& out_w, float& out_h) const;
    void DrawTextFitted(float x, float y, const std::string& text, float max_w, float scale, u32 color);
    void DrawTextCenteredFitted(float cx, float y, const std::string& text, float max_w, float scale, u32 color);
    void DrawPillFitted(float x, float y, const std::string& label, float max_w, float scale, u32 bg_col, u32 fg_col);
    float DrawPillRightAligned(float right_x, float y, const std::string& label, float max_w, float scale, u32 bg_col, u32 fg_col);
    static u32 ConsoleAccentColor(const LibraryItem& it);
    static u32 ConsoleBannerColor(const LibraryItem& it);
    static u32 ConsoleSpineColor(const LibraryItem& it);
    static u32 ConsoleAccentColorByKey(const std::string& console_key);
    static std::string ConsoleBannerLabel(const LibraryItem& it);
    void DrawGameBox3D(const LibraryItem& it, float rel, bool is_focused);

    void RenderHeader(const LibraryDb& db, const std::vector<MountedDriveInfo>& drives, const ScanProgress& scan);
    void RenderFilterBar();
    void RenderEmptyOrScanningState(const LibraryDb& db, const std::vector<MountedDriveInfo>& drives, const ScanProgress& scan);
    void RenderGrid(const LibraryDb& db, const std::vector<MountedDriveInfo>& drives, const ScanProgress& scan);
    void RenderCoverflow(const LibraryDb& db, const std::vector<MountedDriveInfo>& drives, const ScanProgress& scan);
    void RenderBlades(const LibraryDb& db, const std::vector<MountedDriveInfo>& drives, const ScanProgress& scan);
    void RenderDetailSheet(const LibraryDb& db);
    void RenderQuickMenu();
    void RenderConsoleFilters(const LibraryDb& db);
    void RenderWelcomeGuide(const LibraryDb& db, const std::vector<MountedDriveInfo>& drives);
    void RenderFileManager();
    void RenderSystemHardware();
    void RenderLaunchIniEditor();
    void RenderThemePicker();
    void RenderTitleUpdatesDlc();
    void RenderCompanionOverlay();
    void RenderDiscoverOverlay();
    void RenderQueueOverlay();
    void RenderAiChatOverlay();
    void RenderTrainersCheatsOverlay();
    void RenderSystemLinkOverlay();
    void RenderStreamingOverlay();
    void RenderFooter(const std::string& toast_message);
#endif
};

} // namespace c360

#endif // C360_UI_DASHBOARD_UI_H
