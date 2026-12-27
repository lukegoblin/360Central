#include "stream_bridge.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

#ifdef _XBOX
#include <xtl.h>
#include <winsockx.h>
typedef SOCKET c360_st_sock_t;
#define C360_ST_INVALID (-1)
#define C360_ST_CLOSE(s) closesocket(static_cast<SOCKET>(s))
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET c360_st_sock_t;
#define C360_ST_INVALID (-1)
#define C360_ST_CLOSE(s) closesocket(static_cast<SOCKET>(s))
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#if !defined(__XSDK__)
#include <netinet/tcp.h>
#endif
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#ifdef __XSDK__
#include <poll.h>
#include <pthread.h>
#include "xsdk/kernel.h"
#include "xsdk/net.h"
#include "xsdk/thread.h"
#endif
#define C360_ST_INVALID (-1)
#define C360_ST_CLOSE(s) close(s)
#endif

namespace c360 {

namespace {

static void WriteU16LE(u8* p, u16 v) {
    p[0] = static_cast<u8>(v & 0xFF);
    p[1] = static_cast<u8>((v >> 8) & 0xFF);
}

static void WriteU32LE(u8* p, u32 v) {
    p[0] = static_cast<u8>(v & 0xFF);
    p[1] = static_cast<u8>((v >> 8) & 0xFF);
    p[2] = static_cast<u8>((v >> 16) & 0xFF);
    p[3] = static_cast<u8>((v >> 24) & 0xFF);
}

static u16 ReadU16Auto(const u8* p, bool big_endian) {
    if (big_endian) {
        return static_cast<u16>((static_cast<u16>(p[0]) << 8) | static_cast<u16>(p[1]));
    }
    return static_cast<u16>(static_cast<u16>(p[0]) | (static_cast<u16>(p[1]) << 8));
}

static void WriteU16Auto(u8* p, u16 v, bool big_endian) {
    if (big_endian) {
        p[0] = static_cast<u8>((v >> 8) & 0xFF);
        p[1] = static_cast<u8>(v & 0xFF);
    } else {
        p[0] = static_cast<u8>(v & 0xFF);
        p[1] = static_cast<u8>((v >> 8) & 0xFF);
    }
}

static int PatchSingleUtf16Pattern(
    u8* buffer,
    size_t byte_len,
    const char* needle,
    const char* replacement,
    bool big_endian
) {
    size_t nlen = std::strlen(needle);
    size_t rlen = std::strlen(replacement);
    if (nlen == 0 || rlen > nlen || byte_len < (nlen + 1) * 2) return 0;

    int patched = 0;
    size_t limit = byte_len - (nlen * 2);
    for (size_t off = 0; off <= limit; off += 2) {
        bool match = true;
        for (size_t k = 0; k < nlen; ++k) {
            if (ReadU16Auto(buffer + off + k * 2, big_endian) != static_cast<u16>(static_cast<unsigned char>(needle[k]))) {
                match = false;
                break;
            }
        }
        if (!match) continue;
        // Write replacement and pad any remaining chars up to original length with NUL
        for (size_t k = 0; k < nlen; ++k) {
            u16 ch = (k < rlen) ? static_cast<u16>(static_cast<unsigned char>(replacement[k])) : 0;
            WriteU16Auto(buffer + off + k * 2, ch, big_endian);
        }
        ++patched;
        off += (nlen - 1) * 2;
    }
    return patched;
}

} // namespace

bool LoadStreamConfig(const std::string& dash_dir, StreamBridgeConfig& out_cfg) {
    out_cfg = StreamBridgeConfig();
    std::string path = JoinPath(dash_dir, kStreamConfigFilename);
    std::ifstream ifs(path.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ostringstream ss;
    ss << ifs.rdbuf();
    std::string text = ss.str();

    ExtractJsonBoolField(text, "audio_enabled", out_cfg.audio_enabled);
    ExtractJsonBoolField(text, "video_enabled", out_cfg.video_enabled);
    ExtractJsonBoolField(text, "audio_surround", out_cfg.audio_surround);
    ExtractJsonBoolField(text, "hdmi_audio_enabled", out_cfg.hdmi_audio_enabled);
    ExtractJsonBoolField(text, "guide_home_branding", out_cfg.guide_home_branding);
    ExtractJsonStringField(text, "target_ip", out_cfg.target_ip);
    ExtractJsonIntField(text, "audio_port", out_cfg.audio_port);
    ExtractJsonIntField(text, "video_port", out_cfg.video_port);
    ExtractJsonIntField(text, "video_fps", out_cfg.video_fps);
    ExtractJsonIntField(text, "video_width", out_cfg.video_width);
    ExtractJsonIntField(text, "video_height", out_cfg.video_height);

    if (out_cfg.audio_port <= 0) out_cfg.audio_port = kStreamDefaultAudioUdpPort;
    if (out_cfg.video_port <= 0) out_cfg.video_port = kStreamDefaultVideoTcpPort;
    if (out_cfg.video_fps < 5 || out_cfg.video_fps > 30) out_cfg.video_fps = 30;
    if (out_cfg.video_width < 320 || out_cfg.video_width > 1280) out_cfg.video_width = 640;
    if (out_cfg.video_height < 180 || out_cfg.video_height > 720) out_cfg.video_height = 360;
    return true;
}

bool SaveStreamConfig(const std::string& dash_dir, const StreamBridgeConfig& cfg) {
    EnsureDir(dash_dir);
    std::string path = JoinPath(dash_dir, kStreamConfigFilename);
    std::ostringstream out;
    out << "{\n";
    out << "  \"schema_version\": 1,\n";
    out << "  \"audio_enabled\": " << (cfg.audio_enabled ? "true" : "false") << ",\n";
    out << "  \"video_enabled\": " << (cfg.video_enabled ? "true" : "false") << ",\n";
    out << "  \"audio_surround\": " << (cfg.audio_surround ? "true" : "false") << ",\n";
    out << "  \"hdmi_audio_enabled\": " << (cfg.hdmi_audio_enabled ? "true" : "false") << ",\n";
    out << "  \"guide_home_branding\": " << (cfg.guide_home_branding ? "true" : "false") << ",\n";
    out << "  \"target_ip\": \"" << EscapeJsonString(cfg.target_ip) << "\",\n";
    out << "  \"audio_port\": " << (cfg.audio_port > 0 ? cfg.audio_port : kStreamDefaultAudioUdpPort) << ",\n";
    out << "  \"video_port\": " << (cfg.video_port > 0 ? cfg.video_port : kStreamDefaultVideoTcpPort) << ",\n";
    out << "  \"video_fps\": " << cfg.video_fps << ",\n";
    out << "  \"video_width\": " << cfg.video_width << ",\n";
    out << "  \"video_height\": " << cfg.video_height << "\n";
    out << "}\n";
    return AtomicWriteTextFile(path, out.str());
}

std::string FindResidentPluginPath(const std::string& dash_dir) {
    std::string cand = JoinPath(dash_dir, "360CentralPlugin.xex");
    if (FileExists(cand)) return cand;
    return "";
}

bool IsResidentPluginLoaded() {
#ifdef __XSDK__
    HANDLE h_mod = 0;
    if (XexGetModuleHandle("360CentralPlugin.xex", &h_mod) == 0 && h_mod != 0) return true;
    if (XexGetModuleHandle("c360plugin.xex", &h_mod) == 0 && h_mod != 0) return true;
    return false;
#else
    return false;
#endif
}

bool EnsureResidentPluginLoaded(const std::string& dash_dir, std::string* out_status) {
#ifdef __XSDK__
    if (IsResidentPluginLoaded()) {
        if (out_status) *out_status = "360CentralPlugin.xex already active in memory";
        return true;
    }
    std::string ppath = FindResidentPluginPath(dash_dir);
    if (ppath.empty()) {
        if (out_status) *out_status = "360CentralPlugin.xex not found in Apps/360Central";
        return false;
    }

    // Translate drive path (Usb0:/..., Hdd1:/...) to kernel NT device path with backslashes
    std::string kpath = ppath;
    for (size_t i = 0; i < kpath.size(); ++i) {
        if (kpath[i] == '/') kpath[i] = '\\';
    }
    std::string lo = ToLowerAscii(kpath);
    if (lo.compare(0, 5, "usb0:") == 0) {
        kpath = "\\Device\\Mass0" + kpath.substr(5);
    } else if (lo.compare(0, 5, "usb1:") == 0) {
        kpath = "\\Device\\Mass1" + kpath.substr(5);
    } else if (lo.compare(0, 5, "usb2:") == 0) {
        kpath = "\\Device\\Mass2" + kpath.substr(5);
    } else if (lo.compare(0, 5, "hdd1:") == 0) {
        kpath = "\\Device\\Harddisk0\\Partition1" + kpath.substr(5);
    } else if (lo.compare(0, 6, "intmu:") == 0) {
        kpath = "\\Device\\BuiltInMuSfc" + kpath.substr(6);
    }

    HANDLE krnl = 0;
    if (XexGetModuleHandle("xboxkrnl.exe", &krnl) != 0 || krnl == 0) {
        if (out_status) *out_status = "xboxkrnl.exe handle unavailable";
        return false;
    }
    void* proc = NULL;
    if (!NT_SUCCESS(XexGetProcedureAddress(krnl, 0x199u, &proc)) || proc == NULL) {
        if (out_status) *out_status = "XexLoadImage ordinal 0x199 unavailable";
        return false;
    }

    typedef NTSTATUS (*PFN_XexLoadImage)(const char* path, uint32_t flags, uint32_t min_ver, HANDLE* out_mod);
    PFN_XexLoadImage fn_load = reinterpret_cast<PFN_XexLoadImage>(proc);

    // Temporarily elevate current thread process-type byte (KTHREAD + 0x73) to 2 (system)
    // per xsdk docs/GUIDE.md ("Loading one from a title") so the DLL stays resident across titles!
    uint32_t kpcr = 0;
    __asm__ volatile("mr %0, 13" : "=r"(kpcr));
    uint8_t* proc_type_ptr = NULL;
    uint8_t saved_proc_type = 0;
    if (kpcr != 0 && MmIsAddressValid(reinterpret_cast<const void*>(static_cast<uintptr_t>(kpcr + 0x100u)))) {
        uint32_t kthread = *reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(kpcr + 0x100u));
        if (kthread != 0 && MmIsAddressValid(reinterpret_cast<const void*>(static_cast<uintptr_t>(kthread + 0x73u)))) {
            proc_type_ptr = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(kthread + 0x73u));
            saved_proc_type = *proc_type_ptr;
            *proc_type_ptr = 2u;
        }
    }

