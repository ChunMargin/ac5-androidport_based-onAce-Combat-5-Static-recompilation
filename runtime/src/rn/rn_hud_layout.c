/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#include "rn_hud_layout.h"
#include "rn.h"
#include "ps2_aspect.h"
#include "ps2_settings.h"
#ifdef __ANDROID__
#include "ps2_android.h"
#endif

#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HUD_MAX_ELEMS 48
#define HUD_DUMP_MAX  128

static pthread_mutex_t g_hud_lock = PTHREAD_MUTEX_INITIALIZER;
static rn_hud_elem_cfg g_elems[HUD_MAX_ELEMS];
static int g_nelems = 0;
static int g_hud_inited = 0;

/* Live frame snapshot double buffer (GS writer -> UI/agent reader) */
static rn_hud_dump_entry g_dump_work[HUD_DUMP_MAX];
static int g_dump_work_n = 0;
static u32 g_dump_work_frame = 0;
static rn_hud_dump_entry g_dump_pub[HUD_DUMP_MAX];
static int g_dump_pub_n = 0;

/* Default element definitions — mapped from live Stage 1 hud dump. */
static const rn_hud_elem_cfg k_defaults[] = {
    { "radar",        "Radar / Minimap",            0x00139250u, RN_HUD_ANCHOR_LEFT,   1.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "score",        "Score",                      0x00135378u, RN_HUD_ANCHOR_LEFT,   1.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "time",         "Mission Time",               0x00135928u, RN_HUD_ANCHOR_RIGHT,  1.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "speed",        "Speed Indicator",            0x001354D0u, RN_HUD_ANCHOR_CENTER, 0.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "speed_tape",   "Speed Tape Bracket",         0x00136330u, RN_HUD_ANCHOR_CENTER, 0.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "altitude",     "Altitude Indicator",         0x00135EC0u, RN_HUD_ANCHOR_CENTER, 0.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "alt_tape",     "Altitude Tape Bracket",      0x00136688u, RN_HUD_ANCHOR_CENTER, 0.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "compass",      "Heading Compass",            0x00136A68u, RN_HUD_ANCHOR_CENTER, 0.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "pitch_ladder", "Pitch Ladder",               0x00137258u, RN_HUD_ANCHOR_CENTER, 0.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "boresight",    "Center Waterline",           0x00136E88u, RN_HUD_ANCHOR_CENTER, 0.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "weapons",      "Weapons & Damage",           0x0013E300u, RN_HUD_ANCHOR_RIGHT,  1.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "aircraft",     "Aircraft Damage Icon",       0x0013DBD8u, RN_HUD_ANCHOR_RIGHT,  1.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "spw_icons",    "Missile / SPW Icons",        0x0013DE38u, RN_HUD_ANCHOR_RIGHT,  1.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "wingman",      "Wingman Commands",           0x00140A20u, RN_HUD_ANCHOR_LEFT,   1.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "radio",        "Radio Subtitles / Portrait", 0x00161150u, RN_HUD_ANCHOR_CENTER, 0.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "msgwin",       "Message Window",             0x002D6E00u, RN_HUD_ANCHOR_CENTER, 0.0f, 0.0f, 0.0f, 1.0f, 1 },
    { "auto",         "Other / Auto Elements",      0u,          RN_HUD_ANCHOR_AUTO,   1.0f, 0.0f, 0.0f, 1.0f, 1 },
};
#define N_DEFAULTS ((int)(sizeof(k_defaults) / sizeof(k_defaults[0])))

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

const char *rn_hud_anchor_name(int anchor) {
    switch (anchor) {
    case RN_HUD_ANCHOR_LEFT:  return "left";
    case RN_HUD_ANCHOR_RIGHT: return "right";
    case RN_HUD_ANCHOR_AUTO:  return "auto";
    default:                  return "center";
    }
}

int rn_hud_parse_anchor(const char *s) {
    if (!s || !*s) return -1;
    if (s[0] == 'l' || s[0] == 'L' || s[0] == '1') return RN_HUD_ANCHOR_LEFT;
    if (s[0] == 'r' || s[0] == 'R' || s[0] == '2') return RN_HUD_ANCHOR_RIGHT;
    if (s[0] == 'c' || s[0] == 'C' || s[0] == '0') return RN_HUD_ANCHOR_CENTER;
    if (s[0] == 'a' || s[0] == 'A' || s[0] == '3') return RN_HUD_ANCHOR_AUTO;
    return -1;
}

static const char *hud_cfg_path(char *buf, size_t cap) {
#ifdef __ANDROID__
    const char *dir = ps2_android_external_dir();
    if (dir && *dir) {
        snprintf(buf, cap, "%s/hud_layout.ini", dir);
        return buf;
    }
#endif
    const char *env = getenv("PS2_HUD_LAYOUT_FILE");
    if (env && *env) {
        snprintf(buf, cap, "%s", env);
        return buf;
    }
    snprintf(buf, cap, "hud_layout.ini");
    return buf;
}

static void reset_defaults_locked(void) {
    g_nelems = N_DEFAULTS;
    for (int i = 0; i < N_DEFAULTS; i++) g_elems[i] = k_defaults[i];
}

void rn_hud_layout_init(void) {
    pthread_mutex_lock(&g_hud_lock);
    if (!g_hud_inited) {
        reset_defaults_locked();
        g_hud_inited = 1;
    }
    pthread_mutex_unlock(&g_hud_lock);
    rn_hud_layout_load();
}

static char *trim_ws(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = 0;
    return s;
}

static int find_idx_id_locked(const char *id) {
    if (!id || !*id) return -1;
    for (int i = 0; i < g_nelems; i++) {
        if (strcmp(g_elems[i].id, id) == 0) return i;
    }
    return -1;
}

