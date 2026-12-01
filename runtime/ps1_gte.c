#include "ps1_cpu.h"
#include <string.h>

/* GTE Control Register indices */
enum {
    GTE_RT11RT12 = 0, GTE_RT13RT21 = 1, GTE_RT22RT23 = 2, GTE_RT31RT32 = 3, GTE_RT33 = 4,
    GTE_TRX = 5, GTE_TRY = 6, GTE_TRZ = 7,
    GTE_L11L12 = 8, GTE_L13L21 = 9, GTE_L22L23 = 10, GTE_L31L32 = 11, GTE_L33 = 12,
    GTE_RBK = 13, GTE_GBK = 14, GTE_BBK = 15,
    GTE_LR1LR2 = 16, GTE_LR3LG1 = 17, GTE_LG2LG3 = 18, GTE_LB1LB2 = 19, GTE_LB3 = 20,
    GTE_RFC = 21, GTE_GFC = 22, GTE_BFC = 23,
    GTE_OFX = 24, GTE_OFY = 25,
    GTE_H = 26, GTE_DQA = 27, GTE_DQB = 28,
    GTE_ZSF3 = 29, GTE_ZSF4 = 30, GTE_FLAG = 31
};

/* GTE Data Register indices */
enum {
    GTE_VXY0 = 0, GTE_VZ0 = 1,
    GTE_VXY1 = 2, GTE_VZ1 = 3,
    GTE_VXY2 = 4, GTE_VZ2 = 5,
    GTE_RGBC = 6, GTE_OTZ = 7,
    GTE_IR0 = 8, GTE_IR1 = 9, GTE_IR2 = 10, GTE_IR3 = 11,
    GTE_SXY0 = 12, GTE_SXY1 = 13, GTE_SXY2 = 14, GTE_SXYP = 15,
    GTE_SZ0 = 16, GTE_SZ1 = 17, GTE_SZ2 = 18, GTE_SZ3 = 19,
    GTE_RGB0 = 20, GTE_RGB1 = 21, GTE_RGB2 = 22,
    GTE_RES1 = 23,
    GTE_MAC0 = 24, GTE_MAC1 = 25, GTE_MAC2 = 26, GTE_MAC3 = 27,
    GTE_IRGB = 28, GTE_ORGB = 29,
    GTE_LZCS = 30, GTE_LZCR = 31
};

static inline s16 lo16s(u32 v) { return (s16)(v & 0xFFFFu); }
static inline s16 hi16s(u32 v) { return (s16)(v >> 16); }

static inline u32 gte_clz(u32 v) {
    u32 x = v ^ ((v & 0x80000000u) ? 0xFFFFFFFFu : 0u);
    return x ? (u32)__builtin_clz(x) : 32u;
}

static void gte_update_flag_summary(Ps1Cpu *cpu) {
    u32 f = cpu->cop2_c[GTE_FLAG] & 0x7FFFF000u;
    if (f & 0x7F87E000u) f |= 0x80000000u;
    cpu->cop2_c[GTE_FLAG] = f;
}

static s64 gte_check_mac44(Ps1Cpu *cpu, int idx, s64 val) {
    const s64 max44 = ((s64)1 << 43) - 1;
    const s64 min44 = -((s64)1 << 43);
    if (val > max44) {
        cpu->cop2_c[GTE_FLAG] |= (1u << (30 - idx));
    } else if (val < min44) {
        cpu->cop2_c[GTE_FLAG] |= (1u << (27 - idx));
    }
    return val;
}

static s64 gte_check_mac0(Ps1Cpu *cpu, s64 val) {
    if (val > 0x7FFFFFFFLL) {
        cpu->cop2_c[GTE_FLAG] |= (1u << 16);
    } else if (val < -0x80000000LL) {
        cpu->cop2_c[GTE_FLAG] |= (1u << 15);
    }
    return val;
}

static s32 gte_sat_ir123(Ps1Cpu *cpu, int idx, s64 val, int lm) {
    s64 min_v = lm ? 0 : -0x8000;
    s64 max_v = 0x7FFF;
    if (val < min_v) {
        cpu->cop2_c[GTE_FLAG] |= (1u << (24 - idx));
        val = min_v;
    } else if (val > max_v) {
        cpu->cop2_c[GTE_FLAG] |= (1u << (24 - idx));
        val = max_v;
    }
    cpu->cop2_d[GTE_IR1 + idx] = (u32)(s32)(s16)val;
    return (s32)val;
}

static s32 gte_sat_ir0(Ps1Cpu *cpu, s64 val) {
    if (val < 0) {
        cpu->cop2_c[GTE_FLAG] |= (1u << 12);
        val = 0;
    } else if (val > 0x1000) {
        cpu->cop2_c[GTE_FLAG] |= (1u << 12);
        val = 0x1000;
    }
    cpu->cop2_d[GTE_IR0] = (u32)(s32)(s16)val;
    return (s32)val;
}

