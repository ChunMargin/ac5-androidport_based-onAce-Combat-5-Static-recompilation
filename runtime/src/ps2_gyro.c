/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ps2_gyro.h"
#include "ps2_android.h"
#include "ps2_cam_touch.h"
#include "ps2_settings.h"
#include "ps2_touch.h"
#include "ps2_ui.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

extern void ps2_log(const char *fmt, ...);

#define GYRO_DEADBAND_RAD_S 0.015f
#define GYRO_MAX_DT_S       0.05
#define GYRO_GRAV_ALPHA     0.15f

static pthread_mutex_t g_gyro_lock = PTHREAD_MUTEX_INITIALIZER;

static int          g_inited          = 0;
static int          g_paused          = 0;
static int          g_active          = 0;
static int          g_gyro_available  = 0;
static int          g_accel_available = 0;
static SDL_SensorID g_gyro_id         = 0;
static SDL_SensorID g_accel_id        = 0;
static SDL_Sensor  *g_gyro_sensor     = NULL;
static SDL_Sensor  *g_accel_sensor    = NULL;
static char         g_gyro_name[96];
static char         g_accel_name[96];

static Uint64       g_last_gyro_ts    = 0;
static int          g_last_rot        = 0;
static int          g_accel_valid     = 0;
static float        g_grav[3]         = { 0.0f, 1.0f, 0.0f };
static float        g_last_yaw_rate   = 0.0f;
static float        g_last_pitch_rate = 0.0f;
static uint64_t     g_sample_count    = 0;

static void reset_filter_locked(void) {
    g_last_gyro_ts    = 0;
    g_accel_valid     = 0;
    g_grav[0]         = 0.0f;
    g_grav[1]         = 1.0f;
    g_grav[2]         = 0.0f;
    g_last_yaw_rate   = 0.0f;
    g_last_pitch_rate = 0.0f;
}

static void close_sensors_locked(void) {
    int closed_any = 0;
    if (g_gyro_sensor) {
        SDL_CloseSensor(g_gyro_sensor);
        g_gyro_sensor = NULL;
        closed_any = 1;
    }
    if (g_accel_sensor) {
        SDL_CloseSensor(g_accel_sensor);
        g_accel_sensor = NULL;
        closed_any = 1;
    }
    reset_filter_locked();
    g_active = 0;
    if (closed_any) {
        ps2_log("gyro: sensors closed");
    }
}

static void open_sensors_locked(void) {
    if (g_gyro_available && !g_gyro_sensor && g_gyro_id != 0) {
        g_gyro_sensor = SDL_OpenSensor(g_gyro_id);
        if (g_gyro_sensor) {
            ps2_log("gyro: opened gyroscope (%s)", g_gyro_name);
        } else {
            ps2_log("gyro: failed to open gyroscope: %s", SDL_GetError());
        }
    }
    if (g_accel_available && !g_accel_sensor && g_accel_id != 0) {
        g_accel_sensor = SDL_OpenSensor(g_accel_id);
        if (g_accel_sensor) {
            ps2_log("gyro: opened accelerometer (%s)", g_accel_name);
        } else {
            ps2_log("gyro: failed to open accelerometer: %s", SDL_GetError());
        }
    }
    reset_filter_locked();
    g_last_rot = ps2_android_get_display_rotation();
}

static void remap_to_screen(int rot, const float in[3], float out[3]) {
    switch (rot & 3) {
    case 1: /* ROTATION_90 */
        out[0] = -in[1];
        out[1] =  in[0];
        out[2] =  in[2];
        break;
    case 2: /* ROTATION_180 */
        out[0] = -in[0];
        out[1] = -in[1];
        out[2] =  in[2];
        break;
    case 3: /* ROTATION_270 */
        out[0] =  in[1];
        out[1] = -in[0];
        out[2] =  in[2];
        break;
    default: /* ROTATION_0 */
        out[0] =  in[0];
        out[1] =  in[1];
        out[2] =  in[2];
        break;
    }
}

static int name_is_wakeup(const char *name) {
    if (!name) return 0;
    return (strstr(name, "Wake") != NULL || strstr(name, "wake") != NULL) ? 1 : 0;
}

