/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_CHD_H
#define PS2_CHD_H

#include "ps2_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ps2_chd ps2_chd;

/* Returns 1 if fd begins with the 8-byte CHD magic "MComprHD", else 0. */
int      ps2_chd_probe_fd(int fd);

/* Opens a CHD image from an already-opened POSIX fd.
 * Ownership of fd stays with the caller (ps2_chd_close does NOT close fd). */
ps2_chd *ps2_chd_open_fd(int fd, const char *label);

/* Frees CHD decoder state and hunk cache. Does NOT close the underlying fd. */
void     ps2_chd_close(ps2_chd *c);

/* Reads len bytes starting at logical ISO byte offset into dst.
 * Returns 0 on success, -1 on failure. */
int      ps2_chd_read_at(ps2_chd *c, u64 logical_iso_off, u32 len, u8 *dst);

/* Logs codec, hunk geometry, and cache statistics. */
void     ps2_chd_report(const ps2_chd *c);

#ifdef __cplusplus
}
#endif

#endif
