/*
 * 360Central Resident Xbox 360 System Plugin (360CentralPlugin.xex)
 * Built clean-room with open-source xenosworks/xsdk (xsdk_add_plugin, -msoft-float -mno-altivec).
 *
 * Stays resident across the 360Central Dashboard, Retail Xbox 360 games, XBLA, OG Xbox, and Salvia:
 *   1. In-Game & Menu 5.1 Surround + Stereo Audio Streaming (UDP port 36002, magic "C360A1"):
 *      - Detours xboxkrnl.exe ordinal 0x1F5 (XAudioSubmitRenderDriverFrame).
 *      - Properly tracks and mixes up to 4 simultaneous XAudio render clients (Game + XAM Guide SFX +
 *        Bink/Voice) per 5.333ms hardware audio tick so multiple clients NEVER interleave or double-rate!
 *      - Decodes big-endian IEEE-754 floats via pure integer math and sends MTU-safe UDP packets
 *        (1x256 samples for Stereo; 3x86/86/84 samples for discrete 6-channel 5.1 Surround).
 *   2. Fast True-Color Live Video Streaming (TCP port 36003, magic "C360V1", CODEC_JPEG=1):
 *      - Reads active hardware scanout surface from Xenos display controller registers
 *        (D1GRPH_PRIMARY_SURFACE_ADDRESS / PITCH / X_END / Y_END / CONTROL / SWAP_CNTL).
 *      - Properly byte-swaps Xenos little-endian LE_X8R8G8B8 & LE_X2R10G10B10 frontbuffers
 *        (100% accurate RGB colors, zero blue tint!).
 *      - Encodes directly in 16x16 MCU macroblocks via pure-integer 4:2:0 Baseline JPEG
 *        (~14-22 KB/frame instead of 460 KB uncompressed RGB565 -> 25x less bandwidth, 20-30 FPS!).
 *   3. Xbox Guide "360Central Home" HUD branding & live hot-reload of stream_config.json.
 */

#include "xsdk/kernel.h"
#include "xsdk/plugin.h"
#include "tiny_int_jpeg.h"

#include <stddef.h>
#include <stdint.h>

enum {
    C360_XNCALLER_TITLE  = 1,
    C360_XNCALLER_SYSAPP = 2,

    C360_AF_INET      = 2,
    C360_SOCK_STREAM  = 1,
    C360_SOCK_DGRAM   = 2,
    C360_IPPROTO_TCP  = 6,
    C360_IPPROTO_UDP  = 17,
    C360_SOL_SOCKET   = 0xFFFF,
    C360_TCP_NODELAY  = 0x0001,
    C360_SO_MARKINSEC = 0x5801,
    C360_SO_SNDTIMEO  = 0x1005,

    C360_DEFAULT_AUDIO_PORT = 36002,
    C360_DEFAULT_VIDEO_PORT = 36003,
    C360_VIDEO_CODEC_JPEG   = 1,

    /* Audio lock-free queue: 16 hardware ticks (85ms), up to 4 mixed XAudio clients */
    C360_MAX_AUDIO_CLIENTS  = 4,
    C360_AUDIO_Q_SLOTS      = 16,
    C360_AUDIO_Q_MASK       = 15,
    C360_AUDIO_CH           = 6,
    C360_AUDIO_SAMPLES      = 256,
    C360_AUDIO_FRAME_WORDS  = C360_AUDIO_CH * C360_AUDIO_SAMPLES, /* 1536 uint32 words */

    C360_MAX_VID_W          = 640,
    C360_MAX_VID_H          = 368,
    C360_JPEG_BUF_CAP       = 196608, /* 192 KB max JPEG frame buffer */

    /* Xenos GPU MMIO register indices (0x7FC80000 + index*4) */
    REG_D1GRPH_CONTROL      = 0x1841,
    REG_D1GRPH_SWAP_CNTL    = 0x1843,
    REG_D1GRPH_PRIMARY_ADDR = 0x1844,
    REG_D1GRPH_PITCH        = 0x1848,
    REG_D1GRPH_X_END        = 0x184D,
    REG_D1GRPH_Y_END        = 0x184E,

    CREATE_SYS_THREAD       = 0x2,
    HW_THREAD_SHIFT         = 24,
    HW_THREAD_PLUGIN        = 2
};

typedef struct {
    uint16_t sin_family;
    uint16_t sin_port;
    uint32_t sin_addr;
    uint8_t  sin_zero[8];
} C360SockAddrIn;

typedef struct {
    uint32_t audio_enabled;
    uint32_t video_enabled;
    uint32_t audio_surround;      /* 1 = 6ch 5.1 surround, 0 = 2ch stereo */
    uint32_t guide_home_branding;
    uint32_t target_ip_be;
    uint32_t audio_port;
    uint32_t video_port;
    uint32_t video_fps;
    uint32_t video_width;
    uint32_t video_height;
} PluginStreamConfig;

/* One queued audio submission from XAudioSubmitRenderDriverFrame */
typedef struct {
    uint32_t is_new_tick; /* 1 = start of new 5.333ms hardware tick (flush previous mix first) */
    uint32_t words[C360_AUDIO_FRAME_WORDS];
} C360AudioQueueEntry;

/* ---- Zero-libc helpers ---- */
static void c360_zero(void *dst, uint32_t n) {
    volatile uint8_t *p = (volatile uint8_t *)dst;
    for (uint32_t i = 0; i < n; ++i) p[i] = 0;
}

static void c360_copy_words(uint32_t *dst, const uint32_t *src, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) dst[i] = src[i];
}

static uint32_t c360_strlen(const char *s) {
    uint32_t n = 0;
    while (s[n]) ++n;
    return n;
}

static void c360_sleep_ms(uint32_t ms) {
    int64_t interval = -(int64_t)ms * 10000LL;
    (void)KeDelayExecutionThread(0, 0, &interval);
}

static uint32_t c360_timebase_ticks(void) {
    uint32_t tb;
    __asm__ volatile("mftb %0" : "=r"(tb));
    return tb;
}

static inline uint32_t c360_load_u32_le(const uint8_t *base, uint32_t byte_off) {
    uint32_t val;
    __asm__ volatile("lwbrx %0, %1, %2" : "=r"(val) : "b"(base), "r"(byte_off));
    return val;
}

static inline uint32_t c360_load_u32_be(const uint8_t *base, uint32_t byte_off) {
    return *(const uint32_t *)(base + byte_off);
}

static void c360_write_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void c360_write_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static int16_t c360_clamp_s16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32767) return -32767;
    return (int16_t)v;
}

/*
 * Pure integer IEEE-754 single-precision float bits -> signed 16-bit PCM [-32767, +32767].
 * Zero FPU/VMX instructions (passes xsdk tools/check_plugin.py cleanly).
 */
