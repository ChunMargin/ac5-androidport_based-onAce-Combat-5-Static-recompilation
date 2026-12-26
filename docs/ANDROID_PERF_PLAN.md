# AeroEE Android Runtime — Mid-Range Performance Optimization Plan

Roadmap, architectural bottlenecks, target metrics, and A/B benchmark log for optimizing the **AeroEE (`SLUS-20851`) Android (`arm64-v8a`)** clean-room runtime for mid-range mobile devices.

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
| **Pass 6E (`908e928`)** | — | — | `84.39` | **`11.852`** *(CV `1.67%`)* | **`4.058`** | **`17.273`** | **`57.89`** | **`371.3`** |

### Xiaomi 14T — Dimensity 8300-Ultra / ARM Mali-G615 MC6 (`dualSrcBlend=0`, `2712x1220`)

| Stage (Commit) | `gpu_scene` (ms) | `gpu_total` (ms) | GPU FPS | `-NoPresent` `gpu_scene` (ms) | `host_record` (ms) | `wall` / field (ms) | Eff FPS | `draws/f` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| Baseline (`50cfb50`) | `22.990` | `23.547` | `42.49` | `23.139` | `4.581` | `24.993` | `40.04` | `3,542.7` |
| Pass 1+2 C (`e964741`) | `20.784` | `21.338` | `46.89` | `20.859` | `4.457` | `23.153` | `43.25` | `3,019.7` |
| Pass 3 (`ea56e29`) | `20.434` | `21.003` | `47.63` | `20.547` | `4.394` | `22.616` | `44.24` | `3,019.7` |
| **Pass 4 (`d1272cb`)** | **`19.156`** (`-16.7%`) | **`19.727`** | **`50.71`** | **`19.224`** | **`3.493`** | **`21.481`** | **`46.61`** | **`1,540.9`** (`-56.5%`) |
| **Pass 5E (`9a6f7ac`)** | — | — | `93.36` | **`10.676`** *(CV `0.60%`)* | **`2.064`** | **`11.334`** | **`88.23`** | **`371.3`** |

*(Pass 6E Pad 7 and Pass 5E 14T `-NoPresent` runs both verified `exact_match=True`, `date_snaps=0`; Pass 5E 14T recorded `rss=565.2 MB`.)*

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

## 5. Multi-Scene Replay Benchmark Log — Vulkan Pass 5A (Tile-Local `DATE`)

Pass 5A replaces per-draw `vkCmdCopyImage` `DATE` snapshots (`date_snaps: 31,267–92,536 -> 0`) with tile-local `VkRenderPass` input attachments (`subpassLoad(dsttex).a` in `gs_date.frag.spv` and `mesh_date.frag.spv`, `PIPE_KEYS_MAGIC` bumped to `"AC5PIPE2"`, `mesh_fs_date` enabled in `ps2_vk_mesh_material_ok()`, and `colclip_pipe` migrated to `VkRenderPass`):

- **Xiaomi 14T (`Mali-G615 MC6`, `roaa=1`):** Uses `VK_ARM_rasterization_order_attachment_access` for zero-barrier on-tile `DATE` reads (`rp_begins` down up to `-89.5%`).
- **Xiaomi Pad 7 (`Adreno 732`, `roaa=0`, `feedback_loop=0`):** Hardware GMEM does not flush in-pass color-alpha writes to `subpassLoad()` even with `VkMemoryBarrier` and a `0 -> 0` self-dependency, which caused stale SYSMEM alpha reads (green minimap wash and coastline square terrain patch seams). Replaced with a **zero-copy render-pass split** (`vkCmdEndRenderPass` -> external `barrier()` -> `vkCmdBeginRenderPass`) only when `date_dirty` is set — reducing Arcade minimap `>25` RGB diff vs 14T from **`39.47% -> 1.36%`** (exact match on minimap background pixels `(31,33,35)` and `(62,140,65)`) with `date_snaps = 0`.

> Capture conditions: `scale=2x`, `-NoPresent`, `warmup=1`, `loops=2`, `exact_match=True (mismatch=0)` across all runs (except noted single-loop sanity / shot passes).

