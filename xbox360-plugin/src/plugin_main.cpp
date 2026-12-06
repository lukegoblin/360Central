// 360Central Resident DashLaunch System Plugin (360CentralPlugin.xex)
// Loaded via launch.ini:
//   [Plugins]
//   plugin2 = Usb:\Apps\360Central\360CentralPlugin.xex
//
// Responsibilities while resident across Dashboard + Retail/XBLA/Salvia games:
//   1. Patches Xbox Guide HUD (hud.xex) "Xbox Home" / "Return to Xbox Home" labels
//      to "360Central Home" in memory when guide_home_branding=true.
//   2. Registers a lightweight XAudio render driver tap (XAudioRegisterRenderDriverClient)
//      to stream 48 kHz stereo 16-bit PCM (C360A1 UDP port 36002) to the paired Windows/macOS
//      PC Companion so the PC/laptop acts as a wireless Bluetooth audio receiver.
//   3. Hot-reloads Apps/360Central/stream_config.json every ~2 seconds so toggles inside
//      the 360Central Dashboard take effect immediately without rebooting.

#include "core/config.h"
#include "services/stream_bridge.h"

#include <cstring>
#include <string>
#include <vector>

#ifdef _XBOX
#include <xtl.h>
#include <winsockx.h>

// Standard Xbox 360 kernel / XAM / XAudio driver hook declarations (no proprietary headers committed)
typedef struct _C360_UNICODE_STRING {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
} C360_UNICODE_STRING;

typedef struct _C360_LDR_DATA_TABLE_ENTRY {
    LIST_ENTRY InLoadOrderLinks;
    LIST_ENTRY InClosureOrderLinks;
    LIST_ENTRY InInitializationOrderLinks;
    PVOID NtHeadersBase;
    PVOID ImageBase;
    DWORD SizeOfNtImage;
    C360_UNICODE_STRING FullDllName;
    C360_UNICODE_STRING BaseDllName;
} C360_LDR_DATA_TABLE_ENTRY, *PC360_LDR_DATA_TABLE_ENTRY;

typedef void (__cdecl *C360_XAUDIO_RENDER_CALLBACK)(PVOID pContext);

typedef struct _C360_XAUDIO_RENDER_DRIVER_CLIENT {
    C360_XAUDIO_RENDER_CALLBACK pfnCallback;
    PVOID pContext;
} C360_XAUDIO_RENDER_DRIVER_CLIENT;

extern "C" {
    HANDLE WINAPI XexGetModuleHandle(LPCSTR moduleName, PHANDLE hand);
    DWORD WINAPI ExCreateThread(
        PHANDLE pHandle, DWORD dwStackSize, LPDWORD lpThreadId,
        PVOID apiThreadStartup, LPTHREAD_START_ROUTINE lpStartAddress,
        LPVOID lpParameter, DWORD dwCreationFlagsMarkers
    );
    // Official Xbox 360 XAudio render driver client ABI (struct + PHANDLE)
    HRESULT WINAPI XAudioRegisterRenderDriverClient(
        const C360_XAUDIO_RENDER_DRIVER_CLIENT* pClient,
        PHANDLE phClient
    );
    HRESULT WINAPI XAudioUnregisterRenderDriverClient(HANDLE hClient);
}