static float apply_deadband(float rate) {
    float abs_r = fabsf(rate);
    if (abs_r <= GYRO_DEADBAND_RAD_S) return 0.0f;
    return (rate > 0.0f) ? (abs_r - GYRO_DEADBAND_RAD_S) : -(abs_r - GYRO_DEADBAND_RAD_S);
}

static int gyro_view_allowed(int view_mode) {
    if (view_mode < 0 || view_mode > 2) return 0;
    return (ps2_cfg.gyro_view_mask & (1 << view_mode)) != 0 ? 1 : 0;
}

void ps2_gyro_init(void) {
    pthread_mutex_lock(&g_gyro_lock);
    if (g_inited) {
        pthread_mutex_unlock(&g_gyro_lock);
        return;
    }
    g_inited = 1;
    g_gyro_available = 0;
    g_accel_available = 0;
    g_gyro_id = 0;
    g_accel_id = 0;
    g_gyro_name[0] = 0;
    g_accel_name[0] = 0;

    int count = 0;
    SDL_SensorID *ids = SDL_GetSensors(&count);
    if (ids && count > 0) {
        SDL_SensorID fallback_gyro = 0;
        SDL_SensorID fallback_accel = 0;
        char fallback_gyro_name[96] = "";
        char fallback_accel_name[96] = "";

        for (int i = 0; i < count; i++) {
            SDL_SensorType type = SDL_GetSensorTypeForID(ids[i]);
            const char *name = SDL_GetSensorNameForID(ids[i]);
            int is_wake = name_is_wakeup(name);

            if (type == SDL_SENSOR_GYRO) {
                if (!fallback_gyro) {
                    fallback_gyro = ids[i];
                    snprintf(fallback_gyro_name, sizeof(fallback_gyro_name), "%s",
                             name && *name ? name : "Gyroscope");
                }
                if (!is_wake && !g_gyro_id) {
                    g_gyro_id = ids[i];
                    snprintf(g_gyro_name, sizeof(g_gyro_name), "%s",
                             name && *name ? name : "Gyroscope");
                }
            } else if (type == SDL_SENSOR_ACCEL) {
                if (!fallback_accel) {
                    fallback_accel = ids[i];
                    snprintf(fallback_accel_name, sizeof(fallback_accel_name), "%s",
                             name && *name ? name : "Accelerometer");
                }
                if (!is_wake && !g_accel_id) {
                    g_accel_id = ids[i];
                    snprintf(g_accel_name, sizeof(g_accel_name), "%s",
                             name && *name ? name : "Accelerometer");
                }
            }
        }
        if (!g_gyro_id && fallback_gyro) {
            g_gyro_id = fallback_gyro;
            snprintf(g_gyro_name, sizeof(g_gyro_name), "%s", fallback_gyro_name);
        }
        if (!g_accel_id && fallback_accel) {
            g_accel_id = fallback_accel;
            snprintf(g_accel_name, sizeof(g_accel_name), "%s", fallback_accel_name);
        }
        g_gyro_available = (g_gyro_id != 0) ? 1 : 0;
        g_accel_available = (g_accel_id != 0) ? 1 : 0;
    }
    if (ids) SDL_free(ids);

    ps2_log("gyro: init (total_sensors=%d, gyro=%s [%s], accel=%s [%s])",
            count,
            g_gyro_available ? "yes" : "no",
            g_gyro_name[0] ? g_gyro_name : "none",
            g_accel_available ? "yes" : "no",
            g_accel_name[0] ? g_accel_name : "none");

    if (ps2_cfg.gyro_mode != PS2_GYRO_MODE_OFF && !g_paused && g_gyro_available) {
        open_sensors_locked();
    }
    pthread_mutex_unlock(&g_gyro_lock);
}