| Scene (`out/scenes/`) | Device / GPU | Pre-5A `gpu_scene` (ms) | Pass 5A `gpu_scene` (ms) | Speedup | `eff_fps` (Pre -> 5A) | `rp_begins` / Notes |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- |
| `stage1_alt7500+.gscap` | 14T (`Mali-G615`, `roaa=1`) | `53.122` | **`18.054`** | **2.94×** | `18.65 -> 53.06` | `date_snaps -> 0` |
| `stage1_alt7500+.gscap` | Pad 7 (`Adreno 732`, `roaa=0`) | `27.304` | `18.462` *(pre-RP-split)* | — | `23.35 -> 34.24` | Pre-RP-split Pass 5A baseline |
| `stage1-alt12000+.gscap` | 14T (`Mali-G615`, `roaa=1`) | `112.693` | **`14.029`** *(final sanity: **`14.919`**)* | **8.03×** *(7.55×)* | `8.88 -> 60.12` *(64.81)* | `rp=10,800`, `rec=3.526 ms`, `date_snaps=0` |
| `stage1-alt12000+.gscap` | Pad 7 (`Adreno 732`, `roaa=0`) | `44.936` | **`23.793`** *(RP-split)* | **1.89×** | `15.51 -> 32.02` | `rp=102,976`, `rec=18.986 ms`, `date_snaps=0` |
| `stage1-alt22000(facing sea field).gscap` | 14T (`Mali-G615`, `roaa=1`) | `94.828` | **`15.997`** | **5.93×** | `10.48 -> 61.38` | `date_snaps -> 0` |
| `stage1-alt22000(facing sea field).gscap` | Pad 7 (`Adreno 732`, `roaa=0`) | `43.946` | `25.077` *(pre-RP-split)* | — | `17.10 -> 27.50` | Pre-RP-split Pass 5A baseline |
| `arcadestage1-map_diff.gscap` | 14T (`Mali-G615`, `roaa=1`) | — | **`11.864`** *(shot pass)* | — | — | `NOPRESENT=0`, `rp=8,688`, `date_snaps=0` |
| `arcadestage1-map_diff.gscap` | Pad 7 (`Adreno 732`, `roaa=0`) | — | **`13.587`** *(RP-split)* | — | `49.53` (`gpu_fps 73.61`) | `rp=8,820 (+1/f)`, `rec=6.091 ms`, `CV 1.26%` |
| `hangar(THIS_IS_VERY_LAGGY).gscap` *(bonus)* | 14T (`Mali-G615`, `roaa=1`) | `7.331` | `7.261` | — | `13.15 -> 13.36` | `date_snaps=0`, `mesh=0` (CPU VU1 bound) |
| `hangar(THIS_IS_VERY_LAGGY).gscap` *(bonus)* | Pad 7 (`Adreno 732`, `roaa=0`) | `34.058` | `33.138` | — | `17.61 -> 18.59` | `date_snaps=0`, `mesh=0` (unimplemented VU1) |

*(Added `PS2_REPLAY_SHOT` support in `AC5Activity.java` and `ps2_android_replay.c` for deterministic pixel-diff verification; note `PS2_REPLAY_NOPRESENT=0` is required so `present_frame()` populates readback dimensions.)*

---

## 6. Multi-Scene Replay Benchmark Log — Vulkan Pass 5B (Hardware Bilinear Fast-Path + Draw De-Interleaving & Coalescing)

Vulkan Pass 5B in `runtime/src/ps2_video.c` adds two targeted optimizations to eliminate the remaining GPU, render-pass split, and draw/pipeline-bind bottlenecks identified by Pass 5A `-ProfilePasses` traces:

- **Pass 5B-1 — Hardware Bilinear Fast-Path (`Span #048`):** In `render_list()`, for non-mesh `fst=1, !point, own=1` draws with `wrap` modes in `{0, 1, 2}` (at least one axis `REPEAT` = `0`, non-repeat axis matching `img_size`), verifies all vertex UVs (`s - half`, `t - half`) lie within `[0, img_size - 1]`. When true, sets `pc.tex_size = pc.img_size` so `own` becomes `false` in `gs.frag`, routing ~17 Mpx of `Span #048` from 4-tap software `sample_region_repeat_up()` directly to 1-tap hardware TMU `texture()`.
- **Pass 5B-2 — `optimize_draw_list()` (Pass A / B / C):** Called in `render_list()` right after `want_draw_limit()` and before staging uploads (`fr->vptr`, `fr->miptr`) and `ov_scan()`:
  - **Pass A (`Span #004` Terrain):** Stable-partitions contiguous `PS2_VK_NATIVE_MESH` terrain runs (`blocks[mblock].prog == 1u`, same `rt`/`zrt`/`scissor`) by `pass` `0..3` (preserving exact original order inside each pass), collapsing 492 Adreno `DATE` RP splits per frame down to **1**.
  - **Pass B (`Span #008` Models & `hangar Span #002`):** De-interleaves contiguous opaque diffuse bases paired with additive env-map overlays into all bases first, then all overlays.
  - **Pass C (Compaction & Coalescing):** When `reordered == 1`, compacts mesh indices (`opt_idx`) and non-mesh vertices (`opt_verts`), coalesces consecutive compatible draws (`draws_mergeable()`, allowing `date=1` merges only within disjoint `prog==1` terrain), and writes compacted indices back into `rep_mesh->idx` (`rep_mesh->nidx = out_nidx`) so repeated renders of a paused display list (e.g., opening MENU Settings in-stage) remain 100% consistent.

