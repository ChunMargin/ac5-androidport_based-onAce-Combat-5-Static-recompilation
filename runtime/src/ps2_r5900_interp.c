/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ps2_cleanroom.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ps2_fn *g_override_tbl = NULL;
static ps2_fn *g_hook_tbl     = NULL;
static u32     g_text_lo      = 0u;
static u32     g_text_hi      = 0u;
static u32     g_slot_count   = 0u;

int ps2_r5900_init(u32 text_lo, u32 text_hi,
                   const ps2_cleanroom_binding *overrides, unsigned n_overrides,
                   const ps2_cleanroom_binding *hooks, unsigned n_hooks) {
    if (text_hi <= text_lo || ((text_hi - text_lo) & 3u) != 0u) return -1;
    u32 count = (text_hi - text_lo) >> 2;

    free(g_override_tbl);
    free(g_hook_tbl);
    g_override_tbl = (ps2_fn *)calloc(count, sizeof(ps2_fn));
    g_hook_tbl     = (ps2_fn *)calloc(count, sizeof(ps2_fn));
    if (!g_override_tbl || !g_hook_tbl) {
        free(g_override_tbl);
        free(g_hook_tbl);
        g_override_tbl = NULL;
        g_hook_tbl = NULL;
        return -1;
    }
    g_text_lo = text_lo;
    g_text_hi = text_hi;
    g_slot_count = count;

    for (unsigned i = 0; i < n_overrides; i++) {
        u32 a = overrides[i].addr;
        if (a >= text_lo && a < text_hi && ((a - text_lo) & 3u) == 0u)
            g_override_tbl[(a - text_lo) >> 2] = overrides[i].fn;
    }
    for (unsigned i = 0; i < n_hooks; i++) {
        u32 a = hooks[i].addr;
        if (a >= text_lo && a < text_hi && ((a - text_lo) & 3u) == 0u)
            g_hook_tbl[(a - text_lo) >> 2] = hooks[i].fn;
    }
    ps2_log("r5900: interpreter ready text=%08X..%08X (%u slots, %u overrides, %u hooks)",
            g_text_lo, g_text_hi, g_slot_count, n_overrides, n_hooks);
    return 0;
}

PS2_INLINE u32 fetch_word(u32 pc) {
    if (PS2_LIKELY(ps2_ram != NULL && pc < PS2_RAM_SIZE && (pc & 3u) == 0u)) {
        u32 w;
        memcpy(&w, ps2_ram + pc, 4);
        return w;
    }
    return ps2_r32(pc);
}

PS2_INLINE void flush_vu0_slots(ps2_ctx *ctx, u32 *ee_slots) {
    u32 s = *ee_slots;
    if (PS2_UNLIKELY(s != 0u)) {
        ps2_vu0_advance(ctx, s > 5u ? 5u : s);
        *ee_slots = 0u;
    }
}

PS2_INLINE void wr64(ps2_ctx *ctx, int reg, u64 v) {
    if (reg != 0) ctx->r[reg].ud[0] = v;
}

PS2_INLINE void wrs32(ps2_ctx *ctx, int reg, u32 v) {
    if (reg != 0) ctx->r[reg].sd[0] = (s64)(s32)v;
}

PS2_INLINE u64 ru64(const ps2_ctx *ctx, int reg) {
    return reg == 0 ? 0ull : ctx->r[reg].ud[0];
}

PS2_INLINE s64 rs64(const ps2_ctx *ctx, int reg) {
    return reg == 0 ? 0ll : ctx->r[reg].sd[0];
}

PS2_INLINE u32 ru32(const ps2_ctx *ctx, int reg) {
    return reg == 0 ? 0u : ctx->r[reg].uw[0];
}

PS2_INLINE s32 rs32(const ps2_ctx *ctx, int reg) {
    return reg == 0 ? 0 : ctx->r[reg].sw[0];
}

PS2_INLINE const ps2_reg128 *rq_ptr(const ps2_ctx *ctx, int reg) {
    return reg == 0 ? &ps2_zero_q : &ctx->r[reg];
}

static void exec_mul(ps2_ctx *ctx, int rs, int rt, int rd, int pipe, int is_signed) {
    if (is_signed) {
        s64 p = (s64)rs32(ctx, rs) * (s64)rs32(ctx, rt);
        ctx->lo.sd[pipe] = (s64)(s32)(u32)p;
        ctx->hi.sd[pipe] = (s64)(s32)(u32)((u64)p >> 32);
    } else {
        u64 p = (u64)ru32(ctx, rs) * (u64)ru32(ctx, rt);
        ctx->lo.sd[pipe] = (s64)(s32)(u32)p;
        ctx->hi.sd[pipe] = (s64)(s32)(u32)(p >> 32);
    }
    wr64(ctx, rd, ctx->lo.ud[pipe]);
}

static void exec_madd(ps2_ctx *ctx, int rs, int rt, int rd, int pipe, int is_signed) {
    u64 p;
    if (is_signed) {
        p = (u64)((s64)rs32(ctx, rs) * (s64)rs32(ctx, rt));
    } else {
        p = (u64)ru32(ctx, rs) * (u64)ru32(ctx, rt);
    }
    u64 acc = ((u64)ctx->hi.uw[pipe * 2] << 32) | (u64)ctx->lo.uw[pipe * 2];
    acc += p;
    ctx->lo.sd[pipe] = (s64)(s32)(u32)acc;
    ctx->hi.sd[pipe] = (s64)(s32)(u32)(acc >> 32);
    wr64(ctx, rd, ctx->lo.ud[pipe]);
}

