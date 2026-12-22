#define IMGUI_DEFINE_MATH_OPERATORS
#include "ps2_ui_mobile.h"
#include "ps2_ui_internal.h"
#include "ps2_settings.h"
#include "ps2_android.h"
#include "ps2_android_agent.h"
#include "ps2_touch.h"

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

#ifdef __ANDROID__

namespace {

struct MobileTheme {
    float window_w_pct   = 0.90f;
    float window_h_pct   = 0.88f;
    float sidebar_w      = 175.0f;
    float header_h       = 54.0f;
    float nav_btn_h      = 48.0f;
    float ctrl_h         = 38.0f;
    float font_scale     = 0.84f;
    float ui_density     = 0.0f;   /* 0 = auto from display */
    float window_pad_x   = 18.0f;
    float window_pad_y   = 14.0f;
    float frame_pad_x    = 12.0f;
    float frame_pad_y    = 9.0f;
    float item_space_x   = 12.0f;
    float item_space_y   = 7.5f;
    float rounding       = 10.0f;
    float frame_rounding = 7.0f;
    float grab_min_size  = 22.0f;
    float scrollbar_size = 16.0f;
    float border_size    = 1.5f;
    float bg_alpha       = 0.95f;
    float backdrop_alpha = 0.58f;

    ImVec4 col_bg         = ImVec4(0.043f, 0.071f, 0.086f, 0.95f); /* #0B1216F2 */
    ImVec4 col_sidebar    = ImVec4(0.027f, 0.047f, 0.063f, 0.98f); /* #070C10FA */
    ImVec4 col_card       = ImVec4(0.075f, 0.122f, 0.145f, 1.00f); /* #131F25FF */
    ImVec4 col_card_hover = ImVec4(0.110f, 0.180f, 0.212f, 1.00f); /* #1C2E36FF */
    ImVec4 col_accent     = ImVec4(0.243f, 0.910f, 0.565f, 1.00f); /* #3EE890FF */
    ImVec4 col_accent_dim = ImVec4(0.102f, 0.353f, 0.224f, 1.00f); /* #1A5A39FF */
    ImVec4 col_border     = ImVec4(0.169f, 0.400f, 0.282f, 0.66f); /* #2B6648A8 */
    ImVec4 col_text       = ImVec4(0.925f, 0.969f, 0.945f, 1.00f); /* #ECF7F1FF */
    ImVec4 col_text_dim   = ImVec4(0.545f, 0.659f, 0.612f, 1.00f); /* #8BA89CFF */
    ImVec4 col_warn       = ImVec4(1.000f, 0.722f, 0.302f, 1.00f); /* #FFB84DFF */
    ImVec4 col_danger     = ImVec4(0.788f, 0.267f, 0.267f, 1.00f); /* #C94444FF */
};

struct UiFileStamp {
    time_t sec = 0;
    long nsec = 0;
    off_t size = -1;
};

struct SimViewport {
    bool active = false;
    float w = 0.0f, h = 0.0f, dpi = 0.0f;
};

MobileTheme g_theme;
int g_mobile_tab = 0;
int g_theme_reload_count = 0;
UiFileStamp g_theme_stamp;
UiFileStamp g_settings_stamp;
Uint64 g_last_hot_poll_ms = 0;
SimViewport g_sim_vp;
float g_style_last_w = 0.0f, g_style_last_h = 0.0f, g_style_last_dpi = 0.0f;

enum class TouchGestureState {
    Idle,
    Pending,
    Scrolling,
    Forwarding
};

TouchGestureState g_touch_gesture = TouchGestureState::Idle;
float g_touch_start_x = 0.0f, g_touch_start_y = 0.0f;
float g_touch_last_y = 0.0f;
float g_touch_scroll_delta = 0.0f;
ImVec2 g_content_min(0.0f, 0.0f), g_content_max(0.0f, 0.0f);
bool g_content_bounds_valid = false;

char *trim_inplace(char *s) {
    while (*s && std::isspace((unsigned char)*s)) s++;
    size_t n = std::strlen(s);
    while (n > 0 && std::isspace((unsigned char)s[n - 1])) s[--n] = 0;
    return s;
}

bool parse_hex_rgba(const char *val, ImVec4 *out) {
    if (!val) return false;
    while (*val && std::isspace((unsigned char)*val)) val++;
    if (*val == '#') val++;
    size_t len = std::strlen(val);
    if (len < 6) return false;
    unsigned int r = 0, g = 0, b = 0, a = 255;
    if (len >= 8) {
        if (std::sscanf(val, "%2x%2x%2x%2x", &r, &g, &b, &a) != 4) return false;
    } else {
        if (std::sscanf(val, "%2x%2x%2x", &r, &g, &b) != 3) return false;
    }
    *out = ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
    return true;
}

void format_hex_rgba(const ImVec4 &c, char *buf, size_t cap) {
    auto ch = [](float v) -> unsigned {
        int x = (int)std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f);
        return (unsigned)std::clamp(x, 0, 255);
    };
    std::snprintf(buf, cap, "#%02X%02X%02X%02X", ch(c.x), ch(c.y), ch(c.z), ch(c.w));
}

