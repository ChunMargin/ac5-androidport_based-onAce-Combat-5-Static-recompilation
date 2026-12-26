/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ps2_aspect.h"
#include "ps2_settings.h"
#include "ps2_hle.h"
#include "ps2_hook.h"
#include "ps2_perf.h"
#include "ps2_gfxq.h"
#include "rn.h"
#ifdef __ANDROID__
#include "ps2_android.h"
#include "ps2_cam_touch.h"
#endif

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

extern u64 ps2_kernel_vblank_count(void);

/* AC5 SLUS_208.51 clean-room global camera ViewScreen + ClipScreen builder. */
#define F_CAM_CALC_MATRIX 0x003207F8u
static const u32 k_cam_calc_sig[4] = {
    0x27BDFE80u, 0xFFB30168u, 0x0080982Du, 0xFFB40170u
};

/* AC5 SLUS_208.51 master scene tables and mission tick handler.
   mission_Update (0x0015EBF0) and mission_Render (0x00160698) are both called
   unconditionally and exclusively from 0x00111A38 (major 1, minor 18). */
#define AC5_MASTER_SCENE_TABLE 0x003C7F88u
#define AC5_ALT_SCENE_TABLE    0x003C7F50u
#define AC5_MISSION_TICK_FN    0x00111A38u

#define ASPECT_4_3 (4.0f / 3.0f)

/* Render thread -> EE/GS atomics */
static _Atomic u32   g_swap_w = 1280u;
static _Atomic u32   g_swap_h = 896u;
static _Atomic u32   g_swap_aspect_u = 0x3FAAAAABu; /* 4/3 */
static _Atomic u32   g_safe_l_norm_u = 0u;
static _Atomic u32   g_safe_r_norm_u = 0u;

/* Scene trackers (EE / GS) */
static _Atomic u32   g_cur_scene_key = 0u;
static _Atomic int   g_scene_tracked = 0;
static _Atomic int   g_scene_is_stage = 0;
static _Atomic u64   g_ee_frame_seq = 0u;
static _Atomic u64   g_mission_render_seq = 0u;
static _Atomic u64   g_gs_mode_flips = 0u;

/* Packed (mode << 32 | float_bits(k_horiz)) atomics to prevent torn reads. */
static _Atomic u64   g_ee_state_u64 = ((u64)PS2_SCENE_ASPECT_4_3 << 32) | 0x3F800000ull;
static _Atomic u64   g_gs_state_u64 = ((u64)PS2_SCENE_ASPECT_4_3 << 32) | 0x3F800000ull;

/* Live A/B controls & diagnostics */
static _Atomic int   g_cam_hook_on = 1;
static _Atomic int   g_sprite_fix_on = 1;
static _Atomic u64   g_cam_calls = 0u;
static _Atomic u64   g_cam_scaled = 0u;
static _Atomic u32   g_last_ax_in_u = 0u;
static _Atomic u32   g_last_cam_ra = 0u;
static _Atomic int   g_guest_menus_locked = 0;
static _Atomic u64   g_guest_16_9_cleared = 0u;

/* Custom Flight FOV & Dynamic Afterburner Kick state */
static _Atomic u32   g_throttle_r1_u = 0u;
static _Atomic u32   g_throttle_l1_u = 0u;
static _Atomic u32   g_last_fov_scale_u = 0x3F800000u; /* 1.0f */
static _Atomic u32   g_last_dyn_offset_u = 0u;
static _Atomic int   g_fov_active = 0;
static _Atomic int   g_fov_view_mode = 0;
static float         g_dyn_fov_offset = 0.0f; /* EE thread only */
static u64           g_dyn_last_field = 0u;   /* EE thread only */

static int g_cam_hook_installed = 0;