static s16 gte_sat_sxy(Ps1Cpu *cpu, int is_y, s32 val) {
    if (val < -0x400) {
        cpu->cop2_c[GTE_FLAG] |= is_y ? (1u << 13) : (1u << 14);
        return -0x400;
    }
    if (val > 0x3FF) {
        cpu->cop2_c[GTE_FLAG] |= is_y ? (1u << 13) : (1u << 14);
        return 0x3FF;
    }
    return (s16)val;
}

static u16 gte_sat_sz3(Ps1Cpu *cpu, s64 val) {
    if (val < 0) {
        cpu->cop2_c[GTE_FLAG] |= (1u << 18);
        return 0;
    }
    if (val > 0xFFFF) {
        cpu->cop2_c[GTE_FLAG] |= (1u << 18);
        return 0xFFFFu;
    }
    return (u16)val;
}

static u8 gte_sat_rgb(Ps1Cpu *cpu, int ch, s32 val) {
    if (val < 0) {
        cpu->cop2_c[GTE_FLAG] |= (1u << (21 - ch));
        return 0;
    }
    if (val > 0xFF) {
        cpu->cop2_c[GTE_FLAG] |= (1u << (21 - ch));
        return 0xFFu;
    }
    return (u8)val;
}

static void gte_push_sxy(Ps1Cpu *cpu, s16 sx, s16 sy) {
    cpu->cop2_d[GTE_SXY0] = cpu->cop2_d[GTE_SXY1];
    cpu->cop2_d[GTE_SXY1] = cpu->cop2_d[GTE_SXY2];
    cpu->cop2_d[GTE_SXY2] = ((u32)(u16)sy << 16) | (u16)sx;
}

static void gte_push_sz(Ps1Cpu *cpu, u16 sz) {
    cpu->cop2_d[GTE_SZ0] = cpu->cop2_d[GTE_SZ1];
    cpu->cop2_d[GTE_SZ1] = cpu->cop2_d[GTE_SZ2];
    cpu->cop2_d[GTE_SZ2] = cpu->cop2_d[GTE_SZ3];
    cpu->cop2_d[GTE_SZ3] = sz;
}

static void gte_push_rgb(Ps1Cpu *cpu, u8 r, u8 g, u8 b, u8 code) {
    cpu->cop2_d[GTE_RGB0] = cpu->cop2_d[GTE_RGB1];
    cpu->cop2_d[GTE_RGB1] = cpu->cop2_d[GTE_RGB2];
    cpu->cop2_d[GTE_RGB2] = ((u32)code << 24) | ((u32)b << 16) | ((u32)g << 8) | r;
}

static const u8 kUnrTable[257] = {
    0xFF,0xFD,0xFB,0xF9,0xF7,0xF5,0xF3,0xF1,0xEF,0xEE,0xEC,0xEA,0xE8,0xE6,0xE4,0xE3,
    0xE1,0xDF,0xDD,0xDC,0xDA,0xD8,0xD6,0xD5,0xD3,0xD1,0xD0,0xCE,0xCD,0xCB,0xC9,0xC8,
    0xC6,0xC5,0xC3,0xC1,0xC0,0xBE,0xBD,0xBB,0xBA,0xB8,0xB7,0xB5,0xB4,0xB2,0xB1,0xB0,
    0xAE,0xAD,0xAB,0xAA,0xA9,0xA7,0xA6,0xA4,0xA3,0xA2,0xA0,0x9F,0x9E,0x9C,0x9B,0x9A,
    0x99,0x97,0x96,0x95,0x94,0x92,0x91,0x90,0x8F,0x8D,0x8C,0x8B,0x8A,0x89,0x87,0x86,
    0x85,0x84,0x83,0x82,0x81,0x7F,0x7E,0x7D,0x7C,0x7B,0x7A,0x79,0x78,0x77,0x75,0x74,
    0x73,0x72,0x71,0x70,0x6F,0x6E,0x6D,0x6C,0x6B,0x6A,0x69,0x68,0x67,0x66,0x65,0x64,
    0x63,0x62,0x61,0x60,0x5F,0x5E,0x5D,0x5D,0x5C,0x5B,0x5A,0x59,0x58,0x57,0x56,0x55,
    0x54,0x53,0x53,0x52,0x51,0x50,0x4F,0x4E,0x4D,0x4D,0x4C,0x4B,0x4A,0x49,0x48,0x48,
    0x47,0x46,0x45,0x44,0x43,0x43,0x42,0x41,0x40,0x3F,0x3F,0x3E,0x3D,0x3C,0x3C,0x3B,
    0x3A,0x39,0x39,0x38,0x37,0x36,0x36,0x35,0x34,0x33,0x33,0x32,0x31,0x31,0x30,0x2F,
    0x2E,0x2E,0x2D,0x2C,0x2C,0x2B,0x2A,0x2A,0x29,0x28,0x28,0x27,0x26,0x26,0x25,0x24,
    0x24,0x23,0x22,0x22,0x21,0x20,0x20,0x1F,0x1E,0x1E,0x1D,0x1D,0x1C,0x1B,0x1B,0x1A,
    0x19,0x19,0x18,0x18,0x17,0x16,0x16,0x15,0x15,0x14,0x14,0x13,0x12,0x12,0x11,0x11,
    0x10,0x0F,0x0F,0x0E,0x0E,0x0D,0x0D,0x0C,0x0C,0x0B,0x0A,0x0A,0x09,0x09,0x08,0x08,
    0x07,0x07,0x06,0x06,0x05,0x05,0x04,0x04,0x03,0x03,0x02,0x02,0x01,0x01,0x00,0x00,
    0x00
};

