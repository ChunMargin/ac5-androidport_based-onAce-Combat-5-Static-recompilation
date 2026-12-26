/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ps2_cam_touch.h"
#include "ps2_aspect.h"
#include "ps2_runtime.h"
#include "ps2_settings.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

extern u64 ps2_kernel_vblank_count(void);

#define CAM_PI      3.14159265358979323846f
#define CAM_TWO_PI  6.28318530717958647692f
#define CAM_DEG2RAD (CAM_PI / 180.0f)

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic u64 g_last_field = 0u;
static _Atomic u64 g_last_ee_frame = 0u;

static int is_flight_fresh(u64 last_field) {
    u64 cur_seq = ps2_aspect_ee_frame_seq();
    if (cur_seq > 0u) {
        u64 last_seq = atomic_load_explicit(&g_last_ee_frame, memory_order_relaxed);
        return (last_seq > 0u && cur_seq <= last_seq + 2u) ? 1 : 0;
    }
    return (last_field > 0u && ps2_kernel_vblank_count() <= last_field + 10u) ? 1 : 0;
}

/* Camera touch state (guarded by g_lock). */
static int   g_auto_recenter   = 1;
static int   g_override_active = 0;
static int   g_touch_held      = 0;
static int   g_gyro_hold       = 0;
static int   g_returning       = 0;
static u64   g_rstick_yield_field = 0u;
static float g_yaw_rad         = 0.0f;
static float g_pitch_rad       = 0.0f;

/* Last snapshot reported by hook_cam_touch_flight (guarded by g_lock). */
static u32   g_last_s4          = 0u;
static int   g_last_view_mode   = 0;
static int   g_last_on_ground   = 0;
static int   g_last_target_look = 0;
static int   g_last_locked      = 0;
static float g_last_game_yaw    = 0.0f;
static float g_last_game_pitch  = 0.0f;

