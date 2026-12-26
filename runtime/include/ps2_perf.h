/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_PERF_H
#define PS2_PERF_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PS2_PERF_PH_N 11

typedef struct {
    double wall_s;
    uint64_t tsc_span;
    uint64_t cycles[PS2_PERF_PH_N];
    uint64_t self[PS2_PERF_PH_N];
    uint64_t calls[PS2_PERF_PH_N];
    int active;
} ps2_phase_perf_t;

typedef struct {
    double wall_s;
    uint64_t fields;
    uint64_t dropped;
    int gfxq_on;
    int pending;
    size_t ring_fill_bytes;
    size_t ring_peak_bytes;
    size_t ring_cap_bytes;
    uint64_t queued_bytes;
    double ee_wait_field_ms;
    double ee_wait_ring_ms;
    double ee_wait_drain_ms;
    uint64_t present_n;
    double present_ms;
    double worker_active_ms;
    uint64_t vu_runs;
    uint64_t vu_insns;
    uint64_t vu_guards;
} ps2_gfxq_perf_t;

typedef struct {
    double wall_s;
    uint64_t frames;
    uint64_t submitted;
    uint64_t over_16ms;
    double host_avg_ms[6];
    double host_max_ms[6];
    double frame_p50_ms;
    double frame_p95_ms;
    double frame_p99_ms;
    uint64_t gpu_samples;
    double gpu_avg_ms;
    double gpu_max_ms;
    double gpu_scene_ms;
    double gpu_upscale_ms;
    uint64_t draws;
    uint64_t mesh_draws;
    uint64_t rp_begins;
    uint64_t snap_copies;
    uint64_t date_snaps;
    uint64_t rt_switches;
    uint64_t colclips;
    uint64_t uploads;
    uint64_t selfreads;
    uint64_t new_pipes;
    double pipe_compile_ms;
    uint32_t tex_count;
    size_t tex_bytes;
    uint32_t npipes;
    uint32_t swap_w;
    uint32_t swap_h;
    int rt_scale;
    int dual_src_blend_ok;
    int clip_distance_ok;
    char gpu_name[128];
} ps2_vk_perf_t;

void ps2_phase_set(int on, int reset);
void ps2_phase_snapshot(ps2_phase_perf_t *out);

uint64_t ps2_kernel_vblank_missed(void);

void ps2_gfxq_perf_set(int on, int reset);
void ps2_gfxq_perf_snapshot(ps2_gfxq_perf_t *out);

typedef struct {
    uint32_t scene_major;
    uint32_t scene_minor;
    uint64_t mission_render_field;
    uint64_t rn3d_field;
    uint64_t ipu_field;
    uint64_t ipu_mbs;
} ps2_game_state_t;

void ps2_perf_note_scene(uint32_t screen_key);
void ps2_perf_note_mission_render(void);
void ps2_perf_note_rn3d(void);
void ps2_perf_note_ipu_mb(uint32_t count);
void ps2_perf_get_game_state(ps2_game_state_t *out);
int  ps2_perf_ipu_active(void);

void ps2_vk_perf_set(int on, int reset);
void ps2_vk_perf_snapshot(ps2_vk_perf_t *out);
void ps2_vk_set_bench_mode(int mode);
void ps2_vk_flush_perf(void);
void ps2_vk_bench_reset_pass(void);

#ifdef __cplusplus
}
#endif

#endif