    HANDLE loaded_mod = 0;
    NTSTATUS st = fn_load(kpath.c_str(), 8u, 0u, &loaded_mod);

    if (proc_type_ptr != NULL) {
        *proc_type_ptr = saved_proc_type;
    }

    if (NT_SUCCESS(st) || IsResidentPluginLoaded()) {
        if (out_status) *out_status = "In-game audio & video plugin loaded into system memory!";
        return true;
    }
    char errbuf[96];
    C360_SNPRINTF(errbuf, sizeof(errbuf), "XexLoadImage returned 0x%08X (enable plugin2 in launch.ini)", static_cast<unsigned>(st));
    if (out_status) *out_status = errbuf;
    return false;
#else
    (void)dash_dir;
    if (out_status) *out_status = "Host build";
    return false;
#endif
}

int PatchUtf16GuideHomeBuffer(u8* buffer, size_t byte_len, bool big_endian_utf16) {
    if (!buffer || byte_len < 18) return 0;
    int total = 0;
    // Patch longer Guide HUD strings first so shorter substrings don't partially match them
    total += PatchSingleUtf16Pattern(buffer, byte_len, "Return to Xbox Home", "360Central Home", big_endian_utf16);
    total += PatchSingleUtf16Pattern(buffer, byte_len, "Exit to Xbox Home",   "360Central Home", big_endian_utf16);
    total += PatchSingleUtf16Pattern(buffer, byte_len, "Xbox 360 Dashboard",  "360Central Home", big_endian_utf16);
    // Exact 9-char slot "Xbox Home" -> fits "360Centrl" or if 6 extra NUL bytes follow, full "360Central Home"
    size_t nlen = 9; // "Xbox Home"
    size_t full_rlen = 15; // "360Central Home"
    if (byte_len >= nlen * 2) {
        size_t limit = byte_len - nlen * 2;
        for (size_t off = 0; off <= limit; off += 2) {
            const char* needle = "Xbox Home";
            bool match = true;
            for (size_t k = 0; k < nlen; ++k) {
                if (ReadU16Auto(buffer + off + k * 2, big_endian_utf16) != static_cast<u16>(static_cast<unsigned char>(needle[k]))) {
                    match = false;
                    break;
                }
            }
            if (!match) continue;
            // Check if trailing buffer padding allows full 15-char "360Central Home" + NUL
            bool room_for_full = false;
            if (off + (full_rlen + 1) * 2 <= byte_len) {
                room_for_full = true;
                for (size_t k = nlen; k <= full_rlen; ++k) {
                    if (ReadU16Auto(buffer + off + k * 2, big_endian_utf16) != 0) {
                        room_for_full = false;
                        break;
                    }
                }
            }
            const char* repl = room_for_full ? "360Central Home" : "360 Home";
            size_t rlen = std::strlen(repl);
            size_t clear_to = room_for_full ? full_rlen : nlen;
            for (size_t k = 0; k < clear_to; ++k) {
                u16 ch = (k < rlen) ? static_cast<u16>(static_cast<unsigned char>(repl[k])) : 0;
                WriteU16Auto(buffer + off + k * 2, ch, big_endian_utf16);
            }
            ++total;
            off += (clear_to - 1) * 2;
        }
    }
    return total;
}