void ps2_r5900_exec_cop2(ps2_ctx *ctx, u32 pc, u32 w) {
    int rs = (int)((w >> 21) & 0x1Fu);
    int rt = (int)((w >> 16) & 0x1Fu);
    int rd = (int)((w >> 11) & 0x1Fu);
    int sa = (int)((w >> 6)  & 0x1Fu);
    u32 funct = w & 0x3Fu;
    int dest = (int)((w >> 21) & 0xFu);
    int fs = rd, ft = rt, fd = sa;

    if (rs == 0x01) { /* QMFC2 */
        if (rt != 0) memcpy(&ctx->r[rt], &ctx->vu0.vf[fs], 16);
        return;
    }
    if (rs == 0x02) { /* CFC2 */
        wrs32(ctx, rt, ps2_vu0_cfc(ctx, fs));
        return;
    }
    if (rs == 0x05) { /* QMTC2 */
        memcpy(&ctx->vu0.vf[fs], rq_ptr(ctx, rt), 16);
        return;
    }
    if (rs == 0x06) { /* CTC2 */
        ps2_vu0_ctc(ctx, fs, ru32(ctx, rt));
        return;
    }
    if (!(rs & 0x10)) {
        ps2_unimplemented(ctx, pc, w);
        return;
    }

    if ((funct & 0x3Cu) == 0x3Cu) {
        u32 sub = (w & 0x3u) | ((w >> 4) & 0x7Cu);
        switch (sub) {
        case 0x00: case 0x01: case 0x02: case 0x03:
            ps2_vu0_adda_bc(ctx, dest, fs, ft, (int)(sub & 3u)); return;
        case 0x04: case 0x05: case 0x06: case 0x07:
            ps2_vu0_suba_bc(ctx, dest, fs, ft, (int)(sub & 3u)); return;
        case 0x08: case 0x09: case 0x0A: case 0x0B:
            ps2_vu0_madda_bc(ctx, dest, fs, ft, (int)(sub & 3u)); return;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F:
            ps2_vu0_msuba_bc(ctx, dest, fs, ft, (int)(sub & 3u)); return;
        case 0x10: ps2_vu0_itof(ctx, dest, ft, fs, 0); return;
        case 0x11: ps2_vu0_itof(ctx, dest, ft, fs, 4); return;
        case 0x12: ps2_vu0_itof(ctx, dest, ft, fs, 12); return;
        case 0x13: ps2_vu0_itof(ctx, dest, ft, fs, 15); return;
        case 0x14: ps2_vu0_ftoi(ctx, dest, ft, fs, 0); return;
        case 0x15: ps2_vu0_ftoi(ctx, dest, ft, fs, 4); return;
        case 0x16: ps2_vu0_ftoi(ctx, dest, ft, fs, 12); return;
        case 0x17: ps2_vu0_ftoi(ctx, dest, ft, fs, 15); return;
        case 0x18: case 0x19: case 0x1A: case 0x1B:
            ps2_vu0_mula_bc(ctx, dest, fs, ft, (int)(sub & 3u)); return;
        case 0x1C: ps2_vu0_mula_q(ctx, dest, fs); return;
        case 0x1D: ps2_vu0_abs(ctx, dest, ft, fs); return;
        case 0x1E: ps2_vu0_mula_i(ctx, dest, fs); return;
        case 0x1F: ps2_vu0_clip(ctx, fs, ft); return;
        case 0x20: ps2_vu0_adda_q(ctx, dest, fs); return;
        case 0x21: ps2_vu0_madda_q(ctx, dest, fs); return;
        case 0x22: ps2_vu0_adda_i(ctx, dest, fs); return;
        case 0x23: ps2_vu0_madda_i(ctx, dest, fs); return;
        case 0x24: ps2_vu0_suba_q(ctx, dest, fs); return;
        case 0x25: ps2_vu0_msuba_q(ctx, dest, fs); return;
        case 0x26: ps2_vu0_suba_i(ctx, dest, fs); return;
        case 0x27: ps2_vu0_msuba_i(ctx, dest, fs); return;
        case 0x28: ps2_vu0_adda(ctx, dest, fs, ft); return;
        case 0x29: ps2_vu0_madda(ctx, dest, fs, ft); return;
        case 0x2A: ps2_vu0_mula(ctx, dest, fs, ft); return;
        case 0x2C: ps2_vu0_suba(ctx, dest, fs, ft); return;
        case 0x2D: ps2_vu0_msuba(ctx, dest, fs, ft); return;
        case 0x2E: ps2_vu0_opmula(ctx, dest, fs, ft); return;
        case 0x2F: return; /* VNOP */
        case 0x30: ps2_vu0_move(ctx, dest, ft, fs); return;
        case 0x31: ps2_vu0_mr32(ctx, dest, ft, fs); return;
        case 0x34: ps2_vu0_lqi(ctx, dest, ft, fs); return;
        case 0x35: ps2_vu0_sqi(ctx, dest, fs, ft); return;
        case 0x36: ps2_vu0_lqd(ctx, dest, ft, fs); return;
        case 0x37: ps2_vu0_sqd(ctx, dest, fs, ft); return;
        case 0x38: ps2_vu0_div(ctx, fs, (int)((w >> 21) & 3u), ft, (int)((w >> 23) & 3u)); return;
        case 0x39: ps2_vu0_sqrt(ctx, ft, (int)((w >> 23) & 3u)); return;
        case 0x3A: ps2_vu0_rsqrt(ctx, fs, (int)((w >> 21) & 3u), ft, (int)((w >> 23) & 3u)); return;
        case 0x3B: return; /* VWAITQ */
        case 0x3C:
            ctx->vu0.vi[ft] = (u16)(ctx->vu0.vf[fs].u[(w >> 21) & 3u] & 0xFFFFu);
            return;
        case 0x3D: ps2_vu0_mfir(ctx, dest, ft, fs); return;
        case 0x3E:
            ctx->vu0.vi[ft] = ps2_vu0_ilwr(ctx, dest, fs);
            return;
        case 0x3F: ps2_vu0_iswr(ctx, dest, ft, fs); return;
        case 0x40: ps2_vu0_rnext(ctx, dest, ft); return;
        case 0x41: ps2_vu0_rget(ctx, dest, ft); return;
        case 0x42: ps2_vu0_rinit(ctx, fs, (int)((w >> 21) & 3u)); return;
        case 0x43: ps2_vu0_rxor(ctx, fs, (int)((w >> 21) & 3u)); return;
        default:
            ps2_unimplemented(ctx, pc, w);
            return;
        }
    }

    switch (funct) {
    case 0x00: case 0x01: case 0x02: case 0x03:
        ps2_vu0_add_bc(ctx, dest, fd, fs, ft, (int)(funct & 3u)); return;
    case 0x04: case 0x05: case 0x06: case 0x07:
        ps2_vu0_sub_bc(ctx, dest, fd, fs, ft, (int)(funct & 3u)); return;
    case 0x08: case 0x09: case 0x0A: case 0x0B:
        ps2_vu0_madd_bc(ctx, dest, fd, fs, ft, (int)(funct & 3u)); return;
    case 0x0C: case 0x0D: case 0x0E: case 0x0F:
        ps2_vu0_msub_bc(ctx, dest, fd, fs, ft, (int)(funct & 3u)); return;
    case 0x10: case 0x11: case 0x12: case 0x13:
        ps2_vu0_max_bc(ctx, dest, fd, fs, ft, (int)(funct & 3u)); return;
    case 0x14: case 0x15: case 0x16: case 0x17:
        ps2_vu0_mini_bc(ctx, dest, fd, fs, ft, (int)(funct & 3u)); return;
    case 0x18: case 0x19: case 0x1A: case 0x1B:
        ps2_vu0_mul_bc(ctx, dest, fd, fs, ft, (int)(funct & 3u)); return;
    case 0x1C: ps2_vu0_mul_q(ctx, dest, fd, fs); return;
    case 0x1D: ps2_vu0_max_i(ctx, dest, fd, fs); return;
    case 0x1E: ps2_vu0_mul_i(ctx, dest, fd, fs); return;
    case 0x1F: ps2_vu0_mini_i(ctx, dest, fd, fs); return;
    case 0x20: ps2_vu0_add_q(ctx, dest, fd, fs); return;
    case 0x21: ps2_vu0_madd_q(ctx, dest, fd, fs); return;
    case 0x22: ps2_vu0_add_i(ctx, dest, fd, fs); return;
    case 0x23: ps2_vu0_madd_i(ctx, dest, fd, fs); return;
    case 0x24: ps2_vu0_sub_q(ctx, dest, fd, fs); return;
    case 0x25: ps2_vu0_msub_q(ctx, dest, fd, fs); return;
    case 0x26: ps2_vu0_sub_i(ctx, dest, fd, fs); return;
    case 0x27: ps2_vu0_msub_i(ctx, dest, fd, fs); return;
    case 0x28: ps2_vu0_add(ctx, dest, fd, fs, ft); return;
    case 0x29: ps2_vu0_madd(ctx, dest, fd, fs, ft); return;
    case 0x2A: ps2_vu0_mul(ctx, dest, fd, fs, ft); return;
    case 0x2B: ps2_vu0_max(ctx, dest, fd, fs, ft); return;
    case 0x2C: ps2_vu0_sub(ctx, dest, fd, fs, ft); return;
    case 0x2D: ps2_vu0_msub(ctx, dest, fd, fs, ft); return;
    case 0x2E: ps2_vu0_opmsub(ctx, dest, fd, fs, ft); return;
    case 0x2F: ps2_vu0_mini(ctx, dest, fd, fs, ft); return;
    case 0x30: ctx->vu0.vi[fd] = (u16)(ctx->vu0.vi[fs] + ctx->vu0.vi[ft]); return;
    case 0x31: ctx->vu0.vi[fd] = (u16)(ctx->vu0.vi[fs] - ctx->vu0.vi[ft]); return;
    case 0x32: {
        int imm5 = (int)((w >> 6) & 0x1Fu);
        if (imm5 & 0x10) imm5 -= 0x20;
        ctx->vu0.vi[ft] = (u16)(ctx->vu0.vi[fs] + imm5);
        return;
    }
    case 0x34: ctx->vu0.vi[fd] = ctx->vu0.vi[fs] & ctx->vu0.vi[ft]; return;
    case 0x35: ctx->vu0.vi[fd] = ctx->vu0.vi[fs] | ctx->vu0.vi[ft]; return;
    case 0x38: ps2_vu0_callms(ctx, ((w >> 6) & 0x7FFFu) * 8u); return;
    case 0x39: ps2_vu0_callms(ctx, ctx->vu0.cmsar * 8u); return;
    default:
        ps2_unimplemented(ctx, pc, w);
        return;
    }
}

