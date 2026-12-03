#include "dashboard_ui.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace c360 {

// 360Central GitHub-Dark Palette (ARGB)
static const u32 kColBgPrimary    = 0xFF0D1117;
static const u32 kColBgSecondary  = 0xFF161B22;
static const u32 kColBgElevated   = 0xFF21262D;
static const u32 kColBorder       = 0xFF30363D;
static const u32 kColAccent       = 0xFF58A6FF;
static const u32 kColAccentSoft   = 0xFF1F3B5C;
static const u32 kColXboxGreen    = 0xFF3FB950;
static const u32 kColWarning      = 0xFFD29922;
static const u32 kColDanger       = 0xFFF85149;
static const u32 kColTextPrimary  = 0xFFE6EDF3;
static const u32 kColTextMuted    = 0xFF8B949E;
static const u32 kColScrim        = 0xCC06090F;

static const char* kTabKeys[8] = {
    "all", "xbox360", "xbla", "xbox_og", "retro", "homebrew", "favorites", "recent"
};
static const char* kTabLabels[8] = {
    "All", "Xbox 360", "XBLA", "Xbox OG", "Retro", "Homebrew", "Favorites", "Recent"
};

DashboardUI::DashboardUI()
    : active_tab_(0),
      retro_filter_(""),
      sort_mode_("title"),
      search_query_(""),
      layout_(LAYOUT_GRID),
      overlay_(OVERLAY_NONE),
      selected_index_(0),
      detail_btn_index_(0),
      quick_menu_index_(0),
      retro_pick_index_(0),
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
#endif
{}

DashboardUI::~DashboardUI() {
#ifdef _XBOX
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
    layout_ = (settings.layout_mode == "coverflow") ? LAYOUT_COVERFLOW : LAYOUT_GRID;
    sort_mode_ = settings.sort_mode.empty() ? std::string("title") : settings.sort_mode;
    active_tab_ = 0;
    for (int i = 0; i < kTabCount; ++i) {
        if (settings.default_view == kTabKeys[i]) {
            active_tab_ = i;
            break;
        }
    }
}

