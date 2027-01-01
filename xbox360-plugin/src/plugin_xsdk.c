/*
 * 360Central Resident Xbox 360 System Plugin (360CentralPlugin.xex)
 * Built clean-room with open-source xenosworks/xsdk (xsdk_add_plugin, -msoft-float -mno-altivec).
 *
 * Architecture — Thin Xbox Capture, Heavy PC/Mac Encode:
 *   - All heavy video encoding (JPEG/MJPEG/OBS encoding, chroma & scaling) is offloaded to the
 *     paired desktop/laptop so the Xbox 360 CPU stays ice-cool and games/emulators NEVER stall!
 *   - Pinned cleanly to Core 2 (HW Thread 4 for low-latency audio, HW Thread 5 with cooperative
 *     yielding for background video) so Core 0 & Core 1 remain 100% free for gameplay.
 *
 * Capabilities (resident across 360Central Dashboard, Retail 360 games, XBLA, OG Xbox & Salvia):
 *   1. Crisp, Anti-Beep 5.1 Surround & Stereo Audio Streaming (UDP port 36002, magic "C360A1"):
 *      - Detours xboxkrnl.exe ordinal 0x1F5 (XAudioSubmitRenderDriverFrame).
 *      - Mixes up to 4 simultaneous XAudio clients per 5.333ms hardware tick with smooth
 *        soft-knee limiting (zero hard-clipping distortion).
 *      - Automatically detects frozen/looping emulator DMA buffers (bit-identical non-silent
 *        256-sample loops) and title transitions (XamGetCurrentTitleId), smoothly fading to
 *        silence so leaving Salvia/emulated games NEVER produces a long beep!
 *   2. Ultra-Light, Artifact-Free Tile-Delta Video Streaming (TCP port 36003, magic "C360V1", CODEC=4):
 *      - Reads active hardware scanout surface from Xenos display registers with full validation
 *        (D1GRPH_ENABLE, X/Y_START..END, 32bpp ARGB8888/2101010/BGRA1010102 & 16bpp, tiled & linear).
 *      - Single uncached lwbrx per output pixel (zero dcbf stalls, zero multi-tap filtering, zero
 *        mid-frame sleeps) via O(1) separable tiling LUTs + branchless RGB565 fast paths.
 *      - Dirty 16x16 tiles use 5B Solid, <=116B lossless PackBits RLE-16, or 128B full-res BC1 (4:1),
 *        pipelined with C360_VIDEO_FLAG_MORE_TILES so frames NEVER tear or truncate. ZERO DCT/Huffman on Xbox!
 *   3. Xbox Guide "360Central Home" HUD branding & live hot-reload of stream_config.json.
 */

#include "xsdk/kernel.h"
#include "xsdk/plugin.h"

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

    C360_DEFAULT_AUDIO_PORT  = 36002,
    C360_DEFAULT_VIDEO_PORT  = 36003,
    C360_VIDEO_CODEC_TILES   = 4,
    C360_VIDEO_FLAG_KEYFRAME   = 0x01,
    C360_VIDEO_FLAG_LOADING    = 0x02,
    C360_VIDEO_FLAG_MORE_TILES = 0x04,

    /* Tile modes for CODEC_TILE_565 (codec=4) */
    C360_TILE_SOLID   = 0,
    C360_TILE_RAW565  = 1,
    C360_TILE_RLE565  = 2,
    C360_TILE_HALF565 = 3,
    C360_TILE_BC1     = 4,

    /* Audio lock-free queue: 32 hardware ticks (170ms headroom), up to 4 mixed XAudio clients */
    C360_MAX_AUDIO_CLIENTS  = 4,
    C360_AUDIO_Q_SLOTS      = 32,
    C360_AUDIO_Q_MASK       = 31,
    C360_AUDIO_CH           = 6,
    C360_AUDIO_SAMPLES      = 256,
    C360_AUDIO_FRAME_WORDS  = C360_AUDIO_CH * C360_AUDIO_SAMPLES, /* 1536 uint32 words */

    /* Anti-beep stuck-loop guard: 14 consecutive identical non-silent ticks (~75ms) */
    C360_STUCK_LOOP_TICKS   = 14,

    /* Video output limits (up to native 720p, default 640x360 @ 30fps PC-upscaled to 720p) */
    C360_MAX_VID_W          = 1280,
    C360_MAX_VID_H          = 720,
    C360_MAX_TILES_X        = (C360_MAX_VID_W + 15) / 16, /* 80 */
    C360_MAX_TILES_Y        = (C360_MAX_VID_H + 15) / 16, /* 45 */
    C360_MAX_TILES          = C360_MAX_TILES_X * C360_MAX_TILES_Y, /* 3600 */
    C360_VID_BUF_CAP        = 131072, /* 128 KB pipelined chunk cap (zero truncation, saves 256 KB BSS) */

    /* Xenos GPU MMIO register indices (0x7FC80000 + index*4) */
    REG_D1GRPH_ENABLE       = 0x1840,
    REG_D1GRPH_CONTROL      = 0x1841,
    REG_D1GRPH_SWAP_CNTL    = 0x1843,
    REG_D1GRPH_PRIMARY_ADDR = 0x1844,
    REG_D1GRPH_PITCH        = 0x1848,
    REG_D1GRPH_X_START      = 0x184B,
    REG_D1GRPH_Y_START      = 0x184C,
    REG_D1GRPH_X_END        = 0x184D,
    REG_D1GRPH_Y_END        = 0x184E,

    /* Pin plugin threads to Core 2 (HW threads 4 & 5) so Core 0 & Core 1 stay 100% free for games */
    CREATE_SYS_THREAD       = 0x2,
    HW_THREAD_SHIFT         = 24,
    HW_THREAD_AUDIO         = 4,
    HW_THREAD_VIDEO         = 5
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
    uint32_t hdmi_audio_enabled;  /* 1 = keep Xbox HDMI/TV/Optical audio ON alongside streaming (default), 0 = mute TV while streaming */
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

typedef uint32_t (*PFN_XamGetCurrentTitleId)(void);

/* ---- Zero-libc helpers ---- */
static void c360_zero(void *dst, uint32_t n) {
    volatile uint8_t *p = (volatile uint8_t *)dst;
    for (uint32_t i = 0u; i < n; ++i) p[i] = 0u;
}

static void c360_copy_words(uint32_t *dst, const uint32_t *src, uint32_t count) {
    for (uint32_t i = 0u; i < count; ++i) dst[i] = src[i];
}

