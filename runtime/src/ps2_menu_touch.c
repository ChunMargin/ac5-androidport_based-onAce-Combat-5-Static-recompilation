/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ps2_menu_touch.h"
#include "ps2_runtime.h"
#include "ps2_perf.h"
#include "ps2_hle.h"
#include "ps2_ui.h"

#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

extern u64 ps2_kernel_vblank_count(void);

typedef enum {
    STEP_IDLE = 0,
    STEP_MOVE_PRESS,
    STEP_MOVE_RELEASE,
    STEP_CONFIRM_DELAY,
    STEP_CONFIRM_PRESS,
    STEP_BACK_PRESS
} step_phase_t;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic u64 g_flight_field = 0u;

/* UI scene tracker (AC5 UI state machine table at 0x003C7F88, machine 1). */
#define AC5_UI_SCENE_TABLE     0x003C7F88u
#define AC5_UI_MAJOR_TITLE     15u
#define AC5_UI_MAJOR_BOOT      17u
#define AC5_UI_MAJOR_FMV       18u
#define AC5_UI_MAJOR_ARCADE_TL 42u
static _Atomic int g_ui_seen = 0;
static _Atomic u32 g_ui_major = 0u;
static _Atomic u32 g_ui_minor = 0u;
static _Atomic u32 g_ui_fn = 0u;
static _Atomic u64 g_ui_field = 0u;
static _Atomic u64 g_boot_mc_start_field = 0u;
static _Atomic int g_prompt_replace_on = 1;

/* Title "PRESS START BUTTON" sprite state (guarded by g_lock). */
static ps2_title_prompt_state g_title_prompt = {0};

/* EE-thread-only staging buffer filled during draw_begin -> draw_item -> draw_end. */
static ps2_menu_touch_item g_work_items[PS2_MENU_TOUCH_MAX_ITEMS];
static int g_work_count = 0;
static int g_work_draw_depth = 0;

/* Published snapshot & live menu controller state (guarded by g_lock). */
static ps2_menu_touch_item g_pub_items[PS2_MENU_TOUCH_MAX_ITEMS];
static int g_pub_count = 0;
static u64 g_pub_field = 0u;
static u64 g_input_field = 0u;
static u32 g_active_ctrl = 0u;
static int g_active_depth = -1;
static int g_active_max = -1;
static int g_active_sel = -1;

/* Synthetic pad stepper state (guarded by g_lock). */
static step_phase_t g_step_phase = STEP_IDLE;
static int g_step_target_depth = -1;
static int g_step_target_idx = -1;
static int g_step_move_act = PS2_ACT_DOWN;
static int g_step_sel_before = -1;
static int g_step_count = 0;
static u64 g_step_start_field = 0u;
static u64 g_step_phase_field = 0u;

static void read_label(u32 str_ptr, char out[32]) {
    size_t pos = 0;
    out[0] = '\0';
    if (str_ptr < 0x00100000u || str_ptr + 32u >= PS2_RAM_SIZE) return;
    for (u32 i = 0; i < 31u; i++) {
        u8 ch = ps2_r8(str_ptr + i);
        if (ch == 0u) break;
        if (ch >= 0x20u && ch <= 0x7Eu) {
            out[pos++] = (char)ch;
        } else {
            break;
        }
    }
    out[pos] = '\0';
}

/* ---- Cleanroom Hooks (EE Thread) ---- */

static float read_ui_black_fade(u32 ui_ctx) {
    if (ui_ctx < 0x00100000u || ui_ctx + 64u >= PS2_RAM_SIZE) return 0.0f;
    u32 fade_mode = ps2_r32(ui_ctx + 44u);
    if (fade_mode == 1u || fade_mode == 2u) {
        u32 bits = ps2_r32(ui_ctx + 56u);
        float f = 0.0f;
        memcpy(&f, &bits, 4);
        if (isfinite(f)) {
            if (f < 0.0f) return 0.0f;
            if (f > 1.0f) return 1.0f;
            return f;
        }
    }
    return 0.0f;
}