void ps2_r5900_exec_mmi(ps2_ctx *ctx, u32 pc, u32 w) {
    int rs = (int)((w >> 21) & 0x1Fu);
    int rt = (int)((w >> 16) & 0x1Fu);
    int rd = (int)((w >> 11) & 0x1Fu);
    int sa = (int)((w >> 6)  & 0x1Fu);
    u32 funct = w & 0x3Fu;

    switch (funct) {
    case 0x00: exec_madd(ctx, rs, rt, rd, 0, 1); return;
    case 0x01: exec_madd(ctx, rs, rt, rd, 0, 0); return;
    case 0x04:
        if (rd != 0) {
            ctx->r[rd].uw[0] = ps2_plzcw(ru32(ctx, rs));
            ctx->r[rd].uw[1] = ps2_plzcw(rs == 0 ? 0u : ctx->r[rs].uw[1]);
        }
        return;
    case 0x08: /* MMI0 */
        switch (sa) {
        case 0x00: ps2_paddw(ctx, rd, rs, rt); return;
        case 0x01: ps2_psubw(ctx, rd, rs, rt); return;
        case 0x02: ps2_pcgtw(ctx, rd, rs, rt); return;
        case 0x03: ps2_pmaxw(ctx, rd, rs, rt); return;
        case 0x04: ps2_paddh(ctx, rd, rs, rt); return;
        case 0x05: ps2_psubh(ctx, rd, rs, rt); return;
        case 0x06: ps2_pcgth(ctx, rd, rs, rt); return;
        case 0x07: ps2_pmaxh(ctx, rd, rs, rt); return;
        case 0x08: ps2_paddb(ctx, rd, rs, rt); return;
        case 0x09: ps2_psubb(ctx, rd, rs, rt); return;
        case 0x0A: ps2_pcgtb(ctx, rd, rs, rt); return;
        case 0x10: ps2_paddsw(ctx, rd, rs, rt); return;
        case 0x11: ps2_psubsw(ctx, rd, rs, rt); return;
        case 0x12: ps2_pextlw(ctx, rd, rs, rt); return;
        case 0x13: ps2_ppacw(ctx, rd, rs, rt); return;
        case 0x14: ps2_paddsh(ctx, rd, rs, rt); return;
        case 0x15: ps2_psubsh(ctx, rd, rs, rt); return;
        case 0x16: ps2_pextlh(ctx, rd, rs, rt); return;
        case 0x17: ps2_ppach(ctx, rd, rs, rt); return;
        case 0x18: ps2_paddsb(ctx, rd, rs, rt); return;
        case 0x19: ps2_psubsb(ctx, rd, rs, rt); return;
        case 0x1A: ps2_pextlb(ctx, rd, rs, rt); return;
        case 0x1B: ps2_ppacb(ctx, rd, rs, rt); return;
        case 0x1E: ps2_pext5(ctx, rd, rs, rt); return;
        case 0x1F: ps2_ppac5(ctx, rd, rs, rt); return;
        default: ps2_unimplemented(ctx, pc, w); return;
        }
    case 0x09: /* MMI2 */
        switch (sa) {
        case 0x00: ps2_pmaddw(ctx, rd, rs, rt); return;
        case 0x02: ps2_psllvw(ctx, rd, rs, rt); return;
        case 0x03: ps2_psrlvw(ctx, rd, rs, rt); return;
        case 0x04: ps2_pmsubw(ctx, rd, rs, rt); return;
        case 0x08: ps2_pmfhi(ctx, rd); return;
        case 0x09: ps2_pmflo(ctx, rd); return;
        case 0x0A: ps2_pinth(ctx, rd, rs, rt); return;
        case 0x0C: ps2_pmultw(ctx, rd, rs, rt); return;
        case 0x0D: ps2_pdivw(ctx, rd, rs, rt); return;
        case 0x0E: ps2_pcpyld(ctx, rd, rs, rt); return;
        case 0x10: ps2_pmaddh(ctx, rd, rs, rt); return;
        case 0x11: ps2_phmadh(ctx, rd, rs, rt); return;
        case 0x12: ps2_pand(ctx, rd, rs, rt); return;
        case 0x13: ps2_pxor(ctx, rd, rs, rt); return;
        case 0x14: ps2_pmsubh(ctx, rd, rs, rt); return;
        case 0x15: ps2_phmsbh(ctx, rd, rs, rt); return;
        case 0x1A: ps2_pexeh(ctx, rd, rs, rt); return;
        case 0x1B: ps2_prevh(ctx, rd, rs, rt); return;
        case 0x1C: ps2_pmulth(ctx, rd, rs, rt); return;
        case 0x1D: ps2_pdivbw(ctx, rd, rs, rt); return;
        case 0x1E: ps2_pexew(ctx, rd, rs, rt); return;
        case 0x1F: ps2_prot3w(ctx, rd, rs, rt); return;
        default: ps2_unimplemented(ctx, pc, w); return;
        }
    case 0x10: wr64(ctx, rd, ctx->hi.ud[1]); return; /* MFHI1 */
    case 0x11: ctx->hi.ud[1] = ru64(ctx, rs); return; /* MTHI1 */
    case 0x12: wr64(ctx, rd, ctx->lo.ud[1]); return; /* MFLO1 */
    case 0x13: ctx->lo.ud[1] = ru64(ctx, rs); return; /* MTLO1 */
    case 0x18: exec_mul(ctx, rs, rt, rd, 1, 1); return; /* MULT1 */
    case 0x19: exec_mul(ctx, rs, rt, rd, 1, 0); return; /* MULTU1 */
    case 0x1A: ps2_div(&ctx->lo, &ctx->hi, 1, rs32(ctx, rs), rs32(ctx, rt)); return; /* DIV1 */
    case 0x1B: ps2_divu(&ctx->lo, &ctx->hi, 1, ru32(ctx, rs), ru32(ctx, rt)); return; /* DIVU1 */
    case 0x20: exec_madd(ctx, rs, rt, rd, 1, 1); return; /* MADD1 */
    case 0x21: exec_madd(ctx, rs, rt, rd, 1, 0); return; /* MADDU1 */
    case 0x28: /* MMI1 */
        switch (sa) {
        case 0x01: ps2_pabsw(ctx, rd, rs, rt); return;
        case 0x02: ps2_pceqw(ctx, rd, rs, rt); return;
        case 0x03: ps2_pminw(ctx, rd, rs, rt); return;
        case 0x04: ps2_padsbh(ctx, rd, rs, rt); return;
        case 0x05: ps2_pabsh(ctx, rd, rs, rt); return;
        case 0x06: ps2_pceqh(ctx, rd, rs, rt); return;
        case 0x07: ps2_pminh(ctx, rd, rs, rt); return;
        case 0x0A: ps2_pceqb(ctx, rd, rs, rt); return;
        case 0x10: ps2_padduw(ctx, rd, rs, rt); return;
        case 0x11: ps2_psubuw(ctx, rd, rs, rt); return;
        case 0x12: ps2_pextuw(ctx, rd, rs, rt); return;
        case 0x14: ps2_padduh(ctx, rd, rs, rt); return;
        case 0x15: ps2_psubuh(ctx, rd, rs, rt); return;
        case 0x16: ps2_pextuh(ctx, rd, rs, rt); return;
        case 0x18: ps2_paddub(ctx, rd, rs, rt); return;
        case 0x19: ps2_psubub(ctx, rd, rs, rt); return;
        case 0x1A: ps2_pextub(ctx, rd, rs, rt); return;
        case 0x1B: ps2_qfsrv(ctx, rd, rs, rt); return;
        default: ps2_unimplemented(ctx, pc, w); return;
        }
    case 0x29: /* MMI3 */
        switch (sa) {
        case 0x00: ps2_pmadduw(ctx, rd, rs, rt); return;
        case 0x03: ps2_psravw(ctx, rd, rs, rt); return;
        case 0x08: ps2_pmthi(ctx, rs); return;
        case 0x09: ps2_pmtlo(ctx, rs); return;
        case 0x0A: ps2_pinteh(ctx, rd, rs, rt); return;
        case 0x0C: ps2_pmultuw(ctx, rd, rs, rt); return;
        case 0x0D: ps2_pdivuw(ctx, rd, rs, rt); return;
        case 0x0E: ps2_pcpyud(ctx, rd, rs, rt); return;
        case 0x12: ps2_por(ctx, rd, rs, rt); return;
        case 0x13: ps2_pnor(ctx, rd, rs, rt); return;
        case 0x1A: ps2_pexch(ctx, rd, rs, rt); return;
        case 0x1B: ps2_pcpyh(ctx, rd, rs, rt); return;
        case 0x1E: ps2_pexcw(ctx, rd, rs, rt); return;
        default: ps2_unimplemented(ctx, pc, w); return;
        }
    case 0x30: ps2_pmfhl(ctx, rd, sa); return;
    case 0x31: ps2_pmthl(ctx, rs, sa); return;
    case 0x34: ps2_psllh(ctx, rd, rt, sa); return;
    case 0x36: ps2_psrlh(ctx, rd, rt, sa); return;
    case 0x37: ps2_psrah(ctx, rd, rt, sa); return;
    case 0x3C: ps2_psllw(ctx, rd, rt, sa); return;
    case 0x3E: ps2_psrlw(ctx, rd, rt, sa); return;
    case 0x3F: ps2_psraw(ctx, rd, rt, sa); return;
    default:
        ps2_unimplemented(ctx, pc, w);
        return;
    }
}

