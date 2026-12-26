/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_ARM64_EMIT_H
#define PS2_ARM64_EMIT_H

#include "ps2_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct a64_buf {
    u32 *buf;
    u32  len;
    u32  cap;
    int  overflow;
} a64_buf;

enum {
    A64_X0 = 0,  A64_X1 = 1,  A64_X2 = 2,  A64_X3 = 3,
    A64_X4 = 4,  A64_X5 = 5,  A64_X6 = 6,  A64_X7 = 7,
    A64_X8 = 8,  A64_X9 = 9,  A64_X10 = 10, A64_X11 = 11,
    A64_X12 = 12, A64_X13 = 13, A64_X14 = 14, A64_X15 = 15,
    A64_X16 = 16, A64_X17 = 17, A64_X18 = 18, A64_X19 = 19,
    A64_X20 = 20, A64_X21 = 21, A64_X22 = 22, A64_X23 = 23,
    A64_X24 = 24, A64_X25 = 25, A64_X26 = 26, A64_X27 = 27,
    A64_X28 = 28, A64_X29 = 29, A64_X30 = 30, A64_XZR = 31,
    A64_SP  = 31
};

enum {
    A64_EQ = 0x0,
    A64_NE = 0x1,
    A64_HS = 0x2,
    A64_LO = 0x3,
    A64_MI = 0x4,
    A64_PL = 0x5,
    A64_VS = 0x6,
    A64_VC = 0x7,
    A64_HI = 0x8,
    A64_LS = 0x9,
    A64_GE = 0xA,
    A64_LT = 0xB,
    A64_GT = 0xC,
    A64_LE = 0xD,
    A64_AL = 0xE
};

static inline void a64_emit(a64_buf *b, u32 insn) {
    if (b->len < b->cap) {
        b->buf[b->len++] = insn;
    } else {
        b->overflow = 1;
    }
}

static inline void a64_nop(a64_buf *b) { a64_emit(b, 0xD503201Fu); }

/* ---- Move Immediate & Register ---- */

static inline void a64_movz(a64_buf *b, int sf, u32 rd, u32 imm16, u32 hw) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x52800000u | ((hw & 3u) << 21)
                | ((imm16 & 0xFFFFu) << 5) | (rd & 31u));
}

static inline void a64_movk(a64_buf *b, int sf, u32 rd, u32 imm16, u32 hw) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x72800000u | ((hw & 3u) << 21)
                | ((imm16 & 0xFFFFu) << 5) | (rd & 31u));
}

static inline void a64_movn(a64_buf *b, int sf, u32 rd, u32 imm16, u32 hw) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x12800000u | ((hw & 3u) << 21)
                | ((imm16 & 0xFFFFu) << 5) | (rd & 31u));
}

static inline void a64_mov_imm32(a64_buf *b, u32 rd, u32 val) {
    if (val <= 0xFFFFu) {
        a64_movz(b, 0, rd, val, 0u);
    } else if (val >= 0xFFFF0000u) {
        a64_movn(b, 0, rd, (~val) & 0xFFFFu, 0u);
    } else if ((val & 0xFFFFu) == 0u) {
        a64_movz(b, 0, rd, (val >> 16) & 0xFFFFu, 1u);
    } else {
        a64_movz(b, 0, rd, val & 0xFFFFu, 0u);
        a64_movk(b, 0, rd, (val >> 16) & 0xFFFFu, 1u);
    }
}

static inline void a64_mov_imm64(a64_buf *b, u32 rd, u64 val) {
    if (val <= 0xFFFFFFFFull) {
        a64_mov_imm32(b, rd, (u32)val);
        return;
    }
    if ((s64)val < 0 && (s64)val >= -0x10000ll) {
        a64_movn(b, 1, rd, (u32)((~val) & 0xFFFFull), 0u);
        return;
    }
    int first = 1;
    for (u32 hw = 0; hw < 4u; hw++) {
        u32 part = (u32)((val >> (hw * 16u)) & 0xFFFFull);
        if (part != 0u || (first && hw == 3u)) {
            if (first) {
                a64_movz(b, 1, rd, part, hw);
                first = 0;
            } else {
                a64_movk(b, 1, rd, part, hw);
            }
        }
    }
}

