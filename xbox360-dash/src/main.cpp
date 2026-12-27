// 360Central Native Xbox 360 Dashboard — Phase 1 Unified Library & 60fps D3D9 Dashboard
// Compiles cleanly under VS2010 + Official Xbox 360 SDK (XDK) using $(XEDK)
// and also builds a Win32 host verification harness for automated testing.

#include "core/config.h"
#include "core/library_db.h"
#include "launcher/launcher.h"
#include "launcher/multi_disc.h"
#include "launcher/salvia_handoff.h"
#include "parsers/library_scanner.h"
#include "parsers/stfs_parser.h"
#include "parsers/xex_xbe_parser.h"
#include "services/asset_loader.h"
#include "services/companion_client.h"
#include "services/direct_download.h"
#include "services/file_manager.h"
#include "services/ftp_server.h"
#include "services/launch_ini.h"
#include "services/smc_hardware.h"
#include "services/stream_bridge.h"
#include "services/system_link.h"
#include "services/title_updates.h"
#include "services/trainers_cheats.h"
#include "ui/dashboard_ui.h"
#include "ui/input.h"
#include "ui/theme_engine.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _XBOX
#include <xtl.h>
#include <d3d9.h>
#elif defined(__XSDK__)
#include <cmath>
#include <pthread.h>
#include "xsdk/audio.h"
#include "xsdk/gpu.h"
#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/net.h"
#include "xsdk/present.h"
#include "xsdk/thread.h"
#include "xsdk/xam.h"

// Raise XAM socket/buffer limits so FTP & cover/ROM downloads run at full LAN speed.
extern "C" const XsdkNetworkLimits xsdk_network_limits = { 64, 16, 63, 63 };
#else
#include <iostream>
#if !defined(_WIN32)
#include <unistd.h>
#endif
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

#if defined(_XBOX) || defined(__XSDK__)

namespace {

static c360::ControllerInput* g_active_input = NULL;

#ifdef _XBOX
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
#else
static uint32_t g_disp_w = 1280;
static uint32_t g_disp_h = 720;

static void CopyAsciiToUtf16(const char* src, uint16_t* dst, size_t max_chars) {
    if (!dst || max_chars == 0) return;
    size_t i = 0;
    if (src) {
        for (; src[i] != '\0' && i + 1 < max_chars; ++i) {
            dst[i] = static_cast<uint16_t>(static_cast<unsigned char>(src[i]));
        }
    }
    dst[i] = 0;
}
#endif

static bool PromptXboxKeyboard(
    const char* title_ascii,
    const char* desc_ascii,
    const std::string& initial_text,
    std::string& out_text
) {
#ifdef _XBOX
    WCHAR title_w[128];
    WCHAR desc_w[128];
    WCHAR init_w[128];
    WCHAR result_w[128];
    ZeroMemory(title_w, sizeof(title_w));
    ZeroMemory(desc_w, sizeof(desc_w));
    ZeroMemory(init_w, sizeof(init_w));
    ZeroMemory(result_w, sizeof(result_w));

    for (size_t i = 0; title_ascii && title_ascii[i] && i < 126; ++i) {
        title_w[i] = static_cast<WCHAR>(static_cast<unsigned char>(title_ascii[i]));
    }
    for (size_t i = 0; desc_ascii && desc_ascii[i] && i < 126; ++i) {
        desc_w[i] = static_cast<WCHAR>(static_cast<unsigned char>(desc_ascii[i]));
    }
    for (size_t i = 0; i < initial_text.size() && i < 126; ++i) {
        init_w[i] = static_cast<WCHAR>(static_cast<unsigned char>(initial_text[i]));
    }

    XOVERLAPPED ov;
    ZeroMemory(&ov, sizeof(ov));
    DWORD ret = XShowKeyboardUI(
        0,
        VKBD_DEFAULT,
        init_w,
        title_w,
        desc_w,
        result_w,
        127,
        &ov
    );
    if (ret != ERROR_IO_PENDING && ret != ERROR_SUCCESS) return false;

    while (!XHasOverlappedIoCompleted(&ov)) {
        Sleep(16);
    }

    if (XGetOverlappedResult(&ov, NULL, TRUE) != ERROR_SUCCESS) {
        if (g_active_input) g_active_input->PollSilent();
        return false;
    }

    out_text.clear();
    for (int i = 0; i < 127 && result_w[i] != 0; ++i) {
        if (result_w[i] >= 32 && result_w[i] <= 126) {
            out_text.push_back(static_cast<char>(result_w[i]));
        }
    }
    if (g_active_input) g_active_input->PollSilent();
    return true;
#else
    uint16_t title_u16[128];
    uint16_t desc_u16[128];
    uint16_t init_u16[128];
    uint16_t result_u16[128];
    std::memset(title_u16, 0, sizeof(title_u16));
    std::memset(desc_u16, 0, sizeof(desc_u16));
    std::memset(init_u16, 0, sizeof(init_u16));
    std::memset(result_u16, 0, sizeof(result_u16));

    CopyAsciiToUtf16(title_ascii, title_u16, 128);
    CopyAsciiToUtf16(desc_ascii, desc_u16, 128);
    CopyAsciiToUtf16(initial_text.c_str(), init_u16, 128);

    uint32_t user_idx = 0;
    char gamertag[XSDK_XAM_GAMERTAG_BYTES];
    std::memset(gamertag, 0, sizeof(gamertag));
    if (xsdk_xam_signed_in_user(&user_idx, gamertag) != ERROR_SUCCESS || user_idx >= XSDK_XAM_USERS) {
        user_idx = 0;
    }

    XAM_OVERLAPPED ov;
    xsdk_xam_prepare(&ov);
    uint32_t ret = xsdk_xam_keyboard(user_idx, title_u16, desc_u16, init_u16, result_u16, 127, &ov);
    if (ret != ERROR_IO_PENDING && ret != ERROR_SUCCESS) {
        if (g_active_input) g_active_input->PollSilent();
        return false;
    }

    if (ret == ERROR_IO_PENDING) {
        for (;;) {
            // XAM dialogs only render while the title keeps presenting frames.
            uint32_t fb_addr = 0;
            if (NT_SUCCESS(xsdk_present_begin(&fb_addr, 5000))) {
                xsdk_gpu_set_target(g_disp_w, g_disp_h);
                xsdk_gpu_resolve(fb_addr, g_disp_w, g_disp_h, 0xFF0D1117u);
                xsdk_present_end();
            }
            if (g_active_input) g_active_input->PollSilent();
            uint32_t status = xsdk_xam_wait(&ov, 0, NULL);
            if (status == ERROR_IO_INCOMPLETE) continue;
            if (status != ERROR_SUCCESS || ov.extended_error != 0) {
                if (g_active_input) g_active_input->PollSilent();
                return false;
            }
            break;
        }
    }

    out_text.clear();
    for (int i = 0; i < 127 && result_u16[i] != 0; ++i) {
        if (result_u16[i] >= 32 && result_u16[i] <= 126) {
            out_text.push_back(static_cast<char>(result_u16[i]));
        }
    }
    if (g_active_input) g_active_input->PollSilent();
    return true;
#endif
}

static bool PromptXboxSearchKeyboard(const std::string& current_query, std::string& out_query) {
    return PromptXboxKeyboard(
        "360Central Library Search",
        "Filter by title, console, or Title ID (leave blank to clear):",
        current_query,
        out_query
    );
}

static bool EnsureFirstBootConsoleBackup(
    const std::string& dash_dir,
    const std::string& launch_ini_path,
    const c360::HardwareTelemetry& telemetry
) {
    if (dash_dir.empty()) return false;
    std::string backup_dir = c360::JoinPath(dash_dir, "console_backup");
    std::string info_path = c360::JoinPath(backup_dir, "console_info.txt");
    if (c360::FileExists(info_path)) {
        return false; // Already backed up on a previous boot; skip silently
    }

    c360::EnsureDir(backup_dir);

    std::ostringstream os;
    os << "# 360Central Seamless First-Boot Console Snapshot\n";
    os << "# Generated automatically without interrupting dashboard launch.\n";
    os << "dashboard_version = 0.0.18\n";
    os << "cpu_temp_c = " << telemetry.cpu_temp_c << "\n";
    os << "gpu_temp_c = " << telemetry.gpu_temp_c << "\n";
    os << "edram_temp_c = " << telemetry.edram_temp_c << "\n";
    os << "case_temp_c = " << telemetry.case_temp_c << "\n";
    os << "active_fan_percent = " << telemetry.active_fan_percent << "\n";
    os << "ip_address = " << telemetry.ip_address << "\n";
    os << "launch_ini_source = " << launch_ini_path << "\n";
    os << "platform = Xbox360\n";
    os << "seamless_autoboot = true\n";

    bool ok = c360::AtomicWriteTextFile(info_path, os.str());

    if (!launch_ini_path.empty() && c360::FileExists(launch_ini_path)) {
        std::string ini_bak = c360::JoinPath(backup_dir, "launch.ini.initial.bak");
        if (!c360::FileExists(ini_bak)) {
            std::ifstream src(launch_ini_path.c_str(), std::ios::binary);
            if (src.is_open()) {
                std::ostringstream ss;
                ss << src.rdbuf();
                c360::AtomicWriteTextFile(ini_bak, ss.str());
            }
        }
    }
    return ok;
}

#ifdef __XSDK__
// Non-blocking background PC Companion boot probe + LAN auto-discovery so dashboard boot
// and returning from games stay locked at 60fps with ZERO network freezes on the UI thread!
struct AsyncBootCompanionProbe {
    pthread_mutex_t lock;
    pthread_t thread_handle;
    bool has_thread;
    bool done;
    bool connected;
    bool allow_sweep;
    std::string hint_ip;
    int hint_port;
    std::string token;
    std::string connected_ip;
    int connected_port;
    c360::CompanionStatus status;
    std::vector<c360::DiscoveredCompanionHost> hosts;

    AsyncBootCompanionProbe()
        : has_thread(false),
          done(false),
          connected(false),
          allow_sweep(false),
          hint_port(c360::kCompanionDefaultHttpPort),
          connected_port(c360::kCompanionDefaultHttpPort) {
        pthread_mutex_init(&lock, NULL);
    }

    ~AsyncBootCompanionProbe() {
        if (has_thread) {
            pthread_join(thread_handle, NULL);
            has_thread = false;
        }
        pthread_mutex_destroy(&lock);
    }

    void Start(const std::string& ip, int port, const std::string& tok, bool sweep) {
        if (has_thread) return;
        hint_ip = ip;
        hint_port = port > 0 ? port : c360::kCompanionDefaultHttpPort;
        token = tok;
        allow_sweep = sweep;
        done = false;
        connected = false;
        if (pthread_create(&thread_handle, NULL, ThreadProc, this) == 0) {
            has_thread = true;
            HANDLE th = xsdk_pthread_handle(thread_handle);
            if (th) {
                xsdk_thread_place(th, 5);
                xsdk_thread_set_priority(th, -2, NULL);
            }
        }
    }

    static void* ThreadProc(void* param) {
        AsyncBootCompanionProbe* self = reinterpret_cast<AsyncBootCompanionProbe*>(param);
        c360::CompanionStatus st;
        std::vector<c360::DiscoveredCompanionHost> found;
        bool ok_conn = false;
        std::string out_ip = self->hint_ip;
        int out_port = self->hint_port;

        if (!self->hint_ip.empty() && !self->token.empty()) {
            c360::CompanionClient cli;
            cli.Configure(self->hint_ip, self->hint_port, self->token);
            std::string err;
            if (cli.FetchStatus(st, err)) {
                ok_conn = true;
            }
        }
        if (!ok_conn) {
            c360::CompanionClient::DiscoverHostsOnLan(
                found, c360::kCompanionUdpPort, 800, "255.255.255.255",
                self->hint_ip, self->hint_port, self->allow_sweep
            );
            if (!found.empty() && !self->token.empty()) {
                for (size_t i = 0; i < found.size(); ++i) {
                    c360::CompanionClient cli;
                    cli.Configure(found[i].host_ip, found[i].http_port, self->token);
                    std::string err;
                    if (cli.FetchStatus(st, err)) {
                        ok_conn = true;
                        out_ip = found[i].host_ip;
                        out_port = found[i].http_port;
                        break;
                    }
                }
            }
        }

        pthread_mutex_lock(&self->lock);
        self->connected = ok_conn;
        self->connected_ip = out_ip;
        self->connected_port = out_port;
        self->status = st;
        self->hosts.swap(found);
        self->done = true;
        pthread_mutex_unlock(&self->lock);
        return NULL;
    }

    bool TakeIfDone(
        bool& out_connected,
        std::string& out_ip,
        int& out_port,
        c360::CompanionStatus& out_status,
        std::vector<c360::DiscoveredCompanionHost>& out_hosts
    ) {
        if (!has_thread) return false;
        if (pthread_mutex_trylock(&lock) != 0) return false;
        bool is_done = done;
        if (is_done) {
            out_connected = connected;
            out_ip = connected_ip;
            out_port = connected_port;
            out_status = status;
            out_hosts.swap(hosts);
            done = false;
        }
        pthread_mutex_unlock(&lock);
        if (is_done) {
            pthread_join(thread_handle, NULL);
            has_thread = false;
            return true;
        }
        return false;
    }
};

// Background SMC hardware temperature + LAN IP poller (eliminates 5-second main-thread I2C stutters!)
struct AsyncTelemetryPoller {
    pthread_mutex_t lock;
    pthread_t thread_handle;
    bool has_thread;
    volatile bool stop_requested;
    bool has_update;
    c360::SmcHardwareMonitor* monitor;
    c360::HardwareTelemetry latest;

    AsyncTelemetryPoller()
        : has_thread(false), stop_requested(false), has_update(false), monitor(NULL) {
        pthread_mutex_init(&lock, NULL);
    }

    ~AsyncTelemetryPoller() {
        Stop();
        pthread_mutex_destroy(&lock);
    }

    void Start(c360::SmcHardwareMonitor* mon, const c360::HardwareTelemetry& initial) {
        if (has_thread || !mon) return;
        monitor = mon;
        latest = initial;
        stop_requested = false;
        if (pthread_create(&thread_handle, NULL, ThreadProc, this) == 0) {
            has_thread = true;
            HANDLE th = xsdk_pthread_handle(thread_handle);
            if (th) {
                xsdk_thread_place(th, 4);
                xsdk_thread_set_priority(th, -2, NULL);
            }
        }
    }

    void Stop() {
        stop_requested = true;
        if (has_thread) {
            pthread_join(thread_handle, NULL);
            has_thread = false;
        }
    }

    static void* ThreadProc(void* param) {
        AsyncTelemetryPoller* self = reinterpret_cast<AsyncTelemetryPoller*>(param);
        for (int waited_ms = 0; !self->stop_requested; ) {
            xsdk_thread_sleep(200);
            waited_ms += 200;
            if (waited_ms < 5000) continue;
            waited_ms = 0;
            if (self->monitor && !self->stop_requested) {
                c360::HardwareTelemetry sample = self->monitor->Poll();
                pthread_mutex_lock(&self->lock);
                self->latest = sample;
                self->has_update = true;
                pthread_mutex_unlock(&self->lock);
            }
        }
        return NULL;
    }

