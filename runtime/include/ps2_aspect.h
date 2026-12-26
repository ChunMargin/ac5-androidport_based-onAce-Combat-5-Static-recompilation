/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_ASPECT_H
#define PS2_ASPECT_H

#include "ps2_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum ps2_scene_aspect_kind {
    PS2_SCENE_ASPECT_4_3    = 0, /* Main menu, title, intro, FMV, briefing, loading, Hangar */
    PS2_SCENE_ASPECT_STAGE  = 1  /* In-mission 3D stage (incl. in-engine stage cutscenes) */
} ps2_scene_aspect_kind;

typedef struct ps2_aspect_state {
    int   mode;          /* ps2_scene_aspect_kind */
    float target_aspect; /* 4/3 in 4:3 scenes, device/custom ratio in Stage Missions */
    float k_horiz;       /* target_aspect / (4/3); 1.0f in 4:3 scenes */
    float inv_k;         /* 1.0f / k_horiz; 1.0f in 4:3 scenes */
    float safe_l_norm;   /* Left cutout inset normalized to swapchain width */
    float safe_r_norm;   /* Right cutout inset normalized to swapchain width */
} ps2_aspect_state;

/* Called from Vulkan swapchain create/resize (render thread -> atomics). */
void ps2_aspect_set_display_size(u32 swap_w, u32 swap_h);
void ps2_aspect_get_display_info(u32 *swap_w, u32 *swap_h, float *swap_aspect);

/* Called from hook_scene / tap_scene for diagnostics and scene-based fallback. */
void ps2_aspect_note_scene_key(u32 screen_key);
/* Called from hook_scene / tap_scene with resolved master scene table entry. */
void ps2_aspect_note_scene(u32 tab, u32 major, u32 minor, u32 fn);
/* Called from hook_mission_render / tap_mission_render to stamp guest frame seq. */
void ps2_aspect_note_mission_render(void);
/* Current guest-frame sequence counter (monotonic, independent of VBlank wall clock). */
u64  ps2_aspect_ee_frame_seq(void);
/* Scene-tracking and GS transition counters for AGENT_CMD diagnostics. */
void ps2_aspect_debug_info(int *scene_tracked, int *scene_is_stage,
                           u64 *ee_frame_seq, u64 *gs_mode_flips);

/* EE thread: recompute current frame aspect mode & factor from live scene state. */
void ps2_aspect_ee_update(ps2_aspect_state *out);
void ps2_aspect_ee_current(ps2_aspect_state *out);

/* GS / replay thread: receive frame-exact RN_TAG_ASPECT from gfxq stream. */
void ps2_aspect_gs_set(int mode, float k_horiz);
void ps2_aspect_gs_current(ps2_aspect_state *out);

/* Clean-room ARM64 entry hooks (bound in ps2_cleanroom.c k_cleanroom_hooks). */
void hook_aspect_viewscreen(ps2_ctx *ctx);
void hook_aspect_clipscreen(ps2_ctx *ctx);
void hook_aspect_flush(ps2_ctx *ctx);

/* Install EE camera hook (x86_64 ps2_hook fallback; no-op in PS2_CLEANROOM). */
void ps2_aspect_install_hooks(void);

/* Lock AC5's built-in anamorphic 16:9 Options menu & clear legacy 16:9 save bit. */
void ps2_aspect_enforce_guest_4_3(void);
void ps2_aspect_guest_lock_stats(int *menus_locked, u64 *cleared_count);

/* Runtime diagnostics & live A/B toggles (for AGENT_CMD). */
int  ps2_aspect_sprite_fix_enabled(void);
void ps2_aspect_set_sprite_fix(int on);
int  ps2_aspect_cam_hook_enabled(void);
void ps2_aspect_set_cam_hook(int on);
void ps2_aspect_stats(u64 *cam_calls, u64 *cam_scaled, float *last_ax_in,
                      u32 *last_cam_ra, u32 *last_scene_key);
const char *ps2_aspect_mode_name(int mode);

/* Custom Flight FOV & Dynamic Afterburner FOV Kick state. */
typedef struct ps2_fov_state {
    float active_scale; /* Effective FOV scale currently applied (1.0f outside flight) */
    float base_scale;   /* Configured base flight_fov_scale */
    float dyn_offset;   /* Current smoothed afterburner/airbrake offset */
    int   active;       /* 1 when active flight camera is driving FOV */
    int   view_mode;    /* 0 = HUD, 1 = 3rd-person, 2 = Cockpit */
} ps2_fov_state;

void ps2_aspect_set_throttle_input(float r1, float l1);
void ps2_aspect_get_fov_state(ps2_fov_state *out);

/* Helper bit-casts for RN_TAG_ASPECT payloads. */
static inline u32 ps2_aspect_f2u(float f) {
    u32 u;
    __builtin_memcpy(&u, &f, 4);
    return u;
}
static inline float ps2_aspect_u2f(u32 u) {
    float f;
    __builtin_memcpy(&f, &u, 4);
    return f;
}

#ifdef __cplusplus
}
#endif

#endif
