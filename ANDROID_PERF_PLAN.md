# Ace Combat 5 Android Port — Mid-Range Performance Optimization Plan

Roadmap, architectural bottlenecks, target metrics, and A/B benchmark log for optimizing the **Ace Combat 5 (`SLUS-20851`) Android (`arm64-v8a`)** unofficial port (based on [sal063/Ace-Combat-5-Static-recompilation](https://github.com/sal063/Ace-Combat-5-Static-recompilation)) for mid-range mobile devices.

---

## 1. Target Hardware Profile & Constraints

- **Target SoCs:** Mid-range ARM64 big.LITTLE mobile platforms:
  - MediaTek Dimensity / Mali series (e.g., **Dimensity 8300 / Mali-G615 MC6**, Dimensity 7xxx/1xxx / Mali-G68/G57)
  - Qualcomm Snapdragon 7-series & 6-series / **Adreno 7xx & 6xx**
- **Memory Constraint:** 6–8 GB shared UMA LPDDR (CPU RAM + Vulkan VRAM share one physical pool). Must stay comfortably below Android Low Memory Killer (LMK) thresholds in foreground and background.
- **Thermal / Power Constraint:** Sustained 60 fields/s gameplay without big-core thermal throttling, GPU overdraw saturation, or background FUSE polling battery drain.
- **Target & Compiler Invariant:** This repository is **Android-only (`arm64-v8a`)** with no Desktop (`ac5`, `gsreplay`) support or parity target. Every optimization must adhere to C23 / C++17 (`-fno-exceptions -fno-rtti`) rules and avoid breaking shared runtime compilation units.

---

## 2. Six-Phase Optimization Roadmap

### Phase 0 — English-Only Documentation Standardization
- Standardize all repository markdown documentation, skill instructions, agent rules, comments, scripts, and commit messages to **English-only**.
- Establish this plan (`ANDROID_PERF_PLAN.md`) as the single source of truth for metrics and phase gates.

### Phase 1 — ARM64 Profiling Instrumentation & Hardware Baselines
- Implement ARM64 cycle counter (`cntvct_el0`) in `ps2_tsc()` (`runtime/include/ps2_runtime.h`) and make `PS2_PHASE_BEGIN/END` safe under live toggles.
- Expose runtime-toggleable `PS2_SPEED_LOG`, `vk-speed`, `gpu-speed` (`timing_queries`), and process RSS/HWM (`/proc/self/status`) via `AGENT_CMD perf start|snapshot|stop` (`runtime/include/ps2_perf.h`, `runtime/src/ps2_android_agent.cpp`).
- Add `.\scripts\ac5_adb.ps1 bench -Seconds <N> -OutFile <path>` for repeatable automated A/B benchmarks.
- Capture Phase 1 hardware baselines on **Xiaomi 14T (Mali-G615)** and **Xiaomi Pad 7 (Adreno)** (also completing Pad 7 release APK deployment & `audit-ui`).

### Phase 2 — Memory Management & I/O Overhaul
**Targets:** Startup RSS **< 380 MB** (down from ~800–860 MB), Peak RSS **< 850 MB** (down from ~1.3–2.2 GB), zero per-read `mmap` churn.
- Right-size Android Vulkan/display-list arenas (`ps2_video.c`: `FRAMES_IN_FLIGHT=2`, `LIST_SLOTS=2`, `minImageCount=3`, scaled vertex/draw/mesh/staging caps) and shrink `gfxq` ring (`64 MB -> 16 MB`).
- Shrink `TEXMEM_BLOCK` (`64 MB -> 16 MB`), free CPU `rgba`/`rgba_alt` after GPU upload on static/native textures, and add LRU eviction + deferred GPU reclamation.
- Cap `uprecs` slot/byte budget (`ps2_gs.c`) and free `r->bytes` on overwrite/eviction.
- Trim transient render targets (`ov_comp`, `snap`, `fimg`) and force `pipe_cache_save(1)` on `SDL_EVENT_WILL_ENTER_BACKGROUND`; switch `colclip` `fimg` from `RGBA32F` (16 B/px) to `RGBA16F` (8 B/px).
- Replace `ps2_vfs.c` per-read `malloc/fseeko/fread/free` with direct `pread64()` + 2–4 MB read-ahead sector cache; convert `ps2_nustream.c` to chunked streaming (64–128 KB); add `noCompress += "bin"` for `ps2_image.bin`.
- Disable unnecessary 60 Hz `capture.on`, 5 Hz `snap.on`, and 3 Hz FUSE hot-patch polling during normal gameplay; move pipeline cache disk writes out of hot render loops.

### Phase 3 — Vulkan 3D & TBDR Graphics Optimization
- **Restore Early-Z / LRZ / FPK:** Separate non-discard fragment shader variants (`NO_DISCARD` / specialization constants) for opaque geometry in `gs.frag` and `mesh.frag`; eliminate wasted `dFdx`/`dFdy` and duplicate perspective divides in `gs.frag`.
- **Eliminate `ov_comp` Overhead:** Composite lifted 2D HUD directly inside `present_frame()` or remove forced 3×/4× full-screen blit, unused `D32F` depth, `LOAD_OP_LOAD` tile readback, and 4–16 tap `downsample()` in `present.frag`.
- **Fix `sampler_mip` 16× AF Bug:** Respect `ps2_cfg.anisotropy` (stop forcing 16× AF on `0` / Low preset) and fix mipmap rebinding in `apply_sampler_settings()`.
- **TBDR Render-Pass & Barrier Hygiene:** Remove unconditional frame-start/sun empty render passes, fix `d->date` breaking every consecutive draw, replace `ALL_COMMANDS_BIT, 0` barriers with precise masks, batch texture/mip barriers, use `LOAD_OP_DONT_CARE` in `colclip_resolve()`, and detect full-RT clear overwrites.
- **Draw-Call Reduction & Vulkan 1.3 Dynamic States:** Batch `rn_vp_terrain` passes and coalesce `PS2_VK_NATIVE_MESH` draws, switch mesh indices to `UINT16`, share `pipe_cache` with ImGui, and adopt VK 1.3 dynamic states (`CULL_MODE`, `DEPTH_TEST_ENABLE`, `DEPTH_WRITE_ENABLE`, `DEPTH_COMPARE_OP`, `PRIMITIVE_TOPOLOGY`).
- **Mobile Shaders & Pre-Rotation:** Eliminate 416-byte SSBO struct copy in `mesh.vert`, stride `rn_vis.frag` (`64×64 -> 16×16`), and evaluate hardware pre-rotation (`caps.currentTransform`) to bypass SurfaceFlinger composition passes. *(Note: `mediump` / FP16 GLSL qualifiers were A/B-tested on Adreno 732 and **rejected** after causing a `+30.6%` / `+5.55 ms` GPU regression; shaders were reverted to baseline `50cfb50`.)*

### Phase 4 — ARM64 CPU, NEON SIMD, Toolchain & big.LITTLE Scheduling
- **Compiler & Linker (`CMakeLists.txt`, `build.gradle.kts`):** Enable `-fvisibility=hidden` (preserving `JNIEXPORT`/`SDL_main`), expand `HOT_SOURCES` (`-O3`) to `ps2_video.c`, `ps2_ipu.c`, `ps2_gfxq.c`, `ps2_core.c`, `ps2_spu2.c`, `ps2_nustream.c`, and all `rn/*.c`; enable `-moutline-atomics` (LSE); benchmark `GEN_OPT = -O2` and ThinLTO (`-flto=thin`), plus a non-debuggable `benchmark` buildType (`profileable`).
- **ARM64 NEON SIMD (`ps2_vu.c`, `ps2_vu0.h`):** Implement `<arm_neon.h>` backend for `vu_f4` matching SSE2 (`--vu-test` verified), remove double-evaluation in `ps2_vu0.h`, fast-path `CL==WL` VIF UNPACK, and gate `vif_ring_push`/`vif_unpack_census` on `ps2_diag_armed`.
- **Fast Integer/NEON MPEG2 IPU (`ps2_ipu.c`):** Replace O(N³) `double` `idct_8x8()` with fast separable integer/NEON IDCT, 64-bit bitstream cache in `bit_peek()`, VLC lookup tables, bulk `cmd_csc()`, and NEON `emit_rgb()` (`--ipu-test` verified).
- **EE Hot-Path (`ps2_runtime.h`, `ps2_core.c`):** Fast-path direct `ps2_ram` (`a < PS2_RAM_SIZE`) in `ps2_r*`/`ps2_w*` ahead of the 8 MB `ps2_pt` table; replace `_Thread_local ps2_dispatch_target` with `ctx->pc`; chunked `memcpy` in `ps2_put_mem`/`ps2_get_mem` and syscalls 90/119.
- **Synchronization, Audio & Android ADPF (`ps2_kernel.c`, `ps2_gfxq.c`, `ps2_spu2.c`, `ps2_nustream.c`, `ps2_android.c`):** Atomic fast-check in `ps2_preempt()`, `max_tid` tracking, event-driven wakeups instead of 2 ms polling, `CLOCK_MONOTONIC` condwaits/`clock_nanosleep`, replace audio `SDL_SpinLock` with `pthread_mutex_t`, invert `ps2_spu2_mix()` loop (voice-outer), eliminate `/28` `%28` in `ps2_nustream_mix()`, relax `SEQ_CST -> ACQUIRE/RELEASE` in `ps2_gfxq.c`, and wire `APerformanceHintManager` (ADPF, API 33+ via `dlsym`) for `[ee_th, q_thread, render_thread]`.

### Phase 5 — Mid-Range Preset Calibration & Sustained Validation
- Fix first-boot Android preset state mismatch (`ps2_settings.c`) and calibrate mobile presets (*Low 1×*, *Medium 1.5×/2× + 2–4× AF*, *High 2.5–3×*, *Ultra 3–4×*).
- Run sustained A/B gameplay & thermal benchmarks (5–10 min Mission 1 / Cutscene 1, background/resume LMK tests) across **Xiaomi 14T (Mali-G615)** and **Xiaomi Pad 7 (Adreno)**.

---

## 3. A/B Benchmark Tracking Log

> Capture conditions: `.\scripts\ac5_adb.ps1 bench -ServerPort 5038 -Seconds 10`, Release APK, default settings unless noted.

| Phase | Device / GPU | Scene / State | Host FPS | Frame ms (avg / p95 / max) | GPU ms (scene / upscale) | RSS / VmHWM (MB) | Draws / frame | VU1 interp (runs/s) | Notes |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| Phase 1 Baseline (Phases) | Xiaomi 14T (`Mali-G615 MC6`) | Title/Main Menu (`rt_scale=1`, `2712x1220`) | `60.10` | `5.47` / `7.72` / `11.12` (`record=4.20`) | `10.65` (`9.88` / `0.77`, max `17.45`) | `931.7` / `931.7` (`17631` VA) | `2955.7` | `0.00` | `gfxq` `14.91 ms/f` (`vif 3.90`, `trx 3.31`, `tex 3.12`, `unpack 1.84`); ring peak `2.21 MB / 64 MB`; `dualSrcBlend=0`, `clipDistance=0` |
| Phase 1 Baseline (NoPhases) | Xiaomi 14T (`Mali-G615 MC6`) | Title/Main Menu (`rt_scale=1`, `2712x1220`) | `60.07` | `6.04` / `8.55` / `17.96` (`record=4.67`) | `10.47` (`9.71` / `0.76`, max `16.17`) | `933.6` / `933.6` | `3474.6` | `0.00` | `2` frames > 16.68ms; `tex_mb=123.68 MB` (`1210` slots) |
| Phase 1 Baseline (Phases) | Xiaomi Pad 7 (`Adreno (TM) 732`) | Main Menu (`rt_scale=2`, `3200x2136`) | `60.04` | `16.19` / `18.21` / `23.37` (`record=7.35`, `acq=8.18`) | `15.16` (`14.31` / `0.85`, max `16.11`) | `525.0` / `525.3` (`17737` VA) | `3513.1` | `0.00` | `163/615` host frames > 16.68ms; `gfxq` `12.51 ms/f` (`vif 3.69`, `tex 2.44`, `trx 2.38`, `unpack 1.54`); ring peak `1.74 MB / 64 MB`; `dualSrcBlend=1`, `clipDistance=1` |
| Phase 1 Baseline (NoPhases) | Xiaomi Pad 7 (`Adreno (TM) 732`) | Main Menu (`rt_scale=2`, `3200x2136`) | `58.03` | `17.16` / `18.66` / `22.84` (`record=8.32`, `pres=6.47`) | `16.95` (`16.12` / `0.84`, max `19.32`) | `526.8` / `526.8` | `3580.3` | `0.00` | `413/589` host frames > 16.68ms at `2x` on Main Menu (`Adreno 732` already GPU-bound at 16.1 ms scene!) |
| Phase 2 Memory/IO | Xiaomi 14T (`Mali-G615 MC6`) | FMV Intro / Menu (`rt_scale=1`, `2712x1220`) | `59.90`–`60.04` | `2.98`–`3.41` / `5.49`–`7.00` / `10.04`–`20.92` (`record=0.98`–`1.48`) | `2.41`–`2.80` (`1.31`–`1.79` / `1.01`–`1.10`) | `387.0`–`388.7` / `389.7` (`-543 MB` vs P1!) | `10.0`–`39.9` | `0.00` | `ring_cap=16 MB` (peak `2.21 MB`); `tex_mb=16.5 MB`; NuStream 128 KB streaming + `pread` VFS cache active; 0 dropped fields |
| Phase 2 Memory/IO | Xiaomi Pad 7 (`Adreno (TM) 732`) | FMV Intro / Title (`rt_scale=2`, `3200x2136`) | `59.94`–`60.02` | `13.18`–`15.12` / `17.75`–`18.69` / `19.55`–`22.82` (`record=0.99`–`1.19`) | `5.04`–`9.15` (`2.10`–`6.23` / `2.90`–`2.94`) | `278.8`–`318.5` / `319.4` (`-207 MB` vs P1!) | `10.0`–`39.8` | `0.00` | `tex_mb=51.0 MB` across `1422` slots (vs `114.0 MB` / `1108` slots in P1); `upscale` takes `2.9 ms` on `ov_comp` (Phase 3 target!) |
| Phase 2 Live Stage 1 (Phases) | Xiaomi 14T (`Mali-G615 MC6`) | Mission 1 In-Flight (`rt_scale=1`, `2712x1220`) | `60.04` | `4.92` / `9.66` / `16.47` (`record=3.52`) | `8.93` (`8.27` / `0.65`, max `13.64`) | `892.0` / `892.5` | `1650.8` | `0.00` | Entered Cutscene 1 & Mission 1 with 0 crashes; `gfxq` `12.70 ms/f` (`trx 3.51`, `tex 3.16`, `vif 2.50`, `gfxq 1.28`); hit **`7790 -> 8192` texture slot exhaustion** (`tex_mb=67.6 MB`), motivating Phase 3 LRU recycler |
| Phase 2 Live Stage 1 (Phases) | Xiaomi Pad 7 (`Adreno (TM) 732`) | Mission 1 In-Flight (`rt_scale=2`, `3200x2136`) | `60.03` | `15.79` / `18.95` / `23.01` (`record=7.61`, `acq=7.50`) | `13.46` (`12.31` / `1.15`, max `15.27`) | `480.0` / `488.5` | `1644.7` | `0.00` | `237/611` host frames > 16.68ms; `gfxq` `15.07 ms/f` (`vif 5.62`, `tex 3.30`, `trx 2.82`, `gfxq 1.48`, `wait_field=60 ms`); hit **`8192/8192` texture slot exhaustion** (`tex_mb=82.1 MB`) |
| Phase 3 Vulkan/TBDR (NoPhases) | Xiaomi 14T (`Mali-G615 MC6`) | Title / Main Menu (`rt_scale=2`, `2712x1220`) | `60.08` | `4.10` / `6.74` / `8.99` (`record=1.55`) | `4.28` (`3.59` / `0.68`, max `7.08`) | `412.9` / `415.9` | `137.0` | `0.00` | `0` host frames > 16.68ms at `rt_scale=2`; `NO_DISCARD` (`gs_nodual_opaque` / `mesh_nodual_opaque`), LRU texture recycler, `sampler_mip` AF fix, TBDR barrier/RP fixes active |
| Phase 3 Vulkan/TBDR (NoPhases) | Xiaomi Pad 7 (`Adreno (TM) 732`) | Title / Main Menu (`rt_scale=2`, `3200x2136`) | `60.07` | `5.66` / `10.57` / `12.92` (`record=1.59`) | `12.14` (`9.28` / `2.87`, max `12.30`) | `268.8` / `270.1` (`-258 MB` vs P1!) | `137.0` | `0.00` | `0/620` host frames > 16.68ms (vs `163`–`413` in P1!); `tex_mb=10.70 MB` (`49` slots); `0` dropped fields |
| Phase 3 Vulkan/TBDR (Phases) | Xiaomi 14T (`Mali-G615 MC6`) | Mission 1 In-Flight (`rt_scale=2`, `2712x1220`) | `59.87` | `10.41` / `17.75` / `22.27` (`record=2.92`, `pres=7.08`) | `15.03` (`14.37` / `0.66`, max `19.81`) | `1078.9` / `1080.3` (`2x`) | `1621.4` | `0.00` | Record time dropped `-17%` vs P2 even at `2x` (vs `1x` in P2); `gfxq` `12.03 ms/f` (`trx 3.16`, `tex 2.89`, `vif 2.50`); **`tex_count=7256` (NO 8,192 exhaustion)**, `tex_mb=105.2 MB`, `0` dropped fields |
| Phase 3 Vulkan/TBDR (Phases) | Xiaomi Pad 7 (`Adreno (TM) 732`) | Mission 1 In-Flight (`rt_scale=2`, `3200x2136`) | `60.02` | `16.61` / `19.29` / `22.27` (`record=7.19`, `acq=8.80`) | `13.68` (`12.54` / `1.14`, max `15.42`) | `445.5` / `447.6` (`-41 MB` HWM vs P2!) | `1705.5` | `0.00` | **`tex_count=4942` (down `-39.7%` from 8,192 exhaustion!)**, `tex_mb=70.8 MB`; `gfxq` **`12.04 ms/f`** (`-20%` vs P2 `15.07`, **`wait_field=0.00 ms`**!); `0` dropped fields |
| M2 ARM64 JIT + `rn_vp` (Phases) | Xiaomi Pad 7 (`Adreno (TM) 732`) | Stage 1 In-Flight (`rt_scale=2`, `3200x2136`) | `53.15` | `16.05` / `20.46` / `21.21` (`record=9.79`, `pres=5.96`) | `17.08` (`16.07` / `1.01`, max `21.10`) | `450.2` / `463.8` | `3506.4` | `0.00` | **EE clock `59.94 fields/s` (`100.0%` RT, `0` dropped)**; `jit` active (`25,157` blocks); `15.6` selfreads/f (`8,568/548`); `gfxq` `15.79 ms/f` (`vif 4.76`, `tex 3.43`, `trx 3.12`, `unpack 1.77`) |
| M2 ARM64 JIT + `rn_vp` (NoPhases) | Xiaomi Pad 7 (`Adreno (TM) 732`) | Stage 1 In-Flight (`rt_scale=2`, `3200x2136`) | `52.23` | `17.84` / `22.36` / `26.25` (`record=10.97`, `pres=6.59`) | `18.75` (`17.83` / `0.92`, max `26.29`) | `404.5` / `463.8` | `3526.8` | `0.00` | **EE clock `59.88 fields/s` (`100.0%` RT, `0` dropped)**; `jit` `25,554` blocks (`7,318 KiB`, `cache_hit=true`); `17.0` selfreads/f; `373/539` frames > 16.68ms (GPU `18.8 ms` bound) |
| M2 ARM64 JIT + `rn_vp` (Phases) | Xiaomi 14T (`Mali-G615 MC6`) | Stage 1 In-Flight (`rt_scale=2`, `2712x1220`) | `33.93` | `28.70` / `34.77` / `37.18` (`record=5.97`, `pres=22.23`) | `27.46` (`26.81` / `0.66`, max `35.00`) | `1171.1` / `1182.2` | `3198.4` | `0.00` | **EE clock `59.86 fields/s` (`100.0%` RT, `0` dropped)**; `15.2` selfreads/f (`5,287/348`); `tex_count=7,319` (`179.7 MB`); `gfxq` `15.08 ms/f` (`vif 4.51`, `trx 3.38`, `tex 2.52`, `unpack 1.97`) |
| M2 ARM64 JIT + `rn_vp` (NoPhases) | Xiaomi 14T (`Mali-G615 MC6`) | Stage 1 In-Flight (`rt_scale=2`, `2712x1220`) | `29.39` | `33.86` / `36.16` / `41.23` (`record=6.30`, `pres=27.13`) | `32.99` (`32.36` / `0.63`, max `36.17`) | `1186.0` / `1186.9` | `3743.5` | `0.00` | **EE clock `59.87 fields/s` (`100.0%` RT, `0` dropped)**; `jit` `25,470` blocks (`7,345 KiB`); **`17.0` selfreads/f (`5,083/299`)**; `299/299` frames GPU-bound on Mali TBDR at `2x` |

---

## 4. Deterministic Static Replay Benchmark Log (`bench_stage1.gscap`, `scale=2x`)

> Static DMA replay configuration: `out/bench_stage1.gscap` (`180` fields, `1,340,119` records, `46.93 MB` stream), `rt_scale=2`, `warmup=1`, `loops=3`, `present_mode=immediate`. Every run below verified **`exact_match=True` (`0` mismatch fields)**.

### Xiaomi Pad 7 — Snapdragon 7+ Gen 3 / Adreno (TM) 732 (`dualSrcBlend=1`, `3200x2136`)

| Stage (Commit) | `gpu_scene` (ms) | `gpu_total` (ms) | GPU FPS | `-NoPresent` `gpu_scene` (ms) | `host_record` (ms) | `wall` / field (ms) | Eff FPS | `draws/f` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| Baseline (`50cfb50`) | `19.637` | `20.410` | `49.04` | `19.168` | `9.833` | `25.966` | `38.90` | `3,542.7` |
| Pass 1+2 C (`e964741`) | `18.160` | `18.924` | `52.84` | `18.063` | `8.516` | `23.053` | `43.46` | `3,019.7` |
| Pass 3 (`ea56e29`) | `18.034` | `18.791` | `53.22` | `18.073` | `8.998` | `23.204` | `43.10` | `3,019.7` |
| **Pass 4 (`d1272cb`)** | **`12.923`** (`-34.2%`) | **`13.823`** | **`72.66`** | **`13.240`** | **`7.125`** | **`19.527`** | **`51.33`** | **`1,519.1`** (`-57.1%`) |

### Xiaomi 14T — Dimensity 8300-Ultra / ARM Mali-G615 MC6 (`dualSrcBlend=0`, `2712x1220`)

| Stage (Commit) | `gpu_scene` (ms) | `gpu_total` (ms) | GPU FPS | `-NoPresent` `gpu_scene` (ms) | `host_record` (ms) | `wall` / field (ms) | Eff FPS | `draws/f` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| Baseline (`50cfb50`) | `22.990` | `23.547` | `42.49` | `23.139` | `4.581` | `24.993` | `40.04` | `3,542.7` |
| Pass 1+2 C (`e964741`) | `20.784` | `21.338` | `46.89` | `20.859` | `4.457` | `23.153` | `43.25` | `3,019.7` |
| Pass 3 (`ea56e29`) | `20.434` | `21.003` | `47.63` | `20.547` | `4.394` | `22.616` | `44.24` | `3,019.7` |
| **Pass 4 (`d1272cb`)** | **`19.156`** (`-16.7%`) | **`19.727`** | **`50.71`** | **`19.224`** | **`3.493`** | **`21.481`** | **`46.61`** | **`1,540.9`** (`-56.5%`) |

### Shared 180-Field Counters (Baseline → Pass 4)

- `rp_begins`: `13,674` (`76.0/f`) → `12,414` (`69.0/f`, **`-9.2%`**)
- `snap_copies`: `4,860` (`27.0/f`) → `3,600` (`20.0/f`, **`-25.9%`**)
- `date_snaps`: `1,800` → `540` (**`-70.0%`**)
- `mesh_draws`: `341,144` → `247,004` (**`-27.6%`**)

### Pass 4 Per-Pass GPU Timestamp Profiler Findings (Frame 240, `-ProfilePasses`)

- **Adreno 732 (`sum_gpu_ms = 12.016 ms`, `90` spans):**
  - Span `#052` (alpha-fail `afail=3` split pass): dropped `10.662 ms → 3.941 ms` (**`-63.0%`**, `23` draws, `pipe_binds = 1,510`) via `AF3_1PASS` dual-source coalescing.
  - Span `#010` (`1,242` `mesh_mat` draws): **`3.705 ms` (`30.8%`)** — primary remaining GPU/CPU target alongside `host_record_ms = 7.125 ms`.
- **Mali-G615 MC6 (`sum_gpu_ms = 18.394 ms`, `90` spans):**
  - Span `#052`: dropped `10.580 ms → 9.528 ms` (`-9.9%`, **`51.8%`** of frame GPU time, `44` draws) — because `dualSrcBlend=0` lacks hardware `SRC1_COLOR` blending, Mali still executes 2 fragment passes (`af3_defer` batches the deferred alpha-only pass).
  - Span `#010`: `0.907 ms` (`4.9%`).

---

## 5. Next Optimization Cycle — 4-Scene Multi-Altitude Suite (Paused After Pass 4)

Performance optimization is intentionally paused at `v0.2.0-alpha` (`d1272cb`) so the next engineering session can build a broader regression harness before tuning further:

- **Why a Single Scene Is Not Enough:** Despite major gains on `bench_stage1.gscap`, live testing across varying altitudes (high/low) and locations in Stage 1 still triggers severe drops **below 20 FPS** in unprofiled camera angles/effects.
- **Next Week's Plan:**
  1. Capture **4 distinct heavy Stage 1 scenes** (spanning high/low altitudes and locations where `< 20 FPS` drops occur) as deterministic `GSCAP2` files.
  2. Run baseline `replay-bench` + `-ProfilePasses` across all 4 scenes on both Xiaomi Pad 7 (Adreno 732) and Xiaomi 14T (Mali-G615 MC6).
  3. Resume Pass 5+ targeting:
     - **Mali-G615:** Eliminating or cheapening the 2nd fragment pass in Span `#052` (e.g., dead RT alpha-write elimination / `sample_region_repeat_up()` cost).
     - **Adreno 732:** Reducing `host_record_ms` (`7.125 ms`) and batching `mesh_mat` draws in Span `#010` (`3.705 ms`, `1,242` draws).
     - Any new hot passes revealed by the 4-scene `< 20 FPS` captures.
