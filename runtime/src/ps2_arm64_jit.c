/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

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
#include <sys/syscall.h>
#ifdef __linux__
#include <linux/memfd.h>
#endif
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
_Static_assert(((offsetof(ps2_ctx, vu0) + offsetof(ps2_vu, acc)) & 15u) == 0u, "vu0.acc must be 16-byte aligned");
_Static_assert(offsetof(ps2_ctx, vu0_flags) < 4096u, "vu0_flags must fit add immediate");
_Static_assert(sizeof(ps2_cpu.vu0_flags[0]) == 4u, "vu0_flags element must be 4 bytes");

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
#define OFF_VU0_ACC            ((u32)(offsetof(ps2_ctx, vu0) + offsetof(ps2_vu, acc)))
#define OFF_VU0_VI(i)          ((u32)(offsetof(ps2_ctx, vu0) + offsetof(ps2_vu, vi) + (size_t)(i) * 2u))
#define OFF_VU0_Q              ((u32)(offsetof(ps2_ctx, vu0) + offsetof(ps2_vu, q)))
#define OFF_VU0_P              ((u32)(offsetof(ps2_ctx, vu0) + offsetof(ps2_vu, p)))
#define OFF_VU0_I              ((u32)(offsetof(ps2_ctx, vu0) + offsetof(ps2_vu, i)))
#define OFF_VU0_R              ((u32)(offsetof(ps2_ctx, vu0) + offsetof(ps2_vu, r)))
#define OFF_VU0_STATUS         ((u32)(offsetof(ps2_ctx, vu0) + offsetof(ps2_vu, status)))
#define OFF_VU0_MAC            ((u32)(offsetof(ps2_ctx, vu0) + offsetof(ps2_vu, mac)))
#define OFF_VU0_CLIP           ((u32)(offsetof(ps2_ctx, vu0) + offsetof(ps2_vu, clip)))
#define OFF_VU0_CMSAR          ((u32)(offsetof(ps2_ctx, vu0) + offsetof(ps2_vu, cmsar)))
#define OFF_VU0_CC             ((u32)(offsetof(ps2_ctx, vu0) + offsetof(ps2_vu, cc)))
#define OFF_VU0_FLAGS          ((u32)offsetof(ps2_ctx, vu0_flags))
#define OFF_VU0_FLAG_SLOT      ((u32)offsetof(ps2_ctx, vu0_flag_slot))
#define OFF_VU0_FLAG_PENDING   ((u32)offsetof(ps2_ctx, vu0_flag_pending))

/* Pinned ARM64 register contract:
 *   x19 = ps2_ctx *ctx
 *   x20 = u8 *ps2_ram (32 MB guest RDRAM)
 *   x21 = void **block_tbl
 *   x22 = const ps2_arm64_helpers *helpers
 *   w23 = text_lo
 *   w24 = text_span (text_hi - text_lo)
 *   w25 = preempt_budget (counts down; bit 31 set triggers do_preempt)
 *   x26 = u8 *ps2_spr (16 KB Scratchpad RAM)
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
#define REG_SPR      A64_X26
#define REG_TARGET   A64_X27
#define REG_DISPATCH A64_X28

#define JIT_ARENA_SIZE     (48u * 1024u * 1024u)
#define JIT_SELFTEST_SIZE  (256u * 1024u)
#define JIT_BLOCK_MAX_INSN 96u
#define JIT_EMIT_BUF_INSNS 16384u
#define JIT_HOT_CAP_INSNS  12288u
#define JIT_COLD_CAP_INSNS 4096u
#define JIT_MAX_FIXUPS     512u
#define JIT_PREEMPT_BUDGET 2048u

#define AC5_JIT_MAGIC   0x4A354341u /* "AC5J" LE */
#define AC5_JIT_VERSION 14u

enum jit_stub_id {
    STUB_MEM_R8S = 0,
    STUB_MEM_R8U,
    STUB_MEM_R16S,
    STUB_MEM_R16U,
    STUB_MEM_R32S,
    STUB_MEM_R32U,
    STUB_MEM_R64,
    STUB_MEM_R128,
    STUB_MEM_W8,
    STUB_MEM_W16,
    STUB_MEM_W32,
    STUB_MEM_W64,
    STUB_MEM_W128,
    STUB_LWL,
    STUB_LWR,
    STUB_SWL,
    STUB_SWR,
    STUB_LDL,
    STUB_LDR,
    STUB_SDL,
    STUB_SDR,
    STUB_VU0_ADVANCE,
    STUB_VU0_MACFLAG,
    STUB_VCLIP,
    STUB_VFTOI,
    STUB_FCLAMP_S0,
    STUB_FDIV,
    STUB_FSQRT,
    STUB_FRSQRT,
    JIT_STUB_COUNT
};

typedef struct jit_stubs {
    u32 off[JIT_STUB_COUNT];
} jit_stubs;

typedef struct jit_cold_fixup {
    u32 hot_idx;
    u32 cold_off;
    u8  kind; /* 0 = cbnz, 1 = bcond, 2 = b */
} jit_cold_fixup;

typedef struct jit_ret_fixup {
    u32 cold_idx;
    u32 hot_target;
} jit_ret_fixup;

typedef struct jit_stub_reloc {
    u16 idx;
    u8  in_cold;
    u8  stub_id;
} jit_stub_reloc;

typedef struct jit_link_site {
    u32 hot_idx;
    u32 target_pc;
} jit_link_site;

typedef struct jit_emit_ctx {
    a64_buf        hot;
    a64_buf        cold;
    jit_cold_fixup cold_fixups[JIT_MAX_FIXUPS];
    u32            n_cold_fixups;
    jit_ret_fixup  ret_fixups[JIT_MAX_FIXUPS];
    u32            n_ret_fixups;
    jit_stub_reloc stub_relocs[JIT_MAX_FIXUPS];
    u32            n_stub_relocs;
    jit_link_site  link_sites[4];
    u32            n_link_sites;
    int            overflow;
} jit_emit_ctx;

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
    void (*vu0_clamp_mac)(ps2_ctx *ctx, ps2_vf *v, u32 dest);
    void (*vu0_ftoi_slow)(ps2_vf *v);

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
    u8                      *spr;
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
static u8          *g_arena_rw = NULL;
static int          g_arena_fd = -1;
static int          g_wx_dual_mapped = 0;
static size_t       g_arena_cap = 0;
static size_t       g_page_size = 4096u;
static size_t       g_code_used = 0;

static jit_enter_fn g_enter_fn = NULL;
static jit_rt_cfg   g_rt_cfg;
static jit_stubs    g_stubs;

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

#define JIT_LINK_BUCKETS 16384u
typedef struct jit_pending_link {
    u32 site_off;
    u32 target_pc;
    s32 next;
} jit_pending_link;

static s32 g_link_head[JIT_LINK_BUCKETS];
static int g_link_ready = 0;
static jit_pending_link *g_links = NULL;
static u32 g_link_count = 0u;
static u32 g_link_cap = 0u;

static char         g_cache_path[1200] = "";
static u8           g_elf_sha256[32];

/* ---- Toggleable JIT Helper & Opcode Profiler ---- */

#define JIT_COP2_HIST_N 196u
#define JIT_MMI_HIST_N  192u

static atomic_int g_prof_active = 0;

static struct {
    u64 cop2_calls;
    u64 mmi_calls;
    u64 preempt_calls;
    u64 unaligned_calls;
    u64 slow_mem_calls;
    u64 div_calls;
    u64 fp_helper_calls;
    u64 fclamp_slow_calls;
    u64 vu0_adv_calls;
    u64 override_calls;
    u64 hook_calls;
    u64 interp_fallbacks;
    u64 dispatch_entries;
    u64 cop2_hist[JIT_COP2_HIST_N];
    u64 mmi_hist[JIT_MMI_HIST_N];
} g_prof;

#define JIT_PROF_INC(field) do { \
    if (PS2_UNLIKELY(atomic_load_explicit(&g_prof_active, memory_order_relaxed))) \
        __atomic_fetch_add(&g_prof.field, 1ull, __ATOMIC_RELAXED); \
} while (0)

static u32 cop2_prof_bucket(u32 w) {
    u32 rs = (w >> 21) & 0x1Fu;
    u32 funct = w & 0x3Fu;
    if (rs & 0x10u) {
        if ((funct & 0x3Cu) == 0x3Cu) {
            u32 sub = (w & 3u) | ((w >> 4) & 0x7Cu);
            return 64u + (sub & 0x7Fu);
        }
        return funct;
    }
    if (rs == 0x02u) return 192u; /* CFC2 */
    if (rs == 0x06u) return 193u; /* CTC2 */
    if (rs == 0x01u || rs == 0x05u) return 194u; /* QMFC2 / QMTC2 */
    return 195u;
}

static u32 mmi_prof_bucket(u32 w) {
    u32 funct = w & 0x3Fu;
    u32 sa = (w >> 6) & 0x1Fu;
    switch (funct) {
    case 0x08u: return 64u + sa;  /* MMI0 */
    case 0x09u: return 96u + sa;  /* MMI2 */
    case 0x28u: return 128u + sa; /* MMI1 */
    case 0x29u: return 160u + sa; /* MMI3 */
    default:    return funct;
    }
}

static void cop2_bucket_name(u32 b, char out[20]) {
    if (b < 64u) {
        static const char *const kS1[64] = {
            "VADDx","VADDy","VADDz","VADDw","VSUBx","VSUBy","VSUBz","VSUBw",
            "VMADDx","VMADDy","VMADDz","VMADDw","VMSUBx","VMSUBy","VMSUBz","VMSUBw",
            "VMAXx","VMAXy","VMAXz","VMAXw","VMINIx","VMINIy","VMINIz","VMINIw",
            "VMULx","VMULy","VMULz","VMULw","VMULq","VMAXi","VMULi","VMINIi",
            "VADDq","VMADDq","VADDi","VMADDi","VSUBq","VMSUBq","VSUBi","VMSUBi",
            "VADD","VMADD","VMUL","VMAX","VSUB","VMSUB","VOPMSUB","VMINI",
            "VIADD","VISUB","VIADDI",NULL,"VIAND","VIOR",NULL,NULL,
            "VCALLMS","VCALLMSR",NULL,NULL,NULL,NULL,NULL,NULL
        };
        if (kS1[b]) { snprintf(out, 20, "%s", kS1[b]); return; }
    } else if (b < 192u) {
        u32 sub = b - 64u;
        static const char *const kS2[68] = {
            "VADDAx","VADDAy","VADDAz","VADDAw","VSUBAx","VSUBAy","VSUBAz","VSUBAw",
            "VMADDAx","VMADDAy","VMADDAz","VMADDAw","VMSUBAx","VMSUBAy","VMSUBAz","VMSUBAw",
            "VITOF0","VITOF4","VITOF12","VITOF15","VFTOI0","VFTOI4","VFTOI12","VFTOI15",
            "VMULAx","VMULAy","VMULAz","VMULAw","VMULAq","VABS","VMULAi","VCLIP",
            "VADDAq","VMADDAq","VADDAi","VMADDAi","VSUBAq","VMSUBAq","VSUBAi","VMSUBAi",
            "VADDA","VMADDA","VMULA",NULL,"VSUBA","VMSUBA","VOPMULA","VNOP",
            "VMOVE","VMR32",NULL,NULL,"VLQI","VSQI","VLQD","VSQD",
            "VDIV","VSQRT","VRSQRT","VWAITQ","VMTIR","VMFIR","VILWR","VISWR",
            "VRNEXT","VRGET","VRINIT","VRXOR"
        };
        if (sub < 68u && kS2[sub]) { snprintf(out, 20, "%s", kS2[sub]); return; }
    } else if (b == 192u) { snprintf(out, 20, "CFC2"); return; }
    else if (b == 193u) { snprintf(out, 20, "CTC2"); return; }
    else if (b == 194u) { snprintf(out, 20, "QMFC2/QMTC2"); return; }
    snprintf(out, 20, "cop2_%03u", b);
}

static void mmi_bucket_name(u32 b, char out[20]) {
    if (b < 64u) {
        switch (b) {
        case 0x00u: snprintf(out, 20, "MADD"); return;
        case 0x01u: snprintf(out, 20, "MADDU"); return;
        case 0x04u: snprintf(out, 20, "PLZCW"); return;
        case 0x10u: snprintf(out, 20, "MFHI1"); return;
        case 0x11u: snprintf(out, 20, "MTHI1"); return;
        case 0x12u: snprintf(out, 20, "MFLO1"); return;
        case 0x13u: snprintf(out, 20, "MTLO1"); return;
        case 0x18u: snprintf(out, 20, "MULT1"); return;
        case 0x19u: snprintf(out, 20, "MULTU1"); return;
        case 0x1Au: snprintf(out, 20, "DIV1"); return;
        case 0x1Bu: snprintf(out, 20, "DIVU1"); return;
        case 0x20u: snprintf(out, 20, "MADD1"); return;
        case 0x21u: snprintf(out, 20, "MADDU1"); return;
        case 0x30u: snprintf(out, 20, "PMFHL"); return;
        case 0x31u: snprintf(out, 20, "PMTHL"); return;
        case 0x34u: snprintf(out, 20, "PSLLH"); return;
        case 0x36u: snprintf(out, 20, "PSRLH"); return;
        case 0x37u: snprintf(out, 20, "PSRAH"); return;
        case 0x3Cu: snprintf(out, 20, "PSLLW"); return;
        case 0x3Eu: snprintf(out, 20, "PSRLW"); return;
        case 0x3Fu: snprintf(out, 20, "PSRAW"); return;
        default: break;
        }
    } else if (b < 96u) {
        static const char *const kM0[32] = {
            "PADDW","PSUBW","PCGTW","PMAXW","PADDH","PSUBH","PCGTH","PMAXH",
            "PADDB","PSUBB","PCGTB",NULL,NULL,NULL,NULL,NULL,
            "PADDSW","PSUBSW","PEXTLW","PPACW","PADDSH","PSUBSH","PEXTLH","PPACH",
            "PADDSB","PSUBSB","PEXTLB","PPACB",NULL,NULL,"PEXT5","PPAC5"
        };
        if (kM0[b - 64u]) { snprintf(out, 20, "%s", kM0[b - 64u]); return; }
    } else if (b < 128u) {
        static const char *const kM2[32] = {
            "PMADDW",NULL,"PSLLVW","PSRLVW","PMSUBW",NULL,NULL,NULL,
            "PMFHI","PMFLO","PINTH",NULL,"PMULTW","PDIVW","PCPYLD",NULL,
            "PMADDH","PHMADH","PAND","PXOR","PMSUBH","PHMSBH",NULL,NULL,
            NULL,NULL,"PEXEH","PREVH","PMULTH","PDIVBW","PEXEW","PROT3W"
        };
        if (kM2[b - 96u]) { snprintf(out, 20, "%s", kM2[b - 96u]); return; }
    } else if (b < 160u) {
        static const char *const kM1[32] = {
            NULL,"PABSW","PCEQW","PMINW","PADSBH","PABSH","PCEQH","PMINH",
            NULL,NULL,"PCEQB",NULL,NULL,NULL,NULL,NULL,
            "PADDUW","PSUBUW","PEXTUW",NULL,"PADDUH","PSUBUH","PEXTUH",NULL,
            "PADDUB","PSUBUB","PEXTUB","QFSRV",NULL,NULL,NULL,NULL
        };
        if (kM1[b - 128u]) { snprintf(out, 20, "%s", kM1[b - 128u]); return; }
    } else if (b < 192u) {
        static const char *const kM3[32] = {
            "PMADDUW",NULL,NULL,"PSRAVW",NULL,NULL,NULL,NULL,
            "PMTHI","PMTLO","PINTEH",NULL,"PMULTUW","PDIVUW","PCPYUD",NULL,
            NULL,NULL,"POR","PNOR",NULL,NULL,NULL,NULL,
            NULL,NULL,"PEXCH","PCPYH",NULL,NULL,"PEXCW",NULL
        };
        if (kM3[b - 160u]) { snprintf(out, 20, "%s", kM3[b - 160u]); return; }
    }
    snprintf(out, 20, "mmi_%03u", b);
}

/* ---- Helper Wrappers Exposed Through x22 ---- */

static u8   h_r8(u32 a) { JIT_PROF_INC(slow_mem_calls); return ps2_r8(a); }
static u16  h_r16(u32 a) { JIT_PROF_INC(slow_mem_calls); return ps2_r16(a); }
static u32  h_r32(u32 a) { JIT_PROF_INC(slow_mem_calls); return ps2_r32(a); }
static u64  h_r64(u32 a) { JIT_PROF_INC(slow_mem_calls); return ps2_r64(a); }
static void h_r128(ps2_reg128 *d, u32 a) { JIT_PROF_INC(slow_mem_calls); ps2_r128(d, a); }
static void h_w8(u32 a, u8 v) { JIT_PROF_INC(slow_mem_calls); ps2_w8(a, v); }
static void h_w16(u32 a, u16 v) { JIT_PROF_INC(slow_mem_calls); ps2_w16(a, v); }
static void h_w32(u32 a, u32 v) { JIT_PROF_INC(slow_mem_calls); ps2_w32(a, v); }
static void h_w64(u32 a, u64 v) { JIT_PROF_INC(slow_mem_calls); ps2_w64(a, v); }
static void h_w128(u32 a, const ps2_reg128 *v) { JIT_PROF_INC(slow_mem_calls); ps2_w128(a, v); }

static u32  h_lwl(u32 a, u32 old) { JIT_PROF_INC(unaligned_calls); return ps2_lwl(a, old); }
static u32  h_lwr(u32 a, u32 old) { JIT_PROF_INC(unaligned_calls); return ps2_lwr(a, old); }
static void h_swl(u32 a, u32 val) { JIT_PROF_INC(unaligned_calls); ps2_swl(a, val); }
static void h_swr(u32 a, u32 val) { JIT_PROF_INC(unaligned_calls); ps2_swr(a, val); }
static u64  h_ldl(u32 a, u64 old) { JIT_PROF_INC(unaligned_calls); return ps2_ldl(a, old); }
static u64  h_ldr(u32 a, u64 old) { JIT_PROF_INC(unaligned_calls); return ps2_ldr(a, old); }
static void h_sdl(u32 a, u64 val) { JIT_PROF_INC(unaligned_calls); ps2_sdl(a, val); }
static void h_sdr(u32 a, u64 val) { JIT_PROF_INC(unaligned_calls); ps2_sdr(a, val); }

static void h_div_s(ps2_ctx *ctx, int pipe, s32 a, s32 b) {
    JIT_PROF_INC(div_calls);
    ps2_div(&ctx->lo, &ctx->hi, pipe, a, b);
}

static void h_div_u(ps2_ctx *ctx, int pipe, u32 a, u32 b) {
    JIT_PROF_INC(div_calls);
    ps2_divu(&ctx->lo, &ctx->hi, pipe, a, b);
}

static float h_fdiv(float a, float b) {
    JIT_PROF_INC(fp_helper_calls);
    return ps2_fdiv(a, b);
}

static float h_fsqrt(float a) {
    JIT_PROF_INC(fp_helper_calls);
    return ps2_fsqrt(a);
}

static float h_frsqrt(float a, float b) {
    JIT_PROF_INC(fp_helper_calls);
    return ps2_frsqrt(a, b);
}

static u32 h_fclamp_bits(u32 u) {
    JIT_PROF_INC(fclamp_slow_calls);
    if ((u & 0x7FFFFFFFu) > 0x7F800000u) return PS2_FMAX_U;
    if ((u & 0x7F800000u) == 0x7F800000u) return (u & 0x80000000u) | PS2_FMAX_U;
    if ((u & 0x7F800000u) == 0u) return u & 0x80000000u;
    return u;
}

static u32 h_cvt_w_s(float a) {
    JIT_PROF_INC(fp_helper_calls);
    return (u32)ps2_cvt_w_s(a);
}

static u32 h_cfc1(ps2_ctx *ctx, int reg) {
    JIT_PROF_INC(fp_helper_calls);
    return ps2_cfc1(ctx, reg);
}

static void h_ctc1(ps2_ctx *ctx, int reg, u32 val) {
    JIT_PROF_INC(fp_helper_calls);
    ps2_ctc1(ctx, reg, val);
}

static void h_exec_cop2(ps2_ctx *ctx, u32 pc, u32 w) {
    if (PS2_UNLIKELY(atomic_load_explicit(&g_prof_active, memory_order_relaxed))) {
        __atomic_fetch_add(&g_prof.cop2_calls, 1ull, __ATOMIC_RELAXED);
        u32 b = cop2_prof_bucket(w);
        if (b < JIT_COP2_HIST_N)
            __atomic_fetch_add(&g_prof.cop2_hist[b], 1ull, __ATOMIC_RELAXED);
    }
    ps2_r5900_exec_cop2(ctx, pc, w);
}

static void h_exec_mmi(ps2_ctx *ctx, u32 pc, u32 w) {
    if (PS2_UNLIKELY(atomic_load_explicit(&g_prof_active, memory_order_relaxed))) {
        __atomic_fetch_add(&g_prof.mmi_calls, 1ull, __ATOMIC_RELAXED);
        u32 b = mmi_prof_bucket(w);
        if (b < JIT_MMI_HIST_N)
            __atomic_fetch_add(&g_prof.mmi_hist[b], 1ull, __ATOMIC_RELAXED);
    }
    ps2_r5900_exec_mmi(ctx, pc, w);
}

static void h_vu0_advance(ps2_ctx *ctx, u32 slots) {
    JIT_PROF_INC(vu0_adv_calls);
    ps2_vu0_advance(ctx, slots);
}

static void h_vu0_clamp_mac(ps2_ctx *ctx, ps2_vf *v, u32 dest) {
    JIT_PROF_INC(fclamp_slow_calls);
    u32 mac = 0u;
    for (int i = 0; i < 4; i++) {
        int bit = 3 - i;
        double d = (double)v->f[i];
        double a = (d < 0.0) ? -d : d;
        float fc = ps2_fclamp(d);
        if ((dest >> bit) & 1u) {
            u32 u;
            memcpy(&u, &v->f[i], 4);
            if (d != d) {
                /* NaN: ps2_fclamp returns +FMAX_U; preserve sign/overflow flags safely */
                mac |= 1u << (bit + 12);
            } else {
                if (a == 0.0 || a < 0x1p-126) mac |= 1u << bit;
                if (u & 0x80000000u)          mac |= 1u << (bit + 4);
                if (a != 0.0 && a < 0x1p-126) mac |= 1u << (bit + 8);
                if (a > 0x1.fffffep127)       mac |= 1u << (bit + 12);
            }
        }
        v->f[i] = fc;
    }
    ctx->vu0_flags[ctx->vu0_flag_slot].mac = mac;
    ctx->vu0_flag_pending |= 1u << ctx->vu0_flag_slot;
}

static void h_vu0_ftoi_slow(ps2_vf *v) {
    for (int i = 0; i < 4; i++) {
        v->s[i] = ps2_cvt_w_s(v->f[i]);
    }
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
    JIT_PROF_INC(preempt_calls);
#if PS2_TRACE_CALLS
    ps2_trace_ring[ps2_trace_pos++ & (PS2_TRACE_RING - 1u)] = pc;
#endif
    ps2_loop_service();
    ps2_preempt();
}