bool ui_stamp_changed(const char *path, UiFileStamp *prev) {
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

void ui_theme_path(char *out, size_t cap) {
    std::snprintf(out, cap, "%s/ui_theme.ini", ps2_android_external_dir());
}

void write_default_theme_file(const char *path) {
    FILE *f = std::fopen(path, "w");
    if (!f) return;
    const MobileTheme &t = g_theme;
    char c_bg[16], c_sb[16], c_card[16], c_ch[16], c_acc[16], c_adim[16];
    char c_brd[16], c_txt[16], c_tdim[16], c_warn[16], c_dng[16];
    format_hex_rgba(t.col_bg,         c_bg,   sizeof(c_bg));
    format_hex_rgba(t.col_sidebar,    c_sb,   sizeof(c_sb));
    format_hex_rgba(t.col_card,       c_card, sizeof(c_card));
    format_hex_rgba(t.col_card_hover, c_ch,   sizeof(c_ch));
    format_hex_rgba(t.col_accent,     c_acc,  sizeof(c_acc));
    format_hex_rgba(t.col_accent_dim, c_adim, sizeof(c_adim));
    format_hex_rgba(t.col_border,     c_brd,  sizeof(c_brd));
    format_hex_rgba(t.col_text,       c_txt,  sizeof(c_txt));
    format_hex_rgba(t.col_text_dim,   c_tdim, sizeof(c_tdim));
    format_hex_rgba(t.col_warn,       c_warn, sizeof(c_warn));
    format_hex_rgba(t.col_danger,     c_dng,  sizeof(c_dng));

    std::fprintf(f,
        "# AC5 Android Port - Live UI Theme & Layout Config\n"
        "# Edit and adb push to reload immediately while Settings menu is open.\n\n"
        "window_w_pct   = %.3f\n"
        "window_h_pct   = %.3f\n"
        "sidebar_w      = %.1f\n"
        "header_h       = %.1f\n"
        "nav_btn_h      = %.1f\n"
        "ctrl_h         = %.1f\n"
        "font_scale     = %.3f\n"
        "ui_density     = %.3f\n"
        "window_pad_x   = %.1f\n"
        "window_pad_y   = %.1f\n"
        "frame_pad_x    = %.1f\n"
        "frame_pad_y    = %.1f\n"
        "item_space_x   = %.1f\n"
        "item_space_y   = %.1f\n"
        "rounding       = %.1f\n"
        "frame_rounding = %.1f\n"
        "grab_min_size  = %.1f\n"
        "scrollbar_size = %.1f\n"
        "border_size    = %.2f\n"
        "bg_alpha       = %.3f\n"
        "backdrop_alpha = %.3f\n\n"
        "col_bg         = %s\n"
        "col_sidebar    = %s\n"
        "col_card       = %s\n"
        "col_card_hover = %s\n"
        "col_accent     = %s\n"
        "col_accent_dim = %s\n"
        "col_border     = %s\n"
        "col_text       = %s\n"
        "col_text_dim   = %s\n"
        "col_warn       = %s\n"
        "col_danger     = %s\n",
        (double)t.window_w_pct, (double)t.window_h_pct,
        (double)t.sidebar_w, (double)t.header_h, (double)t.nav_btn_h, (double)t.ctrl_h,
        (double)t.font_scale, (double)t.ui_density,
        (double)t.window_pad_x, (double)t.window_pad_y,
        (double)t.frame_pad_x, (double)t.frame_pad_y,
        (double)t.item_space_x, (double)t.item_space_y,
        (double)t.rounding, (double)t.frame_rounding,
        (double)t.grab_min_size, (double)t.scrollbar_size,
        (double)t.border_size, (double)t.bg_alpha, (double)t.backdrop_alpha,
        c_bg, c_sb, c_card, c_ch, c_acc, c_adim, c_brd, c_txt, c_tdim, c_warn, c_dng);
    std::fclose(f);
}

bool load_theme_file(const char *path) {
    FILE *f = std::fopen(path, "r");
    if (!f) return false;
    MobileTheme t;
    char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        char *semi = std::strchr(line, ';');
        if (semi) *semi = 0;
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
        auto fv = [&]() { return std::strtof(val, nullptr); };
        if      (std::strcmp(key, "window_w_pct") == 0)   t.window_w_pct   = std::clamp(fv(), 0.45f, 0.99f);
        else if (std::strcmp(key, "window_h_pct") == 0)   t.window_h_pct   = std::clamp(fv(), 0.45f, 0.99f);
        else if (std::strcmp(key, "sidebar_w") == 0)      t.sidebar_w      = std::clamp(fv(), 90.0f, 360.0f);
        else if (std::strcmp(key, "header_h") == 0)       t.header_h       = std::clamp(fv(), 32.0f, 110.0f);
        else if (std::strcmp(key, "nav_btn_h") == 0)      t.nav_btn_h      = std::clamp(fv(), 28.0f, 90.0f);
        else if (std::strcmp(key, "ctrl_h") == 0)         t.ctrl_h         = std::clamp(fv(), 26.0f, 80.0f);
        else if (std::strcmp(key, "font_scale") == 0)     t.font_scale     = std::clamp(fv(), 0.45f, 2.20f);
        else if (std::strcmp(key, "ui_density") == 0)     t.ui_density     = std::clamp(fv(), 0.0f, 4.0f);
        else if (std::strcmp(key, "window_pad_x") == 0)   t.window_pad_x   = std::clamp(fv(), 4.0f, 48.0f);
        else if (std::strcmp(key, "window_pad_y") == 0)   t.window_pad_y   = std::clamp(fv(), 4.0f, 48.0f);
        else if (std::strcmp(key, "frame_pad_x") == 0)    t.frame_pad_x    = std::clamp(fv(), 3.0f, 32.0f);
        else if (std::strcmp(key, "frame_pad_y") == 0)    t.frame_pad_y    = std::clamp(fv(), 2.0f, 24.0f);
        else if (std::strcmp(key, "item_space_x") == 0)   t.item_space_x   = std::clamp(fv(), 2.0f, 32.0f);
        else if (std::strcmp(key, "item_space_y") == 0)   t.item_space_y   = std::clamp(fv(), 2.0f, 32.0f);
        else if (std::strcmp(key, "rounding") == 0)       t.rounding       = std::clamp(fv(), 0.0f, 24.0f);
        else if (std::strcmp(key, "frame_rounding") == 0) t.frame_rounding = std::clamp(fv(), 0.0f, 20.0f);
        else if (std::strcmp(key, "grab_min_size") == 0)  t.grab_min_size  = std::clamp(fv(), 8.0f, 44.0f);
        else if (std::strcmp(key, "scrollbar_size") == 0) t.scrollbar_size = std::clamp(fv(), 6.0f, 32.0f);
        else if (std::strcmp(key, "border_size") == 0)    t.border_size    = std::clamp(fv(), 0.0f, 4.0f);
        else if (std::strcmp(key, "bg_alpha") == 0)       t.bg_alpha       = std::clamp(fv(), 0.25f, 1.0f);
        else if (std::strcmp(key, "backdrop_alpha") == 0) t.backdrop_alpha = std::clamp(fv(), 0.0f, 0.95f);
        else if (std::strcmp(key, "col_bg") == 0)         parse_hex_rgba(val, &t.col_bg);
        else if (std::strcmp(key, "col_sidebar") == 0)    parse_hex_rgba(val, &t.col_sidebar);
        else if (std::strcmp(key, "col_card") == 0)       parse_hex_rgba(val, &t.col_card);
        else if (std::strcmp(key, "col_card_hover") == 0) parse_hex_rgba(val, &t.col_card_hover);
        else if (std::strcmp(key, "col_accent") == 0)     parse_hex_rgba(val, &t.col_accent);
        else if (std::strcmp(key, "col_accent_dim") == 0) parse_hex_rgba(val, &t.col_accent_dim);
        else if (std::strcmp(key, "col_border") == 0)     parse_hex_rgba(val, &t.col_border);
        else if (std::strcmp(key, "col_text") == 0)       parse_hex_rgba(val, &t.col_text);
        else if (std::strcmp(key, "col_text_dim") == 0)   parse_hex_rgba(val, &t.col_text_dim);
        else if (std::strcmp(key, "col_warn") == 0)       parse_hex_rgba(val, &t.col_warn);
        else if (std::strcmp(key, "col_danger") == 0)     parse_hex_rgba(val, &t.col_danger);
    }
    std::fclose(f);
    g_theme = t;
    return true;
}

void mobile_section(const char *title) {
    ImGui::Spacing();
    ImGui::TextColored(g_theme.col_accent, "%s", title);
    ImGui::Separator();
    ImGui::Spacing();
}

void mobile_hint(const char *text) {
    ImGui::PushStyleColor(ImGuiCol_Text, g_theme.col_text_dim);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
    ImGui::Spacing();
}

float control_text_scale() {
    return std::clamp(ps2_cfg.ui_scale * g_theme.font_scale, 0.85f, 1.45f);
}

