#ifndef PS2_ARM64_JIT_H
#define PS2_ARM64_JIT_H

#include "ps2_cleanroom.h"

#ifdef __cplusplus
extern "C" {
#endif

int  ps2_arm64_jit_init(const char *cache_dir, u32 text_lo, u32 text_hi,
                        const u8 elf_sha256[32],
                        const ps2_cleanroom_binding *overrides, unsigned n_overrides,
                        const ps2_cleanroom_binding *hooks, unsigned n_hooks);
int  ps2_arm64_jit_is_active(void);
void ps2_arm64_jit_dispatch(ps2_ctx *ctx, u32 addr);
void ps2_arm64_jit_save_cache(void);
int  ps2_arm64_jit_selftest(void);
void ps2_arm64_jit_stats(int *active, u32 *blocks, u32 *code_kb, int *cache_hit);

#ifdef __cplusplus
}
#endif

#endif
