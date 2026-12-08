/*
 * Clean-room pure-integer 4:2:0 Baseline JPEG encoder for Xbox 360 PowerPC plugins.
 *
 * Guarantees:
 *   - ZERO floating-point or VMX instructions (passes xsdk tools/check_plugin.py).
 *   - ZERO libc calls (no memcpy/memset/malloc) and ZERO 64-bit divisions.
 *   - Standard ITU-T T.81 / JFIF Baseline DCT (SOF0, DQT, DHT Annex K, SOS, EOI)
 *     decodable by every browser, WebView2, WKWebView, OBS Browser Source, and Pillow.
 */
#ifndef C360_TINY_INT_JPEG_H
#define C360_TINY_INT_JPEG_H

#include <stdint.h>

typedef struct {
    uint16_t code[256];
    uint8_t  len[256];
} C360HuffTable;

typedef struct {
    uint8_t  *buf;
    uint32_t  cap;
    uint32_t  pos;
    uint32_t  bit_buf;
    uint32_t  bit_cnt;
    int32_t   last_dc[3];
    uint32_t  overflow;
} C360JpegWriter;

/* Standard JPEG zigzag scan order (natural 8x8 index for zigzag position k) */
static const uint8_t kC360ZigZag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
};

/* Quality ~72 quantization tables in zigzag order (written directly into DQT markers) */
static const uint8_t kC360QuantY_ZZ[64] = {
     9,  6,  7,  8,  7,  6,  9,  8,
     7,  8, 10, 10,  9, 11, 13, 22,
    15, 13, 12, 12, 13, 27, 20, 21,
    16, 22, 32, 29, 34, 34, 32, 29,
    31, 31, 36, 40, 52, 44, 36, 38,
    49, 39, 31, 31, 45, 61, 45, 49,
    53, 55, 58, 58, 58, 35, 43, 63,
    68, 63, 56, 67, 52, 57, 58, 55
};

static const uint8_t kC360QuantC_ZZ[64] = {
    10, 10, 10, 13, 12, 13, 26, 15,
    15, 26, 55, 37, 31, 37, 55, 55,
    55, 55, 55, 55, 55, 55, 55, 55,
    55, 55, 55, 55, 55, 55, 55, 55,
    55, 55, 55, 55, 55, 55, 55, 55,
    55, 55, 55, 55, 55, 55, 55, 55,
    55, 55, 55, 55, 55, 55, 55, 55,
    55, 55, 55, 55, 55, 55, 55, 55
};

/*
 * Reciprocal quantization multipliers in natural 8x8 order:
 *   rcp[i] = round(32768 / Q[i])
 * Since Loeffler integer FDCT outputs 8 * DCT(u, v), we compute:
 *   q = (|v| * rcp[i] + 131072) >> 18  ==  round(|v| / (8 * Q[i]))
 */
static const int32_t g_quant_rcp_y[64] = {
    3641, 5461, 5461, 3641, 2521, 1489, 1130,  964,
    4681, 4681, 4096, 2979, 2185, 1024,  964, 1057,
    4096, 4681, 3641, 2521, 1489, 1024,  840, 1057,
    4096, 3277, 2731, 2048, 1130,  669,  728,  936,
    3277, 2731, 1560, 1057,  862,  537,  565,  762,
    2521, 1638, 1057,  910,  728,  565,  520,  630,
    1214,  910,  745,  669,  565,  482,  489,  575,
     819,  630,  618,  596,  520,  585,  565,  596
};

static const int32_t g_quant_rcp_c[64] = {
    3277, 3277, 2521, 1260,  596,  596,  596,  596,
    3277, 2731, 2185,  886,  596,  596,  596,  596,
    2521, 2185, 1057,  596,  596,  596,  596,  596,
    1260,  886,  596,  596,  596,  596,  596,  596,
     596,  596,  596,  596,  596,  596,  596,  596,
     596,  596,  596,  596,  596,  596,  596,  596,
     596,  596,  596,  596,  596,  596,  596,  596,
     596,  596,  596,  596,  596,  596,  596,  596
};

/* Standard ITU-T T.81 Annex K Huffman specifications */
static const uint8_t kC360DcYBits[16] = { 0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0 };
static const uint8_t kC360DcYVals[12] = { 0,1,2,3,4,5,6,7,8,9,10,11 };

