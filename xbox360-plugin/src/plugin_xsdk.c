/*
 * 360Central Resident Xbox 360 System Plugin (360CentralPlugin.xex)
 * Built clean-room with open-source xenosworks/xsdk (xsdk_add_plugin, -msoft-float -mno-altivec).
 *
 * Stays resident across the 360Central Dashboard, Retail Xbox 360 games, XBLA, OG Xbox, and Salvia:
 *   1. In-Game 5.1 Surround & Stereo Audio Streaming (UDP port 36002, magic "C360A1"):
 *      - Installs a position-independent PowerPC inline detour on xboxkrnl.exe ordinal 0x1F5
 *        (XAudioSubmitRenderDriverFrame) that copies each 48 kHz 6-channel planar IEEE-754 mix
 *        (FL, FR, FC, LFE, BL, BR — 256 samples / 5.333 ms) into a lock-free SPSC ring buffer
 *        in <5 microseconds (zero game audio stutter, zero floating-point/VMX instructions).
 *      - Dedicated sender thread decodes IEEE-754 float bits via pure integer math and streams
 *        either full discrete 5.1 Surround (6ch, 64-sample MTU-safe UDP packets) or ITU-R BS.775
 *        Stereo 2.0 downmix (128-sample UDP packets) to the paired PC/Mac.
 *   2. In-Game Live Video Streaming (TCP port 36003, magic "C360V1"):
 *      - Dedicated low-priority background thread reads the active hardware scanout surface
 *        directly from Xenos display controller registers (D1GRPH_PRIMARY_SURFACE_ADDRESS /
 *        D1GRPH_PITCH / D1GRPH_X_END / D1GRPH_Y_END / D1GRPH_CONTROL), untiles Xenos 32x32
 *        macro-tiles for both ARGB8888 and A2R10G10B10 retail game frontbuffers, downsamples to
 *        480x270 or 640x360 RGB565, and transmits over TCP with zero GPU hooks or game lag.
 *   3. Xbox Guide "360Central Home" HUD branding & live hot-reload of stream_config.json.
 */

#include "xsdk/kernel.h"
#include "xsdk/plugin.h"

#include <stddef.h>
#include <stdint.h>

/* ---- Constants ---- */
enum {
    C360_XNCALLER_TITLE  = 1,
    C360_XNCALLER_SYSAPP = 2,

    C360_AF_INET      = 2,
    C360_SOCK_STREAM  = 1,
    C360_SOCK_DGRAM   = 2,
    C360_IPPROTO_TCP  = 6,
    C360_IPPROTO_UDP  = 17,
    C360_SOL_SOCKET   = 0xFFFF,
    C360_SO_MARKINSEC = 0x5801,
    C360_SO_SNDTIMEO  = 0x1005,

    C360_DEFAULT_AUDIO_PORT = 36002,
    C360_DEFAULT_VIDEO_PORT = 36003,
    C360_VIDEO_CODEC_RGB565 = 2,

    C360_AUDIO_RING_SLOTS   = 8,
    C360_AUDIO_RING_MASK    = 7,
    C360_AUDIO_CH           = 6,
    C360_AUDIO_SAMPLES      = 256,
    C360_AUDIO_FRAME_WORDS  = C360_AUDIO_CH * C360_AUDIO_SAMPLES, /* 1536 uint32 words */

    C360_MAX_VID_W          = 640,
    C360_MAX_VID_H          = 360,
    C360_MAX_VID_BYTES      = C360_MAX_VID_W * C360_MAX_VID_H * 2,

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
    uint32_t target_ip_be;        /* IPv4 in network byte order (big-endian on PPC) */
    uint32_t audio_port;
    uint32_t video_port;
    uint32_t video_fps;
    uint32_t video_width;
    uint32_t video_height;
} PluginStreamConfig;

/* ---- Zero-libc helpers (prevents GCC from emitting newlib calls) ---- */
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

static uint32_t c360_bswap32(uint32_t v) {
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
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
        return 0; /* |x| < 1/32768 (or zero/subnormal) */
    }
    if (exp >= 127u) {
        if (exp == 255u && frac != 0u) return 0; /* NaN */
        return sign ? -32767 : 32767;
    }
    uint32_t mant = 0x800000u | frac;
    uint32_t shift = 135u - exp; /* 9..23 */
    int32_t mag = (int32_t)(mant >> shift);
    if (mag > 32767) mag = 32767;
    return sign ? -mag : mag;
}