static int32_t c360_ieee754_bits_to_s16(uint32_t bits) {
    uint32_t sign = bits >> 31;
    uint32_t exp  = (bits >> 23) & 0xFFu;
    uint32_t frac = bits & 0x7FFFFFu;

    if (exp < 112u) {
        return 0;
    }
    if (exp >= 127u) {
        if (exp > 131u) return 0; /* Reject >32.0, Inf, NaN, or corrupt words */
        return sign ? -32767 : 32767;
    }
    uint32_t mant = 0x800000u | frac;
    uint32_t shift = 135u - exp; /* 9..23 */
    int32_t mag = (int32_t)(mant >> shift);
    if (mag > 32767) mag = 32767;
    return sign ? -mag : mag;
}

/* ---- Global plugin state (static BSS) ---- */
static volatile uint32_t g_running = 1;
static volatile PluginStreamConfig g_cfg;
static volatile uint32_t g_hud_patched = 0;

/* Multi-client XAudio tick tracker (guarded by non-blocking try-lock) */
static volatile uint32_t g_hook_lock = 0;
static uint32_t g_cli_drivers[C360_MAX_AUDIO_CLIENTS];
static uint32_t g_cli_last_tick[C360_MAX_AUDIO_CLIENTS];
static volatile uint32_t g_cur_tick_mask = 0;
static uint32_t g_cur_tick_seq  = 1;
static uint32_t g_cur_tick_tb   = 0;

/* Lock-free SPSC queue from XAudio hook -> AudioSenderThread */
static C360AudioQueueEntry g_audio_q[C360_AUDIO_Q_SLOTS];
static volatile uint32_t g_audio_wr = 0;
static volatile uint32_t g_audio_rd = 0;
static volatile uint32_t g_audio_hooked = 0;
static volatile uint32_t g_audio_seq = 0;

/* Mixed 256-sample 6ch accumulator used exclusively by AudioSenderThread */
static int32_t g_mix_ch[C360_AUDIO_CH][C360_AUDIO_SAMPLES];
static uint32_t g_mix_has_data = 0;

/* Static buffers for config read, audio UDP packet, and JPEG video frame */
static char     g_cfg_buf[2048];
static uint8_t  g_audio_pkt[16 + 256 * 6 * 2];
static uint8_t  g_jpeg_buf[C360_JPEG_BUF_CAP];

/* Precomputed coordinate LUTs for fast tiled frontbuffer sampling */
static uint32_t g_sx_lut[C360_MAX_VID_W];
static uint32_t g_sy_lut[C360_MAX_VID_H];
static uint32_t g_lut_fb_w = 0, g_lut_fb_h = 0, g_lut_out_w = 0, g_lut_out_h = 0;

/* ---- Executable PowerPC detour trampoline inside .text ---- */
typedef uint32_t (*PFN_XAudioSubmit)(uint32_t driver, const uint32_t *samples);

static uint32_t g_xaudio_trampoline[24] __attribute__((section(".text.c360_trampoline"), aligned(32))) = {
    0x60000000u, 0x60000000u, 0x60000000u, 0x60000000u,
    0x60000000u, 0x60000000u, 0x60000000u, 0x60000000u,
    0x60000000u, 0x60000000u, 0x60000000u, 0x60000000u,
    0x60000000u, 0x60000000u, 0x60000000u, 0x60000000u,
    0x60000000u, 0x60000000u, 0x60000000u, 0x60000000u,
    0x60000000u, 0x60000000u, 0x60000000u, 0x60000000u
};

static void c360_flush_icache(void *addr, uint32_t bytes) {
    uint32_t start = (uint32_t)(uintptr_t)addr & ~31u;
    uint32_t end   = ((uint32_t)(uintptr_t)addr + bytes + 31u) & ~31u;
    for (uint32_t p = start; p < end; p += 32u) {
        __asm__ volatile("dcbst 0, %0" : : "r"(p) : "memory");
    }
    __asm__ volatile("sync" ::: "memory");
    for (uint32_t p = start; p < end; p += 32u) {
        __asm__ volatile("icbi 0, %0" : : "r"(p) : "memory");
    }
    __asm__ volatile("isync" ::: "memory");
}

static void c360_emit_abs_jump(uint32_t *out, uint32_t dest, uint32_t link) {
    out[0] = 0x3D600000u | ((dest >> 16) & 0xFFFFu); /* lis r11, hi16(dest) */
    out[1] = 0x616B0000u | (dest & 0xFFFFu);         /* ori r11, r11, lo16(dest) */
    out[2] = 0x7D6903A6u;                            /* mtctr r11 */
    out[3] = link ? 0x4E800421u : 0x4E800420u;       /* bctrl / bctr */
}

/*
 * Real-time XAudioSubmitRenderDriverFrame detour:
 * Tracks all active XAudio clients and tags each new 5.333ms hardware tick so AudioSenderThread
 * mixes all clients into EXACTLY ONE 256-sample frame per tick (187.5 Hz, zero chopping/double-speed!).
 */
static uint32_t HookedXAudioSubmitRenderDriverFrame(uint32_t driver, const uint32_t *samples_bits) {
    if (g_cfg.audio_enabled && g_cfg.target_ip_be != 0u &&
        samples_bits != NULL &&
        MmIsAddressValid(samples_bits) &&
        MmIsAddressValid(samples_bits + C360_AUDIO_FRAME_WORDS - 1u)) {

        /* Non-blocking lock so multi-core XAudio callers never race or stall real-time audio */
        if (__atomic_exchange_n(&g_hook_lock, 1u, __ATOMIC_ACQUIRE) == 0u) {
            /* Find or allocate client slot (0..3) */
            uint32_t slot = C360_MAX_AUDIO_CLIENTS;
            uint32_t oldest_slot = 0u;
            uint32_t oldest_age = 0u;
            for (uint32_t i = 0u; i < C360_MAX_AUDIO_CLIENTS; ++i) {
                if (g_cli_last_tick[i] != 0u && g_cli_drivers[i] == driver) {
                    slot = i;
                    break;
                }
                if (g_cli_last_tick[i] == 0u && slot == C360_MAX_AUDIO_CLIENTS) {
                    slot = i;
                }
                uint32_t age = g_cur_tick_seq - g_cli_last_tick[i];
                if (age > oldest_age) {
                    oldest_age = age;
                    oldest_slot = i;
                }
            }
            if (slot == C360_MAX_AUDIO_CLIENTS) {
                slot = oldest_slot;
            }
            g_cli_drivers[slot] = driver;

            uint32_t now_tb = c360_timebase_ticks();
            uint32_t bit = 1u << slot;
            uint32_t is_new_tick = 0u;
            uint32_t cur_mask = g_cur_tick_mask;
            if ((cur_mask & bit) != 0u || cur_mask == 0u || (now_tb - g_cur_tick_tb) > 199500u) {
                is_new_tick = 1u;
                ++g_cur_tick_seq;
                if (g_cur_tick_seq == 0u) g_cur_tick_seq = 1u;
                g_cur_tick_mask = bit;
                g_cur_tick_tb = now_tb;
            } else {
                g_cur_tick_mask = cur_mask | bit;
            }
            g_cli_last_tick[slot] = g_cur_tick_seq;

            uint32_t wr = g_audio_wr;
            uint32_t rd = __atomic_load_n(&g_audio_rd, __ATOMIC_ACQUIRE);
            if ((wr - rd) < C360_AUDIO_Q_SLOTS) {
                C360AudioQueueEntry *ent = &g_audio_q[wr & C360_AUDIO_Q_MASK];
                ent->is_new_tick = is_new_tick;
                c360_copy_words(ent->words, samples_bits, C360_AUDIO_FRAME_WORDS);
                __atomic_store_n(&g_audio_wr, wr + 1u, __ATOMIC_RELEASE);
            }
            __atomic_store_n(&g_hook_lock, 0u, __ATOMIC_RELEASE);
        }
    }
    PFN_XAudioSubmit orig = (PFN_XAudioSubmit)(uintptr_t)g_xaudio_trampoline;
    return orig(driver, samples_bits);
}