/* Main Title sprite draw (sub_288AA0 @ 0x00288D8C, right before jal 0x002C77A0). */
void hook_title_prompt_main(ps2_ctx *ctx) {
    if (ctx->r[30].uw[0] != 2u) return; /* fp == 2 is title/press_srt_btn.gim */

    u32 alpha_u = ctx->r[19].uw[0] & 0xFFu; /* s3 */
    u32 sp = ctx->r[29].uw[0];
    u32 ui_ctx = (sp >= 0x00100000u && sp + 164u < PS2_RAM_SIZE) ? ps2_r32(sp + 160u) : 0u;
    float black = read_ui_black_fade(ui_ctx);
    float eff = (float)alpha_u / 128.0f;
    if (eff < 0.0f) eff = 0.0f;
    if (eff > 1.0f) eff = 1.0f;
    eff *= (1.0f - black);

    int rep = atomic_load_explicit(&g_prompt_replace_on, memory_order_relaxed);
    if (rep) {
        ctx->r[19].ud[0] = 0u;
    }

    float gx0 = (float)(s32)ctx->r[22].uw[0]; /* s6 */
    float gy0 = (float)(s32)ctx->r[23].uw[0]; /* s7 */
    float gx1 = (float)(s32)ctx->r[17].uw[0]; /* s1 */
    float gy1 = (float)(s32)ctx->r[18].uw[0]; /* s2 */
    u64 now = ps2_kernel_vblank_count();

    pthread_mutex_lock(&g_lock);
    g_title_prompt.active = 1;
    g_title_prompt.is_arcade = 0;
    g_title_prompt.suppressed = rep;
    g_title_prompt.alpha = eff;
    g_title_prompt.gx0 = gx0;
    g_title_prompt.gy0 = gy0;
    g_title_prompt.gx1 = gx1;
    g_title_prompt.gy1 = gy1;
    g_title_prompt.last_field = now;
    pthread_mutex_unlock(&g_lock);
}

/* Arcade Title sprite draw (sub_2B0168 @ 0x002B0390, right before jal 0x002C77A0). */
void hook_title_prompt_arcade(ps2_ctx *ctx) {
    if (ctx->r[19].uw[0] != 1u) return; /* s3 == 1 is title/am/am_press_srt_btn.gim */

    u32 alpha_u = ctx->r[16].uw[0] & 0xFFu; /* s0 */
    u32 ui_ctx = ctx->r[22].uw[0];          /* s6 */
    u32 sp = ctx->r[29].uw[0];
    float black = read_ui_black_fade(ui_ctx);
    float eff = (float)alpha_u / 128.0f;
    if (eff < 0.0f) eff = 0.0f;
    if (eff > 1.0f) eff = 1.0f;
    eff *= (1.0f - black);

    int rep = atomic_load_explicit(&g_prompt_replace_on, memory_order_relaxed);
    if (rep) {
        ctx->r[16].ud[0] = 0u;
    }

    float gx0 = (sp >= 0x00100000u && sp + 20u < PS2_RAM_SIZE) ? (float)(s32)ps2_r32(sp + 0u)  : 167.0f;
    float gy0 = (sp >= 0x00100000u && sp + 20u < PS2_RAM_SIZE) ? (float)(s32)ps2_r32(sp + 16u) : 392.0f;
    float gx1 = (float)(s32)ctx->r[17].uw[0]; /* s1 */
    float gy1 = (float)(s32)ctx->r[18].uw[0]; /* s2 */
    u64 now = ps2_kernel_vblank_count();

    pthread_mutex_lock(&g_lock);
    g_title_prompt.active = 1;
    g_title_prompt.is_arcade = 1;
    g_title_prompt.suppressed = rep;
    g_title_prompt.alpha = eff;
    g_title_prompt.gx0 = gx0;
    g_title_prompt.gy0 = gy0;
    g_title_prompt.gx1 = gx1;
    g_title_prompt.gy1 = gy1;
    g_title_prompt.last_field = now;
    pthread_mutex_unlock(&g_lock);
}

