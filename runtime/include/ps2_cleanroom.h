/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_CLEANROOM_H
#define PS2_CLEANROOM_H

#include "ps2_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PS2_CLEANROOM_RET_SENTINEL 0xDEAD0000u

typedef void (*ps2_cleanroom_progress_fn)(float progress, const char *detail, void *user);

typedef struct ps2_cleanroom_binding {
    u32 addr;
    ps2_fn fn;
} ps2_cleanroom_binding;

void   ps2_cleanroom_init_tables(void);
int    ps2_cleanroom_process_disc(const char *cache_dir,
                                    ps2_cleanroom_progress_fn cb,
                                    void *user,
                                    char *err_buf,
                                    size_t err_cap);
int    ps2_cleanroom_is_ready(void);
u32    ps2_cleanroom_entry_point(void);
void   ps2_cleanroom_dispatch(ps2_ctx *ctx, u32 addr);
ps2_fn ps2_cleanroom_lookup(u32 addr);
int    ps2_cleanroom_fn_known(u32 addr);
void   ps2_cleanroom_text_bounds(u32 *lo, u32 *hi);
int    ps2_cleanroom_selftest(void);
void   ps2_cleanroom_slerp_stats(u64 *slerp_clamps, u64 *acosf_clamps);

int    ps2_r5900_init(u32 text_lo, u32 text_hi,
                      const ps2_cleanroom_binding *overrides, unsigned n_overrides,
                      const ps2_cleanroom_binding *hooks, unsigned n_hooks);
void   ps2_r5900_dispatch(ps2_ctx *ctx, u32 addr);
u32    ps2_r5900_exec_one_block(ps2_ctx *ctx, u32 pc);
int    ps2_r5900_selftest(void);
void   ps2_r5900_exec_cop2(ps2_ctx *ctx, u32 pc, u32 w);
void   ps2_r5900_exec_mmi(ps2_ctx *ctx, u32 pc, u32 w);

#ifdef __cplusplus
}
#endif

#endif
