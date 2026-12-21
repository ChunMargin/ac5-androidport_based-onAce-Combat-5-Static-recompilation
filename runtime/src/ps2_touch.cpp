#define IMGUI_DEFINE_MATH_OPERATORS
#include "ps2_touch.h"
#include "ps2_ui.h"
#include "ps2_android.h"

#include "imgui.h"
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef __ANDROID__
#include <sys/stat.h>
#endif

extern "C" void ps2_log(const char *fmt, ...);

namespace {

enum ControlKind {
    CTL_NONE = 0,
    CTL_LSTICK,
    CTL_RSTICK,
    CTL_DPAD,
    CTL_BTN,
    CTL_MENU
};

enum BtnIndex {
    IDX_L2 = 0,
    IDX_L1,
    IDX_R1,
    IDX_R2,
    IDX_SEL,
    IDX_MENU,
    IDX_START,
    IDX_UP,
    IDX_DOWN,
    IDX_LEFT,
    IDX_RIGHT,
    IDX_T,
    IDX_O,
    IDX_X,
    IDX_S,
    IDX_R3,
    kNumButtons
};

struct BtnDef {
    int act;
    int cluster;
    const char *key;
    const char *label;
};

const BtnDef kBtnDefs[kNumButtons] = {
    { PS2_ACT_L2,       PS2_TCLUSTER_L2,        "L2",    "L2" },
    { PS2_ACT_L1,       PS2_TCLUSTER_L1,        "L1",    "L1" },
    { PS2_ACT_R1,       PS2_TCLUSTER_R1,        "R1",    "R1" },
    { PS2_ACT_R2,       PS2_TCLUSTER_R2,        "R2",    "R2" },
    { PS2_ACT_SELECT,   PS2_TCLUSTER_SEL,       "SEL",   "SEL" },
    { -1,               PS2_TCLUSTER_MENU,      "MENU",  "MENU" },
    { PS2_ACT_START,    PS2_TCLUSTER_START,     "START", "START" },
    { PS2_ACT_UP,       PS2_TCLUSTER_DPAD,      "UP",    "^" },
    { PS2_ACT_DOWN,     PS2_TCLUSTER_DPAD,      "DOWN",  "v" },
    { PS2_ACT_LEFT,     PS2_TCLUSTER_DPAD,      "LEFT",  "<" },
    { PS2_ACT_RIGHT,    PS2_TCLUSTER_DPAD,      "RIGHT", ">" },
    { PS2_ACT_TRIANGLE, PS2_TCLUSTER_FACE,      "T",     "△" },
    { PS2_ACT_CIRCLE,   PS2_TCLUSTER_FACE,      "O",     "○" },
    { PS2_ACT_CROSS,    PS2_TCLUSTER_FACE,      "X",     "✕" },
    { PS2_ACT_SQUARE,   PS2_TCLUSTER_FACE,      "S",     "□" },
    { PS2_ACT_R3,       PS2_TCLUSTER_R3,        "R3",    "R3" },
};

const char *const kClusterKeys[PS2_TCLUSTER_COUNT] = {
    "lstick", "rstick", "dpad", "face", "lshoulder", "rshoulder", "system", "", "r3",
    "l1", "l2", "r1", "r2", "sel", "menu", "start"
};

const char *const kClusterNames[PS2_TCLUSTER_COUNT] = {
    "Left Stick", "Right Stick", "D-Pad", "Face Buttons",
    "L1 / L2 Shoulders", "R1 / R2 Shoulders", "System Bar",
    "", "R3 Button", "L1 Button", "L2 Button", "R1 Button", "R2 Button",
    "Select Button", "Menu Button", "Start Button"
};

const char *const kPresetNames[PS2_TPRESET_COUNT] = {
    "Default Flight", "Dogfight Pro", "Claw / Tablet", "Compact Thumbs"
};

bool cluster_available(int cluster_id) {
    return cluster_id >= 0 && cluster_id < PS2_TCLUSTER_COUNT &&
           cluster_id != PS2_TCLUSTER_LSHOULDER &&
           cluster_id != PS2_TCLUSTER_RSHOULDER &&
           cluster_id != PS2_TCLUSTER_SYSTEM &&
           cluster_id != PS2_TCLUSTER_L3;
}

struct ClusterCfg {
    float ox;
    float oy;
    float scale;
    float spread;
    int   visible;
};

struct ResponsiveTouchCfg {
    float scale           = 1.0f;
    float safe_margin_x   = -1.0f; /* -1 = auto from hardware insets & aspect */
    float safe_margin_y   = -1.0f; /* -1 = auto from hardware insets & dpi */
    int   preset          = PS2_TPRESET_DEFAULT;
    int   floating_sticks = 0;
    int   dpad_diagonal   = 1;
    int   snap_grid       = 1;
    ClusterCfg clusters[PS2_TCLUSTER_COUNT];
    unsigned char fill_r = 18,  fill_g = 28,   fill_b = 24;
    unsigned char brd_r  = 150, brd_g  = 232,  brd_b  = 188;
    unsigned char act_r  = 85,  act_g  = 215,  act_b  = 130;
};

void set_shoulder_pair(ResponsiveTouchCfg &cfg, bool left, float center_ox, float oy,
                       float scale, float spread, int visible) {
    float offset = scale * (0.42f * 1.55f + 0.12f * spread);
    auto set = [&](int id, float ox) {
        cfg.clusters[id] = { ox, oy, scale, 1.0f, visible };
    };
    if (left) {
        set(PS2_TCLUSTER_L2, center_ox - offset);
        set(PS2_TCLUSTER_L1, center_ox + offset);
    } else {
        set(PS2_TCLUSTER_R1, center_ox + offset);
        set(PS2_TCLUSTER_R2, center_ox - offset);
    }
}

void set_system_trio(ResponsiveTouchCfg &cfg, float center_ox, float oy,
                     float scale, float spread, int side_buttons_visible) {
    float sel_offset = scale * (0.34f * (1.90f + 1.60f) + 0.26f * spread);
    float start_offset = scale * (0.34f * (1.90f + 1.75f) + 0.26f * spread);
    cfg.clusters[PS2_TCLUSTER_SEL] = {
        center_ox - sel_offset, oy, scale, 1.0f, side_buttons_visible
    };
    cfg.clusters[PS2_TCLUSTER_MENU] = { center_ox, oy, scale, 1.0f, 1 };
    cfg.clusters[PS2_TCLUSTER_START] = {
        center_ox + start_offset, oy, scale, 1.0f, side_buttons_visible
    };
}

bool cluster_has_spread(int cluster_id) {
    return cluster_id == PS2_TCLUSTER_DPAD || cluster_id == PS2_TCLUSTER_FACE;
}

struct ComputedButton {
    float cx, cy;
    float r;
    float aspect; /* 0 = circle, >0 = rounded rect with half-width = r * aspect */
    bool  visible;
};

struct ComputedStick {
    float cx, cy;
    float r;
    bool  visible;
};

struct ComputedClusterBox {
    float cx, cy;
    float min_x, min_y, max_x, max_y;
    float anchor_x, anchor_y;
    float dir_x, dir_y;
};

struct SafeBox {
    float x0, y0, x1, y1;
    float mx, my;
    float u;
    float dpi;
};

struct FingerSlot {
    bool active;
    SDL_FingerID id;
    ControlKind kind;
    int btn_index;
    float x, y;
    float origin_x, origin_y;
};

constexpr int kMaxFingers = 10;

ResponsiveTouchCfg g_cfg;
ComputedButton     g_computed_btns[kNumButtons];
ComputedStick      g_computed_lstick;
ComputedStick      g_computed_rstick;
ComputedClusterBox g_computed_boxes[PS2_TCLUSTER_COUNT];
SafeBox            g_safe_box;
float              g_fps_x = 0.0f, g_fps_y = 0.0f, g_fps_pivot = 0.5f;

bool  g_enabled = false;
bool  g_auto_hidden = false;
float g_opacity = 0.55f;
int   g_reload_count = 0;
bool  g_dirty = false;
Uint64 g_dirty_since_ms = 0;

FingerSlot g_fingers[kMaxFingers];
float g_lstick_x = 0.0f, g_lstick_y = 0.0f;
float g_rstick_x = 0.0f, g_rstick_y = 0.0f;
bool  g_lstick_held = false, g_rstick_held = false;
float g_lstick_draw_ox = 0.0f, g_lstick_draw_oy = 0.0f;
float g_rstick_draw_ox = 0.0f, g_rstick_draw_oy = 0.0f;
bool  g_btn_held[kNumButtons];

/* Editor state */
bool   g_editor_active = false;
bool   g_editor_collapsed = false;
int    g_editor_selected = PS2_TCLUSTER_LSTICK;
bool   g_editor_dragging = false;
bool   g_editor_drag_mouse = false;
SDL_FingerID g_editor_drag_fid = 0;
float  g_editor_drag_dx = 0.0f;
float  g_editor_drag_dy = 0.0f;
ImVec2 g_inspector_min(0.0f, 0.0f);
ImVec2 g_inspector_max(0.0f, 0.0f);
bool   g_inspector_valid = false;

ResponsiveTouchCfg g_editor_backup_cfg;
float  g_editor_backup_opacity = 0.55f;
bool   g_editor_backup_enabled = true;

void apply_preset_to_cfg(ResponsiveTouchCfg &cfg, int preset_id) {
    int p = std::clamp(preset_id, 0, (int)PS2_TPRESET_COUNT - 1);
    cfg.preset = p;
    /* Base defaults (Default Flight) */
    cfg.clusters[PS2_TCLUSTER_LSTICK]    = { 2.25f,  1.90f, 1.00f, 1.00f, 1 };
    cfg.clusters[PS2_TCLUSTER_RSTICK]    = { 3.70f,  1.55f, 1.00f, 1.00f, 1 };
    cfg.clusters[PS2_TCLUSTER_DPAD]      = { 1.95f, -1.15f, 1.00f, 1.00f, 1 };
    cfg.clusters[PS2_TCLUSTER_FACE]      = { 2.15f, -0.35f, 1.00f, 1.00f, 1 };
    set_shoulder_pair(cfg, true,  1.45f, 0.48f, 1.00f, 1.00f, 1);
    set_shoulder_pair(cfg, false, 1.45f, 0.48f, 1.00f, 1.00f, 1);
    set_system_trio(cfg, 0.00f, 0.42f, 1.00f, 1.00f, 1);
    cfg.clusters[PS2_TCLUSTER_R3]        = { 5.75f,  0.72f, 1.00f, 1.00f, 1 };

    if (p == PS2_TPRESET_DOGFIGHT) {
        /* Larger L1/R1 throttle & airbrake + wider face buttons for rapid missile swaps */
        cfg.clusters[PS2_TCLUSTER_LSTICK]    = { 2.30f,  1.90f, 1.08f, 1.00f, 1 };
        cfg.clusters[PS2_TCLUSTER_RSTICK]    = { 4.30f,  1.35f, 0.94f, 1.00f, 1 };
        cfg.clusters[PS2_TCLUSTER_DPAD]      = { 1.85f, -1.25f, 0.95f, 0.95f, 1 };
        cfg.clusters[PS2_TCLUSTER_FACE]      = { 2.10f, -0.75f, 1.10f, 1.04f, 1 };
        set_shoulder_pair(cfg, true,  1.60f, 0.54f, 1.16f, 1.05f, 1);
        set_shoulder_pair(cfg, false, 1.60f, 0.54f, 1.16f, 1.05f, 1);
        set_system_trio(cfg, 0.00f, 0.40f, 0.92f, 1.00f, 1);
        cfg.clusters[PS2_TCLUSTER_R3]        = { 6.20f,  0.72f, 1.00f, 1.00f, 1 };
    } else if (p == PS2_TPRESET_CLAW) {
        /* Shoulders brought slightly inward/downward for 4-finger claw tablet grip */
        cfg.clusters[PS2_TCLUSTER_LSTICK]    = { 2.40f,  2.05f, 1.02f, 1.00f, 1 };
        cfg.clusters[PS2_TCLUSTER_RSTICK]    = { 4.20f,  1.45f, 0.96f, 1.00f, 1 };
        cfg.clusters[PS2_TCLUSTER_DPAD]      = { 1.80f, -1.15f, 0.92f, 0.95f, 1 };
        cfg.clusters[PS2_TCLUSTER_FACE]      = { 2.05f, -0.65f, 1.04f, 1.02f, 1 };
        set_shoulder_pair(cfg, true,  2.00f, 0.80f, 1.12f, 1.10f, 1);
        set_shoulder_pair(cfg, false, 2.00f, 0.80f, 1.12f, 1.10f, 1);
        set_system_trio(cfg, 0.00f, 0.40f, 0.90f, 1.00f, 1);
        cfg.clusters[PS2_TCLUSTER_R3]        = { 6.10f,  0.72f, 0.98f, 1.00f, 1 };
    } else if (p == PS2_TPRESET_COMPACT) {
        /* Tighter edge hugging for maximum unobstructed center HUD/cockpit visibility */
        cfg.clusters[PS2_TCLUSTER_LSTICK]    = { 1.95f,  1.75f, 0.88f, 1.00f, 1 };
        cfg.clusters[PS2_TCLUSTER_RSTICK]    = { 3.15f,  1.35f, 0.86f, 1.00f, 1 };
        cfg.clusters[PS2_TCLUSTER_DPAD]      = { 1.65f, -1.05f, 0.86f, 0.92f, 1 };
        cfg.clusters[PS2_TCLUSTER_FACE]      = { 1.85f, -0.30f, 0.90f, 0.94f, 1 };
        set_shoulder_pair(cfg, true,  1.25f, 0.42f, 0.88f, 0.95f, 1);
        set_shoulder_pair(cfg, false, 1.25f, 0.42f, 0.88f, 0.95f, 1);
        set_system_trio(cfg, 0.00f, 0.38f, 0.86f, 0.92f, 1);
        cfg.clusters[PS2_TCLUSTER_R3]        = { 4.95f,  0.65f, 0.90f, 1.00f, 1 };
    }
}

void init_default_cfg(ResponsiveTouchCfg &cfg) {
    cfg = ResponsiveTouchCfg();
    apply_preset_to_cfg(cfg, PS2_TPRESET_DEFAULT);
}

void mark_dirty() {
    g_dirty = true;
    g_dirty_since_ms = SDL_GetTicks();
}

void get_active_viewport(ps2_ui_viewport *vp) {
    ps2_ui_get_viewport(vp);
    if (vp->w < 16.0f || vp->h < 16.0f) {
        if (ImGui::GetCurrentContext()) {
            ImVec2 ds = ImGui::GetIO().DisplaySize;
            vp->x = 0.0f;
            vp->y = 0.0f;
            vp->w = ds.x > 1.0f ? ds.x : 1280.0f;
            vp->h = ds.y > 1.0f ? ds.y : 720.0f;
        } else {
            vp->x = 0.0f;
            vp->y = 0.0f;
            vp->w = 1280.0f;
            vp->h = 720.0f;
        }
        vp->dpi = std::clamp(vp->h / 800.0f, 1.0f, 3.0f);
        vp->dp_w = vp->w / vp->dpi;
        vp->dp_h = vp->h / vp->dpi;
        vp->safe_l = vp->safe_t = vp->safe_r = vp->safe_b = 0.0f;
        vp->breakpoint = (vp->dp_h < 500.0f)
            ? PS2_UI_BP_COMPACT_LANDSCAPE : PS2_UI_BP_TABLET;
        vp->simulated = 0;
        vp->label[0] = 0;
    }
}

void compute_layout(const ps2_ui_viewport &vp) {
    const float w = vp.w;
    const float h = vp.h;
    const float x0 = vp.x;
    const float y0 = vp.y;
    const float dpi = vp.dpi > 0.2f ? vp.dpi : 1.0f;
    const float aspect = w / std::max(1.0f, h);

    float u_dp = 46.0f * dpi;
    float u_cap_h = h * 0.112f;
    float u_cap_w = w * 0.088f;
    float u = std::clamp(std::min(u_dp, std::min(u_cap_h, u_cap_w)),
                         24.0f * dpi, 56.0f * dpi) * g_cfg.scale;

    float min_sx = std::max(10.0f * dpi, w * 0.012f);
    float min_st = std::max(8.0f * dpi,  h * 0.012f);
    float min_sb = std::max(10.0f * dpi, h * 0.016f);
    float sl = (g_cfg.safe_margin_x >= 0.0f) ? (g_cfg.safe_margin_x * dpi)
        : std::max(min_sx, vp.safe_l > 0.0f ? vp.safe_l : (aspect > 1.90f ? std::max(28.0f * dpi, w * 0.032f) : 0.0f));
    float sr = (g_cfg.safe_margin_x >= 0.0f) ? (g_cfg.safe_margin_x * dpi)
        : std::max(min_sx, vp.safe_r > 0.0f ? vp.safe_r : (aspect > 1.90f ? std::max(28.0f * dpi, w * 0.032f) : 0.0f));
    float st = (g_cfg.safe_margin_y >= 0.0f) ? (g_cfg.safe_margin_y * dpi)
        : std::max(min_st, vp.safe_t);
    float sb = (g_cfg.safe_margin_y >= 0.0f) ? (g_cfg.safe_margin_y * dpi)
        : std::max(min_sb, vp.safe_b);

    float sx0 = x0 + sl;
    float sy0 = y0 + st;
    float sx1 = x0 + w - sr;
    float sy1 = y0 + h - sb;
    if (sx1 - sx0 < 120.0f * dpi) { sx0 = x0 + 8.0f; sx1 = x0 + w - 8.0f; }
    if (sy1 - sy0 < 120.0f * dpi) { sy0 = y0 + 8.0f; sy1 = y0 + h - 8.0f; }
    float sw = sx1 - sx0;
    float sh = sy1 - sy0;
    float smx = (sx0 + sx1) * 0.5f;
    float smy = (sy0 + sy1) * 0.5f;

    g_safe_box = { sx0, sy0, sx1, sy1, smx, smy, u, dpi };

    /* Helper: clamp cluster box cleanly inside safe bounds */
    auto clamp_center = [&](float &cx, float &cy, float hw, float hh) {
        if (hw * 2.0f >= sw) cx = smx;
        else cx = std::clamp(cx, sx0 + hw, sx1 - hw);
        if (hh * 2.0f >= sh) cy = smy;
        else cy = std::clamp(cy, sy0 + hh, sy1 - hh);
    };

    auto compute_rect_button = [&](int button_id, int cluster_id, float anchor_x, float anchor_y,
                                   float dir_x, float radius_scale, float aspect) {
        const ClusterCfg &cfg = g_cfg.clusters[cluster_id];
        float radius = radius_scale * u * cfg.scale;
        float cx = anchor_x + dir_x * cfg.ox * u;
        float cy = anchor_y + cfg.oy * u;
        float hw = radius * aspect;
        clamp_center(cx, cy, hw, radius);
        g_computed_btns[button_id] = { cx, cy, radius, aspect, cfg.visible != 0 };
        g_computed_boxes[cluster_id] = {
            cx, cy, cx - hw, cy - radius, cx + hw, cy + radius,
            anchor_x, anchor_y, dir_x, 1.0f
        };
    };

    /* Each shoulder and system button has its own editable touch cluster. */
    compute_rect_button(IDX_L1, PS2_TCLUSTER_L1, sx0, sy0, 1.0f, 0.42f, 1.55f);
    compute_rect_button(IDX_L2, PS2_TCLUSTER_L2, sx0, sy0, 1.0f, 0.42f, 1.55f);
    compute_rect_button(IDX_R1, PS2_TCLUSTER_R1, sx1, sy0, -1.0f, 0.42f, 1.55f);
    compute_rect_button(IDX_R2, PS2_TCLUSTER_R2, sx1, sy0, -1.0f, 0.42f, 1.55f);
    compute_rect_button(IDX_SEL, PS2_TCLUSTER_SEL, smx, sy0, 1.0f, 0.34f, 1.60f);
    compute_rect_button(IDX_MENU, PS2_TCLUSTER_MENU, smx, sy0, 1.0f, 0.34f, 1.90f);
    compute_rect_button(IDX_START, PS2_TCLUSTER_START, smx, sy0, 1.0f, 0.34f, 1.75f);

    float l1_r = g_computed_btns[IDX_L1].cx
               + g_computed_btns[IDX_L1].r * g_computed_btns[IDX_L1].aspect;
    float sel_left = g_computed_btns[IDX_SEL].cx
                   - g_computed_btns[IDX_SEL].r * g_computed_btns[IDX_SEL].aspect;
    float fps_gap = sel_left - l1_r;
    if (g_computed_btns[IDX_SEL].visible && fps_gap >= 110.0f * dpi) {
        g_fps_x = (l1_r + sel_left) * 0.5f;
        g_fps_y = g_computed_btns[IDX_MENU].cy - g_computed_btns[IDX_MENU].r;
    } else {
        g_fps_x = g_computed_btns[IDX_MENU].cx;
        g_fps_y = g_computed_btns[IDX_MENU].cy + g_computed_btns[IDX_MENU].r + 6.0f * dpi;
    }
    g_fps_pivot = 0.5f;

    /* 3. Lower Left & Right Analog Sticks */
    {
        const ClusterCfg &lsc = g_cfg.clusters[PS2_TCLUSTER_LSTICK];
        const ClusterCfg &rsc = g_cfg.clusters[PS2_TCLUSTER_RSTICK];
        float ls_r = 1.52f * u * lsc.scale;
        float rs_r = 1.12f * u * rsc.scale;

        float ls_x = sx0 + lsc.ox * u;
        float ls_y = sy1 - lsc.oy * u;

        float rs_x = sx1 - rsc.ox * u;
        float rs_y = sy1 - rsc.oy * u;

        clamp_center(ls_x, ls_y, ls_r, ls_r);
        clamp_center(rs_x, rs_y, rs_r, rs_r);

        g_computed_lstick = { ls_x, ls_y, ls_r, lsc.visible != 0 };
        g_computed_rstick = { rs_x, rs_y, rs_r, rsc.visible != 0 };
        g_computed_boxes[PS2_TCLUSTER_LSTICK] = {
            ls_x, ls_y, ls_x - ls_r, ls_y - ls_r, ls_x + ls_r, ls_y + ls_r, sx0, sy1, 1.0f, -1.0f
        };
        g_computed_boxes[PS2_TCLUSTER_RSTICK] = {
            rs_x, rs_y, rs_x - rs_r, rs_y - rs_r, rs_x + rs_r, rs_y + rs_r, sx1, sy1, -1.0f, -1.0f
        };
    }

    /* 4. Mid-Left Isotropic D-Pad */
    {
        const ClusterCfg &dc = g_cfg.clusters[PS2_TCLUSTER_DPAD];
        float dp_r    = 0.42f * u * dc.scale;
        float dp_step = 0.96f * u * dc.scale * dc.spread;
        float ext     = dp_step + dp_r;
        float dp_cx   = sx0 + dc.ox * u;
        float dp_cy   = smy + dc.oy * u;

        bool dpad_drag = (g_editor_dragging && g_editor_selected == PS2_TCLUSTER_DPAD);
        if (!dpad_drag && std::fabs(dc.oy - (-1.15f)) < 0.05f) {
            float l_top = std::max(g_computed_boxes[PS2_TCLUSTER_L1].max_y,
                                   g_computed_boxes[PS2_TCLUSTER_L2].max_y);
            float s_bot = g_computed_lstick.cy - g_computed_lstick.r;
            float dp_min_cy = l_top + ext + 0.25f * u;
            float dp_max_cy = s_bot - ext - 0.22f * u;
            if (dp_max_cy < dp_min_cy) {
                float avail_v = std::max(40.0f * dpi, s_bot - l_top - 0.36f * u);
                float k = std::clamp(avail_v / (2.0f * ext), 0.55f, 1.0f);
                dp_r *= k;
                dp_step *= k;
                ext = dp_step + dp_r;
                dp_min_cy = l_top + ext + 0.18f * u;
                dp_max_cy = s_bot - ext - 0.18f * u;
            }
            float target = y0 + h * 0.39f + dc.oy * u;
            dp_cy = (dp_min_cy <= dp_max_cy)
                ? std::clamp(target, dp_min_cy, dp_max_cy)
                : (dp_min_cy + dp_max_cy) * 0.5f;
        }
        clamp_center(dp_cx, dp_cy, ext, ext);
        bool vis = (dc.visible != 0);
        g_computed_btns[IDX_UP]    = { dp_cx,           dp_cy - dp_step, dp_r, 0.0f, vis };
        g_computed_btns[IDX_DOWN]  = { dp_cx,           dp_cy + dp_step, dp_r, 0.0f, vis };
        g_computed_btns[IDX_LEFT]  = { dp_cx - dp_step, dp_cy,           dp_r, 0.0f, vis };
        g_computed_btns[IDX_RIGHT] = { dp_cx + dp_step, dp_cy,           dp_r, 0.0f, vis };
        g_computed_boxes[PS2_TCLUSTER_DPAD] = {
            dp_cx, dp_cy, dp_cx - ext, dp_cy - ext, dp_cx + ext, dp_cy + ext, sx0, smy, 1.0f, 1.0f
        };
    }

    /* 5. Mid/Lower-Right Isotropic Face Diamond */
    {
        const ClusterCfg &fc = g_cfg.clusters[PS2_TCLUSTER_FACE];
        float f_r    = 0.52f * u * fc.scale;
        float f_step = 1.12f * u * fc.scale * fc.spread;
        float ext    = f_step + f_r;
        float f_cx   = sx1 - fc.ox * u;
        float f_cy   = smy + fc.oy * u;

        bool face_drag = (g_editor_dragging && g_editor_selected == PS2_TCLUSTER_FACE);
        if (!face_drag && std::fabs(fc.oy - (-0.35f)) < 0.05f) {
            float r_top = std::max(g_computed_boxes[PS2_TCLUSTER_R1].max_y,
                                   g_computed_boxes[PS2_TCLUSTER_R2].max_y);
            float rs_y  = g_computed_rstick.cy;
            float rs_r  = g_computed_rstick.r;
            float f_min_cy = r_top + ext + 0.25f * u;
            float f_max_cy = (rs_y - rs_r * 0.45f - 0.10f * u) - ext;
            if (f_max_cy < f_min_cy) f_max_cy = f_min_cy;
            float target = y0 + h * 0.48f + fc.oy * u;
            f_cy = std::clamp(target, f_min_cy, f_max_cy);
        }
        clamp_center(f_cx, f_cy, ext, ext);
        bool vis = (fc.visible != 0);
        g_computed_btns[IDX_T] = { f_cx,          f_cy - f_step, f_r, 0.0f, vis };
        g_computed_btns[IDX_O] = { f_cx + f_step, f_cy,          f_r, 0.0f, vis };
        g_computed_btns[IDX_X] = { f_cx,          f_cy + f_step, f_r, 0.0f, vis };
        g_computed_btns[IDX_S] = { f_cx - f_step, f_cy,          f_r, 0.0f, vis };
        g_computed_boxes[PS2_TCLUSTER_FACE] = {
            f_cx, f_cy, f_cx - ext, f_cy - ext, f_cx + ext, f_cy + ext, sx1, smy, -1.0f, 1.0f
        };
    }

    /* 6. R3 Stick-Click Button near the right analog stick */
    {
        const ClusterCfg &r3c = g_cfg.clusters[PS2_TCLUSTER_R3];
        float r = 0.44f * u * r3c.scale;
        float cx = sx1 - r3c.ox * u;
        float cy = sy1 - r3c.oy * u;
        clamp_center(cx, cy, r, r);
        g_computed_btns[IDX_R3] = { cx, cy, r, 0.0f, r3c.visible != 0 };
        g_computed_boxes[PS2_TCLUSTER_R3] = {
            cx, cy, cx - r, cy - r, cx + r, cy + r, sx1, sy1, -1.0f, -1.0f
        };
    }
}

void ensure_layout_ready(ps2_ui_viewport *out_vp = nullptr) {
    ps2_ui_viewport vp;
    get_active_viewport(&vp);
    compute_layout(vp);
    if (out_vp) *out_vp = vp;
}

#ifdef __ANDROID__
struct FileStamp {
    time_t sec = 0;
    long nsec = 0;
    off_t size = -1;
};

FileStamp g_layout_stamp;
Uint64 g_last_poll_ms = 0;

void touch_layout_path(char *out, size_t cap) {
    std::snprintf(out, cap, "%s/touch_layout.ini", ps2_android_external_dir());
}

char *trim_inplace(char *s) {
    while (*s && std::isspace((unsigned char)*s)) s++;
    size_t n = std::strlen(s);
    while (n > 0 && std::isspace((unsigned char)s[n - 1])) s[--n] = 0;
    return s;
}

bool parse_hex_rgb(const char *val, unsigned char *r, unsigned char *g, unsigned char *b) {
    if (!val) return false;
    while (*val && std::isspace((unsigned char)*val)) val++;
    if (*val == '#') val++;
    if (std::strlen(val) < 6) return false;
    char buf[7];
    std::memcpy(buf, val, 6);
    buf[6] = 0;
    char *end = nullptr;
    unsigned long v = std::strtoul(buf, &end, 16);
    if (!end || end == buf) return false;
    *r = (unsigned char)((v >> 16) & 0xFF);
    *g = (unsigned char)((v >> 8) & 0xFF);
    *b = (unsigned char)(v & 0xFF);
    return true;
}

bool stamp_changed(const char *path, FileStamp *prev) {
    struct stat st;
    if (stat(path, &st) != 0) return false;
    long nsec = 0;
#ifdef st_mtime
    nsec = st.st_mtim.tv_nsec;
#endif
    if (st.st_mtime != prev->sec || nsec != prev->nsec || st.st_size != prev->size) {
        prev->sec = st.st_mtime;
        prev->nsec = nsec;
        prev->size = st.st_size;
        return true;
    }
    return false;
}

bool write_layout_file(const char *path) {
    FILE *f = std::fopen(path, "w");
    if (!f) return false;
    std::fprintf(f,
        "# AC5 Android Port - Responsive Edge-Anchored Touch Layout (v4)\n"
        "# Automatically adapts across phones, foldables, and tablets using isotropic u units.\n\n"
        "format = responsive_v4\n"
        "enabled = %d\n"
        "opacity = %.3f\n"
        "scale = %.3f\n"
        "preset = %d\n"
        "floating_sticks = %d\n"
        "dpad_diagonal = %d\n"
        "snap_grid = %d\n\n"
        "safe_margin_x = %.1f   ; -1 = auto safe margin from cutout/aspect\n"
        "safe_margin_y = %.1f   ; -1 = auto safe margin from cutout/density\n\n"
        "; Per-cluster: ox oy scale spread visible\n",
        g_enabled ? 1 : 0, (double)g_opacity, (double)g_cfg.scale,
        g_cfg.preset, g_cfg.floating_sticks, g_cfg.dpad_diagonal, g_cfg.snap_grid,
        (double)g_cfg.safe_margin_x, (double)g_cfg.safe_margin_y);

    for (int i = 0; i < PS2_TCLUSTER_COUNT; i++) {
        if (!cluster_available(i)) continue;
        const ClusterCfg &c = g_cfg.clusters[i];
        std::fprintf(f, "%-13s = %.3f %.3f %.3f %.3f %d\n",
                     kClusterKeys[i], (double)c.ox, (double)c.oy,
                     (double)c.scale, (double)c.spread, c.visible ? 1 : 0);
    }

    std::fprintf(f,
        "\ncol_fill   = #%02X%02X%02X\n"
        "col_border = #%02X%02X%02X\n"
        "col_active = #%02X%02X%02X\n",
        g_cfg.fill_r, g_cfg.fill_g, g_cfg.fill_b,
        g_cfg.brd_r,  g_cfg.brd_g,  g_cfg.brd_b,
        g_cfg.act_r,  g_cfg.act_g,  g_cfg.act_b);
    std::fclose(f);
    return true;
}

bool load_layout_file(const char *path, int *format_ver_out = nullptr) {
    FILE *f = std::fopen(path, "r");
    if (!f) return false;

    int fmt_ver = 1;
    ResponsiveTouchCfg next;
    init_default_cfg(next);
    bool next_enabled = g_enabled;
    float next_opacity = g_opacity;
    ClusterCfg legacy_lshoulder = { 1.45f, 0.48f, 1.0f, 1.0f, 1 };
    ClusterCfg legacy_rshoulder = legacy_lshoulder;
    ClusterCfg legacy_system = { 0.0f, 0.42f, 1.0f, 1.0f, 1 };
    bool has_legacy_lshoulder = false;
    bool has_legacy_rshoulder = false;
    bool has_legacy_system = false;

    auto parse_cluster_cfg = [](ClusterCfg &cfg, const char *value) {
        float ox = cfg.ox, oy = cfg.oy, scale = cfg.scale, spread = cfg.spread;
        int visible = cfg.visible;
        int n = std::sscanf(value, "%f %f %f %f %d", &ox, &oy, &scale, &spread, &visible);
        if (n < 2) return;
        cfg.ox = std::clamp(ox, -18.0f, 18.0f);
        cfg.oy = std::clamp(oy, -12.0f, 14.0f);
        if (n >= 3) cfg.scale = std::clamp(scale, 0.55f, 1.65f);
        if (n >= 4) cfg.spread = std::clamp(spread, 0.70f, 1.45f);
        if (n >= 5) cfg.visible = visible ? 1 : 0;
    };

    char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        char *comment = std::strchr(line, ';');
        if (comment) *comment = 0;
        char *p = trim_inplace(line);
        if (!*p || *p == '#' || *p == '[') continue;
        char *eq = std::strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = trim_inplace(p);
        char *val = trim_inplace(eq + 1);
        for (char *s = val; *s; s++) {
            if (*s == '#' && s > val && std::isspace((unsigned char)s[-1])) {
                *s = 0;
                val = trim_inplace(val);
                break;
            }
        }

        if (std::strcmp(key, "format") == 0) {
            if (std::strcmp(val, "responsive_v4") == 0) fmt_ver = 4;
            else if (std::strcmp(val, "responsive_v3") == 0) fmt_ver = 3;
            else if (std::strcmp(val, "responsive_v2") == 0) fmt_ver = 2;
        } else if (std::strcmp(key, "enabled") == 0) {
            next_enabled = (std::atoi(val) != 0);
        } else if (std::strcmp(key, "opacity") == 0) {
            next_opacity = std::clamp(std::strtof(val, nullptr), 0.15f, 0.95f);
        } else if (std::strcmp(key, "scale") == 0) {
            next.scale = std::clamp(std::strtof(val, nullptr), 0.65f, 1.45f);
        } else if (std::strcmp(key, "preset") == 0) {
            next.preset = std::clamp(std::atoi(val), 0, (int)PS2_TPRESET_COUNT - 1);
        } else if (std::strcmp(key, "floating_sticks") == 0) {
            next.floating_sticks = (std::atoi(val) != 0) ? 1 : 0;
        } else if (std::strcmp(key, "dpad_diagonal") == 0) {
            next.dpad_diagonal = (std::atoi(val) != 0) ? 1 : 0;
        } else if (std::strcmp(key, "snap_grid") == 0) {
            next.snap_grid = (std::atoi(val) != 0) ? 1 : 0;
        } else if (std::strcmp(key, "safe_margin_x") == 0) {
            next.safe_margin_x = std::clamp(std::strtof(val, nullptr), -1.0f, 80.0f);
        } else if (std::strcmp(key, "safe_margin_y") == 0) {
            next.safe_margin_y = std::clamp(std::strtof(val, nullptr), -1.0f, 80.0f);
        } else if (std::strcmp(key, "top_bar_y") == 0) {
            float ty = std::clamp(std::strtof(val, nullptr), -1.0f, 3.0f);
            float oy = std::clamp(0.42f + ty * 0.25f, 0.25f, 6.0f);
            next.clusters[PS2_TCLUSTER_L1].oy = oy + 0.06f;
            next.clusters[PS2_TCLUSTER_L2].oy = oy + 0.06f;
            next.clusters[PS2_TCLUSTER_R1].oy = oy + 0.06f;
            next.clusters[PS2_TCLUSTER_R2].oy = oy + 0.06f;
            next.clusters[PS2_TCLUSTER_SEL].oy = oy;
            next.clusters[PS2_TCLUSTER_MENU].oy = oy;
            next.clusters[PS2_TCLUSTER_START].oy = oy;
        } else if (std::strcmp(key, "dpad_offset") == 0) {
            float a, b;
            if (std::sscanf(val, "%f %f", &a, &b) == 2) {
                next.clusters[PS2_TCLUSTER_DPAD].ox = std::clamp(a, 0.4f, 18.0f);
                next.clusters[PS2_TCLUSTER_DPAD].oy = std::clamp(b, -8.0f, 8.0f);
            }
        } else if (std::strcmp(key, "face_offset") == 0) {
            float a, b;
            if (std::sscanf(val, "%f %f", &a, &b) == 2) {
                next.clusters[PS2_TCLUSTER_FACE].ox = std::clamp(a, 0.4f, 18.0f);
                next.clusters[PS2_TCLUSTER_FACE].oy = std::clamp(b, -8.0f, 8.0f);
            }
        } else if (std::strcmp(key, "lstick_offset") == 0) {
            float a, b;
            if (std::sscanf(val, "%f %f", &a, &b) == 2) {
                next.clusters[PS2_TCLUSTER_LSTICK].ox = std::clamp(a, 0.6f, 18.0f);
                next.clusters[PS2_TCLUSTER_LSTICK].oy = std::clamp(b, 0.6f, 14.0f);
            }
        } else if (std::strcmp(key, "rstick_offset") == 0) {
            float a, b;
            if (std::sscanf(val, "%f %f", &a, &b) == 2) {
                next.clusters[PS2_TCLUSTER_RSTICK].ox = std::clamp(a, 0.6f, 18.0f);
                next.clusters[PS2_TCLUSTER_RSTICK].oy = std::clamp(b, 0.6f, 14.0f);
            }
        } else if (std::strcmp(key, "col_fill") == 0) {
            parse_hex_rgb(val, &next.fill_r, &next.fill_g, &next.fill_b);
        } else if (std::strcmp(key, "col_border") == 0) {
            parse_hex_rgb(val, &next.brd_r, &next.brd_g, &next.brd_b);
        } else if (std::strcmp(key, "col_active") == 0) {
            parse_hex_rgb(val, &next.act_r, &next.act_g, &next.act_b);
        } else if (std::strcmp(key, "lshoulder") == 0) {
            parse_cluster_cfg(legacy_lshoulder, val);
            has_legacy_lshoulder = true;
        } else if (std::strcmp(key, "rshoulder") == 0) {
            parse_cluster_cfg(legacy_rshoulder, val);
            has_legacy_rshoulder = true;
        } else if (std::strcmp(key, "system") == 0) {
            parse_cluster_cfg(legacy_system, val);
            has_legacy_system = true;
        } else {
            for (int ci = 0; ci < PS2_TCLUSTER_COUNT; ci++) {
                if (!cluster_available(ci)) continue;
                if (std::strcmp(key, kClusterKeys[ci]) == 0) {
                    parse_cluster_cfg(next.clusters[ci], val);
                    break;
                }
            }
        }
    }
    std::fclose(f);
    if (fmt_ver >= 2) {
        if (fmt_ver < 4) {
            if (has_legacy_lshoulder) {
                set_shoulder_pair(next, true, legacy_lshoulder.ox, legacy_lshoulder.oy,
                                  legacy_lshoulder.scale, legacy_lshoulder.spread,
                                  legacy_lshoulder.visible);
            }
            if (has_legacy_rshoulder) {
                set_shoulder_pair(next, false, legacy_rshoulder.ox, legacy_rshoulder.oy,
                                  legacy_rshoulder.scale, legacy_rshoulder.spread,
                                  legacy_rshoulder.visible);
            }
            if (has_legacy_system) {
                set_system_trio(next, legacy_system.ox, legacy_system.oy,
                                legacy_system.scale, legacy_system.spread,
                                legacy_system.visible);
            }
        }
        g_cfg = next;
        g_enabled = next_enabled;
        g_opacity = next_opacity;
    }
    if (format_ver_out) *format_ver_out = fmt_ver;
    return true;
}
#endif

