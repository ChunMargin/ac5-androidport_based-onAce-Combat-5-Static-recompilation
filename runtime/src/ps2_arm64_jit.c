#include "ps2_arm64_jit.h"

#if defined(__aarch64__)

#include "ps2_arm64_emit.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* ---- Layout Assertions ---- */

_Static_assert(sizeof(ps2_ctx) < 16384u, "ps2_ctx too large for unscaled ARM64 offsets");
_Static_assert((offsetof(ps2_ctx, r) & 15u) == 0u, "r[] must be 16-byte aligned");
_Static_assert((offsetof(ps2_ctx, hi) & 15u) == 0u, "hi must be 16-byte aligned");
_Static_assert((offsetof(ps2_ctx, lo) & 15u) == 0u, "lo must be 16-byte aligned");
_Static_assert((offsetof(ps2_ctx, f) & 3u) == 0u, "f[] must be 4-byte aligned");
_Static_assert((offsetof(ps2_ctx, vu0) & 15u) == 0u, "vu0 must be 16-byte aligned");
_Static_assert((offsetof(ps2_vu, vf) & 15u) == 0u, "vu0.vf must be 16-byte aligned");

#define OFF_R(i)               ((u32)(offsetof(ps2_ctx, r) + (size_t)(i) * sizeof(ps2_reg128)))
#define OFF_HI_UD(p)           ((u32)(offsetof(ps2_ctx, hi) + (size_t)(p) * 8u))
#define OFF_LO_UD(p)           ((u32)(offsetof(ps2_ctx, lo) + (size_t)(p) * 8u))
#define OFF_F(i)               ((u32)(offsetof(ps2_ctx, f) + (size_t)(i) * sizeof(ps2_fpr)))
#define OFF_ACC                ((u32)offsetof(ps2_ctx, acc))
#define OFF_FCC                ((u32)offsetof(ps2_ctx, fcc))
#define OFF_SA                 ((u32)offsetof(ps2_ctx, sa))
#define OFF_PC                 ((u32)offsetof(ps2_ctx, pc))
#define OFF_COP0(i)            ((u32)(offsetof(ps2_ctx, cop0) + (size_t)(i) * 4u))
#define OFF_VU0_VF(i)          ((u32)(offsetof(ps2_ctx, vu0) + offsetof(ps2_vu, vf) + (size_t)(i) * 16u))
#define OFF_VU0_CC             ((u32)(offsetof(ps2_ctx, vu0) + offsetof(ps2_vu, cc)))
#define OFF_VU0_FLAG_PENDING   ((u32)offsetof(ps2_ctx, vu0_flag_pending))

/* Pinned ARM64 register contract:
 *   x19 = ps2_ctx *ctx
 *   x20 = u8 *ps2_ram (32 MB guest RDRAM)
 *   x21 = void **block_tbl
 *   x22 = const ps2_arm64_helpers *helpers
 *   w23 = text_lo
 *   w24 = text_span (text_hi - text_lo)
 *   w25 = preempt_budget (counts down; bit 31 set triggers do_preempt)
 *   w27 = delay-slot branch target / preserved PC across helper calls
 *   x28 = &dispatch_loop
 */
#define REG_CTX      A64_X19
#define REG_RAM      A64_X20
#define REG_BLKTBL   A64_X21
#define REG_HELPERS  A64_X22
#define REG_TEXTLO   A64_X23
#define REG_TEXTSPAN A64_X24
#define REG_BUDGET   A64_X25
#define REG_TARGET   A64_X27
#define REG_DISPATCH A64_X28

#define JIT_ARENA_SIZE     (48u * 1024u * 1024u)
#define JIT_SELFTEST_SIZE  (256u * 1024u)
#define JIT_BLOCK_MAX_INSN 96u
#define JIT_EMIT_BUF_INSNS 16384u
#define JIT_PREEMPT_BUDGET 2048u

#define AC5_JIT_MAGIC   0x4A354341u /* "AC5J" LE */
#define AC5_JIT_VERSION 1u

typedef struct ps2_arm64_helpers {
    u8   (*r8)(u32 a);
    u16  (*r16)(u32 a);
    u32  (*r32)(u32 a);
    u64  (*r64)(u32 a);
    void (*r128)(ps2_reg128 *d, u32 a);
    void (*w8)(u32 a, u8 v);
    void (*w16)(u32 a, u16 v);
    void (*w32)(u32 a, u32 v);
    void (*w64)(u32 a, u64 v);
    void (*w128)(u32 a, const ps2_reg128 *v);

    u32  (*lwl)(u32 a, u32 old);
    u32  (*lwr)(u32 a, u32 old);
    void (*swl)(u32 a, u32 val);
    void (*swr)(u32 a, u32 val);
    u64  (*ldl)(u32 a, u64 old);
    u64  (*ldr)(u32 a, u64 old);
    void (*sdl)(u32 a, u64 val);
    void (*sdr)(u32 a, u64 val);

    void (*div_s)(ps2_ctx *ctx, int pipe, s32 a, s32 b);
    void (*div_u)(ps2_ctx *ctx, int pipe, u32 a, u32 b);

    float (*fdiv)(float a, float b);
    float (*fsqrt)(float a);
    float (*frsqrt)(float a, float b);
    u32   (*fclamp_bits)(u32 bits);
    u32   (*cvt_w_s)(float a);
    u32   (*cfc1)(ps2_ctx *ctx, int reg);
    void  (*ctc1)(ps2_ctx *ctx, int reg, u32 val);

    u32  (*cop0_read)(ps2_ctx *ctx, int reg);
    void (*cop0_write)(ps2_ctx *ctx, int reg, u32 val);
    void (*eret)(ps2_ctx *ctx);
    void (*tlb_op)(ps2_ctx *ctx, int op);

    void (*exec_cop2)(ps2_ctx *ctx, u32 pc, u32 w);
    void (*exec_mmi)(ps2_ctx *ctx, u32 pc, u32 w);
    void (*vu0_advance)(ps2_ctx *ctx, u32 slots);

    void (*do_syscall)(ps2_ctx *ctx, u32 pc);
    void (*do_trap)(ps2_ctx *ctx, u32 pc, u32 insn);
    void (*unimplemented)(ps2_ctx *ctx, u32 pc, u32 insn);

    void (*preempt)(ps2_ctx *ctx, u32 pc);
    void (*call_override)(ps2_ctx *ctx, u32 slot_idx);
    void (*call_hook)(ps2_ctx *ctx, u32 slot_idx);
} ps2_arm64_helpers;

#define OFF_H(field) ((u32)offsetof(ps2_arm64_helpers, field))

typedef struct jit_rt_cfg {
    u8                      *ram;
    void                   **block_tbl;
    const ps2_arm64_helpers *helpers;
    u32                      text_lo;
    u32                      text_span;
} jit_rt_cfg;

typedef u32 (*jit_enter_fn)(ps2_ctx *ctx, u32 start_pc, const jit_rt_cfg *cfg);

typedef struct jit_block_rec {
    u32 pc;
    u32 offset;
} jit_block_rec;

typedef struct ac5_jit_cache_hdr {
    u32 magic;
    u32 version;
    u32 text_lo;
    u32 text_hi;
    u32 ctx_size;
    u32 abi_hash;
    u32 code_bytes;
    u32 block_count;
    u8  elf_sha256[32];
} ac5_jit_cache_hdr;

/* ---- Global JIT State ---- */

static pthread_mutex_t g_jit_lock = PTHREAD_MUTEX_INITIALIZER;

static atomic_int   g_jit_active = 0;
static atomic_uint  g_dispatch_depth = 0;

static u8          *g_arena = NULL;
static size_t       g_arena_cap = 0;
static size_t       g_page_size = 4096u;
static size_t       g_code_used = 0;

static jit_enter_fn g_enter_fn = NULL;
static jit_rt_cfg   g_rt_cfg;

static void       **g_block_tbl = NULL;
static ps2_fn      *g_override_tbl = NULL;
static ps2_fn      *g_hook_tbl = NULL;
static u32          g_text_lo = 0u;
static u32          g_text_hi = 0u;
static u32          g_slot_count = 0u;

static u32         *g_emit_scratch = NULL;

static jit_block_rec *g_records = NULL;
static u32          g_record_count = 0u;
static u32          g_record_cap = 0u;
static u32          g_unsaved_blocks = 0u;
static struct timespec g_last_save_ts = { 0, 0 };
static int          g_cache_hit = 0;

static char         g_cache_path[1200] = "";
static u8           g_elf_sha256[32];

/* ---- Helper Wrappers Exposed Through x22 ---- */

static u8   h_r8(u32 a) { return ps2_r8(a); }
static u16  h_r16(u32 a) { return ps2_r16(a); }
static u32  h_r32(u32 a) { return ps2_r32(a); }
static u64  h_r64(u32 a) { return ps2_r64(a); }
static void h_r128(ps2_reg128 *d, u32 a) { ps2_r128(d, a); }
static void h_w8(u32 a, u8 v) { ps2_w8(a, v); }
static void h_w16(u32 a, u16 v) { ps2_w16(a, v); }
static void h_w32(u32 a, u32 v) { ps2_w32(a, v); }
static void h_w64(u32 a, u64 v) { ps2_w64(a, v); }
static void h_w128(u32 a, const ps2_reg128 *v) { ps2_w128(a, v); }

static u32  h_lwl(u32 a, u32 old) { return ps2_lwl(a, old); }
static u32  h_lwr(u32 a, u32 old) { return ps2_lwr(a, old); }
static void h_swl(u32 a, u32 val) { ps2_swl(a, val); }
static void h_swr(u32 a, u32 val) { ps2_swr(a, val); }
static u64  h_ldl(u32 a, u64 old) { return ps2_ldl(a, old); }
static u64  h_ldr(u32 a, u64 old) { return ps2_ldr(a, old); }
static void h_sdl(u32 a, u64 val) { ps2_sdl(a, val); }
static void h_sdr(u32 a, u64 val) { ps2_sdr(a, val); }

static void h_div_s(ps2_ctx *ctx, int pipe, s32 a, s32 b) {
    ps2_div(&ctx->lo, &ctx->hi, pipe, a, b);
}

static void h_div_u(ps2_ctx *ctx, int pipe, u32 a, u32 b) {
    ps2_divu(&ctx->lo, &ctx->hi, pipe, a, b);
}

static u32 h_fclamp_bits(u32 u) {
    if ((u & 0x7FFFFFFFu) > 0x7F800000u) return PS2_FMAX_U;
    if ((u & 0x7F800000u) == 0x7F800000u) return (u & 0x80000000u) | PS2_FMAX_U;
    if ((u & 0x7F800000u) == 0u) return u & 0x80000000u;
    return u;
}

static u32 h_cvt_w_s(float a) {
    return (u32)ps2_cvt_w_s(a);
}

static void h_vu0_advance(ps2_ctx *ctx, u32 slots) {
    ps2_vu0_advance(ctx, slots);
}

static void h_do_syscall(ps2_ctx *ctx, u32 pc) {
    ctx->pc = pc;
    ps2_syscall(ctx);
}

static void h_do_trap(ps2_ctx *ctx, u32 pc, u32 insn) {
    ctx->pc = pc;
    ps2_trap(ctx, insn);
}

static void h_preempt(ps2_ctx *ctx, u32 pc) {
    (void)ctx;
#if PS2_TRACE_CALLS
    ps2_trace_ring[ps2_trace_pos++ & (PS2_TRACE_RING - 1u)] = pc;
#endif
    ps2_loop_service();
    ps2_preempt();
}

static void h_call_override(ps2_ctx *ctx, u32 slot_idx) {
    u32 pc = g_text_lo + (slot_idx << 2);
    PS2_ENTER(pc);
    if (g_override_tbl && slot_idx < g_slot_count && g_override_tbl[slot_idx]) {
        g_override_tbl[slot_idx](ctx);
    }
}

static void h_call_hook(ps2_ctx *ctx, u32 slot_idx) {
    if (g_hook_tbl && slot_idx < g_slot_count && g_hook_tbl[slot_idx]) {
        g_hook_tbl[slot_idx](ctx);
    }
}

static const ps2_arm64_helpers g_helpers = {
    .r8 = h_r8,
    .r16 = h_r16,
    .r32 = h_r32,
    .r64 = h_r64,
    .r128 = h_r128,
    .w8 = h_w8,
    .w16 = h_w16,
    .w32 = h_w32,
    .w64 = h_w64,
    .w128 = h_w128,
    .lwl = h_lwl,
    .lwr = h_lwr,
    .swl = h_swl,
    .swr = h_swr,
    .ldl = h_ldl,
    .ldr = h_ldr,
    .sdl = h_sdl,
    .sdr = h_sdr,
    .div_s = h_div_s,
    .div_u = h_div_u,
    .fdiv = ps2_fdiv,
    .fsqrt = ps2_fsqrt,
    .frsqrt = ps2_frsqrt,
    .fclamp_bits = h_fclamp_bits,
    .cvt_w_s = h_cvt_w_s,
    .cfc1 = ps2_cfc1,
    .ctc1 = ps2_ctc1,
    .cop0_read = ps2_cop0_read,
    .cop0_write = ps2_cop0_write,
    .eret = ps2_eret,
    .tlb_op = ps2_tlb_op,
    .exec_cop2 = ps2_r5900_exec_cop2,
    .exec_mmi = ps2_r5900_exec_mmi,
    .vu0_advance = h_vu0_advance,
    .do_syscall = h_do_syscall,
    .do_trap = h_do_trap,
    .unimplemented = ps2_unimplemented,
    .preempt = h_preempt,
    .call_override = h_call_override,
    .call_hook = h_call_hook,
};

static u32 compute_abi_hash(void) {
    u32 h = 0x811C9DC5u;
    const u32 vals[] = {
        (u32)sizeof(ps2_ctx),
        (u32)sizeof(ps2_arm64_helpers),
        OFF_R(1),
        OFF_HI_UD(0),
        OFF_LO_UD(0),
        OFF_F(0),
        OFF_ACC,
        OFF_FCC,
        OFF_SA,
        OFF_PC,
        OFF_COP0(12),
        OFF_VU0_VF(0),
        OFF_VU0_CC,
        OFF_VU0_FLAG_PENDING,
        OFF_H(preempt),
        OFF_H(call_override),
        OFF_H(call_hook),
    };
    for (size_t i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
        h ^= vals[i];
        h *= 0x01000193u;
    }
    return h;
}

/* ---- Codegen Register Helpers ---- */

static u32 fetch_word(u32 pc) {
    if (PS2_LIKELY(ps2_ram != NULL && pc < PS2_RAM_SIZE && (pc & 3u) == 0u)) {
        u32 w;
        memcpy(&w, ps2_ram + pc, 4);
        return w;
    }
    return ps2_r32(pc);
}