### Pixel-Diff Verification (`PS2_REPLAY_SHOT`, `NOPRESENT=0`, `scale=2x`, Pass 5A vs Pass 5B)

- `stage1_alt7500+` (14T): `mean_abs=0.0013`, `max=1`, `>10=0 (0.000%)`, `>25=0 (0.000%)`
- `stage1-alt12000+` (Pad 7): `mean_abs=0.0001`, `max=1`, `>10=0 (0.000%)`, `>25=0 (0.000%)`
- `hangar(THIS_IS_VERY_LAGGY)` (Pad 7): `mean_abs=0.0000`, `max=0` (**bit-exact**)

### 4-Scene Pass 5B Benchmark Results

> Capture conditions: `scale=2x`, `-NoPresent`, `warmup=1`, `loops=2`, `-ProfilePasses`, `exact_match=True (mismatch=0)` across all 8 runs.

| Scene (`out/scenes/`) | Device / GPU | Pass 5A `gpu_scene` (ms) | Pass 5B `gpu_scene` (ms) | `rec` (ms) (5A -> 5B) | `eff_fps` (5A -> 5B) | `gpu_fps` | `draws/f` (5A -> 5B) | `rp_begins` / Notes |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| `stage1_alt7500+.gscap` | 14T (`Mali-G615`) | `18.054` | **`14.854`** *(CV `0.17%`)* | `4.244 -> 2.319` | `53.06 -> 64.22` | `67.15` | `2,372 -> 486.9` | `rp=10,787`; `Span #048` `10.602 -> 6.538 ms` (`-38.3%`), `Span #004` `1.087 -> 0.747 ms` (`1,142 -> 78` draws), `pipe_binds` `2,476 -> 206` (`-91.7%`) |
| `stage1_alt7500+.gscap` | Pad 7 (`Adreno 732`) | `18.462` | **`11.952`** *(CV `7.09%`)* | `11.670 -> 4.801` | `34.24 -> 52.66` | `83.87` | `2,372 -> 475.6` | `rp=11,120` |
| `stage1-alt12000+.gscap` | 14T (`Mali-G615`) | `14.029` | **`12.130`** *(CV `0.19%`, **9.29×** vs pre-5A `112.693`)* | `4.621 -> 2.459` | `60.12 -> 72.19` | `82.24` | `3,364 -> 482.1` | `rp=10,800` |
| `stage1-alt12000+.gscap` | Pad 7 (`Adreno 732`) | `23.793` | **`12.374`** *(CV `0.54%`, **1.92×** vs 5A, **3.63×** vs pre-5A `44.936`)* | `18.986 -> 4.120` (**4.61×**) | `32.02 -> 52.51` | `80.81` | `3,364 -> 471.5` | `rp` `102,976 -> 11,160` (`-89.2%`); `Span #004` `8.556 ms` (1,476 draws) -> `1.185 ms` (`#004` 37 + `#005` 2 = 39 draws, **7.2×**), `Span #008` `5.203 -> 2.349 ms` (`1,643 -> 257` draws), `pipe_binds` `3,192 -> 277` (`-91.3%`) |
| `stage1-alt22000(facing sea field).gscap` | 14T (`Mali-G615`) | `15.997` | **`13.060`** *(CV `0.60%`, **7.26×** vs pre-5A `94.828`)* | `4.067 -> 2.295` | `61.38 -> 74.21` | `76.48` | `2,779 -> 430.5` | `rp=10,800` |
| `stage1-alt22000(facing sea field).gscap` | Pad 7 (`Adreno 732`) | `25.077` | **`14.215`** *(Pass 1 `12.003 ms`)* | `18.777 -> 6.715` | `27.50 -> 44.50` | `72.09` | `2,779 -> 414.0` | `rp=11,160` |
| `hangar(THIS_IS_VERY_LAGGY).gscap` *(bonus)* | 14T (`Mali-G615`) | `7.261` | **`6.996`** | `16.237 -> 2.738` (**5.93×**) | `13.36 -> 17.04` | `142.25` | `1,815 -> 344.0` | `rp=540`, `wall` `74.84 -> 58.68 ms/f` (CPU VU1 bound) |
| `hangar(THIS_IS_VERY_LAGGY).gscap` *(bonus)* | Pad 7 (`Adreno 732`) | `33.138` | **`16.101`** (**2.06×**) | `1.457` | `18.86` | `62.10` | `1,815 -> 344.0` | `rp=540`, `wall` `53.04 ms/f`, `pipe_binds` `1,690 -> 219` (`-87.0%`) |

All 4 active scenes now run **under `16.67 ms` GPU (`> 62 GPU FPS`) at `2x` scale** on both Mali-G615 and Adreno 732.

