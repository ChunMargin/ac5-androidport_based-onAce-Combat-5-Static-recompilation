/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ps2_android_replay.h"
#include "ps2_android.h"
#include "ps2_capture.h"
#include "ps2_hle.h"
#include "ps2_perf.h"
#include "ps2_runtime.h"
#include "ps2_settings.h"
#include "ps2_vk.h"
#include "rn.h"

#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void ps2_gs_write_reg(u32 reg, u64 val);
void ps2_gs_priv_write(u32 addr, u64 val);
int  ps2_gs_present(void);
void ps2_gif_transfer(const ps2_reg128 *data, u32 qwc);
void ps2_vif_fifo(int which, const ps2_reg128 *q);
void ps2_vif_write(int which, u32 word);
void ps2_vif_fbrst(int which, u32 val);
void ps2_vif_clear_stall(int which);
int  ps2_vif_stalled(int which);
void ps2_gs_stats(u64 *prims, u64 *pixels, u64 *regs);
void ps2_gs_trx_stats(u64 *transfers, u64 *pixels);
void ps2_mmio_w32(u32 a, u32 v);
void ps2_vu_perf(u64 *insns, u64 *runs);
void ps2_gs_tex_cache_stats(u64 *hits, u64 *misses, u64 *texels, u64 *scan);
void ps2_gs_cap_save(ps2_gs_capstate *st);
void ps2_gs_cap_load(const ps2_gs_capstate *st);
void ps2_vu_cap_load(const ps2_vu_capstate *st);
void ps2_gif_cap_load(const ps2_gif_capstate *st);

#define RB_CAP (8u << 20)
#define MAX_BENCH_PASSES 16

typedef struct {
    char cap_path[1024];
    char out_path[1024];
    char shot_path[1024];
    int  warmup;
    int  loops;
    u32  field_limit;
    int  nopresent;
    int  phases;
} replay_cfg_t;

typedef struct {
    u64 fields, records;
    u64 regs, prims, trx;
    u64 vu_insns, vu_runs;
    u64 tex_hits, tex_misses, tex_texels, tex_scan;
    u64 exp_regs, exp_prims, exp_trx;
    u32 mismatch_fields;
    u32 first_mismatch;
    int closed;
} pass_result_t;

typedef struct {
    double wall_s;
    double wall_ms_per_field;
    double effective_fps;
    double gpu_fps;
    double rss_mb;
    double hwm_mb;
    pass_result_t pr;
    ps2_vk_perf_t vk;
} pass_metrics_t;

typedef struct {
    double mean;
    double min;
    double max;
    double stddev;
    double cv_pct;
} agg_stat_t;

static FILE   *rf;
static u8     *rbuf;
static size_t  rb_n, rb_p;
static u8     *rb_scratch_raw, *rb_scratch;
static size_t  rb_scratch_n;
static u64     rb_consumed;

static ps2_cap_hdr      hdr;
static ps2_gs_capstate  gst;
static ps2_vu_capstate  vst;
static ps2_gif_capstate fst;
static u8 *snap_vram, *snap_spr;
static u8 *snap_vu1_mem, *snap_vu1_micro, *snap_vu0_mem, *snap_vu0_micro;

static int env_int_clamped(const char *name, int dflt, int lo, int hi) {
    const char *e = getenv(name);
    int v = (e && *e) ? (int)strtol(e, NULL, 0) : dflt;
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return v;
}

static void json_escape(char *dst, size_t cap, const char *src) {
    size_t pos = 0;
    if (!dst || cap == 0) return;
    for (const char *p = src ? src : ""; *p && pos + 2 < cap; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            if (pos + 3 >= cap) break;
            dst[pos++] = '\\';
            dst[pos++] = (char)c;
        } else if (c >= 0x20) {
            dst[pos++] = (char)c;
        }
    }
    dst[pos] = '\0';
}

static void write_error_file(const char *out_path, const char *err_msg) {
    char tmp[1100];
    char esc[512];
    FILE *f;
    snprintf(tmp, sizeof(tmp), "%s.tmp", out_path);
    json_escape(esc, sizeof(esc), err_msg);
    f = fopen(tmp, "w");
    if (!f) {
        ps2_log("AC5ReplayBench: failed writing error JSON to %s", out_path);
        return;
    }
    fprintf(f, "{\"ok\":false,\"error\":\"%s\"}\n", esc);
    fclose(f);
    rename(tmp, out_path);
}

static void read_proc_rss(double *rss_mb, double *hwm_mb) {
    FILE *f;
    char line[256];
    *rss_mb = 0.0;
    *hwm_mb = 0.0;
    f = fopen("/proc/self/status", "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        unsigned long kb = 0;
        if (sscanf(line, "VmRSS: %lu kB", &kb) == 1) *rss_mb = (double)kb / 1024.0;
        else if (sscanf(line, "VmHWM: %lu kB", &kb) == 1) *hwm_mb = (double)kb / 1024.0;
    }
    fclose(f);
}