void hook_menu_player_control(ps2_ctx *ctx) {
    (void)ctx;
    atomic_store_explicit(&g_flight_field, ps2_kernel_vblank_count(), memory_order_relaxed);
}

void hook_menu_tree_input(ps2_ctx *ctx) {
    u32 ctrl = ps2_arg(ctx, 0);
    if (ctrl < 0x00100000u || ctrl + 540u >= PS2_RAM_SIZE) return;

    u64 now = ps2_kernel_vblank_count();
    int depth = (int)(s8)ps2_r8(ctrl + 469u);
    int max_i = (int)(s8)ps2_r8(ctrl + 470u);
    int sel   = (int)ps2_r8(ctrl + 471u);

    pthread_mutex_lock(&g_lock);
    g_input_field = now;
    g_active_ctrl = ctrl;
    g_active_depth = depth;
    g_active_max = max_i;
    g_active_sel = sel;
    pthread_mutex_unlock(&g_lock);
}

void hook_menu_tree_draw_begin(ps2_ctx *ctx) {
    u32 ctrl = ps2_arg(ctx, 0);
    g_work_count = 0;
    if (ctrl >= 0x00100000u && ctrl + 32u < PS2_RAM_SIZE) {
        g_work_draw_depth = (int)(s8)ps2_r8(ctrl + 20u);
    } else {
        g_work_draw_depth = 0;
    }
}

void hook_menu_tree_draw_item(ps2_ctx *ctx) {
    u32 item  = ps2_arg(ctx, 0);
    u32 depth = ps2_arg(ctx, 1);
    u32 idx   = ps2_arg(ctx, 2);
    u32 level = ps2_arg(ctx, 3);

    if (g_work_count >= PS2_MENU_TOUCH_MAX_ITEMS) return;
    if (item < 0x00100000u || item + 36u >= PS2_RAM_SIZE) return;
    if (level < 0x00100000u || level + 28u >= PS2_RAM_SIZE) return;

    u16 flags = ps2_r16(item + 10u);
    if ((flags & 0x0002u) == 0u) return;

    u16 state = ps2_r16(item + 8u);
    if (state != 1u) return;

    u16 anim = ps2_r16(item + 12u);
    if (anim != 1536u && anim != 1280u) return;

    u16 w = ps2_r16(item + 14u);
    if (w < 16u || w > 640u) return;

    int x0 = (int)(s16)ps2_r16(level + 24u) + (int)(s16)ps2_r16(item + 32u);
    int y0 = (int)(s16)ps2_r16(level + 26u) + (int)(s16)ps2_r16(item + 34u);
    int x1 = x0 + (int)w;
    int y1 = y0 + 28;

    u32 node = ps2_r32(item + 28u);
    int enabled = (node >= 0x00100000u && node < PS2_RAM_SIZE)
                ? (ps2_r8(node) != 0u ? 1 : 0)
                : 1;
    int selected = (flags & 0x0010u) != 0u ? 1 : 0;

    ps2_menu_touch_item *dst = &g_work_items[g_work_count++];
    dst->depth = (uint8_t)(depth & 0xFFu);
    dst->index = (uint8_t)(idx & 0xFFu);
    dst->enabled = (uint8_t)enabled;
    dst->selected = (uint8_t)selected;
    dst->x0 = (float)x0;
    dst->y0 = (float)y0;
    dst->x1 = (float)x1;
    dst->y1 = (float)y1;
    dst->level_addr = level;
    dst->node_addr = node;
    read_label(ps2_r32(item + 24u), dst->label);
}

void hook_menu_tree_draw_end(ps2_ctx *ctx) {
    (void)ctx;
    u64 now = ps2_kernel_vblank_count();
    pthread_mutex_lock(&g_lock);
    if (g_work_count > 0) {
        memcpy(g_pub_items, g_work_items, (size_t)g_work_count * sizeof(ps2_menu_touch_item));
    }
    g_pub_count = g_work_count;
    g_pub_field = now;
    pthread_mutex_unlock(&g_lock);
}