void DashboardUI::ExportSettings(DashboardSettings& settings) const {
    settings.layout_mode = (layout_ == LAYOUT_COVERFLOW) ? "coverflow" : "grid";
    settings.sort_mode = sort_mode_;
    settings.default_view = ActiveTabKey();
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
        if (in.nav_left)  detail_btn_index_ = (detail_btn_index_ + 2) % 3;
        if (in.nav_right) detail_btn_index_ = (detail_btn_index_ + 1) % 3;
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
            } else {
                overlay_ = OVERLAY_NONE;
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
        static const int kMenuCount = 6;
        if (in.btn_b || in.btn_back) {
            overlay_ = OVERLAY_NONE;
            return act;
        }
        if (in.nav_up)   quick_menu_index_ = (quick_menu_index_ + kMenuCount - 1) % kMenuCount;
        if (in.nav_down) quick_menu_index_ = (quick_menu_index_ + 1) % kMenuCount;
        if (in.btn_a) {
            if (quick_menu_index_ == 0) {
                layout_ = (layout_ == LAYOUT_GRID) ? LAYOUT_COVERFLOW : LAYOUT_GRID;
                overlay_ = OVERLAY_NONE;
                act.type = ACTION_SAVE_SETTINGS;
            } else if (quick_menu_index_ == 1) {
                CycleSortMode(db);
                act.type = ACTION_SAVE_SETTINGS;
            } else if (quick_menu_index_ == 2) {
                overlay_ = OVERLAY_RETRO_PICK;
                retro_pick_index_ = 0;
            } else if (quick_menu_index_ == 3) {
                overlay_ = OVERLAY_NONE;
                act.type = ACTION_RESCAN_LIBRARY;
            } else if (quick_menu_index_ == 4) {
                search_query_ = "";
                retro_filter_ = "";
                overlay_ = OVERLAY_NONE;
                RebuildFilteredList(db);
            } else if (quick_menu_index_ == 5) {
                act.type = ACTION_EXIT_DASHBOARD;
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

// ============ XBOX 360 D3D9 HLSL RENDERER ============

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
    tex_cache_.Init(device_, 24 * 1024 * 1024);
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

void DashboardUI::DrawTexturedQuad(float x, float y, float w, float h, IDirect3DTexture9* tex, u32 tint) {
    DrawSkewedQuad(x, y, x + w, y, x, y + h, x + w, y + h, tex, tint);
}

void DashboardUI::DrawSkewedQuad(
    float x0, float y0, float x1, float y1,
    float x2, float y2, float x3, float y3,
    IDirect3DTexture9* tex, u32 tint
) {
    QuadVertex v[4] = {
        { x0, y0, 0.0f, tint, 0.0f, 0.0f },
        { x1, y1, 0.0f, tint, 1.0f, 0.0f },
        { x2, y2, 0.0f, tint, 0.0f, 1.0f },
        { x3, y3, 0.0f, tint, 1.0f, 1.0f },
    };
    device_->SetTexture(0, tex ? tex : white_tex_);
    device_->SetPixelShader(ps_textured_);
    device_->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(QuadVertex));
}

void DashboardUI::DrawText(float x, float y, const std::string& text, float scale, u32 color) {
    IDirect3DTexture9* atlas = font_.AtlasTexture();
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

u32 DashboardUI::ConsoleAccentColor(const LibraryItem& it) {
    switch (it.category) {
        case CAT_XBOX360:  return kColXboxGreen;
        case CAT_XBLA:     return 0xFF2EA043;
        case CAT_XBOX_OG:  return 0xFF1F6FEB;
        case CAT_HOMEBREW: return 0xFFA371F7;
        case CAT_RETRO:
        default:           return kColAccent;
    }
}

void DashboardUI::RenderHeader(
    const LibraryDb& db,
    const std::vector<MountedDriveInfo>& drives,
    const ScanProgress& scan
) {
    DrawRect(0.0f, 0.0f, 1280.0f, 62.0f, kColBgSecondary);
    DrawRect(0.0f, 62.0f, 1280.0f, 2.0f, kColBorder);

    // Brand emblem + title
    DrawRect(36.0f, 16.0f, 28.0f, 28.0f, kColXboxGreen);
    DrawText(42.0f, 23.0f, "36", 1.75f, kColBgPrimary);
    DrawText(76.0f, 19.0f, "360Central", 2.5f, kColTextPrimary);

    char count_buf[64];
    _snprintf_s(
        count_buf, sizeof(count_buf), _TRUNCATE,
        "%u titles  |  %s",
        static_cast<unsigned int>(filtered_indices_.size()),
        layout_ == LAYOUT_COVERFLOW ? "Coverflow" : "Grid"
    );
    DrawPill(280.0f, 18.0f, count_buf, 1.5f, kColBgElevated, kColTextMuted);

    // Background scan badge or drive status pills on right
    if (scan.running) {
        DrawPill(860.0f, 18.0f, BitmapFont::Truncate("Scanning: " + scan.current_stage, 360.0f, 1.5f),
                 1.5f, kColAccentSoft, kColAccent);
    } else {
        float dx = 1244.0f;
        for (size_t i = 0; i < drives.size(); ++i) {
            if (!drives[i].available || ToLowerAscii(drives[i].mount_name) == "hddx:") continue;
            std::string lbl = drives[i].mount_name + " " + FormatSizeHuman(drives[i].free_bytes);
            float pw = BitmapFont::MeasureWidth(lbl, 1.35f) + 14.0f;
            dx -= pw;
            DrawPill(dx, 19.0f, lbl, 1.35f,
                     drives[i].has_txbm ? 0xFF193524 : kColBgElevated,
                     drives[i].has_txbm ? kColXboxGreen : kColTextMuted);
            dx -= 8.0f;
        }
    }
    (void)db;
}

void DashboardUI::RenderFilterBar() {
    DrawRect(0.0f, 64.0f, 1280.0f, 44.0f, kColBgPrimary);
    DrawRect(0.0f, 108.0f, 1280.0f, 1.0f, kColBorder);

    float tx = 36.0f;
    for (int i = 0; i < kTabCount; ++i) {
        std::string lbl = kTabLabels[i];
        if (i == 4 && !retro_filter_.empty()) {
            lbl += ": " + retro_filter_;
        }
        float w = BitmapFont::MeasureWidth(lbl, 1.6f) + 22.0f;
        bool active = (i == active_tab_);
        if (active) {
            DrawRect(tx, 70.0f, w, 32.0f, kColAccentSoft);
            DrawRect(tx, 105.0f, w, 3.0f, kColAccent);
        }
        DrawText(tx + 11.0f, 79.0f, lbl, 1.6f, active ? kColTextPrimary : kColTextMuted);
        tx += w + 8.0f;
    }

    if (!search_query_.empty()) {
        std::string sq = "Search: " + search_query_;
        float sw = BitmapFont::MeasureWidth(sq, 1.5f) + 16.0f;
        DrawPill(1244.0f - sw, 74.0f, sq, 1.5f, 0xFF3A2D12, kColWarning);
    }
}

void DashboardUI::RenderGrid(const LibraryDb& db) {
    const std::vector<LibraryItem>& items = db.Items();
    if (filtered_indices_.empty()) {
        DrawTextCentered(640.0f, 320.0f, "No titles found in this category.", 2.2f, kColTextMuted);
        DrawTextCentered(640.0f, 355.0f, "Press LB/RB to switch tabs or Back -> Rescan Drives.", 1.5f, kColTextMuted);
        return;
    }

    const float kMarginX = 40.0f;
    const float kStartY  = 126.0f;
    const float kGapX    = 18.0f;
    const float kGapY    = 18.0f;
    const float kCardW   = 225.0f;
    const float kCardH   = 258.0f;

    int first_row = static_cast<int>(scroll_row_visual_);
    if (first_row < 0) first_row = 0;
    int last_row = first_row + kGridRowsVisible + 1;

    for (int row = first_row; row <= last_row; ++row) {
        float y = kStartY + (static_cast<float>(row) - scroll_row_visual_) * (kCardH + kGapY);
        if (y + kCardH < 108.0f || y > 670.0f) continue;

        for (int col = 0; col < kGridCols; ++col) {
            int idx = row * kGridCols + col;
            if (idx < 0 || idx >= static_cast<int>(filtered_indices_.size())) continue;

            const LibraryItem& it = items[filtered_indices_[static_cast<size_t>(idx)]];
            bool focused = (idx == selected_index_);
            float x = kMarginX + col * (kCardW + kGapX);

            // Card container
            DrawRect(x, y, kCardW, kCardH, focused ? kColBgElevated : kColBgSecondary);
            u32 accent = ConsoleAccentColor(it);

            // Artwork area (190px tall)
            const float art_x = x + 6.0f;
            const float art_y = y + 6.0f;
            const float art_w = kCardW - 12.0f;
            const float art_h = 186.0f;

            IDirect3DTexture9* cover = tex_cache_.GetOrLoadCover(it);
            if (cover) {
                DrawTexturedQuad(art_x, art_y, art_w, art_h, cover, 0xFFFFFFFF);
            } else {
                DrawRectGradientV(art_x, art_y, art_w, art_h, 0xFF1D2430, kColBgPrimary);
                DrawRect(art_x, art_y, art_w, 4.0f, accent);
                DrawTextCentered(art_x + art_w * 0.5f, art_y + 72.0f,
                                 BitmapFont::Truncate(it.console_name, art_w - 16.0f, 1.5f),
                                 1.5f, accent);
                DrawTextCentered(art_x + art_w * 0.5f, art_y + 100.0f,
                                 BitmapFont::Truncate(it.title, art_w - 16.0f, 1.4f),
                                 1.4f, kColTextMuted);
            }

            // Console badge pill & favorite star
            DrawPill(art_x + 6.0f, art_y + 6.0f,
                     BitmapFont::Truncate(it.console_name, 130.0f, 1.15f),
                     1.15f, 0xCC0D1117, accent);
            if (it.favorite) {
                DrawPill(art_x + art_w - 28.0f, art_y + 6.0f, "*", 1.4f, 0xCC0D1117, kColWarning);
            }

            // Title & metadata footer
            std::string title_line = BitmapFont::Truncate(it.title, kCardW - 18.0f, 1.55f);
            DrawText(x + 9.0f, y + 202.0f, title_line, 1.55f, focused ? kColTextPrimary : 0xFFC9D1D9);

            std::string sub = FormatSizeHuman(it.size_bytes) + "  " + LaunchKindToString(it.launch_kind);
            DrawText(x + 9.0f, y + 228.0f, BitmapFont::Truncate(sub, kCardW - 18.0f, 1.25f),
                     1.25f, kColTextMuted);

            // Focus glow frame
            if (focused) {
                DrawRectOutline(x - 2.0f, y - 2.0f, kCardW + 4.0f, kCardH + 4.0f, 3.0f, kColAccent);
            } else {
                DrawRectOutline(x, y, kCardW, kCardH, 1.0f, kColBorder);
            }
        }
    }
}

void DashboardUI::RenderCoverflow(const LibraryDb& db) {
    const std::vector<LibraryItem>& items = db.Items();
    if (filtered_indices_.empty()) {
        DrawTextCentered(640.0f, 320.0f, "No titles found in this category.", 2.2f, kColTextMuted);
        return;
    }

    const int count = static_cast<int>(filtered_indices_.size());
    const float center_x = 640.0f;
    const float center_y = 355.0f;

    // Draw side cards from outer-most inward so center focal card renders cleanly on top
    for (int dist = 4; dist >= 0; --dist) {
        for (int side = -1; side <= 1; side += 2) {
            if (dist == 0 && side == 1) continue;
            int idx = selected_index_ + (dist * side);
            if (idx < 0 || idx >= count) continue;

            const LibraryItem& it = items[filtered_indices_[static_cast<size_t>(idx)]];
            float rel = static_cast<float>(idx) - coverflow_visual_idx_;
            float abs_rel = std::fabs(rel);

            float card_w = (dist == 0) ? 260.0f : (210.0f - abs_rel * 16.0f);
            float card_h = (dist == 0) ? 330.0f : (270.0f - abs_rel * 20.0f);
            float cx = center_x + rel * 195.0f;
            float top_y = center_y - card_h * 0.5f;
            float tilt = (rel == 0.0f) ? 0.0f : ((rel > 0.0f ? 1.0f : -1.0f) * 24.0f);

            float x0 = cx - card_w * 0.5f;
            float x1 = cx + card_w * 0.5f;
            float y0 = top_y + (rel < 0.0f ? -tilt : tilt) * 0.35f;
            float y1 = top_y + (rel > 0.0f ? -tilt : tilt) * 0.35f;
            float y2 = top_y + card_h - (rel < 0.0f ? -tilt : tilt) * 0.35f;
            float y3 = top_y + card_h - (rel > 0.0f ? -tilt : tilt) * 0.35f;

            u32 shade = (dist == 0) ? 0xFFFFFFFF : (dist == 1 ? 0xFFCCCCCC : 0xFF888888);
            IDirect3DTexture9* cover = tex_cache_.GetOrLoadCover(it);
            if (cover) {
                DrawSkewedQuad(x0, y0, x1, y1, x0, y2, x1, y3, cover, shade);
            } else {
                DrawSkewedQuad(x0, y0, x1, y1, x0, y2, x1, y3, white_tex_,
                               dist == 0 ? kColBgElevated : kColBgSecondary);
                DrawTextCentered(cx, center_y - 16.0f,
                                 BitmapFont::Truncate(it.title, card_w - 20.0f, 1.4f),
                                 1.4f, dist == 0 ? kColTextPrimary : kColTextMuted);
            }

            if (dist == 0) {
                DrawRectOutline(x0 - 3.0f, top_y - 3.0f, card_w + 6.0f, card_h + 6.0f, 3.0f, kColAccent);
            }
        }
    }

    // Caption bar below center cover
    const LibraryItem* cur = FocusedItem(db);
    if (cur) {
        DrawTextCentered(640.0f, 545.0f, BitmapFont::Truncate(cur->title, 960.0f, 2.4f), 2.4f, kColTextPrimary);
        std::string meta = cur->console_name + "  |  " + FormatSizeHuman(cur->size_bytes) +
                           "  |  " + LaunchKindToString(cur->launch_kind);
        if (cur->favorite) meta += "  |  * Favorite";
        DrawTextCentered(640.0f, 580.0f, meta, 1.5f, kColTextMuted);
    }
}

void DashboardUI::RenderDetailSheet(const LibraryDb& db) {
    const LibraryItem* it = FocusedItem(db);
    if (!it) return;

    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);

    const float mx = 190.0f, my = 115.0f, mw = 900.0f, mh = 490.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);

    // Left cover art preview
    IDirect3DTexture9* cover = tex_cache_.GetOrLoadCover(*it);
    if (cover) {
        DrawTexturedQuad(mx + 28.0f, my + 28.0f, 240.0f, 320.0f, cover, 0xFFFFFFFF);
    } else {
        DrawRect(mx + 28.0f, my + 28.0f, 240.0f, 320.0f, kColBgElevated);
        DrawTextCentered(mx + 148.0f, my + 178.0f, it->console_name, 1.6f, ConsoleAccentColor(*it));
    }

    // Right metadata column
    float rx = mx + 296.0f;
    DrawText(rx, my + 32.0f, BitmapFont::Truncate(it->title, 570.0f, 2.3f), 2.3f, kColTextPrimary);
    DrawPill(rx, my + 70.0f, it->console_name, 1.5f, kColBgElevated, ConsoleAccentColor(*it));
    DrawPill(rx + 180.0f, my + 70.0f, LaunchKindToString(it->launch_kind), 1.5f, kColBgElevated, kColTextMuted);

    char line[256];
    float ly = my + 122.0f;
    if (it->title_id != 0) {
        _snprintf_s(line, sizeof(line), _TRUNCATE, "Title ID : %08X   Media ID : %08X", it->title_id, it->media_id);
        DrawText(rx, ly, line, 1.5f, kColTextPrimary);
        ly += 28.0f;
    }
    _snprintf_s(line, sizeof(line), _TRUNCATE, "Size     : %s   Disc %u/%u",
                FormatSizeHuman(it->size_bytes).c_str(),
                static_cast<unsigned int>(it->disc_number),
                static_cast<unsigned int>(it->disc_count));
    DrawText(rx, ly, line, 1.5f, kColTextMuted);
    ly += 28.0f;

    if (it->dlc_count > 0 || it->tu_count > 0) {
        _snprintf_s(line, sizeof(line), _TRUNCATE, "Add-ons  : %u DLC   |   %u Title Update(s)",
                    static_cast<unsigned int>(it->dlc_count),
                    static_cast<unsigned int>(it->tu_count));
        DrawText(rx, ly, line, 1.5f, kColXboxGreen);
        ly += 28.0f;
    }

    _snprintf_s(line, sizeof(line), _TRUNCATE, "Played   : %u time(s)   Favorite: %s",
                static_cast<unsigned int>(it->play_count),
                it->favorite ? "Yes" : "No");
    DrawText(rx, ly, line, 1.5f, kColTextMuted);
    ly += 34.0f;

    DrawText(rx, ly, "Path:", 1.35f, kColTextMuted);
    DrawText(rx, ly + 22.0f, BitmapFont::Truncate(it->launch_path, 570.0f, 1.35f), 1.35f, kColAccent);

    // Interactive action buttons at bottom of sheet
    const char* btn_labels[3] = {
        "Play Title",
        it->favorite ? "Unfavorite" : "Add Favorite",
        "Close"
    };
    for (int i = 0; i < 3; ++i) {
        float bx = rx + i * 190.0f;
        float by = my + mh - 74.0f;
        bool active = (i == detail_btn_index_);
        u32 bg = active ? (i == 0 ? kColXboxGreen : kColAccent) : kColBgElevated;
        u32 fg = active ? kColBgPrimary : kColTextPrimary;
        DrawRect(bx, by, 174.0f, 44.0f, bg);
        DrawTextCentered(bx + 87.0f, by + 15.0f, btn_labels[i], 1.6f, fg);
    }
}

void DashboardUI::RenderQuickMenu() {
    DrawRect(0.0f, 0.0f, 1280.0f, 720.0f, kColScrim);

    const float mx = 420.0f, my = 150.0f, mw = 440.0f, mh = 390.0f;
    DrawRect(mx, my, mw, mh, kColBgSecondary);
    DrawRectOutline(mx, my, mw, mh, 2.0f, kColAccent);
    DrawText(mx + 24.0f, my + 22.0f, "Quick Menu", 2.2f, kColTextPrimary);

    std::string labels[6];
    labels[0] = std::string("Layout: ") + (layout_ == LAYOUT_GRID ? "Grid -> Coverflow" : "Coverflow -> Grid");
    labels[1] = "Sort By: " + sort_mode_;
    labels[2] = "Filter Retro Console...";
    labels[3] = "Rescan All Drives";
    labels[4] = "Clear Search & Filters";
    labels[5] = "Exit to System Dashboard";

    for (int i = 0; i < 6; ++i) {
        float iy = my + 74.0f + i * 48.0f;
        bool sel = (i == quick_menu_index_);
        DrawRect(mx + 20.0f, iy, mw - 40.0f, 40.0f, sel ? kColAccentSoft : kColBgElevated);
        if (sel) DrawRect(mx + 20.0f, iy, 4.0f, 40.0f, kColAccent);
        DrawText(mx + 36.0f, iy + 13.0f, labels[i], 1.6f, sel ? kColTextPrimary : kColTextMuted);
    }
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

void DashboardUI::RenderFooter(const std::string& toast_message) {
    DrawRect(0.0f, 672.0f, 1280.0f, 48.0f, kColBgSecondary);
    DrawRect(0.0f, 672.0f, 1280.0f, 1.0f, kColBorder);

    if (!toast_message.empty()) {
        DrawText(36.0f, 689.0f, BitmapFont::Truncate(toast_message, 1200.0f, 1.6f), 1.6f, kColXboxGreen);
    } else {
        DrawText(
            36.0f, 689.0f,
            "[A] Launch   [X] Details   [Y] Search   [LB/RB] Category   [LT/RT] A-Z   [Back] Quick Menu",
            1.45f, kColTextMuted
        );
    }

    if (letter_hud_timer_ > 0) {
        char buf[4] = { letter_hud_char_, '\0', '\0', '\0' };
        DrawRect(596.0f, 300.0f, 88.0f, 88.0f, 0xE6161B22);
        DrawRectOutline(596.0f, 300.0f, 88.0f, 88.0f, 3.0f, kColAccent);
        DrawTextCentered(640.0f, 326.0f, buf, 4.5f, kColTextPrimary);
    }
}

void DashboardUI::Render(
    const LibraryDb& db,
    const std::vector<MountedDriveInfo>& drives,
    const ScanProgress& scan_progress,
    const std::string& toast_message
) {
    if (!device_ || !vs_) return;
    tex_cache_.BeginFrame();

    device_->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, kColBgPrimary, 1.0f, 0);
    device_->BeginScene();
    Begin2D();

    RenderHeader(db, drives, scan_progress);
    RenderFilterBar();

    if (layout_ == LAYOUT_COVERFLOW) {
        RenderCoverflow(db);
    } else {
        RenderGrid(db);
    }

    if (overlay_ == OVERLAY_DETAIL) {
        RenderDetailSheet(db);
    } else if (overlay_ == OVERLAY_QUICK_MENU) {
        RenderQuickMenu();
    } else if (overlay_ == OVERLAY_RETRO_PICK) {
        RenderRetroPicker();
    }

    RenderFooter(toast_message);

    device_->EndScene();
    device_->Present(NULL, NULL, NULL, NULL);
}
#endif

} // namespace c360
