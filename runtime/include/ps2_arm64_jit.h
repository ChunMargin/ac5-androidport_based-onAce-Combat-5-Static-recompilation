/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_ARM64_JIT_H
#define PS2_ARM64_JIT_H

#include "ps2_cleanroom.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PS2_JIT_TOP_OPS 12

typedef struct ps2_jit_op_stat {
    u32  bucket;
    u64  count;
    char name[20];
} ps2_jit_op_stat;

typedef struct ps2_jit_prof_t {
    int active;
    int jit_active;
    u32 blocks;
    u32 code_kb;
    int cache_hit;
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
    u32 top_cop2_n;
    ps2_jit_op_stat top_cop2[PS2_JIT_TOP_OPS];
    u32 top_mmi_n;
    ps2_jit_op_stat top_mmi[PS2_JIT_TOP_OPS];
} ps2_jit_prof_t;

int  ps2_arm64_jit_init(const char *cache_dir, u32 text_lo, u32 text_hi,
                        const u8 elf_sha256[32],
                        const ps2_cleanroom_binding *overrides, unsigned n_overrides,
                        const ps2_cleanroom_binding *hooks, unsigned n_hooks);
int  ps2_arm64_jit_is_active(void);
void ps2_arm64_jit_dispatch(ps2_ctx *ctx, u32 addr);
void ps2_arm64_jit_save_cache(void);
int  ps2_arm64_jit_selftest(void);
void ps2_arm64_jit_stats(int *active, u32 *blocks, u32 *code_kb, int *cache_hit);
void ps2_arm64_jit_prof_set(int on, int reset);
void ps2_arm64_jit_prof_snapshot(ps2_jit_prof_t *out);

#ifdef __cplusplus
}
#endif

#endif