int ApplyGuideHomeHudPatch() {
#ifdef __XSDK__
    int total = 0;
    static const char* kHudMods[2] = { "hud.xex", "huduiskin.xex" };
    for (int m = 0; m < 2; ++m) {
        HANDLE h_mod = 0;
        if (XexGetModuleHandle(kHudMods[m], &h_mod) != 0 || h_mod == 0) continue;

        // First try scanning the module's embedded XUI resource section(s)
        static const char* kSections[3] = { "hud.xex", "shrdres", ".rdata" };
        for (int s = 0; s < 3; ++s) {
            const void* sec_data = NULL;
            uint32_t sec_size = 0;
            if (NT_SUCCESS(XexGetModuleSection(h_mod, kSections[s], &sec_data, &sec_size)) &&
                sec_data != NULL && sec_size >= 32u && sec_size <= 8u * 1024u * 1024u) {
                u8* writable = const_cast<u8*>(reinterpret_cast<const u8*>(sec_data));
                total += PatchUtf16GuideHomeBuffer(writable, static_cast<size_t>(sec_size), true);
                total += PatchUtf16GuideHomeBuffer(writable, static_cast<size_t>(sec_size), false);
            }
        }

        // Also scan the loaded module image range from LDR_DATA_TABLE_ENTRY
        LDR_DATA_TABLE_ENTRY* ldr = reinterpret_cast<LDR_DATA_TABLE_ENTRY*>(static_cast<uintptr_t>(h_mod));
        if (ldr && ldr->image_base >= 0x80000000u &&
            ldr->image_size >= 4096u && ldr->image_size <= 16u * 1024u * 1024u) {
            u8* base = reinterpret_cast<u8*>(static_cast<uintptr_t>(ldr->image_base));
            size_t len = static_cast<size_t>(ldr->image_size);
            total += PatchUtf16GuideHomeBuffer(base, len, true);
            total += PatchUtf16GuideHomeBuffer(base, len, false);
        }
    }
    return total;
#else
    return 0;
#endif
}

// ============ RemotePadReceiver (PC/Mac Bluetooth Controller UDP Bridge) ============

RemotePadReceiver::RemotePadReceiver()
    : sock_(C360_ST_INVALID),
      port_(kStreamDefaultPadUdpPort),
      packets_rx_(0),
      idle_frames_(999) {}

RemotePadReceiver::~RemotePadReceiver() {
    Stop();
}

bool RemotePadReceiver::Start(int udp_port) {
    Stop();
    port_ = udp_port > 0 ? udp_port : kStreamDefaultPadUdpPort;

    int s = static_cast<int>(socket(AF_INET, SOCK_DGRAM, 0));
#ifdef __XSDK__
    if (s == C360_ST_INVALID) {
        EnsureXsdkInsecureSocketsReady(false);
        s = static_cast<int>(socket(AF_INET, SOCK_DGRAM, 0));
    }
#endif
    if (s == C360_ST_INVALID) return false;

    int reuse = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    struct sockaddr_in bind_addr;
    std::memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = htons(static_cast<unsigned short>(port_));
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, reinterpret_cast<struct sockaddr*>(&bind_addr), sizeof(bind_addr)) != 0) {
        C360_ST_CLOSE(s);
        return false;
    }

#if defined(_XBOX) || defined(_WIN32)
    u_long nb = 1;
    ioctlsocket(static_cast<SOCKET>(s), FIONBIO, &nb);
#else
    int fl = fcntl(s, F_GETFL, 0);
    if (fl >= 0) fcntl(s, F_SETFL, fl | O_NONBLOCK);
#endif

    sock_ = s;
    idle_frames_ = 999;
    state_ = RemotePadState();
    return true;
}

void RemotePadReceiver::Stop() {
    if (sock_ != C360_ST_INVALID) {
        C360_ST_CLOSE(sock_);
        sock_ = C360_ST_INVALID;
    }
    state_ = RemotePadState();
    idle_frames_ = 999;
}

RemotePadState RemotePadReceiver::Poll() {
    if (sock_ == C360_ST_INVALID) {
        state_.active = false;
        return state_;
    }

    bool got_any = false;
    u8 buf[64];
    for (int iter = 0; iter < 16; ++iter) {
        int n = static_cast<int>(recvfrom(sock_, reinterpret_cast<char*>(buf), sizeof(buf), 0, NULL, NULL));
        if (n < 20) break;
        if (std::memcmp(buf, "C360P1", 6) != 0) continue;

        u16 flags = ReadLE16(&buf[6]);
        state_.buttons = ReadLE32(&buf[8]);
        state_.lt = buf[12];
        state_.rt = buf[13];
        u16 ulx = ReadLE16(&buf[14]);
        u16 uly = ReadLE16(&buf[16]);
        state_.lx = static_cast<int>(static_cast<short>(ulx));
        state_.ly = static_cast<int>(static_cast<short>(uly));
        state_.active = ((flags & 0x0001u) != 0);
        ++packets_rx_;
        got_any = true;
    }

    if (got_any) {
        idle_frames_ = 0;
    } else {
        ++idle_frames_;
        if (idle_frames_ > 90) {
            state_ = RemotePadState();
        }
    }
    return state_;
}

