#ifndef C360_UI_DASHBOARD_UI_H
#define C360_UI_DASHBOARD_UI_H

#include "core/config.h"
#include "core/library_db.h"
#include "parsers/library_scanner.h"
#include "ui/bitmap_font.h"
#include "ui/input.h"
#include "ui/texture_cache.h"

#include <string>
#include <vector>

#ifdef _XBOX
#include <xtl.h>
#include <d3d9.h>
#include <d3dx9.h>
#endif

namespace c360 {

enum LayoutMode {
    LAYOUT_GRID      = 0,
    LAYOUT_COVERFLOW = 1
};

enum OverlayMode {
    OVERLAY_NONE       = 0,
    OVERLAY_DETAIL     = 1,
    OVERLAY_QUICK_MENU = 2,
    OVERLAY_RETRO_PICK = 3
};

enum DashboardActionType {
    ACTION_NONE = 0,
    ACTION_LAUNCH_ITEM,
    ACTION_RESCAN_LIBRARY,
    ACTION_OPEN_SEARCH_OSK,
    ACTION_SAVE_SETTINGS,
    ACTION_EXIT_DASHBOARD
};

struct DashboardAction {
    DashboardActionType type;
    std::string item_id;

    DashboardAction() : type(ACTION_NONE) {}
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
        const std::string& toast_message
    );
#endif

    // Apply persisted settings & refresh filtered view from LibraryDb
    void ApplySettings(const DashboardSettings& settings);
    void ExportSettings(DashboardSettings& settings) const;
    void RebuildFilteredList(const LibraryDb& db, const std::string& preserve_item_id = "");
    void SetSearchQuery(const std::string& query, const LibraryDb& db);

    // Core per-frame controller state machine (100% portable & unit-testable)
    DashboardAction Update(const InputFrame& in, LibraryDb& db);

    // State accessors
    LayoutMode CurrentLayout() const { return layout_; }
    OverlayMode CurrentOverlay() const { return overlay_; }
    const std::string& ActiveTabKey() const;
    const std::string& ActiveRetroFilter() const { return retro_filter_; }
    const std::string& SortMode() const { return sort_mode_; }
    const std::string& SearchQuery() const { return search_query_; }
    size_t VisibleCount() const { return filtered_indices_.size(); }
    int SelectedIndex() const { return selected_index_; }
    const LibraryItem* FocusedItem(const LibraryDb& db) const;

    TextureCache& Cache() { return tex_cache_; }

private:
    struct TabDef {
        const char* key;
        const char* label;
    };

    static const int kTabCount = 8;
    static const int kGridCols = 5;
    static const int kGridRowsVisible = 2;

    int active_tab_;
    std::string retro_filter_;       // "" = all retro, or console_key ("snes", "n64", ...)
    std::string sort_mode_;          // "title", "recent", "console", "size"
    std::string search_query_;
    LayoutMode layout_;
    OverlayMode overlay_;

    std::vector<size_t> filtered_indices_;
    std::vector<std::string> retro_console_keys_;
    int selected_index_;
    int detail_btn_index_;           // 0 = Play, 1 = Favorite, 2 = Close
    int quick_menu_index_;           // 0 = Toggle Grid/Coverflow, 1 = Sort, 2 = Retro Console, 3 = Rescan, 4 = Clear Search, 5 = Exit
    int retro_pick_index_;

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

    void Begin2D();
    void DrawRect(float x, float y, float w, float h, u32 color);
    void DrawRectGradientV(float x, float y, float w, float h, u32 top_col, u32 bot_col);
    void DrawRectOutline(float x, float y, float w, float h, float thickness, u32 color);
    void DrawTexturedQuad(float x, float y, float w, float h, IDirect3DTexture9* tex, u32 tint = 0xFFFFFFFF);
    void DrawSkewedQuad(
        float x0, float y0, float x1, float y1,
        float x2, float y2, float x3, float y3,
        IDirect3DTexture9* tex, u32 tint
    );
    void DrawText(float x, float y, const std::string& text, float scale, u32 color);
    void DrawTextCentered(float cx, float y, const std::string& text, float scale, u32 color);
    void DrawPill(float x, float y, const std::string& label, float scale, u32 bg_col, u32 fg_col);
    static u32 ConsoleAccentColor(const LibraryItem& it);

    void RenderHeader(const LibraryDb& db, const std::vector<MountedDriveInfo>& drives, const ScanProgress& scan);
    void RenderFilterBar();
    void RenderGrid(const LibraryDb& db);
    void RenderCoverflow(const LibraryDb& db);
    void RenderDetailSheet(const LibraryDb& db);
    void RenderQuickMenu();
    void RenderRetroPicker();
    void RenderFooter(const std::string& toast_message);
#endif
};

} // namespace c360

#endif // C360_UI_DASHBOARD_UI_H