void mobile_tab_quick(const ps2_ui_viewport &vp) {
    float dpi = vp.dpi;
    float text_k = control_text_scale();
    ImGuiStyle &st = ImGui::GetStyle();
    float avail_w = ImGui::GetContentRegionAvail().x;
    float avail_dp = avail_w / std::max(0.4f, dpi);

    mobile_section("GRAPHICS PRESET");
    int cols = (avail_dp >= 390.0f) ? 4 : 2;
    float card_w = (avail_w - st.ItemSpacing.x * (cols - 1)) / (float)cols;
    float card_h = g_theme.ctrl_h * dpi * text_k * (cols == 4 ? 1.32f : 1.12f);
    for (int i = PS2_PRESET_LOW; i <= PS2_PRESET_ULTRA; i++) {
        bool sel = (ps2_cfg.preset == i);
        if (sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, g_theme.col_accent_dim);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, g_theme.col_accent_dim);
            ImGui::PushStyleColor(ImGuiCol_Border, g_theme.col_accent);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2.0f * dpi);
        }
        if (ImGui::Button(ps2_ui_presets[i].name, ImVec2(card_w, card_h))) {
            ps2_settings_apply_preset(&ps2_cfg, i);
            ps2_ui_shared_changed(PS2_CFG_SAMPLER);
        }
        if (sel) {
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(3);
        }
        int col_idx = i % cols;
        if (col_idx < cols - 1 && i < PS2_PRESET_ULTRA) ImGui::SameLine();
    }
    ImGui::Spacing();
    if (ps2_cfg.preset == PS2_PRESET_CUSTOM)
        mobile_hint("Custom preset active (individual tweaks on Graphics/Display).");
    else
        mobile_hint(ps2_ui_presets[ps2_cfg.preset].blurb);

    mobile_section("QUICK TOGGLES");
    ps2_ui_shared_internal_res_control();
    ImGui::Spacing();

    bool ws = ps2_cfg.widescreen != 0;
    if (ImGui::Checkbox("Widescreen Patch (16:9)", &ws)) {
        ps2_cfg.widescreen = ws;
        if (ws && ps2_cfg.aspect == PS2_ASPECT_4_3) ps2_cfg.aspect = PS2_ASPECT_AUTO;
        ps2_ui_shared_changed(0);
    }
    bool fps = ps2_cfg.show_fps != 0;
    if (ImGui::Checkbox("Show FPS Counter", &fps)) {
        ps2_cfg.show_fps = fps;
        ps2_ui_shared_changed(0);
    }
    bool plog = ps2_cfg.perf_log != 0;
    if (ImGui::Checkbox("Auto-Record Perf Log (JSON)", &plog)) {
        ps2_cfg.perf_log = plog;
        ps2_ui_shared_changed(0);
    }
    {
        int rec = 0, secs = 0;
        char st_buf[64] = {0}, fn_buf[160] = {0};
        ps2_agent_perf_log_status(&rec, st_buf, (int)sizeof(st_buf), &secs, fn_buf, (int)sizeof(fn_buf));
        if (rec) {
            char msg[260];
            std::snprintf(msg, sizeof(msg), "Recording %s (%ds) -> perf_logs/%s", st_buf, secs, fn_buf);
            mobile_hint(msg);
        } else if (plog) {
            mobile_hint("Armed: auto-logs per-second CPU/GPU JSON on mission/3D/FMV entry -> perf_logs/");
        } else {
            mobile_hint("Saves per-second CPU, JIT & Vulkan GPU JSON logs to perf_logs/STATE_DATE.json");
        }
    }
    bool touch_on = ps2_touch_enabled() != 0;
    if (ImGui::Checkbox("On-Screen Touch Controls", &touch_on)) {
        ps2_touch_set_enabled(touch_on ? 1 : 0);
    }
    if (touch_on) {
        float cfg_w = std::min(avail_w, 290.0f * dpi);
        ImGui::PushStyleColor(ImGuiCol_Button, g_theme.col_accent_dim);
        if (ImGui::Button("Configure Touch Layout", ImVec2(cfg_w, g_theme.ctrl_h * dpi * text_k))) {
            g_mobile_tab = 3;
            ps2_touch_editor_enter();
        }
        ImGui::PopStyleColor();
    }

    mobile_section("SYSTEM");
    float btn_h = g_theme.ctrl_h * dpi * text_k;
    float reset_w = std::min(ImGui::GetContentRegionAvail().x, 280.0f * dpi);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(g_theme.col_danger.x * 0.55f,
                                                  g_theme.col_danger.y * 0.55f,
                                                  g_theme.col_danger.z * 0.55f, 1.0f));
    if (ImGui::Button("Reset All Settings to Defaults", ImVec2(reset_w, btn_h))) {
        ImGui::OpenPopup("Reset Settings?");
    }
    ImGui::PopStyleColor();

    ImVec2 vp_ctr(vp.x + vp.w * 0.5f, vp.y + vp.h * 0.5f);
    ImGui::SetNextWindowPos(vp_ctr, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Reset Settings?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Restore all graphics, display and controller settings?");
        ImGui::Spacing();
        float mbw = std::min(120.0f * dpi, vp.w * 0.34f);
        if (ImGui::Button("Reset", ImVec2(mbw, btn_h))) {
            ps2_settings_defaults(&ps2_cfg);
            ps2_ui_shared_changed(PS2_CFG_SWAPCHAIN | PS2_CFG_WINDOW | PS2_CFG_SAMPLER | PS2_CFG_FPS);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(mbw, btn_h))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void mobile_tab_display() {
    mobile_section("SCREEN & ASPECT");
    ps2_ui_shared_aspect_controls();
    ps2_ui_shared_widescreen_control();

    bool is = ps2_cfg.integer_scale != 0;
    if (ImGui::Checkbox("Integer Scaling", &is)) { ps2_cfg.integer_scale = is; ps2_ui_shared_changed(0); }
    static const char *const SCALE[] = {
        "Nearest (Exact Pixels)", "Bilinear (Smooth)", "Sharp Bilinear (Crisp)",
    };
    ImGui::TextUnformatted("Scaling Filter");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::Combo("##scaling_filter", &ps2_cfg.scale_filter, SCALE, 3)) ps2_ui_shared_gfx_changed(0);

    mobile_section("PRESENTATION & INTERFACE");
    ps2_ui_shared_present_controls();
    bool fps = ps2_cfg.show_fps != 0;
    if (ImGui::Checkbox("Show FPS Counter", &fps)) { ps2_cfg.show_fps = fps; ps2_ui_shared_changed(0); }
    bool plog = ps2_cfg.perf_log != 0;
    if (ImGui::Checkbox("Auto-Record Perf Log (JSON)", &plog)) { ps2_cfg.perf_log = plog; ps2_ui_shared_changed(0); }
    {
        int rec = 0, secs = 0;
        char st_buf[64] = {0}, fn_buf[160] = {0};
        ps2_agent_perf_log_status(&rec, st_buf, (int)sizeof(st_buf), &secs, fn_buf, (int)sizeof(fn_buf));
        if (rec) {
            char msg[260];
            std::snprintf(msg, sizeof(msg), "Recording %s (%ds) -> perf_logs/%s", st_buf, secs, fn_buf);
            mobile_hint(msg);
        } else if (plog) {
            mobile_hint("Armed: auto-logs per-second CPU/GPU JSON on mission/3D/FMV entry -> perf_logs/");
        } else {
            mobile_hint("Saves per-second CPU, JIT & Vulkan GPU JSON logs to perf_logs/STATE_DATE.json");
        }
    }
    ImGui::TextUnformatted("Menu Text Scale");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderFloat("##ui_scale", &ps2_cfg.ui_scale, 0.75f, 1.85f, "%.2fx")) ps2_ui_shared_changed(0);
}

void mobile_tab_graphics(const ps2_ui_viewport &vp) {
    float dpi = vp.dpi;
    float text_k = control_text_scale();

    mobile_section("RENDERING RESOLUTION");
    ps2_ui_shared_internal_res_control();

    mobile_section("TEXTURE & FRAME FILTERING");
    static const char *const TF[] = {
        "Game Default (Accurate)", "Force Nearest (Pixelated)", "Force Bilinear (Smooth)",
    };
    ImGui::TextUnformatted("Texture Filtering");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::Combo("##tex_filter", &ps2_cfg.tex_filter, TF, 3)) ps2_ui_shared_gfx_changed(0);

    static const int AF_VALUES[] = { 0, 2, 4, 8, 16 };
    static const char *const AF[] = { "Off", "2x", "4x", "8x", "16x" };
    int idx = 0;
    for (int i = 0; i < 5; i++)
        if (AF_VALUES[i] == ps2_cfg.anisotropy) idx = i;
    bool unsupported = ps2_ui_g_max_aniso < 2.0f;
    if (unsupported) ImGui::BeginDisabled();
    ImGui::TextUnformatted("Anisotropic Filtering");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##aniso", AF[idx])) {
        for (int i = 0; i < 5; i++) {
            if (AF_VALUES[i] > 0 && (float)AF_VALUES[i] > ps2_ui_g_max_aniso) continue;
            if (ImGui::Selectable(AF[i], i == idx)) {
                ps2_cfg.anisotropy = AF_VALUES[i];
                ps2_ui_shared_gfx_changed(PS2_CFG_SAMPLER);
            }
        }
        ImGui::EndCombo();
    }
    if (unsupported) ImGui::EndDisabled();

    bool di = ps2_cfg.deinterlace != 0;
    if (ImGui::Checkbox("Deinterlace Fields", &di)) { ps2_cfg.deinterlace = di; ps2_ui_shared_gfx_changed(0); }
    bool fx = ps2_cfg.fxaa != 0;
    if (ImGui::Checkbox("FXAA Anti-Aliasing", &fx)) { ps2_cfg.fxaa = fx; ps2_ui_shared_gfx_changed(0); }
    ImGui::TextUnformatted("Sharpening");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderFloat("##sharpen", &ps2_cfg.sharpen, 0.0f, 1.0f, "%.2f")) ps2_ui_shared_gfx_changed(0);

    mobile_section("COLOUR GRADING");
    bool c = false;
    ImGui::TextUnformatted("Brightness");
    ImGui::SetNextItemWidth(-FLT_MIN);
    c |= ImGui::SliderFloat("##brightness", &ps2_cfg.brightness, -0.5f, 0.5f, "%+.2f");
    ImGui::TextUnformatted("Contrast");
    ImGui::SetNextItemWidth(-FLT_MIN);
    c |= ImGui::SliderFloat("##contrast",   &ps2_cfg.contrast,    0.5f, 1.5f, "%.2f");
    ImGui::TextUnformatted("Gamma");
    ImGui::SetNextItemWidth(-FLT_MIN);
    c |= ImGui::SliderFloat("##gamma",      &ps2_cfg.gamma,       0.5f, 2.0f, "%.2f");
    ImGui::TextUnformatted("Saturation");
    ImGui::SetNextItemWidth(-FLT_MIN);
    c |= ImGui::SliderFloat("##saturation", &ps2_cfg.saturation,  0.0f, 2.0f, "%.2f");
    if (c) ps2_ui_shared_changed(0);
    float rcol_w = std::min(ImGui::GetContentRegionAvail().x, 180.0f * dpi);
    if (ImGui::Button("Reset Colour", ImVec2(rcol_w, g_theme.ctrl_h * dpi * text_k))) {
        ps2_cfg.brightness = 0.0f;
        ps2_cfg.contrast = 1.0f;
        ps2_cfg.gamma = 1.0f;
        ps2_cfg.saturation = 1.0f;
        ps2_ui_shared_changed(0);
    }
}