static int rb_fill(size_t need) {
    if (rb_n - rb_p >= need) return 1;
    memmove(rbuf, rbuf + rb_p, rb_n - rb_p);
    rb_n -= rb_p;
    rb_p = 0;
    while (rb_n < need) {
        size_t got = fread(rbuf + rb_n, 1, RB_CAP - rb_n, rf);
        if (!got) return 0;
        rb_n += got;
    }
    return 1;
}

static const u8 *rb_take(size_t n) {
    const u8 *p;
    if (!rb_fill(n)) return NULL;
    p = rbuf + rb_p;
    rb_p += n;
    rb_consumed += n;
    return p;
}

static const u8 *rb_payload(size_t n) {
    size_t have;
    if (n > rb_scratch_n) {
        u8 *p = (u8 *)realloc(rb_scratch_raw, n + 16u);
        if (!p) return NULL;
        rb_scratch_raw = p;
        rb_scratch = (u8 *)(((uintptr_t)p + 15u) & ~(uintptr_t)15u);
        rb_scratch_n = n;
    }
    have = rb_n - rb_p;
    if (have > n) have = n;
    memcpy(rb_scratch, rbuf + rb_p, have);
    rb_p += have;
    if (have < n && fread(rb_scratch + have, 1, n - have, rf) != n - have)
        return NULL;
    rb_consumed += n;
    return rb_scratch;
}

static u8  rd_u8(int *ok)  { const u8 *p = rb_take(1); if (!p) { *ok = 0; return 0; } return *p; }
static u32 rd_u32(int *ok) { const u8 *p = rb_take(4); u32 v; if (!p) { *ok = 0; return 0; } memcpy(&v, p, 4); return v; }
static u64 rd_u64(int *ok) { const u8 *p = rb_take(8); u64 v; if (!p) { *ok = 0; return 0; } memcpy(&v, p, 8); return v; }

static u8 *slurp_block(FILE *f, u32 n, int *ok) {
    u8 *p;
    if (!n) return NULL;
    p = (u8 *)malloc(n);
    if (!p) { *ok = 0; return NULL; }
    if (fread(p, 1, n, f) != n) {
        free(p);
        *ok = 0;
        return NULL;
    }
    return p;
}

static void copy_into(u8 *dst, u32 dst_n, const u8 *src, u32 src_n) {
    if (!dst || !src) return;
    memcpy(dst, src, src_n < dst_n ? src_n : dst_n);
}

static void restore_snapshot(void) {
    u32 n = 0;
    u8 *p;
    p = ps2_gs_vram_ptr(&n);
    copy_into(p, n, snap_vram, hdr.vram_size);
    if (ps2_spr) copy_into(ps2_spr, PS2_SPR_SIZE, snap_spr, hdr.spr_size);
    p = ps2_vu_cap_mem(1, &n);   copy_into(p, n, snap_vu1_mem,   hdr.vu1_mem_size);
    p = ps2_vu_cap_micro(1, &n); copy_into(p, n, snap_vu1_micro, hdr.vu1_micro_size);
    p = ps2_vu_cap_mem(0, &n);   copy_into(p, n, snap_vu0_mem,   hdr.vu0_mem_size);
    p = ps2_vu_cap_micro(0, &n); copy_into(p, n, snap_vu0_micro, hdr.vu0_micro_size);
    ps2_vu_cap_load(&vst);
    ps2_gif_cap_load(&fst);
    ps2_gs_cap_load(&gst);
    ps2_cap_dict_reset();
}