static int find_idx_site_locked(u32 site) {
    if (!site) return -1;
    for (int i = 0; i < g_nelems; i++) {
        if (g_elems[i].site == site) return i;
    }
    return -1;
}

void rn_hud_layout_load(void) {
    char path[512];
    FILE *f = fopen(hud_cfg_path(path, sizeof(path)), "r");
    if (!f) return;

    char line[256];
    int cur = -1;
    int file_ver = 1;
    pthread_mutex_lock(&g_hud_lock);
    if (!g_hud_inited) { reset_defaults_locked(); g_hud_inited = 1; }
    while (fgets(line, sizeof(line), f)) {
        char *fv = strstr(line, "format_version");
        if (fv && line[0] == '#') {
            char *eq = strchr(fv, '=');
            if (eq) file_ver = atoi(eq + 1);
            continue;
        }
        char *c = strpbrk(line, ";#");
        if (c) *c = 0;
        char *p = trim_ws(line);
        if (!*p) continue;
        if (*p == '[') {
            char *e = strchr(p, ']');
            if (!e) continue;
            *e = 0;
            const char *sec = trim_ws(p + 1);
            cur = find_idx_id_locked(sec);
            if (cur < 0 && g_nelems < HUD_MAX_ELEMS && *sec) {
                cur = g_nelems++;
                memset(&g_elems[cur], 0, sizeof(g_elems[cur]));
                snprintf(g_elems[cur].id, sizeof(g_elems[cur].id), "%s", sec);
                snprintf(g_elems[cur].label, sizeof(g_elems[cur].label), "%s", sec);
                g_elems[cur].anchor = RN_HUD_ANCHOR_AUTO;
                g_elems[cur].spread = 1.0f;
                g_elems[cur].scale = 1.0f;
                g_elems[cur].visible = 1;
            }
            continue;
        }
        if (cur < 0) continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = trim_ws(p);
        char *v = trim_ws(eq + 1);
        rn_hud_elem_cfg *el = &g_elems[cur];
        if (strcmp(k, "site") == 0) el->site = (u32)strtoul(v, NULL, 0);
        else if (strcmp(k, "anchor") == 0) {
            int a = rn_hud_parse_anchor(v);
            if (a >= 0) el->anchor = a;
        } else if (strcmp(k, "spread") == 0) el->spread = clampf((float)atof(v), 0.0f, 1.0f);
        else if (strcmp(k, "offset_x") == 0) el->offset_x = clampf((float)atof(v), -400.0f, 400.0f);
        else if (strcmp(k, "offset_y") == 0) el->offset_y = clampf((float)atof(v), -250.0f, 250.0f);
        else if (strcmp(k, "scale") == 0) el->scale = clampf((float)atof(v), 0.5f, 1.6f);
        else if (strcmp(k, "visible") == 0) el->visible = atoi(v) ? 1 : 0;
    }
    int migrated = 0;
    if (file_ver < 2) {
        static const char *const k_center_migrate[4] = {
            "speed", "speed_tape", "altitude", "alt_tape"
        };
        for (int i = 0; i < 4; i++) {
            int idx = find_idx_id_locked(k_center_migrate[i]);
            if (idx >= 0) {
                rn_hud_elem_cfg *el = &g_elems[idx];
                if (fabsf(el->offset_x) < 0.001f && fabsf(el->offset_y) < 0.001f
                    && fabsf(el->scale - 1.0f) < 0.001f) {
                    el->anchor = RN_HUD_ANCHOR_CENTER;
                    el->spread = 0.0f;
                    migrated = 1;
                }
            }
        }
    }
    pthread_mutex_unlock(&g_hud_lock);
    fclose(f);
    ps2_log("hud-layout: loaded %s (v%d)", path, file_ver);
    if (migrated) {
        ps2_log("hud-layout: migrated central cockpit/HUD elements to centered 4:3 (v2)");
        rn_hud_layout_save();
    }
}

void rn_hud_layout_save(void) {
    char path[512], tmp[520];
    hud_cfg_path(path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) { ps2_log("hud-layout: cannot write %s", tmp); return; }

    fprintf(f, "# AeroEE Android -- Dynamic HUD Layout Configuration\n");
    fprintf(f, "# format_version = 2\n");
    fprintf(f, "# Edit via in-game Customize HUD Layout or AGENT_CMD hud set.\n");
    pthread_mutex_lock(&g_hud_lock);
    for (int i = 0; i < g_nelems; i++) {
        const rn_hud_elem_cfg *e = &g_elems[i];
        fprintf(f, "\n[%s]\n", e->id);
        if (e->site) fprintf(f, "site = 0x%08X\n", e->site);
        fprintf(f, "anchor = %s\n", rn_hud_anchor_name(e->anchor));
        fprintf(f, "spread = %.3f\n", (double)e->spread);
        fprintf(f, "offset_x = %.2f\n", (double)e->offset_x);
        fprintf(f, "offset_y = %.2f\n", (double)e->offset_y);
        fprintf(f, "scale = %.3f\n", (double)e->scale);
        fprintf(f, "visible = %d\n", e->visible);
    }
    pthread_mutex_unlock(&g_hud_lock);
    if (fclose(f) != 0) return;
    remove(path);
    rename(tmp, path);
}

void rn_hud_layout_reset_all(void) {
    pthread_mutex_lock(&g_hud_lock);
    reset_defaults_locked();
    g_hud_inited = 1;
    pthread_mutex_unlock(&g_hud_lock);
    rn_hud_layout_save();
}