/* ---- Helpers ---- */

static int active_locked(u64 now) {
    return (g_pub_count > 0 && now <= g_pub_field + 8u && now <= g_input_field + 12u) ? 1 : 0;
}

static int in_flight_now(u64 now) {
    u64 ff = atomic_load_explicit(&g_flight_field, memory_order_relaxed);
    return (ff > 0u && now <= ff + 45u) ? 1 : 0;
}

static int compute_move_dir_locked(int cur, int target, int depth) {
    if (cur == target) return PS2_ACT_DOWN;

    uint8_t present[PS2_MENU_TOUCH_MAX_ITEMS];
    uint8_t enabled[PS2_MENU_TOUCH_MAX_ITEMS];
    memset(present, 0, sizeof present);
    memset(enabled, 0, sizeof enabled);
    int max_idx = -1;

    for (int i = 0; i < g_pub_count; i++) {
        const ps2_menu_touch_item *it = &g_pub_items[i];
        if ((int)it->depth != depth) continue;
        int idx = (int)it->index;
        if (idx >= 0 && idx < PS2_MENU_TOUCH_MAX_ITEMS) {
            present[idx] = 1;
            enabled[idx] = it->enabled;
            if (idx > max_idx) max_idx = idx;
        }
    }

    int count = (g_active_max >= max_idx) ? (g_active_max + 1) : (max_idx + 1);
    if (count <= 1 || count > PS2_MENU_TOUCH_MAX_ITEMS || cur < 0 || target < 0 ||
        cur >= count || target >= count) {
        return (target > cur) ? PS2_ACT_DOWN : PS2_ACT_UP;
    }

    int fwd = 0;
    int found_fwd = 0;
    int p = cur;
    for (int step = 0; step < count; step++) {
        p = (p + 1) % count;
        if (!present[p] || enabled[p]) fwd++;
        if (p == target) {
            found_fwd = 1;
            break;
        }
    }

    int bwd = 0;
    int found_bwd = 0;
    p = cur;
    for (int step = 0; step < count; step++) {
        p = (p - 1 + count) % count;
        if (!present[p] || enabled[p]) bwd++;
        if (p == target) {
            found_bwd = 1;
            break;
        }
    }

    if (found_fwd && found_bwd) {
        return (fwd <= bwd) ? PS2_ACT_DOWN : PS2_ACT_UP;
    }
    return (target > cur) ? PS2_ACT_DOWN : PS2_ACT_UP;
}

static void fill_host_rect(const ps2_present_rect *pr,
                           float gx0, float gy0, float gx1, float gy1,
                           float disp_w, float disp_h,
                           float *hx0, float *hy0, float *hx1, float *hy1) {
    float sx = (pr->swap_w > 0.0f && disp_w > 0.0f) ? (disp_w / pr->swap_w) : 1.0f;
    float sy = (pr->swap_h > 0.0f && disp_h > 0.0f) ? (disp_h / pr->swap_h) : 1.0f;
    float x0 = pr->host_x + ((gx0 - pr->guest_x) / pr->guest_w) * pr->host_w;
    float y0 = pr->host_y + ((gy0 - pr->guest_y) / pr->guest_h) * pr->host_h;
    float x1 = pr->host_x + ((gx1 - pr->guest_x) / pr->guest_w) * pr->host_w;
    float y1 = pr->host_y + ((gy1 - pr->guest_y) / pr->guest_h) * pr->host_h;
    if (hx0) *hx0 = x0 * sx;
    if (hy0) *hy0 = y0 * sy;
    if (hx1) *hx1 = x1 * sx;
    if (hy1) *hy1 = y1 * sy;
}

/* ---- Public API ---- */

