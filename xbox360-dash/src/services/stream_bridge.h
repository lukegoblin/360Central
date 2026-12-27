#ifndef C360_SERVICES_STREAM_BRIDGE_H
#define C360_SERVICES_STREAM_BRIDGE_H

#include "core/config.h"

#include <string>

#ifdef _XBOX
#include <xtl.h>
#endif

namespace c360 {

static const int kStreamDefaultAudioUdpPort = 36002;
static const int kStreamDefaultVideoTcpPort = 36003;
static const int kStreamDefaultPadUdpPort   = 36012;
static const char* const kStreamConfigFilename = "stream_config.json";

static const u8 kStreamVideoCodecJpeg   = 1;
static const u8 kStreamVideoCodecRgb565 = 2;
static const u8 kStreamVideoCodecBmp    = 3;
static const u8 kStreamVideoCodecTiles  = 4;

struct StreamBridgeConfig {
    bool audio_enabled;
    bool video_enabled;
    bool audio_surround;      // true = 5.1 Surround Sound (6ch), false = Stereo (2ch)
    bool hdmi_audio_enabled;  // true = keep Xbox HDMI/TV/Optical audio ON alongside streaming (default), false = mute TV while streaming
    bool guide_home_branding; // Patch Xbox Guide "Xbox Home" -> "360Central Home"
    std::string target_ip;
    int audio_port;
    int video_port;
    int video_fps;            // 12, 15, 20, 24, or 30
    int video_width;          // 640, 800, 960, or 1280
    int video_height;         // 360, 448, 544, or 720

    StreamBridgeConfig()
        : audio_enabled(false),
          video_enabled(false),
          audio_surround(true),
          hdmi_audio_enabled(true),
          guide_home_branding(true),
          audio_port(kStreamDefaultAudioUdpPort),
          video_port(kStreamDefaultVideoTcpPort),
          video_fps(30),
          video_width(640),
          video_height(360) {}
};

// Shared persistence for Apps/360Central/stream_config.json (hot-reloaded by 360CentralPlugin.xex)
bool LoadStreamConfig(const std::string& dash_dir, StreamBridgeConfig& out_cfg);
bool SaveStreamConfig(const std::string& dash_dir, const StreamBridgeConfig& cfg);

// Checks whether the resident DashLaunch plugin (360CentralPlugin.xex) is present on disk
std::string FindResidentPluginPath(const std::string& dash_dir);
// Returns true if 360CentralPlugin.xex is currently loaded and resident in system memory
bool IsResidentPluginLoaded();
// Dynamically loads 360CentralPlugin.xex into system memory (survives game launches!) if not already loaded
bool EnsureResidentPluginLoaded(const std::string& dash_dir, std::string* out_status = NULL);

// Portable UTF-16LE/BE Guide HUD string patcher ("Xbox Home" -> "360Central Home" / "360 Home")
// Used directly on console boot and unit-tested on host.
int PatchUtf16GuideHomeBuffer(u8* buffer, size_t byte_len, bool big_endian_utf16);

// Patches loaded Xbox 360 Guide HUD module (hud.xex) in memory so pressing the Xbox Guide button
// displays "360Central Home" instead of stock "Xbox Home". Safe no-op on host builds.
int ApplyGuideHomeHudPatch();

// Live PC/Mac Bluetooth controller state received over LAN UDP (port 36012, magic "C360P1")
struct RemotePadState {
    u32 buttons;   // Standard Xbox 360 bitmask (DPAD, Start, Back, LB, RB, A, B, X, Y)
    u8  lt;
    u8  rt;
    int lx;        // -32768..32767
    int ly;        // -32768..32767
    bool active;

    RemotePadState() : buttons(0), lt(0), rt(0), lx(0), ly(0), active(false) {}
};

// Non-blocking UDP receiver allowing a Bluetooth controller paired to the Windows/macOS
// 360Central Desktop App to control the Xbox 360 dashboard over LAN.
class RemotePadReceiver {
public:
    RemotePadReceiver();
    ~RemotePadReceiver();

    bool Start(int udp_port = kStreamDefaultPadUdpPort);
    void Stop();
    bool IsListening() const { return sock_ >= 0; }
    bool IsControllerActive() const { return state_.active; }
    u32 PacketsReceived() const { return packets_rx_; }

    // Non-blocking per-frame poll (drains queued UDP packets; times out state after ~90 idle frames)
    RemotePadState Poll();

private:
    int sock_;
    int port_;
    u32 packets_rx_;
    int idle_frames_;
    RemotePadState state_;
};

// Console-side UDP Audio (C360A1) & TCP Video (C360V1) transmitter
class StreamBridgeClient {
public:
    StreamBridgeClient();
    ~StreamBridgeClient();

    void Configure(const StreamBridgeConfig& cfg);
    void CloseSockets();

    const StreamBridgeConfig& Config() const { return cfg_; }
    const std::string& LastError() const { return last_error_; }
    u32 AudioPacketsSent() const { return audio_seq_; }
    u32 VideoFramesSent() const;

    // Sends a single C360A1 UDP audio packet (16-bit signed little-endian stereo PCM)
    bool SendAudioPcmFrame(
        const short* pcm_s16le,
        u16 sample_frames,
        u32 sample_rate = 48000,
        u8 channels = 2,
        bool is_test_tone = false
    );

    // Transmits a clear rising 440Hz->659Hz->880Hz stereo chime to verify PC Bluetooth / OBS output
    bool SendTestToneBurst(int duration_ms = 420);

    // Transmits a crisp short UI feedback tone (0=nav tick, 1=confirm, 2=back) when dashboard audio is ON
    bool SendUiNavTone(int kind);

    // Notifies paired PC/OBS immediately when a game is selected so OBS shows a branded "Loading Game" screen
    bool SendGameLoadingNotice(const std::string& title_name);

    // Sends a single C360V1 TCP video frame (JPEG, RGB565, or BMP) synchronously
    bool SendVideoFrame(
        u8 codec,
        u16 width,
        u16 height,
        const u8* payload,
        u32 payload_bytes
    );

    // Non-blocking latest-frame enqueue (dispatches on a background thread on __XSDK__ so 60fps UI never stutters)
    void QueueVideoFrame(
        u8 codec,
        u16 width,
        u16 height,
        const u8* payload,
        u32 payload_bytes
    );

    // Sends a lightweight RGB565 test bar frame (or D3D9 frontbuffer capture on _XBOX)
    bool SendSyntheticRgb565Frame(u16 width, u16 height);

#ifdef _XBOX
    bool CaptureAndSendD3D9FrontBuffer(IDirect3DDevice9* device);
#endif

private:
    StreamBridgeConfig cfg_;
    int audio_sock_;
    int video_sock_;
#ifdef __XSDK__
    int xam_audio_handle_;
    struct AsyncVideoImpl;
    AsyncVideoImpl* async_video_;
#endif
    u32 audio_seq_;
    u32 video_frames_sent_;
    u64 video_next_retry_unix_;
    std::string last_error_;

    bool EnsureAudioSocket();
    bool EnsureVideoSocket();
};

} // namespace c360

#endif // C360_SERVICES_STREAM_BRIDGE_H