static inline void a64_and_reg(a64_buf *b, int sf, u32 rd, u32 rn, u32 rm) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x0A000000u | ((rm & 31u) << 16)
                | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_bic_reg(a64_buf *b, int sf, u32 rd, u32 rn, u32 rm) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x0A200000u | ((rm & 31u) << 16)
                | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_orr_reg(a64_buf *b, int sf, u32 rd, u32 rn, u32 rm) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x2A000000u | ((rm & 31u) << 16)
                | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_orn_reg(a64_buf *b, int sf, u32 rd, u32 rn, u32 rm) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x2A200000u | ((rm & 31u) << 16)
                | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_eor_reg(a64_buf *b, int sf, u32 rd, u32 rn, u32 rm) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x4A000000u | ((rm & 31u) << 16)
                | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_mov_reg(a64_buf *b, int sf, u32 rd, u32 rm) {
    a64_orr_reg(b, sf, rd, A64_XZR, rm);
}

static inline void a64_mvn_reg(a64_buf *b, int sf, u32 rd, u32 rm) {
    a64_orn_reg(b, sf, rd, A64_XZR, rm);
}

/* ---- Integer ALU ---- */

static inline void a64_add_imm(a64_buf *b, int sf, u32 rd, u32 rn, u32 imm12, int sh12) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x11000000u | ((u32)(sh12 & 1) << 22)
                | ((imm12 & 0xFFFu) << 10) | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_adds_imm(a64_buf *b, int sf, u32 rd, u32 rn, u32 imm12, int sh12) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x31000000u | ((u32)(sh12 & 1) << 22)
                | ((imm12 & 0xFFFu) << 10) | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_sub_imm(a64_buf *b, int sf, u32 rd, u32 rn, u32 imm12, int sh12) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x51000000u | ((u32)(sh12 & 1) << 22)
                | ((imm12 & 0xFFFu) << 10) | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_subs_imm(a64_buf *b, int sf, u32 rd, u32 rn, u32 imm12, int sh12) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x71000000u | ((u32)(sh12 & 1) << 22)
                | ((imm12 & 0xFFFu) << 10) | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_cmp_imm(a64_buf *b, int sf, u32 rn, u32 imm12) {
    a64_subs_imm(b, sf, A64_XZR, rn, imm12, 0);
}

static inline void a64_add_reg(a64_buf *b, int sf, u32 rd, u32 rn, u32 rm) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x0B000000u | ((rm & 31u) << 16)
                | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_adds_reg(a64_buf *b, int sf, u32 rd, u32 rn, u32 rm) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x2B000000u | ((rm & 31u) << 16)
                | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_sub_reg(a64_buf *b, int sf, u32 rd, u32 rn, u32 rm) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x4B000000u | ((rm & 31u) << 16)
                | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_subs_reg(a64_buf *b, int sf, u32 rd, u32 rn, u32 rm) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x6B000000u | ((rm & 31u) << 16)
                | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_cmp_reg(a64_buf *b, int sf, u32 rn, u32 rm) {
    a64_subs_reg(b, sf, A64_XZR, rn, rm);
}

/* ---- Bitfield & Shifts ---- */