void get_host_display_size(float *w, float *h) {
    if (ImGui::GetCurrentContext()) {
        ImVec2 ds = ImGui::GetIO().DisplaySize;
        if (ds.x > 1.0f && ds.y > 1.0f) {
            *w = ds.x;
            *h = ds.y;
            return;
        }
    }
    *w = 1280.0f;
    *h = 720.0f;
}

void clear_all_touches(void) {
    std::memset(g_fingers, 0, sizeof(g_fingers));
    std::memset(g_btn_held, 0, sizeof(g_btn_held));
    g_lstick_x = g_lstick_y = 0.0f;
    g_rstick_x = g_rstick_y = 0.0f;
    g_lstick_held = g_rstick_held = false;
    g_lstick_draw_ox = g_lstick_draw_oy = 0.0f;
    g_rstick_draw_ox = g_rstick_draw_oy = 0.0f;
}

void recompute_state(void) {
    ensure_layout_ready();
    std::memset(g_btn_held, 0, sizeof(g_btn_held));
    g_lstick_x = g_lstick_y = 0.0f;
    g_rstick_x = g_rstick_y = 0.0f;
    g_lstick_held = g_rstick_held = false;
    g_lstick_draw_ox = g_computed_lstick.cx;
    g_lstick_draw_oy = g_computed_lstick.cy;
    g_rstick_draw_ox = g_computed_rstick.cx;
    g_rstick_draw_oy = g_computed_rstick.cy;

    for (int i = 0; i < kMaxFingers; i++) {
        const FingerSlot &f = g_fingers[i];
        if (!f.active) continue;
        if (f.kind == CTL_BTN && f.btn_index >= 0 && f.btn_index < kNumButtons) {
            if (g_computed_btns[f.btn_index].visible) {
                g_btn_held[f.btn_index] = true;
            }
        } else if (f.kind == CTL_DPAD) {
            const ComputedClusterBox &db = g_computed_boxes[PS2_TCLUSTER_DPAD];
            float dx = f.x - db.cx;
            float dy = f.y - db.cy;
            float dist = std::sqrt(dx * dx + dy * dy);
            float step = std::max(8.0f, std::fabs(g_computed_btns[IDX_RIGHT].cx - db.cx));
            if (dist > step * 0.22f) {
                if (g_cfg.dpad_diagonal) {
                    float thr = dist * 0.38f;
                    if (dx < -thr) g_btn_held[IDX_LEFT] = true;
                    if (dx >  thr) g_btn_held[IDX_RIGHT] = true;
                    if (dy < -thr) g_btn_held[IDX_UP] = true;
                    if (dy >  thr) g_btn_held[IDX_DOWN] = true;
                } else {
                    if (std::fabs(dx) > std::fabs(dy)) {
                        g_btn_held[dx < 0.0f ? IDX_LEFT : IDX_RIGHT] = true;
                    } else {
                        g_btn_held[dy < 0.0f ? IDX_UP : IDX_DOWN] = true;
                    }
                }
            }
        } else if (f.kind == CTL_LSTICK || f.kind == CTL_RSTICK) {
            const ComputedStick &sz = (f.kind == CTL_LSTICK) ? g_computed_lstick : g_computed_rstick;
            float ox = g_cfg.floating_sticks ? f.origin_x : sz.cx;
            float oy = g_cfg.floating_sticks ? f.origin_y : sz.cy;
            float dx = f.x - ox, dy = f.y - oy;
            float dist = std::sqrt(dx * dx + dy * dy);
            float max_r = sz.r > 1.0f ? sz.r : 1.0f;
            float nx = dx / max_r, ny = dy / max_r;
            if (dist > max_r) {
                nx = dx / dist;
                ny = dy / dist;
            }
            if (dist < max_r * 0.08f) {
                nx = 0.0f;
                ny = 0.0f;
            }
            if (f.kind == CTL_LSTICK) {
                g_lstick_x = nx;
                g_lstick_y = ny;
                g_lstick_held = true;
                g_lstick_draw_ox = ox;
                g_lstick_draw_oy = oy;
            } else {
                g_rstick_x = nx;
                g_rstick_y = ny;
                g_rstick_held = true;
                g_rstick_draw_ox = ox;
                g_rstick_draw_oy = oy;
            }
        }
    }
}