void ps2_menu_touch_note_scene(uint32_t obj, uint32_t tab,
                               uint32_t major, uint32_t minor, uint32_t fn) {
    (void)obj;
    if (tab != AC5_UI_SCENE_TABLE) return;
    u64 now = ps2_kernel_vblank_count();
    atomic_store_explicit(&g_ui_seen, 1, memory_order_relaxed);
    atomic_store_explicit(&g_ui_major, major, memory_order_relaxed);
    atomic_store_explicit(&g_ui_minor, minor, memory_order_relaxed);
    atomic_store_explicit(&g_ui_fn, fn, memory_order_relaxed);
    atomic_store_explicit(&g_ui_field, now, memory_order_relaxed);
    if (major == AC5_UI_MAJOR_BOOT && minor == 4u) {
        u64 expected = 0u;
        atomic_compare_exchange_strong_explicit(&g_boot_mc_start_field, &expected, now,
                                                memory_order_relaxed, memory_order_relaxed);
    } else {
        atomic_store_explicit(&g_boot_mc_start_field, 0u, memory_order_relaxed);
    }
}

int ps2_menu_touch_screen_mode(void) {
    u64 now = ps2_kernel_vblank_count();
    if (in_flight_now(now)) return PS2_TOUCH_SCREEN_NORMAL;
    if (ps2_menu_touch_is_active()) return PS2_TOUCH_SCREEN_NORMAL;

    int ui_seen  = atomic_load_explicit(&g_ui_seen, memory_order_relaxed);
    u32 ui_major = atomic_load_explicit(&g_ui_major, memory_order_relaxed);
    u32 ui_minor = atomic_load_explicit(&g_ui_minor, memory_order_relaxed);
    u64 ui_field = atomic_load_explicit(&g_ui_field, memory_order_relaxed);
    int ui_fresh = (ui_seen && now <= ui_field + 12u) ? 1 : 0;

    if (ui_fresh && (ui_major == AC5_UI_MAJOR_TITLE || ui_major == AC5_UI_MAJOR_ARCADE_TL)) {
        return PS2_TOUCH_SCREEN_TITLE;
    }

    pthread_mutex_lock(&g_lock);
    u64 tp_field = g_title_prompt.last_field;
    pthread_mutex_unlock(&g_lock);
    if (tp_field > 0u && now <= tp_field + 8u) {
        return PS2_TOUCH_SCREEN_TITLE;
    }

    if (ps2_perf_ipu_active() || (ui_fresh && ui_major == AC5_UI_MAJOR_FMV)) {
        return PS2_TOUCH_SCREEN_FMV;
    }

    if (!ui_seen) {
        return PS2_TOUCH_SCREEN_BOOT;
    }

    if (ui_fresh && ui_major == AC5_UI_MAJOR_BOOT) {
        if (ui_minor == 4u) {
            u64 mc0 = atomic_load_explicit(&g_boot_mc_start_field, memory_order_relaxed);
            if (mc0 > 0u && now > mc0 + 90u) {
                return PS2_TOUCH_SCREEN_NORMAL;
            }
        }
        return PS2_TOUCH_SCREEN_BOOT;
    }

    return PS2_TOUCH_SCREEN_NORMAL;
}

int ps2_menu_touch_is_arcade_title(void) {
    u64 now = ps2_kernel_vblank_count();
    int ui_seen  = atomic_load_explicit(&g_ui_seen, memory_order_relaxed);
    u32 ui_major = atomic_load_explicit(&g_ui_major, memory_order_relaxed);
    u64 ui_field = atomic_load_explicit(&g_ui_field, memory_order_relaxed);
    if (ui_seen && now <= ui_field + 12u && ui_major == AC5_UI_MAJOR_ARCADE_TL) {
        return 1;
    }
    pthread_mutex_lock(&g_lock);
    int arc = (g_title_prompt.last_field > 0u &&
               now <= g_title_prompt.last_field + 8u &&
               g_title_prompt.is_arcade) ? 1 : 0;
    pthread_mutex_unlock(&g_lock);
    return arc;
}

const char *ps2_menu_touch_screen_mode_name(int mode) {
    switch (mode) {
    case PS2_TOUCH_SCREEN_BOOT:  return "boot";
    case PS2_TOUCH_SCREEN_TITLE: return "title";
    case PS2_TOUCH_SCREEN_FMV:   return "fmv";
    default:                     return "normal";
    }
}