/* PS1 hardware UNR division: returns ~ (H * 0x10000 / sz3) clamped to 0x1FFFF */
static inline u32 gte_unr_div(Ps1Cpu *cpu, u16 h, u16 sz3) {
    if (sz3 * 2u <= h) {
        cpu->cop2_c[GTE_FLAG] |= (1u << 17);
        return 0x1FFFFu;
    }
    u32 z = (u32)__builtin_clz((u32)sz3) - 16u;
    u32 n = (u32)h << z;
    u32 d = (u32)sz3 << z;
    u32 u = (u32)kUnrTable[(d - 0x7FC0u) >> 7] + 0x101u;
    d = (0x2000080u - (d * u)) >> 8;
    d = (0x0000080u + (d * u)) >> 8;
    u32 res = (u32)(((u64)n * d + 0x8000u) >> 16);
    if (res > 0x1FFFFu) {
        res = 0x1FFFFu;
    }
    return res;
}

static void gte_get_mat(Ps1Cpu *cpu, int mx, s16 m[3][3]) {
    if (mx == 3) {
        memset(m, 0, sizeof(s16) * 9);
        return;
    }
    u32 base = (u32)mx * 8u;
    m[0][0] = lo16s(cpu->cop2_c[base + 0]); m[0][1] = hi16s(cpu->cop2_c[base + 0]);
    m[0][2] = lo16s(cpu->cop2_c[base + 1]); m[1][0] = hi16s(cpu->cop2_c[base + 1]);
    m[1][1] = lo16s(cpu->cop2_c[base + 2]); m[1][2] = hi16s(cpu->cop2_c[base + 2]);
    m[2][0] = lo16s(cpu->cop2_c[base + 3]); m[2][1] = hi16s(cpu->cop2_c[base + 3]);
    m[2][2] = lo16s(cpu->cop2_c[base + 4]);
}

static void gte_get_vec(Ps1Cpu *cpu, int vx, s16 v[3]) {
    if (vx < 3) {
        u32 idx = (u32)vx * 2u;
        v[0] = lo16s(cpu->cop2_d[idx]);
        v[1] = hi16s(cpu->cop2_d[idx]);
        v[2] = lo16s(cpu->cop2_d[idx + 1]);
    } else {
        v[0] = (s16)cpu->cop2_d[GTE_IR1];
        v[1] = (s16)cpu->cop2_d[GTE_IR2];
        v[2] = (s16)cpu->cop2_d[GTE_IR3];
    }
}

static void gte_get_tr(Ps1Cpu *cpu, int tx, s32 tr[3]) {
    if (tx == 3) {
        tr[0] = tr[1] = tr[2] = 0;
        return;
    }
    u32 base = (tx == 0) ? GTE_TRX : (tx == 1 ? GTE_RBK : GTE_RFC);
    tr[0] = (s32)cpu->cop2_c[base + 0];
    tr[1] = (s32)cpu->cop2_c[base + 1];
    tr[2] = (s32)cpu->cop2_c[base + 2];
}

static void gte_cmd_mvmva_loaded(Ps1Cpu *cpu, const s16 m[3][3], int vx, const s32 tr[3], int shift, int lm) {
    s16 v[3];
    gte_get_vec(cpu, vx, v);

    for (int i = 0; i < 3; i++) {
        s64 acc;
        if ((u32)(tr[i] + 0x40000000) < 0x80000000u) {
            acc = ((s64)tr[i] << 12) +
                  (s64)((s32)m[i][0] * v[0]) +
                  (s64)((s32)m[i][1] * v[1]) +
                  (s64)((s32)m[i][2] * v[2]);
        } else {
            acc = (s64)tr[i] << 12;
            acc = gte_check_mac44(cpu, i, acc + (s64)m[i][0] * v[0]);
            acc = gte_check_mac44(cpu, i, acc + (s64)m[i][1] * v[1]);
            acc = gte_check_mac44(cpu, i, acc + (s64)m[i][2] * v[2]);
        }
        s64 shifted = acc >> shift;
        cpu->cop2_d[GTE_MAC1 + i] = (u32)(s32)shifted;
        gte_sat_ir123(cpu, i, shifted, lm);
    }
}