static void exec_cop1(ps2_ctx *ctx, u32 pc, u32 w) {
    int rs = (int)((w >> 21) & 0x1Fu);
    int rt = (int)((w >> 16) & 0x1Fu);
    int rd = (int)((w >> 11) & 0x1Fu);
    int sa = (int)((w >> 6)  & 0x1Fu);
    u32 funct = w & 0x3Fu;
    int fs = rd, ft = rt, fd = sa;

    switch (rs) {
    case 0x00: wrs32(ctx, rt, ctx->f[fs].u); return; /* MFC1 */
    case 0x02: wrs32(ctx, rt, ps2_cfc1(ctx, fs)); return; /* CFC1 */
    case 0x04: ctx->f[fs].u = ru32(ctx, rt); return; /* MTC1 */
    case 0x06: ps2_ctc1(ctx, fs, ru32(ctx, rt)); return; /* CTC1 */
    case 0x10: /* S */
        switch (funct) {
        case 0x00: ctx->f[fd].f = ps2_fadd(ctx->f[fs].f, ctx->f[ft].f); return;
        case 0x01: ctx->f[fd].f = ps2_fsub(ctx->f[fs].f, ctx->f[ft].f); return;
        case 0x02: ctx->f[fd].f = ps2_fmul(ctx->f[fs].f, ctx->f[ft].f); return;
        case 0x03: ctx->f[fd].f = ps2_fdiv(ctx->f[fs].f, ctx->f[ft].f); return;
        case 0x04: ctx->f[fd].f = ps2_fsqrt(ctx->f[ft].f); return; /* SQRT.S uses ft */
        case 0x05: ctx->f[fd].u = ctx->f[fs].u & 0x7FFFFFFFu; return;
        case 0x06: ctx->f[fd].u = ctx->f[fs].u; return;
        case 0x07: ctx->f[fd].u = ctx->f[fs].u ^ 0x80000000u; return;
        case 0x16: ctx->f[fd].f = ps2_frsqrt(ctx->f[fs].f, ctx->f[ft].f); return;
        case 0x18: ctx->acc = ps2_fadd(ctx->f[fs].f, ctx->f[ft].f); return;
        case 0x19: ctx->acc = ps2_fsub(ctx->f[fs].f, ctx->f[ft].f); return;
        case 0x1A: ctx->acc = ps2_fmul(ctx->f[fs].f, ctx->f[ft].f); return;
        case 0x1C: ctx->f[fd].f = ps2_fadd(ctx->acc, ps2_fmul(ctx->f[fs].f, ctx->f[ft].f)); return;
        case 0x1D: ctx->f[fd].f = ps2_fsub(ctx->acc, ps2_fmul(ctx->f[fs].f, ctx->f[ft].f)); return;
        case 0x1E: ctx->acc = ps2_fadd(ctx->acc, ps2_fmul(ctx->f[fs].f, ctx->f[ft].f)); return;
        case 0x1F: ctx->acc = ps2_fsub(ctx->acc, ps2_fmul(ctx->f[fs].f, ctx->f[ft].f)); return;
        case 0x24: ctx->f[fd].u = (u32)ps2_cvt_w_s(ctx->f[fs].f); return;
        case 0x28: ctx->f[fd].f = ps2_fmax(ctx->f[fs].f, ctx->f[ft].f); return;
        case 0x29: ctx->f[fd].f = ps2_fmin(ctx->f[fs].f, ctx->f[ft].f); return;
        case 0x30: ctx->fcc = 0u; return;
        case 0x32: ctx->fcc = (ctx->f[fs].f == ctx->f[ft].f) ? 1u : 0u; return;
        case 0x34: ctx->fcc = (ctx->f[fs].f < ctx->f[ft].f) ? 1u : 0u; return;
        case 0x36: ctx->fcc = (ctx->f[fs].f <= ctx->f[ft].f) ? 1u : 0u; return;
        default: ps2_unimplemented(ctx, pc, w); return;
        }
    case 0x14: /* W */
        if (funct == 0x20) {
            ctx->f[fd].f = (float)(s32)ctx->f[fs].u;
            return;
        }
        ps2_unimplemented(ctx, pc, w);
        return;
    default:
        ps2_unimplemented(ctx, pc, w);
        return;
    }
}