static float clampf_cam(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static float wrap_pi(float a) {
    if (!isfinite(a)) return 0.0f;
    a = fmodf(a + CAM_PI, CAM_TWO_PI);
    if (a < 0.0f) a += CAM_TWO_PI;
    return a - CAM_PI;
}

static float rd_f32(u32 addr) {
    u32 bits = ps2_r32(addr);
    float v = 0.0f;
    memcpy(&v, &bits, sizeof(v));
    return v;
}

static void wr_f32(u32 addr, float v) {
    u32 bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    ps2_w32(addr, bits);
}

void ps2_cam_touch_set_auto_recenter(int on) {
    pthread_mutex_lock(&g_lock);
    g_auto_recenter = on ? 1 : 0;
    if (g_auto_recenter && !g_touch_held && !g_gyro_hold && g_override_active) {
        g_returning = 1;
    } else if (!g_auto_recenter) {
        g_returning = 0;
    }
    pthread_mutex_unlock(&g_lock);
}

void ps2_cam_touch_set_gyro_hold(int active) {
    int next = active ? 1 : 0;
    pthread_mutex_lock(&g_lock);
    int prev = g_gyro_hold;
    g_gyro_hold = next;
    if (prev && !next && !g_touch_held && g_override_active && g_auto_recenter) {
        g_returning = 1;
    }
    pthread_mutex_unlock(&g_lock);
}

void ps2_cam_touch_begin(void) {
    pthread_mutex_lock(&g_lock);
    if (!g_override_active) {
        g_yaw_rad = wrap_pi(g_last_game_yaw);
        g_pitch_rad = g_last_game_pitch;
    }
    g_touch_held = 1;
    g_returning = 0;
    g_override_active = 1;
    pthread_mutex_unlock(&g_lock);
}

void ps2_cam_touch_add_delta(float dyaw_rad, float dpitch_rad) {
    pthread_mutex_lock(&g_lock);
    g_yaw_rad = wrap_pi(g_yaw_rad + dyaw_rad);
    g_pitch_rad += dpitch_rad;
    g_override_active = 1;
    g_returning = 0;
    pthread_mutex_unlock(&g_lock);
}

void ps2_cam_touch_gyro_add_delta(float dyaw_rad, float dpitch_rad) {
    if (!isfinite(dyaw_rad) || !isfinite(dpitch_rad)) return;
    u64 now = ps2_kernel_vblank_count();
    pthread_mutex_lock(&g_lock);
    if (g_last_target_look || g_last_locked || g_returning) {
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (g_rstick_yield_field > 0u && now <= g_rstick_yield_field + 15u) {
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (!g_override_active) {
        g_yaw_rad = wrap_pi(g_last_game_yaw);
        g_pitch_rad = g_last_game_pitch;
    }
    g_yaw_rad = wrap_pi(g_yaw_rad + dyaw_rad);
    g_pitch_rad += dpitch_rad;
    g_override_active = 1;
    pthread_mutex_unlock(&g_lock);
}

void ps2_cam_touch_end(void) {
    pthread_mutex_lock(&g_lock);
    g_touch_held = 0;
    if (g_auto_recenter && !g_gyro_hold && g_override_active) {
        g_returning = 1;
    }
    pthread_mutex_unlock(&g_lock);
}

void ps2_cam_touch_recenter(void) {
    pthread_mutex_lock(&g_lock);
    if (g_override_active) {
        g_touch_held = 0;
        g_returning = 1;
    }
    pthread_mutex_unlock(&g_lock);
}

void ps2_cam_touch_yield_to_rstick(void) {
    pthread_mutex_lock(&g_lock);
    g_rstick_yield_field = ps2_kernel_vblank_count();
    if (!g_touch_held && g_override_active) {
        g_override_active = 0;
        g_returning = 0;
        g_yaw_rad = 0.0f;
        g_pitch_rad = 0.0f;
    }
    pthread_mutex_unlock(&g_lock);
}

void ps2_cam_touch_reset(void) {
    pthread_mutex_lock(&g_lock);
    g_yaw_rad = 0.0f;
    g_pitch_rad = 0.0f;
    g_touch_held = 0;
    g_returning = 0;
    g_override_active = 0;
    g_rstick_yield_field = 0u;
    pthread_mutex_unlock(&g_lock);
}

int ps2_cam_touch_is_flight_active(void) {
    u64 last = atomic_load_explicit(&g_last_field, memory_order_relaxed);
    return is_flight_fresh(last);
}

int ps2_cam_touch_is_offset(void) {
    int off = 0;
    pthread_mutex_lock(&g_lock);
    off = (g_override_active && (fabsf(g_yaw_rad) > 0.05f || fabsf(g_pitch_rad) > 0.05f)) ? 1 : 0;
    pthread_mutex_unlock(&g_lock);
    return off;
}

void ps2_cam_touch_get_state(ps2_cam_touch_state *out) {
    if (!out) return;
    u64 last = atomic_load_explicit(&g_last_field, memory_order_relaxed);
    memset(out, 0, sizeof(*out));
    out->flight_active = is_flight_fresh(last);
    out->last_field = last;

    pthread_mutex_lock(&g_lock);
    out->override_active = g_override_active;
    out->touch_held = g_touch_held;
    out->gyro_hold = g_gyro_hold;
    out->returning = g_returning;
    out->auto_recenter = g_auto_recenter;
    out->view_mode = g_last_view_mode;
    out->on_ground = g_last_on_ground;
    out->target_look = g_last_target_look;
    out->locked = g_last_locked;
    out->cam_ptr = g_last_s4;
    out->yaw_rad = g_yaw_rad;
    out->pitch_rad = g_pitch_rad;
    out->game_yaw_rad = g_last_game_yaw;
    out->game_pitch_rad = g_last_game_pitch;
    pthread_mutex_unlock(&g_lock);
}

/* ---- Cleanroom Hook at 0x00126168 (EE Thread, 60 Hz) ---- */
void hook_cam_touch_flight(ps2_ctx *ctx) {
    u32 s4 = ctx->r[20].uw[0];
    u32 sp = ctx->r[29].uw[0];
    u32 fp = ctx->r[30].uw[0];

    if (s4 < 0x00100000u || s4 + 336u >= PS2_RAM_SIZE) return;
    if (sp < 0x00100000u || sp + 1320u >= PS2_RAM_SIZE) return;

    u8 view_mode = ps2_r8(s4 + 314u);
    u8 on_ground = ps2_r8(s4 + 321u);
    u32 target_look = ps2_r32(sp + 1312u);
    int locked = (fp != 0u) ? 1 : 0;
    float game_pitch = rd_f32(s4 + 240u);
    float game_yaw = rd_f32(s4 + 244u);

    atomic_store_explicit(&g_last_field, ps2_kernel_vblank_count(), memory_order_relaxed);
    atomic_store_explicit(&g_last_ee_frame, ps2_aspect_ee_frame_seq(), memory_order_relaxed);

    pthread_mutex_lock(&g_lock);
    g_last_s4 = s4;
    g_last_view_mode = (int)view_mode;
    g_last_on_ground = (int)on_ground;
    g_last_target_look = (target_look != 0u) ? 1 : 0;
    g_last_locked = locked;
    g_last_game_pitch = game_pitch;
    g_last_game_yaw = game_yaw;

    if (target_look != 0u || locked) {
        g_yaw_rad = 0.0f;
        g_pitch_rad = 0.0f;
        g_returning = 0;
        g_override_active = 0;
        pthread_mutex_unlock(&g_lock);
        return;
    }

    if (!g_override_active) {
        pthread_mutex_unlock(&g_lock);
        return;
    }

    if (view_mode == 2u) {
        /* Cockpit: respect per-aircraft canopy yaw & downward sill curve (degrees in s4).
         * Matches AC5 flight camera math at 0x00125D08..0x00125E6C:
         *   pitch > 0 looks UP (up to +PI/2 = +90 deg),
         *   pitch < 0 looks DOWN (clamped to piecewise-linear dashboard/sill limit). */
        float raw_pos = rd_f32(s4 + 60u);
        float raw_neg = rd_f32(s4 + 100u);
        float max_pos_deg = isfinite(raw_pos) ? clampf_cam(raw_pos, 30.0f, 175.0f) : 120.0f;
        float max_neg_deg = isfinite(raw_neg) ? clampf_cam(raw_neg, 30.0f, 175.0f) : 120.0f;
        g_yaw_rad = clampf_cam(g_yaw_rad, -max_neg_deg * CAM_DEG2RAD, max_pos_deg * CAM_DEG2RAD);

        float yaw_deg = g_yaw_rad * (180.0f / CAM_PI);
        float raw_dc = rd_f32(s4 + 36u);
        float d_center = isfinite(raw_dc) ? clampf_cam(raw_dc, 0.0f, 60.0f) : 12.0f;
        float max_down_deg = d_center;
        if (yaw_deg < 0.0f) {
            float abs_y = -yaw_deg;
            float r_my = rd_f32(s4 + 80u);
            float r_dm = rd_f32(s4 + 84u);
            float r_de = rd_f32(s4 + 104u);
            float mid_y = isfinite(r_my) ? clampf_cam(r_my, 1.0f, max_neg_deg) : 1.0f;
            float d_mid = isfinite(r_dm) ? clampf_cam(r_dm, 0.0f, 60.0f) : d_center;
            float d_end = isfinite(r_de) ? clampf_cam(r_de, 0.0f, 60.0f) : d_mid;
            if (abs_y <= mid_y) {
                float t = clampf_cam(abs_y / mid_y, 0.0f, 1.0f);
                max_down_deg = d_center + (d_mid - d_center) * t;
            } else {
                float span = max_neg_deg - mid_y;
                if (span < 1.0f) span = 1.0f;
                float t = clampf_cam((abs_y - mid_y) / span, 0.0f, 1.0f);
                max_down_deg = d_mid + (d_end - d_mid) * t;
            }
        } else {
            float r_my = rd_f32(s4 + 40u);
            float r_dm = rd_f32(s4 + 44u);
            float r_de = rd_f32(s4 + 64u);
            float mid_y = isfinite(r_my) ? clampf_cam(r_my, 1.0f, max_pos_deg) : 1.0f;
            float d_mid = isfinite(r_dm) ? clampf_cam(r_dm, 0.0f, 60.0f) : d_center;
            float d_end = isfinite(r_de) ? clampf_cam(r_de, 0.0f, 60.0f) : d_mid;
            if (yaw_deg <= mid_y) {
                float t = clampf_cam(yaw_deg / mid_y, 0.0f, 1.0f);
                max_down_deg = d_center + (d_mid - d_center) * t;
            } else {
                float span = max_pos_deg - mid_y;
                if (span < 1.0f) span = 1.0f;
                float t = clampf_cam((yaw_deg - mid_y) / span, 0.0f, 1.0f);
                max_down_deg = d_mid + (d_end - d_mid) * t;
            }
        }
        g_pitch_rad = clampf_cam(g_pitch_rad, -max_down_deg * CAM_DEG2RAD, 0.5f * CAM_PI);
    } else {
        /* HUD (0) & 3rd-Person (1): unrestricted 360-degree yaw orbit. */
        g_yaw_rad = wrap_pi(g_yaw_rad);
        g_pitch_rad = clampf_cam(g_pitch_rad, -1.3962634f, 1.3962634f);
        if (on_ground == 1u) {
            if (view_mode == 1u && g_pitch_rad < 0.0f) g_pitch_rad = 0.0f;
            else if (view_mode == 0u && g_pitch_rad > 0.0f) g_pitch_rad = 0.0f;
        }
    }

    if ((!g_touch_held && g_returning) || (!g_touch_held && !g_gyro_hold && g_auto_recenter)) {
        g_yaw_rad = wrap_pi(g_yaw_rad) * 0.78f;
        g_pitch_rad *= 0.78f;
        if (fabsf(g_yaw_rad) < 0.002f && fabsf(g_pitch_rad) < 0.002f) {
            g_yaw_rad = 0.0f;
            g_pitch_rad = 0.0f;
            g_returning = 0;
            g_override_active = 0;
            wr_f32(s4 + 240u, 0.0f);
            wr_f32(s4 + 244u, 0.0f);
            pthread_mutex_unlock(&g_lock);
            return;
        }
    }

    wr_f32(s4 + 240u, g_pitch_rad);
    wr_f32(s4 + 244u, g_yaw_rad);
    pthread_mutex_unlock(&g_lock);
}

/* ---- Native 4-Mode Square Map/Radar Zoom Cycling (0x00146568, EE Thread) ---- */
static pthread_mutex_t g_radar_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic u64 g_radar_last_field = 0u;
static int   g_radar_prev_pressed = 0;
static int   g_radar_last_mode = 0;
static float g_radar_last_zoom = 0.0f;
static int   g_radar_last_ctrl_type = 0;

void ps2_radar_map_get_state(ps2_radar_map_state *out) {
    if (!out) return;
    u64 last = atomic_load_explicit(&g_radar_last_field, memory_order_relaxed);
    u64 now = ps2_kernel_vblank_count();
    memset(out, 0, sizeof(*out));
    out->active = (last > 0u && now <= last + 15u) ? 1 : 0;
    out->enabled = ps2_cfg.square_map_cycle ? 1 : 0;
    out->last_field = last;

    pthread_mutex_lock(&g_radar_lock);
    out->mode = g_radar_last_mode;
    out->zoom = g_radar_last_zoom;
    out->ctrl_type = g_radar_last_ctrl_type;
    pthread_mutex_unlock(&g_radar_lock);
}

void hook_radar_map_cycle(ps2_ctx *ctx) {
    u32 radar = ctx->r[4].uw[0];
    if (radar < 0x00100000u || radar + 1284u >= PS2_RAM_SIZE) return;

    u32 ctrl_type = ctx->r[7].uw[0] & 0xFFu;
    int mode = (int)(ps2_r8(radar + 1280u) & 3u);
    float zoom = rd_f32(radar + 1136u);
    if (!isfinite(zoom)) zoom = 0.0f;

    u64 now = ps2_kernel_vblank_count();
    u64 prev_field = atomic_exchange_explicit(&g_radar_last_field, now, memory_order_relaxed);

    if (!ps2_cfg.square_map_cycle) {
        if (mode != 0) ps2_w8(radar + 1280u, 0u);
        pthread_mutex_lock(&g_radar_lock);
        g_radar_prev_pressed = 0;
        g_radar_last_mode = 0;
        g_radar_last_zoom = zoom;
        g_radar_last_ctrl_type = (int)ctrl_type;
        pthread_mutex_unlock(&g_radar_lock);
        return;
    }

    if (ctrl_type != 3u) {
        float raw_f12 = ctx->f[12].f;
        int pressed = (isfinite(raw_f12) && raw_f12 > 0.5f) ? 1 : 0;
        int rising = 0;

        pthread_mutex_lock(&g_radar_lock);
        if (prev_field == 0u || now > prev_field + 10u) {
            g_radar_prev_pressed = pressed;
        }
        rising = (pressed && !g_radar_prev_pressed) ? 1 : 0;
        g_radar_prev_pressed = pressed;
        g_radar_last_mode = (mode + rising) & 3;
        g_radar_last_zoom = zoom;
        g_radar_last_ctrl_type = 3;
        pthread_mutex_unlock(&g_radar_lock);

        /* Route through AC5's native non-pressure 4-mode tap cycler (a3 == 3). */
        ctx->r[7].ud[0] = 3u;
        ctx->f[12].f = rising ? 1.0f : 0.0f;
    } else {
        pthread_mutex_lock(&g_radar_lock);
        g_radar_last_mode = mode;
        g_radar_last_zoom = zoom;
        g_radar_last_ctrl_type = (int)ctrl_type;
        pthread_mutex_unlock(&g_radar_lock);
    }
}