void rn_hud_layout_reset_elem(const char *id) {
    if (!id) return;
    pthread_mutex_lock(&g_hud_lock);
    for (int i = 0; i < N_DEFAULTS; i++) {
        if (strcmp(k_defaults[i].id, id) == 0) {
            int idx = find_idx_id_locked(id);
            if (idx >= 0) g_elems[idx] = k_defaults[i];
            break;
        }
    }
    pthread_mutex_unlock(&g_hud_lock);
    rn_hud_layout_save();
}

int rn_hud_layout_count(void) {
    pthread_mutex_lock(&g_hud_lock);
    if (!g_hud_inited) { reset_defaults_locked(); g_hud_inited = 1; }
    int n = g_nelems;
    pthread_mutex_unlock(&g_hud_lock);
    return n;
}

const rn_hud_elem_cfg *rn_hud_layout_get(int index) {
    static rn_hud_elem_cfg snap;
    pthread_mutex_lock(&g_hud_lock);
    if (!g_hud_inited) { reset_defaults_locked(); g_hud_inited = 1; }
    if (index < 0 || index >= g_nelems) {
        pthread_mutex_unlock(&g_hud_lock);
        return NULL;
    }
    snap = g_elems[index];
    pthread_mutex_unlock(&g_hud_lock);
    return &snap;
}

const rn_hud_elem_cfg *rn_hud_layout_find_id(const char *id) {
    static rn_hud_elem_cfg snap;
    pthread_mutex_lock(&g_hud_lock);
    if (!g_hud_inited) { reset_defaults_locked(); g_hud_inited = 1; }
    int idx = find_idx_id_locked(id);
    if (idx < 0) {
        pthread_mutex_unlock(&g_hud_lock);
        return NULL;
    }
    snap = g_elems[idx];
    pthread_mutex_unlock(&g_hud_lock);
    return &snap;
}

int rn_hud_layout_set(const char *id, int anchor, float ox, float oy,
                      float scale, float spread, int visible) {
    if (!id || !*id) return -1;
    pthread_mutex_lock(&g_hud_lock);
    if (!g_hud_inited) { reset_defaults_locked(); g_hud_inited = 1; }
    int idx = find_idx_id_locked(id);
    if (idx < 0) {
        if (g_nelems >= HUD_MAX_ELEMS) {
            pthread_mutex_unlock(&g_hud_lock);
            return -1;
        }
        idx = g_nelems++;
        memset(&g_elems[idx], 0, sizeof(g_elems[idx]));
        snprintf(g_elems[idx].id, sizeof(g_elems[idx].id), "%s", id);
        snprintf(g_elems[idx].label, sizeof(g_elems[idx].label), "%s", id);
        if (id[0] == '0' && (id[1] == 'x' || id[1] == 'X'))
            g_elems[idx].site = (u32)strtoul(id, NULL, 16);
    }
    rn_hud_elem_cfg *e = &g_elems[idx];
    if (anchor >= RN_HUD_ANCHOR_CENTER && anchor <= RN_HUD_ANCHOR_AUTO) e->anchor = anchor;
    e->offset_x = clampf(ox, -400.0f, 400.0f);
    e->offset_y = clampf(oy, -250.0f, 250.0f);
    e->scale = clampf(scale, 0.5f, 1.6f);
    e->spread = clampf(spread, 0.0f, 1.0f);
    if (visible >= 0) e->visible = visible ? 1 : 0;
    pthread_mutex_unlock(&g_hud_lock);
    rn_hud_layout_save();
    return 0;
}

int rn_hud_layout_register_site(u32 site, int is_world, float cx, float fbw) {
    (void)is_world; (void)cx; (void)fbw;
    if (!site) return -1;
    pthread_mutex_lock(&g_hud_lock);
    if (!g_hud_inited) { reset_defaults_locked(); g_hud_inited = 1; }
    int idx = find_idx_site_locked(site);
    pthread_mutex_unlock(&g_hud_lock);
    return idx;
}

static void get_elem_cfg_copy(u32 site, rn_hud_elem_cfg *out) {
    pthread_mutex_lock(&g_hud_lock);
    if (!g_hud_inited) { reset_defaults_locked(); g_hud_inited = 1; }
    int idx = find_idx_site_locked(site);
    if (idx < 0) idx = find_idx_id_locked("auto");
    if (idx >= 0) *out = g_elems[idx];
    else {
        memset(out, 0, sizeof(*out));
        snprintf(out->id, sizeof(out->id), "auto");
        out->anchor = RN_HUD_ANCHOR_AUTO;
        out->spread = 1.0f;
        out->scale = 1.0f;
        out->visible = 1;
    }
    pthread_mutex_unlock(&g_hud_lock);
}