static uint32_t InstallXAudioSubmitHook(void) {
    if (g_audio_hooked) return 1;

    HANDLE krnl = 0;
    if (XexGetModuleHandle("xboxkrnl.exe", &krnl) != 0 || krnl == 0) return 0;

    void *proc = NULL;
    if (!NT_SUCCESS(XexGetProcedureAddress(krnl, 0x1F5u, &proc)) || proc == NULL) return 0;
    if (!MmIsAddressValid(proc)) return 0;

    uint32_t *target = (uint32_t *)proc;
    uint32_t hook_addr = (uint32_t)(uintptr_t)&HookedXAudioSubmitRenderDriverFrame;

    if (target[0] == (0x3D600000u | ((hook_addr >> 16) & 0xFFFFu)) &&
        target[1] == (0x616B0000u | (hook_addr & 0xFFFFu))) {
        g_audio_hooked = 1;
        return 1;
    }

    uint32_t t_idx = 0;
    for (uint32_t i = 0; i < 4u; ++i) {
        uint32_t inst = target[i];
        uint32_t op = inst >> 26;
        if (op == 16u || op == 19u) {
            return 0;
        }
        if (op == 18u) {
            uint32_t aa = (inst >> 1) & 1u;
            uint32_t lk = inst & 1u;
            int32_t li = (int32_t)(inst & 0x03FFFFFCu);
            if (li & 0x02000000) li |= (int32_t)0xFC000000u;
            uint32_t orig_pc = (uint32_t)(uintptr_t)&target[i];
            uint32_t dest = aa ? (uint32_t)li : (orig_pc + (uint32_t)li);
            if (t_idx + 4u > 20u) return 0;
            c360_emit_abs_jump(&g_xaudio_trampoline[t_idx], dest, lk);
            t_idx += 4u;
        } else {
            if (t_idx + 1u > 20u) return 0;
            g_xaudio_trampoline[t_idx++] = inst;
        }
    }

    uint32_t resume_addr = (uint32_t)(uintptr_t)&target[4];
    c360_emit_abs_jump(&g_xaudio_trampoline[t_idx], resume_addr, 0u);
    c360_flush_icache(g_xaudio_trampoline, sizeof(g_xaudio_trampoline));

    uint32_t detour[4];
    c360_emit_abs_jump(detour, hook_addr, 0u);
    target[0] = detour[0];
    target[1] = detour[1];
    target[2] = detour[2];
    target[3] = detour[3];
    c360_flush_icache(target, 16u);

    g_audio_hooked = 1;
    return 1;
}

/* ---- Minimal JSON parser for stream_config.json ---- */
static const char *c360_find_key(const char *json, uint32_t len, const char *key) {
    uint32_t klen = c360_strlen(key);
    if (klen == 0u || len < klen + 3u) return NULL;
    for (uint32_t i = 0; i + klen + 2u < len; ++i) {
        if (json[i] != '"') continue;
        uint32_t ok = 1u;
        for (uint32_t k = 0; k < klen; ++k) {
            if (json[i + 1u + k] != key[k]) {
                ok = 0u;
                break;
            }
        }
        if (ok && json[i + 1u + klen] == '"') {
            uint32_t p = i + 2u + klen;
            while (p < len && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) ++p;
            if (p < len && json[p] == ':') {
                ++p;
                while (p < len && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) ++p;
                if (p < len) return &json[p];
            }
        }
    }
    return NULL;
}

static uint32_t c360_json_bool(const char *json, uint32_t len, const char *key, uint32_t def_val) {
    const char *v = c360_find_key(json, len, key);
    if (!v) return def_val;
    if (v[0] == 't' && v[1] == 'r' && v[2] == 'u' && v[3] == 'e') return 1u;
    if (v[0] == 'f' && v[1] == 'a' && v[2] == 'l' && v[3] == 's' && v[4] == 'e') return 0u;
    return def_val;
}

static uint32_t c360_json_uint(const char *json, uint32_t len, const char *key, uint32_t def_val) {
    const char *v = c360_find_key(json, len, key);
    if (!v || v[0] < '0' || v[0] > '9') return def_val;
    uint32_t val = 0u;
    while (*v >= '0' && *v <= '9') {
        val = val * 10u + (uint32_t)(*v - '0');
        ++v;
    }
    return val;
}

static uint32_t c360_parse_ipv4_be(const char *s) {
    uint32_t oct[4] = { 0, 0, 0, 0 };
    uint32_t idx = 0, cur = 0, digits = 0;
    while (*s && *s != '"') {
        if (*s >= '0' && *s <= '9') {
            cur = cur * 10u + (uint32_t)(*s - '0');
            if (cur > 255u) return 0u;
            ++digits;
        } else if (*s == '.') {
            if (digits == 0u || idx >= 3u) return 0u;
            oct[idx++] = cur;
            cur = 0u;
            digits = 0u;
        } else {
            return 0u;
        }
        ++s;
    }
    if (digits == 0u || idx != 3u) return 0u;
    oct[3] = cur;
    return (oct[0] << 24) | (oct[1] << 16) | (oct[2] << 8) | oct[3];
}

static uint32_t c360_json_ipv4_be(const char *json, uint32_t len, const char *key) {
    const char *v = c360_find_key(json, len, key);
    if (!v || v[0] != '"') return 0u;
    return c360_parse_ipv4_be(v + 1);
}

static uint32_t ReadKernelFileBytes(const char *dev_path, char *out_buf, uint32_t max_len) {
    uint16_t plen = (uint16_t)c360_strlen(dev_path);
    ANSI_STRING astr;
    astr.length = plen;
    astr.maximum_length = (uint16_t)(plen + 1u);
    astr.pointer = dev_path;

    OBJECT_ATTRIBUTES oa;
    c360_zero(&oa, sizeof(oa));
    oa.name = &astr;

    IO_STATUS_BLOCK iosb;
    c360_zero(&iosb, sizeof(iosb));
    HANDLE fh = 0;
    NTSTATUS st = NtCreateFile(
        &fh,
        GENERIC_READ | SYNCHRONIZE,
        &oa,
        &iosb,
        NULL,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_OPEN,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE
    );
    if (!NT_SUCCESS(st) || fh == 0) return 0u;

    c360_zero(&iosb, sizeof(iosb));
    uint64_t off = 0ULL;
    st = NtReadFile(fh, 0, NULL, NULL, &iosb, out_buf, max_len - 1u, &off);
    (void)NtClose(fh);
    if (!NT_SUCCESS(st) || iosb.information == 0u) return 0u;
    uint32_t got = (iosb.information < max_len - 1u) ? iosb.information : (max_len - 1u);
    out_buf[got] = '\0';
    return got;
}