void mobile_tab_touch(const ps2_ui_viewport &vp) {
    float dpi = vp.dpi;
    float text_k = control_text_scale();
    float btn_h = g_theme.ctrl_h * dpi * text_k;
    float avail_w = ImGui::GetContentRegionAvail().x;
    float avail_dp = avail_w / std::max(0.4f, dpi);

    mobile_section("ON-SCREEN TOUCH CONTROLS");
    ImGui::PushStyleColor(ImGuiCol_Button, g_theme.col_accent_dim);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(g_theme.col_accent_dim.x * 1.25f,
                                                          g_theme.col_accent_dim.y * 1.25f,
                                                          g_theme.col_accent_dim.z * 1.25f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, g_theme.col_accent);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.8f * dpi);
    if (ImGui::Button("Configure Touch Layout (Drag & Resize)", ImVec2(-FLT_MIN, btn_h * 1.15f))) {
        ps2_touch_editor_enter();
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
    mobile_hint("Drag, resize, hide, or mirror individual control clusters directly on screen. Auto-saves to touch_layout.ini.");

    int cur_preset = ps2_touch_active_preset();
    ImGui::TextUnformatted("Layout Preset");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##touch_preset", ps2_touch_preset_name(cur_preset))) {
        for (int p = 0; p < PS2_TPRESET_COUNT; p++) {
            if (ImGui::Selectable(ps2_touch_preset_name(p), cur_preset == p)) {
                ps2_touch_apply_preset(p);
            }
        }
        ImGui::EndCombo();
    }

    bool touch_on = ps2_touch_enabled() != 0;
    if (ImGui::Checkbox("Enable Touch Overlay", &touch_on)) {
        ps2_touch_set_enabled(touch_on ? 1 : 0);
    }

    float alpha = ps2_touch_opacity();
    ImGui::TextUnformatted("Overlay Opacity");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderFloat("##touch_opacity", &alpha, 0.15f, 0.95f, "%.2f")) {
        ps2_touch_set_opacity(alpha);
    }

    float gscale = ps2_touch_global_scale();
    ImGui::TextUnformatted("Global Button Scale");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderFloat("##touch_gscale", &gscale, 0.65f, 1.45f, "%.2fx")) {
        ps2_touch_set_global_scale(gscale);
    }

    mobile_section("FLIGHT ERGONOMICS");
    bool float_st = ps2_touch_floating_sticks() != 0;
    if (ImGui::Checkbox("Floating Analog Stick Origin", &float_st)) {
        ps2_touch_set_floating_sticks(float_st ? 1 : 0);
    }
    bool diag_dp = ps2_touch_dpad_diagonal() != 0;
    if (ImGui::Checkbox("8-Way Diagonal D-Pad Slide", &diag_dp)) {
        ps2_touch_set_dpad_diagonal(diag_dp ? 1 : 0);
    }

    mobile_section("LAYOUT STATUS & HOT-PATCH");
    ps2_touch_validation val;
    ps2_touch_validate_layout(&val);
    if (val.valid) {
        ImGui::TextColored(g_theme.col_accent, "Layout Validation: OK (0 overlaps, 0 out-of-bounds)");
    } else {
        ImGui::TextColored(g_theme.col_warn, "Layout Warning: %d overlap(s), %d out-of-bounds",
                           val.overlap_count, val.out_of_bounds_count);
    }

    if (avail_dp >= 340.0f) {
        float half_w = (avail_w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        if (ImGui::Button("Reload touch_layout.ini", ImVec2(half_w, btn_h))) {
            ps2_touch_reload_now();
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset Default Layout", ImVec2(half_w, btn_h))) {
            ps2_touch_reset_layout();
        }
    } else {
        if (ImGui::Button("Reload touch_layout.ini", ImVec2(-FLT_MIN, btn_h))) {
            ps2_touch_reload_now();
        }
        if (ImGui::Button("Reset Default Layout", ImVec2(-FLT_MIN, btn_h))) {
            ps2_touch_reset_layout();
        }
    }

    ImGui::Spacing();
    ImGui::TextDisabled("Viewport: %s  |  Safe Insets L%.0f T%.0f R%.0f B%.0f",
                        vp.label, (double)vp.safe_l, (double)vp.safe_t,
                        (double)vp.safe_r, (double)vp.safe_b);
    ImGui::TextDisabled("Hot-reloads: ui_theme.ini (%d)  |  touch_layout.ini (%d)",
                        g_theme_reload_count, ps2_touch_reload_count());
}

