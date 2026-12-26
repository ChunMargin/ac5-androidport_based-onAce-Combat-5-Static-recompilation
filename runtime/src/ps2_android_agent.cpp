/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ps2_android_agent.h"
#include "ps2_android.h"
#include "ps2_touch.h"
#ifdef __ANDROID__
#include "ps2_cam_touch.h"
#include "ps2_gyro.h"
#include "ps2_menu_touch.h"
#endif
#include "ps2_ui.h"
#include "ps2_ui_mobile.h"
#include "ps2_settings.h"
#include "ps2_aspect.h"
#include "ps2_mc_import.h"
#include "rn_hud_layout.h"
#include "ps2_perf.h"
#include "ps2_capture.h"
#include "ps2_gfxq.h"
#ifdef PS2_CLEANROOM
#include "ps2_arm64_jit.h"
#endif

#include "imgui.h"
#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <dirent.h>
#include <sys/resource.h>
#include <sys/stat.h>
#endif

#ifdef __ANDROID__
#include <jni.h>
#endif

extern "C" {
void ps2_log(const char *fmt, ...);
uint64_t ps2_kernel_vblank_count(void);
}

namespace {

pthread_mutex_t g_agent_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t  g_agent_cv   = PTHREAD_COND_INITIALIZER;

bool g_cmd_pending = false;
bool g_cmd_done    = false;
char g_cmd_buf[512];
char g_rsp_buf[24576];
int  g_redraw_pulses = 0;

/* Synthetic DualShock 2 injection state (Render thread only after tick) */
float  g_inj_val[PS2_ACT_COUNT];
Uint64 g_inj_until_ms[PS2_ACT_COUNT];

/* Automatic per-second mission/3D/FMV JSON performance logger */
bool   g_manual_perf_active = false;
FILE  *g_plog_fp = nullptr;
long   g_plog_tail_pos = 0;
char   g_plog_group[64];
char   g_plog_state[64];
char   g_plog_file[160];
char   g_plog_path[1280];
int    g_plog_samples = 0;
Uint64 g_plog_last_sample_ms = 0;
Uint64 g_plog_idle_since_ms = 0;
double g_plog_prev_cpu_u = 0.0;
double g_plog_prev_cpu_s = 0.0;
u32    g_plog_prev_jit_blks = 0;
u64    g_plog_prev_ipu_mbs = 0;
double g_plog_min_fps = 1e9;
double g_plog_max_fps = 0.0;
double g_plog_sum_fps = 0.0;
int    g_plog_sub20_s = 0;
double g_plog_sum_gpu_ms = 0.0;
double g_plog_max_gpu_ms = 0.0;
double g_plog_sum_ee_fields = 0.0;
u64    g_plog_total_dropped = 0;
u64    g_plog_total_vu_runs = 0;

const char *mode_name(ps2_ui_mode m) {
    switch (m) {
    case PS2_UI_MODE_GAME:         return "game";
    case PS2_UI_MODE_SETUP:        return "setup";
    case PS2_UI_MODE_SETTINGS:     return "settings";
    case PS2_UI_MODE_TOUCH_EDITOR: return "touch_editor";
    default:                       return "unknown";
    }
}

const char *setup_phase_name(ps2_setup_phase p) {
    switch (p) {
    case PS2_SETUP_READY:      return "ready";
    case PS2_SETUP_IDLE:       return "idle";
    case PS2_SETUP_PROCESSING: return "processing";
    case PS2_SETUP_ERROR:      return "error";
    default:                   return "unknown";
    }
}

const char *bp_name(int bp) {
    switch (bp) {
    case PS2_UI_BP_TABLET:            return "tablet";
    case PS2_UI_BP_COMPACT_LANDSCAPE: return "compact_landscape";
    default:                          return "unknown";
    }
}

char *trim_inplace(char *s) {
    while (*s && std::isspace((unsigned char)*s)) s++;
    size_t n = std::strlen(s);
    while (n > 0 && std::isspace((unsigned char)s[n - 1])) s[--n] = 0;
    return s;
}

void json_append_escaped(char *dst, size_t cap, size_t *pos, const char *src) {
    if (!dst || !pos || *pos >= cap) return;
    for (const char *p = src ? src : ""; *p && (*pos + 2 < cap); p++) {
        unsigned char ch = (unsigned char)*p;
        if (ch == '"' || ch == '\\') {
            if (*pos + 3 >= cap) break;
            dst[(*pos)++] = '\\';
            dst[(*pos)++] = (char)ch;
        } else if (ch >= 0x20) {
            dst[(*pos)++] = (char)ch;
        }
    }
    dst[*pos] = 0;
}

int action_from_name(const char *name) {
    if (!name || !*name) return -1;
    struct Map { const char *k; int act; };
    static const Map kMap[] = {
        { "select", PS2_ACT_SELECT }, { "sel", PS2_ACT_SELECT },
        { "l3", PS2_ACT_L3 }, { "r3", PS2_ACT_R3 },
        { "start", PS2_ACT_START },
        { "up", PS2_ACT_UP }, { "down", PS2_ACT_DOWN },
        { "left", PS2_ACT_LEFT }, { "right", PS2_ACT_RIGHT },
        { "l2", PS2_ACT_L2 }, { "r2", PS2_ACT_R2 },
        { "l1", PS2_ACT_L1 }, { "r1", PS2_ACT_R1 },
        { "triangle", PS2_ACT_TRIANGLE }, { "t", PS2_ACT_TRIANGLE },
        { "circle", PS2_ACT_CIRCLE }, { "o", PS2_ACT_CIRCLE },
        { "cross", PS2_ACT_CROSS }, { "x", PS2_ACT_CROSS },
        { "square", PS2_ACT_SQUARE }, { "s", PS2_ACT_SQUARE },
    };
    for (const Map &m : kMap) {
        if (SDL_strcasecmp(name, m.k) == 0) return m.act;
    }
    return -1;
}

void write_status_json(char *out, int cap, bool include_dump) {
    if (!out || cap <= 0) return;
    ps2_ui_viewport vp;
    ps2_ui_get_viewport(&vp);

    ps2_render_info ri;
    ps2_video_render_info(&ri);

    ps2_radar_map_state rms;
    ps2_radar_map_get_state(&rms);

    ps2_fov_state fst;
    ps2_aspect_get_fov_state(&fst);

#ifdef __ANDROID__
    ps2_gyro_state gst;
    ps2_gyro_get_state(&gst);
#endif

    float host_fps = 0.0f;
    if (ImGui::GetCurrentContext()) {
        host_fps = ImGui::GetIO().Framerate;
    }

    size_t pos = 0;
    auto app = [&](const char *fmt, ...) -> void {
        if (pos >= (size_t)cap) return;
        va_list ap;
        va_start(ap, fmt);
        int n = std::vsnprintf(out + pos, (size_t)cap - pos, fmt, ap);
        va_end(ap);
        if (n > 0) {
            size_t add = (size_t)n;
            pos = (pos + add < (size_t)cap) ? (pos + add) : (size_t)(cap - 1);
        }
    };

    app("{\"ok\":true,\"pid\":%d,\"cleanroom\":%s,\"setup_phase\":\"%s\",\"setup_progress\":%.2f,"
        "\"ui_mode\":\"%s\",\"tab\":%d,\"waiting_for_disc\":%s,"
        "\"vblank_fields\":%llu,\"host_fps\":%.1f,\"internal_scale\":%u,"
        "\"guest_w\":%u,\"guest_h\":%u,\"aspect_mode\":%d,\"hud_anchor\":%d,"
        "\"touch_enabled\":%s,\"touch_visible\":%s,\"touch_opacity\":%.3f,"
        "\"touch_scale\":%.3f,\"touch_preset\":\"%s\",\"selected_cluster\":%d,"
        "\"rstick_mode\":\"%s\",\"cam_zone\":\"%s\",\"cam_sensitivity\":%.2f,"
        "\"cam_invert_x\":%s,\"cam_invert_y\":%s,\"cam_indicator\":%s,"
        "\"cam_auto_recenter\":%s,\"cam_double_tap_r3\":%s,\"title_prompt_tap\":%s,"
        "\"idle_hide_sec\":%d,\"idle_hidden\":%s,"
        "\"dual_control_mode\":%s,\"dual_cam_only\":%s,\"cam_drag_active\":%s,"
        "\"radar_map_cycle\":%s,\"radar_map_active\":%s,\"radar_map_mode\":%d,\"radar_map_zoom\":%.3f,"
        "\"flight_fov\":{\"active\":%s,\"scale\":%.3f,\"base\":%.3f,\"dyn_offset\":%.4f,\"kick\":%.2f,\"cockpit\":%s,\"view_mode\":%d},"
#ifdef __ANDROID__
        "\"gyro\":{\"mode\":%d,\"available\":%s,\"open\":%s,\"active\":%s,\"rot\":%d,\"sens\":%.2f,\"world_yaw\":%s,\"view_mask\":%d,\"samples\":%llu},"
#endif
        "\"reloads\":{\"theme\":%d,\"touch\":%d},\"viewport\":{"
        "\"x\":%.1f,\"y\":%.1f,\"w\":%.1f,\"h\":%.1f,\"dpi\":%.2f,"
        "\"dp_w\":%.1f,\"dp_h\":%.1f,\"safe_l\":%.1f,\"safe_t\":%.1f,"
        "\"safe_r\":%.1f,\"safe_b\":%.1f,\"breakpoint\":\"%s\",\"simulated\":%s,\"label\":\"",
        (int)getpid(),
#ifdef PS2_CLEANROOM
        "true",
#else
        "false",
#endif
        setup_phase_name(ps2_android_setup_phase()),
        (double)ps2_android_setup_progress(),
        mode_name(ps2_ui_get_mode()),
        ps2_ui_mobile_get_tab(),
        ps2_android_waiting_for_disc() ? "true" : "false",
        (unsigned long long)ps2_kernel_vblank_count(),
        (double)host_fps,
        ri.scale, ri.guest_w, ri.guest_h,
        ps2_cfg.aspect,
        ps2_cfg.hud_layout,
        ps2_touch_enabled() ? "true" : "false",
        ps2_touch_visible() ? "true" : "false",
        (double)ps2_touch_opacity(),
        (double)ps2_touch_global_scale(),
        ps2_touch_preset_name(ps2_touch_active_preset()),
        ps2_touch_get_selected_cluster(),
        ps2_touch_rstick_mode() == PS2_TRSTICK_TOUCH_DRAG ? "touch_drag" : "virtual",
        ps2_touch_cam_zone() == PS2_TCAM_ZONE_FULL ? "full" : "right",
        (double)ps2_touch_cam_sensitivity(),
        ps2_touch_cam_invert_x() ? "true" : "false",
        ps2_touch_cam_invert_y() ? "true" : "false",
        ps2_touch_cam_indicator() ? "true" : "false",
        ps2_touch_cam_auto_recenter() ? "true" : "false",
        ps2_touch_cam_double_tap_r3() ? "true" : "false",
        ps2_touch_title_prompt_tap() ? "true" : "false",
        ps2_touch_idle_hide_sec(),
        ps2_touch_idle_hidden() ? "true" : "false",
        ps2_touch_dual_control_mode() ? "true" : "false",
        ps2_touch_dual_cam_only_active() ? "true" : "false",
        ps2_touch_cam_drag_active() ? "true" : "false",
        rms.enabled ? "true" : "false",
        rms.active ? "true" : "false",
        rms.mode,
        (double)rms.zoom,
        fst.active ? "true" : "false",
        (double)fst.active_scale,
        (double)fst.base_scale,
        (double)fst.dyn_offset,
        (double)ps2_cfg.dynamic_fov_kick,
        ps2_cfg.flight_fov_cockpit ? "true" : "false",
        fst.view_mode,
#ifdef __ANDROID__
        gst.mode,
        gst.gyro_available ? "true" : "false",
        gst.gyro_open ? "true" : "false",
        gst.active ? "true" : "false",
        (gst.display_rotation & 3) * 90,
        (double)gst.sens,
        gst.world_yaw ? "true" : "false",
        gst.view_mask,
        (unsigned long long)gst.sample_count,
#endif
        ps2_ui_mobile_theme_reload_count(),
        ps2_touch_reload_count(),
        (double)vp.x, (double)vp.y, (double)vp.w, (double)vp.h, (double)vp.dpi,
        (double)vp.dp_w, (double)vp.dp_h,
        (double)vp.safe_l, (double)vp.safe_t, (double)vp.safe_r, (double)vp.safe_b,
        bp_name(vp.breakpoint),
        vp.simulated ? "true" : "false");
    json_append_escaped(out, (size_t)cap, &pos, vp.label);
    app("\"}");

#ifdef PS2_CLEANROOM
    {
        int jit_on = 0, jit_hit = 0;
        u32 jit_blks = 0, jit_kb = 0;
        u64 slerp_clamps = 0, acosf_clamps = 0;
        ps2_arm64_jit_stats(&jit_on, &jit_blks, &jit_kb, &jit_hit);
        ps2_cleanroom_slerp_stats(&slerp_clamps, &acosf_clamps);
        app(",\"jit\":{\"active\":%s,\"blocks\":%u,\"code_kb\":%u,\"cache_hit\":%s,\"slerp_clamps\":%llu,\"acosf_clamps\":%llu}",
            jit_on ? "true" : "false", jit_blks, jit_kb, jit_hit ? "true" : "false",
            (unsigned long long)slerp_clamps, (unsigned long long)acosf_clamps);
    }
#endif

    if (include_dump) {
        ps2_touch_validation val;
        ps2_touch_validate_layout(&val);
        app(",\"validation\":{\"valid\":%s,\"overlap_count\":%d,\"out_of_bounds_count\":%d,\"overlaps\":\"",
            val.valid ? "true" : "false", val.overlap_count, val.out_of_bounds_count);
        json_append_escaped(out, (size_t)cap, &pos, val.overlap_pairs);
        app("\",\"oob\":\"");
        json_append_escaped(out, (size_t)cap, &pos, val.oob_keys);
        app("\"},\"clusters\":[");
        int cluster_count = 0;
        for (int i = 0; i < PS2_TCLUSTER_COUNT; i++) {
            ps2_touch_cluster_info ci;
            if (!ps2_touch_get_cluster_info(i, &ci)) continue;
            app("%s{\"id\":%d,\"key\":\"%s\",\"ox\":%.3f,\"oy\":%.3f,\"scale\":%.3f,"
                "\"spread\":%.3f,\"visible\":%s,\"cx\":%.1f,\"cy\":%.1f,"
                "\"bbox\":[%.1f,%.1f,%.1f,%.1f]}",
                cluster_count++ ? "," : "", ci.id, ci.key, (double)ci.ox, (double)ci.oy,
                (double)ci.scale, (double)ci.spread, ci.visible ? "true" : "false",
                (double)ci.cx, (double)ci.cy,
                (double)ci.min_x, (double)ci.min_y, (double)ci.max_x, (double)ci.max_y);
        }
        app("],\"controls\":[");
        int nc = ps2_touch_control_count();
        for (int i = 0; i < nc; i++) {
            ps2_touch_control_info ct;
            if (!ps2_touch_get_control_info(i, &ct)) continue;
            app("%s{\"key\":\"%s\",\"cluster\":%d,\"cx\":%.1f,\"cy\":%.1f,"
                "\"hw\":%.1f,\"hh\":%.1f,\"visible\":%s,\"held\":%s}",
                i ? "," : "", ct.key, ct.cluster,
                (double)ct.cx, (double)ct.cy, (double)ct.hw, (double)ct.hh,
                ct.visible ? "true" : "false", ct.held ? "true" : "false");
        }
        app("]");

#ifdef __ANDROID__
        {
            char dump_path[1200];
            std::snprintf(dump_path, sizeof(dump_path), "%s/agent_state.json", ps2_android_external_dir());
            FILE *df = std::fopen(dump_path, "w");
            if (df) {
                std::fwrite(out, 1, pos, df);
                std::fputs("}\n", df);
                std::fclose(df);
            }
        }
#endif
    }
    app("}");
}

void write_error_json(char *out, int cap, const char *err) {
    if (!out || cap <= 0) return;
    size_t pos = 0;
    const char *prefix = "{\"ok\":false,\"error\":\"";
    std::snprintf(out, (size_t)cap, "%s", prefix);
    pos = std::strlen(out);
    json_append_escaped(out, (size_t)cap, &pos, err ? err : "unknown_error");
    if (pos + 3 < (size_t)cap) {
        out[pos++] = '"';
        out[pos++] = '}';
        out[pos] = 0;
    }
}

int parse_preset_arg(const char *arg) {
    if (!arg || !*arg) return -1;
    if (std::isdigit((unsigned char)*arg)) return std::clamp(std::atoi(arg), 0, (int)PS2_TPRESET_COUNT - 1);
    if (SDL_strcasecmp(arg, "default") == 0)  return PS2_TPRESET_DEFAULT;
    if (SDL_strcasecmp(arg, "dogfight") == 0) return PS2_TPRESET_DOGFIGHT;
    if (SDL_strcasecmp(arg, "claw") == 0)     return PS2_TPRESET_CLAW;
    if (SDL_strcasecmp(arg, "compact") == 0)  return PS2_TPRESET_COMPACT;
    return -1;
}

struct proc_mem_info {
    double rss_mb;
    double hwm_mb;
    double vm_size_mb;
    double vm_peak_mb;
    int threads;
    double cpu_user_s;
    double cpu_sys_s;
};

void read_proc_mem(proc_mem_info *m) {
    std::memset(m, 0, sizeof(*m));
#ifdef __ANDROID__
    FILE *f = std::fopen("/proc/self/status", "r");
    if (f) {
        char line[256];
        while (std::fgets(line, sizeof(line), f)) {
            unsigned long kb = 0;
            int th = 0;
            if (std::sscanf(line, "VmRSS: %lu kB", &kb) == 1) m->rss_mb = (double)kb / 1024.0;
            else if (std::sscanf(line, "VmHWM: %lu kB", &kb) == 1) m->hwm_mb = (double)kb / 1024.0;
            else if (std::sscanf(line, "VmSize: %lu kB", &kb) == 1) m->vm_size_mb = (double)kb / 1024.0;
            else if (std::sscanf(line, "VmPeak: %lu kB", &kb) == 1) m->vm_peak_mb = (double)kb / 1024.0;
            else if (std::sscanf(line, "Threads: %d", &th) == 1) m->threads = th;
        }
        std::fclose(f);
    }
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        m->cpu_user_s = (double)ru.ru_utime.tv_sec + (double)ru.ru_utime.tv_usec / 1e6;
        m->cpu_sys_s = (double)ru.ru_stime.tv_sec + (double)ru.ru_stime.tv_usec / 1e6;
    }
#endif
}