static void emit_load_gpr64(a64_buf *b, u32 xd, int gpr) {
    if (gpr == 0) a64_mov_reg(b, 1, xd, A64_XZR);
    else a64_ldr_x(b, xd, REG_CTX, OFF_R(gpr));
}

static void emit_load_gpr32(a64_buf *b, u32 wd, int gpr) {
    if (gpr == 0) a64_mov_reg(b, 0, wd, A64_XZR);
    else a64_ldr_w(b, wd, REG_CTX, OFF_R(gpr));
}

static void emit_store_gpr64(a64_buf *b, int gpr, u32 xs) {
    if (gpr != 0) a64_str_x(b, xs, REG_CTX, OFF_R(gpr));
}

static void emit_store_gpr32_sx(a64_buf *b, int gpr, u32 ws) {
    if (gpr != 0) {
        a64_sxtw(b, ws, ws);
        a64_str_x(b, ws, REG_CTX, OFF_R(gpr));
    }
}

static void emit_add_s32(a64_buf *b, u32 wd, u32 wn, s32 simm) {
    if (simm == 0) {
        if (wd != wn) a64_mov_reg(b, 0, wd, wn);
    } else if (simm > 0 && simm <= 4095) {
        a64_add_imm(b, 0, wd, wn, (u32)simm, 0);
    } else if (simm < 0 && -simm <= 4095) {
        a64_sub_imm(b, 0, wd, wn, (u32)(-simm), 0);
    } else {
        a64_mov_imm32(b, A64_X15, (u32)simm);
        a64_add_reg(b, 0, wd, wn, A64_X15);
    }
}

static void emit_add_s64(a64_buf *b, u32 xd, u32 xn, s64 simm) {
    if (simm == 0) {
        if (xd != xn) a64_mov_reg(b, 1, xd, xn);
    } else if (simm > 0 && simm <= 4095) {
        a64_add_imm(b, 1, xd, xn, (u32)simm, 0);
    } else if (simm < 0 && -simm <= 4095) {
        a64_sub_imm(b, 1, xd, xn, (u32)(-simm), 0);
    } else {
        a64_mov_imm64(b, A64_X15, (u64)simm);
        a64_add_reg(b, 1, xd, xn, A64_X15);
    }
}

static void emit_call_helper(a64_buf *b, u32 helper_off) {
    a64_ldr_x(b, A64_X16, REG_HELPERS, helper_off);
    a64_blr(b, A64_X16);
}

static void emit_flush_vu0(a64_buf *b, u32 *ee_slots) {
    u32 s = *ee_slots;
    if (s == 0u) return;
    if (s > 5u) s = 5u;
    *ee_slots = 0u;

    a64_ldr_w(b, A64_X1, REG_CTX, OFF_VU0_FLAG_PENDING);
    u32 skip = a64_cbz(b, 0, A64_X1, 0);
    a64_mov_reg(b, 1, A64_X0, REG_CTX);
    a64_mov_imm32(b, A64_X1, s);
    emit_call_helper(b, OFF_H(vu0_advance));
    a64_patch_cbz(b, skip, b->len);
}

static void emit_eff_addr(a64_buf *b, int rs, s32 simm, u32 wd) {
    emit_load_gpr32(b, wd, rs);
    emit_add_s32(b, wd, wd, simm);
}

/* Check RDRAM fast path: eff < 0x02000000u (w0 holds eff, bits 63..32 are zero). */
static void emit_load_mem(a64_buf *b, int rs, s32 simm, int rt, int size_bytes, int sign_ext,
                          int to_fpr, int to_vf) {
    emit_eff_addr(b, rs, simm, A64_X0);
    if (size_bytes == 16) {
        a64_mov_imm32(b, A64_X1, 15u);
        a64_bic_reg(b, 0, A64_X0, A64_X0, A64_X1);
    }
    a64_lsr_imm(b, 0, A64_X2, A64_X0, 25u);
    u32 br_slow = a64_cbnz(b, 0, A64_X2, 0);

    /* Fast path: ps2_ram[w0] */
    switch (size_bytes) {
    case 1:
        if (sign_ext) a64_ldrsb_x_reg(b, A64_X1, REG_RAM, A64_X0);
        else a64_ldrb_reg(b, A64_X1, REG_RAM, A64_X0);
        emit_store_gpr64(b, rt, A64_X1);
        break;
    case 2:
        if (sign_ext) a64_ldrsh_x_reg(b, A64_X1, REG_RAM, A64_X0);
        else a64_ldrh_reg(b, A64_X1, REG_RAM, A64_X0);
        emit_store_gpr64(b, rt, A64_X1);
        break;
    case 4:
        if (to_fpr) {
            a64_ldr_w_reg(b, A64_X1, REG_RAM, A64_X0);
            a64_str_w(b, A64_X1, REG_CTX, OFF_F(rt));
        } else if (sign_ext) {
            a64_ldrsw_x_reg(b, A64_X1, REG_RAM, A64_X0);
            emit_store_gpr64(b, rt, A64_X1);
        } else {
            a64_ldr_w_reg(b, A64_X1, REG_RAM, A64_X0);
            emit_store_gpr64(b, rt, A64_X1);
        }
        break;
    case 8:
        a64_ldr_x_reg(b, A64_X1, REG_RAM, A64_X0);
        emit_store_gpr64(b, rt, A64_X1);
        break;
    case 16:
        if (to_vf) {
            a64_ldr_q_reg(b, 0, REG_RAM, A64_X0);
            a64_str_q(b, 0, REG_CTX, OFF_VU0_VF(rt));
        } else if (rt != 0) {
            a64_ldr_q_reg(b, 0, REG_RAM, A64_X0);
            a64_str_q(b, 0, REG_CTX, OFF_R(rt));
        }
        break;
    }
    u32 br_done = a64_b(b, 0);

    /* Slow path via helpers */
    a64_patch_cbnz(b, br_slow, b->len);
    switch (size_bytes) {
    case 1:
        emit_call_helper(b, OFF_H(r8));
        if (sign_ext) a64_sbfm(b, 1, A64_X0, A64_X0, 0u, 7u);
        emit_store_gpr64(b, rt, A64_X0);
        break;
    case 2:
        emit_call_helper(b, OFF_H(r16));
        if (sign_ext) a64_sbfm(b, 1, A64_X0, A64_X0, 0u, 15u);
        emit_store_gpr64(b, rt, A64_X0);
        break;
    case 4:
        emit_call_helper(b, OFF_H(r32));
        if (to_fpr) {
            a64_str_w(b, A64_X0, REG_CTX, OFF_F(rt));
        } else {
            if (sign_ext) a64_sxtw(b, A64_X0, A64_X0);
            emit_store_gpr64(b, rt, A64_X0);
        }
        break;
    case 8:
        emit_call_helper(b, OFF_H(r64));
        emit_store_gpr64(b, rt, A64_X0);
        break;
    case 16:
        if (to_vf) {
            a64_mov_reg(b, 0, A64_X1, A64_X0);
            a64_add_imm(b, 1, A64_X0, REG_CTX, OFF_VU0_VF(rt), 0);
            emit_call_helper(b, OFF_H(r128));
        } else if (rt != 0) {
            a64_mov_reg(b, 0, A64_X1, A64_X0);
            a64_add_imm(b, 1, A64_X0, REG_CTX, OFF_R(rt), 0);
            emit_call_helper(b, OFF_H(r128));
        } else {
            /* r128 with dummy stack/temp isn't needed for rt==0 on LQ unless MMIO; match interp: rt!=0 check */
        }
        break;
    }

    a64_patch_b(b, br_done, b->len);
}

static void emit_store_mem(a64_buf *b, int rs, s32 simm, int rt, int size_bytes,
                           int from_fpr, int from_vf) {
    emit_eff_addr(b, rs, simm, A64_X0);
    if (size_bytes == 16) {
        a64_mov_imm32(b, A64_X1, 15u);
        a64_bic_reg(b, 0, A64_X0, A64_X0, A64_X1);
    }
    a64_lsr_imm(b, 0, A64_X2, A64_X0, 25u);
    u32 br_slow = a64_cbnz(b, 0, A64_X2, 0);

    /* Fast path */
    switch (size_bytes) {
    case 1:
        emit_load_gpr32(b, A64_X1, rt);
        a64_strb_reg(b, A64_X1, REG_RAM, A64_X0);
        break;
    case 2:
        emit_load_gpr32(b, A64_X1, rt);
        a64_strh_reg(b, A64_X1, REG_RAM, A64_X0);
        break;
    case 4:
        if (from_fpr) a64_ldr_w(b, A64_X1, REG_CTX, OFF_F(rt));
        else emit_load_gpr32(b, A64_X1, rt);
        a64_str_w_reg(b, A64_X1, REG_RAM, A64_X0);
        break;
    case 8:
        emit_load_gpr64(b, A64_X1, rt);
        a64_str_x_reg(b, A64_X1, REG_RAM, A64_X0);
        break;
    case 16:
        if (from_vf) {
            a64_ldr_q(b, 0, REG_CTX, OFF_VU0_VF(rt));
            a64_str_q_reg(b, 0, REG_RAM, A64_X0);
        } else if (rt == 0) {
            a64_fmov_s_w(b, 0, A64_XZR);
            a64_str_q_reg(b, 0, REG_RAM, A64_X0);
        } else {
            a64_ldr_q(b, 0, REG_CTX, OFF_R(rt));
            a64_str_q_reg(b, 0, REG_RAM, A64_X0);
        }
        break;
    }
    u32 br_done = a64_b(b, 0);

    /* Slow path */
    a64_patch_cbnz(b, br_slow, b->len);
    switch (size_bytes) {
    case 1:
        emit_load_gpr32(b, A64_X1, rt);
        emit_call_helper(b, OFF_H(w8));
        break;
    case 2:
        emit_load_gpr32(b, A64_X1, rt);
        emit_call_helper(b, OFF_H(w16));
        break;
    case 4:
        if (from_fpr) a64_ldr_w(b, A64_X1, REG_CTX, OFF_F(rt));
        else emit_load_gpr32(b, A64_X1, rt);
        emit_call_helper(b, OFF_H(w32));
        break;
    case 8:
        emit_load_gpr64(b, A64_X1, rt);
        emit_call_helper(b, OFF_H(w64));
        break;
    case 16:
        if (from_vf) {
            a64_add_imm(b, 1, A64_X1, REG_CTX, OFF_VU0_VF(rt), 0);
        } else if (rt == 0) {
            /* Store 0 quad via scratch at sp? ps2_zero_q is valid! Actually simpler: emit stack 16 zero or pass ctx->r[0] which is always 0! */
            a64_mov_reg(b, 1, A64_X1, REG_CTX);
        } else {
            a64_add_imm(b, 1, A64_X1, REG_CTX, OFF_R(rt), 0);
        }
        emit_call_helper(b, OFF_H(w128));
        break;
    }

    a64_patch_b(b, br_done, b->len);
}

static void emit_mul_op(a64_buf *b, int rs, int rt, int rd, int pipe, int is_signed, int is_madd) {
    emit_load_gpr32(b, A64_X0, rs);
    emit_load_gpr32(b, A64_X1, rt);
    if (is_signed) a64_smull(b, A64_X2, A64_X0, A64_X1);
    else a64_umull(b, A64_X2, A64_X0, A64_X1);

    if (is_madd) {
        a64_ldr_w(b, A64_X3, REG_CTX, OFF_LO_UD(pipe));
        a64_ldr_w(b, A64_X4, REG_CTX, OFF_HI_UD(pipe));
        a64_lsl_imm(b, 1, A64_X4, A64_X4, 32u);
        a64_orr_reg(b, 1, A64_X3, A64_X3, A64_X4);
        a64_add_reg(b, 1, A64_X2, A64_X2, A64_X3);
    }

    a64_sxtw(b, A64_X3, A64_X2);
    a64_str_x(b, A64_X3, REG_CTX, OFF_LO_UD(pipe));
    a64_asr_imm(b, 1, A64_X4, A64_X2, 32u);
    a64_str_x(b, A64_X4, REG_CTX, OFF_HI_UD(pipe));
    emit_store_gpr64(b, rd, A64_X3);
}

static void emit_fclamp_s0(a64_buf *b) {
    a64_fmov_w_s(b, A64_X0, 0);
    a64_ubfx(b, 0, A64_X1, A64_X0, 23u, 8u);
    a64_cmp_imm(b, 0, A64_X1, 255u);
    u32 br_norm = a64_b_cond(b, A64_NE, 0);
    emit_call_helper(b, OFF_H(fclamp_bits));
    a64_fmov_s_w(b, 0, A64_X0);
    a64_patch_b_cond(b, br_norm, b->len);
}