void mobile_tab_gamepad(const ps2_ui_viewport &vp) {
    float dpi = vp.dpi;
    float text_k = control_text_scale();
    float btn_h = g_theme.ctrl_h * dpi * text_k;
    float avail_w = ImGui::GetContentRegionAvail().x;

    mobile_section("PHYSICAL CONTROLLER");
    SDL_Gamepad *cur = ps2_video_gamepad();
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    const char *preview = cur ? SDL_GetGamepadName(cur) : "No controller connected";
    if (!preview) preview = "Controller";
    ImGui::TextUnformatted("Active Gamepad");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##gamepad", preview)) {
        for (int i = 0; ids && i < n; i++) {
            const char *name = SDL_GetGamepadNameForID(ids[i]);
            char label[192];
            snprintf(label, sizeof label, "%s##%u", name ? name : "Controller", (unsigned)ids[i]);
            bool sel = cur && SDL_GetGamepadID(cur) == ids[i];
            if (ImGui::Selectable(label, sel)) ps2_video_select_gamepad(ids[i]);
        }
        ImGui::EndCombo();
    }
    SDL_free(ids);

    bool block = ps2_cfg.block_input_in_menu != 0;
    if (ImGui::Checkbox("Pause game input while Settings is open", &block)) {
        ps2_cfg.block_input_in_menu = block;
        ps2_ui_shared_changed(0);
    }

    mobile_section("ANALOG STICKS & TRIGGERS");
    static const char *const INVERT[] = {
        "Normal", "Invert Left/Right", "Invert Up/Down", "Invert Both Axes",
    };
    bool ch = false;
    ch |= ps2_ui_shared_slider_pct("Stick Dead Zone", &ps2_cfg.deadzone, 0.0f, 1.0f);
    ch |= ps2_ui_shared_slider_pct("Stick Sensitivity", &ps2_cfg.axis_scale, 0.01f, 2.0f);
    ch |= ps2_ui_shared_slider_pct("Trigger Dead Zone", &ps2_cfg.button_deadzone, 0.0f, 1.0f);
    ImGui::TextUnformatted("Invert Left Stick");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ch |= ImGui::Combo("##invert_l", &ps2_cfg.invert[0], INVERT, 4);
    ImGui::TextUnformatted("Invert Right Stick");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ch |= ImGui::Combo("##invert_r", &ps2_cfg.invert[1], INVERT, 4);
    float rana_w = std::min(avail_w, 230.0f * dpi);
    if (ImGui::Button("Reset Analog Defaults", ImVec2(rana_w, btn_h))) {
        ps2_settings d;
        ps2_settings_defaults(&d);
        ps2_cfg.deadzone = d.deadzone;
        ps2_cfg.axis_scale = d.axis_scale;
        ps2_cfg.button_deadzone = d.button_deadzone;
        ps2_cfg.invert[0] = d.invert[0];
        ps2_cfg.invert[1] = d.invert[1];
        ch = true;
    }
    if (ch) ps2_ui_shared_changed(0);

    float view = std::clamp((avail_w - ImGui::GetStyle().ItemSpacing.x * 2.0f) * 0.44f,
                            84.0f * dpi, 165.0f * dpi);
    if (ImGui::BeginTable("sticks", 2, ImGuiTableFlags_SizingFixedFit)) {
        for (int s = 0; s < 2; s++) {
            ImGui::TableNextColumn();
            ImGui::PushID(s);
            ImGui::TextUnformatted(s ? "Right Stick" : "Left Stick");
            ps2_ui_shared_stick_view(s, view);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    mobile_section("CONTROLLER REBINDING");
    float rbind_w = std::min(avail_w, 250.0f * dpi);
    if (ImGui::Button("Reset Controller Bindings", ImVec2(rbind_w, btn_h))) {
        ps2_settings_default_bindings(&ps2_cfg, 0, 1);
        ps2_ui_shared_changed(0);
    }
    ps2_ui_shared_binding_table(true);
}

} /* namespace */

void ps2_ui_mobile_init(SDL_Window *window, float base_dpi) {
    (void)window;
    (void)base_dpi;
    ImGuiIO &io = ImGui::GetIO();
    static const char *const FONT_PATHS[] = {
        "/system/fonts/Roboto-Medium.ttf",
        "/system/fonts/Roboto-Regular.ttf",
        "/system/fonts/DroidSans.ttf",
    };
    bool font_loaded = false;
    for (const char *fp : FONT_PATHS) {
        struct stat fst;
        if (stat(fp, &fst) == 0 && io.Fonts->AddFontFromFileTTF(fp, 17.0f) != nullptr) {
            ps2_log("ui: loaded font %s", fp);
            font_loaded = true;
            break;
        }
    }
    if (!font_loaded) {
        io.Fonts->AddFontDefault();
        ps2_log("ui: using ImGui default font");
    }

    char path[1200];
    ui_theme_path(path, sizeof(path));
    struct stat tst;
    if (stat(path, &tst) != 0) {
        write_default_theme_file(path);
    } else {
        load_theme_file(path);
    }
    g_theme_stamp = UiFileStamp();
    ui_stamp_changed(path, &g_theme_stamp);

    std::snprintf(path, sizeof(path), "%s/live_settings.ini", ps2_android_external_dir());
    g_settings_stamp = UiFileStamp();
    ui_stamp_changed(path, &g_settings_stamp);
}

float ps2_ui_mobile_effective_dpi(void) {
    if (g_theme.ui_density > 0.35f)
        return std::clamp(g_theme.ui_density, 0.5f, 4.0f);
    ps2_ui_viewport vp;
    ps2_ui_mobile_compute_viewport(&vp);
    return vp.dpi > 0.2f ? vp.dpi : ps2_ui_g_dpi;
}

void ps2_ui_mobile_compute_viewport(ps2_ui_viewport *out) {
    if (!out) return;
    float host_w = 1280.0f, host_h = 720.0f;
    if (ImGui::GetCurrentContext()) {
        ImVec2 ds = ImGui::GetIO().DisplaySize;
        if (ds.x > 1.0f && ds.y > 1.0f) {
            host_w = ds.x;
            host_h = ds.y;
        }
    } else if (ps2_ui_g_window) {
        int pw = 0, ph = 0;
        SDL_GetWindowSizeInPixels(ps2_ui_g_window, &pw, &ph);
        if (pw > 0 && ph > 0) { host_w = (float)pw; host_h = (float)ph; }
    }

    float base_dpi = (g_theme.ui_density > 0.35f)
        ? std::clamp(g_theme.ui_density, 0.5f, 4.0f)
        : ps2_ui_g_dpi;

    if (g_sim_vp.active && g_sim_vp.w >= 200.0f && g_sim_vp.h >= 200.0f) {
        float fit = std::min(1.0f, std::min((host_w * 0.94f) / g_sim_vp.w,
                                            (host_h * 0.92f) / g_sim_vp.h));
        out->w = g_sim_vp.w * fit;
        out->h = g_sim_vp.h * fit;
        out->x = (host_w - out->w) * 0.5f;
        out->y = (host_h - out->h) * 0.5f;
        float sim_dpi = g_sim_vp.dpi > 0.4f ? g_sim_vp.dpi : base_dpi;
        out->dpi = std::max(0.65f, sim_dpi * fit);
        out->dp_w = g_sim_vp.w / sim_dpi;
        out->dp_h = g_sim_vp.h / sim_dpi;
        float sim_aspect = out->w / std::max(1.0f, out->h);
        out->safe_l = (sim_aspect > 1.90f) ? (28.0f * out->dpi) : 0.0f;
        out->safe_r = (sim_aspect > 1.90f) ? (28.0f * out->dpi) : 0.0f;
        out->safe_t = (out->dp_w < 580.0f) ? (24.0f * out->dpi) : 0.0f;
        out->safe_b = (out->dp_w < 580.0f) ? (16.0f * out->dpi) : 0.0f;
        out->simulated = 1;
        std::snprintf(out->label, sizeof(out->label), "%.0fx%.0f (%.0fx%.0fdp @ %.2fx)",
                      (double)g_sim_vp.w, (double)g_sim_vp.h,
                      (double)out->dp_w, (double)out->dp_h, (double)sim_dpi);
    } else {
        int il = 0, it = 0, ir = 0, ib = 0;
        ps2_android_get_safe_insets(&il, &it, &ir, &ib);
        out->x = 0.0f;
        out->y = 0.0f;
        out->w = host_w;
        out->h = host_h;
        out->dpi = base_dpi;
        out->dp_w = host_w / base_dpi;
        out->dp_h = host_h / base_dpi;
        out->safe_l = (float)il;
        out->safe_t = (float)it;
        out->safe_r = (float)ir;
        out->safe_b = (float)ib;
        out->simulated = 0;
        std::snprintf(out->label, sizeof(out->label), "%.0fx%.0f (%.0fx%.0fdp)",
                      (double)host_w, (double)host_h,
                      (double)out->dp_w, (double)out->dp_h);
    }

    if (out->dp_h < 500.0f)
        out->breakpoint = PS2_UI_BP_COMPACT_LANDSCAPE;
    else
        out->breakpoint = PS2_UI_BP_TABLET;
}