void ps2_menu_touch_set_prompt_replace(int on) {
    atomic_store_explicit(&g_prompt_replace_on, on ? 1 : 0, memory_order_relaxed);
}

int ps2_menu_touch_get_title_prompt(ps2_title_prompt_state *out) {
    if (!out) return 0;
    u64 now = ps2_kernel_vblank_count();
    pthread_mutex_lock(&g_lock);
    *out = g_title_prompt;
    pthread_mutex_unlock(&g_lock);
    out->active = (out->last_field > 0u && now <= out->last_field + 8u) ? 1 : 0;
    return out->active;
}

int ps2_menu_touch_guest_rect_to_host(float gx0, float gy0, float gx1, float gy1,
                                      float disp_w, float disp_h,
                                      float *hx0, float *hy0,
                                      float *hx1, float *hy1) {
    ps2_present_rect pr;
    if (!ps2_video_get_present_rect(&pr)) return 0;
    if (pr.host_w <= 1.0f || pr.host_h <= 1.0f || pr.guest_w <= 1.0f || pr.guest_h <= 1.0f) return 0;
    fill_host_rect(&pr, gx0, gy0, gx1, gy1, disp_w, disp_h, hx0, hy0, hx1, hy1);
    return 1;
}

int ps2_menu_touch_is_active(void) {
    u64 now = ps2_kernel_vblank_count();
    if (in_flight_now(now)) return 0;
    pthread_mutex_lock(&g_lock);
    int act = active_locked(now);
    pthread_mutex_unlock(&g_lock);
    return act;
}

int ps2_menu_touch_in_flight(void) {
    return in_flight_now(ps2_kernel_vblank_count());
}

int ps2_menu_touch_get_snapshot(ps2_menu_touch_snapshot *out) {
    if (!out) return 0;
    u64 now = ps2_kernel_vblank_count();
    memset(out, 0, sizeof *out);
    out->in_flight = in_flight_now(now);

    pthread_mutex_lock(&g_lock);
    out->active = out->in_flight ? 0 : active_locked(now);
    out->count = g_pub_count;
    out->active_depth = g_active_depth;
    out->active_sel = g_active_sel;
    out->active_max = g_active_max;
    out->stepping = (g_step_phase != STEP_IDLE) ? 1 : 0;
    out->step_target_depth = g_step_target_depth;
    out->step_target_idx = g_step_target_idx;
    out->draw_field = g_pub_field;
    out->input_field = g_input_field;
    if (g_pub_count > 0) {
        memcpy(out->items, g_pub_items, (size_t)g_pub_count * sizeof(ps2_menu_touch_item));
    }
    pthread_mutex_unlock(&g_lock);
    return out->active;
}

int ps2_menu_touch_item_host_rect(const ps2_menu_touch_item *item,
                                  float disp_w, float disp_h,
                                  float *hx0, float *hy0,
                                  float *hx1, float *hy1) {
    ps2_present_rect pr;
    if (!item || !ps2_video_get_present_rect(&pr)) return 0;
    if (pr.host_w <= 1.0f || pr.host_h <= 1.0f || pr.guest_w <= 1.0f || pr.guest_h <= 1.0f) return 0;
    fill_host_rect(&pr, item->x0, item->y0, item->x1, item->y1,
                   disp_w, disp_h, hx0, hy0, hx1, hy1);
    return 1;
}