/* Execute one non-control-transfer instruction (normal or delay slot). */
static void exec_single_insn(ps2_ctx *ctx, u32 pc, u32 w, u32 *ee_slots) {
    if (w == 0u) {
        (*ee_slots)++;
        return;
    }

    u32 op = (w >> 26) & 0x3Fu;
    int rs = (int)((w >> 21) & 0x1Fu);
    int rt = (int)((w >> 16) & 0x1Fu);
    int rd = (int)((w >> 11) & 0x1Fu);
    int sa = (int)((w >> 6)  & 0x1Fu);
    u32 funct = w & 0x3Fu;
    u32 imm = w & 0xFFFFu;
    s32 simm = (s32)(s16)(u16)imm;

    if (op == 0x12u || op == 0x36u || op == 0x3Eu
        || (op == 0x00u && (funct == 0x0Cu || funct == 0x0Du || (funct >= 0x30u && funct <= 0x36u)))
        || (op == 0x01u && (rt >= 0x08 && rt <= 0x0E))) {
        flush_vu0_slots(ctx, ee_slots);
    }
    (*ee_slots)++;

    u32 eff = ru32(ctx, rs) + (u32)simm;

    switch (op) {
    case 0x00u: /* SPECIAL */
        switch (funct) {
        case 0x00u: wrs32(ctx, rd, ru32(ctx, rt) << sa); return; /* SLL */
        case 0x02u: wrs32(ctx, rd, ru32(ctx, rt) >> sa); return; /* SRL */
        case 0x03u: wrs32(ctx, rd, (u32)(rs32(ctx, rt) >> sa)); return; /* SRA */
        case 0x04u: wrs32(ctx, rd, ru32(ctx, rt) << (ru32(ctx, rs) & 31u)); return; /* SLLV */
        case 0x06u: wrs32(ctx, rd, ru32(ctx, rt) >> (ru32(ctx, rs) & 31u)); return; /* SRLV */
        case 0x07u: wrs32(ctx, rd, (u32)(rs32(ctx, rt) >> (ru32(ctx, rs) & 31u))); return; /* SRAV */
        case 0x0Au: if (ru64(ctx, rt) == 0ull) wr64(ctx, rd, ru64(ctx, rs)); return; /* MOVZ */
        case 0x0Bu: if (ru64(ctx, rt) != 0ull) wr64(ctx, rd, ru64(ctx, rs)); return; /* MOVN */
        case 0x0Cu: ctx->pc = pc; ps2_syscall(ctx); return; /* SYSCALL */
        case 0x0Du: ctx->pc = pc; ps2_trap(ctx, w); return; /* BREAK */
        case 0x0Fu: return; /* SYNC */
        case 0x10u: wr64(ctx, rd, ctx->hi.ud[0]); return; /* MFHI */
        case 0x11u: ctx->hi.ud[0] = ru64(ctx, rs); return; /* MTHI */
        case 0x12u: wr64(ctx, rd, ctx->lo.ud[0]); return; /* MFLO */
        case 0x13u: ctx->lo.ud[0] = ru64(ctx, rs); return; /* MTLO */
        case 0x14u: wr64(ctx, rd, ru64(ctx, rt) << (ru32(ctx, rs) & 63u)); return; /* DSLLV */
        case 0x16u: wr64(ctx, rd, ru64(ctx, rt) >> (ru32(ctx, rs) & 63u)); return; /* DSRLV */
        case 0x17u: wr64(ctx, rd, (u64)(rs64(ctx, rt) >> (ru32(ctx, rs) & 63u))); return; /* DSRAV */
        case 0x18u: exec_mul(ctx, rs, rt, rd, 0, 1); return; /* MULT */
        case 0x19u: exec_mul(ctx, rs, rt, rd, 0, 0); return; /* MULTU */
        case 0x1Au: ps2_div(&ctx->lo, &ctx->hi, 0, rs32(ctx, rs), rs32(ctx, rt)); return; /* DIV */
        case 0x1Bu: ps2_divu(&ctx->lo, &ctx->hi, 0, ru32(ctx, rs), ru32(ctx, rt)); return; /* DIVU */
        case 0x20u: case 0x21u: wrs32(ctx, rd, ru32(ctx, rs) + ru32(ctx, rt)); return; /* ADD/ADDU */
        case 0x22u: case 0x23u: wrs32(ctx, rd, ru32(ctx, rs) - ru32(ctx, rt)); return; /* SUB/SUBU */
        case 0x24u: wr64(ctx, rd, ru64(ctx, rs) & ru64(ctx, rt)); return; /* AND */
        case 0x25u: wr64(ctx, rd, ru64(ctx, rs) | ru64(ctx, rt)); return; /* OR */
        case 0x26u: wr64(ctx, rd, ru64(ctx, rs) ^ ru64(ctx, rt)); return; /* XOR */
        case 0x27u: wr64(ctx, rd, ~(ru64(ctx, rs) | ru64(ctx, rt))); return; /* NOR */
        case 0x28u: wr64(ctx, rd, ctx->sa); return; /* MFSA */
        case 0x29u: ctx->sa = ru32(ctx, rs); return; /* MTSA */
        case 0x2Au: wr64(ctx, rd, (rs64(ctx, rs) < rs64(ctx, rt)) ? 1ull : 0ull); return; /* SLT */
        case 0x2Bu: wr64(ctx, rd, (ru64(ctx, rs) < ru64(ctx, rt)) ? 1ull : 0ull); return; /* SLTU */
        case 0x2Cu: case 0x2Du: wr64(ctx, rd, ru64(ctx, rs) + ru64(ctx, rt)); return; /* DADD/DADDU */
        case 0x2Eu: case 0x2Fu: wr64(ctx, rd, ru64(ctx, rs) - ru64(ctx, rt)); return; /* DSUB/DSUBU */
        case 0x30u: if (rs64(ctx, rs) >= rs64(ctx, rt)) { ctx->pc = pc; ps2_trap(ctx, w); } return; /* TGE */
        case 0x31u: if (ru64(ctx, rs) >= ru64(ctx, rt)) { ctx->pc = pc; ps2_trap(ctx, w); } return; /* TGEU */
        case 0x32u: if (rs64(ctx, rs) < rs64(ctx, rt))  { ctx->pc = pc; ps2_trap(ctx, w); } return; /* TLT */
        case 0x33u: if (ru64(ctx, rs) < ru64(ctx, rt))  { ctx->pc = pc; ps2_trap(ctx, w); } return; /* TLTU */
        case 0x34u: if (ru64(ctx, rs) == ru64(ctx, rt)) { ctx->pc = pc; ps2_trap(ctx, w); } return; /* TEQ */
        case 0x36u: if (ru64(ctx, rs) != ru64(ctx, rt)) { ctx->pc = pc; ps2_trap(ctx, w); } return; /* TNE */
        case 0x38u: wr64(ctx, rd, ru64(ctx, rt) << sa); return; /* DSLL */
        case 0x3Au: wr64(ctx, rd, ru64(ctx, rt) >> sa); return; /* DSRL */
        case 0x3Bu: wr64(ctx, rd, (u64)(rs64(ctx, rt) >> sa)); return; /* DSRA */
        case 0x3Cu: wr64(ctx, rd, ru64(ctx, rt) << (sa + 32)); return; /* DSLL32 */
        case 0x3Eu: wr64(ctx, rd, ru64(ctx, rt) >> (sa + 32)); return; /* DSRL32 */
        case 0x3Fu: wr64(ctx, rd, (u64)(rs64(ctx, rt) >> (sa + 32))); return; /* DSRA32 */
        default: ps2_unimplemented(ctx, pc, w); return;
        }
    case 0x01u: /* REGIMM non-branch */
        switch (rt) {
        case 0x08u: if (rs64(ctx, rs) >= (s64)simm) { ctx->pc = pc; ps2_trap(ctx, w); } return;
        case 0x09u: if (ru64(ctx, rs) >= (u64)(s64)simm) { ctx->pc = pc; ps2_trap(ctx, w); } return;
        case 0x0Au: if (rs64(ctx, rs) < (s64)simm) { ctx->pc = pc; ps2_trap(ctx, w); } return;
        case 0x0Bu: if (ru64(ctx, rs) < (u64)(s64)simm) { ctx->pc = pc; ps2_trap(ctx, w); } return;
        case 0x0Cu: if (ru64(ctx, rs) == (u64)(s64)simm) { ctx->pc = pc; ps2_trap(ctx, w); } return;
        case 0x0Eu: if (ru64(ctx, rs) != (u64)(s64)simm) { ctx->pc = pc; ps2_trap(ctx, w); } return;
        case 0x18u: ctx->sa = ((ru32(ctx, rs) & 0xFu) ^ (imm & 0xFu)) << 3; return; /* MTSAB */
        case 0x19u: ctx->sa = ((ru32(ctx, rs) & 0x7u) ^ (imm & 0x7u)) << 4; return; /* MTSAH */
        default: ps2_unimplemented(ctx, pc, w); return;
        }
    case 0x08u: case 0x09u: wrs32(ctx, rt, ru32(ctx, rs) + (u32)simm); return; /* ADDI/ADDIU */
    case 0x0Au: wr64(ctx, rt, (rs64(ctx, rs) < (s64)simm) ? 1ull : 0ull); return; /* SLTI */
    case 0x0Bu: wr64(ctx, rt, (ru64(ctx, rs) < (u64)(s64)simm) ? 1ull : 0ull); return; /* SLTIU */
    case 0x0Cu: wr64(ctx, rt, ru64(ctx, rs) & (u64)imm); return; /* ANDI */
    case 0x0Du: wr64(ctx, rt, ru64(ctx, rs) | (u64)imm); return; /* ORI */
    case 0x0Eu: wr64(ctx, rt, ru64(ctx, rs) ^ (u64)imm); return; /* XORI */
    case 0x0Fu: wrs32(ctx, rt, imm << 16); return; /* LUI */
    case 0x10u: /* COP0 */
        if (rs == 0x00) { wrs32(ctx, rt, ps2_cop0_read(ctx, rd)); return; }
        if (rs == 0x04) { ps2_cop0_write(ctx, rd, ru32(ctx, rt)); return; }
        if (rs & 0x10) {
            switch (funct) {
            case 0x01u: ps2_tlb_op(ctx, 0); return;
            case 0x02u: ps2_tlb_op(ctx, 1); return;
            case 0x06u: ps2_tlb_op(ctx, 2); return;
            case 0x08u: ps2_tlb_op(ctx, 3); return;
            case 0x18u: ps2_eret(ctx); return;
            case 0x38u: ctx->cop0[12] |= 0x10000u; return; /* EI */
            case 0x39u: ctx->cop0[12] &= ~0x10000u; return; /* DI */
            default: break;
            }
        }
        ps2_unimplemented(ctx, pc, w);
        return;
    case 0x11u: exec_cop1(ctx, pc, w); return;
    case 0x12u: ps2_r5900_exec_cop2(ctx, pc, w); return;
    case 0x18u: case 0x19u: wr64(ctx, rt, ru64(ctx, rs) + (u64)(s64)simm); return; /* DADDI/DADDIU */
    case 0x1Au: if (rt != 0) ctx->r[rt].ud[0] = ps2_ldl(eff, ctx->r[rt].ud[0]); return; /* LDL */
    case 0x1Bu: if (rt != 0) ctx->r[rt].ud[0] = ps2_ldr(eff, ctx->r[rt].ud[0]); return; /* LDR */
    case 0x1Cu: ps2_r5900_exec_mmi(ctx, pc, w); return;
    case 0x1Eu: if (rt != 0) ps2_r128(&ctx->r[rt], eff); return; /* LQ */
    case 0x1Fu: ps2_w128(eff, rq_ptr(ctx, rt)); return; /* SQ */
    case 0x20u: wr64(ctx, rt, (u64)(s64)(s8)ps2_r8(eff)); return; /* LB */
    case 0x21u: wr64(ctx, rt, (u64)(s64)(s16)ps2_r16(eff)); return; /* LH */
    case 0x22u: if (rt != 0) ctx->r[rt].sd[0] = (s64)(s32)ps2_lwl(eff, ctx->r[rt].uw[0]); return; /* LWL */
    case 0x23u: wr64(ctx, rt, (u64)(s64)(s32)ps2_r32(eff)); return; /* LW */
    case 0x24u: wr64(ctx, rt, (u64)ps2_r8(eff)); return; /* LBU */
    case 0x25u: wr64(ctx, rt, (u64)ps2_r16(eff)); return; /* LHU */
    case 0x26u: if (rt != 0) ctx->r[rt].sd[0] = (s64)(s32)ps2_lwr(eff, ctx->r[rt].uw[0]); return; /* LWR */
    case 0x27u: wr64(ctx, rt, (u64)ps2_r32(eff)); return; /* LWU */
    case 0x28u: ps2_w8(eff, (u8)ru32(ctx, rt)); return; /* SB */
    case 0x29u: ps2_w16(eff, (u16)ru32(ctx, rt)); return; /* SH */
    case 0x2Au: ps2_swl(eff, ru32(ctx, rt)); return; /* SWL */
    case 0x2Bu: ps2_w32(eff, ru32(ctx, rt)); return; /* SW */
    case 0x2Cu: ps2_sdl(eff, ru64(ctx, rt)); return; /* SDL */
    case 0x2Du: ps2_sdr(eff, ru64(ctx, rt)); return; /* SDR */
    case 0x2Eu: ps2_swr(eff, ru32(ctx, rt)); return; /* SWR */
    case 0x2Fu: return; /* CACHE */
    case 0x31u: ctx->f[rt].u = ps2_r32(eff); return; /* LWC1 */
    case 0x33u: return; /* PREF */
    case 0x36u: ps2_r128((ps2_reg128 *)(void *)&ctx->vu0.vf[rt], eff); return; /* LQC2 */
    case 0x37u: wr64(ctx, rt, ps2_r64(eff)); return; /* LD */
    case 0x39u: ps2_w32(eff, ctx->f[rt].u); return; /* SWC1 */
    case 0x3Eu: ps2_w128(eff, (const ps2_reg128 *)(const void *)&ctx->vu0.vf[rt]); return; /* SQC2 */
    case 0x3Fu: ps2_w64(eff, ru64(ctx, rt)); return; /* SD */
    default:
        ps2_unimplemented(ctx, pc, w);
        return;
    }
}