static void emit_cop1_insn(a64_buf *b, u32 pc, u32 w) {
    int rs = (int)((w >> 21) & 0x1Fu);
    int rt = (int)((w >> 16) & 0x1Fu);
    int rd = (int)((w >> 11) & 0x1Fu);
    int sa = (int)((w >> 6)  & 0x1Fu);
    u32 funct = w & 0x3Fu;
    int fs = rd, ft = rt, fd = sa;

    switch (rs) {
    case 0x00: /* MFC1 */
        a64_ldr_w(b, A64_X0, REG_CTX, OFF_F(fs));
        emit_store_gpr32_sx(b, rt, A64_X0);
        return;
    case 0x02: /* CFC1 */
        a64_mov_reg(b, 1, A64_X0, REG_CTX);
        a64_mov_imm32(b, A64_X1, (u32)fs);
        emit_call_helper(b, OFF_H(cfc1));
        emit_store_gpr32_sx(b, rt, A64_X0);
        return;
    case 0x04: /* MTC1 */
        emit_load_gpr32(b, A64_X0, rt);
        a64_str_w(b, A64_X0, REG_CTX, OFF_F(fs));
        return;
    case 0x06: /* CTC1 */
        a64_mov_reg(b, 1, A64_X0, REG_CTX);
        a64_mov_imm32(b, A64_X1, (u32)fs);
        emit_load_gpr32(b, A64_X2, rt);
        emit_call_helper(b, OFF_H(ctc1));
        return;
    case 0x10: /* S */
        switch (funct) {
        case 0x00: /* ADD.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fadd_s(b, 0, 0, 1);
            emit_fclamp_s0(b);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x01: /* SUB.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fsub_s(b, 0, 0, 1);
            emit_fclamp_s0(b);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x02: /* MUL.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fmul_s(b, 0, 0, 1);
            emit_fclamp_s0(b);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x03: /* DIV.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            emit_call_helper(b, OFF_H(fdiv));
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x04: /* SQRT.S (uses ft) */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(ft));
            emit_call_helper(b, OFF_H(fsqrt));
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x05: /* ABS.S */
            a64_ldr_w(b, A64_X0, REG_CTX, OFF_F(fs));
            a64_mov_imm32(b, A64_X1, 0x7FFFFFFFu);
            a64_and_reg(b, 0, A64_X0, A64_X0, A64_X1);
            a64_str_w(b, A64_X0, REG_CTX, OFF_F(fd));
            return;
        case 0x06: /* MOV.S */
            a64_ldr_w(b, A64_X0, REG_CTX, OFF_F(fs));
            a64_str_w(b, A64_X0, REG_CTX, OFF_F(fd));
            return;
        case 0x07: /* NEG.S */
            a64_ldr_w(b, A64_X0, REG_CTX, OFF_F(fs));
            a64_mov_imm32(b, A64_X1, 0x80000000u);
            a64_eor_reg(b, 0, A64_X0, A64_X0, A64_X1);
            a64_str_w(b, A64_X0, REG_CTX, OFF_F(fd));
            return;
        case 0x16: /* RSQRT.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            emit_call_helper(b, OFF_H(frsqrt));
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x18: /* ADDA.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fadd_s(b, 0, 0, 1);
            emit_fclamp_s0(b);
            a64_str_s(b, 0, REG_CTX, OFF_ACC);
            return;
        case 0x19: /* SUBA.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fsub_s(b, 0, 0, 1);
            emit_fclamp_s0(b);
            a64_str_s(b, 0, REG_CTX, OFF_ACC);
            return;
        case 0x1A: /* MULA.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fmul_s(b, 0, 0, 1);
            emit_fclamp_s0(b);
            a64_str_s(b, 0, REG_CTX, OFF_ACC);
            return;
        case 0x1C: /* MADD.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fmul_s(b, 0, 0, 1);
            emit_fclamp_s0(b);
            a64_ldr_s(b, 1, REG_CTX, OFF_ACC);
            a64_fadd_s(b, 0, 1, 0);
            emit_fclamp_s0(b);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x1D: /* MSUB.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fmul_s(b, 0, 0, 1);
            emit_fclamp_s0(b);
            a64_ldr_s(b, 1, REG_CTX, OFF_ACC);
            a64_fsub_s(b, 0, 1, 0);
            emit_fclamp_s0(b);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x1E: /* MADDA.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fmul_s(b, 0, 0, 1);
            emit_fclamp_s0(b);
            a64_ldr_s(b, 1, REG_CTX, OFF_ACC);
            a64_fadd_s(b, 0, 1, 0);
            emit_fclamp_s0(b);
            a64_str_s(b, 0, REG_CTX, OFF_ACC);
            return;
        case 0x1F: /* MSUBA.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fmul_s(b, 0, 0, 1);
            emit_fclamp_s0(b);
            a64_ldr_s(b, 1, REG_CTX, OFF_ACC);
            a64_fsub_s(b, 0, 1, 0);
            emit_fclamp_s0(b);
            a64_str_s(b, 0, REG_CTX, OFF_ACC);
            return;
        case 0x24: { /* CVT.W.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_fmov_w_s(b, A64_X0, 0);
            a64_ubfx(b, 0, A64_X1, A64_X0, 23u, 8u);
            a64_cmp_imm(b, 0, A64_X1, 255u);
            u32 br_slow = a64_b_cond(b, A64_EQ, 0);
            a64_fcvtzs_w_s(b, A64_X0, 0);
            u32 br_done = a64_b(b, 0);
            a64_patch_b_cond(b, br_slow, b->len);
            emit_call_helper(b, OFF_H(cvt_w_s));
            a64_patch_b(b, br_done, b->len);
            a64_str_w(b, A64_X0, REG_CTX, OFF_F(fd));
            return;
        }
        case 0x28: /* MAX.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fcmp_s(b, 0, 1);
            a64_fcsel_s(b, 0, 0, 1, A64_GT);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x29: /* MIN.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fcmp_s(b, 0, 1);
            a64_fcsel_s(b, 0, 0, 1, A64_MI);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x30: /* C.F.S */
            a64_str_w(b, A64_XZR, REG_CTX, OFF_FCC);
            return;
        case 0x32: /* C.EQ.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fcmp_s(b, 0, 1);
            a64_cset(b, 0, A64_X0, A64_EQ);
            a64_str_w(b, A64_X0, REG_CTX, OFF_FCC);
            return;
        case 0x34: /* C.LT.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fcmp_s(b, 0, 1);
            a64_cset(b, 0, A64_X0, A64_MI);
            a64_str_w(b, A64_X0, REG_CTX, OFF_FCC);
            return;
        case 0x36: /* C.LE.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fcmp_s(b, 0, 1);
            a64_cset(b, 0, A64_X0, A64_LS);
            a64_str_w(b, A64_X0, REG_CTX, OFF_FCC);
            return;
        default:
            break;
        }
        break;
    case 0x14: /* W */
        if (funct == 0x20u) { /* CVT.S.W */
            a64_ldr_w(b, A64_X0, REG_CTX, OFF_F(fs));
            a64_scvtf_s_w(b, 0, A64_X0);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        }
        break;
    default:
        break;
    }

    a64_mov_reg(b, 1, A64_X0, REG_CTX);
    a64_mov_imm32(b, A64_X1, pc);
    a64_mov_imm32(b, A64_X2, w);
    emit_call_helper(b, OFF_H(unimplemented));
}

static void emit_cop2_insn(a64_buf *b, u32 pc, u32 w) {
    int rs = (int)((w >> 21) & 0x1Fu);
    int rt = (int)((w >> 16) & 0x1Fu);
    int rd = (int)((w >> 11) & 0x1Fu);
    u32 funct = w & 0x3Fu;

    if (rs == 0x01) { /* QMFC2 */
        if (rt != 0) {
            a64_ldr_q(b, 0, REG_CTX, OFF_VU0_VF(rd));
            a64_str_q(b, 0, REG_CTX, OFF_R(rt));
        }
        return;
    }
    if (rs == 0x05) { /* QMTC2 */
        if (rt == 0) a64_fmov_s_w(b, 0, A64_XZR);
        else a64_ldr_q(b, 0, REG_CTX, OFF_R(rt));
        a64_str_q(b, 0, REG_CTX, OFF_VU0_VF(rd));
        return;
    }
    if ((rs & 0x10) && ((funct & 0x3Cu) == 0x3Cu)) {
        u32 sub = (w & 0x3u) | ((w >> 4) & 0x7Cu);
        if (sub == 0x2Fu || sub == 0x3Bu) return; /* VNOP / VWAITQ */
    }

    a64_mov_reg(b, 1, A64_X0, REG_CTX);
    a64_mov_imm32(b, A64_X1, pc);
    a64_mov_imm32(b, A64_X2, w);
    emit_call_helper(b, OFF_H(exec_cop2));
}

