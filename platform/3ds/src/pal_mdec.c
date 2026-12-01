#include "pal_3ds.h"
#include <3ds.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef int8_t  s8;
typedef int16_t s16;
typedef int32_t s32;

/* -------------------------------------------------------------------------
 * PS1 MDEC Quantization & Zigzag Tables
 * ------------------------------------------------------------------------- */
static const u8 kZagZig[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
};

static const u8 kDefaultIqRaster[64] = {
     2, 16, 19, 22, 26, 27, 29, 34,
    16, 16, 22, 24, 27, 29, 34, 37,
    19, 22, 26, 27, 29, 34, 34, 38,
    22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48,
    26, 27, 29, 32, 35, 40, 48, 58,
    26, 27, 29, 34, 38, 46, 56, 69,
    27, 29, 35, 38, 46, 56, 69, 83
};

static u8 sIqY[64];
static u8 sIqC[64];
static bool sTablesInited = false;

static u16 sYuvLutR[1024];
static u16 sYuvLutG[1024];
static u16 sYuvLutB[1024];
static u8  sClampU8[1024];
static bool sYuvLutInited = false;

static inline u8 clamp_u8(s32 v)
{
    if ((u32)v > 255U) {
        return (v < 0) ? 0 : 255;
    }
    return (u8)v;
}