bool hit_button_ex(const ComputedButton &b, float px, float py, float mult) {
    if (!b.visible) return false;
    float r = b.r * mult;
    if (b.aspect > 0.0f) {
        float hw = r * b.aspect;
        return std::fabs(px - b.cx) <= hw && std::fabs(py - b.cy) <= r;
    }
    float dx = px - b.cx, dy = py - b.cy;
    return (dx * dx + dy * dy) <= (r * r);
}

bool hit_button(const ComputedButton &b, float px, float py) {
    return hit_button_ex(b, px, py, 1.18f);
}

bool hit_stick(const ComputedStick &sz, float px, float py) {
    if (!sz.visible) return false;
    float r = sz.r * 1.25f;
    float dx = px - sz.cx, dy = py - sz.cy;
    return (dx * dx + dy * dy) <= (r * r);
}

bool hit_dpad_cluster(float px, float py) {
    if (g_cfg.clusters[PS2_TCLUSTER_DPAD].visible == 0) return false;
    const ComputedClusterBox &b = g_computed_boxes[PS2_TCLUSTER_DPAD];
    float pad = 0.25f * (b.max_x - b.min_x) * 0.5f;
    return px >= b.min_x - pad && px <= b.max_x + pad &&
           py >= b.min_y - pad && py <= b.max_y + pad;
}