static void emit_single_insn(a64_buf *b, u32 pc, u32 w, u32 *ee_slots) {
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
        emit_flush_vu0(b, ee_slots);
    }
    (*ee_slots)++;

    switch (op) {
    case 0x00u: /* SPECIAL */
        switch (funct) {
        case 0x00u: /* SLL */
            emit_load_gpr32(b, A64_X0, rt);
            a64_lsl_imm(b, 0, A64_X0, A64_X0, (u32)sa);
            emit_store_gpr32_sx(b, rd, A64_X0);
            return;
        case 0x02u: /* SRL */
            emit_load_gpr32(b, A64_X0, rt);
            a64_lsr_imm(b, 0, A64_X0, A64_X0, (u32)sa);
            emit_store_gpr32_sx(b, rd, A64_X0);
            return;
        case 0x03u: /* SRA */
            emit_load_gpr32(b, A64_X0, rt);
            a64_asr_imm(b, 0, A64_X0, A64_X0, (u32)sa);
            emit_store_gpr32_sx(b, rd, A64_X0);
            return;
        case 0x04u: /* SLLV */
            emit_load_gpr32(b, A64_X0, rt);
            emit_load_gpr32(b, A64_X1, rs);
            a64_lslv(b, 0, A64_X0, A64_X0, A64_X1);
            emit_store_gpr32_sx(b, rd, A64_X0);
            return;
        case 0x06u: /* SRLV */
            emit_load_gpr32(b, A64_X0, rt);
            emit_load_gpr32(b, A64_X1, rs);
            a64_lsrv(b, 0, A64_X0, A64_X0, A64_X1);
            emit_store_gpr32_sx(b, rd, A64_X0);
            return;
        case 0x07u: /* SRAV */
            emit_load_gpr32(b, A64_X0, rt);
            emit_load_gpr32(b, A64_X1, rs);
            a64_asrv(b, 0, A64_X0, A64_X0, A64_X1);
            emit_store_gpr32_sx(b, rd, A64_X0);
            return;
        case 0x0Au: /* MOVZ */
            if (rd != 0) {
                emit_load_gpr64(b, A64_X0, rt);
                u32 skip = a64_cbnz(b, 1, A64_X0, 0);
                emit_load_gpr64(b, A64_X1, rs);
                emit_store_gpr64(b, rd, A64_X1);
                a64_patch_cbnz(b, skip, b->len);
            }
            return;
        case 0x0Bu: /* MOVN */
            if (rd != 0) {
                emit_load_gpr64(b, A64_X0, rt);
                u32 skip = a64_cbz(b, 1, A64_X0, 0);
                emit_load_gpr64(b, A64_X1, rs);
                emit_store_gpr64(b, rd, A64_X1);
                a64_patch_cbz(b, skip, b->len);
            }
            return;
        case 0x0Cu: /* SYSCALL */
            a64_mov_reg(b, 1, A64_X0, REG_CTX);
            a64_mov_imm32(b, A64_X1, pc);
            emit_call_helper(b, OFF_H(do_syscall));
            return;
        case 0x0Du: /* BREAK */
            a64_mov_reg(b, 1, A64_X0, REG_CTX);
            a64_mov_imm32(b, A64_X1, pc);
            a64_mov_imm32(b, A64_X2, w);
            emit_call_helper(b, OFF_H(do_trap));
            return;
        case 0x0Fu: /* SYNC */
            return;
        case 0x10u: /* MFHI */
            if (rd != 0) {
                a64_ldr_x(b, A64_X0, REG_CTX, OFF_HI_UD(0));
                emit_store_gpr64(b, rd, A64_X0);
            }
            return;
        case 0x11u: /* MTHI */
            emit_load_gpr64(b, A64_X0, rs);
            a64_str_x(b, A64_X0, REG_CTX, OFF_HI_UD(0));
            return;
        case 0x12u: /* MFLO */
            if (rd != 0) {
                a64_ldr_x(b, A64_X0, REG_CTX, OFF_LO_UD(0));
                emit_store_gpr64(b, rd, A64_X0);
            }
            return;
        case 0x13u: /* MTLO */
            emit_load_gpr64(b, A64_X0, rs);
            a64_str_x(b, A64_X0, REG_CTX, OFF_LO_UD(0));
            return;
        case 0x14u: /* DSLLV */
            emit_load_gpr64(b, A64_X0, rt);
            emit_load_gpr32(b, A64_X1, rs);
            a64_lslv(b, 1, A64_X0, A64_X0, A64_X1);
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x16u: /* DSRLV */
            emit_load_gpr64(b, A64_X0, rt);
            emit_load_gpr32(b, A64_X1, rs);
            a64_lsrv(b, 1, A64_X0, A64_X0, A64_X1);
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x17u: /* DSRAV */
            emit_load_gpr64(b, A64_X0, rt);
            emit_load_gpr32(b, A64_X1, rs);
            a64_asrv(b, 1, A64_X0, A64_X0, A64_X1);
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x18u: emit_mul_op(b, rs, rt, rd, 0, 1, 0); return; /* MULT */
        case 0x19u: emit_mul_op(b, rs, rt, rd, 0, 0, 0); return; /* MULTU */
        case 0x1Au: /* DIV */
            a64_mov_reg(b, 1, A64_X0, REG_CTX);
            a64_mov_imm32(b, A64_X1, 0u);
            emit_load_gpr32(b, A64_X2, rs);
            emit_load_gpr32(b, A64_X3, rt);
            emit_call_helper(b, OFF_H(div_s));
            return;
        case 0x1Bu: /* DIVU */
            a64_mov_reg(b, 1, A64_X0, REG_CTX);
            a64_mov_imm32(b, A64_X1, 0u);
            emit_load_gpr32(b, A64_X2, rs);
            emit_load_gpr32(b, A64_X3, rt);
            emit_call_helper(b, OFF_H(div_u));
            return;
        case 0x20u: case 0x21u: /* ADD / ADDU */
            emit_load_gpr32(b, A64_X0, rs);
            emit_load_gpr32(b, A64_X1, rt);
            a64_add_reg(b, 0, A64_X0, A64_X0, A64_X1);
            emit_store_gpr32_sx(b, rd, A64_X0);
            return;
        case 0x22u: case 0x23u: /* SUB / SUBU */
            emit_load_gpr32(b, A64_X0, rs);
            emit_load_gpr32(b, A64_X1, rt);
            a64_sub_reg(b, 0, A64_X0, A64_X0, A64_X1);
            emit_store_gpr32_sx(b, rd, A64_X0);
            return;
        case 0x24u: /* AND */
            emit_load_gpr64(b, A64_X0, rs);
            emit_load_gpr64(b, A64_X1, rt);
            a64_and_reg(b, 1, A64_X0, A64_X0, A64_X1);
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x25u: /* OR */
            emit_load_gpr64(b, A64_X0, rs);
            emit_load_gpr64(b, A64_X1, rt);
            a64_orr_reg(b, 1, A64_X0, A64_X0, A64_X1);
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x26u: /* XOR */
            emit_load_gpr64(b, A64_X0, rs);
            emit_load_gpr64(b, A64_X1, rt);
            a64_eor_reg(b, 1, A64_X0, A64_X0, A64_X1);
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x27u: /* NOR */
            emit_load_gpr64(b, A64_X0, rs);
            emit_load_gpr64(b, A64_X1, rt);
            a64_orr_reg(b, 1, A64_X0, A64_X0, A64_X1);
            a64_mvn_reg(b, 1, A64_X0, A64_X0);
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x28u: /* MFSA */
            if (rd != 0) {
                a64_ldr_w(b, A64_X0, REG_CTX, OFF_SA);
                emit_store_gpr64(b, rd, A64_X0);
            }
            return;
        case 0x29u: /* MTSA */
            emit_load_gpr32(b, A64_X0, rs);
            a64_str_w(b, A64_X0, REG_CTX, OFF_SA);
            return;
        case 0x2Au: /* SLT */
            emit_load_gpr64(b, A64_X0, rs);
            emit_load_gpr64(b, A64_X1, rt);
            a64_cmp_reg(b, 1, A64_X0, A64_X1);
            a64_cset(b, 1, A64_X0, A64_LT);
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x2Bu: /* SLTU */
            emit_load_gpr64(b, A64_X0, rs);
            emit_load_gpr64(b, A64_X1, rt);
            a64_cmp_reg(b, 1, A64_X0, A64_X1);
            a64_cset(b, 1, A64_X0, A64_LO);
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x2Cu: case 0x2Du: /* DADD / DADDU */
            emit_load_gpr64(b, A64_X0, rs);
            emit_load_gpr64(b, A64_X1, rt);
            a64_add_reg(b, 1, A64_X0, A64_X0, A64_X1);
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x2Eu: case 0x2Fu: /* DSUB / DSUBU */
            emit_load_gpr64(b, A64_X0, rs);
            emit_load_gpr64(b, A64_X1, rt);
            a64_sub_reg(b, 1, A64_X0, A64_X0, A64_X1);
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x30u: case 0x31u: case 0x32u: case 0x33u: case 0x34u: case 0x36u: {
            u32 cond = A64_EQ;
            switch (funct) {
            case 0x30u: cond = A64_GE; break;
            case 0x31u: cond = A64_HS; break;
            case 0x32u: cond = A64_LT; break;
            case 0x33u: cond = A64_LO; break;
            case 0x34u: cond = A64_EQ; break;
            case 0x36u: cond = A64_NE; break;
            }
            emit_load_gpr64(b, A64_X0, rs);
            emit_load_gpr64(b, A64_X1, rt);
            a64_cmp_reg(b, 1, A64_X0, A64_X1);
            u32 skip = a64_b_cond(b, cond ^ 1u, 0);
            a64_mov_reg(b, 1, A64_X0, REG_CTX);
            a64_mov_imm32(b, A64_X1, pc);
            a64_mov_imm32(b, A64_X2, w);
            emit_call_helper(b, OFF_H(do_trap));
            a64_patch_b_cond(b, skip, b->len);
            return;
        }
        case 0x38u: /* DSLL */
            emit_load_gpr64(b, A64_X0, rt);
            a64_lsl_imm(b, 1, A64_X0, A64_X0, (u32)sa);
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x3Au: /* DSRL */
            emit_load_gpr64(b, A64_X0, rt);
            a64_lsr_imm(b, 1, A64_X0, A64_X0, (u32)sa);
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x3Bu: /* DSRA */
            emit_load_gpr64(b, A64_X0, rt);
            a64_asr_imm(b, 1, A64_X0, A64_X0, (u32)sa);
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x3Cu: /* DSLL32 */
            emit_load_gpr64(b, A64_X0, rt);
            a64_lsl_imm(b, 1, A64_X0, A64_X0, (u32)(sa + 32));
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x3Eu: /* DSRL32 */
            emit_load_gpr64(b, A64_X0, rt);
            a64_lsr_imm(b, 1, A64_X0, A64_X0, (u32)(sa + 32));
            emit_store_gpr64(b, rd, A64_X0);
            return;
        case 0x3Fu: /* DSRA32 */
            emit_load_gpr64(b, A64_X0, rt);
            a64_asr_imm(b, 1, A64_X0, A64_X0, (u32)(sa + 32));
            emit_store_gpr64(b, rd, A64_X0);
            return;
        default:
            break;
        }
        break;
    case 0x01u: /* REGIMM non-branch */
        if (rt == 0x18u) { /* MTSAB */
            emit_load_gpr32(b, A64_X0, rs);
            a64_mov_imm32(b, A64_X1, 0xFu);
            a64_and_reg(b, 0, A64_X0, A64_X0, A64_X1);
            a64_mov_imm32(b, A64_X1, imm & 0xFu);
            a64_eor_reg(b, 0, A64_X0, A64_X0, A64_X1);
            a64_lsl_imm(b, 0, A64_X0, A64_X0, 3u);
            a64_str_w(b, A64_X0, REG_CTX, OFF_SA);
            return;
        }
        if (rt == 0x19u) { /* MTSAH */
            emit_load_gpr32(b, A64_X0, rs);
            a64_mov_imm32(b, A64_X1, 0x7u);
            a64_and_reg(b, 0, A64_X0, A64_X0, A64_X1);
            a64_mov_imm32(b, A64_X1, imm & 0x7u);
            a64_eor_reg(b, 0, A64_X0, A64_X0, A64_X1);
            a64_lsl_imm(b, 0, A64_X0, A64_X0, 4u);
            a64_str_w(b, A64_X0, REG_CTX, OFF_SA);
            return;
        }
        if (rt >= 0x08 && rt <= 0x0E) {
            u32 cond = A64_EQ;
            switch (rt) {
            case 0x08: cond = A64_GE; break;
            case 0x09: cond = A64_HS; break;
            case 0x0A: cond = A64_LT; break;
            case 0x0B: cond = A64_LO; break;
            case 0x0C: cond = A64_EQ; break;
            case 0x0E: cond = A64_NE; break;
            default: break;
            }
            if (rt != 0x0D) {
                emit_load_gpr64(b, A64_X0, rs);
                a64_mov_imm64(b, A64_X1, (u64)(s64)simm);
                a64_cmp_reg(b, 1, A64_X0, A64_X1);
                u32 skip = a64_b_cond(b, cond ^ 1u, 0);
                a64_mov_reg(b, 1, A64_X0, REG_CTX);
                a64_mov_imm32(b, A64_X1, pc);
                a64_mov_imm32(b, A64_X2, w);
                emit_call_helper(b, OFF_H(do_trap));
                a64_patch_b_cond(b, skip, b->len);
                return;
            }
        }
        break;
    case 0x08u: case 0x09u: /* ADDI / ADDIU */
        emit_load_gpr32(b, A64_X0, rs);
        emit_add_s32(b, A64_X0, A64_X0, simm);
        emit_store_gpr32_sx(b, rt, A64_X0);
        return;
    case 0x0Au: /* SLTI */
        emit_load_gpr64(b, A64_X0, rs);
        a64_mov_imm64(b, A64_X1, (u64)(s64)simm);
        a64_cmp_reg(b, 1, A64_X0, A64_X1);
        a64_cset(b, 1, A64_X0, A64_LT);
        emit_store_gpr64(b, rt, A64_X0);
        return;
    case 0x0Bu: /* SLTIU */
        emit_load_gpr64(b, A64_X0, rs);
        a64_mov_imm64(b, A64_X1, (u64)(s64)simm);
        a64_cmp_reg(b, 1, A64_X0, A64_X1);
        a64_cset(b, 1, A64_X0, A64_LO);
        emit_store_gpr64(b, rt, A64_X0);
        return;
    case 0x0Cu: /* ANDI */
        emit_load_gpr64(b, A64_X0, rs);
        a64_mov_imm32(b, A64_X1, imm);
        a64_and_reg(b, 1, A64_X0, A64_X0, A64_X1);
        emit_store_gpr64(b, rt, A64_X0);
        return;
    case 0x0Du: /* ORI */
        emit_load_gpr64(b, A64_X0, rs);
        a64_mov_imm32(b, A64_X1, imm);
        a64_orr_reg(b, 1, A64_X0, A64_X0, A64_X1);
        emit_store_gpr64(b, rt, A64_X0);
        return;
    case 0x0Eu: /* XORI */
        emit_load_gpr64(b, A64_X0, rs);
        a64_mov_imm32(b, A64_X1, imm);
        a64_eor_reg(b, 1, A64_X0, A64_X0, A64_X1);
        emit_store_gpr64(b, rt, A64_X0);
        return;
    case 0x0Fu: /* LUI */
        a64_mov_imm32(b, A64_X0, imm << 16);
        emit_store_gpr32_sx(b, rt, A64_X0);
        return;
    case 0x10u: /* COP0 */
        if (rs == 0x00) {
            a64_mov_reg(b, 1, A64_X0, REG_CTX);
            a64_mov_imm32(b, A64_X1, (u32)rd);
            emit_call_helper(b, OFF_H(cop0_read));
            emit_store_gpr32_sx(b, rt, A64_X0);
            return;
        }
        if (rs == 0x04) {
            a64_mov_reg(b, 1, A64_X0, REG_CTX);
            a64_mov_imm32(b, A64_X1, (u32)rd);
            emit_load_gpr32(b, A64_X2, rt);
            emit_call_helper(b, OFF_H(cop0_write));
            return;
        }
        if (rs & 0x10) {
            if (funct == 0x01u || funct == 0x02u || funct == 0x06u || funct == 0x08u) {
                int op_tlb = (funct == 0x01u) ? 0 : (funct == 0x02u) ? 1 : (funct == 0x06u) ? 2 : 3;
                a64_mov_reg(b, 1, A64_X0, REG_CTX);
                a64_mov_imm32(b, A64_X1, (u32)op_tlb);
                emit_call_helper(b, OFF_H(tlb_op));
                return;
            }
            if (funct == 0x18u) {
                a64_mov_reg(b, 1, A64_X0, REG_CTX);
                emit_call_helper(b, OFF_H(eret));
                return;
            }
            if (funct == 0x38u) { /* EI */
                a64_ldr_w(b, A64_X0, REG_CTX, OFF_COP0(12));
                a64_mov_imm32(b, A64_X1, 0x10000u);
                a64_orr_reg(b, 0, A64_X0, A64_X0, A64_X1);
                a64_str_w(b, A64_X0, REG_CTX, OFF_COP0(12));
                return;
            }
            if (funct == 0x39u) { /* DI */
                a64_ldr_w(b, A64_X0, REG_CTX, OFF_COP0(12));
                a64_mov_imm32(b, A64_X1, 0x10000u);
                a64_bic_reg(b, 0, A64_X0, A64_X0, A64_X1);
                a64_str_w(b, A64_X0, REG_CTX, OFF_COP0(12));
                return;
            }
        }
        break;
    case 0x11u: emit_cop1_insn(b, pc, w); return;
    case 0x12u: emit_cop2_insn(b, pc, w); return;
    case 0x18u: case 0x19u: /* DADDI / DADDIU */
        emit_load_gpr64(b, A64_X0, rs);
        emit_add_s64(b, A64_X0, A64_X0, (s64)simm);
        emit_store_gpr64(b, rt, A64_X0);
        return;
    case 0x1Au: /* LDL */
        if (rt != 0) {
            emit_eff_addr(b, rs, simm, A64_X0);
            emit_load_gpr64(b, A64_X1, rt);
            emit_call_helper(b, OFF_H(ldl));
            emit_store_gpr64(b, rt, A64_X0);
        }
        return;
    case 0x1Bu: /* LDR */
        if (rt != 0) {
            emit_eff_addr(b, rs, simm, A64_X0);
            emit_load_gpr64(b, A64_X1, rt);
            emit_call_helper(b, OFF_H(ldr));
            emit_store_gpr64(b, rt, A64_X0);
        }
        return;
    case 0x1Cu: /* MMI */
        if (funct == 0x00u || funct == 0x01u) {
            emit_mul_op(b, rs, rt, rd, 0, funct == 0x00u, 1); /* MADD / MADDU */
            return;
        }
        if (funct == 0x10u) { if (rd != 0) { a64_ldr_x(b, A64_X0, REG_CTX, OFF_HI_UD(1)); emit_store_gpr64(b, rd, A64_X0); } return; }
        if (funct == 0x11u) { emit_load_gpr64(b, A64_X0, rs); a64_str_x(b, A64_X0, REG_CTX, OFF_HI_UD(1)); return; }
        if (funct == 0x12u) { if (rd != 0) { a64_ldr_x(b, A64_X0, REG_CTX, OFF_LO_UD(1)); emit_store_gpr64(b, rd, A64_X0); } return; }
        if (funct == 0x13u) { emit_load_gpr64(b, A64_X0, rs); a64_str_x(b, A64_X0, REG_CTX, OFF_LO_UD(1)); return; }
        if (funct == 0x18u || funct == 0x19u) {
            emit_mul_op(b, rs, rt, rd, 1, funct == 0x18u, 0); /* MULT1 / MULTU1 */
            return;
        }
        if (funct == 0x20u || funct == 0x21u) {
            emit_mul_op(b, rs, rt, rd, 1, funct == 0x20u, 1); /* MADD1 / MADDU1 */
            return;
        }
        a64_mov_reg(b, 1, A64_X0, REG_CTX);
        a64_mov_imm32(b, A64_X1, pc);
        a64_mov_imm32(b, A64_X2, w);
        emit_call_helper(b, OFF_H(exec_mmi));
        return;
    case 0x1Eu: emit_load_mem(b, rs, simm, rt, 16, 0, 0, 0); return; /* LQ */
    case 0x1Fu: emit_store_mem(b, rs, simm, rt, 16, 0, 0); return;   /* SQ */
    case 0x20u: emit_load_mem(b, rs, simm, rt, 1, 1, 0, 0); return;  /* LB */
    case 0x21u: emit_load_mem(b, rs, simm, rt, 2, 1, 0, 0); return;  /* LH */
    case 0x22u: /* LWL */
        if (rt != 0) {
            emit_eff_addr(b, rs, simm, A64_X0);
            emit_load_gpr32(b, A64_X1, rt);
            emit_call_helper(b, OFF_H(lwl));
            emit_store_gpr32_sx(b, rt, A64_X0);
        }
        return;
    case 0x23u: emit_load_mem(b, rs, simm, rt, 4, 1, 0, 0); return;  /* LW */
    case 0x24u: emit_load_mem(b, rs, simm, rt, 1, 0, 0, 0); return;  /* LBU */
    case 0x25u: emit_load_mem(b, rs, simm, rt, 2, 0, 0, 0); return;  /* LHU */
    case 0x26u: /* LWR */
        if (rt != 0) {
            emit_eff_addr(b, rs, simm, A64_X0);
            emit_load_gpr32(b, A64_X1, rt);
            emit_call_helper(b, OFF_H(lwr));
            emit_store_gpr32_sx(b, rt, A64_X0);
        }
        return;
    case 0x27u: emit_load_mem(b, rs, simm, rt, 4, 0, 0, 0); return;  /* LWU */
    case 0x28u: emit_store_mem(b, rs, simm, rt, 1, 0, 0); return;    /* SB */
    case 0x29u: emit_store_mem(b, rs, simm, rt, 2, 0, 0); return;    /* SH */
    case 0x2Au: /* SWL */
        emit_eff_addr(b, rs, simm, A64_X0);
        emit_load_gpr32(b, A64_X1, rt);
        emit_call_helper(b, OFF_H(swl));
        return;
    case 0x2Bu: emit_store_mem(b, rs, simm, rt, 4, 0, 0); return;    /* SW */
    case 0x2Cu: /* SDL */
        emit_eff_addr(b, rs, simm, A64_X0);
        emit_load_gpr64(b, A64_X1, rt);
        emit_call_helper(b, OFF_H(sdl));
        return;
    case 0x2Du: /* SDR */
        emit_eff_addr(b, rs, simm, A64_X0);
        emit_load_gpr64(b, A64_X1, rt);
        emit_call_helper(b, OFF_H(sdr));
        return;
    case 0x2Eu: /* SWR */
        emit_eff_addr(b, rs, simm, A64_X0);
        emit_load_gpr32(b, A64_X1, rt);
        emit_call_helper(b, OFF_H(swr));
        return;
    case 0x2Fu: return; /* CACHE */
    case 0x31u: emit_load_mem(b, rs, simm, rt, 4, 0, 1, 0); return;  /* LWC1 */
    case 0x33u: return; /* PREF */
    case 0x36u: emit_load_mem(b, rs, simm, rt, 16, 0, 0, 1); return; /* LQC2 */
    case 0x37u: emit_load_mem(b, rs, simm, rt, 8, 0, 0, 0); return;  /* LD */
    case 0x39u: emit_store_mem(b, rs, simm, rt, 4, 1, 0); return;    /* SWC1 */
    case 0x3Eu: emit_store_mem(b, rs, simm, rt, 16, 0, 1); return;   /* SQC2 */
    case 0x3Fu: emit_store_mem(b, rs, simm, rt, 8, 0, 0); return;    /* SD */
    default:
        break;
    }

    a64_mov_reg(b, 1, A64_X0, REG_CTX);
    a64_mov_imm32(b, A64_X1, pc);
    a64_mov_imm32(b, A64_X2, w);
    emit_call_helper(b, OFF_H(unimplemented));
}

