// 360Central Native Xbox 360 Dashboard — Phase 1 Unified Library & 60fps D3D9 Dashboard
// Compiles cleanly under VS2010 + Official Xbox 360 SDK (XDK) using $(XEDK)
// and also builds a Win32 host verification harness for automated testing.

#include "core/config.h"
#include "core/library_db.h"
#include "launcher/launcher.h"
#include "parsers/library_scanner.h"
#include "parsers/stfs_parser.h"
#include "parsers/xex_xbe_parser.h"
#include "ui/dashboard_ui.h"
#include "ui/input.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifdef _XBOX
#include <xtl.h>
#include <d3d9.h>
#else
#include <iostream>
#endif

namespace {

static std::string ResolveDashboardDir(
    const std::vector<c360::MountedDriveInfo>& drives,
    const c360::TxbmConfig& txbm
) {
    if (!txbm.source_drive.empty()) {
        return c360::JoinPath(txbm.source_drive, txbm.dashboard_path);
    }
    for (size_t i = 0; i < drives.size(); ++i) {
        if (drives[i].available && c360::ToLowerAscii(drives[i].mount_name) != "hddx:") {
            std::string cand = c360::JoinPath(drives[i].mount_name, txbm.dashboard_path);
            if (c360::DirExists(cand)) return cand;
        }
    }
    for (size_t i = 0; i < drives.size(); ++i) {
        if (drives[i].available && c360::ToLowerAscii(drives[i].mount_name) != "hddx:") {
            return c360::JoinPath(drives[i].mount_name, txbm.dashboard_path);
        }
    }
    return txbm.dashboard_path;
}

} // namespace

#ifdef _XBOX

namespace {

static IDirect3D9*       g_d3d    = NULL;
static IDirect3DDevice9* g_device = NULL;

static bool InitD3D9() {
    g_d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!g_d3d) return false;

    D3DPRESENT_PARAMETERS d3dpp;
    ZeroMemory(&d3dpp, sizeof(d3dpp));
    d3dpp.BackBufferWidth            = 1280;
    d3dpp.BackBufferHeight           = 720;
    d3dpp.BackBufferFormat           = D3DFMT_A8R8G8B8;
    d3dpp.BackBufferCount            = 1;
    d3dpp.MultiSampleType            = D3DMULTISAMPLE_NONE;
    d3dpp.SwapEffect                 = D3DSWAPEFFECT_DISCARD;
    d3dpp.PresentationInterval       = D3DPRESENT_INTERVAL_ONE;
    d3dpp.EnableAutoDepthStencil     = TRUE;
    d3dpp.AutoDepthStencilFormat     = D3DFMT_D24S8;

    HRESULT hr = g_d3d->CreateDevice(
        0,
        D3DDEVTYPE_HAL,
        NULL,
        D3DCREATE_HARDWARE_VERTEXPROCESSING,
        &d3dpp,
        &g_device
    );
    return SUCCEEDED(hr) && g_device != NULL;
}

static bool PromptXboxSearchKeyboard(const std::string& current_query, std::string& out_query) {
    WCHAR init_w[128];
    WCHAR result_w[128];
    ZeroMemory(init_w, sizeof(init_w));
    ZeroMemory(result_w, sizeof(result_w));

    for (size_t i = 0; i < current_query.size() && i < 126; ++i) {
        init_w[i] = static_cast<WCHAR>(static_cast<unsigned char>(current_query[i]));
    }

    XOVERLAPPED ov;
    ZeroMemory(&ov, sizeof(ov));
    DWORD ret = XShowKeyboardUI(
        0,
        VKBD_DEFAULT,
        init_w,
        L"360Central Library Search",
        L"Filter by title, console, or Title ID (leave blank to clear):",
        result_w,
        127,
        &ov
    );
    if (ret != ERROR_IO_PENDING && ret != ERROR_SUCCESS) return false;

    while (!XHasOverlappedIoCompleted(&ov)) {
        Sleep(16);
    }

    if (XGetOverlappedResult(&ov, NULL, TRUE) != ERROR_SUCCESS) return false;

    out_query.clear();
    for (int i = 0; i < 127 && result_w[i] != 0; ++i) {
        if (result_w[i] >= 32 && result_w[i] <= 126) {
            out_query.push_back(static_cast<char>(result_w[i]));
        }
    }
    return true;
}

} // namespace