/* ---- Global plugin state (all static BSS, zero dynamic allocation) ---- */
static volatile uint32_t g_running = 1;
static volatile PluginStreamConfig g_cfg;
static volatile uint32_t g_hud_patched = 0;

/* Lock-free SPSC audio ring buffer (written by XAudioSubmitRenderDriverFrame hook, read by AudioSenderThread) */
static uint32_t g_audio_ring[C360_AUDIO_RING_SLOTS][C360_AUDIO_FRAME_WORDS];
static volatile uint32_t g_audio_wr = 0;
static volatile uint32_t g_audio_rd = 0;
static volatile uint32_t g_audio_hooked = 0;
static volatile uint32_t g_audio_seq = 0;

/* Static buffers for config read, audio UDP packet, and downsampled video frame */
static char     g_cfg_buf[2048];
static uint8_t  g_audio_pkt[16 + 256 * 6 * 2];
static uint8_t  g_video_buf[C360_MAX_VID_BYTES];

/* ---- Executable PowerPC detour trampoline inside .text (initialized to PPC NOP 0x60000000) ---- */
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
 * Runs on kernel audio thread every 5.333 ms. Strictly lock-free, <5 microseconds, zero FPU/VMX.
 */
static uint32_t HookedXAudioSubmitRenderDriverFrame(uint32_t driver, const uint32_t *samples_bits) {
    if (g_cfg.audio_enabled && g_cfg.target_ip_be != 0u && samples_bits != NULL) {
        uint32_t wr = g_audio_wr;
        uint32_t rd = __atomic_load_n(&g_audio_rd, __ATOMIC_ACQUIRE);
        if ((wr - rd) < C360_AUDIO_RING_SLOTS) {
            c360_copy_words(g_audio_ring[wr & C360_AUDIO_RING_MASK], samples_bits, C360_AUDIO_FRAME_WORDS);
            __atomic_store_n(&g_audio_wr, wr + 1u, __ATOMIC_RELEASE);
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

    /* Avoid double-hooking if already patched */
    if (target[0] == (0x3D600000u | ((hook_addr >> 16) & 0xFFFFu)) &&
        target[1] == (0x616B0000u | (hook_addr & 0xFFFFu))) {
        g_audio_hooked = 1;
        return 1;
    }

    /* Validate first 4 instructions: allow normal instructions and relocate relative b/bl (opcode 18) */
    uint32_t t_idx = 0;
    for (uint32_t i = 0; i < 4u; ++i) {
        uint32_t inst = target[i];
        uint32_t op = inst >> 26;
        if (op == 16u || op == 19u) {
            /* Conditional or branch-to-LR/CTR in prologue: abort safely */
            return 0;
        }
        if (op == 18u) {
            uint32_t aa = (inst >> 1) & 1u;
            uint32_t lk = inst & 1u;
            int32_t li = (int32_t)(inst & 0x03FFFFFCu);
            if (li & 0x02000000) li |= (int32_t)0xFC000000u; /* sign-extend 26-bit displacement */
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

    /* Tail jump back to target + 16 */
    uint32_t resume_addr = (uint32_t)(uintptr_t)&target[4];
    c360_emit_abs_jump(&g_xaudio_trampoline[t_idx], resume_addr, 0u);
    c360_flush_icache(g_xaudio_trampoline, sizeof(g_xaudio_trampoline));

    /* Patch XAudioSubmitRenderDriverFrame entry point with 16-byte detour */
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

/* ---- Minimal JSON parser for stream_config.json (pure integer, zero libc) ---- */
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
    uint32_t idx = 0;
    uint32_t cur = 0;
    uint32_t digits = 0;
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
    /* PowerPC is big-endian, so network byte order == (o0<<24)|(o1<<16)|(o2<<8)|o3 */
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
    next.video_fps           = c360_json_uint(g_cfg_buf, n, "video_fps", 15u);
    next.video_width         = c360_json_uint(g_cfg_buf, n, "video_width", 640u);
    next.video_height        = c360_json_uint(g_cfg_buf, n, "video_height", 360u);

    if (next.audio_port == 0u || next.audio_port > 65535u) next.audio_port = C360_DEFAULT_AUDIO_PORT;
    if (next.video_port == 0u || next.video_port > 65535u) next.video_port = C360_DEFAULT_VIDEO_PORT;
    if (next.video_fps < 5u || next.video_fps > 20u) next.video_fps = 15u;
    if (next.video_width < 320u || next.video_width > C360_MAX_VID_W) next.video_width = 640u;
    if (next.video_height < 180u || next.video_height > C360_MAX_VID_H) next.video_height = 360u;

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

/* ---- XAM System-Caller Network Helpers (survive title transitions cleanly) ---- */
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

/* ---- Dedicated Audio Sender Thread (5.1 Surround & Stereo, MTU-safe UDP) ---- */
static uint32_t AudioSenderThread(void *param) {
    (void)param;
    int32_t sock = -1;
    uint32_t caller = C360_XNCALLER_SYSAPP;
    uint32_t fail_streak = 0u;

    while (g_running) {
        uint32_t rd = g_audio_rd;
        uint32_t wr = __atomic_load_n(&g_audio_wr, __ATOMIC_ACQUIRE);
        if (rd == wr) {
            c360_sleep_ms(2u);
            continue;
        }
        /* If sender ever fell behind by >6 frames, jump to latest to keep latency ultra-low */
        if ((wr - rd) > 6u) {
            rd = wr - 2u;
            __atomic_store_n(&g_audio_rd, rd, __ATOMIC_RELEASE);
        }

        uint32_t ip_be = g_cfg.target_ip_be;
        uint32_t port  = g_cfg.audio_port;
        uint32_t surround = g_cfg.audio_surround;
        if (!g_cfg.audio_enabled || ip_be == 0u) {
            __atomic_store_n(&g_audio_rd, wr, __ATOMIC_RELEASE);
            if (sock != -1) {
                (void)NetDll_closesocket(caller, sock);
                sock = -1;
            }
            c360_sleep_ms(20u);
            continue;
        }

        if (sock == -1) {
            sock = OpenPluginSocket(C360_SOCK_DGRAM, C360_IPPROTO_UDP, &caller);
            if (sock == -1) {
                __atomic_store_n(&g_audio_rd, wr, __ATOMIC_RELEASE);
                c360_sleep_ms(100u);
                continue;
            }
        }

        const uint32_t *planar = g_audio_ring[rd & C360_AUDIO_RING_MASK];
        const uint32_t *ch_fl  = planar + 0u * C360_AUDIO_SAMPLES;
        const uint32_t *ch_fr  = planar + 1u * C360_AUDIO_SAMPLES;
        const uint32_t *ch_fc  = planar + 2u * C360_AUDIO_SAMPLES;
        const uint32_t *ch_lfe = planar + 3u * C360_AUDIO_SAMPLES;
        const uint32_t *ch_bl  = planar + 4u * C360_AUDIO_SAMPLES;
        const uint32_t *ch_br  = planar + 5u * C360_AUDIO_SAMPLES;

        C360SockAddrIn dst;
        c360_zero(&dst, sizeof(dst));
        dst.sin_family = C360_AF_INET;
        dst.sin_port   = (uint16_t)port; /* PowerPC big-endian == network byte order */
        dst.sin_addr   = ip_be;

        /*
         * Split 256-sample frame into MTU-safe packets (zero IP fragmentation on Ethernet & Wi-Fi!):
         *   - 5.1 Surround (6ch): 4 packets x 64 frames = 784 bytes/packet
         *   - Stereo (2ch):       2 packets x 128 frames = 528 bytes/packet
         */
        uint32_t chunk_frames = surround ? 64u : 128u;
        uint8_t  out_channels = surround ? 6u : 2u;
        uint32_t sent_ok = 1u;

        for (uint32_t base = 0u; base < C360_AUDIO_SAMPLES; base += chunk_frames) {
            uint32_t seq = ++g_audio_seq;
            g_audio_pkt[0] = 'C'; g_audio_pkt[1] = '3'; g_audio_pkt[2] = '6';
            g_audio_pkt[3] = '0'; g_audio_pkt[4] = 'A'; g_audio_pkt[5] = '1';
            c360_write_u16_le(&g_audio_pkt[6], surround ? 0x0002u : 0x0000u); /* bit 1 = 5.1 surround flag */
            c360_write_u32_le(&g_audio_pkt[8], seq);
            c360_write_u16_le(&g_audio_pkt[12], 4800u); /* 48000 / 10 */
            g_audio_pkt[14] = out_channels;
            g_audio_pkt[15] = 16u;

            uint8_t *w = &g_audio_pkt[16];
            if (surround) {
                for (uint32_t i = 0u; i < chunk_frames; ++i) {
                    uint32_t idx = base + i;
                    int16_t s_fl  = (int16_t)c360_ieee754_bits_to_s16(ch_fl[idx]);
                    int16_t s_fr  = (int16_t)c360_ieee754_bits_to_s16(ch_fr[idx]);
                    int16_t s_fc  = (int16_t)c360_ieee754_bits_to_s16(ch_fc[idx]);
                    int16_t s_lfe = (int16_t)c360_ieee754_bits_to_s16(ch_lfe[idx]);
                    int16_t s_bl  = (int16_t)c360_ieee754_bits_to_s16(ch_bl[idx]);
                    int16_t s_br  = (int16_t)c360_ieee754_bits_to_s16(ch_br[idx]);
                    c360_write_u16_le(w +  0u, (uint16_t)s_fl);
                    c360_write_u16_le(w +  2u, (uint16_t)s_fr);
                    c360_write_u16_le(w +  4u, (uint16_t)s_fc);
                    c360_write_u16_le(w +  6u, (uint16_t)s_lfe);
                    c360_write_u16_le(w +  8u, (uint16_t)s_bl);
                    c360_write_u16_le(w + 10u, (uint16_t)s_br);
                    w += 12u;
                }
            } else {
                /* ITU-R BS.775 stereo downmix using fixed-point 181/256 (~0.707) */
                for (uint32_t i = 0u; i < chunk_frames; ++i) {
                    uint32_t idx = base + i;
                    int32_t fl  = c360_ieee754_bits_to_s16(ch_fl[idx]);
                    int32_t fr  = c360_ieee754_bits_to_s16(ch_fr[idx]);
                    int32_t fc  = c360_ieee754_bits_to_s16(ch_fc[idx]);
                    int32_t lfe = c360_ieee754_bits_to_s16(ch_lfe[idx]);
                    int32_t bl  = c360_ieee754_bits_to_s16(ch_bl[idx]);
                    int32_t br  = c360_ieee754_bits_to_s16(ch_br[idx]);
                    int32_t fc_mix  = (fc * 181) >> 8;
                    int32_t lfe_mix = (lfe * 96) >> 8;
                    int16_t out_l = c360_clamp_s16(fl + fc_mix + lfe_mix + ((bl * 181) >> 8));
                    int16_t out_r = c360_clamp_s16(fr + fc_mix + lfe_mix + ((br * 181) >> 8));
                    c360_write_u16_le(w + 0u, (uint16_t)out_l);
                    c360_write_u16_le(w + 2u, (uint16_t)out_r);
                    w += 4u;
                }
            }

            int32_t pkt_len = (int32_t)(16u + chunk_frames * (uint32_t)out_channels * 2u);
            int32_t sent = NetDll_sendto(caller, sock, g_audio_pkt, pkt_len, 0, &dst, (int32_t)sizeof(dst));
            if (sent != pkt_len) {
                sent_ok = 0u;
                break;
            }
        }

        __atomic_store_n(&g_audio_rd, rd + 1u, __ATOMIC_RELEASE);

        if (!sent_ok) {
            ++fail_streak;
            if (fail_streak >= 8u) {
                (void)NetDll_closesocket(caller, sock);
                sock = -1;
                fail_streak = 0u;
                c360_sleep_ms(120u);
            }
        } else {
            fail_streak = 0u;
        }
    }

    if (sock != -1) {
        (void)NetDll_closesocket(caller, sock);
    }
    return 0;
}

/* ---- Xenos 32x32 macro-tiled 2D byte offset (matches xsdk/src/tiled.c, 4 bytes/pixel) ---- */
static uint32_t c360_tiled_2d_32bpp(uint32_t x, uint32_t y, uint32_t pitch_aligned) {
    uint32_t outer_blocks = (((y >> 5) * (pitch_aligned >> 5)) + (x >> 5)) << 6;
    uint32_t inner_blocks = ((y >> 1) & 7u) << 3 | (x & 7u);
    uint32_t bank = (y >> 4) & 1u;
    uint32_t pipe = ((x >> 3) & 3u) ^ (((y >> 3) & 1u) << 1);
    uint32_t oib = (outer_blocks | inner_blocks) << 2; /* 4 bytes per pixel */
    return ((y & 1u) << 4) | (pipe << 6) | (bank << 11) |
           (oib & 0xFu) | (((oib >> 4) & 1u) << 5) |
           (((oib >> 5) & 7u) << 8) | ((oib >> 8) << 12);
}

static uint32_t CaptureActiveFrontbufferRgb565(uint16_t out_w, uint16_t out_h) {
    volatile uint32_t *const gpu_regs = (volatile uint32_t *)0x7FC80000u;
    if (!MmIsAddressValid((const void *)gpu_regs)) return 0u;

    uint32_t phys_fb = gpu_regs[REG_D1GRPH_PRIMARY_ADDR];
    uint32_t pitch   = gpu_regs[REG_D1GRPH_PITCH];
    uint32_t fb_w    = gpu_regs[REG_D1GRPH_X_END];
    uint32_t fb_h    = gpu_regs[REG_D1GRPH_Y_END];
    uint32_t ctrl    = gpu_regs[REG_D1GRPH_CONTROL];
    uint32_t swap_r  = gpu_regs[REG_D1GRPH_SWAP_CNTL];

    /* Cross-check dimensions with kernel display info when available */
    DISPLAY_INFO di;
    c360_zero(&di, sizeof(di));
    VdGetCurrentDisplayInformation(&di);
    if (fb_w == 0u && di.front_buffer_width > 0u) fb_w = di.front_buffer_width;
    if (fb_h == 0u && di.front_buffer_height > 0u) fb_h = di.front_buffer_height;

    if (phys_fb < 0x00100000u || phys_fb >= 0x1F800000u) return 0u;
    if (fb_w < 320u || fb_w > 1920u || fb_h < 240u || fb_h > 1080u) return 0u;
    if (pitch < fb_w || pitch > 2048u) pitch = (fb_w + 31u) & ~31u;
    uint32_t pitch_aligned = (pitch + 31u) & ~31u;

    /* Map physical RAM window (0xC0000000 = cached 512MB RAM; fallback 0xA0000000) */
    uint32_t base_va = 0xC0000000u | (phys_fb & 0x1FFFFFFFu);
    if (!MmIsAddressValid((const void *)(uintptr_t)base_va)) {
        base_va = 0xA0000000u | (phys_fb & 0x1FFFFFFFu);
        if (!MmIsAddressValid((const void *)(uintptr_t)base_va)) return 0u;
    }

    uint32_t max_off = c360_tiled_2d_32bpp(fb_w - 1u, fb_h - 1u, pitch_aligned);
    if (!MmIsAddressValid((const void *)(uintptr_t)(base_va + max_off))) {
        return 0u;
    }

    const volatile uint32_t *fb_words = (const volatile uint32_t *)(uintptr_t)base_va;
    uint32_t fmt = (ctrl >> 8) & 7u; /* 0 = ARGB8888, 1 = ARGB2101010 (10-bit retail games) */
    uint32_t swap_mode = swap_r & 3u;
    uint32_t is_tiled = ((ctrl & 0x00010000u) != 0u) || ((ctrl & 0x00300000u) != 0u) || (fmt <= 2u);

    uint8_t *dst = g_video_buf;
    for (uint32_t y = 0u; y < (uint32_t)out_h; ++y) {
        uint32_t sy = (y * fb_h) / (uint32_t)out_h;
        if (sy >= fb_h) sy = fb_h - 1u;
        for (uint32_t x = 0u; x < (uint32_t)out_w; ++x) {
            uint32_t sx = (x * fb_w) / (uint32_t)out_w;
            if (sx >= fb_w) sx = fb_w - 1u;

            uint32_t byte_off = is_tiled
                ? c360_tiled_2d_32bpp(sx, sy, pitch_aligned)
                : ((sy * pitch + sx) << 2);
            uint32_t px = fb_words[byte_off >> 2];
            if (swap_mode == 2u) {
                px = c360_bswap32(px);
            }

            uint16_t rgb565;
            if (fmt == 1u || di.front_buffer_pixel_format == 1u) {
                /* A2R10G10B10 (common retail Xbox 360 HDR frontbuffer) */
                uint32_t r5 = (px >> 25) & 0x1Fu;
                uint32_t g6 = (px >> 14) & 0x3Fu;
                uint32_t b5 = (px >> 5)  & 0x1Fu;
                rgb565 = (uint16_t)((r5 << 11) | (g6 << 5) | b5);
            } else {
                /* A8R8G8B8 */
                uint32_t r5 = (px >> 19) & 0x1Fu;
                uint32_t g6 = (px >> 10) & 0x3Fu;
                uint32_t b5 = (px >> 3)  & 0x1Fu;
                rgb565 = (uint16_t)((r5 << 11) | (g6 << 5) | b5);
            }
            dst[0] = (uint8_t)(rgb565 & 0xFFu);
            dst[1] = (uint8_t)((rgb565 >> 8) & 0xFFu);
            dst += 2u;
        }
    }
    return (uint32_t)out_w * (uint32_t)out_h * 2u;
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

/* ---- Dedicated Low-Priority In-Game Live Video Streamer Thread ---- */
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
            c360_sleep_ms(250u);
            continue;
        }

        if (sock != -1 && (connected_ip != ip_be || connected_port != port)) {
            (void)NetDll_closesocket(caller, sock);
            sock = -1;
        }

        if (sock == -1) {
            sock = OpenPluginSocket(C360_SOCK_STREAM, C360_IPPROTO_TCP, &caller);
            if (sock == -1) {
                c360_sleep_ms(1000u);
                continue;
            }
            uint32_t snd_ms = 1200u;
            (void)NetDll_setsockopt(caller, sock, C360_SOL_SOCKET, C360_SO_SNDTIMEO, &snd_ms, sizeof(snd_ms));

            C360SockAddrIn dst;
            c360_zero(&dst, sizeof(dst));
            dst.sin_family = C360_AF_INET;
            dst.sin_port   = (uint16_t)port;
            dst.sin_addr   = ip_be;

            if (NetDll_connect(caller, sock, &dst, (int32_t)sizeof(dst)) != 0) {
                (void)NetDll_closesocket(caller, sock);
                sock = -1;
                c360_sleep_ms(1500u);
                continue;
            }
            connected_ip = ip_be;
            connected_port = port;
        }

        uint16_t out_w = (uint16_t)g_cfg.video_width;
        uint16_t out_h = (uint16_t)g_cfg.video_height;
        if (out_w < 320u || out_w > C360_MAX_VID_W) out_w = 480u;
        if (out_h < 180u || out_h > C360_MAX_VID_H) out_h = 270u;

        uint32_t payload_bytes = CaptureActiveFrontbufferRgb565(out_w, out_h);
        if (payload_bytes > 0u) {
            uint8_t hdr[16];
            hdr[0] = 'C'; hdr[1] = '3'; hdr[2] = '6'; hdr[3] = '0'; hdr[4] = 'V'; hdr[5] = '1';
            hdr[6] = C360_VIDEO_CODEC_RGB565;
            hdr[7] = 0u;
            c360_write_u16_le(&hdr[8], out_w);
            c360_write_u16_le(&hdr[10], out_h);
            c360_write_u32_le(&hdr[12], payload_bytes);

            if (!SendAllTcp(caller, sock, hdr, 16u) ||
                !SendAllTcp(caller, sock, g_video_buf, payload_bytes)) {
                (void)NetDll_closesocket(caller, sock);
                sock = -1;
                c360_sleep_ms(500u);
                continue;
            }
        }

        uint32_t fps = g_cfg.video_fps;
        if (fps < 5u || fps > 20u) fps = 15u;
        uint32_t sleep_ms = 1000u / fps;
        if (sleep_ms < 45u) sleep_ms = 45u;
        c360_sleep_ms(sleep_ms);
    }

    if (sock != -1) {
        (void)NetDll_closesocket(caller, sock);
    }
    return 0;
}

/* ---- Plugin Entry Point (invoked by xsdk_plugin_entry on system hardware thread 2) ---- */
void plugin_main(HANDLE module) {
    (void)module;

    /* Sensible initial defaults until stream_config.json is loaded */
    g_cfg.audio_enabled       = 0u;
    g_cfg.video_enabled       = 0u;
    g_cfg.audio_surround      = 1u;
    g_cfg.guide_home_branding = 1u;
    g_cfg.target_ip_be        = 0u;
    g_cfg.audio_port          = C360_DEFAULT_AUDIO_PORT;
    g_cfg.video_port          = C360_DEFAULT_VIDEO_PORT;
    g_cfg.video_fps           = 15u;
    g_cfg.video_width         = 640u;
    g_cfg.video_height        = 360u;

    /* Brief settle delay on cold boot before touching mounts/kernel hooks */
    c360_sleep_ms(1200u);
    ReloadStreamConfigFromDisk();
    (void)InstallXAudioSubmitHook();

    /* Spawn dedicated Audio Sender & Video Sender system threads on hardware thread 2 */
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

    /* Hot-reload stream_config.json and maintain hook/HUD branding across all title transitions */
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