#ifdef __XSDK__
static bool SendVideoFrameIsolated(
    int& sock,
    u64& next_retry_unix,
    const std::string& target_ip,
    int video_port,
    u8 codec,
    u16 width,
    u16 height,
    const u8* payload,
    u32 payload_bytes
) {
    if (target_ip.empty() || !payload || payload_bytes == 0 || payload_bytes > 2 * 1024 * 1024) {
        return false;
    }
    if (sock == C360_ST_INVALID) {
        u64 now_u = CurrentUnixTimestamp();
        if (next_retry_unix != 0 && now_u < next_retry_unix) return false;

        int s = static_cast<int>(socket(AF_INET, SOCK_STREAM, 0));
        if (s == C360_ST_INVALID) {
            EnsureXsdkInsecureSocketsReady(false);
            s = static_cast<int>(socket(AF_INET, SOCK_STREAM, 0));
        }
        if (s == C360_ST_INVALID) {
            next_retry_unix = now_u + 3ULL;
            return false;
        }
        struct timeval tv;
        tv.tv_sec = 1;
        tv.tv_usec = 200000;
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        struct sockaddr_in dst;
        std::memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_port = htons(static_cast<unsigned short>(video_port > 0 ? video_port : kStreamDefaultVideoTcpPort));
        if (inet_pton(AF_INET, target_ip.c_str(), &dst.sin_addr) != 1) {
            C360_ST_CLOSE(s);
            next_retry_unix = now_u + 3ULL;
            return false;
        }
        int orig_fl = fcntl(s, F_GETFL, 0);
        if (orig_fl < 0) orig_fl = 0;
        fcntl(s, F_SETFL, orig_fl | O_NONBLOCK);
        int crc = connect(s, reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst));
        bool ok_conn = (crc == 0);
        if (!ok_conn && (errno == EINPROGRESS || errno == EWOULDBLOCK)) {
            struct pollfd pfd;
            pfd.fd = s;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            if (poll(&pfd, 1, 350) > 0 && (pfd.revents & POLLOUT)) {
                int so_err = 0;
                socklen_t elen = sizeof(so_err);
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, &so_err, &elen) == 0 && so_err == 0) {
                    ok_conn = true;
                }
            }
        }
        if (!ok_conn) {
            C360_ST_CLOSE(s);
            next_retry_unix = now_u + 3ULL;
            return false;
        }
        fcntl(s, F_SETFL, orig_fl & ~O_NONBLOCK);
        int nodelay = 1;
        setsockopt(s, IPPROTO_TCP, 1, &nodelay, sizeof(nodelay));
        sock = s;
        next_retry_unix = 0;
    }

    // Coalesce 16-byte C360V1 header + first chunk into one send() to avoid Nagle/delayed-ACK stalls
    u32 first_len = (payload_bytes > 32752u) ? 32752u : payload_bytes;
    std::vector<u8> head_pkt(16u + first_len);
    std::memcpy(&head_pkt[0], "C360V1", 6);
    head_pkt[6] = codec;
    head_pkt[7] = 0;
    WriteU16LE(&head_pkt[8], width);
    WriteU16LE(&head_pkt[10], height);
    WriteU32LE(&head_pkt[12], payload_bytes);
    std::memcpy(&head_pkt[16], payload, first_len);

    u32 h_sent = 0;
    while (h_sent < static_cast<u32>(head_pkt.size())) {
        int n = send(sock, reinterpret_cast<const char*>(&head_pkt[h_sent]),
                     static_cast<int>(head_pkt.size() - h_sent), 0);
        if (n <= 0) {
            C360_ST_CLOSE(sock);
            sock = C360_ST_INVALID;
            return false;
        }
        h_sent += static_cast<u32>(n);
    }
    u32 offset = first_len;
    while (offset < payload_bytes) {
        u32 remain = payload_bytes - offset;
        int chunk = (remain > 32768) ? 32768 : static_cast<int>(remain);
        int n = send(sock, reinterpret_cast<const char*>(payload + offset), chunk, 0);
        if (n <= 0) {
            C360_ST_CLOSE(sock);
            sock = C360_ST_INVALID;
            return false;
        }
        offset += static_cast<u32>(n);
    }
    return true;
}

struct StreamBridgeClient::AsyncVideoImpl {
    pthread_mutex_t lock;
    pthread_t thread_handle;
    bool has_thread;
    volatile bool stop_requested;
    bool has_frame;
    u8 codec;
    u16 width;
    u16 height;
    std::vector<u8> payload;
    std::string target_ip;
    int video_port;
    volatile u32 frames_sent;

    AsyncVideoImpl()
        : has_thread(false),
          stop_requested(false),
          has_frame(false),
          codec(0),
          width(0),
          height(0),
          video_port(kStreamDefaultVideoTcpPort),
          frames_sent(0) {
        pthread_mutex_init(&lock, NULL);
    }

    ~AsyncVideoImpl() {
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
                xsdk_thread_place(th, 5);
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
        pthread_mutex_lock(&lock);
        has_frame = false;
        payload.clear();
        pthread_mutex_unlock(&lock);
    }

    static void* ThreadProc(void* param) {
        AsyncVideoImpl* self = reinterpret_cast<AsyncVideoImpl*>(param);
        std::vector<u8> local_buf;
        int sock = C360_ST_INVALID;
        u64 next_retry = 0;
        std::string cur_ip;
        int cur_port = 0;

        while (!self->stop_requested) {
            u8 c = 0;
            u16 w = 0, h = 0;
            std::string ip_snap;
            int port_snap = kStreamDefaultVideoTcpPort;
            bool got = false;
            pthread_mutex_lock(&self->lock);
            if (self->has_frame) {
                c = self->codec;
                w = self->width;
                h = self->height;
                ip_snap = self->target_ip;
                port_snap = self->video_port;
                local_buf.swap(self->payload);
                self->has_frame = false;
                got = true;
            }
            pthread_mutex_unlock(&self->lock);

            if (!got) {
                xsdk_thread_sleep(10);
                continue;
            }
            if (ip_snap != cur_ip || port_snap != cur_port) {
                if (sock != C360_ST_INVALID) {
                    C360_ST_CLOSE(sock);
                    sock = C360_ST_INVALID;
                }
                cur_ip = ip_snap;
                cur_port = port_snap;
                next_retry = 0;
            }
            if (!local_buf.empty() && !cur_ip.empty()) {
                if (SendVideoFrameIsolated(sock, next_retry, cur_ip, cur_port, c, w, h,
                                           &local_buf[0], static_cast<u32>(local_buf.size()))) {
                    ++self->frames_sent;
                }
            }
        }
        if (sock != C360_ST_INVALID) {
            C360_ST_CLOSE(sock);
        }
        return NULL;
    }
};
#endif

StreamBridgeClient::StreamBridgeClient()
    : audio_sock_(C360_ST_INVALID),
      video_sock_(C360_ST_INVALID),
#ifdef __XSDK__
      xam_audio_handle_(-1),
      async_video_(NULL),
#endif
      audio_seq_(0),
      video_frames_sent_(0),
      video_next_retry_unix_(0) {}

StreamBridgeClient::~StreamBridgeClient() {
#ifdef __XSDK__
    if (async_video_) {
        delete async_video_;
        async_video_ = NULL;
    }
#endif
    CloseSockets();
}

void StreamBridgeClient::Configure(const StreamBridgeConfig& cfg) {
    bool target_changed = (cfg.target_ip != cfg_.target_ip ||
                           cfg.audio_port != cfg_.audio_port ||
                           cfg.video_port != cfg_.video_port);
    cfg_ = cfg;
    if (target_changed) {
        video_next_retry_unix_ = 0;
        CloseSockets();
    }
}