void ps2_ui_mobile_apply_style(const ps2_ui_viewport *vp_in) {
    ps2_ui_viewport vp;
    if (vp_in) vp = *vp_in;
    else ps2_ui_mobile_compute_viewport(&vp);

    ImGui::GetStyle() = ImGuiStyle();
    ImGui::StyleColorsDark();

    ImGuiStyle &s = ImGui::GetStyle();
    const MobileTheme &t = g_theme;
    const float dpi = vp.dpi > 0.2f ? vp.dpi : 1.0f;
    const bool compact_h = (vp.dp_h < 500.0f);
    const float pad_scale = compact_h ? 0.72f : 1.0f;

    s.WindowRounding    = t.rounding * pad_scale;
    s.ChildRounding     = t.rounding * 0.8f * pad_scale;
    s.FrameRounding     = t.frame_rounding * pad_scale;
    s.PopupRounding     = t.rounding * 0.8f;
    s.GrabRounding      = t.frame_rounding * pad_scale;
    s.TabRounding       = t.frame_rounding;
    s.ScrollbarRounding = t.scrollbar_size * 0.5f;

    s.WindowPadding    = ImVec2(t.window_pad_x * pad_scale, t.window_pad_y * pad_scale);
    s.FramePadding     = ImVec2(t.frame_pad_x * pad_scale, t.frame_pad_y * pad_scale);
    s.ItemSpacing      = ImVec2(t.item_space_x * pad_scale, t.item_space_y * pad_scale);
    s.ItemInnerSpacing = ImVec2(8.0f * pad_scale, 6.0f * pad_scale);
    s.GrabMinSize      = t.grab_min_size * (compact_h ? 0.85f : 1.0f);
    s.ScrollbarSize    = t.scrollbar_size * (compact_h ? 0.85f : 1.0f);
    s.WindowBorderSize = t.border_size;
    s.ChildBorderSize  = 1.0f;
    s.PopupBorderSize  = t.border_size;
    s.SeparatorTextBorderSize = 2.0f;

    ImVec4 *c = s.Colors;
    ImVec4 win_bg = t.col_bg;
    win_bg.w = t.bg_alpha;
    ImVec4 card_active(
        std::min(1.0f, t.col_card_hover.x * 1.18f),
        std::min(1.0f, t.col_card_hover.y * 1.18f),
        std::min(1.0f, t.col_card_hover.z * 1.18f),
        1.0f);

    c[ImGuiCol_Text]                 = t.col_text;
    c[ImGuiCol_TextDisabled]         = t.col_text_dim;
    c[ImGuiCol_WindowBg]             = win_bg;
    c[ImGuiCol_ChildBg]              = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_PopupBg]              = ImVec4(t.col_bg.x * 1.05f, t.col_bg.y * 1.05f, t.col_bg.z * 1.05f, 0.98f);
    c[ImGuiCol_Border]               = t.col_border;
    c[ImGuiCol_Separator]            = ImVec4(t.col_border.x, t.col_border.y, t.col_border.z, 0.45f);
    c[ImGuiCol_FrameBg]              = t.col_card;
    c[ImGuiCol_FrameBgHovered]       = t.col_card_hover;
    c[ImGuiCol_FrameBgActive]        = t.col_accent_dim;
    c[ImGuiCol_TitleBg]              = t.col_sidebar;
    c[ImGuiCol_TitleBgActive]        = t.col_accent_dim;
    c[ImGuiCol_Button]               = t.col_card;
    c[ImGuiCol_ButtonHovered]        = t.col_card_hover;
    c[ImGuiCol_ButtonActive]         = t.col_accent_dim;
    c[ImGuiCol_Header]               = t.col_accent_dim;
    c[ImGuiCol_HeaderHovered]        = t.col_card_hover;
    c[ImGuiCol_HeaderActive]         = card_active;
    c[ImGuiCol_CheckMark]            = t.col_accent;
    c[ImGuiCol_SliderGrab]           = t.col_accent;
    c[ImGuiCol_SliderGrabActive]     = ImVec4(std::min(1.0f, t.col_accent.x + 0.15f),
                                              std::min(1.0f, t.col_accent.y + 0.12f),
                                              std::min(1.0f, t.col_accent.z + 0.15f), 1.0f);
    c[ImGuiCol_ScrollbarBg]          = ImVec4(t.col_sidebar.x, t.col_sidebar.y, t.col_sidebar.z, 0.55f);
    c[ImGuiCol_ScrollbarGrab]        = t.col_border;
    c[ImGuiCol_ScrollbarGrabHovered] = t.col_accent;
    c[ImGuiCol_ScrollbarGrabActive]  = t.col_accent;
    c[ImGuiCol_PlotHistogram]        = t.col_accent;
    c[ImGuiCol_NavCursor]            = t.col_accent;
    c[ImGuiCol_TextSelectedBg]       = ImVec4(t.col_accent.x, t.col_accent.y, t.col_accent.z, 0.30f);

    s.ScaleAllSizes(dpi);
    s.FontScaleDpi = dpi;
    g_style_last_w = vp.w;
    g_style_last_h = vp.h;
    g_style_last_dpi = dpi;
}

void ps2_ui_mobile_sync_style(const ps2_ui_viewport *vp) {
    if (!vp) return;
    if (std::fabs(vp->w - g_style_last_w) > 1.0f ||
        std::fabs(vp->h - g_style_last_h) > 1.0f ||
        std::fabs(vp->dpi - g_style_last_dpi) > 0.02f) {
        ps2_ui_mobile_apply_style(vp);
    }
}

float ps2_ui_mobile_font_scale(const ps2_ui_viewport *vp) {
    if (!vp) return ps2_cfg.ui_scale * g_theme.font_scale;
    bool compact_h = (vp->dp_h < 500.0f);
    float adaptive_font = compact_h ? 0.88f : 1.0f;
    return ps2_cfg.ui_scale * g_theme.font_scale * adaptive_font;
}

int ps2_ui_mobile_exec_command(const char *raw_line) {
    if (!raw_line) return 0;
    char buf[192];
    std::snprintf(buf, sizeof(buf), "%s", raw_line);
    char *cmd = trim_inplace(buf);
    if (!*cmd || *cmd == '#' || *cmd == ';') return 0;

    ps2_log("live: cmd '%s'", cmd);
    if (std::strcmp(cmd, "menu open") == 0) {
        ps2_ui_set_visible(1);
    } else if (std::strcmp(cmd, "menu close") == 0) {
        ps2_ui_set_visible(0);
    } else if (std::strcmp(cmd, "menu toggle") == 0) {
        ps2_ui_set_visible(!ps2_ui_visible());
    } else if (std::strncmp(cmd, "menu tab ", 9) == 0) {
        int tab = std::atoi(cmd + 9);
        g_mobile_tab = std::clamp(tab, 0, 4);
        ps2_ui_set_visible(1);
    } else if (std::strcmp(cmd, "touch on") == 0) {
        ps2_touch_set_enabled(1);
    } else if (std::strcmp(cmd, "touch off") == 0) {
        ps2_touch_set_enabled(0);
    } else if (std::strcmp(cmd, "fps on") == 0) {
        ps2_cfg.show_fps = 1;
        ps2_ui_shared_changed(0);
    } else if (std::strcmp(cmd, "fps off") == 0) {
        ps2_cfg.show_fps = 0;
        ps2_ui_shared_changed(0);
    } else if (std::strncmp(cmd, "preset ", 7) == 0) {
        int p = std::clamp(std::atoi(cmd + 7), (int)PS2_PRESET_LOW, (int)PS2_PRESET_ULTRA);
        ps2_settings_apply_preset(&ps2_cfg, p);
        ps2_ui_shared_changed(PS2_CFG_SAMPLER);
    } else if (std::strcmp(cmd, "viewport reset") == 0) {
        ps2_ui_mobile_reset_sim_viewport();
    } else if (std::strncmp(cmd, "viewport ", 9) == 0) {
        float w = 0.0f, h = 0.0f, d = 0.0f;
        if (std::sscanf(cmd + 9, "%f %f %f", &w, &h, &d) >= 2 && w >= 200.0f && h >= 200.0f) {
            ps2_ui_mobile_set_sim_viewport(w, h, d);
        } else {
            return 0;
        }
    } else if (std::strcmp(cmd, "reload") == 0) {
        ps2_ui_mobile_force_reload();
        ps2_touch_reload_now();
        char spath[1200];
        std::snprintf(spath, sizeof(spath), "%s/live_settings.ini", ps2_android_external_dir());
        if (ps2_settings_load_file(spath)) {
            ps2_settings_touch(PS2_CFG_SAMPLER | PS2_CFG_SWAPCHAIN | PS2_CFG_FPS | PS2_CFG_SAVE);
            ps2_log("ui: reloaded live_settings.ini");
        }
    } else {
        return 0;
    }
    return 1;
}