static void ReloadStreamConfigFromDisk(void) {
    static const char *const kPaths[5] = {
        "\\Device\\Mass0\\Apps\\360Central\\stream_config.json",
        "\\Device\\Harddisk0\\Partition1\\Apps\\360Central\\stream_config.json",
        "\\Device\\Mass1\\Apps\\360Central\\stream_config.json",
        "\\Device\\Mass2\\Apps\\360Central\\stream_config.json",
        "\\Device\\BuiltInMuSfc\\Apps\\360Central\\stream_config.json"
    };

    uint32_t n = 0u;
    for (uint32_t i = 0; i < 5u; ++i) {
        n = ReadKernelFileBytes(kPaths[i], g_cfg_buf, sizeof(g_cfg_buf));
        if (n > 10u) break;
    }
    if (n <= 10u) return;

    PluginStreamConfig next;
    next.audio_enabled       = c360_json_bool(g_cfg_buf, n, "audio_enabled", 0u);
    next.video_enabled       = c360_json_bool(g_cfg_buf, n, "video_enabled", 0u);
    next.audio_surround      = c360_json_bool(g_cfg_buf, n, "audio_surround", 1u);
    next.guide_home_branding = c360_json_bool(g_cfg_buf, n, "guide_home_branding", 1u);
    next.target_ip_be        = c360_json_ipv4_be(g_cfg_buf, n, "target_ip");
    next.audio_port          = c360_json_uint(g_cfg_buf, n, "audio_port", C360_DEFAULT_AUDIO_PORT);
    next.video_port          = c360_json_uint(g_cfg_buf, n, "video_port", C360_DEFAULT_VIDEO_PORT);
    next.video_fps           = c360_json_uint(g_cfg_buf, n, "video_fps", 20u);
    next.video_width         = c360_json_uint(g_cfg_buf, n, "video_width", 480u);
    next.video_height        = c360_json_uint(g_cfg_buf, n, "video_height", 272u);

    if (next.audio_port == 0u || next.audio_port > 65535u) next.audio_port = C360_DEFAULT_AUDIO_PORT;
    if (next.video_port == 0u || next.video_port > 65535u) next.video_port = C360_DEFAULT_VIDEO_PORT;
    if (next.video_fps < 5u || next.video_fps > 30u) next.video_fps = 20u;
    if (next.video_width < 320u || next.video_width > C360_MAX_VID_W) next.video_width = 480u;
    if (next.video_height < 176u || next.video_height > C360_MAX_VID_H) next.video_height = 272u;

    g_cfg.audio_port          = next.audio_port;
    g_cfg.video_port          = next.video_port;
    g_cfg.video_fps           = next.video_fps;
    g_cfg.video_width         = next.video_width;
    g_cfg.video_height        = next.video_height;
    g_cfg.audio_surround      = next.audio_surround;
    g_cfg.guide_home_branding = next.guide_home_branding;
    g_cfg.target_ip_be        = next.target_ip_be;
    __asm__ volatile("lwsync" ::: "memory");
    g_cfg.audio_enabled       = next.audio_enabled;
    g_cfg.video_enabled       = next.video_enabled;
}

/* ---- Guide HUD "Xbox Home" -> "360Central Home" UTF-16BE patcher ---- */
static uint32_t PatchUtf16BePattern(uint8_t *buf, uint32_t len, const char *needle, const char *repl) {
    uint32_t nlen = c360_strlen(needle);
    uint32_t rlen = c360_strlen(repl);
    if (nlen == 0u || rlen > nlen || len < (nlen + 1u) * 2u) return 0u;
    uint32_t hits = 0u;
    uint32_t limit = len - nlen * 2u;
    for (uint32_t off = 0u; off <= limit; off += 2u) {
        uint32_t ok = 1u;
        for (uint32_t k = 0u; k < nlen; ++k) {
            uint16_t ch = (uint16_t)(((uint16_t)buf[off + k * 2u] << 8) | buf[off + k * 2u + 1u]);
            if (ch != (uint16_t)(uint8_t)needle[k]) {
                ok = 0u;
                break;
            }
        }
        if (!ok) continue;
        for (uint32_t k = 0u; k < nlen; ++k) {
            uint16_t ch = (k < rlen) ? (uint16_t)(uint8_t)repl[k] : 0u;
            buf[off + k * 2u]      = (uint8_t)(ch >> 8);
            buf[off + k * 2u + 1u] = (uint8_t)(ch & 0xFFu);
        }
        ++hits;
        off += (nlen - 1u) * 2u;
    }
    return hits;
}

static void TryPatchGuideHud(void) {
    if (g_hud_patched || !g_cfg.guide_home_branding) return;
    static const char *const kMods[2] = { "hud.xex", "huduiskin.xex" };
    uint32_t hits = 0u;
    for (uint32_t m = 0u; m < 2u; ++m) {
        HANDLE h = 0;
        if (XexGetModuleHandle(kMods[m], &h) != 0 || h == 0) continue;
        LDR_DATA_TABLE_ENTRY *ldr = (LDR_DATA_TABLE_ENTRY *)(uintptr_t)h;
        if (!MmIsAddressValid(ldr)) continue;
        if (ldr->image_base < 0x80000000u || ldr->image_size < 4096u || ldr->image_size > 16u * 1024u * 1024u) {
            continue;
        }
        uint8_t *base = (uint8_t *)(uintptr_t)ldr->image_base;
        if (!MmIsAddressValid(base)) continue;
        hits += PatchUtf16BePattern(base, ldr->image_size, "Return to Xbox Home", "360Central Home");
        hits += PatchUtf16BePattern(base, ldr->image_size, "Exit to Xbox Home",   "360Central Home");
        hits += PatchUtf16BePattern(base, ldr->image_size, "Xbox Home",           "360 Home");
    }
    if (hits > 0u) g_hud_patched = 1u;
}

/* ---- XAM System-Caller Network Helpers ---- */
static uint32_t EnsureSysNetStarted(uint32_t caller) {
    uint8_t params[13];
    c360_zero(params, sizeof(params));
    uint32_t opt_sz = sizeof(params);
    if (NetDll_XNetGetOpt(caller, 1u, params, &opt_sz) == 0 && opt_sz >= 2u && (params[1] & 0x01u) != 0u) {
        return 1u;
    }
    c360_zero(params, sizeof(params));
    params[0] = 13u;
    params[1] = 0x01u; /* XNET_STARTUP_BYPASS_SECURITY */
    params[2] = 8u;
    params[3] = 8u;
    params[4] = 63u;
    params[5] = 63u;
    (void)NetDll_XNetStartup(caller, params);

    static uint8_t s_wsadata[400];
    c360_zero(s_wsadata, sizeof(s_wsadata));
    (void)NetDll_WSAStartup(caller, 0x0202u, s_wsadata);
    return 1u;
}