static void gte_cmd_mvmva(Ps1Cpu *cpu, int mx, int vx, int tx, int shift, int lm) {
    s16 m[3][3];
    s32 tr[3];
    gte_get_mat(cpu, mx, m);
    gte_get_tr(cpu, tx, tr);
    gte_cmd_mvmva_loaded(cpu, m, vx, tr, shift, lm);
}

static void gte_cmd_rtp_loaded(Ps1Cpu *cpu, const s16 m[3][3], const s32 tr[3], int v_idx, int shift, int lm, int calc_dpq) {
    s16 v[3];
    gte_get_vec(cpu, v_idx, v);

    s64 mac_z = 0;
    for (int i = 0; i < 3; i++) {
        s64 acc;
        if ((u32)(tr[i] + 0x40000000) < 0x80000000u) {
            acc = ((s64)tr[i] << 12) +
                  (s64)((s32)m[i][0] * v[0]) +
                  (s64)((s32)m[i][1] * v[1]) +
                  (s64)((s32)m[i][2] * v[2]);
        } else {
            acc = (s64)tr[i] << 12;
            acc = gte_check_mac44(cpu, i, acc + (s64)m[i][0] * v[0]);
            acc = gte_check_mac44(cpu, i, acc + (s64)m[i][1] * v[1]);
            acc = gte_check_mac44(cpu, i, acc + (s64)m[i][2] * v[2]);
        }
        s64 shifted = acc >> shift;
        cpu->cop2_d[GTE_MAC1 + i] = (u32)(s32)shifted;
        if (i < 2) {
            gte_sat_ir123(cpu, i, shifted, lm);
        } else {
            mac_z = acc;
        }
    }
    /* IR3 flag uses MAC3>>12 without lm; IR3 value saturates MAC3>>shift with lm */
    s64 z_val = mac_z >> 12;
    if (z_val < -0x8000 || z_val > 0x7FFF) {
        cpu->cop2_c[GTE_FLAG] |= (1u << 22);
    }
    s64 ir3 = mac_z >> shift;
    if (lm && ir3 < 0) ir3 = 0;
    else if (ir3 < -0x8000) ir3 = -0x8000;
    else if (ir3 > 0x7FFF) ir3 = 0x7FFF;
    cpu->cop2_d[GTE_IR3] = (u32)(s32)(s16)ir3;

    u16 sz3 = gte_sat_sz3(cpu, z_val);
    gte_push_sz(cpu, sz3);

    u32 h_div_sz = gte_unr_div(cpu, (u16)cpu->cop2_c[GTE_H], sz3);
    s64 sx_full = gte_check_mac0(cpu, (s64)(s32)cpu->cop2_c[GTE_OFX] + (s64)(s16)cpu->cop2_d[GTE_IR1] * (s64)h_div_sz);
    s64 sy_full = gte_check_mac0(cpu, (s64)(s32)cpu->cop2_c[GTE_OFY] + (s64)(s16)cpu->cop2_d[GTE_IR2] * (s64)h_div_sz);
    s16 sx = gte_sat_sxy(cpu, 0, (s32)(sx_full >> 16));
    s16 sy = gte_sat_sxy(cpu, 1, (s32)(sy_full >> 16));
    gte_push_sxy(cpu, sx, sy);

    if (calc_dpq) {
        s64 mac0 = gte_check_mac0(cpu, (s64)(s32)cpu->cop2_c[GTE_DQB] + (s64)(s16)cpu->cop2_c[GTE_DQA] * (s64)h_div_sz);
        cpu->cop2_d[GTE_MAC0] = (u32)(s32)mac0;
        gte_sat_ir0(cpu, mac0 >> 12);
    }
}

