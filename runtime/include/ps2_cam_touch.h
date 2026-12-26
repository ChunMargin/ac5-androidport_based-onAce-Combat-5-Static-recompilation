/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_CAM_TOUCH_H
#define PS2_CAM_TOUCH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int      flight_active;
    int      override_active;
    int      touch_held;
    int      gyro_hold;
    int      returning;
    int      auto_recenter;
    int      view_mode;
    int      on_ground;
    int      target_look;
    int      locked;
    uint32_t cam_ptr;
    float    yaw_rad;
    float    pitch_rad;
    float    game_yaw_rad;
    float    game_pitch_rad;
    uint64_t last_field;
} ps2_cam_touch_state;

void ps2_cam_touch_set_auto_recenter(int on);
void ps2_cam_touch_set_gyro_hold(int active);
void ps2_cam_touch_begin(void);
void ps2_cam_touch_add_delta(float dyaw_rad, float dpitch_rad);
void ps2_cam_touch_gyro_add_delta(float dyaw_rad, float dpitch_rad);
void ps2_cam_touch_end(void);
void ps2_cam_touch_recenter(void);
void ps2_cam_touch_yield_to_rstick(void);
void ps2_cam_touch_reset(void);
int  ps2_cam_touch_is_flight_active(void);
int  ps2_cam_touch_is_offset(void);
void ps2_cam_touch_get_state(ps2_cam_touch_state *out);

typedef struct {
    int      active;
    int      enabled;
    int      mode;       /* 0 = 0% mini-map, 1 = 33%, 2 = 66%, 3 = 100% full map */
    float    zoom;       /* AC5 radar zoom float at radar+1136: 0.0 / 0.125 / 0.25 / 0.50 */
    int      ctrl_type;
    uint64_t last_field;
} ps2_radar_map_state;

void ps2_radar_map_get_state(ps2_radar_map_state *out);

#ifdef __cplusplus
}
#endif

#endif