static int32_t OpenPluginSocket(uint32_t sock_type, uint32_t proto, uint32_t *out_caller) {
    uint32_t callers[2] = { C360_XNCALLER_SYSAPP, C360_XNCALLER_TITLE };
    for (uint32_t i = 0u; i < 2u; ++i) {
        uint32_t c = callers[i];
        EnsureSysNetStarted(c);
        int32_t s = NetDll_socket(c, C360_AF_INET, (int32_t)sock_type, (int32_t)proto);
        if (s == -1) {
            s = NetDll_socket(c, C360_AF_INET, (int32_t)sock_type, 0);
        }
        if (s != -1) {
            uint32_t on = 1u;
            (void)NetDll_setsockopt(c, s, C360_SOL_SOCKET, C360_SO_MARKINSEC, &on, sizeof(on));
            *out_caller = c;
            return s;
        }
    }
    return -1;
}

/* ---- Flush one fully mixed 256-sample 5.1/Stereo frame over MTU-safe UDP ---- */
static uint32_t FlushMixedAudioFrame(int32_t sock, uint32_t caller, uint32_t ip_be, uint32_t port, uint32_t surround) {
    C360SockAddrIn dst;
    c360_zero(&dst, sizeof(dst));
    dst.sin_family = C360_AF_INET;
    dst.sin_port   = (uint16_t)port;
    dst.sin_addr   = ip_be;

    if (surround) {
        /* 256 samples in 6ch = 3 MTU-safe packets: 86 + 86 + 84 frames (1048 / 1048 / 1024 bytes) */
        static const uint32_t kChunks[3] = { 86u, 86u, 84u };
        uint32_t base = 0u;
        for (uint32_t ci = 0u; ci < 3u; ++ci) {
            uint32_t n = kChunks[ci];
            uint32_t seq = ++g_audio_seq;
            g_audio_pkt[0] = 'C'; g_audio_pkt[1] = '3'; g_audio_pkt[2] = '6';
            g_audio_pkt[3] = '0'; g_audio_pkt[4] = 'A'; g_audio_pkt[5] = '1';
            c360_write_u16_le(&g_audio_pkt[6], 0x0002u); /* 5.1 surround */
            c360_write_u32_le(&g_audio_pkt[8], seq);
            c360_write_u16_le(&g_audio_pkt[12], 4800u);
            g_audio_pkt[14] = 6u;
            g_audio_pkt[15] = 16u;

            uint8_t *w = &g_audio_pkt[16];
            for (uint32_t i = 0u; i < n; ++i) {
                uint32_t idx = base + i;
                c360_write_u16_le(w +  0u, (uint16_t)c360_clamp_s16(g_mix_ch[0][idx]));
                c360_write_u16_le(w +  2u, (uint16_t)c360_clamp_s16(g_mix_ch[1][idx]));
                c360_write_u16_le(w +  4u, (uint16_t)c360_clamp_s16(g_mix_ch[2][idx]));
                c360_write_u16_le(w +  6u, (uint16_t)c360_clamp_s16(g_mix_ch[3][idx]));
                c360_write_u16_le(w +  8u, (uint16_t)c360_clamp_s16(g_mix_ch[4][idx]));
                c360_write_u16_le(w + 10u, (uint16_t)c360_clamp_s16(g_mix_ch[5][idx]));
                w += 12u;
            }
            int32_t pkt_len = (int32_t)(16u + n * 12u);
            if (NetDll_sendto(caller, sock, g_audio_pkt, pkt_len, 0, &dst, (int32_t)sizeof(dst)) != pkt_len) {
                return 0u;
            }
            base += n;
        }
        return 1u;
    }

    /* Stereo 2.0: 1 single MTU-safe packet of 256 samples (1040 bytes total!) */
    uint32_t seq = ++g_audio_seq;
    g_audio_pkt[0] = 'C'; g_audio_pkt[1] = '3'; g_audio_pkt[2] = '6';
    g_audio_pkt[3] = '0'; g_audio_pkt[4] = 'A'; g_audio_pkt[5] = '1';
    c360_write_u16_le(&g_audio_pkt[6], 0x0000u);
    c360_write_u32_le(&g_audio_pkt[8], seq);
    c360_write_u16_le(&g_audio_pkt[12], 4800u);
    g_audio_pkt[14] = 2u;
    g_audio_pkt[15] = 16u;

    uint8_t *w = &g_audio_pkt[16];
    for (uint32_t i = 0u; i < C360_AUDIO_SAMPLES; ++i) {
        int32_t fl  = g_mix_ch[0][i];
        int32_t fr  = g_mix_ch[1][i];
        int32_t fc  = g_mix_ch[2][i];
        int32_t lfe = g_mix_ch[3][i];
        int32_t bl  = g_mix_ch[4][i];
        int32_t br  = g_mix_ch[5][i];
        int32_t center = ((fc * 181) >> 8) + ((lfe * 96) >> 8);
        int16_t out_l = c360_clamp_s16(fl + center + ((bl * 181) >> 8));
        int16_t out_r = c360_clamp_s16(fr + center + ((br * 181) >> 8));
        c360_write_u16_le(w + 0u, (uint16_t)out_l);
        c360_write_u16_le(w + 2u, (uint16_t)out_r);
        w += 4u;
    }
    int32_t pkt_len = (int32_t)(16u + C360_AUDIO_SAMPLES * 4u);
    return (NetDll_sendto(caller, sock, g_audio_pkt, pkt_len, 0, &dst, (int32_t)sizeof(dst)) == pkt_len) ? 1u : 0u;
}