---

## 7. Multi-Scene Replay Benchmark Log — Pass 5C (ARM64 NEON SIMD & Native VU1 Hangar `3A6610`)

Pass 5C eliminates the Hangar CPU VU1 bottleneck and resolves the Adreno 732 screen-recording `VK_ERROR_DEVICE_LOST` freeze:

- **Pass 5C-1 — ARM64 NEON SIMD (`runtime/src/ps2_vu.c`):** Added `#elif !defined(PS2_VU_SCALAR) && (defined(__aarch64__) || defined(__ARM_NEON))` (`VU_SIMD == 2`, `float32x4_t vu_f4`) with 2-op output FTZ directly inside `vu_clamp4()` (avoiding `mrs/msr fpcr` serialization stalls). Verified `exact_match=True (mismatch=0)`; cut Pad 7 Hangar VU1 CPU wall time `53.04 -> 38.64 ms/f` (`-27.1%`) before native VU1.
- **Pass 5C-2 — Native VU1 Hangar `3A6610` (`runtime/src/rn/rn_vp_model.c`, `runtime/src/rn/rn_vp.c`, `runtime/src/rn/rn_vp_int.h`, `runtime/shaders/mesh.vert`):** Added `rn_vp_report()` in `runtime/src/ps2_android_replay.c`, confirming 100% of Hangar VU1 runs were `3A6610` (`4,212/field`). Implemented `KIND_HANGAR` (`rn_vp_hangar`, `"hangar 3A6610"`, `0x003A6610..0x003A91B0`) + GPU shader `k.prog == 6u` in `mesh.vert` supporting `vi5 & 0x400` setup packets, `vi5 & 0x10` cubic/linear lighting, `vi5 & 8` lit guard in `MODE_ENV`, and world-space reflection `R = V - 2*dot(V, N)*N` using `M_obj` `[028..02B]` and `cam_pos` `[03C]`. Verified **`758,160` activations native, `0` left to VU1** on Pad 7.
- **Pixel-Diff Verification (`PS2_REPLAY_SHOT`, `2x`, Pad 7 vs Pass 5B ref):** `1280x896 mean_abs=1.1157, >10=1.383%, >25=0.286%` (visually identical; differences are sub-pixel rasterization snapping between PS2 `1/16` px `ftoi4` and GPU float `mesh.vert`).
- **Adreno 732 Screen-Recording Fix (`runtime/src/ps2_video.c`, `runtime/include/ps2_ui.h`, `runtime/src/ps2_ui.cpp`):** Isolated `VK_ERROR_DEVICE_LOST (-4)` (`VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT` at `0x4004894000`, `BpBinder(1808)` 244–425 ms stalls) via `adb shell screenrecord` + `VK_EXT_device_fault` to dual-source fragment shaders (`layout(location=0, index=1) out vec4 out_blend`) bound on non-`SRC1_*` / unblended pipelines (`bl=000`). Fixed by selecting `*_nodual*.frag.spv` per pipeline whenever `!cba.blendEnable` or no `SRC1_*` blend factor is active (`is_src1_blend_factor()`), plus classic `VkRenderPass` swapchain presentation (`present_rp` + Dear ImGui), per-image `swap_rendered[8]` semaphores, removing unused Android `TRANSFER_SRC_BIT`, `images=5`, and `VK_EXT_device_fault` logging. Verified 10s boot/title (`11.14 MB`, `59.9 fields/s`) and 6s Stage 1 3D replay (`NOPRESENT=0`, `14.24 MB`, `mismatch=0`, `scene=10.669 ms`) with `0` `DEVICE_LOST` and `0` `BpBinder(1808)` stalls; user-confirmed clean live with HyperOS Screen Recorder.

### Pass 5C Benchmark Results (`2x`, `-NoPresent`, `warmup=1`, `loops=2`, `exact_match=True`)

| Scene (`out/scenes/`) | Device / GPU | Pass 5B `gpu_scene` (ms) | Pass 5C `gpu_scene` (ms) | `wall` / field (ms) (5B -> 5C) | `rec` (ms) | Notes |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- |
| `hangar(THIS_IS_VERY_LAGGY).gscap` | Pad 7 (`Adreno 732`) | `16.101` | **`10.743`** *(shot pass `8.173 ms`, `gpu_fps 81.88–102.76`)* | `53.036 -> 17.865` *(Pass 1, **2.97×**; mean `25.48`)* | — | `mesh=68,940`, `tex_mb` `4.39 -> 0.80 MB`, `rss=222.2 MB`, `0` left to VU1 |
| `hangar(THIS_IS_VERY_LAGGY).gscap` | 14T (`Mali-G615`) | `6.996` | **`9.287`** *(CV `0.34%`, `gpu_fps 107.20`)* | `58.678 -> 25.938` *(Pass 1, **2.26×**; mean `29.56`)* | `2.738 -> 0.898` *(**18.1×** vs 5A `16.24`)* | `0` left to VU1 |
| `.stage1-alt12000+.gscap` *(sanity)* | Pad 7 (`Adreno 732`) | `12.374` | **`10.342`** *(`gpu_fps 96.69`)* | **`17.087`** *(`58.53` eff FPS)* | — | `exact_match=True (mismatch=0)` |