void ps2_gyro_tick(void) {
    int mode = ps2_cfg.gyro_mode;
    if (mode != PS2_GYRO_MODE_OFF && ps2_touch_rstick_mode() != PS2_TRSTICK_TOUCH_DRAG) {
        ps2_touch_set_rstick_mode(PS2_TRSTICK_TOUCH_DRAG);
    }
    int in_game = (ps2_ui_get_mode() == PS2_UI_MODE_GAME) && !ps2_android_waiting_for_disc();
    ps2_cam_touch_state cam_st;
    ps2_cam_touch_get_state(&cam_st);
    int in_flight = in_game && cam_st.flight_active && gyro_view_allowed(cam_st.view_mode);
    int cam_drag = ps2_touch_cam_drag_active();
    int hold = 0;

    pthread_mutex_lock(&g_gyro_lock);
    int want_open = (mode != PS2_GYRO_MODE_OFF) && !g_paused && g_gyro_available;
    if (want_open && !g_gyro_sensor) {
        open_sensors_locked();
    } else if (!want_open && (g_gyro_sensor || g_accel_sensor)) {
        close_sensors_locked();
    }

    int is_active = 0;
    if (g_gyro_sensor && !g_paused && in_flight) {
        if (mode == PS2_GYRO_MODE_ALWAYS) {
            is_active = 1;
            hold = 1;
        } else if (mode == PS2_GYRO_MODE_HOLD && cam_drag) {
            is_active = 1;
            hold = 1;
        }
    }
    g_active = is_active;
    pthread_mutex_unlock(&g_gyro_lock);

    ps2_cam_touch_set_gyro_hold(hold);
}

void ps2_gyro_set_paused(int paused) {
    int next = paused ? 1 : 0;
    pthread_mutex_lock(&g_gyro_lock);
    g_paused = next;
    if (next) {
        close_sensors_locked();
    } else {
        reset_filter_locked();
    }
    pthread_mutex_unlock(&g_gyro_lock);

    if (next) {
        ps2_cam_touch_set_gyro_hold(0);
    }
}

void ps2_gyro_on_sensor_event(const SDL_Event *e) {
    if (!e || e->type != SDL_EVENT_SENSOR_UPDATE) return;

    float dyaw = 0.0f;
    float dpitch = 0.0f;
    int send_delta = 0;
    int rot = ps2_android_get_display_rotation();

    pthread_mutex_lock(&g_gyro_lock);
    if (rot != g_last_rot) {
        g_accel_valid = 0;
        g_last_rot = rot;
    }

    if (g_accel_sensor && e->sensor.which == g_accel_id) {
        float a[3];
        remap_to_screen(rot, e->sensor.data, a);
        if (isfinite(a[0]) && isfinite(a[1]) && isfinite(a[2])) {
            float mag = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
            if (mag >= 2.0f && mag <= 30.0f) {
                float ux = a[0] / mag;
                float uy = a[1] / mag;
                float uz = a[2] / mag;
                if (!g_accel_valid) {
                    g_grav[0] = ux;
                    g_grav[1] = uy;
                    g_grav[2] = uz;
                    g_accel_valid = 1;
                } else {
                    float gx = g_grav[0] * (1.0f - GYRO_GRAV_ALPHA) + ux * GYRO_GRAV_ALPHA;
                    float gy = g_grav[1] * (1.0f - GYRO_GRAV_ALPHA) + uy * GYRO_GRAV_ALPHA;
                    float gz = g_grav[2] * (1.0f - GYRO_GRAV_ALPHA) + uz * GYRO_GRAV_ALPHA;
                    float gm = sqrtf(gx * gx + gy * gy + gz * gz);
                    if (gm > 0.001f) {
                        g_grav[0] = gx / gm;
                        g_grav[1] = gy / gm;
                        g_grav[2] = gz / gm;
                    }
                }
            }
        }
        pthread_mutex_unlock(&g_gyro_lock);
        return;
    }

    if (!g_gyro_sensor || e->sensor.which != g_gyro_id) {
        pthread_mutex_unlock(&g_gyro_lock);
        return;
    }

    Uint64 ts = e->sensor.sensor_timestamp ? e->sensor.sensor_timestamp : e->sensor.timestamp;
    if (g_last_gyro_ts == 0) {
        g_last_gyro_ts = ts;
        pthread_mutex_unlock(&g_gyro_lock);
        return;
    }
    if (ts <= g_last_gyro_ts) {
        pthread_mutex_unlock(&g_gyro_lock);
        return;
    }

    double dt_d = (double)(ts - g_last_gyro_ts) * 1e-9;
    g_last_gyro_ts = ts;
    if (dt_d > GYRO_MAX_DT_S) dt_d = GYRO_MAX_DT_S;
    float dt = (float)dt_d;

    float w[3];
    remap_to_screen(rot, e->sensor.data, w);
    if (!isfinite(w[0]) || !isfinite(w[1]) || !isfinite(w[2])) {
        pthread_mutex_unlock(&g_gyro_lock);
        return;
    }

    float yaw_rate = (ps2_cfg.gyro_world_yaw && g_accel_valid)
        ? (w[0] * g_grav[0] + w[1] * g_grav[1] + w[2] * g_grav[2])
        : w[1];
    float pitch_rate = w[0];

    g_last_yaw_rate = yaw_rate;
    g_last_pitch_rate = pitch_rate;
    g_sample_count++;

    int mode = ps2_cfg.gyro_mode;
    int paused = g_paused;
    pthread_mutex_unlock(&g_gyro_lock);

    if (paused || mode == PS2_GYRO_MODE_OFF) return;
    if (ps2_ui_get_mode() != PS2_UI_MODE_GAME || ps2_android_waiting_for_disc()) return;
    ps2_cam_touch_state cam_st;
    ps2_cam_touch_get_state(&cam_st);
    if (!cam_st.flight_active || !gyro_view_allowed(cam_st.view_mode)) return;
    if (mode == PS2_GYRO_MODE_HOLD && !ps2_touch_cam_drag_active()) return;

    float eff_yaw = apply_deadband(yaw_rate);
    float eff_pitch = apply_deadband(pitch_rate);
    if (eff_yaw == 0.0f && eff_pitch == 0.0f) return;

    float sens = ps2_cfg.gyro_sens;
    /* Turning device right -> negative yaw rate -> positive AC5 yaw (looks right).
     * Tilting device top up -> positive pitch rate -> positive AC5 pitch (looks up). */
    dyaw   = -eff_yaw   * dt * sens * (ps2_cfg.gyro_invert_x ? -1.0f : 1.0f);
    dpitch =  eff_pitch * dt * sens * (ps2_cfg.gyro_invert_y ? -1.0f : 1.0f);
    send_delta = 1;

    if (send_delta) {
        ps2_cam_touch_gyro_add_delta(dyaw, dpitch);
    }
}