/* Classify control-transfer opcodes; returns 1 if w is a branch/jump/jumpr. */
static int eval_control_transfer(ps2_ctx *ctx, u32 pc, u32 w,
                                 int *is_jump, int *is_likely,
                                 int *writes_ra, int *taken, u32 *target,
                                 int *is_call, int *is_jr) {
    u32 op = (w >> 26) & 0x3Fu;
    int rs = (int)((w >> 21) & 0x1Fu);
    int rt = (int)((w >> 16) & 0x1Fu);
    int rd = (int)((w >> 11) & 0x1Fu);
    u32 funct = w & 0x3Fu;
    s32 simm = (s32)(s16)(u16)(w & 0xFFFFu);
    u32 btarget = pc + 4u + ((u32)simm << 2);

    *is_jump = 0;
    *is_likely = 0;
    *writes_ra = 0;
    *taken = 0;
    *target = 0u;
    *is_call = 0;
    *is_jr = 0;

    if (op == 0x00u && funct == 0x08u) { /* JR */
        *is_jump = 1;
        *is_jr = 1;
        *taken = 1;
        *target = ru32(ctx, rs);
        return 1;
    }
    if (op == 0x00u && funct == 0x09u) { /* JALR */
        *is_jump = 1;
        *is_call = 1;
        *taken = 1;
        *target = ru32(ctx, rs);
        if (rd != 0) ctx->r[rd].ud[0] = (u64)(pc + 8u);
        return 1;
    }
    if (op == 0x02u) { /* J */
        *is_jump = 1;
        *taken = 1;
        *target = ((pc + 4u) & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2);
        return 1;
    }
    if (op == 0x03u) { /* JAL */
        *is_jump = 1;
        *is_call = 1;
        *writes_ra = 1;
        *taken = 1;
        *target = ((pc + 4u) & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2);
        return 1;
    }

    *target = btarget;
    switch (op) {
    case 0x04u: /* BEQ */
        *taken = (ru64(ctx, rs) == ru64(ctx, rt)); return 1;
    case 0x05u: /* BNE */
        *taken = (ru64(ctx, rs) != ru64(ctx, rt)); return 1;
    case 0x06u: /* BLEZ */
        *taken = (rs64(ctx, rs) <= 0); return 1;
    case 0x07u: /* BGTZ */
        *taken = (rs64(ctx, rs) > 0); return 1;
    case 0x14u: /* BEQL */
        *is_likely = 1; *taken = (ru64(ctx, rs) == ru64(ctx, rt)); return 1;
    case 0x15u: /* BNEL */
        *is_likely = 1; *taken = (ru64(ctx, rs) != ru64(ctx, rt)); return 1;
    case 0x16u: /* BLEZL */
        *is_likely = 1; *taken = (rs64(ctx, rs) <= 0); return 1;
    case 0x17u: /* BGTZL */
        *is_likely = 1; *taken = (rs64(ctx, rs) > 0); return 1;
    case 0x01u: /* REGIMM branches */
        switch (rt) {
        case 0x00u: *taken = (rs64(ctx, rs) < 0); return 1; /* BLTZ */
        case 0x01u: *taken = (rs64(ctx, rs) >= 0); return 1; /* BGEZ */
        case 0x02u: *is_likely = 1; *taken = (rs64(ctx, rs) < 0); return 1; /* BLTZL */
        case 0x03u: *is_likely = 1; *taken = (rs64(ctx, rs) >= 0); return 1; /* BGEZL */
        case 0x10u: *writes_ra = 1; *taken = (rs64(ctx, rs) < 0); return 1; /* BLTZAL */
        case 0x11u: *writes_ra = 1; *taken = (rs64(ctx, rs) >= 0); return 1; /* BGEZAL */
        case 0x12u: *is_likely = 1; *writes_ra = 1; *taken = (rs64(ctx, rs) < 0); return 1; /* BLTZALL */
        case 0x13u: *is_likely = 1; *writes_ra = 1; *taken = (rs64(ctx, rs) >= 0); return 1; /* BGEZALL */
        default: return 0;
        }
    case 0x10u: /* BC0* */
        if (rs == 0x08) {
            *is_likely = (rt & 2) ? 1 : 0;
            *taken = (rt & 1) ? 1 : 0;
            return 1;
        }
        return 0;
    case 0x11u: /* BC1* */
        if (rs == 0x08) {
            *is_likely = (rt & 2) ? 1 : 0;
            *taken = (rt & 1) ? (ctx->fcc != 0u) : (ctx->fcc == 0u);
            return 1;
        }
        return 0;
    case 0x12u: /* BC2* */
        if (rs == 0x08) {
            *is_likely = (rt & 2) ? 1 : 0;
            *taken = (rt & 1) ? (ctx->vu0.cc != 0u) : (ctx->vu0.cc == 0u);
            return 1;
        }
        return 0;
    default:
        return 0;
    }
}