void rn_hud_compute_transform(const rn_hud_elem_cfg *cfg, int hud_mode,
                              float safe_margin, float safe_l_norm, float safe_r_norm,
                              float k_horiz, float fbw, float fbh,
                              float x0, float y0, float x1, float y1,
                              float *out_px, float *out_py,
                              float *out_tx, float *out_ty,
                              float *out_sx, float *out_sy) {
    (void)fbh;
    float inv_k = (k_horiz > 1.001f) ? (1.0f / k_horiz) : 1.0f;
    float gx = fbw * 0.5f;
    float cx = gx + 0.5f;
    float width = x1 - x0;
    float mid_x = 0.5f * (x0 + x1);
    float mid_y = 0.5f * (y0 + y1);

    int anchor = cfg ? cfg->anchor : RN_HUD_ANCHOR_AUTO;
    float spread = cfg ? cfg->spread : 1.0f;
    float ox = cfg ? cfg->offset_x : 0.0f;
    float oy = cfg ? cfg->offset_y : 0.0f;
    float sc = cfg ? cfg->scale : 1.0f;

    if (hud_mode == PS2_HUD_ANCHOR_CENTERED) {
        anchor = RN_HUD_ANCHOR_CENTER;
        spread = 0.0f;
        ox = 0.0f;
        oy = 0.0f;
        sc = 1.0f;
    } else if (hud_mode == PS2_HUD_ANCHOR_WIDE && cfg && strcmp(cfg->id, "auto") == 0) {
        ox = 0.0f; oy = 0.0f; sc = 1.0f;
    }

    if (anchor == RN_HUD_ANCHOR_AUTO) {
        if (width >= 0.48f * fbw || (x0 < fbw * 0.40f && x1 > fbw * 0.60f)) {
            anchor = RN_HUD_ANCHOR_CENTER;
        } else if (mid_x < fbw * 0.36f) {
            anchor = RN_HUD_ANCHOR_LEFT;
        } else if (mid_x > fbw * 0.64f) {
            anchor = RN_HUD_ANCHOR_RIGHT;
        } else {
            anchor = RN_HUD_ANCHOR_CENTER;
        }
    }

    float px = mid_x;
    float py = mid_y;
    if (anchor == RN_HUD_ANCHOR_LEFT) px = x0;
    else if (anchor == RN_HUD_ANCHOR_RIGHT) px = x1;

    float tx_center = cx + (px - cx) * inv_k;
    float tx = tx_center;
    if (spread > 0.0001f && k_horiz > 1.001f) {
        float safe_l_gs = safe_l_norm * safe_margin * fbw;
        float safe_r_gs = safe_r_norm * safe_margin * fbw;
        if (anchor == RN_HUD_ANCHOR_LEFT) {
            float tx_edge = safe_l_gs + px * inv_k;
            tx = tx_center + (tx_edge - tx_center) * spread;
        } else if (anchor == RN_HUD_ANCHOR_RIGHT) {
            float tx_edge = (fbw - safe_r_gs) - (fbw - px) * inv_k;
            tx = tx_center + (tx_edge - tx_center) * spread;
        }
    }

    *out_px = px;
    *out_py = py;
    *out_tx = tx + ox * inv_k;
    *out_ty = py + oy;
    *out_sx = sc * inv_k;
    *out_sy = sc;
}

/* Reverse ps2_gs.c X-snap UV extrapolation on sub-pixel PRIM_SPRITE quads
   so disabling X pixel-center snapping (tex_point = 2) never bleeds into
   neighboring glyphs in the font atlas. */
static void unextrapolate_sprite_x(const ps2_vk_state *st, ps2_vk_vertex *v, int n) {
    if (!st || !v || n != 6 || !st->tme || !st->fst || !st->tex_point
        || st->tex_rt || st->shuffle_rg)
        return;
    u32 r0 = v[0].round_uv;
    if (!(r0 & PS2_VK_RUV_SPRITE) || !(r0 & (1u << 28))) return;
    if (((r0 >> 4) & 4095u) != 0u) return; /* only fractional a->x (ox == -2048) */

    float x_min = 1e9f, x_max = -1e9f;
    float s_min = 0.0f, s_max = 0.0f;
    for (int k = 0; k < 6; k++) {
        if (v[k].x < x_min) { x_min = v[k].x; s_min = v[k].s; }
        if (v[k].x > x_max) { x_max = v[k].x; s_max = v[k].s; }
    }
    float dx = x_max - x_min;
    if (!(dx > 0.5f)) return;
    float ds = (s_max - s_min) / dx;
    if (!(fabsf(ds) > 0.85f && fabsf(ds) < 1.15f)) return;

    float u0 = floorf(s_min + 0.5f);
    float u1 = floorf(s_max + 0.5f);
    float err0 = s_min - u0;
    float err1 = s_max - u1;
    if (fabsf(err0) <= 0.501f && fabsf(err1) <= 0.501f && fabsf(u1 - u0) >= 0.9f) {
        float x0_orig = x_min - err0 / ds;
        float x1_orig = x_max - err1 / ds;
        for (int k = 0; k < 6; k++) {
            if (fabsf(v[k].x - x_min) < 1e-3f) {
                v[k].x = x0_orig;
                v[k].s = u0;
            } else if (fabsf(v[k].x - x_max) < 1e-3f) {
                v[k].x = x1_orig;
                v[k].s = u1;
            }
        }
    }
}

static void apply_affine_to_prim(ps2_vk_state *st, ps2_vk_vertex *v, int n,
                                 float px, float py, float tx, float ty,
                                 float sx, float sy, u32 fbw, u32 fbh) {
    if (st->rt != 0u || st->tex_rt != 0u) return;
    unextrapolate_sprite_x(st, v, n);
    if (st->tex_point) st->tex_point = 2;
    for (int k = 0; k < n; k++) {
        v[k].x = tx + (v[k].x - px) * sx;
        v[k].y = ty + (v[k].y - py) * sy;
        v[k].round_uv &= ~3u; /* clear X rounding bits only; keep Y rounding & (1u<<28) */
    }
    /* Transform scissor with the exact same affine mapping (keep scrolling tapes intact). */
    float sl = tx + ((float)st->scissor[0] - px) * sx;
    float sr = tx + ((float)st->scissor[1] + 1.0f - px) * sx;
    float stp = ty + ((float)st->scissor[2] - py) * sy;
    float sbt = ty + ((float)st->scissor[3] + 1.0f - py) * sy;
    s32 is0 = (s32)floorf(sl);
    s32 is1 = (s32)ceilf(sr) - 1;
    s32 is2 = (s32)floorf(stp);
    s32 is3 = (s32)ceilf(sbt) - 1;
    if (is0 < 0) is0 = 0;
    if (is2 < 0) is2 = 0;
    if (is1 >= (s32)fbw) is1 = (s32)fbw - 1;
    if (is3 >= (s32)fbh) is3 = (s32)fbh - 1;
    st->scissor[0] = is0;
    st->scissor[1] = is1;
    st->scissor[2] = is2;
    st->scissor[3] = is3;
}