u32 StreamBridgeClient::VideoFramesSent() const {
    u32 total = video_frames_sent_;
#ifdef __XSDK__
    if (async_video_) total += async_video_->frames_sent;
#endif
    return total;
}

void StreamBridgeClient::CloseSockets() {
#ifdef __XSDK__
    if (async_video_) {
        video_frames_sent_ += async_video_->frames_sent;
        delete async_video_;
        async_video_ = NULL;
    }
#endif
    if (audio_sock_ != C360_ST_INVALID) {
        C360_ST_CLOSE(audio_sock_);
        audio_sock_ = C360_ST_INVALID;
    }
#ifdef __XSDK__
    if (xam_audio_handle_ != -1) {
        (void)NetDll_closesocket(XNCALLER_TITLE, static_cast<int32_t>(xam_audio_handle_));
        xam_audio_handle_ = -1;
    }
#endif
    if (video_sock_ != C360_ST_INVALID) {
        C360_ST_CLOSE(video_sock_);
        video_sock_ = C360_ST_INVALID;
    }
}

bool StreamBridgeClient::EnsureAudioSocket() {
    if (cfg_.target_ip.empty()) {
        last_error_ = "Target PC/Mac IP is empty";
        return false;
    }
    if (audio_sock_ != C360_ST_INVALID) return true;
#ifdef __XSDK__
    if (xam_audio_handle_ != -1) return true;
    int s = static_cast<int>(socket(AF_INET, SOCK_DGRAM, 0));
    if (s == C360_ST_INVALID) {
        EnsureXsdkInsecureSocketsReady(false);
        s = static_cast<int>(socket(AF_INET, SOCK_DGRAM, 0));
    }
    if (s != C360_ST_INVALID) {
        audio_sock_ = s;
        last_error_.clear();
        return true;
    }
    // Direct XAM NetDll fallback if xsdk's one-time socket wrapper cached a boot-time error
    int32_t xh = NetDll_socket(XNCALLER_TITLE, AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (xh == -1) {
        xh = NetDll_socket(XNCALLER_TITLE, AF_INET, SOCK_DGRAM, 0);
    }
    if (xh != -1) {
        uint32_t on = 1;
        (void)NetDll_setsockopt(XNCALLER_TITLE, xh, SOL_SOCKET, 0x5801, &on, sizeof(on));
        xam_audio_handle_ = static_cast<int>(xh);
        last_error_.clear();
        return true;
    }
    char ebuf[128];
    int err_no = errno;
    int wsa_err = static_cast<int>(NetDll_WSAGetLastError());
    C360_SNPRINTF(ebuf, sizeof(ebuf), "UDP socket failed (errno=%d wsa=%d — check Ethernet/Wi-Fi)", err_no, wsa_err);
    last_error_ = ebuf;
    return false;
#else
    int s = static_cast<int>(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    if (s == C360_ST_INVALID) {
        last_error_ = "UDP socket creation failed (check Ethernet/Wi-Fi)";
        return false;
    }
    struct sockaddr_in local_addr;
    std::memset(&local_addr, 0, sizeof(local_addr));
    local_addr.sin_family = AF_INET;
    local_addr.sin_port = 0;
    local_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind(s, reinterpret_cast<struct sockaddr*>(&local_addr), sizeof(local_addr));
    audio_sock_ = s;
    last_error_.clear();
    return true;
#endif
}

bool StreamBridgeClient::EnsureVideoSocket() {
    if (cfg_.target_ip.empty()) {
        last_error_ = "Target PC/Mac IP is empty";
        return false;
    }
    if (video_sock_ != C360_ST_INVALID) return true;
    u64 now_u = CurrentUnixTimestamp();
    if (video_next_retry_unix_ != 0 && now_u < video_next_retry_unix_) {
        return false;
    }

    int s = static_cast<int>(socket(AF_INET, SOCK_STREAM, 0));
#ifdef __XSDK__
    if (s == C360_ST_INVALID) {
        EnsureXsdkInsecureSocketsReady(false);
        s = static_cast<int>(socket(AF_INET, SOCK_STREAM, 0));
    }
#endif
    if (s == C360_ST_INVALID) {
        video_next_retry_unix_ = now_u + 3ULL;
        last_error_ = "TCP socket creation failed (check Ethernet/Wi-Fi)";
        return false;
    }

#if defined(_XBOX) || defined(_WIN32)
    DWORD tv = 1200;
    setsockopt(static_cast<SOCKET>(s), SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    struct timeval tv;
    tv.tv_sec = 1;
    tv.tv_usec = 200000;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif

    struct sockaddr_in dst;
    std::memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(static_cast<unsigned short>(cfg_.video_port > 0 ? cfg_.video_port : kStreamDefaultVideoTcpPort));
#ifdef __XSDK__
    if (inet_pton(AF_INET, cfg_.target_ip.c_str(), &dst.sin_addr) != 1) {
        last_error_ = "Invalid PC IPv4 address: " + cfg_.target_ip;
        C360_ST_CLOSE(s);
        video_next_retry_unix_ = now_u + 3ULL;
        return false;
    }
    // Non-blocking connect with short 350ms timeout so unreachable PC never stalls streaming
    int orig_fl = fcntl(s, F_GETFL, 0);
    if (orig_fl < 0) orig_fl = 0;
    fcntl(s, F_SETFL, orig_fl | O_NONBLOCK);
    int crc = connect(s, reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst));
    bool ok_conn = (crc == 0);
    if (!ok_conn && (errno == EINPROGRESS || errno == EWOULDBLOCK)) {
        struct pollfd pfd;
        pfd.fd = s;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        if (poll(&pfd, 1, 350) > 0 && (pfd.revents & POLLOUT)) {
            int so_err = 0;
            socklen_t elen = sizeof(so_err);
            if (getsockopt(s, SOL_SOCKET, SO_ERROR, &so_err, &elen) == 0 && so_err == 0) {
                ok_conn = true;
            }
        }
    }
    if (!ok_conn) {
        last_error_ = "Cannot reach PC video receiver at " + cfg_.target_ip + " (open Stream & Link on PC)";
        C360_ST_CLOSE(s);
        video_next_retry_unix_ = now_u + 3ULL;
        return false;
    }
    fcntl(s, F_SETFL, orig_fl & ~O_NONBLOCK);
    {
        int nodelay = 1;
        setsockopt(s, IPPROTO_TCP, 1, &nodelay, sizeof(nodelay));
    }
#else
    unsigned long ip = inet_addr(cfg_.target_ip.c_str());
    if (ip == INADDR_NONE) {
        last_error_ = "Invalid PC IPv4 address: " + cfg_.target_ip;
        C360_ST_CLOSE(s);
        video_next_retry_unix_ = now_u + 3ULL;
        return false;
    }
    dst.sin_addr.s_addr = ip;
    if (connect(s, reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst)) != 0) {
        last_error_ = "Cannot reach PC video receiver at " + cfg_.target_ip + " (enable Video Stream on PC)";
        C360_ST_CLOSE(s);
        video_next_retry_unix_ = now_u + 3ULL;
        return false;
    }
#ifdef TCP_NODELAY
    {
        int nodelay = 1;
#if defined(_XBOX) || defined(_WIN32)
        setsockopt(static_cast<SOCKET>(s), IPPROTO_TCP, TCP_NODELAY,
                   reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
#else
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
#endif
    }
#endif
#endif
    video_sock_ = s;
    video_next_retry_unix_ = 0;
    last_error_.clear();
    return true;
}

bool StreamBridgeClient::SendAudioPcmFrame(
    const short* pcm_s16le,
    u16 sample_frames,
    u32 sample_rate,
    u8 channels,
    bool is_test_tone
) {
    if (!pcm_s16le || sample_frames == 0 || (channels != 1 && channels != 2 && channels != 6)) return false;
    if (!EnsureAudioSocket()) return false;

    size_t pcm_bytes = static_cast<size_t>(sample_frames) * static_cast<size_t>(channels) * 2;
    if (pcm_bytes > 4096) pcm_bytes = 4096;

    std::vector<u8> pkt(16 + pcm_bytes);
    std::memcpy(&pkt[0], "C360A1", 6);
    u16 flags = (is_test_tone ? 1u : 0u) | (channels == 6 ? 2u : 0u);
    WriteU16LE(&pkt[6], flags);
    WriteU32LE(&pkt[8], ++audio_seq_);
    WriteU16LE(&pkt[12], static_cast<u16>(sample_rate / 10));
    pkt[14] = channels;
    pkt[15] = 16;

    // Pack samples explicitly as little-endian s16le (critical on big-endian PowerPC Xbox 360!)
    const size_t total_samples = pcm_bytes / 2;
    for (size_t i = 0; i < total_samples; ++i) {
        u16 u = static_cast<u16>(pcm_s16le[i]);
        pkt[16 + i * 2]     = static_cast<u8>(u & 0xFF);
        pkt[16 + i * 2 + 1] = static_cast<u8>((u >> 8) & 0xFF);
    }

    struct sockaddr_in dst;
    std::memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(static_cast<unsigned short>(cfg_.audio_port > 0 ? cfg_.audio_port : kStreamDefaultAudioUdpPort));
#ifdef __XSDK__
    if (inet_pton(AF_INET, cfg_.target_ip.c_str(), &dst.sin_addr) != 1) {
        last_error_ = "Invalid PC IPv4 address: " + cfg_.target_ip;
        return false;
    }
#else
    unsigned long ip = inet_addr(cfg_.target_ip.c_str());
    if (ip == INADDR_NONE) {
        last_error_ = "Invalid PC IPv4 address: " + cfg_.target_ip;
        return false;
    }
    dst.sin_addr.s_addr = ip;
#endif

    int sent = -1;
#ifdef __XSDK__
    if (audio_sock_ != C360_ST_INVALID) {
        sent = static_cast<int>(sendto(
            audio_sock_,
            reinterpret_cast<const char*>(&pkt[0]),
            static_cast<int>(pkt.size()),
            0,
            reinterpret_cast<struct sockaddr*>(&dst),
            sizeof(dst)
        ));
    } else if (xam_audio_handle_ != -1) {
        sent = static_cast<int>(NetDll_sendto(
            XNCALLER_TITLE,
            static_cast<int32_t>(xam_audio_handle_),
            &pkt[0],
            static_cast<int32_t>(pkt.size()),
            0,
            &dst,
            static_cast<int32_t>(sizeof(dst))
        ));
    }
    if (sent != static_cast<int>(pkt.size())) {
        // Reopen socket once in case network interface cycled (DHCP/Ethernet reconnect)
        if (audio_sock_ != C360_ST_INVALID) {
            C360_ST_CLOSE(audio_sock_);
            audio_sock_ = C360_ST_INVALID;
        }
        if (xam_audio_handle_ != -1) {
            (void)NetDll_closesocket(XNCALLER_TITLE, static_cast<int32_t>(xam_audio_handle_));
            xam_audio_handle_ = -1;
        }
        if (EnsureAudioSocket()) {
            if (audio_sock_ != C360_ST_INVALID) {
                sent = static_cast<int>(sendto(
                    audio_sock_,
                    reinterpret_cast<const char*>(&pkt[0]),
                    static_cast<int>(pkt.size()),
                    0,
                    reinterpret_cast<struct sockaddr*>(&dst),
                    sizeof(dst)
                ));
            } else if (xam_audio_handle_ != -1) {
                sent = static_cast<int>(NetDll_sendto(
                    XNCALLER_TITLE,
                    static_cast<int32_t>(xam_audio_handle_),
                    &pkt[0],
                    static_cast<int32_t>(pkt.size()),
                    0,
                    &dst,
                    static_cast<int32_t>(sizeof(dst))
                ));
            }
        }
    }
#else
    sent = static_cast<int>(sendto(
        audio_sock_,
        reinterpret_cast<const char*>(&pkt[0]),
        static_cast<int>(pkt.size()),
        0,
        reinterpret_cast<struct sockaddr*>(&dst),
        sizeof(dst)
    ));
    if (sent != static_cast<int>(pkt.size())) {
        C360_ST_CLOSE(audio_sock_);
        audio_sock_ = C360_ST_INVALID;
        if (EnsureAudioSocket()) {
            sent = static_cast<int>(sendto(
                audio_sock_,
                reinterpret_cast<const char*>(&pkt[0]),
                static_cast<int>(pkt.size()),
                0,
                reinterpret_cast<struct sockaddr*>(&dst),
                sizeof(dst)
            ));
        }
    }
#endif
    if (sent != static_cast<int>(pkt.size())) {
        last_error_ = "UDP send failed to " + cfg_.target_ip + " (check Ethernet/Wi-Fi & firewall)";
        return false;
    }
    last_error_.clear();
    return true;
}

bool StreamBridgeClient::SendTestToneBurst(int duration_ms) {
    if (cfg_.target_ip.empty()) {
        last_error_ = "Target PC/Mac IP is empty";
        return false;
    }
    if (duration_ms < 80) duration_ms = 80;
    if (duration_ms > 1500) duration_ms = 1500;

    const u32 sr = 48000;
    const u8 ch = cfg_.audio_surround ? 6 : 2;
    const u16 chunk_frames = cfg_.audio_surround ? 64 : 128;
    const int total_frames = (static_cast<int>(sr) * duration_ms) / 1000;
    std::vector<short> buf(static_cast<size_t>(chunk_frames) * static_cast<size_t>(ch));

    const double pi2 = 6.283185307179586;
    int sent_ok = 0;
    for (int base = 0; base < total_frames; base += chunk_frames) {
        for (u16 i = 0; i < chunk_frames; ++i) {
            int idx = base + static_cast<int>(i);
            double t = static_cast<double>(idx) / static_cast<double>(sr);
            double frac = static_cast<double>(idx) / static_cast<double>(total_frames);
            double env = 1.0;
            if (idx < 600) env = static_cast<double>(idx) / 600.0;
            if (idx > total_frames - 1800) env = static_cast<double>(total_frames - idx) / 1800.0;
            if (env < 0.0) env = 0.0;

            if (ch == 6) {
                // 5.1 Surround test sweep: FL -> FC -> FR -> BR -> BL + subtle 90Hz LFE warmth
                double tone = std::sin(pi2 * (frac < 0.5 ? 440.0 : 659.25) * t) * 11000.0 * env;
                double lfe  = std::sin(pi2 * 90.0 * t) * 5200.0 * env;
                double fl = (frac < 0.35) ? tone : (tone * 0.25);
                double fc = (frac >= 0.18 && frac < 0.55) ? tone : (tone * 0.15);
                double fr = (frac >= 0.35 && frac < 0.72) ? tone : (tone * 0.25);
                double br = (frac >= 0.55 && frac < 0.88) ? tone : (tone * 0.15);
                double bl = (frac >= 0.70) ? tone : (tone * 0.15);
                buf[i * 6 + 0] = static_cast<short>(fl);
                buf[i * 6 + 1] = static_cast<short>(fr);
                buf[i * 6 + 2] = static_cast<short>(fc);
                buf[i * 6 + 3] = static_cast<short>(lfe);
                buf[i * 6 + 4] = static_cast<short>(bl);
                buf[i * 6 + 5] = static_cast<short>(br);
            } else {
                // Pleasant two-step stereo chime (A4/E5 -> E5/A5) unmistakable on headphones & OBS
                double f_left  = (frac < 0.45) ? 440.0 : 659.25;
                double f_right = (frac < 0.45) ? 659.25 : 880.0;
                double left  = std::sin(pi2 * f_left  * t) * 11000.0 * env;
                double right = std::sin(pi2 * f_right * t) * 11000.0 * env;
                buf[i * 2]     = static_cast<short>(left);
                buf[i * 2 + 1] = static_cast<short>(right);
            }
        }
        if (SendAudioPcmFrame(&buf[0], chunk_frames, sr, ch, true)) {
            ++sent_ok;
        }
        // Pace smoothly so the chime plays cleanly over Bluetooth/5.1 without bursting
        int sleep_ms = (ch == 6) ? 1 : 2;
#if defined(_XBOX) || defined(_WIN32)
        Sleep(static_cast<DWORD>(sleep_ms));
#elif defined(__XSDK__)
        xsdk_thread_sleep(static_cast<uint32_t>(sleep_ms));
#else
        usleep(static_cast<useconds_t>(sleep_ms * 1000));
#endif
    }
    return sent_ok > 0;
}

bool StreamBridgeClient::SendUiNavTone(int kind) {
    if (!cfg_.audio_enabled || cfg_.target_ip.empty()) return false;
    const u32 sr = 48000;
    const u16 frames = (kind == 1) ? 512 : 256; // ~10.6ms confirm, ~5.3ms nav tick
    std::vector<short> buf(static_cast<size_t>(frames) * 2u);
    const double pi2 = 6.283185307179586;
    double freq = (kind == 1) ? 784.0 : (kind == 2 ? 330.0 : 523.25);
    double amp  = (kind == 0) ? 4200.0 : 6200.0;
    for (u16 i = 0; i < frames; ++i) {
        double t = static_cast<double>(i) / static_cast<double>(sr);
        double env = 1.0 - (static_cast<double>(i) / static_cast<double>(frames));
        double s = std::sin(pi2 * freq * t) * amp * env;
        short v = static_cast<short>(s);
        buf[i * 2]     = v;
        buf[i * 2 + 1] = v;
    }
    return SendAudioPcmFrame(&buf[0], frames, sr, 2, false);
}

bool StreamBridgeClient::SendGameLoadingNotice(const std::string& title_name) {
    if ((!cfg_.video_enabled && !cfg_.audio_enabled) || cfg_.target_ip.empty()) return false;
    if (!EnsureAudioSocket()) return false;

    std::string clean = title_name;
    if (clean.size() > 96) clean.resize(96);

    u8 pkt[10 + 96];
    std::memcpy(pkt, "C360L1", 6);
    WriteU16LE(&pkt[6], static_cast<u16>(0x0001u)); // flag bit 0 = loading game
    WriteU16LE(&pkt[8], static_cast<u16>(clean.size()));
    if (!clean.empty()) {
        std::memcpy(&pkt[10], clean.data(), clean.size());
    }
    const int pkt_len = static_cast<int>(10 + clean.size());

    struct sockaddr_in dst;
    std::memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(static_cast<unsigned short>(cfg_.audio_port > 0 ? cfg_.audio_port : kStreamDefaultAudioUdpPort));
#ifdef __XSDK__
    if (inet_pton(AF_INET, cfg_.target_ip.c_str(), &dst.sin_addr) != 1) return false;
    int sent = -1;
    if (audio_sock_ != C360_ST_INVALID) {
        sent = static_cast<int>(sendto(
            audio_sock_, reinterpret_cast<const char*>(pkt), pkt_len, 0,
            reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst)
        ));
    } else if (xam_audio_handle_ != -1) {
        sent = static_cast<int>(NetDll_sendto(
            XNCALLER_TITLE, static_cast<int32_t>(xam_audio_handle_), pkt, pkt_len, 0,
            &dst, static_cast<int32_t>(sizeof(dst))
        ));
    }
    return sent == pkt_len;
#else
    unsigned long ip = inet_addr(cfg_.target_ip.c_str());
    if (ip == INADDR_NONE) return false;
    dst.sin_addr.s_addr = ip;
    int sent = static_cast<int>(sendto(
        audio_sock_, reinterpret_cast<const char*>(pkt), pkt_len, 0,
        reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst)
    ));
    return sent == pkt_len;
#endif
}