static const uint8_t kC360DcCBits[16] = { 0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0 };
static const uint8_t kC360DcCVals[12] = { 0,1,2,3,4,5,6,7,8,9,10,11 };

static const uint8_t kC360AcYBits[16] = { 0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,0x7d };
static const uint8_t kC360AcYVals[162] = {
    0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
    0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,
    0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
    0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,
    0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
    0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
    0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,
    0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,
    0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
    0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
    0xf9,0xfa
};

static const uint8_t kC360AcCBits[16] = { 0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,0x77 };
static const uint8_t kC360AcCVals[162] = {
    0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,
    0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,0xa1,0xb1,0xc1,0x09,0x23,0x33,0x52,0xf0,
    0x15,0x62,0x72,0xd1,0x0a,0x16,0x24,0x34,0xe1,0x25,0xf1,0x17,0x18,0x19,0x1a,0x26,
    0x27,0x28,0x29,0x2a,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,
    0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,
    0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x82,0x83,0x84,0x85,0x86,0x87,
    0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,
    0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,
    0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,
    0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
    0xf9,0xfa
};

/* Prebuilt runtime Huffman LUTs (initialized once on first JPEG frame) */
static C360HuffTable g_huff_dc_y;
static C360HuffTable g_huff_ac_y;
static C360HuffTable g_huff_dc_c;
static C360HuffTable g_huff_ac_c;
static uint32_t g_c360_huff_ready = 0u;

static void c360_jpeg_build_huff(C360HuffTable *tbl, const uint8_t bits[16], const uint8_t *vals) {
    for (uint32_t i = 0u; i < 256u; ++i) {
        tbl->code[i] = 0u;
        tbl->len[i]  = 0u;
    }
    uint32_t code = 0u;
    uint32_t idx  = 0u;
    for (uint32_t len = 1u; len <= 16u; ++len) {
        uint32_t cnt = bits[len - 1u];
        for (uint32_t k = 0u; k < cnt; ++k) {
            uint8_t sym = vals[idx++];
            tbl->code[sym] = (uint16_t)code;
            tbl->len[sym]  = (uint8_t)len;
            ++code;
        }
        code <<= 1;
    }
}

static void c360_jpeg_ensure_tables(void) {
    if (g_c360_huff_ready) return;
    c360_jpeg_build_huff(&g_huff_dc_y, kC360DcYBits, kC360DcYVals);
    c360_jpeg_build_huff(&g_huff_ac_y, kC360AcYBits, kC360AcYVals);
    c360_jpeg_build_huff(&g_huff_dc_c, kC360DcCBits, kC360DcCVals);
    c360_jpeg_build_huff(&g_huff_ac_c, kC360AcCBits, kC360AcCVals);
    g_c360_huff_ready = 1u;
}

static inline void c360_jpeg_put_byte(C360JpegWriter *jw, uint8_t b) {
    if (jw->pos < jw->cap) {
        jw->buf[jw->pos++] = b;
    } else {
        jw->overflow = 1u;
    }
}

static void c360_jpeg_put_bytes(C360JpegWriter *jw, const uint8_t *src, uint32_t n) {
    for (uint32_t i = 0u; i < n; ++i) {
        c360_jpeg_put_byte(jw, src[i]);
    }
}

static inline void c360_jpeg_put_u16_be(C360JpegWriter *jw, uint16_t v) {
    c360_jpeg_put_byte(jw, (uint8_t)(v >> 8));
    c360_jpeg_put_byte(jw, (uint8_t)(v & 0xFFu));
}

static inline void c360_jpeg_put_bits(C360JpegWriter *jw, uint32_t bits, uint32_t nbits) {
    if (nbits == 0u) return;
    jw->bit_buf = (jw->bit_buf << nbits) | (bits & ((1u << nbits) - 1u));
    jw->bit_cnt += nbits;
    while (jw->bit_cnt >= 8u) {
        jw->bit_cnt -= 8u;
        uint8_t b = (uint8_t)((jw->bit_buf >> jw->bit_cnt) & 0xFFu);
        c360_jpeg_put_byte(jw, b);
        if (b == 0xFFu) {
            c360_jpeg_put_byte(jw, 0x00u);
        }
    }
}