int find_finger(SDL_FingerID id) {
    for (int i = 0; i < kMaxFingers; i++)
        if (g_fingers[i].active && g_fingers[i].id == id) return i;
    return -1;
}

int alloc_finger(SDL_FingerID id) {
    int idx = find_finger(id);
    if (idx >= 0) return idx;
    for (int i = 0; i < kMaxFingers; i++)
        if (!g_fingers[i].active) return i;
    return -1;
}

void assign_hit(FingerSlot &f, float px, float py) {
    ensure_layout_ready();
    f.kind = CTL_NONE;
    f.btn_index = -1;
    if (g_cfg.dpad_diagonal && hit_dpad_cluster(px, py)) {
        f.kind = CTL_DPAD;
        return;
    }
    for (int i = 0; i < kNumButtons; i++) {
        if (hit_button(g_computed_btns[i], px, py)) {
            f.kind = (kBtnDefs[i].act < 0) ? CTL_MENU : CTL_BTN;
            f.btn_index = i;
            return;
        }
    }
    if (hit_stick(g_computed_lstick, px, py)) {
        f.kind = CTL_LSTICK;
        if (g_cfg.floating_sticks) {
            float dx = px - g_computed_lstick.cx;
            float dy = py - g_computed_lstick.cy;
            float max_off = g_computed_lstick.r * 0.45f;
            float d = std::sqrt(dx * dx + dy * dy);
            if (d > max_off && d > 0.001f) {
                dx *= max_off / d;
                dy *= max_off / d;
            }
            f.origin_x = g_computed_lstick.cx + dx;
            f.origin_y = g_computed_lstick.cy + dy;
        } else {
            f.origin_x = g_computed_lstick.cx;
            f.origin_y = g_computed_lstick.cy;
        }
        return;
    }
    if (hit_stick(g_computed_rstick, px, py)) {
        f.kind = CTL_RSTICK;
        if (g_cfg.floating_sticks) {
            float dx = px - g_computed_rstick.cx;
            float dy = py - g_computed_rstick.cy;
            float max_off = g_computed_rstick.r * 0.45f;
            float d = std::sqrt(dx * dx + dy * dy);
            if (d > max_off && d > 0.001f) {
                dx *= max_off / d;
                dy *= max_off / d;
            }
            f.origin_x = g_computed_rstick.cx + dx;
            f.origin_y = g_computed_rstick.cy + dy;
        } else {
            f.origin_x = g_computed_rstick.cx;
            f.origin_y = g_computed_rstick.cy;
        }
        return;
    }
}

