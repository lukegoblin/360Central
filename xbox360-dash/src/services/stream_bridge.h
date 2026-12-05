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
static const char* const kStreamConfigFilename = "stream_config.json";

static const u8 kStreamVideoCodecJpeg   = 1;
static const u8 kStreamVideoCodecRgb565 = 2;
static const u8 kStreamVideoCodecBmp    = 3;

struct StreamBridgeConfig {
    bool audio_enabled;
    bool video_enabled;
    bool guide_home_branding; // Patch Xbox Guide "Xbox Home" -> "360Central Home"
    std::string target_ip;
    int audio_port;
    int video_port;
    int video_fps;            // 15, 20, or 30
    int video_width;          // 480 or 640
    int video_height;         // 270 or 360

    StreamBridgeConfig()
        : audio_enabled(false),
          video_enabled(false),
          guide_home_branding(true),
          audio_port(kStreamDefaultAudioUdpPort),
          video_port(kStreamDefaultVideoTcpPort),
          video_fps(15),
          video_width(640),
          video_height(360) {}
};

// Shared persistence for Apps/360Central/stream_config.json (hot-reloaded by 360CentralPlugin.xex)
bool LoadStreamConfig(const std::string& dash_dir, StreamBridgeConfig& out_cfg);
bool SaveStreamConfig(const std::string& dash_dir, const StreamBridgeConfig& cfg);

// Checks whether the resident DashLaunch plugin (360CentralPlugin.xex) is present on disk
std::string FindResidentPluginPath(const std::string& dash_dir);

// Portable UTF-16LE in-memory Guide HUD string patcher ("Xbox Home" -> "360Central Home" / "360Central")
// Used by 360CentralPlugin.xex on hud.xex memory and unit-tested directly on host.
int PatchUtf16GuideHomeBuffer(u8* buffer, size_t byte_len, bool big_endian_utf16);

// Console-side UDP Audio (C360A1) & TCP Video (C360V1) transmitter
class StreamBridgeClient {
public:
    StreamBridgeClient();
    ~StreamBridgeClient();

    void Configure(const StreamBridgeConfig& cfg);
    void CloseSockets();

    const StreamBridgeConfig& Config() const { return cfg_; }
    u32 AudioPacketsSent() const { return audio_seq_; }
    u32 VideoFramesSent() const { return video_frames_sent_; }

    // Sends a single C360A1 UDP audio packet (16-bit signed little-endian stereo PCM)
    bool SendAudioPcmFrame(
        const short* pcm_s16le,
        u16 sample_frames,
        u32 sample_rate = 48000,
        u8 channels = 2,
        bool is_test_tone = false
    );

    // Transmits a short 440Hz/660Hz stereo calibration chime to verify PC Bluetooth output
    bool SendTestToneBurst(int duration_ms = 240);

    // Sends a single C360V1 TCP video frame (JPEG, RGB565, or BMP)
    bool SendVideoFrame(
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
    u32 audio_seq_;
    u32 video_frames_sent_;

    bool EnsureAudioSocket();
    bool EnsureVideoSocket();
};

} // namespace c360

#endif // C360_SERVICES_STREAM_BRIDGE_H