static void c360_jpeg_write_dht(C360JpegWriter *jw, uint8_t tc_th, const uint8_t bits[16], const uint8_t *vals, uint32_t nvals) {
    c360_jpeg_put_byte(jw, 0xFFu);
    c360_jpeg_put_byte(jw, 0xC4u);
    c360_jpeg_put_u16_be(jw, (uint16_t)(2u + 1u + 16u + nvals));
    c360_jpeg_put_byte(jw, tc_th);
    c360_jpeg_put_bytes(jw, bits, 16u);
    c360_jpeg_put_bytes(jw, vals, nvals);
}

static void c360_jpeg_begin(C360JpegWriter *jw, uint8_t *buf, uint32_t cap, uint16_t width, uint16_t height) {
    c360_jpeg_ensure_tables();
    jw->buf        = buf;
    jw->cap        = cap;
    jw->pos        = 0u;
    jw->bit_buf    = 0u;
    jw->bit_cnt    = 0u;
    jw->last_dc[0] = 0;
    jw->last_dc[1] = 0;
    jw->last_dc[2] = 0;
    jw->overflow   = 0u;

    /* SOI + APP0 (JFIF 1.01) */
    static const uint8_t kSoiApp0[20] = {
        0xFF, 0xD8,
        0xFF, 0xE0, 0x00, 0x10,
        'J', 'F', 'I', 'F', 0x00,
        0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00
    };
    c360_jpeg_put_bytes(jw, kSoiApp0, sizeof(kSoiApp0));

    /* DQT 0 (Luminance) */
    c360_jpeg_put_byte(jw, 0xFFu);
    c360_jpeg_put_byte(jw, 0xDBu);
    c360_jpeg_put_u16_be(jw, 67u);
    c360_jpeg_put_byte(jw, 0x00u);
    c360_jpeg_put_bytes(jw, kC360QuantY_ZZ, 64u);

    /* DQT 1 (Chrominance) */
    c360_jpeg_put_byte(jw, 0xFFu);
    c360_jpeg_put_byte(jw, 0xDBu);
    c360_jpeg_put_u16_be(jw, 67u);
    c360_jpeg_put_byte(jw, 0x01u);
    c360_jpeg_put_bytes(jw, kC360QuantC_ZZ, 64u);

    /* SOF0 (Baseline DCT, 8-bit, 3 components, 4:2:0 subsampling) */
    c360_jpeg_put_byte(jw, 0xFFu);
    c360_jpeg_put_byte(jw, 0xC0u);
    c360_jpeg_put_u16_be(jw, 17u);
    c360_jpeg_put_byte(jw, 8u);
    c360_jpeg_put_u16_be(jw, height);
    c360_jpeg_put_u16_be(jw, width);
    c360_jpeg_put_byte(jw, 3u);
    /* Component 1 (Y): 2x2 sampling, Q0 */
    c360_jpeg_put_byte(jw, 1u); c360_jpeg_put_byte(jw, 0x22u); c360_jpeg_put_byte(jw, 0u);
    /* Component 2 (Cb): 1x1 sampling, Q1 */
    c360_jpeg_put_byte(jw, 2u); c360_jpeg_put_byte(jw, 0x11u); c360_jpeg_put_byte(jw, 1u);
    /* Component 3 (Cr): 1x1 sampling, Q1 */
    c360_jpeg_put_byte(jw, 3u); c360_jpeg_put_byte(jw, 0x11u); c360_jpeg_put_byte(jw, 1u);

    /* DHT: DC0, AC0, DC1, AC1 */
    c360_jpeg_write_dht(jw, 0x00u, kC360DcYBits, kC360DcYVals, 12u);
    c360_jpeg_write_dht(jw, 0x10u, kC360AcYBits, kC360AcYVals, 162u);
    c360_jpeg_write_dht(jw, 0x01u, kC360DcCBits, kC360DcCVals, 12u);
    c360_jpeg_write_dht(jw, 0x11u, kC360AcCBits, kC360AcCVals, 162u);

    /* SOS (Start of Scan) */
    static const uint8_t kSos[14] = {
        0xFF, 0xDA, 0x00, 0x0C,
        0x03,
        0x01, 0x00,
        0x02, 0x11,
        0x03, 0x11,
        0x00, 0x3F, 0x00
    };
    c360_jpeg_put_bytes(jw, kSos, sizeof(kSos));
}

/*
 * Fast 8x8 integer Forward DCT (Loeffler-Ligtenberg-Moschytz, 13-bit constants).
 * Output coefficients are scaled by exactly 8x the orthonormal 2D DCT.
 */
#define C360_DESCALE(x, n) (((x) + (1 << ((n) - 1))) >> (n))