/* ---- Control-Transfer Classification & Emission ---- */

enum {
    BR_NONE = 0,
    BR_STATIC_JUMP,
    BR_REG_JUMP,
    BR_EQ,
    BR_NE,
    BR_LEZ,
    BR_GTZ,
    BR_LTZ,
    BR_GEZ,
    BR_BC0,
    BR_BC1,
    BR_BC2
};

typedef struct ctrl_info {
    int kind;
    int rs, rt, rd;
    int is_likely;
    int writes_ra;
    int is_jr;
    int static_taken;
    int invert_cond;
    u32 target;
} ctrl_info;

static int classify_ctrl(u32 pc, u32 w, ctrl_info *ci) {
    u32 op = (w >> 26) & 0x3Fu;
    int rs = (int)((w >> 21) & 0x1Fu);
    int rt = (int)((w >> 16) & 0x1Fu);
    int rd = (int)((w >> 11) & 0x1Fu);
    u32 funct = w & 0x3Fu;
    s32 simm = (s32)(s16)(u16)(w & 0xFFFFu);
    u32 btarget = pc + 4u + ((u32)simm << 2);

    memset(ci, 0, sizeof *ci);
    ci->rs = rs;
    ci->rt = rt;
    ci->rd = rd;

    if (op == 0x00u && funct == 0x08u) { /* JR */
        ci->kind = BR_REG_JUMP;
        ci->is_jr = 1;
        return 1;
    }
    if (op == 0x00u && funct == 0x09u) { /* JALR */
        ci->kind = BR_REG_JUMP;
        return 1;
    }
    if (op == 0x02u) { /* J */
        ci->kind = BR_STATIC_JUMP;
        ci->target = ((pc + 4u) & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2);
        return 1;
    }
    if (op == 0x03u) { /* JAL */
        ci->kind = BR_STATIC_JUMP;
        ci->writes_ra = 1;
        ci->target = ((pc + 4u) & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2);
        return 1;
    }

    ci->target = btarget;
    switch (op) {
    case 0x04u: ci->kind = BR_EQ; return 1;
    case 0x05u: ci->kind = BR_NE; return 1;
    case 0x06u: ci->kind = BR_LEZ; return 1;
    case 0x07u: ci->kind = BR_GTZ; return 1;
    case 0x14u: ci->kind = BR_EQ;  ci->is_likely = 1; return 1;
    case 0x15u: ci->kind = BR_NE;  ci->is_likely = 1; return 1;
    case 0x16u: ci->kind = BR_LEZ; ci->is_likely = 1; return 1;
    case 0x17u: ci->kind = BR_GTZ; ci->is_likely = 1; return 1;
    case 0x01u:
        switch (rt) {
        case 0x00u: ci->kind = BR_LTZ; return 1;
        case 0x01u: ci->kind = BR_GEZ; return 1;
        case 0x02u: ci->kind = BR_LTZ; ci->is_likely = 1; return 1;
        case 0x03u: ci->kind = BR_GEZ; ci->is_likely = 1; return 1;
        case 0x10u: ci->kind = BR_LTZ; ci->writes_ra = 1; return 1;
        case 0x11u: ci->kind = BR_GEZ; ci->writes_ra = 1; return 1;
        case 0x12u: ci->kind = BR_LTZ; ci->is_likely = 1; ci->writes_ra = 1; return 1;
        case 0x13u: ci->kind = BR_GEZ; ci->is_likely = 1; ci->writes_ra = 1; return 1;
        default: return 0;
        }
    case 0x10u: /* BC0* */
        if (rs == 0x08) {
            ci->kind = BR_BC0;
            ci->is_likely = (rt & 2) ? 1 : 0;
            ci->static_taken = (rt & 1) ? 1 : 0;
            return 1;
        }
        return 0;
    case 0x11u: /* BC1* */
        if (rs == 0x08) {
            ci->kind = BR_BC1;
            ci->is_likely = (rt & 2) ? 1 : 0;
            ci->invert_cond = (rt & 1) ? 0 : 1; /* 0 = BC1F (taken when fcc==0), 1 = BC1T */
            return 1;
        }
        return 0;
    case 0x12u: /* BC2* */
        if (rs == 0x08) {
            ci->kind = BR_BC2;
            ci->is_likely = (rt & 2) ? 1 : 0;
            ci->invert_cond = (rt & 1) ? 0 : 1;
            return 1;
        }
        return 0;
    default:
        return 0;
    }
}

/* Emits condition comparison and returns ARM64 cond for "taken". */
static u32 emit_branch_cond(a64_buf *b, const ctrl_info *ci) {
    switch (ci->kind) {
    case BR_EQ:
    case BR_NE:
        emit_load_gpr64(b, A64_X0, ci->rs);
        emit_load_gpr64(b, A64_X1, ci->rt);
        a64_cmp_reg(b, 1, A64_X0, A64_X1);
        return (ci->kind == BR_EQ) ? A64_EQ : A64_NE;
    case BR_LEZ:
        emit_load_gpr64(b, A64_X0, ci->rs);
        a64_cmp_imm(b, 1, A64_X0, 0u);
        return A64_LE;
    case BR_GTZ:
        emit_load_gpr64(b, A64_X0, ci->rs);
        a64_cmp_imm(b, 1, A64_X0, 0u);
        return A64_GT;
    case BR_LTZ:
        emit_load_gpr64(b, A64_X0, ci->rs);
        a64_cmp_imm(b, 1, A64_X0, 0u);
        return A64_LT;
    case BR_GEZ:
        emit_load_gpr64(b, A64_X0, ci->rs);
        a64_cmp_imm(b, 1, A64_X0, 0u);
        return A64_GE;
    case BR_BC1:
        a64_ldr_w(b, A64_X0, REG_CTX, OFF_FCC);
        a64_cmp_imm(b, 0, A64_X0, 0u);
        return ci->invert_cond ? A64_EQ : A64_NE;
    case BR_BC2:
        a64_ldr_w(b, A64_X0, REG_CTX, OFF_VU0_CC);
        a64_cmp_imm(b, 0, A64_X0, 0u);
        return ci->invert_cond ? A64_EQ : A64_NE;
    default:
        return A64_AL;
    }
}

static void emit_exit_to_dispatch(a64_buf *b, u32 next_pc_const, int use_target_reg, u32 insns_ran) {
    if (insns_ran > 0u) {
        if (insns_ran <= 4095u) a64_sub_imm(b, 0, REG_BUDGET, REG_BUDGET, insns_ran, 0);
        else {
            a64_mov_imm32(b, A64_X1, insns_ran);
            a64_sub_reg(b, 0, REG_BUDGET, REG_BUDGET, A64_X1);
        }
    }
    if (use_target_reg) a64_mov_reg(b, 0, A64_X0, REG_TARGET);
    else a64_mov_imm32(b, A64_X0, next_pc_const);
    a64_br(b, REG_DISPATCH);
}

static void emit_block(a64_buf *b, u32 start_pc, int allow_self_loop) {
    u32 start_idx = (start_pc - g_text_lo) >> 2;
    if (g_override_tbl && start_idx < g_slot_count && g_override_tbl[start_idx]) {
        a64_mov_reg(b, 1, A64_X0, REG_CTX);
        a64_mov_imm32(b, A64_X1, start_idx);
        emit_call_helper(b, OFF_H(call_override));
        a64_ldr_w(b, A64_X0, REG_CTX, OFF_R(31));
        a64_sub_imm(b, 0, REG_BUDGET, REG_BUDGET, 1u, 0);
        a64_br(b, REG_DISPATCH);
        return;
    }

    int has_entry_hook = (g_hook_tbl && start_idx < g_slot_count && g_hook_tbl[start_idx] != NULL);
    if (has_entry_hook) {
        a64_mov_reg(b, 1, A64_X0, REG_CTX);
        a64_mov_imm32(b, A64_X1, start_idx);
        emit_call_helper(b, OFF_H(call_hook));
    }

    u32 pc = start_pc;
    u32 ee_slots = 0u;
    u32 insn_count = 0u;

    for (u32 step = 0; step < JIT_BLOCK_MAX_INSN; step++) {
        if (b->len + 256u >= b->cap) {
            emit_flush_vu0(b, &ee_slots);
            emit_exit_to_dispatch(b, pc, 0, insn_count);
            return;
        }

        if (pc >= g_text_hi) {
            emit_flush_vu0(b, &ee_slots);
            emit_exit_to_dispatch(b, pc, 0, insn_count);
            return;
        }
        if (step > 0u) {
            u32 idx = (pc - g_text_lo) >> 2;
            if ((g_override_tbl && idx < g_slot_count && g_override_tbl[idx])
                || (g_hook_tbl && idx < g_slot_count && g_hook_tbl[idx])) {
                emit_flush_vu0(b, &ee_slots);
                emit_exit_to_dispatch(b, pc, 0, insn_count);
                return;
            }
        }

        u32 w = fetch_word(pc);
        ctrl_info ci;
        if (classify_ctrl(pc, w, &ci)) {
            ee_slots++;
            insn_count++;
            emit_flush_vu0(b, &ee_slots);

            if (ci.kind == BR_STATIC_JUMP) {
                a64_mov_imm32(b, REG_TARGET, ci.target);
                if (ci.writes_ra) {
                    a64_mov_imm64(b, A64_X0, (u64)(pc + 8u));
                    a64_str_x(b, A64_X0, REG_CTX, OFF_R(31));
                }
                u32 ds = fetch_word(pc + 4u);
                emit_single_insn(b, pc + 4u, ds, &ee_slots);
                insn_count++;
                emit_flush_vu0(b, &ee_slots);
                emit_exit_to_dispatch(b, 0u, 1, insn_count);
                return;
            }

            if (ci.kind == BR_REG_JUMP) {
                emit_load_gpr32(b, REG_TARGET, ci.rs);
                if (ci.is_jr) {
                    a64_mov_imm32(b, A64_X0, pc);
                    a64_str_w(b, A64_X0, REG_CTX, OFF_PC);
                } else if (ci.rd != 0) {
                    a64_mov_imm64(b, A64_X0, (u64)(pc + 8u));
                    a64_str_x(b, A64_X0, REG_CTX, OFF_R(ci.rd));
                }
                u32 ds = fetch_word(pc + 4u);
                emit_single_insn(b, pc + 4u, ds, &ee_slots);
                insn_count++;
                emit_flush_vu0(b, &ee_slots);
                emit_exit_to_dispatch(b, 0u, 1, insn_count);
                return;
            }

            if (ci.kind == BR_BC0) {
                if (ci.is_likely && !ci.static_taken) {
                    emit_exit_to_dispatch(b, pc + 8u, 0, insn_count);
                    return;
                }
                u32 next_pc = ci.static_taken ? ci.target : (pc + 8u);
                u32 ds = fetch_word(pc + 4u);
                emit_single_insn(b, pc + 4u, ds, &ee_slots);
                insn_count++;
                emit_flush_vu0(b, &ee_slots);
                emit_exit_to_dispatch(b, next_pc, 0, insn_count);
                return;
            }

            if (ci.is_likely) {
                u32 cond = emit_branch_cond(b, &ci);
                u32 br_skip = a64_b_cond(b, cond ^ 1u, 0);

                /* Taken path */
                if (ci.writes_ra) {
                    a64_mov_imm64(b, A64_X0, (u64)(pc + 8u));
                    a64_str_x(b, A64_X0, REG_CTX, OFF_R(31));
                }
                u32 ds = fetch_word(pc + 4u);
                emit_single_insn(b, pc + 4u, ds, &ee_slots);
                insn_count++;
                emit_flush_vu0(b, &ee_slots);

                if (allow_self_loop && !has_entry_hook && ci.target == start_pc) {
                    a64_sub_imm(b, 0, REG_BUDGET, REG_BUDGET, insn_count, 0);
                    u32 br_pre = a64_tbnz(b, REG_BUDGET, 31u, 0);
                    a64_b(b, -(s32)b->len);
                    a64_patch_tbnz(b, br_pre, b->len);
                    a64_mov_imm32(b, A64_X0, ci.target);
                    a64_br(b, REG_DISPATCH);
                } else {
                    emit_exit_to_dispatch(b, ci.target, 0, insn_count);
                }

                /* Not taken path: delay slot nullified */
                a64_patch_b_cond(b, br_skip, b->len);
                emit_exit_to_dispatch(b, pc + 8u, 0, insn_count - 1u);
                return;
            }

            /* Regular conditional branch */
            u32 cond = emit_branch_cond(b, &ci);
            a64_mov_imm32(b, REG_TARGET, ci.target);
            a64_mov_imm32(b, A64_X1, pc + 8u);
            a64_csel(b, 0, REG_TARGET, REG_TARGET, A64_X1, cond);

            if (ci.writes_ra) {
                a64_mov_imm64(b, A64_X0, (u64)(pc + 8u));
                a64_str_x(b, A64_X0, REG_CTX, OFF_R(31));
            }
            u32 ds = fetch_word(pc + 4u);
            emit_single_insn(b, pc + 4u, ds, &ee_slots);
            insn_count++;
            emit_flush_vu0(b, &ee_slots);

            if (allow_self_loop && !has_entry_hook && ci.target == start_pc) {
                a64_sub_imm(b, 0, REG_BUDGET, REG_BUDGET, insn_count, 0);
                a64_mov_imm32(b, A64_X1, start_pc);
                a64_cmp_reg(b, 0, REG_TARGET, A64_X1);
                u32 br_not = a64_b_cond(b, A64_NE, 0);
                u32 br_pre = a64_tbnz(b, REG_BUDGET, 31u, 0);
                a64_b(b, -(s32)b->len);
                a64_patch_b_cond(b, br_not, b->len);
                a64_patch_tbnz(b, br_pre, b->len);
                a64_mov_reg(b, 0, A64_X0, REG_TARGET);
                a64_br(b, REG_DISPATCH);
            } else {
                emit_exit_to_dispatch(b, 0u, 1, insn_count);
            }
            return;
        }

        emit_single_insn(b, pc, w, &ee_slots);
        insn_count++;
        pc += 4u;
    }

    emit_flush_vu0(b, &ee_slots);
    emit_exit_to_dispatch(b, pc, 0, insn_count);
}