void draw_stick(ImDrawList *dl, const ComputedStick &sz, float sx, float sy,
                bool held, float ox, float oy, float alpha, bool force_draw = false) {
    if (!sz.visible && !force_draw) return;
    float eff_alpha = sz.visible ? alpha : (alpha * 0.30f);
    ImVec2 ctr(sz.cx, sz.cy);
    ImVec2 act_ctr(held ? ox : sz.cx, held ? oy : sz.cy);
    float r = sz.r;
    ImU32 fill_col = IM_COL32(g_cfg.fill_r, g_cfg.fill_g, g_cfg.fill_b, (int)(eff_alpha * 110.0f));
    ImU32 ring_col = held ? IM_COL32(g_cfg.act_r, g_cfg.act_g, g_cfg.act_b, (int)(eff_alpha * 240.0f))
                          : IM_COL32(g_cfg.brd_r, g_cfg.brd_g, g_cfg.brd_b, (int)(eff_alpha * 175.0f));
    ImU32 cross_col = IM_COL32(g_cfg.brd_r, g_cfg.brd_g, g_cfg.brd_b, (int)(eff_alpha * 85.0f));
    ImU32 knob_fill = held ? IM_COL32(g_cfg.act_r, g_cfg.act_g, g_cfg.act_b, (int)(eff_alpha * 190.0f))
                           : IM_COL32(180, 225, 200, (int)(eff_alpha * 120.0f));

    dl->AddCircleFilled(ctr, r, fill_col, 40);
    dl->AddCircle(ctr, r, ring_col, 40, held ? 2.4f : 1.6f);
    dl->AddLine(act_ctr - ImVec2(r * 0.45f, 0.0f), act_ctr + ImVec2(r * 0.45f, 0.0f), cross_col, 1.0f);
    dl->AddLine(act_ctr - ImVec2(0.0f, r * 0.45f), act_ctr + ImVec2(0.0f, r * 0.45f), cross_col, 1.0f);

    ImVec2 knob = act_ctr + ImVec2(sx * r * 0.72f, sy * r * 0.72f);
    dl->AddCircleFilled(knob, r * 0.34f, knob_fill, 28);
    dl->AddCircle(knob, r * 0.34f, ring_col, 28, 1.5f);
}

void draw_face_symbol(ImDrawList *dl, int act, ImVec2 ctr, float r, ImU32 color) {
    const float half = r * 0.36f;
    const float thickness = std::max(1.5f, r * 0.07f);
    if (act == PS2_ACT_TRIANGLE) {
        const ImVec2 top(ctr.x, ctr.y - half);
        const ImVec2 left(ctr.x - half, ctr.y + half * 0.78f);
        const ImVec2 right(ctr.x + half, ctr.y + half * 0.78f);
        dl->AddLine(top, left, color, thickness);
        dl->AddLine(left, right, color, thickness);
        dl->AddLine(right, top, color, thickness);
    } else if (act == PS2_ACT_CIRCLE) {
        dl->AddCircle(ctr, half, color, 24, thickness);
    } else if (act == PS2_ACT_CROSS) {
        dl->AddLine(ctr - ImVec2(half, half), ctr + ImVec2(half, half), color, thickness);
        dl->AddLine(ctr + ImVec2(half, -half), ctr + ImVec2(-half, half), color, thickness);
    } else if (act == PS2_ACT_SQUARE) {
        dl->AddRect(ctr - ImVec2(half, half), ctr + ImVec2(half, half), color, 0.0f, 0, thickness);
    }
}

void draw_button(ImDrawList *dl, int idx, bool held, float alpha, bool force_draw = false) {
    const ComputedButton &b = g_computed_btns[idx];
    if (!b.visible && !force_draw) return;
    float eff_alpha = b.visible ? alpha : (alpha * 0.30f);
    const BtnDef &def = kBtnDefs[idx];
    ImVec2 ctr(b.cx, b.cy);
    float r = b.r;
    bool is_menu = (def.act < 0);

    ImU32 fill_col = held
        ? IM_COL32(g_cfg.act_r, g_cfg.act_g, g_cfg.act_b, (int)(eff_alpha * 185.0f))
        : (is_menu ? IM_COL32(g_cfg.fill_r + 12, g_cfg.fill_g + 16, g_cfg.fill_b + 14, (int)(eff_alpha * 175.0f))
                   : IM_COL32(g_cfg.fill_r, g_cfg.fill_g, g_cfg.fill_b, (int)(eff_alpha * 130.0f)));
    ImU32 border_col = held
        ? IM_COL32(160, 255, 190, (int)(eff_alpha * 255.0f))
        : IM_COL32(g_cfg.brd_r, g_cfg.brd_g, g_cfg.brd_b, (int)(eff_alpha * 195.0f));
    ImU32 text_col = held
        ? IM_COL32(255, 255, 255, (int)(eff_alpha * 255.0f))
        : IM_COL32(225, 247, 235, (int)(eff_alpha * 240.0f));

    if (b.aspect > 0.0f) {
        float hw = r * b.aspect;
        ImVec2 p0(ctr.x - hw, ctr.y - r);
        ImVec2 p1(ctr.x + hw, ctr.y + r);
        float rnd = r * 0.45f;
        dl->AddRectFilled(p0, p1, fill_col, rnd);
        dl->AddRect(p0, p1, border_col, rnd, 0, held ? 2.2f : 1.5f);
    } else {
        dl->AddCircleFilled(ctr, r, fill_col, 28);
        dl->AddCircle(ctr, r, border_col, 28, held ? 2.2f : 1.5f);
    }

    if (def.cluster == PS2_TCLUSTER_FACE) {
        draw_face_symbol(dl, def.act, ctr, r, text_col);
    } else {
        float font_sz = ImGui::GetFontSize();
        ImVec2 ts = ImGui::CalcTextSize(def.label);
        float target_sz = r * 0.90f;
        if (b.aspect > 0.0f) {
            float max_w = (r * b.aspect * 1.62f);
            if (ts.x > 1.0f && (ts.x * (target_sz / font_sz)) > max_w) {
                target_sz = font_sz * (max_w / ts.x);
            }
        }
        target_sz = std::clamp(target_sz, font_sz * 0.45f, font_sz * 1.45f);
        ImVec2 scaled_ts(ts.x * (target_sz / font_sz), ts.y * (target_sz / font_sz));
        dl->AddText(nullptr, target_sz, ctr - scaled_ts * 0.5f, text_col, def.label);
    }
}

void update_cluster_offset_from_center(int cid, float new_cx, float new_cy) {
    if (!cluster_available(cid)) return;
    ensure_layout_ready();
    float u = std::max(8.0f, g_safe_box.u);
    const ComputedClusterBox &b = g_computed_boxes[cid];
    float hw = (b.max_x - b.min_x) * 0.5f;
    float hh = (b.max_y - b.min_y) * 0.5f;
    float min_cx = g_safe_box.x0 + hw;
    float max_cx = std::max(min_cx, g_safe_box.x1 - hw);
    float min_cy = g_safe_box.y0 + hh;
    float max_cy = std::max(min_cy, g_safe_box.y1 - hh);
    new_cx = std::clamp(new_cx, min_cx, max_cx);
    new_cy = std::clamp(new_cy, min_cy, max_cy);

    float ox = (new_cx - b.anchor_x) / (b.dir_x * u);
    float oy = (new_cy - b.anchor_y) / (b.dir_y * u);

    if (g_cfg.snap_grid) {
        ox = std::round(ox * 10.0f) * 0.10f;
        oy = std::round(oy * 10.0f) * 0.10f;
        if (cid == PS2_TCLUSTER_MENU && std::fabs(ox) < 0.15f) ox = 0.0f;
        if ((cid == PS2_TCLUSTER_DPAD || cid == PS2_TCLUSTER_FACE) && std::fabs(oy) < 0.15f) oy = 0.0f;
    }

    g_cfg.clusters[cid].ox = std::clamp(ox, -18.0f, 18.0f);
    g_cfg.clusters[cid].oy = std::clamp(oy, -12.0f, 14.0f);
}

int hit_test_editor_cluster(float px, float py) {
    ensure_layout_ready();
    const float pad = 10.0f * g_safe_box.dpi;
    /* Prioritize currently selected cluster if overlapping */
    if (cluster_available(g_editor_selected)) {
        const ComputedClusterBox &b = g_computed_boxes[g_editor_selected];
        if (px >= b.min_x - pad && px <= b.max_x + pad &&
            py >= b.min_y - pad && py <= b.max_y + pad) {
            return g_editor_selected;
        }
    }
    for (int i = 0; i < PS2_TCLUSTER_COUNT; i++) {
        if (!cluster_available(i)) continue;
        const ComputedClusterBox &b = g_computed_boxes[i];
        if (px >= b.min_x - pad && px <= b.max_x + pad &&
            py >= b.min_y - pad && py <= b.max_y + pad) {
            return i;
        }
    }
    return -1;
}

bool point_in_inspector(float px, float py) {
    if (!g_inspector_valid) return false;
    return px >= g_inspector_min.x && px <= g_inspector_max.x &&
           py >= g_inspector_min.y && py <= g_inspector_max.y;
}