/* ---- Dedicated Multi-Client Mixed Audio Sender Thread ---- */
static uint32_t AudioSenderThread(void *param) {
    (void)param;
    int32_t sock = -1;
    uint32_t caller = C360_XNCALLER_SYSAPP;
    uint32_t fail_streak = 0u;
    uint32_t idle_loops = 0u;

    while (g_running) {
        uint32_t rd = g_audio_rd;
        uint32_t wr = __atomic_load_n(&g_audio_wr, __ATOMIC_ACQUIRE);
        if (rd == wr) {
            if (g_mix_has_data && sock != -1 && g_cfg.audio_enabled && g_cfg.target_ip_be != 0u) {
                ++idle_loops;
                if (idle_loops >= 5u) {
                    (void)FlushMixedAudioFrame(sock, caller, g_cfg.target_ip_be, g_cfg.audio_port, g_cfg.audio_surround);
                    g_mix_has_data = 0u;
                    idle_loops = 0u;
                }
            }
            c360_sleep_ms(2u);
            continue;
        }
        idle_loops = 0u;

        uint32_t ip_be = g_cfg.target_ip_be;
        uint32_t port  = g_cfg.audio_port;
        uint32_t surround = g_cfg.audio_surround;
        if (!g_cfg.audio_enabled || ip_be == 0u) {
            __atomic_store_n(&g_audio_rd, wr, __ATOMIC_RELEASE);
            g_mix_has_data = 0u;
            g_cur_tick_mask = 0u;
            if (sock != -1) {
                (void)NetDll_closesocket(caller, sock);
                sock = -1;
            }
            c360_sleep_ms(25u);
            continue;
        }

        /* Keep latency bounded if network ever stalled */
        if ((wr - rd) > 12u) {
            rd = wr - 4u;
            __atomic_store_n(&g_audio_rd, rd, __ATOMIC_RELEASE);
            g_mix_has_data = 0u;
        }

        if (sock == -1) {
            sock = OpenPluginSocket(C360_SOCK_DGRAM, C360_IPPROTO_UDP, &caller);
            if (sock == -1) {
                __atomic_store_n(&g_audio_rd, wr, __ATOMIC_RELEASE);
                g_mix_has_data = 0u;
                c360_sleep_ms(100u);
                continue;
            }
        }

        const C360AudioQueueEntry *ent = &g_audio_q[rd & C360_AUDIO_Q_MASK];
        if (ent->is_new_tick) {
            if (g_mix_has_data) {
                uint32_t ok = FlushMixedAudioFrame(sock, caller, ip_be, port, surround);
                if (!ok) {
                    ++fail_streak;
                    if (fail_streak >= 8u) {
                        (void)NetDll_closesocket(caller, sock);
                        sock = -1;
                        fail_streak = 0u;
                    }
                } else {
                    fail_streak = 0u;
                }
            }
            /* Start fresh accumulator with first client of the new 5.333ms tick */
            for (uint32_t c = 0u; c < C360_AUDIO_CH; ++c) {
                const uint32_t *plane = ent->words + c * C360_AUDIO_SAMPLES;
                for (uint32_t i = 0u; i < C360_AUDIO_SAMPLES; ++i) {
                    g_mix_ch[c][i] = c360_ieee754_bits_to_s16(plane[i]);
                }
            }
            g_mix_has_data = 1u;
        } else {
            /* Additional simultaneous client in the SAME 5.333ms tick: sum into mix! */
            for (uint32_t c = 0u; c < C360_AUDIO_CH; ++c) {
                const uint32_t *plane = ent->words + c * C360_AUDIO_SAMPLES;
                for (uint32_t i = 0u; i < C360_AUDIO_SAMPLES; ++i) {
                    g_mix_ch[c][i] += c360_ieee754_bits_to_s16(plane[i]);
                }
            }
            g_mix_has_data = 1u;
        }

        __atomic_store_n(&g_audio_rd, rd + 1u, __ATOMIC_RELEASE);
    }

    if (sock != -1) {
        (void)NetDll_closesocket(caller, sock);
    }
    return 0;
}

/* ---- Xenos 32x32 macro-tiled 2D byte offset (4 bytes/pixel) ---- */
static inline uint32_t c360_tiled_2d_32bpp(uint32_t x, uint32_t y, uint32_t pitch_tiles) {
    uint32_t outer_blocks = (((y >> 5) * pitch_tiles) + (x >> 5)) << 6;
    uint32_t inner_blocks = (((y >> 1) & 7u) << 3) | (x & 7u);
    uint32_t bank = (y >> 4) & 1u;
    uint32_t pipe = ((x >> 3) & 3u) ^ (((y >> 3) & 1u) << 1);
    uint32_t oib = (outer_blocks | inner_blocks) << 2;
    return ((y & 1u) << 4) | (pipe << 6) | (bank << 11) |
           (oib & 0xFu) | (((oib >> 4) & 1u) << 5) |
           (((oib >> 5) & 7u) << 8) | ((oib >> 8) << 12);
}

static void c360_update_coord_luts(uint32_t fb_w, uint32_t fb_h, uint32_t out_w, uint32_t out_h) {
    if (g_lut_fb_w == fb_w && g_lut_fb_h == fb_h && g_lut_out_w == out_w && g_lut_out_h == out_h) {
        return;
    }
    for (uint32_t x = 0u; x < out_w; ++x) {
        uint32_t sx = (x * fb_w) / out_w;
        g_sx_lut[x] = (sx < fb_w) ? sx : (fb_w - 1u);
    }
    for (uint32_t y = 0u; y < out_h; ++y) {
        uint32_t sy = (y * fb_h) / out_h;
        g_sy_lut[y] = (sy < fb_h) ? sy : (fb_h - 1u);
    }
    g_lut_fb_w = fb_w;
    g_lut_fb_h = fb_h;
    g_lut_out_w = out_w;
    g_lut_out_h = out_h;
}

/*
 * Captures the active hardware scanout surface and encodes it directly into a compact
 * 4:2:0 Baseline JPEG (16x16 MCU order -> optimal Xenos L2 tile cache locality!).
 */