static int is_fullscreen_solid_fade(const ps2_vk_state *st, float x0, float y0,
                                    float x1, float y1, float fbw, float fbh) {
    if (st->tme) return 0;
    return (x0 <= 2.0f && x1 >= fbw - 2.0f && y0 <= 2.0f && y1 >= fbh - 2.0f);
}

void rn_hud_transform_element(u32 site, u32 flags, rn_hud_prim_item *items, u32 count) {
    if (!items || !count) return;
    ps2_aspect_state ast;
    ps2_aspect_gs_current(&ast);
    if (ast.mode == PS2_SCENE_ASPECT_4_3 || ast.k_horiz <= 1.001f) return;

    u32 fbw = 0, fbh = 0;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    int any_tex = 0;
    for (u32 i = 0; i < count; i++) {
        const rn_hud_prim_item *it = &items[i];
        if (it->st.rt != 0u) continue;
        if (it->st.fb_w > fbw) fbw = it->st.fb_w;
        if (it->st.fb_h > fbh) fbh = it->st.fb_h;
        if (it->st.tme) any_tex = 1;
        for (int k = 0; k < it->n; k++) {
            float vx = it->v[k].x, vy = it->v[k].y;
            if (vx < x0) x0 = vx;
            if (vx > x1) x1 = vx;
            if (vy < y0) y0 = vy;
            if (vy > y1) y1 = vy;
        }
    }
    if (!fbw || x1 < x0) return;
    if (!fbh) fbh = 448u;

    /* Leave full-screen solid color fades/clears spanning [0..fbw]. */
    if (!any_tex && x0 <= 2.0f && x1 >= (float)fbw - 2.0f && y0 <= 2.0f && y1 >= (float)fbh - 2.0f)
        return;

    /* World-projected HUD markers (RN_G_WORLD: target boxes, lock diamonds, enemy labels):
       Preserve each marker's EE-projected 3D center and un-stretch locally around it! */
    if (flags & RN_G_WORLD) {
        const float inv_k = ast.inv_k;
        for (u32 q = 0; q < count; q++) {
            if (items[q].st.rt == 0u && items[q].n > 0)
                unextrapolate_sprite_x(&items[q].st, items[q].v, items[q].n);
        }
        /* Fast exact path for isolated single target (0x00137DE8/0x00137DE9):
           inner box + optional lock diamond + text labels + outer 16-line frame
           (0x00144AC8) + indicator overlays (0x00144EB0/0x00144F90).
           When the lock-on box blinks off during lock acquisition (0x00138668 skips
           the box & TGT badge), reconstruct the hidden box center from the outer
           frame lines or calibrated label column offset so text never jumps. */
        if (site == 0x00137DE8u || site == 0x00137DE9u) {
            static float s_target_label_dx = 11.5f;
            float anchor_x = 0.0f;
            int have_anchor = 0;
            u32 first_idx = 0;
            float bx0 = 1e9f, bx1 = -1e9f, by0 = 1e9f, by1 = -1e9f;
            for (u32 q = 0; q < count; q++) {
                if (items[q].st.rt != 0u || items[q].n <= 0) continue;
                for (int k = 0; k < items[q].n; k++) {
                    float vx = items[q].v[k].x, vy = items[q].v[k].y;
                    if (vx < bx0) bx0 = vx;
                    if (vx > bx1) bx1 = vx;
                    if (vy < by0) by0 = vy;
                    if (vy > by1) by1 = vy;
                }
                if (bx1 >= bx0) {
                    first_idx = q;
                    have_anchor = 1;
                    break;
                }
            }
            if (have_anchor) {
                float bw = bx1 - bx0;
                float bh = by1 - by0;
                if (bw >= 13.0f && bh >= 13.0f) {
                    /* Case A: Box ON — anchor strictly to projected box center and auto-calibrate label offset. */
                    anchor_x = 0.5f * (bx0 + bx1);
                    float min_rx0 = 1e9f;
                    for (u32 q = first_idx + 1u; q < count; q++) {
                        if (items[q].st.rt != 0u || items[q].n <= 0 || items[q].kind == RN_PRIM_LINE) continue;
                        float px0 = 1e9f, px1 = -1e9f, py0 = 1e9f, py1 = -1e9f;
                        for (int k = 0; k < items[q].n; k++) {
                            float vx = items[q].v[k].x, vy = items[q].v[k].y;
                            if (vx < px0) px0 = vx;
                            if (vx > px1) px1 = vx;
                            if (vy < py0) py0 = vy;
                            if (vy > py1) py1 = vy;
                        }
                        float gw = px1 - px0, gh = py1 - py0;
                        if (gw >= 2.0f && gw <= 12.5f && gh >= 4.0f && gh <= 12.5f
                            && px0 >= bx1 + 1.0f && px0 <= bx1 + 12.0f) {
                            if (px0 < min_rx0) min_rx0 = px0;
                        }
                    }
                    if (min_rx0 < 1e8f) {
                        float dx = min_rx0 - anchor_x;
                        if (dx >= 8.0f && dx <= 18.0f) s_target_label_dx = dx;
                    }
                } else {
                    /* Case B: Box BLINKED OFF — prefer symmetric outer frame lines if present,
                       otherwise reconstruct hidden box center from the calibrated right-side label column. */
                    float lx0 = 1e9f, lx1 = -1e9f;
                    int have_lines = 0;
                    for (u32 q = 0; q < count; q++) {
                        if (items[q].st.rt != 0u || items[q].n <= 0 || items[q].kind != RN_PRIM_LINE) continue;
                        for (int k = 0; k < items[q].n; k++) {
                            float vx = items[q].v[k].x;
                            if (vx < lx0) lx0 = vx;
                            if (vx > lx1) lx1 = vx;
                        }
                        have_lines = 1;
                    }
                    if (have_lines && (lx1 - lx0) >= 20.0f) {
                        anchor_x = 0.5f * (lx0 + lx1);
                    } else {
                        float min_gx0 = bx0;
                        for (u32 q = first_idx + 1u; q < count; q++) {
                            if (items[q].st.rt != 0u || items[q].n <= 0 || items[q].kind == RN_PRIM_LINE) continue;
                            float px0 = 1e9f;
                            for (int k = 0; k < items[q].n; k++) {
                                float vx = items[q].v[k].x;
                                if (vx < px0) px0 = vx;
                            }
                            if (px0 >= bx0 - 4.0f && px0 <= bx0 + 10.0f && px0 < min_gx0)
                                min_gx0 = px0;
                        }
                        anchor_x = min_gx0 - s_target_label_dx;
                    }
                }
                for (u32 q = 0; q < count; q++) {
                    rn_hud_prim_item *it = &items[q];
                    if (it->st.rt != 0u || it->n <= 0) continue;
                    if (it->st.tex_point) it->st.tex_point = 2;
                    for (int k = 0; k < it->n; k++) {
                        it->v[k].x = anchor_x + (it->v[k].x - anchor_x) * inv_k;
                        it->v[k].round_uv &= ~3u; /* keep Y rounding & (1u<<28) */
                    }
                    if (it->st.scissor[0] > 2 || it->st.scissor[1] < (s32)fbw - 3) {
                        float sl = anchor_x + ((float)it->st.scissor[0] - anchor_x) * inv_k;
                        float sr = anchor_x + ((float)it->st.scissor[1] + 1.0f - anchor_x) * inv_k;
                        it->st.scissor[0] = (s32)floorf(sl);
                        it->st.scissor[1] = (s32)ceilf(sr) - 1;
                    }
                }
            }
            return;
        }
        /* Fast exact path for isolated single off-screen target arrow (0x00138C88/0x00138C89). */
        if (site == 0x00138C88u || site == 0x00138C89u) {
            float mx0 = 1e9f, mx1 = -1e9f;
            for (u32 q = 0; q < count; q++) {
                if (items[q].st.rt != 0u || items[q].n <= 0) continue;
                for (int k = 0; k < items[q].n; k++) {
                    float vx = items[q].v[k].x;
                    if (vx < mx0) mx0 = vx;
                    if (vx > mx1) mx1 = vx;
                }
            }
            if (mx1 >= mx0 && (mx1 - mx0) < 0.75f * (float)fbw) {
                float mcx = 0.5f * (mx0 + mx1);
                for (u32 q = 0; q < count; q++) {
                    rn_hud_prim_item *it = &items[q];
                    if (it->st.rt != 0u || it->n <= 0) continue;
                    if (it->st.tex_point) it->st.tex_point = 2;
                    for (int k = 0; k < it->n; k++) {
                        it->v[k].x = mcx + (it->v[k].x - mcx) * inv_k;
                        it->v[k].round_uv &= ~3u; /* keep Y rounding & (1u<<28) */
                    }
                    if (it->st.scissor[0] > 2 || it->st.scissor[1] < (s32)fbw - 3) {
                        float sl = mcx + ((float)it->st.scissor[0] - mcx) * inv_k;
                        float sr = mcx + ((float)it->st.scissor[1] + 1.0f - mcx) * inv_k;
                        it->st.scissor[0] = (s32)floorf(sl);
                        it->st.scissor[1] = (s32)ceilf(sr) - 1;
                    }
                }
            }
            return;
        }
        /* BDSP / NPB (0x001431E0): ground box quads and CCIP line endpoints are all
           3D-projected via scaled ViewScreenMatrix — leave completely untouched. */
        if (site == 0x001431E0u)
            return;
        /* UGB / UGBL (0x00142A38), RCL (0x00142F48), GPB / SFFS / FAEB (0x00143E60):
           un-stretch only the local non-line reticle sprite around its midpoint,
           leaving 3D-projected CCIP fall lines (RN_PRIM_LINE) untouched. */
        if (site == 0x00142A38u || site == 0x00142F48u || site == 0x00143E60u) {
            float mx0 = 1e9f, mx1 = -1e9f;
            for (u32 q = 0; q < count; q++) {
                if (items[q].st.rt != 0u || items[q].n <= 0 || items[q].kind == RN_PRIM_LINE)
                    continue;
                for (int k = 0; k < items[q].n; k++) {
                    float vx = items[q].v[k].x;
                    if (vx < mx0) mx0 = vx;
                    if (vx > mx1) mx1 = vx;
                }
            }
            if (mx1 >= mx0 && (mx1 - mx0) < 0.75f * (float)fbw) {
                float mcx = 0.5f * (mx0 + mx1);
                for (u32 q = 0; q < count; q++) {
                    rn_hud_prim_item *it = &items[q];
                    if (it->st.rt != 0u || it->n <= 0 || it->kind == RN_PRIM_LINE)
                        continue;
                    if (it->st.tex_point) it->st.tex_point = 2;
                    for (int k = 0; k < it->n; k++) {
                        it->v[k].x = mcx + (it->v[k].x - mcx) * inv_k;
                        it->v[k].round_uv &= ~3u; /* keep Y rounding & (1u<<28) */
                    }
                    if (it->st.scissor[0] > 2 || it->st.scissor[1] < (s32)fbw - 3) {
                        float sl = mcx + ((float)it->st.scissor[0] - mcx) * inv_k;
                        float sr = mcx + ((float)it->st.scissor[1] + 1.0f - mcx) * inv_k;
                        it->st.scissor[0] = (s32)floorf(sl);
                        it->st.scissor[1] = (s32)ceilf(sr) - 1;
                    }
                }
            }
            return;
        }
        const int is_target_site = (site == 0x00137C10u);
        const float cluster_r = 44.0f;
        u32 i = 0;
        while (i < count) {
            if (items[i].st.rt != 0u || items[i].n <= 0) { i++; continue; }
            float mx0 = 1e9f, my0 = 1e9f, mx1 = -1e9f, my1 = -1e9f;
            float anchor_x = 0.0f, anchor_y = 0.0f;
            u32 j = i;
            while (j < count) {
                if (items[j].st.rt != 0u || items[j].n <= 0) break;
                float px0 = 1e9f, py0 = 1e9f, px1 = -1e9f, py1 = -1e9f;
                for (int k = 0; k < items[j].n; k++) {
                    float vx = items[j].v[k].x, vy = items[j].v[k].y;
                    if (vx < px0) px0 = vx;
                    if (vx > px1) px1 = vx;
                    if (vy < py0) py0 = vy;
                    if (vy > py1) py1 = vy;
                }
                if (j == i) {
                    anchor_x = 0.5f * (px0 + px1);
                    anchor_y = 0.5f * (py0 + py1);
                } else if (is_target_site) {
                    float pcx = 0.5f * (px0 + px1), pcy = 0.5f * (py0 + py1);
                    int concentric = (fabsf(pcx - anchor_x) <= 18.0f && fabsf(pcy - anchor_y) <= 18.0f);
                    int label_glyph = ((px1 - px0) <= 14.5f && (py1 - py0) <= 14.5f
                                       && px0 >= anchor_x - 40.0f && px1 <= anchor_x + 160.0f
                                       && py0 >= anchor_y - 40.0f && py1 <= anchor_y + 60.0f);
                    if (!concentric && !label_glyph)
                        break;
                } else {
                    float pcx = 0.5f * (px0 + px1), pcy = 0.5f * (py0 + py1);
                    float mcx = 0.5f * (mx0 + mx1), mcy = 0.5f * (my0 + my1);
                    if (fabsf(pcx - mcx) > cluster_r || fabsf(pcy - mcy) > cluster_r)
                        break;
                }
                if (px0 < mx0) mx0 = px0;
                if (px1 > mx1) mx1 = px1;
                if (py0 < my0) my0 = py0;
                if (py1 > my1) my1 = py1;
                j++;
            }
            /* Only un-stretch reasonably sized local markers (not full-screen horizon lines). */
            if (mx1 - mx0 < 0.75f * (float)fbw) {
                /* For 0x00137C10 target clusters, pin strictly to the projected box center
                   anchor_x instead of the asymmetric [box + text label] midpoint. */
                float mcx = is_target_site ? anchor_x : (0.5f * (mx0 + mx1));
                for (u32 q = i; q < j; q++) {
                    rn_hud_prim_item *it = &items[q];
                    if (it->st.tex_point) it->st.tex_point = 2;
                    for (int k = 0; k < it->n; k++) {
                        it->v[k].x = mcx + (it->v[k].x - mcx) * inv_k;
                        it->v[k].round_uv &= ~3u; /* keep Y rounding & (1u<<28) */
                    }
                    /* Adjust narrow scissor around marker center if not full-screen. */
                    if (it->st.scissor[0] > 2 || it->st.scissor[1] < (s32)fbw - 3) {
                        float sl = mcx + ((float)it->st.scissor[0] - mcx) * inv_k;
                        float sr = mcx + ((float)it->st.scissor[1] + 1.0f - mcx) * inv_k;
                        it->st.scissor[0] = (s32)floorf(sl);
                        it->st.scissor[1] = (s32)ceilf(sr) - 1;
                    }
                }
            }
            i = j;
        }
        return;
    }

    /* Pure 2D screen-centered Special Weapon reticles (SAAM 0x00142708,
       RCAM/NTRL 0x00143808, ECMP 0x00143B98, TLS 0x00143D00): scale atomically
       around exact screen center so dashed circles/arcs stay intact and match
       the 3D targeting cone regardless of HUD layout mode. */
    if (site == 0x00142708u || site == 0x00143808u
        || site == 0x00143B98u || site == 0x00143D00u) {
        float cx = (float)fbw * 0.5f + 0.5f;
        float cy = (float)fbh * 0.5f;
        for (u32 i = 0; i < count; i++) {
            apply_affine_to_prim(&items[i].st, items[i].v, items[i].n,
                                 cx, cy, cx, cy, ast.inv_k, 1.0f, fbw, fbh);
        }
        return;
    }

    rn_hud_elem_cfg cfg;
    get_elem_cfg_copy(site, &cfg);
    if (!cfg.visible) {
        /* Collapse hidden elements outside clip bounds cleanly. */
        for (u32 i = 0; i < count; i++) {
            for (int k = 0; k < items[i].n; k++) items[i].v[k].x = -10000.0f;
        }
        return;
    }

    float px, py, tx, ty, sx, sy;
    rn_hud_compute_transform(&cfg, ps2_cfg.hud_layout, ps2_cfg.hud_safe_margin,
                             ast.safe_l_norm, ast.safe_r_norm,
                             ast.k_horiz, (float)fbw, (float)fbh,
                             x0, y0, x1, y1,
                             &px, &py, &tx, &ty, &sx, &sy);

    for (u32 i = 0; i < count; i++) {
        apply_affine_to_prim(&items[i].st, items[i].v, items[i].n,
                             px, py, tx, ty, sx, sy, fbw, fbh);
    }
}