static void replay_pass(u32 field_limit, pass_result_t *res) {
    u64 base_prims, base_pixels, base_regs, base_trx, base_tpix;
    u64 base_vi, base_vr;
    u64 base_th, base_tm, base_tt, base_ts;
    u64 last_regs, last_prims, last_trx;
    u64 exp_r = 0, exp_p = 0, exp_t = 0;
    int have_exp = 0;
    int ok = 1;
    u64 stream_end = hdr.stream_bytes;

    if (!stream_end && hdr.index_off > hdr.stream_off)
        stream_end = hdr.index_off - hdr.stream_off;

    memset(res, 0, sizeof(*res));
    res->first_mismatch = 0xFFFFFFFFu;
    ps2_gs_stats(&base_prims, &base_pixels, &base_regs);
    ps2_gs_trx_stats(&base_trx, &base_tpix);
    ps2_vu_perf(&base_vi, &base_vr);
    ps2_gs_tex_cache_stats(&base_th, &base_tm, &base_tt, &base_ts);
    last_regs = base_regs;
    last_prims = base_prims;
    last_trx = base_trx;

    fseek(rf, (long)hdr.stream_off, SEEK_SET);
    rb_n = rb_p = 0;
    rb_consumed = 0;

    while (ok && (!stream_end || rb_consumed < stream_end)) {
        u8 op = rd_u8(&ok);
        if (!ok) break;
        res->records++;
        switch (op) {
        case PS2_CAP_OP_REG: {
            u32 r = rd_u8(&ok);
            u64 v = rd_u64(&ok);
            if (ok) ps2_gs_write_reg(r, v);
            break;
        }
        case PS2_CAP_OP_HWRUN: {
            u32 n = rd_u32(&ok);
            for (u32 i = 0; ok && i < n; i++) {
                u64 v = rd_u64(&ok);
                if (ok) ps2_gs_write_reg(0x54u, v);
            }
            break;
        }
        case PS2_CAP_OP_PRIV: {
            u32 a = rd_u32(&ok);
            u64 v = rd_u64(&ok);
            if (ok) ps2_gs_priv_write(a, v);
            break;
        }
        case PS2_CAP_OP_VIFW: {
            u32 ch = rd_u8(&ok);
            u32 w = rd_u32(&ok);
            if (ok) ps2_vif_write((int)ch, w);
            break;
        }
        case PS2_CAP_OP_FBRST: {
            u32 ch = rd_u8(&ok);
            u32 v = rd_u32(&ok);
            if (ok) ps2_vif_fbrst((int)(ch & 1u), v);
            break;
        }
        case PS2_CAP_OP_VIFCLR: {
            u32 ch = rd_u8(&ok);
            if (ok) ps2_vif_clear_stall((int)(ch & 1u));
            break;
        }
        case PS2_CAP_OP_MMIO: {
            u32 a = rd_u32(&ok);
            u32 v = rd_u32(&ok);
            if (ok) ps2_mmio_w32(a, v);
            break;
        }
        case PS2_CAP_OP_TAG: {
            u32 kind = rd_u8(&ok);
            u32 a = rd_u32(&ok);
            u32 b = rd_u32(&ok);
            if (ok) rn_gs_tag(kind, a, b);
            break;
        }
        case PS2_CAP_OP_INTENT: {
            u32 len = rd_u32(&ok);
            const u8 *p;
            if (!ok) break;
            p = len ? rb_payload(len) : NULL;
            if (len && !p) { ok = 0; break; }
            rn_gs_intent(p, len);
            break;
        }
        case PS2_CAP_OP_VIFQW:
        case PS2_CAP_OP_GIFQW: {
            int is_vif = (op == PS2_CAP_OP_VIFQW);
            u32 ch = is_vif ? (u32)rd_u8(&ok) : 0u;
            u32 qwc = rd_u32(&ok);
            const u8 *p;
            if (!ok || !qwc) break;
            p = rb_payload((size_t)qwc * 16u);
            if (!p) { ok = 0; break; }
            ps2_cap_dict_insert(p, qwc * 16u);
            if (is_vif) {
                if (!ps2_vif_stalled((int)(ch & 1u))) {
                    for (u32 i = 0; i < qwc; i++) {
                        ps2_vif_fifo((int)(ch & 1u), &((const ps2_reg128 *)p)[i]);
                        if (ps2_vif_stalled((int)(ch & 1u))) break;
                    }
                }
            } else {
                ps2_gif_transfer((const ps2_reg128 *)p, qwc);
            }
            break;
        }
        case PS2_CAP_OP_VIFREF:
        case PS2_CAP_OP_GIFREF: {
            int is_vif = (op == PS2_CAP_OP_VIFREF);
            u32 ch = is_vif ? (u32)rd_u8(&ok) : 0u;
            u32 slot = rd_u32(&ok);
            u32 len = 0;
            const u8 *p;
            if (!ok) break;
            p = ps2_cap_dict_get(slot, &len);
            if (!p || !len) {
                ps2_log("AC5ReplayBench: empty dictionary slot %u at record %llu",
                        slot, (unsigned long long)res->records);
                ok = 0;
                break;
            }
            if (is_vif) {
                u32 qwc = len / 16u;
                if (!ps2_vif_stalled((int)(ch & 1u))) {
                    for (u32 i = 0; i < qwc; i++) {
                        ps2_vif_fifo((int)(ch & 1u), &((const ps2_reg128 *)p)[i]);
                        if (ps2_vif_stalled((int)(ch & 1u))) break;
                    }
                }
            } else {
                ps2_gif_transfer((const ps2_reg128 *)p, len / 16u);
            }
            break;
        }
        case PS2_CAP_OP_STATS:
            exp_r = rd_u64(&ok);
            exp_p = rd_u64(&ok);
            exp_t = rd_u64(&ok);
            have_exp = ok;
            break;
        case PS2_CAP_OP_FIELD: {
            u32 field = rd_u32(&ok);
            u32 parity = rd_u32(&ok);
            u64 prims, pixels, regs, trx, tpix;
            if (!ok) break;
            ps2_gs_set_field_parity(parity);
            if (!ps2_gs_present() || ps2_vk_closed()) {
                res->closed = 1;
                ok = 0;
                break;
            }
            res->fields++;
            ps2_gs_stats(&prims, &pixels, &regs);
            ps2_gs_trx_stats(&trx, &tpix);
            if (have_exp) {
                u64 dr = regs - last_regs;
                u64 dp = prims - last_prims;
                u64 dt = trx - last_trx;
                res->exp_regs += exp_r;
                res->exp_prims += exp_p;
                res->exp_trx += exp_t;
                if (dr != exp_r || dp != exp_p || dt != exp_t) {
                    if (res->mismatch_fields == 0) {
                        res->first_mismatch = field;
                        ps2_log("AC5ReplayBench: mismatch at field %u: "
                                "regs %llu/%llu prims %llu/%llu trx %llu/%llu",
                                field,
                                (unsigned long long)dr, (unsigned long long)exp_r,
                                (unsigned long long)dp, (unsigned long long)exp_p,
                                (unsigned long long)dt, (unsigned long long)exp_t);
                    }
                    res->mismatch_fields++;
                }
            }
            last_regs = regs;
            last_prims = prims;
            last_trx = trx;
            have_exp = 0;
            if (field_limit && res->fields >= field_limit) ok = 0;
            break;
        }
        case PS2_CAP_OP_END:
            ok = 0;
            break;
        default:
            ps2_log("AC5ReplayBench: bad record tag %u at record %llu",
                    (unsigned)op, (unsigned long long)res->records);
            ok = 0;
            break;
        }
    }

    {
        u64 prims, pixels, regs, trx, tpix, vi, vr, th_, tm, tt, ts;
        ps2_gs_stats(&prims, &pixels, &regs);
        ps2_gs_trx_stats(&trx, &tpix);
        ps2_vu_perf(&vi, &vr);
        ps2_gs_tex_cache_stats(&th_, &tm, &tt, &ts);
        res->tex_hits = th_ - base_th;
        res->tex_misses = tm - base_tm;
        res->tex_texels = tt - base_tt;
        res->tex_scan = ts - base_ts;
        res->regs = regs - base_regs;
        res->prims = prims - base_prims;
        res->trx = trx - base_trx;
        res->vu_insns = vi - base_vi;
        res->vu_runs = vr - base_vr;
    }
}