struct thread_cpu_entry {
    int tid;
    char name[20];
    double user_s;
    double sys_s;
};

struct thread_cpu_delta {
    int tid;
    char name[20];
    double user_pct;
    double sys_pct;
    double total_pct;
};

thread_cpu_entry g_perf_th_base[64];
int              g_perf_th_base_n = 0;
Uint64           g_perf_th_start_ms = 0;

int read_proc_threads(thread_cpu_entry *out, int cap) {
    int n = 0;
#ifdef __ANDROID__
    if (!out || cap <= 0) return 0;
    long hz_l = sysconf(_SC_CLK_TCK);
    double hz = (hz_l > 0) ? (double)hz_l : 100.0;
    DIR *d = opendir("/proc/self/task");
    if (!d) return 0;
    struct dirent *de;
    while ((de = readdir(d)) != nullptr && n < cap) {
        if (!std::isdigit((unsigned char)de->d_name[0])) continue;
        int tid = std::atoi(de->d_name);
        if (tid <= 0) continue;
        char path[96];
        std::snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
        FILE *f = std::fopen(path, "r");
        if (!f) continue;
        char buf[512];
        size_t len = std::fread(buf, 1, sizeof(buf) - 1, f);
        std::fclose(f);
        if (len == 0) continue;
        buf[len] = 0;
        char *lp = std::strchr(buf, '(');
        char *rp = std::strrchr(buf, ')');
        if (!lp || !rp || rp <= lp || rp[1] != ' ') continue;
        thread_cpu_entry &e = out[n++];
        e.tid = tid;
        size_t nlen = (size_t)(rp - lp - 1);
        if (nlen >= sizeof(e.name)) nlen = sizeof(e.name) - 1;
        std::memcpy(e.name, lp + 1, nlen);
        e.name[nlen] = 0;
        unsigned long ut = 0, st = 0;
        int got = std::sscanf(rp + 2,
            "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &ut, &st);
        if (got == 2) {
            e.user_s = (double)ut / hz;
            e.sys_s = (double)st / hz;
        } else {
            e.user_s = 0.0;
            e.sys_s = 0.0;
        }
    }
    closedir(d);
#else
    (void)out; (void)cap;
#endif
    return n;
}

void write_jit_prof_fields(char *out, size_t cap, size_t *pos, const ps2_jit_prof_t &jp) {
    auto app = [&](const char *fmt, ...) -> void {
        if (*pos >= cap) return;
        va_list ap;
        va_start(ap, fmt);
        int n = std::vsnprintf(out + *pos, cap - *pos, fmt, ap);
        va_end(ap);
        if (n > 0) {
            size_t add = (size_t)n;
            *pos = (*pos + add < cap) ? (*pos + add) : (cap - 1);
        }
    };
    app("\"active\":%s,\"jit_active\":%s,\"blocks\":%u,\"code_kb\":%u,\"cache_hit\":%s,"
        "\"cop2_calls\":%llu,\"mmi_calls\":%llu,\"preempt_calls\":%llu,"
        "\"unaligned_calls\":%llu,\"slow_mem_calls\":%llu,\"div_calls\":%llu,"
        "\"fp_helper_calls\":%llu,\"fclamp_slow_calls\":%llu,\"vu0_adv_calls\":%llu,"
        "\"override_calls\":%llu,\"hook_calls\":%llu,\"interp_fallbacks\":%llu,"
        "\"dispatch_entries\":%llu,\"top_cop2\":[",
        jp.active ? "true" : "false", jp.jit_active ? "true" : "false",
        jp.blocks, jp.code_kb, jp.cache_hit ? "true" : "false",
        (unsigned long long)jp.cop2_calls, (unsigned long long)jp.mmi_calls,
        (unsigned long long)jp.preempt_calls, (unsigned long long)jp.unaligned_calls,
        (unsigned long long)jp.slow_mem_calls, (unsigned long long)jp.div_calls,
        (unsigned long long)jp.fp_helper_calls, (unsigned long long)jp.fclamp_slow_calls,
        (unsigned long long)jp.vu0_adv_calls, (unsigned long long)jp.override_calls,
        (unsigned long long)jp.hook_calls, (unsigned long long)jp.interp_fallbacks,
        (unsigned long long)jp.dispatch_entries);
    for (u32 i = 0; i < jp.top_cop2_n; i++) {
        app("%s{\"op\":\"", i ? "," : "");
        json_append_escaped(out, cap, pos, jp.top_cop2[i].name);
        app("\",\"bucket\":%u,\"count\":%llu}",
            jp.top_cop2[i].bucket, (unsigned long long)jp.top_cop2[i].count);
    }
    app("],\"top_mmi\":[");
    for (u32 i = 0; i < jp.top_mmi_n; i++) {
        app("%s{\"op\":\"", i ? "," : "");
        json_append_escaped(out, cap, pos, jp.top_mmi[i].name);
        app("\",\"bucket\":%u,\"count\":%llu}",
            jp.top_mmi[i].bucket, (unsigned long long)jp.top_mmi[i].count);
    }
    app("]");
}

void write_perf_json(char *out, int cap, const char *state_label) {
    if (!out || cap <= 0) return;
    ps2_vk_perf_t vk;
    ps2_gfxq_perf_t gq;
    ps2_phase_perf_t ph;
    proc_mem_info mem;
    ps2_vk_perf_snapshot(&vk);
    ps2_gfxq_perf_snapshot(&gq);
    ps2_phase_snapshot(&ph);
    read_proc_mem(&mem);

    double wall_s = vk.wall_s > 0.0 ? vk.wall_s : (gq.wall_s > 0.0 ? gq.wall_s : ph.wall_s);
    double fps = (wall_s > 0.0 && vk.submitted > 0) ? ((double)vk.submitted / wall_s) : 0.0;
    double fields_s = (wall_s > 0.0) ? ((double)gq.fields / wall_s) : 0.0;
    double vu_runs_s = (wall_s > 0.0) ? ((double)gq.vu_runs / wall_s) : 0.0;
    double draws_per_f = (vk.frames > 0) ? ((double)vk.draws / (double)vk.frames) : 0.0;
    double rt_pct = (gq.fields + gq.dropped > 0)
        ? (100.0 * (double)gq.fields / (double)(gq.fields + gq.dropped)) : 0.0;

    static const char *const kPhaseNames[PS2_PERF_PH_N] = {
        "gfxq", "vif", "unpack", "vu", "gif",
        "trx", "prim", "tex", "vkdraw", "dma", "present"
    };

    size_t pos = 0;
    auto app = [&](const char *fmt, ...) -> void {
        if (pos >= (size_t)cap) return;
        va_list ap;
        va_start(ap, fmt);
        int n = std::vsnprintf(out + pos, (size_t)cap - pos, fmt, ap);
        va_end(ap);
        if (n > 0) {
            size_t add = (size_t)n;
            pos = (pos + add < (size_t)cap) ? (pos + add) : (size_t)(cap - 1);
        }
    };

    app("{\"ok\":true,\"state\":\"%s\",\"pid\":%d,\"wall_s\":%.3f,\"gpu\":\"",
        state_label ? state_label : "snapshot", (int)getpid(), wall_s);
    json_append_escaped(out, (size_t)cap, &pos, vk.gpu_name);
    app("\",\"vk\":{\"frames\":%llu,\"submitted\":%llu,\"fps\":%.2f,\"over_16ms\":%llu,"
        "\"host_ms\":{\"avg\":{\"fence\":%.3f,\"acquire\":%.3f,\"record\":%.3f,\"submit\":%.3f,\"present\":%.3f,\"total\":%.3f},"
        "\"max\":{\"fence\":%.3f,\"acquire\":%.3f,\"record\":%.3f,\"submit\":%.3f,\"present\":%.3f,\"total\":%.3f},"
        "\"p50\":%.3f,\"p95\":%.3f,\"p99\":%.3f},"
        "\"gpu_ms\":{\"samples\":%llu,\"avg\":%.3f,\"max\":%.3f,\"scene\":%.3f,\"upscale\":%.3f},"
        "\"draws\":%llu,\"draws_per_frame\":%.1f,\"mesh_draws\":%llu,\"rp_begins\":%llu,\"snap_copies\":%llu,\"date_snaps\":%llu,\"rt_switches\":%llu,\"colclips\":%llu,\"uploads\":%llu,\"selfreads\":%llu,"
        "\"new_pipes\":%llu,\"pipe_compile_ms\":%.3f,\"npipes\":%u,"
        "\"tex_count\":%u,\"tex_mb\":%.2f,\"swap_w\":%u,\"swap_h\":%u,\"rt_scale\":%d,"
        "\"dual_src_blend\":%d,\"clip_distance\":%d},",
        (unsigned long long)vk.frames, (unsigned long long)vk.submitted, fps,
        (unsigned long long)vk.over_16ms,
        vk.host_avg_ms[0], vk.host_avg_ms[1], vk.host_avg_ms[2],
        vk.host_avg_ms[3], vk.host_avg_ms[4], vk.host_avg_ms[5],
        vk.host_max_ms[0], vk.host_max_ms[1], vk.host_max_ms[2],
        vk.host_max_ms[3], vk.host_max_ms[4], vk.host_max_ms[5],
        vk.frame_p50_ms, vk.frame_p95_ms, vk.frame_p99_ms,
        (unsigned long long)vk.gpu_samples, vk.gpu_avg_ms, vk.gpu_max_ms,
        vk.gpu_scene_ms, vk.gpu_upscale_ms,
        (unsigned long long)vk.draws, draws_per_f,
        (unsigned long long)vk.mesh_draws, (unsigned long long)vk.rp_begins,
        (unsigned long long)vk.snap_copies, (unsigned long long)vk.date_snaps,
        (unsigned long long)vk.rt_switches, (unsigned long long)vk.colclips,
        (unsigned long long)vk.uploads, (unsigned long long)vk.selfreads,
        (unsigned long long)vk.new_pipes, vk.pipe_compile_ms, vk.npipes,
        vk.tex_count, (double)vk.tex_bytes / (1024.0 * 1024.0),
        vk.swap_w, vk.swap_h, vk.rt_scale,
        vk.dual_src_blend_ok, vk.clip_distance_ok);

    app("\"gfxq\":{\"fields\":%llu,\"fields_per_s\":%.2f,\"dropped\":%llu,\"realtime_pct\":%.1f,"
        "\"async_on\":%d,\"pending\":%d,\"ring_fill_kb\":%.1f,\"ring_peak_kb\":%.1f,\"ring_cap_mb\":%.1f,"
        "\"queued_mb\":%.2f,\"wait_field_ms\":%.2f,\"wait_ring_ms\":%.2f,\"wait_drain_ms\":%.2f,"
        "\"present_n\":%llu,\"present_ms\":%.2f,\"worker_active_ms\":%.2f,"
        "\"vu_runs\":%llu,\"vu_runs_per_s\":%.2f,\"vu_insns_m\":%.3f,\"vu_guards\":%llu},",
        (unsigned long long)gq.fields, fields_s, (unsigned long long)gq.dropped, rt_pct,
        gq.gfxq_on, gq.pending,
        (double)gq.ring_fill_bytes / 1024.0, (double)gq.ring_peak_bytes / 1024.0,
        (double)gq.ring_cap_bytes / (1024.0 * 1024.0),
        (double)gq.queued_bytes / (1024.0 * 1024.0),
        gq.ee_wait_field_ms, gq.ee_wait_ring_ms, gq.ee_wait_drain_ms,
        (unsigned long long)gq.present_n, gq.present_ms, gq.worker_active_ms,
        (unsigned long long)gq.vu_runs, vu_runs_s,
        (double)gq.vu_insns / 1e6, (unsigned long long)gq.vu_guards);

    app("\"mem\":{\"rss_mb\":%.2f,\"hwm_mb\":%.2f,\"vm_size_mb\":%.2f,\"vm_peak_mb\":%.2f,"
        "\"threads\":%d,\"cpu_user_s\":%.3f,\"cpu_sys_s\":%.3f},",
        mem.rss_mb, mem.hwm_mb, mem.vm_size_mb, mem.vm_peak_mb,
        mem.threads, mem.cpu_user_s, mem.cpu_sys_s);

    app("\"phases\":{\"active\":%s,\"wall_s\":%.3f,\"tsc_span\":%llu,\"items\":[",
        ph.active ? "true" : "false", ph.wall_s, (unsigned long long)ph.tsc_span);
    int first = 1;
    for (int i = 0; i < PS2_PERF_PH_N; i++) {
        if (!ph.calls[i]) continue;
        double ms_tot = (ph.tsc_span > 0 && ph.wall_s > 0.0)
            ? ((double)ph.cycles[i] / (double)ph.tsc_span) * ph.wall_s * 1000.0 : 0.0;
        double ms_self = (ph.tsc_span > 0 && ph.wall_s > 0.0)
            ? ((double)ph.self[i] / (double)ph.tsc_span) * ph.wall_s * 1000.0 : 0.0;
        double denom = gq.fields > 0 ? (double)gq.fields : (ph.wall_s > 0.0 ? ph.wall_s * 60.0 : 1.0);
        double pct = ph.tsc_span > 0 ? (100.0 * (double)ph.self[i] / (double)ph.tsc_span) : 0.0;
        app("%s{\"name\":\"%s\",\"ms_per_field\":%.3f,\"self_ms_per_field\":%.3f,"
            "\"calls_per_field\":%.1f,\"self_pct\":%.2f,\"calls\":%llu}",
            first ? "" : ",", kPhaseNames[i],
            ms_tot / denom, ms_self / denom,
            (double)ph.calls[i] / denom, pct, (unsigned long long)ph.calls[i]);
        first = 0;
    }
    app("]}");

    {
        thread_cpu_entry cur_th[64];
        thread_cpu_delta deltas[64];
        int cur_n = read_proc_threads(cur_th, 64);
        double th_wall = wall_s > 0.05 ? wall_s
            : (g_perf_th_start_ms ? (double)(SDL_GetTicks() - g_perf_th_start_ms) / 1000.0 : 0.0);
        int dn = 0;
        if (th_wall > 0.05 && cur_n > 0) {
            for (int i = 0; i < cur_n; i++) {
                double bu = 0.0, bs = 0.0;
                for (int j = 0; j < g_perf_th_base_n; j++) {
                    if (g_perf_th_base[j].tid == cur_th[i].tid) {
                        bu = g_perf_th_base[j].user_s;
                        bs = g_perf_th_base[j].sys_s;
                        break;
                    }
                }
                double du = std::max(0.0, cur_th[i].user_s - bu);
                double ds = std::max(0.0, cur_th[i].sys_s - bs);
                double up = 100.0 * du / th_wall;
                double sp = 100.0 * ds / th_wall;
                double tp = up + sp;
                bool keep = (tp >= 0.05)
                    || std::strncmp(cur_th[i].name, "ac5_", 4) == 0
                    || std::strncmp(cur_th[i].name, "SDLThread", 9) == 0;
                if (!keep) continue;
                deltas[dn].tid = cur_th[i].tid;
                std::memcpy(deltas[dn].name, cur_th[i].name, sizeof(deltas[dn].name));
                deltas[dn].user_pct = up;
                deltas[dn].sys_pct = sp;
                deltas[dn].total_pct = tp;
                dn++;
            }
            std::sort(deltas, deltas + dn, [](const thread_cpu_delta &a, const thread_cpu_delta &b) {
                return a.total_pct > b.total_pct;
            });
        }
        int emit_n = std::min(dn, 10);
        app(",\"threads\":[");
        for (int i = 0; i < emit_n; i++) {
            app("%s{\"tid\":%d,\"name\":\"", i ? "," : "", deltas[i].tid);
            json_append_escaped(out, (size_t)cap, &pos, deltas[i].name);
            app("\",\"cpu_pct\":%.2f,\"user_pct\":%.2f,\"sys_pct\":%.2f}",
                deltas[i].total_pct, deltas[i].user_pct, deltas[i].sys_pct);
        }
        app("]");
    }

#ifdef PS2_CLEANROOM
    {
        ps2_jit_prof_t jp;
        ps2_arm64_jit_prof_snapshot(&jp);
        app(",\"jit_prof\":{");
        write_jit_prof_fields(out, (size_t)cap, &pos, jp);
        app("}");
    }
#endif

    app("}");

#ifdef __ANDROID__
    {
        char tmp_path[1200], final_path[1200];
        std::snprintf(tmp_path, sizeof(tmp_path), "%s/agent_perf.json.tmp", ps2_android_external_dir());
        std::snprintf(final_path, sizeof(final_path), "%s/agent_perf.json", ps2_android_external_dir());
        FILE *pf = std::fopen(tmp_path, "w");
        if (pf) {
            std::fwrite(out, 1, pos, pf);
            std::fputc('\n', pf);
            std::fclose(pf);
            std::rename(tmp_path, final_path);
        }
    }
#endif
}

void perf_auto_close(bool disable_counters) {
    if (!g_plog_fp) return;
    if (g_plog_samples == 0) {
        std::fclose(g_plog_fp);
        if (g_plog_path[0]) std::remove(g_plog_path);
    } else {
        double avg_fps = g_plog_sum_fps / (double)g_plog_samples;
        double min_fps = g_plog_min_fps;
        double avg_gpu = g_plog_sum_gpu_ms / (double)g_plog_samples;
        double avg_ee  = g_plog_sum_ee_fields / (double)g_plog_samples;
        std::fseek(g_plog_fp, g_plog_tail_pos, SEEK_SET);
        std::fprintf(g_plog_fp,
            "\n],\"summary\":{\"samples_s\":%d,\"avg_fps\":%.2f,\"min_fps\":%.2f,\"max_fps\":%.2f,"
            "\"sub20_fps_s\":%d,\"avg_gpu_ms\":%.3f,\"max_gpu_ms\":%.3f,"
            "\"avg_ee_fields_s\":%.2f,\"total_dropped\":%llu,\"total_vu_runs\":%llu}}\n",
            g_plog_samples, avg_fps, min_fps, g_plog_max_fps, g_plog_sub20_s,
            avg_gpu, g_plog_max_gpu_ms, avg_ee,
            (unsigned long long)g_plog_total_dropped,
            (unsigned long long)g_plog_total_vu_runs);
        std::fflush(g_plog_fp);
        std::fclose(g_plog_fp);
        ps2_log("perf-log: saved %s (%d samples, avg_fps=%.1f, min_fps=%.1f, sub20_s=%d, avg_ee=%.1f fields/s)",
                g_plog_file, g_plog_samples, avg_fps, min_fps, g_plog_sub20_s, avg_ee);
    }
    g_plog_fp = nullptr;
    g_plog_tail_pos = 0;
    g_plog_group[0] = 0;
    g_plog_state[0] = 0;
    g_plog_file[0] = 0;
    g_plog_path[0] = 0;
    g_plog_samples = 0;
    g_plog_idle_since_ms = 0;
    if (disable_counters && !g_manual_perf_active) {
        ps2_gfxq_perf_set(0, 0);
        ps2_vk_perf_set(0, 0);
    }
}

void perf_auto_open(const char *group, const char *state_name,
                    const ps2_game_state_t &gs, Uint64 now_ms) {
#ifdef __ANDROID__
    char dir[1152];
    std::snprintf(dir, sizeof(dir), "%s/perf_logs", ps2_android_external_dir());
    mkdir(dir, 0755);

    time_t tt = time(nullptr);
    struct tm tmv;
    localtime_r(&tt, &tmv);
    char ts_file[32], ts_iso[32];
    std::snprintf(ts_file, sizeof(ts_file), "%04d%02d%02d_%02d%02d%02d",
                  tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                  tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    std::snprintf(ts_iso, sizeof(ts_iso), "%04d-%02d-%02dT%02d:%02d:%02d",
                  tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                  tmv.tm_hour, tmv.tm_min, tmv.tm_sec);

    std::snprintf(g_plog_file, sizeof(g_plog_file), "%s_%s.json", group, ts_file);
    std::snprintf(g_plog_path, sizeof(g_plog_path), "%s/%s", dir, g_plog_file);

    FILE *fp = std::fopen(g_plog_path, "w");
    if (!fp) {
        ps2_log("perf-log: failed to open %s", g_plog_path);
        return;
    }

    ps2_vk_perf_t vk;
    ps2_vk_perf_snapshot(&vk);
    proc_mem_info mem;
    read_proc_mem(&mem);
    u32 jit_blks = 0;
#ifdef PS2_CLEANROOM
    int jit_on = 0, jit_hit = 0;
    u32 jit_kb = 0;
    ps2_arm64_jit_stats(&jit_on, &jit_blks, &jit_kb, &jit_hit);
#endif

    char gpu_esc[256];
    size_t gp = 0;
    gpu_esc[0] = 0;
    json_append_escaped(gpu_esc, sizeof(gpu_esc), &gp, vk.gpu_name);

    std::fprintf(fp,
        "{\"version\":\"0.3.0\",\"group\":\"%s\",\"state\":\"%s\","
        "\"scene_major\":%u,\"scene_minor\":%u,\"started_at\":\"%s\","
        "\"gpu\":\"%s\",\"rt_scale\":%d,\"swap_w\":%u,\"swap_h\":%u,"
        "\"dual_src_blend\":%d,\"samples\":[\n",
        group, state_name, gs.scene_major, gs.scene_minor, ts_iso,
        gpu_esc, vk.rt_scale, vk.swap_w, vk.swap_h, vk.dual_src_blend_ok);
    g_plog_tail_pos = std::ftell(fp);
    std::fputs("]}\n", fp);
    std::fflush(fp);

    g_plog_fp = fp;
    std::snprintf(g_plog_group, sizeof(g_plog_group), "%s", group);
    std::snprintf(g_plog_state, sizeof(g_plog_state), "%s", state_name);
    g_plog_samples = 0;
    g_plog_last_sample_ms = now_ms;
    g_plog_idle_since_ms = 0;
    g_plog_prev_cpu_u = mem.cpu_user_s;
    g_plog_prev_cpu_s = mem.cpu_sys_s;
    g_plog_prev_jit_blks = jit_blks;
    g_plog_prev_ipu_mbs = gs.ipu_mbs;
    g_plog_min_fps = 1e9;
    g_plog_max_fps = 0.0;
    g_plog_sum_fps = 0.0;
    g_plog_sub20_s = 0;
    g_plog_sum_gpu_ms = 0.0;
    g_plog_max_gpu_ms = 0.0;
    g_plog_sum_ee_fields = 0.0;
    g_plog_total_dropped = 0;
    g_plog_total_vu_runs = 0;

    ps2_vk_perf_set(1, 1);
    ps2_gfxq_perf_set(1, 1);
    ps2_log("perf-log: started %s (%s)", g_plog_file, state_name);
#else
    (void)group; (void)state_name; (void)gs; (void)now_ms;
#endif
}

void perf_auto_sample(const ps2_game_state_t &gs, const char *state_name, Uint64 now_ms) {
    if (!g_plog_fp) return;
    double dt_s = (double)(now_ms - g_plog_last_sample_ms) / 1000.0;
    if (dt_s < 0.25) return;
    g_plog_last_sample_ms = now_ms;

    ps2_vk_perf_t vk;
    ps2_gfxq_perf_t gq;
    proc_mem_info mem;
    ps2_vk_perf_snapshot(&vk);
    ps2_gfxq_perf_snapshot(&gq);
    read_proc_mem(&mem);
    ps2_vk_perf_set(1, 1);
    ps2_gfxq_perf_set(1, 1);

    int jit_on = 0, jit_hit = 0;
    u32 jit_blks = 0, jit_kb = 0;
#ifdef PS2_CLEANROOM
    ps2_arm64_jit_stats(&jit_on, &jit_blks, &jit_kb, &jit_hit);
#endif
    u32 jit_new = jit_blks >= g_plog_prev_jit_blks ? (jit_blks - g_plog_prev_jit_blks) : 0u;
    g_plog_prev_jit_blks = jit_blks;

    u64 ipu_delta = gs.ipu_mbs >= g_plog_prev_ipu_mbs ? (gs.ipu_mbs - g_plog_prev_ipu_mbs) : 0u;
    g_plog_prev_ipu_mbs = gs.ipu_mbs;
    double ipu_mb_s = (double)ipu_delta / dt_s;

    double cpu_u_pct = 100.0 * std::max(0.0, mem.cpu_user_s - g_plog_prev_cpu_u) / dt_s;
    double cpu_s_pct = 100.0 * std::max(0.0, mem.cpu_sys_s - g_plog_prev_cpu_s) / dt_s;
    g_plog_prev_cpu_u = mem.cpu_user_s;
    g_plog_prev_cpu_s = mem.cpu_sys_s;

    double wall_s = vk.wall_s > 0.0 ? vk.wall_s : dt_s;
    double fps = (wall_s > 0.0 && vk.submitted > 0) ? ((double)vk.submitted / wall_s) : 0.0;
    double ee_fields_s = (wall_s > 0.0) ? ((double)gq.fields / wall_s) : 0.0;
    double ee_rt_pct = (gq.fields + gq.dropped > 0)
        ? (100.0 * (double)gq.fields / (double)(gq.fields + gq.dropped)) : 0.0;
    double nf = vk.frames > 0 ? (double)vk.frames : 1.0;

    if (fps < g_plog_min_fps) g_plog_min_fps = fps;
    if (fps > g_plog_max_fps) g_plog_max_fps = fps;
    g_plog_sum_fps += fps;
    if (fps > 0.0 && fps < 20.0) g_plog_sub20_s++;
    g_plog_sum_gpu_ms += vk.gpu_avg_ms;
    if (vk.gpu_avg_ms > g_plog_max_gpu_ms) g_plog_max_gpu_ms = vk.gpu_avg_ms;
    g_plog_sum_ee_fields += ee_fields_s;
    g_plog_total_dropped += gq.dropped;
    g_plog_total_vu_runs += gq.vu_runs;

    std::snprintf(g_plog_state, sizeof(g_plog_state), "%s", state_name);

    std::fseek(g_plog_fp, g_plog_tail_pos, SEEK_SET);
    std::fprintf(g_plog_fp,
        "%s{\"t\":%d,\"state\":\"%s\",\"fps\":%.2f,\"over_16ms\":%llu,"
        "\"host_rec_ms\":%.3f,\"host_acq_ms\":%.3f,\"host_pres_ms\":%.3f,\"host_tot_ms\":%.3f,"
        "\"gpu_avg_ms\":%.3f,\"gpu_scene_ms\":%.3f,\"gpu_up_ms\":%.3f,\"gpu_max_ms\":%.3f,"
        "\"ee_fields_s\":%.2f,\"ee_rt_pct\":%.1f,\"dropped\":%llu,"
        "\"wait_field_ms\":%.2f,\"wait_ring_ms\":%.2f,\"ring_peak_kb\":%.1f,"
        "\"cpu_user_pct\":%.1f,\"cpu_sys_pct\":%.1f,"
        "\"jit_on\":%d,\"jit_blks\":%u,\"jit_new\":%u,\"jit_kb\":%u,"
        "\"vu_runs\":%llu,\"ipu_mb_s\":%.1f,"
        "\"draws_f\":%.1f,\"mesh_f\":%.1f,\"rp_f\":%.1f,\"self_f\":%.1f,\"snap_f\":%.1f,\"upl_f\":%.1f,"
        "\"tex_cnt\":%u,\"tex_mb\":%.2f,\"rss_mb\":%.1f}",
        g_plog_samples ? ",\n" : "",
        g_plog_samples + 1, state_name, fps, (unsigned long long)vk.over_16ms,
        vk.host_avg_ms[2], vk.host_avg_ms[1], vk.host_avg_ms[4], vk.host_avg_ms[5],
        vk.gpu_avg_ms, vk.gpu_scene_ms, vk.gpu_upscale_ms, vk.gpu_max_ms,
        ee_fields_s, ee_rt_pct, (unsigned long long)gq.dropped,
        gq.ee_wait_field_ms, gq.ee_wait_ring_ms, (double)gq.ring_peak_bytes / 1024.0,
        cpu_u_pct, cpu_s_pct,
        jit_on, jit_blks, jit_new, jit_kb,
        (unsigned long long)gq.vu_runs, ipu_mb_s,
        (double)vk.draws / nf, (double)vk.mesh_draws / nf, (double)vk.rp_begins / nf,
        (double)vk.selfreads / nf, (double)vk.snap_copies / nf, (double)vk.uploads / nf,
        vk.tex_count, (double)vk.tex_bytes / (1024.0 * 1024.0), mem.rss_mb);
    g_plog_tail_pos = std::ftell(g_plog_fp);
    std::fputs("\n]}\n", g_plog_fp);
    std::fflush(g_plog_fp);
    g_plog_samples++;
}

void perf_auto_logger_tick(Uint64 now_ms) {
    if (!ps2_cfg.perf_log || g_manual_perf_active || ps2_android_waiting_for_disc()) {
        if (g_plog_fp) perf_auto_close(true);
        return;
    }

    ps2_game_state_t gs;
    ps2_perf_get_game_state(&gs);
    u64 cur_field = ps2_kernel_vblank_count();

    bool in_mission = (gs.mission_render_field > 0 && cur_field <= gs.mission_render_field + 45u);
    bool in_fmv     = (!in_mission && gs.ipu_field > 0 && cur_field <= gs.ipu_field + 45u);
    bool in_3d      = (!in_mission && !in_fmv && gs.rn3d_field > 0 && cur_field <= gs.rn3d_field + 45u);

    char group[64] = {0};
    char state_name[64] = {0};
    if (in_mission) {
        std::snprintf(group, sizeof(group), "MISSION_S%u", gs.scene_major);
        std::snprintf(state_name, sizeof(state_name), "MISSION_S%u_%u", gs.scene_major, gs.scene_minor);
    } else if (in_fmv) {
        std::snprintf(group, sizeof(group), "FMV_S%u", gs.scene_major);
        std::snprintf(state_name, sizeof(state_name), "FMV_S%u_%u", gs.scene_major, gs.scene_minor);
    } else if (in_3d) {
        std::snprintf(group, sizeof(group), "SCENE3D_S%u", gs.scene_major);
        std::snprintf(state_name, sizeof(state_name), "SCENE3D_S%u_%u", gs.scene_major, gs.scene_minor);
    }

    if (!group[0]) {
        if (g_plog_fp) {
            if (!g_plog_idle_since_ms) g_plog_idle_since_ms = now_ms;
            if (now_ms - g_plog_idle_since_ms >= 2000u)
                perf_auto_close(true);
        }
        return;
    }

    g_plog_idle_since_ms = 0;
    if (!g_plog_fp || std::strcmp(g_plog_group, group) != 0) {
        if (g_plog_fp) perf_auto_close(false);
        perf_auto_open(group, state_name, gs, now_ms);
        return;
    }

    if (now_ms - g_plog_last_sample_ms >= 1000u) {
        perf_auto_sample(gs, state_name, now_ms);
    }
}

} /* namespace */

int ps2_agent_exec_command(const char *raw_cmd, char *out_json, int out_cap) {
    if (!raw_cmd || !out_json || out_cap <= 0) return 0;
    char buf[512];
    std::snprintf(buf, sizeof(buf), "%s", raw_cmd);
    char *cmd = trim_inplace(buf);
    if (!*cmd) {
        write_error_json(out_json, out_cap, "empty_command");
        return 0;
    }

    g_redraw_pulses = 4;

    if (std::strcmp(cmd, "ping") == 0 || std::strcmp(cmd, "status") == 0) {
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strcmp(cmd, "ui dump") == 0) {
        write_status_json(out_json, out_cap, true);
        return 1;
    }
    if (std::strncmp(cmd, "ui mode ", 8) == 0) {
        const char *m = trim_inplace(cmd + 8);
        if (std::strcmp(m, "game") == 0) {
            ps2_ui_set_mode(PS2_UI_MODE_GAME);
        } else if (std::strcmp(m, "settings") == 0) {
            ps2_ui_set_mode(PS2_UI_MODE_SETTINGS);
        } else if (std::strcmp(m, "touch_editor") == 0 || std::strcmp(m, "editor") == 0) {
            ps2_ui_set_mode(PS2_UI_MODE_TOUCH_EDITOR);
        } else {
            write_error_json(out_json, out_cap, "invalid_ui_mode");
            return 0;
        }
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strcmp(cmd, "rescan") == 0) {
        ps2_android_request_rescan();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strcmp(cmd, "touch save") == 0) {
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strcmp(cmd, "touch reload") == 0) {
        ps2_touch_reload_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch editor ", 13) == 0) {
        const char *sub = trim_inplace(cmd + 13);
        if (std::strcmp(sub, "open") == 0) {
            ps2_touch_editor_enter();
        } else if (std::strcmp(sub, "save") == 0) {
            ps2_touch_editor_exit(1);
        } else if (std::strcmp(sub, "cancel") == 0) {
            ps2_touch_editor_exit(0);
        } else {
            write_error_json(out_json, out_cap, "invalid_editor_action");
            return 0;
        }
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch opacity ", 14) == 0) {
        ps2_touch_set_opacity(std::strtof(cmd + 14, nullptr));
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch scale ", 12) == 0) {
        ps2_touch_set_global_scale(std::strtof(cmd + 12, nullptr));
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch floating ", 15) == 0) {
        ps2_touch_set_floating_sticks(std::atoi(cmd + 15));
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch diagonal ", 15) == 0) {
        ps2_touch_set_dpad_diagonal(std::atoi(cmd + 15));
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch rstick ", 13) == 0) {
        const char *arg = trim_inplace(cmd + 13);
        if (SDL_strcasecmp(arg, "drag") == 0 || SDL_strcasecmp(arg, "touch") == 0 || std::strcmp(arg, "1") == 0) {
            ps2_touch_set_rstick_mode(PS2_TRSTICK_TOUCH_DRAG);
        } else if (SDL_strcasecmp(arg, "virtual") == 0 || std::strcmp(arg, "0") == 0) {
            ps2_touch_set_rstick_mode(PS2_TRSTICK_VIRTUAL);
        } else {
            write_error_json(out_json, out_cap, "usage_touch_rstick_virtual_or_drag");
            return 0;
        }
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch camzone ", 14) == 0) {
        const char *arg = trim_inplace(cmd + 14);
        if (SDL_strcasecmp(arg, "full") == 0 || std::strcmp(arg, "1") == 0) {
            ps2_touch_set_cam_zone(PS2_TCAM_ZONE_FULL);
        } else if (SDL_strcasecmp(arg, "right") == 0 || std::strcmp(arg, "0") == 0) {
            ps2_touch_set_cam_zone(PS2_TCAM_ZONE_RIGHT);
        } else {
            write_error_json(out_json, out_cap, "usage_touch_camzone_right_or_full");
            return 0;
        }
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch camsens ", 14) == 0) {
        ps2_touch_set_cam_sensitivity(std::strtof(cmd + 14, nullptr));
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch caminvert ", 16) == 0) {
        int ix = 0, iy = 0;
        if (std::sscanf(cmd + 16, "%d %d", &ix, &iy) < 2) {
            write_error_json(out_json, out_cap, "usage_touch_caminvert_x_y");
            return 0;
        }
        ps2_touch_set_cam_invert_x(ix);
        ps2_touch_set_cam_invert_y(iy);
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch camindicator ", 19) == 0) {
        ps2_touch_set_cam_indicator(std::atoi(cmd + 19));
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch camrecenter ", 18) == 0) {
        ps2_touch_set_cam_auto_recenter(std::atoi(cmd + 18));
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch camdtap ", 14) == 0) {
        ps2_touch_set_cam_double_tap_r3(std::atoi(cmd + 14));
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch titleprompt ", 18) == 0) {
        ps2_touch_set_title_prompt_tap(std::atoi(cmd + 18));
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch idlehide ", 15) == 0) {
        ps2_touch_set_idle_hide_sec(std::atoi(cmd + 15));
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch dualcontrol ", 18) == 0) {
        ps2_touch_set_dual_control_mode(std::atoi(cmd + 18));
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "radar_cycle ", 12) == 0) {
        ps2_cfg.square_map_cycle = std::atoi(cmd + 12) ? 1 : 0;
        ps2_settings_touch(PS2_CFG_SAVE);
        ps2_settings_save();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strcmp(cmd, "fov status") == 0) {
        ps2_fov_state fst;
        ps2_aspect_get_fov_state(&fst);
        std::snprintf(out_json, out_cap,
            "{\"ok\":true,\"active\":%s,\"scale\":%.3f,\"base\":%.3f,"
            "\"dyn_offset\":%.4f,\"kick\":%.2f,\"cockpit\":%s,\"view_mode\":%d}",
            fst.active ? "true" : "false",
            (double)fst.active_scale,
            (double)fst.base_scale,
            (double)fst.dyn_offset,
            (double)ps2_cfg.dynamic_fov_kick,
            ps2_cfg.flight_fov_cockpit ? "true" : "false",
            fst.view_mode);
        return 1;
    }
    if (std::strncmp(cmd, "fov set ", 8) == 0) {
        float v = std::strtof(cmd + 8, nullptr);
        if (!std::isfinite(v)) {
            write_error_json(out_json, out_cap, "invalid_fov");
            return 0;
        }
        ps2_cfg.flight_fov_scale = std::clamp(v, 0.85f, 1.35f);
        ps2_settings_touch(PS2_CFG_SAVE);
        ps2_settings_save();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "fov cockpit ", 12) == 0) {
        ps2_cfg.flight_fov_cockpit = std::atoi(cmd + 12) ? 1 : 0;
        ps2_settings_touch(PS2_CFG_SAVE);
        ps2_settings_save();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "fov kick ", 9) == 0) {
        float v = std::strtof(cmd + 9, nullptr);
        if (!std::isfinite(v)) {
            write_error_json(out_json, out_cap, "invalid_kick");
            return 0;
        }
        ps2_cfg.dynamic_fov_kick = std::clamp(v, 0.0f, 1.0f);
        ps2_settings_touch(PS2_CFG_SAVE);
        ps2_settings_save();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strcmp(cmd, "fov reset") == 0) {
        ps2_cfg.flight_fov_scale = 1.0f;
        ps2_cfg.flight_fov_cockpit = 1;
        ps2_cfg.dynamic_fov_kick = 0.0f;
        ps2_settings_touch(PS2_CFG_SAVE);
        ps2_settings_save();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strcmp(cmd, "mc status") == 0) {
        ps2_mc_slot_dir_info dirs[16];
        int bkp = 0;
        int n = ps2_memcard_list_dirs(0, dirs, 16, &bkp);
        if (n < 0) n = 0;
        int last_ok = 1;
        char last_msg[256] = "";
        ps2_mc_import_get_last_status(&last_ok, last_msg, sizeof(last_msg));
        size_t pos = 0;
        auto app = [&](const char *fmt, ...) {
            if (pos >= (size_t)out_cap) return;
            va_list ap;
            va_start(ap, fmt);
            int w = std::vsnprintf(out_json + pos, (size_t)out_cap - pos, fmt, ap);
            va_end(ap);
            if (w > 0) pos = (pos + (size_t)w < (size_t)out_cap) ? (pos + (size_t)w) : (size_t)(out_cap - 1);
        };
        app("{\"ok\":true,\"backup_count\":%d,\"last_ok\":%s,\"last_msg\":\"",
            bkp, last_ok ? "true" : "false");
        json_append_escaped(out_json, (size_t)out_cap, &pos, last_msg);
        app("\",\"slot1_dirs\":[");
        for (int i = 0; i < n; i++) {
            app("%s{\"dir_name\":\"", i ? "," : "");
            json_append_escaped(out_json, (size_t)out_cap, &pos, dirs[i].dir_name);
            app("\",\"title\":\"");
            json_append_escaped(out_json, (size_t)out_cap, &pos, dirs[i].title);
            app("\",\"file_count\":%d,\"total_bytes\":%u,\"is_ac5_ntscu\":%s}",
                dirs[i].file_count, dirs[i].total_bytes, dirs[i].is_ac5_ntscu ? "true" : "false");
        }
        app("]}");
        return 1;
    }
    if (std::strcmp(cmd, "mc backup") == 0) {
        char bpath[1024] = "", berr[256] = "";
        int rc = ps2_memcard_backup_now(0, bpath, sizeof(bpath), berr, sizeof(berr));
        size_t pos = 0;
        if (rc == 0) {
            int w = std::snprintf(out_json, (size_t)out_cap, "{\"ok\":true,\"backup_path\":\"");
            if (w > 0) pos = (size_t)w;
            json_append_escaped(out_json, (size_t)out_cap, &pos, bpath);
            if (pos < (size_t)out_cap) std::snprintf(out_json + pos, (size_t)out_cap - pos, "\"}");
            return 1;
        }
        write_error_json(out_json, out_cap, berr[0] ? berr : "backup_failed");
        return 0;
    }
    if (std::strncmp(cmd, "mc export ", 10) == 0) {
        char dir_name[64] = "", filename[128] = "";
        if (std::sscanf(cmd + 10, "%63s %127s", dir_name, filename) != 2
            || !filename[0] || std::strchr(filename, '/') || std::strchr(filename, '\\')
            || std::strstr(filename, "..")) {
            write_error_json(out_json, out_cap, "invalid_export_args");
            return 0;
        }
        char full[1200], msg[256] = "";
        std::snprintf(full, sizeof(full), "%s/saves/%s", ps2_android_external_dir(), filename);
        int rc = ps2_mc_export_to_path(0, dir_name, full, msg, sizeof(msg));
        size_t pos = 0;
        int w = std::snprintf(out_json, (size_t)out_cap, "{\"ok\":%s,\"path\":\"", rc == 0 ? "true" : "false");
        if (w > 0) pos = (size_t)w;
        json_append_escaped(out_json, (size_t)out_cap, &pos, full);
        if (pos < (size_t)out_cap) pos += (size_t)std::snprintf(out_json + pos, (size_t)out_cap - pos, "\",\"msg\":\"");
        json_append_escaped(out_json, (size_t)out_cap, &pos, msg);
        if (pos < (size_t)out_cap) std::snprintf(out_json + pos, (size_t)out_cap - pos, "\"}");
        return rc == 0 ? 1 : 0;
    }
    if (std::strncmp(cmd, "mc inspect ", 11) == 0) {
        char filename[128] = "";
        if (std::sscanf(cmd + 11, "%127s", filename) != 1
            || !filename[0] || std::strchr(filename, '/') || std::strchr(filename, '\\')
            || std::strstr(filename, "..")) {
            write_error_json(out_json, out_cap, "invalid_inspect_filename");
            return 0;
        }
        char full[1200];
        std::snprintf(full, sizeof(full), "%s/saves/%s", ps2_android_external_dir(), filename);
        ps2_mc_import_inspect_path(full);
        ps2_mc_preview_state pv;
        ps2_mc_import_get_preview(&pv);
        ps2_mc_import_discard();
        size_t pos = 0;
        auto app = [&](const char *fmt, ...) {
            if (pos >= (size_t)out_cap) return;
            va_list ap;
            va_start(ap, fmt);
            int w = std::vsnprintf(out_json + pos, (size_t)out_cap - pos, fmt, ap);
            va_end(ap);
            if (w > 0) pos = (pos + (size_t)w < (size_t)out_cap) ? (pos + (size_t)w) : (size_t)(out_cap - 1);
        };
        const char *ks = pv.src_kind == PS2_MC_SRC_PS2_CARD ? "ps2_card"
                       : pv.src_kind == PS2_MC_SRC_PSU ? "psu" : "none";
        app("{\"ok\":%s,\"src_kind\":\"%s\",\"has_ecc\":%s,\"src_bytes\":%u,"
            "\"recommended_idx\":%d,\"error_msg\":\"",
            pv.error ? "false" : "true", ks, pv.has_ecc ? "true" : "false",
            pv.src_bytes, pv.recommended_idx);
        json_append_escaped(out_json, (size_t)out_cap, &pos, pv.error_msg);
        app("\",\"entries\":[");
        for (int i = 0; i < pv.count; i++) {
            const ps2_mc_preview_entry &en = pv.entries[i];
            app("%s{\"dir_name\":\"", i ? "," : "");
            json_append_escaped(out_json, (size_t)out_cap, &pos, en.dir_name);
            app("\",\"title\":\"");
            json_append_escaped(out_json, (size_t)out_cap, &pos, en.title);
            app("\",\"region_tag\":\"");
            json_append_escaped(out_json, (size_t)out_cap, &pos, en.region_tag);
            app("\",\"file_count\":%d,\"total_bytes\":%u,"
                "\"is_ac5_ntscu\":%s,\"region_mismatch\":%s,\"will_overwrite\":%s}",
                en.file_count, en.total_bytes,
                en.is_ac5_ntscu ? "true" : "false",
                en.region_mismatch ? "true" : "false",
                en.will_overwrite ? "true" : "false");
        }
        app("]}");
        return pv.error ? 0 : 1;
    }
    if (std::strcmp(cmd, "touch padhide") == 0) {
        ps2_touch_notify_gamepad_active();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch preset ", 13) == 0) {
        int p = parse_preset_arg(trim_inplace(cmd + 13));
        if (p < 0) {
            write_error_json(out_json, out_cap, "unknown_touch_preset");
            return 0;
        }
        ps2_touch_apply_preset(p);
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch select ", 13) == 0) {
        int cid = ps2_touch_cluster_from_name(trim_inplace(cmd + 13));
        if (cid < 0) {
            write_error_json(out_json, out_cap, "unknown_cluster");
            return 0;
        }
        ps2_touch_set_selected_cluster(cid);
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strcmp(cmd, "touch reset") == 0) {
        ps2_touch_reset_layout();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch reset ", 12) == 0) {
        int cid = ps2_touch_cluster_from_name(trim_inplace(cmd + 12));
        if (cid < 0) {
            write_error_json(out_json, out_cap, "unknown_cluster");
            return 0;
        }
        ps2_touch_reset_cluster(cid);
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch mirror ", 13) == 0) {
        int cid = ps2_touch_cluster_from_name(trim_inplace(cmd + 13));
        if (cid < 0) {
            write_error_json(out_json, out_cap, "unknown_cluster");
            return 0;
        }
        ps2_touch_mirror_cluster(cid);
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "touch set ", 10) == 0) {
        char cname[32] = "";
        float ox = 0.0f, oy = 0.0f, sc = 1.0f, sp = 1.0f;
        int vis = 1;
        int n = std::sscanf(cmd + 10, "%31s %f %f %f %f %d", cname, &ox, &oy, &sc, &sp, &vis);
        int cid = ps2_touch_cluster_from_name(cname);
        if (cid < 0 || n < 3) {
            write_error_json(out_json, out_cap, "usage_touch_set_cluster_ox_oy");
            return 0;
        }
        ps2_touch_cluster_info cur;
        ps2_touch_get_cluster_info(cid, &cur);
        if (n < 4) sc = cur.scale;
        if (n < 5) sp = cur.spread;
        if (n < 6) vis = cur.visible;
        ps2_touch_set_cluster(cid, ox, oy, sc, sp, vis);
        ps2_touch_save_now();
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strcmp(cmd, "pad clear") == 0) {
        std::memset(g_inj_val, 0, sizeof(g_inj_val));
        std::memset(g_inj_until_ms, 0, sizeof(g_inj_until_ms));
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "pad press ", 10) == 0) {
        char aname[32] = "";
        int dur_ms = 150;
        int n = std::sscanf(cmd + 10, "%31s %d", aname, &dur_ms);
        int act = (n >= 1) ? action_from_name(aname) : -1;
        if (act < 0 || act >= PS2_ACT_BUTTONS) {
            write_error_json(out_json, out_cap, "unknown_pad_action");
            return 0;
        }
        dur_ms = std::clamp(dur_ms, 20, 10000);
        g_inj_val[act] = 1.0f;
        g_inj_until_ms[act] = SDL_GetTicks() + (Uint64)dur_ms;
        write_status_json(out_json, out_cap, false);
        return 1;
    }
    if (std::strncmp(cmd, "pad stick ", 10) == 0) {
        char sname[16] = "";
        float x = 0.0f, y = 0.0f;
        int dur_ms = 500;
        int n = std::sscanf(cmd + 10, "%15s %f %f %d", sname, &x, &y, &dur_ms);
        if (n < 3) {
            write_error_json(out_json, out_cap, "usage_pad_stick_left_or_right_x_y_ms");
            return 0;
        }
        int base = (SDL_strcasecmp(sname, "right") == 0 || SDL_strcasecmp(sname, "r") == 0)
            ? PS2_ACT_RS_UP : PS2_ACT_LS_UP;
        x = std::clamp(x, -1.0f, 1.0f);
        y = std::clamp(y, -1.0f, 1.0f);
        Uint64 until = SDL_GetTicks() + (Uint64)std::clamp(dur_ms, 20, 10000);
        g_inj_val[base + 0] = y < 0.0f ? -y : 0.0f;
        g_inj_val[base + 1] = y > 0.0f ?  y : 0.0f;
        g_inj_val[base + 2] = x < 0.0f ? -x : 0.0f;
        g_inj_val[base + 3] = x > 0.0f ?  x : 0.0f;
        for (int k = 0; k < 4; k++) g_inj_until_ms[base + k] = until;
        write_status_json(out_json, out_cap, false);
        return 1;
    }

    if (std::strcmp(cmd, "cap status") == 0) {
        ps2_cap_status_t st;
        ps2_cap_get_status(&st);
        char esc[1024];
        size_t pos = 0;
        esc[0] = 0;
        json_append_escaped(esc, sizeof(esc), &pos, st.path);
        std::snprintf(out_json, (size_t)out_cap,
            "{\"ok\":true,\"active\":%s,\"pending\":%s,\"finished\":%s,"
            "\"truncated\":%s,\"fields_done\":%d,\"fields_target\":%d,"
            "\"bytes\":%llu,\"gfxq_on\":%s,\"path\":\"%s\"}",
            st.active ? "true" : "false",
            st.pending ? "true" : "false",
            st.finished ? "true" : "false",
            st.truncated ? "true" : "false",
            st.fields_done, st.fields_target,
            (unsigned long long)st.bytes_written,
            ps2_gfxq_on ? "true" : "false",
            esc);
        return 1;
    }
    if (std::strcmp(cmd, "cap start") == 0 || std::strncmp(cmd, "cap start ", 10) == 0) {
        int frames = 180;
        char fname[128] = "bench_stage1.gscap";
        if (cmd[9] == ' ') {
            std::sscanf(cmd + 10, "%d %127s", &frames, fname);
        }
        frames = std::clamp(frames, 1, 1800);
        if (!fname[0] || std::strstr(fname, "..") || std::strchr(fname, '/') || std::strchr(fname, '\\')) {
            write_error_json(out_json, out_cap, "invalid_capture_filename");
            return 0;
        }
        char full_path[1200];
        std::snprintf(full_path, sizeof(full_path), "%s/%s", ps2_android_external_dir(), fname);
        ps2_gfxq_request_sync_for_capture();
        ps2_cap_request_ex(full_path, frames, PS2_CAP_LEVEL_DMA);
        ps2_cap_status_t st;
        ps2_cap_get_status(&st);
        char esc[1024];
        size_t pos = 0;
        esc[0] = 0;
        json_append_escaped(esc, sizeof(esc), &pos, st.path);
        std::snprintf(out_json, (size_t)out_cap,
            "{\"ok\":true,\"active\":%s,\"pending\":%s,\"finished\":%s,"
            "\"truncated\":%s,\"fields_done\":%d,\"fields_target\":%d,"
            "\"bytes\":%llu,\"gfxq_on\":%s,\"path\":\"%s\"}",
            st.active ? "true" : "false",
            st.pending ? "true" : "false",
            st.finished ? "true" : "false",
            st.truncated ? "true" : "false",
            st.fields_done, st.fields_target,
            (unsigned long long)st.bytes_written,
            ps2_gfxq_on ? "true" : "false",
            esc);
        return 1;
    }
    if (std::strcmp(cmd, "cap stop") == 0) {
        ps2_cap_request_stop();
        ps2_cap_status_t st;
        ps2_cap_get_status(&st);
        char esc[1024];
        size_t pos = 0;
        esc[0] = 0;
        json_append_escaped(esc, sizeof(esc), &pos, st.path);
        std::snprintf(out_json, (size_t)out_cap,
            "{\"ok\":true,\"active\":%s,\"pending\":%s,\"finished\":%s,"
            "\"truncated\":%s,\"fields_done\":%d,\"fields_target\":%d,"
            "\"bytes\":%llu,\"gfxq_on\":%s,\"path\":\"%s\"}",
            st.active ? "true" : "false",
            st.pending ? "true" : "false",
            st.finished ? "true" : "false",
            st.truncated ? "true" : "false",
            st.fields_done, st.fields_target,
            (unsigned long long)st.bytes_written,
            ps2_gfxq_on ? "true" : "false",
            esc);
        return 1;
    }

    if (std::strcmp(cmd, "perf start") == 0 || std::strcmp(cmd, "perf start phases") == 0) {
        if (g_plog_fp) perf_auto_close(false);
        g_manual_perf_active = true;
        g_perf_th_base_n = read_proc_threads(g_perf_th_base, 64);
        g_perf_th_start_ms = SDL_GetTicks();
        ps2_phase_set(1, 1);
        ps2_gfxq_perf_set(1, 1);
        ps2_vk_perf_set(1, 1);
#ifdef PS2_CLEANROOM
        ps2_arm64_jit_prof_set(1, 1);
#endif
        std::snprintf(out_json, (size_t)out_cap, "{\"ok\":true,\"perf_active\":true,\"phases\":true}");
        return 1;
    }
    if (std::strcmp(cmd, "perf start nophases") == 0) {
        if (g_plog_fp) perf_auto_close(false);
        g_manual_perf_active = true;
        g_perf_th_base_n = read_proc_threads(g_perf_th_base, 64);
        g_perf_th_start_ms = SDL_GetTicks();
        ps2_phase_set(0, 1);
        ps2_gfxq_perf_set(1, 1);
        ps2_vk_perf_set(1, 1);
#ifdef PS2_CLEANROOM
        ps2_arm64_jit_prof_set(1, 1);
#endif
        std::snprintf(out_json, (size_t)out_cap, "{\"ok\":true,\"perf_active\":true,\"phases\":false}");
        return 1;
    }
    if (std::strcmp(cmd, "perf snapshot") == 0) {
        write_perf_json(out_json, out_cap, "running");
        return 1;
    }
    if (std::strcmp(cmd, "perf stop") == 0) {
        write_perf_json(out_json, out_cap, "stopped");
        ps2_phase_set(0, 0);
        ps2_gfxq_perf_set(0, 0);
        ps2_vk_perf_set(0, 0);
#ifdef PS2_CLEANROOM
        ps2_arm64_jit_prof_set(0, 0);
#endif
        g_manual_perf_active = false;
        return 1;
    }
    if (std::strcmp(cmd, "jit prof reset") == 0) {
#ifdef PS2_CLEANROOM
        ps2_arm64_jit_prof_set(1, 1);
        std::snprintf(out_json, (size_t)out_cap, "{\"ok\":true,\"jit_prof_reset\":true}");
        return 1;
#else
        write_error_json(out_json, out_cap, "cleanroom_disabled");
        return 0;
#endif
    }
    if (std::strcmp(cmd, "jit prof") == 0) {
#ifdef PS2_CLEANROOM
        ps2_jit_prof_t jp;
        ps2_arm64_jit_prof_snapshot(&jp);
        size_t pos = 0;
        int w = std::snprintf(out_json, (size_t)out_cap, "{\"ok\":true,\"jit_prof\":{");
        if (w > 0) pos = (size_t)w;
        write_jit_prof_fields(out_json, (size_t)out_cap, &pos, jp);
        if (pos + 3 < (size_t)out_cap) {
            out_json[pos++] = '}';
            out_json[pos++] = '}';
            out_json[pos] = 0;
        }
        return 1;
#else
        write_error_json(out_json, out_cap, "cleanroom_disabled");
        return 0;
#endif
    }
    if (std::strcmp(cmd, "perflog on") == 0) {
        ps2_cfg.perf_log = 1;
        ps2_settings_save();
        std::snprintf(out_json, (size_t)out_cap, "{\"ok\":true,\"perf_log\":true}");
        return 1;
    }
    if (std::strcmp(cmd, "perflog off") == 0) {
        ps2_cfg.perf_log = 0;
        ps2_settings_save();
        if (g_plog_fp) perf_auto_close(true);
        std::snprintf(out_json, (size_t)out_cap, "{\"ok\":true,\"perf_log\":false}");
        return 1;
    }
    if (std::strcmp(cmd, "perflog status") == 0) {
        char fesc[320];
        size_t fp = 0;
        fesc[0] = 0;
        json_append_escaped(fesc, sizeof(fesc), &fp, g_plog_file);
        std::snprintf(out_json, (size_t)out_cap,
            "{\"ok\":true,\"perf_log\":%s,\"recording\":%s,\"state\":\"%s\",\"samples\":%d,\"file\":\"%s\"}",
            ps2_cfg.perf_log ? "true" : "false",
            g_plog_fp ? "true" : "false",
            g_plog_state, g_plog_samples, fesc);
        return 1;
    }

    if (SDL_strncasecmp(cmd, "aspect", 6) == 0) {
        const char *arg = trim_inplace(cmd + 6);
        if (!*arg || SDL_strcasecmp(arg, "status") == 0) {
            ps2_aspect_state ast;
            ps2_aspect_gs_current(&ast);
            u32 sw = 0, sh = 0, cam_ra = 0, skey = 0;
            u64 cam_calls = 0, cam_scaled = 0, guest_cleared = 0;
            u64 ee_frame_seq = 0, gs_mode_flips = 0;
            int guest_locked = 0, scene_tracked = 0, scene_is_stage = 0;
            float sa = 0.0f, last_ax = 0.0f;
            ps2_aspect_get_display_info(&sw, &sh, &sa);
            ps2_aspect_stats(&cam_calls, &cam_scaled, &last_ax, &cam_ra, &skey);
            ps2_aspect_guest_lock_stats(&guest_locked, &guest_cleared);
            ps2_aspect_debug_info(&scene_tracked, &scene_is_stage, &ee_frame_seq, &gs_mode_flips);
            std::snprintf(out_json, (size_t)out_cap,
                "{\"ok\":true,\"aspect_mode\":%d,\"scene_kind\":\"%s\","
                "\"scene_tracked\":%s,\"scene_is_stage\":%s,"
                "\"ee_frame_seq\":%llu,\"gs_mode_flips\":%llu,"
                "\"swap_w\":%u,\"swap_h\":%u,\"swap_aspect\":%.4f,"
                "\"active_aspect\":%.4f,\"k_horiz\":%.4f,\"inv_k\":%.4f,"
                "\"hud_mode\":%d,\"safe_l_norm\":%.4f,\"safe_r_norm\":%.4f,"
                "\"cam_hook\":%s,\"sprite_fix\":%s,"
                "\"guest_16_9_locked\":%s,\"guest_16_9_cleared\":%llu,"
                "\"cam_calls\":%llu,\"cam_scaled\":%llu,"
                "\"last_ax\":%.4f,\"last_cam_ra\":\"0x%08X\",\"scene_key\":\"%u.%u\"}",
                ps2_cfg.aspect, ps2_aspect_mode_name(ast.mode),
                scene_tracked ? "true" : "false", scene_is_stage ? "true" : "false",
                (unsigned long long)ee_frame_seq, (unsigned long long)gs_mode_flips,
                sw, sh, (double)sa,
                (double)ast.target_aspect, (double)ast.k_horiz, (double)ast.inv_k,
                ps2_cfg.hud_layout,
                (double)ast.safe_l_norm, (double)ast.safe_r_norm,
                ps2_aspect_cam_hook_enabled() ? "true" : "false",
                ps2_aspect_sprite_fix_enabled() ? "true" : "false",
                guest_locked ? "true" : "false",
                (unsigned long long)guest_cleared,
                (unsigned long long)cam_calls, (unsigned long long)cam_scaled,
                (double)last_ax, cam_ra, (skey >> 8) & 0xFFu, skey & 0xFFu);
            return 1;
        }
        if (SDL_strncasecmp(arg, "mode ", 5) == 0) {
            int m = std::atoi(arg + 5);
            if (m < 0) m = 0; if (m > 2) m = 2;
            ps2_cfg.aspect = m;
            ps2_settings_touch(PS2_CFG_SAVE);
            std::snprintf(out_json, (size_t)out_cap, "{\"ok\":true,\"aspect_mode\":%d}", m);
            return 1;
        }
        if (SDL_strncasecmp(arg, "cam ", 4) == 0) {
            int on = std::atoi(arg + 4) ? 1 : 0;
            ps2_aspect_set_cam_hook(on);
            std::snprintf(out_json, (size_t)out_cap, "{\"ok\":true,\"cam_hook\":%s}", on ? "true" : "false");
            return 1;
        }
        if (SDL_strncasecmp(arg, "sprite ", 7) == 0) {
            int on = std::atoi(arg + 7) ? 1 : 0;
            ps2_aspect_set_sprite_fix(on);
            std::snprintf(out_json, (size_t)out_cap, "{\"ok\":true,\"sprite_fix\":%s}", on ? "true" : "false");
            return 1;
        }
        write_error_json(out_json, out_cap, "aspect_bad_arg");
        return 0;
    }

    if (SDL_strncasecmp(cmd, "hud", 3) == 0 && (cmd[3] == 0 || cmd[3] == ' ')) {
        const char *arg = trim_inplace(cmd + 3);
        if (!*arg || SDL_strcasecmp(arg, "dump") == 0) {
            rn_hud_dump_entry ents[128];
            int n = rn_hud_dump_copy(ents, 128);
            size_t pos = 0;
            auto app = [&](const char *fmt, ...) {
                if (pos >= (size_t)out_cap) return;
                va_list ap; va_start(ap, fmt);
                int w = std::vsnprintf(out_json + pos, (size_t)out_cap - pos, fmt, ap);
                va_end(ap);
                if (w > 0) pos = std::min(pos + (size_t)w, (size_t)out_cap - 1);
            };
            app("{\"ok\":true,\"count\":%d,\"elements\":[", n);
            for (int i = 0; i < n; i++) {
                const rn_hud_dump_entry &e = ents[i];
                app("%s{\"site\":\"0x%08X\",\"id\":\"%s\",\"fe\":%d,\"world\":%d,"
                    "\"prims\":%u,\"rej\":%d,\"anchor\":\"%s\",\"bbox\":[%.1f,%.1f,%.1f,%.1f]}",
                    i ? "," : "", e.site, e.id, e.is_frontend, e.is_world,
                    e.prims, e.reject, rn_hud_anchor_name(e.anchor),
                    (double)e.x0, (double)e.y0, (double)e.x1, (double)e.y1);
            }
            app("]}");
            return 1;
        }
        if (SDL_strncasecmp(arg, "reset", 5) == 0) {
            const char *id = trim_inplace(const_cast<char *>(arg + 5));
            if (*id) rn_hud_layout_reset_elem(id);
            else rn_hud_layout_reset_all();
            std::snprintf(out_json, (size_t)out_cap, "{\"ok\":true,\"reset\":\"%s\"}", *id ? id : "all");
            return 1;
        }
        if (SDL_strncasecmp(arg, "set ", 4) == 0) {
            char id[32] = {0}, astr[32] = {0};
            float ox = 0.0f, oy = 0.0f, sc = 1.0f, sp = 1.0f;
            int vis = -1;
            int got = std::sscanf(arg + 4, "%31s %31s %f %f %f %f %d", id, astr, &ox, &oy, &sc, &sp, &vis);
            if (got < 4) {
                write_error_json(out_json, out_cap, "hud_set_usage");
                return 0;
            }
            int anchor = rn_hud_parse_anchor(astr);
            if (anchor < 0) anchor = RN_HUD_ANCHOR_AUTO;
            if (got < 5) sc = 1.0f;
            if (got < 6) sp = (anchor == RN_HUD_ANCHOR_CENTER) ? 0.0f : 1.0f;
            rn_hud_layout_set(id, anchor, ox, oy, sc, sp, vis);
            ps2_cfg.hud_layout = PS2_HUD_ANCHOR_CUSTOM;
            ps2_settings_touch(PS2_CFG_SAVE);
            std::snprintf(out_json, (size_t)out_cap,
                "{\"ok\":true,\"id\":\"%s\",\"anchor\":\"%s\",\"ox\":%.1f,\"oy\":%.1f,\"scale\":%.2f,\"spread\":%.2f}",
                id, rn_hud_anchor_name(anchor), (double)ox, (double)oy, (double)sc, (double)sp);
            return 1;
        }
        write_error_json(out_json, out_cap, "hud_bad_arg");
        return 0;
    }

    if (SDL_strncasecmp(cmd, "touchcam", 8) == 0 && (cmd[8] == 0 || cmd[8] == ' ')) {
        const char *arg = trim_inplace(cmd + 8);
#ifdef __ANDROID__
        if (!*arg || SDL_strcasecmp(arg, "dump") == 0) {
            ps2_cam_touch_state st{};
            ps2_cam_touch_get_state(&st);
            const double r2d = 180.0 / 3.14159265358979323846;
            std::snprintf(out_json, (size_t)out_cap,
                "{\"ok\":true,\"flight_active\":%s,\"override_active\":%s,"
                "\"touch_held\":%s,\"gyro_hold\":%s,\"returning\":%s,\"auto_recenter\":%s,"
                "\"view_mode\":%d,\"on_ground\":%d,\"target_look\":%s,\"locked\":%s,"
                "\"cam_ptr\":\"0x%08X\",\"yaw_rad\":%.5f,\"pitch_rad\":%.5f,"
                "\"yaw_deg\":%.2f,\"pitch_deg\":%.2f,"
                "\"game_yaw_rad\":%.5f,\"game_pitch_rad\":%.5f,\"last_field\":%llu}",
                st.flight_active ? "true" : "false",
                st.override_active ? "true" : "false",
                st.touch_held ? "true" : "false",
                st.gyro_hold ? "true" : "false",
                st.returning ? "true" : "false",
                st.auto_recenter ? "true" : "false",
                st.view_mode, st.on_ground,
                st.target_look ? "true" : "false",
                st.locked ? "true" : "false",
                st.cam_ptr,
                (double)st.yaw_rad, (double)st.pitch_rad,
                (double)st.yaw_rad * r2d, (double)st.pitch_rad * r2d,
                (double)st.game_yaw_rad, (double)st.game_pitch_rad,
                (unsigned long long)st.last_field);
            return 1;
        }
        if (SDL_strncasecmp(arg, "delta ", 6) == 0) {
            float dy_deg = 0.0f, dp_deg = 0.0f;
            if (std::sscanf(arg + 6, "%f %f", &dy_deg, &dp_deg) < 2) {
                write_error_json(out_json, out_cap, "usage_touchcam_delta_dyaw_dpitch");
                return 0;
            }
            const float d2r = 3.14159265f / 180.0f;
            ps2_cam_touch_begin();
            ps2_cam_touch_add_delta(dy_deg * d2r, dp_deg * d2r);
            ps2_cam_touch_end();
            std::snprintf(out_json, (size_t)out_cap,
                "{\"ok\":true,\"dyaw_deg\":%.2f,\"dpitch_deg\":%.2f}",
                (double)dy_deg, (double)dp_deg);
            return 1;
        }
        if (SDL_strcasecmp(arg, "reset") == 0) {
            ps2_cam_touch_reset();
            std::snprintf(out_json, (size_t)out_cap, "{\"ok\":true,\"reset\":true}");
            return 1;
        }
        write_error_json(out_json, out_cap, "touchcam_bad_arg");
        return 0;
#else
        (void)arg;
        write_error_json(out_json, out_cap, "android_only");
        return 0;
#endif
    }

    if (SDL_strncasecmp(cmd, "gyro", 4) == 0 && (cmd[4] == 0 || cmd[4] == ' ')) {
        const char *arg = trim_inplace(cmd + 4);
#ifdef __ANDROID__
        auto write_gyro_json = [&]() {
            ps2_gyro_state st{};
            ps2_gyro_get_state(&st);
            char gname[192] = {0}, aname[192] = {0};
            size_t gp = 0, ap = 0;
            json_append_escaped(gname, sizeof(gname), &gp, st.gyro_name);
            json_append_escaped(aname, sizeof(aname), &ap, st.accel_name);
            std::snprintf(out_json, (size_t)out_cap,
                "{\"ok\":true,\"mode\":%d,\"gyro_available\":%s,\"accel_available\":%s,"
                "\"gyro_open\":%s,\"accel_open\":%s,\"active\":%s,\"paused\":%s,"
                "\"display_rotation\":%d,\"world_yaw\":%s,\"view_mask\":%d,"
                "\"views\":{\"hud\":%s,\"third_person\":%s,\"cockpit\":%s},\"view_mode\":%d,\"accel_valid\":%s,"
                "\"sens\":%.2f,\"invert_x\":%d,\"invert_y\":%d,"
                "\"last_yaw_rate\":%.4f,\"last_pitch_rate\":%.4f,"
                "\"gravity\":[%.3f,%.3f,%.3f],\"samples\":%llu,"
                "\"gyro_name\":\"%s\",\"accel_name\":\"%s\"}",
                st.mode,
                st.gyro_available ? "true" : "false",
                st.accel_available ? "true" : "false",
                st.gyro_open ? "true" : "false",
                st.accel_open ? "true" : "false",
                st.active ? "true" : "false",
                st.paused ? "true" : "false",
                (st.display_rotation & 3) * 90,
                st.world_yaw ? "true" : "false",
                st.view_mask,
                (st.view_mask & PS2_GYRO_VIEW_HUD) ? "true" : "false",
                (st.view_mask & PS2_GYRO_VIEW_THIRD) ? "true" : "false",
                (st.view_mask & PS2_GYRO_VIEW_COCKPIT) ? "true" : "false",
                st.current_view_mode,
                st.accel_valid ? "true" : "false",
                (double)st.sens,
                st.invert_x, st.invert_y,
                (double)st.last_yaw_rate, (double)st.last_pitch_rate,
                (double)st.gravity[0], (double)st.gravity[1], (double)st.gravity[2],
                (unsigned long long)st.sample_count,
                gname, aname);
        };

        if (!*arg || SDL_strcasecmp(arg, "status") == 0) {
            write_gyro_json();
            return 1;
        }
        if (SDL_strncasecmp(arg, "mode ", 5) == 0) {
            const char *mv = trim_inplace(const_cast<char *>(arg + 5));
            int m = -1;
            if (SDL_strcasecmp(mv, "0") == 0 || SDL_strcasecmp(mv, "off") == 0) m = PS2_GYRO_MODE_OFF;
            else if (SDL_strcasecmp(mv, "1") == 0 || SDL_strcasecmp(mv, "always") == 0) m = PS2_GYRO_MODE_ALWAYS;
            else if (SDL_strcasecmp(mv, "2") == 0 || SDL_strcasecmp(mv, "hold") == 0) m = PS2_GYRO_MODE_HOLD;
            if (m < 0) {
                write_error_json(out_json, out_cap, "usage_gyro_mode_0_1_2");
                return 0;
            }
            ps2_cfg.gyro_mode = m;
            if (m != PS2_GYRO_MODE_OFF) {
                ps2_touch_set_rstick_mode(PS2_TRSTICK_TOUCH_DRAG);
            }
            ps2_settings_touch(PS2_CFG_SAVE);
            ps2_gyro_tick();
            if (m == PS2_GYRO_MODE_OFF) ps2_cam_touch_recenter();
            write_gyro_json();
            return 1;
        }
        if (SDL_strncasecmp(arg, "views ", 6) == 0) {
            int a = 0, b = 0, c = 0;
            int got = std::sscanf(arg + 6, "%d %d %d", &a, &b, &c);
            if (got == 1) {
                ps2_cfg.gyro_view_mask = std::clamp(a, 0, (int)PS2_GYRO_VIEW_ALL);
            } else if (got >= 3) {
                int mask = 0;
                if (a) mask |= PS2_GYRO_VIEW_HUD;
                if (b) mask |= PS2_GYRO_VIEW_THIRD;
                if (c) mask |= PS2_GYRO_VIEW_COCKPIT;
                ps2_cfg.gyro_view_mask = mask;
            } else {
                write_error_json(out_json, out_cap, "usage_gyro_views_mask_0_7");
                return 0;
            }
            ps2_settings_touch(PS2_CFG_SAVE);
            ps2_gyro_tick();
            write_gyro_json();
            return 1;
        }
        if (SDL_strncasecmp(arg, "sens ", 5) == 0) {
            float sv = std::strtof(arg + 5, nullptr);
            if (!std::isfinite(sv)) {
                write_error_json(out_json, out_cap, "usage_gyro_sens");
                return 0;
            }
            ps2_cfg.gyro_sens = std::clamp(sv, 0.30f, 3.00f);
            ps2_settings_touch(PS2_CFG_SAVE);
            write_gyro_json();
            return 1;
        }
        if (SDL_strncasecmp(arg, "invert ", 7) == 0) {
            int ix = 0, iy = 0;
            if (std::sscanf(arg + 7, "%d %d", &ix, &iy) < 2) {
                write_error_json(out_json, out_cap, "usage_gyro_invert_x_y");
                return 0;
            }
            ps2_cfg.gyro_invert_x = ix ? 1 : 0;
            ps2_cfg.gyro_invert_y = iy ? 1 : 0;
            ps2_settings_touch(PS2_CFG_SAVE);
            write_gyro_json();
            return 1;
        }
        if (SDL_strncasecmp(arg, "world ", 6) == 0) {
            ps2_cfg.gyro_world_yaw = std::atoi(arg + 6) ? 1 : 0;
            ps2_settings_touch(PS2_CFG_SAVE);
            write_gyro_json();
            return 1;
        }
        if (SDL_strcasecmp(arg, "recenter") == 0) {
            ps2_cam_touch_recenter();
            write_gyro_json();
            return 1;
        }
        if (SDL_strcasecmp(arg, "reset") == 0) {
            ps2_cfg.gyro_mode = PS2_GYRO_MODE_OFF;
            ps2_cfg.gyro_sens = 1.0f;
            ps2_cfg.gyro_invert_x = 0;
            ps2_cfg.gyro_invert_y = 0;
            ps2_cfg.gyro_world_yaw = 1;
            ps2_cfg.gyro_view_mask = PS2_GYRO_VIEW_ALL;
            ps2_settings_touch(PS2_CFG_SAVE);
            ps2_gyro_tick();
            ps2_cam_touch_recenter();
            write_gyro_json();
            return 1;
        }
        write_error_json(out_json, out_cap, "gyro_bad_arg");
        return 0;
#else
        (void)arg;
        write_error_json(out_json, out_cap, "android_only");
        return 0;
#endif
    }

    if (SDL_strncasecmp(cmd, "touchmenu", 9) == 0 && (cmd[9] == 0 || cmd[9] == ' ')) {
        const char *arg = trim_inplace(cmd + 9);
        if (!*arg || SDL_strcasecmp(arg, "dump") == 0) {
#ifdef __ANDROID__
            ps2_menu_touch_snapshot snap{};
            ps2_menu_touch_get_snapshot(&snap);
            int smode = ps2_menu_touch_screen_mode();
            ps2_title_prompt_state tp{};
            ps2_menu_touch_get_title_prompt(&tp);
            ps2_present_rect pr{};
            int pr_ok = ps2_video_get_present_rect(&pr);
            size_t pos = 0;
            auto app = [&](const char *fmt, ...) -> void {
                if (pos >= (size_t)out_cap) return;
                va_list ap;
                va_start(ap, fmt);
                int n = std::vsnprintf(out_json + pos, (size_t)out_cap - pos, fmt, ap);
                va_end(ap);
                if (n > 0) {
                    size_t add = (size_t)n;
                    pos = (pos + add < (size_t)out_cap) ? (pos + add) : (size_t)(out_cap - 1);
                }
            };
            app("{\"ok\":true,\"active\":%s,\"screen_mode\":\"%s\",\"in_flight\":%s,\"depth\":%d,\"sel\":%d,\"max\":%d,"
                "\"stepping\":%s,\"step_target_depth\":%d,\"step_target_idx\":%d,"
                "\"draw_field\":%llu,\"input_field\":%llu,"
                "\"title_prompt\":{\"active\":%s,\"is_arcade\":%s,\"suppressed\":%s,\"alpha\":%.3f},"
                "\"present_rect\":{\"valid\":%s,\"host_x\":%.1f,\"host_y\":%.1f,"
                "\"host_w\":%.1f,\"host_h\":%.1f,\"swap_w\":%.1f,\"swap_h\":%.1f,"
                "\"guest_w\":%.1f,\"guest_h\":%.1f},\"items\":[",
                snap.active ? "true" : "false",
                ps2_menu_touch_screen_mode_name(smode),
                snap.in_flight ? "true" : "false",
                snap.active_depth, snap.active_sel, snap.active_max,
                snap.stepping ? "true" : "false",
                snap.step_target_depth, snap.step_target_idx,
                (unsigned long long)snap.draw_field,
                (unsigned long long)snap.input_field,
                tp.active ? "true" : "false",
                tp.is_arcade ? "true" : "false",
                tp.suppressed ? "true" : "false",
                (double)tp.alpha,
                pr_ok ? "true" : "false",
                (double)pr.host_x, (double)pr.host_y,
                (double)pr.host_w, (double)pr.host_h,
                (double)pr.swap_w, (double)pr.swap_h,
                (double)pr.guest_w, (double)pr.guest_h);
            for (int i = 0; i < snap.count; i++) {
                const ps2_menu_touch_item &it = snap.items[i];
                float hx0 = 0.0f, hy0 = 0.0f, hx1 = 0.0f, hy1 = 0.0f;
                if (pr_ok) {
                    ps2_menu_touch_item_host_rect(&it, pr.swap_w, pr.swap_h, &hx0, &hy0, &hx1, &hy1);
                }
                app("%s{\"depth\":%u,\"index\":%u,\"enabled\":%s,\"selected\":%s,\"label\":\"",
                    i ? "," : "",
                    (unsigned)it.depth, (unsigned)it.index,
                    it.enabled ? "true" : "false",
                    it.selected ? "true" : "false");
                json_append_escaped(out_json, (size_t)out_cap, &pos, it.label);
                app("\",\"ps2\":[%.1f,%.1f,%.1f,%.1f],\"host\":[%.1f,%.1f,%.1f,%.1f],\"cx\":%.1f,\"cy\":%.1f}",
                    (double)it.x0, (double)it.y0, (double)it.x1, (double)it.y1,
                    (double)hx0, (double)hy0, (double)hx1, (double)hy1,
                    (double)((hx0 + hx1) * 0.5f), (double)((hy0 + hy1) * 0.5f));
            }
            app("]}");
            return 1;
#else
            write_error_json(out_json, out_cap, "android_only");
            return 0;
#endif
        }
        write_error_json(out_json, out_cap, "touchmenu_bad_arg");
        return 0;
    }

    if (SDL_strncasecmp(cmd, "update", 6) == 0 && (cmd[6] == 0 || cmd[6] == ' ')) {
        const char *arg = trim_inplace(cmd + 6);
        if (!*arg || SDL_strcasecmp(arg, "status") == 0) {
            ps2_update_info uinfo;
            ps2_android_get_update_info(&uinfo);
            const char *st_name = "idle";
            switch (uinfo.status) {
            case PS2_UPDATE_CHECKING:   st_name = "checking";   break;
            case PS2_UPDATE_UP_TO_DATE: st_name = "up_to_date"; break;
            case PS2_UPDATE_AVAILABLE:  st_name = "available";  break;
            case PS2_UPDATE_ERROR:      st_name = "error";      break;
            default:                    st_name = "idle";       break;
            }
            char ver_esc[128] = {0}, tag_esc[128] = {0}, url_esc[512] = {0};
            size_t vp = 0, tp = 0, up = 0;
            json_append_escaped(ver_esc, sizeof(ver_esc), &vp, uinfo.current_version);
            json_append_escaped(tag_esc, sizeof(tag_esc), &tp, uinfo.latest_tag);
            json_append_escaped(url_esc, sizeof(url_esc), &up, uinfo.release_url);
            std::snprintf(out_json, (size_t)out_cap,
                "{\"ok\":true,\"recomp_launcher\":%s,\"check_updates\":%s,\"status\":\"%s\",\"dismissed\":%s,"
                "\"current_version\":\"%s\",\"latest_tag\":\"%s\",\"release_url\":\"%s\"}",
                ps2_android_is_recomp_launcher() ? "true" : "false",
                ps2_cfg.check_updates ? "true" : "false",
                st_name,
                uinfo.dismissed ? "true" : "false",
                ver_esc, tag_esc, url_esc);
            return 1;
        }
        if (SDL_strcasecmp(arg, "check") == 0) {
            if (ps2_android_is_recomp_launcher()) {
                std::snprintf(out_json, (size_t)out_cap,
                    "{\"ok\":true,\"triggered\":false,\"suppressed_by\":\"recomp_launcher\"}");
                return 1;
            }
            ps2_android_check_updates(1);
            std::snprintf(out_json, (size_t)out_cap, "{\"ok\":true,\"triggered\":true}");
            return 1;
        }
        write_error_json(out_json, out_cap, "update_bad_arg");
        return 0;
    }

    if (ps2_ui_mobile_exec_command(cmd)) {
        write_status_json(out_json, out_cap, false);
        return 1;
    }

    write_error_json(out_json, out_cap, "unknown_command");
    return 0;
}

