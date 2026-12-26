/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_UI_MOBILE_H
#define PS2_UI_MOBILE_H

#include "ps2_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

void  ps2_ui_mobile_init(SDL_Window *window, float base_dpi);
void *ps2_ui_mobile_serif_font(void);
void  ps2_ui_mobile_compute_viewport(ps2_ui_viewport *out);
void  ps2_ui_mobile_apply_style(const ps2_ui_viewport *vp_in);
void  ps2_ui_mobile_sync_style(const ps2_ui_viewport *vp);
void  ps2_ui_mobile_draw_menu(const ps2_ui_viewport *vp);
void  ps2_ui_mobile_draw_simulated_frame(const ps2_ui_viewport *vp);
int   ps2_ui_mobile_process_touch_event(const SDL_Event *e);
float ps2_ui_mobile_effective_dpi(void);
float ps2_ui_mobile_font_scale(const ps2_ui_viewport *vp);
void  ps2_ui_mobile_poll_hot_files(void);
int   ps2_ui_mobile_exec_command(const char *raw_line);
int   ps2_ui_mobile_get_tab(void);
void  ps2_ui_mobile_set_tab(int tab);
int   ps2_ui_mobile_theme_reload_count(void);
void  ps2_ui_mobile_force_reload(void);
int   ps2_ui_mobile_set_sim_viewport(float w, float h, float dpi);
void  ps2_ui_mobile_reset_sim_viewport(void);

#ifdef __cplusplus
}
#endif

#endif