void __cdecl main() {
    std::vector<c360::MountedDriveInfo> drives;
    c360::TxbmConfig txbm_cfg;
    c360::DashboardSettings settings;
    std::vector<c360::ConsoleDefinition> consoles;
    c360::LibraryDb library;
    c360::AsyncLibraryScanner scanner;

    // 1. Mount storage partitions & read .txbm v5 + dashboard.json + consoles.json
    c360::MountStandardDrives(drives);
    c360::LoadTxbmFromDrives(drives, txbm_cfg);

    std::string dash_dir = ResolveDashboardDir(drives, txbm_cfg);
    c360::EnsureDir(dash_dir);
    std::string self_xex = c360::JoinPath(dash_dir, "360Central.xex");
    std::string db_path = c360::JoinPath(dash_dir, "library.db");

    c360::LoadDashboardSettings(dash_dir, settings);
    c360::LoadConsoleManifest(c360::JoinPath(dash_dir, "consoles.json"), consoles);

    // 2. Instant boot from cached library.db (< 2s DoD), then refresh incrementally in background
    library.Load(db_path);
    scanner.Start(drives, txbm_cfg, consoles);

    if (!InitD3D9()) {
        OutputDebugStringA("[360Central] D3D9 init failed — returning to system dashboard.\n");
        XLaunchNewImage("", 0);
        return;
    }

    c360::DashboardUI ui;
    if (!ui.InitGraphics(g_device)) {
        OutputDebugStringA("[360Central] UI HLSL init failed — returning to system dashboard.\n");
        g_device->Release();
        g_d3d->Release();
        XLaunchNewImage("", 0);
        return;
    }

    ui.ApplySettings(settings);
    ui.RebuildFilteredList(library, settings.last_item_id);

    c360::ControllerInput input;
    std::string toast_msg;
    int toast_timer = 0;

    for (;;) {
        // Merge completed background scan seamlessly without dropping frames
        if (scanner.HasFinishedResults()) {
            std::vector<c360::LibraryItem> scanned;
            if (scanner.TakeResults(scanned)) {
                library.MergeScannedItems(scanned);
                library.Save(db_path);
                ui.RebuildFilteredList(library);
                char msg[96];
                _snprintf_s(msg, sizeof(msg), _TRUNCATE, "Library synced: %u titles ready",
                            static_cast<unsigned int>(library.Items().size()));
                toast_msg = msg;
                toast_timer = 150;
            }
        }

        if (toast_timer > 0) {
            --toast_timer;
            if (toast_timer == 0) toast_msg.clear();
        }

        c360::InputFrame frame_in = input.Poll();
        c360::DashboardAction act = ui.Update(frame_in, library);

        if (act.type == c360::ACTION_EXIT_DASHBOARD) {
            ui.ExportSettings(settings);
            const c360::LibraryItem* cur = ui.FocusedItem(library);
            if (cur) settings.last_item_id = cur->id;
            c360::SaveDashboardSettings(dash_dir, settings);
            library.Save(db_path);
            break;
        } else if (act.type == c360::ACTION_SAVE_SETTINGS) {
            ui.ExportSettings(settings);
            c360::SaveDashboardSettings(dash_dir, settings);
            library.Save(db_path);
        } else if (act.type == c360::ACTION_RESCAN_LIBRARY) {
            c360::MountStandardDrives(drives);
            c360::LoadTxbmFromDrives(drives, txbm_cfg);
            scanner.Start(drives, txbm_cfg, consoles);
            toast_msg = "Rescanning all storage devices...";
            toast_timer = 120;
        } else if (act.type == c360::ACTION_OPEN_SEARCH_OSK) {
            std::string new_q;
            if (PromptXboxSearchKeyboard(ui.SearchQuery(), new_q)) {
                ui.SetSearchQuery(new_q, library);
            }
        } else if (act.type == c360::ACTION_LAUNCH_ITEM) {
            const c360::LibraryItem* target = library.FindById(act.item_id);
            if (target) {
                library.RecordLaunch(target->id, c360::CurrentUnixTimestamp());
                ui.ExportSettings(settings);
                settings.last_item_id = target->id;
                c360::SaveDashboardSettings(dash_dir, settings);
                library.Save(db_path);

                c360::LibraryItem item_copy = *target;
                c360::LaunchResult lr = c360::LaunchLibraryItem(item_copy, txbm_cfg, self_xex, false);
                if (!lr.ok) {
                    toast_msg = lr.message;
                    toast_timer = 210;
                }
            }
        }

        ui.Render(library, drives, scanner.GetProgress(), toast_msg);
    }

    scanner.WaitForCompletion();
    ui.ShutdownGraphics();
    if (g_device) g_device->Release();
    if (g_d3d)    g_d3d->Release();
    XLaunchNewImage("", 0);
}

#else