void draw_editor_inspector(const ps2_ui_viewport &vp) {
    const float dpi = vp.dpi > 0.2f ? vp.dpi : 1.0f;
    const ComputedClusterBox &sel_box = g_computed_boxes[std::clamp(g_editor_selected, 0, PS2_TCLUSTER_COUNT - 1)];
    const bool dock_top = (sel_box.cy > vp.y + vp.h * 0.50f);

    float avail_w = std::max(240.0f * dpi, vp.w - vp.safe_l - vp.safe_r - 16.0f * dpi);
    float card_w = std::min(avail_w, 580.0f * dpi);
    float cx = vp.x + vp.safe_l + (vp.w - vp.safe_l - vp.safe_r) * 0.5f;
    float cy = dock_top
        ? (vp.y + vp.safe_t + 8.0f * dpi)
        : (vp.y + vp.h - vp.safe_b - 8.0f * dpi);
    ImVec2 pivot(0.5f, dock_top ? 0.0f : 1.0f);

    ImGui::SetNextWindowPos(ImVec2(cx, cy), ImGuiCond_Always, pivot);
    ImGui::SetNextWindowSize(ImVec2(card_w, 0.0f), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.03f, 0.055f, 0.07f, 0.94f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.24f, 0.91f, 0.56f, 0.85f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.8f * dpi);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
                           | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse
                           | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##touch_editor_inspector", nullptr, flags)) {
        ps2_touch_validation val;
        ps2_touch_validate_layout(&val);
        float btn_h = 32.0f * dpi;

        /* Header row */
        ImGui::TextColored(ImVec4(0.24f, 0.91f, 0.56f, 1.0f), "CONFIGURE TOUCH LAYOUT");
        ImGui::SameLine();
        if (val.valid) {
            ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.58f, 1.0f), "[OK]");
        } else {
            ImGui::TextColored(ImVec4(1.00f, 0.72f, 0.25f, 1.0f), "[Overlap:%d OOB:%d]",
                               val.overlap_count, val.out_of_bounds_count);
        }
        float toggle_w = 84.0f * dpi;
        ImGui::SameLine(ImGui::GetContentRegionMax().x - toggle_w);
        if (ImGui::Button(g_editor_collapsed ? "Expand [+]" : "Hide [-]", ImVec2(toggle_w, 26.0f * dpi))) {
            g_editor_collapsed = !g_editor_collapsed;
        }

        if (!g_editor_collapsed) {
            ImGui::Separator();

            /* Selected cluster selector */
            ImGui::SetNextItemWidth(card_w * 0.54f);
            if (ImGui::BeginCombo("##ed_cluster", kClusterNames[g_editor_selected])) {
                for (int i = 0; i < PS2_TCLUSTER_COUNT; i++) {
                    if (!cluster_available(i)) continue;
                    bool sel = (g_editor_selected == i);
                    if (ImGui::Selectable(kClusterNames[i], sel)) {
                        g_editor_selected = i;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ClusterCfg &sc = g_cfg.clusters[g_editor_selected];
            bool vis = (sc.visible != 0);
            const char *vis_label = "Visible";
            if (ImGui::Checkbox(vis_label, &vis)) {
                sc.visible = vis ? 1 : 0;
                mark_dirty();
            }

            /* Scale & Spread */
            float half_w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
            ImGui::SetNextItemWidth(half_w);
            if (ImGui::SliderFloat("##cl_scale", &sc.scale, 0.55f, 1.65f, "Size %.2fx")) {
                mark_dirty();
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(half_w);
            bool has_spread = cluster_has_spread(g_editor_selected);
            if (!has_spread) ImGui::BeginDisabled();
            if (ImGui::SliderFloat("##cl_spread", &sc.spread, 0.70f, 1.45f, "Spread %.2fx")) {
                mark_dirty();
            }
            if (!has_spread) ImGui::EndDisabled();

            /* Global Preset + Scale + Opacity */
            ImGui::SetNextItemWidth(half_w);
            if (ImGui::BeginCombo("##ed_preset", kPresetNames[g_cfg.preset])) {
                for (int p = 0; p < PS2_TPRESET_COUNT; p++) {
                    if (ImGui::Selectable(kPresetNames[p], g_cfg.preset == p)) {
                        ps2_touch_apply_preset(p);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(half_w);
            float alpha_pct = g_opacity * 100.0f;
            if (ImGui::SliderFloat("##ed_opacity", &alpha_pct, 15.0f, 95.0f, "Alpha %.0f%%")) {
                g_opacity = std::clamp(alpha_pct * 0.01f, 0.15f, 0.95f);
                mark_dirty();
            }

            ImGui::SetNextItemWidth(half_w);
            if (ImGui::SliderFloat("##ed_gscale", &g_cfg.scale, 0.65f, 1.45f, "Global %.2fx")) {
                mark_dirty();
            }
            ImGui::SameLine();
            bool snap = (g_cfg.snap_grid != 0);
            if (ImGui::Checkbox("Snap Grid", &snap)) {
                g_cfg.snap_grid = snap ? 1 : 0;
                mark_dirty();
            }

            /* Utility buttons: Reset Cluster & Mirror L/R */
            if (ImGui::Button("Reset Item", ImVec2(half_w, btn_h))) {
                ps2_touch_reset_cluster(g_editor_selected);
            }
            ImGui::SameLine();
            bool can_mirror = (g_editor_selected != PS2_TCLUSTER_MENU &&
                               g_editor_selected != PS2_TCLUSTER_R3);
            if (!can_mirror) ImGui::BeginDisabled();
            if (ImGui::Button("Mirror L/R", ImVec2(half_w, btn_h))) {
                ps2_touch_mirror_cluster(g_editor_selected);
            }
            if (!can_mirror) ImGui::EndDisabled();

            ImGui::Separator();
            float third_w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2.0f) / 3.0f;
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.10f, 0.42f, 0.25f, 1.0f));
            if (ImGui::Button("Save & Close", ImVec2(third_w, btn_h))) {
                ps2_touch_editor_exit(1);
            }
            ImGui::PopStyleColor();
            ImGui::SameLine();
            if (ImGui::Button("Reset All", ImVec2(third_w, btn_h))) {
                ps2_touch_apply_preset(g_cfg.preset);
            }
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.45f, 0.18f, 0.18f, 1.0f));
            if (ImGui::Button("Cancel", ImVec2(third_w, btn_h))) {
                ps2_touch_editor_exit(0);
            }
            ImGui::PopStyleColor();
        } else {
            float half_w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
            ImGui::TextDisabled("Drag clusters on screen (%s)", kClusterNames[g_editor_selected]);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.10f, 0.42f, 0.25f, 1.0f));
            if (ImGui::Button("Save & Close", ImVec2(half_w, 28.0f * dpi))) {
                ps2_touch_editor_exit(1);
            }
            ImGui::PopStyleColor();
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(half_w, 28.0f * dpi))) {
                ps2_touch_editor_exit(0);
            }
        }

        g_inspector_min = ImGui::GetWindowPos();
        g_inspector_max = g_inspector_min + ImGui::GetWindowSize();
        g_inspector_valid = true;
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

} /* namespace */

void ps2_touch_init(void) {
    clear_all_touches();
    init_default_cfg(g_cfg);
    g_opacity = 0.55f;
    g_reload_count = 0;
    g_dirty = false;
    g_editor_active = false;
    g_editor_dragging = false;
#ifdef __ANDROID__
    g_enabled = true;
    g_auto_hidden = false;
    char path[1200];
    touch_layout_path(path, sizeof(path));
    struct stat st;
    if (stat(path, &st) != 0) {
        write_layout_file(path);
    } else {
        int fmt_ver = 1;
        load_layout_file(path, &fmt_ver);
        if (fmt_ver < 4) {
            if (fmt_ver < 2) {
                bool keep_en = g_enabled;
                float keep_op = g_opacity;
                init_default_cfg(g_cfg);
                g_enabled = keep_en;
                g_opacity = keep_op;
            }
            write_layout_file(path);
            ps2_log("touch: migrated touch_layout.ini to responsive_v4");
        }
    }
    g_layout_stamp = FileStamp();
    stamp_changed(path, &g_layout_stamp);
#else
    const char *e = std::getenv("PS2_TOUCH_OVERLAY");
    g_enabled = (e && *e && *e != '0');
    g_auto_hidden = false;
#endif
}

void ps2_touch_save_now(void) {
    g_dirty = false;
#ifdef __ANDROID__
    char path[1200];
    touch_layout_path(path, sizeof(path));
    if (write_layout_file(path)) {
        g_layout_stamp = FileStamp();
        stamp_changed(path, &g_layout_stamp);
        ps2_log("touch: saved touch_layout.ini");
    }
#endif
}

void ps2_touch_poll_hot_reload(void) {
    ps2_touch_service();
}

void ps2_touch_service(void) {
    Uint64 now = SDL_GetTicks();
    if (g_dirty && !g_editor_dragging && (now - g_dirty_since_ms) >= 500) {
        ps2_touch_save_now();
    }
}

void ps2_touch_reload_now(void) {
#ifdef __ANDROID__
    char path[1200];
    touch_layout_path(path, sizeof(path));
    int fmt_ver = 4;
    if (load_layout_file(path, &fmt_ver)) {
        if (fmt_ver < 4 && !write_layout_file(path)) {
            ps2_log("touch: failed to migrate touch_layout.ini to responsive_v4");
        }
        g_dirty = false;
        g_layout_stamp = FileStamp();
        stamp_changed(path, &g_layout_stamp);
        g_reload_count++;
        ps2_log("touch: forced reload touch_layout.ini (#%d)", g_reload_count);
    }
#endif
}

void ps2_touch_reset_layout(void) {
    bool keep_enabled = g_enabled;
    init_default_cfg(g_cfg);
    g_opacity = 0.55f;
    g_enabled = keep_enabled;
    ps2_touch_save_now();
    g_reload_count++;
    ps2_log("touch: reset touch_layout.ini to responsive_v4 defaults (#%d)", g_reload_count);
}

int ps2_touch_reload_count(void) {
    return g_reload_count;
}

void ps2_touch_fps_anchor(float *out_x, float *out_y, float *out_pivot_x) {
    ensure_layout_ready();
    if (out_x) *out_x = g_fps_x;
    if (out_y) *out_y = g_fps_y;
    if (out_pivot_x) *out_pivot_x = g_fps_pivot;
}

int ps2_touch_enabled(void) { return g_enabled ? 1 : 0; }

void ps2_touch_set_enabled(int on) {
    bool v = (on != 0);
    if (g_enabled != v) {
        g_enabled = v;
        mark_dirty();
    }
    if (!g_enabled) clear_all_touches();
    else g_auto_hidden = false;
}

float ps2_touch_opacity(void) { return g_opacity; }

void ps2_touch_set_opacity(float alpha) {
    alpha = std::clamp(alpha, 0.15f, 0.95f);
    if (std::fabs(g_opacity - alpha) > 0.001f) {
        g_opacity = alpha;
        mark_dirty();
    }
}

float ps2_touch_global_scale(void) { return g_cfg.scale; }

void ps2_touch_set_global_scale(float scale) {
    scale = std::clamp(scale, 0.65f, 1.45f);
    if (std::fabs(g_cfg.scale - scale) > 0.001f) {
        g_cfg.scale = scale;
        mark_dirty();
    }
}

int ps2_touch_floating_sticks(void) { return g_cfg.floating_sticks; }

void ps2_touch_set_floating_sticks(int on) {
    int v = on ? 1 : 0;
    if (g_cfg.floating_sticks != v) {
        g_cfg.floating_sticks = v;
        mark_dirty();
    }
}

int ps2_touch_dpad_diagonal(void) { return g_cfg.dpad_diagonal; }

void ps2_touch_set_dpad_diagonal(int on) {
    int v = on ? 1 : 0;
    if (g_cfg.dpad_diagonal != v) {
        g_cfg.dpad_diagonal = v;
        mark_dirty();
    }
}

int ps2_touch_snap_grid(void) { return g_cfg.snap_grid; }

void ps2_touch_set_snap_grid(int on) {
    int v = on ? 1 : 0;
    if (g_cfg.snap_grid != v) {
        g_cfg.snap_grid = v;
        mark_dirty();
    }
}