bool StreamBridgeClient::SendVideoFrame(
    u8 codec,
    u16 width,
    u16 height,
    const u8* payload,
    u32 payload_bytes
) {
    if (!payload || payload_bytes == 0 || payload_bytes > 2 * 1024 * 1024) return false;
    if (!EnsureVideoSocket()) return false;

    // Coalesce 16-byte C360V1 header + first chunk into one TCP send
    u32 first_len = (payload_bytes > 32752u) ? 32752u : payload_bytes;
    std::vector<u8> head_pkt(16u + first_len);
    std::memcpy(&head_pkt[0], "C360V1", 6);
    head_pkt[6] = codec;
    head_pkt[7] = 0;
    WriteU16LE(&head_pkt[8], width);
    WriteU16LE(&head_pkt[10], height);
    WriteU32LE(&head_pkt[12], payload_bytes);
    std::memcpy(&head_pkt[16], payload, first_len);

    u32 h_sent = 0;
    while (h_sent < static_cast<u32>(head_pkt.size())) {
        int n = send(video_sock_, reinterpret_cast<const char*>(&head_pkt[h_sent]),
                     static_cast<int>(head_pkt.size() - h_sent), 0);
        if (n <= 0) {
            C360_ST_CLOSE(video_sock_);
            video_sock_ = C360_ST_INVALID;
            return false;
        }
        h_sent += static_cast<u32>(n);
    }

    u32 offset = first_len;
    while (offset < payload_bytes) {
        u32 remain = payload_bytes - offset;
        int chunk = (remain > 32768) ? 32768 : static_cast<int>(remain);
        int n = send(video_sock_, reinterpret_cast<const char*>(payload + offset), chunk, 0);
        if (n <= 0) {
            C360_ST_CLOSE(video_sock_);
            video_sock_ = C360_ST_INVALID;
            return false;
        }
        offset += static_cast<u32>(n);
    }

    ++video_frames_sent_;
    return true;
}