/* ---- Trampoline & W^X Arena Management ---- */

static size_t page_ceil(size_t sz) {
    return (sz + g_page_size - 1u) & ~(g_page_size - 1u);
}

static int emit_page0_trampoline(u8 *arena, size_t page_sz, u32 preempt_budget) {
    u32 tmp[128];
    a64_buf b = { tmp, 0u, (u32)(sizeof(tmp) / sizeof(tmp[0])), 0 };

    /* jit_enter_trampoline(x0 = ctx, w1 = start_pc, x2 = cfg) */
    a64_stp_pre(&b, A64_X29, A64_X30, A64_SP, -96);
    a64_stp_off(&b, A64_X19, A64_X20, A64_SP, 16);
    a64_stp_off(&b, A64_X21, A64_X22, A64_SP, 32);
    a64_stp_off(&b, A64_X23, A64_X24, A64_SP, 48);
    a64_stp_off(&b, A64_X25, A64_X26, A64_SP, 64);
    a64_stp_off(&b, A64_X27, A64_X28, A64_SP, 80);

    a64_mov_reg(&b, 1, REG_CTX, A64_X0);
    a64_mov_reg(&b, 0, A64_X0, A64_X1);
    a64_ldr_x(&b, REG_RAM, A64_X2, (u32)offsetof(jit_rt_cfg, ram));
    a64_ldr_x(&b, REG_BLKTBL, A64_X2, (u32)offsetof(jit_rt_cfg, block_tbl));
    a64_ldr_x(&b, REG_HELPERS, A64_X2, (u32)offsetof(jit_rt_cfg, helpers));
    a64_ldr_w(&b, REG_TEXTLO, A64_X2, (u32)offsetof(jit_rt_cfg, text_lo));
    a64_ldr_w(&b, REG_TEXTSPAN, A64_X2, (u32)offsetof(jit_rt_cfg, text_span));
    a64_mov_imm32(&b, REG_BUDGET, preempt_budget);
    u32 adr_disp = a64_adr(&b, REG_DISPATCH, 0);
    u32 br_start = a64_b(&b, 0);

    /* dispatch_loop: check preempt budget first */
    u32 idx_dispatch_loop = b.len;
    a64_patch_adr(&b, adr_disp, idx_dispatch_loop);
    u32 br_preempt = a64_tbnz(&b, REG_BUDGET, 31u, 0);

    /* dispatch_fast: x0(w0) = next_pc */
    u32 idx_dispatch_fast = b.len;
    a64_patch_b(&b, br_start, idx_dispatch_fast);
    a64_sub_reg(&b, 0, A64_X1, A64_X0, REG_TEXTLO);
    a64_cmp_reg(&b, 0, A64_X1, REG_TEXTSPAN);
    u32 br_exit_range = a64_b_cond(&b, A64_HS, 0);
    a64_ubfx(&b, 0, A64_X2, A64_X1, 0u, 2u);
    u32 br_exit_align = a64_cbnz(&b, 0, A64_X2, 0);
    a64_lsr_imm(&b, 0, A64_X1, A64_X1, 2u);
    a64_ldr_x_reg_lsl3(&b, A64_X2, REG_BLKTBL, A64_X1);
    u32 br_exit_miss = a64_cbz(&b, 1, A64_X2, 0);
    a64_br(&b, A64_X2);

    /* do_preempt: save next_pc in w27, call helpers->preempt(ctx, next_pc) */
    u32 idx_preempt = b.len;
    a64_patch_tbnz(&b, br_preempt, idx_preempt);
    a64_mov_reg(&b, 0, REG_TARGET, A64_X0);
    a64_mov_reg(&b, 0, A64_X1, REG_TARGET);
    a64_mov_reg(&b, 1, A64_X0, REG_CTX);
    emit_call_helper(&b, OFF_H(preempt));
    a64_mov_imm32(&b, REG_BUDGET, preempt_budget);
    a64_mov_reg(&b, 0, A64_X0, REG_TARGET);
    u32 br_back = a64_b(&b, 0);
    a64_patch_b(&b, br_back, idx_dispatch_fast);

    /* exit_to_c: returns w0 = next_pc */
    u32 idx_exit = b.len;
    a64_patch_b_cond(&b, br_exit_range, idx_exit);
    a64_patch_cbnz(&b, br_exit_align, idx_exit);
    a64_patch_cbz(&b, br_exit_miss, idx_exit);
    a64_ldp_off(&b, A64_X27, A64_X28, A64_SP, 80);
    a64_ldp_off(&b, A64_X25, A64_X26, A64_SP, 64);
    a64_ldp_off(&b, A64_X23, A64_X24, A64_SP, 48);
    a64_ldp_off(&b, A64_X21, A64_X22, A64_SP, 32);
    a64_ldp_off(&b, A64_X19, A64_X20, A64_SP, 16);
    a64_ldp_post(&b, A64_X29, A64_X30, A64_SP, 96);
    a64_ret(&b);

    if (b.overflow || (size_t)b.len * 4u > page_sz) return -1;
    memcpy(arena, tmp, (size_t)b.len * 4u);
    __builtin___clear_cache((char *)arena, (char *)arena + page_sz);
    if (mprotect(arena, page_sz, PROT_READ | PROT_EXEC) != 0) return -1;
    return 0;
}

static int probe_wx_exec(void) {
    long ps = sysconf(_SC_PAGESIZE);
    size_t page_sz = (ps > 0) ? (size_t)ps : 4096u;
    void *p = mmap(NULL, page_sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        ps2_log("arm64-jit: mmap probe failed (%s)", strerror(errno));
        return -1;
    }
    u32 insns[2] = { 0x52800540u, 0xD65F03C0u }; /* mov w0, #42; ret */
    memcpy(p, insns, sizeof insns);
    __builtin___clear_cache((char *)p, (char *)p + sizeof insns);
    if (mprotect(p, page_sz, PROT_READ | PROT_EXEC) != 0) {
        ps2_log("arm64-jit: mprotect(PROT_READ|PROT_EXEC) denied (%s) -- falling back to interpreter",
                strerror(errno));
        munmap(p, page_sz);
        return -1;
    }
    typedef u32 (*probe_fn)(void);
    u32 got = ((probe_fn)p)();
    munmap(p, page_sz);
    if (got != 42u) {
        ps2_log("arm64-jit: W^X execution probe returned %u (expected 42)", got);
        return -1;
    }
    return 0;
}

/* ---- Disk Cache Persistence ---- */

static void record_block_locked(u32 pc, u32 offset) {
    if (g_record_count == g_record_cap) {
        u32 ncap = g_record_cap ? g_record_cap * 2u : 2048u;
        jit_block_rec *nr = (jit_block_rec *)realloc(g_records, (size_t)ncap * sizeof *nr);
        if (!nr) return;
        g_records = nr;
        g_record_cap = ncap;
    }
    g_records[g_record_count].pc = pc;
    g_records[g_record_count].offset = offset;
    g_record_count++;
    g_unsaved_blocks++;
}

static void save_cache_locked(void) {
    if (!g_cache_path[0] || !g_arena || g_code_used <= g_page_size || g_record_count == 0u)
        return;

    size_t code_bytes = g_code_used - g_page_size;
    u32    blk_count = g_record_count;

    u8 *code_copy = (u8 *)malloc(code_bytes);
    if (!code_copy) return;
    memcpy(code_copy, g_arena + g_page_size, code_bytes);

    ac5_jit_cache_hdr hdr;
    memset(&hdr, 0, sizeof hdr);
    hdr.magic = AC5_JIT_MAGIC;
    hdr.version = AC5_JIT_VERSION;
    hdr.text_lo = g_text_lo;
    hdr.text_hi = g_text_hi;
    hdr.ctx_size = (u32)sizeof(ps2_ctx);
    hdr.abi_hash = compute_abi_hash();
    hdr.code_bytes = (u32)code_bytes;
    hdr.block_count = blk_count;
    memcpy(hdr.elf_sha256, g_elf_sha256, 32);

    char tmp_path[1232];
    snprintf(tmp_path, sizeof tmp_path, "%s.tmp", g_cache_path);
    FILE *fp = fopen(tmp_path, "wb");
    int ok = 0;
    if (fp) {
        size_t w1 = fwrite(&hdr, 1, sizeof hdr, fp);
        size_t w2 = fwrite(g_records, sizeof(jit_block_rec), blk_count, fp);
        size_t w3 = fwrite(code_copy, 1, code_bytes, fp);
        fclose(fp);
        if (w1 == sizeof hdr && w2 == blk_count && w3 == code_bytes) {
            if (rename(tmp_path, g_cache_path) == 0) ok = 1;
            else remove(tmp_path);
        } else {
            remove(tmp_path);
        }
    }
    free(code_copy);

    if (ok) {
        g_unsaved_blocks = 0u;
        clock_gettime(CLOCK_MONOTONIC, &g_last_save_ts);
        ps2_log("arm64-jit: saved cache (%u blocks, %u KiB) to %s",
                blk_count, (u32)(code_bytes / 1024u), g_cache_path);
    }
}

void ps2_arm64_jit_save_cache(void) {
    if (!atomic_load_explicit(&g_jit_active, memory_order_acquire)) return;
    pthread_mutex_lock(&g_jit_lock);
    save_cache_locked();
    pthread_mutex_unlock(&g_jit_lock);
}

static int try_load_cache_locked(void) {
    if (!g_cache_path[0]) return -1;
    FILE *fp = fopen(g_cache_path, "rb");
    if (!fp) return -1;

    ac5_jit_cache_hdr hdr;
    if (fread(&hdr, 1, sizeof hdr, fp) != sizeof hdr) {
        fclose(fp);
        return -1;
    }
    if (hdr.magic != AC5_JIT_MAGIC || hdr.version != AC5_JIT_VERSION
        || hdr.text_lo != g_text_lo || hdr.text_hi != g_text_hi
        || hdr.ctx_size != (u32)sizeof(ps2_ctx) || hdr.abi_hash != compute_abi_hash()
        || memcmp(hdr.elf_sha256, g_elf_sha256, 32) != 0) {
        fclose(fp);
        return -1;
    }
    if (hdr.code_bytes == 0u || (hdr.code_bytes & 3u) != 0u
        || hdr.code_bytes > g_arena_cap - g_page_size
        || hdr.block_count == 0u || hdr.block_count > g_slot_count) {
        fclose(fp);
        return -1;
    }

    jit_block_rec *recs = (jit_block_rec *)malloc((size_t)hdr.block_count * sizeof *recs);
    if (!recs) {
        fclose(fp);
        return -1;
    }
    if (fread(recs, sizeof(jit_block_rec), hdr.block_count, fp) != hdr.block_count) {
        free(recs);
        fclose(fp);
        return -1;
    }
    for (u32 i = 0; i < hdr.block_count; i++) {
        if ((recs[i].pc & 3u) != 0u || recs[i].pc < g_text_lo || recs[i].pc >= g_text_hi
            || (recs[i].offset & 3u) != 0u || recs[i].offset >= hdr.code_bytes) {
            free(recs);
            fclose(fp);
            return -1;
        }
    }

    size_t map_len = page_ceil(hdr.code_bytes);
    if (mprotect(g_arena + g_page_size, map_len, PROT_READ | PROT_WRITE) != 0) {
        free(recs);
        fclose(fp);
        return -1;
    }
    if (fread(g_arena + g_page_size, 1, hdr.code_bytes, fp) != hdr.code_bytes) {
        free(recs);
        fclose(fp);
        return -1;
    }
    fclose(fp);

    __builtin___clear_cache((char *)(g_arena + g_page_size),
                            (char *)(g_arena + g_page_size + hdr.code_bytes));
    if (mprotect(g_arena + g_page_size, map_len, PROT_READ | PROT_EXEC) != 0) {
        free(recs);
        return -1;
    }

    for (u32 i = 0; i < hdr.block_count; i++) {
        u32 idx = (recs[i].pc - g_text_lo) >> 2;
        g_block_tbl[idx] = g_arena + g_page_size + recs[i].offset;
    }
    free(g_records);
    g_records = recs;
    g_record_count = hdr.block_count;
    g_record_cap = hdr.block_count;
    g_code_used = g_page_size + hdr.code_bytes;
    g_unsaved_blocks = 0u;
    g_cache_hit = 1;
    clock_gettime(CLOCK_MONOTONIC, &g_last_save_ts);

    ps2_log("arm64-jit: loaded cache (%u blocks, %u KiB) from %s",
            g_record_count, (u32)(hdr.code_bytes / 1024u), g_cache_path);
    return 0;
}

/* ---- Block Commit & Compile ---- */