static inline s32 clamp_i32(s32 v, s32 lo, s32 hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void init_yuv_luts(void)
{
    if (sYuvLutInited) {
        return;
    }
    for (int i = 0; i < 1024; i++) {
        u8 u = clamp_u8(i - 256);
        sClampU8[i] = u;
        u32 c = (u32)u >> 3;
        sYuvLutR[i] = (u16)c;
        sYuvLutG[i] = (u16)(c << 5);
        sYuvLutB[i] = (u16)(c << 10);
    }
    sYuvLutInited = true;
}

static void reset_quant_tables(void)
{
    for (int k = 0; k < 64; k++) {
        u8 v = kDefaultIqRaster[kZagZig[k]];
        sIqY[k] = v;
        sIqC[k] = v;
    }
    init_yuv_luts();
    sTablesInited = true;
}

/* -------------------------------------------------------------------------
 * Fixed-Point 32-bit Integer 8x8 Scaled AAN IDCT
 * ------------------------------------------------------------------------- */
#define AAN_FIX_1_082 1108
#define AAN_FIX_1_414 1448
#define AAN_FIX_1_848 1892
#define AAN_FIX_2_613 2676

static const u16 kAanScale2D_Q12[64] = {
    4096, 5681, 5352, 4816, 4096, 3218, 2217, 1130,
    5681, 7880, 7423, 6681, 5681, 4464, 3075, 1567,
    5352, 7423, 6992, 6293, 5352, 4205, 2896, 1477,
    4816, 6681, 6293, 5663, 4816, 3784, 2607, 1329,
    4096, 5681, 5352, 4816, 4096, 3218, 2217, 1130,
    3218, 4464, 4205, 3784, 3218, 2529, 1742,  888,
    2217, 3075, 2896, 2607, 2217, 1742, 1200,  612,
    1130, 1567, 1477, 1329, 1130,  888,  612,  312,
};

static inline void aan_idct_1d(s32 d0, s32 d1, s32 d2, s32 d3,
                               s32 d4, s32 d5, s32 d6, s32 d7,
                               s32 out[8])
{
    s32 t10 = d0 + d4;
    s32 t11 = d0 - d4;
    s32 t13 = d2 + d6;
    s32 t12 = (((d2 - d6) * AAN_FIX_1_414 + 512) >> 10) - t13;

    s32 t0 = t10 + t13;
    s32 t3 = t10 - t13;
    s32 t1 = t11 + t12;
    s32 t2 = t11 - t12;

    s32 z13 = d5 + d3;
    s32 z10 = d5 - d3;
    s32 z11 = d1 + d7;
    s32 z12 = d1 - d7;

    s32 t7    = z11 + z13;
    s32 t11_o = ((z11 - z13) * AAN_FIX_1_414 + 512) >> 10;
    s32 z5    = ((z10 + z12) * AAN_FIX_1_848 + 512) >> 10;
    s32 t10_o = z5 - ((z12 * AAN_FIX_1_082 + 512) >> 10);
    s32 t12_o = z5 - ((z10 * AAN_FIX_2_613 + 512) >> 10);

    s32 t6 = t12_o - t7;
    s32 t5 = t11_o - t6;
    s32 t4 = t10_o - t5;

    out[0] = t0 + t7;
    out[7] = t0 - t7;
    out[1] = t1 + t6;
    out[6] = t1 - t6;
    out[2] = t2 + t5;
    out[5] = t2 - t5;
    out[3] = t3 + t4;
    out[4] = t3 - t4;
}

static inline void aan_idct_1d_top4(s32 d0, s32 d1, s32 d2, s32 d3, s32 out[8])
{
    s32 t13 = d2;
    s32 t12 = ((d2 * AAN_FIX_1_414 + 512) >> 10) - t13;

    s32 t0 = d0 + t13;
    s32 t3 = d0 - t13;
    s32 t1 = d0 + t12;
    s32 t2 = d0 - t12;

    s32 t7    = d1 + d3;
    s32 t11_o = ((d1 - d3) * AAN_FIX_1_414 + 512) >> 10;
    s32 z5    = ((d1 - d3) * AAN_FIX_1_848 + 512) >> 10;
    s32 t10_o = z5 - ((d1 * AAN_FIX_1_082 + 512) >> 10);
    s32 t12_o = z5 - (((-d3) * AAN_FIX_2_613 + 512) >> 10);

    s32 t6 = t12_o - t7;
    s32 t5 = t11_o - t6;
    s32 t4 = t10_o - t5;

    out[0] = t0 + t7;
    out[7] = t0 - t7;
    out[1] = t1 + t6;
    out[6] = t1 - t6;
    out[2] = t2 + t5;
    out[5] = t2 - t5;
    out[3] = t3 + t4;
    out[4] = t3 - t4;
}

static void idct_8x8(const s16 in[64], s8 out[64], u8 nz_rows)
{
    if (nz_rows == 1U) {
        s32 r0 = in[0], r1 = in[1], r2 = in[2], r3 = in[3];
        s32 r4 = in[4], r5 = in[5], r6 = in[6], r7 = in[7];
        if ((r1 | r2 | r3 | r4 | r5 | r6 | r7) == 0) {
            memset(out, (u8)(s8)clamp_i32((r0 + 32) >> 6, -128, 127), 64);
            return;
        }
        s32 r_out[8];
        if ((r4 | r5 | r6 | r7) == 0) {
            aan_idct_1d_top4(r0, r1, r2, r3, r_out);
        } else {
            aan_idct_1d(r0, r1, r2, r3, r4, r5, r6, r7, r_out);
        }
        for (int c = 0; c < 8; c++) {
            s8 dc = (s8)clamp_i32((r_out[c] + 32) >> 6, -128, 127);
            out[c +  0] = dc; out[c +  8] = dc; out[c + 16] = dc; out[c + 24] = dc;
            out[c + 32] = dc; out[c + 40] = dc; out[c + 48] = dc; out[c + 56] = dc;
        }
        return;
    }

    s32 tmp[64];

    if ((nz_rows & 0xF0U) == 0U) {
        for (int r = 0; r < 4; r++) {
            s32 *dst = &tmp[r * 8];
            if (!(nz_rows & (1U << r))) {
                dst[0] = 0; dst[1] = 0; dst[2] = 0; dst[3] = 0;
                dst[4] = 0; dst[5] = 0; dst[6] = 0; dst[7] = 0;
                continue;
            }
            const s16 *row = &in[r * 8];
            s32 r0 = row[0], r1 = row[1], r2 = row[2], r3 = row[3];
            s32 r4 = row[4], r5 = row[5], r6 = row[6], r7 = row[7];

            if ((r1 | r2 | r3 | r4 | r5 | r6 | r7) == 0) {
                dst[0] = r0; dst[1] = r0; dst[2] = r0; dst[3] = r0;
                dst[4] = r0; dst[5] = r0; dst[6] = r0; dst[7] = r0;
            } else if ((r4 | r5 | r6 | r7) == 0) {
                aan_idct_1d_top4(r0, r1, r2, r3, dst);
            } else {
                aan_idct_1d(r0, r1, r2, r3, r4, r5, r6, r7, dst);
            }
        }

        for (int c = 0; c < 8; c++) {
            s32 c0 = tmp[c + 0], c1 = tmp[c + 8], c2 = tmp[c + 16], c3 = tmp[c + 24];
            if ((c1 | c2 | c3) == 0) {
                s8 dc = (s8)clamp_i32((c0 + 32) >> 6, -128, 127);
                out[c +  0] = dc; out[c +  8] = dc; out[c + 16] = dc; out[c + 24] = dc;
                out[c + 32] = dc; out[c + 40] = dc; out[c + 48] = dc; out[c + 56] = dc;
                continue;
            }
            s32 col_out[8];
            aan_idct_1d_top4(c0, c1, c2, c3, col_out);

            out[c +  0] = (s8)clamp_i32((col_out[0] + 32) >> 6, -128, 127);
            out[c +  8] = (s8)clamp_i32((col_out[1] + 32) >> 6, -128, 127);
            out[c + 16] = (s8)clamp_i32((col_out[2] + 32) >> 6, -128, 127);
            out[c + 24] = (s8)clamp_i32((col_out[3] + 32) >> 6, -128, 127);
            out[c + 32] = (s8)clamp_i32((col_out[4] + 32) >> 6, -128, 127);
            out[c + 40] = (s8)clamp_i32((col_out[5] + 32) >> 6, -128, 127);
            out[c + 48] = (s8)clamp_i32((col_out[6] + 32) >> 6, -128, 127);
            out[c + 56] = (s8)clamp_i32((col_out[7] + 32) >> 6, -128, 127);
        }
        return;
    }

    for (int r = 0; r < 8; r++) {
        s32 *dst = &tmp[r * 8];
        if (!(nz_rows & (1U << r))) {
            dst[0] = 0; dst[1] = 0; dst[2] = 0; dst[3] = 0;
            dst[4] = 0; dst[5] = 0; dst[6] = 0; dst[7] = 0;
            continue;
        }
        const s16 *row = &in[r * 8];
        s32 r0 = row[0], r1 = row[1], r2 = row[2], r3 = row[3];
        s32 r4 = row[4], r5 = row[5], r6 = row[6], r7 = row[7];

        if ((r1 | r2 | r3 | r4 | r5 | r6 | r7) == 0) {
            dst[0] = r0; dst[1] = r0; dst[2] = r0; dst[3] = r0;
            dst[4] = r0; dst[5] = r0; dst[6] = r0; dst[7] = r0;
            continue;
        }
        if ((r4 | r5 | r6 | r7) == 0) {
            aan_idct_1d_top4(r0, r1, r2, r3, dst);
        } else {
            aan_idct_1d(r0, r1, r2, r3, r4, r5, r6, r7, dst);
        }
    }

    for (int c = 0; c < 8; c++) {
        s32 c0 = tmp[c +  0], c1 = tmp[c +  8], c2 = tmp[c + 16], c3 = tmp[c + 24];
        s32 c4 = tmp[c + 32], c5 = tmp[c + 40], c6 = tmp[c + 48], c7 = tmp[c + 56];

        if ((c1 | c2 | c3 | c4 | c5 | c6 | c7) == 0) {
            s8 dc = (s8)clamp_i32((c0 + 32) >> 6, -128, 127);
            out[c +  0] = dc; out[c +  8] = dc; out[c + 16] = dc; out[c + 24] = dc;
            out[c + 32] = dc; out[c + 40] = dc; out[c + 48] = dc; out[c + 56] = dc;
            continue;
        }

        s32 col_out[8];
        aan_idct_1d(c0, c1, c2, c3, c4, c5, c6, c7, col_out);

        out[c +  0] = (s8)clamp_i32((col_out[0] + 32) >> 6, -128, 127);
        out[c +  8] = (s8)clamp_i32((col_out[1] + 32) >> 6, -128, 127);
        out[c + 16] = (s8)clamp_i32((col_out[2] + 32) >> 6, -128, 127);
        out[c + 24] = (s8)clamp_i32((col_out[3] + 32) >> 6, -128, 127);
        out[c + 32] = (s8)clamp_i32((col_out[4] + 32) >> 6, -128, 127);
        out[c + 40] = (s8)clamp_i32((col_out[5] + 32) >> 6, -128, 127);
        out[c + 48] = (s8)clamp_i32((col_out[6] + 32) >> 6, -128, 127);
        out[c + 56] = (s8)clamp_i32((col_out[7] + 32) >> 6, -128, 127);
    }
}

/* -------------------------------------------------------------------------
 * MDEC RLC Block & Macroblock Decoder
 * ------------------------------------------------------------------------- */
static inline s32 sign_extend_10(u16 v)
{
    return (s32)((s16)(v << 6)) >> 6;
}

static bool decode_rlc_block(const u16 **ptr_io, const u16 *end, const u8 qt[64], s8 spatial[64])
{
    const u16 *p = *ptr_io;
    while (p < end && *p == 0xFE00U) {
        p++;
    }
    if (p >= end) {
        *ptr_io = p;
        memset(spatial, 0, 64);
        return false;
    }

    u16 first = *p++;
    u32 qscale = (first >> 10) & 0x3FU;
    s32 dc = sign_extend_10(first);
    s32 coeffs0 = clamp_i32((qscale == 0) ? (dc * 2) : (dc * (s32)qt[0]), -1024, 1023);

    if (p >= end || *p == 0xFE00U) {
        if (p < end) {
            p++;
        }
        *ptr_io = p;
        s32 dc2 = clamp_i32((coeffs0 + 4) >> 3, -128, 127);
        memset(spatial, (u8)(s8)dc2, 64);
        return true;
    }

    s16 coeffs[64];
    memset(coeffs, 0, sizeof(coeffs));
    coeffs[0] = (s16)(coeffs0 << 3);
    u8 nz_rows = (coeffs0 != 0) ? 1U : 0U;

    u32 k = 0;
    while (p < end) {
        u16 w = *p++;
        if (w == 0xFE00U) {
            break;
        }
        u32 run = (w >> 10) & 0x3FU;
        s32 level = sign_extend_10(w);
        k += run + 1U;
        if (k >= 64U) {
            continue;
        }
        u32 dst_idx;
        s32 val;
        if (qscale == 0) {
            dst_idx = k;
            val = clamp_i32(level * 2, -1024, 1023);
        } else {
            dst_idx = kZagZig[k];
            s32 prod = level * (s32)qt[k] * (s32)qscale;
            s32 qval = (prod >= 0) ? ((prod + 4) >> 3) : -((-prod + 4) >> 3);
            val = clamp_i32(qval, -1024, 1023);
        }
        if (val != 0) {
            coeffs[dst_idx] = (s16)((val * (s32)kAanScale2D_Q12[dst_idx] + 256) >> 9);
            nz_rows |= (u8)(1U << (dst_idx >> 3));
        }
    }

    *ptr_io = p;
    if (nz_rows == 0U) {
        memset(spatial, 0, 64);
        return true;
    }
    idct_8x8(coeffs, spatial, nz_rows);
    return true;
}

static inline void yuv_quad_16bit(const s8 *y_top, const s8 *y_bot,
                                  s32 cr_v, s32 cb_v,
                                  u32 *dst_top, u32 *dst_bot, u32 stp_bit)
{
    s32 r_base = ((5743 * cr_v + 2048) >> 12) + 384;
    s32 g_base = ((-1408 * cb_v - 2926 * cr_v + 2048) >> 12) + 384;
    s32 b_base = ((7258 * cb_v + 2048) >> 12) + 384;

    const u16 *lr = &sYuvLutR[r_base];
    const u16 *lg = &sYuvLutG[g_base];
    const u16 *lb = &sYuvLutB[b_base];

    s32 yt0 = y_top[0], yt1 = y_top[1];
    u32 p0 = (u32)(lr[yt0] | lg[yt0] | lb[yt0]) | stp_bit;
    u32 p1 = (u32)(lr[yt1] | lg[yt1] | lb[yt1]) | stp_bit;
    *dst_top = p0 | (p1 << 16);

    s32 yb0 = y_bot[0], yb1 = y_bot[1];
    u32 p2 = (u32)(lr[yb0] | lg[yb0] | lb[yb0]) | stp_bit;
    u32 p3 = (u32)(lr[yb1] | lg[yb1] | lb[yb1]) | stp_bit;
    *dst_bot = p2 | (p3 << 16);
}

static inline void yuv_half_16bit(const s8 *yl, const s8 *yr,
                                  const s8 *cr_half, const s8 *cb_half,
                                  u32 *out_half, u32 stp_bit)
{
    for (int qy = 0; qy < 4; qy++) {
        u32 *dst_top = out_half + qy * 16;
        u32 *dst_bot = dst_top + 8;
        const s8 *cr_row = cr_half + qy * 8;
        const s8 *cb_row = cb_half + qy * 8;
        const s8 *yl_row = yl + qy * 16;
        const s8 *yr_row = yr + qy * 16;

        for (int qx = 0; qx < 4; qx++) {
            const s8 *y_top = yl_row + qx * 2;
            yuv_quad_16bit(y_top, y_top + 8, cr_row[qx], cb_row[qx],
                           &dst_top[qx], &dst_bot[qx], stp_bit);
        }
        for (int qx = 0; qx < 4; qx++) {
            const s8 *y_top = yr_row + qx * 2;
            yuv_quad_16bit(y_top, y_top + 8, cr_row[4 + qx], cb_row[4 + qx],
                           &dst_top[4 + qx], &dst_bot[4 + qx], stp_bit);
        }
    }
}

static inline void yuv_quad_24bit(const s8 *y_top, const s8 *y_bot,
                                  s32 cr_v, s32 cb_v,
                                  u8 *dst_top, u8 *dst_bot)
{
    s32 r_base = ((5743 * cr_v + 2048) >> 12) + 128;
    s32 g_base = ((-1408 * cb_v - 2926 * cr_v + 2048) >> 12) + 128;
    s32 b_base = ((7258 * cb_v + 2048) >> 12) + 128;

    s32 r_off = r_base + 256;
    s32 g_off = g_base + 256;
    s32 b_off = b_base + 256;

    s32 y00 = y_top[0];
    dst_top[0] = sClampU8[y00 + r_off];
    dst_top[1] = sClampU8[y00 + g_off];
    dst_top[2] = sClampU8[y00 + b_off];

    s32 y01 = y_top[1];
    dst_top[3] = sClampU8[y01 + r_off];
    dst_top[4] = sClampU8[y01 + g_off];
    dst_top[5] = sClampU8[y01 + b_off];

    s32 y10 = y_bot[0];
    dst_bot[0] = sClampU8[y10 + r_off];
    dst_bot[1] = sClampU8[y10 + g_off];
    dst_bot[2] = sClampU8[y10 + b_off];

    s32 y11 = y_bot[1];
    dst_bot[3] = sClampU8[y11 + r_off];
    dst_bot[4] = sClampU8[y11 + g_off];
    dst_bot[5] = sClampU8[y11 + b_off];
}

static inline void yuv_half_24bit(const s8 *yl, const s8 *yr,
                                  const s8 *cr_half, const s8 *cb_half,
                                  u8 *out8_half)
{
    for (int qy = 0; qy < 4; qy++) {
        u8 *dst_top = out8_half + qy * 96;
        u8 *dst_bot = dst_top + 48;
        const s8 *cr_row = cr_half + qy * 8;
        const s8 *cb_row = cb_half + qy * 8;
        const s8 *yl_row = yl + qy * 16;
        const s8 *yr_row = yr + qy * 16;

        for (int qx = 0; qx < 4; qx++) {
            const s8 *y_top = yl_row + qx * 2;
            yuv_quad_24bit(y_top, y_top + 8, cr_row[qx], cb_row[qx],
                           dst_top + qx * 6, dst_bot + qx * 6);
        }
        for (int qx = 0; qx < 4; qx++) {
            const s8 *y_top = yr_row + qx * 2;
            yuv_quad_24bit(y_top, y_top + 8, cr_row[4 + qx], cb_row[4 + qx],
                           dst_top + 24 + qx * 6, dst_bot + 24 + qx * 6);
        }
    }
}

static void decode_macroblock(const u16 **ptr_io, const u16 *end, int mode, u32 *out_words)
{
    s8 cr[64], cb[64], y0[64], y1[64], y2[64], y3[64];

    decode_rlc_block(ptr_io, end, sIqC, cr);
    decode_rlc_block(ptr_io, end, sIqC, cb);
    decode_rlc_block(ptr_io, end, sIqY, y0);
    decode_rlc_block(ptr_io, end, sIqY, y1);
    decode_rlc_block(ptr_io, end, sIqY, y2);
    decode_rlc_block(ptr_io, end, sIqY, y3);

    if (mode & 1) {
        u8 *out8 = (u8 *)out_words;
        yuv_half_24bit(y0, y1, cr, cb, out8);
        yuv_half_24bit(y2, y3, cr + 32, cb + 32, out8 + 384);
    } else {
        u32 stp_bit = (mode & 2) ? 0x8000U : 0x0000U;
        yuv_half_16bit(y0, y1, cr, cb, out_words, stp_bit);
        yuv_half_16bit(y2, y3, cr + 32, cb + 32, out_words + 64, stp_bit);
    }
}

/* -------------------------------------------------------------------------
 * Worker Thread & Macroblock Ring Buffer
 * ------------------------------------------------------------------------- */
#define MB_RING_CAP       256U
#define MB_MAX_WORDS      192U
#define WORKER_STACK_SIZE (16 * 1024)

static u32 sMbRing[MB_RING_CAP][MB_MAX_WORDS];
static u32 sRingHead = 0;
static u32 sRingTail = 0;

static LightEvent sWorkerJobEvent;
static LightEvent sWorkerIdleEvent;
static LightEvent sRingDataEvent;
static LightEvent sRingSpaceEvent;

static Thread sWorkerThread = NULL;
static bool sThreadInitAttempted = false;

static volatile u32 sWorkerBusy      = 0;
static volatile u32 sWorkerCancel    = 0;
static volatile u32 sStreamDone      = 1;
static volatile u32 sWaitingForData  = 0;
static volatile u32 sWaitingForSpace = 0;

static const u16 * volatile sRlcPtr = NULL;
static const u16 * volatile sRlcEnd = NULL;
static volatile int sDecodeMode = 0;

static u32 sCurMbWordPos = 0;
static u32 sFallbackMb[MB_MAX_WORDS];
static bool sFallbackMbValid = false;

/* Hardware register & input accumulation state */
static u32  sCtrlReg        = 0;
static u32  sCmdHeader      = 0;
static u32  sExpectedParams = 0;
static bool sCmdActive      = false;
static u32 *sInBuf          = NULL;
static u32  sInCap          = 0;
static u32  sInPos          = 0;

static void mdec_worker_thread(void *arg)
{
    (void)arg;
    for (;;) {
        LightEvent_Wait(&sWorkerJobEvent);

        const u16 *ptr = sRlcPtr;
        const u16 *end = sRlcEnd;
        int mode = sDecodeMode;
        u32 produced_since_sig = 0;

        while (!__atomic_load_n(&sWorkerCancel, __ATOMIC_ACQUIRE)) {
            while (ptr < end && *ptr == 0xFE00U) {
                ptr++;
            }
            if (ptr >= end) {
                __atomic_store_n(&sStreamDone, 1, __ATOMIC_RELEASE);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                if (__atomic_load_n(&sWaitingForData, __ATOMIC_RELAXED) || produced_since_sig > 0) {
                    LightEvent_Signal(&sRingDataEvent);
                }
                break;
            }

            u32 head = __atomic_load_n(&sRingHead, __ATOMIC_RELAXED);
            u32 tail = __atomic_load_n(&sRingTail, __ATOMIC_ACQUIRE);
            if ((head - tail) >= MB_RING_CAP) {
                for (;;) {
                    if (__atomic_load_n(&sWorkerCancel, __ATOMIC_ACQUIRE)) {
                        break;
                    }
                    __atomic_store_n(&sWaitingForSpace, 1, __ATOMIC_RELAXED);
                    __atomic_thread_fence(__ATOMIC_SEQ_CST);
                    tail = __atomic_load_n(&sRingTail, __ATOMIC_ACQUIRE);
                    if ((head - tail) < MB_RING_CAP ||
                        __atomic_load_n(&sWorkerCancel, __ATOMIC_ACQUIRE)) {
                        __atomic_store_n(&sWaitingForSpace, 0, __ATOMIC_RELAXED);
                        break;
                    }
                    LightEvent_Wait(&sRingSpaceEvent);
                    __atomic_store_n(&sWaitingForSpace, 0, __ATOMIC_RELAXED);
                }
            }

            if (__atomic_load_n(&sWorkerCancel, __ATOMIC_ACQUIRE)) {
                break;
            }

            decode_macroblock(&ptr, end, mode, sMbRing[head & (MB_RING_CAP - 1)]);

            __atomic_store_n(&sRingHead, head + 1U, __ATOMIC_RELEASE);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            produced_since_sig++;
            if (produced_since_sig >= 16U ||
                __atomic_load_n(&sWaitingForData, __ATOMIC_RELAXED)) {
                produced_since_sig = 0;
                LightEvent_Signal(&sRingDataEvent);
            }
        }

        __atomic_store_n(&sWorkerBusy, 0, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (__atomic_load_n(&sWaitingForData, __ATOMIC_RELAXED)) {
            LightEvent_Signal(&sRingDataEvent);
        }
        LightEvent_Signal(&sWorkerIdleEvent);
    }
}

static void ensure_mdec_init(void)
{
    if (!sTablesInited) {
        reset_quant_tables();
    }
    if (sThreadInitAttempted) {
        return;
    }
    sThreadInitAttempted = true;

    LightEvent_Init(&sWorkerJobEvent, RESET_ONESHOT);
    LightEvent_Init(&sWorkerIdleEvent, RESET_ONESHOT);
    LightEvent_Init(&sRingDataEvent, RESET_ONESHOT);
    LightEvent_Init(&sRingSpaceEvent, RESET_ONESHOT);

    s32 main_prio = 0x30;
    svcGetThreadPriority(&main_prio, CUR_THREAD_HANDLE);
    int worker_prio = (int)main_prio - 1;
    if (worker_prio < 0x18) worker_prio = 0x18;
    if (worker_prio > 0x3F) worker_prio = 0x3F;

    sWorkerThread = threadCreate(mdec_worker_thread, NULL, WORKER_STACK_SIZE, worker_prio, 2, false);
}

static void stop_worker_job(void)
{
    if (!sWorkerThread) {
        return;
    }
    if (__atomic_load_n(&sWorkerBusy, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&sWorkerCancel, 1, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        LightEvent_Signal(&sRingSpaceEvent);
        LightEvent_Signal(&sWorkerJobEvent);
        while (__atomic_load_n(&sWorkerBusy, __ATOMIC_ACQUIRE)) {
            LightEvent_Wait(&sWorkerIdleEvent);
        }
    }
}

static bool drain_words(u32 *dst, u32 total_words, u32 *io_offset, bool blocking)
{
    const u32 mb_words = (sDecodeMode & 1) ? 192U : 128U;
    u32 off = *io_offset;

    while (off < total_words) {
        if (sWorkerThread) {
            u32 tail = __atomic_load_n(&sRingTail, __ATOMIC_RELAXED);
            u32 head = __atomic_load_n(&sRingHead, __ATOMIC_ACQUIRE);

            if (head == tail) {
                if (__atomic_load_n(&sStreamDone, __ATOMIC_ACQUIRE)) {
                    memset(dst + off, 0, (size_t)(total_words - off) * sizeof(u32));
                    off = total_words;
                    break;
                }
                if (!blocking) {
                    *io_offset = off;
                    return false;
                }
                __atomic_store_n(&sWaitingForData, 1, __ATOMIC_RELAXED);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                head = __atomic_load_n(&sRingHead, __ATOMIC_ACQUIRE);
                if (head == tail && !__atomic_load_n(&sStreamDone, __ATOMIC_ACQUIRE)) {
                    LightEvent_Wait(&sRingDataEvent);
                }
                __atomic_store_n(&sWaitingForData, 0, __ATOMIC_RELAXED);
                continue;
            }

            const u32 *mb = sMbRing[tail & (MB_RING_CAP - 1)];
            u32 avail = mb_words - sCurMbWordPos;
            u32 need = total_words - off;
            u32 take = (avail < need) ? avail : need;

            memcpy(dst + off, mb + sCurMbWordPos, (size_t)take * sizeof(u32));
            off += take;
            sCurMbWordPos += take;

            if (sCurMbWordPos >= mb_words) {
                sCurMbWordPos = 0;
                __atomic_store_n(&sRingTail, tail + 1U, __ATOMIC_RELEASE);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                if (__atomic_load_n(&sWaitingForSpace, __ATOMIC_RELAXED)) {
                    LightEvent_Signal(&sRingSpaceEvent);
                }
            }
        } else {
            if (!sFallbackMbValid) {
                while (sRlcPtr < sRlcEnd && *sRlcPtr == 0xFE00U) {
                    sRlcPtr++;
                }
                if (sRlcPtr >= sRlcEnd) {
                    __atomic_store_n(&sStreamDone, 1, __ATOMIC_RELEASE);
                    memset(dst + off, 0, (size_t)(total_words - off) * sizeof(u32));
                    off = total_words;
                    break;
                }
                const u16 *p = sRlcPtr;
                if ((total_words - off) >= mb_words) {
                    decode_macroblock(&p, sRlcEnd, sDecodeMode, dst + off);
                    sRlcPtr = p;
                    off += mb_words;
                    continue;
                }
                decode_macroblock(&p, sRlcEnd, sDecodeMode, sFallbackMb);
                sRlcPtr = p;
                sCurMbWordPos = 0;
                sFallbackMbValid = true;
            }

            u32 avail = mb_words - sCurMbWordPos;
            u32 need = total_words - off;
            u32 take = (avail < need) ? avail : need;

            memcpy(dst + off, sFallbackMb + sCurMbWordPos, (size_t)take * sizeof(u32));
            off += take;
            sCurMbWordPos += take;

            if (sCurMbWordPos >= mb_words) {
                sCurMbWordPos = 0;
                sFallbackMbValid = false;
            }
        }
    }

    *io_offset = off;
    return true;
}

static void mdec_exec_command(u32 header, const u32 *params, u32 param_words)
{
    u32 cmd = header >> 29;
    if (cmd == 2U) {
        if (param_words >= 16U) {
            memcpy(sIqY, params, 64);
        }
        if ((header & 1U) && param_words >= 32U) {
            memcpy(sIqC, params + 16, 64);
        }
        return;
    }
    if (cmd == 3U) {
        return;
    }
    if (cmd != 1U) {
        return;
    }

    stop_worker_job();

    u32 depth = (header >> 27) & 3U;
    u32 bit15 = (header >> 25) & 1U;
    sDecodeMode = (depth == 2U) ? 1 : (bit15 ? 2 : 0);

    sRlcPtr = (const u16 *)params;
    sRlcEnd = sRlcPtr + (param_words * 2U);

    sRingHead = 0;
    sRingTail = 0;
    sWaitingForData = 0;
    sWaitingForSpace = 0;
    sCurMbWordPos = 0;
    sFallbackMbValid = false;
    __atomic_store_n(&sStreamDone, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&sWorkerCancel, 0, __ATOMIC_RELEASE);

    if (sWorkerThread) {
        __atomic_store_n(&sWorkerBusy, 1, __ATOMIC_RELEASE);
        LightEvent_Signal(&sWorkerJobEvent);
    }
}

/* -------------------------------------------------------------------------
 * Public Hardware MDEC Interface (pal_3ds.h)
 * ------------------------------------------------------------------------- */
void pal_mdec_reset(void)
{
    ensure_mdec_init();
    stop_worker_job();
    reset_quant_tables();

    sRlcPtr = NULL;
    sRlcEnd = NULL;
    __atomic_store_n(&sStreamDone, 1, __ATOMIC_RELEASE);
    sWaitingForData = 0;
    sWaitingForSpace = 0;
    sRingHead = 0;
    sRingTail = 0;
    sCurMbWordPos = 0;
    sFallbackMbValid = false;

    sCtrlReg = 0;
    sCmdHeader = 0;
    sExpectedParams = 0;
    sCmdActive = false;
    sInPos = 0;
}

void pal_mdec_write_cmd(u32 word)
{
    ensure_mdec_init();

    if (!sCmdActive) {
        sCmdHeader = word;
        u32 cmd = word >> 29;
        if (cmd == 1U) {
            sExpectedParams = word & 0xFFFFU;
        } else if (cmd == 2U) {
            sExpectedParams = (word & 1U) ? 32U : 16U;
        } else if (cmd == 3U) {
            sExpectedParams = 32U;
        } else {
            sExpectedParams = 0U;
        }

        sInPos = 0;
        if (sExpectedParams == 0U) {
            mdec_exec_command(sCmdHeader, NULL, 0U);
            return;
        }
        if (sExpectedParams > sInCap) {
            stop_worker_job();
            u32 *nb = (u32 *)realloc(sInBuf, (size_t)sExpectedParams * sizeof(u32));
            if (!nb) {
                return;
            }
            sInBuf = nb;
            sInCap = sExpectedParams;
        }
        sCmdActive = true;
        return;
    }

    if (sInPos < sExpectedParams) {
        sInBuf[sInPos++] = word;
    }
    if (sInPos >= sExpectedParams) {
        sCmdActive = false;
        mdec_exec_command(sCmdHeader, sInBuf, sExpectedParams);
    }
}

void pal_mdec_write_ctrl(u32 word)
{
    if (word & 0x80000000U) {
        pal_mdec_reset();
    }
    sCtrlReg = word;
}

u32 pal_mdec_read_data(void)
{
    ensure_mdec_init();
    u32 w = 0;
    u32 off = 0;
    drain_words(&w, 1U, &off, true);
    return w;
}

u32 pal_mdec_read_status(void)
{
    bool worker_active = (__atomic_load_n(&sWorkerThread, __ATOMIC_ACQUIRE) != NULL);
    bool out_empty = __atomic_load_n(&sStreamDone, __ATOMIC_ACQUIRE) &&
                     (__atomic_load_n(&sRingHead, __ATOMIC_ACQUIRE) == __atomic_load_n(&sRingTail, __ATOMIC_RELAXED)) &&
                     (worker_active || ((sRlcPtr >= sRlcEnd) && !sFallbackMbValid));

    u32 st = 0;
    if (out_empty) {
        st |= (1U << 31);
    }
    if (sCtrlReg & (1U << 30)) {
        st |= (1U << 28); /* Data-In Request */
    }
    if ((sCtrlReg & (1U << 29)) && !out_empty) {
        st |= (1U << 27); /* Data-Out Request */
    }
    st |= ((sCmdHeader >> 25) & 0x0FU) << 23;
    if (sCmdActive && sInPos < sExpectedParams) {
        st |= (sExpectedParams - sInPos - 1U) & 0xFFFFU;
    } else {
        st |= 0xFFFFU;
    }
    return st;
}

int pal_mdec_has_output(void)
{
    bool worker_active = (__atomic_load_n(&sWorkerThread, __ATOMIC_ACQUIRE) != NULL);
    bool out_empty = __atomic_load_n(&sStreamDone, __ATOMIC_ACQUIRE) &&
                     (__atomic_load_n(&sRingHead, __ATOMIC_ACQUIRE) == __atomic_load_n(&sRingTail, __ATOMIC_RELAXED)) &&
                     (worker_active || ((sRlcPtr >= sRlcEnd) && !sFallbackMbValid));
    return out_empty ? 0 : 1;
}

void pal_mdec_dma_in(const u32 *src, u32 words)
{
    if (!src || words == 0U) {
        return;
    }
    ensure_mdec_init();

    if (!sCmdActive) {
        pal_mdec_write_cmd(src[0]);
        src++;
        words--;
    }

    while (sCmdActive && words > 0U) {
        u32 rem = sExpectedParams - sInPos;
        u32 take = (words < rem) ? words : rem;
        memcpy(sInBuf + sInPos, src, (size_t)take * sizeof(u32));
        sInPos += take;
        src += take;
        words -= take;
        if (sInPos >= sExpectedParams) {
            sCmdActive = false;
            mdec_exec_command(sCmdHeader, sInBuf, sExpectedParams);
        }
    }

    if (sCmdActive && (sCmdHeader >> 29) == 1U && sInPos > 0U &&
        (sExpectedParams - sInPos) < 32U) {
        while (sInPos < sExpectedParams) {
            sInBuf[sInPos++] = 0xFE00FE00U;
        }
        sCmdActive = false;
        mdec_exec_command(sCmdHeader, sInBuf, sExpectedParams);
    }
}

void pal_mdec_dma_out(u32 *dst, u32 words)
{
    if (!dst || words == 0U) {
        return;
    }
    ensure_mdec_init();
    u32 off = 0;
    drain_words(dst, words, &off, true);
}
