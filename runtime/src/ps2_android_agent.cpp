#include "ps2_android_agent.h"
#include "ps2_android.h"
#include "ps2_touch.h"
#include "ps2_ui.h"
#include "ps2_ui_mobile.h"
#include "ps2_settings.h"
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
char g_rsp_buf[16384];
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
        "\"guest_w\":%u,\"guest_h\":%u,\"aspect\":%d,\"widescreen\":%s,"
        "\"touch_enabled\":%s,\"touch_visible\":%s,\"touch_opacity\":%.3f,"
        "\"touch_scale\":%.3f,\"touch_preset\":\"%s\",\"selected_cluster\":%d,"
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
        ps2_cfg.widescreen ? "true" : "false",
        ps2_touch_enabled() ? "true" : "false",
        ps2_touch_visible() ? "true" : "false",
        (double)ps2_touch_opacity(),
        (double)ps2_touch_global_scale(),
        ps2_touch_preset_name(ps2_touch_active_preset()),
        ps2_touch_get_selected_cluster(),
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
        ps2_arm64_jit_stats(&jit_on, &jit_blks, &jit_kb, &jit_hit);
        app(",\"jit\":{\"active\":%s,\"blocks\":%u,\"code_kb\":%u,\"cache_hit\":%s}",
            jit_on ? "true" : "false", jit_blks, jit_kb, jit_hit ? "true" : "false");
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
    app("]}}");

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
        "{\"version\":\"0.2.0-alpha\",\"group\":\"%s\",\"state\":\"%s\","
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
        ps2_phase_set(1, 1);
        ps2_gfxq_perf_set(1, 1);
        ps2_vk_perf_set(1, 1);
        std::snprintf(out_json, (size_t)out_cap, "{\"ok\":true,\"perf_active\":true,\"phases\":true}");
        return 1;
    }
    if (std::strcmp(cmd, "perf start nophases") == 0) {
        if (g_plog_fp) perf_auto_close(false);
        g_manual_perf_active = true;
        ps2_phase_set(0, 1);
        ps2_gfxq_perf_set(1, 1);
        ps2_vk_perf_set(1, 1);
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
        g_manual_perf_active = false;
        return 1;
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

        char local_rsp[16384];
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
Java_com_ac5recomp_android_AC5Activity_nativeSetSafeInsets(
    JNIEnv *env, jclass cls, jint left, jint top, jint right, jint bottom) {
    (void)env;
    (void)cls;
    ps2_android_set_safe_insets((int)left, (int)top, (int)right, (int)bottom);
    g_redraw_pulses = 4;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_ac5recomp_android_AC5Activity_nativeAgentCommand(
    JNIEnv *env, jclass cls, jstring jcmd) {
    (void)cls;
    const char *raw = jcmd ? env->GetStringUTFChars(jcmd, nullptr) : nullptr;
    char cmd_copy[512];
    std::snprintf(cmd_copy, sizeof(cmd_copy), "%s", raw ? raw : "status");
    if (raw) env->ReleaseStringUTFChars(jcmd, raw);

    char rsp[16384];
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