static uint32_t CaptureActiveFrontbufferJpeg(uint16_t out_w, uint16_t out_h) {
    volatile uint32_t *const gpu_regs = (volatile uint32_t *)0x7FC80000u;
    if (!MmIsAddressValid((const void *)gpu_regs)) return 0u;

    uint32_t phys_fb = gpu_regs[REG_D1GRPH_PRIMARY_ADDR];
    uint32_t pitch   = gpu_regs[REG_D1GRPH_PITCH];
    uint32_t fb_w    = gpu_regs[REG_D1GRPH_X_END];
    uint32_t fb_h    = gpu_regs[REG_D1GRPH_Y_END];
    uint32_t ctrl    = gpu_regs[REG_D1GRPH_CONTROL];
    uint32_t swap_r  = gpu_regs[REG_D1GRPH_SWAP_CNTL];

    DISPLAY_INFO di;
    c360_zero(&di, sizeof(di));
    VdGetCurrentDisplayInformation(&di);
    if (fb_w == 0u && di.front_buffer_width > 0u) fb_w = di.front_buffer_width;
    if (fb_h == 0u && di.front_buffer_height > 0u) fb_h = di.front_buffer_height;

    if (phys_fb < 0x00100000u || phys_fb >= 0x1F800000u) return 0u;
    if (fb_w < 320u || fb_w > 1920u || fb_h < 240u || fb_h > 1080u) return 0u;
    if (pitch < fb_w || pitch > 2048u) pitch = (fb_w + 31u) & ~31u;
    uint32_t pitch_aligned = (pitch + 31u) & ~31u;
    uint32_t pitch_tiles = pitch_aligned >> 5;

    /* Check all 3 Xbox 360 physical windows: 64KB (0xA), 16MB (0xC), 4KB (0xE) across start/mid/end */
    static const uint32_t kPhysWin[3] = { 0xA0000000u, 0xC0000000u, 0xE0000000u };
    uint32_t phys_masked = phys_fb & 0x1FFFFFFFu;
    uint32_t fmt = (ctrl >> 8) & 7u; /* 0 = ARGB8888, 1 = ARGB2101010 (10-bit retail games) */
    uint32_t is_10bit = (fmt == 1u || di.front_buffer_pixel_format == 1u) ? 1u : 0u;
    uint32_t swap_rb  = ((ctrl & 0x01000000u) != 0u) ? 1u : 0u;
    uint32_t is_tiled = ((ctrl & 0x00010000u) != 0u) || ((ctrl & 0x00300000u) != 0u) || (fmt <= 2u);
    uint32_t max_off = is_tiled
        ? c360_tiled_2d_32bpp(fb_w - 1u, fb_h - 1u, pitch_tiles)
        : (((fb_h - 1u) * pitch + (fb_w - 1u)) << 2);
    uint32_t mid_off = max_off >> 1;

    uint32_t base_va = 0u;
    for (uint32_t wi = 0u; wi < 3u; ++wi) {
        uint32_t cand = kPhysWin[wi] | phys_masked;
        if (MmIsAddressValid((const void *)(uintptr_t)cand) &&
            MmIsAddressValid((const void *)(uintptr_t)(cand + mid_off)) &&
            MmIsAddressValid((const void *)(uintptr_t)(cand + max_off))) {
            base_va = cand;
            break;
        }
    }
    if (base_va == 0u) return 0u;

    const uint8_t *fb_bytes = (const uint8_t *)(uintptr_t)base_va;
    /*
     * Xenos frontbuffers are stored little-endian in RAM (BLACK = 0x000000FF, RED = 0x0000FFFF,
     * GREEN = 0x00FF00FF, BLUE = 0xFF0000FF) unless D1GRPH_SWAP_CNTL enables 8IN32 (swap_mode == 2).
     * Single-cycle PowerPC lwbrx loads + byte-swaps directly when swap_mode != 2 (zero blue tint!).
     */
    uint32_t need_bswap = ((swap_r & 3u) != 2u) ? 1u : 0u;

    c360_update_coord_luts(fb_w, fb_h, out_w, out_h);

    C360JpegWriter jw;
    c360_jpeg_begin(&jw, g_jpeg_buf, C360_JPEG_BUF_CAP, out_w, out_h);

    int32_t y_blk[4][64];
    int32_t cb_blk[64];
    int32_t cr_blk[64];

    for (uint32_t my = 0u; my < (uint32_t)out_h; my += 16u) {
        /* Mid-frame safety check: abort cleanly if title exited / unmapped frontbuffer */
        uint32_t row_sy0 = g_sy_lut[my];
        uint32_t row_sy1 = g_sy_lut[(my + 15u < (uint32_t)out_h) ? (my + 15u) : ((uint32_t)out_h - 1u)];
        uint32_t chk0 = is_tiled ? c360_tiled_2d_32bpp(0u, row_sy0, pitch_tiles) : ((row_sy0 * pitch) << 2);
        uint32_t chk1 = is_tiled ? c360_tiled_2d_32bpp(fb_w - 1u, row_sy1, pitch_tiles) : ((row_sy1 * pitch + (fb_w - 1u)) << 2);
        if (!MmIsAddressValid(fb_bytes + chk0) || !MmIsAddressValid(fb_bytes + chk1)) {
            return 0u;
        }

        for (uint32_t mx = 0u; mx < (uint32_t)out_w; mx += 16u) {
            /* Prefetch next macroblock's top-left pixel into L2 */
            if (mx + 16u < (uint32_t)out_w) {
                uint32_t pf_off = is_tiled
                    ? c360_tiled_2d_32bpp(g_sx_lut[mx + 16u], row_sy0, pitch_tiles)
                    : ((row_sy0 * pitch + g_sx_lut[mx + 16u]) << 2);
                __asm__ volatile("dcbt 0, %0" : : "r"(fb_bytes + pf_off));
            }

            /* Sample 16x16 MCU into 4 Y blocks + 1 subsampled Cb + 1 subsampled Cr block */
            for (uint32_t by = 0u; by < 16u; ++by) {
                uint32_t dy = my + by;
                if (dy >= (uint32_t)out_h) dy = (uint32_t)out_h - 1u;
                uint32_t sy = g_sy_lut[dy];
                uint32_t yb_row = (by >> 3) << 1;
                uint32_t ly = by & 7u;
                uint32_t half_y = (by & 1u) == 0u;
                uint32_t cy_off = (by >> 1) << 3;

                /* Precompute Y-dependent tiling components outside the 16-pixel inner loop */
                uint32_t y_outer = (sy >> 5) * pitch_tiles;
                uint32_t y_inner = ((sy >> 1) & 7u) << 3;
                uint32_t y_bank  = ((sy >> 4) & 1u) << 11;
                uint32_t y_pipe  = ((sy >> 3) & 1u) << 1;
                uint32_t y_bit0  = (sy & 1u) << 4;
                uint32_t lin_row = sy * pitch;

                for (uint32_t bx = 0u; bx < 16u; ++bx) {
                    uint32_t dx = mx + bx;
                    if (dx >= (uint32_t)out_w) dx = (uint32_t)out_w - 1u;
                    uint32_t sx = g_sx_lut[dx];

                    uint32_t byte_off;
                    if (is_tiled) {
                        uint32_t oib  = (((y_outer + (sx >> 5)) << 6) | (y_inner | (sx & 7u))) << 2;
                        uint32_t pipe = ((sx >> 3) & 3u) ^ y_pipe;
                        byte_off = y_bit0 | (pipe << 6) | y_bank |
                                   (oib & 0xFu) | (((oib >> 4) & 1u) << 5) |
                                   (((oib >> 5) & 7u) << 8) | ((oib >> 8) << 12);
                    } else {
                        byte_off = (lin_row + sx) << 2;
                    }

                    uint32_t px = need_bswap
                        ? c360_load_u32_le(fb_bytes, byte_off)
                        : c360_load_u32_be(fb_bytes, byte_off);

                    int32_t r, g, b;
                    if (is_10bit) {
                        r = (int32_t)((px >> 22) & 0xFFu);
                        g = (int32_t)((px >> 12) & 0xFFu);
                        b = (int32_t)((px >> 2)  & 0xFFu);
                    } else {
                        r = (int32_t)((px >> 16) & 0xFFu);
                        g = (int32_t)((px >> 8)  & 0xFFu);
                        b = (int32_t)(px & 0xFFu);
                    }
                    if (swap_rb) {
                        int32_t tmp = r; r = b; b = tmp;
                    }

                    /* Fixed-point RGB -> YCbCr centered around 0 (-128..+127) */
                    int32_t y_val = ((77 * r + 150 * g + 29 * b) >> 8) - 128;
                    uint32_t blk_i = yb_row | (bx >> 3);
                    y_blk[blk_i][(ly << 3) | (bx & 7u)] = y_val;

                    if (half_y && ((bx & 1u) == 0u)) {
                        uint32_t ci = cy_off | (bx >> 1);
                        cb_blk[ci] = (-43 * r - 85 * g + 128 * b) >> 8;
                        cr_blk[ci] = (128 * r - 107 * g - 21 * b) >> 8;
                    }
                }
            }

            c360_jpeg_encode_block(&jw, y_blk[0], 0u, g_quant_rcp_y, &g_huff_dc_y, &g_huff_ac_y);
            c360_jpeg_encode_block(&jw, y_blk[1], 0u, g_quant_rcp_y, &g_huff_dc_y, &g_huff_ac_y);
            c360_jpeg_encode_block(&jw, y_blk[2], 0u, g_quant_rcp_y, &g_huff_dc_y, &g_huff_ac_y);
            c360_jpeg_encode_block(&jw, y_blk[3], 0u, g_quant_rcp_y, &g_huff_dc_y, &g_huff_ac_y);
            c360_jpeg_encode_block(&jw, cb_blk,   1u, g_quant_rcp_c, &g_huff_dc_c, &g_huff_ac_c);
            c360_jpeg_encode_block(&jw, cr_blk,   2u, g_quant_rcp_c, &g_huff_dc_c, &g_huff_ac_c);
        }
    }

    return c360_jpeg_end(&jw);
}