static void *commit_block_locked(u32 pc, const u32 *insns, u32 n_insns) {
    if (n_insns == 0u) return NULL;
    size_t bytes = (size_t)n_insns * 4u;

    if (g_code_used + bytes > g_arena_cap) {
        if (atomic_load_explicit(&g_dispatch_depth, memory_order_acquire) > 1u) {
            return NULL;
        }
        ps2_log("arm64-jit: code arena full (%zu MiB), flushing compiled blocks",
                g_arena_cap / (1024u * 1024u));
        memset(g_block_tbl, 0, (size_t)g_slot_count * sizeof(void *));
        g_code_used = g_page_size;
        g_record_count = 0u;
        g_unsaved_blocks = 0u;
    }

    size_t dst_off = g_code_used;
    size_t page_lo = dst_off & ~(g_page_size - 1u);
    size_t page_hi = page_ceil(dst_off + bytes);
    if (page_hi > g_arena_cap) return NULL;

    if (mprotect(g_arena + page_lo, page_hi - page_lo, PROT_READ | PROT_WRITE) != 0)
        return NULL;
    memcpy(g_arena + dst_off, insns, bytes);
    __builtin___clear_cache((char *)(g_arena + dst_off), (char *)(g_arena + dst_off + bytes));
    if (mprotect(g_arena + page_lo, page_hi - page_lo, PROT_READ | PROT_EXEC) != 0)
        return NULL;

    u8 *entry = g_arena + dst_off;
    u32 idx = (pc - g_text_lo) >> 2;
    g_block_tbl[idx] = entry;
    g_code_used = dst_off + bytes;
    record_block_locked(pc, (u32)(dst_off - g_page_size));

    if (g_cache_path[0] && ((g_unsaved_blocks >= 512u && g_record_count <= 2048u)
                            || g_unsaved_blocks >= 1024u)) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        double elapsed = (double)(now.tv_sec - g_last_save_ts.tv_sec)
                       + (double)(now.tv_nsec - g_last_save_ts.tv_nsec) * 1e-9;
        if (elapsed >= 8.0) save_cache_locked();
    }
    return entry;
}

static void *jit_compile_at(u32 pc) {
    pthread_mutex_lock(&g_jit_lock);
    u32 idx = (pc - g_text_lo) >> 2;
    if (idx < g_slot_count && g_block_tbl[idx]) {
        void *existing = g_block_tbl[idx];
        pthread_mutex_unlock(&g_jit_lock);
        return existing;
    }
    a64_buf b = { g_emit_scratch, 0u, JIT_EMIT_BUF_INSNS, 0 };
    emit_block(&b, pc, 1);
    void *entry = b.overflow ? NULL : commit_block_locked(pc, b.buf, b.len);
    pthread_mutex_unlock(&g_jit_lock);
    return entry;
}

/* ---- Differential Oracle Self-Test ---- */

static int run_diff_test(const char *name, const u32 *prog, size_t n_words,
                         u32 base_addr, const ps2_ctx *init_ctx,
                         u32 text_lo, u32 text_hi,
                         const ps2_cleanroom_binding *ovs, unsigned n_ovs,
                         const ps2_cleanroom_binding *hks, unsigned n_hks,
                         u8 *arena, size_t arena_cap, size_t page_sz) {
    memcpy(ps2_ram + base_addr, prog, n_words * 4u);

    /* Backup globals */
    int old_active = atomic_load(&g_jit_active);
    u8 *old_arena = g_arena;
    size_t old_cap = g_arena_cap, old_used = g_code_used;
    jit_enter_fn old_enter = g_enter_fn;
    jit_rt_cfg old_cfg = g_rt_cfg;
    void **old_blk = g_block_tbl;
    ps2_fn *old_ov = g_override_tbl, *old_hk = g_hook_tbl;
    u32 old_lo = g_text_lo, old_hi = g_text_hi, old_sc = g_slot_count;
    u32 *old_emit = g_emit_scratch;
    jit_block_rec *old_rec = g_records;
    u32 old_rcnt = g_record_count, old_rcap = g_record_cap, old_unsaved = g_unsaved_blocks;
    char old_path[1200];
    memcpy(old_path, g_cache_path, sizeof old_path);

    u32 slots = (text_hi - text_lo) >> 2;
    void **test_blk = (void **)calloc(slots, sizeof(void *));
    ps2_fn *test_ov = (ps2_fn *)calloc(slots, sizeof(ps2_fn));
    ps2_fn *test_hk = (ps2_fn *)calloc(slots, sizeof(ps2_fn));
    u32 *test_emit = (u32 *)malloc(JIT_EMIT_BUF_INSNS * sizeof(u32));
    if (!test_blk || !test_ov || !test_hk || !test_emit) {
        free(test_blk); free(test_ov); free(test_hk); free(test_emit);
        return 1;
    }
    for (unsigned i = 0; i < n_ovs; i++) {
        u32 a = ovs[i].addr;
        if (a >= text_lo && a < text_hi) test_ov[(a - text_lo) >> 2] = ovs[i].fn;
    }
    for (unsigned i = 0; i < n_hks; i++) {
        u32 a = hks[i].addr;
        if (a >= text_lo && a < text_hi) test_hk[(a - text_lo) >> 2] = hks[i].fn;
    }

    /* 1. Run Oracle interpreter on fresh copy of ps2_ram scratch + spr */
    u8 ram_save[2048], spr_save[256];
    memcpy(ram_save, ps2_ram + base_addr + 0x400u, sizeof ram_save);
    memcpy(spr_save, ps2_spr + 0x100u, sizeof spr_save);

    ps2_ctx c_oracle = *init_ctx;
    ps2_r5900_init(text_lo, text_hi, ovs, n_ovs, hks, n_hks);
    ps2_r5900_dispatch(&c_oracle, base_addr);

    u8 ram_oracle[2048], spr_oracle[256];
    memcpy(ram_oracle, ps2_ram + base_addr + 0x400u, sizeof ram_oracle);
    memcpy(spr_oracle, ps2_spr + 0x100u, sizeof spr_oracle);

    /* Restore data areas before running JIT */
    memcpy(ps2_ram + base_addr + 0x400u, ram_save, sizeof ram_save);
    memcpy(ps2_spr + 0x100u, spr_save, sizeof spr_save);

    /* 2. Run ARM64 JIT */
    g_arena = arena;
    g_arena_cap = arena_cap;
    g_code_used = page_sz;
    g_enter_fn = (jit_enter_fn)(void *)arena;
    g_block_tbl = test_blk;
    g_override_tbl = test_ov;
    g_hook_tbl = test_hk;
    g_text_lo = text_lo;
    g_text_hi = text_hi;
    g_slot_count = slots;
    g_emit_scratch = test_emit;
    g_records = NULL;
    g_record_count = 0u;
    g_record_cap = 0u;
    g_unsaved_blocks = 0u;
    g_cache_path[0] = 0;
    g_rt_cfg.ram = ps2_ram;
    g_rt_cfg.block_tbl = test_blk;
    g_rt_cfg.helpers = &g_helpers;
    g_rt_cfg.text_lo = text_lo;
    g_rt_cfg.text_span = text_hi - text_lo;
    atomic_store(&g_jit_active, 1);

    ps2_ctx c_jit = *init_ctx;
    ps2_arm64_jit_dispatch(&c_jit, base_addr);

    int fail = 0;
    for (int i = 0; i < 32; i++) {
        if (c_jit.r[i].ud[0] != c_oracle.r[i].ud[0]
            || c_jit.r[i].ud[1] != c_oracle.r[i].ud[1]) {
            ps2_log("arm64-jit selftest[%s]: r%d jit=%016llX_%016llX oracle=%016llX_%016llX",
                    name, i,
                    (unsigned long long)c_jit.r[i].ud[1], (unsigned long long)c_jit.r[i].ud[0],
                    (unsigned long long)c_oracle.r[i].ud[1], (unsigned long long)c_oracle.r[i].ud[0]);
            fail = 1;
        }
    }
    if (c_jit.hi.ud[0] != c_oracle.hi.ud[0] || c_jit.hi.ud[1] != c_oracle.hi.ud[1]
        || c_jit.lo.ud[0] != c_oracle.lo.ud[0] || c_jit.lo.ud[1] != c_oracle.lo.ud[1]) {
        ps2_log("arm64-jit selftest[%s]: HI/LO mismatch", name);
        fail = 1;
    }
    for (int i = 0; i < 32; i++) {
        if (c_jit.f[i].u != c_oracle.f[i].u) {
            ps2_log("arm64-jit selftest[%s]: f%d jit=%08X oracle=%08X",
                    name, i, c_jit.f[i].u, c_oracle.f[i].u);
            fail = 1;
        }
    }
    if (c_jit.fcc != c_oracle.fcc || c_jit.sa != c_oracle.sa) {
        ps2_log("arm64-jit selftest[%s]: fcc(%u/%u) or sa(%u/%u) mismatch",
                name, c_jit.fcc, c_oracle.fcc, c_jit.sa, c_oracle.sa);
        fail = 1;
    }
    u32 acc_jit = 0, acc_or = 0;
    memcpy(&acc_jit, &c_jit.acc, 4);
    memcpy(&acc_or, &c_oracle.acc, 4);
    if (acc_jit != acc_or) {
        ps2_log("arm64-jit selftest[%s]: fpu acc jit=%08X oracle=%08X", name, acc_jit, acc_or);
        fail = 1;
    }
    if (c_jit.vu0.status != c_oracle.vu0.status || c_jit.vu0.mac != c_oracle.vu0.mac) {
        ps2_log("arm64-jit selftest[%s]: vu0 status/mac mismatch", name);
        fail = 1;
    }
    for (int i = 0; i < 4; i++) {
        if (c_jit.vu0.vf[4].u[i] != c_oracle.vu0.vf[4].u[i]) {
            ps2_log("arm64-jit selftest[%s]: vf4[%d] mismatch", name, i);
            fail = 1;
        }
    }
    if (memcmp(ps2_ram + base_addr + 0x400u, ram_oracle, sizeof ram_oracle) != 0) {
        ps2_log("arm64-jit selftest[%s]: RDRAM output mismatch", name);
        fail = 1;
    }
    if (memcmp(ps2_spr + 0x100u, spr_oracle, sizeof spr_oracle) != 0) {
        ps2_log("arm64-jit selftest[%s]: SPR output mismatch", name);
        fail = 1;
    }

    /* Restore globals & scratch */
    free(g_records);
    free(test_blk);
    free(test_ov);
    free(test_hk);
    free(test_emit);

    g_arena = old_arena;
    g_arena_cap = old_cap;
    g_code_used = old_used;
    g_enter_fn = old_enter;
    g_rt_cfg = old_cfg;
    g_block_tbl = old_blk;
    g_override_tbl = old_ov;
    g_hook_tbl = old_hk;
    g_text_lo = old_lo;
    g_text_hi = old_hi;
    g_slot_count = old_sc;
    g_emit_scratch = old_emit;
    g_records = old_rec;
    g_record_count = old_rcnt;
    g_record_cap = old_rcap;
    g_unsaved_blocks = old_unsaved;
    memcpy(g_cache_path, old_path, sizeof old_path);
    atomic_store(&g_jit_active, old_active);

    if (old_hi > old_lo && !old_ov && !old_hk) {
        ps2_r5900_init(old_lo, old_hi, NULL, 0, NULL, 0);
    }
    memset(ps2_ram + base_addr, 0, 0xC00u);
    memset(ps2_spr + 0x100u, 0, 0x100u);
    return fail;
}

static void selftest_ov_fn(ps2_ctx *ctx) {
    ctx->r[2].sd[0] = (s64)(s32)(ctx->r[4].uw[0] * 3u + 7u);
}

static u32 selftest_hook_hits = 0u;
static void selftest_hk_fn(ps2_ctx *ctx) {
    selftest_hook_hits++;
    ctx->r[2].sd[0] += 100;
}