u32 ps2_r5900_exec_one_block(ps2_ctx *ctx, u32 pc) {
    u32 ee_slots = 0u;
    u32 steps = 0u;

    while (pc != PS2_CLEANROOM_RET_SENTINEL && pc != 0u) {
        if (PS2_LIKELY(pc >= g_text_lo && pc < g_text_hi)) {
            u32 idx = (pc - g_text_lo) >> 2;
            ps2_fn ov = g_override_tbl ? g_override_tbl[idx] : NULL;
            if (PS2_UNLIKELY(ov != NULL)) {
                flush_vu0_slots(ctx, &ee_slots);
                PS2_ENTER(pc);
                ov(ctx);
                return ctx->r[31].uw[0];
            }
            ps2_fn hk = g_hook_tbl ? g_hook_tbl[idx] : NULL;
            if (PS2_UNLIKELY(hk != NULL)) {
                flush_vu0_slots(ctx, &ee_slots);
                hk(ctx);
            }
        }

        if (PS2_UNLIKELY(++steps > 256u)) {
            flush_vu0_slots(ctx, &ee_slots);
            ps2_preempt();
            return pc;
        }

        u32 w = fetch_word(pc);
        int is_jump, is_likely, writes_ra, taken, is_call, is_jr;
        u32 target;

        if (eval_control_transfer(ctx, pc, w, &is_jump, &is_likely,
                                  &writes_ra, &taken, &target, &is_call, &is_jr)) {
            ee_slots++;
            flush_vu0_slots(ctx, &ee_slots);

            if (is_likely && !taken) {
                return pc + 8u;
            }
            if (writes_ra) {
                ctx->r[31].ud[0] = (u64)(pc + 8u);
            }
            {
                u32 ds_word = fetch_word(pc + 4u);
                exec_single_insn(ctx, pc + 4u, ds_word, &ee_slots);
                flush_vu0_slots(ctx, &ee_slots);
            }
            if (taken) {
                if (is_jr) ctx->pc = pc;
                if (is_call) PS2_ENTER(target);
                else if (!is_jr && target <= pc) PS2_LOOP();
                return target;
            }
            return pc + 8u;
        }

        exec_single_insn(ctx, pc, w, &ee_slots);
        pc += 4u;
    }

    flush_vu0_slots(ctx, &ee_slots);
    return pc;
}

