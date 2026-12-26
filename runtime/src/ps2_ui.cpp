/*
 * Based on upstream PS2 runtime by sal063 (Apache-2.0).
 * Android port modifications Copyright (c) 2026 Noe Marley Ginting.
 * SPDX-License-Identifier: Apache-2.0
 */

#define IMGUI_DEFINE_MATH_OPERATORS
#include "ps2_ui.h"
#include "ps2_ui_internal.h"
#include "ps2_ui_mobile.h"
#include "ps2_settings.h"
#include "ps2_android.h"
#include "ps2_android_agent.h"
#include "ps2_touch.h"

#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_vulkan.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" void ps2_log(const char *fmt, ...);

const ps2_ui_preset_info ps2_ui_presets[4] = {
    { "Low",    "Native PS2 640x448 with bilinear scaling. Fastest & lightest on battery." },
    { "Medium", "2x internal resolution (1280x896) with 4x anisotropic filtering." },
    { "High",   "3x internal resolution (1920x1344), 8x anisotropic filtering & light sharpening." },
    { "Ultra",  "4x internal resolution (2560x1792), 16x anisotropic filtering & sharpening." },
};

SDL_Window *ps2_ui_g_window = nullptr;
float ps2_ui_g_dpi = 1.0f;
float ps2_ui_g_max_aniso = 0.0f;

namespace {

bool g_init = false;
bool g_visible = false;
VkFormat g_color_format = VK_FORMAT_UNDEFINED;

enum { CAP_NONE, CAP_KEY, CAP_PAD };
int g_cap = CAP_NONE, g_cap_act = 0, g_cap_slot = 0;
bool g_cap_armed = false;
Uint64 g_cap_start = 0;
Sint16 g_cap_base[SDL_GAMEPAD_AXIS_COUNT];

enum { TAB_NONE = -1, TAB_KEYBOARD = 4, TAB_CONTROLLER = 5, TAB_ANALOG = 6 };
int g_want_tab = TAB_NONE;

const ImVec4 ACCENT(0.40f, 0.86f, 0.50f, 1.0f);
const ImVec4 WARN(1.00f, 0.76f, 0.32f, 1.0f);

void check_vk(VkResult r) {
    if (r < 0) ps2_log("ui: Vulkan call failed (%d)", (int)r);
}

void help(const char *text) {
#ifdef __ANDROID__
    ImGui::TextWrapped("%s", text);
    ImGui::Spacing();
#else
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
#endif
}

void env_note(const char *var, const char *what) {
    const char *v = getenv(var);
    if (v && *v) ImGui::TextColored(WARN, "%s=%s is set and %s.", var, v, what);
}

void apply_style() {
#ifdef __ANDROID__
    ps2_ui_mobile_apply_style(nullptr);
#else
    ImGui::StyleColorsDark();
    ImGuiStyle &s = ImGui::GetStyle();
    s.WindowRounding = 8.0f;
    s.ChildRounding = 6.0f;
    s.FrameRounding = 5.0f;
    s.PopupRounding = 6.0f;
    s.GrabRounding = 5.0f;
    s.TabRounding = 5.0f;
    s.ScrollbarRounding = 6.0f;
    s.WindowPadding = ImVec2(16.0f, 14.0f);
    s.FramePadding = ImVec2(9.0f, 5.0f);
    s.ItemSpacing = ImVec2(10.0f, 8.0f);
    s.WindowBorderSize = 1.0f;
    s.SeparatorTextBorderSize = 2.0f;
    ImVec4 *c = s.Colors;
    c[ImGuiCol_WindowBg]         = ImVec4(0.07f, 0.09f, 0.10f, 0.96f);
    c[ImGuiCol_ChildBg]          = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    c[ImGuiCol_PopupBg]          = ImVec4(0.08f, 0.10f, 0.11f, 0.98f);
    c[ImGuiCol_Border]           = ImVec4(0.30f, 0.55f, 0.36f, 0.45f);
    c[ImGuiCol_FrameBg]          = ImVec4(0.13f, 0.17f, 0.16f, 1.00f);
    c[ImGuiCol_FrameBgHovered]   = ImVec4(0.19f, 0.27f, 0.22f, 1.00f);
    c[ImGuiCol_FrameBgActive]    = ImVec4(0.22f, 0.34f, 0.26f, 1.00f);
    c[ImGuiCol_TitleBg]          = ImVec4(0.07f, 0.12f, 0.09f, 1.00f);
    c[ImGuiCol_TitleBgActive]    = ImVec4(0.10f, 0.22f, 0.14f, 1.00f);
    c[ImGuiCol_Button]           = ImVec4(0.16f, 0.26f, 0.19f, 1.00f);
    c[ImGuiCol_ButtonHovered]    = ImVec4(0.24f, 0.42f, 0.29f, 1.00f);
    c[ImGuiCol_ButtonActive]     = ImVec4(0.30f, 0.55f, 0.36f, 1.00f);
    c[ImGuiCol_Header]           = ImVec4(0.16f, 0.30f, 0.20f, 1.00f);
    c[ImGuiCol_HeaderHovered]    = ImVec4(0.22f, 0.40f, 0.27f, 1.00f);
    c[ImGuiCol_HeaderActive]     = ImVec4(0.28f, 0.50f, 0.33f, 1.00f);
    c[ImGuiCol_Tab]              = ImVec4(0.11f, 0.18f, 0.13f, 1.00f);
    c[ImGuiCol_TabHovered]       = ImVec4(0.24f, 0.44f, 0.30f, 1.00f);
    c[ImGuiCol_TabSelected]      = ImVec4(0.19f, 0.36f, 0.24f, 1.00f);
    c[ImGuiCol_CheckMark]        = ACCENT;
    c[ImGuiCol_SliderGrab]       = ImVec4(0.36f, 0.70f, 0.44f, 1.00f);
    c[ImGuiCol_SliderGrabActive] = ACCENT;
    c[ImGuiCol_SeparatorHovered] = ACCENT;
    c[ImGuiCol_TextSelectedBg]   = ImVec4(0.30f, 0.55f, 0.36f, 0.45f);
    c[ImGuiCol_NavCursor]        = ACCENT;
    c[ImGuiCol_PlotHistogram]    = ImVec4(0.36f, 0.70f, 0.44f, 1.00f);
#endif
}

void bind_key(int act, int slot, int sc) {
    if (sc > 0)
        for (int a = 0; a < PS2_ACT_COUNT; a++)
            for (int k = 0; k < PS2_BIND_SLOTS; k++)
                if (ps2_cfg.key[a][k] == sc) ps2_cfg.key[a][k] = 0;
    ps2_cfg.key[act][slot] = sc;
    ps2_ui_shared_changed(0);
}

void bind_pad(int act, int slot, int code) {
    if (code > 0)
        for (int a = 0; a < PS2_ACT_COUNT; a++)
            for (int k = 0; k < PS2_BIND_SLOTS; k++)
                if (ps2_cfg.pad[a][k] == code) ps2_cfg.pad[a][k] = 0;
    ps2_cfg.pad[act][slot] = code;
    ps2_ui_shared_changed(0);
}

void start_capture(int kind, int act, int slot) {
    g_cap = kind;
    g_cap_act = act;
    g_cap_slot = slot;
    g_cap_armed = false;
    g_cap_start = SDL_GetTicks();
}

void end_capture() { g_cap = CAP_NONE; }

void update_capture_arming() {
    if (g_cap == CAP_NONE || g_cap_armed) return;
    if (SDL_GetTicks() - g_cap_start < 150) return;
    int nk = 0;
    const bool *ks = SDL_GetKeyboardState(&nk);
    for (int i = 0; ks && i < nk; i++)
        if (ks[i]) return;
    SDL_Gamepad *g = ps2_video_gamepad();
    memset(g_cap_base, 0, sizeof g_cap_base);
    if (g) {
        for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; b++)
            if (SDL_GetGamepadButton(g, (SDL_GamepadButton)b)) return;
        for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; a++)
            g_cap_base[a] = SDL_GetGamepadAxis(g, (SDL_GamepadAxis)a);
    }
    g_cap_armed = true;
}

