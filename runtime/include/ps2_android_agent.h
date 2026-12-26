/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_ANDROID_AGENT_H
#define PS2_ANDROID_AGENT_H

#include "ps2_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

void ps2_agent_tick(void);
void ps2_agent_apply_pad(float value[PS2_ACT_COUNT]);
int  ps2_agent_has_pad_override(void);
int  ps2_agent_needs_redraw(void);
int  ps2_agent_exec_command(const char *cmd, char *out_json, int out_cap);
void ps2_agent_perf_log_status(int *recording, char *state_buf, int state_cap,
                               int *seconds_logged, char *file_buf, int file_cap);

#ifdef __cplusplus
}
#endif

#endif
