/*
 * Based on upstream PS2 runtime by sal063 (Apache-2.0).
 * Android port modifications Copyright (c) 2026 Noe Marley Ginting.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_UI_H
#define PS2_UI_H

#include <SDL3/SDL.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PS2_UI_MODE_GAME = 0,
    PS2_UI_MODE_SETUP,
    PS2_UI_MODE_SETTINGS,
    PS2_UI_MODE_TOUCH_EDITOR
} ps2_ui_mode;

typedef enum {
    PS2_UI_BP_TABLET = 0,
    PS2_UI_BP_COMPACT_LANDSCAPE
} ps2_ui_breakpoint;

typedef struct {
    SDL_Window      *window;
    VkInstance       instance;
    VkPhysicalDevice phys;
    VkDevice         device;
    uint32_t         queue_family;
    VkQueue          queue;
    VkFormat         color_format;
    uint32_t         image_count;
    float            max_anisotropy;
    VkPipelineCache  pipeline_cache;
    VkRenderPass     render_pass;
} ps2_ui_init_info;

int  ps2_ui_init(const ps2_ui_init_info *info);
void ps2_ui_shutdown(void);
int  ps2_ui_event(const SDL_Event *e);
int  ps2_ui_visible(void);
void ps2_ui_set_visible(int on);
ps2_ui_mode ps2_ui_get_mode(void);
void ps2_ui_set_mode(ps2_ui_mode mode);
int  ps2_ui_needs_redraw(void);
int  ps2_ui_blocks_game_input(void);
void ps2_ui_draw(VkCommandBuffer cmd);
void ps2_ui_swapchain_changed(uint32_t image_count);

typedef struct {
    float x, y, w, h;
    float dpi;
    float dp_w, dp_h;
    float safe_l, safe_t, safe_r, safe_b;
    int   breakpoint;
    int   simulated;
    char  label[64];
} ps2_ui_viewport;

void ps2_ui_get_viewport(ps2_ui_viewport *out);

typedef struct {
    uint32_t scale;
    uint32_t guest_w, guest_h;
    uint32_t targets;
    uint64_t bytes_at_1x;
    uint32_t max_scale;
    uint32_t auto_scale;
    uint32_t failed_scale;
    float    max_line_width;
} ps2_render_info;

SDL_Gamepad *ps2_video_gamepad(void);
void ps2_video_select_gamepad(SDL_JoystickID id);
void ps2_video_render_info(ps2_render_info *out);

typedef struct {
    float host_x, host_y, host_w, host_h;
    float swap_w, swap_h;
    float guest_x, guest_y, guest_w, guest_h;
} ps2_present_rect;

int ps2_video_get_present_rect(ps2_present_rect *out);

#ifdef __cplusplus
}
#endif

#endif