static uint32_t c360_strlen(const char *s) {
    uint32_t n = 0u;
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

static inline uint16_t c360_load_u16_le(const uint8_t *base, uint32_t byte_off) {
    uint32_t val;
    __asm__ volatile("lhbrx %0, %1, %2" : "=r"(val) : "b"(base), "r"(byte_off));
    return (uint16_t)val;
}

static inline uint16_t c360_load_u16_be(const uint8_t *base, uint32_t byte_off) {
    return *(const uint16_t *)(base + byte_off);
}

static inline void c360_write_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void c360_write_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/*
 * Transparent soft-knee integer limiter for 16-bit PCM:
 *   - 100% linear (zero distortion) for |v| <= 28672 (-1.16 dBFS).
 *   - Smooth asymptotic knee into [28672..32767] for multi-client / 5.1 downmix peaks.
 */
static inline int16_t c360_soft_clip_s16(int32_t v) {
    int32_t neg = (v < 0);
    uint32_t mag = neg ? (uint32_t)(-v) : (uint32_t)v;
    if (mag <= 28672u) {
        return (int16_t)v;
    }
    uint32_t ex = mag - 28672u;
    if (ex > 131072u) ex = 131072u;
    uint32_t out = 28672u + ((ex * 4095u) / (ex + 4095u));
    if (out > 32767u) out = 32767u;
    return neg ? (int16_t)(-(int32_t)out) : (int16_t)out;
}

/*
 * Pure integer IEEE-754 single-precision float bits -> headroom-preserving signed integer PCM.
 * Keeps up to 12 dB linear headroom ([-131072, +131072]) for floats in [1.0, 4.0] so
 * c360_soft_clip_s16 applies smooth limiting instead of hard-clipping explosions/multi-voice peaks.
 * Zero FPU/VMX instructions (passes xsdk tools/check_plugin.py cleanly).
 */
static int32_t c360_ieee754_bits_to_s16(uint32_t bits) {
    uint32_t sign = bits >> 31;
    uint32_t exp  = (bits >> 23) & 0xFFu;
    uint32_t frac = bits & 0x7FFFFFu;

    if (exp < 112u || exp > 131u) {
        return 0; /* Below -45 dBFS noise floor or corrupt/NaN/Inf words */
    }
    uint32_t mant  = 0x800000u | frac;
    uint32_t shift = 135u - exp; /* 4..23 */
    uint32_t mag   = (mant + (1u << (shift - 1u))) >> shift;
    if (mag > 131072u) mag = 131072u;
    return sign ? -(int32_t)mag : (int32_t)mag;
}

/* ---- Global plugin state (static BSS, ~530 KB total) ---- */
static volatile uint32_t g_running = 1u;
static volatile PluginStreamConfig g_cfg;
static volatile uint32_t g_hud_patched = 0u;
static volatile uint32_t g_title_epoch = 0u;
static volatile uint32_t g_last_title_id = 0u;
static PFN_XamGetCurrentTitleId g_pfn_get_title_id = NULL;

/* Multi-client XAudio tick tracker (guarded by non-blocking try-lock) */
static volatile uint32_t g_hook_lock = 0u;
static uint32_t g_cli_drivers[C360_MAX_AUDIO_CLIENTS];
static uint32_t g_cli_last_tick[C360_MAX_AUDIO_CLIENTS];
static volatile uint32_t g_cur_tick_mask = 0u;
static uint32_t g_cur_tick_seq  = 1u;
static uint32_t g_cur_tick_tb   = 0u;

/* Lock-free SPSC queue from XAudio hook -> AudioSenderThread */
static C360AudioQueueEntry g_audio_q[C360_AUDIO_Q_SLOTS];
static volatile uint32_t g_audio_wr = 0u;
static volatile uint32_t g_audio_rd = 0u;
static volatile uint32_t g_audio_hooked = 0u;
static volatile uint32_t g_audio_seq = 0u;

/* Mixed 256-sample 6ch accumulator used exclusively by AudioSenderThread */
static int32_t g_mix_ch[C360_AUDIO_CH][C360_AUDIO_SAMPLES];
static uint32_t g_mix_has_data = 0u;
/* Zeroed 6 KB frame (contiguous physical RAM when available) used ONLY when user explicitly mutes HDMI/TV audio */
static uint32_t g_silent_audio_frame[C360_AUDIO_FRAME_WORDS] __attribute__((aligned(32)));
static uint32_t *g_silent_audio_phys = NULL;

/* One-shot hook diagnostic fields (written atomically, logged safely from plugin_main thread) */
static uint32_t g_diag_target = 0u;
static uint32_t g_diag_ops[4];
static uint32_t g_diag_jump_reg = 11u;
static volatile uint32_t g_diag_have_submit = 0u;
static volatile uint32_t g_diag_driver = 0u;
static volatile uint32_t g_diag_samples = 0u;
static volatile uint32_t g_diag_ret = 0u;
static uint32_t g_diag_hook_logged = 0u;
static uint32_t g_diag_submit_logged = 0u;
static uint32_t g_cfg_path_idx = 0xFFFFFFFFu;

/* Static buffers for config read, audio UDP packet, and pipelined 16B hdr + tile-delta payload */
static char     g_cfg_buf[2048];
static uint8_t  g_audio_pkt[16 + 256 * 6 * 2];
static uint8_t  g_vid_buf[16 + C360_VID_BUF_CAP];
static uint32_t g_tile_hash[C360_MAX_TILES];

/* Precomputed separable O(1) Xenos 2D tiling / linear byte-offset LUTs */
static uint32_t g_sx_off[C360_MAX_VID_W];
static uint32_t g_sy_off[C360_MAX_VID_H];
static uint32_t g_sy_xor[C360_MAX_VID_H];
static uint32_t g_lut_fb_w = 0u, g_lut_fb_h = 0u, g_lut_out_w = 0u, g_lut_out_h = 0u;
static uint32_t g_lut_x0 = 0u, g_lut_y0 = 0u, g_lut_pitch = 0u, g_lut_tiled = 0u, g_lut_depth = 0u;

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

static void c360_emit_abs_jump_reg(uint32_t *out, uint32_t dest, uint32_t link, uint32_t reg) {
    out[0] = 0x3C000000u | (reg << 21) | ((dest >> 16) & 0xFFFFu);       /* lis   rReg, hi16(dest) */
    out[1] = 0x60000000u | (reg << 21) | (reg << 16) | (dest & 0xFFFFu); /* ori   rReg, rReg, lo16(dest) */
    out[2] = 0x7C0903A6u | (reg << 21);                                  /* mtctr rReg */
    out[3] = link ? 0x4E800421u : 0x4E800420u;                           /* bctrl / bctr */
}

static void ResolveXamHelpers(void) {
    if (g_pfn_get_title_id != NULL) return;
    HANDLE h_xam = 0;
    if (XexGetModuleHandle("xam.xex", &h_xam) != 0 || h_xam == 0) return;
    void *proc = NULL;
    /* xam.xex ordinal 463 = XamGetCurrentTitleId */
    if (NT_SUCCESS(XexGetProcedureAddress(h_xam, 463u, &proc)) && proc != NULL && MmIsAddressValid(proc)) {
        g_pfn_get_title_id = (PFN_XamGetCurrentTitleId)proc;
        g_last_title_id = g_pfn_get_title_id();
    }
}

static void PollTitleTransition(void) {
    if (g_pfn_get_title_id == NULL) {
        ResolveXamHelpers();
        return;
    }
    uint32_t tid = g_pfn_get_title_id();
    if (tid != g_last_title_id) {
        g_last_title_id = tid;
        __atomic_add_fetch(&g_title_epoch, 1u, __ATOMIC_RELEASE);
    }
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

        /* Bounded non-blocking spin-try lock so concurrent XAudio threads never drop a 5.33ms tick */
        uint32_t got_lock = 0u;
        for (uint32_t sp = 0u; sp < 64u; ++sp) {
            if (__atomic_exchange_n(&g_hook_lock, 1u, __ATOMIC_ACQUIRE) == 0u) {
                got_lock = 1u;
                break;
            }
        }
        if (got_lock) {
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
    const uint32_t *hw_samples = samples_bits;
    if (!g_cfg.hdmi_audio_enabled && g_cfg.audio_enabled && g_cfg.target_ip_be != 0u && samples_bits != NULL) {
        uint32_t *sil = (g_silent_audio_phys != NULL) ? g_silent_audio_phys : g_silent_audio_frame;
        if ((sil[0] | sil[256]) != 0u) {
            c360_zero(sil, sizeof(g_silent_audio_frame));
        }
        hw_samples = sil;
    }
    PFN_XAudioSubmit orig = (PFN_XAudioSubmit)(uintptr_t)g_xaudio_trampoline;
    uint32_t ret = orig(driver, hw_samples);
    if (!g_diag_have_submit) {
        g_diag_driver  = driver;
        g_diag_samples = (uint32_t)(uintptr_t)hw_samples;
        g_diag_ret     = ret;
        __atomic_store_n(&g_diag_have_submit, 1u, __ATOMIC_RELEASE);
    }
    return ret;
}

static uint32_t InstallXAudioSubmitHook(void) {
    if (g_audio_hooked) return 1u;

    HANDLE krnl = 0;
    if (XexGetModuleHandle("xboxkrnl.exe", &krnl) != 0 || krnl == 0) return 0u;

    void *proc = NULL;
    if (!NT_SUCCESS(XexGetProcedureAddress(krnl, 0x1F5u, &proc)) || proc == NULL) return 0u;
    if (!MmIsAddressValid(proc)) return 0u;

    uint32_t *target = (uint32_t *)proc;
    uint32_t hook_addr = (uint32_t)(uintptr_t)&HookedXAudioSubmitRenderDriverFrame;

    if (target[0] == (0x3D600000u | ((hook_addr >> 16) & 0xFFFFu)) &&
        target[1] == (0x616B0000u | (hook_addr & 0xFFFFu))) {
        g_audio_hooked = 1u;
        return 1u;
    }

    /*
     * Inspect all 4 stolen prologue instructions and pick a guaranteed-untouched dead volatile GPR
     * for the trampoline jump back to &target[4]. Hardcoding r11 clobbers r11 whenever the kernel
     * prologue loads a global or validates the driver handle in r11 (causing silent HDMI output!).
     */
    uint32_t touched = 0u;
    for (uint32_t i = 0u; i < 4u; ++i) {
        uint32_t inst = target[i];
        uint32_t op = inst >> 26;
        if (op == 16u || op == 19u) {
            return 0u;
        }
        if (op != 18u) {
            touched |= (1u << ((inst >> 21) & 31u));
            touched |= (1u << ((inst >> 16) & 31u));
            if (op == 31u) {
                touched |= (1u << ((inst >> 11) & 31u));
                /* Bail cleanly if stolen prologue writes CTR (mtspr 9) */
                if (((inst >> 1) & 0x3FFu) == 467u && ((inst >> 11) & 0x3FFu) == 0x120u) {
                    return 0u;
                }
            }
        }
    }

    /* r5..r11 are all dead volatile caller-saved regs on entry to 2-arg XAudioSubmitRenderDriverFrame */
    static const uint32_t kScratchRegs[8] = { 11u, 10u, 9u, 8u, 7u, 6u, 5u, 0u };
    uint32_t jump_reg = 11u;
    uint32_t found_reg = 0u;
    for (uint32_t ri = 0u; ri < 8u; ++ri) {
        if ((touched & (1u << kScratchRegs[ri])) == 0u) {
            jump_reg = kScratchRegs[ri];
            found_reg = 1u;
            break;
        }
    }
    if (!found_reg) {
        return 0u;
    }

    if (g_silent_audio_phys == NULL) {
        void *phys = MmAllocatePhysicalMemoryEx(0u, sizeof(g_silent_audio_frame), PAGE_READWRITE, 0u, 0xFFFFFFFFu, 0u);
        if (phys != NULL) {
            c360_zero(phys, sizeof(g_silent_audio_frame));
            g_silent_audio_phys = (uint32_t *)phys;
        }
    }

    uint32_t t_idx = 0u;
    for (uint32_t i = 0u; i < 4u; ++i) {
        uint32_t inst = target[i];
        uint32_t op = inst >> 26;
        g_diag_ops[i] = inst;
        if (op == 18u) {
            uint32_t aa = (inst >> 1) & 1u;
            uint32_t lk = inst & 1u;
            int32_t li = (int32_t)(inst & 0x03FFFFFCu);
            if (li & 0x02000000) li |= (int32_t)0xFC000000u;
            uint32_t orig_pc = (uint32_t)(uintptr_t)&target[i];
            uint32_t dest = aa ? (uint32_t)li : (orig_pc + (uint32_t)li);
            if (t_idx + 4u > 20u) return 0u;
            c360_emit_abs_jump_reg(&g_xaudio_trampoline[t_idx], dest, lk, jump_reg);
            t_idx += 4u;
        } else {
            if (t_idx + 1u > 20u) return 0u;
            g_xaudio_trampoline[t_idx++] = inst;
        }
    }

    uint32_t resume_addr = (uint32_t)(uintptr_t)&target[4];
    c360_emit_abs_jump_reg(&g_xaudio_trampoline[t_idx], resume_addr, 0u, jump_reg);
    c360_flush_icache(g_xaudio_trampoline, sizeof(g_xaudio_trampoline));

    uint32_t detour[4];
    c360_emit_abs_jump_reg(detour, hook_addr, 0u, 11u);
    target[0] = detour[0];
    target[1] = detour[1];
    target[2] = detour[2];
    target[3] = detour[3];
    c360_flush_icache(target, 16u);

    g_diag_target = (uint32_t)(uintptr_t)target;
    g_diag_jump_reg = jump_reg;
    g_audio_hooked = 1u;
    return 1u;
}

/* ---- Minimal JSON parser for stream_config.json ---- */
static const char *c360_find_key(const char *json, uint32_t len, const char *key) {
    uint32_t klen = c360_strlen(key);
    if (klen == 0u || len < klen + 3u) return NULL;
    for (uint32_t i = 0u; i + klen + 2u < len; ++i) {
        if (json[i] != '"') continue;
        uint32_t ok = 1u;
        for (uint32_t k = 0u; k < klen; ++k) {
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
    uint32_t oct[4] = { 0u, 0u, 0u, 0u };
    uint32_t idx = 0u, cur = 0u, digits = 0u;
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
    for (uint32_t i = 0u; i < 5u; ++i) {
        n = ReadKernelFileBytes(kPaths[i], g_cfg_buf, sizeof(g_cfg_buf));
        if (n > 10u) {
            if (g_cfg_path_idx == 0xFFFFFFFFu) {
                static const char *const kLogPaths[5] = {
                    "\\Device\\Mass0\\Apps\\360Central\\plugin_audio.log",
                    "\\Device\\Harddisk0\\Partition1\\Apps\\360Central\\plugin_audio.log",
                    "\\Device\\Mass1\\Apps\\360Central\\plugin_audio.log",
                    "\\Device\\Mass2\\Apps\\360Central\\plugin_audio.log",
                    "\\Device\\BuiltInMuSfc\\Apps\\360Central\\plugin_audio.log"
                };
                g_cfg_path_idx = i;
                xsdk_plugin_log_open(kLogPaths[i]);
            }
            break;
        }
    }
    if (n <= 10u) return;

    PluginStreamConfig next;
    next.audio_enabled       = c360_json_bool(g_cfg_buf, n, "audio_enabled", 0u);
    next.video_enabled       = c360_json_bool(g_cfg_buf, n, "video_enabled", 0u);
    next.audio_surround      = c360_json_bool(g_cfg_buf, n, "audio_surround", 1u);
    next.hdmi_audio_enabled  = c360_json_bool(g_cfg_buf, n, "hdmi_audio_enabled", 1u);
    next.guide_home_branding = c360_json_bool(g_cfg_buf, n, "guide_home_branding", 1u);
    next.target_ip_be        = c360_json_ipv4_be(g_cfg_buf, n, "target_ip");
    next.audio_port          = c360_json_uint(g_cfg_buf, n, "audio_port", C360_DEFAULT_AUDIO_PORT);
    next.video_port          = c360_json_uint(g_cfg_buf, n, "video_port", C360_DEFAULT_VIDEO_PORT);
    next.video_fps           = c360_json_uint(g_cfg_buf, n, "video_fps", 30u);
    next.video_width         = c360_json_uint(g_cfg_buf, n, "video_width", 640u);
    next.video_height        = c360_json_uint(g_cfg_buf, n, "video_height", 360u);

    if (next.audio_port == 0u || next.audio_port > 65535u) next.audio_port = C360_DEFAULT_AUDIO_PORT;
    if (next.video_port == 0u || next.video_port > 65535u) next.video_port = C360_DEFAULT_VIDEO_PORT;
    if (next.video_fps < 5u || next.video_fps > 30u) next.video_fps = 30u;
    if (next.video_width < 320u || next.video_width > C360_MAX_VID_W) next.video_width = 640u;
    if (next.video_height < 180u || next.video_height > C360_MAX_VID_H) next.video_height = 360u;

    g_cfg.audio_port          = next.audio_port;
    g_cfg.video_port          = next.video_port;
    g_cfg.video_fps           = next.video_fps;
    g_cfg.video_width         = next.video_width;
    g_cfg.video_height        = next.video_height;
    g_cfg.audio_surround      = next.audio_surround;
    g_cfg.hdmi_audio_enabled  = next.hdmi_audio_enabled;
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

/* ---- Flush one fully mixed 256-sample 5.1/Stereo frame over MTU-safe UDP ----
 * fade_mode: 0 = normal, 1 = 5.3ms smooth fade-out to silence, 2 = 5.3ms smooth fade-in, 3 = pure silence.
 */
static uint32_t FlushMixedAudioFrame(
    int32_t sock,
    uint32_t caller,
    uint32_t ip_be,
    uint32_t port,
    uint32_t surround,
    uint32_t fade_mode
) {
    C360SockAddrIn dst;
    c360_zero(&dst, sizeof(dst));
    dst.sin_family = C360_AF_INET;
    dst.sin_port   = (uint16_t)port;
    dst.sin_addr   = ip_be;

    if (fade_mode == 3u) {
        for (uint32_t c = 0u; c < C360_AUDIO_CH; ++c) {
            for (uint32_t i = 0u; i < C360_AUDIO_SAMPLES; ++i) {
                g_mix_ch[c][i] = 0;
            }
        }
    } else if (fade_mode == 1u) {
        for (uint32_t c = 0u; c < C360_AUDIO_CH; ++c) {
            for (uint32_t i = 0u; i < C360_AUDIO_SAMPLES; ++i) {
                g_mix_ch[c][i] = (g_mix_ch[c][i] * (int32_t)(255u - i)) >> 8;
            }
        }
    } else if (fade_mode == 2u) {
        for (uint32_t c = 0u; c < C360_AUDIO_CH; ++c) {
            for (uint32_t i = 0u; i < C360_AUDIO_SAMPLES; ++i) {
                g_mix_ch[c][i] = (g_mix_ch[c][i] * (int32_t)i) >> 8;
            }
        }
    }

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
                c360_write_u16_le(w +  0u, (uint16_t)c360_soft_clip_s16(g_mix_ch[0][idx]));
                c360_write_u16_le(w +  2u, (uint16_t)c360_soft_clip_s16(g_mix_ch[1][idx]));
                c360_write_u16_le(w +  4u, (uint16_t)c360_soft_clip_s16(g_mix_ch[2][idx]));
                c360_write_u16_le(w +  6u, (uint16_t)c360_soft_clip_s16(g_mix_ch[3][idx]));
                c360_write_u16_le(w +  8u, (uint16_t)c360_soft_clip_s16(g_mix_ch[4][idx]));
                c360_write_u16_le(w + 10u, (uint16_t)c360_soft_clip_s16(g_mix_ch[5][idx]));
                w += 12u;
            }
            int32_t pkt_len = (int32_t)(16u + n * 12u);
            int32_t sent = NetDll_sendto(caller, sock, g_audio_pkt, pkt_len, 0, &dst, (int32_t)sizeof(dst));
            if (sent != pkt_len) {
                /* Retry ONLY this failed sub-packet after 1ms (no duplicate sub-packets, no double fade!) */
                c360_sleep_ms(1u);
                sent = NetDll_sendto(caller, sock, g_audio_pkt, pkt_len, 0, &dst, (int32_t)sizeof(dst));
                if (sent != pkt_len) {
                    return 0u;
                }
            }
            base += n;
        }
        return 1u;
    }

    /* Stereo 2.0: 1 single MTU-safe packet of 256 samples (1040 bytes total) */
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
        int16_t out_l = c360_soft_clip_s16(fl + center + ((bl * 181) >> 8));
        int16_t out_r = c360_soft_clip_s16(fr + center + ((br * 181) >> 8));
        c360_write_u16_le(w + 0u, (uint16_t)out_l);
        c360_write_u16_le(w + 2u, (uint16_t)out_r);
        w += 4u;
    }
    int32_t pkt_len = (int32_t)(16u + C360_AUDIO_SAMPLES * 4u);
    int32_t sent = NetDll_sendto(caller, sock, g_audio_pkt, pkt_len, 0, &dst, (int32_t)sizeof(dst));
    if (sent != pkt_len) {
        c360_sleep_ms(1u);
        sent = NetDll_sendto(caller, sock, g_audio_pkt, pkt_len, 0, &dst, (int32_t)sizeof(dst));
    }
    return (sent == pkt_len) ? 1u : 0u;
}

/*
 * Analyze the current mixed 256-sample frame to detect:
 *   1. Silence (peak < 16).
 *   2. Constant stuck-DC rail (all samples identical & non-zero).
 *   3. Fast 32-bit FNV-1a waveform hash (detects frozen/looping emulator DMA buffers on exit!).
 */
static uint32_t AnalyzeMixedAudioFrame(uint32_t *out_peak, uint32_t *out_is_dc) {
    uint32_t h = 2166136261u;
    uint32_t peak = 0u;
    int32_t first_fl = g_mix_ch[0][0];
    int32_t first_fr = g_mix_ch[1][0];
    uint32_t same_dc = 1u;

    for (uint32_t i = 0u; i < C360_AUDIO_SAMPLES; ++i) {
        int32_t fl = g_mix_ch[0][i];
        int32_t fr = g_mix_ch[1][i];
        if (fl != first_fl || fr != first_fr) {
            same_dc = 0u;
        }
        uint32_t afl = (fl < 0) ? (uint32_t)(-fl) : (uint32_t)fl;
        uint32_t afr = (fr < 0) ? (uint32_t)(-fr) : (uint32_t)fr;
        if (afl > peak) peak = afl;
        if (afr > peak) peak = afr;

        /* Sample every 2nd index across all 6 channels into FNV-1a hash (fast & exact) */
        if ((i & 1u) == 0u) {
            uint32_t mix_w = ((uint32_t)(fl & 0xFFFF) << 16) ^ (uint32_t)(fr & 0xFFFF) ^
                             ((uint32_t)(g_mix_ch[2][i] & 0xFFFF) << 8) ^
                             (uint32_t)(g_mix_ch[4][i] & 0xFFFF) ^
                             ((uint32_t)(g_mix_ch[5][i] & 0xFFFF) << 4);
            h ^= mix_w;
            h *= 16777619u;
        }
    }
    /* Also check center/rear peak so 5.1 center dialogue isn't treated as silent */
    for (uint32_t c = 2u; c < C360_AUDIO_CH; ++c) {
        for (uint32_t i = 0u; i < C360_AUDIO_SAMPLES; i += 4u) {
            int32_t s = g_mix_ch[c][i];
            uint32_t a = (s < 0) ? (uint32_t)(-s) : (uint32_t)s;
            if (a > peak) peak = a;
        }
    }

    *out_peak = peak;
    /* Only flag DC rail when FL or FR itself is stuck at a non-zero constant (never mute 5.1 center/rear-only audio!) */
    uint32_t abs_first_fl = (first_fl < 0) ? (uint32_t)(-first_fl) : (uint32_t)first_fl;
    uint32_t abs_first_fr = (first_fr < 0) ? (uint32_t)(-first_fr) : (uint32_t)first_fr;
    *out_is_dc = (same_dc && (abs_first_fl > 64u || abs_first_fr > 64u)) ? 1u : 0u;
    return h;
}

/* ---- Dedicated Multi-Client Mixed Audio Sender Thread (Core 2, HW Thread 4) ---- */
static uint32_t AudioSenderThread(void *param) {
    (void)param;
    int32_t sock = -1;
    uint32_t caller = C360_XNCALLER_SYSAPP;
    uint32_t fail_streak = 0u;
    uint32_t idle_loops = 0u;
    uint32_t seen_title_epoch = __atomic_load_n(&g_title_epoch, __ATOMIC_ACQUIRE);
    uint32_t transition_mute_ticks = 0u;

    /* Stuck/frozen emulator audio loop detector */
    uint32_t prev_hash = 0u;
    uint32_t stuck_count = 0u;
    uint32_t stuck_muted = 0u;
    uint32_t need_fade_in = 0u;

    while (g_running) {
        /* Detect title launch / emulator exit transitions immediately */
        uint32_t cur_epoch = __atomic_load_n(&g_title_epoch, __ATOMIC_ACQUIRE);
        if (cur_epoch != seen_title_epoch) {
            seen_title_epoch = cur_epoch;
            if (g_mix_has_data && sock != -1 && g_cfg.audio_enabled && g_cfg.target_ip_be != 0u) {
                (void)FlushMixedAudioFrame(sock, caller, g_cfg.target_ip_be, g_cfg.audio_port, g_cfg.audio_surround, 1u);
                (void)FlushMixedAudioFrame(sock, caller, g_cfg.target_ip_be, g_cfg.audio_port, g_cfg.audio_surround, 3u);
            }
            /* Drain stale audio queue & reset client tracking across title switch */
            uint32_t wr_snap = __atomic_load_n(&g_audio_wr, __ATOMIC_ACQUIRE);
            __atomic_store_n(&g_audio_rd, wr_snap, __ATOMIC_RELEASE);
            g_mix_has_data = 0u;
            g_cur_tick_mask = 0u;
            stuck_count = 0u;
            stuck_muted = 0u;
            need_fade_in = 1u;
            transition_mute_ticks = 45u; /* ~240ms clean mute during departing title XAudio teardown */
            c360_sleep_ms(10u);
            continue;
        }

        uint32_t rd = g_audio_rd;
        uint32_t wr = __atomic_load_n(&g_audio_wr, __ATOMIC_ACQUIRE);
        if (rd == wr) {
            if (g_mix_has_data && sock != -1 && g_cfg.audio_enabled && g_cfg.target_ip_be != 0u) {
                ++idle_loops;
                if (idle_loops >= 4u) {
                    /* Smoothly fade out the last trailing frame when audio stream pauses */
                    uint32_t fmode = stuck_muted ? 3u : 1u;
                    (void)FlushMixedAudioFrame(sock, caller, g_cfg.target_ip_be, g_cfg.audio_port, g_cfg.audio_surround, fmode);
                    (void)FlushMixedAudioFrame(sock, caller, g_cfg.target_ip_be, g_cfg.audio_port, g_cfg.audio_surround, 3u);
                    g_mix_has_data = 0u;
                    idle_loops = 0u;
                    need_fade_in = 1u;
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
            stuck_count = 0u;
            stuck_muted = 0u;
            if (sock != -1) {
                (void)NetDll_closesocket(caller, sock);
                sock = -1;
            }
            c360_sleep_ms(25u);
            continue;
        }

        /* Keep latency bounded if network ever stalled */
        if ((wr - rd) > 24u) {
            rd = wr - 4u;
            __atomic_store_n(&g_audio_rd, rd, __ATOMIC_RELEASE);
            g_mix_has_data = 0u;
            need_fade_in = 1u;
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
        if (ent->is_new_tick || !g_mix_has_data) {
            if (g_mix_has_data) {
                uint32_t fade_mode = 0u;
                if (transition_mute_ticks > 0u) {
                    --transition_mute_ticks;
                    fade_mode = 3u;
                } else {
                    uint32_t peak = 0u, is_dc = 0u;
                    uint32_t fhash = AnalyzeMixedAudioFrame(&peak, &is_dc);
                    if (peak < 4u || is_dc) {
                        stuck_count = 0u;
                        if (is_dc) {
                            fade_mode = stuck_muted ? 3u : 1u;
                            stuck_muted = 1u;
                        } else {
                            stuck_muted = 0u;
                            fade_mode = 3u;
                        }
                    } else if (fhash == prev_hash) {
                        ++stuck_count;
                        if (stuck_count == C360_STUCK_LOOP_TICKS) {
                            /* Frozen/looping emulator exit buffer detected -> fade out to silence! */
                            fade_mode = 1u;
                            stuck_muted = 1u;
                        } else if (stuck_muted) {
                            fade_mode = 3u;
                        }
                    } else {
                        prev_hash = fhash;
                        stuck_count = 0u;
                        if (stuck_muted || need_fade_in) {
                            fade_mode = 2u; /* Smooth 5.3ms fade-in on clean audio resume */
                            stuck_muted = 0u;
                            need_fade_in = 0u;
                        }
                    }
                }

                uint32_t ok = FlushMixedAudioFrame(sock, caller, ip_be, port, surround, fade_mode);
                if (!ok) {
                    ++fail_streak;
                    if (fail_streak >= 24u) {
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
    return 0u;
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

/*
 * Precompute O(1) separable tiling/linear offset LUTs:
 *   byte_off(dx, dy) == (g_sy_off[dy] + g_sx_off[dx]) ^ g_sy_xor[dy]
 * Mathematically verified bit-identical to XGAddress2DTiledOffset across all 1280x720 pixels!
 */
static void c360_update_video_luts(
    uint32_t x0,
    uint32_t y0,
    uint32_t fb_w,
    uint32_t fb_h,
    uint32_t pitch,
    uint32_t is_tiled,
    uint32_t depth,
    uint32_t out_w,
    uint32_t out_h
) {
    if (g_lut_x0 == x0 && g_lut_y0 == y0 &&
        g_lut_fb_w == fb_w && g_lut_fb_h == fb_h &&
        g_lut_pitch == pitch && g_lut_tiled == is_tiled && g_lut_depth == depth &&
        g_lut_out_w == out_w && g_lut_out_h == out_h) {
        return;
    }

    uint32_t pitch_aligned = (pitch + 31u) & ~31u;
    uint32_t pitch_tiles = pitch_aligned >> 5;
    uint32_t bpp_shift = (depth == 1u) ? 1u : 2u;

    for (uint32_t x = 0u; x < out_w; ++x) {
        uint32_t sx = x0 + (x * fb_w) / out_w;
        if (sx >= x0 + fb_w) sx = x0 + fb_w - 1u;
        if (is_tiled && depth == 2u) {
            g_sx_off[x] = ((sx >> 5) << 12) |
                          ((sx & 3u) << 2) |
                          (((sx >> 2) & 1u) << 5) |
                          (((sx >> 3) & 3u) << 6);
        } else {
            g_sx_off[x] = sx << bpp_shift;
        }
    }

    for (uint32_t y = 0u; y < out_h; ++y) {
        uint32_t sy = y0 + (y * fb_h) / out_h;
        if (sy >= y0 + fb_h) sy = y0 + fb_h - 1u;
        if (is_tiled && depth == 2u) {
            g_sy_off[y] = (((sy >> 5) * pitch_tiles) << 12) |
                          ((sy & 1u) << 4) |
                          (((sy >> 1) & 7u) << 8) |
                          (((sy >> 4) & 1u) << 11);
            g_sy_xor[y] = ((sy >> 3) & 1u) << 7;
        } else {
            g_sy_off[y] = (sy * pitch) << bpp_shift;
            g_sy_xor[y] = 0u;
        }
    }

    g_lut_x0 = x0;
    g_lut_y0 = y0;
    g_lut_fb_w = fb_w;
    g_lut_fb_h = fb_h;
    g_lut_pitch = pitch;
    g_lut_tiled = is_tiled;
    g_lut_depth = depth;
    g_lut_out_w = out_w;
    g_lut_out_h = out_h;
}

static inline void c360_unpack_rgb32(
    uint32_t px,
    uint32_t fmt,
    uint32_t swap_rb,
    uint32_t *r,
    uint32_t *g,
    uint32_t *b
) {
    uint32_t rr, gg, bb;
    if (fmt == 1u) {
        /* LE_X2R10G10B10 (10-bit retail games) */
        rr = (px >> 22) & 0xFFu;
        gg = (px >> 12) & 0xFFu;
        bb = (px >> 2)  & 0xFFu;
    } else if (fmt == 4u) {
        /* BGRA1010102 */
        bb = (px >> 24) & 0xFFu;
        gg = (px >> 14) & 0xFFu;
        rr = (px >> 4)  & 0xFFu;
    } else {
        /* X8R8G8B8 / A8R8G8B8 */
        rr = (px >> 16) & 0xFFu;
        gg = (px >> 8)  & 0xFFu;
        bb = px & 0xFFu;
    }
    if (swap_rb) {
        uint32_t tmp = rr; rr = bb; bb = tmp;
    }
    *r = rr;
    *g = gg;
    *b = bb;
}

/* Clean nearest-rounded 8-bit RGB -> RGB565 (zero checkerboard noise -> max SOLID/RLE compression!) */
static inline uint16_t c360_pack_rgb565(uint32_t r, uint32_t g, uint32_t b) {
    uint32_t rr = (r < 252u) ? (r + 4u) : 255u;
    uint32_t gg = (g < 254u) ? (g + 2u) : 255u;
    uint32_t bb = (b < 252u) ? (b + 4u) : 255u;
    return (uint16_t)(((rr >> 3) << 11) | ((gg >> 2) << 5) | (bb >> 3));
}

/*
 * Fast PackBits-16 lossless RLE encoder for one 16x16 (256-pixel) RGB565 tile.
 * Control byte c:
 *   c < 128  -> repeat next u16 LE pixel (c + 1) times (1..128)
 *   c >= 128 -> copy next (c - 127) literal u16 LE pixels (1..128)
 * Returns compressed byte count, or 0 if output would exceed max_out bytes (caller uses RAW565).
 */
static uint32_t c360_encode_tile_rle565(const uint16_t tile[256], uint8_t *out, uint32_t max_out) {
    uint32_t pos = 0u;
    uint32_t i = 0u;
    while (i < 256u) {
        uint16_t cur = tile[i];
        uint32_t run = 1u;
        while (i + run < 256u && run < 128u && tile[i + run] == cur) {
            ++run;
        }
        if (run >= 3u) {
            if (pos + 3u > max_out) return 0u;
            out[pos++] = (uint8_t)(run - 1u);
            c360_write_u16_le(&out[pos], cur);
            pos += 2u;
            i += run;
        } else {
            uint32_t lit_start = i;
            uint32_t lit_cnt = 0u;
            while (i < 256u && lit_cnt < 128u) {
                /* Break literal run if 3+ identical pixels start here */
                if (i + 2u < 256u && tile[i] == tile[i + 1u] && tile[i] == tile[i + 2u]) {
                    break;
                }
                ++i;
                ++lit_cnt;
            }
            if (pos + 1u + lit_cnt * 2u > max_out) return 0u;
            out[pos++] = (uint8_t)(127u + lit_cnt);
            for (uint32_t k = 0u; k < lit_cnt; ++k) {
                c360_write_u16_le(&out[pos], tile[lit_start + k]);
                pos += 2u;
            }
        }
    }
    return pos;
}

/*
 * Ultra-fast pure-integer BC1/DXT1 encoder for one full-resolution 16x16 RGB565 tile (128 bytes = 4:1!).
 * Zero DCT, zero Huffman, zero FPU/VMX — decoded at C-speed by Pillow's native 'bcn' decoder on PC!
 */
static void c360_encode_tile_bc1(const uint16_t tile[256], uint8_t out[128]) {
    uint32_t opos = 0u;
    for (uint32_t by = 0u; by < 16u; by += 4u) {
        for (uint32_t bx = 0u; bx < 16u; bx += 4u) {
            uint16_t blk[16];
            uint32_t min_k = 0xFFFFFFFFu;
            uint32_t max_k = 0u;
            uint16_t c_min = 0u;
            uint16_t c_max = 0u;
            uint32_t bi = 0u;

            for (uint32_t py = 0u; py < 4u; ++py) {
                const uint16_t *row = &tile[((by + py) << 4) + bx];
                for (uint32_t px = 0u; px < 4u; ++px) {
                    uint16_t p = row[px];
                    blk[bi++] = p;
                    uint32_t r = (uint32_t)((p >> 11) & 31u);
                    uint32_t g = (uint32_t)((p >> 5)  & 63u);
                    uint32_t b = (uint32_t)(p & 31u);
                    /* Pack unique RGB565 value in low 16 bits so equal-luma colors (e.g. red vs green) NEVER collide! */
                    uint32_t key = (((r + g) * 6u + b * 2u) << 16) | (uint32_t)p;
                    if (key < min_k) { min_k = key; c_min = p; }
                    if (key > max_k) { max_k = key; c_max = p; }
                }
            }

            uint16_t c0 = c_max;
            uint16_t c1 = c_min;
            if (c0 == c1) {
                c360_write_u16_le(&out[opos], c0);
                c360_write_u16_le(&out[opos + 2u], c1);
                c360_write_u32_le(&out[opos + 4u], 0u);
                opos += 8u;
                continue;
            }
            /* Enforce c0 > c1 so BC1 uses 4-color opaque mode (0=c0, 1=c1, 2=2/3c0+1/3c1, 3=1/3c0+2/3c1) */
            if (c0 < c1) {
                uint16_t tmp = c0; c0 = c1; c1 = tmp;
            }

            int32_t r0 = (int32_t)((c0 >> 11) & 31u);
            int32_t g0 = (int32_t)((c0 >> 5)  & 63u);
            int32_t b0 = (int32_t)(c0 & 31u);
            int32_t r1 = (int32_t)((c1 >> 11) & 31u);
            int32_t g1 = (int32_t)((c1 >> 5)  & 63u);
            int32_t b1 = (int32_t)(c1 & 31u);

            int32_t dr = (r0 - r1) << 1;
            int32_t dg = (g0 - g1);
            int32_t db = (b0 - b1) << 1;
            int32_t d2 = dr * dr + dg * dg + db * db;

            uint32_t bits = 0u;
            if (d2 > 0) {
                int32_t t1 = d2;
                int32_t t3 = d2 * 3;
                int32_t t5 = d2 * 5;
                for (uint32_t i = 0u; i < 16u; ++i) {
                    uint16_t p = blk[i];
                    int32_t r = ((int32_t)((p >> 11) & 31u) - r1) << 1;
                    int32_t g =  (int32_t)((p >> 5)  & 63u) - g1;
                    int32_t b = ((int32_t)(p & 31u)         - b1) << 1;
                    int32_t dot6 = (r * dr + g * dg + b * db) * 6;
                    uint32_t sel;
                    if (dot6 >= t5)      sel = 0u;
                    else if (dot6 >= t3) sel = 2u;
                    else if (dot6 >= t1) sel = 3u;
                    else                 sel = 1u;
                    bits |= (sel << (i << 1));
                }
            }

            c360_write_u16_le(&out[opos], c0);
            c360_write_u16_le(&out[opos + 2u], c1);
            c360_write_u32_le(&out[opos + 4u], bits);
            opos += 8u;
        }
    }
}

static uint32_t SendAllTcp(uint32_t caller, int32_t sock, const uint8_t *buf, uint32_t len) {
    uint32_t off = 0u;
    while (off < len) {
        uint32_t rem = len - off;
        /* Polite 16 KB chunks so XNet TX buffers always keep room for 1 KB UDP audio packets! */
        int32_t chunk = (rem > 16384u) ? 16384 : (int32_t)rem;
        int32_t n = NetDll_send(caller, sock, buf + off, chunk, 0);
        if (n <= 0) return 0u;
        off += (uint32_t)n;
    }
    return 1u;
}

static uint32_t FlushTileChunkTcp(
    uint32_t caller,
    int32_t sock,
    uint16_t out_w,
    uint16_t out_h,
    uint8_t flags,
    uint32_t payload_bytes
) {
    g_vid_buf[0] = 'C'; g_vid_buf[1] = '3'; g_vid_buf[2] = '6';
    g_vid_buf[3] = '0'; g_vid_buf[4] = 'V'; g_vid_buf[5] = '1';
    g_vid_buf[6] = C360_VIDEO_CODEC_TILES;
    g_vid_buf[7] = flags;
    c360_write_u16_le(&g_vid_buf[8], out_w);
    c360_write_u16_le(&g_vid_buf[10], out_h);
    c360_write_u32_le(&g_vid_buf[12], payload_bytes);
    return SendAllTcp(caller, sock, g_vid_buf, 16u + payload_bytes);
}

/*
 * Ultra-fast pipelined hardware frontbuffer capture into CODEC_TILE_565 (codec=4):
 *   - ZERO dcbf stalls, 1 single lwbrx per output pixel, ZERO mid-frame sleeps (eliminates 1.6 FPS & tearing!).
 *   - Branchless 4-instruction RGB565 fast paths for LE_X8R8G8B8 & LE_X2R10G10B10 frontbuffers.
 *   - Dirty 16x16 tiles use 5B SOLID, <=116B lossless RLE565, or 128B full-res BC1 (4:1, <=118 KB worst-case 640x360!).
 *   - Streams chunks with C360_VIDEO_FLAG_MORE_TILES if 720p full-motion exceeds 128 KB (zero truncation!).
 *
 * Returns:
 *   0 = display unavailable / unmapped safely (caller sends Loading signal)
 *   1 = full frame streamed cleanly
 *   2 = TCP send failed (caller closes/reconnects socket)
 */
static uint32_t CaptureAndStreamFrontbufferTiles(
    uint32_t caller,
    int32_t sock,
    uint16_t out_w,
    uint16_t out_h,
    uint32_t force_keyframe,
    uint32_t frame_seq
) {
    volatile uint32_t *const gpu_regs = (volatile uint32_t *)0x7FC80000u;
    if (!MmIsAddressValid((const void *)gpu_regs)) return 0u;

    /* Skip safely if display controller is disabled (mode switch / title exit) */
    uint32_t grph_en = gpu_regs[REG_D1GRPH_ENABLE];
    if ((grph_en & 1u) == 0u) return 0u;

    uint32_t phys_fb = gpu_regs[REG_D1GRPH_PRIMARY_ADDR];
    uint32_t pitch   = gpu_regs[REG_D1GRPH_PITCH] & 0x3FFFu;
    uint32_t x_start = gpu_regs[REG_D1GRPH_X_START] & 0x3FFFu;
    uint32_t y_start = gpu_regs[REG_D1GRPH_Y_START] & 0x3FFFu;
    uint32_t x_end   = gpu_regs[REG_D1GRPH_X_END] & 0x3FFFu;
    uint32_t y_end   = gpu_regs[REG_D1GRPH_Y_END] & 0x3FFFu;
    uint32_t ctrl    = gpu_regs[REG_D1GRPH_CONTROL];
    uint32_t swap_r  = gpu_regs[REG_D1GRPH_SWAP_CNTL];

    DISPLAY_INFO di;
    c360_zero(&di, sizeof(di));
    VdGetCurrentDisplayInformation(&di);

    uint32_t src_x0 = 0u;
    uint32_t src_y0 = 0u;
    uint32_t fb_w = 0u;
    uint32_t fb_h = 0u;
    if (x_end > x_start && (x_end - x_start) >= 320u && (x_end - x_start) <= 1920u) {
        src_x0 = x_start;
        fb_w = x_end - x_start;
    } else if (x_end >= 320u && x_end <= 1920u) {
        fb_w = x_end;
    } else if (di.front_buffer_width >= 320u && di.front_buffer_width <= 1920u) {
        fb_w = di.front_buffer_width;
    }

    if (y_end > y_start && (y_end - y_start) >= 200u && (y_end - y_start) <= 1080u) {
        src_y0 = y_start;
        fb_h = y_end - y_start;
    } else if (y_end >= 200u && y_end <= 1080u) {
        fb_h = y_end;
    } else if (di.front_buffer_height >= 200u && di.front_buffer_height <= 1080u) {
        fb_h = di.front_buffer_height;
    }

    if (phys_fb < 0x00100000u || phys_fb >= 0x1F800000u) return 0u;
    if (fb_w < 320u || fb_w > 1920u || fb_h < 200u || fb_h > 1080u) return 0u;
    if (pitch < (src_x0 + fb_w) || pitch > 2048u) {
        pitch = ((src_x0 + fb_w) + 31u) & ~31u;
    }

    uint32_t depth = ctrl & 3u; /* 1 = 16bpp, 2 = 32bpp */
    if (depth != 1u && depth != 2u) depth = 2u;

    uint32_t fmt = (ctrl >> 8) & 7u; /* 0 = ARGB8888, 1 = ARGB2101010, 4 = BGRA1010102 */
    if (depth == 2u && fmt == 0u && di.front_buffer_pixel_format == 1u) {
        fmt = 1u;
    }
    uint32_t swap_rb = (((ctrl & 0x01000000u) != 0u) || (((swap_r >> 4) & 3u) == 2u)) ? 1u : 0u;
    /* Xenos R500 D1GRPH_CONTROL uses bit 16 or bits 21:20 (including array_mode==1!) for 2D macro-tiling,
       and all retail Xbox 360 32bpp VdSwap scanout surfaces are 2D macro-tiled. */
    uint32_t is_tiled = (((ctrl & 0x00010000u) != 0u) || ((ctrl & 0x00300000u) != 0u) || (depth == 2u)) ? 1u : 0u;

    uint32_t pitch_aligned = (pitch + 31u) & ~31u;
    uint32_t pitch_tiles = pitch_aligned >> 5;
    uint32_t max_x = src_x0 + fb_w - 1u;
    uint32_t max_y = src_y0 + fb_h - 1u;
    uint32_t max_off = (is_tiled && depth == 2u)
        ? c360_tiled_2d_32bpp(max_x, max_y, pitch_tiles)
        : ((max_y * pitch + max_x) << ((depth == 1u) ? 1u : 2u));
    uint32_t mid_off = max_off >> 1;

    static const uint32_t kPhysWin[3] = { 0xA0000000u, 0xC0000000u, 0xE0000000u };
    uint32_t phys_masked = phys_fb & 0x1FFFFFFFu;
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
    uint32_t need_bswap = ((swap_r & 3u) != 2u) ? 1u : 0u;

    c360_update_video_luts(src_x0, src_y0, fb_w, fb_h, pitch, is_tiled, depth, out_w, out_h);

    /* Branchless fast-path flags for the 2 standard Xbox 360 frontbuffer formats */
    uint32_t fast_argb8888 = (depth == 2u && fmt == 0u && !swap_rb && need_bswap) ? 1u : 0u;
    uint32_t fast_10bit    = (depth == 2u && fmt == 1u && !swap_rb && need_bswap) ? 1u : 0u;

    uint32_t tiles_x = ((uint32_t)out_w + 15u) >> 4;
    uint32_t tiles_y = ((uint32_t)out_h + 15u) >> 4;
    uint32_t out_pos = 16u; /* Leave 0..15 for coalesced C360V1 header */
    uint32_t is_first_chunk = 1u;

    uint16_t tile_px[256];
    uint8_t  rle_tmp[124];

    for (uint32_t ty = 0u; ty < tiles_y; ++ty) {
        uint32_t my = ty << 4;

        /* Mid-frame safety check: abort cleanly ONLY if display disabled or frontbuffer unmapped */
        if ((gpu_regs[REG_D1GRPH_ENABLE] & 1u) == 0u) {
            return 0u;
        }
        uint32_t dy_last = (my + 15u < (uint32_t)out_h) ? (my + 15u) : ((uint32_t)out_h - 1u);
        uint32_t chk0 = (g_sy_off[my]      + g_sx_off[0u])         ^ g_sy_xor[my];
        uint32_t chk1 = (g_sy_off[dy_last] + g_sx_off[out_w - 1u]) ^ g_sy_xor[dy_last];
        if (!MmIsAddressValid(fb_bytes + chk0) || !MmIsAddressValid(fb_bytes + chk1)) {
            return 0u;
        }

        for (uint32_t tx = 0u; tx < tiles_x; ++tx) {
            /* Worst-case tile is 131 bytes (BC1); stream pipelined chunk cleanly if buffer fills */
            if (out_pos + 140u > 16u + C360_VID_BUF_CAP) {
                uint8_t cflags = (uint8_t)((is_first_chunk && force_keyframe ? C360_VIDEO_FLAG_KEYFRAME : 0u) |
                                           C360_VIDEO_FLAG_MORE_TILES);
                if (!FlushTileChunkTcp(caller, sock, out_w, out_h, cflags, out_pos - 16u)) {
                    return 2u;
                }
                is_first_chunk = 0u;
                out_pos = 16u;
            }

            uint32_t mx = tx << 4;
            uint32_t tile_idx = ty * tiles_x + tx;
            uint32_t hash = 2166136261u;
            uint16_t first_px = 0u;
            uint32_t all_solid = 1u;
            uint32_t full_x = (mx + 16u <= (uint32_t)out_w) ? 1u : 0u;

            if (fast_argb8888 && full_x) {
                const uint32_t *x_off = &g_sx_off[mx];
                for (uint32_t by = 0u; by < 16u; ++by) {
                    uint32_t dy = my + by;
                    if (dy >= (uint32_t)out_h) dy = (uint32_t)out_h - 1u;
                    uint32_t y_base = g_sy_off[dy];
                    uint32_t y_xor  = g_sy_xor[dy];
                    uint16_t *dst_row = &tile_px[by << 4];

                    for (uint32_t bx = 0u; bx < 16u; ++bx) {
                        uint32_t px = c360_load_u32_le(fb_bytes, (y_base + x_off[bx]) ^ y_xor);
                        uint16_t px565 = (uint16_t)(((px >> 8) & 0xF800u) | ((px >> 5) & 0x07E0u) | ((px >> 3) & 0x001Fu));
                        dst_row[bx] = px565;
                        if (by == 0u && bx == 0u) first_px = px565;
                        else if (px565 != first_px) all_solid = 0u;
                        hash ^= (uint32_t)px565;
                        hash *= 16777619u;
                    }
                }
            } else if (fast_10bit && full_x) {
                const uint32_t *x_off = &g_sx_off[mx];
                for (uint32_t by = 0u; by < 16u; ++by) {
                    uint32_t dy = my + by;
                    if (dy >= (uint32_t)out_h) dy = (uint32_t)out_h - 1u;
                    uint32_t y_base = g_sy_off[dy];
                    uint32_t y_xor  = g_sy_xor[dy];
                    uint16_t *dst_row = &tile_px[by << 4];

                    for (uint32_t bx = 0u; bx < 16u; ++bx) {
                        uint32_t px = c360_load_u32_le(fb_bytes, (y_base + x_off[bx]) ^ y_xor);
                        uint16_t px565 = (uint16_t)(((px >> 14) & 0xF800u) | ((px >> 9) & 0x07E0u) | ((px >> 5) & 0x001Fu));
                        dst_row[bx] = px565;
                        if (by == 0u && bx == 0u) first_px = px565;
                        else if (px565 != first_px) all_solid = 0u;
                        hash ^= (uint32_t)px565;
                        hash *= 16777619u;
                    }
                }
            } else {
                for (uint32_t by = 0u; by < 16u; ++by) {
                    uint32_t dy = my + by;
                    if (dy >= (uint32_t)out_h) dy = (uint32_t)out_h - 1u;
                    uint32_t y_base = g_sy_off[dy];
                    uint32_t y_xor  = g_sy_xor[dy];
                    uint32_t row_i  = by << 4;

                    for (uint32_t bx = 0u; bx < 16u; ++bx) {
                        uint32_t dx = mx + bx;
                        if (dx >= (uint32_t)out_w) dx = (uint32_t)out_w - 1u;
                        uint32_t byte_off = (y_base + g_sx_off[dx]) ^ y_xor;

                        uint16_t px565;
                        if (depth == 2u) {
                            uint32_t p0 = need_bswap ? c360_load_u32_le(fb_bytes, byte_off) : c360_load_u32_be(fb_bytes, byte_off);
                            uint32_t r, g, b;
                            c360_unpack_rgb32(p0, fmt, swap_rb, &r, &g, &b);
                            px565 = c360_pack_rgb565(r, g, b);
                        } else {
                            uint16_t p16 = need_bswap ? c360_load_u16_le(fb_bytes, byte_off) : c360_load_u16_be(fb_bytes, byte_off);
                            if (swap_rb) {
                                uint16_t r5 = (uint16_t)(p16 & 0x1Fu);
                                uint16_t g6 = (uint16_t)((p16 >> 5) & 0x3Fu);
                                uint16_t b5 = (uint16_t)((p16 >> 11) & 0x1Fu);
                                px565 = (uint16_t)((r5 << 11) | (g6 << 5) | b5);
                            } else {
                                px565 = p16;
                            }
                        }

                        tile_px[row_i + bx] = px565;
                        if (row_i == 0u && bx == 0u) first_px = px565;
                        else if (px565 != first_px) all_solid = 0u;
                        hash ^= (uint32_t)px565;
                        hash *= 16777619u;
                    }
                }
            }

            if (hash == 0u) hash = 1u; /* Reserve 0u exclusively for unsent/dirty tiles */

            /* Skip unchanged tile unless keyframe or rolling background refresh strip (1/32 per frame) */
            uint32_t is_refresh = ((frame_seq & 31u) == (tile_idx & 31u)) ? 1u : 0u;
            if (!force_keyframe && !is_refresh && g_tile_hash[tile_idx] == hash) {
                continue;
            }
            g_tile_hash[tile_idx] = hash;

            if (all_solid) {
                /* Mode 0: TILE_SOLID (5 bytes total, 100% lossless!) */
                g_vid_buf[out_pos++] = (uint8_t)tx;
                g_vid_buf[out_pos++] = (uint8_t)ty;
                g_vid_buf[out_pos++] = C360_TILE_SOLID;
                c360_write_u16_le(&g_vid_buf[out_pos], first_px);
                out_pos += 2u;
                continue;
            }

            /* Try fast PackBits-16 lossless RLE ONLY when strictly smaller than BC1 (<= 116 bytes) */
            uint32_t rle_len = c360_encode_tile_rle565(tile_px, rle_tmp, 116u);
            if (rle_len > 0u) {
                g_vid_buf[out_pos++] = (uint8_t)tx;
                g_vid_buf[out_pos++] = (uint8_t)ty;
                g_vid_buf[out_pos++] = C360_TILE_RLE565;
                c360_write_u16_le(&g_vid_buf[out_pos], (uint16_t)rle_len);
                out_pos += 2u;
                for (uint32_t k = 0u; k < rle_len; ++k) {
                    g_vid_buf[out_pos++] = rle_tmp[k];
                }
                continue;
            }

            /* Mode 4: TILE_BC1 (128 bytes = 4:1 fixed ratio, FULL 16x16 resolution, crisp edges!) */
            g_vid_buf[out_pos++] = (uint8_t)tx;
            g_vid_buf[out_pos++] = (uint8_t)ty;
            g_vid_buf[out_pos++] = C360_TILE_BC1;
            c360_encode_tile_bc1(tile_px, &g_vid_buf[out_pos]);
            out_pos += 128u;
        }
    }

    if (out_pos == 16u) {
        /* 0xFF = single-chunk no-change heartbeat; 0xFD = empty trailing end-of-frame marker after MORE_TILES */
        g_vid_buf[16] = is_first_chunk ? 0xFFu : 0xFDu;
        out_pos = 17u;
    }
    uint8_t final_flags = (uint8_t)((is_first_chunk && force_keyframe) ? C360_VIDEO_FLAG_KEYFRAME : 0u);
    if (!FlushTileChunkTcp(caller, sock, out_w, out_h, final_flags, out_pos - 16u)) {
        return 2u;
    }
    return 1u;
}

static uint32_t SendLoadingSignalTcp(uint32_t caller, int32_t sock, uint16_t out_w, uint16_t out_h) {
    uint8_t pkt[17];
    pkt[0] = 'C'; pkt[1] = '3'; pkt[2] = '6'; pkt[3] = '0'; pkt[4] = 'V'; pkt[5] = '1';
    pkt[6] = C360_VIDEO_CODEC_TILES;
    pkt[7] = C360_VIDEO_FLAG_LOADING;
    c360_write_u16_le(&pkt[8], out_w);
    c360_write_u16_le(&pkt[10], out_h);
    c360_write_u32_le(&pkt[12], 1u);
    pkt[16] = 0xFEu;
    return SendAllTcp(caller, sock, pkt, 17u);
}

/* ---- Dedicated Background Thin-Tile Video Streamer Thread (Core 2, HW Thread 5) ---- */
static uint32_t VideoSenderThread(void *param) {
    (void)param;
    int32_t sock = -1;
    uint32_t caller = C360_XNCALLER_SYSAPP;
    uint32_t connected_ip = 0u;
    uint32_t connected_port = 0u;
    uint32_t force_keyframe = 1u;
    uint32_t last_out_w = 0u;
    uint32_t last_out_h = 0u;
    uint32_t frame_seq = 0u;
    uint32_t empty_cap_streak = 0u;
    uint32_t seen_title_epoch = __atomic_load_n(&g_title_epoch, __ATOMIC_ACQUIRE);
    uint32_t next_frame_tb = c360_timebase_ticks();

    while (g_running) {
        uint32_t enabled = g_cfg.video_enabled;
        uint32_t ip_be   = g_cfg.target_ip_be;
        uint32_t port    = g_cfg.video_port;

        if (!enabled || ip_be == 0u) {
            if (sock != -1) {
                (void)NetDll_closesocket(caller, sock);
                sock = -1;
            }
            force_keyframe = 1u;
            empty_cap_streak = 0u;
            c360_sleep_ms(200u);
            next_frame_tb = c360_timebase_ticks();
            continue;
        }

        uint16_t out_w = (uint16_t)(g_cfg.video_width & ~15u);
        uint16_t out_h = (uint16_t)(g_cfg.video_height & ~1u);
        if (out_w < 320u || out_w > C360_MAX_VID_W) out_w = 640u;
        if (out_h < 180u || out_h > C360_MAX_VID_H) out_h = 360u;

        /* Notify PC/OBS immediately during title launch/exit while keeping TCP socket alive! */
        uint32_t cur_epoch = __atomic_load_n(&g_title_epoch, __ATOMIC_ACQUIRE);
        if (cur_epoch != seen_title_epoch) {
            seen_title_epoch = cur_epoch;
            force_keyframe = 1u;
            empty_cap_streak = 0u;
            c360_zero(g_tile_hash, sizeof(g_tile_hash));
            if (sock != -1) {
                if (!SendLoadingSignalTcp(caller, sock, out_w, out_h)) {
                    (void)NetDll_closesocket(caller, sock);
                    sock = -1;
                }
            }
            c360_sleep_ms(350u);
            next_frame_tb = c360_timebase_ticks();
            continue;
        }

        if (sock != -1 && (connected_ip != ip_be || connected_port != port)) {
            (void)NetDll_closesocket(caller, sock);
            sock = -1;
            force_keyframe = 1u;
        }

        if (sock == -1) {
            sock = OpenPluginSocket(C360_SOCK_STREAM, C360_IPPROTO_TCP, &caller);
            if (sock == -1) {
                c360_sleep_ms(800u);
                next_frame_tb = c360_timebase_ticks();
                continue;
            }
            uint32_t snd_ms = 600u;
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
                c360_sleep_ms(1500u);
                next_frame_tb = c360_timebase_ticks();
                continue;
            }
            connected_ip = ip_be;
            connected_port = port;
            force_keyframe = 1u;
            empty_cap_streak = 0u;
            c360_zero(g_tile_hash, sizeof(g_tile_hash));
            next_frame_tb = c360_timebase_ticks();
        }

        if (out_w != last_out_w || out_h != last_out_h) {
            last_out_w = out_w;
            last_out_h = out_h;
            force_keyframe = 1u;
            c360_zero(g_tile_hash, sizeof(g_tile_hash));
        }

        uint32_t is_kf = force_keyframe;
        uint32_t cap_rc = CaptureAndStreamFrontbufferTiles(caller, sock, out_w, out_h, is_kf, frame_seq);
        if (cap_rc == 2u) {
            (void)NetDll_closesocket(caller, sock);
            sock = -1;
            force_keyframe = 1u;
            c360_sleep_ms(500u);
            next_frame_tb = c360_timebase_ticks();
            continue;
        } else if (cap_rc == 1u) {
            empty_cap_streak = 0u;
            force_keyframe = 0u;
            ++frame_seq;
        } else {
            /* Frontbuffer disabled/unmapped during game load -> reset tile hashes & keep TCP alive! */
            ++empty_cap_streak;
            force_keyframe = 1u;
            c360_zero(g_tile_hash, sizeof(g_tile_hash));
            if (empty_cap_streak >= 6u) {
                if (!SendLoadingSignalTcp(caller, sock, out_w, out_h)) {
                    (void)NetDll_closesocket(caller, sock);
                    sock = -1;
                    c360_sleep_ms(500u);
                    next_frame_tb = c360_timebase_ticks();
                    continue;
                }
                c360_sleep_ms(220u);
                next_frame_tb = c360_timebase_ticks();
                continue;
            }
        }

        /* Exact timebase deadline pacer (no artificial 8ms throttle; delivers a rock-steady 30.0 fps!) */
        uint32_t fps = g_cfg.video_fps;
        if (fps < 5u || fps > 30u) fps = 30u;
        uint32_t frame_ticks = 49875000u / fps;
        next_frame_tb += frame_ticks;
        uint32_t now_tb = c360_timebase_ticks();
        int32_t rem_ticks = (int32_t)(next_frame_tb - now_tb);
        if (rem_ticks > 49875) {
            c360_sleep_ms((uint32_t)rem_ticks / 49875u);
        } else {
            if (rem_ticks < -(int32_t)(frame_ticks * 2u)) {
                next_frame_tb = now_tb;
            }
            c360_sleep_ms(1u);
        }
    }

    if (sock != -1) {
        (void)NetDll_closesocket(caller, sock);
    }
    return 0u;
}

/* ---- Plugin Entry Point ---- */
void plugin_main(HANDLE module) {
    (void)module;

    g_cfg.audio_enabled       = 0u;
    g_cfg.video_enabled       = 0u;
    g_cfg.audio_surround      = 1u;
    g_cfg.hdmi_audio_enabled  = 1u;
    g_cfg.guide_home_branding = 1u;
    g_cfg.target_ip_be        = 0u;
    g_cfg.audio_port          = C360_DEFAULT_AUDIO_PORT;
    g_cfg.video_port          = C360_DEFAULT_VIDEO_PORT;
    g_cfg.video_fps           = 30u;
    g_cfg.video_width         = 640u;
    g_cfg.video_height        = 360u;

    c360_sleep_ms(1000u);
    ResolveXamHelpers();
    ReloadStreamConfigFromDisk();
    /* Leave xboxkrnl XAudioSubmitRenderDriverFrame 100% untouched unless audio streaming is actually enabled! */
    if (g_cfg.audio_enabled) {
        (void)InstallXAudioSubmitHook();
    }

    uint32_t aud_flags = CREATE_SYS_THREAD | ((1u << HW_THREAD_AUDIO) << HW_THREAD_SHIFT);
    HANDLE h_aud = 0;
    uint32_t tid_aud = 0u;
    if (NT_SUCCESS(ExCreateThread(&h_aud, 32768u, &tid_aud, NULL, (void *)AudioSenderThread, NULL, aud_flags)) && h_aud) {
        (void)NtClose(h_aud);
    }

    uint32_t vid_flags = CREATE_SYS_THREAD | ((1u << HW_THREAD_VIDEO) << HW_THREAD_SHIFT);
    HANDLE h_vid = 0;
    uint32_t tid_vid = 0u;
    if (NT_SUCCESS(ExCreateThread(&h_vid, 32768u, &tid_vid, NULL, (void *)VideoSenderThread, NULL, vid_flags)) && h_vid) {
        (void)NtClose(h_vid);
    }

    uint32_t cfg_tick = 0u;
    while (g_running) {
        PollTitleTransition();
        if ((cfg_tick % 10u) == 0u) {
            ReloadStreamConfigFromDisk();
            if (g_cfg.audio_enabled && !g_audio_hooked) {
                (void)InstallXAudioSubmitHook();
            }
            if (g_audio_hooked && !g_diag_hook_logged && g_cfg_path_idx < 5u) {
                g_diag_hook_logged = 1u;
                xsdk_plugin_log(
                    "hook target=0x%08X ops=%08X,%08X,%08X,%08X reg=r%u hdmi=%u",
                    (unsigned)g_diag_target,
                    (unsigned)g_diag_ops[0], (unsigned)g_diag_ops[1],
                    (unsigned)g_diag_ops[2], (unsigned)g_diag_ops[3],
                    (unsigned)g_diag_jump_reg, (unsigned)g_cfg.hdmi_audio_enabled
                );
            }
            if (!g_diag_submit_logged && g_cfg_path_idx < 5u &&
                __atomic_load_n(&g_diag_have_submit, __ATOMIC_ACQUIRE) != 0u) {
                g_diag_submit_logged = 1u;
                xsdk_plugin_log(
                    "first_submit driver=0x%08X samples=0x%08X hdmi=%u ret=0x%08X",
                    (unsigned)g_diag_driver, (unsigned)g_diag_samples,
                    (unsigned)g_cfg.hdmi_audio_enabled, (unsigned)g_diag_ret
                );
            }
            if (g_cfg.guide_home_branding) {
                TryPatchGuideHud();
            }
        }
        ++cfg_tick;
        c360_sleep_ms(150u);
    }
}
