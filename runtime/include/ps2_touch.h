/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_TOUCH_H
#define PS2_TOUCH_H

#include <SDL3/SDL.h>
#include "ps2_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PS2_TCLUSTER_LSTICK = 0,
    PS2_TCLUSTER_RSTICK = 1,
    PS2_TCLUSTER_DPAD = 2,
    PS2_TCLUSTER_FACE = 3,
    PS2_TCLUSTER_LSHOULDER = 4, /* Reserved for responsive_v3 migration. */
    PS2_TCLUSTER_RSHOULDER = 5, /* Reserved for responsive_v3 migration. */
    PS2_TCLUSTER_SYSTEM = 6, /* Reserved for responsive_v3 migration. */
    PS2_TCLUSTER_L3 = 7, /* Reserved for touch-layout compatibility. */
    PS2_TCLUSTER_R3 = 8,
    PS2_TCLUSTER_L1 = 9,
    PS2_TCLUSTER_L2 = 10,
    PS2_TCLUSTER_R1 = 11,
    PS2_TCLUSTER_R2 = 12,
    PS2_TCLUSTER_SEL = 13,
    PS2_TCLUSTER_MENU = 14,
    PS2_TCLUSTER_START = 15,
    PS2_TCLUSTER_COUNT = 16
} ps2_touch_cluster_id;

typedef enum {
    PS2_TPRESET_DEFAULT = 0,
    PS2_TPRESET_DOGFIGHT = 1,
    PS2_TPRESET_CLAW = 2,
    PS2_TPRESET_COMPACT = 3,
    PS2_TPRESET_COUNT = 4
} ps2_touch_preset_id;

typedef enum {
    PS2_TRSTICK_VIRTUAL = 0,
    PS2_TRSTICK_TOUCH_DRAG = 1
} ps2_touch_rstick_mode_id;

typedef enum {
    PS2_TCAM_ZONE_RIGHT = 0,
    PS2_TCAM_ZONE_FULL = 1
} ps2_touch_cam_zone_id;

typedef struct {
    int   id;
    char  key[24];
    char  name[32];
    float ox, oy;
    float scale;
    float spread;
    int   visible;
    float cx, cy;
    float min_x, min_y, max_x, max_y;
} ps2_touch_cluster_info;

typedef struct {
    int   index;
    int   cluster;
    char  key[16];
    char  label[16];
    float cx, cy;
    float hw, hh;
    float r;
    int   visible;
    int   held;
    int   is_stick;
} ps2_touch_control_info;

typedef struct {
    int  valid;
    int  overlap_count;
    int  out_of_bounds_count;
    char overlap_pairs[256];
    char oob_keys[128];
} ps2_touch_validation;

void  ps2_touch_init(void);
void  ps2_touch_service(void);
void  ps2_touch_poll_hot_reload(void);
void  ps2_touch_reload_now(void);
void  ps2_touch_save_now(void);
void  ps2_touch_reset_layout(void);
int   ps2_touch_reload_count(void);
void  ps2_touch_fps_anchor(float *out_x, float *out_y, float *out_pivot_x);

int   ps2_touch_enabled(void);
void  ps2_touch_set_enabled(int on);
float ps2_touch_opacity(void);
void  ps2_touch_set_opacity(float alpha);
float ps2_touch_global_scale(void);
void  ps2_touch_set_global_scale(float scale);
int   ps2_touch_floating_sticks(void);
void  ps2_touch_set_floating_sticks(int on);
int   ps2_touch_dpad_diagonal(void);
void  ps2_touch_set_dpad_diagonal(int on);
int   ps2_touch_snap_grid(void);
void  ps2_touch_set_snap_grid(int on);
int   ps2_touch_rstick_mode(void);
void  ps2_touch_set_rstick_mode(int mode);
int   ps2_touch_cam_zone(void);
void  ps2_touch_set_cam_zone(int zone);
float ps2_touch_cam_sensitivity(void);
void  ps2_touch_set_cam_sensitivity(float sens);
int   ps2_touch_cam_invert_x(void);
void  ps2_touch_set_cam_invert_x(int on);
int   ps2_touch_cam_invert_y(void);
void  ps2_touch_set_cam_invert_y(int on);
int   ps2_touch_cam_indicator(void);
void  ps2_touch_set_cam_indicator(int on);
int   ps2_touch_cam_auto_recenter(void);
void  ps2_touch_set_cam_auto_recenter(int on);
int   ps2_touch_cam_double_tap_r3(void);
void  ps2_touch_set_cam_double_tap_r3(int on);
int   ps2_touch_title_prompt_tap(void);
void  ps2_touch_set_title_prompt_tap(int on);
int   ps2_touch_idle_hide_sec(void);
void  ps2_touch_set_idle_hide_sec(int sec);
int   ps2_touch_idle_hidden(void);
int   ps2_touch_dual_control_mode(void);
void  ps2_touch_set_dual_control_mode(int on);
int   ps2_touch_dual_cam_only_active(void);
void  ps2_touch_notify_gamepad_disconnected(void);
int   ps2_touch_cam_drag_active(void);
int   ps2_touch_visible(void);
void  ps2_touch_notify_gamepad_active(void);

int   ps2_touch_active_preset(void);
void  ps2_touch_apply_preset(int preset_id);
const char *ps2_touch_preset_name(int preset_id);

void  ps2_touch_editor_enter(void);
void  ps2_touch_editor_exit(int save_changes);
int   ps2_touch_editor_active(void);
int   ps2_touch_editor_event(const SDL_Event *e);
void  ps2_touch_editor_draw(void);

int   ps2_touch_get_selected_cluster(void);
void  ps2_touch_set_selected_cluster(int cluster_id);
int   ps2_touch_cluster_from_name(const char *name);
int   ps2_touch_get_cluster_info(int cluster_id, ps2_touch_cluster_info *out);
int   ps2_touch_set_cluster(int cluster_id, float ox, float oy, float scale, float spread, int visible);
void  ps2_touch_reset_cluster(int cluster_id);
void  ps2_touch_mirror_cluster(int src_cluster_id);
int   ps2_touch_control_count(void);
int   ps2_touch_get_control_info(int idx, ps2_touch_control_info *out);
void  ps2_touch_validate_layout(ps2_touch_validation *out);

int   ps2_touch_event(const SDL_Event *e);
void  ps2_touch_apply(float value[PS2_ACT_COUNT]);
void  ps2_touch_draw(void);

#ifdef __cplusplus
}
#endif

#endif