int ps2_menu_touch_hit_test(float norm_x, float norm_y, ps2_menu_touch_hit *out) {
    ps2_present_rect pr;
    if (!out) return 0;
    memset(out, 0, sizeof *out);

    u64 now = ps2_kernel_vblank_count();
    if (in_flight_now(now)) return 0;
    if (!ps2_video_get_present_rect(&pr)) return 0;
    if (pr.host_w <= 1.0f || pr.host_h <= 1.0f || pr.guest_w <= 1.0f || pr.guest_h <= 1.0f) return 0;

    float px = norm_x * pr.swap_w;
    float py = norm_y * pr.swap_h;
    if (px < pr.host_x || px > pr.host_x + pr.host_w ||
        py < pr.host_y || py > pr.host_y + pr.host_h) {
        return 0;
    }

    float gx = pr.guest_x + ((px - pr.host_x) / pr.host_w) * pr.guest_w;
    float gy = pr.guest_y + ((py - pr.host_y) / pr.host_h) * pr.guest_h;

    const float pad_x = 6.0f;
    const float pad_y = 4.0f;

    int found = 0;
    pthread_mutex_lock(&g_lock);
    if (active_locked(now)) {
        const ps2_menu_touch_item *hit_item = NULL;
        /* Pass 1: enabled items at active depth. */
        for (int i = 0; i < g_pub_count; i++) {
            const ps2_menu_touch_item *it = &g_pub_items[i];
            if (!it->enabled || (int)it->depth != g_active_depth) continue;
            if (gx >= it->x0 - pad_x && gx <= it->x1 + pad_x &&
                gy >= it->y0 - pad_y && gy <= it->y1 + pad_y) {
                hit_item = it;
                break;
            }
        }
        /* Pass 2: enabled items at parent depth (tapping parent column triggers Back). */
        if (!hit_item) {
            for (int i = 0; i < g_pub_count; i++) {
                const ps2_menu_touch_item *it = &g_pub_items[i];
                if (!it->enabled || (int)it->depth >= g_active_depth) continue;
                if (gx >= it->x0 - pad_x && gx <= it->x1 + pad_x &&
                    gy >= it->y0 - pad_y && gy <= it->y1 + pad_y) {
                    hit_item = it;
                    break;
                }
            }
        }
        if (hit_item) {
            out->depth = (int)hit_item->depth;
            out->index = (int)hit_item->index;
            out->enabled = (int)hit_item->enabled;
            out->selected = (int)hit_item->selected;
            out->gx0 = hit_item->x0;
            out->gy0 = hit_item->y0;
            out->gx1 = hit_item->x1;
            out->gy1 = hit_item->y1;
            memcpy(out->label, hit_item->label, sizeof out->label);
            fill_host_rect(&pr, hit_item->x0, hit_item->y0, hit_item->x1, hit_item->y1,
                           pr.swap_w, pr.swap_h,
                           &out->hx0, &out->hy0, &out->hx1, &out->hy1);
            found = 1;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return found;
}

int ps2_menu_touch_trigger(const ps2_menu_touch_hit *hit) {
    if (!hit || !hit->enabled) return 0;
    u64 now = ps2_kernel_vblank_count();
    if (in_flight_now(now)) return 0;

    pthread_mutex_lock(&g_lock);
    if (!active_locked(now)) {
        pthread_mutex_unlock(&g_lock);
        return 0;
    }

    g_step_start_field = now;
    g_step_phase_field = now;
    g_step_count = 0;

    if (hit->depth < g_active_depth) {
        g_step_phase = STEP_BACK_PRESS;
        g_step_target_depth = hit->depth;
        g_step_target_idx = hit->index;
    } else if (hit->depth == g_active_depth) {
        g_step_target_depth = hit->depth;
        g_step_target_idx = hit->index;
        if (hit->index == g_active_sel) {
            g_step_phase = STEP_CONFIRM_PRESS;
        } else {
            g_step_phase = STEP_MOVE_PRESS;
            g_step_move_act = compute_move_dir_locked(g_active_sel, hit->index, hit->depth);
            g_step_sel_before = g_active_sel;
        }
    } else {
        pthread_mutex_unlock(&g_lock);
        return 0;
    }
    pthread_mutex_unlock(&g_lock);
    return 1;
}

void ps2_menu_touch_trigger_back(void) {
    u64 now = ps2_kernel_vblank_count();
    pthread_mutex_lock(&g_lock);
    if (active_locked(now)) {
        g_step_phase = STEP_BACK_PRESS;
        g_step_start_field = now;
        g_step_phase_field = now;
        g_step_count = 0;
        g_step_target_depth = g_active_depth;
        g_step_target_idx = -1;
    }
    pthread_mutex_unlock(&g_lock);
}

void ps2_menu_touch_cancel(void) {
    pthread_mutex_lock(&g_lock);
    g_step_phase = STEP_IDLE;
    g_step_target_depth = -1;
    g_step_target_idx = -1;
    g_step_count = 0;
    pthread_mutex_unlock(&g_lock);
}

void ps2_menu_touch_apply(float value[PS2_ACT_COUNT]) {
    if (!value) return;
    u64 now = ps2_kernel_vblank_count();

    pthread_mutex_lock(&g_lock);
    if (g_step_phase == STEP_IDLE) {
        pthread_mutex_unlock(&g_lock);
        return;
    }

    int act = in_flight_now(now) ? 0 : active_locked(now);

    switch (g_step_phase) {
    case STEP_MOVE_PRESS:
        if (!act || g_active_depth != g_step_target_depth ||
            g_step_count >= 24 || (now - g_step_start_field) > 120u) {
            g_step_phase = STEP_IDLE;
            break;
        }
        if (g_active_sel == g_step_target_idx) {
            g_step_phase = STEP_CONFIRM_DELAY;
            g_step_phase_field = now;
            break;
        }
        if (g_active_sel != g_step_sel_before || (now - g_step_phase_field) >= 4u) {
            g_step_phase = STEP_MOVE_RELEASE;
            g_step_phase_field = now;
            g_step_count++;
            break;
        }
        if (g_step_move_act >= 0 && g_step_move_act < PS2_ACT_COUNT) {
            if (value[g_step_move_act] < 1.0f) value[g_step_move_act] = 1.0f;
        }
        break;

    case STEP_MOVE_RELEASE:
        if (!act || g_active_depth != g_step_target_depth ||
            g_step_count >= 24 || (now - g_step_start_field) > 120u) {
            g_step_phase = STEP_IDLE;
            break;
        }
        if ((now - g_step_phase_field) < 2u) {
            break;
        }
        if (g_active_sel == g_step_target_idx) {
            g_step_phase = STEP_CONFIRM_DELAY;
            g_step_phase_field = now;
        } else {
            g_step_move_act = compute_move_dir_locked(g_active_sel, g_step_target_idx, g_step_target_depth);
            g_step_sel_before = g_active_sel;
            g_step_phase = STEP_MOVE_PRESS;
            g_step_phase_field = now;
            if (g_step_move_act >= 0 && g_step_move_act < PS2_ACT_COUNT) {
                if (value[g_step_move_act] < 1.0f) value[g_step_move_act] = 1.0f;
            }
        }
        break;

    case STEP_CONFIRM_DELAY:
        if (!act || g_active_depth != g_step_target_depth) {
            g_step_phase = STEP_IDLE;
            break;
        }
        if ((now - g_step_phase_field) >= 2u) {
            g_step_phase = STEP_CONFIRM_PRESS;
            g_step_phase_field = now;
            if (value[PS2_ACT_CROSS] < 1.0f) value[PS2_ACT_CROSS] = 1.0f;
        }
        break;

    case STEP_CONFIRM_PRESS:
        if ((now - g_step_phase_field) < 3u) {
            if (value[PS2_ACT_CROSS] < 1.0f) value[PS2_ACT_CROSS] = 1.0f;
        } else {
            g_step_phase = STEP_IDLE;
        }
        break;

    case STEP_BACK_PRESS:
        if ((now - g_step_phase_field) < 3u) {
            if (value[PS2_ACT_TRIANGLE] < 1.0f) value[PS2_ACT_TRIANGLE] = 1.0f;
        } else {
            g_step_phase = STEP_IDLE;
        }
        break;

    case STEP_IDLE:
    default:
        break;
    }

    pthread_mutex_unlock(&g_lock);
}