---

## 8. Multi-Scene Replay Benchmark Log — Pass 5D (`480d71d`: `GS TRX` & `VIF UNPACK` Bulk Fast-Paths)

Live Hangar profiling after Pass 5C isolated the remaining frame-time ceiling (~46 FPS on both devices despite `gpu_total` `5.89–12.88 ms`, `vu_runs = 0`, and `100%` real-time EE/JIT) to the single-threaded CPU `gfxq` worker (`92–96%` busy, `15.1–15.7 ms/f` across `~1.6–1.7 MB/field` DMA):

- **`trx` (`5.48–6.00 ms/f`, `33–36%` of `gfxq`):** `ps2_gs_hwreg_stream()` previously required `uprec_cur < 0 && trx_dpsm == PSM_CT32`, causing every non-FMV texture upload to fall back to per-8-byte `trx_data_inner()`. Expanded in `runtime/src/ps2_gs.c` (`480d71d`) to handle `PSM_CT32`, `PSM_CT16`/`PSM_CT16S`, `PSM_T8`/`PSM_T8H`, `PSM_T4`/`PSM_T4HL`/`PSM_T4HH`, bulk `uprec` and `trxc` appends once per packet, and hoisted scanline page/block geometry.
- **`vif` + `unpack` (`7.59–7.91 ms/f`, `46–47%` of `gfxq`):** `ps2_vif_transfer()` previously unpacked every vertex word-by-word (`~28k` calls/field) and ran `vif_ring_push()` (`% 160` 64-bit udiv) and `vif_unpack_census()` unconditionally. Added `vif_unpack_bulk()` in `runtime/src/ps2_vu.c` (`480d71d`) for `V4-32/16/8`, `V2-32/16`, `S-32`, and `V3-32/16` with a word-indexed `ps2_vif_transfer()` loop, gated `vif_ring_push`/`vif_ring_setwait`/`vif_unpack_census` on `ps2_diag_armed`, and marked `rn_vp_mode` `PS2_LIKELY`.

### Verification & Multi-Scene Benchmarks (`scale=2x`, `-NoPresent`, `warmup=1`, `loops=2`)

- **Stage 1 Fidelity:**
  - Pad 7 (`.stage1-alt12000+.gscap`): **`exact_match=True (mismatch=0)`**, `gpu_scene=12.554 ms`, `wall=19.444 ms/f`, `eff_fps=51.58`.
  - 14T (`.stage1_alt7500+.gscap`): **`exact_match=True (mismatch=0)`**, `gpu_scene=14.863 ms`, `rec` `2.319 -> 1.558 ms`, `wall=15.161 ms/f`, `eff_fps` `64.22 -> 65.96`.
- **Hangar Pixel-Diff (`PS2_REPLAY_SHOT`, Pad 7 vs Pass 5C `hangar_5c2_pad7.ppm`):** `1280x896 mean_abs=0.0000, max=0, >10=0 (0.000%), >25=0 (0.000%)` (**bit-exact**).
- **Live Hangar Verification:** User confirmed Hangar holds **60 FPS** live without dropping below 60 FPS on both Xiaomi Pad 7 and Xiaomi 14T (`app-release.apk`, `8,495,765` bytes, SHA-256 `F2653408EB8C1BF3695110FA7566EA268353380E15F335103009E9EC984A11E8`).

