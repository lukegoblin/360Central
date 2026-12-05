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

extern "C" {
    HANDLE WINAPI XexGetModuleHandle(LPCSTR moduleName, PHANDLE hand);
    DWORD WINAPI ExCreateThread(
        PHANDLE pHandle, DWORD dwStackSize, LPDWORD lpThreadId,
        PVOID apiThreadStartup, LPTHREAD_START_ROUTINE lpStartAddress,
        LPVOID lpParameter, DWORD dwCreationFlagsMarkers
    );
    // Hardware 48 kHz stereo mix tap (256 frames / 5.33ms per callback)
    HRESULT WINAPI XAudioRegisterRenderDriverClient(DWORD* pClientId, PVOID pCallback, PVOID pContext);
    HRESULT WINAPI XAudioUnregisterRenderDriverClient(DWORD clientId);
}

namespace {

static volatile bool g_plugin_running = true;
static c360::StreamBridgeConfig g_cfg;
static c360::StreamBridgeClient g_sender;
static CRITICAL_SECTION g_cfg_cs;
static DWORD g_xaudio_client_id = 0;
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

// XAudio render driver callback: receives 256 interleaved stereo float/PCM frames at 48 kHz
static void __stdcall OnXboxAudioRenderFrame(PVOID /*pContext*/, PVOID pAudioBuffer, DWORD dwByteCount) {
    if (!g_plugin_running || !pAudioBuffer || dwByteCount < 16) return;

    // Non-blocking lock so the real-time hardware audio mixer thread never stalls
    if (!TryEnterCriticalSection(&g_cfg_cs)) return;
    if (!g_cfg.audio_enabled || g_cfg.target_ip.empty()) {
        LeaveCriticalSection(&g_cfg_cs);
        return;
    }

    // Convert 32-bit float stereo samples (256 frames * 2 ch = 512 floats) -> s16le
    const size_t n_floats = dwByteCount / sizeof(float);
    const size_t capped = (n_floats > 1024) ? 1024 : n_floats;
    short pcm[1024];
    const float* fsrc = reinterpret_cast<const float*>(pAudioBuffer);
    for (size_t i = 0; i < capped; ++i) {
        float s = fsrc[i];
        if (s > 1.0f) s = 1.0f;
        if (s < -1.0f) s = -1.0f;
        pcm[i] = static_cast<short>(s * 32767.0f);
    }
    c360::u16 frames = static_cast<c360::u16>(capped / 2);
    if (frames > 0) {
        g_sender.SendAudioPcmFrame(pcm, frames, 48000, 2, false);
    }
    LeaveCriticalSection(&g_cfg_cs);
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

        // 2. Attach / detach live XAudio render driver client on demand
        if (latest.audio_enabled && !latest.target_ip.empty() && !g_xaudio_hooked) {
            if (SUCCEEDED(XAudioRegisterRenderDriverClient(&g_xaudio_client_id, reinterpret_cast<PVOID>(OnXboxAudioRenderFrame), NULL))) {
                g_xaudio_hooked = true;
            }
        } else if ((!latest.audio_enabled || latest.target_ip.empty()) && g_xaudio_hooked) {
            XAudioUnregisterRenderDriverClient(g_xaudio_client_id);
            g_xaudio_hooked = false;
            g_xaudio_client_id = 0;
        }

        Sleep(2000);
    }

    if (g_xaudio_hooked) {
        XAudioUnregisterRenderDriverClient(g_xaudio_client_id);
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
        HANDLE hThread = NULL;
        DWORD tid = 0;
        // Flag 2 = system thread that stays resident across title launches
        ExCreateThread(&hThread, 0, &tid, NULL, PluginWorkerThread, NULL, 2);
        if (hThread) CloseHandle(hThread);
    } else if (dwReason == DLL_PROCESS_DETACH) {
        g_plugin_running = false;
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