static int transform_single_prim(u32 emitter_site, ps2_vk_state *st,
                                 ps2_vk_vertex *v, int n, int is_screen_pass) {
    if (!st || !v || n <= 0 || st->rt != 0u || st->tex_rt != 0u) return 0;
    ps2_aspect_state ast;
    ps2_aspect_gs_current(&ast);
    if (ast.mode == PS2_SCENE_ASPECT_4_3 || ast.k_horiz <= 1.001f) return 0;

    u32 fbw = st->fb_w ? st->fb_w : 640u;
    u32 fbh = st->fb_h ? st->fb_h : 448u;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int k = 0; k < n; k++) {
        if (v[k].x < x0) x0 = v[k].x;
        if (v[k].x > x1) x1 = v[k].x;
        if (v[k].y < y0) y0 = v[k].y;
        if (v[k].y > y1) y1 = v[k].y;
    }
    if (is_fullscreen_solid_fade(st, x0, y0, x1, y1, (float)fbw, (float)fbh))
        return 0;
    /* Leave full-screen screen-pass quads untouched. */
    if (is_screen_pass && x0 <= 2.0f && x1 >= (float)fbw - 2.0f && y0 <= 2.0f && y1 >= (float)fbh - 2.0f)
        return 0;

    /* For individual frontend/overlay UI primitives, center-compress cleanly around
       screen center so adjacent sprites/glyphs stay seamlessly aligned! */
    float inv_k = ast.inv_k;
    float gx = (float)fbw * 0.5f;
    float cx = gx + 0.5f;
    float ox = 0.0f, oy = 0.0f, sc = 1.0f;
    if (ps2_cfg.hud_layout == PS2_HUD_ANCHOR_CUSTOM) {
        rn_hud_elem_cfg cfg;
        get_elem_cfg_copy(emitter_site, &cfg);
        ox = cfg.offset_x * inv_k;
        oy = cfg.offset_y;
        sc = cfg.scale;
    }
    apply_affine_to_prim(st, v, n, cx, (float)fbh * 0.5f,
                         cx + ox, (float)fbh * 0.5f + oy,
                         sc * inv_k, sc, fbw, fbh);
    return 1;
}