void ps2_agent_tick(void) {
    ps2_touch_service();
    ps2_ui_mobile_poll_hot_files();

    Uint64 now = SDL_GetTicks();
    perf_auto_logger_tick(now);
    for (int i = 0; i < PS2_ACT_COUNT; i++) {
        if (g_inj_until_ms[i] != 0 && now >= g_inj_until_ms[i]) {
            g_inj_val[i] = 0.0f;
            g_inj_until_ms[i] = 0;
        }
    }

    pthread_mutex_lock(&g_agent_lock);
    if (g_cmd_pending) {
        char local_cmd[512];
        std::snprintf(local_cmd, sizeof(local_cmd), "%s", g_cmd_buf);
        g_cmd_pending = false;
        pthread_mutex_unlock(&g_agent_lock);

        char local_rsp[24576];
        ps2_agent_exec_command(local_cmd, local_rsp, (int)sizeof(local_rsp));

        pthread_mutex_lock(&g_agent_lock);
        std::snprintf(g_rsp_buf, sizeof(g_rsp_buf), "%s", local_rsp);
        g_cmd_done = true;
        pthread_cond_broadcast(&g_agent_cv);
    }
    pthread_mutex_unlock(&g_agent_lock);
}

void ps2_agent_apply_pad(float value[PS2_ACT_COUNT]) {
    if (!value) return;
    Uint64 now = SDL_GetTicks();
    perf_auto_logger_tick(now);
    for (int i = 0; i < PS2_ACT_COUNT; i++) {
        if (g_inj_until_ms[i] != 0 && now < g_inj_until_ms[i]) {
            if (g_inj_val[i] > value[i]) value[i] = g_inj_val[i];
        }
    }
}