int ps2_touch_visible(void) {
    return (g_enabled && !g_auto_hidden) ? 1 : 0;
}

void ps2_touch_notify_gamepad_active(void) {
    if (g_enabled && !g_auto_hidden && !g_editor_active) {
        g_auto_hidden = true;
        clear_all_touches();
    }
}

int ps2_touch_active_preset(void) { return g_cfg.preset; }

void ps2_touch_apply_preset(int preset_id) {
    apply_preset_to_cfg(g_cfg, preset_id);
    mark_dirty();
}

const char *ps2_touch_preset_name(int preset_id) {
    int p = std::clamp(preset_id, 0, (int)PS2_TPRESET_COUNT - 1);
    return kPresetNames[p];
}

void ps2_touch_editor_enter(void) {
    if (g_editor_active) return;
    if (!cluster_available(g_editor_selected)) g_editor_selected = PS2_TCLUSTER_LSTICK;
    g_editor_backup_cfg = g_cfg;
    g_editor_backup_opacity = g_opacity;
    g_editor_backup_enabled = g_enabled;
    g_editor_active = true;
    g_editor_collapsed = false;
    g_editor_dragging = false;
    g_enabled = true;
    g_auto_hidden = false;
    clear_all_touches();
}

void ps2_touch_editor_exit(int save_changes) {
    if (!g_editor_active) return;
    g_editor_active = false;
    g_editor_dragging = false;
    if (save_changes) {
        ps2_touch_save_now();
        g_reload_count++;
    } else {
        g_cfg = g_editor_backup_cfg;
        g_opacity = g_editor_backup_opacity;
        g_enabled = g_editor_backup_enabled;
        g_dirty = false;
    }
}

int ps2_touch_editor_active(void) {
    return g_editor_active ? 1 : 0;
}

int ps2_touch_editor_event(const SDL_Event *e) {
    if (!g_editor_active || !e) return 0;

    float sw = 1280.0f, sh = 720.0f;
    get_host_display_size(&sw, &sh);

    if (e->type == SDL_EVENT_FINGER_DOWN || e->type == SDL_EVENT_FINGER_MOTION ||
        e->type == SDL_EVENT_FINGER_UP || e->type == SDL_EVENT_FINGER_CANCELED) {
        float px = e->tfinger.x * sw;
        float py = e->tfinger.y * sh;
        SDL_FingerID fid = e->tfinger.fingerID;

        if (e->type == SDL_EVENT_FINGER_DOWN) {
            if (point_in_inspector(px, py)) return 0;
            int hit = hit_test_editor_cluster(px, py);
            if (hit >= 0) {
                g_editor_selected = hit;
                g_editor_dragging = true;
                g_editor_drag_mouse = false;
                g_editor_drag_fid = fid;
                g_editor_drag_dx = g_computed_boxes[hit].cx - px;
                g_editor_drag_dy = g_computed_boxes[hit].cy - py;
            }
            return 1;
        }
        if (e->type == SDL_EVENT_FINGER_MOTION) {
            if (g_editor_dragging && !g_editor_drag_mouse && g_editor_drag_fid == fid) {
                update_cluster_offset_from_center(g_editor_selected, px + g_editor_drag_dx, py + g_editor_drag_dy);
                return 1;
            }
            return point_in_inspector(px, py) ? 0 : 1;
        }
        if (g_editor_dragging && !g_editor_drag_mouse && g_editor_drag_fid == fid) {
            g_editor_dragging = false;
            mark_dirty();
            return 1;
        }
        return point_in_inspector(px, py) ? 0 : 1;
    }

    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && e->button.button == SDL_BUTTON_LEFT) {
        if (e->button.which == SDL_TOUCH_MOUSEID) return 0;
        float px = e->button.x;
        float py = e->button.y;
        if (point_in_inspector(px, py)) return 0;
        int hit = hit_test_editor_cluster(px, py);
        if (hit >= 0) {
            g_editor_selected = hit;
            g_editor_dragging = true;
            g_editor_drag_mouse = true;
            g_editor_drag_dx = g_computed_boxes[hit].cx - px;
            g_editor_drag_dy = g_computed_boxes[hit].cy - py;
        }
        return 1;
    }
    if (e->type == SDL_EVENT_MOUSE_MOTION) {
        if (e->motion.which == SDL_TOUCH_MOUSEID) return 0;
        if (g_editor_dragging && g_editor_drag_mouse) {
            update_cluster_offset_from_center(g_editor_selected, e->motion.x + g_editor_drag_dx, e->motion.y + g_editor_drag_dy);
            return 1;
        }
        return 0;
    }
    if (e->type == SDL_EVENT_MOUSE_BUTTON_UP && e->button.button == SDL_BUTTON_LEFT) {
        if (e->button.which == SDL_TOUCH_MOUSEID) return 0;
        if (g_editor_dragging && g_editor_drag_mouse) {
            g_editor_dragging = false;
            mark_dirty();
            return 1;
        }
        return 0;
    }
    return 0;
}

void ps2_touch_editor_draw(void) {
    if (!g_editor_active || !ImGui::GetCurrentContext()) return;
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    if (!dl) return;

    ps2_ui_viewport vp;
    ensure_layout_ready(&vp);
    const float dpi = vp.dpi > 0.2f ? vp.dpi : 1.0f;

    if (vp.simulated) {
        dl->PushClipRect(ImVec2(vp.x, vp.y), ImVec2(vp.x + vp.w, vp.y + vp.h), true);
    }

    /* Dark backdrop + subtle 1u grid + safe-area guide */
    dl->AddRectFilled(ImVec2(vp.x, vp.y), ImVec2(vp.x + vp.w, vp.y + vp.h), IM_COL32(6, 10, 14, 145));
    float u = std::max(12.0f, g_safe_box.u);
    ImU32 grid_col = IM_COL32(62, 232, 144, 24);
    for (float gx = g_safe_box.mx; gx <= g_safe_box.x1; gx += u) {
        dl->AddLine(ImVec2(gx, g_safe_box.y0), ImVec2(gx, g_safe_box.y1), grid_col, 1.0f);
        float gx_neg = g_safe_box.mx - (gx - g_safe_box.mx);
        if (gx_neg >= g_safe_box.x0 && gx > g_safe_box.mx + 1.0f) {
            dl->AddLine(ImVec2(gx_neg, g_safe_box.y0), ImVec2(gx_neg, g_safe_box.y1), grid_col, 1.0f);
        }
    }
    for (float gy = g_safe_box.my; gy <= g_safe_box.y1; gy += u) {
        dl->AddLine(ImVec2(g_safe_box.x0, gy), ImVec2(g_safe_box.x1, gy), grid_col, 1.0f);
        float gy_neg = g_safe_box.my - (gy - g_safe_box.my);
        if (gy_neg >= g_safe_box.y0 && gy > g_safe_box.my + 1.0f) {
            dl->AddLine(ImVec2(g_safe_box.x0, gy_neg), ImVec2(g_safe_box.x1, gy_neg), grid_col, 1.0f);
        }
    }
    dl->AddRect(ImVec2(g_safe_box.x0, g_safe_box.y0), ImVec2(g_safe_box.x1, g_safe_box.y1),
                IM_COL32(62, 232, 144, 90), 4.0f, 0, 1.5f);

    /* Draw all clusters (including hidden ones dimmed) */
    float alpha = std::max(0.45f, g_opacity);
    draw_stick(dl, g_computed_lstick, 0.0f, 0.0f, false, g_computed_lstick.cx, g_computed_lstick.cy, alpha, true);
    draw_stick(dl, g_computed_rstick, 0.0f, 0.0f, false, g_computed_rstick.cx, g_computed_rstick.cy, alpha, true);
    for (int i = 0; i < kNumButtons; i++) {
        draw_button(dl, i, false, alpha, true);
    }

    /* Highlight cluster bounding boxes & active selection */
    for (int i = 0; i < PS2_TCLUSTER_COUNT; i++) {
        if (!cluster_available(i)) continue;
        const ComputedClusterBox &b = g_computed_boxes[i];
        bool sel = (i == g_editor_selected);
        float pad = 5.0f * dpi;
        ImVec2 p0(b.min_x - pad, b.min_y - pad);
        ImVec2 p1(b.max_x + pad, b.max_y + pad);
        ImU32 col = sel ? IM_COL32(62, 232, 144, 245) : IM_COL32(150, 210, 180, 95);
        dl->AddRect(p0, p1, col, 8.0f * dpi, 0, sel ? 2.4f * dpi : 1.0f * dpi);
        if (sel) {
            float hs = 5.0f * dpi;
            dl->AddRectFilled(p0 - ImVec2(hs, hs), p0 + ImVec2(hs, hs), col);
            dl->AddRectFilled(ImVec2(p1.x - hs, p0.y - hs), ImVec2(p1.x + hs, p0.y + hs), col);
            dl->AddRectFilled(ImVec2(p0.x - hs, p1.y - hs), ImVec2(p0.x + hs, p1.y + hs), col);
            dl->AddRectFilled(p1 - ImVec2(hs, hs), p1 + ImVec2(hs, hs), col);
            float ty = (p0.y > vp.y + vp.safe_t + 22.0f * dpi) ? (p0.y - 18.0f * dpi) : (p1.y + 4.0f * dpi);
            dl->AddText(nullptr, 15.0f * dpi, ImVec2(p0.x, ty), IM_COL32(140, 255, 200, 255), kClusterNames[i]);
        }
    }

    if (vp.simulated) {
        dl->PopClipRect();
    }

    draw_editor_inspector(vp);
}

int ps2_touch_get_selected_cluster(void) { return g_editor_selected; }

void ps2_touch_set_selected_cluster(int cluster_id) {
    cluster_id = std::clamp(cluster_id, 0, (int)PS2_TCLUSTER_COUNT - 1);
    g_editor_selected = cluster_available(cluster_id) ? cluster_id : PS2_TCLUSTER_LSTICK;
}

int ps2_touch_cluster_from_name(const char *name) {
    if (!name || !*name) return -1;
    for (int i = 0; i < PS2_TCLUSTER_COUNT; i++) {
        if (cluster_available(i) && SDL_strcasecmp(name, kClusterKeys[i]) == 0) return i;
    }
    return -1;
}

int ps2_touch_get_cluster_info(int cluster_id, ps2_touch_cluster_info *out) {
    if (!out || !cluster_available(cluster_id)) return 0;
    ensure_layout_ready();
    const ClusterCfg &c = g_cfg.clusters[cluster_id];
    const ComputedClusterBox &b = g_computed_boxes[cluster_id];
    out->id = cluster_id;
    std::snprintf(out->key, sizeof(out->key), "%s", kClusterKeys[cluster_id]);
    std::snprintf(out->name, sizeof(out->name), "%s", kClusterNames[cluster_id]);
    out->ox = c.ox;
    out->oy = c.oy;
    out->scale = c.scale;
    out->spread = c.spread;
    out->visible = c.visible;
    out->cx = b.cx;
    out->cy = b.cy;
    out->min_x = b.min_x;
    out->min_y = b.min_y;
    out->max_x = b.max_x;
    out->max_y = b.max_y;
    return 1;
}

int ps2_touch_set_cluster(int cluster_id, float ox, float oy, float scale, float spread, int visible) {
    if (!cluster_available(cluster_id)) return 0;
    ClusterCfg &c = g_cfg.clusters[cluster_id];
    c.ox = std::clamp(ox, -18.0f, 18.0f);
    c.oy = std::clamp(oy, -12.0f, 14.0f);
    c.scale = std::clamp(scale, 0.55f, 1.65f);
    c.spread = std::clamp(spread, 0.70f, 1.45f);
    c.visible = visible ? 1 : 0;
    mark_dirty();
    return 1;
}