static float clamp_f(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static void fill_state(ps2_aspect_state *out, int mode, float k_horiz) {
    if (!out) return;
    if (!(k_horiz > 1.001f) || !isfinite(k_horiz)) k_horiz = 1.0f;
    if (k_horiz > 3.0f) k_horiz = 3.0f;
    out->mode = mode;
    out->k_horiz = k_horiz;
    out->inv_k = 1.0f / k_horiz;
    out->target_aspect = (mode == PS2_SCENE_ASPECT_4_3 || k_horiz <= 1.001f)
                         ? ASPECT_4_3
                         : ASPECT_4_3 * k_horiz;
    out->safe_l_norm = ps2_aspect_u2f(atomic_load_explicit(&g_safe_l_norm_u, memory_order_relaxed));
    out->safe_r_norm = ps2_aspect_u2f(atomic_load_explicit(&g_safe_r_norm_u, memory_order_relaxed));
}

void ps2_aspect_set_display_size(u32 swap_w, u32 swap_h) {
    if (!swap_w || !swap_h) return;
    float a = clamp_f((float)swap_w / (float)swap_h, 1.0f, 3.0f);
    atomic_store_explicit(&g_swap_w, swap_w, memory_order_relaxed);
    atomic_store_explicit(&g_swap_h, swap_h, memory_order_relaxed);
    atomic_store_explicit(&g_swap_aspect_u, ps2_aspect_f2u(a), memory_order_relaxed);

    float sl_norm = 0.0f, sr_norm = 0.0f;
#ifdef __ANDROID__
    int sl = 0, st = 0, sr = 0, sb = 0;
    ps2_android_get_safe_insets(&sl, &st, &sr, &sb);
    if (sl > 0) sl_norm = clamp_f((float)sl / (float)swap_w, 0.0f, 0.15f);
    if (sr > 0) sr_norm = clamp_f((float)sr / (float)swap_w, 0.0f, 0.15f);
#endif
    atomic_store_explicit(&g_safe_l_norm_u, ps2_aspect_f2u(sl_norm), memory_order_relaxed);
    atomic_store_explicit(&g_safe_r_norm_u, ps2_aspect_f2u(sr_norm), memory_order_relaxed);
}

void ps2_aspect_get_display_info(u32 *swap_w, u32 *swap_h, float *swap_aspect) {
    if (swap_w) *swap_w = atomic_load_explicit(&g_swap_w, memory_order_relaxed);
    if (swap_h) *swap_h = atomic_load_explicit(&g_swap_h, memory_order_relaxed);
    if (swap_aspect)
        *swap_aspect = ps2_aspect_u2f(atomic_load_explicit(&g_swap_aspect_u, memory_order_relaxed));
}

static inline u64 pack_aspect(int mode, float k_horiz) {
    return ((u64)(u32)mode << 32) | (u64)ps2_aspect_f2u(k_horiz);
}

static inline void unpack_aspect(u64 packed, int *mode, float *k_horiz) {
    if (mode) *mode = (int)(u32)(packed >> 32);
    if (k_horiz) *k_horiz = ps2_aspect_u2f((u32)(packed & 0xFFFFFFFFull));
}

void ps2_aspect_note_scene_key(u32 screen_key) {
    atomic_store_explicit(&g_cur_scene_key, screen_key, memory_order_relaxed);
}

void ps2_aspect_note_scene(u32 tab, u32 major, u32 minor, u32 fn) {
    if (tab != AC5_MASTER_SCENE_TABLE && tab != AC5_ALT_SCENE_TABLE)
        return;
    u32 key = ((major & 0xFFu) << 8) | (minor & 0xFFu);
    atomic_store_explicit(&g_cur_scene_key, key, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_ee_frame_seq, 1u, memory_order_relaxed);
    atomic_store_explicit(&g_scene_is_stage, (fn == AC5_MISSION_TICK_FN) ? 1 : 0,
                          memory_order_relaxed);
    atomic_store_explicit(&g_scene_tracked, 1, memory_order_release);
    /* Latch aspect state and enforce guest 4:3 lock once per guest frame. */
    ps2_aspect_ee_update(NULL);
}

void ps2_aspect_note_mission_render(void) {
    u64 seq = atomic_load_explicit(&g_ee_frame_seq, memory_order_relaxed);
    atomic_store_explicit(&g_mission_render_seq, seq, memory_order_relaxed);
}

u64 ps2_aspect_ee_frame_seq(void) {
    return atomic_load_explicit(&g_ee_frame_seq, memory_order_relaxed);
}

void ps2_aspect_debug_info(int *scene_tracked, int *scene_is_stage,
                           u64 *ee_frame_seq, u64 *gs_mode_flips) {
    if (scene_tracked)
        *scene_tracked = atomic_load_explicit(&g_scene_tracked, memory_order_acquire);
    if (scene_is_stage)
        *scene_is_stage = atomic_load_explicit(&g_scene_is_stage, memory_order_relaxed);
    if (ee_frame_seq)
        *ee_frame_seq = atomic_load_explicit(&g_ee_frame_seq, memory_order_relaxed);
    if (gs_mode_flips)
        *gs_mode_flips = atomic_load_explicit(&g_gs_mode_flips, memory_order_relaxed);
}

static int classify_scene_mode(void) {
    if (ps2_cfg.aspect == PS2_ASPECT_4_3)
        return PS2_SCENE_ASPECT_4_3;

    /* FMV / pre-rendered IPU video is always strictly 4:3 pillarboxed. */
    if (ps2_perf_ipu_active())
        return PS2_SCENE_ASPECT_4_3;

    /* Primary deterministic path: exact master scene handler resolved at frame start.
       Zero dependence on wall-clock VBlank counters, so slow frames never snap to 4:3. */
    if (atomic_load_explicit(&g_scene_tracked, memory_order_acquire)) {
        return atomic_load_explicit(&g_scene_is_stage, memory_order_relaxed)
             ? PS2_SCENE_ASPECT_STAGE
             : PS2_SCENE_ASPECT_4_3;
    }

    /* Legacy fallback before master scene table has been observed. */
    ps2_game_state_t gs;
    ps2_perf_get_game_state(&gs);
    u64 now_f = ps2_kernel_vblank_count();

    if (gs.mission_render_field > 0u && now_f <= gs.mission_render_field + 4u)
        return PS2_SCENE_ASPECT_STAGE;

    /* Hangar stays strictly 4:3 pillarboxed under Option 1; dynamic fullscreen
       Hangar investigation is archived in ANDROID_HANGAR_ASPECT_PLAN.md. */

    /* All other screens (Boot, Title, Intro, Main Menu, Briefing, Debriefing,
       Options, Save/Load, Hangar) stay strictly 4:3 pillarboxed. */
    return PS2_SCENE_ASPECT_4_3;
}

void ps2_aspect_enforce_guest_4_3(void) {
    if (!ps2_ram) return;

    static int menus_attempted = 0;
    if (!menus_attempted) {
        static const struct {
            u32 parent;
            u32 expected_children;
            u32 leaf_16_9;
            u32 cb_16_9;
            u32 cb_4_3;
        } k_ratio_menus[3] = {
            { 0x0040CE98u, 0x0040CEC0u, 0x0040CED4u, 0x0028A698u, 0x0028A658u }, /* Main Menu Options */
            { 0x0040BFB8u, 0x0040BFE0u, 0x0040BFF4u, 0x00291740u, 0x00291700u }, /* Campaign / Hangar Options */
            { 0x0040C4D0u, 0x0040C4F8u, 0x0040C50Cu, 0x002A72C8u, 0x002A7288u }, /* Arcade Options */
        };
        int patched = 0;
        menus_attempted = 1;
        for (int i = 0; i < 3; i++) {
            u32 p = k_ratio_menus[i].parent;
            u32 l = k_ratio_menus[i].leaf_16_9;
            if (ps2_r32(p) == 0x00000201u
                && ps2_r32(p + 4u) == k_ratio_menus[i].expected_children
                && ps2_r32(l) == 0x0000FF01u
                && ps2_r32(l + 8u) == k_ratio_menus[i].cb_16_9) {
                ps2_w32(p, 0x00000101u);            /* Only 4:3 child remains selectable */
                ps2_w32(l, 0x0000FF00u);            /* Mark 16:9 leaf disabled (matches locked ACE leaf) */
                ps2_w32(l + 8u, k_ratio_menus[i].cb_4_3); /* Defense-in-depth callback redirect */
                ps2_ram[p + 12u] = 0u;              /* Selection index = 0 (4:3) */
                patched++;
            }
        }
        if (patched > 0) {
            atomic_store_explicit(&g_guest_menus_locked, 1, memory_order_relaxed);
            ps2_log("aspect: locked guest Options SCREEN RATIO to 4:3 (%d/3 menus)", patched);
        } else {
            ps2_log("aspect: guest Options SCREEN RATIO .data signature mismatch (0/3 menus)");
        }
    }

    u32 cfg_ptr = ps2_r32(0x004432ACu);
    if (cfg_ptr >= 0x00100000u && cfg_ptr < 0x01FFFFF0u) {
        u8 flags = ps2_ram[cfg_ptr];
        if ((flags & 0x01u) != 0u) {
            u8 cleared = (u8)(flags & ~0x01u);
            ps2_ram[cfg_ptr] = cleared;
            if (atomic_load_explicit(&g_guest_menus_locked, memory_order_relaxed)) {
                ps2_ram[0x0040CEA4u] = 0u;
                ps2_ram[0x0040BFC4u] = 0u;
                ps2_ram[0x0040C4DCu] = 0u;
            }
            u64 n = atomic_fetch_add_explicit(&g_guest_16_9_cleared, 1u, memory_order_relaxed) + 1u;
            if (n <= 8u) {
                ps2_log("aspect: cleared guest built-in 16:9 flag (#%llu cfg=0x%08X 0x%02X->0x%02X)",
                        (unsigned long long)n, cfg_ptr, (unsigned)flags, (unsigned)cleared);
            }
        }
    }
}

void ps2_aspect_guest_lock_stats(int *menus_locked, u64 *cleared_count) {
    if (menus_locked)
        *menus_locked = atomic_load_explicit(&g_guest_menus_locked, memory_order_relaxed);
    if (cleared_count)
        *cleared_count = atomic_load_explicit(&g_guest_16_9_cleared, memory_order_relaxed);
}

void ps2_aspect_ee_update(ps2_aspect_state *out) {
    ps2_aspect_enforce_guest_4_3();
    int mode = classify_scene_mode();
    float k = 1.0f;
    if (mode != PS2_SCENE_ASPECT_4_3) {
        float target = (ps2_cfg.aspect == PS2_ASPECT_CUSTOM)
                     ? clamp_f(ps2_cfg.aspect_custom, ASPECT_4_3, 3.0f)
                     : ps2_aspect_u2f(atomic_load_explicit(&g_swap_aspect_u, memory_order_relaxed));
        if (target > ASPECT_4_3 + 0.001f)
            k = target / ASPECT_4_3;
    }
    atomic_store_explicit(&g_ee_state_u64, pack_aspect(mode, k), memory_order_relaxed);
    if (out) fill_state(out, mode, k);
}

void ps2_aspect_ee_current(ps2_aspect_state *out) {
    int mode = PS2_SCENE_ASPECT_4_3;
    float k = 1.0f;
    unpack_aspect(atomic_load_explicit(&g_ee_state_u64, memory_order_relaxed), &mode, &k);
    fill_state(out, mode, k);
}

void ps2_aspect_gs_set(int mode, float k_horiz) {
    if (mode < PS2_SCENE_ASPECT_4_3 || mode > PS2_SCENE_ASPECT_STAGE)
        mode = PS2_SCENE_ASPECT_4_3;
    if (mode == PS2_SCENE_ASPECT_4_3 || !(k_horiz > 1.001f) || !isfinite(k_horiz))
        k_horiz = 1.0f;
    if (k_horiz > 3.0f) k_horiz = 3.0f;
    u64 prev = atomic_exchange_explicit(&g_gs_state_u64, pack_aspect(mode, k_horiz),
                                        memory_order_relaxed);
    int prev_mode = (int)(u32)(prev >> 32);
    if (prev_mode != mode) {
        atomic_fetch_add_explicit(&g_gs_mode_flips, 1u, memory_order_relaxed);
        ps2_log("aspect: gs mode %s -> %s (k=%.4f ee_frame=%llu field=%llu)",
                ps2_aspect_mode_name(prev_mode), ps2_aspect_mode_name(mode),
                (double)k_horiz,
                (unsigned long long)atomic_load_explicit(&g_ee_frame_seq, memory_order_relaxed),
                (unsigned long long)ps2_kernel_vblank_count());
    }
}

void ps2_aspect_gs_current(ps2_aspect_state *out) {
    int mode = PS2_SCENE_ASPECT_4_3;
    float k = 1.0f;
    unpack_aspect(atomic_load_explicit(&g_gs_state_u64, memory_order_relaxed), &mode, &k);
    fill_state(out, mode, k);
}

/* Camera hook save stack (EE thread only, non-cleanroom x86_64 ps2_hook path). */
#ifndef PS2_CLEANROOM
#define CAM_SAVE_DEPTH 16
typedef struct cam_save_ent {
    u32   cam;
    float aspect_x;
    float ax_pre;
    u32   flags;
    int   modified;
} cam_save_ent;

static cam_save_ent g_cam_save[CAM_SAVE_DEPTH];
static int g_cam_save_sp = 0;

static float rd_f32(u32 a) {
    u32 u = ps2_r32(a);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

static void wr_f32(u32 a, float f) {
    u32 u;
    memcpy(&u, &f, 4);
    ps2_w32(a, u);
}

static int cam_calc_before(ps2_ctx *ctx, void *user) {
    u32 cam = ps2_arg(ctx, 0);
    u32 ra = (u32)ctx->r[31].ud[0];
    (void)user;
    atomic_fetch_add_explicit(&g_cam_calls, 1u, memory_order_relaxed);
    atomic_store_explicit(&g_last_cam_ra, ra, memory_order_relaxed);

    if (g_cam_save_sp >= CAM_SAVE_DEPTH || !cam)
        return 0;

    cam_save_ent *s = &g_cam_save[g_cam_save_sp++];
    s->cam = cam;
    s->modified = 0;

    if (!atomic_load_explicit(&g_cam_hook_on, memory_order_relaxed))
        return 0;

    ps2_aspect_state st;
    ps2_aspect_ee_update(&st);

    float aspect_x = rd_f32(cam + 0u);
    float ax_pre = rd_f32(cam + 408u);
    u32 flags = ps2_r32(cam + 416u);
    atomic_store_explicit(&g_last_ax_in_u, ps2_aspect_f2u(aspect_x), memory_order_relaxed);

    if (st.mode == PS2_SCENE_ASPECT_4_3 || st.k_horiz <= 1.001f)
        return 0;

    if (!isfinite(aspect_x) || aspect_x < 0.05f || aspect_x > 10.0f)
        return 0;

    s->aspect_x = aspect_x;
    s->ax_pre = ax_pre;
    s->flags = flags;
    s->modified = 1;

    wr_f32(cam + 0u, aspect_x * st.k_horiz);
    if (!(flags & 1u) && isfinite(ax_pre) && ax_pre > 0.1f && ax_pre < 10000.0f) {
        wr_f32(cam + 408u, ax_pre * st.inv_k);
    }
    atomic_fetch_add_explicit(&g_cam_scaled, 1u, memory_order_relaxed);
    return 0;
}

static int cam_calc_after(ps2_ctx *ctx, void *user) {
    (void)ctx;
    (void)user;
    if (g_cam_save_sp <= 0) return 0;
    cam_save_ent *s = &g_cam_save[--g_cam_save_sp];
    if (s->modified && s->cam) {
        wr_f32(s->cam + 0u, s->aspect_x);
        if (!(s->flags & 1u)) {
            wr_f32(s->cam + 408u, s->ax_pre);
        }
    }
    return 0;
}
#endif

void ps2_aspect_set_throttle_input(float r1, float l1) {
    atomic_store_explicit(&g_throttle_r1_u, ps2_aspect_f2u(clamp_f(r1, 0.0f, 1.0f)),
                          memory_order_relaxed);
    atomic_store_explicit(&g_throttle_l1_u, ps2_aspect_f2u(clamp_f(l1, 0.0f, 1.0f)),
                          memory_order_relaxed);
}

void ps2_aspect_get_fov_state(ps2_fov_state *out) {
    if (!out) return;
    out->active_scale = ps2_aspect_u2f(atomic_load_explicit(&g_last_fov_scale_u, memory_order_relaxed));
    out->base_scale = clamp_f(ps2_cfg.flight_fov_scale, 0.85f, 1.35f);
    out->dyn_offset = ps2_aspect_u2f(atomic_load_explicit(&g_last_dyn_offset_u, memory_order_relaxed));
    out->active = atomic_load_explicit(&g_fov_active, memory_order_relaxed);
    out->view_mode = atomic_load_explicit(&g_fov_view_mode, memory_order_relaxed);
}

static float compute_flight_fov_scale(void) {
#ifdef __ANDROID__
    ps2_cam_touch_state cs;
    ps2_cam_touch_get_state(&cs);

    u64 now_f = ps2_kernel_vblank_count();
    u64 dt_f = 0u;
    if (g_dyn_last_field > 0u && now_f > g_dyn_last_field) {
        dt_f = now_f - g_dyn_last_field;
        if (dt_f > 6u) dt_f = 6u;
    }
    if (now_f > g_dyn_last_field) g_dyn_last_field = now_f;

    int flight_ok = (cs.flight_active && !cs.locked);
    float dyn_target = 0.0f;
    if (flight_ok && !cs.on_ground && ps2_cfg.dynamic_fov_kick > 0.001f) {
        float r1 = ps2_aspect_u2f(atomic_load_explicit(&g_throttle_r1_u, memory_order_relaxed));
        float l1 = ps2_aspect_u2f(atomic_load_explicit(&g_throttle_l1_u, memory_order_relaxed));
        float kick = clamp_f(ps2_cfg.dynamic_fov_kick, 0.0f, 1.0f);
        if (r1 > 0.5f && l1 <= 0.5f) {
            dyn_target = kick * 0.10f;
        } else if (l1 > 0.5f && r1 <= 0.5f) {
            dyn_target = -kick * 0.03f;
        }
    }

    for (u64 i = 0u; i < dt_f; i++) {
        if (!flight_ok) {
            g_dyn_fov_offset *= 0.85f;
        } else {
            float alpha = (dyn_target > g_dyn_fov_offset) ? 0.075f : 0.048f;
            g_dyn_fov_offset += (dyn_target - g_dyn_fov_offset) * alpha;
        }
        if (fabsf(g_dyn_fov_offset) < 0.0002f && fabsf(dyn_target) < 0.0002f) {
            g_dyn_fov_offset = 0.0f;
            break;
        }
    }

    if (!flight_ok) {
        atomic_store_explicit(&g_fov_active, 0, memory_order_relaxed);
        atomic_store_explicit(&g_fov_view_mode, cs.view_mode, memory_order_relaxed);
        atomic_store_explicit(&g_last_dyn_offset_u, ps2_aspect_f2u(0.0f), memory_order_relaxed);
        atomic_store_explicit(&g_last_fov_scale_u, ps2_aspect_f2u(1.0f), memory_order_relaxed);
        return 1.0f;
    }

    float base = clamp_f(ps2_cfg.flight_fov_scale, 0.85f, 1.35f);
    float total = base + g_dyn_fov_offset;
    if (cs.view_mode == 2) {
        if (!ps2_cfg.flight_fov_cockpit) {
            total = 1.0f;
        } else {
            total = clamp_f(total, 0.85f, 1.18f);
        }
    } else {
        total = clamp_f(total, 0.85f, 1.45f);
    }

    atomic_store_explicit(&g_fov_active, 1, memory_order_relaxed);
    atomic_store_explicit(&g_fov_view_mode, cs.view_mode, memory_order_relaxed);
    atomic_store_explicit(&g_last_dyn_offset_u, ps2_aspect_f2u(g_dyn_fov_offset), memory_order_relaxed);
    atomic_store_explicit(&g_last_fov_scale_u, ps2_aspect_f2u(total), memory_order_relaxed);
    return total;
#else
    return 1.0f;
#endif
}

void hook_aspect_viewscreen(ps2_ctx *ctx) {
    u32 ra = (u32)ctx->r[31].ud[0];
    float ax_in = ctx->f[13].f;
    float ay_in = ctx->f[14].f;
    atomic_fetch_add_explicit(&g_cam_calls, 1u, memory_order_relaxed);
    atomic_store_explicit(&g_last_cam_ra, ra, memory_order_relaxed);
    atomic_store_explicit(&g_last_ax_in_u, ps2_aspect_f2u(ax_in), memory_order_relaxed);

    ps2_aspect_state st;
    if (atomic_load_explicit(&g_scene_tracked, memory_order_acquire))
        ps2_aspect_ee_current(&st);
    else
        ps2_aspect_ee_update(&st);
    float fov_scale = compute_flight_fov_scale();

    if (!atomic_load_explicit(&g_cam_hook_on, memory_order_relaxed)) {
        atomic_store_explicit(&g_last_fov_scale_u, ps2_aspect_f2u(1.0f), memory_order_relaxed);
        return;
    }

    int apply_aspect = (st.mode != PS2_SCENE_ASPECT_4_3 && st.k_horiz > 1.001f);
    int apply_fov = (fabsf(fov_scale - 1.0f) > 0.0005f);
    if (!apply_aspect && !apply_fov)
        return;

    /* Zero-mutation Hor+ & isotropic flight FOV: scale ax ($f13) and ay ($f14)
       directly in register at ViewScreenMatrix entry (0x003292B8). Never touches RAM. */
    float inv_x = (apply_aspect ? st.inv_k : 1.0f) * (apply_fov ? (1.0f / fov_scale) : 1.0f);
    float inv_y = apply_fov ? (1.0f / fov_scale) : 1.0f;
    if (isfinite(ax_in) && fabsf(ax_in) >= 1e-4f)
        ctx->f[13].f = ax_in * inv_x;
    if (apply_fov && isfinite(ay_in) && fabsf(ay_in) >= 1e-4f)
        ctx->f[14].f = ay_in * inv_y;
    atomic_fetch_add_explicit(&g_cam_scaled, 1u, memory_order_relaxed);

    {
        static u32 seen_ra[16];
        static int seen_mode[16];
        static int seen_n = 0;
        int found = 0;
        for (int i = 0; i < seen_n; i++) {
            if (seen_ra[i] == ra && seen_mode[i] == st.mode) { found = 1; break; }
        }
        if (!found && seen_n < 16) {
            seen_ra[seen_n] = ra;
            seen_mode[seen_n] = st.mode;
            seen_n++;
            ps2_log("aspect: viewscreen 003292B8 ra=%08X mode=%s k=%.4f fov=%.3f ax=%.4f ay=%.4f scrz=%.2f",
                    ra, ps2_aspect_mode_name(st.mode), st.k_horiz, fov_scale,
                    ax_in, ay_in, ctx->f[12].f);
        }
    }
}

void hook_aspect_clipscreen(ps2_ctx *ctx) {
    if (!atomic_load_explicit(&g_cam_hook_on, memory_order_relaxed))
        return;
    ps2_aspect_state st;
    ps2_aspect_ee_current(&st);
    float fov_scale = ps2_aspect_u2f(atomic_load_explicit(&g_last_fov_scale_u, memory_order_relaxed));
    if (!isfinite(fov_scale) || fov_scale < 0.70f || fov_scale > 1.60f)
        fov_scale = 1.0f;

    int apply_aspect = (st.mode != PS2_SCENE_ASPECT_4_3 && st.k_horiz > 1.001f);
    int apply_fov = (fabsf(fov_scale - 1.0f) > 0.0005f);
    if (!apply_aspect && !apply_fov)
        return;

    float f12 = ctx->f[12].f;
    float f13 = ctx->f[13].f;
    float sx = (apply_aspect ? st.k_horiz : 1.0f) * (apply_fov ? fov_scale : 1.0f);
    float sy = apply_fov ? fov_scale : 1.0f;

    /* Zero-mutation widened frustum: scale clip width ($f12) and height ($f13)
       to match ViewScreenMatrix exactly. */
    if (fabsf(sx - 1.0f) > 0.0005f && isfinite(f12) && fabsf(f12) >= 1e-4f && fabsf(f12) <= 100000.0f)
        ctx->f[12].f = f12 * sx;
    if (fabsf(sy - 1.0f) > 0.0005f && isfinite(f13) && fabsf(f13) >= 1e-4f && fabsf(f13) <= 100000.0f)
        ctx->f[13].f = f13 * sy;

    {
        static int seen_mode[4];
        if (st.mode >= 0 && st.mode < 4 && !seen_mode[st.mode]) {
            seen_mode[st.mode] = 1;
            ps2_log("aspect: clipscreen 00329A90 mode=%s k=%.4f fov=%.3f f12=%.4f f13=%.4f f14=%.2f a1=%u",
                    ps2_aspect_mode_name(st.mode), st.k_horiz, fov_scale,
                    f12, f13, ctx->f[14].f, (unsigned)ps2_arg(ctx, 1));
        }
    }
}

void hook_aspect_flush(ps2_ctx *ctx) {
#ifdef PS2_CLEANROOM
    /* rn_tap_cr_flush emits RN_TAG_ASPECT once using the latched frame state. */
    rn_tap_cr_flush(ctx);
#else
    ps2_aspect_state st;
    if (atomic_load_explicit(&g_scene_tracked, memory_order_acquire))
        ps2_aspect_ee_current(&st);
    else
        ps2_aspect_ee_update(&st);
    ps2_gfxq_tag(RN_TAG_ASPECT, (u32)st.mode, ps2_aspect_f2u(st.k_horiz));
    (void)ctx;
#endif
}

void ps2_aspect_install_hooks(void) {
    if (g_cam_hook_installed || !ps2_ram) return;
#ifdef PS2_CLEANROOM
    g_cam_hook_installed = 1;
    ps2_aspect_enforce_guest_4_3();
    ps2_log("aspect: clean-room ARM64 entry hooks active (003292B8/00329A90/003265E8)");
    return;
#else
    for (int i = 0; i < 4; i++) {
        u32 got = ps2_r32(F_CAM_CALC_MATRIX + 4u * (u32)i);
        if (got != k_cam_calc_sig[i]) {
            ps2_log("aspect: camera builder %08X signature mismatch (got %08X expected %08X); hook disabled",
                    F_CAM_CALC_MATRIX, got, k_cam_calc_sig[i]);
            return;
        }
    }
    if (ps2_hook_before(F_CAM_CALC_MATRIX, cam_calc_before, NULL, 95, "ps2-aspect") < 0
        || ps2_hook_after(F_CAM_CALC_MATRIX, cam_calc_after, NULL, 95, "ps2-aspect") < 0) {
        ps2_log("aspect: hook layer refused camera builder %08X", F_CAM_CALC_MATRIX);
        return;
    }
    g_cam_hook_installed = 1;
    ps2_aspect_enforce_guest_4_3();
    ps2_log("aspect: clean-room dynamic Hor+ camera hook installed at %08X", F_CAM_CALC_MATRIX);
#endif
}

int ps2_aspect_sprite_fix_enabled(void) {
    return atomic_load_explicit(&g_sprite_fix_on, memory_order_relaxed);
}

void ps2_aspect_set_sprite_fix(int on) {
    atomic_store_explicit(&g_sprite_fix_on, on ? 1 : 0, memory_order_relaxed);
}

int ps2_aspect_cam_hook_enabled(void) {
    return atomic_load_explicit(&g_cam_hook_on, memory_order_relaxed);
}

void ps2_aspect_set_cam_hook(int on) {
    atomic_store_explicit(&g_cam_hook_on, on ? 1 : 0, memory_order_relaxed);
}

void ps2_aspect_stats(u64 *cam_calls, u64 *cam_scaled, float *last_ax_in,
                      u32 *last_cam_ra, u32 *last_scene_key) {
    if (cam_calls) *cam_calls = atomic_load_explicit(&g_cam_calls, memory_order_relaxed);
    if (cam_scaled) *cam_scaled = atomic_load_explicit(&g_cam_scaled, memory_order_relaxed);
    if (last_ax_in)
        *last_ax_in = ps2_aspect_u2f(atomic_load_explicit(&g_last_ax_in_u, memory_order_relaxed));
    if (last_cam_ra) *last_cam_ra = atomic_load_explicit(&g_last_cam_ra, memory_order_relaxed);
    if (last_scene_key)
        *last_scene_key = atomic_load_explicit(&g_cur_scene_key, memory_order_relaxed);
}

const char *ps2_aspect_mode_name(int mode) {
    switch (mode) {
    case PS2_SCENE_ASPECT_STAGE:  return "stage";
    default:                      return "4:3";
    }
}
