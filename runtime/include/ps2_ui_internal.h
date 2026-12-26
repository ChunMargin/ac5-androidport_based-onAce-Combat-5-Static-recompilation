/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_UI_INTERNAL_H
#define PS2_UI_INTERNAL_H

#include <SDL3/SDL.h>

struct ps2_ui_preset_info {
    const char *name;
    const char *blurb;
};

extern const ps2_ui_preset_info ps2_ui_presets[4];
extern SDL_Window *ps2_ui_g_window;
extern float ps2_ui_g_dpi;
extern float ps2_ui_g_max_aniso;

void ps2_ui_shared_changed(int dirty);
void ps2_ui_shared_gfx_changed(int dirty);
bool ps2_ui_shared_slider_pct(const char *label, float *v, float lo, float hi);
void ps2_ui_shared_aspect_controls(void);
void ps2_ui_shared_present_controls(void);
void ps2_ui_shared_internal_res_status(void);
void ps2_ui_shared_internal_res_control(void);
void ps2_ui_shared_stick_view(int s, float size);
void ps2_ui_shared_binding_table(bool pad);

#endif