static void gte_cmd_ncs_loaded(Ps1Cpu *cpu, const s16 l_mat[3][3], const s16 lc_mat[3][3], const s32 bk_tr[3],
                               int v_idx, int shift, int lm, int with_color, int with_dpq) {
    static const s32 zero_tr[3] = { 0, 0, 0 };
    gte_cmd_mvmva_loaded(cpu, l_mat, v_idx, zero_tr, shift, lm); /* L * V */
    gte_cmd_mvmva_loaded(cpu, lc_mat, 3, bk_tr, shift, lm);      /* BK + LC * IR */

    u8 r_in = (u8)(cpu->cop2_d[GTE_RGBC] & 0xFFu);
    u8 g_in = (u8)((cpu->cop2_d[GTE_RGBC] >> 8) & 0xFFu);
    u8 b_in = (u8)((cpu->cop2_d[GTE_RGBC] >> 16) & 0xFFu);
    u8 code = (u8)((cpu->cop2_d[GTE_RGBC] >> 24) & 0xFFu);

    if (!with_color && !with_dpq) {
        u8 out_c[3];
        for (int i = 0; i < 3; i++) {
            out_c[i] = gte_sat_rgb(cpu, i, (s32)cpu->cop2_d[GTE_MAC1 + i] >> 4);
        }
        gte_push_rgb(cpu, out_c[0], out_c[1], out_c[2], code);
        return;
    }

    s32 rgb_in[3] = { r_in, g_in, b_in };
    s32 fc[3] = { (s32)cpu->cop2_c[GTE_RFC], (s32)cpu->cop2_c[GTE_GFC], (s32)cpu->cop2_c[GTE_BFC] };
    s16 ir0 = (s16)cpu->cop2_d[GTE_IR0];

    u8 out_c[3];
    for (int i = 0; i < 3; i++) {
        s16 iri = (s16)cpu->cop2_d[GTE_IR1 + i];
        s64 base = with_color ? ((s64)(rgb_in[i] << 4) * (s64)iri) : ((s64)iri << 12);
        s64 acc = base;
        if (with_dpq) {
            s64 fc_diff = gte_check_mac44(cpu, i, ((s64)fc[i] << 12) - base);
            s32 tmp_ir = gte_sat_ir123(cpu, i, fc_diff >> shift, 0);
            acc = gte_check_mac44(cpu, i, base + (s64)ir0 * (s64)tmp_ir);
        }
        s64 shifted = acc >> shift;
        s32 mac = (s32)shifted;
        cpu->cop2_d[GTE_MAC1 + i] = (u32)mac;
        gte_sat_ir123(cpu, i, shifted, lm);
        out_c[i] = gte_sat_rgb(cpu, i, mac >> 4);
    }
    gte_push_rgb(cpu, out_c[0], out_c[1], out_c[2], code);
}

static void gte_cmd_ncs_single(Ps1Cpu *cpu, int v_idx, int shift, int lm, int with_color, int with_dpq) {
    s16 l_mat[3][3], lc_mat[3][3];
    s32 bk_tr[3];
    gte_get_mat(cpu, 1, l_mat);
    gte_get_mat(cpu, 2, lc_mat);
    gte_get_tr(cpu, 1, bk_tr);
    gte_cmd_ncs_loaded(cpu, l_mat, lc_mat, bk_tr, v_idx, shift, lm, with_color, with_dpq);
}

u32 ps1_gte_mfc2_irgb(const Ps1Cpu *cpu) {
    u32 r = (u32)((s16)cpu->cop2_d[GTE_IR1] >> 7);
    u32 g = (u32)((s16)cpu->cop2_d[GTE_IR2] >> 7);
    u32 b = (u32)((s16)cpu->cop2_d[GTE_IR3] >> 7);
    if ((s32)r < 0) r = 0; else if (r > 31u) r = 31u;
    if ((s32)g < 0) g = 0; else if (g > 31u) g = 31u;
    if ((s32)b < 0) b = 0; else if (b > 31u) b = 31u;
    return r | (g << 5) | (b << 10);
}

void ps1_gte_mtc2_special(Ps1Cpu *cpu, u32 reg, u32 val) {
    reg &= 31u;
    switch (reg) {
    case GTE_SXYP:
        gte_push_sxy(cpu, lo16s(val), hi16s(val));
        break;
    case GTE_SZ0: case GTE_SZ1: case GTE_SZ2: case GTE_SZ3:
        cpu->cop2_d[reg] = (u16)val;
        break;
    case GTE_IR0: case GTE_IR1: case GTE_IR2: case GTE_IR3:
        cpu->cop2_d[reg] = (u32)(s32)(s16)val;
        break;
    case GTE_IRGB:
        cpu->cop2_d[GTE_IR1] = (val & 0x1Fu) << 7;
        cpu->cop2_d[GTE_IR2] = ((val >> 5) & 0x1Fu) << 7;
        cpu->cop2_d[GTE_IR3] = ((val >> 10) & 0x1Fu) << 7;
        cpu->cop2_d[GTE_IRGB] = val;
        break;
    case GTE_LZCS:
        cpu->cop2_d[GTE_LZCS] = val;
        cpu->cop2_d[GTE_LZCR] = gte_clz(val);
        break;
    case GTE_ORGB:
    case GTE_LZCR:
        break;
    default:
        cpu->cop2_d[reg] = val;
        break;
    }
}