static void compute_agg(const double *vals, int n, agg_stat_t *out) {
    double sum = 0.0, var = 0.0;
    memset(out, 0, sizeof(*out));
    if (n <= 0) return;
    out->min = out->max = vals[0];
    for (int i = 0; i < n; i++) {
        sum += vals[i];
        if (vals[i] < out->min) out->min = vals[i];
        if (vals[i] > out->max) out->max = vals[i];
    }
    out->mean = sum / (double)n;
    if (n > 1) {
        for (int i = 0; i < n; i++) {
            double d = vals[i] - out->mean;
            var += d * d;
        }
        out->stddev = sqrt(var / (double)(n - 1));
    }
    if (out->mean > 1e-9)
        out->cv_pct = (out->stddev / out->mean) * 100.0;
}

static void free_snapshot(void) {
    free(snap_vu1_mem);   snap_vu1_mem = NULL;
    free(snap_vu1_micro); snap_vu1_micro = NULL;
    free(snap_vu0_mem);   snap_vu0_mem = NULL;
    free(snap_vu0_micro); snap_vu0_micro = NULL;
    free(snap_vram);      snap_vram = NULL;
    free(snap_spr);       snap_spr = NULL;
    free(rbuf);           rbuf = NULL;
    free(rb_scratch_raw); rb_scratch_raw = NULL;
    rb_scratch = NULL;
    rb_scratch_n = 0;
    if (rf) { fclose(rf); rf = NULL; }
    ps2_cap_dict_reset();
}