void ps2_ui_mobile_poll_hot_files(void) {
    /* Triggered on demand via AGENT_CMD reload (avoids periodic FUSE stat/fopen polling). */
}

void ps2_ui_mobile_draw_menu(const ps2_ui_viewport *vp_ptr) {
    if (!vp_ptr) return;
    const ps2_ui_viewport &vp = *vp_ptr;
    ImGuiIO &io = ImGui::GetIO();
    const float dpi = vp.dpi;
    const MobileTheme &t = g_theme;
    const bool is_compact_h = (vp.breakpoint == PS2_UI_BP_COMPACT_LANDSCAPE);
    const float text_k = control_text_scale();

    if (ImDrawList *bg = ImGui::GetBackgroundDrawList()) {
        ImVec4 bd = t.col_bg;
        bd.w = t.backdrop_alpha;
        bg->AddRectFilled(ImVec2(vp.x, vp.y), ImVec2(vp.x + vp.w, vp.y + vp.h),
                          ImGui::ColorConvertFloat4ToU32(bd));
    }

    float safe_x0 = vp.x + vp.safe_l;
    float safe_y0 = vp.y + vp.safe_t;
    float safe_w = std::max(220.0f * dpi, vp.w - vp.safe_l - vp.safe_r);
    float safe_h = std::max(220.0f * dpi, vp.h - vp.safe_t - vp.safe_b);

    float win_w = is_compact_h
        ? safe_w * 0.95f
        : std::min(safe_w * t.window_w_pct, 1140.0f * dpi);
    float win_h = is_compact_h
        ? safe_h * 0.94f
        : std::min(safe_h * t.window_h_pct, 780.0f * dpi);

    ImVec2 win_sz(win_w, win_h);
    ImVec2 win_ctr(safe_x0 + safe_w * 0.5f, safe_y0 + safe_h * 0.5f);
    ImGui::SetNextWindowSize(win_sz, ImGuiCond_Always);
    ImGui::SetNextWindowPos(win_ctr, ImGuiCond_Always, ImVec2(0.5f, 0.5f));

    const ImGuiWindowFlags win_flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse
                                     | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                                     | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar
                                     | ImGuiWindowFlags_NoScrollWithMouse;

    if (ImGui::Begin("##mobile_settings", nullptr, win_flags)) {
        ImDrawList *wdl = ImGui::GetWindowDrawList();
        ImVec2 wp = ImGui::GetWindowPos();

        float hdr_h = (is_compact_h ? 42.0f : t.header_h) * dpi * std::max(1.0f, text_k * 0.92f);
        float close_w = std::min(108.0f * dpi, win_w * 0.25f);
        float btn_h = std::min(hdr_h - 6.0f * dpi, t.ctrl_h * dpi * text_k);

        ps2_render_info ri;
        ps2_video_render_info(&ri);

        ImVec2 hdr_p0 = ImGui::GetCursorScreenPos();
        wdl->AddRectFilled(hdr_p0, hdr_p0 + ImVec2(5.0f * dpi, hdr_h * 0.72f),
                           ImGui::ColorConvertFloat4ToU32(t.col_accent), 2.5f * dpi);

        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 13.0f * dpi);
        ImGui::BeginGroup();
        ImGui::TextColored(t.col_text, "ACE COMBAT 5");
        ImGui::SameLine();
        ImGui::TextColored(t.col_accent, "SETTINGS");
        if (vp.dp_w >= 430.0f) {
            ImGui::TextDisabled("%.0f FPS  |  %ux (%ux%u)",
                                (double)io.Framerate, ri.scale,
                                ri.guest_w * ri.scale, ri.guest_h * ri.scale);
        } else {
            ImGui::TextDisabled("%.0f FPS  |  %ux", (double)io.Framerate, ri.scale);
        }
        ImGui::EndGroup();

        ImGui::SameLine(ImGui::GetContentRegionMax().x - close_w);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(t.col_danger.x * 0.80f,
                                                      t.col_danger.y * 0.80f,
                                                      t.col_danger.z * 0.80f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t.col_danger);
        if (ImGui::Button("CLOSE", ImVec2(close_w, btn_h))) {
            ps2_ui_set_visible(0);
        }
        ImGui::PopStyleColor(2);

        ImGui::SetCursorScreenPos(ImVec2(wp.x + ImGui::GetStyle().WindowPadding.x,
                                         hdr_p0.y + hdr_h));
        ImGui::Separator();

        static const char *const NAV_LABELS[] = {
            "Quick", "Display", "Graphics", "Touch", "Gamepad"
        };

        float footer_h = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2.0f;
        float body_h = std::max(100.0f, ImGui::GetContentRegionAvail().y - footer_h);

        float nav_w = std::clamp(win_w * 0.21f, 108.0f * dpi, t.sidebar_w * dpi);

        ImGui::PushStyleColor(ImGuiCol_ChildBg, t.col_sidebar);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * dpi, 8.0f * dpi));
        if (ImGui::BeginChild("nav_rail", ImVec2(nav_w, body_h), ImGuiChildFlags_Borders)) {
            float nav_btn_w = ImGui::GetContentRegionAvail().x;
            float fit_btn_h = (ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ItemSpacing.y * 4.0f) / 5.0f;
            float nav_btn_h = std::min(t.nav_btn_h * dpi * text_k, std::max(26.0f * dpi, fit_btn_h));
            ImDrawList *ndl = ImGui::GetWindowDrawList();
            for (int i = 0; i < 5; i++) {
                bool sel = (g_mobile_tab == i);
                if (sel) {
                    ImGui::PushStyleColor(ImGuiCol_Button, t.col_accent_dim);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t.col_accent_dim);
                    ImGui::PushStyleColor(ImGuiCol_Text, t.col_text);
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t.col_card_hover);
                    ImGui::PushStyleColor(ImGuiCol_Text, t.col_text_dim);
                }
                if (ImGui::Button(NAV_LABELS[i], ImVec2(nav_btn_w, nav_btn_h))) {
                    g_mobile_tab = i;
                }
                if (sel) {
                    ImVec2 r0 = ImGui::GetItemRectMin();
                    ImVec2 r1 = ImGui::GetItemRectMax();
                    ndl->AddRectFilled(ImVec2(r0.x, r0.y + 5.0f * dpi),
                                       ImVec2(r0.x + 4.5f * dpi, r1.y - 5.0f * dpi),
                                       ImGui::ColorConvertFloat4ToU32(t.col_accent), 2.0f);
                }
                ImGui::PopStyleColor(3);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        ImGui::SameLine();

        if (ImGui::BeginChild("content_pane", ImVec2(0.0f, body_h), ImGuiChildFlags_Borders)) {
            const ImVec2 content_pos = ImGui::GetWindowPos();
            const ImVec2 content_size = ImGui::GetWindowSize();
            g_content_min = content_pos;
            g_content_max = content_pos + content_size;
            g_content_bounds_valid = true;

            if (g_touch_scroll_delta != 0.0f) {
                ImGui::SetScrollY(ImGui::GetScrollY() + g_touch_scroll_delta);
                g_touch_scroll_delta = 0.0f;
            }
            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
                && !ImGui::IsAnyItemActive()
                && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 6.0f * dpi)) {
                ImGui::SetScrollY(ImGui::GetScrollY() - io.MouseDelta.y);
            }
            switch (g_mobile_tab) {
            case 0: mobile_tab_quick(vp);    break;
            case 1: mobile_tab_display();    break;
            case 2: mobile_tab_graphics(vp); break;
            case 3: mobile_tab_touch(vp);    break;
            case 4: mobile_tab_gamepad(vp);  break;
            default: mobile_tab_quick(vp);   break;
            }
        }
        ImGui::EndChild();

        ImGui::Separator();
        if (vp.dp_w < 540.0f) {
            ImGui::TextDisabled("Swipe up/down to scroll  |  Back / MENU closes");
        } else {
            ImGui::TextDisabled("Swipe up/down to scroll  |  Tap MENU or press Back to resume");
        }
    }
    ImGui::End();
}