    bool TakeIfUpdated(c360::HardwareTelemetry& out) {
        if (!has_thread) return false;
        if (pthread_mutex_trylock(&lock) != 0) return false;
        bool got = has_update;
        if (got) {
            out = latest;
            has_update = false;
        }
        pthread_mutex_unlock(&lock);
        return got;
    }
};

// Background library.db JSON serializer & atomic writer (eliminates 300-1200ms USB flash freezes!)
struct AsyncLibraryDbSaver {
    pthread_mutex_t lock;
    pthread_t thread_handle;
    bool has_thread;
    volatile bool stop_requested;
    bool has_job;
    std::string pending_path;
    c360::LibraryDb pending_snap;

    AsyncLibraryDbSaver()
        : has_thread(false), stop_requested(false), has_job(false) {
        pthread_mutex_init(&lock, NULL);
    }

    ~AsyncLibraryDbSaver() {
        Stop();
        pthread_mutex_destroy(&lock);
    }

    void Start() {
        if (has_thread) return;
        stop_requested = false;
        if (pthread_create(&thread_handle, NULL, ThreadProc, this) == 0) {
            has_thread = true;
            HANDLE th = xsdk_pthread_handle(thread_handle);
            if (th) {
                xsdk_thread_place(th, 4);
                xsdk_thread_set_priority(th, -2, NULL);
            }
        }
    }

    void RequestSave(const c360::LibraryDb& db, const std::string& path) {
        if (!has_thread) Start();
        if (!has_thread) {
            db.Save(path);
            return;
        }
        if (pthread_mutex_trylock(&lock) != 0) return;
        pending_snap = db;
        pending_path = path;
        has_job = true;
        pthread_mutex_unlock(&lock);
    }

    void Stop() {
        stop_requested = true;
        if (has_thread) {
            pthread_join(thread_handle, NULL);
            has_thread = false;
        }
    }

    static void* ThreadProc(void* param) {
        AsyncLibraryDbSaver* self = reinterpret_cast<AsyncLibraryDbSaver*>(param);
        while (!self->stop_requested || self->has_job) {
            std::string path;
            c360::LibraryDb snap;
            bool got = false;
            pthread_mutex_lock(&self->lock);
            if (self->has_job) {
                path = self->pending_path;
                snap = self->pending_snap;
                self->has_job = false;
                got = true;
            }
            pthread_mutex_unlock(&self->lock);
            if (got && !path.empty()) {
                snap.Save(path);
            } else if (!self->stop_requested) {
                xsdk_thread_sleep(100);
            }
        }
        return NULL;
    }
};

// Native Xbox 360 Hardware 5.1 Dashboard UI Audio Engine (xsdk_audio_open).
// Plays crisp Xbox-style UI sounds & 5.1 surround test sweeps through the real kernel XAudio render driver
// so audio works seamlessly on TV/HDMI AND streams live through 360CentralPlugin.xex in the menu!
// Always closed cleanly via Stop() -> xsdk_audio_close() right before launching any game.
struct DashboardAudioEngine {
    enum SoundKind {
        SND_NAV = 0,
        SND_CONFIRM = 1,
        SND_BACK = 2,
        SND_SURROUND_TEST = 3,
        SND_STARTUP = 4
    };

    struct Voice {
        bool active;
        int kind;
        uint32_t pos;
        uint32_t total;
    };

    pthread_mutex_t lock;
    pthread_t thread_handle;
    bool has_thread;
    volatile bool stop_requested;
    volatile bool running;
    Voice voices[4];

    DashboardAudioEngine()
        : has_thread(false), stop_requested(false), running(false) {
        pthread_mutex_init(&lock, NULL);
        for (int i = 0; i < 4; ++i) {
            voices[i].active = false;
            voices[i].kind = 0;
            voices[i].pos = 0;
            voices[i].total = 0;
        }
    }

    ~DashboardAudioEngine() {
        Stop();
        pthread_mutex_destroy(&lock);
    }

    bool IsRunning() const { return running; }

    bool Start() {
        if (has_thread) return true;
        NTSTATUS st = xsdk_audio_open(XSDK_AUDIO_FRAMES_AHEAD_DEFAULT);
        if (!NT_SUCCESS(st)) {
            return false;
        }
        stop_requested = false;
        running = true;
        if (pthread_create(&thread_handle, NULL, ThreadProc, this) != 0) {
            running = false;
            xsdk_audio_close();
            return false;
        }
        has_thread = true;
        HANDLE th = xsdk_pthread_handle(thread_handle);
        if (th) {
            xsdk_thread_place(th, 5);
        }
        return true;
    }

    void Stop() {
        stop_requested = true;
        running = false;
        if (has_thread) {
            // xsdk_audio_close() immediately wakes any thread blocked in xsdk_audio_next_frame
            xsdk_audio_close();
            pthread_join(thread_handle, NULL);
            has_thread = false;
        }
    }

    void Trigger(int kind) {
        if (!running) return;
        if (pthread_mutex_trylock(&lock) != 0) return;
        int slot = 0;
        uint32_t best_pos = 0;
        for (int i = 0; i < 4; ++i) {
            if (!voices[i].active) {
                slot = i;
                break;
            }
            if (voices[i].pos >= best_pos) {
                best_pos = voices[i].pos;
                slot = i;
            }
        }
        voices[slot].active = true;
        voices[slot].kind = kind;
        voices[slot].pos = 0;
        if (kind == SND_CONFIRM) {
            voices[slot].total = 7200u;        // 150ms
        } else if (kind == SND_BACK) {
            voices[slot].total = 5760u;        // 120ms
        } else if (kind == SND_SURROUND_TEST) {
            voices[slot].total = 57600u;       // 1.20s 5.1 channel sweep
        } else if (kind == SND_STARTUP) {
            voices[slot].total = 21600u;       // 450ms warm startup pad
        } else {
            voices[slot].total = 2400u;        // 50ms crisp nav tick
        }
        pthread_mutex_unlock(&lock);
    }

    static void RenderVoiceIntoFrame(Voice& v, float* frame) {
        const float kTwoPi = 6.2831853f;
        const float kInvSr = 1.0f / 48000.0f;
        float* fl  = frame + XSDK_AUDIO_FRONT_LEFT    * XSDK_AUDIO_FRAME_SAMPLES;
        float* fr  = frame + XSDK_AUDIO_FRONT_RIGHT   * XSDK_AUDIO_FRAME_SAMPLES;
        float* fc  = frame + XSDK_AUDIO_CENTER        * XSDK_AUDIO_FRAME_SAMPLES;
        float* lfe = frame + XSDK_AUDIO_LOW_FREQUENCY * XSDK_AUDIO_FRAME_SAMPLES;
        float* bl  = frame + XSDK_AUDIO_BACK_LEFT     * XSDK_AUDIO_FRAME_SAMPLES;
        float* br  = frame + XSDK_AUDIO_BACK_RIGHT    * XSDK_AUDIO_FRAME_SAMPLES;

        for (uint32_t i = 0u; i < XSDK_AUDIO_FRAME_SAMPLES; ++i) {
            if (v.pos >= v.total) {
                v.active = false;
                break;
            }
            float t = static_cast<float>(v.pos) * kInvSr;
            float u = static_cast<float>(v.pos) / static_cast<float>(v.total);
            ++v.pos;

            if (v.kind == SND_NAV) {
                float attack = (u < 0.08f) ? (u / 0.08f) : 1.0f;
                float env = attack * (1.0f - u) * (1.0f - u);
                float sig = (0.75f * std::sin(kTwoPi * (760.0f + 220.0f * u) * t) +
                             0.25f * std::sin(kTwoPi * 1520.0f * t)) * env * 0.14f;
                fl[i] += sig;
                fr[i] += sig;
                fc[i] += sig * 0.25f;
            } else if (v.kind == SND_CONFIRM) {
                float attack = (u < 0.05f) ? (u / 0.05f) : 1.0f;
                float env = attack * (1.0f - u);
                float f1 = (u < 0.45f) ? 523.25f : 659.25f;
                float f2 = (u < 0.45f) ? 659.25f : 783.99f;
                float sig = (0.60f * std::sin(kTwoPi * f1 * t) +
                             0.40f * std::sin(kTwoPi * f2 * t)) * env * 0.18f;
                fl[i] += sig;
                fr[i] += sig;
                fc[i] += sig * 0.35f;
                bl[i] += sig * 0.25f;
                br[i] += sig * 0.25f;
            } else if (v.kind == SND_BACK) {
                float attack = (u < 0.06f) ? (u / 0.06f) : 1.0f;
                float env = attack * (1.0f - u);
                float freq = 587.33f - 195.0f * u;
                float sig = std::sin(kTwoPi * freq * t) * env * 0.15f;
                fl[i] += sig;
                fr[i] += sig;
            } else if (v.kind == SND_STARTUP) {
                float attack = (u < 0.15f) ? (u / 0.15f) : 1.0f;
                float decay = (u > 0.45f) ? ((1.0f - u) / 0.55f) : 1.0f;
                float env = attack * decay * decay;
                float sig = (0.35f * std::sin(kTwoPi * 261.63f * t) +
                             0.30f * std::sin(kTwoPi * 392.00f * t) +
                             0.20f * std::sin(kTwoPi * 523.25f * t) +
                             0.15f * std::sin(kTwoPi * 659.25f * t)) * env * 0.18f;
                fl[i] += sig;
                fr[i] += sig;
                fc[i] += sig * 0.40f;
                lfe[i] += std::sin(kTwoPi * 65.41f * t) * env * 0.08f;
                bl[i] += sig * 0.35f;
                br[i] += sig * 0.35f;
            } else if (v.kind == SND_SURROUND_TEST) {
                uint32_t seg = (v.pos - 1u) / 9600u;
                float su = static_cast<float>((v.pos - 1u) % 9600u) / 9600.0f;
                float att = (su < 0.08f) ? (su / 0.08f) : 1.0f;
                float rel = (su > 0.80f) ? ((1.0f - su) / 0.20f) : 1.0f;
                float env = att * rel * 0.24f;
                if (seg == 0u) {
                    fl[i] += std::sin(kTwoPi * 440.0f * t) * env;
                } else if (seg == 1u) {
                    fc[i] += std::sin(kTwoPi * 554.37f * t) * env;
                } else if (seg == 2u) {
                    fr[i] += std::sin(kTwoPi * 659.25f * t) * env;
                } else if (seg == 3u) {
                    br[i] += std::sin(kTwoPi * 587.33f * t) * env;
                } else if (seg == 4u) {
                    bl[i] += std::sin(kTwoPi * 493.88f * t) * env;
                    lfe[i] += std::sin(kTwoPi * 80.0f * t) * env * 0.7f;
                } else {
                    float chd = (0.4f * std::sin(kTwoPi * 440.0f * t) +
                                 0.35f * std::sin(kTwoPi * 554.37f * t) +
                                 0.25f * std::sin(kTwoPi * 659.25f * t)) * env * 0.8f;
                    fl[i] += chd; fr[i] += chd; fc[i] += chd * 0.6f;
                    bl[i] += chd * 0.5f; br[i] += chd * 0.5f;
                }
            }
        }
    }

    static void* ThreadProc(void* param) {
        DashboardAudioEngine* self = reinterpret_cast<DashboardAudioEngine*>(param);
        while (!self->stop_requested) {
            float* frame = NULL;
            NTSTATUS st = xsdk_audio_next_frame(50, &frame);
            if (!NT_SUCCESS(st)) {
                if (st == STATUS_IO_TIMEOUT) continue;
                break;
            }
            if (!frame) continue;
            std::memset(frame, 0, sizeof(float) * XSDK_AUDIO_FRAME_FLOATS);

            bool any_active = false;
            pthread_mutex_lock(&self->lock);
            for (int vi = 0; vi < 4; ++vi) {
                if (self->voices[vi].active) {
                    RenderVoiceIntoFrame(self->voices[vi], frame);
                    any_active = true;
                }
            }
            pthread_mutex_unlock(&self->lock);

            if (any_active) {
                for (int k = 0; k < XSDK_AUDIO_FRAME_FLOATS; ++k) {
                    if (frame[k] > 0.85f) frame[k] = 0.85f;
                    else if (frame[k] < -0.85f) frame[k] = -0.85f;
                }
            }
            xsdk_audio_queue_frame();
        }
        return NULL;
    }
};
#endif

} // namespace