| Scene (`out/scenes/`) | Device / GPU | Pass 5C `gpu_scene` (ms) | Pass 5D `gpu_scene` (ms) | `host_record` (ms) (5C -> 5D) | `wall` / field (ms) (5C -> 5D) | Eff / GPU FPS |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: |
| `hangar_THIS_IS_VERY_LAGGY` *(legacy ref)* | Pad 7 (`Adreno 732`) | `12.445` | `14.158` | `3.469 ->` **`0.810`** (`-76.6%`) | `25.479 -> 23.036` *(CV `0.17%`)* | `43.41 / 70.62` |
| `hangar_THIS_IS_VERY_LAGGY` *(legacy ref)* | 14T (`Mali-G615`) | `9.287` | `9.042` | `3.909 ->` **`1.878`** (`-52.0%`) | `29.560 ->` **`22.721`** (`-23.1%`) | **`44.17`** (`+28.6%`) / `110.16` |
| `hangar(1_plane_on_screen).gscap` | Pad 7 (`Adreno 732`) | — | `13.944` | `1.295` | `25.734` | `38.86 / 71.71` (`407.9 draws/f`) |
| `hangar(1_plane_on_screen).gscap` | 14T (`Mali-G615`) | — | `8.910` | `0.742` | `20.611` | `48.52 / 111.79` (`407.9 draws/f`) |
| `hangar(4_plane_on_screen(ready_to_launch_mission)).gscap` | Pad 7 (`Adreno 732`) | — | `13.851` | `1.245` | `24.151` | `41.42 / 72.19` (`462.0 draws/f`) |
| `hangar(4_plane_on_screen(ready_to_launch_mission)).gscap` | 14T (`Mali-G615`) | — | `8.725` | `0.836` | `21.131` | `47.34 / 114.25` (`462.0 draws/f`) |

---

## 9. CPU, ARM64 JIT & `ac5_gfxq` Optimization Passes (Stage 0, Pass 6A–6F.1 & Pass 6D)

Summary of commits landed on `main` after Pass 5D (`480d71d`):

- **Stage 0 (`1587127`):** Added CPU/JIT profiling counters (`jit_prof`, per-thread CPU %, expanded JIT selftest).
- **Pass 6A (`3ef89ab`):** EE scheduler wakeup/preempt fast-path, `gfxq` batching, SPU2 voice-outer mixer, and Android toolchain flags (`-fvisibility=hidden`, `-moutline-atomics`, expanded `-O3`).
- **Pass 6B (`797dd0b`):** ARM64 JIT inline scratchpad/mirrors/unaligned loads-stores/`vu0_adv` and fixed the `gfxq` field-wait stage-load hang.
- **Pass 6C (`343d00b`):** ARM64 JIT page-0 shared stubs, hot/cold block split, and NEON COP2/MMI lowering (`AC5_JIT_VERSION = 12u`).
- **Pass 6E (`908e928`):** `ac5_gfxq` VIF TTE record coalescing, vectorized UNPACK, and GS `tex`/`trx` optimizations.
- **Pass 6F + 6F.1 (`c67469e`):** NEON texture decode, `rn_vp` optimizations, O(1) `(w,h,levels)` dimension hash index for texture recycling, restored `192 MB` Android texture ceiling + `64 MB` soft cap, and fixed `texmem[]` leak when `own_mem == 0`.
- **Pass 6D (`7537c37`):** ARM64 JIT bidirectional direct block linking with pending-link backpatching, inline `FDIV`/`FSQRT`/`VDIV`/`VSQRT`/`VRSQRT` page-0 leaf stubs, and Test 11 selftest coverage (`AC5_JIT_VERSION = 13u`).

> **Stage Note:** Live in-flight benchmarks on both devices were consistently captured in **Mission Stage 5** (earlier Pad 7 capture filenames `out/bench_*_mission4.json` and 14T filenames `out/bench_*_14t_mission5.json` are both Mission Stage 5 in-flight). Always keep Xiaomi Pad 7 and Xiaomi 14T baselines separated.

### Table 9A — Xiaomi Pad 7 (`Adreno (TM) 732`, Live Mission Stage 5, `rt_scale=2`, `3200x2136`)

| Pass (Commit) | `vk.fps` | `gpu_ms` avg (`scene`/`upscale`) | `rec` / `p95` (ms) | `ee` / `gfxq` (%) | `gfxq` (`ms/f`) | RSS / `tex` (`slots`/`MB`) | Key JIT Counters (`fb=0`) |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| Stage 0 (`1587127`) | `59.97` | `12.475` (`10.738`/`1.738`) | `3.33` / `5.939` | `69.67%` / `79.76%` | `13.42` (`vif 5.03`, `tex 2.78`, `trx 1.96`, `unp 1.06`, `vu 0.40`) | `488.1` / `6,668` (`168.8 MB`) | `slow_mem 39.59M`, `unal 37.46M`, `vu0_adv 52.46M`, `cop2 38.60M`, `mmi 3.30M` |
| Pass 6B (`797dd0b`) | `60.11` | `12.521` (`10.524`/`1.997`) | `4.01` / `13.674` | `70.11%` / `82.86%` | `13.64` | `442.9` / `6,641` (`97.4 MB`) | `slow_mem 116.0k`, `unal 0`, `vu0_adv 27.64M`, `cop2 38.80M`, `mmi 3.49M` |
| Pass 6C (`343d00b`) | `59.57` | `12.879` (`11.178`/`1.701`) | `3.55` / `6.214` | `48.30%` / `86.21%` | `14.28` | `433.5` / `7,067` (`108.1 MB`) | `slow_mem 117.1k`, `unal 0`, `vu0_adv 0`, `cop2 1.97M`, `mmi 329.4k` |
| Pass 6E (`908e928`) | **`60.15`** | **`12.110`** (`10.299`/`1.810`) | `3.81` / `14.201` | `50.75%` / **`71.23%`** | **`12.09`** (`vif 1.88`, `tex 2.84`, `trx 1.62`, `unp 0.89`, `vu 3.49`) | **`399.6`** / `5,081` (`86.4 MB`) | `slow_mem 117.8k`, `unal 0`, `vu0_adv 0`, `cop2 2.23M`, `mmi 304.7k` |

