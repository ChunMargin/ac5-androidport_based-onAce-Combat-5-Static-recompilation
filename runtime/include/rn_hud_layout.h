/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef RN_HUD_LAYOUT_H
#define RN_HUD_LAYOUT_H

#include "ps2_runtime.h"
#include "ps2_vk.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum rn_hud_anchor_t {
    RN_HUD_ANCHOR_CENTER = 0,
    RN_HUD_ANCHOR_LEFT   = 1,
    RN_HUD_ANCHOR_RIGHT  = 2,
    RN_HUD_ANCHOR_AUTO   = 3
} rn_hud_anchor_t;

typedef struct rn_hud_elem_cfg {
    char  id[24];
    char  label[48];
    u32   site;       /* Exact el.site PC (0 = auto/unmapped group) */
    int   anchor;     /* rn_hud_anchor_t */
    float spread;     /* 0.0 = 4:3 center box, 1.0 = full screen edge (safe-area aware) */
    float offset_x;   /* Logical 4:3 horizontal offset in PS2 px */
    float offset_y;   /* Logical 4:3 vertical offset in PS2 px */
    float scale;      /* Uniform scale (preserves 1:1 aspect ratio) */
    int   visible;    /* 1 = visible, 0 = hidden */
} rn_hud_elem_cfg;

typedef struct rn_hud_prim_item {
    ps2_vk_state  st;
    int           kind;
    int           n;
    int           reject;
    ps2_vk_vertex v[6];
} rn_hud_prim_item;

/* Snapshot entry for live AGENT_CMD hud dump & HUD Editor picker */
typedef struct rn_hud_dump_entry {
    u32   site;
    u32   emitter;
    u32   flags;
    u32   prims;
    int   reject;
    int   is_world;
    int   is_frontend;
    float x0, y0, x1, y1;
    char  id[24];
    int   anchor;
} rn_hud_dump_entry;

void rn_hud_layout_init(void);
void rn_hud_layout_load(void);
void rn_hud_layout_save(void);
void rn_hud_layout_reset_all(void);
void rn_hud_layout_reset_elem(const char *id);

int  rn_hud_layout_count(void);
const rn_hud_elem_cfg *rn_hud_layout_get(int index);
const rn_hud_elem_cfg *rn_hud_layout_find_id(const char *id);
int  rn_hud_layout_set(const char *id, int anchor, float ox, float oy,
                       float scale, float spread, int visible);
int  rn_hud_layout_register_site(u32 site, int is_world, float cx, float fbw);

/* Core zero-stretch affine transforms (called from rn_2d.c & rn_screen.c) */
void rn_hud_transform_element(u32 site, u32 flags, rn_hud_prim_item *items, u32 count);
int  rn_hud_transform_frontend_prim(u32 emitter_site, ps2_vk_state *st,
                                    ps2_vk_vertex *v, int n);
int  rn_hud_transform_screen_prim(u32 emitter_site, ps2_vk_state *st,
                                  ps2_vk_vertex *v, int n);

/* Frame snapshot for AGENT_CMD hud dump & HUD editor list */
void rn_hud_dump_begin_frame(u32 frame_no);
void rn_hud_dump_record(u32 site, u32 emitter, u32 flags, u32 prims, int reject,
                        int is_frontend, float x0, float y0, float x1, float y1);
int  rn_hud_dump_copy(rn_hud_dump_entry *out, int max_entries);

/* Pure math helper (exposed for host unit tests) */
void rn_hud_compute_transform(const rn_hud_elem_cfg *cfg, int hud_mode,
                              float safe_margin, float safe_l_norm, float safe_r_norm,
                              float k_horiz, float fbw, float fbh,
                              float x0, float y0, float x1, float y1,
                              float *out_px, float *out_py,
                              float *out_tx, float *out_ty,
                              float *out_sx, float *out_sy);

const char *rn_hud_anchor_name(int anchor);
int         rn_hud_parse_anchor(const char *s);

#ifdef __cplusplus
}
#endif

#endif