void ps2_r5900_dispatch(ps2_ctx *ctx, u32 addr) {
    u64 saved_ra = ctx->r[31].ud[0];
    ctx->r[31].ud[0] = (u64)PS2_CLEANROOM_RET_SENTINEL;
    ctx->r[0].ud[0] = 0ull;
    ctx->r[0].ud[1] = 0ull;

    u32 pc = addr;
    u32 ee_slots = 0u;
    u32 step_budget = 0u;

    PS2_ENTER(addr);

    while (pc != PS2_CLEANROOM_RET_SENTINEL && pc != 0u) {
        if (PS2_LIKELY(pc >= g_text_lo && pc < g_text_hi)) {
            u32 idx = (pc - g_text_lo) >> 2;
            ps2_fn ov = g_override_tbl ? g_override_tbl[idx] : NULL;
            if (PS2_UNLIKELY(ov != NULL)) {
                flush_vu0_slots(ctx, &ee_slots);
                PS2_ENTER(pc);
                ov(ctx);
                pc = ctx->r[31].uw[0];
                continue;
            }
            ps2_fn hk = g_hook_tbl ? g_hook_tbl[idx] : NULL;
            if (PS2_UNLIKELY(hk != NULL)) {
                flush_vu0_slots(ctx, &ee_slots);
                hk(ctx);
            }
        }

        if (PS2_UNLIKELY((++step_budget & 0xFFFu) == 0u)) {
            ps2_preempt();
        }

        u32 w = fetch_word(pc);
        int is_jump, is_likely, writes_ra, taken, is_call, is_jr;
        u32 target;

        if (eval_control_transfer(ctx, pc, w, &is_jump, &is_likely,
                                  &writes_ra, &taken, &target, &is_call, &is_jr)) {
            ee_slots++;
            flush_vu0_slots(ctx, &ee_slots);

            if (is_likely && !taken) {
                /* Delay slot is nullified when a branch-likely is not taken */
                pc += 8u;
                continue;
            }

            if (writes_ra) {
                ctx->r[31].ud[0] = (u64)(pc + 8u);
            }

            /* Execute delay slot at pc + 4 before completing control transfer */
            {
                u32 ds_word = fetch_word(pc + 4u);
                exec_single_insn(ctx, pc + 4u, ds_word, &ee_slots);
                flush_vu0_slots(ctx, &ee_slots);
            }

            if (taken) {
                if (is_jr) ctx->pc = pc;
                if (is_call) PS2_ENTER(target);
                else if (!is_jr && target <= pc) PS2_LOOP();
                pc = target;
            } else {
                pc += 8u;
            }
            continue;
        }

        exec_single_insn(ctx, pc, w, &ee_slots);
        pc += 4u;
    }

    flush_vu0_slots(ctx, &ee_slots);
    ctx->r[31].ud[0] = saved_ra;
}

int ps2_r5900_selftest(void) {
    /* Verify core R5900 semantics in a scratch region of guest RAM (0x01F00000) */
    if (!ps2_ram) return 1;
    static const u32 SCRATCH = 0x01F00000u;
    static const ps2_cleanroom_binding dummy_ov = { 0x01F00200u, NULL };
    (void)dummy_ov;

    u32 old_lo = g_text_lo, old_hi = g_text_hi, old_sc = g_slot_count;
    ps2_fn *old_ov = g_override_tbl, *old_hk = g_hook_tbl;
    g_override_tbl = NULL;
    g_hook_tbl = NULL;

    if (ps2_r5900_init(SCRATCH, SCRATCH + 0x400u, NULL, 0, NULL, 0) != 0) {
        g_override_tbl = old_ov; g_hook_tbl = old_hk;
        g_text_lo = old_lo; g_text_hi = old_hi; g_slot_count = old_sc;
        return 1;
    }

    /* Program at SCRATCH:
     *   00: LUI   v0, 0x1234
     *   04: ORI   v0, v0, 0x5678         ; v0 = 0x12345678
     *   08: ADDIU a0, zero, 7            ; a0 = 7
     *   0C: BEQ   a0, a0, +2 (-> 18)     ; taken; delay slot mutates a0
     *   10: ADDIU a0, zero, 99           ; a0 = 99 (delay slot executes)
     *   14: ADDIU v0, zero, 0            ; skipped
     *   18: BEQL  a0, zero, +2 (-> 24)   ; not taken -> delay slot nullified!
     *   1C: ADDIU a0, zero, 111          ; must NOT run
     *   20: JAL   SCRATCH + 0x40         ; call helper
     *   24: ADDIU a1, zero, 5            ; a1 = 5 (delay slot)
     *   28: JR    ra                     ; return to sentinel
     *   2C: ADDIU v1, v1, 1              ; v1 += 1 (delay slot)
     * Sub at SCRATCH + 0x40:
     *   40: ADDU  v1, a0, a1             ; v1 = 99 + 5 = 104
     *   44: JR    ra
     *   48: NOP
     */
    const u32 target_sub = SCRATCH + 0x40u;
    const u32 prog[] = {
        0x3C021234u, /* LUI v0, 0x1234 */
        0x34425678u, /* ORI v0, v0, 0x5678 */
        0x24040007u, /* ADDIU a0, zero, 7 */
        0x10840002u, /* BEQ a0, a0, +2 */
        0x24040063u, /* ADDIU a0, zero, 99 */
        0x24020000u, /* ADDIU v0, zero, 0 */
        0x50800002u, /* BEQL a0, zero, +2 */
        0x2404006Fu, /* ADDIU a0, zero, 111 */
        0x0C000000u | ((target_sub >> 2) & 0x03FFFFFFu), /* JAL sub */
        0x24050005u, /* ADDIU a1, zero, 5 */
        0x03E00008u, /* JR ra */
        0x24630001u, /* ADDIU v1, v1, 1 */
    };
    const u32 sub[] = {
        0x00851821u, /* ADDU v1, a0, a1 */
        0x03E00008u, /* JR ra */
        0x00000000u, /* NOP */
    };
    memcpy(ps2_ram + SCRATCH, prog, sizeof prog);
    memcpy(ps2_ram + target_sub, sub, sizeof sub);

    ps2_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.r[31].ud[0] = 0xCAFEBABEull;
    ps2_r5900_dispatch(&ctx, SCRATCH);

    int fails = 0;
    if (ctx.r[2].uw[0] != 0x12345678u) { ps2_log("r5900 selftest: v0=%08X", ctx.r[2].uw[0]); fails++; }
    if (ctx.r[4].uw[0] != 99u)          { ps2_log("r5900 selftest: a0=%u", ctx.r[4].uw[0]); fails++; }
    if (ctx.r[5].uw[0] != 5u)           { ps2_log("r5900 selftest: a1=%u", ctx.r[5].uw[0]); fails++; }
    if (ctx.r[3].uw[0] != 105u)         { ps2_log("r5900 selftest: v1=%u", ctx.r[3].uw[0]); fails++; }
    if (ctx.r[31].uw[0] != 0xCAFEBABEu) { ps2_log("r5900 selftest: ra=%08X", ctx.r[31].uw[0]); fails++; }

    free(g_override_tbl);
    free(g_hook_tbl);
    g_override_tbl = old_ov;
    g_hook_tbl = old_hk;
    g_text_lo = old_lo;
    g_text_hi = old_hi;
    g_slot_count = old_sc;
    memset(ps2_ram + SCRATCH, 0, 0x100u);

    ps2_log("r5900 selftest: %s", fails ? "FAILED" : "PASSED");
    return fails ? 1 : 0;
}