void ps2_gyro_shutdown(void) {
    pthread_mutex_lock(&g_gyro_lock);
    close_sensors_locked();
    g_inited = 0;
    pthread_mutex_unlock(&g_gyro_lock);
    ps2_cam_touch_set_gyro_hold(0);
}

void ps2_gyro_get_state(ps2_gyro_state *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));

    ps2_cam_touch_state cam_st;
    ps2_cam_touch_get_state(&cam_st);

    out->mode              = ps2_cfg.gyro_mode;
    out->display_rotation  = ps2_android_get_display_rotation();
    out->world_yaw         = ps2_cfg.gyro_world_yaw;
    out->view_mask         = ps2_cfg.gyro_view_mask & PS2_GYRO_VIEW_ALL;
    out->current_view_mode = cam_st.view_mode;
    out->sens              = ps2_cfg.gyro_sens;
    out->invert_x          = ps2_cfg.gyro_invert_x;
    out->invert_y          = ps2_cfg.gyro_invert_y;

    pthread_mutex_lock(&g_gyro_lock);
    out->gyro_available   = g_gyro_available;
    out->accel_available  = g_accel_available;
    out->gyro_open        = g_gyro_sensor ? 1 : 0;
    out->accel_open       = g_accel_sensor ? 1 : 0;
    out->active           = g_active;
    out->paused           = g_paused;
    out->accel_valid      = g_accel_valid;
    out->last_yaw_rate    = g_last_yaw_rate;
    out->last_pitch_rate  = g_last_pitch_rate;
    out->gravity[0]       = g_grav[0];
    out->gravity[1]       = g_grav[1];
    out->gravity[2]       = g_grav[2];
    out->sample_count     = g_sample_count;
    snprintf(out->gyro_name, sizeof(out->gyro_name), "%s", g_gyro_name);
    snprintf(out->accel_name, sizeof(out->accel_name), "%s", g_accel_name);
    pthread_mutex_unlock(&g_gyro_lock);
}