static void write_result_json(const replay_cfg_t *cfg, const pass_metrics_t *passes, int n_passes) {
    char tmp[1100], esc_path[512], esc_gpu[256];
    double v_gpu_scene[MAX_BENCH_PASSES], v_gpu_up[MAX_BENCH_PASSES], v_gpu_tot[MAX_BENCH_PASSES];
    double v_host_rec[MAX_BENCH_PASSES], v_host_tot[MAX_BENCH_PASSES];
    double v_wall_ms[MAX_BENCH_PASSES], v_eff_fps[MAX_BENCH_PASSES], v_gpu_fps[MAX_BENCH_PASSES];
    agg_stat_t s_gpu_scene, s_gpu_up, s_gpu_tot, s_host_rec, s_host_tot, s_wall_ms, s_eff_fps, s_gpu_fps;
    u64 total_mismatch = 0;
    const pass_metrics_t *ref = &passes[n_passes - 1];
    FILE *f;

    for (int i = 0; i < n_passes; i++) {
        v_gpu_scene[i] = passes[i].vk.gpu_scene_ms;
        v_gpu_up[i]    = passes[i].vk.gpu_upscale_ms;
        v_gpu_tot[i]   = passes[i].vk.gpu_avg_ms;
        v_host_rec[i]  = passes[i].vk.host_avg_ms[2];
        v_host_tot[i]  = passes[i].vk.host_avg_ms[5];
        v_wall_ms[i]   = passes[i].wall_ms_per_field;
        v_eff_fps[i]   = passes[i].effective_fps;
        v_gpu_fps[i]   = passes[i].gpu_fps;
        total_mismatch += passes[i].pr.mismatch_fields;
    }

    compute_agg(v_gpu_scene, n_passes, &s_gpu_scene);
    compute_agg(v_gpu_up,    n_passes, &s_gpu_up);
    compute_agg(v_gpu_tot,   n_passes, &s_gpu_tot);
    compute_agg(v_host_rec,  n_passes, &s_host_rec);
    compute_agg(v_host_tot,  n_passes, &s_host_tot);
    compute_agg(v_wall_ms,   n_passes, &s_wall_ms);
    compute_agg(v_eff_fps,   n_passes, &s_eff_fps);
    compute_agg(v_gpu_fps,   n_passes, &s_gpu_fps);

    json_escape(esc_path, sizeof(esc_path), cfg->cap_path);
    json_escape(esc_gpu, sizeof(esc_gpu), ref->vk.gpu_name);

    snprintf(tmp, sizeof(tmp), "%s.tmp", cfg->out_path);
    f = fopen(tmp, "w");
    if (!f) {
        ps2_log("AC5ReplayBench: failed to open %s for writing", tmp);
        return;
    }

    fprintf(f, "{\n");
    fprintf(f, "  \"ok\": true,\n");
    fprintf(f, "  \"capture\": {\"path\": \"%s\", \"level\": \"%s\", \"fields\": %u, \"records\": %llu, \"stream_mb\": %.2f, \"truncated\": %s},\n",
            esc_path, hdr.level == PS2_CAP_LEVEL_DMA ? "dma" : "gs",
            hdr.nfields, (unsigned long long)hdr.nrec,
            (double)hdr.stream_bytes / (1024.0 * 1024.0),
            hdr.truncated ? "true" : "false");
    fprintf(f, "  \"config\": {\"warmup\": %d, \"loops\": %d, \"field_limit\": %u, \"nopresent\": %s, \"phases\": %s},\n",
            cfg->warmup, cfg->loops, cfg->field_limit,
            cfg->nopresent ? "true" : "false", cfg->phases ? "true" : "false");
    fprintf(f, "  \"fidelity\": {\"total_mismatch_fields\": %llu, \"exact_match\": %s},\n",
            (unsigned long long)total_mismatch, total_mismatch == 0 ? "true" : "false");

    fprintf(f, "  \"summary\": {\n");
    fprintf(f, "    \"gpu\": \"%s\",\n", esc_gpu);
    fprintf(f, "    \"rt_scale\": %d, \"swap_w\": %u, \"swap_h\": %u,\n",
            ref->vk.rt_scale, ref->vk.swap_w, ref->vk.swap_h);
    fprintf(f, "    \"gpu_scene_ms\": {\"mean\": %.3f, \"min\": %.3f, \"max\": %.3f, \"stddev\": %.3f, \"cv_pct\": %.2f},\n",
            s_gpu_scene.mean, s_gpu_scene.min, s_gpu_scene.max, s_gpu_scene.stddev, s_gpu_scene.cv_pct);
    fprintf(f, "    \"gpu_upscale_ms\": {\"mean\": %.3f, \"min\": %.3f, \"max\": %.3f, \"stddev\": %.3f, \"cv_pct\": %.2f},\n",
            s_gpu_up.mean, s_gpu_up.min, s_gpu_up.max, s_gpu_up.stddev, s_gpu_up.cv_pct);
    fprintf(f, "    \"gpu_total_ms\": {\"mean\": %.3f, \"min\": %.3f, \"max\": %.3f, \"stddev\": %.3f, \"cv_pct\": %.2f},\n",
            s_gpu_tot.mean, s_gpu_tot.min, s_gpu_tot.max, s_gpu_tot.stddev, s_gpu_tot.cv_pct);
    fprintf(f, "    \"host_record_ms\": {\"mean\": %.3f, \"min\": %.3f, \"max\": %.3f, \"stddev\": %.3f, \"cv_pct\": %.2f},\n",
            s_host_rec.mean, s_host_rec.min, s_host_rec.max, s_host_rec.stddev, s_host_rec.cv_pct);
    fprintf(f, "    \"host_total_ms\": {\"mean\": %.3f, \"min\": %.3f, \"max\": %.3f, \"stddev\": %.3f, \"cv_pct\": %.2f},\n",
            s_host_tot.mean, s_host_tot.min, s_host_tot.max, s_host_tot.stddev, s_host_tot.cv_pct);
    fprintf(f, "    \"wall_ms_per_field\": {\"mean\": %.3f, \"min\": %.3f, \"max\": %.3f, \"stddev\": %.3f, \"cv_pct\": %.2f},\n",
            s_wall_ms.mean, s_wall_ms.min, s_wall_ms.max, s_wall_ms.stddev, s_wall_ms.cv_pct);
    fprintf(f, "    \"effective_fps\": {\"mean\": %.2f, \"min\": %.2f, \"max\": %.2f, \"stddev\": %.2f, \"cv_pct\": %.2f},\n",
            s_eff_fps.mean, s_eff_fps.min, s_eff_fps.max, s_eff_fps.stddev, s_eff_fps.cv_pct);
    fprintf(f, "    \"gpu_fps\": {\"mean\": %.2f, \"min\": %.2f, \"max\": %.2f, \"stddev\": %.2f, \"cv_pct\": %.2f},\n",
            s_gpu_fps.mean, s_gpu_fps.min, s_gpu_fps.max, s_gpu_fps.stddev, s_gpu_fps.cv_pct);
    {
        double fcnt = ref->pr.fields > 0 ? (double)ref->pr.fields : 1.0;
        fprintf(f, "    \"draws\": %llu, \"draws_per_frame\": %.1f, \"mesh_draws\": %llu, \"rp_begins\": %llu, "
                "\"snap_copies\": %llu, \"date_snaps\": %llu, \"rt_switches\": %llu, \"colclips\": %llu, "
                "\"uploads\": %llu, \"selfreads\": %llu, \"new_pipes\": %llu, \"npipes\": %u, "
                "\"tex_count\": %u, \"tex_mb\": %.2f, \"rss_mb\": %.2f, \"hwm_mb\": %.2f\n",
                (unsigned long long)ref->vk.draws,
                (double)ref->vk.draws / fcnt,
                (unsigned long long)ref->vk.mesh_draws,
                (unsigned long long)ref->vk.rp_begins,
                (unsigned long long)ref->vk.snap_copies,
                (unsigned long long)ref->vk.date_snaps,
                (unsigned long long)ref->vk.rt_switches,
                (unsigned long long)ref->vk.colclips,
                (unsigned long long)ref->vk.uploads,
                (unsigned long long)ref->vk.selfreads,
                (unsigned long long)ref->vk.new_pipes,
                ref->vk.npipes,
                ref->vk.tex_count,
                (double)ref->vk.tex_bytes / (1024.0 * 1024.0),
                ref->rss_mb, ref->hwm_mb);
    }
    fprintf(f, "  },\n");

    fprintf(f, "  \"passes\": [\n");
    for (int i = 0; i < n_passes; i++) {
        const pass_metrics_t *p = &passes[i];
        fprintf(f, "    {\"pass\": %d, \"fields\": %llu, \"mismatch_fields\": %u, \"wall_s\": %.3f, "
                "\"wall_ms_per_field\": %.3f, \"effective_fps\": %.2f, \"gpu_fps\": %.2f, "
                "\"gpu_samples\": %llu, \"gpu_scene_ms\": %.3f, \"gpu_upscale_ms\": %.3f, \"gpu_total_ms\": %.3f, \"gpu_max_ms\": %.3f, "
                "\"host_record_ms\": %.3f, \"host_total_ms\": %.3f, "
                "\"draws\": %llu, \"mesh_draws\": %llu, \"rp_begins\": %llu, \"snap_copies\": %llu, "
                "\"date_snaps\": %llu, \"rt_switches\": %llu, \"colclips\": %llu, "
                "\"uploads\": %llu, \"selfreads\": %llu, \"new_pipes\": %llu, \"pipe_compile_ms\": %.3f, "
                "\"tex_count\": %u, \"tex_mb\": %.2f, \"rss_mb\": %.2f, \"hwm_mb\": %.2f}%s\n",
                i + 1,
                (unsigned long long)p->pr.fields,
                p->pr.mismatch_fields,
                p->wall_s, p->wall_ms_per_field, p->effective_fps, p->gpu_fps,
                (unsigned long long)p->vk.gpu_samples,
                p->vk.gpu_scene_ms, p->vk.gpu_upscale_ms, p->vk.gpu_avg_ms, p->vk.gpu_max_ms,
                p->vk.host_avg_ms[2], p->vk.host_avg_ms[5],
                (unsigned long long)p->vk.draws,
                (unsigned long long)p->vk.mesh_draws,
                (unsigned long long)p->vk.rp_begins,
                (unsigned long long)p->vk.snap_copies,
                (unsigned long long)p->vk.date_snaps,
                (unsigned long long)p->vk.rt_switches,
                (unsigned long long)p->vk.colclips,
                (unsigned long long)p->vk.uploads,
                (unsigned long long)p->vk.selfreads,
                (unsigned long long)p->vk.new_pipes,
                p->vk.pipe_compile_ms,
                p->vk.tex_count,
                (double)p->vk.tex_bytes / (1024.0 * 1024.0),
                p->rss_mb, p->hwm_mb,
                (i + 1 < n_passes) ? "," : "");
    }
    fprintf(f, "  ]\n}\n");
    fclose(f);
    rename(tmp, cfg->out_path);
    ps2_log("AC5ReplayBench: wrote result JSON to %s", cfg->out_path);
}