static inline void a64_sbfm(a64_buf *b, int sf, u32 rd, u32 rn, u32 immr, u32 imms) {
    u32 s = (u32)(sf & 1);
    a64_emit(b, (s << 31) | 0x13000000u | (s << 22) | ((immr & 63u) << 16)
                | ((imms & 63u) << 10) | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_ubfm(a64_buf *b, int sf, u32 rd, u32 rn, u32 immr, u32 imms) {
    u32 s = (u32)(sf & 1);
    a64_emit(b, (s << 31) | 0x53000000u | (s << 22) | ((immr & 63u) << 16)
                | ((imms & 63u) << 10) | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_sxtw(a64_buf *b, u32 xd, u32 wn) {
    a64_sbfm(b, 1, xd, wn, 0u, 31u);
}

static inline void a64_ubfx(a64_buf *b, int sf, u32 rd, u32 rn, u32 lsb, u32 width) {
    a64_ubfm(b, sf, rd, rn, lsb, lsb + width - 1u);
}

static inline void a64_lsl_imm(a64_buf *b, int sf, u32 rd, u32 rn, u32 sh) {
    u32 bits = sf ? 64u : 32u;
    sh &= (bits - 1u);
    if (sh == 0u) {
        a64_mov_reg(b, sf, rd, rn);
        return;
    }
    a64_ubfm(b, sf, rd, rn, bits - sh, bits - 1u - sh);
}

static inline void a64_lsr_imm(a64_buf *b, int sf, u32 rd, u32 rn, u32 sh) {
    u32 bits = sf ? 64u : 32u;
    sh &= (bits - 1u);
    if (sh == 0u) {
        a64_mov_reg(b, sf, rd, rn);
        return;
    }
    a64_ubfm(b, sf, rd, rn, sh, bits - 1u);
}

static inline void a64_asr_imm(a64_buf *b, int sf, u32 rd, u32 rn, u32 sh) {
    u32 bits = sf ? 64u : 32u;
    sh &= (bits - 1u);
    if (sh == 0u) {
        a64_mov_reg(b, sf, rd, rn);
        return;
    }
    a64_sbfm(b, sf, rd, rn, sh, bits - 1u);
}

static inline void a64_lslv(a64_buf *b, int sf, u32 rd, u32 rn, u32 rm) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x1AC02000u | ((rm & 31u) << 16)
                | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_lsrv(a64_buf *b, int sf, u32 rd, u32 rn, u32 rm) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x1AC02400u | ((rm & 31u) << 16)
                | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_asrv(a64_buf *b, int sf, u32 rd, u32 rn, u32 rm) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x1AC02800u | ((rm & 31u) << 16)
                | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_smull(a64_buf *b, u32 xd, u32 wn, u32 wm) {
    a64_emit(b, 0x9B207C00u | ((wm & 31u) << 16) | ((wn & 31u) << 5) | (xd & 31u));
}

static inline void a64_umull(a64_buf *b, u32 xd, u32 wn, u32 wm) {
    a64_emit(b, 0x9BA07C00u | ((wm & 31u) << 16) | ((wn & 31u) << 5) | (xd & 31u));
}

static inline void a64_csel(a64_buf *b, int sf, u32 rd, u32 rn, u32 rm, u32 cond) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x1A800000u | ((rm & 31u) << 16)
                | ((cond & 15u) << 12) | ((rn & 31u) << 5) | (rd & 31u));
}

static inline void a64_cset(a64_buf *b, int sf, u32 rd, u32 cond) {
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x1A9F0400u
                | (((cond ^ 1u) & 15u) << 12) | (A64_XZR << 5) | (rd & 31u));
}

/* ---- Loads & Stores (Unsigned Offset) ---- */

static inline void a64_ldr_x(a64_buf *b, u32 rt, u32 rn, u32 uimm_bytes) {
    a64_emit(b, 0xF9400000u | (((uimm_bytes >> 3) & 0xFFFu) << 10)
                | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_str_x(a64_buf *b, u32 rt, u32 rn, u32 uimm_bytes) {
    a64_emit(b, 0xF9000000u | (((uimm_bytes >> 3) & 0xFFFu) << 10)
                | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_ldr_w(a64_buf *b, u32 rt, u32 rn, u32 uimm_bytes) {
    a64_emit(b, 0xB9400000u | (((uimm_bytes >> 2) & 0xFFFu) << 10)
                | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_ldrsw_off(a64_buf *b, u32 rt, u32 rn, u32 uimm_bytes) {
    a64_emit(b, 0xB9800000u | (((uimm_bytes >> 2) & 0xFFFu) << 10)
                | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_str_w(a64_buf *b, u32 rt, u32 rn, u32 uimm_bytes) {
    a64_emit(b, 0xB9000000u | (((uimm_bytes >> 2) & 0xFFFu) << 10)
                | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_ldr_s(a64_buf *b, u32 st, u32 rn, u32 uimm_bytes) {
    a64_emit(b, 0xBD400000u | (((uimm_bytes >> 2) & 0xFFFu) << 10)
                | ((rn & 31u) << 5) | (st & 31u));
}

static inline void a64_str_s(a64_buf *b, u32 st, u32 rn, u32 uimm_bytes) {
    a64_emit(b, 0xBD000000u | (((uimm_bytes >> 2) & 0xFFFu) << 10)
                | ((rn & 31u) << 5) | (st & 31u));
}

static inline void a64_ldr_q(a64_buf *b, u32 qt, u32 rn, u32 uimm_bytes) {
    a64_emit(b, 0x3DC00000u | (((uimm_bytes >> 4) & 0xFFFu) << 10)
                | ((rn & 31u) << 5) | (qt & 31u));
}

static inline void a64_str_q(a64_buf *b, u32 qt, u32 rn, u32 uimm_bytes) {
    a64_emit(b, 0x3D800000u | (((uimm_bytes >> 4) & 0xFFFu) << 10)
                | ((rn & 31u) << 5) | (qt & 31u));
}

/* ---- Loads & Stores (Register Offset [Xn, Xm]) ---- */

static inline void a64_ldrb_reg(a64_buf *b, u32 rt, u32 rn, u32 rm) {
    a64_emit(b, 0x38606800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_ldrsb_x_reg(a64_buf *b, u32 rt, u32 rn, u32 rm) {
    a64_emit(b, 0x38A06800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_strb_reg(a64_buf *b, u32 rt, u32 rn, u32 rm) {
    a64_emit(b, 0x38206800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_ldrh_reg(a64_buf *b, u32 rt, u32 rn, u32 rm) {
    a64_emit(b, 0x78606800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_ldrsh_x_reg(a64_buf *b, u32 rt, u32 rn, u32 rm) {
    a64_emit(b, 0x78A06800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_strh_reg(a64_buf *b, u32 rt, u32 rn, u32 rm) {
    a64_emit(b, 0x78206800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_ldr_w_reg(a64_buf *b, u32 rt, u32 rn, u32 rm) {
    a64_emit(b, 0xB8606800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_ldrsw_x_reg(a64_buf *b, u32 rt, u32 rn, u32 rm) {
    a64_emit(b, 0xB8A06800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_str_w_reg(a64_buf *b, u32 rt, u32 rn, u32 rm) {
    a64_emit(b, 0xB8206800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_ldr_x_reg(a64_buf *b, u32 rt, u32 rn, u32 rm) {
    a64_emit(b, 0xF8606800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_ldr_x_reg_lsl3(a64_buf *b, u32 rt, u32 rn, u32 rm) {
    a64_emit(b, 0xF8607800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_str_x_reg(a64_buf *b, u32 rt, u32 rn, u32 rm) {
    a64_emit(b, 0xF8206800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_ldr_s_reg(a64_buf *b, u32 st, u32 rn, u32 rm) {
    a64_emit(b, 0xBC606800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (st & 31u));
}

static inline void a64_str_s_reg(a64_buf *b, u32 st, u32 rn, u32 rm) {
    a64_emit(b, 0xBC206800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (st & 31u));
}

static inline void a64_ldr_q_reg(a64_buf *b, u32 qt, u32 rn, u32 rm) {
    a64_emit(b, 0x3CE06800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (qt & 31u));
}

static inline void a64_str_q_reg(a64_buf *b, u32 qt, u32 rn, u32 rm) {
    a64_emit(b, 0x3CA06800u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (qt & 31u));
}

/* ---- Pair Stack Ops ---- */

static inline void a64_stp_pre(a64_buf *b, u32 rt1, u32 rt2, u32 rn, s32 off_bytes) {
    u32 imm7 = (u32)(off_bytes >> 3) & 0x7Fu;
    a64_emit(b, 0xA9800000u | (imm7 << 15) | ((rt2 & 31u) << 10)
                | ((rn & 31u) << 5) | (rt1 & 31u));
}

static inline void a64_stp_off(a64_buf *b, u32 rt1, u32 rt2, u32 rn, s32 off_bytes) {
    u32 imm7 = (u32)(off_bytes >> 3) & 0x7Fu;
    a64_emit(b, 0xA9000000u | (imm7 << 15) | ((rt2 & 31u) << 10)
                | ((rn & 31u) << 5) | (rt1 & 31u));
}

static inline void a64_ldp_post(a64_buf *b, u32 rt1, u32 rt2, u32 rn, s32 off_bytes) {
    u32 imm7 = (u32)(off_bytes >> 3) & 0x7Fu;
    a64_emit(b, 0xA8C00000u | (imm7 << 15) | ((rt2 & 31u) << 10)
                | ((rn & 31u) << 5) | (rt1 & 31u));
}

static inline void a64_ldp_off(a64_buf *b, u32 rt1, u32 rt2, u32 rn, s32 off_bytes) {
    u32 imm7 = (u32)(off_bytes >> 3) & 0x7Fu;
    a64_emit(b, 0xA9400000u | (imm7 << 15) | ((rt2 & 31u) << 10)
                | ((rn & 31u) << 5) | (rt1 & 31u));
}

/* ---- Branches & Calls ---- */

static inline u32 a64_b(a64_buf *b, s32 imm26_insns) {
    u32 idx = b->len;
    a64_emit(b, 0x14000000u | ((u32)imm26_insns & 0x03FFFFFFu));
    return idx;
}

static inline u32 a64_bl(a64_buf *b, s32 imm26_insns) {
    u32 idx = b->len;
    a64_emit(b, 0x94000000u | ((u32)imm26_insns & 0x03FFFFFFu));
    return idx;
}

static inline u32 a64_b_cond(a64_buf *b, u32 cond, s32 imm19_insns) {
    u32 idx = b->len;
    a64_emit(b, 0x54000000u | (((u32)imm19_insns & 0x7FFFFu) << 5) | (cond & 15u));
    return idx;
}

static inline u32 a64_cbz(a64_buf *b, int sf, u32 rt, s32 imm19_insns) {
    u32 idx = b->len;
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x34000000u
                | (((u32)imm19_insns & 0x7FFFFu) << 5) | (rt & 31u));
    return idx;
}

static inline u32 a64_cbnz(a64_buf *b, int sf, u32 rt, s32 imm19_insns) {
    u32 idx = b->len;
    a64_emit(b, ((u32)(sf & 1) << 31) | 0x35000000u
                | (((u32)imm19_insns & 0x7FFFFu) << 5) | (rt & 31u));
    return idx;
}

static inline u32 a64_tbz(a64_buf *b, u32 rt, u32 bit, s32 imm14_insns) {
    u32 idx = b->len;
    a64_emit(b, ((bit >= 32u ? 1u : 0u) << 31) | 0x36000000u | ((bit & 31u) << 19)
                | (((u32)imm14_insns & 0x3FFFu) << 5) | (rt & 31u));
    return idx;
}

static inline u32 a64_tbnz(a64_buf *b, u32 rt, u32 bit, s32 imm14_insns) {
    u32 idx = b->len;
    a64_emit(b, ((bit >= 32u ? 1u : 0u) << 31) | 0x37000000u | ((bit & 31u) << 19)
                | (((u32)imm14_insns & 0x3FFFu) << 5) | (rt & 31u));
    return idx;
}

static inline void a64_br(a64_buf *b, u32 rn) {
    a64_emit(b, 0xD61F0000u | ((rn & 31u) << 5));
}

static inline void a64_blr(a64_buf *b, u32 rn) {
    a64_emit(b, 0xD63F0000u | ((rn & 31u) << 5));
}

static inline void a64_ret(a64_buf *b) {
    a64_emit(b, 0xD65F03C0u);
}

static inline u32 a64_adr(a64_buf *b, u32 rd, s32 byte_off) {
    u32 idx = b->len;
    u32 uoff = (u32)byte_off;
    u32 immlo = uoff & 3u;
    u32 immhi = (uoff >> 2) & 0x7FFFFu;
    a64_emit(b, 0x10000000u | (immlo << 29) | (immhi << 5) | (rd & 31u));
    return idx;
}

static inline void a64_patch_b(a64_buf *b, u32 idx, u32 target_idx) {
    if (idx < b->len) {
        s32 disp = (s32)target_idx - (s32)idx;
        b->buf[idx] = (b->buf[idx] & 0xFC000000u) | ((u32)disp & 0x03FFFFFFu);
    }
}

static inline void a64_patch_b_cond(a64_buf *b, u32 idx, u32 target_idx) {
    if (idx < b->len) {
        s32 disp = (s32)target_idx - (s32)idx;
        b->buf[idx] = (b->buf[idx] & ~0x00FFFFE0u) | (((u32)disp & 0x7FFFFu) << 5);
    }
}

static inline void a64_patch_cbz(a64_buf *b, u32 idx, u32 target_idx) {
    a64_patch_b_cond(b, idx, target_idx);
}

static inline void a64_patch_cbnz(a64_buf *b, u32 idx, u32 target_idx) {
    a64_patch_b_cond(b, idx, target_idx);
}

static inline void a64_patch_tbz(a64_buf *b, u32 idx, u32 target_idx) {
    if (idx < b->len) {
        s32 disp = (s32)target_idx - (s32)idx;
        b->buf[idx] = (b->buf[idx] & ~0x0007FFE0u) | (((u32)disp & 0x3FFFu) << 5);
    }
}

static inline void a64_patch_tbnz(a64_buf *b, u32 idx, u32 target_idx) {
    a64_patch_tbz(b, idx, target_idx);
}

static inline void a64_patch_adr(a64_buf *b, u32 idx, u32 target_idx) {
    if (idx < b->len) {
        s32 byte_off = ((s32)target_idx - (s32)idx) * 4;
        u32 uoff = (u32)byte_off;
        u32 immlo = uoff & 3u;
        u32 immhi = (uoff >> 2) & 0x7FFFFu;
        b->buf[idx] = (b->buf[idx] & ~0x60FFFFE0u) | (immlo << 29) | (immhi << 5);
    }
}

/* ---- Single-Precision Floating Point ---- */

static inline void a64_fadd_s(a64_buf *b, u32 sd, u32 sn, u32 sm) {
    a64_emit(b, 0x1E202800u | ((sm & 31u) << 16) | ((sn & 31u) << 5) | (sd & 31u));
}

static inline void a64_fsub_s(a64_buf *b, u32 sd, u32 sn, u32 sm) {
    a64_emit(b, 0x1E203800u | ((sm & 31u) << 16) | ((sn & 31u) << 5) | (sd & 31u));
}

static inline void a64_fmul_s(a64_buf *b, u32 sd, u32 sn, u32 sm) {
    a64_emit(b, 0x1E200800u | ((sm & 31u) << 16) | ((sn & 31u) << 5) | (sd & 31u));
}

static inline void a64_fdiv_s(a64_buf *b, u32 sd, u32 sn, u32 sm) {
    a64_emit(b, 0x1E201800u | ((sm & 31u) << 16) | ((sn & 31u) << 5) | (sd & 31u));
}

static inline void a64_fsqrt_s(a64_buf *b, u32 sd, u32 sn) {
    a64_emit(b, 0x1E21C000u | ((sn & 31u) << 5) | (sd & 31u));
}

static inline void a64_fcvt_d_s(a64_buf *b, u32 dd, u32 sn) {
    a64_emit(b, 0x1E22C000u | ((sn & 31u) << 5) | (dd & 31u));
}

static inline void a64_fcvt_s_d(a64_buf *b, u32 sd, u32 dn) {
    a64_emit(b, 0x1E624000u | ((dn & 31u) << 5) | (sd & 31u));
}

static inline void a64_fdiv_d(a64_buf *b, u32 dd, u32 dn, u32 dm) {
    a64_emit(b, 0x1E601800u | ((dm & 31u) << 16) | ((dn & 31u) << 5) | (dd & 31u));
}

static inline void a64_fsqrt_d(a64_buf *b, u32 dd, u32 dn) {
    a64_emit(b, 0x1E61C000u | ((dn & 31u) << 5) | (dd & 31u));
}

static inline void a64_fcmp_s(a64_buf *b, u32 sn, u32 sm) {
    a64_emit(b, 0x1E202000u | ((sm & 31u) << 16) | ((sn & 31u) << 5));
}

static inline void a64_fcsel_s(a64_buf *b, u32 sd, u32 sn, u32 sm, u32 cond) {
    a64_emit(b, 0x1E200C00u | ((sm & 31u) << 16) | ((cond & 15u) << 12)
                | ((sn & 31u) << 5) | (sd & 31u));
}

static inline void a64_scvtf_s_w(a64_buf *b, u32 sd, u32 wn) {
    a64_emit(b, 0x1E220000u | ((wn & 31u) << 5) | (sd & 31u));
}

static inline void a64_fcvtzs_w_s(a64_buf *b, u32 wd, u32 sn) {
    a64_emit(b, 0x1E380000u | ((sn & 31u) << 5) | (wd & 31u));
}

static inline void a64_fmov_w_s(a64_buf *b, u32 wd, u32 sn) {
    a64_emit(b, 0x1E260000u | ((sn & 31u) << 5) | (wd & 31u));
}

static inline void a64_fmov_s_w(a64_buf *b, u32 sd, u32 wn) {
    a64_emit(b, 0x1E270000u | ((wn & 31u) << 5) | (sd & 31u));
}

static inline void a64_fmov_s(a64_buf *b, u32 sd, u32 sn) {
    a64_emit(b, 0x1E204000u | ((sn & 31u) << 5) | (sd & 31u));
}

static inline void a64_fabs_s(a64_buf *b, u32 sd, u32 sn) {
    a64_emit(b, 0x1E20C000u | ((sn & 31u) << 5) | (sd & 31u));
}

static inline void a64_fneg_s(a64_buf *b, u32 sd, u32 sn) {
    a64_emit(b, 0x1E214000u | ((sn & 31u) << 5) | (sd & 31u));
}

/* ---- Extra Scalar Loads & Stores (Unsigned Offset) ---- */

static inline void a64_ldrh_off(a64_buf *b, u32 rt, u32 rn, u32 uimm_bytes) {
    a64_emit(b, 0x79400000u | (((uimm_bytes >> 1) & 0xFFFu) << 10)
                | ((rn & 31u) << 5) | (rt & 31u));
}

static inline void a64_ldr_d(a64_buf *b, u32 dt, u32 rn, u32 uimm_bytes) {
    a64_emit(b, 0xFD400000u | (((uimm_bytes >> 3) & 0xFFFu) << 10)
                | ((rn & 31u) << 5) | (dt & 31u));
}

static inline void a64_str_d(a64_buf *b, u32 dt, u32 rn, u32 uimm_bytes) {
    a64_emit(b, 0xFD000000u | (((uimm_bytes >> 3) & 0xFFFu) << 10)
                | ((rn & 31u) << 5) | (dt & 31u));
}

/* ---- NEON Floating-Point (.4S) ---- */

static inline void a64_fadd_4s(a64_buf *b, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4E20D400u | ((vm & 31u) << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_fsub_4s(a64_buf *b, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4EA0D400u | ((vm & 31u) << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_fmul_4s(a64_buf *b, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x6E20DC00u | ((vm & 31u) << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_fmul_4s_elem(a64_buf *b, u32 vd, u32 vn, u32 vm, u32 idx) {
    a64_emit(b, 0x4F809000u | (((u32)idx & 1u) << 21) | ((vm & 31u) << 16)
                | ((((u32)idx >> 1) & 1u) << 11) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_fabs_4s(a64_buf *b, u32 vd, u32 vn) {
    a64_emit(b, 0x4EA0F800u | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_fcvtzs_4s(a64_buf *b, u32 vd, u32 vn) {
    a64_emit(b, 0x4EA1B800u | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_scvtf_4s(a64_buf *b, u32 vd, u32 vn) {
    a64_emit(b, 0x4E21D800u | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_fcmeq_4s(a64_buf *b, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4E20E400u | ((vm & 31u) << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

/* ---- NEON Element Copy / Extract / Insert / Permute ---- */

static inline void a64_dup_4s_elem(a64_buf *b, u32 vd, u32 vn, u32 idx) {
    u32 imm5 = ((idx & 3u) << 3) | 4u;
    a64_emit(b, 0x4E000400u | (imm5 << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_dup_4h_elem(a64_buf *b, u32 vd, u32 vn, u32 idx) {
    u32 imm5 = ((idx & 7u) << 2) | 2u;
    a64_emit(b, 0x0E000400u | (imm5 << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_dup_s_elem(a64_buf *b, u32 sd, u32 vn, u32 idx) {
    u32 imm5 = ((idx & 3u) << 3) | 4u;
    a64_emit(b, 0x5E000400u | (imm5 << 16) | ((vn & 31u) << 5) | (sd & 31u));
}

static inline void a64_umov_w_s(a64_buf *b, u32 wd, u32 vn, u32 idx) {
    u32 imm5 = ((idx & 3u) << 3) | 4u;
    a64_emit(b, 0x0E003C00u | (imm5 << 16) | ((vn & 31u) << 5) | (wd & 31u));
}

static inline void a64_ins_s_elem(a64_buf *b, u32 vd, u32 dst_idx, u32 vn, u32 src_idx) {
    u32 imm5 = ((dst_idx & 3u) << 3) | 4u;
    a64_emit(b, 0x6E000400u | (imm5 << 16) | ((src_idx & 3u) << 13)
                | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_ins_s_w(a64_buf *b, u32 vd, u32 dst_idx, u32 wn) {
    u32 imm5 = ((dst_idx & 3u) << 3) | 4u;
    a64_emit(b, 0x4E001C00u | (imm5 << 16) | ((wn & 31u) << 5) | (vd & 31u));
}

static inline void a64_ext_16b(a64_buf *b, u32 vd, u32 vn, u32 vm, u32 byte_idx) {
    a64_emit(b, 0x6E000000u | ((vm & 31u) << 16) | ((byte_idx & 15u) << 11)
                | ((vn & 31u) << 5) | (vd & 31u));
}

/* sz: 0=.16B, 1=.8H, 2=.4S, 3=.2D */
static inline void a64_zip1_v(a64_buf *b, u32 sz, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4E003800u | ((sz & 3u) << 22) | ((vm & 31u) << 16)
                | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_zip2_v(a64_buf *b, u32 sz, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4E007800u | ((sz & 3u) << 22) | ((vm & 31u) << 16)
                | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_uzp1_v(a64_buf *b, u32 sz, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4E001800u | ((sz & 3u) << 22) | ((vm & 31u) << 16)
                | ((vn & 31u) << 5) | (vd & 31u));
}

/* ---- NEON Bitwise / Compare / Across-Lanes / Movi ---- */

static inline void a64_and_16b(a64_buf *b, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4E201C00u | ((vm & 31u) << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_bic_16b(a64_buf *b, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4E601C00u | ((vm & 31u) << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_orr_16b(a64_buf *b, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4EA01C00u | ((vm & 31u) << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_eor_16b(a64_buf *b, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x6E201C00u | ((vm & 31u) << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_not_16b(a64_buf *b, u32 vd, u32 vn) {
    a64_emit(b, 0x6E205800u | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_cmeq_4s_zero(a64_buf *b, u32 vd, u32 vn) {
    a64_emit(b, 0x4EA09800u | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_cmlt_4s_zero(a64_buf *b, u32 vd, u32 vn) {
    a64_emit(b, 0x4EA0A800u | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_movi_4s_lsl24(a64_buf *b, u32 vd, u32 imm8) {
    a64_emit(b, 0x4F006400u | (((imm8 >> 5) & 7u) << 16)
                | ((imm8 & 31u) << 5) | (vd & 31u));
}

static inline void a64_addv_4s(a64_buf *b, u32 sd, u32 vn) {
    a64_emit(b, 0x4EB1B800u | ((vn & 31u) << 5) | (sd & 31u));
}

static inline void a64_umaxv_4s(a64_buf *b, u32 sd, u32 vn) {
    a64_emit(b, 0x6EB0A800u | ((vn & 31u) << 5) | (sd & 31u));
}

static inline void a64_uminv_4s(a64_buf *b, u32 sd, u32 vn) {
    a64_emit(b, 0x6EB1A800u | ((vn & 31u) << 5) | (sd & 31u));
}

/* ---- NEON Integer Arithmetic & Compare (sz: 0=.16B, 1=.8H, 2=.4S) ---- */

static inline void a64_add_v(a64_buf *b, u32 sz, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4E208400u | ((sz & 3u) << 22) | ((vm & 31u) << 16)
                | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_sub_v(a64_buf *b, u32 sz, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x6E208400u | ((sz & 3u) << 22) | ((vm & 31u) << 16)
                | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_sqadd_v(a64_buf *b, u32 sz, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4E200C00u | ((sz & 3u) << 22) | ((vm & 31u) << 16)
                | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_uqadd_v(a64_buf *b, u32 sz, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x6E200C00u | ((sz & 3u) << 22) | ((vm & 31u) << 16)
                | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_sqsub_v(a64_buf *b, u32 sz, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4E202C00u | ((sz & 3u) << 22) | ((vm & 31u) << 16)
                | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_uqsub_v(a64_buf *b, u32 sz, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x6E202C00u | ((sz & 3u) << 22) | ((vm & 31u) << 16)
                | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_cmgt_v(a64_buf *b, u32 sz, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4E203400u | ((sz & 3u) << 22) | ((vm & 31u) << 16)
                | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_cmhs_v(a64_buf *b, u32 sz, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x6E203C00u | ((sz & 3u) << 22) | ((vm & 31u) << 16)
                | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_cmeq_v(a64_buf *b, u32 sz, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x6E208C00u | ((sz & 3u) << 22) | ((vm & 31u) << 16)
                | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_smax_v(a64_buf *b, u32 sz, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4E206400u | ((sz & 3u) << 22) | ((vm & 31u) << 16)
                | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_smin_v(a64_buf *b, u32 sz, u32 vd, u32 vn, u32 vm) {
    a64_emit(b, 0x4E206C00u | ((sz & 3u) << 22) | ((vm & 31u) << 16)
                | ((vn & 31u) << 5) | (vd & 31u));
}

/* ---- NEON Immediate Shifts (caller must handle sh == 0) ---- */

static inline void a64_shl_8h(a64_buf *b, u32 vd, u32 vn, u32 sh) {
    a64_emit(b, 0x4F005400u | ((16u + (sh & 15u)) << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_sshr_8h(a64_buf *b, u32 vd, u32 vn, u32 sh) {
    a64_emit(b, 0x4F000400u | ((32u - (sh & 15u)) << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_ushr_8h(a64_buf *b, u32 vd, u32 vn, u32 sh) {
    a64_emit(b, 0x6F000400u | ((32u - (sh & 15u)) << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_shl_4s(a64_buf *b, u32 vd, u32 vn, u32 sh) {
    a64_emit(b, 0x4F005400u | ((32u + (sh & 31u)) << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_sshr_4s(a64_buf *b, u32 vd, u32 vn, u32 sh) {
    a64_emit(b, 0x4F000400u | ((64u - (sh & 31u)) << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

static inline void a64_ushr_4s(a64_buf *b, u32 vd, u32 vn, u32 sh) {
    a64_emit(b, 0x6F000400u | ((64u - (sh & 31u)) << 16) | ((vn & 31u) << 5) | (vd & 31u));
}

#ifdef __cplusplus
}
#endif

#endif