int ps2_arm64_jit_selftest(void) {
    if (!ps2_ram || !ps2_spr) return 1;
    if (probe_wx_exec() != 0) return 1;

    long ps = sysconf(_SC_PAGESIZE);
    size_t page_sz = (ps > 0) ? (size_t)ps : 4096u;
    size_t arena_cap = JIT_SELFTEST_SIZE;
    if (arena_cap < page_sz * 4u) arena_cap = page_sz * 4u;

    u8 *arena = (u8 *)mmap(NULL, arena_cap, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (arena == MAP_FAILED) return 1;
    if (emit_page0_trampoline(arena, page_sz, 64u) != 0) {
        munmap(arena, arena_cap);
        return 1;
    }

    static const u32 BASE = 0x01F00000u;
    ps2_ctx init;
    memset(&init, 0, sizeof init);
    init.vu0 = ps2_cpu.vu0;
    init.r[29].ud[0] = 0x01FFFF00u;
    init.r[31].ud[0] = 0xCAFEBABEull;

    int fails = 0;

    /* Test 1: ALU, 32/64 sign-ext, shifts, MULT/MADD, memory (RDRAM + SPR) */
    {
        static const u32 prog[] = {
            0x3C028001u, /* LUI v0, 0x8001 -> ffffffff80010000 */
            0x2442FFFEu, /* ADDIU v0, v0, -2 */
            0x34030005u, /* ORI v1, zero, 5 */
            0x0043202Au, /* SLT a0, v0, v1 -> 1 */
            0x0043282Bu, /* SLTU a1, v0, v1 -> 0 */
            0x00623018u, /* MULT v0, v1 (signed) */
            0x00003012u, /* MFLO a2 */
            0x00003810u, /* MFHI a3 */
            0x3C0801F0u, /* LUI t0, 0x01F0 */
            0x35080400u, /* ORI t0, t0, 0x0400 (0x01F00400) */
            0xAD020000u, /* SW v0, 0(t0) */
            0x81090001u, /* LB t1, 1(t0) */
            0x910A0001u, /* LBU t2, 1(t0) */
            0x3C0B7000u, /* LUI t3, 0x7000 */
            0x356B0100u, /* ORI t3, t3, 0x0100 (SPR 0x70000100) */
            0xAD630000u, /* SW v1, 0(t3) */
            0x8D6C0000u, /* LW t4, 0(t3) */
            0x000C68FEu, /* DSLL32 t5, t4, 3 -> v1 << 35 */
            0x000D70FFu, /* DSRA32 t6, t5, 3 */
            0x03E00008u, /* JR ra */
            0x240F002Au, /* ADDIU t7, zero, 42 (delay slot) */
        };
        fails += run_diff_test("alu_mul_mem_spr", prog, sizeof(prog) / 4u, BASE, &init,
                               BASE, BASE + 0xC00u, NULL, 0, NULL, 0, arena, arena_cap, page_sz);
    }

    /* Test 2: Delay-slot hazards, branch-likely, JAL/JALR, self-loop */
    {
        const u32 sub = BASE + 0x80u;
        const u32 sub_a3 = BASE + 0x90u;
        u32 prog[48];
        memset(prog, 0, sizeof prog);
        unsigned k = 0;
        prog[k++] = 0x03E0802Du; /* DADDU s0, ra, zero (save return sentinel) */
        prog[k++] = 0x24040005u; /* ADDIU a0, zero, 5 */
        prog[k++] = 0x24050000u; /* ADDIU a1, zero, 0 */
        prog[k++] = 0x2484FFFFu; /* loop: ADDIU a0, a0, -1 */
        prog[k++] = 0x1480FFFEu; /* BNE a0, zero, loop */
        prog[k++] = 0x24A50001u; /* ADDIU a1, a1, 1 (delay slot: a1 = 5) */
        prog[k++] = 0x50800002u; /* BEQL a0, zero, +2 */
        prog[k++] = 0x24A50064u; /* ADDIU a1, a1, 100 (runs because a0==0) */
        prog[k++] = 0x00000000u; /* NOP */
        prog[k++] = 0x54800001u; /* BNEL a0, zero, +1 -> skipped */
        prog[k++] = 0x24A503E8u; /* ADDIU a1, a1, 1000 (MUST BE NULLIFIED!) */
        prog[k++] = 0x0C000000u | ((sub >> 2) & 0x03FFFFFFu); /* JAL sub */
        prog[k++] = 0x24060003u; /* ADDIU a2, zero, 3 (delay slot) */
        prog[k++] = 0x3C0701F0u; /* LUI a3, 0x01F0 */
        prog[k++] = 0x34E70090u; /* ORI a3, a3, 0x0090 (sub_a3) */
        prog[k++] = 0x00E03809u; /* JALR a3, a3 (rd==rs hazard!) */
        prog[k++] = 0x24060004u; /* ADDIU a2, zero, 4 */
        prog[k++] = 0x02000008u; /* JR s0 */
        prog[k++] = 0x00000000u; /* NOP */
        /* sub at +0x80 (word 32) */
        prog[32] = 0x03E00008u; /* JR ra */
        prog[33] = 0x00A62821u; /* ADDU a1, a1, a2 */
        /* sub_a3 at +0x90 (word 36) */
        prog[36] = 0x00E00008u; /* JR a3 */
        prog[37] = 0x00A62821u; /* ADDU a1, a1, a2 */
        fails += run_diff_test("branches_delayslots", prog, 38, BASE, &init,
                               BASE, BASE + 0xC00u, NULL, 0, NULL, 0, arena, arena_cap, page_sz);
    }

    /* Test 3: COP1 FPU (incl NaN CVT/FCMP) & COP2 VU0 QMTC2/VADD/QMFC2 */
    {
        static const u32 prog[] = {
            0x3C024020u, /* LUI v0, 0x4020 (2.5f) */
            0x44820800u, /* MTC1 v0, f1 */
            0x3C03C040u, /* LUI v1, 0xC040 (-3.0f) */
            0x44831000u, /* MTC1 v1, f2 */
            0x460208C0u, /* ADD.S f3, f1, f2 (-0.5f) */
            0x460208D8u, /* ADDA.S f1, f2 (-0.5f -> acc) */
            0x4602091Cu, /* MADD.S f4, f1, f2 (-0.5 + -7.5 = -8.0f) */
            0x46002164u, /* CVT.W.S f5, f4 (-8) */
            0x468029A0u, /* CVT.S.W f6, f5 (-8.0f) */
            0x46020834u, /* C.LT.S f1, f2 (false -> fcc=0) */
            0x45010001u, /* BC1T +1 */
            0x2404000Bu, /* ADDIU a0, zero, 11 (delay slot) */
            0x24040016u, /* ADDIU a0, zero, 22 */
            0x3C087FC0u, /* LUI t0, 0x7FC0 (NaN) */
            0x44883800u, /* MTC1 t0, f7 */
            0x46023834u, /* C.LT.S f7, f2 (NaN -> fcc=0) */
            0x44093800u, /* MFC1 t1, f7 */
            0x46003A24u, /* CVT.W.S f8, f7 (NaN clamp -> 0x7FFFFFFF) */
            0x440A4000u, /* MFC1 t2, f8 */
            0x3C0B01F0u, /* LUI t3, 0x01F0 */
            0x356B0400u, /* ORI t3, t3, 0x0400 */
            0xAD620000u, /* SW v0, 0(t3) */
            0xAD630004u, /* SW v1, 4(t3) */
            0xAD620008u, /* SW v0, 8(t3) */
            0xAD63000Cu, /* SW v1, 12(t3) */
            0x796C0000u, /* LQ t4, 0(t3) */
            0x48AC1800u, /* QMTC2 t4, vf3 */
            0x4BC31928u, /* VADD.xyzw vf4, vf3, vf3 */
            0x00000000u, /* NOP */
            0x482D2000u, /* QMFC2 t5, vf4 */
            0x03E00008u, /* JR ra */
            0x00000000u, /* NOP */
        };
        fails += run_diff_test("fpu_vu0", prog, sizeof(prog) / 4u, BASE, &init,
                               BASE, BASE + 0xC00u, NULL, 0, NULL, 0, arena, arena_cap, page_sz);
    }

    /* Test 4: HLE override + Entry Hook */
    {
        const u32 ov_addr = BASE + 0x60u;
        const u32 hk_addr = BASE + 0x80u;
        u32 prog[40];
        memset(prog, 0, sizeof prog);
        prog[0] = 0x03E0802Du; /* DADDU s0, ra, zero */
        prog[1] = 0x24040005u; /* ADDIU a0, zero, 5 */
        prog[2] = 0x0C000000u | ((ov_addr >> 2) & 0x03FFFFFFu); /* JAL ov */
        prog[3] = 0x00000000u; /* NOP */
        prog[4] = 0x0C000000u | ((hk_addr >> 2) & 0x03FFFFFFu); /* JAL hk */
        prog[5] = 0x00000000u; /* NOP */
        prog[6] = 0x02000008u; /* JR s0 */
        prog[7] = 0x00000000u; /* NOP */
        /* hk at +0x80 (word 32) */
        prog[32] = 0x03E00008u; /* JR ra */
        prog[33] = 0x24420001u; /* ADDIU v0, v0, 1 */

        ps2_cleanroom_binding ov = { ov_addr, selftest_ov_fn };
        ps2_cleanroom_binding hk = { hk_addr, selftest_hk_fn };
        selftest_hook_hits = 0u;
        fails += run_diff_test("ov_hook", prog, 34, BASE, &init,
                               BASE, BASE + 0xC00u, &ov, 1, &hk, 1, arena, arena_cap, page_sz);
        if (selftest_hook_hits != 2u) {
            ps2_log("arm64-jit selftest[ov_hook]: hook hits=%u (expected 2)", selftest_hook_hits);
            fails++;
        }
    }

    munmap(arena, arena_cap);
    ps2_log("arm64-jit selftest: %s", fails ? "FAILED" : "PASSED");
    return fails ? 1 : 0;
}

/* ---- Public API ---- */

int ps2_arm64_jit_init(const char *cache_dir, u32 text_lo, u32 text_hi,
                       const u8 elf_sha256[32],
                       const ps2_cleanroom_binding *overrides, unsigned n_overrides,
                       const ps2_cleanroom_binding *hooks, unsigned n_hooks) {
    const char *env_interp = getenv("PS2_INTERP");
    if (env_interp && strcmp(env_interp, "0") != 0) {
        ps2_log("arm64-jit: disabled by PS2_INTERP=%s", env_interp);
        atomic_store_explicit(&g_jit_active, 0, memory_order_release);
        return -1;
    }
    if (text_hi <= text_lo || ((text_hi - text_lo) & 3u) != 0u || !ps2_ram) {
        return -1;
    }
    if (ps2_arm64_jit_selftest() != 0) {
        ps2_log("arm64-jit: self-test failed -- falling back to C23 interpreter");
        atomic_store_explicit(&g_jit_active, 0, memory_order_release);
        return -1;
    }

    pthread_mutex_lock(&g_jit_lock);
    atomic_store_explicit(&g_jit_active, 0, memory_order_release);

    if (g_arena) {
        munmap(g_arena, g_arena_cap);
        g_arena = NULL;
    }
    free(g_block_tbl);
    free(g_override_tbl);
    free(g_hook_tbl);
    free(g_emit_scratch);
    free(g_records);
    g_block_tbl = NULL;
    g_override_tbl = NULL;
    g_hook_tbl = NULL;
    g_emit_scratch = NULL;
    g_records = NULL;
    g_record_count = 0u;
    g_record_cap = 0u;
    g_unsaved_blocks = 0u;
    g_cache_hit = 0;

    long ps = sysconf(_SC_PAGESIZE);
    g_page_size = (ps > 0) ? (size_t)ps : 4096u;
    g_arena_cap = JIT_ARENA_SIZE;
    g_arena = (u8 *)mmap(NULL, g_arena_cap, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (g_arena == MAP_FAILED) {
        g_arena = NULL;
        pthread_mutex_unlock(&g_jit_lock);
        return -1;
    }

    u32 count = (text_hi - text_lo) >> 2;
    g_block_tbl    = (void **)calloc(count, sizeof(void *));
    g_override_tbl = (ps2_fn *)calloc(count, sizeof(ps2_fn));
    g_hook_tbl     = (ps2_fn *)calloc(count, sizeof(ps2_fn));
    g_emit_scratch = (u32 *)malloc(JIT_EMIT_BUF_INSNS * sizeof(u32));
    if (!g_block_tbl || !g_override_tbl || !g_hook_tbl || !g_emit_scratch) {
        munmap(g_arena, g_arena_cap);
        g_arena = NULL;
        free(g_block_tbl); free(g_override_tbl); free(g_hook_tbl); free(g_emit_scratch);
        g_block_tbl = NULL; g_override_tbl = NULL; g_hook_tbl = NULL; g_emit_scratch = NULL;
        pthread_mutex_unlock(&g_jit_lock);
        return -1;
    }

    g_text_lo = text_lo;
    g_text_hi = text_hi;
    g_slot_count = count;
    memcpy(g_elf_sha256, elf_sha256, 32);

    if (cache_dir && *cache_dir) {
        snprintf(g_cache_path, sizeof g_cache_path, "%s/ac5_arm64_cache.bin", cache_dir);
    } else {
        g_cache_path[0] = 0;
    }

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

    if (emit_page0_trampoline(g_arena, g_page_size, JIT_PREEMPT_BUDGET) != 0) {
        munmap(g_arena, g_arena_cap);
        g_arena = NULL;
        pthread_mutex_unlock(&g_jit_lock);
        return -1;
    }
    g_enter_fn = (jit_enter_fn)(void *)g_arena;
    g_code_used = g_page_size;

    g_rt_cfg.ram = ps2_ram;
    g_rt_cfg.block_tbl = g_block_tbl;
    g_rt_cfg.helpers = &g_helpers;
    g_rt_cfg.text_lo = g_text_lo;
    g_rt_cfg.text_span = g_text_hi - g_text_lo;

    clock_gettime(CLOCK_MONOTONIC, &g_last_save_ts);
    try_load_cache_locked();

    atomic_store_explicit(&g_jit_active, 1, memory_order_release);
    pthread_mutex_unlock(&g_jit_lock);

    ps2_log("arm64-jit: active (text=%08X..%08X arena=%uMiB cache_hit=%d blocks=%u selftest=PASS)",
            g_text_lo, g_text_hi, (u32)(g_arena_cap / (1024u * 1024u)),
            g_cache_hit, g_record_count);
    return 0;
}

int ps2_arm64_jit_is_active(void) {
    return atomic_load_explicit(&g_jit_active, memory_order_acquire);
}

void ps2_arm64_jit_dispatch(ps2_ctx *ctx, u32 addr) {
    if (!ps2_arm64_jit_is_active()) {
        ps2_r5900_dispatch(ctx, addr);
        return;
    }

    u64 saved_ra = ctx->r[31].ud[0];
    ctx->r[31].ud[0] = (u64)PS2_CLEANROOM_RET_SENTINEL;
    ctx->r[0].ud[0] = 0ull;
    ctx->r[0].ud[1] = 0ull;

    PS2_ENTER(addr);
    atomic_fetch_add_explicit(&g_dispatch_depth, 1u, memory_order_acq_rel);

    u32 pc = addr;
    while (pc != PS2_CLEANROOM_RET_SENTINEL && pc != 0u) {
        if (PS2_UNLIKELY(pc < g_text_lo || pc >= g_text_hi || (pc & 3u) != 0u)) {
            ps2_unknown_target(ctx, pc);
            break;
        }
        u32 idx = (pc - g_text_lo) >> 2;
        if (PS2_UNLIKELY(!g_block_tbl[idx])) {
            if (!jit_compile_at(pc)) {
                ps2_fatal("arm64-jit: failed compiling block at %08X", pc);
                break;
            }
        }
        pc = g_enter_fn(ctx, pc, &g_rt_cfg);
    }

    atomic_fetch_sub_explicit(&g_dispatch_depth, 1u, memory_order_acq_rel);
    ctx->r[31].ud[0] = saved_ra;
}

void ps2_arm64_jit_stats(int *active, u32 *blocks, u32 *code_kb, int *cache_hit) {
    int on = ps2_arm64_jit_is_active();
    if (active) *active = on;
    if (blocks) *blocks = on ? g_record_count : 0u;
    if (code_kb) {
        size_t bytes = (on && g_code_used > g_page_size) ? (g_code_used - g_page_size) : 0u;
        *code_kb = (u32)(bytes / 1024u);
    }
    if (cache_hit) *cache_hit = on ? g_cache_hit : 0;
}

#else /* !defined(__aarch64__) */

int ps2_arm64_jit_init(const char *cache_dir, u32 text_lo, u32 text_hi,
                       const u8 elf_sha256[32],
                       const ps2_cleanroom_binding *overrides, unsigned n_overrides,
                       const ps2_cleanroom_binding *hooks, unsigned n_hooks) {
    (void)cache_dir; (void)text_lo; (void)text_hi; (void)elf_sha256;
    (void)overrides; (void)n_overrides; (void)hooks; (void)n_hooks;
    return -1;
}

int  ps2_arm64_jit_is_active(void) { return 0; }
void ps2_arm64_jit_dispatch(ps2_ctx *ctx, u32 addr) { ps2_r5900_dispatch(ctx, addr); }
void ps2_arm64_jit_save_cache(void) {}
int  ps2_arm64_jit_selftest(void) { return 0; }

void ps2_arm64_jit_stats(int *active, u32 *blocks, u32 *code_kb, int *cache_hit) {
    if (active) *active = 0;
    if (blocks) *blocks = 0u;
    if (code_kb) *code_kb = 0u;
    if (cache_hit) *cache_hit = 0;
}

#endif