bool capture_event(const SDL_Event *e) {
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: {
        if (e->key.repeat || !g_cap_armed) return true;
        SDL_Scancode sc = e->key.scancode;
        if (sc == SDL_SCANCODE_ESCAPE) { end_capture(); return true; }
        bool clear = sc == SDL_SCANCODE_BACKSPACE || sc == SDL_SCANCODE_DELETE;
        if (g_cap == CAP_KEY) bind_key(g_cap_act, g_cap_slot, clear ? 0 : (int)sc);
        else if (clear) bind_pad(g_cap_act, g_cap_slot, 0);
        else return true;
        end_capture();
        return true;
    }
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (g_cap == CAP_PAD && g_cap_armed) {
            bind_pad(g_cap_act, g_cap_slot, PS2_PADBIND_BUTTON(e->gbutton.button));
            end_capture();
        }
        return true;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (g_cap == CAP_PAD && g_cap_armed && e->gaxis.axis < SDL_GAMEPAD_AXIS_COUNT) {
            int axis = e->gaxis.axis;
            int d = (int)e->gaxis.value - (int)g_cap_base[axis];
            bool trig = axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER
                     || axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
            if (d > 16000 || d < -16000) {
                bind_pad(g_cap_act, g_cap_slot,
                         PS2_PADBIND_AXISDIR(axis, trig ? 1 : d > 0));
                end_capture();
            }
        }
        return true;
    default:
        return false;
    }
}

struct Group { const char *title; int acts[4]; };
const Group GROUPS[] = {
    { "Face buttons", { PS2_ACT_CROSS, PS2_ACT_CIRCLE, PS2_ACT_SQUARE, PS2_ACT_TRIANGLE } },
    { "D-pad",        { PS2_ACT_UP, PS2_ACT_DOWN, PS2_ACT_LEFT, PS2_ACT_RIGHT } },
    { "Shoulders",    { PS2_ACT_L1, PS2_ACT_R1, PS2_ACT_L2, PS2_ACT_R2 } },
    { "Start, Select and stick clicks", { PS2_ACT_START, PS2_ACT_SELECT, PS2_ACT_L3, PS2_ACT_R3 } },
    { "Left stick",   { PS2_ACT_LS_UP, PS2_ACT_LS_DOWN, PS2_ACT_LS_LEFT, PS2_ACT_LS_RIGHT } },
    { "Right stick",  { PS2_ACT_RS_UP, PS2_ACT_RS_DOWN, PS2_ACT_RS_LEFT, PS2_ACT_RS_RIGHT } },
};

void draw_capture_popup() {
    const char *id = "Rebind###capture";
    bool open = ImGui::IsPopupOpen(id);
    if (g_cap == CAP_NONE && !open) return;
    if (g_cap != CAP_NONE && !open) ImGui::OpenPopup(id);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(id, nullptr, ImGuiWindowFlags_AlwaysAutoResize
                                | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings))
        return;
    if (g_cap == CAP_NONE) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    ImGui::Text("%s  (%s)", ps2_action_name(g_cap_act), g_cap_slot ? "secondary" : "primary");
    ImGui::Spacing();
    ImGui::TextColored(ACCENT, "%s", g_cap == CAP_KEY
                       ? "Press a key..."
                       : "Press a button, or push a stick or trigger...");
    if (!g_cap_armed) ImGui::TextDisabled("Release all keys and buttons first.");
    ImGui::TextDisabled("Esc cancels, Backspace clears.");
    ImGui::Spacing();
    if (ImGui::Button("Clear binding")) {
        if (g_cap == CAP_KEY) bind_key(g_cap_act, g_cap_slot, 0);
        else bind_pad(g_cap_act, g_cap_slot, 0);
        end_capture();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) end_capture();
    if (g_cap == CAP_NONE) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

#ifndef __ANDROID__
const char *const WINDOW_MODES[] = { "Windowed", "Borderless fullscreen", "Exclusive fullscreen" };

struct WinSize { int w, h; const char *tag; };
const WinSize WIN_SIZES[] = {
    { 640, 448, "1x, native" }, { 1280, 896, "2x" }, { 1920, 1344, "3x" }, { 2560, 1792, "4x" },
    { 1280, 720, "720p" }, { 1600, 900, "" }, { 1920, 1080, "1080p" },
    { 2560, 1440, "1440p" }, { 3840, 2160, "4K" },
};

void fs_changed() {
    ps2_ui_shared_changed(ps2_cfg.window_mode == PS2_WIN_EXCLUSIVE ? PS2_CFG_WINDOW : 0);
}