static void *replay_worker_main(void *arg) {
    const replay_cfg_t *cfg = (const replay_cfg_t *)arg;
    pass_metrics_t passes[MAX_BENCH_PASSES];
    int n_passes = 0;
    int ok = 1;

    rf = fopen(cfg->cap_path, "rb");
    if (!rf) {
        ps2_log("AC5ReplayBench: cannot open capture %s", cfg->cap_path);
        write_error_file(cfg->out_path, "cannot_open_capture");
        ps2_video_request_stop();
        return NULL;
    }
    if (fread(&hdr, sizeof(hdr), 1, rf) != 1 || memcmp(hdr.magic, PS2_CAP_MAGIC, 6) != 0) {
        ps2_log("AC5ReplayBench: bad magic in %s", cfg->cap_path);
        write_error_file(cfg->out_path, "invalid_gscap_magic");
        goto done;
    }
    if (hdr.version != PS2_CAP_VERSION) {
        ps2_log("AC5ReplayBench: unsupported version %u", hdr.version);
        write_error_file(cfg->out_path, "unsupported_gscap_version");
        goto done;
    }
    if (hdr.gs_state_size != (u32)sizeof(ps2_gs_capstate)
        || hdr.vu_state_size != (u32)sizeof(ps2_vu_capstate)
        || hdr.gif_state_size != (u32)sizeof(ps2_gif_capstate)) {
        ps2_log("AC5ReplayBench: state size mismatch %u/%u/%u vs %zu/%zu/%zu",
                hdr.gs_state_size, hdr.vu_state_size, hdr.gif_state_size,
                sizeof(ps2_gs_capstate), sizeof(ps2_vu_capstate), sizeof(ps2_gif_capstate));
        write_error_file(cfg->out_path, "state_size_mismatch");
        goto done;
    }

    if (fread(&gst, sizeof(gst), 1, rf) != 1 || fread(&vst, sizeof(vst), 1, rf) != 1) {
        write_error_file(cfg->out_path, "short_gs_vu_state");
        goto done;
    }
    snap_vu1_mem   = slurp_block(rf, hdr.vu1_mem_size, &ok);
    snap_vu1_micro = slurp_block(rf, hdr.vu1_micro_size, &ok);
    snap_vu0_mem   = slurp_block(rf, hdr.vu0_mem_size, &ok);
    snap_vu0_micro = slurp_block(rf, hdr.vu0_micro_size, &ok);
    if (!ok || fread(&fst, sizeof(fst), 1, rf) != 1) {
        write_error_file(cfg->out_path, "short_vu_or_gif_state");
        goto done;
    }
    snap_vram = slurp_block(rf, hdr.vram_size, &ok);
    snap_spr  = slurp_block(rf, hdr.spr_size, &ok);
    if (!ok) {
        write_error_file(cfg->out_path, "short_vram_or_spr_state");
        goto done;
    }

    if (hdr.nblk) {
        u32 bmbytes = (hdr.nblk + 7u) / 8u;
        u8 *bm = (u8 *)malloc(bmbytes);
        if (!bm || fread(bm, 1, bmbytes, rf) != bmbytes) {
            free(bm);
            write_error_file(cfg->out_path, "short_ram_bitmap");
            goto done;
        }
        for (u32 b = 0; b < hdr.nblk; b++) {
            if (bm[b >> 3] & (1u << (b & 7u))) {
                size_t bsz = (size_t)1u << hdr.blk_shift;
                if (fread(ps2_ram + ((u64)b << hdr.blk_shift), 1, bsz, rf) != bsz) {
                    free(bm);
                    write_error_file(cfg->out_path, "short_ram_block");
                    goto done;
                }
            }
        }
        free(bm);
    }

    rn_vp_preparse();

    rbuf = (u8 *)malloc(RB_CAP);
    if (!rbuf) {
        write_error_file(cfg->out_path, "out_of_memory_rbuf");
        goto done;
    }

    ps2_cap_dict_config(hdr.dict_slots, hdr.dict_min, hdr.dict_max, hdr.dict_budget);
    ps2_log("AC5ReplayBench: loaded %s (%s, %u fields, %.2f MB) warmup=%d loops=%d nopresent=%d",
            cfg->cap_path, hdr.level == PS2_CAP_LEVEL_DMA ? "dma" : "gs",
            hdr.nfields, (double)hdr.stream_bytes / (1024.0 * 1024.0),
            cfg->warmup, cfg->loops, cfg->nopresent);

    for (int w = 0; w < cfg->warmup && !ps2_vk_closed(); w++) {
        pass_result_t pr;
        restore_snapshot();
        ps2_vk_perf_set(0, 0);
        ps2_vk_bench_reset_pass();
        replay_pass(cfg->field_limit, &pr);
        ps2_vk_flush_perf();
        ps2_log("AC5ReplayBench: warmup %d/%d done (%llu fields, mismatch=%u)",
                w + 1, cfg->warmup, (unsigned long long)pr.fields, pr.mismatch_fields);
    }

    for (int pass = 0; pass < cfg->loops && n_passes < MAX_BENCH_PASSES && !ps2_vk_closed(); pass++) {
        pass_metrics_t *pm = &passes[n_passes];
        double t0, dt;
        memset(pm, 0, sizeof(*pm));
        restore_snapshot();
        ps2_vk_perf_set(0, 0);
        ps2_vk_bench_reset_pass();
        if (cfg->phases) ps2_phase_set(1, 1);
        ps2_vk_perf_set(1, 1);
        t0 = ps2_wall_seconds();
        replay_pass(cfg->field_limit, &pm->pr);
        ps2_vk_flush_perf();
        if (pass == 0 && cfg->shot_path[0])
            ps2_vk_screenshot(cfg->shot_path);
        dt = ps2_wall_seconds() - t0;
        ps2_vk_perf_snapshot(&pm->vk);
        read_proc_rss(&pm->rss_mb, &pm->hwm_mb);
        ps2_vk_perf_set(0, 0);
        if (cfg->phases) ps2_phase_set(0, 0);

        pm->wall_s = dt;
        if (pm->pr.fields > 0 && dt > 0.0) {
            pm->wall_ms_per_field = (dt * 1000.0) / (double)pm->pr.fields;
            pm->effective_fps = (double)pm->pr.fields / dt;
        }
        if (pm->vk.gpu_avg_ms > 0.0)
            pm->gpu_fps = 1000.0 / pm->vk.gpu_avg_ms;

        ps2_log("AC5ReplayBench: pass %d/%d fields=%llu mismatch=%u "
                "gpu=%.3fms (scene=%.3f up=%.3f) rec=%.3fms wall=%.3fms/f "
                "draws=%llu mesh=%llu rp=%llu snap=%llu rt_sw=%llu",
                pass + 1, cfg->loops,
                (unsigned long long)pm->pr.fields, pm->pr.mismatch_fields,
                pm->vk.gpu_avg_ms, pm->vk.gpu_scene_ms, pm->vk.gpu_upscale_ms,
                pm->vk.host_avg_ms[2], pm->wall_ms_per_field,
                (unsigned long long)pm->vk.draws,
                (unsigned long long)pm->vk.mesh_draws,
                (unsigned long long)pm->vk.rp_begins,
                (unsigned long long)pm->vk.snap_copies,
                (unsigned long long)pm->vk.rt_switches);
        n_passes++;
        if (pm->pr.closed) break;
    }

    if (n_passes > 0)
        write_result_json(cfg, passes, n_passes);
    else
        write_error_file(cfg->out_path, "no_passes_completed");
    rn_vp_report();

done:
    free_snapshot();
    ps2_video_request_stop();
    return NULL;
}