### Table 9B — Xiaomi 14T (`Mali-G615 MC6`, Live Mission Stage 5, `rt_scale=2`, `2712x1220`)

| Pass (Commit) | `vk.fps` | `gpu_ms` avg (`scene`/`upscale`) | `rec` / `p95` (ms) | `over_16ms` | `ee` / `gfxq` (%) | `gfxq` (`ms/f`) | RSS / `tex` (`slots`/`MB`) | `upl` / Key JIT Counters (`fb=0`) |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| Pass 6E (`908e928`) | `42.16` | `22.620` (`21.284`/`1.337`) | `4.76` / `32.634` | `397/426` | `49.88%` / `85.62%` | `14.32` (`tex 3.60`, `vu 3.60`, `trx 2.10`, `vif 2.06`, `unp 1.00`) | `1,112.6` / `4,547` (`156.4 MB`) | `15,385` / `fp 1,179,459`, `cop2 1,840,668`, `div 131,447` |
| Pass 6F.1 (`c67469e`) | `36.38` | `26.354` (`25.196`/`1.158`) | `6.26` / `38.272` | `345/368` | `55.96%` / `92.84%` | `15.53` (`tex 3.96`, `vu 3.76`, `trx 2.71`, `vif 2.01`, `unp 0.94`) | **`954.3`** / `4,429` (`156.7 MB`) | `30,920` / `fp 1,109,603`, `cop2 1,878,673`, `div 244,348` *(fixed Pass 6F `1,505.6 MB` / `8,192` exhaustion spike)* |
| Pass 6D (`7537c37`) | `35.76` | `26.922` (`25.781`/`1.141`) | `7.22` / `41.045` | `331/363` | `52.90%` / `89.75%` | `15.12` (`tex 4.22`, `vu 3.92`, `trx 2.42`, `vif 1.79`, `unp 0.76`) | `1,136.2` / `5,184` (`147.6 MB`) | `36,299` / `fp` **`19,819`** (`-98.2%`), `cop2` **`605,877`** (`-67.8%`), `div 536,632` |
| **Vulkan Pass 5E (`9a6f7ac`)** | **`46.10`** (`+28.9%` vs 6D) | **`20.161`** (`19.094`/`1.067`, `-25.1%`) | **`4.39`** / **`34.434`** | **`301/469`** (`64.2%` vs `91.2%`) | **`43.65%`** / **`72.35%`** | **`12.12`** (`tex 3.42`, `vu 3.06`, `trx 2.13`, `vif 1.38`, `unp 0.58`) | `1,001.2` / `5,086` (`153.0 MB`) | `37,725` / `fp 18,674`, `cop2 615,844`, `div 408,135` |

---

## 10. Vulkan Pass 5E (`9a6f7ac`: Mali `AF3_ROAA_1PASS` & Lean `GS_FAST_LINEAR` Shaders)

Vulkan Pass 5E eliminates the Mali-G615 `af3_defer` 2nd full-screen pass on `AFAIL=3` (`Span #048`) and shrinks shader register pressure across linear `RT_PASS` draws:

- **Changes (`CMakeLists.txt`, `runtime/shaders/gs.frag`, `runtime/src/ps2_video.c`):**
  - Added single-pass `AF3_ROAA_SUBPASS` using `subpassLoad(dsttex)` and `VK_ARM_rasterization_order_attachment_access` (`roaa=1`), encoding RGB blend mode `rbm 0..8` via `pc.mesh_pad` (`af3_roaa_blend_mode()`, falling back to `af3_defer` when unsupported), `blend` bit `0x400u`, and zero `discard`.
  - Added lean `GS_FAST_LINEAR` shader variants (stripping `dFdx`/`dFdy`, `gl_FragCoord`, `texelFetch`, `shuffle_rg`, `point`, `sprite_round`, `sample_region_repeat*`, and debug modes), compiling 4 new SPIR-V modules (`26` total): `gs_fast.frag.spv` (`8,136` B), `gs_nodual_fast.frag.spv` (`6,132` B vs `22,044` B), `gs_nodual_af3_roaa.frag.spv`, and `gs_nodual_af3_roaa_fast.frag.spv` (`9,496` B vs `25,324` B).
  - Moved `fast_flag` into pipeline key bit `53`, bumped `PIPE_KEYS_MAGIC` from `"AC5PIPE2"` to `"AC5PIPE3"`, and hoisted `pc.tex_size`/`pc.img_size` + Pass 5B-1 UV collapse before `get_pipeline_ex()` so `fast_flag` applies to `rt=1` draws.