#ifdef _XBOX
void __cdecl main() {
#else
int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    xsdk_log_write("360Central: starting native xsdk dashboard");
#endif
    std::vector<c360::MountedDriveInfo> drives;
    c360::TxbmConfig txbm_cfg;
    c360::DashboardSettings settings;
    std::vector<c360::ConsoleDefinition> consoles;
    c360::LibraryDb library;
    c360::AsyncLibraryScanner scanner;

    // 1. Mount storage partitions & read .txbm v5 + dashboard.json + consoles.json
    c360::MountStandardDrives(drives);
    c360::LoadTxbmFromDrives(drives, txbm_cfg);
    // Ensure XAM XNet starts with XNET_STARTUP_BYPASS_SECURITY (0x01) so FTP, UDP streaming,
    // PC auto-discovery, and cover downloads work on both RGH and ABadAvatar/retail consoles!
    c360::EnsureXsdkInsecureSocketsReady(false);

    std::string dash_dir = ResolveDashboardDir(drives, txbm_cfg);
    c360::EnsureDir(dash_dir);
    std::string self_xex = c360::JoinPath(dash_dir, "360Central.xex");
    std::string db_path = c360::JoinPath(dash_dir, "library.db");

    c360::LoadDashboardSettings(dash_dir, settings);
    c360::LoadConsoleManifest(c360::JoinPath(dash_dir, "consoles.json"), consoles);

    // 2. Detect Salvia 360 Direct-Boot backend, consume return state, and clean stale handoff
    c360::SalviaBackendInfo salvia_backend = c360::DetectSalviaBackend(drives, txbm_cfg);
    c360::SalviaReturnState salvia_return;
    bool returned_from_salvia = c360::ConsumeSalviaReturnState(dash_dir, salvia_return);
    if (returned_from_salvia && salvia_return.direct_boot_version >= 1) {
        salvia_backend.status = c360::SALVIA_STATUS_DIRECT_BOOT;
        salvia_backend.status_label = "Direct-Boot Ready";
    }

    std::string stale_item_id;
    if (c360::CleanupStaleSalviaHandoff(salvia_backend.salvia_dir, stale_item_id)) {
        salvia_backend.stale_handoff_detected = true;
        salvia_backend.stale_item_id = stale_item_id;
    }

    // 3. Start Phase 3 services: SMC Hardware Monitor, Built-in FTP Server, File Manager & launch.ini Editor
    c360::SmcHardwareMonitor hw_monitor;
    c360::FanPolicy fan_policy;
    fan_policy.manual_override = settings.fan_manual_override;
    fan_policy.manual_percent  = settings.fan_manual_percent;
    fan_policy.target_cpu_c    = settings.fan_target_cpu_c;
    fan_policy.target_gpu_c    = settings.fan_target_gpu_c;
    fan_policy.target_edram_c  = settings.fan_target_edram_c;
    hw_monitor.SetFanPolicy(fan_policy);
    if (!fan_policy.manual_override) {
        hw_monitor.RestoreSystemAutoFan();
    }
    c360::HardwareTelemetry telemetry = hw_monitor.Poll();

    c360::FtpServer ftp_server;
    ftp_server.SetMountsFromDrives(drives);
    c360::FtpServerConfig ftp_cfg;
    ftp_cfg.port     = settings.ftp_port > 0 ? settings.ftp_port : 21;
    ftp_cfg.username = settings.ftp_user.empty() ? std::string("xboxftp") : settings.ftp_user;
    ftp_cfg.password = settings.ftp_pass.empty() ? std::string("xboxftp") : settings.ftp_pass;
    if (settings.ftp_enabled) {
        ftp_server.Start(ftp_cfg);
    }

    c360::FileManager file_manager;
    file_manager.Init(drives);

    c360::LaunchIniDocument launch_ini;
    std::string launch_ini_path = c360::LaunchIniDocument::FindLaunchIniOnDrives(drives);
    bool launch_ini_existed = launch_ini.Load(launch_ini_path);
    if (!launch_ini_existed) {
        // Auto-create perfected anti-ban launch.ini on first boot if none existed on the drive
        std::string init_bak;
        launch_ini.ApplyHardenedAntiBanDefaults();
        launch_ini.Save(launch_ini_path, init_bak);
    }
    c360::LiveSafetyReport boot_live_safety = launch_ini.EvaluateLiveSafety();

    // 4. Phase 4 services: JSON Theme Manager & Async On-Console Cover Scraper
    c360::InitHttpSubsystem();
    c360::ThemeManager theme_manager;
    theme_manager.LoadThemesFromDir(c360::JoinPath(dash_dir, "themes"));
    if (!settings.theme.empty()) {
        theme_manager.SelectThemeById(settings.theme);
    }

    c360::AsyncAssetScraper asset_scraper;
    c360::AssetScraperConfig scraper_cfg;
    scraper_cfg.assets_cache_dir = c360::JoinPath(
        txbm_cfg.source_drive.empty() ? c360::DirName(c360::DirName(dash_dir)) : txbm_cfg.source_drive,
        txbm_cfg.assets_cache_path
    );
    scraper_cfg.target_drive = txbm_cfg.source_drive;
    scraper_cfg.companion_host = settings.companion_host;
    scraper_cfg.companion_port = settings.companion_port > 0 ? settings.companion_port : c360::kCompanionDefaultHttpPort;
    scraper_cfg.companion_token = settings.companion_token;
    scraper_cfg.enabled = settings.auto_scrape_covers;
    asset_scraper.Start(scraper_cfg);

    // 5. Instant boot from cached library.db (< 2s DoD):
    //    If cached games already exist (e.g. exiting a game!), defer background USB rescan by ~4s so
    //    visible cover textures get 100% of USB bandwidth first with ZERO exit lag!
    library.Load(db_path);
    bool deferred_boot_scan = !library.Items().empty();
    if (!deferred_boot_scan) {
        scanner.Start(drives, txbm_cfg, consoles, &settings.custom_scan_paths);
    }

    std::vector<c360::InstalledTitleUpdate> active_tus;
    std::vector<c360::InstalledDlcItem> active_dlcs;
    std::vector<c360::RemoteTitleUpdate> active_remote_tus;

    // 5b. Phase 5 Windows/macOS PC Companion Client + Offline Wishlist state
    c360::CompanionClient companion;
    if (!settings.companion_host.empty() && !settings.companion_token.empty()) {
        companion.Configure(
            settings.companion_host,
            settings.companion_port > 0 ? settings.companion_port : c360::kCompanionDefaultHttpPort,
            settings.companion_token
        );
    }
    std::vector<c360::PendingWishlistItem> pending_wishlist;
    c360::LoadPendingWishlist(dash_dir, pending_wishlist);
    // Never block console boot with synchronous network calls on the main thread
    c360::CompanionStatus companion_status;
    if (settings.companion_enabled && companion.IsConfigured()) {
        companion_status.connected = false;
        companion_status.badge_text = "PC Configured";
    }
    std::vector<c360::DiscoveredCompanionHost> discovered_hosts;
    std::string active_ai_run_id;
    c360::CompanionAiRunState active_ai_state;

    // 5c. Phase 6 Standalone Retro Downloader, Trainers/Cheats & System Link state
    c360::DirectRetroDownloader direct_downloader;
    std::vector<c360::Xbox360TrainerEntry> active_trainers;
    c360::SalviaCheatDocument active_cheat_doc;
    c360::SystemLinkReadiness sl_readiness = c360::EvaluateSystemLinkReadiness(&launch_ini);
    std::vector<c360::SystemLinkRoom> sl_rooms;
    c360::u32 sl_active_tid = 0;
    std::string sl_active_title;
    std::string sl_joined_room;

    // 5d. Network Audio (PC Bluetooth Bridge), Video Stream & "360Central Home" Guide Plugin state
    c360::StreamBridgeConfig stream_cfg;
    bool stream_cfg_existed = c360::LoadStreamConfig(dash_dir, stream_cfg);
    if (stream_cfg.target_ip.empty() && !settings.companion_host.empty()) {
        stream_cfg.target_ip = settings.companion_host;
    }
    if (!stream_cfg_existed) {
        c360::SaveStreamConfig(dash_dir, stream_cfg);
    }
    c360::StreamBridgeClient stream_client;
    stream_client.Configure(stream_cfg);
    c360::RemotePadReceiver remote_pad;
    if (c360::IsNetworkOnline()) {
        remote_pad.Start(c360::kStreamDefaultPadUdpPort);
    }
    if (stream_cfg.guide_home_branding) {
        c360::ApplyGuideHomeHudPatch();
    }
    bool stream_plugin_present = !c360::FindResidentPluginPath(dash_dir).empty();
    bool stream_plugin2_reg = (c360::ToLowerAscii(launch_ini.GetPlugin(2)).find("360centralplugin.xex") != std::string::npos);
    if (stream_plugin_present && (stream_cfg.audio_enabled || stream_cfg.video_enabled || stream_cfg.guide_home_branding)) {
        c360::EnsureResidentPluginLoaded(dash_dir);
    }

#ifdef _XBOX
    if (!InitD3D9()) {
        OutputDebugStringA("[360Central] D3D9 init failed — returning to system dashboard.\n");
        ftp_server.Stop();
        XLaunchNewImage("", 0);
        return;
    }

    c360::DashboardUI ui;
    if (!ui.InitGraphics(g_device)) {
        OutputDebugStringA("[360Central] UI HLSL init failed — returning to system dashboard.\n");
        ftp_server.Stop();
        g_device->Release();
        g_d3d->Release();
        XLaunchNewImage("", 0);
        return;
    }
#else
    NTSTATUS gpu_st = xsdk_gpu_open();
    if (!NT_SUCCESS(gpu_st)) {
        xsdk_log_write("360Central: xsdk_gpu_open failed: 0x%08X", static_cast<unsigned>(gpu_st));
        ftp_server.Stop();
        return 1;
    }
    NTSTATUS pres_st = xsdk_present_open(XSDK_DISPLAY_720P, 3, 1, &g_disp_w, &g_disp_h);
    if (!NT_SUCCESS(pres_st)) {
        xsdk_log_write("360Central: xsdk_present_open failed: 0x%08X", static_cast<unsigned>(pres_st));
        ftp_server.Stop();
        xsdk_gpu_close();
        return 1;
    }

    c360::DashboardUI ui;
    if (!ui.InitGraphics(g_disp_w, g_disp_h)) {
        xsdk_log_write("360Central: UI graphics init failed");
        ftp_server.Stop();
        xsdk_present_close();
        xsdk_gpu_close();
        return 1;
    }
    // Register XAM notification listener for Xbox Guide overlay detection
    (void)xsdk_system_ui_open();
#endif

    ui.BindServices(drives, &file_manager, &launch_ini, &theme_manager);
    ui.ApplySettings(settings);
    ui.SetNetworkOnline(c360::IsNetworkOnline());
    ui.SetSalviaContext(salvia_backend, consoles);
    ui.SetSystemTelemetry(
        telemetry, hw_monitor.GetFanPolicy(),
        ftp_server.IsRunning(), ftp_server.BoundPort() > 0 ? ftp_server.BoundPort() : ftp_cfg.port,
        ftp_cfg.username, ftp_server.ActiveClients(), ftp_server.TotalBytesTransferred(),
        ftp_server.LastError()
    );
    ui.SetCompanionState(
        companion_status,
        settings.companion_host,
        settings.companion_port > 0 ? settings.companion_port : c360::kCompanionDefaultHttpPort,
        static_cast<int>(pending_wishlist.size()),
        companion_status.connected ? "Connected to paired PC Companion." : ""
    );
    ui.SetStreamBridgeState(stream_cfg, stream_plugin_present, stream_plugin2_reg);

    std::string toast_msg;
    int toast_timer = 0;

    std::string initial_focus_id = settings.last_item_id;
    if (returned_from_salvia && !salvia_return.return_item_id.empty()) {
        initial_focus_id = salvia_return.return_item_id;
    } else if (salvia_backend.stale_handoff_detected && !salvia_backend.stale_item_id.empty()) {
        initial_focus_id = salvia_backend.stale_item_id;
    }

    if (!initial_focus_id.empty() && returned_from_salvia) {
        ui.FocusItemById(library, initial_focus_id);
        const c360::LibraryItem* ret_it = library.FindById(initial_focus_id);
        toast_msg = c360::FormatSalviaReturnToast(salvia_return, ret_it ? ret_it->title : "");
        toast_timer = 180;
    } else {
        ui.RebuildFilteredList(library, initial_focus_id);
        if (!boot_live_safety.is_safe) {
            toast_msg = boot_live_safety.summary;
            toast_timer = 360;
        } else if (salvia_backend.stale_handoff_detected &&
            salvia_backend.status == c360::SALVIA_STATUS_STOCK_UNPATCHED) {
            toast_msg = "Stock Salvia detected — install Direct-Boot Salvia in Drive Builder for 1-click ROM boot.";
            toast_timer = 240;
        }
    }

    // Show friendly one-time Welcome & Controls Quick-Start Guide on first boot
    if (!settings.welcome_seen && !returned_from_salvia) {
        ui.OpenOverlay(c360::OVERLAY_WELCOME_GUIDE);
    }

    // Seamless first-boot automatic console backup (eliminates manual dump/BACK prompts after ABadAvatar)
    EnsureFirstBootConsoleBackup(dash_dir, launch_ini_path, telemetry);

    c360::ControllerInput input;
    g_active_input = &input;
    unsigned int loop_frame = 0;
    std::string last_focused_scrape_id;
    bool was_online = c360::IsNetworkOnline();
    bool prev_guide_open = false;
    int ftp_boot_retries = 0;
    bool library_db_dirty = false;
    unsigned int last_db_save_frame = 0;
    unsigned int last_partial_merge_frame = 0;
    unsigned int frames_since_nav = 120;
    bool companion_boot_started = false;
#ifdef __XSDK__
    AsyncBootCompanionProbe boot_comp_probe;
    AsyncTelemetryPoller async_telem;
    async_telem.Start(&hw_monitor, telemetry);
    AsyncLibraryDbSaver async_db_saver;
    async_db_saver.Start();
    DashboardAudioEngine dash_audio;
    if (dash_audio.Start()) {
        dash_audio.Trigger(DashboardAudioEngine::SND_STARTUP);
    }
#endif
    c360::OverlayMode prev_overlay = ui.CurrentOverlay();

    for (;;) {
        // Start deferred background rescan ~4s after boot once exit cover textures have settled
        if (deferred_boot_scan && loop_frame >= 240u && frames_since_nav >= 30u) {
            deferred_boot_scan = false;
            scanner.Start(drives, txbm_cfg, consoles, &settings.custom_scan_paths);
        }
        // Check network link every ~2 seconds (120 frames): the instant Ethernet/Wi-Fi connects,
        // auto-start FTP + Bluetooth controller listener and immediately download all missing covers!
        if ((loop_frame % 120) == 0) {
            bool now_online = c360::IsNetworkOnline();
            ui.SetNetworkOnline(now_online);
            if (!now_online) {
                ftp_boot_retries = 0;
            }
            if (now_online && !was_online) {
                ftp_boot_retries = 0;
                c360::EnsureXsdkInsecureSocketsReady(false);
                if (settings.ftp_enabled && !ftp_server.IsRunning()) {
                    ftp_server.SetMountsFromDrives(drives);
                    ftp_server.Start(ftp_cfg);
                }
                if (!remote_pad.IsListening()) {
                    remote_pad.Start(c360::kStreamDefaultPadUdpPort);
                }
                companion_boot_started = false; // Allow async background PC reconnect now that link is up
                if (settings.auto_scrape_covers && !scanner.IsRunning()) {
                    asset_scraper.ResetFailed();
                    asset_scraper.EnqueueMissingCovers(library.Items(), 64);
                    const c360::LibraryItem* cur_cov = ui.FocusedItem(library);
                    if (cur_cov && cur_cov->cover_path.empty()) {
                        asset_scraper.PrioritizeCover(*cur_cov);
                    }
                }
                telemetry = hw_monitor.Poll();
                ui.SetSystemTelemetry(
                    telemetry, hw_monitor.GetFanPolicy(),
                    ftp_server.IsRunning(), ftp_server.BoundPort() > 0 ? ftp_server.BoundPort() : ftp_cfg.port,
                    ftp_cfg.username, ftp_server.ActiveClients(), ftp_server.TotalBytesTransferred(),
                    ftp_server.LastError()
                );
                toast_msg = "Network connected! Downloading covers & FTP active (" + telemetry.ip_address + ")";
                toast_timer = 240;
            } else if (now_online && settings.ftp_enabled && !ftp_server.IsRunning() && ftp_boot_retries < 6) {
                // Retry FTP if boot-time DHCP was still settling (ADDRESS_PENDING) when Start() first ran
                ++ftp_boot_retries;
                ftp_server.SetMountsFromDrives(drives);
                if (ftp_server.Start(ftp_cfg)) {
                    telemetry = hw_monitor.Poll();
                }
                ui.SetSystemTelemetry(
                    telemetry, hw_monitor.GetFanPolicy(),
                    ftp_server.IsRunning(), ftp_server.BoundPort() > 0 ? ftp_server.BoundPort() : ftp_cfg.port,
                    ftp_cfg.username, ftp_server.ActiveClients(), ftp_server.TotalBytesTransferred(),
                    ftp_server.LastError()
                );
            }
            if (now_online && !remote_pad.IsListening()) {
                remote_pad.Start(c360::kStreamDefaultPadUdpPort);
            }
            // Run automatic PC Companion reconnect & LAN discovery off the 60fps UI thread!
            if (now_online && !companion_status.connected && !companion_boot_started) {
                companion_boot_started = true;
                std::string hint_ip = !settings.companion_host.empty() ? settings.companion_host : stream_cfg.target_ip;
                int hint_port = settings.companion_port > 0 ? settings.companion_port : c360::kCompanionDefaultHttpPort;
#ifdef __XSDK__
                boot_comp_probe.Start(hint_ip, hint_port, settings.companion_token, true);
#else
                (void)hint_ip;
                (void)hint_port;
#endif
            }
            was_online = now_online;
        }

#ifdef __XSDK__
        // Harvest completed background PC Companion boot discovery without dropping a single frame!
        {
            bool bg_conn = false;
            std::string bg_ip;
            int bg_port = c360::kCompanionDefaultHttpPort;
            c360::CompanionStatus bg_st;
            std::vector<c360::DiscoveredCompanionHost> bg_hosts;
            if (boot_comp_probe.TakeIfDone(bg_conn, bg_ip, bg_port, bg_st, bg_hosts)) {
                if (!bg_hosts.empty()) {
                    discovered_hosts.swap(bg_hosts);
                    if (stream_cfg.target_ip.empty()) {
                        stream_cfg.target_ip = discovered_hosts[0].host_ip;
                        c360::SaveStreamConfig(dash_dir, stream_cfg);
                        stream_client.Configure(stream_cfg);
                        ui.SetStreamBridgeState(stream_cfg, stream_plugin_present, stream_plugin2_reg);
                    }
                }
                if (bg_conn) {
                    companion_status = bg_st;
                    bool ip_changed = (bg_ip != settings.companion_host || bg_port != settings.companion_port);
                    settings.companion_enabled = true;
                    settings.companion_host = bg_ip;
                    settings.companion_port = bg_port;
                    companion.Configure(bg_ip, bg_port, settings.companion_token);
                    if (ip_changed) {
                        c360::SaveDashboardSettings(dash_dir, settings);
                    }
                    if (stream_cfg.target_ip.empty() || ip_changed) {
                        stream_cfg.target_ip = bg_ip;
                        c360::SaveStreamConfig(dash_dir, stream_cfg);
                        stream_client.Configure(stream_cfg);
                        ui.SetStreamBridgeState(stream_cfg, stream_plugin_present, stream_plugin2_reg);
                    }
                    scraper_cfg.companion_host = bg_ip;
                    scraper_cfg.companion_port = bg_port;
                    scraper_cfg.companion_token = settings.companion_token;
                    if (scraper_cfg.enabled) {
                        asset_scraper.UpdateConfig(scraper_cfg);
                        asset_scraper.ResetFailed();
                        asset_scraper.EnqueueMissingCovers(library.Items(), 64);
                    }
                    ui.SetCompanionState(companion_status, settings.companion_host, settings.companion_port,
                                         static_cast<int>(pending_wishlist.size()),
                                         "Connected to " + companion_status.badge_text);
                } else if (!discovered_hosts.empty()) {
                    char fbuf[128];
                    C360_SNPRINTF(fbuf, sizeof(fbuf), "Auto-found %s (%s) on LAN. Press [A] to pair.",
                                  discovered_hosts[0].name.c_str(), discovered_hosts[0].host_ip.c_str());
                    ui.SetDiscoveredHosts(discovered_hosts, fbuf);
                }
            }
        }
#endif

        // Harvest non-blocking SMC hardware sensors & FTP stats (zero main-thread I2C stalls!)
#ifdef __XSDK__
        if (async_telem.TakeIfUpdated(telemetry) || (loop_frame % 300) == 0) {
            ui.SetSystemTelemetry(
                telemetry, hw_monitor.GetFanPolicy(),
                ftp_server.IsRunning(), ftp_server.BoundPort() > 0 ? ftp_server.BoundPort() : ftp_cfg.port,
                ftp_cfg.username, ftp_server.ActiveClients(), ftp_server.TotalBytesTransferred(),
                ftp_server.LastError()
            );
        }
#else
        if ((loop_frame % 300) == 0) {
            telemetry = hw_monitor.Poll();
            ui.SetSystemTelemetry(
                telemetry, hw_monitor.GetFanPolicy(),
                ftp_server.IsRunning(), ftp_server.BoundPort() > 0 ? ftp_server.BoundPort() : ftp_cfg.port,
                ftp_cfg.username, ftp_server.ActiveClients(), ftp_server.TotalBytesTransferred(),
                ftp_server.LastError()
            );
        }
#endif

        // Poll active AI run live (~1 Hz ONLY while an AI run is explicitly active)
        if ((loop_frame % 60) == 0 && !active_ai_run_id.empty() && active_ai_state.status == "running" && companion.IsConfigured()) {
            std::string ai_err;
            if (companion.PollAiRun(active_ai_run_id, active_ai_state, ai_err)) {
                ui.SetAiRunState(active_ai_state);
                if (active_ai_state.status != "running") {
                    toast_msg = (active_ai_state.status == "completed")
                        ? "AI Assistant finished — check reply or Download Queue."
                        : ("AI run ended: " + active_ai_state.error);
                    toast_timer = 210;
                }
            }
        }
        ++loop_frame;

        // Stream incremental scan batches to the UI WITHOUT clearing cached games or interrupting scrolling:
        //  - First batch merges immediately when library is empty so user leaves the scanning screen in <1s
        //  - Subsequent batches wait until user pauses scrolling (frames_since_nav >= 45) & throttle to >=2s
        if (scanner.HasPartialResults() &&
            (library.Items().empty() ||
             (frames_since_nav >= 45u && (loop_frame - last_partial_merge_frame) >= 120u))) {
            std::vector<c360::LibraryItem> partial;
            if (scanner.TakePartialResults(partial)) {
                last_partial_merge_frame = loop_frame;
                if (library.MergeIncrementalItems(partial)) {
                    ui.RebuildFilteredList(library);
                    library_db_dirty = true;
                }
            }
        }

        // Merge completed background scan seamlessly when user is not mid-scroll, then save DB off-thread!
        if (scanner.HasFinishedResults() && (library.Items().empty() || frames_since_nav >= 30u)) {
            std::vector<c360::LibraryItem> scanned;
            if (scanner.TakeResults(scanned)) {
                library.MergeScannedItems(scanned);
#ifdef __XSDK__
                async_db_saver.RequestSave(library, db_path);
#else
                library.Save(db_path);
#endif
                library_db_dirty = false;
                last_db_save_frame = loop_frame;
                ui.RebuildFilteredList(library);
                if (settings.auto_scrape_covers && c360::IsNetworkOnline()) {
                    const c360::LibraryItem* cur_cov = ui.FocusedItem(library);
                    if (cur_cov && cur_cov->cover_path.empty()) {
                        asset_scraper.PrioritizeCover(*cur_cov);
                    }
                    asset_scraper.EnqueueMissingCovers(library.Items(), 64);
                }
                char msg[96];
                C360_SNPRINTF(msg, sizeof(msg), "Library synced: %u titles ready",
                              static_cast<unsigned int>(library.Items().size()));
                toast_msg = msg;
                toast_timer = 150;
            }
        }

        // Apply newly scraped on-console boxart live without rewriting library.db on every single cover!
        std::vector<c360::ScrapedAssetResult> scraped_covers;
        if (asset_scraper.TakeCompleted(scraped_covers)) {
            for (size_t s = 0; s < scraped_covers.size(); ++s) {
                if (!scraped_covers[s].ok) continue;
                c360::LibraryItem* li = library.FindById(scraped_covers[s].item_id);
                if (li) {
                    li->cover_path = scraped_covers[s].cover_path;
                    ui.Cache().Invalidate(li->id);
                    library_db_dirty = true;
                }
            }
            ui.SetScraperStatus(asset_scraper.PendingCount(), asset_scraper.CompletedCount());
        } else if ((loop_frame % 30) == 0 && frames_since_nav >= 12u) {
            // Keep Aurora-style live cover scraper badge updated & prioritize focused game (ZERO disk stat!)
            ui.SetScraperStatus(asset_scraper.PendingCount(), asset_scraper.CompletedCount());
            if (settings.auto_scrape_covers) {
                const c360::LibraryItem* cur = ui.FocusedItem(library);
                if (cur && cur->id != last_focused_scrape_id) {
                    last_focused_scrape_id = cur->id;
                    if (cur->cover_path.empty()) {
                        asset_scraper.PrioritizeCover(*cur);
                    }
                }
            }
        }

        // Debounced off-thread library.db persistence: only when idle & scan is not hammering USB
        if (library_db_dirty && !scanner.IsRunning() && frames_since_nav >= 90u &&
            (loop_frame - last_db_save_frame) >= 600u) {
#ifdef __XSDK__
            async_db_saver.RequestSave(library, db_path);
#else
            library.Save(db_path);
#endif
            library_db_dirty = false;
            last_db_save_frame = loop_frame;
        }

        if (toast_timer > 0) {
            --toast_timer;
            if (toast_timer == 0) toast_msg.clear();
        }

        c360::RemotePadState rpad = remote_pad.Poll();
        ui.SetRemotePadActive(rpad.active);

#ifdef __XSDK__
        bool guide_open = xsdk_system_ui_open();
        if (guide_open && !prev_guide_open && stream_cfg.guide_home_branding) {
            c360::ApplyGuideHomeHudPatch();
        }
        prev_guide_open = guide_open;
        c360::InputFrame frame_in;
        if (guide_open) {
            input.PollSilent(); // Keep button state synced so closing Xbox Guide never fires phantom presses
        } else {
            frame_in = input.Poll(rpad.buttons, rpad.lt, rpad.rt, rpad.lx, rpad.ly);
        }
#else
        (void)prev_guide_open;
        c360::InputFrame frame_in = input.Poll(rpad.buttons, rpad.lt, rpad.rt, rpad.lx, rpad.ly);
#endif

        if (frame_in.nav_up || frame_in.nav_down || frame_in.nav_left || frame_in.nav_right ||
            frame_in.btn_lb || frame_in.btn_rb || frame_in.btn_lt || frame_in.btn_rt) {
            frames_since_nav = 0;
        } else if (frames_since_nav < 10000u) {
            ++frames_since_nav;
        }

        c360::DashboardAction act = ui.Update(frame_in, library);
        {
            int ui_snd = -1;
            if (frame_in.btn_a) {
                ui_snd = 1;
            } else if (frame_in.btn_b) {
                ui_snd = 2;
            } else if (frame_in.nav_up || frame_in.nav_down || frame_in.nav_left || frame_in.nav_right ||
                       frame_in.btn_lb || frame_in.btn_rb) {
                ui_snd = 0;
            }
            if (ui_snd >= 0) {
#ifdef __XSDK__
                if (stream_cfg.hdmi_audio_enabled || !stream_cfg.audio_enabled || c360::IsResidentPluginLoaded()) {
                    dash_audio.Trigger(ui_snd);
                }
#endif
                if (stream_cfg.audio_enabled && !stream_cfg.target_ip.empty() && !c360::IsResidentPluginLoaded()) {
                    stream_client.SendUiNavTone(ui_snd);
                }
            }
        }
        if (!act.message.empty()) {
            toast_msg = act.message;
            toast_timer = 180;
        }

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
        } else if (act.type == c360::ACTION_APPLY_FAN_POLICY) {
            c360::FanPolicy fp = ui.EditedFanPolicy();
            hw_monitor.SetFanPolicy(fp);
            telemetry = hw_monitor.Poll();
            settings.fan_manual_override = hw_monitor.GetFanPolicy().manual_override;
            settings.fan_manual_percent  = hw_monitor.GetFanPolicy().manual_percent;
            settings.fan_target_cpu_c    = hw_monitor.GetFanPolicy().target_cpu_c;
            settings.fan_target_gpu_c    = hw_monitor.GetFanPolicy().target_gpu_c;
            settings.fan_target_edram_c  = hw_monitor.GetFanPolicy().target_edram_c;
            c360::SaveDashboardSettings(dash_dir, settings);
            ui.SetSystemTelemetry(
                telemetry, hw_monitor.GetFanPolicy(),
                ftp_server.IsRunning(), ftp_server.BoundPort() > 0 ? ftp_server.BoundPort() : ftp_cfg.port,
                ftp_cfg.username, ftp_server.ActiveClients(), ftp_server.TotalBytesTransferred(),
                ftp_server.LastError()
            );
        } else if (act.type == c360::ACTION_TOGGLE_FTP) {
            if (ftp_server.IsRunning()) {
                ftp_server.Stop();
                settings.ftp_enabled = false;
                toast_msg = "FTP Server stopped.";
            } else {
                ftp_server.SetMountsFromDrives(drives);
                if (ftp_server.Start(ftp_cfg)) {
                    settings.ftp_enabled = true;
                    char pbuf[64];
                    C360_SNPRINTF(pbuf, sizeof(pbuf), "FTP Server started on port %d",
                                  ftp_server.BoundPort() > 0 ? ftp_server.BoundPort() : ftp_cfg.port);
                    toast_msg = pbuf;
                } else {
                    toast_msg = "FTP start failed: " + ftp_server.LastError();
                }
            }
            toast_timer = 150;
            c360::SaveDashboardSettings(dash_dir, settings);
            ui.SetSystemTelemetry(
                telemetry, hw_monitor.GetFanPolicy(),
                ftp_server.IsRunning(), ftp_server.BoundPort() > 0 ? ftp_server.BoundPort() : ftp_cfg.port,
                ftp_cfg.username, ftp_server.ActiveClients(), ftp_server.TotalBytesTransferred(),
                ftp_server.LastError()
            );
        } else if (act.type == c360::ACTION_SAVE_LAUNCH_INI) {
            std::string bak_path;
            if (launch_ini.Save(launch_ini_path, bak_path)) {
                toast_msg = bak_path.empty()
                    ? "Saved launch.ini"
                    : ("Saved launch.ini (backup -> " + c360::BaseName(bak_path) + ")");
            } else {
                toast_msg = "Failed to save launch.ini";
            }
            toast_timer = 180;
        } else if (act.type == c360::ACTION_LAUNCH_RAW_XEX) {
            if (!act.item_id.empty() && c360::FileExists(act.item_id)) {
#ifdef __XSDK__
                dash_audio.Stop();
                async_telem.Stop();
                async_db_saver.Stop();
#endif
                ftp_server.Stop();
#ifdef _XBOX
                XLaunchNewImage(act.item_id.c_str(), 0);
#else
                std::string kernel_xex = c360::MapDrivePathToKernelDevice(act.item_id);
                xsdk_launch(kernel_xex.c_str(), NULL, 0);
#endif
            } else {
                toast_msg = "Executable not found: " + act.item_id;
                toast_timer = 180;
            }
        } else if (act.type == c360::ACTION_RESCAN_LIBRARY) {
            c360::MountStandardDrives(drives);
            c360::LoadTxbmFromDrives(drives, txbm_cfg);
            salvia_backend = c360::DetectSalviaBackend(drives, txbm_cfg);
            file_manager.RefreshBoth(drives);
            ftp_server.SetMountsFromDrives(drives);
            ui.BindServices(drives, &file_manager, &launch_ini, &theme_manager);
            ui.SetSalviaContext(salvia_backend, consoles);
            last_partial_merge_frame = 0;
            scanner.Start(drives, txbm_cfg, consoles, &settings.custom_scan_paths);
            toast_msg = "Rescanning all storage devices...";
            toast_timer = 120;
        } else if (act.type == c360::ACTION_APPLY_THEME) {
            ui.ExportSettings(settings);
            c360::SaveDashboardSettings(dash_dir, settings);
        } else if (act.type == c360::ACTION_SCRAPE_COVERS) {
            if (!c360::IsNetworkOnline()) {
                toast_msg = "Xbox 360 is offline — connect Ethernet or Wi-Fi to download cover art.";
            } else if (!act.item_id.empty()) {
                asset_scraper.ResetFailed();
                const c360::LibraryItem* one = library.FindById(act.item_id);
                if (one && asset_scraper.PrioritizeCover(*one)) {
                    toast_msg = launch_ini.LiveStrong()
                        ? ("Downloading cover for " + one->title + " (Tip: set livestrong=false in launch.ini if blocked)")
                        : ("Downloading cover online for " + one->title + "...");
                } else {
                    toast_msg = "Cover already cached locally.";
                }
            } else {
                asset_scraper.ResetFailed();
                size_t enq = asset_scraper.EnqueueMissingCovers(library.Items(), 256);
                if (enq > 0) {
                    char sbuf[144];
                    if (launch_ini.LiveStrong()) {
                        C360_SNPRINTF(sbuf, sizeof(sbuf), "Downloading %u cover(s)... (Tip: set livestrong=false in launch.ini if blocked)",
                                      static_cast<unsigned int>(enq));
                    } else {
                        C360_SNPRINTF(sbuf, sizeof(sbuf), "Downloading %u missing cover(s) online in background...",
                                      static_cast<unsigned int>(enq));
                    }
                    toast_msg = sbuf;
                } else {
                    toast_msg = "All covers are already downloaded!";
                }
            }
            toast_timer = 240;
        } else if (act.type == c360::ACTION_ADD_SCAN_PATH_OSK) {
            std::string new_path;
            if (PromptXboxKeyboard("Add Custom Scan Path", "Enter folder path (e.g. Usb0:\\MyGames):", "Usb0:\\", new_path) && !new_path.empty()) {
                settings.custom_scan_paths.push_back(new_path);
                c360::SaveDashboardSettings(dash_dir, settings);
                scanner.Start(drives, txbm_cfg, consoles, &settings.custom_scan_paths);
                toast_msg = "Added custom scan path & started rescan: " + new_path;
                toast_timer = 210;
            }
        } else if (act.type == c360::ACTION_SET_CUSTOM_CAT_OSK) {
            const c360::LibraryItem* cur_it = library.FindById(act.item_id);
            if (cur_it) {
                std::string cat;
                if (PromptXboxKeyboard("Assign Custom Category", "Category name (e.g. Co-op, Backlog; blank to clear):", cur_it->custom_category, cat)) {
                    library.SetCustomCategory(cur_it->id, cat);
                    if (!cat.empty()) {
                        bool exists = false;
                        for (size_t c = 0; c < settings.custom_categories.size(); ++c) {
                            if (c360::ToLowerAscii(settings.custom_categories[c]) == c360::ToLowerAscii(cat)) {
                                exists = true;
                                break;
                            }
                        }
                        if (!exists) settings.custom_categories.push_back(cat);
                        c360::SaveDashboardSettings(dash_dir, settings);
                    }
                    library.Save(db_path);
                    toast_msg = cat.empty() ? "Cleared custom category" : ("Assigned category: " + cat);
                    toast_timer = 150;
                }
            }
        } else if (act.type == c360::ACTION_OPEN_TU_DLC) {
            const c360::LibraryItem* it = library.FindById(act.item_id);
            if (it && it->title_id != 0) {
                c360::ScanInstalledTitleUpdates(drives, txbm_cfg, it->title_id, active_tus);
                c360::ScanInstalledDlc(drives, txbm_cfg, it->title_id, active_dlcs);
                active_remote_tus.clear();
                ui.SetTuDlcData(it->id, it->title, it->title_id, it->media_id,
                                active_tus, active_dlcs, active_remote_tus,
                                "Loaded installed TUs & DLC. Press [X] to query XboxUnity.");
                ui.OpenOverlay(c360::OVERLAY_TITLE_UPDATES_DLC);
            }
        } else if (act.type == c360::ACTION_QUERY_UNITY_TU) {
            const c360::LibraryItem* it = library.FindById(act.item_id);
            if (it && it->title_id != 0) {
                std::string err;
                bool ok = c360::QueryXboxUnityTitleUpdates(it->title_id, it->media_id, active_remote_tus, err);
                char qbuf[128];
                if (ok) {
                    C360_SNPRINTF(qbuf, sizeof(qbuf), "XboxUnity returned %u Title Update(s)",
                                  static_cast<unsigned int>(active_remote_tus.size()));
                } else {
                    C360_SNPRINTF(qbuf, sizeof(qbuf), "XboxUnity query failed: %s", err.c_str());
                }
                ui.SetTuDlcData(it->id, it->title, it->title_id, it->media_id,
                                active_tus, active_dlcs, active_remote_tus, qbuf);
                toast_msg = qbuf;
                toast_timer = 180;
            }
        } else if (act.type == c360::ACTION_TOGGLE_TU_ENABLED) {
            const c360::LibraryItem* it = library.FindById(act.item_id);
            if (it && act.aux_index >= 0 && act.aux_index < static_cast<int>(active_tus.size())) {
                c360::InstalledTitleUpdate& tu = active_tus[static_cast<size_t>(act.aux_index)];
                std::string tmsg;
                c360::SetTitleUpdateEnabled(tu, !tu.enabled, tmsg);
                ui.SetTuDlcData(it->id, it->title, it->title_id, it->media_id,
                                active_tus, active_dlcs, active_remote_tus, tmsg);
                toast_msg = tmsg;
                toast_timer = 180;
            }
        } else if (act.type == c360::ACTION_DOWNLOAD_UNITY_TU) {
            const c360::LibraryItem* it = library.FindById(act.item_id);
            if (it && act.aux_index >= 0 && act.aux_index < static_cast<int>(active_remote_tus.size())) {
                std::string dest_drive = !it->drive_root.empty() ? it->drive_root : txbm_cfg.source_drive;
                std::string inst_path, dmsg;
                bool ok = c360::DownloadAndInstallTitleUpdate(
                    active_remote_tus[static_cast<size_t>(act.aux_index)],
                    dest_drive, txbm_cfg, inst_path, dmsg
                );
                if (ok) {
                    c360::ScanInstalledTitleUpdates(drives, txbm_cfg, it->title_id, active_tus);
                    c360::LibraryItem* mut = library.FindById(it->id);
                    if (mut) mut->tu_count = static_cast<c360::u16>(active_tus.size());
                    library.Save(db_path);
                }
                ui.SetTuDlcData(it->id, it->title, it->title_id, it->media_id,
                                active_tus, active_dlcs, active_remote_tus, dmsg);
                toast_msg = dmsg;
                toast_timer = 210;
            }
        } else if (act.type == c360::ACTION_OPEN_SEARCH_OSK) {
            std::string new_q;
            if (PromptXboxSearchKeyboard(ui.SearchQuery(), new_q)) {
                ui.SetSearchQuery(new_q, library);
            }
        } else if (act.type == c360::ACTION_FM_RENAME_OSK) {
            std::string new_name;
            if (PromptXboxKeyboard("Rename File / Folder", "Enter new name:", act.item_id, new_name) && !new_name.empty()) {
                std::string fm_msg;
                file_manager.RenameSelected(new_name, drives, fm_msg);
                toast_msg = fm_msg;
                toast_timer = 180;
            }
        } else if (act.type == c360::ACTION_FM_MKDIR_OSK) {
            std::string folder_name;
            if (PromptXboxKeyboard("Create New Folder", "Enter folder name:", "NewFolder", folder_name) && !folder_name.empty()) {
                std::string fm_msg;
                file_manager.MakeDirectory(folder_name, drives, fm_msg);
                toast_msg = fm_msg;
                toast_timer = 180;
            }
        } else if (act.type == c360::ACTION_COMPANION_DISCOVER_LAN) {
            discovered_hosts.clear();
            std::string hint_ip = !settings.companion_host.empty() ? settings.companion_host : stream_cfg.target_ip;
            int hint_port = settings.companion_port > 0 ? settings.companion_port : c360::kCompanionDefaultHttpPort;
            c360::CompanionClient::DiscoverHostsOnLan(
                discovered_hosts, c360::kCompanionUdpPort, 1100, "255.255.255.255", hint_ip, hint_port, true
            );
            char dbuf[144];
            if (!discovered_hosts.empty()) {
                if (stream_cfg.target_ip.empty()) {
                    stream_cfg.target_ip = discovered_hosts[0].host_ip;
                    c360::SaveStreamConfig(dash_dir, stream_cfg);
                    stream_client.Configure(stream_cfg);
                    ui.SetStreamBridgeState(stream_cfg, stream_plugin_present, stream_plugin2_reg);
                }
                bool auto_reconnected = false;
                if (!settings.companion_token.empty() && !companion_status.connected) {
                    for (size_t di = 0; di < discovered_hosts.size(); ++di) {
                        companion.Configure(discovered_hosts[di].host_ip, discovered_hosts[di].http_port, settings.companion_token);
                        std::string rerr;
                        if (companion.FetchStatus(companion_status, rerr)) {
                            settings.companion_enabled = true;
                            settings.companion_host = discovered_hosts[di].host_ip;
                            settings.companion_port = discovered_hosts[di].http_port;
                            c360::SaveDashboardSettings(dash_dir, settings);
                            ui.SetCompanionState(companion_status, settings.companion_host, settings.companion_port,
                                                 static_cast<int>(pending_wishlist.size()),
                                                 "Connected to " + discovered_hosts[di].name + "!");
                            auto_reconnected = true;
                            break;
                        }
                    }
                }
                if (auto_reconnected) {
                    C360_SNPRINTF(dbuf, sizeof(dbuf), "Connected to %s (%s)!",
                                  discovered_hosts[0].name.c_str(), discovered_hosts[0].host_ip.c_str());
                } else {
                    C360_SNPRINTF(dbuf, sizeof(dbuf), "Found %u 360Central PC host(s) on LAN. Press [A] to pair.",
                                  static_cast<unsigned int>(discovered_hosts.size()));
                }
            } else {
                C360_SNPRINTF(dbuf, sizeof(dbuf), "No PC host found on LAN (UDP %d / TCP %d). Check PC firewall or press [Y] for Manual IP.",
                              c360::kCompanionUdpPort, c360::kCompanionDefaultHttpPort);
            }
            ui.SetDiscoveredHosts(discovered_hosts, dbuf);
            toast_msg = dbuf;
            toast_timer = 210;
        } else if (act.type == c360::ACTION_COMPANION_MANUAL_IP_OSK) {
            std::string ip_in;
            std::string init_ip = !settings.companion_host.empty() ? settings.companion_host : std::string("192.168.1.");
            if (PromptXboxKeyboard("PC Companion IP Address", "Enter Windows/macOS PC LAN IP (port 36001):", init_ip, ip_in) && !ip_in.empty()) {
                settings.companion_host = c360::TrimAscii(ip_in);
                if (settings.companion_port <= 0) settings.companion_port = c360::kCompanionDefaultHttpPort;
                c360::SaveDashboardSettings(dash_dir, settings);
                ui.SetCompanionState(companion_status, settings.companion_host, settings.companion_port,
                                     static_cast<int>(pending_wishlist.size()),
                                     "Manual IP saved: " + settings.companion_host + " — press [A] to enter 6-digit PIN.");
                toast_msg = "PC IP set to " + settings.companion_host + " — press [A] to pair with PIN.";
                toast_timer = 180;
            }
        } else if (act.type == c360::ACTION_COMPANION_PAIR_PIN_OSK) {
            std::string target_ip = !act.item_id.empty() ? act.item_id : settings.companion_host;
            int target_port = settings.companion_port > 0 ? settings.companion_port : c360::kCompanionDefaultHttpPort;
            if (!discovered_hosts.empty() && act.aux_index >= 0 && act.aux_index < static_cast<int>(discovered_hosts.size())) {
                target_ip = discovered_hosts[static_cast<size_t>(act.aux_index)].host_ip;
                target_port = discovered_hosts[static_cast<size_t>(act.aux_index)].http_port;
            }
            if (target_ip.empty()) {
                toast_msg = "Press [X] to scan LAN or [Y] to enter your PC/Mac IP address first.";
                toast_timer = 180;
            } else {
                std::string pin_str;
                if (PromptXboxKeyboard("Pair 360Central PC Companion", "Enter the 6-digit PIN shown on your Windows/macOS PC:", "", pin_str) && !pin_str.empty()) {
                    std::string perr;
                    std::string ftp_dev = !txbm_cfg.source_drive.empty() ? txbm_cfg.source_drive : std::string("Hdd1");
                    if (!ftp_dev.empty() && ftp_dev[ftp_dev.size() - 1] == ':') ftp_dev.erase(ftp_dev.size() - 1);
                    bool ok = companion.PairWithPin(
                        target_ip, target_port, c360::TrimAscii(pin_str),
                        "Xbox 360 (360Central)",
                        telemetry.ip_address,
                        ftp_server.BoundPort() > 0 ? ftp_server.BoundPort() : ftp_cfg.port,
                        ftp_cfg.username, ftp_cfg.password, ftp_dev, perr
                    );
                    if (ok) {
                        settings.companion_enabled = true;
                        settings.companion_host = companion.HostIp();
                        settings.companion_port = companion.HttpPort();
                        settings.companion_token = companion.Token();
                        c360::SaveDashboardSettings(dash_dir, settings);
                        // Immediately enable LAN PC Companion cover art scraping for missing covers
                        scraper_cfg.companion_host = companion.HostIp();
                        scraper_cfg.companion_port = companion.HttpPort();
                        scraper_cfg.companion_token = companion.Token();
                        if (scraper_cfg.enabled) {
                            asset_scraper.UpdateConfig(scraper_cfg);
                            asset_scraper.ResetFailed();
                            asset_scraper.EnqueueMissingCovers(library.Items(), 64);
                        }
                        companion.FetchStatus(companion_status, perr);
                        ui.SetCompanionState(companion_status, companion.HostIp(), companion.HttpPort(),
                                             static_cast<int>(pending_wishlist.size()),
                                             "Paired! " + companion_status.badge_text);
                        toast_msg = "Paired with " + companion_status.badge_text + "!";
                    } else {
                        ui.SetCompanionState(companion_status, target_ip, target_port,
                                             static_cast<int>(pending_wishlist.size()),
                                             "Pairing failed: " + perr);
                        toast_msg = "Pairing failed: " + perr;
                    }
                    toast_timer = 210;
                }
            }
        } else if (act.type == c360::ACTION_COMPANION_SYNC_WISHLIST) {
            if (!companion.IsConfigured()) {
                toast_msg = "Pair a Windows/macOS PC Companion first to sync your wishlist.";
                toast_timer = 180;
            } else {
                int synced = 0;
                std::string bid, serr;
                if (companion.SyncWishlistToPc(dash_dir, true, synced, bid, serr)) {
                    c360::LoadPendingWishlist(dash_dir, pending_wishlist);
                    char sbuf[128];
                    C360_SNPRINTF(sbuf, sizeof(sbuf), "Synced %d wishlist item(s) to PC Companion download queue!", synced);
                    ui.SetCompanionState(companion_status, companion.HostIp(), companion.HttpPort(),
                                         static_cast<int>(pending_wishlist.size()), sbuf);
                    toast_msg = sbuf;
                } else {
                    toast_msg = "Wishlist sync failed: " + serr;
                }
                toast_timer = 210;
            }
        } else if (act.type == c360::ACTION_COMPANION_UNPAIR) {
            companion.ClearPairing();
            companion_status = c360::CompanionStatus();
            settings.companion_token.clear();
            c360::SaveDashboardSettings(dash_dir, settings);
            ui.SetCompanionState(companion_status, settings.companion_host, settings.companion_port,
                                 static_cast<int>(pending_wishlist.size()), "Unpaired from PC Companion.");
            toast_msg = "Unpaired from Windows/macOS PC Companion.";
            toast_timer = 180;
        } else if (act.type == c360::ACTION_DISCOVER_SEARCH_OSK) {
            std::string q = ui.DiscoverQuery();
            bool proceed = (act.aux_index == 1 && !q.empty());
            if (!proceed) {
                proceed = PromptXboxKeyboard("Discover Internet Archive", "Search games, ROM packs, or ISOs:", q, q) && !q.empty();
            }
            if (proceed) {
                if (!companion.IsConfigured()) {
                    toast_msg = "Pair a Windows/macOS PC Companion to browse live Internet Archive results.";
                    toast_timer = 210;
                } else {
                    std::vector<c360::CompanionDiscoverItem> res;
                    std::string derr;
                    std::string ck = ui.DiscoverConsoleFilter() == "all" ? std::string("") : ui.DiscoverConsoleFilter();
                    if (companion.SearchDiscover(q, ck, res, derr, 20)) {
                        char nbuf[96];
                        C360_SNPRINTF(nbuf, sizeof(nbuf), "Found %u Internet Archive result(s) for '%s'",
                                      static_cast<unsigned int>(res.size()), q.c_str());
                        ui.SetDiscoverResults(0, q, "", "", res, nbuf);
                    } else {
                        ui.SetDiscoverResults(0, q, "", "", res, "Search error: " + derr);
                        toast_msg = "Discover search failed: " + derr;
                        toast_timer = 180;
                    }
                }
            }
        } else if (act.type == c360::ACTION_DISCOVER_OPEN_ITEM) {
            if (companion.IsConfigured() && !act.item_id.empty()) {
                std::vector<c360::CompanionDiscoverItem> files;
                std::string derr;
                std::string ck = ui.DiscoverConsoleFilter() == "all" ? std::string("") : ui.DiscoverConsoleFilter();
                if (companion.ListDiscoverItemFiles(act.item_id, ck, ui.DiscoverQuery(), files, derr, 30)) {
                    char nbuf[128];
                    C360_SNPRINTF(nbuf, sizeof(nbuf), "Loaded %u file(s) inside %s",
                                  static_cast<unsigned int>(files.size()), act.item_id.c_str());
                    ui.SetDiscoverResults(1, ui.DiscoverQuery(), act.item_id, "", files, nbuf);
                } else {
                    toast_msg = "Failed to list item files: " + derr;
                    toast_timer = 180;
                }
            }
        } else if (act.type == c360::ACTION_DISCOVER_OPEN_ARCHIVE) {
            if (companion.IsConfigured() && !act.item_id.empty() && !act.message.empty()) {
                std::vector<c360::CompanionDiscoverItem> entries;
                std::string derr;
                std::string ck = ui.DiscoverConsoleFilter() == "all" ? std::string("") : ui.DiscoverConsoleFilter();
                if (companion.BrowseDiscoverArchivePack(act.item_id, act.message, ck, ui.DiscoverQuery(), entries, derr, 30)) {
                    char nbuf[128];
                    C360_SNPRINTF(nbuf, sizeof(nbuf), "Browsing %u ROM(s) inside remote ZIP pack",
                                  static_cast<unsigned int>(entries.size()));
                    ui.SetDiscoverResults(2, ui.DiscoverQuery(), act.item_id, act.message, entries, nbuf);
                } else {
                    toast_msg = "Failed to inspect remote ZIP pack: " + derr;
                    toast_timer = 180;
                }
            }
        } else if (act.type == c360::ACTION_DISCOVER_ENQUEUE_PC) {
            const c360::CompanionDiscoverItem* di = ui.FocusedDiscoverItem();
            if (di && companion.IsConfigured()) {
                std::string bid, qerr;
                std::string ck = !di->console_key.empty() ? di->console_key
                    : (ui.DiscoverConsoleFilter() == "all" ? std::string("") : ui.DiscoverConsoleFilter());
                std::string fn = !di->filename.empty() ? di->filename : act.message;
                if (companion.EnqueueDownload(di->identifier, fn, ck, di->title, bid, qerr)) {
                    toast_msg = "Queued on PC Companion (" + companion_status.os_name + "): " + fn;
                } else {
                    toast_msg = "Queue error: " + qerr;
                }
                toast_timer = 210;
            }
        } else if (act.type == c360::ACTION_DISCOVER_DIRECT_DOWNLOAD) {
            const c360::CompanionDiscoverItem* di = ui.FocusedDiscoverItem();
            if (di) {
                c360::DirectDownloadRequest dreq;
                dreq.identifier = !di->identifier.empty() ? di->identifier : act.item_id;
                dreq.filename = !di->filename.empty() ? di->filename : act.message;
                dreq.console_key = !di->console_key.empty() ? di->console_key
                    : (ui.DiscoverConsoleFilter() == "all" ? std::string("other") : ui.DiscoverConsoleFilter());
                dreq.dest_drive = !txbm_cfg.source_drive.empty() ? txbm_cfg.source_drive : std::string("Usb0:");
                dreq.expected_size_bytes = di->size_bytes;

                c360::DirectDownloadProgress dprog;
                if (direct_downloader.DownloadRom(dreq, txbm_cfg, dprog, NULL, NULL, "", &consoles)) {
                    toast_msg = "Downloaded standalone ROM: " + c360::BaseName(dprog.dest_path);
                    scanner.Start(drives, txbm_cfg, consoles, &settings.custom_scan_paths);
                } else {
                    toast_msg = "Standalone download blocked: " + dprog.error;
                }
                toast_timer = 240;
            }
        } else if (act.type == c360::ACTION_OPEN_TRAINERS_CHEATS) {
            const c360::LibraryItem* it = library.FindById(act.item_id);
            if (it) {
                if (it->category == c360::CAT_XBOX360 || it->category == c360::CAT_XBLA) {
                    c360::ScanXbox360Trainers(drives, txbm_cfg, it->title_id, dash_dir, active_trainers);
                    char tbuf[96];
                    C360_SNPRINTF(tbuf, sizeof(tbuf), "Found %u trainer(s) for Title ID %08X",
                                  static_cast<unsigned int>(active_trainers.size()), it->title_id);
                    ui.SetTrainersData(it->id, it->title, it->title_id, active_trainers, tbuf);
                } else {
                    std::string cht_path = c360::FindSalviaCheatFile(*it, drives, txbm_cfg);
                    active_cheat_doc = c360::SalviaCheatDocument();
                    if (!cht_path.empty() && c360::LoadSalviaCheatDocument(cht_path, active_cheat_doc)) {
                        char cbuf[128];
                        C360_SNPRINTF(cbuf, sizeof(cbuf), "Loaded %u cheat(s) (%d active) from %s",
                                      static_cast<unsigned int>(active_cheat_doc.entries.size()),
                                      active_cheat_doc.EnabledCount(),
                                      c360::BaseName(cht_path).c_str());
                        ui.SetSalviaCheatsData(it->id, it->title, active_cheat_doc, cbuf);
                    } else {
                        ui.SetSalviaCheatsData(it->id, it->title, active_cheat_doc,
                                               "No .cht file found in Apps/Salvia/cheats/" + it->console_key);
                    }
                }
                ui.OpenOverlay(c360::OVERLAY_TRAINERS_CHEATS);
            }
        } else if (act.type == c360::ACTION_TOGGLE_TRAINER_OR_CHEAT) {
            const c360::LibraryItem* it = library.FindById(act.item_id);
            if (it && ui.IsTrainersMode()) {
                if (act.aux_index >= 0 && act.aux_index < static_cast<int>(active_trainers.size())) {
                    bool turning_on = !active_trainers[static_cast<size_t>(act.aux_index)].enabled;
                    for (size_t k = 0; k < active_trainers.size(); ++k) active_trainers[k].enabled = false;
                    if (turning_on) {
                        active_trainers[static_cast<size_t>(act.aux_index)].enabled = true;
                        c360::SetActiveTrainerForTitle(dash_dir, it->title_id,
                                                       active_trainers[static_cast<size_t>(act.aux_index)].xex_path);
                        toast_msg = "Activated trainer: " + active_trainers[static_cast<size_t>(act.aux_index)].name;
                    } else {
                        c360::SetActiveTrainerForTitle(dash_dir, it->title_id, "");
                        toast_msg = "Disabled trainer for " + it->title;
                    }
                    ui.SetTrainersData(it->id, it->title, it->title_id, active_trainers, toast_msg);
                    toast_timer = 180;
                }
            } else if (it && !ui.IsTrainersMode()) {
                if (act.aux_index >= 0 && act.aux_index < static_cast<int>(active_cheat_doc.entries.size())) {
                    c360::SalviaCheatEntry& ce = active_cheat_doc.entries[static_cast<size_t>(act.aux_index)];
                    ce.enabled = !ce.enabled;
                    if (c360::SaveSalviaCheatDocument(active_cheat_doc)) {
                        toast_msg = std::string(ce.enabled ? "Enabled cheat: " : "Disabled cheat: ") + ce.desc;
                    } else {
                        toast_msg = "Failed to save .cht cheat file.";
                    }
                    ui.SetSalviaCheatsData(it->id, it->title, active_cheat_doc, toast_msg);
                    toast_timer = 180;
                }
            }
        } else if (act.type == c360::ACTION_OPEN_SYSTEM_LINK) {
            const c360::LibraryItem* it = !act.item_id.empty() ? library.FindById(act.item_id) : ui.FocusedItem(library);
            sl_active_tid = it ? it->title_id : 0;
            sl_active_title = it ? it->title : std::string("All System Link Titles");
            sl_readiness = c360::EvaluateSystemLinkReadiness(&launch_ini);
            ui.SetSystemLinkState(sl_readiness, sl_active_tid, sl_active_title, sl_rooms, sl_joined_room, sl_readiness.summary);
            ui.OpenOverlay(c360::OVERLAY_SYSTEM_LINK);
        } else if (act.type == c360::ACTION_SYSTEM_LINK_ENABLE_PINGPATCH) {
            launch_ini.SetPingPatch(true);
            std::string bak;
            if (launch_ini.Save(launch_ini_path, bak)) {
                sl_readiness = c360::EvaluateSystemLinkReadiness(&launch_ini);
                toast_msg = "Enabled DashLaunch pingpatch=true for >30ms System Link!";
            } else {
                toast_msg = "Failed to update launch.ini pingpatch.";
            }
            ui.SetSystemLinkState(sl_readiness, sl_active_tid, sl_active_title, sl_rooms, sl_joined_room, toast_msg);
            toast_timer = 180;
        } else if (act.type == c360::ACTION_SYSTEM_LINK_SCAN_KAI) {
            if (c360::DiscoverXlinkKaiEngine(sl_readiness, c360::kXlinkKaiDefaultUdpPort, 700)) {
                toast_msg = "Found XLink Kai Engine: " + sl_readiness.xlink_engine_name + " @ " + sl_readiness.xlink_host_ip;
            } else {
                toast_msg = "No XLink Kai Engine responded on LAN UDP 34522.";
            }
            ui.SetSystemLinkState(sl_readiness, sl_active_tid, sl_active_title, sl_rooms, sl_joined_room, toast_msg);
            toast_timer = 180;
        } else if (act.type == c360::ACTION_SYSTEM_LINK_QUERY_ROOMS) {
            std::string sl_err;
            if (c360::QuerySystemLinkRooms(sl_active_tid, sl_rooms, sl_err)) {
                char rbuf[96];
                C360_SNPRINTF(rbuf, sizeof(rbuf), "Loaded %u LiNK System Link room(s)",
                              static_cast<unsigned int>(sl_rooms.size()));
                toast_msg = rbuf;
            } else {
                toast_msg = "LiNK room query failed: " + sl_err;
            }
            ui.SetSystemLinkState(sl_readiness, sl_active_tid, sl_active_title, sl_rooms, sl_joined_room, toast_msg);
            toast_timer = 180;
        } else if (act.type == c360::ACTION_SYSTEM_LINK_JOIN_ROOM) {
            sl_joined_room = act.item_id;
            toast_msg = "Selected System Link room: " + sl_joined_room + " — launch game & open System Link menu.";
            ui.SetSystemLinkState(sl_readiness, sl_active_tid, sl_active_title, sl_rooms, sl_joined_room, toast_msg);
            toast_timer = 210;
        } else if (act.type == c360::ACTION_STREAM_SAVE_CONFIG) {
            stream_cfg = ui.EditedStreamConfig();
            if (stream_cfg.target_ip.empty() && !settings.companion_host.empty()) {
                stream_cfg.target_ip = settings.companion_host;
            }
            if ((stream_cfg.audio_enabled || stream_cfg.video_enabled) && companion.IsConfigured()) {
                std::string rx_ip, rx_err;
                int rx_ap = c360::kStreamDefaultAudioUdpPort;
                int rx_vp = c360::kStreamDefaultVideoTcpPort;
                if (companion.SyncStreamReceiverConfig(stream_cfg.audio_enabled, stream_cfg.video_enabled, rx_ip, rx_ap, rx_vp, rx_err)) {
                    if (!rx_ip.empty()) stream_cfg.target_ip = rx_ip;
                    if (rx_ap > 0) stream_cfg.audio_port = rx_ap;
                    if (rx_vp > 0) stream_cfg.video_port = rx_vp;
                }
            }
            c360::SaveStreamConfig(dash_dir, stream_cfg);
            stream_client.Configure(stream_cfg);
            std::string plug_note;
            if ((stream_cfg.audio_enabled || stream_cfg.video_enabled) && stream_plugin_present) {
                // Auto-arm resident plugin in system memory AND register plugin2 in launch.ini so
                // 100% of in-game audio (5.1 surround!) & video stream seamlessly when launching any game!
                if (c360::EnsureResidentPluginLoaded(dash_dir, &plug_note)) {
                    if (!stream_plugin2_reg) {
                        std::string prefix = (c360::ToLowerAscii(txbm_cfg.source_drive).find("hdd") == 0) ? "Hdd:" : "Usb:";
                        launch_ini.SetPlugin(2, prefix + "\\Apps\\360Central\\360CentralPlugin.xex");
                        std::string bak;
                        launch_ini.Save(launch_ini_path, bak);
                        stream_plugin2_reg = true;
                    }
                }
            }
            std::string snote = "Streaming saved (Audio=" +
                std::string(stream_cfg.audio_enabled ? (stream_cfg.audio_surround ? "5.1 ON" : "Stereo ON") : "OFF") +
                ", HDMI=" + std::string(stream_cfg.hdmi_audio_enabled ? "ON" : "Muted") +
                ", Video=" + std::string(stream_cfg.video_enabled ? "ON" : "OFF") +
                (c360::IsResidentPluginLoaded() ? ", In-Game Plugin ACTIVE" : "") + ")";
            ui.SetStreamBridgeState(stream_cfg, stream_plugin_present, stream_plugin2_reg, snote);
            toast_msg = snote;
            toast_timer = 180;
        } else if (act.type == c360::ACTION_STREAM_SET_IP_OSK) {
            std::string ip_in;
            std::string init_ip = !stream_cfg.target_ip.empty() ? stream_cfg.target_ip : std::string("192.168.1.");
            if (PromptXboxKeyboard("Stream Receiver PC/Mac IP", "Enter Windows/macOS PC LAN IP for Audio/Video stream:", init_ip, ip_in) && !ip_in.empty()) {
                stream_cfg.target_ip = c360::TrimAscii(ip_in);
                c360::SaveStreamConfig(dash_dir, stream_cfg);
                stream_client.Configure(stream_cfg);
                ui.SetStreamBridgeState(stream_cfg, stream_plugin_present, stream_plugin2_reg,
                                        "Stream target IP set to " + stream_cfg.target_ip);
                toast_msg = "Stream target IP set to " + stream_cfg.target_ip;
                toast_timer = 180;
            }
        } else if (act.type == c360::ACTION_STREAM_AUTO_FIND_PC) {
            discovered_hosts.clear();
            std::string hint_ip = !stream_cfg.target_ip.empty() ? stream_cfg.target_ip : settings.companion_host;
            int hint_port = settings.companion_port > 0 ? settings.companion_port : c360::kCompanionDefaultHttpPort;
            if (c360::CompanionClient::DiscoverHostsOnLan(
                    discovered_hosts, c360::kCompanionUdpPort, 1100, "255.255.255.255", hint_ip, hint_port, true) &&
                !discovered_hosts.empty()) {
                stream_cfg.target_ip = discovered_hosts[0].host_ip;
                c360::SaveStreamConfig(dash_dir, stream_cfg);
                stream_client.Configure(stream_cfg);
                if (settings.companion_host.empty()) {
                    settings.companion_host = discovered_hosts[0].host_ip;
                    settings.companion_port = discovered_hosts[0].http_port;
                    c360::SaveDashboardSettings(dash_dir, settings);
                }
                toast_msg = "Found PC: " + discovered_hosts[0].name + " (" + stream_cfg.target_ip + ") — Ready to stream!";
            } else {
                toast_msg = "No 360Central PC found on LAN. Open 360Central on your PC or press [A] on PC Address to type IP.";
            }
            ui.SetStreamBridgeState(stream_cfg, stream_plugin_present, stream_plugin2_reg, toast_msg);
            toast_timer = 210;
        } else if (act.type == c360::ACTION_STREAM_TOGGLE_PLUGIN2) {
            std::string cur_p2 = launch_ini.GetPlugin(2);
            bool is_reg = (c360::ToLowerAscii(cur_p2).find("360centralplugin.xex") != std::string::npos);
            if (is_reg) {
                launch_ini.SetPlugin(2, "");
                stream_plugin2_reg = false;
                toast_msg = "Removed 360CentralPlugin.xex from launch.ini plugin2.";
            } else if (!stream_plugin_present) {
                toast_msg = "360CentralPlugin.xex not found in Apps/360Central — copy it first before enabling plugin2.";
            } else {
                std::string prefix = (c360::ToLowerAscii(txbm_cfg.source_drive).find("hdd") == 0) ? "Hdd:" : "Usb:";
                std::string p2_val = prefix + "\\Apps\\360Central\\360CentralPlugin.xex";
                launch_ini.SetPlugin(2, p2_val);
                stream_plugin2_reg = true;
                std::string load_msg;
                bool loaded_now = c360::EnsureResidentPluginLoaded(dash_dir, &load_msg);
                toast_msg = loaded_now
                    ? "In-Game Audio & Video plugin ACTIVE now + enabled in launch.ini!"
                    : ("Registered plugin2 = " + p2_val + " (reboot once to activate in-game streaming).");
            }
            std::string bak;
            launch_ini.Save(launch_ini_path, bak);
            ui.SetStreamBridgeState(stream_cfg, stream_plugin_present, stream_plugin2_reg, toast_msg);
            toast_timer = 240;
        } else if (act.type == c360::ACTION_STREAM_TEST_TONE) {
            if (stream_cfg.target_ip.empty() && !settings.companion_host.empty()) {
                stream_cfg.target_ip = settings.companion_host;
                stream_client.Configure(stream_cfg);
            }
            if (stream_cfg.target_ip.empty() && c360::IsNetworkOnline()) {
                std::vector<c360::DiscoveredCompanionHost> auto_h;
                if (c360::CompanionClient::DiscoverHostsOnLan(
                        auto_h, c360::kCompanionUdpPort, 800, "255.255.255.255", "", c360::kCompanionDefaultHttpPort, true) &&
                    !auto_h.empty()) {
                    stream_cfg.target_ip = auto_h[0].host_ip;
                    c360::SaveStreamConfig(dash_dir, stream_cfg);
                    stream_client.Configure(stream_cfg);
                }
            }
            if (stream_cfg.target_ip.empty()) {
                toast_msg = "No PC Address set — press [Y] to Auto-Find your PC first.";
            } else {
                // Auto-wake PC stream receiver if Companion Bridge is configured
                if (companion.IsConfigured()) {
                    std::string rx_ip, rx_err;
                    int rx_ap = c360::kStreamDefaultAudioUdpPort;
                    int rx_vp = c360::kStreamDefaultVideoTcpPort;
                    if (companion.SyncStreamReceiverConfig(true, stream_cfg.video_enabled, rx_ip, rx_ap, rx_vp, rx_err)) {
                        if (!rx_ip.empty()) stream_cfg.target_ip = rx_ip;
                        if (rx_ap > 0) stream_cfg.audio_port = rx_ap;
                        if (rx_vp > 0) stream_cfg.video_port = rx_vp;
                    }
                }
                stream_client.Configure(stream_cfg);
#ifdef __XSDK__
                if (c360::IsResidentPluginLoaded() && stream_cfg.audio_enabled && dash_audio.IsRunning()) {
                    dash_audio.Trigger(DashboardAudioEngine::SND_SURROUND_TEST);
                    char tbuf[160];
                    C360_SNPRINTF(tbuf, sizeof(tbuf), "Playing 5.1 Surround test sweep -> %s:%d via plugin!",
                                  stream_cfg.target_ip.c_str(),
                                  stream_cfg.audio_port > 0 ? stream_cfg.audio_port : c360::kStreamDefaultAudioUdpPort);
                    toast_msg = tbuf;
                } else {
                    if (stream_cfg.hdmi_audio_enabled || !stream_cfg.audio_enabled) {
                        dash_audio.Trigger(DashboardAudioEngine::SND_SURROUND_TEST);
                    }
                    if (stream_client.SendTestToneBurst(420)) {
                        char tbuf[160];
                        C360_SNPRINTF(tbuf, sizeof(tbuf), "Sent 48kHz stereo test chime to %s:%d!",
                                      stream_cfg.target_ip.c_str(),
                                      stream_cfg.audio_port > 0 ? stream_cfg.audio_port : c360::kStreamDefaultAudioUdpPort);
                        toast_msg = tbuf;
                    } else {
                        toast_msg = "Audio test failed: " + (stream_client.LastError().empty()
                            ? ("could not send to " + stream_cfg.target_ip)
                            : stream_client.LastError());
                    }
                }
#else
                if (stream_client.SendTestToneBurst(420)) {
                    char tbuf[160];
                    C360_SNPRINTF(tbuf, sizeof(tbuf), "Sent 48kHz stereo test chime to %s:%d!",
                                  stream_cfg.target_ip.c_str(),
                                  stream_cfg.audio_port > 0 ? stream_cfg.audio_port : c360::kStreamDefaultAudioUdpPort);
                    toast_msg = tbuf;
                } else {
                    toast_msg = "Audio test failed: " + (stream_client.LastError().empty()
                        ? ("could not send to " + stream_cfg.target_ip)
                        : stream_client.LastError());
                }
#endif
            }
            ui.SetStreamBridgeState(stream_cfg, stream_plugin_present, stream_plugin2_reg, toast_msg);
            toast_timer = 210;
        } else if (act.type == c360::ACTION_DISCOVER_SAVE_WISHLIST) {
            const c360::CompanionDiscoverItem& gi = ui.GatedDiscoverItem();
            c360::PendingWishlistItem wi;
            wi.identifier = !gi.identifier.empty() ? gi.identifier : act.item_id;
            wi.filename = !gi.filename.empty() ? gi.filename : act.message;
            wi.title = !gi.title.empty() ? gi.title : wi.filename;
            wi.console_key = gi.console_key;
            wi.size_bytes = gi.size_bytes;
            wi.reason = ui.ActiveDiscoverGate().reason;
            if (c360::AddPendingWishlistItem(dash_dir, wi)) {
                c360::LoadPendingWishlist(dash_dir, pending_wishlist);
                ui.SetCompanionState(companion_status, settings.companion_host, settings.companion_port,
                                     static_cast<int>(pending_wishlist.size()));
                char wbuf[128];
                C360_SNPRINTF(wbuf, sizeof(wbuf), "Saved '%s' to PC Wishlist (%u queued)",
                              wi.filename.c_str(), static_cast<unsigned int>(pending_wishlist.size()));
                toast_msg = wbuf;
            } else {
                toast_msg = "Failed to write pending_pc_queue.json";
            }
            toast_timer = 210;
        } else if (act.type == c360::ACTION_QUEUE_REFRESH) {
            if (companion.IsConfigured()) {
                c360::CompanionQueueSnapshot qsnap;
                std::string qerr;
                if (companion.FetchQueue(qsnap, qerr)) {
                    ui.SetQueueSnapshot(qsnap, "Queue updated from " + companion_status.badge_text);
                } else {
                    ui.SetQueueSnapshot(qsnap, "Queue fetch error: " + qerr);
                }
            }
        } else if (act.type == c360::ACTION_QUEUE_TOGGLE_PAUSE) {
            if (companion.IsConfigured()) {
                std::string perr;
                bool ok = ui.QueueSnapshot().paused
                    ? companion.ResumeQueue(perr)
                    : companion.PauseQueue(perr);
                c360::CompanionQueueSnapshot qsnap;
                std::string qerr;
                if (ok && companion.FetchQueue(qsnap, qerr)) {
                    ui.SetQueueSnapshot(qsnap, qsnap.paused ? "PC Queue paused." : "PC Queue resumed.");
                    toast_msg = qsnap.paused ? "PC Companion queue paused." : "PC Companion queue resumed.";
                } else {
                    toast_msg = "Queue toggle failed: " + perr;
                }
                toast_timer = 150;
            }
        } else if (act.type == c360::ACTION_AI_RUN_PRESET || act.type == c360::ACTION_AI_PROMPT_OSK) {
            std::string prompt = act.item_id;
            bool ok_prompt = (act.type == c360::ACTION_AI_RUN_PRESET && !prompt.empty());
            if (!ok_prompt && act.type == c360::ACTION_AI_PROMPT_OSK) {
                ok_prompt = PromptXboxKeyboard("360Central AI Chat", "Ask 360Central AI (e.g. Get me 15 GBA RPGs):", "", prompt) && !prompt.empty();
            }
            if (ok_prompt && companion.IsConfigured()) {
                std::string rid, aerr;
                if (companion.StartAiPrompt(prompt, rid, aerr)) {
                    active_ai_run_id = rid;
                    active_ai_state = c360::CompanionAiRunState();
                    active_ai_state.run_id = rid;
                    active_ai_state.status = "running";
                    active_ai_state.stage = "Thinking on paired PC Companion...";
                    ui.SetAiRunState(active_ai_state, prompt);
                    toast_msg = "Sent prompt to PC Companion AI...";
                } else {
                    active_ai_state = c360::CompanionAiRunState();
                    active_ai_state.status = "error";
                    active_ai_state.error = aerr;
                    ui.SetAiRunState(active_ai_state, prompt);
                    toast_msg = "AI request failed: " + aerr;
                }
                toast_timer = 180;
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
                if ((item_copy.category == c360::CAT_XBOX360 || item_copy.category == c360::CAT_XBLA) &&
                    item_copy.title_id != 0) {
                    std::string active_trainer = c360::GetActiveTrainerForTitle(dash_dir, item_copy.title_id);
                    if (!active_trainer.empty() && c360::FileExists(active_trainer)) {
                        std::string tr_msg;
                        c360::LoadXbox360TrainerModule(active_trainer, tr_msg, false);
                    }
                }
                // Ensure in-game streaming plugin is armed in system memory right before launching any game!
                if ((stream_cfg.audio_enabled || stream_cfg.video_enabled) && stream_plugin_present &&
                    !c360::IsResidentPluginLoaded()) {
                    c360::EnsureResidentPluginLoaded(dash_dir);
                }
                // Tell paired PC / OBS Studio immediately to display the branded "Loading Game" screen
                if (stream_cfg.video_enabled && !stream_cfg.target_ip.empty()) {
                    stream_client.SendGameLoadingNotice(item_copy.title);
                }
#ifdef __XSDK__
                dash_audio.Stop();
                async_telem.Stop();
                async_db_saver.Stop();
#endif
                asset_scraper.Stop();
                remote_pad.Stop();
                stream_client.CloseSockets();
                ftp_server.Stop();
                c360::LaunchResult lr = c360::LaunchLibraryItem(
                    item_copy, txbm_cfg, self_xex, consoles,
                    &salvia_backend, ui.SalviaAutoResume(), false
                );
                if (!lr.ok) {
                    if (settings.ftp_enabled) ftp_server.Start(ftp_cfg);
                    if (c360::IsNetworkOnline()) remote_pad.Start(c360::kStreamDefaultPadUdpPort);
                    if (scraper_cfg.enabled) asset_scraper.Start(scraper_cfg);
#ifdef __XSDK__
                    async_telem.Start(&hw_monitor, telemetry);
                    async_db_saver.Start();
                    dash_audio.Start();
#endif
                    toast_msg = lr.message;
                    toast_timer = 300;
                }
            }
        }

        // Auto-discover desktop server the first time user opens the PC Companion overlay (non-blocking!)
        c360::OverlayMode cur_ov = ui.CurrentOverlay();
        if (cur_ov == c360::OVERLAY_COMPANION && prev_overlay != c360::OVERLAY_COMPANION &&
            !companion_status.connected && discovered_hosts.empty() && c360::IsNetworkOnline()) {
            std::string hint_ip = !settings.companion_host.empty() ? settings.companion_host : stream_cfg.target_ip;
            int hint_port = settings.companion_port > 0 ? settings.companion_port : c360::kCompanionDefaultHttpPort;
#ifdef __XSDK__
            boot_comp_probe.Start(hint_ip, hint_port, settings.companion_token, true);
            ui.SetDiscoveredHosts(discovered_hosts, "Scanning LAN for 360Central Desktop Server...");
#else
            if (c360::CompanionClient::DiscoverHostsOnLan(
                    discovered_hosts, c360::kCompanionUdpPort, 900, "255.255.255.255", hint_ip, hint_port, true) &&
                !discovered_hosts.empty()) {
                if (stream_cfg.target_ip.empty()) {
                    stream_cfg.target_ip = discovered_hosts[0].host_ip;
                    c360::SaveStreamConfig(dash_dir, stream_cfg);
                    stream_client.Configure(stream_cfg);
                    ui.SetStreamBridgeState(stream_cfg, stream_plugin_present, stream_plugin2_reg);
                }
                char fbuf[144];
                C360_SNPRINTF(fbuf, sizeof(fbuf), "Found %s (%s) on LAN. Press [A] to pair.",
                              discovered_hosts[0].name.c_str(), discovered_hosts[0].host_ip.c_str());
                ui.SetDiscoveredHosts(discovered_hosts, fbuf);
            }
#endif
        }
        prev_overlay = cur_ov;

        c360::StreamBridgeClient* xsdk_vid_cap = NULL;
#ifdef __XSDK__
        // When 360CentralPlugin.xex is resident in memory, it streams video directly on a background thread
        // (zero main-thread capture overhead and seamless continuity into games!). Fall back to dashboard capture otherwise.
        if (stream_cfg.video_enabled && !stream_cfg.target_ip.empty() && !c360::IsResidentPluginLoaded()) {
            unsigned int frame_div = static_cast<unsigned int>(stream_cfg.video_fps > 0 ? (60 / stream_cfg.video_fps) : 2);
            if (frame_div < 2) frame_div = 2;
            if ((loop_frame % frame_div) == 0) {
                xsdk_vid_cap = &stream_client;
            }
        }
#endif
        ui.Render(library, drives, scanner.GetProgress(), toast_msg, xsdk_vid_cap);

#ifdef _XBOX
        // Optional dashboard live video streaming throttled cleanly to configured FPS
        if (stream_cfg.video_enabled && !stream_cfg.target_ip.empty()) {
            unsigned int frame_div = static_cast<unsigned int>(stream_cfg.video_fps > 0 ? (60 / stream_cfg.video_fps) : 4);
            if (frame_div < 2) frame_div = 2;
            if ((loop_frame % frame_div) == 0) {
                stream_client.CaptureAndSendD3D9FrontBuffer(g_device);
            }
        }
#endif
    }