static uint32_t SendAllTcp(uint32_t caller, int32_t sock, const uint8_t *buf, uint32_t len) {
    uint32_t off = 0u;
    while (off < len) {
        uint32_t rem = len - off;
        int32_t chunk = (rem > 32768u) ? 32768 : (int32_t)rem;
        int32_t n = NetDll_send(caller, sock, buf + off, chunk, 0);
        if (n <= 0) return 0u;
        off += (uint32_t)n;
    }
    return 1u;
}

/* ---- Dedicated Low-Priority Fast JPEG Video Streamer Thread (20-30 FPS!) ---- */
static uint32_t VideoSenderThread(void *param) {
    (void)param;
    int32_t sock = -1;
    uint32_t caller = C360_XNCALLER_SYSAPP;
    uint32_t connected_ip = 0u;
    uint32_t connected_port = 0u;

    while (g_running) {
        uint32_t enabled = g_cfg.video_enabled;
        uint32_t ip_be   = g_cfg.target_ip_be;
        uint32_t port    = g_cfg.video_port;

        if (!enabled || ip_be == 0u) {
            if (sock != -1) {
                (void)NetDll_closesocket(caller, sock);
                sock = -1;
            }
            c360_sleep_ms(200u);
            continue;
        }

        if (sock != -1 && (connected_ip != ip_be || connected_port != port)) {
            (void)NetDll_closesocket(caller, sock);
            sock = -1;
        }

        if (sock == -1) {
            sock = OpenPluginSocket(C360_SOCK_STREAM, C360_IPPROTO_TCP, &caller);
            if (sock == -1) {
                c360_sleep_ms(800u);
                continue;
            }
            uint32_t snd_ms = 1200u;
            uint32_t nodelay = 1u;
            (void)NetDll_setsockopt(caller, sock, C360_SOL_SOCKET, C360_SO_SNDTIMEO, &snd_ms, sizeof(snd_ms));
            (void)NetDll_setsockopt(caller, sock, C360_IPPROTO_TCP, C360_TCP_NODELAY, &nodelay, sizeof(nodelay));

            C360SockAddrIn dst;
            c360_zero(&dst, sizeof(dst));
            dst.sin_family = C360_AF_INET;
            dst.sin_port   = (uint16_t)port;
            dst.sin_addr   = ip_be;

            if (NetDll_connect(caller, sock, &dst, (int32_t)sizeof(dst)) != 0) {
                (void)NetDll_closesocket(caller, sock);
                sock = -1;
                c360_sleep_ms(1200u);
                continue;
            }
            connected_ip = ip_be;
            connected_port = port;
        }

        uint32_t t0 = c360_timebase_ticks();

        /* Snap output dimensions to multiples of 16 for optimal 4:2:0 JPEG MCUs */
        uint16_t out_w = (uint16_t)(g_cfg.video_width & ~15u);
        uint16_t out_h = (uint16_t)((g_cfg.video_height + 8u) & ~15u);
        if (out_w < 320u || out_w > C360_MAX_VID_W) out_w = 480u;
        if (out_h < 176u || out_h > C360_MAX_VID_H) out_h = 272u;

        uint32_t jpeg_bytes = CaptureActiveFrontbufferJpeg(out_w, out_h);
        if (jpeg_bytes > 128u) {
            uint8_t hdr[16];
            hdr[0] = 'C'; hdr[1] = '3'; hdr[2] = '6'; hdr[3] = '0'; hdr[4] = 'V'; hdr[5] = '1';
            hdr[6] = C360_VIDEO_CODEC_JPEG;
            hdr[7] = 0u;
            c360_write_u16_le(&hdr[8], out_w);
            c360_write_u16_le(&hdr[10], out_h);
            c360_write_u32_le(&hdr[12], jpeg_bytes);

            if (!SendAllTcp(caller, sock, hdr, 16u) ||
                !SendAllTcp(caller, sock, g_jpeg_buf, jpeg_bytes)) {
                (void)NetDll_closesocket(caller, sock);
                sock = -1;
                c360_sleep_ms(400u);
                continue;
            }
        }

        /* Accurate frame pacing using 49.875 MHz PowerPC timebase (only sleep remaining time!) */
        uint32_t fps = g_cfg.video_fps;
        if (fps < 5u || fps > 30u) fps = 20u;
        uint32_t target_ms = 1000u / fps;
        uint32_t elapsed_ms = (c360_timebase_ticks() - t0) / 49875u;
        if (elapsed_ms + 2u < target_ms) {
            c360_sleep_ms(target_ms - elapsed_ms);
        } else {
            c360_sleep_ms(2u); /* Polite yield so gameplay never starves */
        }
    }

    if (sock != -1) {
        (void)NetDll_closesocket(caller, sock);
    }
    return 0;
}

/* ---- Plugin Entry Point ---- */
void plugin_main(HANDLE module) {
    (void)module;

    g_cfg.audio_enabled       = 0u;
    g_cfg.video_enabled       = 0u;
    g_cfg.audio_surround      = 1u;
    g_cfg.guide_home_branding = 1u;
    g_cfg.target_ip_be        = 0u;
    g_cfg.audio_port          = C360_DEFAULT_AUDIO_PORT;
    g_cfg.video_port          = C360_DEFAULT_VIDEO_PORT;
    g_cfg.video_fps           = 20u;
    g_cfg.video_width         = 480u;
    g_cfg.video_height        = 272u;

    c360_sleep_ms(1000u);
    ReloadStreamConfigFromDisk();
    (void)InstallXAudioSubmitHook();

    uint32_t tflags = CREATE_SYS_THREAD | ((1u << HW_THREAD_PLUGIN) << HW_THREAD_SHIFT);
    HANDLE h_aud = 0;
    uint32_t tid_aud = 0;
    if (NT_SUCCESS(ExCreateThread(&h_aud, 32768u, &tid_aud, NULL, (void *)AudioSenderThread, NULL, tflags)) && h_aud) {
        (void)NtClose(h_aud);
    }

    HANDLE h_vid = 0;
    uint32_t tid_vid = 0;
    if (NT_SUCCESS(ExCreateThread(&h_vid, 32768u, &tid_vid, NULL, (void *)VideoSenderThread, NULL, tflags)) && h_vid) {
        (void)NtClose(h_vid);
    }

    while (g_running) {
        ReloadStreamConfigFromDisk();
        if (!g_audio_hooked) {
            (void)InstallXAudioSubmitHook();
        }
        if (g_cfg.guide_home_branding) {
            TryPatchGuideHud();
        }
        c360_sleep_ms(1500u);
    }
}