int ps2_agent_has_pad_override(void) {
    Uint64 now = SDL_GetTicks();
    perf_auto_logger_tick(now);
    for (int i = 0; i < PS2_ACT_COUNT; i++) {
        if (g_inj_until_ms[i] != 0 && now < g_inj_until_ms[i] && g_inj_val[i] > 0.0f) {
            return 1;
        }
    }
    return 0;
}

int ps2_agent_needs_redraw(void) {
    if (g_redraw_pulses > 0) {
        g_redraw_pulses--;
        return 1;
    }
    return 0;
}

void ps2_agent_perf_log_status(int *recording, char *state_buf, int state_cap,
                               int *seconds_logged, char *file_buf, int file_cap) {
    if (recording) *recording = g_plog_fp ? 1 : 0;
    if (seconds_logged) *seconds_logged = g_plog_samples;
    if (state_buf && state_cap > 0)
        std::snprintf(state_buf, (size_t)state_cap, "%s", g_plog_state);
    if (file_buf && file_cap > 0)
        std::snprintf(file_buf, (size_t)file_cap, "%s", g_plog_file);
}

#ifdef __ANDROID__
extern "C" JNIEXPORT void JNICALL
Java_com_aeroee_android_AeroActivity_nativeSetSafeInsets(
    JNIEnv *env, jclass cls, jint left, jint top, jint right, jint bottom) {
    (void)env;
    (void)cls;
    ps2_android_set_safe_insets((int)left, (int)top, (int)right, (int)bottom);
    g_redraw_pulses = 4;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_aeroee_android_AeroActivity_nativeAgentCommand(
    JNIEnv *env, jclass cls, jstring jcmd) {
    (void)cls;
    const char *raw = jcmd ? env->GetStringUTFChars(jcmd, nullptr) : nullptr;
    char cmd_copy[512];
    std::snprintf(cmd_copy, sizeof(cmd_copy), "%s", raw ? raw : "status");
    if (raw) env->ReleaseStringUTFChars(jcmd, raw);

    char rsp[24576];
    pthread_mutex_lock(&g_agent_lock);
    std::snprintf(g_cmd_buf, sizeof(g_cmd_buf), "%s", cmd_copy);
    g_cmd_done = false;
    g_cmd_pending = true;

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 800 * 1000 * 1000;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += ts.tv_nsec / 1000000000L;
        ts.tv_nsec %= 1000000000L;
    }
    while (!g_cmd_done) {
        if (pthread_cond_timedwait(&g_agent_cv, &g_agent_lock, &ts) != 0) {
            break;
        }
    }
    if (g_cmd_done) {
        std::snprintf(rsp, sizeof(rsp), "%s", g_rsp_buf);
    } else {
        g_cmd_pending = false;
        write_error_json(rsp, (int)sizeof(rsp), "timeout_render_thread_idle");
    }
    pthread_mutex_unlock(&g_agent_lock);
    return env->NewStringUTF(rsp);
}
#endif