#ifdef __XSDK__
    dash_audio.Stop();
    async_telem.Stop();
    async_db_saver.Stop();
#endif
    stream_client.CloseSockets();

    asset_scraper.Stop();
    ftp_server.Stop();
    scanner.WaitForCompletion();
    g_active_input = NULL;
    ui.ShutdownGraphics();
#ifdef _XBOX
    if (g_device) g_device->Release();
    if (g_d3d)    g_d3d->Release();
    XLaunchNewImage("", 0);
#else
    xsdk_present_close();
    xsdk_gpu_close();
    return 0;
#endif
}

#else

// Win32 Host Verification & Self-Test Harness
// Exercises the exact Phase 1 C++ codebase (storage, .txbm v5, consoles.json,
// STFS/XEX2/XBE/Salvia async scanner, library.db persistence, DashboardUI state machine,
// LRU TextureCache, and Launcher/Salvia handoff writer).
int main(int argc, char** argv) {
    std::string test_root = ".";
    std::string consoles_override = "";
    int ftp_serve_port = -1;
    std::string ftp_hdd1_root = "";
    std::string ftp_hddx_root = "";
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
            test_root = argv[++i];
        } else if (std::strcmp(argv[i], "--consoles") == 0 && i + 1 < argc) {
            consoles_override = argv[++i];
        } else if (std::strcmp(argv[i], "--ftp-serve") == 0 && i + 1 < argc) {
            ftp_serve_port = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--ftp-hdd1") == 0 && i + 1 < argc) {
            ftp_hdd1_root = argv[++i];
        } else if (std::strcmp(argv[i], "--ftp-hddx") == 0 && i + 1 < argc) {
            ftp_hddx_root = argv[++i];
        }
    }

    // Optional live FTP server daemon mode for end-to-end FTPTarget integration testing
    if (ftp_serve_port >= 0) {
        c360::FtpServer ftp;
        std::vector<c360::FtpVirtualMount> mounts;
        mounts.push_back(c360::FtpVirtualMount("Hdd1", ftp_hdd1_root.empty() ? test_root : ftp_hdd1_root, false));
        mounts.push_back(c360::FtpVirtualMount("Usb0", test_root, false));
        if (!ftp_hddx_root.empty()) {
            mounts.push_back(c360::FtpVirtualMount("HddX", ftp_hddx_root, false));
        }
        ftp.SetVirtualMounts(mounts);

        c360::FtpServerConfig cfg;
        cfg.port = ftp_serve_port;
        cfg.bind_ip = "127.0.0.1";
        cfg.username = "xboxftp";
        cfg.password = "xboxftp";
        if (!ftp.Start(cfg)) {
            std::cerr << "FTP_START_FAILED: " << ftp.LastError() << "\n";
            return 10;
        }
        std::cout << "FTP_READY port=" << ftp.BoundPort() << std::endl;
        // Block until stdin closes (test runner closes stdin or kills process when finished)
        std::string dummy;
        while (std::getline(std::cin, dummy)) {
            if (dummy == "STOP") break;
        }
        ftp.Stop();
        return 0;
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

    c360::SalviaBackendInfo salvia_backend = c360::DetectSalviaBackend(drives, txbm_cfg);

    c360::DashboardUI ui;
    ui.SetSalviaContext(salvia_backend, consoles);
    ui.RebuildFilteredList(reloaded);

    std::cout << "360Central Phase 1+2 Host Harness\n";
    std::cout << "  root            : " << test_root << "\n";
    std::cout << "  txbm_loaded     : " << (txbm_cfg.loaded_from_disk ? "true" : "false")
              << " (v" << txbm_cfg.version << ")\n";
    std::cout << "  consoles_loaded : " << consoles.size()
              << " (manifest=" << (loaded_manifest ? "json" : "fallback") << ")\n";
    std::cout << "  salvia_backend  : " << salvia_backend.status_label
              << " (marker=" << (salvia_backend.has_binary_marker ? 1 : 0)
              << ", manifest=" << (salvia_backend.has_bridge_manifest ? 1 : 0) << ")\n";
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

    // Exercise UI controller state machine: 4-step welcome tour, console filter checkboxes, layout toggle
    {
        ui.OpenOverlay(c360::OVERLAY_WELCOME_GUIDE);
        c360::DashboardAction wact;
        for (int step = 0; step < 4; ++step) {
            c360::InputFrame win;
            win.btn_a = true;
            wact = ui.Update(win, reloaded);
        }
        if (ui.CurrentOverlay() != c360::OVERLAY_NONE || !ui.WelcomeSeen() || wact.type != c360::ACTION_SAVE_SETTINGS) {
            std::cerr << "  WELCOME GUIDE DISMISS FAILED\n";
            return 12;
        }
        c360::InputFrame fin;
        fin.btn_y = true;
        ui.Update(fin, reloaded); // Open Per-Console Checkboxes Filter Drawer
        if (ui.CurrentOverlay() != c360::OVERLAY_CONSOLE_FILTERS) {
            std::cerr << "  CONSOLE FILTER DRAWER OPEN FAILED\n";
            return 13;
        }
        fin = c360::InputFrame();
        fin.btn_b = true;
        ui.Update(fin, reloaded); // Close Filter Drawer
    }

    c360::InputFrame in;
    in.btn_back = true;
    ui.Update(in, reloaded); // Open Quick Menu
    in = c360::InputFrame();
    in.btn_a = true;
    ui.Update(in, reloaded); // Toggle 3D Boxes -> Grid
    std::cout << "  ui_layout_after_toggle : "
              << (ui.CurrentLayout() == c360::LAYOUT_COVERFLOW ? "coverflow"
                  : (ui.CurrentLayout() == c360::LAYOUT_BLADES ? "blades" : "grid")) << "\n";

    // Exercise TextureCache LRU eviction with tight 512 KB budget (2 textures max)
    ui.Cache().Init(512 * 1024);
    for (size_t i = 0; i < reloaded.Items().size(); ++i) {
        ui.Cache().BeginFrame();
        ui.Cache().SimulateLoadCover(reloaded.Items()[i]);
    }
    std::cout << "  tex_cache_bytes : " << ui.Cache().CurrentBytes()
              << " evictions=" << ui.Cache().EvictionCount() << "\n";

    // Exercise launcher dry-run + Salvia handoff file creation + return-state restoration
    std::string self_xex = c360::JoinPath(dash_dir, "360Central.xex");
    std::string last_salvia_item_id;
    std::string last_handoff_file;
    for (size_t i = 0; i < reloaded.Items().size(); ++i) {
        const c360::LibraryItem& it = reloaded.Items()[i];
        c360::LaunchResult lr = c360::LaunchLibraryItem(
            it, txbm_cfg, self_xex, consoles, &salvia_backend, false, true
        );
        if (!lr.ok) {
            std::cerr << "  LAUNCH DRY-RUN FAILED for " << it.id << ": " << lr.message << "\n";
            return 2;
        }
        if (it.launch_kind == c360::LAUNCH_SALVIA_ROM) {
            last_salvia_item_id = it.id;
            last_handoff_file = lr.handoff_file;
            if (lr.salvia_core.empty()) {
                std::cerr << "  SALVIA CORE UNRESOLVED for " << it.console_key << "\n";
                return 3;
            }
            std::cout << "  SALVIA_LAUNCH   : " << it.console_key
                      << " core=" << lr.salvia_core
                      << " mode=" << (lr.salvia_direct_boot ? "direct_boot" : "stock_fallback")
                      << "\n";
        }
    }

    // Verify stale handoff cleanup & return-state focus restoration
    if (!last_salvia_item_id.empty()) {
        std::string stale_id;
        bool cleaned = c360::CleanupStaleSalviaHandoff(salvia_backend.salvia_dir, stale_id);
        if (!cleaned || stale_id != last_salvia_item_id || c360::FileExists(last_handoff_file)) {
            std::cerr << "  STALE HANDOFF CLEANUP FAILED\n";
            return 4;
        }

        // Simulate patched Salvia writing salvia_return.json on game exit
        std::string ret_json =
            "{\n"
            "  \"version\": 1,\n"
            "  \"return_item_id\": \"" + c360::EscapeJsonString(last_salvia_item_id) + "\",\n"
            "  \"console_key\": \"n64\",\n"
            "  \"exit_reason\": \"user_quit\",\n"
            "  \"play_seconds\": 185,\n"
            "  \"direct_boot_version\": 1,\n"
            "  \"returned_unix\": 1796338000\n"
            "}\n";
        std::string ret_path = c360::JoinPath(dash_dir, c360::kSalviaReturnFilename);
        c360::AtomicWriteTextFile(ret_path, ret_json);

        c360::SalviaReturnState ret_state;
        if (!c360::ConsumeSalviaReturnState(dash_dir, ret_state) ||
            ret_state.return_item_id != last_salvia_item_id ||
            ret_state.play_seconds != 185 ||
            c360::FileExists(ret_path)) {
            std::cerr << "  SALVIA RETURN CONSUME FAILED\n";
            return 5;
        }
        if (!ui.FocusItemById(reloaded, ret_state.return_item_id)) {
            std::cerr << "  SALVIA RETURN FOCUS RESTORE FAILED\n";
            return 6;
        }
        std::cout << "  salvia_return   : focused=\"" << ui.FocusedItem(reloaded)->title
                  << "\" toast=\"" << c360::FormatSalviaReturnToast(ret_state, ui.FocusedItem(reloaded)->title) << "\"\n";
    }

    // Phase 3 Host Self-Test: SMC Fan Curve/Clamp, launch.ini comment-preserving edit + .bak, File Manager ops
    {
        c360::SmcHardwareMonitor hw;
        c360::FanPolicy fp;
        fp.manual_override = true;
        fp.manual_percent = 0; // Must clamp safely to >= 35%
        hw.SetFanPolicy(fp);
        if (hw.GetFanPolicy().manual_percent < c360::kSmcMinSafeFanPercent) {
            std::cerr << "  SMC FAN SAFE MIN FAILED\n";
            return 7;
        }
        c360::HardwareTelemetry hot;
        hot.sensors_valid = true;
        hot.cpu_temp_c = 74.0f;
        hot.gpu_temp_c = 62.0f;
        hot.edram_temp_c = 60.0f;
        c360::FanPolicy auto_fp;
        auto_fp.manual_override = false;
        auto_fp.target_cpu_c = 65;
        int next_fan = c360::SmcHardwareMonitor::ComputeTargetCurveFanPercent(hot, auto_fp, 50);
        if (next_fan <= 50) {
            std::cerr << "  SMC TARGET CURVE FAILED\n";
            return 8;
        }

        // DashLaunch launch.ini safe edit + comment preservation + .bak creation
        std::string ini_path = c360::JoinPath(test_root, "launch.ini");
        c360::AtomicWriteTextFile(
            ini_path,
            "; Keep this user comment\n"
            "[Paths]\n"
            "Default = Usb:\\Apps\\Aurora\\Aurora.xex\n"
            "[Settings]\n"
            "customkey = keepme\n"
            "liveblock = true\n"
        );
        c360::LaunchIniDocument ini;
        ini.Load(ini_path);
        ini.SetDefaultBootPath("Usb:\\Apps\\360Central\\360Central.xex");
        ini.SetPlugin(1, "Usb:\\Apps\\Salvia\\plugins\\hidmouse.xex");
        std::string bak_path;
        if (!ini.Save(ini_path, bak_path) || bak_path.empty() || !c360::FileExists(bak_path)) {
            std::cerr << "  LAUNCH.INI SAVE/BACKUP FAILED\n";
            return 9;
        }
        c360::LaunchIniDocument ini2;
        ini2.Load(ini_path);
        if (ini2.DefaultBootPath() != "Usb:\\Apps\\360Central\\360Central.xex" ||
            ini2.GetValue("Settings", "customkey") != "keepme" ||
            ini2.Serialize().find("; Keep this user comment") == std::string::npos) {
            std::cerr << "  LAUNCH.INI PRESERVE CHECK FAILED\n";
            return 10;
        }

        // File Manager dual-pane mkdir / copy / move / rename / delete
        c360::FileManager fm;
        fm.Init(drives);
        std::string dummy_launch, fm_msg;
        fm.EnterSelected(drives, dummy_launch); // Enter test_root on pane 0
        if (!fm.MakeDirectory("fm_src", drives, fm_msg) || !fm.MakeDirectory("fm_dst", drives, fm_msg)) {
            std::cerr << "  FILE MANAGER MKDIR FAILED: " << fm_msg << "\n";
            return 11;
        }
        c360::AtomicWriteTextFile(c360::JoinPath(c360::JoinPath(test_root, "fm_src"), "hello.txt"), "phase3-ok");
        // Clean up temp test folders via DeletePathRecursive
        if (!c360::CopyPathRecursive(c360::JoinPath(test_root, "fm_src"), c360::JoinPath(test_root, "fm_dst/fm_src")) ||
            !c360::FileExists(c360::JoinPath(test_root, "fm_dst/fm_src/hello.txt")) ||
            !c360::DeletePathRecursive(c360::JoinPath(test_root, "fm_src")) ||
            !c360::DeletePathRecursive(c360::JoinPath(test_root, "fm_dst"))) {
            std::cerr << "  FILE MANAGER COPY/DELETE FAILED\n";
            return 12;
        }
        std::cout << "  phase3_services : smc=ok launch_ini=ok file_manager=ok\n";
    }

    std::cout << "  SELF-TEST OK\n";
    return 0;
}

#endif