void resolution_controls() {
    if (ImGui::Combo("Window mode", &ps2_cfg.window_mode, WINDOW_MODES, 3)) {
        if (ps2_cfg.window_mode != PS2_WIN_WINDOWED) ps2_cfg.fullscreen_type = ps2_cfg.window_mode;
        ps2_ui_shared_changed(PS2_CFG_WINDOW);
    }
    help("Borderless covers the screen at the desktop resolution and switches instantly. "
         "Exclusive changes the display mode itself. F11 or Alt+Enter toggles fullscreen "
         "using whichever of the two you last picked.");

    if (ps2_cfg.window_mode == PS2_WIN_WINDOWED) {
        char preview[48];
        snprintf(preview, sizeof preview, "%d x %d", ps2_cfg.window_w, ps2_cfg.window_h);
        if (ImGui::BeginCombo("Window size", preview)) {
            for (const WinSize &s : WIN_SIZES) {
                char label[64];
                if (s.tag[0]) snprintf(label, sizeof label, "%d x %d  (%s)", s.w, s.h, s.tag);
                else snprintf(label, sizeof label, "%d x %d", s.w, s.h);
                bool sel = ps2_cfg.window_w == s.w && ps2_cfg.window_h == s.h;
                if (ImGui::Selectable(label, sel)) {
                    ps2_cfg.window_w = s.w;
                    ps2_cfg.window_h = s.h;
                    ps2_ui_shared_changed(PS2_CFG_WINDOW);
                }
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        help("The window's size in pixels. Dragging the window edge also works and is remembered.");
    } else if (ps2_cfg.window_mode == PS2_WIN_EXCLUSIVE) {
        SDL_DisplayID d = SDL_GetDisplayForWindow(ps2_ui_g_window);
        char preview[64];
        if (ps2_cfg.fs_w <= 0) snprintf(preview, sizeof preview, "Desktop resolution");
        else snprintf(preview, sizeof preview, "%d x %d @ %.0f Hz", ps2_cfg.fs_w, ps2_cfg.fs_h,
                      (double)ps2_cfg.fs_hz);
        if (ImGui::BeginCombo("Fullscreen resolution", preview)) {
            if (ImGui::Selectable("Desktop resolution", ps2_cfg.fs_w <= 0)) {
                ps2_cfg.fs_w = ps2_cfg.fs_h = 0;
                ps2_cfg.fs_hz = 0.0f;
                fs_changed();
            }
            int n = 0;
            SDL_DisplayMode **modes = d ? SDL_GetFullscreenDisplayModes(d, &n) : nullptr;
            for (int i = 0; modes && i < n; i++) {
                const SDL_DisplayMode *m = modes[i];
                if (m->pixel_density != 1.0f) continue;
                char label[64];
                snprintf(label, sizeof label, "%d x %d @ %.0f Hz", m->w, m->h, (double)m->refresh_rate);
                bool sel = ps2_cfg.fs_w == m->w && ps2_cfg.fs_h == m->h
                        && std::fabs(ps2_cfg.fs_hz - m->refresh_rate) < 0.5f;
                ImGui::PushID(i);
                if (ImGui::Selectable(label, sel)) {
                    ps2_cfg.fs_w = m->w;
                    ps2_cfg.fs_h = m->h;
                    ps2_cfg.fs_hz = m->refresh_rate;
                    fs_changed();
                }
                ImGui::PopID();
            }
            SDL_free(modes);
            ImGui::EndCombo();
        }
    } else {
        ImGui::TextDisabled("Borderless fullscreen always runs at the desktop resolution.");
    }
}

void tab_quick() {
    ImGuiStyle &st = ImGui::GetStyle();
    ImGui::SeparatorText("Graphics quality");
    float w = (ImGui::GetContentRegionAvail().x - st.ItemSpacing.x * 3.0f) / 4.0f;
    float h = ImGui::GetFrameHeight() * 2.2f;
    for (int i = PS2_PRESET_ULTRA; i >= PS2_PRESET_LOW; i--) {
        bool sel = ps2_cfg.preset == i;
        if (sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.25f, 0.52f, 0.32f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.30f, 0.60f, 0.38f, 1.0f));
        }
        if (ImGui::Button(ps2_ui_presets[i].name, ImVec2(w, h))) {
            ps2_settings_apply_preset(&ps2_cfg, i);
            ps2_ui_shared_changed(PS2_CFG_SAMPLER);
        }
        if (sel) ImGui::PopStyleColor(2);
        ImGui::SetItemTooltip("%s", ps2_ui_presets[i].blurb);
        if (i > PS2_PRESET_LOW) ImGui::SameLine();
    }
    if (ps2_cfg.preset == PS2_PRESET_CUSTOM)
        ImGui::TextWrapped("Custom: options have been changed individually on the other tabs.");
    else
        ImGui::TextWrapped("%s: %s", ps2_ui_presets[ps2_cfg.preset].name, ps2_ui_presets[ps2_cfg.preset].blurb);
    ps2_ui_shared_internal_res_status();

    ImGui::SeparatorText("Display");
    resolution_controls();
    ps2_ui_shared_aspect_controls();
    ps2_ui_shared_present_controls();
    bool fps = ps2_cfg.show_fps != 0;
    if (ImGui::Checkbox("Show FPS counter", &fps)) { ps2_cfg.show_fps = fps; ps2_ui_shared_changed(0); }

    ImGui::SeparatorText("Controls");
    if (ImGui::Button("Keyboard bindings")) g_want_tab = TAB_KEYBOARD;
    ImGui::SameLine();
    if (ImGui::Button("Controller bindings")) g_want_tab = TAB_CONTROLLER;
    ImGui::SameLine();
    if (ImGui::Button("Dead zones")) g_want_tab = TAB_ANALOG;

    ImGui::Spacing();
    ImGui::Separator();
    if (ImGui::Button("Reset all settings to defaults")) ImGui::OpenPopup("Reset all settings?");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Reset all settings?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Graphics, display, bindings and dead zones all return to their defaults.");
        if (ImGui::Button("Reset", ImVec2(ImGui::GetFontSize() * 7.0f, 0.0f))) {
            ps2_settings_defaults(&ps2_cfg);
            ps2_ui_shared_changed(PS2_CFG_SWAPCHAIN | PS2_CFG_WINDOW | PS2_CFG_SAMPLER | PS2_CFG_FPS);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(ImGui::GetFontSize() * 7.0f, 0.0f))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void tab_display() {
    ImGui::SeparatorText("Window");
    resolution_controls();

    ImGui::SeparatorText("Picture");
    ps2_ui_shared_aspect_controls();
    bool is = ps2_cfg.integer_scale != 0;
    if (ImGui::Checkbox("Integer scaling", &is)) { ps2_cfg.integer_scale = is; ps2_ui_shared_changed(0); }
    help("Scale only by whole multiples of the game's 448 lines.");
    static const char *const SCALE[] = {
        "Nearest - blocky, exact pixels", "Bilinear - smooth", "Sharp bilinear - crisp, even pixels",
    };
    if (ImGui::Combo("Scaling filter", &ps2_cfg.scale_filter, SCALE, 3)) ps2_ui_shared_gfx_changed(0);

    ImGui::SeparatorText("Presentation");
    ps2_ui_shared_present_controls();

    ImGui::SeparatorText("Interface");
    bool fps = ps2_cfg.show_fps != 0;
    if (ImGui::Checkbox("Show FPS counter", &fps)) { ps2_cfg.show_fps = fps; ps2_ui_shared_changed(0); }
    if (ImGui::SliderFloat("Menu text size", &ps2_cfg.ui_scale, 0.75f, 2.0f, "%.2fx")) ps2_ui_shared_changed(0);

    ImGui::SeparatorText("Touch Overlay");
    bool touch_on = ps2_touch_enabled() != 0;
    if (ImGui::Checkbox("Enable on-screen touch controls", &touch_on))
        ps2_touch_set_enabled(touch_on ? 1 : 0);
    float touch_alpha = ps2_touch_opacity();
    if (ImGui::SliderFloat("Touch opacity", &touch_alpha, 0.15f, 0.95f, "%.2f"))
        ps2_touch_set_opacity(touch_alpha);
    if (ImGui::Button("Configure Touch Layout"))
        ps2_touch_editor_enter();
}

void tab_rendering() {
    ImGui::SeparatorText("Resolution");
    ps2_ui_shared_internal_res_control();

    ImGui::SeparatorText("Textures");
    static const char *const TF[] = {
        "As the game requests (accurate)", "Force nearest (pixelated)", "Force bilinear (smooth)",
    };
    if (ImGui::Combo("Texture filtering", &ps2_cfg.tex_filter, TF, 3)) ps2_ui_shared_gfx_changed(0);

    static const int AF_VALUES[] = { 0, 2, 4, 8, 16 };
    static const char *const AF[] = { "Off", "2x", "4x", "8x", "16x" };
    int idx = 0;
    for (int i = 0; i < 5; i++)
        if (AF_VALUES[i] == ps2_cfg.anisotropy) idx = i;
    bool unsupported = ps2_ui_g_max_aniso < 2.0f;
    if (unsupported) ImGui::BeginDisabled();
    if (ImGui::BeginCombo("Anisotropic filtering", AF[idx])) {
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
    env_note("PS2_NO_MIP", "turns the game's mipmaps off, which garbles distant terrain");

    ImGui::SeparatorText("Frames");
    bool di = ps2_cfg.deinterlace != 0;
    if (ImGui::Checkbox("Deinterlace", &di)) { ps2_cfg.deinterlace = di; ps2_ui_shared_gfx_changed(0); }
}

void tab_post() {
    ImGui::SeparatorText("Anti-aliasing and sharpness");
    bool fx = ps2_cfg.fxaa != 0;
    if (ImGui::Checkbox("FXAA", &fx)) { ps2_cfg.fxaa = fx; ps2_ui_shared_gfx_changed(0); }
    if (ImGui::SliderFloat("Sharpening", &ps2_cfg.sharpen, 0.0f, 1.0f, "%.2f")) ps2_ui_shared_gfx_changed(0);

    ImGui::SeparatorText("Colour");
    bool c = false;
    c |= ImGui::SliderFloat("Brightness", &ps2_cfg.brightness, -0.5f, 0.5f, "%+.2f");
    c |= ImGui::SliderFloat("Contrast", &ps2_cfg.contrast, 0.5f, 1.5f, "%.2f");
    c |= ImGui::SliderFloat("Gamma", &ps2_cfg.gamma, 0.5f, 2.0f, "%.2f");
    c |= ImGui::SliderFloat("Saturation", &ps2_cfg.saturation, 0.0f, 2.0f, "%.2f");
    if (c) ps2_ui_shared_changed(0);
    if (ImGui::Button("Reset colour")) {
        ps2_cfg.brightness = 0.0f;
        ps2_cfg.contrast = 1.0f;
        ps2_cfg.gamma = 1.0f;
        ps2_cfg.saturation = 1.0f;
        ps2_ui_shared_changed(0);
    }
}

void tab_keyboard() {
    ImGui::TextWrapped("Click a binding, then press the key you want. Esc cancels; Backspace or a "
                       "right-click clears it.");
    if (ImGui::Button("Reset keyboard to defaults")) {
        ps2_settings_default_bindings(&ps2_cfg, 1, 0);
        ps2_ui_shared_changed(0);
    }
    ps2_ui_shared_binding_table(false);
}

void tab_controller() {
    SDL_Gamepad *cur = ps2_video_gamepad();
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    const char *preview = cur ? SDL_GetGamepadName(cur) : "No controller connected";
    if (!preview) preview = "Controller";
    if (ImGui::BeginCombo("Controller", preview)) {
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
    if (ImGui::Checkbox("Hold the game's controls while this menu is open", &block)) {
        ps2_cfg.block_input_in_menu = block;
        ps2_ui_shared_changed(0);
    }
    if (ImGui::Button("Reset controller to defaults")) {
        ps2_settings_default_bindings(&ps2_cfg, 0, 1);
        ps2_ui_shared_changed(0);
    }
    ps2_ui_shared_binding_table(true);
}

void tab_analog() {
    static const char *const INVERT[] = {
        "Not inverted", "Invert left/right", "Invert up/down", "Invert left/right + up/down",
    };
    bool ch = false;
    ch |= ps2_ui_shared_slider_pct("Analog dead zone", &ps2_cfg.deadzone, 0.0f, 1.0f);
    ch |= ps2_ui_shared_slider_pct("Analog sensitivity", &ps2_cfg.axis_scale, 0.01f, 2.0f);
    ch |= ps2_ui_shared_slider_pct("Button / trigger dead zone", &ps2_cfg.button_deadzone, 0.0f, 1.0f);
    ch |= ImGui::Combo("Invert left stick", &ps2_cfg.invert[0], INVERT, 4);
    ch |= ImGui::Combo("Invert right stick", &ps2_cfg.invert[1], INVERT, 4);
    if (ImGui::Button("Reset to PCSX2 defaults")) {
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

    float view = ImGui::GetFontSize() * 11.0f;
    if (ImGui::BeginTable("sticks", 2, ImGuiTableFlags_SizingFixedFit)) {
        for (int s = 0; s < 2; s++) {
            ImGui::TableNextColumn();
            ImGui::PushID(s);
            ImGui::TextUnformatted(s ? "Right stick" : "Left stick");
            ps2_ui_shared_stick_view(s, view);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (SDL_Gamepad *g = ps2_video_gamepad()) {
        ImGui::SeparatorText("Triggers");
        for (int t = 0; t < 2; t++) {
            int raw = SDL_GetGamepadAxis(g, t ? SDL_GAMEPAD_AXIS_RIGHT_TRIGGER
                                              : SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
            float v = ps2_pad_axis_value(raw, 1);
            unsigned char pressure;
            int held = ps2_pad_trigger(ps2_cfg.button_deadzone, v, &pressure);
            char overlay[48];
            snprintf(overlay, sizeof overlay, "%s raw %.0f%%  %s, pressure %u", t ? "R2" : "L2",
                     (double)(v * 100.0f), held ? "held" : "released", (unsigned)pressure);
            ImGui::ProgressBar(v, ImVec2(-FLT_MIN, 0.0f), overlay);
        }
    }
}

void draw_menu() {
    ImGuiIO &io = ImGui::GetIO();
    float s = ps2_ui_g_dpi * ps2_cfg.ui_scale;
    ImVec2 size(std::fmin(io.DisplaySize.x * 0.94f, 880.0f * s),
                std::fmin(io.DisplaySize.y * 0.92f, 700.0f * s));
    ImGui::SetNextWindowSize(size, ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(io.DisplaySize * 0.5f, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    bool open = true;
    if (ImGui::Begin("AeroEE - Settings###ps2settings", &open, ImGuiWindowFlags_NoCollapse)) {
        float footer = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2.0f;
        if (ImGui::BeginTabBar("tabs")) {
            static const char *const TABS[] = {
                "Quick", "Display", "Rendering", "Post-processing",
                "Keyboard", "Controller", "Analog & dead zones",
            };
            static void (*const PAGES[])() = {
                tab_quick, tab_display, tab_rendering, tab_post,
                tab_keyboard, tab_controller, tab_analog,
            };
            for (int i = 0; i < 7; i++) {
                ImGuiTabItemFlags f = g_want_tab == i ? ImGuiTabItemFlags_SetSelected : 0;
                if (ImGui::BeginTabItem(TABS[i], nullptr, f)) {
                    if (ImGui::BeginChild("page", ImVec2(0.0f, -footer))) PAGES[i]();
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
            }
            g_want_tab = TAB_NONE;
            ImGui::EndTabBar();
        }
        ImGui::Separator();
        ImGui::TextDisabled("F4 or Esc closes  |  F11 or Alt+Enter toggles fullscreen  |  %s",
                            ps2_settings_path());
    }
    ImGui::End();
    if (!open) ps2_ui_set_visible(0);
}
#endif

void draw_fps() {
    ImGuiIO &io = ImGui::GetIO();
#ifdef __ANDROID__
    float fx = 0.0f, fy = 0.0f, fpivot = 0.5f;
    ps2_touch_fps_anchor(&fx, &fy, &fpivot);
    ImGui::SetNextWindowPos(ImVec2(fx, fy), ImGuiCond_Always, ImVec2(fpivot, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.42f);
#else
    ImGui::SetNextWindowPos(ImVec2(10.0f * ps2_ui_g_dpi, 10.0f * ps2_ui_g_dpi), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.45f);
#endif
    const ImGuiWindowFlags f = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize
                             | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing
                             | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove;
    if (ImGui::Begin("##fps", nullptr, f))
        ImGui::Text("%.0f FPS  %.1f ms", (double)io.Framerate,
                    io.Framerate > 0.0f ? 1000.0 / (double)io.Framerate : 0.0);
    ImGui::End();
}

#ifdef __ANDROID__
Uint64 g_update_toast_start_ms = 0;
char   g_update_toast_tag[64]  = "";

bool update_toast_active(const ps2_update_info &u) {
    if (ps2_android_is_recomp_launcher())
        return false;
    if (u.status != PS2_UPDATE_AVAILABLE || u.dismissed || !u.latest_tag[0])
        return false;
    if (std::strcmp(g_update_toast_tag, u.latest_tag) != 0) {
        std::snprintf(g_update_toast_tag, sizeof g_update_toast_tag, "%s", u.latest_tag);
        g_update_toast_start_ms = SDL_GetTicks();
    }
    return (SDL_GetTicks() - g_update_toast_start_ms) < 10000ULL;
}

void draw_update_toast(const ps2_ui_viewport &vp, const ps2_update_info &u) {
    float dpi = vp.dpi > 0.2f ? vp.dpi : 1.0f;
    float safe_w = std::max(220.0f * dpi, vp.w - vp.safe_l - vp.safe_r);
    ImVec2 pos(vp.x + vp.safe_l + safe_w * 0.5f,
               vp.y + vp.h - vp.safe_b - 10.0f * dpi);
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always, ImVec2(0.5f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.78f);
    ImGui::PushStyleColor(ImGuiCol_Border, ACCENT);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.5f * dpi);
    const ImGuiWindowFlags f = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize
                             | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing
                             | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove;
    if (ImGui::Begin("##update_toast", nullptr, f)) {
        ImGui::TextColored(ACCENT, "Update available: %s", u.latest_tag);
        ImGui::SameLine();
        ImGui::TextDisabled("|  Open MENU to download");
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}
#endif

void draw_setup_overlay(const ps2_ui_viewport &vp) {
    float dpi = vp.dpi > 0.2f ? vp.dpi : 1.0f;
    float s = dpi * ps2_cfg.ui_scale;
    float safe_x0 = vp.x + vp.safe_l;
    float safe_y0 = vp.y + vp.safe_t;
    float safe_w = std::max(220.0f * dpi, vp.w - vp.safe_l - vp.safe_r);
    float safe_h = std::max(200.0f * dpi, vp.h - vp.safe_t - vp.safe_b);

    ImVec2 size(std::fmin(safe_w * 0.92f, 700.0f * dpi),
                std::fmin(safe_h * 0.88f, 440.0f * dpi));
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImVec2(safe_x0 + safe_w * 0.5f, safe_y0 + safe_h * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    const ImGuiWindowFlags f = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize
                             | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
#ifdef PS2_CLEANROOM
    const char *win_title = "AeroEE - PS2 Runtime";
#else
    const char *win_title = "AeroEE - PS2 Runtime";
#endif
    if (ImGui::Begin(win_title, nullptr, f)) {
#ifdef __ANDROID__
        ps2_update_info uinfo;
        ps2_android_get_update_info(&uinfo);
        if (!ps2_android_is_recomp_launcher() && uinfo.status == PS2_UPDATE_AVAILABLE && !uinfo.dismissed) {
            float ubtn_h = std::max(ImGui::GetFrameHeight() * 1.25f, 30.0f * dpi);
            ImGui::TextColored(ACCENT, "New update available: %s (installed: %s)",
                               uinfo.latest_tag,
                               uinfo.current_version[0] ? uinfo.current_version : "unknown");
            float uavail = ImGui::GetContentRegionAvail().x;
            float usp = ImGui::GetStyle().ItemSpacing.x;
            float udl_w = std::min(uavail * 0.65f, 240.0f * s);
            if (ImGui::Button("Download on GitHub", ImVec2(udl_w, ubtn_h))) {
                ps2_android_open_update_url();
            }
            ImGui::SameLine();
            float udis_w = std::min(std::max(80.0f * dpi, uavail - udl_w - usp), 140.0f * s);
            if (ImGui::Button("Dismiss", ImVec2(udis_w, ubtn_h))) {
                ps2_android_dismiss_update_banner();
            }
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
        }
#endif
        ps2_setup_phase phase = ps2_android_setup_phase();
        const char *msg = ps2_android_setup_msg();
        const char *detail = ps2_android_setup_detail();

        if (msg && *msg) {
            ImVec4 col = WARN;
            if (phase == PS2_SETUP_PROCESSING) col = ACCENT;
            else if (phase == PS2_SETUP_ERROR) col = ImVec4(1.0f, 0.42f, 0.38f, 1.0f);
            ImGui::TextColored(col, "%s", msg);
            ImGui::Spacing();
        }

        if (phase == PS2_SETUP_PROCESSING) {
            float prog = ps2_android_setup_progress();
            float bar_h = std::max(24.0f * dpi, ImGui::GetFrameHeight() * 1.1f);
            ImGui::ProgressBar(prog, ImVec2(-FLT_MIN, bar_h));
            if (detail && *detail) {
                ImGui::Spacing();
                ImGui::TextWrapped("%s", detail);
            }
            ImGui::Spacing();
            ImGui::BeginDisabled(true);
        }

        ImGui::SeparatorText("Game Files");
        ImGui::TextWrapped("No game binaries or disc assets are bundled in this APK.");
        ImGui::TextWrapped("Import your personal USA NTSC-U (SLUS-20851) PS2 ISO or CHD, or place 'ac5.iso' / 'ac5.chd' in: %s",
                           ps2_android_external_dir());
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        float btn_h = std::max(ImGui::GetFrameHeight() * 1.6f, 38.0f * dpi);
        float avail = ImGui::GetContentRegionAvail().x;
        float spacing = ImGui::GetStyle().ItemSpacing.x;
        if (ImGui::Button("Import ISO / CHD", ImVec2(-FLT_MIN, btn_h))) {
            ps2_android_open_iso_picker();
        }
        ImGui::Spacing();
        if (vp.dp_w < 460.0f) {
            if (ImGui::Button("Re-scan Storage", ImVec2(-FLT_MIN, btn_h))) {
                ps2_android_request_rescan();
            }
            if (ImGui::Button("Open Settings", ImVec2(-FLT_MIN, btn_h))) {
                ps2_ui_set_visible(1);
            }
        } else {
            float bw = std::min((avail - spacing) * 0.5f, 240.0f * s);
            if (ImGui::Button("Re-scan Storage", ImVec2(bw, btn_h))) {
                ps2_android_request_rescan();
            }
            ImGui::SameLine();
            if (ImGui::Button("Open Settings", ImVec2(bw, btn_h))) {
                ps2_ui_set_visible(1);
            }
        }

        if (phase == PS2_SETUP_PROCESSING) {
            ImGui::EndDisabled();
        }
    }
    ImGui::End();
}

} /* namespace */

/* Shared widget helpers used by both Desktop & Mobile tabs */
void ps2_ui_shared_changed(int dirty) {
    ps2_settings_touch(dirty | PS2_CFG_SAVE);
}

void ps2_ui_shared_gfx_changed(int dirty) {
    ps2_cfg.preset = ps2_settings_preset_matches(&ps2_cfg);
    ps2_ui_shared_changed(dirty);
}

bool ps2_ui_shared_slider_pct(const char *label, float *v, float lo, float hi) {
    float pct = *v * 100.0f;
#ifdef __ANDROID__
    ImGui::TextUnformatted(label);
    ImGui::SetNextItemWidth(-FLT_MIN);
    char id[96];
    snprintf(id, sizeof id, "##%s", label);
    if (ImGui::SliderFloat(id, &pct, lo * 100.0f, hi * 100.0f, "%.1f%%")) {
        *v = pct / 100.0f;
        return true;
    }
#else
    if (ImGui::SliderFloat(label, &pct, lo * 100.0f, hi * 100.0f, "%.1f%%")) {
        *v = pct / 100.0f;
        return true;
    }
#endif
    return false;
}

static const char *const ASPECTS[] = {
    "Dynamic [Experimental] (4:3 Menus / Fullscreen Stage)",
    "Original 4:3",
    "Custom Ratio [Experimental] (Stage Missions)",
};

static const char *const HUD_LAYOUTS[] = {
    "Wide Anchored (Safe Area)",
    "4:3 Centered",
    "Custom (hud_layout.ini)",
};

void ps2_ui_shared_aspect_controls(void) {
#ifdef __ANDROID__
    ImGui::TextUnformatted("Aspect Ratio Mode [Experimental]");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::Combo("##aspect", &ps2_cfg.aspect, ASPECTS, 3)) ps2_ui_shared_changed(0);
#else
    if (ImGui::Combo("Aspect ratio mode [Experimental]", &ps2_cfg.aspect, ASPECTS, 3)) ps2_ui_shared_changed(0);
#endif
    help("The original PS2 title renders in 4:3. Dynamic [Experimental] keeps menus, intro, FMV, briefings, "
         "and Hangar in exact 4:3 with black bars, and expands Stage Missions to fill the screen "
         "with zero asset stretching.");
    env_note("PS2_ASPECT", "overrides the aspect ratio");
    if (ps2_cfg.aspect == PS2_ASPECT_CUSTOM) {
#ifdef __ANDROID__
        ImGui::TextUnformatted("Custom Ratio");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::SliderFloat("##custom_ratio", &ps2_cfg.aspect_custom, 4.0f / 3.0f, 2.5f, "%.3f : 1"))
            ps2_ui_shared_changed(0);
#else
        if (ImGui::SliderFloat("Custom ratio", &ps2_cfg.aspect_custom, 4.0f / 3.0f, 2.5f, "%.3f : 1"))
            ps2_ui_shared_changed(0);
#endif
    }
    if (ps2_cfg.aspect != PS2_ASPECT_4_3) {
#ifdef __ANDROID__
        ImGui::TextUnformatted("HUD Layout");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::Combo("##hud_layout", &ps2_cfg.hud_layout, HUD_LAYOUTS, 3)) ps2_ui_shared_changed(0);
        ImGui::TextUnformatted("HUD Safe Margin");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::SliderFloat("##hud_safe_margin", &ps2_cfg.hud_safe_margin, 0.0f, 1.5f, "%.2fx"))
            ps2_ui_shared_changed(0);
#else
        if (ImGui::Combo("HUD layout", &ps2_cfg.hud_layout, HUD_LAYOUTS, 3)) ps2_ui_shared_changed(0);
        if (ImGui::SliderFloat("HUD safe margin", &ps2_cfg.hud_safe_margin, 0.0f, 1.5f, "%.2fx"))
            ps2_ui_shared_changed(0);
#endif
    }
}

static const char *const PRESENT_MODES[] = {
    "Mailbox - low latency, no tearing", "VSync (FIFO)",
    "Immediate - tearing, lowest latency", "Adaptive VSync (FIFO relaxed)",
};

void ps2_ui_shared_present_controls(void) {
#ifdef __ANDROID__
    ImGui::TextUnformatted("Presentation Mode");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::Combo("##present", &ps2_cfg.present_mode, PRESENT_MODES, 4))
        ps2_ui_shared_changed(PS2_CFG_SWAPCHAIN);
#else
    if (ImGui::Combo("Presentation", &ps2_cfg.present_mode, PRESENT_MODES, 4))
        ps2_ui_shared_changed(PS2_CFG_SWAPCHAIN);
#endif
    help("Controls how frames reach the screen; unsupported modes fall back to VSync.");
    env_note("PS2_PRESENT_MODE", "overrides the presentation mode");
    bool lim = ps2_cfg.fps_limit > 0;
    if (ImGui::Checkbox("Limit frame rate", &lim)) {
        ps2_cfg.fps_limit = lim ? 60 : 0;
        ps2_ui_shared_changed(PS2_CFG_FPS);
    }
    if (lim) {
#ifdef __ANDROID__
        ImGui::SetNextItemWidth(-FLT_MIN);
#else
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
#endif
        if (ImGui::SliderInt("##fpslimit", &ps2_cfg.fps_limit, 20, 240, "%d FPS"))
            ps2_ui_shared_changed(PS2_CFG_FPS);
    }
    env_note("PS2_FPS_CAP", "overrides the frame-rate limit");
}

void ps2_ui_shared_internal_res_status(void) {
    ps2_render_info ri;
    ps2_video_render_info(&ri);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("Drawing at %u x %u (%ux the PS2's %u x %u), about %.0f MB VRAM.",
                       ri.guest_w * ri.scale, ri.guest_h * ri.scale, ri.scale,
                       ri.guest_w, ri.guest_h,
                       (double)(ri.bytes_at_1x * ri.scale * ri.scale) / (1024.0 * 1024.0));
    ImGui::PopStyleColor();
    if (ri.failed_scale)
        ImGui::TextColored(WARN, "%ux did not fit in video memory, staying at %ux.",
                           ri.failed_scale, ri.scale);
}

void ps2_ui_shared_internal_res_control(void) {
    ps2_render_info ri;
    ps2_video_render_info(&ri);
    static const int VALUES[] = { 0, 1, 2, 3, 4, 5, 6, 8 };
    auto label = [&ri](int v, char *buf, size_t n) {
        double mb = (double)(ri.bytes_at_1x * (uint64_t)(v * v)) / (1024.0 * 1024.0);
        if (v <= 0)
            snprintf(buf, n, "Auto - match screen (%ux now)",
                     ri.auto_scale < ri.max_scale ? ri.auto_scale : ri.max_scale);
        else if (v == 1)
            snprintf(buf, n, "Native - %u x %u", ri.guest_w, ri.guest_h);
        else
            snprintf(buf, n, "%dx - %u x %u  (~%.0f MB)", v, ri.guest_w * v, ri.guest_h * v, mb);
    };
    char preview[96];
    label(ps2_cfg.internal_res, preview, sizeof preview);
#ifdef __ANDROID__
    ImGui::TextUnformatted("Internal Resolution");
    ImGui::SetNextItemWidth(-FLT_MIN);
    const char *combo_id = "##internal_res";
#else
    const char *combo_id = "Internal resolution";
#endif
    if (ImGui::BeginCombo(combo_id, preview)) {
        for (int v : VALUES) {
            char buf[96];
            label(v, buf, sizeof buf);
            bool too_big = v > (int)ri.max_scale;
            if (too_big) ImGui::BeginDisabled();
            if (ImGui::Selectable(buf, ps2_cfg.internal_res == v)) {
                ps2_cfg.internal_res = v;
                ps2_ui_shared_gfx_changed(0);
            }
            if (too_big) ImGui::EndDisabled();
        }
        ImGui::EndCombo();
    }
    env_note("PS2_UPSCALE", "overrides the internal resolution");
    ps2_ui_shared_internal_res_status();
}

void ps2_ui_shared_stick_view(int s, float size) {
    SDL_Gamepad *g = ps2_video_gamepad();
    int ax = 0, ay = 0;
    if (g) {
        ax = SDL_GetGamepadAxis(g, s ? SDL_GAMEPAD_AXIS_RIGHTX : SDL_GAMEPAD_AXIS_LEFTX);
        ay = SDL_GetGamepadAxis(g, s ? SDL_GAMEPAD_AXIS_RIGHTY : SDL_GAMEPAD_AXIS_LEFTY);
    }
    const float v[4] = { ps2_pad_axis_value(ay, 0), ps2_pad_axis_value(ay, 1),
                         ps2_pad_axis_value(ax, 0), ps2_pad_axis_value(ax, 1) };
    unsigned char bx, by;
    ps2_pad_stick(ps2_cfg.deadzone, ps2_cfg.axis_scale, ps2_cfg.invert[s], v, &bx, &by);
    float rx = v[3] - v[2], ry = v[1] - v[0];
    float ox = bx < 127 ? -(127 - bx) / 127.0f : (bx - 127) / 128.0f;
    float oy = by < 127 ? -(127 - by) / 127.0f : (by - 127) / 128.0f;

    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(size, size));
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float r = size * 0.5f - 4.0f;
    ImVec2 ctr = p + ImVec2(size * 0.5f, size * 0.5f);
    dl->AddRectFilled(p, p + ImVec2(size, size), IM_COL32(18, 24, 22, 255), 6.0f);
    float scale = ps2_cfg.axis_scale > 0.01f ? ps2_cfg.axis_scale : 0.01f;
    float dzr = ps2_cfg.deadzone / scale;
    if (dzr > 0.0f)
        dl->AddCircleFilled(ctr, r * (dzr < 1.0f ? dzr : 1.0f), IM_COL32(190, 70, 70, 80), 48);
    dl->AddLine(ctr - ImVec2(r, 0.0f), ctr + ImVec2(r, 0.0f), IM_COL32(60, 72, 66, 255));
    dl->AddLine(ctr - ImVec2(0.0f, r), ctr + ImVec2(0.0f, r), IM_COL32(60, 72, 66, 255));
    dl->AddCircle(ctr, r, IM_COL32(130, 150, 140, 255), 64, 1.5f);
    if (scale > 1.0f) dl->AddCircle(ctr, r / scale, IM_COL32(100, 120, 110, 200), 64, 1.0f);
    dl->AddCircleFilled(ctr + ImVec2(rx * r, ry * r), 4.0f, IM_COL32(210, 210, 210, 220));
    dl->AddCircleFilled(ctr + ImVec2(ox * r, oy * r), 5.5f, IM_COL32(100, 235, 130, 255));
    ImGui::Text("X %3u  Y %3u", (unsigned)bx, (unsigned)by);
}

void ps2_ui_shared_binding_table(bool pad) {
    const ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH
                             | ImGuiTableFlags_SizingStretchProp;
    for (const Group &grp : GROUPS) {
        ImGui::SeparatorText(grp.title);
        ImGui::PushID(grp.title);
        if (ImGui::BeginTable("binds", 3, tf)) {
            ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 1.1f);
            ImGui::TableSetupColumn("Primary", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("Secondary", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            for (int act : grp.acts) {
#ifdef __ANDROID__
                if (act == PS2_ACT_L3) continue;
#endif
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(ps2_action_name(act));
                for (int slot = 0; slot < PS2_BIND_SLOTS; slot++) {
                    ImGui::TableSetColumnIndex(1 + slot);
                    ImGui::PushID(act * 4 + slot);
                    int code = pad ? ps2_cfg.pad[act][slot] : ps2_cfg.key[act][slot];
                    bool capturing = g_cap == (pad ? CAP_PAD : CAP_KEY)
                                  && g_cap_act == act && g_cap_slot == slot;
                    const char *label = capturing ? "..."
                                      : pad ? ps2_padbind_name(code) : ps2_key_name(code);
                    bool dim = !code && !capturing;
                    if (dim) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                    if (ImGui::Button(label, ImVec2(-FLT_MIN, 0.0f)))
                        start_capture(pad ? CAP_PAD : CAP_KEY, act, slot);
                    if (dim) ImGui::PopStyleColor();
                    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                        if (pad) bind_pad(act, slot, 0);
                        else bind_key(act, slot, 0);
                    }
                    ImGui::SetItemTooltip("Click to rebind, right-click to clear.");
                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
        }
        ImGui::PopID();
    }
}

void ps2_ui_get_viewport(ps2_ui_viewport *out) {
    if (!out) return;
#ifdef __ANDROID__
    ps2_ui_mobile_compute_viewport(out);
#else
    float w = 1280.0f, h = 720.0f;
    if (ImGui::GetCurrentContext()) {
        ImVec2 ds = ImGui::GetIO().DisplaySize;
        if (ds.x > 1.0f && ds.y > 1.0f) { w = ds.x; h = ds.y; }
    }
    out->x = 0.0f;
    out->y = 0.0f;
    out->w = w;
    out->h = h;
    out->dpi = ps2_ui_g_dpi;
    out->dp_w = w / (ps2_ui_g_dpi > 0.1f ? ps2_ui_g_dpi : 1.0f);
    out->dp_h = h / (ps2_ui_g_dpi > 0.1f ? ps2_ui_g_dpi : 1.0f);
    out->safe_l = out->safe_t = out->safe_r = out->safe_b = 0.0f;
    out->breakpoint = PS2_UI_BP_TABLET;
    out->simulated = 0;
    std::snprintf(out->label, sizeof(out->label), "%.0fx%.0f", (double)w, (double)h);
#endif
}

ps2_ui_mode ps2_ui_get_mode(void) {
    if (!g_init) return PS2_UI_MODE_GAME;
    if (ps2_touch_editor_active()) return PS2_UI_MODE_TOUCH_EDITOR;
    if (g_visible) return PS2_UI_MODE_SETTINGS;
    if (ps2_android_waiting_for_disc()) return PS2_UI_MODE_SETUP;
    return PS2_UI_MODE_GAME;
}

void ps2_ui_set_mode(ps2_ui_mode mode) {
    if (!g_init) return;
    if (mode == PS2_UI_MODE_TOUCH_EDITOR) {
        ps2_ui_set_visible(0);
        ps2_touch_editor_enter();
    } else if (mode == PS2_UI_MODE_SETTINGS) {
        if (ps2_touch_editor_active()) ps2_touch_editor_exit(0);
        ps2_ui_set_visible(1);
    } else {
        if (ps2_touch_editor_active()) ps2_touch_editor_exit(0);
        ps2_ui_set_visible(0);
    }
}

int ps2_ui_needs_redraw(void) {
    if (!g_init) return 0;
    if (ps2_ui_get_mode() != PS2_UI_MODE_GAME) return 1;
    if (ps2_agent_needs_redraw()) return 1;
    return 0;
}

int ps2_ui_init(const ps2_ui_init_info *info) {
    if (g_init) return 0;
    if (!info || !info->window) return -1;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NoMouseCursorChange;
#ifndef __ANDROID__
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
#endif
    ps2_ui_g_window = info->window;
    ps2_ui_g_max_aniso = info->max_anisotropy;
    ps2_ui_g_dpi = SDL_GetWindowDisplayScale(info->window);
    if (!(ps2_ui_g_dpi > 0.0f)) ps2_ui_g_dpi = 1.0f;

#ifdef __ANDROID__
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(info->window, &pw, &ph);
    float raw_sdl = ps2_ui_g_dpi;
    if (ps2_ui_g_dpi <= 1.05f && ph > 0) {
        ps2_ui_g_dpi = std::clamp((float)ph / 820.0f, 1.35f, 2.80f);
    } else {
        ps2_ui_g_dpi = std::clamp(ps2_ui_g_dpi, 1.25f, 3.00f);
    }
    ps2_log("ui: display=%dx%d sdl_scale=%.2f eff_dpi=%.2f", pw, ph, (double)raw_sdl, (double)ps2_ui_g_dpi);
    ps2_ui_mobile_init(info->window, ps2_ui_g_dpi);
    apply_style();
#else
    apply_style();
    ImGui::GetStyle().ScaleAllSizes(ps2_ui_g_dpi);
    ImGui::GetStyle().FontScaleDpi = ps2_ui_g_dpi;
#endif

    if (!ImGui_ImplSDL3_InitForVulkan(info->window)) {
        ps2_log("ui: the Dear ImGui SDL3 backend did not initialise");
        ImGui::DestroyContext();
        return -1;
    }
    g_color_format = info->color_format;
    ImGui_ImplVulkan_InitInfo vi = {};
    vi.ApiVersion = VK_API_VERSION_1_3;
    vi.Instance = info->instance;
    vi.PhysicalDevice = info->phys;
    vi.Device = info->device;
    vi.QueueFamily = info->queue_family;
    vi.Queue = info->queue;
    vi.DescriptorPoolSize = 32;
    vi.MinImageCount = info->image_count >= 2 ? info->image_count : 2;
    vi.ImageCount = vi.MinImageCount;
    vi.PipelineCache = info->pipeline_cache;
    if (info->render_pass != VK_NULL_HANDLE) {
        vi.UseDynamicRendering = false;
        vi.PipelineInfoMain.RenderPass = info->render_pass;
        vi.PipelineInfoMain.Subpass = 0;
    } else {
        vi.UseDynamicRendering = true;
        vi.PipelineInfoMain.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
        vi.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
        vi.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &g_color_format;
    }
    vi.CheckVkResultFn = check_vk;
    if (!ImGui_ImplVulkan_Init(&vi)) {
        ps2_log("ui: the Dear ImGui Vulkan backend did not initialise");
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        return -1;
    }
    g_init = true;
#ifdef __ANDROID__
    ps2_log("ui: Dear ImGui %s ready -- MENU or Back opens the settings menu", IMGUI_VERSION);
#else
    ps2_log("ui: Dear ImGui %s ready -- F4 opens the settings menu", IMGUI_VERSION);
#endif
    if (const char *e = getenv("PS2_UI_OPEN")) {
        ps2_ui_set_visible(1);
#ifdef __ANDROID__
        ps2_ui_mobile_set_tab(atoi(e));
#else
        g_want_tab = atoi(e);
#endif
    }
    return 0;
}

void ps2_ui_shutdown(void) {
    if (!g_init) return;
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    g_init = false;
    g_visible = false;
}

int ps2_ui_visible(void) { return g_init && g_visible; }

void ps2_ui_set_visible(int on) {
    if (!g_init || (on != 0) == g_visible) return;
    g_visible = (on != 0);
    ImGuiIO &io = ImGui::GetIO();
    io.ClearEventsQueue();
    io.ClearInputKeys();
    g_cap = CAP_NONE;
    if (g_visible) {
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
        SDL_ShowCursor();
    } else {
        io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    }
}

int ps2_ui_blocks_game_input(void) {
    if (!g_init) return 0;
    ps2_ui_mode mode = ps2_ui_get_mode();
    if (mode == PS2_UI_MODE_TOUCH_EDITOR || mode == PS2_UI_MODE_SETUP) return 1;
    return (mode == PS2_UI_MODE_SETTINGS && ps2_cfg.block_input_in_menu) ? 1 : 0;
}

int ps2_ui_event(const SDL_Event *e) {
    if (!g_init || !e) return 0;
    ps2_ui_mode mode = ps2_ui_get_mode();

    if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat) {
        if (e->key.key == SDLK_F4 || e->key.key == SDLK_AC_BACK) {
            if (mode == PS2_UI_MODE_TOUCH_EDITOR) {
                ps2_touch_editor_exit(0);
                ps2_ui_set_visible(1);
            } else if (mode == PS2_UI_MODE_SETTINGS) {
                ps2_ui_set_visible(0);
            } else {
                ps2_ui_set_visible(1);
            }
            return 1;
        }
        if (e->key.key == SDLK_ESCAPE) {
            if (mode == PS2_UI_MODE_TOUCH_EDITOR) {
                ps2_touch_editor_exit(0);
                ps2_ui_set_visible(1);
                return 1;
            }
            if (mode == PS2_UI_MODE_SETTINGS) {
                ps2_ui_set_visible(0);
                return 1;
            }
        }
    }

    if (g_cap != CAP_NONE && capture_event(e)) return 1;

    if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) {
            if (mode == PS2_UI_MODE_TOUCH_EDITOR) {
                ps2_touch_editor_exit(0);
                ps2_ui_set_visible(1);
            } else if (mode == PS2_UI_MODE_SETTINGS) {
                ps2_ui_set_visible(0);
            } else {
                ps2_ui_set_visible(1);
            }
            return 1;
        }
        if (mode == PS2_UI_MODE_SETTINGS &&
            e->gbutton.button == SDL_GAMEPAD_BUTTON_EAST &&
            !ImGui::IsAnyItemActive() &&
            !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
            ps2_ui_set_visible(0);
            return 1;
        }
    }

    if (mode == PS2_UI_MODE_GAME) {
        if (e->type == SDL_EVENT_GAMEPAD_ADDED || e->type == SDL_EVENT_GAMEPAD_REMOVED)
            ImGui_ImplSDL3_ProcessEvent(e);
        return 0;
    }

    if (mode == PS2_UI_MODE_TOUCH_EDITOR) {
        ImGui_ImplSDL3_ProcessEvent(e);
        ps2_touch_editor_event(e);
        if (e->type == SDL_EVENT_FINGER_DOWN || e->type == SDL_EVENT_FINGER_MOTION ||
            e->type == SDL_EVENT_FINGER_UP || e->type == SDL_EVENT_FINGER_CANCELED ||
            e->type == SDL_EVENT_MOUSE_BUTTON_DOWN || e->type == SDL_EVENT_MOUSE_BUTTON_UP ||
            e->type == SDL_EVENT_MOUSE_MOTION || e->type == SDL_EVENT_MOUSE_WHEEL ||
            e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP ||
            e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e->type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
            return 1;
        }
        return 0;
    }

#ifdef __ANDROID__
    if (mode == PS2_UI_MODE_SETTINGS && ps2_ui_mobile_process_touch_event(e))
        return 1;
#endif
    ImGui_ImplSDL3_ProcessEvent(e);
    if (e->type == SDL_EVENT_FINGER_DOWN || e->type == SDL_EVENT_FINGER_MOTION ||
        e->type == SDL_EVENT_FINGER_UP || e->type == SDL_EVENT_FINGER_CANCELED ||
        e->type == SDL_EVENT_MOUSE_BUTTON_DOWN || e->type == SDL_EVENT_MOUSE_BUTTON_UP ||
        e->type == SDL_EVENT_MOUSE_MOTION || e->type == SDL_EVENT_MOUSE_WHEEL ||
        e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP ||
        e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e->type == SDL_EVENT_GAMEPAD_BUTTON_UP ||
        e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
        return 1;
    }
    return 0;
}

void ps2_ui_draw(VkCommandBuffer cmd) {
    if (!g_init) return;
    ps2_ui_viewport vp;
    ps2_ui_get_viewport(&vp);
#ifdef __ANDROID__
    ps2_ui_mobile_sync_style(&vp);
#endif
    ps2_ui_mode mode = ps2_ui_get_mode();
#ifdef __ANDROID__
    ps2_update_info uinfo;
    ps2_android_get_update_info(&uinfo);
    bool show_toast = (mode == PS2_UI_MODE_GAME) && update_toast_active(uinfo);
    if (mode == PS2_UI_MODE_GAME && !ps2_cfg.show_fps && !ps2_touch_visible() && !show_toast)
        return;
#else
    if (mode == PS2_UI_MODE_GAME && !ps2_cfg.show_fps && !ps2_touch_visible())
        return;
#endif

    ImGuiIO &io = ImGui::GetIO();
    if (g_cap == CAP_PAD) io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
    else io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
#ifdef __ANDROID__
    if (mode == PS2_UI_MODE_SETUP || (mode == PS2_UI_MODE_SETTINGS && g_cap == CAP_NONE))
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    else
        io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
#endif
#ifdef __ANDROID__
    ImGui::GetStyle().FontScaleMain = ps2_ui_mobile_font_scale(&vp);
#else
    ImGui::GetStyle().FontScaleMain = ps2_cfg.ui_scale;
#endif
    update_capture_arming();

    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();

    if (mode == PS2_UI_MODE_TOUCH_EDITOR) {
        ps2_touch_editor_draw();
    } else if (mode == PS2_UI_MODE_SETTINGS) {
#ifdef __ANDROID__
        ps2_ui_mobile_draw_menu(&vp);
#else
        draw_menu();
#endif
        draw_capture_popup();
    } else if (mode == PS2_UI_MODE_SETUP) {
        draw_setup_overlay(vp);
    } else {
        ps2_touch_draw();
        if (ps2_cfg.show_fps) draw_fps();
#ifdef __ANDROID__
        if (show_toast) draw_update_toast(vp, uinfo);
#endif
    }

#ifndef __ANDROID__
    if (ps2_cfg.show_fps && mode == PS2_UI_MODE_SETTINGS) {
        draw_fps();
    }
#endif

#ifdef __ANDROID__
    ps2_ui_mobile_draw_simulated_frame(&vp);
#endif
    ImGui::Render();
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
}

void ps2_ui_swapchain_changed(uint32_t image_count) {
    if (g_init && image_count >= 2) ImGui_ImplVulkan_SetMinImageCount(image_count);
}