- **Verification on Xiaomi 14T (`6PC6VS59ZLLVWCLB`, Mali-G615 MC6, `roaa=1`):**
  - **Pixel-Diff (`out/shot_pre_optA_14t.ppm` vs `out/shot_post_optA_14t.ppm`, `1024x896`, `NOPRESENT=0`, `2x`):** `mean_abs=0.005148`, `max_diff=1`, `diff_px=13,863 (1.5109%)`, `>10=0 (0.0000%)`, `>25=0 (0.0000%)`; single-loop `gpu_scene` `14.748 -> 10.582 ms` (`-28.2%`, `gpu_fps 65.91 -> 90.86`).
  - **Deterministic `bench_stage1.gscap` (`2x`, `-NoPresent`, `warmup=1`, `loops=3`, `-ProfilePasses`):** `exact_match=True (mismatch=0)`, `gpu_scene` `14.681 ± 0.254 -> 10.676 ± 0.064 ms` (`-27.3%`, CV `0.60%`), `wall` `15.231 -> 11.334 ± 0.060 ms/f` (`-25.6%`, `eff_fps 65.73 -> 88.23`, `gpu_fps 93.36`), `host_record` `2.064 ms`, `draws/f` `393.1 -> 371.3`.
  - **Per-Pass Frame 240:** **`Span #048`** dropped **`6.062 ms` (44 draws) → `2.817 ms` (23 draws, `-53.5%` / `-3.245 ms`)**, `rt0` total `9.148 -> 5.752 ms` (`-37.1%`), `sum_gpu_ms` `14.465 -> 10.502 ms` (`-27.4%`).
- **Pending Cross-Device Check:** `gs_fast.frag.spv` / `gs_nodual_fast.frag.spv` also apply to **Adreno 732 (`dualSrcBlend=1`)** and should be cross-validated on Xiaomi Pad 7 once charged.

---

## 11. Next-Session Optimization Roadmap (Prioritized)

1. **P0 — Texture Upload Churn & `ac5_gfxq` Reduction (`72.35%` busy, `37,725` uploads / 10.17s):** Investigate why live Mission Stage 5 triggers ~3,700 uploads/s (`tex 3.423 ms/f` / `20.52%`, `vu 3.059 ms/f` / `18.35%`, `trx 2.125 ms/f` / `12.74%`). Audit CLUT/cache-key misses, partial updates, and soft-cap eviction thrashing in `ps2_gs.c` and `ps2_video.c`.
2. **P0 — Closing the Remaining ~3.5 ms Mali-G615 GPU Gap at `2x` (`20.161 ms` avg, `p95 34.434 ms` → locked 60 FPS):** Profile and optimize `SNAP_SELF` / `selfreads` (`5,628` live = `~12/f`, `17` spans in Stage 1 replay), remaining `Span #048` (`2.817 ms`, `26.8%` of Stage 1), `rt9` (`0.743 ms`), and `Span #008` (`0.684 ms`).
3. **P1 — Pass 6G: Android ADPF (`APerformanceHintManager`, API 33+ via `dlsym`):** Wire `[ee_th, q_thread, render_thread]` to an ADPF hint session to stabilize big-core scheduling and curb `p95` frame-time spikes (`34.434 ms`) under sustained thermal load.
4. **P1 — Xiaomi Pad 7 (Adreno 732) Cross-Device A/B Verification:** Run `replay-bench -ProfilePasses`, pixel-diff, and live Mission Stage 5 telemetry on Pad 7 to verify Pass 6F.1, Pass 6D, and Pass 5E (`gs_fast.frag.spv`), and evaluate Adreno `gpu_upscale_ms` (`1.8–3.0 ms` at `3200x2136`).
5. **P2 — Optional EE JIT Power/Thermal Polish, Multi-Mission QA & Release:** Lower integer `DIV`/`DIVU` (`div_calls: 408k–537k`, #1 remaining EE JIT helper) and `CTC2`/`VOPMULA`/`VOPMSUB` (`cop2_calls: 616k`); run Mission 2+ playthrough QA for unimplemented VU1 microprograms (`3AA410`, `3ACFE0`, `3AE110`, `3BC600`) & minor FMV subtitle font glitch; port `ps2_ipu.c` to fast integer/NEON IDCT; complete Phase 5 mid-range preset calibration, sustained thermal/LMK soak tests, and cut the next GitHub prerelease APK.