int ps2_ui_mobile_process_touch_event(const SDL_Event *e) {
    if (!e) return 0;

    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN &&
        e->button.which == SDL_TOUCH_MOUSEID &&
        e->button.button == SDL_BUTTON_LEFT) {
        const float x = e->button.x;
        const float y = e->button.y;
        g_touch_gesture = TouchGestureState::Idle;
        if (g_content_bounds_valid &&
            x >= g_content_min.x && x <= g_content_max.x &&
            y >= g_content_min.y && y <= g_content_max.y) {
            g_touch_start_x = x;
            g_touch_start_y = y;
            g_touch_last_y = y;
            g_touch_gesture = TouchGestureState::Pending;
            return 1;
        }
        return 0;
    }

    if (e->type == SDL_EVENT_MOUSE_MOTION &&
        e->motion.which == SDL_TOUCH_MOUSEID &&
        g_touch_gesture != TouchGestureState::Idle) {
        const float x = e->motion.x;
        const float y = e->motion.y;
        if (g_touch_gesture == TouchGestureState::Pending) {
            const float dx = x - g_touch_start_x;
            const float dy = y - g_touch_start_y;
            const float threshold = 6.0f * ps2_ui_mobile_effective_dpi();
            if (std::fabs(dy) >= threshold && std::fabs(dy) >= std::fabs(dx)) {
                g_touch_gesture = TouchGestureState::Scrolling;
                g_touch_scroll_delta += -dy;
                g_touch_last_y = y;
                return 1;
            }
            if (std::fabs(dx) >= threshold && std::fabs(dx) > std::fabs(dy)) {
                ImGuiIO &io = ImGui::GetIO();
                io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
                io.AddMousePosEvent(g_touch_start_x, g_touch_start_y);
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                g_touch_gesture = TouchGestureState::Forwarding;
                return 0;
            }
            return 1;
        }
        if (g_touch_gesture == TouchGestureState::Scrolling) {
            g_touch_scroll_delta += g_touch_last_y - y;
            g_touch_last_y = y;
            return 1;
        }
        return 0;
    }

    if (e->type == SDL_EVENT_MOUSE_BUTTON_UP &&
        e->button.which == SDL_TOUCH_MOUSEID &&
        e->button.button == SDL_BUTTON_LEFT) {
        if (g_touch_gesture == TouchGestureState::Pending) {
            ImGuiIO &io = ImGui::GetIO();
            io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
            io.AddMousePosEvent(e->button.x, e->button.y);
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            g_touch_gesture = TouchGestureState::Idle;
            return 1;
        }
        if (g_touch_gesture == TouchGestureState::Scrolling) {
            g_touch_gesture = TouchGestureState::Idle;
            return 1;
        }
        if (g_touch_gesture == TouchGestureState::Forwarding) {
            g_touch_gesture = TouchGestureState::Idle;
        }
    }

    return 0;
}

void ps2_ui_mobile_draw_simulated_frame(const ps2_ui_viewport *vp_ptr) {
    if (!vp_ptr || !vp_ptr->simulated) return;
    const ps2_ui_viewport &vp = *vp_ptr;
    ImDrawList *fg = ImGui::GetForegroundDrawList();
    if (!fg) return;
    ImVec2 ds = ImGui::GetIO().DisplaySize;
    ImU32 matte = IM_COL32(5, 8, 12, 232);
    if (vp.y > 0.0f)
        fg->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2(ds.x, vp.y), matte);
    if (vp.y + vp.h < ds.y)
        fg->AddRectFilled(ImVec2(0.0f, vp.y + vp.h), ds, matte);
    if (vp.x > 0.0f)
        fg->AddRectFilled(ImVec2(0.0f, vp.y), ImVec2(vp.x, vp.y + vp.h), matte);
    if (vp.x + vp.w < ds.x)
        fg->AddRectFilled(ImVec2(vp.x + vp.w, vp.y), ImVec2(ds.x, vp.y + vp.h), matte);

    fg->AddRect(ImVec2(vp.x, vp.y), ImVec2(vp.x + vp.w, vp.y + vp.h),
                IM_COL32(62, 232, 144, 210), 4.0f, 0, 2.5f);

    char banner[96];
    std::snprintf(banner, sizeof(banner), "SIMULATED VIEWPORT: %s", vp.label);
    float ty = vp.y > 28.0f ? (vp.y - 26.0f) : (vp.y + 6.0f);
    fg->AddText(nullptr, 20.0f, ImVec2(vp.x + 8.0f, ty), IM_COL32(130, 255, 190, 240), banner);
}

int ps2_ui_mobile_get_tab(void) { return g_mobile_tab; }

void ps2_ui_mobile_set_tab(int tab) { g_mobile_tab = std::clamp(tab, 0, 4); }

int ps2_ui_mobile_theme_reload_count(void) { return g_theme_reload_count; }

void ps2_ui_mobile_force_reload(void) {
    char tp[1200];
    ui_theme_path(tp, sizeof(tp));
    if (load_theme_file(tp)) {
        ps2_ui_mobile_apply_style(nullptr);
        g_theme_stamp = UiFileStamp();
        ui_stamp_changed(tp, &g_theme_stamp);
        g_theme_reload_count++;
        ps2_log("ui: forced reload ui_theme.ini (#%d)", g_theme_reload_count);
    }
}

int ps2_ui_mobile_set_sim_viewport(float w, float h, float dpi) {
    if (w < 200.0f || h < 200.0f) return 0;
    g_sim_vp.active = true;
    g_sim_vp.w = w;
    g_sim_vp.h = h;
    g_sim_vp.dpi = dpi > 0.4f ? dpi : std::clamp(std::min(w, h) / 420.0f, 1.25f, 3.25f);
    ps2_ui_mobile_apply_style(nullptr);
    ps2_log("live: viewport %.0fx%.0f dpi=%.2f", (double)w, (double)h, (double)g_sim_vp.dpi);
    return 1;
}

void ps2_ui_mobile_reset_sim_viewport(void) {
    g_sim_vp = SimViewport();
    ps2_ui_mobile_apply_style(nullptr);
    ps2_log("live: viewport reset to native device");
}

#else /* !__ANDROID__ Desktop stubs */

void ps2_ui_mobile_init(SDL_Window *window, float base_dpi) { (void)window; (void)base_dpi; }
void ps2_ui_mobile_compute_viewport(ps2_ui_viewport *out) { (void)out; }
void ps2_ui_mobile_apply_style(const ps2_ui_viewport *vp_in) { (void)vp_in; }
void ps2_ui_mobile_sync_style(const ps2_ui_viewport *vp) { (void)vp; }
void ps2_ui_mobile_draw_menu(const ps2_ui_viewport *vp) { (void)vp; }
void ps2_ui_mobile_draw_simulated_frame(const ps2_ui_viewport *vp) { (void)vp; }
float ps2_ui_mobile_effective_dpi(void) { return ps2_ui_g_dpi; }
float ps2_ui_mobile_font_scale(const ps2_ui_viewport *vp) { (void)vp; return ps2_cfg.ui_scale; }
void ps2_ui_mobile_poll_hot_files(void) {}
int ps2_ui_mobile_exec_command(const char *raw_line) { (void)raw_line; return 0; }
int ps2_ui_mobile_get_tab(void) { return 0; }
void ps2_ui_mobile_set_tab(int tab) { (void)tab; }
int ps2_ui_mobile_theme_reload_count(void) { return 0; }
void ps2_ui_mobile_force_reload(void) {}
int ps2_ui_mobile_set_sim_viewport(float w, float h, float dpi) { (void)w; (void)h; (void)dpi; return 0; }
void ps2_ui_mobile_reset_sim_viewport(void) {}

#endif