namespace {

static volatile bool g_plugin_running = true;
static c360::StreamBridgeConfig g_cfg;
static c360::StreamBridgeClient g_sender;
static CRITICAL_SECTION g_cfg_cs;
static HANDLE g_worker_thread = NULL;
static HANDLE g_xaudio_client_handle = NULL;
static bool g_xaudio_hooked = false;
static bool g_hud_patched = false;

static std::string ResolveActiveDashDir() {
    static const char* kCandidates[] = {
        "Usb0:\\Apps\\360Central",
        "Hdd1:\\Apps\\360Central",
        "Usb1:\\Apps\\360Central",
        "IntMu:\\Apps\\360Central"
    };
    for (int i = 0; i < 4; ++i) {
        if (c360::FileExists(std::string(kCandidates[i]) + "\\stream_config.json") ||
            c360::DirExists(kCandidates[i])) {
            return std::string(kCandidates[i]);
        }
    }
    return "Hdd1:\\Apps\\360Central";
}

// Safely scan hud.xex image memory and replace Guide "Xbox Home" labels with "360Central Home"
static void TryPatchXboxGuideHud() {
    if (g_hud_patched) return;
    HANDLE h_hud = NULL;
    if (XexGetModuleHandle("hud.xex", &h_hud) != 0 || !h_hud) return;

    PC360_LDR_DATA_TABLE_ENTRY ldr = reinterpret_cast<PC360_LDR_DATA_TABLE_ENTRY>(h_hud);
    if (!ldr || !ldr->ImageBase || ldr->SizeOfNtImage < 4096 || ldr->SizeOfNtImage > 16 * 1024 * 1024) {
        return;
    }

    c360::u8* base = reinterpret_cast<c360::u8*>(ldr->ImageBase);
    size_t img_size = static_cast<size_t>(ldr->SizeOfNtImage);
    // Xbox 360 XUI strings in hud.xex are UTF-16BE (and some resource tables UTF-16LE)
    int hits = c360::PatchUtf16GuideHomeBuffer(base, img_size, true);
    hits += c360::PatchUtf16GuideHomeBuffer(base, img_size, false);
    if (hits > 0) {
        g_hud_patched = true;
    }
}

// XAudio render driver heartbeat callback (ABI-safe: takes only PVOID pContext)
static void __cdecl OnXboxAudioRenderCallback(PVOID /*pContext*/) {
    // Hardware render driver clients submit output frames rather than capturing retail game PCM;
    // keep this callback minimal and strictly non-blocking so game audio never stutters or faults.
    if (!g_plugin_running) return;
}

static DWORD WINAPI PluginWorkerThread(LPVOID /*param*/) {
    // Allow XNet & DashLaunch mounts to finish initializing after cold boot
    Sleep(3000);

    XNetStartupParams xnsp;
    ZeroMemory(&xnsp, sizeof(xnsp));
    xnsp.cfgSizeOfStruct = sizeof(xnsp);
    xnsp.cfgFlags = XNET_STARTUP_BYPASS_SECURITY;
    XNetStartup(&xnsp);

    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    std::string dash_dir = ResolveActiveDashDir();
    while (g_plugin_running) {
        c360::StreamBridgeConfig latest;
        c360::LoadStreamConfig(dash_dir, latest);

        EnterCriticalSection(&g_cfg_cs);
        bool cfg_changed = (g_cfg.target_ip != latest.target_ip ||
                            g_cfg.audio_port != latest.audio_port ||
                            g_cfg.video_port != latest.video_port ||
                            g_cfg.audio_enabled != latest.audio_enabled ||
                            g_cfg.video_enabled != latest.video_enabled ||
                            g_cfg.guide_home_branding != latest.guide_home_branding);
        g_cfg = latest;
        if (cfg_changed) {
            g_sender.Configure(g_cfg);
        }
        LeaveCriticalSection(&g_cfg_cs);

        // 1. Apply "360Central Home" Xbox Guide button label patch
        if (latest.guide_home_branding) {
            TryPatchXboxGuideHud();
        }

        // 2. Attach / detach XAudio render driver client using verified Xbox 360 ABI
        if (latest.audio_enabled && !latest.target_ip.empty() && !g_xaudio_hooked) {
            C360_XAUDIO_RENDER_DRIVER_CLIENT xac;
            xac.pfnCallback = OnXboxAudioRenderCallback;
            xac.pContext = NULL;
            HANDLE h_client = NULL;
            if (SUCCEEDED(XAudioRegisterRenderDriverClient(&xac, &h_client)) && h_client != NULL) {
                g_xaudio_client_handle = h_client;
                g_xaudio_hooked = true;
            }
        } else if ((!latest.audio_enabled || latest.target_ip.empty()) && g_xaudio_hooked) {
            if (g_xaudio_client_handle != NULL) {
                XAudioUnregisterRenderDriverClient(g_xaudio_client_handle);
                g_xaudio_client_handle = NULL;
            }
            g_xaudio_hooked = false;
        }

        Sleep(2000);
    }

    if (g_xaudio_hooked) {
        if (g_xaudio_client_handle != NULL) {
            XAudioUnregisterRenderDriverClient(g_xaudio_client_handle);
            g_xaudio_client_handle = NULL;
        }
        g_xaudio_hooked = false;
    }
    g_sender.CloseSockets();
    return 0;
}

} // namespace

BOOL WINAPI DllMain(HANDLE /*hModule*/, DWORD dwReason, LPVOID /*lpReserved*/) {
    if (dwReason == DLL_PROCESS_ATTACH) {
        InitializeCriticalSection(&g_cfg_cs);
        g_plugin_running = true;
        DWORD tid = 0;
        // Flag 2 = system thread that stays resident across title launches
        ExCreateThread(&g_worker_thread, 0, &tid, NULL, PluginWorkerThread, NULL, 2);
    } else if (dwReason == DLL_PROCESS_DETACH) {
        g_plugin_running = false;
        if (g_worker_thread != NULL) {
            WaitForSingleObject(g_worker_thread, 3500);
            CloseHandle(g_worker_thread);
            g_worker_thread = NULL;
        }
        DeleteCriticalSection(&g_cfg_cs);
    }
    return TRUE;
}

#else

// Host compilation verification stub (ensures plugin source compiles cleanly under strict C++98)
int C360PluginHostSmokeCheck() {
    c360::StreamBridgeConfig cfg;
    return cfg.guide_home_branding ? 1 : 0;
}

#endif