int ps2_android_replay_bench_configured(void) {
    const char *p = getenv("PS2_REPLAY_BENCH");
    return (p && *p) ? 1 : 0;
}

int ps2_android_replay_bench_run(void) {
    static replay_cfg_t cfg;
    const char *cap = getenv("PS2_REPLAY_BENCH");
    const char *out = getenv("PS2_REPLAY_OUT");
    const char *shot = getenv("PS2_REPLAY_SHOT");
    const char *fl  = getenv("PS2_REPLAY_FIELDS");
    pthread_t th;

    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.cap_path, sizeof(cfg.cap_path), "%s", cap ? cap : "");
    if (shot && *shot)
        snprintf(cfg.shot_path, sizeof(cfg.shot_path), "%s", shot);
    if (out && *out)
        snprintf(cfg.out_path, sizeof(cfg.out_path), "%s", out);
    else
        snprintf(cfg.out_path, sizeof(cfg.out_path), "%s/replay_bench_result.json",
                 ps2_android_external_dir());
    cfg.warmup      = env_int_clamped("PS2_REPLAY_WARMUP", 1, 0, 4);
    cfg.loops       = env_int_clamped("PS2_REPLAY_LOOPS", 3, 1, MAX_BENCH_PASSES);
    cfg.field_limit = (fl && *fl) ? (u32)strtoul(fl, NULL, 0) : 0u;
    cfg.nopresent   = env_int_clamped("PS2_REPLAY_NOPRESENT", 0, 0, 1);
    cfg.phases      = env_int_clamped("PS2_REPLAY_PHASES", 0, 0, 1);

    g_cap_disable = 1;
    ps2_vk_lockstep = 1;
    ps2_vk_set_bench_mode(cfg.nopresent ? 2 : 1);

    rn_dump_init();
    rn_vp_init();
    ps2_settings_load();
    ps2_android_set_setup_phase(PS2_SETUP_READY, 1.0f, NULL, NULL);

    if (ps2_video_init_inline("AeroEE - Replay Bench", 640, 448) != 0) {
        ps2_log("AC5ReplayBench: ps2_video_init_inline failed");
        write_error_file(cfg.out_path, "vulkan_init_failed");
        return 1;
    }

    if (ps2_android_pthread_create(&th, replay_worker_main, &cfg) != 0) {
        ps2_log("AC5ReplayBench: failed to create replay thread");
        write_error_file(cfg.out_path, "thread_create_failed");
        return 1;
    }

    ps2_video_run_inline();
    pthread_join(th, NULL);
    return 0;
}
