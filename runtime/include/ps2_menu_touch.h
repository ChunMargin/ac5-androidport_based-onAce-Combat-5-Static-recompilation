/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_MENU_TOUCH_H
#define PS2_MENU_TOUCH_H

#include <stdint.h>
#include "ps2_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PS2_MENU_TOUCH_MAX_ITEMS 64

typedef struct {
    uint8_t  depth;
    uint8_t  index;
    uint8_t  enabled;
    uint8_t  selected;
    float    x0, y0, x1, y1;
    uint32_t level_addr;
    uint32_t node_addr;
    char     label[32];
} ps2_menu_touch_item;

typedef struct {
    int      active;
    int      in_flight;
    int      count;
    int      active_depth;
    int      active_sel;
    int      active_max;
    int      stepping;
    int      step_target_depth;
    int      step_target_idx;
    uint64_t draw_field;
    uint64_t input_field;
    ps2_menu_touch_item items[PS2_MENU_TOUCH_MAX_ITEMS];
} ps2_menu_touch_snapshot;

typedef struct {
    int   depth;
    int   index;
    int   enabled;
    int   selected;
    float gx0, gy0, gx1, gy1;
    float hx0, hy0, hx1, hy1;
    char  label[32];
} ps2_menu_touch_hit;

typedef enum {
    PS2_TOUCH_SCREEN_NORMAL = 0,
    PS2_TOUCH_SCREEN_BOOT = 1,
    PS2_TOUCH_SCREEN_TITLE = 2,
    PS2_TOUCH_SCREEN_FMV = 3
} ps2_touch_screen_mode;

typedef struct {
    int      active;
    int      is_arcade;
    int      suppressed;
    float    alpha;
    float    gx0, gy0, gx1, gy1;
    uint64_t last_field;
} ps2_title_prompt_state;

void ps2_menu_touch_note_scene(uint32_t obj, uint32_t tab,
                               uint32_t major, uint32_t minor, uint32_t fn);
int  ps2_menu_touch_screen_mode(void);
int  ps2_menu_touch_is_arcade_title(void);
const char *ps2_menu_touch_screen_mode_name(int mode);
void ps2_menu_touch_set_prompt_replace(int on);
int  ps2_menu_touch_get_title_prompt(ps2_title_prompt_state *out);
int  ps2_menu_touch_guest_rect_to_host(float gx0, float gy0, float gx1, float gy1,
                                       float disp_w, float disp_h,
                                       float *hx0, float *hy0,
                                       float *hx1, float *hy1);

int  ps2_menu_touch_is_active(void);
int  ps2_menu_touch_in_flight(void);
int  ps2_menu_touch_get_snapshot(ps2_menu_touch_snapshot *out);
int  ps2_menu_touch_hit_test(float norm_x, float norm_y, ps2_menu_touch_hit *out);
int  ps2_menu_touch_item_host_rect(const ps2_menu_touch_item *item,
                                   float disp_w, float disp_h,
                                   float *hx0, float *hy0,
                                   float *hx1, float *hy1);
int  ps2_menu_touch_trigger(const ps2_menu_touch_hit *hit);
void ps2_menu_touch_trigger_back(void);
void ps2_menu_touch_cancel(void);
void ps2_menu_touch_apply(float value[PS2_ACT_COUNT]);

#ifdef __cplusplus
}
#endif

#endif