void StreamBridgeClient::QueueVideoFrame(
    u8 codec,
    u16 width,
    u16 height,
    const u8* payload,
    u32 payload_bytes
) {
    if (!payload || payload_bytes == 0 || payload_bytes > 2 * 1024 * 1024) return;
#ifdef __XSDK__
    if (!async_video_) {
        async_video_ = new AsyncVideoImpl();
        async_video_->Start();
    }
    pthread_mutex_lock(&async_video_->lock);
    async_video_->codec = codec;
    async_video_->width = width;
    async_video_->height = height;
    async_video_->target_ip = cfg_.target_ip;
    async_video_->video_port = cfg_.video_port;
    async_video_->payload.assign(payload, payload + payload_bytes);
    async_video_->has_frame = true;
    pthread_mutex_unlock(&async_video_->lock);
#else
    (void)SendVideoFrame(codec, width, height, payload, payload_bytes);
#endif
}

bool StreamBridgeClient::SendSyntheticRgb565Frame(u16 width, u16 height) {
    if (width == 0 || height == 0) return false;
    std::vector<u8> pixels(static_cast<size_t>(width) * static_cast<size_t>(height) * 2);
    for (u16 y = 0; y < height; ++y) {
        for (u16 x = 0; x < width; ++x) {
            u16 r = static_cast<u16>((x * 31) / width);
            u16 g = static_cast<u16>((y * 63) / height);
            u16 b = static_cast<u16>(((video_frames_sent_ * 7 + x) % 32));
            u16 px = static_cast<u16>((r << 11) | (g << 5) | b);
            size_t idx = (static_cast<size_t>(y) * width + x) * 2;
            pixels[idx]     = static_cast<u8>(px & 0xFF);
            pixels[idx + 1] = static_cast<u8>((px >> 8) & 0xFF);
        }
    }
    return SendVideoFrame(kStreamVideoCodecRgb565, width, height, &pixels[0], static_cast<u32>(pixels.size()));
}