static void c360_jpeg_fdct_8x8(int32_t data[64]) {
    int32_t *p = data;
    /* Pass 1: process rows */
    for (uint32_t row = 0u; row < 8u; ++row) {
        int32_t tmp0 = p[0] + p[7];
        int32_t tmp7 = p[0] - p[7];
        int32_t tmp1 = p[1] + p[6];
        int32_t tmp6 = p[1] - p[6];
        int32_t tmp2 = p[2] + p[5];
        int32_t tmp5 = p[2] - p[5];
        int32_t tmp3 = p[3] + p[4];
        int32_t tmp4 = p[3] - p[4];

        int32_t tmp10 = tmp0 + tmp3;
        int32_t tmp13 = tmp0 - tmp3;
        int32_t tmp11 = tmp1 + tmp2;
        int32_t tmp12 = tmp1 - tmp2;

        p[0] = (tmp10 + tmp11) << 2;
        p[4] = (tmp10 - tmp11) << 2;

        int32_t z1 = (tmp12 + tmp13) * 4433; /* 0.541196100 */
        p[2] = C360_DESCALE(z1 + tmp13 * 6270, 11);   /* +0.765366865 */
        p[6] = C360_DESCALE(z1 - tmp12 * 15137, 11);  /* -1.847759065 */

        z1 = tmp4 + tmp7;
        int32_t z2 = tmp5 + tmp6;
        int32_t z3 = tmp4 + tmp6;
        int32_t z4 = tmp5 + tmp7;
        int32_t z5 = (z3 + z4) * 9633; /* 1.175875602 */

        tmp4 = tmp4 * 2446;   /* 0.298631336 */
        tmp5 = tmp5 * 16819;  /* 2.053119869 */
        tmp6 = tmp6 * 25172;  /* 3.072711026 */
        tmp7 = tmp7 * 12299;  /* 1.501321110 */
        z1   = z1 * -7373;    /* -0.899976223 */
        z2   = z2 * -20995;   /* -2.562915447 */
        z3   = z3 * -16069;   /* -1.961570560 */
        z4   = z4 * -3196;    /* -0.390180644 */

        z3 += z5;
        z4 += z5;

        p[7] = C360_DESCALE(tmp4 + z1 + z3, 11);
        p[5] = C360_DESCALE(tmp5 + z2 + z4, 11);
        p[3] = C360_DESCALE(tmp6 + z2 + z3, 11);
        p[1] = C360_DESCALE(tmp7 + z1 + z4, 11);

        p += 8;
    }

    /* Pass 2: process columns */
    p = data;
    for (uint32_t col = 0u; col < 8u; ++col) {
        int32_t tmp0 = p[0]  + p[56];
        int32_t tmp7 = p[0]  - p[56];
        int32_t tmp1 = p[8]  + p[48];
        int32_t tmp6 = p[8]  - p[48];
        int32_t tmp2 = p[16] + p[40];
        int32_t tmp5 = p[16] - p[40];
        int32_t tmp3 = p[24] + p[32];
        int32_t tmp4 = p[24] - p[32];

        int32_t tmp10 = tmp0 + tmp3;
        int32_t tmp13 = tmp0 - tmp3;
        int32_t tmp11 = tmp1 + tmp2;
        int32_t tmp12 = tmp1 - tmp2;

        p[0]  = C360_DESCALE(tmp10 + tmp11, 2);
        p[32] = C360_DESCALE(tmp10 - tmp11, 2);

        int32_t z1 = (tmp12 + tmp13) * 4433;
        p[16] = C360_DESCALE(z1 + tmp13 * 6270, 15);
        p[48] = C360_DESCALE(z1 - tmp12 * 15137, 15);

        z1 = tmp4 + tmp7;
        int32_t z2 = tmp5 + tmp6;
        int32_t z3 = tmp4 + tmp6;
        int32_t z4 = tmp5 + tmp7;
        int32_t z5 = (z3 + z4) * 9633;

        tmp4 = tmp4 * 2446;
        tmp5 = tmp5 * 16819;
        tmp6 = tmp6 * 25172;
        tmp7 = tmp7 * 12299;
        z1   = z1 * -7373;
        z2   = z2 * -20995;
        z3   = z3 * -16069;
        z4   = z4 * -3196;

        z3 += z5;
        z4 += z5;

        p[56] = C360_DESCALE(tmp4 + z1 + z3, 15);
        p[40] = C360_DESCALE(tmp5 + z2 + z4, 15);
        p[24] = C360_DESCALE(tmp6 + z2 + z3, 15);
        p[8]  = C360_DESCALE(tmp7 + z1 + z4, 15);

        ++p;
    }
}