// Win32 Host Verification & Self-Test Harness
// Exercises the exact Phase 1 C++ codebase (storage, .txbm v5, consoles.json,
// STFS/XEX2/XBE/Salvia async scanner, library.db persistence, DashboardUI state machine,
// LRU TextureCache, and Launcher/Salvia handoff writer).
int main(int argc, char** argv) {
    std::string test_root = ".";
    std::string consoles_override = "";
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
            test_root = argv[++i];
        } else if (std::strcmp(argv[i], "--consoles") == 0 && i + 1 < argc) {
            consoles_override = argv[++i];
        }
    }

    std::vector<c360::MountedDriveInfo> drives;
    c360::TxbmConfig txbm_cfg;
    c360::MountStandardDrives(drives, test_root);
    c360::LoadTxbmFromDrives(drives, txbm_cfg);

    std::string dash_dir = ResolveDashboardDir(drives, txbm_cfg);
    c360::EnsureDir(dash_dir);

    std::vector<c360::ConsoleDefinition> consoles;
    std::string consoles_path = consoles_override.empty()
        ? c360::JoinPath(dash_dir, "consoles.json")
        : consoles_override;
    bool loaded_manifest = c360::LoadConsoleManifest(consoles_path, consoles);

    c360::AsyncLibraryScanner scanner;
    scanner.Start(drives, txbm_cfg, consoles);
    scanner.WaitForCompletion();

    std::vector<c360::LibraryItem> scanned;
    scanner.TakeResults(scanned);

    c360::LibraryDb db;
    db.MergeScannedItems(scanned);

    std::string db_path = c360::JoinPath(dash_dir, "library.db");
    bool saved_db = db.Save(db_path);

    c360::LibraryDb reloaded;
    bool loaded_db = reloaded.Load(db_path);

    c360::DashboardUI ui;
    ui.RebuildFilteredList(reloaded);

    std::cout << "360Central Phase 1 Host Harness\n";
    std::cout << "  root            : " << test_root << "\n";
    std::cout << "  txbm_loaded     : " << (txbm_cfg.loaded_from_disk ? "true" : "false")
              << " (v" << txbm_cfg.version << ")\n";
    std::cout << "  consoles_loaded : " << consoles.size()
              << " (manifest=" << (loaded_manifest ? "json" : "fallback") << ")\n";
    std::cout << "  scanned_items   : " << scanned.size() << "\n";
    std::cout << "  db_roundtrip    : save=" << (saved_db ? "ok" : "fail")
              << " load=" << (loaded_db ? "ok" : "fail")
              << " count=" << reloaded.Items().size() << "\n";

    // Print discovered items summary
    for (size_t i = 0; i < reloaded.Items().size(); ++i) {
        const c360::LibraryItem& it = reloaded.Items()[i];
        std::cout << "  ITEM [" << c360::CategoryToString(it.category)
                  << "/" << c360::LaunchKindToString(it.launch_kind)
                  << "] title=\"" << it.title
                  << "\" console=" << it.console_key
                  << " tid=" << c360::FormatHexU32(it.title_id)
                  << " dlc=" << it.dlc_count
                  << " tu=" << it.tu_count
                  << " thumb=" << (it.has_embedded_icon ? 1 : 0)
                  << " cover=" << (it.cover_path.empty() ? "none" : c360::BaseName(it.cover_path))
                  << "\n";
    }

    // Exercise UI controller state machine: tab switch, coverflow toggle, detail sheet, favorite, search
    c360::InputFrame in;
    in.btn_back = true;
    ui.Update(in, reloaded); // Open Quick Menu
    in = c360::InputFrame();
    in.btn_a = true;
    ui.Update(in, reloaded); // Toggle Grid -> Coverflow
    std::cout << "  ui_layout_after_toggle : " << (ui.CurrentLayout() == c360::LAYOUT_COVERFLOW ? "coverflow" : "grid") << "\n";

    // Exercise TextureCache LRU eviction with tight 512 KB budget (2 textures max)
    ui.Cache().Init(512 * 1024);
    for (size_t i = 0; i < reloaded.Items().size(); ++i) {
        ui.Cache().BeginFrame();
        ui.Cache().SimulateLoadCover(reloaded.Items()[i]);
    }
    std::cout << "  tex_cache_bytes : " << ui.Cache().CurrentBytes()
              << " evictions=" << ui.Cache().EvictionCount() << "\n";

    // Exercise launcher dry-run + Salvia handoff file creation for every item
    std::string self_xex = c360::JoinPath(dash_dir, "360Central.xex");
    for (size_t i = 0; i < reloaded.Items().size(); ++i) {
        c360::LaunchResult lr = c360::LaunchLibraryItem(reloaded.Items()[i], txbm_cfg, self_xex, true);
        if (!lr.ok) {
            std::cerr << "  LAUNCH DRY-RUN FAILED for " << reloaded.Items()[i].id << ": " << lr.message << "\n";
            return 2;
        }
    }

    std::cout << "  SELF-TEST OK\n";
    return 0;
}

#endif