#ifdef _XBOX
bool StreamBridgeClient::CaptureAndSendD3D9FrontBuffer(IDirect3DDevice9* device) {
    if (!device || !cfg_.video_enabled || cfg_.target_ip.empty()) return false;

    IDirect3DSurface9* backbuf = NULL;
    if (FAILED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuf)) || !backbuf) {
        return false;
    }

    D3DSURFACE_DESC desc;
    ZeroMemory(&desc, sizeof(desc));
    backbuf->GetDesc(&desc);
    backbuf->Release();
    if (desc.Width == 0 || desc.Height == 0) return false;

    // On Xbox 360 Xenos GPU, EDRAM render targets cannot be locked directly;
    // Resolve EDRAM -> linear D3DFMT_LIN_A8R8G8B8 texture before LockRect.
    IDirect3DTexture9* linear_tex = NULL;
    if (FAILED(device->CreateTexture(
            desc.Width, desc.Height, 1, 0,
            D3DFMT_LIN_A8R8G8B8, D3DPOOL_DEFAULT, &linear_tex, NULL)) || !linear_tex) {
        return false;
    }

    bool sent = false;
    if (SUCCEEDED(device->Resolve(
            D3DRESOLVE_RENDERTARGET0, NULL, linear_tex, NULL,
            0, 0, NULL, 0.0f, 0, NULL))) {
        D3DLOCKED_RECT lr;
        ZeroMemory(&lr, sizeof(lr));
        if (SUCCEEDED(linear_tex->LockRect(0, &lr, NULL, D3DLOCK_READONLY)) && lr.pBits) {
            u16 out_w = static_cast<u16>(cfg_.video_width > 0 ? cfg_.video_width : 480);
            u16 out_h = static_cast<u16>(cfg_.video_height > 0 ? cfg_.video_height : 270);
            std::vector<u8> rgb565(static_cast<size_t>(out_w) * static_cast<size_t>(out_h) * 2);

            const u8* src_base = reinterpret_cast<const u8*>(lr.pBits);
            for (u16 y = 0; y < out_h; ++y) {
                UINT sy = (static_cast<UINT>(y) * desc.Height) / out_h;
                const u32* row = reinterpret_cast<const u32*>(src_base + sy * lr.Pitch);
                for (u16 x = 0; x < out_w; ++x) {
                    UINT sx = (static_cast<UINT>(x) * desc.Width) / out_w;
                    u32 argb = row[sx];
                    u16 r5 = static_cast<u16>(((argb >> 16) & 0xFF) >> 3);
                    u16 g6 = static_cast<u16>(((argb >> 8)  & 0xFF) >> 2);
                    u16 b5 = static_cast<u16>((argb & 0xFF) >> 3);
                    u16 px = static_cast<u16>((r5 << 11) | (g6 << 5) | b5);
                    size_t dst = (static_cast<size_t>(y) * out_w + x) * 2;
                    rgb565[dst]     = static_cast<u8>(px & 0xFF);
                    rgb565[dst + 1] = static_cast<u8>((px >> 8) & 0xFF);
                }
            }
            linear_tex->UnlockRect(0);
            sent = SendVideoFrame(kStreamVideoCodecRgb565, out_w, out_h, &rgb565[0], static_cast<u32>(rgb565.size()));
        }
    }
    linear_tex->Release();
    return sent;
}
#endif

} // namespace c360