void ps2_touch_reset_cluster(int cluster_id) {
    if (!cluster_available(cluster_id)) return;
    ResponsiveTouchCfg def;
    apply_preset_to_cfg(def, g_cfg.preset);
    g_cfg.clusters[cluster_id] = def.clusters[cluster_id];
    mark_dirty();
}

void ps2_touch_mirror_cluster(int src_cluster_id) {
    int dst = -1;
    bool reverse_x = false;
    switch (src_cluster_id) {
    case PS2_TCLUSTER_LSTICK:    dst = PS2_TCLUSTER_RSTICK; break;
    case PS2_TCLUSTER_RSTICK:    dst = PS2_TCLUSTER_LSTICK; break;
    case PS2_TCLUSTER_DPAD:      dst = PS2_TCLUSTER_FACE; break;
    case PS2_TCLUSTER_FACE:      dst = PS2_TCLUSTER_DPAD; break;
    case PS2_TCLUSTER_L1:        dst = PS2_TCLUSTER_R1; break;
    case PS2_TCLUSTER_R1:        dst = PS2_TCLUSTER_L1; break;
    case PS2_TCLUSTER_L2:        dst = PS2_TCLUSTER_R2; break;
    case PS2_TCLUSTER_R2:        dst = PS2_TCLUSTER_L2; break;
    case PS2_TCLUSTER_SEL:       dst = PS2_TCLUSTER_START; reverse_x = true; break;
    case PS2_TCLUSTER_START:     dst = PS2_TCLUSTER_SEL; reverse_x = true; break;
    default: return;
    }
    const ClusterCfg &s = g_cfg.clusters[src_cluster_id];
    ClusterCfg &d = g_cfg.clusters[dst];
    d.ox = reverse_x ? -s.ox : s.ox;
    d.oy = s.oy;
    d.scale = s.scale;
    d.spread = s.spread;
    mark_dirty();
}

int ps2_touch_control_count(void) {
    return kNumButtons + 2;
}

int ps2_touch_get_control_info(int idx, ps2_touch_control_info *out) {
    if (!out || idx < 0 || idx >= kNumButtons + 2) return 0;
    ensure_layout_ready();
    out->index = idx;
    if (idx < kNumButtons) {
        const ComputedButton &b = g_computed_btns[idx];
        const BtnDef &d = kBtnDefs[idx];
        out->cluster = d.cluster;
        std::snprintf(out->key, sizeof(out->key), "%s", d.key);
        std::snprintf(out->label, sizeof(out->label), "%s", d.label);
        out->cx = b.cx;
        out->cy = b.cy;
        out->r  = b.r;
        out->hw = (b.aspect > 0.0f) ? (b.r * b.aspect) : b.r;
        out->hh = b.r;
        out->visible = b.visible ? 1 : 0;
        out->held = g_btn_held[idx] ? 1 : 0;
        out->is_stick = 0;
    } else if (idx == kNumButtons) {
        out->cluster = PS2_TCLUSTER_LSTICK;
        std::snprintf(out->key, sizeof(out->key), "LSTICK");
        std::snprintf(out->label, sizeof(out->label), "LSTICK");
        out->cx = g_computed_lstick.cx;
        out->cy = g_computed_lstick.cy;
        out->r  = g_computed_lstick.r;
        out->hw = g_computed_lstick.r;
        out->hh = g_computed_lstick.r;
        out->visible = g_computed_lstick.visible ? 1 : 0;
        out->held = g_lstick_held ? 1 : 0;
        out->is_stick = 1;
    } else {
        out->cluster = PS2_TCLUSTER_RSTICK;
        std::snprintf(out->key, sizeof(out->key), "RSTICK");
        std::snprintf(out->label, sizeof(out->label), "RSTICK");
        out->cx = g_computed_rstick.cx;
        out->cy = g_computed_rstick.cy;
        out->r  = g_computed_rstick.r;
        out->hw = g_computed_rstick.r;
        out->hh = g_computed_rstick.r;
        out->visible = g_computed_rstick.visible ? 1 : 0;
        out->held = g_rstick_held ? 1 : 0;
        out->is_stick = 1;
    }
    return 1;
}

void ps2_touch_validate_layout(ps2_touch_validation *out) {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    ps2_ui_viewport vp;
    ensure_layout_ready(&vp);

    const int n = ps2_touch_control_count();
    ps2_touch_control_info items[kNumButtons + 2];
    for (int i = 0; i < n; i++) {
        ps2_touch_get_control_info(i, &items[i]);
    }

    size_t op = 0, oobp = 0;
    for (int i = 0; i < n; i++) {
        const ps2_touch_control_info &a = items[i];
        if (!a.visible) continue;
        if (a.cx - a.hw < vp.x - 1.0f || a.cx + a.hw > vp.x + vp.w + 1.0f ||
            a.cy - a.hh < vp.y - 1.0f || a.cy + a.hh > vp.y + vp.h + 1.0f) {
            out->out_of_bounds_count++;
            if (oobp + 20 < sizeof(out->oob_keys)) {
                int w = std::snprintf(out->oob_keys + oobp, sizeof(out->oob_keys) - oobp,
                                      "%s%s", oobp ? "," : "", a.key);
                if (w > 0) oobp += (size_t)w;
            }
        }
        for (int j = i + 1; j < n; j++) {
            const ps2_touch_control_info &b = items[j];
            if (!b.visible) continue;
            bool overlap = false;
            if (!a.is_stick && !b.is_stick && g_computed_btns[i].aspect == 0.0f && g_computed_btns[j].aspect == 0.0f) {
                float dx = a.cx - b.cx, dy = a.cy - b.cy;
                float min_d = (a.r + b.r) * 0.96f;
                overlap = (dx * dx + dy * dy) < (min_d * min_d);
            } else {
                overlap = (std::fabs(a.cx - b.cx) < (a.hw + b.hw - 2.0f)) &&
                          (std::fabs(a.cy - b.cy) < (a.hh + b.hh - 2.0f));
            }
            if (overlap) {
                out->overlap_count++;
                if (op + 32 < sizeof(out->overlap_pairs)) {
                    int w = std::snprintf(out->overlap_pairs + op, sizeof(out->overlap_pairs) - op,
                                          "%s%s+%s", op ? "," : "", a.key, b.key);
                    if (w > 0) op += (size_t)w;
                }
            }
        }
    }
    out->valid = (out->overlap_count == 0 && out->out_of_bounds_count == 0) ? 1 : 0;
}

int ps2_touch_event(const SDL_Event *e) {
    if (g_editor_active) {
        return ps2_touch_editor_event(e);
    }
    if (!e || !g_enabled) return 0;
    if (ps2_ui_visible() || ps2_android_waiting_for_disc()) return 0;

    if (e->type != SDL_EVENT_FINGER_DOWN &&
        e->type != SDL_EVENT_FINGER_MOTION &&
        e->type != SDL_EVENT_FINGER_UP &&
        e->type != SDL_EVENT_FINGER_CANCELED) {
        return 0;
    }

    if (g_auto_hidden && e->type == SDL_EVENT_FINGER_DOWN) {
        g_auto_hidden = false;
    }

    float sw, sh;
    get_host_display_size(&sw, &sh);
    float px = e->tfinger.x * sw;
    float py = e->tfinger.y * sh;
    SDL_FingerID fid = e->tfinger.fingerID;

    if (e->type == SDL_EVENT_FINGER_DOWN) {
        int slot = alloc_finger(fid);
        if (slot < 0) return 0;
        FingerSlot &f = g_fingers[slot];
        f.active = true;
        f.id = fid;
        f.x = px;
        f.y = py;
        assign_hit(f, px, py);
        if (f.kind == CTL_MENU) {
            clear_all_touches();
            ps2_ui_set_visible(!ps2_ui_visible());
            return 1;
        }
        recompute_state();
        return (f.kind != CTL_NONE) ? 1 : 0;
    }

    if (e->type == SDL_EVENT_FINGER_MOTION) {
        int slot = find_finger(fid);
        if (slot < 0) return 0;
        FingerSlot &f = g_fingers[slot];
        f.x = px;
        f.y = py;
        if (f.kind == CTL_BTN) {
            /* Sticky button hysteresis: stay held within 1.65x unless entering another button core */
            int switched = -1;
            for (int i = 0; i < kNumButtons; i++) {
                if (i == f.btn_index) continue;
                if (hit_button_ex(g_computed_btns[i], px, py, 1.05f) && kBtnDefs[i].act >= 0) {
                    switched = i;
                    break;
                }
            }
            if (switched >= 0) {
                f.btn_index = switched;
            } else if (f.btn_index >= 0 && f.btn_index < kNumButtons &&
                       !hit_button_ex(g_computed_btns[f.btn_index], px, py, 1.65f)) {
                f.kind = CTL_NONE;
                f.btn_index = -1;
            }
        }
        recompute_state();
        return (f.kind != CTL_NONE) ? 1 : 0;
    }

    int slot = find_finger(fid);
    if (slot < 0) return 0;
    int consumed = (g_fingers[slot].kind != CTL_NONE) ? 1 : 0;
    g_fingers[slot].active = false;
    g_fingers[slot].kind = CTL_NONE;
    g_fingers[slot].btn_index = -1;
    recompute_state();
    return consumed;
}

void ps2_touch_apply(float value[PS2_ACT_COUNT]) {
    if (!g_enabled || g_auto_hidden || g_editor_active || !value) return;

    for (int i = 0; i < kNumButtons; i++) {
        int act = kBtnDefs[i].act;
        if (act >= 0 && act < PS2_ACT_COUNT && g_btn_held[i]) {
            if (1.0f > value[act]) value[act] = 1.0f;
        }
    }

    auto apply_axis = [&](float v, int neg_act, int pos_act) {
        if (v < 0.0f) {
            float mag = std::min(1.0f, -v);
            if (mag > value[neg_act]) value[neg_act] = mag;
        } else if (v > 0.0f) {
            float mag = std::min(1.0f, v);
            if (mag > value[pos_act]) value[pos_act] = mag;
        }
    };

    apply_axis(g_lstick_x, PS2_ACT_LS_LEFT, PS2_ACT_LS_RIGHT);
    apply_axis(g_lstick_y, PS2_ACT_LS_UP,   PS2_ACT_LS_DOWN);
    apply_axis(g_rstick_x, PS2_ACT_RS_LEFT, PS2_ACT_RS_RIGHT);
    apply_axis(g_rstick_y, PS2_ACT_RS_UP,   PS2_ACT_RS_DOWN);
}

void ps2_touch_draw(void) {
    if (g_editor_active) {
        ps2_touch_editor_draw();
        return;
    }
    if (!ps2_touch_visible() || !ImGui::GetCurrentContext()) return;
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    if (!dl) return;

    ps2_ui_viewport vp;
    ensure_layout_ready(&vp);
    float alpha = g_opacity;

    if (vp.simulated) {
        dl->PushClipRect(ImVec2(vp.x, vp.y), ImVec2(vp.x + vp.w, vp.y + vp.h), true);
    }

    draw_stick(dl, g_computed_lstick, g_lstick_x, g_lstick_y, g_lstick_held,
               g_lstick_draw_ox, g_lstick_draw_oy, alpha);
    draw_stick(dl, g_computed_rstick, g_rstick_x, g_rstick_y, g_rstick_held,
               g_rstick_draw_ox, g_rstick_draw_oy, alpha);
    for (int i = 0; i < kNumButtons; i++) {
        draw_button(dl, i, g_btn_held[i], alpha);
    }

    if (vp.simulated) {
        dl->PopClipRect();
    }
}