int rn_hud_transform_frontend_prim(u32 emitter_site, ps2_vk_state *st,
                                   ps2_vk_vertex *v, int n) {
    return transform_single_prim(emitter_site, st, v, n, 0);
}

int rn_hud_transform_screen_prim(u32 emitter_site, ps2_vk_state *st,
                                 ps2_vk_vertex *v, int n) {
    return transform_single_prim(emitter_site, st, v, n, 1);
}

/* Frame dump snapshot for AGENT_CMD hud dump */
void rn_hud_dump_begin_frame(u32 frame_no) {
    if (frame_no == g_dump_work_frame) return;
    pthread_mutex_lock(&g_hud_lock);
    if (g_dump_work_n > 0) {
        memcpy(g_dump_pub, g_dump_work, (size_t)g_dump_work_n * sizeof(g_dump_pub[0]));
        g_dump_pub_n = g_dump_work_n;
    }
    g_dump_work_n = 0;
    g_dump_work_frame = frame_no;
    pthread_mutex_unlock(&g_hud_lock);
}

void rn_hud_dump_record(u32 site, u32 emitter, u32 flags, u32 prims, int reject,
                        int is_frontend, float x0, float y0, float x1, float y1) {
    pthread_mutex_lock(&g_hud_lock);
    /* Merge identical (site, is_frontend) within the same frame to keep output compact. */
    for (int i = 0; i < g_dump_work_n; i++) {
        rn_hud_dump_entry *e = &g_dump_work[i];
        if (e->site == site && e->is_frontend == is_frontend) {
            if (x0 < e->x0) e->x0 = x0;
            if (y0 < e->y0) e->y0 = y0;
            if (x1 > e->x1) e->x1 = x1;
            if (y1 > e->y1) e->y1 = y1;
            e->prims += prims;
            pthread_mutex_unlock(&g_hud_lock);
            return;
        }
    }
    if (g_dump_work_n < HUD_DUMP_MAX) {
        rn_hud_dump_entry *e = &g_dump_work[g_dump_work_n++];
        e->site = site;
        e->emitter = emitter;
        e->flags = flags;
        e->prims = prims;
        e->reject = reject;
        e->is_world = (flags & RN_G_WORLD) ? 1 : 0;
        e->is_frontend = is_frontend;
        e->x0 = x0; e->y0 = y0; e->x1 = x1; e->y1 = y1;
        int idx = find_idx_site_locked(site);
        if (idx >= 0) {
            snprintf(e->id, sizeof(e->id), "%s", g_elems[idx].id);
            e->anchor = g_elems[idx].anchor;
        } else {
            snprintf(e->id, sizeof(e->id), "auto");
            e->anchor = RN_HUD_ANCHOR_AUTO;
        }
    }
    pthread_mutex_unlock(&g_hud_lock);
}

int rn_hud_dump_copy(rn_hud_dump_entry *out, int max_entries) {
    if (!out || max_entries <= 0) return 0;
    pthread_mutex_lock(&g_hud_lock);
    int n = g_dump_pub_n < max_entries ? g_dump_pub_n : max_entries;
    if (n > 0) memcpy(out, g_dump_pub, (size_t)n * sizeof(out[0]));
    pthread_mutex_unlock(&g_hud_lock);
    return n;
}