#undef C360_DESCALE

static inline uint32_t c360_jpeg_bit_size(uint32_t abs_v) {
    uint32_t n = 0u;
    while (abs_v != 0u) {
        ++n;
        abs_v >>= 1;
    }
    return n;
}

static void c360_jpeg_encode_block(
    C360JpegWriter *jw,
    int32_t blk[64],
    uint32_t comp,
    const int32_t q_rcp[64],
    const C360HuffTable *dc_tbl,
    const C360HuffTable *ac_tbl
) {
    c360_jpeg_fdct_8x8(blk);

    /* Quantize into zigzag order */
    int32_t qzz[64];
    for (uint32_t k = 0u; k < 64u; ++k) {
        uint32_t nat = kC360ZigZag[k];
        int32_t v = blk[nat];
        int32_t q;
        if (v >= 0) {
            q = (v * q_rcp[nat] + 131072) >> 18;
        } else {
            q = -(((-v) * q_rcp[nat] + 131072) >> 18);
        }
        if (q > 1023) q = 1023;
        else if (q < -1023) q = -1023;
        qzz[k] = q;
    }

    /* Encode DC differential */
    int32_t diff = qzz[0] - jw->last_dc[comp];
    if (diff > 2047) diff = 2047;
    else if (diff < -2047) diff = -2047;
    jw->last_dc[comp] += diff;

    if (diff == 0) {
        c360_jpeg_put_bits(jw, dc_tbl->code[0], dc_tbl->len[0]);
    } else {
        uint32_t abs_d = (diff > 0) ? (uint32_t)diff : (uint32_t)(-diff);
        uint32_t nbits = c360_jpeg_bit_size(abs_d);
        uint32_t bits  = (diff > 0) ? (uint32_t)diff : (uint32_t)(diff - 1);
        c360_jpeg_put_bits(jw, dc_tbl->code[nbits], dc_tbl->len[nbits]);
        c360_jpeg_put_bits(jw, bits, nbits);
    }

    /* Encode AC coefficients (k = 1..63) */
    uint32_t last_nz = 63u;
    while (last_nz > 0u && qzz[last_nz] == 0) {
        --last_nz;
    }

    uint32_t zero_run = 0u;
    for (uint32_t k = 1u; k <= last_nz; ++k) {
        int32_t v = qzz[k];
        if (v == 0) {
            ++zero_run;
            if (zero_run == 16u) {
                c360_jpeg_put_bits(jw, ac_tbl->code[0xF0u], ac_tbl->len[0xF0u]);
                zero_run = 0u;
            }
        } else {
            uint32_t abs_v = (v > 0) ? (uint32_t)v : (uint32_t)(-v);
            uint32_t nbits = c360_jpeg_bit_size(abs_v);
            uint32_t sym   = (zero_run << 4) | nbits;
            uint32_t bits  = (v > 0) ? (uint32_t)v : (uint32_t)(v - 1);
            c360_jpeg_put_bits(jw, ac_tbl->code[sym], ac_tbl->len[sym]);
            c360_jpeg_put_bits(jw, bits, nbits);
            zero_run = 0u;
        }
    }

    if (last_nz < 63u) {
        /* EOB (End of Block, symbol 0x00) */
        c360_jpeg_put_bits(jw, ac_tbl->code[0x00u], ac_tbl->len[0x00u]);
    }
}

static uint32_t c360_jpeg_end(C360JpegWriter *jw) {
    if (jw->bit_cnt > 0u) {
        uint32_t pad = 8u - jw->bit_cnt;
        uint8_t b = (uint8_t)(((jw->bit_buf << pad) | ((1u << pad) - 1u)) & 0xFFu);
        c360_jpeg_put_byte(jw, b);
        if (b == 0xFFu) {
            c360_jpeg_put_byte(jw, 0x00u);
        }
        jw->bit_cnt = 0u;
    }
    /* EOI marker */
    c360_jpeg_put_byte(jw, 0xFFu);
    c360_jpeg_put_byte(jw, 0xD9u);
    return jw->overflow ? 0u : jw->pos;
}

#endif /* C360_TINY_INT_JPEG_H */