void ps1_gte_exec(Ps1Cpu *cpu, u32 op) {
    int shift = (op & (1u << 19)) ? 12 : 0;
    int mx    = (int)((op >> 17) & 3u);
    int vx    = (int)((op >> 15) & 3u);
    int tx    = (int)((op >> 13) & 3u);
    int lm    = (int)((op >> 10) & 1u);
    u32 funct = op & 0x3Fu;

    cpu->cop2_c[GTE_FLAG] = 0;

    switch (funct) {
    case 0x01: { /* RTPS */
        s16 m[3][3];
        s32 tr[3];
        gte_get_mat(cpu, 0, m);
        gte_get_tr(cpu, 0, tr);
        gte_cmd_rtp_loaded(cpu, m, tr, 0, shift, lm, 1);
        break;
    }
    case 0x30: { /* RTPT */
        s16 m[3][3];
        s32 tr[3];
        gte_get_mat(cpu, 0, m);
        gte_get_tr(cpu, 0, tr);
        gte_cmd_rtp_loaded(cpu, m, tr, 0, shift, lm, 0);
        gte_cmd_rtp_loaded(cpu, m, tr, 1, shift, lm, 0);
        gte_cmd_rtp_loaded(cpu, m, tr, 2, shift, lm, 1);
        break;
    }
    case 0x06: { /* NCLIP */
        s16 x0 = lo16s(cpu->cop2_d[GTE_SXY0]), y0 = hi16s(cpu->cop2_d[GTE_SXY0]);
        s16 x1 = lo16s(cpu->cop2_d[GTE_SXY1]), y1 = hi16s(cpu->cop2_d[GTE_SXY1]);
        s16 x2 = lo16s(cpu->cop2_d[GTE_SXY2]), y2 = hi16s(cpu->cop2_d[GTE_SXY2]);
        s64 mac0 = gte_check_mac0(cpu, (s64)x0 * (y1 - y2) + (s64)x1 * (y2 - y0) + (s64)x2 * (y0 - y1));
        cpu->cop2_d[GTE_MAC0] = (u32)(s32)mac0;
        break;
    }
    case 0x0C: { /* OP */
        s16 d1 = lo16s(cpu->cop2_c[GTE_RT11RT12]);
        s16 d2 = lo16s(cpu->cop2_c[GTE_RT22RT23]);
        s16 d3 = lo16s(cpu->cop2_c[GTE_RT33]);
        s16 ir1 = (s16)cpu->cop2_d[GTE_IR1];
        s16 ir2 = (s16)cpu->cop2_d[GTE_IR2];
        s16 ir3 = (s16)cpu->cop2_d[GTE_IR3];
        s64 m[3] = {
            gte_check_mac44(cpu, 0, (s64)ir3 * d2 - (s64)ir2 * d3),
            gte_check_mac44(cpu, 1, (s64)ir1 * d3 - (s64)ir3 * d1),
            gte_check_mac44(cpu, 2, (s64)ir2 * d1 - (s64)ir1 * d2)
        };
        for (int i = 0; i < 3; i++) {
            s64 shifted = m[i] >> shift;
            cpu->cop2_d[GTE_MAC1 + i] = (u32)(s32)shifted;
            gte_sat_ir123(cpu, i, shifted, lm);
        }
        break;
    }
    case 0x10: /* DPCS */
    case 0x2A: { /* DPCT */
        int n = (funct == 0x2Au) ? 3 : 1;
        s32 fc[3] = { (s32)cpu->cop2_c[GTE_RFC], (s32)cpu->cop2_c[GTE_GFC], (s32)cpu->cop2_c[GTE_BFC] };
        s16 ir0 = (s16)cpu->cop2_d[GTE_IR0];
        for (int k = 0; k < n; k++) {
            u32 src = (funct == 0x2Au) ? cpu->cop2_d[GTE_RGB0] : cpu->cop2_d[GTE_RGBC];
            u8 code = (u8)(src >> 24);
            u8 out_c[3];
            for (int i = 0; i < 3; i++) {
                s32 c = (s32)((src >> (i * 8)) & 0xFFu);
                s64 diff = gte_check_mac44(cpu, i, ((s64)fc[i] << 12) - ((s64)c << 16));
                s32 iri = gte_sat_ir123(cpu, i, diff >> shift, 0);
                s64 acc = gte_check_mac44(cpu, i, ((s64)c << 16) + (s64)ir0 * (s64)iri);
                s64 shifted = acc >> shift;
                s32 mac = (s32)shifted;
                cpu->cop2_d[GTE_MAC1 + i] = (u32)mac;
                gte_sat_ir123(cpu, i, shifted, lm);
                out_c[i] = gte_sat_rgb(cpu, i, mac >> 4);
            }
            gte_push_rgb(cpu, out_c[0], out_c[1], out_c[2], code);
        }
        break;
    }
    case 0x11: { /* INTPL */
        s32 fc[3] = { (s32)cpu->cop2_c[GTE_RFC], (s32)cpu->cop2_c[GTE_GFC], (s32)cpu->cop2_c[GTE_BFC] };
        s16 ir0 = (s16)cpu->cop2_d[GTE_IR0];
        u8 code = (u8)(cpu->cop2_d[GTE_RGBC] >> 24);
        u8 out_c[3];
        for (int i = 0; i < 3; i++) {
            s16 iri = (s16)cpu->cop2_d[GTE_IR1 + i];
            s64 diff = gte_check_mac44(cpu, i, ((s64)fc[i] << 12) - ((s64)iri << 12));
            s32 tmp = gte_sat_ir123(cpu, i, diff >> shift, 0);
            s64 acc = gte_check_mac44(cpu, i, ((s64)iri << 12) + (s64)ir0 * (s64)tmp);
            s64 shifted = acc >> shift;
            s32 mac = (s32)shifted;
            cpu->cop2_d[GTE_MAC1 + i] = (u32)mac;
            gte_sat_ir123(cpu, i, shifted, lm);
            out_c[i] = gte_sat_rgb(cpu, i, mac >> 4);
        }
        gte_push_rgb(cpu, out_c[0], out_c[1], out_c[2], code);
        break;
    }
    case 0x12: /* MVMVA */
        gte_cmd_mvmva(cpu, mx, vx, tx, shift, lm);
        break;
    case 0x13: /* NCDS */
        gte_cmd_ncs_single(cpu, 0, shift, lm, 1, 1);
        break;
    case 0x16: { /* NCDT */
        s16 l_mat[3][3], lc_mat[3][3];
        s32 bk_tr[3];
        gte_get_mat(cpu, 1, l_mat);
        gte_get_mat(cpu, 2, lc_mat);
        gte_get_tr(cpu, 1, bk_tr);
        gte_cmd_ncs_loaded(cpu, l_mat, lc_mat, bk_tr, 0, shift, lm, 1, 1);
        gte_cmd_ncs_loaded(cpu, l_mat, lc_mat, bk_tr, 1, shift, lm, 1, 1);
        gte_cmd_ncs_loaded(cpu, l_mat, lc_mat, bk_tr, 2, shift, lm, 1, 1);
        break;
    }
    case 0x14: { /* CDP */
        gte_cmd_mvmva(cpu, 2, 3, 1, shift, lm);
        u8 code = (u8)(cpu->cop2_d[GTE_RGBC] >> 24);
        s32 fc[3] = { (s32)cpu->cop2_c[GTE_RFC], (s32)cpu->cop2_c[GTE_GFC], (s32)cpu->cop2_c[GTE_BFC] };
        s16 ir0 = (s16)cpu->cop2_d[GTE_IR0];
        u8 out_c[3];
        for (int i = 0; i < 3; i++) {
            s32 c = (s32)((cpu->cop2_d[GTE_RGBC] >> (i * 8)) & 0xFFu);
            s64 base = (s64)(c << 4) * (s16)cpu->cop2_d[GTE_IR1 + i];
            s64 diff = gte_check_mac44(cpu, i, ((s64)fc[i] << 12) - base);
            s32 tmp = gte_sat_ir123(cpu, i, diff >> shift, 0);
            s64 acc = gte_check_mac44(cpu, i, base + (s64)ir0 * (s64)tmp);
            s64 shifted = acc >> shift;
            s32 mac = (s32)shifted;
            cpu->cop2_d[GTE_MAC1 + i] = (u32)mac;
            gte_sat_ir123(cpu, i, shifted, lm);
            out_c[i] = gte_sat_rgb(cpu, i, mac >> 4);
        }
        gte_push_rgb(cpu, out_c[0], out_c[1], out_c[2], code);
        break;
    }
    case 0x1B: /* NCCS */
        gte_cmd_ncs_single(cpu, 0, shift, lm, 1, 0);
        break;
    case 0x3F: { /* NCCT */
        s16 l_mat[3][3], lc_mat[3][3];
        s32 bk_tr[3];
        gte_get_mat(cpu, 1, l_mat);
        gte_get_mat(cpu, 2, lc_mat);
        gte_get_tr(cpu, 1, bk_tr);
        gte_cmd_ncs_loaded(cpu, l_mat, lc_mat, bk_tr, 0, shift, lm, 1, 0);
        gte_cmd_ncs_loaded(cpu, l_mat, lc_mat, bk_tr, 1, shift, lm, 1, 0);
        gte_cmd_ncs_loaded(cpu, l_mat, lc_mat, bk_tr, 2, shift, lm, 1, 0);
        break;
    }
    case 0x1C: { /* CC */
        gte_cmd_mvmva(cpu, 2, 3, 1, shift, lm);
        u8 code = (u8)(cpu->cop2_d[GTE_RGBC] >> 24);
        u8 out_c[3];
        for (int i = 0; i < 3; i++) {
            s32 c = (s32)((cpu->cop2_d[GTE_RGBC] >> (i * 8)) & 0xFFu);
            s64 acc = (s64)(c << 4) * (s16)cpu->cop2_d[GTE_IR1 + i];
            s64 shifted = acc >> shift;
            s32 mac = (s32)shifted;
            cpu->cop2_d[GTE_MAC1 + i] = (u32)mac;
            gte_sat_ir123(cpu, i, shifted, lm);
            out_c[i] = gte_sat_rgb(cpu, i, mac >> 4);
        }
        gte_push_rgb(cpu, out_c[0], out_c[1], out_c[2], code);
        break;
    }
    case 0x1E: /* NCS */
        gte_cmd_ncs_single(cpu, 0, shift, lm, 0, 0);
        break;
    case 0x20: { /* NCT */
        s16 l_mat[3][3], lc_mat[3][3];
        s32 bk_tr[3];
        gte_get_mat(cpu, 1, l_mat);
        gte_get_mat(cpu, 2, lc_mat);
        gte_get_tr(cpu, 1, bk_tr);
        gte_cmd_ncs_loaded(cpu, l_mat, lc_mat, bk_tr, 0, shift, lm, 0, 0);
        gte_cmd_ncs_loaded(cpu, l_mat, lc_mat, bk_tr, 1, shift, lm, 0, 0);
        gte_cmd_ncs_loaded(cpu, l_mat, lc_mat, bk_tr, 2, shift, lm, 0, 0);
        break;
    }
    case 0x28: { /* SQR */
        for (int i = 0; i < 3; i++) {
            s16 v = (s16)cpu->cop2_d[GTE_IR1 + i];
            s64 acc = (s64)v * (s64)v;
            s64 shifted = acc >> shift;
            cpu->cop2_d[GTE_MAC1 + i] = (u32)(s32)shifted;
            gte_sat_ir123(cpu, i, shifted, lm);
        }
        break;
    }
    case 0x2D: { /* AVSZ3 */
        s16 zsf3 = (s16)cpu->cop2_c[GTE_ZSF3];
        s64 sum = (s64)(u16)cpu->cop2_d[GTE_SZ1]
                + (s64)(u16)cpu->cop2_d[GTE_SZ2]
                + (s64)(u16)cpu->cop2_d[GTE_SZ3];
        s64 mac0 = gte_check_mac0(cpu, sum * zsf3);
        cpu->cop2_d[GTE_MAC0] = (u32)(s32)mac0;
        cpu->cop2_d[GTE_OTZ] = gte_sat_sz3(cpu, mac0 >> 12);
        break;
    }
    case 0x2E: { /* AVSZ4 */
        s16 zsf4 = (s16)cpu->cop2_c[GTE_ZSF4];
        s64 sum = (s64)(u16)cpu->cop2_d[GTE_SZ0]
                + (s64)(u16)cpu->cop2_d[GTE_SZ1]
                + (s64)(u16)cpu->cop2_d[GTE_SZ2]
                + (s64)(u16)cpu->cop2_d[GTE_SZ3];
        s64 mac0 = gte_check_mac0(cpu, sum * zsf4);
        cpu->cop2_d[GTE_MAC0] = (u32)(s32)mac0;
        cpu->cop2_d[GTE_OTZ] = gte_sat_sz3(cpu, mac0 >> 12);
        break;
    }
    case 0x3D: /* GPF */
    case 0x3E: { /* GPL */
        s16 ir0 = (s16)cpu->cop2_d[GTE_IR0];
        u8 code = (u8)(cpu->cop2_d[GTE_RGBC] >> 24);
        u8 out_c[3];
        for (int i = 0; i < 3; i++) {
            s64 base = (funct == 0x3Eu) ? ((s64)(s32)cpu->cop2_d[GTE_MAC1 + i] << shift) : 0;
            s64 acc = gte_check_mac44(cpu, i, base + (s64)ir0 * (s16)cpu->cop2_d[GTE_IR1 + i]);
            s64 shifted = acc >> shift;
            s32 mac = (s32)shifted;
            cpu->cop2_d[GTE_MAC1 + i] = (u32)mac;
            gte_sat_ir123(cpu, i, shifted, lm);
            out_c[i] = gte_sat_rgb(cpu, i, mac >> 4);
        }
        gte_push_rgb(cpu, out_c[0], out_c[1], out_c[2], code);
        break;
    }
    default:
        break;
    }

    gte_update_flag_summary(cpu);
}
