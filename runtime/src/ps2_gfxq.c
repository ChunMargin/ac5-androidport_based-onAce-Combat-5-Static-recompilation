/*
 * Based on upstream PS2 runtime by sal063 (Apache-2.0).
 * Android port modifications Copyright (c) 2026 Noe Marley Ginting.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ps2_gfxq.h"
#include "ps2_android.h"
#include "ps2_perf.h"
#include "rn.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>

void ps2_vif_transfer(int which, const ps2_reg128 *q, u32 qwc);
void ps2_vif_write(int which, u32 word);
void ps2_vif_write2(int which, u32 w0, u32 w1);
void ps2_vif_write2_transfer(int which, u32 w0, u32 w1, const ps2_reg128 *q, u32 qwc);
void ps2_vif_clear_stall(int which);
void ps2_vif_fbrst(int which, u32 val);
void ps2_gif_transfer(const ps2_reg128 *data, u32 qwc);
void ps2_gs_priv_write_now(u32 addr, u64 val);
void ps2_gif_ctrl_write(u32 addr, u32 val);
int  ps2_gs_present_now(void);
void ps2_request_exit(void);

int ps2_gfxq_on;
static int g_gfxq_want_sync;

enum {
    GQ_WRAP = 0,
    GQ_VIF_QW,
    GQ_GIF_QW,
    GQ_VIF_W,
    GQ_VIF_W2,
    GQ_VIF_W2_QW,
    GQ_FBRST,
    GQ_VIFCLR,
    GQ_GS_PRIV,
    GQ_MMIO,
    GQ_FIELD,
    GQ_TAG,
    GQ_INTENT
};

static u8 *q_buf;
static size_t q_cap;
static size_t q_head, q_tail;
static int q_busy;
static int q_running;
static pthread_t q_thread;
static _Thread_local int q_is_worker;
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t q_not_empty = PTHREAD_COND_INITIALIZER;
static pthread_cond_t q_not_full  = PTHREAD_COND_INITIALIZER;
static pthread_cond_t q_idle      = PTHREAD_COND_INITIALIZER;

static u64 st_records, st_bytes, st_producer_waits, st_drains, st_drain_waits;
static size_t st_peak_fill;
static int q_fields_pending;
static int q_field_depth = 2;
static int q_producer_waiting;
static u64 st_field_waits;
static u64 st_field_wait_ns;

static u64 gq_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
}
static u64 st_producer_ns, st_drain_ns;

static u64 speed_present_ns, speed_present_n, speed_work_ns;
static u64 speed_vu_runs, speed_vu_insns, speed_vu_guards;
static int g_gfxq_perf_active;
static struct {
    u64 start_ns;
    u64 fields, dropped;
    u64 queued_bytes;
    u64 field_wait_ns, ring_wait_ns, drain_ns;
    u64 present_n, present_ns, work_ns;
    u64 vu_runs, vu_insns, vu_guards;
} gfxq_perf_base;
u64 ps2_kernel_vblank_count(void);
void ps2_vu1_speed_counters(u64 *, u64 *, u64 *);
static int ps2_speed_env_enabled(void) {
    static int enabled = -1;
    int value = __atomic_load_n(&enabled, __ATOMIC_RELAXED);
    if (value < 0) {
        const char *e = getenv("PS2_SPEED_LOG"); value = e && atoi(e) != 0;
        __atomic_store_n(&enabled, value, __ATOMIC_RELAXED);
    }
    return value;
}
int ps2_speed_enabled(void) {
    return ps2_speed_env_enabled() || (__atomic_load_n(&g_gfxq_perf_active, __ATOMIC_RELAXED) != 0);
}
void ps2_gfxq_perf_set(int on, int reset) {
    if (reset) {
        u64 vr = 0, vi = 0, vg = 0;
        ps2_vu1_speed_counters(&vr, &vi, &vg);
        pthread_mutex_lock(&q_lock);
        gfxq_perf_base.start_ns = gq_now_ns();
        gfxq_perf_base.fields = ps2_kernel_vblank_count();
        gfxq_perf_base.dropped = ps2_kernel_vblank_missed();
        gfxq_perf_base.queued_bytes = __atomic_load_n(&st_bytes, __ATOMIC_RELAXED);
        gfxq_perf_base.field_wait_ns = __atomic_load_n(&st_field_wait_ns, __ATOMIC_RELAXED);
        gfxq_perf_base.ring_wait_ns = st_producer_ns;
        gfxq_perf_base.drain_ns = __atomic_load_n(&st_drain_ns, __ATOMIC_RELAXED);
        gfxq_perf_base.present_n = speed_present_n;
        gfxq_perf_base.present_ns = speed_present_ns;
        gfxq_perf_base.work_ns = speed_work_ns;
        gfxq_perf_base.vu_runs = vr;
        gfxq_perf_base.vu_insns = vi;
        gfxq_perf_base.vu_guards = vg;
        pthread_mutex_unlock(&q_lock);
    }
    __atomic_store_n(&g_gfxq_perf_active, on ? 1 : 0, __ATOMIC_RELAXED);
    if (on) {
        pthread_mutex_lock(&q_lock);
        pthread_cond_signal(&q_not_empty);
        pthread_mutex_unlock(&q_lock);
    }
}
void ps2_gfxq_perf_snapshot(ps2_gfxq_perf_t *out) {
    u64 now = gq_now_ns();
    u64 vr = 0, vi = 0, vg = 0;
    if (!out) return;
    memset(out, 0, sizeof(*out));
    ps2_vu1_speed_counters(&vr, &vi, &vg);
    pthread_mutex_lock(&q_lock);
    out->wall_s = gfxq_perf_base.start_ns ? (double)(now - gfxq_perf_base.start_ns) / 1e9 : 0.0;
    out->fields = ps2_kernel_vblank_count() - gfxq_perf_base.fields;
    out->dropped = ps2_kernel_vblank_missed() - gfxq_perf_base.dropped;
    out->gfxq_on = ps2_gfxq_on;
    out->pending = q_fields_pending;
    out->ring_fill_bytes = __atomic_load_n(&q_head, __ATOMIC_RELAXED) - q_tail;
    out->ring_peak_bytes = st_peak_fill;
    out->ring_cap_bytes = q_cap;
    out->queued_bytes = __atomic_load_n(&st_bytes, __ATOMIC_RELAXED) - gfxq_perf_base.queued_bytes;
    out->ee_wait_field_ms = (double)(__atomic_load_n(&st_field_wait_ns, __ATOMIC_RELAXED) - gfxq_perf_base.field_wait_ns) / 1e6;
    out->ee_wait_ring_ms = (double)(st_producer_ns - gfxq_perf_base.ring_wait_ns) / 1e6;
    out->ee_wait_drain_ms = (double)(__atomic_load_n(&st_drain_ns, __ATOMIC_RELAXED) - gfxq_perf_base.drain_ns) / 1e6;
    out->present_n = speed_present_n - gfxq_perf_base.present_n;
    out->present_ms = (double)(speed_present_ns - gfxq_perf_base.present_ns) / 1e6;
    out->worker_active_ms = (double)(speed_work_ns - gfxq_perf_base.work_ns) / 1e6;
    out->vu_runs = vr - gfxq_perf_base.vu_runs;
    out->vu_insns = vi - gfxq_perf_base.vu_insns;
    out->vu_guards = vg - gfxq_perf_base.vu_guards;
    pthread_mutex_unlock(&q_lock);
}
void ps2_scene_speed_report(double dt);
void ps2_speed_sample(u64 fields, u64 dropped) {
    static u64 prev_ns, prev_fields, prev_dropped, prev_present, prev_n, prev_work;
    static u64 prev_field_wait, prev_ring_wait, prev_drain, prev_bytes;
    static u64 prev_vu_runs, prev_vu_insns, prev_vu_guards;
    if (!ps2_speed_env_enabled()) return;
    u64 now = gq_now_ns();
    if (!prev_ns) {
        ps2_log("speed: diagnostics v1; 5s intervals, scene dispatch is not simulation FPS; collision/VIF fixes 2026-09-06");
        ps2_log("speed: EE/present/worker ms are interval totals; present_ms is GS display-list handoff, not Vulkan GPU time. See vk-speed for renderer host stages.");
        prev_ns = now; prev_fields = fields; prev_dropped = dropped;
        prev_field_wait=st_field_wait_ns; prev_ring_wait=st_producer_ns;
        prev_drain=st_drain_ns; prev_bytes=st_bytes;
        pthread_mutex_lock(&q_lock);
        prev_present=speed_present_ns; prev_n=speed_present_n; prev_work=speed_work_ns;
        prev_vu_runs=speed_vu_runs; prev_vu_insns=speed_vu_insns; prev_vu_guards=speed_vu_guards;
        pthread_mutex_unlock(&q_lock);
        ps2_scene_speed_report(0);
        return;
    }
    if (now - prev_ns < 5000000000ull) return;
    double dt = (now - prev_ns) / 1e9;
    pthread_mutex_lock(&q_lock);
    u64 pn = speed_present_n, pt = speed_present_ns, work = speed_work_ns;
    u64 vr=speed_vu_runs, vi=speed_vu_insns, vg=speed_vu_guards;
    size_t fill = q_head - q_tail;
    int pending = q_fields_pending;
    pthread_mutex_unlock(&q_lock);
    ps2_log("speed: dt=%.2fs fields=%.2f/s dropped=%llu gfxq=%d pending=%d ring_KB=%zu queued_MB=%.2f",
        dt, (fields-prev_fields)/dt, (unsigned long long)(dropped-prev_dropped),
        ps2_gfxq_on, pending, fill >> 10, (st_bytes-prev_bytes)/1048576.0);
    ps2_log("speed: EE wait_ms field=%.2f ring=%.2f drain=%.2f; present=%.2f/s present_ms=%.2f worker_active_ms=%.2f",
        (st_field_wait_ns-prev_field_wait)/1e6, (st_producer_ns-prev_ring_wait)/1e6,
        (st_drain_ns-prev_drain)/1e6, (pn-prev_n)/dt, (pt-prev_present)/1e6, (work-prev_work)/1e6);
    ps2_scene_speed_report(dt);
    ps2_log("speed: VU1 runs=%.2f/s instructions_M=%.3f guard_hits=%llu",
        (vr-prev_vu_runs)/dt, (vi-prev_vu_insns)/1e6, (unsigned long long)(vg-prev_vu_guards));
    prev_vu_runs=vr; prev_vu_insns=vi; prev_vu_guards=vg;
    prev_ns=now; prev_fields=fields; prev_dropped=dropped; prev_present=pt; prev_n=pn;
    prev_field_wait=st_field_wait_ns; prev_ring_wait=st_producer_ns; prev_drain=st_drain_ns;
    prev_bytes=st_bytes;
    prev_work=work;
}

static size_t q_producer_tail, q_reserved_end;
static u8 *q_reserve(u32 n) {
    size_t off = q_head & (q_cap - 1);
    size_t pad = off + n > q_cap ? q_cap - off : 0;
    size_t need = pad + n;
    if (q_cap - (q_head - q_producer_tail) < need) {
        pthread_mutex_lock(&q_lock);
        q_producer_tail = q_tail;
        while (q_cap - (q_head - q_producer_tail) < need) {
            u64 t0 = gq_now_ns();
            st_producer_waits++;
            q_producer_waiting++;
            pthread_cond_wait(&q_not_full, &q_lock);
            q_producer_waiting--;
            st_producer_ns += gq_now_ns() - t0;
            q_producer_tail = q_tail;
        }
        pthread_mutex_unlock(&q_lock);
    }
    q_reserved_end = q_head + need;
    if (pad) {
        q_buf[off] = GQ_WRAP;
        off = 0;
    }
    return q_buf + off;
}

static void q_commit(u32 n) {
    size_t fill;
    __atomic_store_n(&q_head, q_reserved_end, __ATOMIC_RELEASE);
    st_records++;
    st_bytes += n;
    fill = q_reserved_end - __atomic_load_n(&q_tail, __ATOMIC_RELAXED);
    if (fill > st_peak_fill) st_peak_fill = fill;
    if (!__atomic_load_n(&q_busy, __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&q_lock);
        pthread_cond_signal(&q_not_empty);
        pthread_mutex_unlock(&q_lock);
    }
}

static inline void put8(u8 *p, u32 off, u8 v)   { p[off] = v; }
static inline void put32(u8 *p, u32 off, u32 v) { memcpy(p + off, &v, 4); }
static inline void put64(u8 *p, u32 off, u64 v) { memcpy(p + off, &v, 8); }
static inline u32  get32(const u8 *p, u32 off)  { u32 v; memcpy(&v, p + off, 4); return v; }
static inline u64  get64(const u8 *p, u32 off)  { u64 v; memcpy(&v, p + off, 8); return v; }

static u32 q_apply(const u8 *r) {
    switch (r[0]) {
    case GQ_VIF_QW: {
        int ch = (int)r[1];
        u32 qwc = get32(r, 2);
        const ps2_reg128 *qw = (const ps2_reg128 *)(r + 6);
        ps2_vif_transfer(ch, qw, qwc);
        return 6u + qwc * 16u;
    }
    case GQ_GIF_QW: {
        u32 qwc = get32(r, 1);
        ps2_gif_transfer((const ps2_reg128 *)(r + 5), qwc);
        return 5u + qwc * 16u;
    }
    case GQ_VIF_W:   ps2_vif_write((int)r[1], get32(r, 2));        return 6u;
    case GQ_VIF_W2:
        ps2_vif_write2((int)r[1], get32(r, 2), get32(r, 6));
        return 10u;
    case GQ_VIF_W2_QW: {
        u32 qwc = get32(r, 10);
        ps2_vif_write2_transfer((int)r[1], get32(r, 2), get32(r, 6),
                                (const ps2_reg128 *)(r + 14), qwc);
        return 14u + qwc * 16u;
    }
    case GQ_FBRST:   ps2_vif_fbrst((int)r[1], get32(r, 2));        return 6u;
    case GQ_VIFCLR:  ps2_vif_clear_stall((int)r[1]);               return 2u;
    case GQ_GS_PRIV: ps2_gs_priv_write_now(get32(r, 1), get64(r, 5)); return 13u;
    case GQ_MMIO:    ps2_gif_ctrl_write(get32(r, 1), get32(r, 5)); return 9u;
    case GQ_TAG:     rn_gs_tag(get32(r, 1), get32(r, 5), get32(r, 9)); return 13u;
    case GQ_INTENT: {
        u32 len = get32(r, 1);
        rn_gs_intent(r + 5, len);
        return 5u + len;
    }
    case GQ_FIELD:
        if (!ps2_gs_present_now()) ps2_request_exit();
        return 1u;
    default:
        ps2_log("gfxq: corrupt record opcode %u -- stopping the worker", r[0]);
        return 0u;
    }
}

static void *q_main(void *unused) {
    (void)unused;
    q_is_worker = 1;
#ifdef __ANDROID__
    pthread_setname_np(pthread_self(), "ac5_gfxq");
#endif
    ps2_host_prof_attach("gfx");
    u64 speed_burst=0;
    int speed_on=ps2_speed_enabled();
    pthread_mutex_lock(&q_lock);
    for (;;) {
        speed_on = ps2_speed_enabled();
        if (!speed_on) speed_burst = 0;
        while (q_running && __atomic_load_n(&q_head, __ATOMIC_SEQ_CST) == q_tail) {
            if (speed_burst) { speed_work_ns += gq_now_ns()-speed_burst; speed_burst=0; }
            __atomic_store_n(&q_busy, 0, __ATOMIC_SEQ_CST);
            pthread_cond_broadcast(&q_idle);
            if (__atomic_load_n(&q_head, __ATOMIC_SEQ_CST) != q_tail) break;
            pthread_cond_wait(&q_not_empty, &q_lock);
            speed_on = ps2_speed_enabled();
        }
        if (!q_running && __atomic_load_n(&q_head, __ATOMIC_SEQ_CST) == q_tail) break;
        __atomic_store_n(&q_busy, 1, __ATOMIC_SEQ_CST);
        if (!speed_burst && speed_on) speed_burst=gq_now_ns();
        size_t tail = q_tail, head = __atomic_load_n(&q_head, __ATOMIC_ACQUIRE);
        unsigned records = 0;
        int field = 0, corrupt = 0;
        u64 speed_elapsed = 0;
        pthread_mutex_unlock(&q_lock);
        while (tail != head && records < 1024) {
            const u8 *r = q_buf + (tail & (q_cap - 1));
            if (*r == GQ_WRAP) {
                tail += q_cap - (tail & (q_cap - 1));
                continue;
            }
            field = *r == GQ_FIELD;
            u64 start = field && speed_on ? gq_now_ns() : 0;
            u32 n;
            { PS2_PHASE_BEGIN(PS2_PH_GFXQ);
              n = q_apply(r);
              PS2_PHASE_END(PS2_PH_GFXQ); }
            if (start) speed_elapsed = gq_now_ns() - start;
            if (!n) { corrupt = 1; break; }
            tail += n;
            records++;
            if (field) break;
        }
        pthread_mutex_lock(&q_lock);
        __atomic_store_n(&q_tail, tail, __ATOMIC_RELEASE);
        if (field && !corrupt) {
            if (speed_on) {
                speed_present_ns += speed_elapsed; speed_present_n++;
                ps2_vu1_speed_counters(&speed_vu_runs,&speed_vu_insns,&speed_vu_guards);
            }
            if (speed_burst) { u64 now=gq_now_ns(); speed_work_ns+=now-speed_burst; speed_burst=now; }
            q_fields_pending--;
        }
        if (q_producer_waiting > 0)
            pthread_cond_broadcast(&q_not_full);
        if (corrupt) { q_running = 0; break; }
    }
    __atomic_store_n(&q_busy, 0, __ATOMIC_SEQ_CST);
    pthread_cond_broadcast(&q_not_full);
    pthread_cond_broadcast(&q_idle);
    pthread_mutex_unlock(&q_lock);
    return NULL;
}

static const char *q_forbidden;
void ps2_gfxq_forbid(const char *why) { if (!q_forbidden) q_forbidden = why; }

void ps2_gfxq_init(void) {
    const char *e = getenv("PS2_ASYNC_GFX");
    size_t mb;
    __atomic_store_n(&g_gfxq_want_sync, 0, __ATOMIC_RELAXED);
    if (e && *e == '0') {
        ps2_log("gfxq: PS2_ASYNC_GFX=0 -- the graphics machine runs on the EE "
                "thread, as it did before.");
        return;
    }

    if (q_forbidden) {
        ps2_log("gfxq: PS2_ASYNC_GFX is set but %s, so the graphics machine "
                "stays on the EE thread.", q_forbidden);
        return;
    }

#ifdef __ANDROID__
    mb = 16;
#else
    mb = 64;
#endif
    { const char *m = getenv("PS2_ASYNC_MB");
      if (m && *m) { double v = atof(m); if (v >= 1.0 && v <= 1024.0) mb = (size_t)v; } }
    { const char *d = getenv("PS2_ASYNC_FIELDS");
      if (d && *d) { int v = atoi(d); if (v >= 1 && v <= 8) q_field_depth = v; } }
    q_cap = 1;
    while (q_cap < mb * 1024u * 1024u) q_cap <<= 1;
    q_buf = (u8 *)malloc(q_cap);
    if (!q_buf) {
        ps2_log("gfxq: cannot allocate a %zu MB ring; staying synchronous",
                q_cap >> 20);
        return;
    }
    q_head = q_tail = q_producer_tail = q_reserved_end = 0;
    q_running = 1;
    if (ps2_android_pthread_create(&q_thread, q_main, NULL) != 0) {
        ps2_log("gfxq: cannot start the worker thread; staying synchronous");
        free(q_buf); q_buf = NULL; q_running = 0;
        return;
    }
    ps2_gfxq_on = 1;
    ps2_log("gfxq: the graphics machine (VIF, VU1, GIF, GS) runs on its own "
            "thread; %zu MB ring", q_cap >> 20);
}

void ps2_gfxq_drain(void) {
    u64 t0;
    if (!ps2_gfxq_on || q_is_worker) return;
    t0 = gq_now_ns();
    pthread_mutex_lock(&q_lock);
    st_drains++;
    if (q_head != q_tail || q_busy || q_fields_pending) {
        st_drain_waits++;
        pthread_cond_signal(&q_not_empty);
        while (q_running && (q_head != q_tail || q_busy || q_fields_pending))
            pthread_cond_wait(&q_idle, &q_lock);
    }
    pthread_mutex_unlock(&q_lock);
    st_drain_ns += gq_now_ns() - t0;
}

void ps2_gfxq_shutdown(void) {
    if (!ps2_gfxq_on) return;
    ps2_gfxq_drain();
    pthread_mutex_lock(&q_lock);
    q_running = 0;
    pthread_cond_broadcast(&q_not_empty);
    pthread_mutex_unlock(&q_lock);
    pthread_join(q_thread, NULL);
    ps2_gfxq_on = 0;
}

int ps2_gfxq_blocks_capture(void) { return ps2_gfxq_on; }

void ps2_gfxq_request_sync_for_capture(void) {
    if (ps2_gfxq_on)
        __atomic_store_n(&g_gfxq_want_sync, 1, __ATOMIC_RELEASE);
}

void ps2_gfxq_report(void) {
    if (!st_records) return;
    ps2_log("gfxq: %llu records, %llu MB queued, peak fill %zu KB of %zu MB",
            (unsigned long long)st_records,
            (unsigned long long)(st_bytes >> 20),
            st_peak_fill >> 10, q_cap >> 20);
    ps2_log("gfxq: %llu drains, %llu of them actually waited (%.1f ms total); "
            "the EE waited on a full ring %llu times (%.1f ms total)",
            (unsigned long long)st_drains, (unsigned long long)st_drain_waits,
            (double)st_drain_ns / 1e6,
            (unsigned long long)st_producer_waits,
            (double)st_producer_ns / 1e6);
    ps2_log("gfxq: the EE waited for the graphics machine to catch up on "
            "fields %llu times (%.1f ms total), at a depth of %d",
            (unsigned long long)st_field_waits,
            (double)st_field_wait_ns / 1e6, q_field_depth);
    if (st_producer_waits)
        ps2_log("gfxq:   a non-zero full-ring count means the graphics machine "
                "is the constraint, not the EE -- a bigger ring will not help.");
}

void ps2_gfxq_vif_qw(int ch, const ps2_reg128 *qw, u32 qwc) {
    if (!ps2_gfxq_on) {
        ps2_vif_transfer(ch, qw, qwc);
        return;
    }
    if (!qwc) return;
    {
        u32 n = 6u + qwc * 16u;
        u8 *r = q_reserve(n);
        put8(r, 0, GQ_VIF_QW);
        put8(r, 1, (u8)ch);
        put32(r, 2, qwc);
        memcpy(r + 6, qw, (size_t)qwc * 16u);
        q_commit(n);
    }
}

void ps2_gfxq_gif_qw(const ps2_reg128 *qw, u32 qwc) {
    if (!ps2_gfxq_on) { ps2_gif_transfer(qw, qwc); return; }
    if (!qwc) return;
    {
        u32 n = 5u + qwc * 16u;
        u8 *r = q_reserve(n);
        put8(r, 0, GQ_GIF_QW);
        put32(r, 1, qwc);
        memcpy(r + 5, qw, (size_t)qwc * 16u);
        q_commit(n);
    }
}

void ps2_gfxq_vif_word(int ch, u32 word) {
    if (!ps2_gfxq_on) { ps2_vif_write(ch, word); return; }
    { u8 *r = q_reserve(6);
      put8(r, 0, GQ_VIF_W); put8(r, 1, (u8)ch); put32(r, 2, word);
      q_commit(6); }
}

void ps2_gfxq_vif_w2(int ch, u32 w0, u32 w1) {
    if (!ps2_gfxq_on) { ps2_vif_write2(ch, w0, w1); return; }
    { u8 *r = q_reserve(10);
      put8(r, 0, GQ_VIF_W2); put8(r, 1, (u8)ch);
      put32(r, 2, w0); put32(r, 6, w1);
      q_commit(10); }
}

void ps2_gfxq_vif_w2_qw(int ch, u32 w0, u32 w1, const ps2_reg128 *qw, u32 qwc) {
    if (!ps2_gfxq_on) { ps2_vif_write2_transfer(ch, w0, w1, qw, qwc); return; }
    if (!qwc) { ps2_gfxq_vif_w2(ch, w0, w1); return; }
    {
        u32 n = 14u + qwc * 16u;
        u8 *r = q_reserve(n);
        put8(r, 0, GQ_VIF_W2_QW);
        put8(r, 1, (u8)ch);
        put32(r, 2, w0);
        put32(r, 6, w1);
        put32(r, 10, qwc);
        memcpy(r + 14, qw, (size_t)qwc * 16u);
        q_commit(n);
    }
}

void ps2_gfxq_fbrst(int ch, u32 val) {
    if (!ps2_gfxq_on) { ps2_vif_fbrst(ch, val); return; }
    { u8 *r = q_reserve(6);
      put8(r, 0, GQ_FBRST); put8(r, 1, (u8)ch); put32(r, 2, val);
      q_commit(6); }
}

void ps2_gfxq_vif_clear(int ch) {
    if (!ps2_gfxq_on) { ps2_vif_clear_stall(ch); return; }
    { u8 *r = q_reserve(2);
      put8(r, 0, GQ_VIFCLR); put8(r, 1, (u8)ch);
      q_commit(2); }
}

void ps2_gfxq_gs_priv(u32 addr, u64 val) {
    if (!ps2_gfxq_on) { ps2_gs_priv_write_now(addr, val); return; }
    { u8 *r = q_reserve(13);
      put8(r, 0, GQ_GS_PRIV); put32(r, 1, addr); put64(r, 5, val);
      q_commit(13); }
}

int ps2_gfxq_field(void) {
    if (ps2_gfxq_on && __atomic_load_n(&g_gfxq_want_sync, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&g_gfxq_want_sync, 0, __ATOMIC_RELAXED);
        ps2_gfxq_shutdown();
    }
    if (!ps2_gfxq_on) {
        u64 start = ps2_speed_enabled() ? gq_now_ns() : 0;
        int result = ps2_gs_present_now();
        if (start) {
            speed_present_ns += gq_now_ns()-start; speed_present_n++;
            ps2_vu1_speed_counters(&speed_vu_runs,&speed_vu_insns,&speed_vu_guards);
        }
        return result;
    }
    pthread_mutex_lock(&q_lock);
    if (q_fields_pending >= q_field_depth) {
        u64 t0 = gq_now_ns();
        st_field_waits++;
        while (q_running && q_fields_pending >= q_field_depth) {
            q_producer_waiting++;
            pthread_cond_wait(&q_not_full, &q_lock);
            q_producer_waiting--;
        }
        st_field_wait_ns += gq_now_ns() - t0;
    }
    q_fields_pending++;
    pthread_mutex_unlock(&q_lock);
    { u8 *r = q_reserve(1);
      put8(r, 0, GQ_FIELD);
      q_commit(1); }
    return 1;
}

void ps2_gfxq_mmio(u32 addr, u32 val) {
    if (!ps2_gfxq_on) { ps2_gif_ctrl_write(addr, val); return; }
    { u8 *r = q_reserve(9);
      put8(r, 0, GQ_MMIO); put32(r, 1, addr); put32(r, 5, val);
      q_commit(9); }
}

void ps2_gfxq_tag(u32 kind, u32 a, u32 b) {
    if (!ps2_gfxq_on) { rn_gs_tag(kind, a, b); return; }
    { u8 *r = q_reserve(13);
      put8(r, 0, GQ_TAG); put32(r, 1, kind); put32(r, 5, a); put32(r, 9, b);
      q_commit(13); }
}

void ps2_gfxq_intent(const u8 *rec, u32 len) {
    if (!ps2_gfxq_on) { rn_gs_intent(rec, len); return; }
    { u8 *r = q_reserve(5u + len);
      put8(r, 0, GQ_INTENT); put32(r, 1, len);
      memcpy(r + 5, rec, len);
      q_commit(5u + len); }
}

static uint32_t g_perf_scene_key;
static uint64_t g_perf_mission_field;
static uint64_t g_perf_rn3d_field;
static uint64_t g_perf_ipu_field;
static uint64_t g_perf_ipu_mbs;

extern u64 ps2_kernel_vblank_count(void);

void ps2_perf_note_scene(uint32_t screen_key) {
    __atomic_store_n(&g_perf_scene_key, screen_key, __ATOMIC_RELAXED);
}

void ps2_perf_note_mission_render(void) {
    __atomic_store_n(&g_perf_mission_field, ps2_kernel_vblank_count(), __ATOMIC_RELAXED);
}

void ps2_perf_note_rn3d(void) {
    __atomic_store_n(&g_perf_rn3d_field, ps2_kernel_vblank_count(), __ATOMIC_RELAXED);
}

void ps2_perf_note_ipu_mb(uint32_t count) {
    if (!count) return;
    __atomic_fetch_add(&g_perf_ipu_mbs, (uint64_t)count, __ATOMIC_RELAXED);
    __atomic_store_n(&g_perf_ipu_field, ps2_kernel_vblank_count(), __ATOMIC_RELAXED);
}

void ps2_perf_get_game_state(ps2_game_state_t *out) {
    if (!out) return;
    uint32_t sk = __atomic_load_n(&g_perf_scene_key, __ATOMIC_RELAXED);
    out->scene_major = (sk >> 8) & 0xFFu;
    out->scene_minor = sk & 0xFFu;
    out->mission_render_field = __atomic_load_n(&g_perf_mission_field, __ATOMIC_RELAXED);
    out->rn3d_field = __atomic_load_n(&g_perf_rn3d_field, __ATOMIC_RELAXED);
    out->ipu_field = __atomic_load_n(&g_perf_ipu_field, __ATOMIC_RELAXED);
    out->ipu_mbs = __atomic_load_n(&g_perf_ipu_mbs, __ATOMIC_RELAXED);
}

int ps2_perf_ipu_active(void) {
    uint64_t ipu_f = __atomic_load_n(&g_perf_ipu_field, __ATOMIC_RELAXED);
    if (!ipu_f) return 0;
    uint64_t now_f = ps2_kernel_vblank_count();
    return now_f <= ipu_f + 20u ? 1 : 0;
}
