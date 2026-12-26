/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_GYRO_H
#define PS2_GYRO_H

#include <SDL3/SDL.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    PS2_GYRO_MODE_OFF    = 0,
    PS2_GYRO_MODE_ALWAYS = 1,
    PS2_GYRO_MODE_HOLD   = 2
};

enum {
    PS2_GYRO_VIEW_HUD     = (1 << 0),
    PS2_GYRO_VIEW_THIRD   = (1 << 1),
    PS2_GYRO_VIEW_COCKPIT = (1 << 2),
    PS2_GYRO_VIEW_ALL     = (PS2_GYRO_VIEW_HUD | PS2_GYRO_VIEW_THIRD | PS2_GYRO_VIEW_COCKPIT)
};

typedef struct {
    int      mode;
    int      gyro_available;
    int      accel_available;
    int      gyro_open;
    int      accel_open;
    int      active;
    int      paused;
    int      display_rotation;
    int      world_yaw;
    int      view_mask;
    int      current_view_mode;
    int      accel_valid;
    float    sens;
    int      invert_x;
    int      invert_y;
    float    last_yaw_rate;
    float    last_pitch_rate;
    float    gravity[3];
    uint64_t sample_count;
    char     gyro_name[96];
    char     accel_name[96];
} ps2_gyro_state;

void ps2_gyro_init(void);
void ps2_gyro_tick(void);
void ps2_gyro_set_paused(int paused);
void ps2_gyro_on_sensor_event(const SDL_Event *e);
void ps2_gyro_shutdown(void);
void ps2_gyro_get_state(ps2_gyro_state *out);

#ifdef __cplusplus
}
#endif

#endif