static void h_call_override(ps2_ctx *ctx, u32 slot_idx) {
    u32 pc = g_text_lo + (slot_idx << 2);
    JIT_PROF_INC(override_calls);
    PS2_ENTER(pc);
    if (g_override_tbl && slot_idx < g_slot_count && g_override_tbl[slot_idx]) {
        g_override_tbl[slot_idx](ctx);
    }
}

static void h_call_hook(ps2_ctx *ctx, u32 slot_idx) {
    JIT_PROF_INC(hook_calls);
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
    .fdiv = h_fdiv,
    .fsqrt = h_fsqrt,
    .frsqrt = h_frsqrt,
    .fclamp_bits = h_fclamp_bits,
    .cvt_w_s = h_cvt_w_s,
    .cfc1 = h_cfc1,
    .ctc1 = h_ctc1,
    .cop0_read = ps2_cop0_read,
    .cop0_write = ps2_cop0_write,
    .eret = ps2_eret,
    .tlb_op = ps2_tlb_op,
    .exec_cop2 = h_exec_cop2,
    .exec_mmi = h_exec_mmi,
    .vu0_advance = h_vu0_advance,
    .vu0_clamp_mac = h_vu0_clamp_mac,
    .vu0_ftoi_slow = h_vu0_ftoi_slow,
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
        (u32)sizeof(jit_rt_cfg),
        (u32)g_page_size,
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
        OFF_VU0_ACC,
        OFF_VU0_VI(1),
        OFF_VU0_Q,
        OFF_VU0_P,
        OFF_VU0_I,
        OFF_VU0_R,
        OFF_VU0_STATUS,
        OFF_VU0_MAC,
        OFF_VU0_CLIP,
        OFF_VU0_CMSAR,
        OFF_VU0_CC,
        OFF_VU0_FLAGS,
        OFF_VU0_FLAG_SLOT,
        OFF_VU0_FLAG_PENDING,
        OFF_H(preempt),
        OFF_H(call_override),
        OFF_H(call_hook),
        OFF_H(vu0_clamp_mac),
        OFF_H(vu0_ftoi_slow),
    };
    for (size_t i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
        h ^= vals[i];
        h *= 0x01000193u;
    }
    for (u32 i = 0; i < JIT_STUB_COUNT; i++) {
        h ^= g_stubs.off[i];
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

static void emit_stub_call(jit_emit_ctx *j, int in_cold, u32 stub_id) {
    a64_buf *b = in_cold ? &j->cold : &j->hot;
    u32 idx = b->len;
    a64_bl(b, 0);
    if (j->n_stub_relocs < JIT_MAX_FIXUPS) {
        j->stub_relocs[j->n_stub_relocs].idx = (u16)idx;
        j->stub_relocs[j->n_stub_relocs].in_cold = (u8)in_cold;
        j->stub_relocs[j->n_stub_relocs].stub_id = (u8)stub_id;
        j->n_stub_relocs++;
    } else {
        j->overflow = 1;
    }
}

static void emit_cold_cbnz(jit_emit_ctx *j, u32 rt, u32 cold_off) {
    u32 idx = a64_cbnz(&j->hot, 0, rt, 0);
    if (j->n_cold_fixups < JIT_MAX_FIXUPS) {
        j->cold_fixups[j->n_cold_fixups].hot_idx = idx;
        j->cold_fixups[j->n_cold_fixups].cold_off = cold_off;
        j->cold_fixups[j->n_cold_fixups].kind = 0;
        j->n_cold_fixups++;
    } else {
        j->overflow = 1;
    }
}

static void emit_cold_bcond(jit_emit_ctx *j, u32 cond, u32 cold_off) {
    u32 idx = a64_b_cond(&j->hot, cond, 0);
    if (j->n_cold_fixups < JIT_MAX_FIXUPS) {
        j->cold_fixups[j->n_cold_fixups].hot_idx = idx;
        j->cold_fixups[j->n_cold_fixups].cold_off = cold_off;
        j->cold_fixups[j->n_cold_fixups].kind = 1;
        j->n_cold_fixups++;
    } else {
        j->overflow = 1;
    }
}

static u32 emit_cold_b(jit_emit_ctx *j, u32 cold_off) {
    u32 idx = a64_b(&j->hot, 0);
    if (j->n_cold_fixups < JIT_MAX_FIXUPS) {
        j->cold_fixups[j->n_cold_fixups].hot_idx = idx;
        j->cold_fixups[j->n_cold_fixups].cold_off = cold_off;
        j->cold_fixups[j->n_cold_fixups].kind = 2;
        j->n_cold_fixups++;
    } else {
        j->overflow = 1;
    }
    return idx;
}

static void emit_ret_b(jit_emit_ctx *j, u32 hot_target) {
    u32 idx = a64_b(&j->cold, 0);
    if (j->n_ret_fixups < JIT_MAX_FIXUPS) {
        j->ret_fixups[j->n_ret_fixups].cold_idx = idx;
        j->ret_fixups[j->n_ret_fixups].hot_target = hot_target;
        j->n_ret_fixups++;
    } else {
        j->overflow = 1;
    }
}

static void emit_flush_vu0(jit_emit_ctx *j, u32 *ee_slots) {
    a64_buf *b = &j->hot;
    u32 s = *ee_slots;
    if (s == 0u) return;
    if (s > 5u) s = 5u;
    *ee_slots = 0u;

    a64_ldr_w(b, A64_X1, REG_CTX, OFF_VU0_FLAG_PENDING);
    u32 skip = a64_cbz(b, 0, A64_X1, 0);
    a64_mov_imm32(b, A64_X2, s);
    emit_stub_call(j, 0, STUB_VU0_ADVANCE);
    a64_patch_cbz(b, skip, b->len);
}

static void emit_eff_addr(a64_buf *b, int rs, s32 simm, u32 wd) {
    emit_load_gpr32(b, wd, rs);
    emit_add_s32(b, wd, wd, simm);
}

static void emit_load_mem(jit_emit_ctx *j, int rs, s32 simm, int rt, int size_bytes, int sign_ext,
                          int to_fpr, int to_vf) {
    a64_buf *b = &j->hot;
    u32 stub_id = STUB_MEM_R32S;
    switch (size_bytes) {
    case 1:  stub_id = sign_ext ? STUB_MEM_R8S : STUB_MEM_R8U; break;
    case 2:  stub_id = sign_ext ? STUB_MEM_R16S : STUB_MEM_R16U; break;
    case 4:  stub_id = (sign_ext && !to_fpr) ? STUB_MEM_R32S : STUB_MEM_R32U; break;
    case 8:  stub_id = STUB_MEM_R64; break;
    case 16: stub_id = STUB_MEM_R128; break;
    }

    emit_eff_addr(b, rs, simm, A64_X0);
    if (size_bytes == 16) {
        a64_mov_imm32(b, A64_X1, 15u);
        a64_bic_reg(b, 0, A64_X0, A64_X0, A64_X1);
    }

    u32 cold_off = j->cold.len;
    a64_lsr_imm(b, 0, A64_X4, A64_X0, 25u);
    emit_cold_cbnz(j, A64_X4, cold_off);

    /* Fast path: RDRAM [x20, x0] -> x1 (or q0) */
    switch (size_bytes) {
    case 1:
        if (sign_ext) a64_ldrsb_x_reg(b, A64_X1, REG_RAM, A64_X0);
        else a64_ldrb_reg(b, A64_X1, REG_RAM, A64_X0);
        break;
    case 2:
        if (sign_ext) a64_ldrsh_x_reg(b, A64_X1, REG_RAM, A64_X0);
        else a64_ldrh_reg(b, A64_X1, REG_RAM, A64_X0);
        break;
    case 4:
        if (sign_ext && !to_fpr) a64_ldrsw_x_reg(b, A64_X1, REG_RAM, A64_X0);
        else a64_ldr_w_reg(b, A64_X1, REG_RAM, A64_X0);
        break;
    case 8:
        a64_ldr_x_reg(b, A64_X1, REG_RAM, A64_X0);
        break;
    case 16:
        a64_ldr_q_reg(b, 0, REG_RAM, A64_X0);
        break;
    }

    /* Resume: store x1 (or q0) into destination register */
    u32 resume_idx = b->len;
    if (size_bytes == 16) {
        if (to_vf) a64_str_q(b, 0, REG_CTX, OFF_VU0_VF(rt));
        else if (rt != 0) a64_str_q(b, 0, REG_CTX, OFF_R(rt));
    } else if (to_fpr) {
        a64_str_w(b, A64_X1, REG_CTX, OFF_F(rt));
    } else {
        emit_store_gpr64(b, rt, A64_X1);
    }

    /* Cold path: call mirror/SPR/MMIO stub -> resume */
    emit_stub_call(j, 1, stub_id);
    emit_ret_b(j, resume_idx);
}

static void emit_store_mem(jit_emit_ctx *j, int rs, s32 simm, int rt, int size_bytes,
                           int from_fpr, int from_vf) {
    a64_buf *b = &j->hot;
    u32 stub_id = STUB_MEM_W32;
    switch (size_bytes) {
    case 1:  stub_id = STUB_MEM_W8; break;
    case 2:  stub_id = STUB_MEM_W16; break;
    case 4:  stub_id = STUB_MEM_W32; break;
    case 8:  stub_id = STUB_MEM_W64; break;
    case 16: stub_id = STUB_MEM_W128; break;
    }

    emit_eff_addr(b, rs, simm, A64_X0);
    if (size_bytes == 16) {
        a64_mov_imm32(b, A64_X1, 15u);
        a64_bic_reg(b, 0, A64_X0, A64_X0, A64_X1);
    }

    /* Preload store value into x1/w1 or q0 so cold stub sees identical args */
    switch (size_bytes) {
    case 1:
    case 2:
        emit_load_gpr32(b, A64_X1, rt);
        break;
    case 4:
        if (from_fpr) a64_ldr_w(b, A64_X1, REG_CTX, OFF_F(rt));
        else emit_load_gpr32(b, A64_X1, rt);
        break;
    case 8:
        emit_load_gpr64(b, A64_X1, rt);
        break;
    case 16:
        if (from_vf) a64_ldr_q(b, 0, REG_CTX, OFF_VU0_VF(rt));
        else if (rt == 0) a64_fmov_s_w(b, 0, A64_XZR);
        else a64_ldr_q(b, 0, REG_CTX, OFF_R(rt));
        break;
    }

    u32 cold_off = j->cold.len;
    a64_lsr_imm(b, 0, A64_X4, A64_X0, 25u);
    emit_cold_cbnz(j, A64_X4, cold_off);

    /* Fast path: RDRAM [x20, x0] */
    switch (size_bytes) {
    case 1:  a64_strb_reg(b, A64_X1, REG_RAM, A64_X0); break;
    case 2:  a64_strh_reg(b, A64_X1, REG_RAM, A64_X0); break;
    case 4:  a64_str_w_reg(b, A64_X1, REG_RAM, A64_X0); break;
    case 8:  a64_str_x_reg(b, A64_X1, REG_RAM, A64_X0); break;
    case 16: a64_str_q_reg(b, 0, REG_RAM, A64_X0); break;
    }

    u32 resume_idx = b->len;
    emit_stub_call(j, 1, stub_id);
    emit_ret_b(j, resume_idx);
}

static void emit_unaligned_load32(jit_emit_ctx *j, int rs, s32 simm, int rt, int is_lwr) {
    if (rt == 0) return;
    emit_eff_addr(&j->hot, rs, simm, A64_X0);
    emit_load_gpr32(&j->hot, A64_X1, rt);
    emit_stub_call(j, 0, is_lwr ? STUB_LWR : STUB_LWL);
    emit_store_gpr64(&j->hot, rt, A64_X0); /* stub sign-extends x0 */
}

static void emit_unaligned_store32(jit_emit_ctx *j, int rs, s32 simm, int rt, int is_swr) {
    emit_eff_addr(&j->hot, rs, simm, A64_X0);
    emit_load_gpr32(&j->hot, A64_X1, rt);
    emit_stub_call(j, 0, is_swr ? STUB_SWR : STUB_SWL);
}

static void emit_unaligned_load64(jit_emit_ctx *j, int rs, s32 simm, int rt, int is_ldr) {
    if (rt == 0) return;
    emit_eff_addr(&j->hot, rs, simm, A64_X0);
    emit_load_gpr64(&j->hot, A64_X1, rt);
    emit_stub_call(j, 0, is_ldr ? STUB_LDR : STUB_LDL);
    emit_store_gpr64(&j->hot, rt, A64_X0);
}

static void emit_unaligned_store64(jit_emit_ctx *j, int rs, s32 simm, int rt, int is_sdr) {
    emit_eff_addr(&j->hot, rs, simm, A64_X0);
    emit_load_gpr64(&j->hot, A64_X1, rt);
    emit_stub_call(j, 0, is_sdr ? STUB_SDR : STUB_SDL);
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

static void emit_fclamp_s0(jit_emit_ctx *j) {
    a64_buf *b = &j->hot;
    a64_fmov_w_s(b, A64_X0, 0);
    a64_ubfx(b, 0, A64_X1, A64_X0, 23u, 8u);
    a64_cmp_imm(b, 0, A64_X1, 255u);
    u32 cold_off = j->cold.len;
    emit_cold_bcond(j, A64_EQ, cold_off);
    u32 resume_idx = b->len;
    emit_stub_call(j, 1, STUB_FCLAMP_S0);
    emit_ret_b(j, resume_idx);
}

static void emit_cop1_insn(jit_emit_ctx *j, u32 pc, u32 w) {
    a64_buf *b = &j->hot;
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
            emit_fclamp_s0(j);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x01: /* SUB.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fsub_s(b, 0, 0, 1);
            emit_fclamp_s0(j);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x02: /* MUL.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fmul_s(b, 0, 0, 1);
            emit_fclamp_s0(j);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x03: /* DIV.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            emit_stub_call(j, 0, STUB_FDIV);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x04: /* SQRT.S (uses ft) */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(ft));
            emit_stub_call(j, 0, STUB_FSQRT);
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
            emit_stub_call(j, 0, STUB_FRSQRT);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x18: /* ADDA.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fadd_s(b, 0, 0, 1);
            emit_fclamp_s0(j);
            a64_str_s(b, 0, REG_CTX, OFF_ACC);
            return;
        case 0x19: /* SUBA.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fsub_s(b, 0, 0, 1);
            emit_fclamp_s0(j);
            a64_str_s(b, 0, REG_CTX, OFF_ACC);
            return;
        case 0x1A: /* MULA.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fmul_s(b, 0, 0, 1);
            emit_fclamp_s0(j);
            a64_str_s(b, 0, REG_CTX, OFF_ACC);
            return;
        case 0x1C: /* MADD.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fmul_s(b, 0, 0, 1);
            emit_fclamp_s0(j);
            a64_ldr_s(b, 1, REG_CTX, OFF_ACC);
            a64_fadd_s(b, 0, 1, 0);
            emit_fclamp_s0(j);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x1D: /* MSUB.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fmul_s(b, 0, 0, 1);
            emit_fclamp_s0(j);
            a64_ldr_s(b, 1, REG_CTX, OFF_ACC);
            a64_fsub_s(b, 0, 1, 0);
            emit_fclamp_s0(j);
            a64_str_s(b, 0, REG_CTX, OFF_F(fd));
            return;
        case 0x1E: /* MADDA.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fmul_s(b, 0, 0, 1);
            emit_fclamp_s0(j);
            a64_ldr_s(b, 1, REG_CTX, OFF_ACC);
            a64_fadd_s(b, 0, 1, 0);
            emit_fclamp_s0(j);
            a64_str_s(b, 0, REG_CTX, OFF_ACC);
            return;
        case 0x1F: /* MSUBA.S */
            a64_ldr_s(b, 0, REG_CTX, OFF_F(fs));
            a64_ldr_s(b, 1, REG_CTX, OFF_F(ft));
            a64_fmul_s(b, 0, 0, 1);
            emit_fclamp_s0(j);
            a64_ldr_s(b, 1, REG_CTX, OFF_ACC);
            a64_fsub_s(b, 0, 1, 0);
            emit_fclamp_s0(j);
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

static void emit_vu0_store(a64_buf *b, u32 reg_off, int is_vf0, u32 dest) {
    if (is_vf0 || dest == 0u) return;
    if (dest == 0xFu) {
        a64_str_q(b, 0, REG_CTX, reg_off);
        return;
    }
    if (dest == 0xCu) {
        a64_str_d(b, 0, REG_CTX, reg_off);
        return;
    }
    if (dest == 0xEu) {
        a64_str_d(b, 0, REG_CTX, reg_off);
        a64_umov_w_s(b, A64_X1, 0, 2u);
        a64_str_w(b, A64_X1, REG_CTX, reg_off + 8u);
        return;
    }
    for (u32 i = 0; i < 4u; i++) {
        if (!((dest >> (3u - i)) & 1u)) continue;
        if (i == 0u) {
            a64_str_s(b, 0, REG_CTX, reg_off);
        } else {
            a64_umov_w_s(b, A64_X1, 0, i);
            a64_str_w(b, A64_X1, REG_CTX, reg_off + i * 4u);
        }
    }
}

/* VU0 arithmetic kinds */
enum {
    VU_ADD = 0,
    VU_SUB,
    VU_MUL,
    VU_MADD,
    VU_MSUB
};

/* Second operand source */
enum {
    VU_SRC_VEC = 0,
    VU_SRC_BC,
    VU_SRC_Q,
    VU_SRC_I
};

static void emit_vu0_arith(jit_emit_ctx *j, int kind, int src_mode, int bc,
                           u32 dest, int to_acc, int fd, int fs, int ft) {
    a64_buf *b = &j->hot;
    a64_ldr_q(b, 1, REG_CTX, OFF_VU0_VF(fs));
    if (src_mode == VU_SRC_VEC) {
        a64_ldr_q(b, 2, REG_CTX, OFF_VU0_VF(ft));
    } else if (src_mode == VU_SRC_BC) {
        a64_ldr_s(b, 2, REG_CTX, OFF_VU0_VF(ft) + (u32)bc * 4u);
        if (kind != VU_MUL && kind != VU_MADD && kind != VU_MSUB) {
            a64_dup_4s_elem(b, 2, 2, 0u);
        }
    } else if (src_mode == VU_SRC_Q) {
        a64_ldr_s(b, 2, REG_CTX, OFF_VU0_Q);
        if (kind != VU_MUL && kind != VU_MADD && kind != VU_MSUB) {
            a64_dup_4s_elem(b, 2, 2, 0u);
        }
    } else { /* VU_SRC_I */
        a64_ldr_s(b, 2, REG_CTX, OFF_VU0_I);
        if (kind != VU_MUL && kind != VU_MADD && kind != VU_MSUB) {
            a64_dup_4s_elem(b, 2, 2, 0u);
        }
    }

    switch (kind) {
    case VU_ADD:
        a64_fadd_4s(b, 0, 1, 2);
        break;
    case VU_SUB:
        a64_fsub_4s(b, 0, 1, 2);
        break;
    case VU_MUL:
        if (src_mode == VU_SRC_VEC) a64_fmul_4s(b, 0, 1, 2);
        else a64_fmul_4s_elem(b, 0, 1, 2, 0u);
        break;
    case VU_MADD:
        /* Non-fused: r = acc + (a * b) matches ps2_fadd(acc, ps2_fmul(a, b)) */
        if (src_mode == VU_SRC_VEC) a64_fmul_4s(b, 0, 1, 2);
        else a64_fmul_4s_elem(b, 0, 1, 2, 0u);
        a64_ldr_q(b, 3, REG_CTX, OFF_VU0_ACC);
        a64_fadd_4s(b, 0, 3, 0);
        break;
    case VU_MSUB:
        if (src_mode == VU_SRC_VEC) a64_fmul_4s(b, 0, 1, 2);
        else a64_fmul_4s_elem(b, 0, 1, 2, 0u);
        a64_ldr_q(b, 3, REG_CTX, OFF_VU0_ACC);
        a64_fsub_4s(b, 0, 3, 0);
        break;
    }

    a64_mov_imm32(b, A64_X0, dest);
    emit_stub_call(j, 0, STUB_VU0_MACFLAG);
    if (to_acc) {
        emit_vu0_store(b, OFF_VU0_ACC, 0, dest);
    } else {
        emit_vu0_store(b, OFF_VU0_VF(fd), (fd == 0), dest);
    }
}

static void emit_cop2_insn(jit_emit_ctx *j, u32 pc, u32 w) {
    a64_buf *b = &j->hot;
    int rs = (int)((w >> 21) & 0x1Fu);
    int rt = (int)((w >> 16) & 0x1Fu);
    int rd = (int)((w >> 11) & 0x1Fu);
    int sa = (int)((w >> 6)  & 0x1Fu);
    u32 funct = w & 0x3Fu;
    u32 dest = (w >> 21) & 0xFu;
    int fs = rd, ft = rt, fd = sa;

    if (rs == 0x01) { /* QMFC2 */
        if (rt != 0) {
            a64_ldr_q(b, 0, REG_CTX, OFF_VU0_VF(fs));
            a64_str_q(b, 0, REG_CTX, OFF_R(rt));
        }
        return;
    }
    if (rs == 0x02) { /* CFC2 */
        if (fs == 28) goto fallback_cop2; /* vu_fbrst static global */
        if (rt == 0) return;
        if (fs < 16) {
            a64_ldrh_off(b, A64_X0, REG_CTX, OFF_VU0_VI(fs));
            a64_str_x(b, A64_X0, REG_CTX, OFF_R(rt));
            return;
        }
        u32 off = 0u;
        int valid = 1;
        switch (fs) {
        case 16: off = OFF_VU0_STATUS; break;
        case 17: off = OFF_VU0_MAC;    break;
        case 18: off = OFF_VU0_CLIP;   break;
        case 20: off = OFF_VU0_R;      break;
        case 21: off = OFF_VU0_I;      break;
        case 22: off = OFF_VU0_Q;      break;
        case 23: off = OFF_VU0_P;      break;
        case 27: off = OFF_VU0_CMSAR;  break;
        default: valid = 0; break;
        }
        if (valid) {
            a64_ldrsw_off(b, A64_X0, REG_CTX, off);
            a64_str_x(b, A64_X0, REG_CTX, OFF_R(rt));
        } else {
            a64_str_x(b, A64_XZR, REG_CTX, OFF_R(rt));
        }
        return;
    }
    if (rs == 0x05) { /* QMTC2 */
        if (rt == 0) a64_fmov_s_w(b, 0, A64_XZR);
        else a64_ldr_q(b, 0, REG_CTX, OFF_R(rt));
        a64_str_q(b, 0, REG_CTX, OFF_VU0_VF(fs));
        return;
    }
    if (rs & 0x10) {
        if ((funct & 0x3Cu) == 0x3Cu) {
            u32 sub = (w & 0x3u) | ((w >> 4) & 0x7Cu);
            switch (sub) {
            case 0x00: case 0x01: case 0x02: case 0x03:
                emit_vu0_arith(j, VU_ADD, VU_SRC_BC, (int)(sub & 3u), dest, 1, 0, fs, ft); return;
            case 0x04: case 0x05: case 0x06: case 0x07:
                emit_vu0_arith(j, VU_SUB, VU_SRC_BC, (int)(sub & 3u), dest, 1, 0, fs, ft); return;
            case 0x08: case 0x09: case 0x0A: case 0x0B:
                emit_vu0_arith(j, VU_MADD, VU_SRC_BC, (int)(sub & 3u), dest, 1, 0, fs, ft); return;
            case 0x0C: case 0x0D: case 0x0E: case 0x0F:
                emit_vu0_arith(j, VU_MSUB, VU_SRC_BC, (int)(sub & 3u), dest, 1, 0, fs, ft); return;
            case 0x10: case 0x11: case 0x12: case 0x13: { /* VITOF0/4/12/15 */
                if (ft == 0 || dest == 0u) return;
                static const u32 kInvScale[4] = { 0u, 0x3D800000u, 0x39800000u, 0x38000000u };
                a64_ldr_q(b, 0, REG_CTX, OFF_VU0_VF(fs));
                a64_scvtf_4s(b, 0, 0);
                u32 sc = kInvScale[sub & 3u];
                if (sc != 0u) {
                    a64_mov_imm32(b, A64_X0, sc);
                    a64_fmov_s_w(b, 1, A64_X0);
                    a64_fmul_4s_elem(b, 0, 0, 1, 0u);
                }
                emit_vu0_store(b, OFF_VU0_VF(ft), 0, dest);
                return;
            }
            case 0x14: case 0x15: case 0x16: case 0x17: { /* VFTOI0/4/12/15 */
                if (ft == 0 || dest == 0u) return;
                static const u32 kScale[4] = { 0u, 0x41800000u, 0x45800000u, 0x47000000u };
                a64_ldr_q(b, 0, REG_CTX, OFF_VU0_VF(fs));
                u32 sc = kScale[sub & 3u];
                if (sc != 0u) {
                    a64_mov_imm32(b, A64_X0, sc);
                    a64_fmov_s_w(b, 1, A64_X0);
                    a64_fmul_4s_elem(b, 0, 0, 1, 0u);
                }
                emit_stub_call(j, 0, STUB_VFTOI);
                emit_vu0_store(b, OFF_VU0_VF(ft), 0, dest);
                return;
            }
            case 0x18: case 0x19: case 0x1A: case 0x1B:
                emit_vu0_arith(j, VU_MUL, VU_SRC_BC, (int)(sub & 3u), dest, 1, 0, fs, ft); return;
            case 0x1C: emit_vu0_arith(j, VU_MUL, VU_SRC_Q, 0, dest, 1, 0, fs, 0); return;
            case 0x1D: /* VABS */
                if (ft == 0 || dest == 0u) return;
                a64_ldr_q(b, 0, REG_CTX, OFF_VU0_VF(fs));
                a64_fabs_4s(b, 0, 0);
                emit_vu0_store(b, OFF_VU0_VF(ft), 0, dest);
                return;
            case 0x1E: emit_vu0_arith(j, VU_MUL, VU_SRC_I, 0, dest, 1, 0, fs, 0); return;
            case 0x1F: /* VCLIP */
                a64_ldr_q(b, 0, REG_CTX, OFF_VU0_VF(fs));
                a64_ldr_s(b, 1, REG_CTX, OFF_VU0_VF(ft) + 12u);
                emit_stub_call(j, 0, STUB_VCLIP);
                return;
            case 0x20: emit_vu0_arith(j, VU_ADD, VU_SRC_Q, 0, dest, 1, 0, fs, 0); return;
            case 0x21: emit_vu0_arith(j, VU_MADD, VU_SRC_Q, 0, dest, 1, 0, fs, 0); return;
            case 0x22: emit_vu0_arith(j, VU_ADD, VU_SRC_I, 0, dest, 1, 0, fs, 0); return;
            case 0x23: emit_vu0_arith(j, VU_MADD, VU_SRC_I, 0, dest, 1, 0, fs, 0); return;
            case 0x24: emit_vu0_arith(j, VU_SUB, VU_SRC_Q, 0, dest, 1, 0, fs, 0); return;
            case 0x25: emit_vu0_arith(j, VU_MSUB, VU_SRC_Q, 0, dest, 1, 0, fs, 0); return;
            case 0x26: emit_vu0_arith(j, VU_SUB, VU_SRC_I, 0, dest, 1, 0, fs, 0); return;
            case 0x27: emit_vu0_arith(j, VU_MSUB, VU_SRC_I, 0, dest, 1, 0, fs, 0); return;
            case 0x28: emit_vu0_arith(j, VU_ADD, VU_SRC_VEC, 0, dest, 1, 0, fs, ft); return;
            case 0x29: emit_vu0_arith(j, VU_MADD, VU_SRC_VEC, 0, dest, 1, 0, fs, ft); return;
            case 0x2A: emit_vu0_arith(j, VU_MUL, VU_SRC_VEC, 0, dest, 1, 0, fs, ft); return;
            case 0x2C: emit_vu0_arith(j, VU_SUB, VU_SRC_VEC, 0, dest, 1, 0, fs, ft); return;
            case 0x2D: emit_vu0_arith(j, VU_MSUB, VU_SRC_VEC, 0, dest, 1, 0, fs, ft); return;
            case 0x2F: return; /* VNOP */
            case 0x30: /* VMOVE */
                if (ft == 0 || dest == 0u) return;
                a64_ldr_q(b, 0, REG_CTX, OFF_VU0_VF(fs));
                emit_vu0_store(b, OFF_VU0_VF(ft), 0, dest);
                return;
            case 0x31: /* VMR32 */
                if (ft == 0 || dest == 0u) return;
                a64_ldr_q(b, 0, REG_CTX, OFF_VU0_VF(fs));
                a64_ext_16b(b, 0, 0, 0, 4u);
                emit_vu0_store(b, OFF_VU0_VF(ft), 0, dest);
                return;
            case 0x38: { /* VDIV */
                u32 fsf = (w >> 21) & 3u, ftf = (w >> 23) & 3u;
                a64_ldr_s(b, 0, REG_CTX, OFF_VU0_VF(fs) + fsf * 4u);
                a64_ldr_s(b, 1, REG_CTX, OFF_VU0_VF(ft) + ftf * 4u);
                emit_stub_call(j, 0, STUB_FDIV);
                a64_str_s(b, 0, REG_CTX, OFF_VU0_Q);
                return;
            }
            case 0x39: { /* VSQRT */
                u32 ftf = (w >> 23) & 3u;
                a64_ldr_s(b, 0, REG_CTX, OFF_VU0_VF(ft) + ftf * 4u);
                emit_stub_call(j, 0, STUB_FSQRT);
                a64_str_s(b, 0, REG_CTX, OFF_VU0_Q);
                return;
            }
            case 0x3A: { /* VRSQRT */
                u32 fsf = (w >> 21) & 3u, ftf = (w >> 23) & 3u;
                a64_ldr_s(b, 0, REG_CTX, OFF_VU0_VF(fs) + fsf * 4u);
                a64_ldr_s(b, 1, REG_CTX, OFF_VU0_VF(ft) + ftf * 4u);
                emit_stub_call(j, 0, STUB_FRSQRT);
                a64_str_s(b, 0, REG_CTX, OFF_VU0_Q);
                return;
            }
            case 0x3B: return; /* VWAITQ */
            default: break;
            }
        } else {
            switch (funct) {
            case 0x00: case 0x01: case 0x02: case 0x03:
                emit_vu0_arith(j, VU_ADD, VU_SRC_BC, (int)(funct & 3u), dest, 0, fd, fs, ft); return;
            case 0x04: case 0x05: case 0x06: case 0x07:
                emit_vu0_arith(j, VU_SUB, VU_SRC_BC, (int)(funct & 3u), dest, 0, fd, fs, ft); return;
            case 0x08: case 0x09: case 0x0A: case 0x0B:
                emit_vu0_arith(j, VU_MADD, VU_SRC_BC, (int)(funct & 3u), dest, 0, fd, fs, ft); return;
            case 0x0C: case 0x0D: case 0x0E: case 0x0F:
                emit_vu0_arith(j, VU_MSUB, VU_SRC_BC, (int)(funct & 3u), dest, 0, fd, fs, ft); return;
            case 0x18: case 0x19: case 0x1A: case 0x1B:
                emit_vu0_arith(j, VU_MUL, VU_SRC_BC, (int)(funct & 3u), dest, 0, fd, fs, ft); return;
            case 0x1C: emit_vu0_arith(j, VU_MUL, VU_SRC_Q, 0, dest, 0, fd, fs, 0); return;
            case 0x1E: emit_vu0_arith(j, VU_MUL, VU_SRC_I, 0, dest, 0, fd, fs, 0); return;
            case 0x20: emit_vu0_arith(j, VU_ADD, VU_SRC_Q, 0, dest, 0, fd, fs, 0); return;
            case 0x21: emit_vu0_arith(j, VU_MADD, VU_SRC_Q, 0, dest, 0, fd, fs, 0); return;
            case 0x22: emit_vu0_arith(j, VU_ADD, VU_SRC_I, 0, dest, 0, fd, fs, 0); return;
            case 0x23: emit_vu0_arith(j, VU_MADD, VU_SRC_I, 0, dest, 0, fd, fs, 0); return;
            case 0x24: emit_vu0_arith(j, VU_SUB, VU_SRC_Q, 0, dest, 0, fd, fs, 0); return;
            case 0x25: emit_vu0_arith(j, VU_MSUB, VU_SRC_Q, 0, dest, 0, fd, fs, 0); return;
            case 0x26: emit_vu0_arith(j, VU_SUB, VU_SRC_I, 0, dest, 0, fd, fs, 0); return;
            case 0x27: emit_vu0_arith(j, VU_MSUB, VU_SRC_I, 0, dest, 0, fd, fs, 0); return;
            case 0x28: emit_vu0_arith(j, VU_ADD, VU_SRC_VEC, 0, dest, 0, fd, fs, ft); return;
            case 0x29: emit_vu0_arith(j, VU_MADD, VU_SRC_VEC, 0, dest, 0, fd, fs, ft); return;
            case 0x2A: emit_vu0_arith(j, VU_MUL, VU_SRC_VEC, 0, dest, 0, fd, fs, ft); return;
            case 0x2C: emit_vu0_arith(j, VU_SUB, VU_SRC_VEC, 0, dest, 0, fd, fs, ft); return;
            case 0x2D: emit_vu0_arith(j, VU_MSUB, VU_SRC_VEC, 0, dest, 0, fd, fs, ft); return;
            default: break;
            }
        }
    }

fallback_cop2:
    a64_mov_reg(b, 1, A64_X0, REG_CTX);
    a64_mov_imm32(b, A64_X1, pc);
    a64_mov_imm32(b, A64_X2, w);
    emit_call_helper(b, OFF_H(exec_cop2));
}

static void emit_mmi_insn(a64_buf *b, u32 pc, u32 w) {
    int rs = (int)((w >> 21) & 0x1Fu);
    int rt = (int)((w >> 16) & 0x1Fu);
    int rd = (int)((w >> 11) & 0x1Fu);
    int sa = (int)((w >> 6)  & 0x1Fu);
    u32 funct = w & 0x3Fu;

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

    if (funct == 0x08u) { /* MMI0 */
        int handled = 1;
        switch (sa) {
        case 0x00: case 0x01: case 0x02: case 0x03:
        case 0x04: case 0x05: case 0x06: case 0x07:
        case 0x08: case 0x09: case 0x0A:
        case 0x10: case 0x11: case 0x12: case 0x13:
        case 0x14: case 0x15: case 0x16: case 0x17:
        case 0x18: case 0x19: case 0x1A: case 0x1B:
            break;
        default: handled = 0; break;
        }
        if (handled) {
            if (rd == 0) return;
            a64_ldr_q(b, 0, REG_CTX, OFF_R(rs));
            a64_ldr_q(b, 1, REG_CTX, OFF_R(rt));
            switch (sa) {
            case 0x00: a64_add_v(b, 2, 0, 0, 1); break;     /* PADDW */
            case 0x01: a64_sub_v(b, 2, 0, 0, 1); break;     /* PSUBW */
            case 0x02: a64_cmgt_v(b, 2, 0, 0, 1); break;    /* PCGTW */
            case 0x03: a64_smax_v(b, 2, 0, 0, 1); break;    /* PMAXW */
            case 0x04: a64_add_v(b, 1, 0, 0, 1); break;     /* PADDH */
            case 0x05: a64_sub_v(b, 1, 0, 0, 1); break;     /* PSUBH */
            case 0x06: a64_cmgt_v(b, 1, 0, 0, 1); break;    /* PCGTH */
            case 0x07: a64_smax_v(b, 1, 0, 0, 1); break;    /* PMAXH */
            case 0x08: a64_add_v(b, 0, 0, 0, 1); break;     /* PADDB */
            case 0x09: a64_sub_v(b, 0, 0, 0, 1); break;     /* PSUBB */
            case 0x0A: a64_cmgt_v(b, 0, 0, 0, 1); break;    /* PCGTB */
            case 0x10: a64_sqadd_v(b, 2, 0, 0, 1); break;   /* PADDSW */
            case 0x11: a64_sqsub_v(b, 2, 0, 0, 1); break;   /* PSUBSW */
            case 0x12: a64_zip1_v(b, 2, 0, 1, 0); break;    /* PEXTLW */
            case 0x13: a64_uzp1_v(b, 2, 0, 1, 0); break;    /* PPACW */
            case 0x14: a64_sqadd_v(b, 1, 0, 0, 1); break;   /* PADDSH */
            case 0x15: a64_sqsub_v(b, 1, 0, 0, 1); break;   /* PSUBSH */
            case 0x16: a64_zip1_v(b, 1, 0, 1, 0); break;    /* PEXTLH */
            case 0x17: a64_uzp1_v(b, 1, 0, 1, 0); break;    /* PPACH */
            case 0x18: a64_sqadd_v(b, 0, 0, 0, 1); break;   /* PADDSB */
            case 0x19: a64_sqsub_v(b, 0, 0, 0, 1); break;   /* PSUBSB */
            case 0x1A: a64_zip1_v(b, 0, 0, 1, 0); break;    /* PEXTLB */
            case 0x1B: a64_uzp1_v(b, 0, 0, 1, 0); break;    /* PPACB */
            }
            a64_str_q(b, 0, REG_CTX, OFF_R(rd));
            return;
        }
    } else if (funct == 0x28u) { /* MMI1 */
        int handled = 1;
        switch (sa) {
        case 0x02: case 0x03: case 0x06: case 0x07: case 0x0A:
        case 0x10: case 0x11: case 0x12:
        case 0x14: case 0x15: case 0x16:
        case 0x18: case 0x19: case 0x1A:
            break;
        default: handled = 0; break;
        }
        if (handled) {
            if (rd == 0) return;
            a64_ldr_q(b, 0, REG_CTX, OFF_R(rs));
            a64_ldr_q(b, 1, REG_CTX, OFF_R(rt));
            switch (sa) {
            case 0x02: a64_cmeq_v(b, 2, 0, 0, 1); break;    /* PCEQW */
            case 0x03: a64_smin_v(b, 2, 0, 0, 1); break;    /* PMINW */
            case 0x06: a64_cmeq_v(b, 1, 0, 0, 1); break;    /* PCEQH */
            case 0x07: a64_smin_v(b, 1, 0, 0, 1); break;    /* PMINH */
            case 0x0A: a64_cmeq_v(b, 0, 0, 0, 1); break;    /* PCEQB */
            case 0x10: a64_uqadd_v(b, 2, 0, 0, 1); break;   /* PADDUW */
            case 0x11: a64_uqsub_v(b, 2, 0, 0, 1); break;   /* PSUBUW */
            case 0x12: a64_zip2_v(b, 2, 0, 1, 0); break;    /* PEXTUW */
            case 0x14: a64_uqadd_v(b, 1, 0, 0, 1); break;   /* PADDUH */
            case 0x15: a64_uqsub_v(b, 1, 0, 0, 1); break;   /* PSUBUH */
            case 0x16: a64_zip2_v(b, 1, 0, 1, 0); break;    /* PEXTUH */
            case 0x18: a64_uqadd_v(b, 0, 0, 0, 1); break;   /* PADDUB */
            case 0x19: a64_uqsub_v(b, 0, 0, 0, 1); break;   /* PSUBUB */
            case 0x1A: a64_zip2_v(b, 0, 0, 1, 0); break;    /* PEXTUB */
            }
            a64_str_q(b, 0, REG_CTX, OFF_R(rd));
            return;
        }
    } else if (funct == 0x09u) { /* MMI2 */
        if (sa == 0x0E || sa == 0x12 || sa == 0x13) { /* PCPYLD / PAND / PXOR */
            if (rd == 0) return;
            a64_ldr_q(b, 0, REG_CTX, OFF_R(rs));
            a64_ldr_q(b, 1, REG_CTX, OFF_R(rt));
            if (sa == 0x0E) a64_zip1_v(b, 3, 0, 1, 0);
            else if (sa == 0x12) a64_and_16b(b, 0, 0, 1);
            else a64_eor_16b(b, 0, 0, 1);
            a64_str_q(b, 0, REG_CTX, OFF_R(rd));
            return;
        }
        if (sa == 0x1E) { /* PEXEW */
            if (rd == 0) return;
            a64_ldr_q(b, 0, REG_CTX, OFF_R(rt));
            a64_orr_16b(b, 1, 0, 0);
            a64_ins_s_elem(b, 1, 0u, 0, 2u);
            a64_ins_s_elem(b, 1, 2u, 0, 0u);
            a64_str_q(b, 1, REG_CTX, OFF_R(rd));
            return;
        }
    } else if (funct == 0x29u) { /* MMI3 */
        if (sa == 0x0E || sa == 0x12 || sa == 0x13) { /* PCPYUD / POR / PNOR */
            if (rd == 0) return;
            a64_ldr_q(b, 0, REG_CTX, OFF_R(rs));
            a64_ldr_q(b, 1, REG_CTX, OFF_R(rt));
            if (sa == 0x0E) a64_zip2_v(b, 3, 0, 0, 1); /* rs.ud[1], rt.ud[1] */
            else if (sa == 0x12) a64_orr_16b(b, 0, 0, 1);
            else { a64_orr_16b(b, 0, 0, 1); a64_not_16b(b, 0, 0); }
            a64_str_q(b, 0, REG_CTX, OFF_R(rd));
            return;
        }
        if (sa == 0x1B) { /* PCPYH */
            if (rd == 0) return;
            a64_ldr_q(b, 0, REG_CTX, OFF_R(rt));
            a64_dup_4h_elem(b, 1, 0, 0u);
            a64_dup_4h_elem(b, 2, 0, 4u);
            a64_zip1_v(b, 3, 0, 1, 2);
            a64_str_q(b, 0, REG_CTX, OFF_R(rd));
            return;
        }
    } else if (funct == 0x34u || funct == 0x36u || funct == 0x37u
               || funct == 0x3Cu || funct == 0x3Eu || funct == 0x3Fu) {
        if (rd == 0) return;
        a64_ldr_q(b, 0, REG_CTX, OFF_R(rt));
        if (sa != 0) {
            switch (funct) {
            case 0x34u: a64_shl_8h(b, 0, 0, (u32)(sa & 15)); break;  /* PSLLH */
            case 0x36u: a64_ushr_8h(b, 0, 0, (u32)(sa & 15)); break; /* PSRLH */
            case 0x37u: a64_sshr_8h(b, 0, 0, (u32)(sa & 15)); break; /* PSRAH */
            case 0x3Cu: a64_shl_4s(b, 0, 0, (u32)(sa & 31)); break;  /* PSLLW */
            case 0x3Eu: a64_ushr_4s(b, 0, 0, (u32)(sa & 31)); break; /* PSRLW */
            case 0x3Fu: a64_sshr_4s(b, 0, 0, (u32)(sa & 31)); break; /* PSRAW */
            }
        }
        a64_str_q(b, 0, REG_CTX, OFF_R(rd));
        return;
    }

    a64_mov_reg(b, 1, A64_X0, REG_CTX);
    a64_mov_imm32(b, A64_X1, pc);
    a64_mov_imm32(b, A64_X2, w);
    emit_call_helper(b, OFF_H(exec_mmi));
}

static void emit_single_insn(jit_emit_ctx *j, u32 pc, u32 w, u32 *ee_slots) {
    a64_buf *b = &j->hot;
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

    if (op == 0x12u || op == 0x36u || op == 0x3Eu) {
        emit_flush_vu0(j, ee_slots);
    } else if ((op == 0x00u && (funct == 0x0Cu || funct == 0x0Du || (funct >= 0x30u && funct <= 0x36u)))
               || (op == 0x01u && (rt >= 0x08 && rt <= 0x0E))) {
        emit_flush_vu0(j, ee_slots);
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
    case 0x11u: emit_cop1_insn(j, pc, w); return;
    case 0x12u: emit_cop2_insn(j, pc, w); return;
    case 0x18u: case 0x19u: /* DADDI / DADDIU */
        emit_load_gpr64(b, A64_X0, rs);
        emit_add_s64(b, A64_X0, A64_X0, (s64)simm);
        emit_store_gpr64(b, rt, A64_X0);
        return;
    case 0x1Au: emit_unaligned_load64(j, rs, simm, rt, 0); return;  /* LDL */
    case 0x1Bu: emit_unaligned_load64(j, rs, simm, rt, 1); return;  /* LDR */
    case 0x1Cu: emit_mmi_insn(b, pc, w); return;                    /* MMI */
    case 0x1Eu: emit_load_mem(j, rs, simm, rt, 16, 0, 0, 0); return; /* LQ */
    case 0x1Fu: emit_store_mem(j, rs, simm, rt, 16, 0, 0); return;   /* SQ */
    case 0x20u: emit_load_mem(j, rs, simm, rt, 1, 1, 0, 0); return;  /* LB */
    case 0x21u: emit_load_mem(j, rs, simm, rt, 2, 1, 0, 0); return;  /* LH */
    case 0x22u: emit_unaligned_load32(j, rs, simm, rt, 0); return;   /* LWL */
    case 0x23u: emit_load_mem(j, rs, simm, rt, 4, 1, 0, 0); return;  /* LW */
    case 0x24u: emit_load_mem(j, rs, simm, rt, 1, 0, 0, 0); return;  /* LBU */
    case 0x25u: emit_load_mem(j, rs, simm, rt, 2, 0, 0, 0); return;  /* LHU */
    case 0x26u: emit_unaligned_load32(j, rs, simm, rt, 1); return;   /* LWR */
    case 0x27u: emit_load_mem(j, rs, simm, rt, 4, 0, 0, 0); return;  /* LWU */
    case 0x28u: emit_store_mem(j, rs, simm, rt, 1, 0, 0); return;    /* SB */
    case 0x29u: emit_store_mem(j, rs, simm, rt, 2, 0, 0); return;    /* SH */
    case 0x2Au: emit_unaligned_store32(j, rs, simm, rt, 0); return;  /* SWL */
    case 0x2Bu: emit_store_mem(j, rs, simm, rt, 4, 0, 0); return;    /* SW */
    case 0x2Cu: emit_unaligned_store64(j, rs, simm, rt, 0); return;  /* SDL */
    case 0x2Du: emit_unaligned_store64(j, rs, simm, rt, 1); return;  /* SDR */
    case 0x2Eu: emit_unaligned_store32(j, rs, simm, rt, 1); return;  /* SWR */
    case 0x2Fu: return; /* CACHE */
    case 0x31u: emit_load_mem(j, rs, simm, rt, 4, 0, 1, 0); return;  /* LWC1 */
    case 0x33u: return; /* PREF */
    case 0x36u: emit_load_mem(j, rs, simm, rt, 16, 0, 0, 1); return; /* LQC2 */
    case 0x37u: emit_load_mem(j, rs, simm, rt, 8, 0, 0, 0); return;  /* LD */
    case 0x39u: emit_store_mem(j, rs, simm, rt, 4, 1, 0); return;    /* SWC1 */
    case 0x3Eu: emit_store_mem(j, rs, simm, rt, 16, 0, 1); return;   /* SQC2 */
    case 0x3Fu: emit_store_mem(j, rs, simm, rt, 8, 0, 0); return;    /* SD */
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

static void emit_direct_exit_after_sub(jit_emit_ctx *j, u32 target_pc) {
    if (target_pc < g_text_lo || target_pc >= g_text_hi || (target_pc & 3u) != 0u) {
        a64_mov_imm32(&j->hot, A64_X0, target_pc);
        a64_br(&j->hot, REG_DISPATCH);
        return;
    }
    u32 cold_off = j->cold.len;
    emit_cold_bcond(j, A64_MI, cold_off);
    u32 patch_idx = emit_cold_b(j, cold_off);
    if (j->n_link_sites < 4u) {
        j->link_sites[j->n_link_sites].hot_idx = patch_idx;
        j->link_sites[j->n_link_sites].target_pc = target_pc;
        j->n_link_sites++;
    }
    a64_mov_imm32(&j->cold, A64_X0, target_pc);
    a64_br(&j->cold, REG_DISPATCH);
}

static void emit_direct_exit(jit_emit_ctx *j, u32 target_pc, u32 insns_ran) {
    a64_subs_imm(&j->hot, 0, REG_BUDGET, REG_BUDGET, insns_ran, 0);
    emit_direct_exit_after_sub(j, target_pc);
}

static void finalize_block(jit_emit_ctx *j) {
    a64_buf *hot = &j->hot;
    a64_buf *cold = &j->cold;
    u32 cold_base = hot->len;

    if (cold->len > 0u) {
        if (hot->len + cold->len > JIT_EMIT_BUF_INSNS) {
            j->overflow = 1;
            return;
        }
        memcpy(hot->buf + cold_base, cold->buf, (size_t)cold->len * 4u);
        hot->len = cold_base + cold->len;
        hot->cap = JIT_EMIT_BUF_INSNS;
    }

    for (u32 i = 0; i < j->n_cold_fixups; i++) {
        u32 hi = j->cold_fixups[i].hot_idx;
        u32 tgt = cold_base + j->cold_fixups[i].cold_off;
        if (j->cold_fixups[i].kind == 2) a64_patch_b(hot, hi, tgt);
        else if (j->cold_fixups[i].kind == 1) a64_patch_b_cond(hot, hi, tgt);
        else a64_patch_cbnz(hot, hi, tgt);
    }
    for (u32 i = 0; i < j->n_ret_fixups; i++) {
        u32 ci = cold_base + j->ret_fixups[i].cold_idx;
        a64_patch_b(hot, ci, j->ret_fixups[i].hot_target);
    }
    for (u32 i = 0; i < j->n_stub_relocs; i++) {
        if (j->stub_relocs[i].in_cold) {
            j->stub_relocs[i].idx = (u16)(cold_base + j->stub_relocs[i].idx);
            j->stub_relocs[i].in_cold = 0;
        }
    }
    if (hot->overflow || cold->overflow) j->overflow = 1;
}

static void emit_block(jit_emit_ctx *j, u32 start_pc, int allow_self_loop) {
    a64_buf *b = &j->hot;
    u32 start_idx = (start_pc - g_text_lo) >> 2;
    if (g_override_tbl && start_idx < g_slot_count && g_override_tbl[start_idx]) {
        a64_mov_reg(b, 1, A64_X0, REG_CTX);
        a64_mov_imm32(b, A64_X1, start_idx);
        emit_call_helper(b, OFF_H(call_override));
        a64_ldr_w(b, A64_X0, REG_CTX, OFF_R(31));
        a64_sub_imm(b, 0, REG_BUDGET, REG_BUDGET, 1u, 0);
        a64_br(b, REG_DISPATCH);
        finalize_block(j);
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
        if (b->len + 256u >= b->cap
            || j->cold.len + 128u >= j->cold.cap
            || j->n_cold_fixups + 32u >= JIT_MAX_FIXUPS
            || j->n_ret_fixups + 32u >= JIT_MAX_FIXUPS
            || j->n_stub_relocs + 32u >= JIT_MAX_FIXUPS) {
            emit_flush_vu0(j, &ee_slots);
            emit_direct_exit(j, pc, insn_count);
            finalize_block(j);
            return;
        }

        if (pc >= g_text_hi) {
            emit_flush_vu0(j, &ee_slots);
            emit_direct_exit(j, pc, insn_count);
            finalize_block(j);
            return;
        }
        if (step > 0u) {
            u32 idx = (pc - g_text_lo) >> 2;
            if ((g_override_tbl && idx < g_slot_count && g_override_tbl[idx])
                || (g_hook_tbl && idx < g_slot_count && g_hook_tbl[idx])) {
                emit_flush_vu0(j, &ee_slots);
                emit_direct_exit(j, pc, insn_count);
                finalize_block(j);
                return;
            }
        }

        u32 w = fetch_word(pc);
        ctrl_info ci;
        if (classify_ctrl(pc, w, &ci)) {
            ee_slots++;
            insn_count++;
            emit_flush_vu0(j, &ee_slots);

            if (ci.kind == BR_STATIC_JUMP) {
                if (ci.writes_ra) {
                    a64_mov_imm64(b, A64_X0, (u64)(pc + 8u));
                    a64_str_x(b, A64_X0, REG_CTX, OFF_R(31));
                }
                u32 ds = fetch_word(pc + 4u);
                emit_single_insn(j, pc + 4u, ds, &ee_slots);
                insn_count++;
                emit_flush_vu0(j, &ee_slots);
                emit_direct_exit(j, ci.target, insn_count);
                finalize_block(j);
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
                emit_single_insn(j, pc + 4u, ds, &ee_slots);
                insn_count++;
                emit_flush_vu0(j, &ee_slots);
                emit_exit_to_dispatch(b, 0u, 1, insn_count);
                finalize_block(j);
                return;
            }

            if (ci.kind == BR_BC0) {
                if (ci.is_likely && !ci.static_taken) {
                    emit_direct_exit(j, pc + 8u, insn_count);
                    finalize_block(j);
                    return;
                }
                u32 next_pc = ci.static_taken ? ci.target : (pc + 8u);
                u32 ds = fetch_word(pc + 4u);
                emit_single_insn(j, pc + 4u, ds, &ee_slots);
                insn_count++;
                emit_flush_vu0(j, &ee_slots);
                emit_direct_exit(j, next_pc, insn_count);
                finalize_block(j);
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
                emit_single_insn(j, pc + 4u, ds, &ee_slots);
                insn_count++;
                emit_flush_vu0(j, &ee_slots);

                if (allow_self_loop && !has_entry_hook && ci.target == start_pc) {
                    a64_subs_imm(b, 0, REG_BUDGET, REG_BUDGET, insn_count, 0);
                    u32 cold_off = j->cold.len;
                    emit_cold_bcond(j, A64_MI, cold_off);
                    a64_b(b, -(s32)b->len);
                    a64_mov_imm32(&j->cold, A64_X0, ci.target);
                    a64_br(&j->cold, REG_DISPATCH);
                } else {
                    emit_direct_exit(j, ci.target, insn_count);
                }

                /* Not taken path: delay slot nullified */
                a64_patch_b_cond(b, br_skip, b->len);
                emit_direct_exit(j, pc + 8u, insn_count - 1u);
                finalize_block(j);
                return;
            }

            /* Regular conditional branch */
            u32 cond = emit_branch_cond(b, &ci);
            a64_cset(b, 0, REG_TARGET, cond);

            if (ci.writes_ra) {
                a64_mov_imm64(b, A64_X0, (u64)(pc + 8u));
                a64_str_x(b, A64_X0, REG_CTX, OFF_R(31));
            }
            u32 ds = fetch_word(pc + 4u);
            emit_single_insn(j, pc + 4u, ds, &ee_slots);
            insn_count++;
            emit_flush_vu0(j, &ee_slots);

            a64_subs_imm(b, 0, REG_BUDGET, REG_BUDGET, insn_count, 0);
            u32 br_not_taken = a64_cbz(b, 0, REG_TARGET, 0);
            if (allow_self_loop && !has_entry_hook && ci.target == start_pc) {
                u32 cold_off = j->cold.len;
                emit_cold_bcond(j, A64_MI, cold_off);
                a64_b(b, -(s32)b->len);
                a64_mov_imm32(&j->cold, A64_X0, ci.target);
                a64_br(&j->cold, REG_DISPATCH);
            } else {
                emit_direct_exit_after_sub(j, ci.target);
            }
            a64_patch_cbz(b, br_not_taken, b->len);
            emit_direct_exit_after_sub(j, pc + 8u);
            finalize_block(j);
            return;
        }

        emit_single_insn(j, pc, w, &ee_slots);
        insn_count++;
        pc += 4u;
    }

    emit_flush_vu0(j, &ee_slots);
    emit_direct_exit(j, pc, insn_count);
    finalize_block(j);
}

/* ---- Trampoline & W^X Arena Management ---- */

static size_t page_ceil(size_t sz) {
    return (sz + g_page_size - 1u) & ~(g_page_size - 1u);
}

static void release_arena_locked(void) {
    if (g_arena_rw && g_arena_rw != g_arena) {
        munmap(g_arena_rw, g_arena_cap);
    }
    if (g_arena) {
        munmap(g_arena, g_arena_cap);
    }
    if (g_arena_fd >= 0) {
        close(g_arena_fd);
    }
    g_arena = NULL;
    g_arena_rw = NULL;
    g_arena_fd = -1;
    g_wx_dual_mapped = 0;
}

static int alloc_dual_map_arena(size_t cap, u8 **out_rx, u8 **out_rw, int *out_fd) {
#if defined(__NR_memfd_create) && defined(MFD_CLOEXEC)
    int fd = (int)syscall(__NR_memfd_create, "ac5_jit", MFD_CLOEXEC);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)cap) != 0) {
        close(fd);
        return -1;
    }
    u8 *rw = (u8 *)mmap(NULL, cap, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (rw == MAP_FAILED) {
        close(fd);
        return -1;
    }
    u8 *rx = (u8 *)mmap(NULL, cap, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    if (rx == MAP_FAILED) {
        munmap(rw, cap);
        close(fd);
        return -1;
    }
    *out_rx = rx;
    *out_rw = rw;
    *out_fd = fd;
    return 0;
#else
    (void)cap; (void)out_rx; (void)out_rw; (void)out_fd;
    return -1;
#endif
}

static void emit_stub_mem_load(a64_buf *b, u32 idx_resolve_ms, u32 helper_off,
                               int size_bytes, int sign_ext) {
    a64_mov_reg(b, 1, A64_X9, A64_X30);
    u32 bl_res = a64_bl(b, 0);
    a64_patch_b(b, bl_res, idx_resolve_ms);
    a64_mov_reg(b, 1, A64_X30, A64_X9);
    u32 br_slow = a64_cbnz(b, 0, A64_X4, 0);

    switch (size_bytes) {
    case 1:
        if (sign_ext) a64_ldrsb_x_reg(b, A64_X1, A64_X3, A64_X2);
        else a64_ldrb_reg(b, A64_X1, A64_X3, A64_X2);
        break;
    case 2:
        if (sign_ext) a64_ldrsh_x_reg(b, A64_X1, A64_X3, A64_X2);
        else a64_ldrh_reg(b, A64_X1, A64_X3, A64_X2);
        break;
    case 4:
        if (sign_ext) a64_ldrsw_x_reg(b, A64_X1, A64_X3, A64_X2);
        else a64_ldr_w_reg(b, A64_X1, A64_X3, A64_X2);
        break;
    case 8:
        a64_ldr_x_reg(b, A64_X1, A64_X3, A64_X2);
        break;
    case 16:
        a64_ldr_q_reg(b, 0, A64_X3, A64_X2);
        break;
    }
    a64_ret(b);

    a64_patch_cbnz(b, br_slow, b->len);
    if (size_bytes == 16) {
        a64_sub_imm(b, 1, A64_SP, A64_SP, 32u, 0);
        a64_stp_off(b, A64_X29, A64_X30, A64_SP, 16);
        a64_mov_reg(b, 0, A64_X1, A64_X0);
        a64_add_imm(b, 1, A64_X0, A64_SP, 0u, 0);
        emit_call_helper(b, helper_off);
        a64_ldr_q(b, 0, A64_SP, 0u);
        a64_ldp_off(b, A64_X29, A64_X30, A64_SP, 16);
        a64_add_imm(b, 1, A64_SP, A64_SP, 32u, 0);
        a64_ret(b);
    } else {
        a64_stp_pre(b, A64_X29, A64_X30, A64_SP, -16);
        emit_call_helper(b, helper_off);
        if (size_bytes == 1 && sign_ext) a64_sbfm(b, 1, A64_X1, A64_X0, 0u, 7u);
        else if (size_bytes == 2 && sign_ext) a64_sbfm(b, 1, A64_X1, A64_X0, 0u, 15u);
        else if (size_bytes == 4 && sign_ext) a64_sxtw(b, A64_X1, A64_X0);
        else a64_mov_reg(b, 1, A64_X1, A64_X0);
        a64_ldp_post(b, A64_X29, A64_X30, A64_SP, 16);
        a64_ret(b);
    }
}

static void emit_stub_mem_store(a64_buf *b, u32 idx_resolve_ms, u32 helper_off, int size_bytes) {
    a64_mov_reg(b, 1, A64_X9, A64_X30);
    u32 bl_res = a64_bl(b, 0);
    a64_patch_b(b, bl_res, idx_resolve_ms);
    a64_mov_reg(b, 1, A64_X30, A64_X9);
    u32 br_slow = a64_cbnz(b, 0, A64_X4, 0);

    switch (size_bytes) {
    case 1:  a64_strb_reg(b, A64_X1, A64_X3, A64_X2); break;
    case 2:  a64_strh_reg(b, A64_X1, A64_X3, A64_X2); break;
    case 4:  a64_str_w_reg(b, A64_X1, A64_X3, A64_X2); break;
    case 8:  a64_str_x_reg(b, A64_X1, A64_X3, A64_X2); break;
    case 16: a64_str_q_reg(b, 0, A64_X3, A64_X2); break;
    }
    a64_ret(b);

    a64_patch_cbnz(b, br_slow, b->len);
    if (size_bytes == 16) {
        a64_sub_imm(b, 1, A64_SP, A64_SP, 32u, 0);
        a64_stp_off(b, A64_X29, A64_X30, A64_SP, 16);
        a64_str_q(b, 0, A64_SP, 0u);
        a64_add_imm(b, 1, A64_X1, A64_SP, 0u, 0);
        emit_call_helper(b, helper_off);
        a64_ldp_off(b, A64_X29, A64_X30, A64_SP, 16);
        a64_add_imm(b, 1, A64_SP, A64_SP, 32u, 0);
        a64_ret(b);
    } else {
        a64_stp_pre(b, A64_X29, A64_X30, A64_SP, -16);
        emit_call_helper(b, helper_off);
        a64_ldp_post(b, A64_X29, A64_X30, A64_SP, 16);
        a64_ret(b);
    }
}

static void emit_stub_unaligned(a64_buf *b, u32 idx_resolve_all, u32 helper_off,
                                int is_64, int is_store, int is_right) {
    a64_mov_reg(b, 1, A64_X9, A64_X30);
    u32 bl_res = a64_bl(b, 0);
    a64_patch_b(b, bl_res, idx_resolve_all);
    a64_mov_reg(b, 1, A64_X30, A64_X9);
    u32 br_slow = a64_cbnz(b, 0, A64_X4, 0);

    a64_mov_reg(b, is_64 ? 1 : 0, A64_X8, A64_X1);
    if (!is_64) {
        a64_ubfx(b, 0, A64_X4, A64_X2, 0u, 2u);
        a64_mov_imm32(b, A64_X5, 3u);
        a64_bic_reg(b, 0, A64_X2, A64_X2, A64_X5);
        a64_ldr_w_reg(b, A64_X1, A64_X3, A64_X2);
        a64_movn(b, 0, A64_X7, 0u, 0u);
        if (!is_store) {
            if (!is_right) {
                a64_mov_imm32(b, A64_X5, 3u);
                a64_sub_reg(b, 0, A64_X5, A64_X5, A64_X4);
                a64_lsl_imm(b, 0, A64_X5, A64_X5, 3u);
                a64_add_imm(b, 0, A64_X6, A64_X4, 1u, 0);
                a64_lsl_imm(b, 0, A64_X6, A64_X6, 3u);
                a64_lsrv(b, 1, A64_X7, A64_X7, A64_X6);
                a64_lslv(b, 0, A64_X1, A64_X1, A64_X5);
            } else {
                a64_lsl_imm(b, 0, A64_X5, A64_X4, 3u);
                a64_mov_imm32(b, A64_X6, 4u);
                a64_sub_reg(b, 0, A64_X6, A64_X6, A64_X4);
                a64_lsl_imm(b, 0, A64_X6, A64_X6, 3u);
                a64_lslv(b, 1, A64_X7, A64_X7, A64_X6);
                a64_lsrv(b, 0, A64_X1, A64_X1, A64_X5);
            }
            a64_and_reg(b, 0, A64_X8, A64_X8, A64_X7);
            a64_orr_reg(b, 0, A64_X0, A64_X8, A64_X1);
            a64_sxtw(b, A64_X0, A64_X0);
        } else {
            if (!is_right) {
                a64_mov_imm32(b, A64_X5, 3u);
                a64_sub_reg(b, 0, A64_X5, A64_X5, A64_X4);
                a64_lsl_imm(b, 0, A64_X5, A64_X5, 3u);
                a64_add_imm(b, 0, A64_X6, A64_X4, 1u, 0);
                a64_lsl_imm(b, 0, A64_X6, A64_X6, 3u);
                a64_lslv(b, 1, A64_X7, A64_X7, A64_X6);
                a64_lsrv(b, 0, A64_X8, A64_X8, A64_X5);
            } else {
                a64_lsl_imm(b, 0, A64_X5, A64_X4, 3u);
                a64_mov_imm32(b, A64_X6, 4u);
                a64_sub_reg(b, 0, A64_X6, A64_X6, A64_X4);
                a64_lsl_imm(b, 0, A64_X6, A64_X6, 3u);
                a64_lsrv(b, 1, A64_X7, A64_X7, A64_X6);
                a64_lslv(b, 0, A64_X8, A64_X8, A64_X5);
            }
            a64_and_reg(b, 0, A64_X1, A64_X1, A64_X7);
            a64_orr_reg(b, 0, A64_X1, A64_X1, A64_X8);
            a64_str_w_reg(b, A64_X1, A64_X3, A64_X2);
        }
    } else {
        a64_ubfx(b, 0, A64_X4, A64_X2, 0u, 3u);
        a64_mov_imm32(b, A64_X5, 7u);
        a64_bic_reg(b, 0, A64_X2, A64_X2, A64_X5);
        a64_ldr_x_reg(b, A64_X1, A64_X3, A64_X2);
        a64_movn(b, 1, A64_X7, 0u, 0u);
        if (!is_store) {
            if (!is_right) {
                a64_mov_imm32(b, A64_X5, 7u);
                a64_sub_reg(b, 0, A64_X5, A64_X5, A64_X4);
                a64_lsl_imm(b, 0, A64_X5, A64_X5, 3u);
                a64_add_imm(b, 0, A64_X6, A64_X4, 1u, 0);
                a64_lsl_imm(b, 0, A64_X6, A64_X6, 3u);
                a64_lsrv(b, 1, A64_X7, A64_X7, A64_X6);
                a64_cmp_imm(b, 0, A64_X4, 7u);
                a64_csel(b, 1, A64_X7, A64_XZR, A64_X7, A64_EQ);
                a64_lslv(b, 1, A64_X1, A64_X1, A64_X5);
            } else {
                a64_lsl_imm(b, 0, A64_X5, A64_X4, 3u);
                a64_mov_imm32(b, A64_X6, 8u);
                a64_sub_reg(b, 0, A64_X6, A64_X6, A64_X4);
                a64_lsl_imm(b, 0, A64_X6, A64_X6, 3u);
                a64_lslv(b, 1, A64_X7, A64_X7, A64_X6);
                a64_cmp_imm(b, 0, A64_X4, 0u);
                a64_csel(b, 1, A64_X7, A64_XZR, A64_X7, A64_EQ);
                a64_lsrv(b, 1, A64_X1, A64_X1, A64_X5);
            }
            a64_and_reg(b, 1, A64_X8, A64_X8, A64_X7);
            a64_orr_reg(b, 1, A64_X0, A64_X8, A64_X1);
        } else {
            if (!is_right) {
                a64_mov_imm32(b, A64_X5, 7u);
                a64_sub_reg(b, 0, A64_X5, A64_X5, A64_X4);
                a64_lsl_imm(b, 0, A64_X5, A64_X5, 3u);
                a64_add_imm(b, 0, A64_X6, A64_X4, 1u, 0);
                a64_lsl_imm(b, 0, A64_X6, A64_X6, 3u);
                a64_lslv(b, 1, A64_X7, A64_X7, A64_X6);
                a64_cmp_imm(b, 0, A64_X4, 7u);
                a64_csel(b, 1, A64_X7, A64_XZR, A64_X7, A64_EQ);
                a64_lsrv(b, 1, A64_X8, A64_X8, A64_X5);
            } else {
                a64_lsl_imm(b, 0, A64_X5, A64_X4, 3u);
                a64_mov_imm32(b, A64_X6, 8u);
                a64_sub_reg(b, 0, A64_X6, A64_X6, A64_X4);
                a64_lsl_imm(b, 0, A64_X6, A64_X6, 3u);
                a64_lsrv(b, 1, A64_X7, A64_X7, A64_X6);
                a64_cmp_imm(b, 0, A64_X4, 0u);
                a64_csel(b, 1, A64_X7, A64_XZR, A64_X7, A64_EQ);
                a64_lslv(b, 1, A64_X8, A64_X8, A64_X5);
            }
            a64_and_reg(b, 1, A64_X1, A64_X1, A64_X7);
            a64_orr_reg(b, 1, A64_X1, A64_X1, A64_X8);
            a64_str_x_reg(b, A64_X1, A64_X3, A64_X2);
        }
    }
    a64_ret(b);

    a64_patch_cbnz(b, br_slow, b->len);
    a64_stp_pre(b, A64_X29, A64_X30, A64_SP, -16);
    emit_call_helper(b, helper_off);
    if (!is_store && !is_64) a64_sxtw(b, A64_X0, A64_X0);
    a64_ldp_post(b, A64_X29, A64_X30, A64_SP, 16);
    a64_ret(b);
}

static int emit_page0_trampoline(u8 *rx_arena, u8 *rw_arena, size_t page_sz,
                                 u32 preempt_budget, int dual_mapped, jit_stubs *out_stubs) {
    u32 tmp[1024];
    a64_buf b = { tmp, 0u, (u32)(sizeof(tmp) / sizeof(tmp[0])), 0 };
    memset(out_stubs, 0, sizeof *out_stubs);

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
    a64_ldr_x(&b, REG_SPR, A64_X2, (u32)offsetof(jit_rt_cfg, spr));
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

    /* Internal leaf resolver: w0 = eff (preserved). Clobbers x2..x5.
     * Returns w4 = 0 on hit (x3 = base, x2 = offset), w4 != 0 on miss. */
    u32 idx_resolve_all = b.len;
    a64_lsr_imm(&b, 0, A64_X4, A64_X0, 25u);
    u32 br_chk_ms = a64_cbnz(&b, 0, A64_X4, 0);
    a64_mov_reg(&b, 0, A64_X2, A64_X0);
    a64_mov_reg(&b, 1, A64_X3, REG_RAM);
    a64_ret(&b);

    u32 idx_resolve_ms = b.len;
    a64_lsr_imm(&b, 0, A64_X4, A64_X0, 25u);
    a64_patch_cbnz(&b, br_chk_ms, b.len);
    a64_mov_imm32(&b, A64_X5, 8u);
    a64_bic_reg(&b, 0, A64_X5, A64_X4, A64_X5);
    a64_cmp_imm(&b, 0, A64_X5, 16u);
    u32 br_chk_spr = a64_b_cond(&b, A64_NE, 0);
    a64_ubfx(&b, 0, A64_X2, A64_X0, 0u, 25u);
    a64_mov_reg(&b, 1, A64_X3, REG_RAM);
    a64_mov_reg(&b, 0, A64_X4, A64_XZR);
    a64_ret(&b);

    a64_patch_b_cond(&b, br_chk_spr, b.len);
    a64_mov_imm32(&b, A64_X5, 0x70000000u);
    a64_sub_reg(&b, 0, A64_X2, A64_X0, A64_X5);
    a64_lsr_imm(&b, 0, A64_X4, A64_X2, 14u);
    a64_mov_reg(&b, 1, A64_X3, REG_SPR);
    a64_ret(&b);

    /* Shared memory read stubs */
    out_stubs->off[STUB_MEM_R8S]  = b.len * 4u; emit_stub_mem_load(&b, idx_resolve_ms, OFF_H(r8),   1, 1);
    out_stubs->off[STUB_MEM_R8U]  = b.len * 4u; emit_stub_mem_load(&b, idx_resolve_ms, OFF_H(r8),   1, 0);
    out_stubs->off[STUB_MEM_R16S] = b.len * 4u; emit_stub_mem_load(&b, idx_resolve_ms, OFF_H(r16),  2, 1);
    out_stubs->off[STUB_MEM_R16U] = b.len * 4u; emit_stub_mem_load(&b, idx_resolve_ms, OFF_H(r16),  2, 0);
    out_stubs->off[STUB_MEM_R32S] = b.len * 4u; emit_stub_mem_load(&b, idx_resolve_ms, OFF_H(r32),  4, 1);
    out_stubs->off[STUB_MEM_R32U] = b.len * 4u; emit_stub_mem_load(&b, idx_resolve_ms, OFF_H(r32),  4, 0);
    out_stubs->off[STUB_MEM_R64]  = b.len * 4u; emit_stub_mem_load(&b, idx_resolve_ms, OFF_H(r64),  8, 0);
    out_stubs->off[STUB_MEM_R128] = b.len * 4u; emit_stub_mem_load(&b, idx_resolve_ms, OFF_H(r128), 16, 0);

    /* Shared memory write stubs */
    out_stubs->off[STUB_MEM_W8]   = b.len * 4u; emit_stub_mem_store(&b, idx_resolve_ms, OFF_H(w8),   1);
    out_stubs->off[STUB_MEM_W16]  = b.len * 4u; emit_stub_mem_store(&b, idx_resolve_ms, OFF_H(w16),  2);
    out_stubs->off[STUB_MEM_W32]  = b.len * 4u; emit_stub_mem_store(&b, idx_resolve_ms, OFF_H(w32),  4);
    out_stubs->off[STUB_MEM_W64]  = b.len * 4u; emit_stub_mem_store(&b, idx_resolve_ms, OFF_H(w64),  8);
    out_stubs->off[STUB_MEM_W128] = b.len * 4u; emit_stub_mem_store(&b, idx_resolve_ms, OFF_H(w128), 16);

    /* Shared unaligned memory stubs */
    out_stubs->off[STUB_LWL] = b.len * 4u; emit_stub_unaligned(&b, idx_resolve_all, OFF_H(lwl), 0, 0, 0);
    out_stubs->off[STUB_LWR] = b.len * 4u; emit_stub_unaligned(&b, idx_resolve_all, OFF_H(lwr), 0, 0, 1);
    out_stubs->off[STUB_SWL] = b.len * 4u; emit_stub_unaligned(&b, idx_resolve_all, OFF_H(swl), 0, 1, 0);
    out_stubs->off[STUB_SWR] = b.len * 4u; emit_stub_unaligned(&b, idx_resolve_all, OFF_H(swr), 0, 1, 1);
    out_stubs->off[STUB_LDL] = b.len * 4u; emit_stub_unaligned(&b, idx_resolve_all, OFF_H(ldl), 1, 0, 0);
    out_stubs->off[STUB_LDR] = b.len * 4u; emit_stub_unaligned(&b, idx_resolve_all, OFF_H(ldr), 1, 0, 1);
    out_stubs->off[STUB_SDL] = b.len * 4u; emit_stub_unaligned(&b, idx_resolve_all, OFF_H(sdl), 1, 1, 0);
    out_stubs->off[STUB_SDR] = b.len * 4u; emit_stub_unaligned(&b, idx_resolve_all, OFF_H(sdr), 1, 1, 1);

    /* STUB_VU0_ADVANCE: x19=ctx, w1=pending(!=0), w2=slots(1..5) */
    out_stubs->off[STUB_VU0_ADVANCE] = b.len * 4u;
    {
        a64_ldr_w(&b, A64_X3, REG_CTX, OFF_VU0_FLAG_SLOT);
        u32 idx_loop = b.len;
        a64_add_imm(&b, 0, A64_X3, A64_X3, 1u, 0);
        a64_cmp_imm(&b, 0, A64_X3, 5u);
        a64_csel(&b, 0, A64_X3, A64_XZR, A64_X3, A64_EQ);
        a64_mov_imm32(&b, A64_X4, 1u);
        a64_lslv(&b, 0, A64_X4, A64_X4, A64_X3);
        a64_and_reg(&b, 0, A64_X5, A64_X1, A64_X4);
        u32 br_skip = a64_cbz(&b, 0, A64_X5, 0);

        a64_add_imm(&b, 1, A64_X6, REG_CTX, OFF_VU0_FLAGS, 0);
        a64_lsl_imm(&b, 0, A64_X7, A64_X3, 2u);
        a64_ldr_w_reg(&b, A64_X5, A64_X6, A64_X7);
        a64_str_w(&b, A64_X5, REG_CTX, OFF_VU0_MAC);

        a64_mov_reg(&b, 0, A64_X6, A64_XZR);
        a64_mov_imm32(&b, A64_X8, 0x000Fu);
        a64_and_reg(&b, 0, A64_X7, A64_X5, A64_X8);
        a64_cmp_imm(&b, 0, A64_X7, 0u);
        a64_cset(&b, 0, A64_X7, A64_NE);
        a64_orr_reg(&b, 0, A64_X6, A64_X6, A64_X7);

        a64_mov_imm32(&b, A64_X8, 0x00F0u);
        a64_and_reg(&b, 0, A64_X7, A64_X5, A64_X8);
        a64_cmp_imm(&b, 0, A64_X7, 0u);
        a64_cset(&b, 0, A64_X7, A64_NE);
        a64_lsl_imm(&b, 0, A64_X7, A64_X7, 1u);
        a64_orr_reg(&b, 0, A64_X6, A64_X6, A64_X7);

        a64_mov_imm32(&b, A64_X8, 0x0F00u);
        a64_and_reg(&b, 0, A64_X7, A64_X5, A64_X8);
        a64_cmp_imm(&b, 0, A64_X7, 0u);
        a64_cset(&b, 0, A64_X7, A64_NE);
        a64_lsl_imm(&b, 0, A64_X7, A64_X7, 2u);
        a64_orr_reg(&b, 0, A64_X6, A64_X6, A64_X7);

        a64_mov_imm32(&b, A64_X8, 0xF000u);
        a64_and_reg(&b, 0, A64_X7, A64_X5, A64_X8);
        a64_cmp_imm(&b, 0, A64_X7, 0u);
        a64_cset(&b, 0, A64_X7, A64_NE);
        a64_lsl_imm(&b, 0, A64_X7, A64_X7, 3u);
        a64_orr_reg(&b, 0, A64_X6, A64_X6, A64_X7);

        a64_ldr_w(&b, A64_X7, REG_CTX, OFF_VU0_STATUS);
        a64_mov_imm32(&b, A64_X8, 0xFF0u);
        a64_and_reg(&b, 0, A64_X7, A64_X7, A64_X8);
        a64_orr_reg(&b, 0, A64_X7, A64_X7, A64_X6);
        a64_lsl_imm(&b, 0, A64_X8, A64_X6, 6u);
        a64_orr_reg(&b, 0, A64_X7, A64_X7, A64_X8);
        a64_str_w(&b, A64_X7, REG_CTX, OFF_VU0_STATUS);
        a64_bic_reg(&b, 0, A64_X1, A64_X1, A64_X4);

        a64_patch_cbz(&b, br_skip, b.len);
        a64_subs_imm(&b, 0, A64_X2, A64_X2, 1u, 0);
        u32 br_loop = a64_b_cond(&b, A64_NE, 0);
        a64_patch_b_cond(&b, br_loop, idx_loop);
        a64_str_w(&b, A64_X3, REG_CTX, OFF_VU0_FLAG_SLOT);
        a64_str_w(&b, A64_X1, REG_CTX, OFF_VU0_FLAG_PENDING);
        a64_ret(&b);
    }

    /* STUB_VU0_MACFLAG: x19=ctx, v0=float32x4, w0=dest. Preserves v0. */
    u32 adr_lane_bits = 0u;
    out_stubs->off[STUB_VU0_MACFLAG] = b.len * 4u;
    {
        a64_add_v(&b, 2, 4, 0, 0);              /* v4 = u << 1 */
        a64_cmeq_4s_zero(&b, 1, 4);             /* v1 = exact ±0.0f mask */
        a64_movi_4s_lsl24(&b, 5, 0x01u);
        a64_sub_v(&b, 2, 6, 4, 5);
        a64_movi_4s_lsl24(&b, 7, 0xFEu);
        a64_cmhs_v(&b, 2, 6, 6, 7);
        a64_bic_16b(&b, 6, 6, 1);               /* non-zero iff subnormal/Inf/NaN */
        a64_umaxv_4s(&b, 6, 6);
        a64_fmov_w_s(&b, A64_X3, 6);
        u32 br_slow = a64_cbnz(&b, 0, A64_X3, 0);

        a64_cmlt_4s_zero(&b, 2, 0);             /* v2 = sign bit mask */
        adr_lane_bits = a64_adr(&b, A64_X5, 0);
        a64_ldr_q(&b, 5, A64_X5, 0u);           /* q5 = {8, 4, 2, 1} */
        a64_and_16b(&b, 1, 1, 5);
        a64_and_16b(&b, 2, 2, 5);
        a64_addv_4s(&b, 1, 1);
        a64_addv_4s(&b, 2, 2);
        a64_fmov_w_s(&b, A64_X3, 1);
        a64_fmov_w_s(&b, A64_X4, 2);
        a64_and_reg(&b, 0, A64_X3, A64_X3, A64_X0);
        a64_and_reg(&b, 0, A64_X4, A64_X4, A64_X0);
        a64_lsl_imm(&b, 0, A64_X4, A64_X4, 4u);
        a64_orr_reg(&b, 0, A64_X3, A64_X3, A64_X4);

        a64_ldr_w(&b, A64_X4, REG_CTX, OFF_VU0_FLAG_SLOT);
        a64_add_imm(&b, 1, A64_X5, REG_CTX, OFF_VU0_FLAGS, 0);
        a64_lsl_imm(&b, 0, A64_X6, A64_X4, 2u);
        a64_str_w_reg(&b, A64_X3, A64_X5, A64_X6);
        a64_mov_imm32(&b, A64_X6, 1u);
        a64_lslv(&b, 0, A64_X6, A64_X6, A64_X4);
        a64_ldr_w(&b, A64_X5, REG_CTX, OFF_VU0_FLAG_PENDING);
        a64_orr_reg(&b, 0, A64_X5, A64_X5, A64_X6);
        a64_str_w(&b, A64_X5, REG_CTX, OFF_VU0_FLAG_PENDING);
        a64_ret(&b);

        a64_patch_cbnz(&b, br_slow, b.len);
        a64_sub_imm(&b, 1, A64_SP, A64_SP, 32u, 0);
        a64_stp_off(&b, A64_X29, A64_X30, A64_SP, 16);
        a64_str_q(&b, 0, A64_SP, 0u);
        a64_mov_reg(&b, 0, A64_X2, A64_X0);
        a64_add_imm(&b, 1, A64_X1, A64_SP, 0u, 0);
        a64_mov_reg(&b, 1, A64_X0, REG_CTX);
        emit_call_helper(&b, OFF_H(vu0_clamp_mac));
        a64_ldr_q(&b, 0, A64_SP, 0u);
        a64_ldp_off(&b, A64_X29, A64_X30, A64_SP, 16);
        a64_add_imm(&b, 1, A64_SP, A64_SP, 32u, 0);
        a64_ret(&b);
    }

    /* STUB_VCLIP: x19=ctx, v0=vf[fs], s1=vf[ft].f[3] */
    out_stubs->off[STUB_VCLIP] = b.len * 4u;
    {
        a64_fabs_s(&b, 1, 1);
        a64_fneg_s(&b, 2, 1);
        a64_ldr_w(&b, A64_X0, REG_CTX, OFF_VU0_CLIP);
        a64_lsl_imm(&b, 0, A64_X0, A64_X0, 6u);
        for (u32 i = 0; i < 3u; i++) {
            u32 sv = (i == 0u) ? 0u : 3u;
            if (i > 0u) a64_dup_s_elem(&b, 3, 0, i);
            a64_fcmp_s(&b, sv, 1);
            a64_cset(&b, 0, A64_X1, A64_GT);
            if (i > 0u) a64_lsl_imm(&b, 0, A64_X1, A64_X1, i * 2u);
            a64_orr_reg(&b, 0, A64_X0, A64_X0, A64_X1);
            a64_fcmp_s(&b, sv, 2);
            a64_cset(&b, 0, A64_X1, A64_MI);
            a64_lsl_imm(&b, 0, A64_X1, A64_X1, i * 2u + 1u);
            a64_orr_reg(&b, 0, A64_X0, A64_X0, A64_X1);
        }
        a64_ubfx(&b, 0, A64_X0, A64_X0, 0u, 24u);
        a64_str_w(&b, A64_X0, REG_CTX, OFF_VU0_CLIP);
        a64_ret(&b);
    }

    /* STUB_VFTOI: v0=scaled float32x4 -> v0=int32x4 */
    out_stubs->off[STUB_VFTOI] = b.len * 4u;
    {
        a64_fcmeq_4s(&b, 3, 0, 0);
        a64_uminv_4s(&b, 3, 3);
        a64_fmov_w_s(&b, A64_X1, 3);
        u32 br_slow = a64_cbz(&b, 0, A64_X1, 0);
        a64_fcvtzs_4s(&b, 0, 0);
        a64_ret(&b);

        a64_patch_cbz(&b, br_slow, b.len);
        a64_sub_imm(&b, 1, A64_SP, A64_SP, 32u, 0);
        a64_stp_off(&b, A64_X29, A64_X30, A64_SP, 16);
        a64_str_q(&b, 0, A64_SP, 0u);
        a64_add_imm(&b, 1, A64_X0, A64_SP, 0u, 0);
        emit_call_helper(&b, OFF_H(vu0_ftoi_slow));
        a64_ldr_q(&b, 0, A64_SP, 0u);
        a64_ldp_off(&b, A64_X29, A64_X30, A64_SP, 16);
        a64_add_imm(&b, 1, A64_SP, A64_SP, 32u, 0);
        a64_ret(&b);
    }

    /* STUB_FCLAMP_S0: w0=bits -> s0=clamped */
    out_stubs->off[STUB_FCLAMP_S0] = b.len * 4u;
    {
        a64_stp_pre(&b, A64_X29, A64_X30, A64_SP, -16);
        emit_call_helper(&b, OFF_H(fclamp_bits));
        a64_fmov_s_w(&b, 0, A64_X0);
        a64_ldp_post(&b, A64_X29, A64_X30, A64_SP, 16);
        a64_ret(&b);
    }

    /* STUB_FDIV: s0=a, s1=b -> s0=ps2_fdiv(a, b) */
    out_stubs->off[STUB_FDIV] = b.len * 4u;
    {
        a64_fmov_w_s(&b, A64_X0, 0);
        a64_fmov_w_s(&b, A64_X1, 1);
        a64_ubfx(&b, 0, A64_X3, A64_X1, 23u, 8u);
        a64_sub_imm(&b, 0, A64_X4, A64_X3, 1u, 0);
        a64_cmp_imm(&b, 0, A64_X4, 254u);
        u32 br_s1 = a64_b_cond(&b, A64_HS, 0);

        a64_ubfx(&b, 0, A64_X2, A64_X0, 23u, 8u);
        a64_sub_imm(&b, 0, A64_X4, A64_X2, 1u, 0);
        a64_cmp_imm(&b, 0, A64_X4, 254u);
        u32 br_ok_a = a64_b_cond(&b, A64_LO, 0);
        a64_lsl_imm(&b, 0, A64_X4, A64_X0, 1u);
        u32 br_s2 = a64_cbnz(&b, 0, A64_X4, 0);

        a64_patch_b_cond(&b, br_ok_a, b.len);
        a64_fdiv_s(&b, 2, 0, 1);
        a64_fmov_w_s(&b, A64_X2, 2);
        a64_ubfx(&b, 0, A64_X3, A64_X2, 23u, 8u);
        a64_sub_imm(&b, 0, A64_X4, A64_X3, 1u, 0);
        a64_cmp_imm(&b, 0, A64_X4, 254u);
        u32 br_ok_r = a64_b_cond(&b, A64_LO, 0);
        a64_lsl_imm(&b, 0, A64_X4, A64_X2, 1u);
        u32 br_s3 = a64_cbnz(&b, 0, A64_X4, 0);

        a64_patch_b_cond(&b, br_ok_r, b.len);
        a64_fmov_s(&b, 0, 2);
        a64_ret(&b);

        u32 idx_slow = b.len;
        a64_patch_b_cond(&b, br_s1, idx_slow);
        a64_patch_cbnz(&b, br_s2, idx_slow);
        a64_patch_cbnz(&b, br_s3, idx_slow);
        a64_stp_pre(&b, A64_X29, A64_X30, A64_SP, -16);
        emit_call_helper(&b, OFF_H(fdiv));
        a64_ldp_post(&b, A64_X29, A64_X30, A64_SP, 16);
        a64_ret(&b);
    }

    /* STUB_FSQRT: s0=a -> s0=ps2_fsqrt(a) (normal inputs only; +-0/sub/Inf/NaN go slow) */
    out_stubs->off[STUB_FSQRT] = b.len * 4u;
    {
        a64_fmov_w_s(&b, A64_X0, 0);
        a64_ubfx(&b, 0, A64_X2, A64_X0, 23u, 8u);
        a64_sub_imm(&b, 0, A64_X4, A64_X2, 1u, 0);
        a64_cmp_imm(&b, 0, A64_X4, 254u);
        u32 br_slow = a64_b_cond(&b, A64_HS, 0);
        a64_fabs_s(&b, 0, 0);
        a64_fsqrt_s(&b, 0, 0);
        a64_ret(&b);

        a64_patch_b_cond(&b, br_slow, b.len);
        a64_stp_pre(&b, A64_X29, A64_X30, A64_SP, -16);
        emit_call_helper(&b, OFF_H(fsqrt));
        a64_ldp_post(&b, A64_X29, A64_X30, A64_SP, 16);
        a64_ret(&b);
    }

    /* STUB_FRSQRT: s0=a, s1=b -> s0=ps2_frsqrt(a, b) (exact double sqrt+div) */
    out_stubs->off[STUB_FRSQRT] = b.len * 4u;
    {
        a64_fmov_w_s(&b, A64_X0, 0);
        a64_fmov_w_s(&b, A64_X1, 1);
        a64_ubfx(&b, 0, A64_X3, A64_X1, 23u, 8u);
        a64_sub_imm(&b, 0, A64_X4, A64_X3, 1u, 0);
        a64_cmp_imm(&b, 0, A64_X4, 254u);
        u32 br_s1 = a64_b_cond(&b, A64_HS, 0);

        a64_ubfx(&b, 0, A64_X2, A64_X0, 23u, 8u);
        a64_sub_imm(&b, 0, A64_X4, A64_X2, 1u, 0);
        a64_cmp_imm(&b, 0, A64_X4, 254u);
        u32 br_ok_a = a64_b_cond(&b, A64_LO, 0);
        a64_lsl_imm(&b, 0, A64_X4, A64_X0, 1u);
        u32 br_s2 = a64_cbnz(&b, 0, A64_X4, 0);

        a64_patch_b_cond(&b, br_ok_a, b.len);
        a64_fabs_s(&b, 2, 1);
        a64_fcvt_d_s(&b, 3, 0);
        a64_fcvt_d_s(&b, 2, 2);
        a64_fsqrt_d(&b, 2, 2);
        a64_fdiv_d(&b, 3, 3, 2);
        a64_fcvt_s_d(&b, 2, 3);
        a64_fmov_w_s(&b, A64_X2, 2);
        a64_ubfx(&b, 0, A64_X3, A64_X2, 23u, 8u);
        a64_sub_imm(&b, 0, A64_X4, A64_X3, 1u, 0);
        a64_cmp_imm(&b, 0, A64_X4, 254u);
        u32 br_ok_r = a64_b_cond(&b, A64_LO, 0);
        a64_lsl_imm(&b, 0, A64_X4, A64_X2, 1u);
        u32 br_s3 = a64_cbnz(&b, 0, A64_X4, 0);

        a64_patch_b_cond(&b, br_ok_r, b.len);
        a64_fmov_s(&b, 0, 2);
        a64_ret(&b);

        u32 idx_slow = b.len;
        a64_patch_b_cond(&b, br_s1, idx_slow);
        a64_patch_cbnz(&b, br_s2, idx_slow);
        a64_patch_cbnz(&b, br_s3, idx_slow);
        a64_stp_pre(&b, A64_X29, A64_X30, A64_SP, -16);
        emit_call_helper(&b, OFF_H(frsqrt));
        a64_ldp_post(&b, A64_X29, A64_X30, A64_SP, 16);
        a64_ret(&b);
    }

    /* 16-byte aligned constant pool */
    while ((b.len & 3u) != 0u) a64_nop(&b);
    u32 idx_lane_bits = b.len;
    a64_emit(&b, 8u);
    a64_emit(&b, 4u);
    a64_emit(&b, 2u);
    a64_emit(&b, 1u);
    a64_patch_adr(&b, adr_lane_bits, idx_lane_bits);

    if (b.overflow || (size_t)b.len * 4u > page_sz) {
        ps2_log("arm64-jit: page0 overflow (%u insns, %zu B limit)", b.len, page_sz);
        return -1;
    }
    memcpy(rw_arena, tmp, (size_t)b.len * 4u);
    __builtin___clear_cache((char *)rx_arena, (char *)rx_arena + page_sz);
    if (!dual_mapped && mprotect(rx_arena, page_sz, PROT_READ | PROT_EXEC) != 0) return -1;
    return 0;
}

static int probe_dual_map_wx(size_t page_sz) {
    u8 *rx = NULL, *rw = NULL;
    int fd = -1;
    if (alloc_dual_map_arena(page_sz, &rx, &rw, &fd) != 0) {
        return -1;
    }
    u32 insns[2] = { 0x52800540u, 0xD65F03C0u }; /* mov w0, #42; ret */
    memcpy(rw, insns, sizeof insns);
    __builtin___clear_cache((char *)rx, (char *)rx + sizeof insns);
    typedef u32 (*probe_fn)(void);
    u32 got = ((probe_fn)rx)();
    munmap(rw, page_sz);
    munmap(rx, page_sz);
    close(fd);
    return (got == 42u) ? 0 : -1;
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
    if (!g_wx_dual_mapped
        && mprotect(g_arena + g_page_size, map_len, PROT_READ | PROT_WRITE) != 0) {
        free(recs);
        fclose(fp);
        return -1;
    }
    if (fread(g_arena_rw + g_page_size, 1, hdr.code_bytes, fp) != hdr.code_bytes) {
        if (!g_wx_dual_mapped
            && mprotect(g_arena + g_page_size, map_len, PROT_READ | PROT_EXEC) != 0) {
            ps2_fatal("arm64-jit: failed restoring PROT_READ|PROT_EXEC after short cache read");
        }
        free(recs);
        fclose(fp);
        return -1;
    }
    fclose(fp);

    __builtin___clear_cache((char *)(g_arena + g_page_size),
                            (char *)(g_arena + g_page_size + hdr.code_bytes));
    if (!g_wx_dual_mapped
        && mprotect(g_arena + g_page_size, map_len, PROT_READ | PROT_EXEC) != 0) {
        ps2_fatal("arm64-jit: failed restoring PROT_READ|PROT_EXEC after cache load (%s)",
                  strerror(errno));
    }

    for (u32 i = 0; i < hdr.block_count; i++) {
        u32 idx = (recs[i].pc - g_text_lo) >> 2;
        __atomic_store_n(&g_block_tbl[idx], g_arena + g_page_size + recs[i].offset,
                         __ATOMIC_RELEASE);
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

/* ---- Direct Block Linking Table ---- */

static u32 link_bucket(u32 pc) {
    return ((pc >> 2) * 2654435761u) & (JIT_LINK_BUCKETS - 1u);
}

static void reset_links_locked(void) {
    for (u32 i = 0; i < JIT_LINK_BUCKETS; i++) g_link_head[i] = -1;
    g_link_ready = 1;
    g_link_count = 0u;
}

static void add_pending_link_locked(u32 site_off, u32 target_pc) {
    if (!g_link_ready) reset_links_locked();
    if (g_link_count == g_link_cap) {
        u32 ncap = g_link_cap ? g_link_cap * 2u : 4096u;
        jit_pending_link *nl = (jit_pending_link *)realloc(g_links, (size_t)ncap * sizeof *nl);
        if (!nl) return;
        g_links = nl;
        g_link_cap = ncap;
    }
    u32 b = link_bucket(target_pc);
    u32 id = g_link_count++;
    g_links[id].site_off = site_off;
    g_links[id].target_pc = target_pc;
    g_links[id].next = g_link_head[b];
    g_link_head[b] = (s32)id;
}

static void backpatch_links_locked(u32 target_pc, size_t target_off) {
    if (!g_link_ready) return;
    u32 b = link_bucket(target_pc);
    s32 prev = -1;
    s32 cur = g_link_head[b];
    while (cur >= 0) {
        s32 nxt = g_links[cur].next;
        if (g_links[cur].target_pc == target_pc) {
            size_t site_off = (size_t)g_links[cur].site_off;
            ptrdiff_t disp_insns = ((ptrdiff_t)target_off - (ptrdiff_t)site_off) >> 2;
            if (disp_insns >= -(1 << 25) && disp_insns < (1 << 25)) {
                u32 branch_insn = 0x14000000u | ((u32)disp_insns & 0x03FFFFFFu);
                size_t page_lo = site_off & ~(g_page_size - 1u);
                if (g_wx_dual_mapped
                    || mprotect(g_arena + page_lo, g_page_size, PROT_READ | PROT_WRITE) == 0) {
                    __atomic_store_n((u32 *)(void *)(g_arena_rw + site_off), branch_insn,
                                     __ATOMIC_RELEASE);
                    __builtin___clear_cache((char *)(g_arena + site_off),
                                            (char *)(g_arena + site_off + 4u));
                    if (!g_wx_dual_mapped
                        && mprotect(g_arena + page_lo, g_page_size, PROT_READ | PROT_EXEC) != 0) {
                        ps2_fatal("arm64-jit: failed restoring RX after link patch (%s)",
                                  strerror(errno));
                    }
                }
            }
            if (prev >= 0) g_links[prev].next = nxt;
            else g_link_head[b] = nxt;
        } else {
            prev = cur;
        }
        cur = nxt;
    }
}

/* ---- Block Commit & Compile ---- */

static void *commit_block_locked(u32 pc, u32 *insns, u32 n_insns,
                                 const jit_stub_reloc *relocs, u32 n_relocs,
                                 const jit_link_site *links, u32 n_links) {
    if (n_insns == 0u) return NULL;
    size_t bytes = (size_t)n_insns * 4u;

    if (g_code_used + bytes > g_arena_cap) {
        if (atomic_load_explicit(&g_dispatch_depth, memory_order_acquire) > 1u) {
            return NULL;
        }
        ps2_log("arm64-jit: code arena full (%zu MiB), flushing compiled blocks",
                g_arena_cap / (1024u * 1024u));
        memset(g_block_tbl, 0, (size_t)g_slot_count * sizeof(void *));
        reset_links_locked();
        g_code_used = g_page_size;
        g_record_count = 0u;
        g_unsaved_blocks = 0u;
    }

    size_t dst_off = g_code_used;
    size_t page_lo = dst_off & ~(g_page_size - 1u);
    size_t page_hi = page_ceil(dst_off + bytes);
    if (page_hi > g_arena_cap) return NULL;

    for (u32 i = 0; i < n_relocs; i++) {
        u32 idx = relocs[i].idx;
        u32 sid = relocs[i].stub_id;
        if (idx >= n_insns || sid >= JIT_STUB_COUNT) return NULL;
        ptrdiff_t insn_off = (ptrdiff_t)(dst_off + (size_t)idx * 4u);
        ptrdiff_t target_off = (ptrdiff_t)g_stubs.off[sid];
        ptrdiff_t disp_insns = (target_off - insn_off) >> 2;
        if (disp_insns < -(1 << 25) || disp_insns >= (1 << 25)) return NULL;
        insns[idx] = 0x94000000u | ((u32)disp_insns & 0x03FFFFFFu);
    }

    int link_linked[4] = { 0, 0, 0, 0 };
    for (u32 i = 0; i < n_links && i < 4u; i++) {
        u32 lidx = links[i].hot_idx;
        u32 tpc = links[i].target_pc;
        if (lidx >= n_insns || tpc < g_text_lo || tpc >= g_text_hi || (tpc & 3u) != 0u)
            continue;
        size_t toff = 0u;
        int found = 0;
        if (tpc == pc) {
            toff = dst_off;
            found = 1;
        } else {
            u8 *tgt = (u8 *)__atomic_load_n(&g_block_tbl[(tpc - g_text_lo) >> 2], __ATOMIC_ACQUIRE);
            if (tgt) {
                toff = (size_t)(tgt - g_arena);
                found = 1;
            }
        }
        if (found) {
            ptrdiff_t insn_off = (ptrdiff_t)(dst_off + (size_t)lidx * 4u);
            ptrdiff_t disp_insns = ((ptrdiff_t)toff - insn_off) >> 2;
            if (disp_insns >= -(1 << 25) && disp_insns < (1 << 25)) {
                insns[lidx] = 0x14000000u | ((u32)disp_insns & 0x03FFFFFFu);
                link_linked[i] = 1;
            }
        }
    }

    if (!g_wx_dual_mapped
        && mprotect(g_arena + page_lo, page_hi - page_lo, PROT_READ | PROT_WRITE) != 0)
        return NULL;
    memcpy(g_arena_rw + dst_off, insns, bytes);
    __builtin___clear_cache((char *)(g_arena + dst_off), (char *)(g_arena + dst_off + bytes));
    if (!g_wx_dual_mapped
        && mprotect(g_arena + page_lo, page_hi - page_lo, PROT_READ | PROT_EXEC) != 0) {
        ps2_fatal("arm64-jit: failed restoring PROT_READ|PROT_EXEC on page %zu (%s)",
                  page_lo, strerror(errno));
    }

    u8 *entry = g_arena + dst_off;
    u32 idx = (pc - g_text_lo) >> 2;
    __atomic_store_n(&g_block_tbl[idx], entry, __ATOMIC_RELEASE);
    g_code_used = dst_off + bytes;
    record_block_locked(pc, (u32)(dst_off - g_page_size));

    for (u32 i = 0; i < n_links && i < 4u; i++) {
        if (!link_linked[i]) {
            u32 tpc = links[i].target_pc;
            if (tpc >= g_text_lo && tpc < g_text_hi && (tpc & 3u) == 0u)
                add_pending_link_locked((u32)(dst_off + (size_t)links[i].hot_idx * 4u), tpc);
        }
    }
    backpatch_links_locked(pc, dst_off);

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
    if (idx < g_slot_count) {
        void *existing = __atomic_load_n(&g_block_tbl[idx], __ATOMIC_ACQUIRE);
        if (existing) {
            pthread_mutex_unlock(&g_jit_lock);
            return existing;
        }
    }
    jit_emit_ctx j;
    j.hot.buf = g_emit_scratch;
    j.hot.len = 0u;
    j.hot.cap = JIT_HOT_CAP_INSNS;
    j.hot.overflow = 0;
    j.cold.buf = g_emit_scratch + JIT_HOT_CAP_INSNS;
    j.cold.len = 0u;
    j.cold.cap = JIT_COLD_CAP_INSNS;
    j.cold.overflow = 0;
    j.n_cold_fixups = 0u;
    j.n_ret_fixups = 0u;
    j.n_stub_relocs = 0u;
    j.n_link_sites = 0u;
    j.overflow = 0;

    emit_block(&j, pc, 1);
    void *entry = j.overflow ? NULL
        : commit_block_locked(pc, j.hot.buf, j.hot.len,
                              j.stub_relocs, j.n_stub_relocs,
                              j.link_sites, j.n_link_sites);
    pthread_mutex_unlock(&g_jit_lock);
    return entry;
}

/* ---- Differential Oracle Self-Test ---- */

static int run_diff_test(const char *name, const u32 *prog, size_t n_words,
                         u32 base_addr, const ps2_ctx *init_ctx,
                         u32 text_lo, u32 text_hi,
                         const ps2_cleanroom_binding *ovs, unsigned n_ovs,
                         const ps2_cleanroom_binding *hks, unsigned n_hks,
                         u8 *arena, size_t arena_cap, size_t page_sz,
                         const jit_stubs *test_stubs) {
    memcpy(ps2_ram + base_addr, prog, n_words * 4u);

    /* Backup globals */
    int old_active = atomic_load(&g_jit_active);
    u8 *old_arena = g_arena;
    u8 *old_arena_rw = g_arena_rw;
    int old_arena_fd = g_arena_fd;
    int old_dual = g_wx_dual_mapped;
    size_t old_cap = g_arena_cap, old_used = g_code_used;
    jit_enter_fn old_enter = g_enter_fn;
    jit_rt_cfg old_cfg = g_rt_cfg;
    jit_stubs old_stubs = g_stubs;
    void **old_blk = g_block_tbl;
    ps2_fn *old_ov = g_override_tbl, *old_hk = g_hook_tbl;
    u32 old_lo = g_text_lo, old_hi = g_text_hi, old_sc = g_slot_count;
    u32 *old_emit = g_emit_scratch;
    jit_block_rec *old_rec = g_records;
    u32 old_rcnt = g_record_count, old_rcap = g_record_cap, old_unsaved = g_unsaved_blocks;
    jit_pending_link *old_links = g_links;
    u32 old_lcnt = g_link_count, old_lcap = g_link_cap;
    int old_lready = g_link_ready;
    s32 *old_lhead = (s32 *)malloc(sizeof g_link_head);
    char old_path[1200];
    memcpy(old_path, g_cache_path, sizeof old_path);
    if (old_lhead) memcpy(old_lhead, g_link_head, sizeof g_link_head);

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
    g_arena_rw = arena;
    g_arena_fd = -1;
    g_wx_dual_mapped = 0;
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
    g_links = NULL;
    g_link_count = 0u;
    g_link_cap = 0u;
    reset_links_locked();
    g_cache_path[0] = 0;
    g_rt_cfg.ram = ps2_ram;
    g_rt_cfg.spr = ps2_spr;
    g_rt_cfg.block_tbl = test_blk;
    g_rt_cfg.helpers = &g_helpers;
    g_rt_cfg.text_lo = text_lo;
    g_rt_cfg.text_span = text_hi - text_lo;
    g_stubs = *test_stubs;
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
    if (c_jit.vu0.status != c_oracle.vu0.status || c_jit.vu0.mac != c_oracle.vu0.mac
        || c_jit.vu0.clip != c_oracle.vu0.clip) {
        ps2_log("arm64-jit selftest[%s]: vu0 status(%03X/%03X) mac(%04X/%04X) clip(%06X/%06X) mismatch",
                name, c_jit.vu0.status, c_oracle.vu0.status,
                c_jit.vu0.mac, c_oracle.vu0.mac,
                c_jit.vu0.clip, c_oracle.vu0.clip);
        fail = 1;
    }
    {
        u32 q_jit = 0, q_or = 0;
        memcpy(&q_jit, &c_jit.vu0.q, 4);
        memcpy(&q_or, &c_oracle.vu0.q, 4);
        if (q_jit != q_or) {
            ps2_log("arm64-jit selftest[%s]: vu0.q jit=%08X oracle=%08X", name, q_jit, q_or);
            fail = 1;
        }
    }
    for (int i = 0; i < 4; i++) {
        if (c_jit.vu0.acc.u[i] != c_oracle.vu0.acc.u[i]) {
            ps2_log("arm64-jit selftest[%s]: vu0.acc[%d] jit=%08X oracle=%08X",
                    name, i, c_jit.vu0.acc.u[i], c_oracle.vu0.acc.u[i]);
            fail = 1;
        }
    }
    for (int r = 0; r < 32; r++) {
        for (int i = 0; i < 4; i++) {
            if (c_jit.vu0.vf[r].u[i] != c_oracle.vu0.vf[r].u[i]) {
                ps2_log("arm64-jit selftest[%s]: vf%d[%d] jit=%08X oracle=%08X",
                        name, r, i, c_jit.vu0.vf[r].u[i], c_oracle.vu0.vf[r].u[i]);
                fail = 1;
            }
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
    free(g_links);
    free(test_blk);
    free(test_ov);
    free(test_hk);
    free(test_emit);

    g_arena = old_arena;
    g_arena_rw = old_arena_rw;
    g_arena_fd = old_arena_fd;
    g_wx_dual_mapped = old_dual;
    g_arena_cap = old_cap;
    g_code_used = old_used;
    g_enter_fn = old_enter;
    g_rt_cfg = old_cfg;
    g_stubs = old_stubs;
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
    g_links = old_links;
    g_link_count = old_lcnt;
    g_link_cap = old_lcap;
    g_link_ready = old_lready;
    if (old_lhead) {
        memcpy(g_link_head, old_lhead, sizeof g_link_head);
        free(old_lhead);
    }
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
    jit_stubs test_stubs;
    if (emit_page0_trampoline(arena, arena, page_sz, 64u, 0, &test_stubs) != 0) {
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
                               BASE, BASE + 0xC00u, NULL, 0, NULL, 0, arena, arena_cap, page_sz, &test_stubs);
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
                               BASE, BASE + 0xC00u, NULL, 0, NULL, 0, arena, arena_cap, page_sz, &test_stubs);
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
                               BASE, BASE + 0xC00u, NULL, 0, NULL, 0, arena, arena_cap, page_sz, &test_stubs);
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
                               BASE, BASE + 0xC00u, &ov, 1, &hk, 1, arena, arena_cap, page_sz, &test_stubs);
        if (selftest_hook_hits != 2u) {
            ps2_log("arm64-jit selftest[ov_hook]: hook hits=%u (expected 2)", selftest_hook_hits);
            fails++;
        }
    }

    /* Test 5: Exhaustive unaligned loads/stores (al=0..3, 64-bit al=0/3/4/7), SPR, and RDRAM mirrors */
    {
        static const u32 prog[] = {
            0x3C021122u, /* LUI v0, 0x1122 */
            0x34423344u, /* ORI v0, v0, 0x3344 */
            0x3C035566u, /* LUI v1, 0x5566 */
            0x34637788u, /* ORI v1, v1, 0x7788 */
            0x0003183Cu, /* DSLL32 v1, v1, 0 */
            0x0002403Cu, /* DSLL32 t0, v0, 0 */
            0x0008403Eu, /* DSRL32 t0, t0, 0 */
            0x00681825u, /* OR v1, v1, t0 (0x55667788_11223344) */
            0x3C0901F0u, /* LUI t1, 0x01F0 */
            0x35290400u, /* ORI t1, t1, 0x0400 */
            0x3C04AAAAu, /* LUI a0, 0xAAAA */
            0x3484BBBBu, /* ORI a0, a0, 0xBBBB */
            0x3C05CCCCu, /* LUI a1, 0xCCCC */
            0x34A5DDDDu, /* ORI a1, a1, 0xDDDD */
            /* SWL/SWR/LWL/LWR across al = 0,1,2,3 on RDRAM */
            0xA9220003u, /* SWL v0, 3(t1)   (al=3) */
            0xB9220000u, /* SWR v0, 0(t1)   (al=0) */
            0x89240003u, /* LWL a0, 3(t1)   (al=3) */
            0x99240000u, /* LWR a0, 0(t1)   (al=0) */
            0xA9220005u, /* SWL v0, 5(t1)   (al=1) */
            0xB9220002u, /* SWR v0, 2(t1)   (al=2) */
            0x89240005u, /* LWL a0, 5(t1)   (al=1) */
            0x99240002u, /* LWR a0, 2(t1)   (al=2) */
            0xA922000Au, /* SWL v0, 10(t1)  (al=2) */
            0xB9220009u, /* SWR v0, 9(t1)   (al=1) */
            0x8926000Au, /* LWL a2, 10(t1)  (al=2) */
            0x99260009u, /* LWR a2, 9(t1)   (al=1) */
            /* SDL/SDR/LDL/LDR across al = 0,3,4,7 on RDRAM */
            0xB1230017u, /* SDL v1, 23(t1)  (al=7) */
            0xB5230010u, /* SDR v1, 16(t1)  (al=0) */
            0x69250017u, /* LDL a1, 23(t1)  (al=7) */
            0x6D250010u, /* LDR a1, 16(t1)  (al=0) */
            0xB1230023u, /* SDL v1, 35(t1)  (al=3) */
            0xB5230024u, /* SDR v1, 36(t1)  (al=4) */
            0x69270023u, /* LDL a3, 35(t1)  (al=3) */
            0x6D270024u, /* LDR a3, 36(t1)  (al=4) */
            /* Scratchpad (0x70000100): aligned + unaligned */
            0x3C0A7000u, /* LUI t2, 0x7000 */
            0x354A0100u, /* ORI t2, t2, 0x0100 (SPR) */
            0xA9420007u, /* SWL v0, 7(t2) */
            0xB9420004u, /* SWR v0, 4(t2) */
            0x894C0007u, /* LWL t4, 7(t2) */
            0x994C0004u, /* LWR t4, 4(t2) */
            0xB1430017u, /* SDL v1, 23(t2)  (al=7) */
            0xB5430010u, /* SDR v1, 16(t2)  (al=0) */
            0x694D0017u, /* LDL t5, 23(t2)  (al=7) */
            0x6D4D0010u, /* LDR t5, 16(t2)  (al=0) */
            /* Uncached RDRAM mirrors: 0x21F00440 and 0x31F00480 */
            0x3C0B21F0u, /* LUI t3, 0x21F0 */
            0x356B0440u, /* ORI t3, t3, 0x0440 */
            0xFD630000u, /* SD v1, 0(t3) */
            0xDD6E0000u, /* LD t6, 0(t3) */
            0x3C0F31F0u, /* LUI t7, 0x31F0 */
            0x35EF0480u, /* ORI t7, t7, 0x0480 */
            0xADE20000u, /* SW v0, 0(t7) */
            0x8DF00000u, /* LW s0, 0(t7) */
            0xA9E20007u, /* SWL v0, 7(t7) */
            0xB9E20004u, /* SWR v0, 4(t7) */
            0x89F10007u, /* LWL s1, 7(t7) */
            0x99F10004u, /* LWR s1, 4(t7) */
            0x03E00008u, /* JR ra */
            0x00000000u, /* NOP */
        };
        fails += run_diff_test("unaligned_mem", prog, sizeof(prog) / 4u, BASE, &init,
                               BASE, BASE + 0xC00u, NULL, 0, NULL, 0, arena, arena_cap, page_sz, &test_stubs);
    }

    /* Test 6: FPU compare/minmax/convert and MMI PADDW/PMAXW */
    {
        static const u32 prog[] = {
            0x3C024060u, /* LUI v0, 0x4060 (3.5f) */
            0x44820800u, /* MTC1 v0, f1 */
            0x3C03BFA0u, /* LUI v1, 0xBFA0 (-1.25f) */
            0x44831000u, /* MTC1 v1, f2 */
            0x460208E8u, /* MAX.S f3, f1, f2 */
            0x46020929u, /* MIN.S f4, f1, f2 */
            0x46010832u, /* C.EQ.S f1, f1 */
            0x45010001u, /* BC1T +1 */
            0x24040001u, /* ADDIU a0, zero, 1 */
            0x24040009u, /* ADDIU a0, zero, 9 */
            0x46011034u, /* C.LT.S f2, f1 */
            0x45010001u, /* BC1T +1 */
            0x24050002u, /* ADDIU a1, zero, 2 */
            0x24050009u, /* ADDIU a1, zero, 9 */
            0x46020836u, /* C.LE.S f1, f2 */
            0x45000001u, /* BC1F +1 */
            0x24060003u, /* ADDIU a2, zero, 3 */
            0x24060009u, /* ADDIU a2, zero, 9 */
            0x46001964u, /* CVT.W.S f5, f3 */
            0x468029A0u, /* CVT.S.W f6, f5 */
            0x70434B89u, /* PCPYLD t1, v0, v1 */
            0x70625389u, /* PCPYLD t2, v1, v0 */
            0x712A3808u, /* PADDW a3, t1, t2 */
            0x712A40C8u, /* PMAXW t0, t1, t2 */
            0x03E00008u, /* JR ra */
            0x00000000u, /* NOP */
        };
        fails += run_diff_test("fpu_cmp_mmi", prog, sizeof(prog) / 4u, BASE, &init,
                               BASE, BASE + 0xC00u, NULL, 0, NULL, 0, arena, arena_cap, page_sz, &test_stubs);
    }

    /* Local MIPS/EE encoder helpers for expanded selftests */
#define E_R(rs,rt,rd,sa,fn) ((((u32)(rs)&31u)<<21)|(((u32)(rt)&31u)<<16)|(((u32)(rd)&31u)<<11)|(((u32)(sa)&31u)<<6)|((u32)(fn)&63u))
#define E_I(op,rs,rt,im)    ((((u32)(op)&63u)<<26)|(((u32)(rs)&31u)<<21)|(((u32)(rt)&31u)<<16)|((u32)(im)&0xFFFFu))
#define E_J(op,addr)        ((((u32)(op)&63u)<<26)|(((u32)(addr)>>2)&0x03FFFFFFu))
#define E_MMI(rs,rt,rd,sa,fn) ((0x1Cu<<26)|E_R(rs,rt,rd,sa,fn))
#define E_C2(dest,ft,fs,fd,fn) ((0x12u<<26)|((0x10u|((u32)(dest)&15u))<<21)|(((u32)(ft)&31u)<<16)|(((u32)(fs)&31u)<<11)|(((u32)(fd)&31u)<<6)|((u32)(fn)&63u))
#define E_C2S(dest,ft,fs,sub)  ((0x12u<<26)|((0x10u|((u32)(dest)&15u))<<21)|(((u32)(ft)&31u)<<16)|(((u32)(fs)&31u)<<11)|((((u32)(sub)>>2)&31u)<<6)|0x3Cu|((u32)(sub)&3u))
#define E_QMFC2(rt,fs)      ((0x12u<<26)|(0x01u<<21)|(((u32)(rt)&31u)<<16)|(((u32)(fs)&31u)<<11))
#define E_QMTC2(rt,fs)      ((0x12u<<26)|(0x05u<<21)|(((u32)(rt)&31u)<<16)|(((u32)(fs)&31u)<<11))
#define E_CFC2(rt,fs)       ((0x12u<<26)|(0x02u<<21)|(((u32)(rt)&31u)<<16)|(((u32)(fs)&31u)<<11))

    /* Test 7: Register hazards, $zero immutability, 32/64 ALU, dual mul/div pipes, delay-slot source mod */
    {
        static const u32 prog[] = {
            /* Ensure r0 stays immutable across ALU ops */
            E_I(0x09, 0, 0, 0x1234), /* ADDIU zero, zero, 0x1234 */
            E_R(0, 0, 0, 0, 0x25),   /* OR zero, zero, zero */
            E_I(0x0F, 0, 8, 0x8000), /* LUI t0, 0x8000 -> 0xFFFFFFFF80000000 */
            E_I(0x09, 8, 8, 0xFFFF), /* ADDIU t0, t0, -1 */
            E_I(0x0D, 0, 9, 0x0007), /* ORI t1, zero, 7 */
            E_R(8, 9, 10, 0, 0x21),  /* ADDU t2, t0, t1 (32-bit sign-ext) */
            E_R(8, 9, 11, 0, 0x23),  /* SUBU t3, t0, t1 */
            E_R(8, 9, 12, 0, 0x2D),  /* DADDU t4, t0, t1 (64-bit) */
            E_R(8, 9, 13, 0, 0x2F),  /* DSUBU t5, t0, t1 */
            E_R(9, 10, 14, 0, 0x04), /* SLLV t6, t2, t1 */
            E_R(9, 10, 15, 0, 0x06), /* SRLV t7, t2, t1 */
            E_R(9, 10, 24, 0, 0x07), /* SRAV t8, t2, t1 */
            E_R(9, 12, 4, 0, 0x14),  /* DSLLV a0, t4, t1 */
            E_R(9, 12, 5, 0, 0x16),  /* DSRLV a1, t4, t1 */
            E_R(9, 12, 6, 0, 0x17),  /* DSRAV a2, t4, t1 */
            E_R(12, 0, 7, 0, 0x0A),  /* MOVZ a3, t4, zero (taken) */
            E_R(13, 9, 7, 0, 0x0A),  /* MOVZ a3, t5, t1 (not taken) */
            E_R(13, 9, 2, 0, 0x0B),  /* MOVN v0, t5, t1 (taken) */
            E_R(12, 0, 2, 0, 0x0B),  /* MOVN v0, t4, zero (not taken) */
            /* Pipe 0 MULT/MADD/DIV & Pipe 1 MULT1/MADD1/DIVU */
            E_I(0x09, 0, 16, 123),   /* ADDIU s0, zero, 123 */
            E_I(0x09, 0, 17, 0xFFFB),/* ADDIU s1, zero, -5 */
            E_R(16, 17, 0, 0, 0x18), /* MULT s0, s1 */
            E_MMI(16, 9, 0, 0, 0x00),/* MADD s0, t1 */
            E_R(0, 0, 18, 0, 0x12),  /* MFLO s2 */
            E_R(0, 0, 19, 0, 0x10),  /* MFHI s3 */
            E_MMI(16, 9, 0, 0, 0x18),/* MULT1 s0, t1 */
            E_MMI(17, 9, 0, 0, 0x20),/* MADD1 s1, t1 */
            E_MMI(0, 0, 20, 0, 0x12),/* MFLO1 s4 */
            E_MMI(0, 0, 21, 0, 0x10),/* MFHI1 s5 */
            E_R(16, 17, 0, 0, 0x1A), /* DIV s0, s1 */
            E_R(0, 0, 22, 0, 0x12),  /* MFLO s6 */
            E_R(0, 0, 23, 0, 0x10),  /* MFHI s7 */
            E_R(16, 9, 0, 0, 0x1B),  /* DIVU s0, t1 */
            E_R(0, 0, 3, 0, 0x12),   /* MFLO v1 */
            /* Branch delay slot modifies branch source register */
            E_I(0x09, 0, 8, 5),      /* ADDIU t0, zero, 5 */
            E_I(0x09, 0, 9, 5),      /* ADDIU t1, zero, 5 */
            E_I(0x04, 8, 9, 2),      /* BEQ t0, t1, +2 (taken before delay slot!) */
            E_I(0x09, 8, 8, 99),     /* delay: ADDIU t0, t0, 99 (t0=104) */
            E_I(0x09, 0, 25, 111),   /* skipped: t9=111 */
            E_I(0x09, 0, 25, 222),   /* target: t9=222 */
            E_R(31, 0, 0, 0, 0x08),  /* JR ra */
            0x00000000u,
        };
        fails += run_diff_test("reg_hazards_alu64", prog, sizeof(prog) / 4u, BASE, &init,
                               BASE, BASE + 0xC00u, NULL, 0, NULL, 0, arena, arena_cap, page_sz, &test_stubs);
    }

    /* Test 8: Multi-block chaining, branch variants, preempt budget exhaustion, override + hook */
    {
        const u32 blk_loop = BASE + 0x40u;
        const u32 blk_sub  = BASE + 0x80u;
        const u32 blk_ov   = BASE + 0xC0u;
        const u32 blk_hk   = BASE + 0xE0u;
        u32 prog[64];
        memset(prog, 0, sizeof prog);
        unsigned k = 0;
        /* Block 0 (+0x00): setup & jump into loop */
        prog[k++] = E_R(31, 0, 16, 0, 0x2D); /* DADDU s0, ra, zero */
        prog[k++] = E_I(0x09, 0, 4, 40);     /* ADDIU a0, zero, 40 (iter counter) */
        prog[k++] = E_I(0x09, 0, 5, 0);      /* ADDIU a1, zero, 0 (accumulator) */
        prog[k++] = E_J(0x02, blk_loop);     /* J blk_loop */
        prog[k++] = E_I(0x09, 0, 6, 3);      /* ADDIU a2, zero, 3 (delay) */

        /* Block 1 (+0x40, word 16): chained loop across JAL + conditional branches */
        unsigned l = 16;
        prog[l++] = E_J(0x03, blk_sub);      /* JAL blk_sub */
        prog[l++] = E_I(0x09, 4, 4, -1);     /* ADDIU a0, a0, -1 (delay) */
        prog[l++] = E_I(0x05, 4, 0, -3);     /* BNE a0, zero, blk_loop */
        prog[l++] = E_I(0x09, 5, 5, 1);      /* ADDIU a1, a1, 1 (delay) */
        /* Call override and hooked block after loop */
        prog[l++] = E_J(0x03, blk_ov);       /* JAL blk_ov */
        prog[l++] = E_I(0x09, 0, 4, 9);      /* ADDIU a0, zero, 9 (delay) */
        prog[l++] = E_J(0x03, blk_hk);       /* JAL blk_hk */
        prog[l++] = 0x00000000u;
        prog[l++] = E_R(16, 0, 0, 0, 0x08);  /* JR s0 */
        prog[l++] = 0x00000000u;

        /* Block 2 (+0x80, word 32): sub called 40x with BLEZ/BGTZ/BLTZ/BGEZ */
        unsigned s = 32;
        prog[s++] = E_I(0x06, 4, 0, 2);      /* BLEZ a0, +2 */
        prog[s++] = E_I(0x09, 5, 5, 2);      /* delay: a1 += 2 */
        prog[s++] = E_I(0x09, 5, 5, 5);      /* a1 += 5 (if a0 > 0) */
        prog[s++] = E_I(0x07, 4, 0, 1);      /* BGTZ a0, +1 */
        prog[s++] = 0x00000000u;
        prog[s++] = E_I(0x09, 5, 5, 100);    /* only if a0 <= 0 */
        prog[s++] = E_I(0x01, 4, 0x00, 1);   /* BLTZ a0, +1 (never) */
        prog[s++] = 0x00000000u;
        prog[s++] = E_I(0x01, 4, 0x01, 1);   /* BGEZ a0, +1 (always) */
        prog[s++] = 0x00000000u;
        prog[s++] = E_R(31, 0, 0, 0, 0x08);  /* JR ra */
        prog[s++] = E_I(0x09, 5, 5, 10);     /* delay: a1 += 10 */

        /* Hooked block (+0xE0, word 56) */
        prog[56] = E_R(31, 0, 0, 0, 0x08);   /* JR ra */
        prog[57] = E_I(0x09, 2, 2, 11);      /* ADDIU v0, v0, 11 */

        ps2_cleanroom_binding ov = { blk_ov, selftest_ov_fn };
        ps2_cleanroom_binding hk = { blk_hk, selftest_hk_fn };
        selftest_hook_hits = 0u;
        fails += run_diff_test("block_chain_preempt", prog, 58, BASE, &init,
                               BASE, BASE + 0xC00u, &ov, 1, &hk, 1, arena, arena_cap, page_sz, &test_stubs);
        if (selftest_hook_hits != 2u) {
            ps2_log("arm64-jit selftest[block_chain_preempt]: hook hits=%u (expected 2)",
                    selftest_hook_hits);
            fails++;
        }
    }

    /* Test 9: COP2 VU0 macro ops (LQC2/SQC2, matmul chain, bc, ACC, MAX/MIN, CLIP, ITOF/FTOI, CFC2, clamp/underflow, vf0) */
    {
        u32 p[128];
        memset(p, 0, sizeof p);
        unsigned k = 0;
        p[k++] = E_I(0x0F, 0, 8, 0x01F0);  /* t0 = 0x01F00400 */
        p[k++] = E_I(0x0D, 8, 8, 0x0400);
        p[k++] = E_I(0x0F, 0, 9, 0x4000);  p[k++] = E_I(0x2B, 8, 9, 0);   /* 2.0f */
        p[k++] = E_I(0x0F, 0, 9, 0xC060);  p[k++] = E_I(0x2B, 8, 9, 4);   /* -3.5f */
        p[k++] = E_I(0x0F, 0, 9, 0x4080);  p[k++] = E_I(0x2B, 8, 9, 8);   /* 4.0f */
        p[k++] = E_I(0x0F, 0, 9, 0x3FC0);  p[k++] = E_I(0x2B, 8, 9, 12);  /* 1.5f */
        p[k++] = E_I(0x0F, 0, 9, 0x3F80);  p[k++] = E_I(0x2B, 8, 9, 16);  /* 1.0f */
        p[k++] = E_I(0x0F, 0, 9, 0x4000);  p[k++] = E_I(0x2B, 8, 9, 20);  /* 2.0f */
        p[k++] = E_I(0x0F, 0, 9, 0xBF80);  p[k++] = E_I(0x2B, 8, 9, 24);  /* -1.0f */
        p[k++] = E_I(0x0F, 0, 9, 0x4100);  p[k++] = E_I(0x2B, 8, 9, 28);  /* 8.0f */
        /* Edge-case vector at +48: 1e30f (overflow), 1.175e-38f (subnormal on *0.5f), -0.0f, 0.5f */
        p[k++] = E_I(0x0F, 0, 9, 0x7149);  p[k++] = E_I(0x0D, 9, 9, 0xF2CA); p[k++] = E_I(0x2B, 8, 9, 48);
        p[k++] = E_I(0x0F, 0, 9, 0x0080);  p[k++] = E_I(0x2B, 8, 9, 52);
        p[k++] = E_I(0x0F, 0, 9, 0x8000);  p[k++] = E_I(0x2B, 8, 9, 56);
        p[k++] = E_I(0x0F, 0, 9, 0x3F00);  p[k++] = E_I(0x2B, 8, 9, 60);
        p[k++] = E_I(0x36, 8, 1, 0);       /* LQC2 vf1, 0(t0) */
        p[k++] = E_I(0x36, 8, 2, 16);      /* LQC2 vf2, 16(t0) */
        p[k++] = E_C2(0xF, 2, 1, 3, 0x28); /* VADD.xyzw vf3, vf1, vf2 */
        p[k++] = E_C2(0xE, 2, 1, 4, 0x2C); /* VSUB.xyz vf4, vf1, vf2 */
        p[k++] = E_C2(0xF, 2, 1, 5, 0x18); /* VMULx.xyzw vf5, vf1, vf2.x */
        p[k++] = E_C2(0xF, 2, 1, 6, 0x19); /* VMULy.xyzw vf6, vf1, vf2.y */
        p[k++] = E_C2(0xF, 2, 1, 7, 0x1A); /* VMULz.xyzw vf7, vf1, vf2.z */
        p[k++] = E_C2(0xF, 2, 1, 8, 0x1B); /* VMULw.xyzw vf8, vf1, vf2.w */
        p[k++] = E_C2S(0xF, 2, 1, 0x2A);   /* VMULA.xyzw ACC, vf1, vf2 */
        p[k++] = E_C2(0xF, 2, 1, 9, 0x29); /* VMADD.xyzw vf9, vf1, vf2 */
        p[k++] = E_C2(0xF, 1, 2, 10, 0x2D);/* VMSUB.xyzw vf10, vf2, vf1 */
        p[k++] = E_C2(0xF, 2, 1, 11, 0x2B);/* VMAX.xyzw vf11, vf1, vf2 */
        p[k++] = E_C2(0xF, 2, 1, 12, 0x2F);/* VMINI.xyzw vf12, vf1, vf2 */
        p[k++] = E_C2S(0xF, 13, 1, 0x30);  /* VMOVE.xyzw vf13, vf1 */
        p[k++] = E_C2S(0xF, 14, 1, 0x31);  /* VMR32.xyzw vf14, vf1 */
        p[k++] = E_C2S(0xE, 2, 3, 0x1F);   /* VCLIPw.xyz vf3, vf2.w */
        p[k++] = E_C2S(0xF, 15, 3, 0x14);  /* VFTOI0.xyzw vf15, vf3 */
        p[k++] = E_C2S(0xF, 16, 15, 0x10); /* VITOF0.xyzw vf16, vf15 */
        p[k++] = E_C2S(0xC, 2, 1, 0x38);   /* VDIV Q, vf1.x, vf2.w */
        p[k++] = E_C2S(0x0, 0, 0, 0x3B);   /* VWAITQ */
        p[k++] = E_C2(0xF, 0, 1, 17, 0x1C);/* VMULq.xyzw vf17, vf1, Q */
        p[k++] = E_C2S(0x8, 2, 0, 0x39);   /* VSQRT Q, vf2.z */
        p[k++] = E_C2S(0x0, 0, 0, 0x3B);   /* VWAITQ */
        p[k++] = E_C2(0xF, 0, 1, 18, 0x1C);/* VMULq.xyzw vf18, vf1, Q */
        /* Pass 6C Top-12 matmul chain + VADDAw/VMSUBw/VFTOI4/VITOF4/VFTOI12/VABS + partial dest */
        p[k++] = E_C2S(0xF, 2, 1, 0x18);   /* VMULAx.xyzw ACC, vf1, vf2.x */
        p[k++] = E_C2S(0xF, 2, 1, 0x09);   /* VMADDAy.xyzw ACC, vf1, vf2.y */
        p[k++] = E_C2S(0xF, 2, 1, 0x0A);   /* VMADDAz.xyzw ACC, vf1, vf2.z */
        p[k++] = E_C2(0xF, 2, 1, 20, 0x0B);/* VMADDw.xyzw vf20, vf1, vf2.w */
        p[k++] = E_C2S(0xF, 2, 1, 0x03);   /* VADDAw.xyzw ACC, vf1, vf2.w */
        p[k++] = E_C2(0xF, 2, 1, 21, 0x0F);/* VMSUBw.xyzw vf21, vf1, vf2.w */
        p[k++] = E_C2(0xE, 2, 1, 22, 0x03);/* VADDw.xyz vf22, vf1, vf2.w */
        p[k++] = E_C2S(0xF, 23, 3, 0x15);  /* VFTOI4.xyzw vf23, vf3 */
        p[k++] = E_C2S(0xF, 24, 23, 0x11); /* VITOF4.xyzw vf24, vf23 */
        p[k++] = E_C2S(0xC, 25, 3, 0x16);  /* VFTOI12.xy vf25, vf3 */
        p[k++] = E_C2S(0xF, 26, 1, 0x1D);  /* VABS.xyzw vf26, vf1 */
        p[k++] = E_C2(0x8, 2, 1, 27, 0x28);/* VADD.x vf27, vf1, vf2 */
        p[k++] = E_C2(0x1, 2, 1, 28, 0x2C);/* VSUB.w vf28, vf1, vf2 */
        p[k++] = E_C2(0x5, 2, 1, 29, 0x2A);/* VMUL.yw vf29, vf1, vf2 */
        p[k++] = E_C2(0xF, 1, 1, 30, 0x2C);/* VSUB.xyzw vf30, vf1, vf1 (exact zero) */
        p[k++] = E_I(0x36, 8, 31, 48);     /* LQC2 vf31, 48(t0) */
        p[k++] = E_C2(0x8, 31, 31, 31, 0x18); /* VMULx.x vf31, vf31, vf31.x (1e30^2 overflow clamp) */
        p[k++] = E_C2(0x4, 31, 31, 31, 0x1B); /* VMULw.y vf31, vf31, vf31.w (subnormal * 0.5f underflow clamp) */
        p[k++] = E_C2(0xF, 2, 1, 0, 0x28); /* VADD.xyzw vf0, vf1, vf2 (vf0 must stay 0,0,0,1!) */
        p[k++] = E_I(0x3E, 8, 9, 32);      /* SQC2 vf9, 32(t0) */
        p[k++] = E_QMFC2(10, 16);          /* QMFC2 t2, vf16 */
        p[k++] = E_QMTC2(10, 19);          /* QMTC2 t2, vf19 */
        p[k++] = 0x00000000u;              /* NOP (flush vu0 flags) */
        p[k++] = 0x00000000u;
        p[k++] = 0x00000000u;
        p[k++] = 0x00000000u;
        p[k++] = 0x00000000u;
        p[k++] = E_CFC2(11, 0);            /* CFC2 t3, vi0 */
        p[k++] = E_CFC2(12, 16);           /* CFC2 t4, status */
        p[k++] = E_CFC2(13, 17);           /* CFC2 t5, mac */
        p[k++] = E_CFC2(14, 18);           /* CFC2 t6, clip */
        p[k++] = E_CFC2(15, 22);           /* CFC2 t7, q */
        p[k++] = E_R(31, 0, 0, 0, 0x08);   /* JR ra */
        p[k++] = 0x00000000u;
        fails += run_diff_test("cop2_vu0_macro", p, k, BASE, &init,
                               BASE, BASE + 0xC00u, NULL, 0, NULL, 0, arena, arena_cap, page_sz, &test_stubs);
    }

    /* Test 10: MMI 128-bit SIMD ops */
    {
        u32 p[128];
        memset(p, 0, sizeof p);
        unsigned k = 0;
        p[k++] = E_I(0x0F, 0, 8, 0x01F0);  /* t0 = 0x01F00400 */
        p[k++] = E_I(0x0D, 8, 8, 0x0400);
        p[k++] = E_I(0x0F, 0, 9, 0x8001);  p[k++] = E_I(0x0D, 9, 9, 0x0003); p[k++] = E_I(0x2B, 8, 9, 0);
        p[k++] = E_I(0x0F, 0, 9, 0x0005);  p[k++] = E_I(0x0D, 9, 9, 0xFFFE); p[k++] = E_I(0x2B, 8, 9, 4);
        p[k++] = E_I(0x0F, 0, 9, 0x7FFF);  p[k++] = E_I(0x0D, 9, 9, 0x0002); p[k++] = E_I(0x2B, 8, 9, 8);
        p[k++] = E_I(0x0F, 0, 9, 0xF000);  p[k++] = E_I(0x0D, 9, 9, 0x5678); p[k++] = E_I(0x2B, 8, 9, 12);
        p[k++] = E_I(0x0F, 0, 9, 0x0010);  p[k++] = E_I(0x0D, 9, 9, 0x0020); p[k++] = E_I(0x2B, 8, 9, 16);
        p[k++] = E_I(0x0F, 0, 9, 0xFFFF);  p[k++] = E_I(0x0D, 9, 9, 0xFFF0); p[k++] = E_I(0x2B, 8, 9, 20);
        p[k++] = E_I(0x0F, 0, 9, 0x00AA);  p[k++] = E_I(0x0D, 9, 9, 0x5500); p[k++] = E_I(0x2B, 8, 9, 24);
        p[k++] = E_I(0x0F, 0, 9, 0x2000);  p[k++] = E_I(0x0D, 9, 9, 0xBA98); p[k++] = E_I(0x2B, 8, 9, 28);
        p[k++] = E_I(0x1E, 8, 10, 0);        /* LQ t2, 0(t0) */
        p[k++] = E_I(0x1E, 8, 11, 16);       /* LQ t3, 16(t0) */
        p[k++] = E_MMI(10, 11, 12, 0x12, 0x09); /* PAND t4 */
        p[k++] = E_MMI(10, 11, 13, 0x12, 0x29); /* POR t5 */
        p[k++] = E_MMI(10, 11, 14, 0x13, 0x09); /* PXOR t6 */
        p[k++] = E_MMI(10, 11, 15, 0x13, 0x29); /* PNOR t7 */
        p[k++] = E_MMI(10, 11, 16, 0x0E, 0x09); /* PCPYLD s0 */
        p[k++] = E_MMI(10, 11, 17, 0x0E, 0x29); /* PCPYUD s1 */
        p[k++] = E_MMI(10, 11, 18, 0x1B, 0x29); /* PCPYH s2 */
        p[k++] = E_MMI(10, 11, 19, 0x00, 0x08); /* PADDW s3 */
        p[k++] = E_MMI(10, 11, 20, 0x01, 0x08); /* PSUBW s4 */
        p[k++] = E_MMI(10, 11, 21, 0x04, 0x08); /* PADDH s5 */
        p[k++] = E_MMI(10, 11, 22, 0x05, 0x08); /* PSUBH s6 */
        p[k++] = E_MMI(10, 11, 23, 0x03, 0x08); /* PMAXW s7 */
        p[k++] = E_MMI(10, 11, 24, 0x03, 0x28); /* PMINW t8 */
        p[k++] = E_MMI(10, 11, 25, 0x07, 0x08); /* PMAXH t9 */
        p[k++] = E_MMI(10, 11, 4,  0x07, 0x28); /* PMINH a0 */
        p[k++] = E_MMI(10, 11, 5,  0x12, 0x08); /* PEXTLW a1 */
        p[k++] = E_MMI(10, 11, 6,  0x12, 0x28); /* PEXTUW a2 */
        p[k++] = E_MMI(10, 11, 7,  0x13, 0x08); /* PPACW a3 */
        p[k++] = E_MMI(10, 11, 2,  0x16, 0x08); /* PEXTLH v0 */
        p[k++] = E_MMI(10, 11, 3,  0x17, 0x08); /* PPACH v1 */
        p[k++] = E_MMI(10, 0,  12, 0x00, 0x04); /* PLZCW t4, t2 */
        p[k++] = E_MMI(10, 0,  13, 0x1F, 0x09); /* PROT3W t5, t2 */
        p[k++] = E_MMI(0,  10, 14, 3,    0x3C); /* PSLLW t6, t2, 3 */
        p[k++] = E_MMI(0,  10, 15, 3,    0x3E); /* PSRLW t7, t2, 3 */
        p[k++] = E_MMI(0,  10, 16, 3,    0x3F); /* PSRAW s0, t2, 3 */
        p[k++] = E_I(0x1F, 8, 17, 32);          /* SQ s1, 32(t0) */
        p[k++] = E_I(0x1F, 8, 19, 48);          /* SQ s3, 48(t0) */
        p[k++] = E_I(0x1F, 8, 24, 64);          /* SQ t8, 64(t0) */
        p[k++] = E_I(0x1F, 8, 25, 80);          /* SQ t9, 80(t0) */
        /* Pass 6C expanded MMI coverage */
        p[k++] = E_MMI(10, 11, 12, 0x10, 0x28); /* PADDUW t4 (saturates lane 3 to 0xFFFFFFFF) */
        p[k++] = E_I(0x1F, 8, 12, 96);
        p[k++] = E_MMI(10, 11, 13, 0x11, 0x28); /* PSUBUW t5 (floors lane 1 to 0) */
        p[k++] = E_I(0x1F, 8, 13, 112);
        p[k++] = E_MMI(10, 11, 14, 0x02, 0x08); /* PCGTW t6 */
        p[k++] = E_I(0x1F, 8, 14, 128);
        p[k++] = E_MMI(10, 11, 15, 0x02, 0x28); /* PCEQW t7 */
        p[k++] = E_I(0x1F, 8, 15, 144);
        p[k++] = E_MMI(10, 11, 16, 0x1A, 0x08); /* PEXTLB s0 */
        p[k++] = E_I(0x1F, 8, 16, 160);
        p[k++] = E_MMI(10, 11, 17, 0x1A, 0x28); /* PEXTUB s1 */
        p[k++] = E_I(0x1F, 8, 17, 176);
        p[k++] = E_MMI(10, 11, 18, 0x1B, 0x08); /* PPACB s2 */
        p[k++] = E_I(0x1F, 8, 18, 192);
        p[k++] = E_MMI(0,  10, 19, 0x1E, 0x09); /* PEXEW s3, t2 */
        p[k++] = E_I(0x1F, 8, 19, 208);
        p[k++] = E_MMI(10, 11, 20, 0x10, 0x08); /* PADDSW s4 */
        p[k++] = E_I(0x1F, 8, 20, 224);
        p[k++] = E_MMI(10, 11, 21, 0x11, 0x08); /* PSUBSW s5 */
        p[k++] = E_I(0x1F, 8, 21, 240);
        p[k++] = E_MMI(0,  10, 22, 4,    0x34); /* PSLLH s6, t2, 4 */
        p[k++] = E_I(0x1F, 8, 22, 256);
        p[k++] = E_MMI(0,  10, 23, 4,    0x36); /* PSRLH s7, t2, 4 */
        p[k++] = E_I(0x1F, 8, 23, 272);
        p[k++] = E_MMI(0,  10, 24, 4,    0x37); /* PSRAH t8, t2, 4 */
        p[k++] = E_I(0x1F, 8, 24, 288);
        p[k++] = E_MMI(0,  10, 25, 0,    0x34); /* PSLLH t9, t2, 0 */
        p[k++] = E_MMI(0,  10, 4,  0,    0x3F); /* PSRAW a0, t2, 0 */
        p[k++] = E_R(31, 0, 0, 0, 0x08);        /* JR ra */
        p[k++] = 0x00000000u;
        fails += run_diff_test("mmi_simd128", p, k, BASE, &init,
                               BASE, BASE + 0xC00u, NULL, 0, NULL, 0, arena, arena_cap, page_sz, &test_stubs);
    }

    /* Test 11: Inline FP DIV/SQRT/RSQRT & COP2 VDIV/VSQRT/VRSQRT edge cases + direct block links */
    {
        #define E_C1S(ft,fs,fd,fn) ((0x11u<<26)|(0x10u<<21)|(((u32)(ft)&31u)<<16)|(((u32)(fs)&31u)<<11)|(((u32)(fd)&31u)<<6)|((u32)(fn)&63u))
        #define E_MTC1(rt,fs)      ((0x11u<<26)|(0x04u<<21)|(((u32)(rt)&31u)<<16)|(((u32)(fs)&31u)<<11))
        #define E_MFC1(rt,fs)      ((0x11u<<26)|(0x00u<<21)|(((u32)(rt)&31u)<<16)|(((u32)(fs)&31u)<<11))
        const u32 blk_b = BASE + 0x180u;
        const u32 blk_c = BASE + 0x200u;
        u32 p[160];
        memset(p, 0, sizeof p);
        unsigned k = 0;
        p[k++] = E_R(31, 0, 16, 0, 0x2D);      /* DADDU s0, ra, zero */
        p[k++] = E_I(0x0F, 0, 8, 0x01F0);      /* t0 = 0x01F00400 */
        p[k++] = E_I(0x0D, 8, 8, 0x0400);
        /* Normal, zero, -zero, overflow, underflow test vectors */
        p[k++] = E_I(0x0F, 0, 9, 0x40F0); p[k++] = E_I(0x2B, 8, 9, 0);   /* 7.5f */
        p[k++] = E_I(0x0F, 0, 9, 0xC010); p[k++] = E_I(0x2B, 8, 9, 4);   /* -2.25f */
        p[k++] = E_I(0x0F, 0, 9, 0x4000); p[k++] = E_I(0x2B, 8, 9, 8);   /* 2.0f */
        p[k++] = E_I(0x0F, 0, 9, 0xC110); p[k++] = E_I(0x2B, 8, 9, 12);  /* -9.0f */
        p[k++] = E_I(0x0F, 0, 9, 0x4040); p[k++] = E_I(0x2B, 8, 9, 16);  /* 3.0f */
        p[k++] = E_I(0x0F, 0, 9, 0xC0A0); p[k++] = E_I(0x2B, 8, 9, 20);  /* -5.0f */
        p[k++] = E_I(0x0F, 0, 9, 0xC080); p[k++] = E_I(0x2B, 8, 9, 24);  /* -4.0f */
        p[k++] = E_I(0x0F, 0, 9, 0x0000); p[k++] = E_I(0x2B, 8, 9, 28);  /* +0.0f */
        p[k++] = E_I(0x0F, 0, 9, 0x8000); p[k++] = E_I(0x2B, 8, 9, 32);  /* -0.0f */
        p[k++] = E_I(0x0F, 0, 9, 0x3F80); p[k++] = E_I(0x2B, 8, 9, 36);  /* +1.0f */
        p[k++] = E_I(0x0F, 0, 9, 0xBF80); p[k++] = E_I(0x2B, 8, 9, 40);  /* -1.0f */
        p[k++] = E_I(0x0F, 0, 9, 0x7149); p[k++] = E_I(0x0D, 9, 9, 0xF2CA); p[k++] = E_I(0x2B, 8, 9, 44); /* 1e30f */
        p[k++] = E_I(0x0F, 0, 9, 0x1E3C); p[k++] = E_I(0x0D, 9, 9, 0xE508); p[k++] = E_I(0x2B, 8, 9, 48); /* ~1e-20f */
        p[k++] = E_I(0x0F, 0, 9, 0x0DB3); p[k++] = E_I(0x0D, 9, 9, 0x1838); p[k++] = E_I(0x2B, 8, 9, 52); /* ~1e-30f */
        p[k++] = E_I(0x0F, 0, 9, 0x60AD); p[k++] = E_I(0x0D, 9, 9, 0x78EC); p[k++] = E_I(0x2B, 8, 9, 56); /* ~1e20f */

        /* Load COP1 registers and test DIV.S / SQRT.S / RSQRT.S */
        p[k++] = E_I(0x31, 8, 1, 0);   /* f1 = 7.5f */
        p[k++] = E_I(0x31, 8, 2, 4);   /* f2 = -2.25f */
        p[k++] = E_I(0x31, 8, 3, 8);   /* f3 = 2.0f */
        p[k++] = E_I(0x31, 8, 4, 12);  /* f4 = -9.0f */
        p[k++] = E_I(0x31, 8, 5, 16);  /* f5 = 3.0f */
        p[k++] = E_I(0x31, 8, 6, 20);  /* f6 = -5.0f */
        p[k++] = E_I(0x31, 8, 7, 24);  /* f7 = -4.0f */
        p[k++] = E_I(0x31, 8, 8, 28);  /* f8 = +0.0f */
        p[k++] = E_I(0x31, 8, 9, 32);  /* f9 = -0.0f */
        p[k++] = E_I(0x31, 8, 10, 36); /* f10 = +1.0f */
        p[k++] = E_I(0x31, 8, 11, 40); /* f11 = -1.0f */
        p[k++] = E_I(0x31, 8, 12, 44); /* f12 = 1e30f */
        p[k++] = E_I(0x31, 8, 13, 48); /* f13 = 1e-20f */
        p[k++] = E_I(0x31, 8, 14, 52); /* f14 = 1e-30f */
        p[k++] = E_I(0x31, 8, 15, 56); /* f15 = 1e20f */

        p[k++] = E_C1S(2, 1, 16, 0x03);   /* f16 = 7.5 / -2.25 */
        p[k++] = E_C1S(3, 0, 17, 0x04);   /* f17 = sqrt(2.0) */
        p[k++] = E_C1S(4, 0, 18, 0x04);   /* f18 = sqrt(-9.0) */
        p[k++] = E_C1S(3, 5, 19, 0x16);   /* f19 = rsqrt(3.0, 2.0) */
        p[k++] = E_C1S(7, 6, 20, 0x16);   /* f20 = rsqrt(-5.0, -4.0) */
        p[k++] = E_C1S(5, 8, 21, 0x03);   /* f21 = +0.0 / 3.0 */
        p[k++] = E_C1S(5, 9, 22, 0x03);   /* f22 = -0.0 / 3.0 */
        p[k++] = E_C1S(8, 10, 23, 0x03);  /* f23 = +1.0 / +0.0 */
        p[k++] = E_C1S(9, 11, 24, 0x03);  /* f24 = -1.0 / -0.0 */
        p[k++] = E_C1S(8, 0, 25, 0x04);   /* f25 = sqrt(+0.0) */
        p[k++] = E_C1S(9, 0, 26, 0x04);   /* f26 = sqrt(-0.0) */
        p[k++] = E_C1S(8, 10, 27, 0x16);  /* f27 = rsqrt(+1.0, +0.0) */
        p[k++] = E_C1S(8, 11, 28, 0x16);  /* f28 = rsqrt(-1.0, +0.0) */
        p[k++] = E_C1S(13, 12, 29, 0x03); /* f29 = 1e30 / 1e-20 (overflow -> +FMAX) */
        p[k++] = E_C1S(15, 14, 30, 0x03); /* f30 = 1e-30 / 1e20 (underflow -> +0.0) */

        /* Jump forward to blk_b (tests forward pending direct link) */
        p[k++] = E_J(0x02, blk_b);
        p[k++] = E_I(0x09, 0, 4, 5);      /* a0 = 5 */

        /* blk_b (+0x180, word 96): COP2 VDIV/VSQRT/VRSQRT + loop via direct branch */
        unsigned kb = 96;
        p[kb++] = E_I(0x36, 8, 1, 0);     /* vf1 = {7.5, -2.25, 2.0, -9.0} */
        p[kb++] = E_I(0x36, 8, 2, 16);    /* vf2 = {3.0, -5.0, -4.0, +0.0} */
        p[kb++] = E_I(0x36, 8, 3, 32);    /* vf3 = {-0.0, +1.0, -1.0, 1e30} */
        p[kb++] = E_C2S(0x4, 1, 1, 0x38); /* VDIV Q, vf1.x, vf1.y */
        p[kb++] = E_C2(0x8, 0, 3, 4, 0x1C); /* vf4.x = vf3.x * Q */
        p[kb++] = E_C2S(0x8, 1, 0, 0x39); /* VSQRT Q, vf1.z */
        p[kb++] = E_C2(0x4, 0, 3, 4, 0x1C); /* vf4.y = vf3.y * Q */
        p[kb++] = E_C2S(0x8, 2, 2, 0x3A); /* VRSQRT Q, vf2.x, vf2.z */
        p[kb++] = E_C2(0x2, 0, 3, 4, 0x1C); /* vf4.z = vf3.z * Q */
        p[kb++] = E_C2S(0xC, 2, 3, 0x38); /* VDIV Q, vf3.x, vf2.w (-0/+0) */
        p[kb++] = E_C2(0x1, 0, 3, 4, 0x1C); /* vf4.w = vf3.w * Q */
        p[kb++] = E_C2S(0xC, 3, 0, 0x39); /* VSQRT Q, vf3.w (1e30) */
        p[kb++] = E_C2S(0x0, 0, 0, 0x3B); /* VWAITQ */
        p[kb++] = E_J(0x03, blk_c);       /* JAL blk_c */
        p[kb++] = E_I(0x09, 0, 5, 0);     /* a1 = 0 */
        p[kb++] = E_R(16, 0, 0, 0, 0x08); /* JR s0 */
        p[kb++] = 0x00000000u;

        /* blk_c (+0x200, word 128): countdown loop testing BEQ/BNE direct links */
        unsigned kc = 128;
        p[kc++] = E_I(0x09, 5, 5, 3);     /* a1 += 3 */
        p[kc++] = E_I(0x09, 4, 4, -1);    /* a0 -= 1 */
        p[kc++] = E_I(0x05, 4, 0, -3);    /* BNE a0, zero, blk_c */
        p[kc++] = 0x00000000u;
        p[kc++] = E_I(0x04, 4, 0, 1);     /* BEQ a0, zero, +1 */
        p[kc++] = 0x00000000u;
        p[kc++] = E_I(0x09, 5, 5, 99);    /* skipped */
        p[kc++] = E_R(31, 0, 0, 0, 0x08); /* JR ra */
        p[kc++] = E_I(0x09, 5, 5, 7);     /* delay: a1 += 7 */

        #undef E_C1S
        #undef E_MTC1
        #undef E_MFC1
        fails += run_diff_test("fdiv_fsqrt_vdiv_edges", p, kc, BASE, &init,
                               BASE, BASE + 0xC00u, NULL, 0, NULL, 0, arena, arena_cap, page_sz, &test_stubs);
    }

#undef E_R
#undef E_I
#undef E_J
#undef E_MMI
#undef E_C2
#undef E_C2S
#undef E_QMFC2
#undef E_QMTC2
#undef E_CFC2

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

    release_arena_locked();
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
    reset_links_locked();

    long ps = sysconf(_SC_PAGESIZE);
    g_page_size = (ps > 0) ? (size_t)ps : 4096u;
    g_arena_cap = JIT_ARENA_SIZE;
    if (probe_dual_map_wx(g_page_size) == 0
        && alloc_dual_map_arena(g_arena_cap, &g_arena, &g_arena_rw, &g_arena_fd) == 0) {
        g_wx_dual_mapped = 1;
    } else {
        g_arena = (u8 *)mmap(NULL, g_arena_cap, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (g_arena == MAP_FAILED) {
            g_arena = NULL;
            pthread_mutex_unlock(&g_jit_lock);
            return -1;
        }
        g_arena_rw = g_arena;
        g_arena_fd = -1;
        g_wx_dual_mapped = 0;
    }

    u32 count = (text_hi - text_lo) >> 2;
    g_block_tbl    = (void **)calloc(count, sizeof(void *));
    g_override_tbl = (ps2_fn *)calloc(count, sizeof(ps2_fn));
    g_hook_tbl     = (ps2_fn *)calloc(count, sizeof(ps2_fn));
    g_emit_scratch = (u32 *)malloc(JIT_EMIT_BUF_INSNS * sizeof(u32));
    if (!g_block_tbl || !g_override_tbl || !g_hook_tbl || !g_emit_scratch) {
        release_arena_locked();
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

    if (emit_page0_trampoline(g_arena, g_arena_rw, g_page_size,
                              JIT_PREEMPT_BUDGET, g_wx_dual_mapped, &g_stubs) != 0) {
        release_arena_locked();
        pthread_mutex_unlock(&g_jit_lock);
        return -1;
    }
    g_enter_fn = (jit_enter_fn)(void *)g_arena;
    g_code_used = g_page_size;

    g_rt_cfg.ram = ps2_ram;
    g_rt_cfg.spr = ps2_spr;
    g_rt_cfg.block_tbl = g_block_tbl;
    g_rt_cfg.helpers = &g_helpers;
    g_rt_cfg.text_lo = g_text_lo;
    g_rt_cfg.text_span = g_text_hi - g_text_lo;

    clock_gettime(CLOCK_MONOTONIC, &g_last_save_ts);
    try_load_cache_locked();

    atomic_store_explicit(&g_jit_active, 1, memory_order_release);
    pthread_mutex_unlock(&g_jit_lock);

    ps2_log("arm64-jit: active (text=%08X..%08X arena=%uMiB wx=%s cache_hit=%d blocks=%u selftest=PASS)",
            g_text_lo, g_text_hi, (u32)(g_arena_cap / (1024u * 1024u)),
            g_wx_dual_mapped ? "dual-map" : "mprotect",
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
        if (PS2_UNLIKELY(!__atomic_load_n(&g_block_tbl[idx], __ATOMIC_ACQUIRE))) {
            if (!jit_compile_at(pc)) {
                static int logged_fallback = 0;
                if (!logged_fallback) {
                    logged_fallback = 1;
                    ps2_log("arm64-jit: compile declined at %08X (depth=%u); falling back to R5900 interpreter block",
                            pc, atomic_load_explicit(&g_dispatch_depth, memory_order_relaxed));
                }
                JIT_PROF_INC(interp_fallbacks);
                pc = ps2_r5900_exec_one_block(ctx, pc);
                continue;
            }
        }
        JIT_PROF_INC(dispatch_entries);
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

static u32 pick_top_hist(const u64 *hist, u32 hist_n, ps2_jit_op_stat *out,
                         void (*name_fn)(u32, char[20])) {
    u32 n = 0u;
    for (u32 b = 0u; b < hist_n; b++) {
        u64 c = __atomic_load_n(&hist[b], __ATOMIC_RELAXED);
        if (c == 0ull) continue;
        u32 pos = n;
        if (n < PS2_JIT_TOP_OPS) {
            n++;
        } else if (c <= out[PS2_JIT_TOP_OPS - 1].count) {
            continue;
        } else {
            pos = PS2_JIT_TOP_OPS - 1;
        }
        while (pos > 0u && c > out[pos - 1].count) {
            out[pos] = out[pos - 1];
            pos--;
        }
        out[pos].bucket = b;
        out[pos].count = c;
        name_fn(b, out[pos].name);
    }
    return n;
}

void ps2_arm64_jit_prof_set(int on, int reset) {
    if (reset) {
        atomic_store_explicit(&g_prof_active, 0, memory_order_release);
        memset(&g_prof, 0, sizeof g_prof);
    }
    atomic_store_explicit(&g_prof_active, on ? 1 : 0, memory_order_release);
}

void ps2_arm64_jit_prof_snapshot(ps2_jit_prof_t *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->active = atomic_load_explicit(&g_prof_active, memory_order_relaxed);
    ps2_arm64_jit_stats(&out->jit_active, &out->blocks, &out->code_kb, &out->cache_hit);
    out->cop2_calls        = __atomic_load_n(&g_prof.cop2_calls, __ATOMIC_RELAXED);
    out->mmi_calls         = __atomic_load_n(&g_prof.mmi_calls, __ATOMIC_RELAXED);
    out->preempt_calls     = __atomic_load_n(&g_prof.preempt_calls, __ATOMIC_RELAXED);
    out->unaligned_calls   = __atomic_load_n(&g_prof.unaligned_calls, __ATOMIC_RELAXED);
    out->slow_mem_calls    = __atomic_load_n(&g_prof.slow_mem_calls, __ATOMIC_RELAXED);
    out->div_calls         = __atomic_load_n(&g_prof.div_calls, __ATOMIC_RELAXED);
    out->fp_helper_calls   = __atomic_load_n(&g_prof.fp_helper_calls, __ATOMIC_RELAXED);
    out->fclamp_slow_calls = __atomic_load_n(&g_prof.fclamp_slow_calls, __ATOMIC_RELAXED);
    out->vu0_adv_calls     = __atomic_load_n(&g_prof.vu0_adv_calls, __ATOMIC_RELAXED);
    out->override_calls    = __atomic_load_n(&g_prof.override_calls, __ATOMIC_RELAXED);
    out->hook_calls        = __atomic_load_n(&g_prof.hook_calls, __ATOMIC_RELAXED);
    out->interp_fallbacks  = __atomic_load_n(&g_prof.interp_fallbacks, __ATOMIC_RELAXED);
    out->dispatch_entries  = __atomic_load_n(&g_prof.dispatch_entries, __ATOMIC_RELAXED);
    out->top_cop2_n = pick_top_hist(g_prof.cop2_hist, JIT_COP2_HIST_N, out->top_cop2, cop2_bucket_name);
    out->top_mmi_n  = pick_top_hist(g_prof.mmi_hist,  JIT_MMI_HIST_N,  out->top_mmi,  mmi_bucket_name);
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

void ps2_arm64_jit_prof_set(int on, int reset) {
    (void)on; (void)reset;
}

void ps2_arm64_jit_prof_snapshot(ps2_jit_prof_t *out) {
    if (out) memset(out, 0, sizeof *out);
}

#endif
