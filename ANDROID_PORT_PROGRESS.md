# Ace Combat 5 Android Port — Progress & Handoff Log

Engineering progress log, hardware verification results, root-cause bug fixes, and active checklists for the **Ace Combat 5: The Unsung War** (`SLUS-20851` NTSC-U) Android (`arm64-v8a`) unofficial port, based on [sal063/Ace-Combat-5-Static-recompilation](https://github.com/sal063/Ace-Combat-5-Static-recompilation).

---

## 1. Current Status Summary

- **Target & Scope:** **Android-only (`arm64-v8a`)** (`compileSdk 35`, `minSdk 29`), **Vulkan 1.3 + SDL3 + Dear ImGui**. There is no Desktop target or parity plan in this repository (Desktop users should use upstream [sal063/Ace-Combat-5-Static-recompilation](https://github.com/sal063/Ace-Combat-5-Static-recompilation)).
- **Git Branch & Release:** `main` (release `v0.2.0-alpha` prerelease — **Very Early Development / Experimental Alpha Preview**; copyrighted/local build artifacts remain ignored via `.gitignore`).
- **Latest Release APK (`-DPS2_CLEANROOM=ON` default):** `android/app/build/outputs/apk/release/app-release.apk` (`6,076,919` bytes, `0` bundled `ps2_image.bin` / `SLUS_208.51` entries, SHA-256 `E3D534719FFBE269B2904341BA8EE9C88F8A5E009F866B00195A428916EC0704`, `BUILD SUCCESSFUL in 16s`).
- **Launcher & CI Additions (`main`):** Added Android-only RecompLauncher verified save-sync ([RecompSaveDoor.java](android/app/src/main/java/com/recomplauncher/savedoor/RecompSaveDoor.java)), Android TV `LEANBACK_LAUNCHER` banner ([tv_banner.xml](android/app/src/main/res/drawable/tv_banner.xml)), configurable release signing/versioning in [build.gradle.kts](android/app/build.gradle.kts), and [.github/workflows/android-release.yml](.github/workflows/android-release.yml).
- **Device Status (Milestone 2 — Native ARM64 JIT + Native VU1):**
  - **Xiaomi Pad 7 (`2410CRP4CG`, Snapdragon 7+ Gen 3 / Adreno 732):** Verified both Welcome Screen / SAF picker (`ui_mode="setup"`, `waiting_for_disc=true`, `DocumentsUI` `PickActivity` launched cleanly) and live Stage 1 Mission 1 (`PID 8716`, `jit.active=true`, `25,554` blocks / `7,318 KiB`, `cache_hit=true`, **`59.88 fields/s` / 100.0% real-time EE clock, `0` dropped fields**; Vulkan `2x` display `52.23`–`53.15 fps`, GPU `17.08`–`18.75 ms`, `404.5`–`450.2 MB` RSS, `3,527` draws/frame, `17.0` self-reads/frame).
  - **Xiaomi 14T (`2406APNFAG`, Dimensity 8300-Ultra / ARM Mali-G615 MC6):** Verified live Stage 1 Mission 1 (`PID 19556`, `jit.active=true`, `25,470` blocks / `7,345 KiB`, **`59.87 fields/s` / 100.0% real-time EE clock, `0` dropped fields**; Vulkan `2x` display `29.39`–`33.93 fps` GPU-bound at `27.46`–`32.99 ms`, `1,171`–`1,186 MB` RSS across `7,320` tex slots, `3,198`–`3,744` draws/frame, `17.0` self-reads/frame).
- **Current Focus (Paused After Pass 4):** EE CPU emulation slowdown is resolved (`100.0%` real-time guest clock via ARM64 JIT + native `rn_vp` VU1). Vulkan Optimization Passes 1–4 cut static Stage 1 `bench_stage1.gscap` (`scale=2x`, `exact_match=True`) GPU scene time from `19.637 -> 12.923 ms` (`-34.2%`, `72.66` GPU FPS) on **Adreno 732** and `22.990 -> 19.156 ms` (`-16.7%`, `50.71` GPU FPS) on **Mali-G615 MC6**, with `draws/f` cut `-57%`. However, live play across different altitudes and locations in Stage 1 still triggers severe drops **below 20 FPS**. Optimization is paused for `v0.2.0-alpha`; next week's cycle will capture a **4-scene** deterministic `GSCAP2` suite covering those heavy scenes before Pass 5+. See [ANDROID_PERF_PLAN.md](ANDROID_PERF_PLAN.md).

---

## 2. Completed & Verified Work

### A. Modular UI Architecture & Safe-Area Insets
- **Clean Module Split:** Separated cross-platform UI state management ([ps2_ui.cpp](runtime/src/ps2_ui.cpp), [ps2_ui.h](runtime/include/ps2_ui.h), [ps2_ui_internal.h](runtime/include/ps2_ui_internal.h)) from Android Mobile UI ([ps2_ui_mobile.cpp](runtime/src/ps2_ui_mobile.cpp), [ps2_ui_mobile.h](runtime/include/ps2_ui_mobile.h)).
- **Explicit UI State Machine & Event Consumption:** Implemented `GAME`, `SETUP`, `SETTINGS`, `TOUCH_EDITOR` states, strict `ps2_ui_event()` input consumption outside `GAME`, and ensured `MENU` / Android **Back** remain accessible.
- **Thread-Safe Safe-Area Insets:** [AC5Activity.java](android/app/src/main/java/com/ac5recomp/android/AC5Activity.java) forwards `WindowInsets` (`displayCutout` + `mandatorySystemGestures`, capped at `24dp` bottom) via JNI `nativeSetSafeInsets` into atomic storage in [ps2_android.c](runtime/src/ps2_android.c).
- **Theme Hot-Patch & Typography Scaling:** Added live `ui_theme.ini` parsing, `SimViewport`, and controls scaled with `ui_scale * font_scale` to avoid clipping up to `1.85x`.

### B. `responsive_v3` Touch Engine & WYSIWYG Configure Touch Layout
- **9-Cluster / 19-Control Layout ([ps2_touch.cpp](runtime/src/ps2_touch.cpp), [ps2_touch.h](runtime/include/ps2_touch.h)):** Uses edge-anchored isotropic thumb units (`u`) inside hardware safe insets.
- **Added `L3` & `R3` Buttons:** Added independent clusters `L3` (`PS2_TCLUSTER_L3 = 7`, `IDX_L3`, `PS2_ACT_L3`) and `R3` (`PS2_TCLUSTER_R3 = 8`, `IDX_R3`, `PS2_ACT_R3`), placed on the bottom-inner side of Left/Right sticks by default across all 4 presets.
- **WYSIWYG Editor & UX Fixes:**
  - Eliminated position jump between `game` and `touch_editor` by replacing `!g_editor_active` adaptive guards with drag-only guards (`!(g_editor_dragging && g_editor_selected == ...)`).
  - Fixed Touch Editor opacity slider (`Alpha 1%` bug -> `15.0f..95.0f`, `Alpha %.0f%%`).
  - Added drag, per-cluster scale, visibility, per-cluster/global reset, and `Mirror L/R` (`L3 <-> R3` supported); disabled `Spread` slider for single-button clusters.
  - Tuned all 4 presets (*Default Flight*, *Dogfight Pro*, *Claw / Tablet*, *Compact Thumbs*) to clear `DOWN+LSTICK` and `X+RSTICK` overlaps.

### C. Landscape-Only Orientation Lock
- Locked Android orientation to landscape via [AndroidManifest.xml](android/app/src/main/AndroidManifest.xml) (`sensorLandscape`) and `SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight")` in [ps2_video.c](runtime/src/ps2_video.c).
- Removed portrait-mode branches (`PS2_UI_BP_PORTRAIT`, `nav_top`, `narrow_w` / `portrait`) across [ps2_ui.h](runtime/include/ps2_ui.h), [ps2_ui_mobile.cpp](runtime/src/ps2_ui_mobile.cpp), [ps2_touch.cpp](runtime/src/ps2_touch.cpp), [ps2_android_agent.cpp](runtime/src/ps2_android_agent.cpp), and trimmed `audit-ui` in [ac5_adb.ps1](scripts/ac5_adb.ps1) to 4 landscape form factors.

### D. Mobile GPU Vulkan Compatibility (Mali-G615 & Portrait-Native Display)
- **Single-Source Alpha Fallback (`NO_DUAL_SRC_BLEND`):** Added preprocessor guards in [gs.frag](runtime/shaders/gs.frag) and [mesh.frag](runtime/shaders/mesh.frag), SPIR-V build rules (`gs_nodual.frag.spv`, `mesh_nodual.frag.spv`) in [CMakeLists.txt](CMakeLists.txt), and `dual_src_blend_ok` fallback logic in [ps2_video.c](runtime/src/ps2_video.c) (including `fba` adjustment in `pc.flags[0]`). GPUs with `dualSrcBlend=1` remain unchanged.
- **Non-Clip Mesh Vertex Shader Fallback (`NO_CLIP_DISTANCE`):** Added `#ifndef NO_CLIP_DISTANCE` guards in [mesh.vert](runtime/shaders/mesh.vert) and `mesh_noclip.vert.spv` in [CMakeLists.txt](CMakeLists.txt). [ps2_video.c](runtime/src/ps2_video.c) enables `f2.features.shaderClipDistance` only when supported and loads `mesh_noclip.vert.spv` otherwise.
- **Swapchain `preTransform` Fix:** On `#ifdef __ANDROID__`, `create_swapchain()` uses `VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR` sized from `SDL_GetWindowSizeInPixels` when `caps.currentTransform != IDENTITY`, and guards against `VK_SUBOPTIMAL_KHR` rebuild loops via `swap_identity_fallback`.
- **Pipeline Diagnostics:** Added `vk: features: dualSrcBlend=%d shaderClipDistance=%d wideLines=%d largePoints=%d` and `vk: pipe[...]` logging prior to `vkCreateGraphicsPipelines`.

### E. Autonomous ADB Bridge, Tooling & Agent Documentation
- **JNI Bridge ([ps2_android_agent.cpp](runtime/src/ps2_android_agent.cpp), [ps2_android_agent.h](runtime/include/ps2_android_agent.h)):** Synchronous mailbox (`<= 800 ms`) running inside `ps2_agent_tick()` on the render thread, supporting `status`, `ui dump`, `viewport`, `ui`/`menu`/`touch`, synthetic DualShock 2 `pad` commands, `rescan`, and `reload`.
- **PowerShell Tooling ([ac5_adb.ps1](scripts/ac5_adb.ps1), [live_patch.ps1](scripts/live_patch.ps1)):** Fixed `am broadcast --es cmd '...'` single-quoting for Android `mksh` and automated 4-aspect × 3-mode `audit-ui`.
- **Repository Rules & Skills:** Created and maintained [AGENTS.md](AGENTS.md), [.agents/skills/ac5-android-adb-workflow/SKILL.md](.agents/skills/ac5-android-adb-workflow/SKILL.md), and updated [.gitignore](.gitignore).

### F. Clean-Room Runtime Architecture, On-Device ISO Boot & Native ARM64 JIT
- **Zero-Asset Package & SAF ISO Boot ([ps2_cleanroom.c](runtime/src/ps2_cleanroom.c), [AC5Activity.java](android/app/src/main/java/com/ac5recomp/android/AC5Activity.java)):** Enabled `-DPS2_CLEANROOM=ON` as the Android default (`~6 MB` APK with zero bundled `ps2_image.bin` or `generated/` guest code). Added an Android Storage Access Framework (`ACTION_OPEN_DOCUMENT`) **Import ISO** picker with persisted FD permissions, progress overlay, ISO9660 `SLUS_208.51` extraction, SHA-256 verification, internal image caching (`ac5_image_cache.bin`), and HLE override/hook tables (`73` overrides, `9` hooks).
- **R5900 Oracle Interpreter ([ps2_r5900_interp.c](runtime/src/ps2_r5900_interp.c)):** Implemented full EE R5900 interpreter (`ALU`, `MMI`, `COP0`, `COP1` FPU, `COP2` VU0) as both execution fallback and byte-for-byte differential oracle.
- **Native ARM64 Block-Chained JIT & Persistent Cache ([ps2_arm64_jit.c](runtime/src/ps2_arm64_jit.c), [ps2_arm64_emit.h](runtime/include/ps2_arm64_emit.h)):** Added a `48 MiB` W^X (`mmap(RW)` -> `__builtin___clear_cache` -> `mprotect(RX)`) dynamic translator with `dispatch_loop`, RDRAM `< 0x02000000` fast-path loads/stores, exact delay-slot & branch-likely codegen, `COP1` Inf/NaN-safe scalar FP, PIC C helper trampolines, differential Oracle self-test (`PASSED` in `1 ms` on both devices), and relocatable disk cache (`ac5_arm64_cache.bin`, loading `7,683` blocks in `7 ms` on relaunch).
- **Fixed Deferred `render_native` Initialization ([ps2_main.c](runtime/src/ps2_main.c)):** Deferred `rn_init()`, `rn_dump_init()`, `rn_vp_init()`, `rn_intent_init()`, and `rn_fixes_init()` in clean-room mode from `main()` into `android_guest_main()` after `ps2_ram` is populated and `ps2_kernel_attach_main_thread()` has run, enabling native VU1 rendering (`rn: native VU1 programs on (native)` with `0` tap/fix warnings).
- **Stage 1 Live Hardware Verification:** Guest clock now locks to **100.0% real-time (`59.9 fields/s`, `0` dropped, `wait_field_ms = 0`, `wait_ring_ms = 0`, `vu_runs = 0`)** on both **Xiaomi Pad 7** and **Xiaomi 14T**, confirming EE CPU slow-motion is eliminated; remaining frame-time drops (`~52–53 fps` on Adreno 732, `~29–34 fps` on Mali-G615 at `2x` scale) isolate cleanly to Vulkan GPU cost (`17.0` framebuffer self-reads/frame, `3,527–3,744` draws/frame, and `1.19 GB` Mali texture RSS).

### G. Android Launcher Integration, Android TV & CI Workflow (`822d74d`)
- **RecompLauncher Android Save-Sync ([RecompSaveDoor.java](android/app/src/main/java/com/recomplauncher/savedoor/RecompSaveDoor.java), [AndroidManifest.xml](android/app/src/main/AndroidManifest.xml)):** Added `ContentProvider` (`{applicationId}.recompsaves`) exposing `{external}/saves` exclusively to `com.recomplauncher.app`, plus `RECOMPLAUNCHER=1` launch intent handling in [AC5Activity.java](android/app/src/main/java/com/ac5recomp/android/AC5Activity.java). All desktop RecompLauncher paths/manifests (`recomplauncher.json`, AppImage/Linux paths) were stripped out (`822d74d`).
- **Android TV & CI Release Pipeline:** Added `LEANBACK_LAUNCHER` intent filter and [tv_banner.xml](android/app/src/main/res/drawable/tv_banner.xml), configurable release keystore signing and `ps2VersionCode`/`ps2VersionName` properties in [build.gradle.kts](android/app/build.gradle.kts), and [.github/workflows/android-release.yml](.github/workflows/android-release.yml).

### H. Deterministic `GSCAP2` Replay Bench, Per-Pass GPU Profiler & Vulkan Optimization Passes 1–4 (`e964741`, `ea56e29`, `d1272cb`)
- **Retired Legacy UI-Audit Commands (`e964741`):** Removed `ui-dump`, `audit-ui`, `tap-control`, and `scripts/live_patch.ps1` to focus strictly on rendering performance and deterministic telemetry.
- **Deterministic `GSCAP2` Capture/Replay Bench (`e964741`, `d1272cb`):** Added [ps2_android_replay.c](runtime/src/ps2_android_replay.c), `ps2_android_replay.h`, `cap` `AGENT_CMD` handlers, and `capture` / `replay-bench -ProfilePasses` in [ac5_adb.ps1](scripts/ac5_adb.ps1). Replays `bench_stage1.gscap` (`180` fields, `46.93 MB` stream) with exact fidelity checking (`0` mismatch fields across all runs) and hardware per-pass GPU timestamp profiling (`PS2_REPLAY_PROFILE_PASSES=1`).
- **Vulkan Passes 1+2 C-Only (`e964741`):** Mesh pre-bias + draw coalescing, paired barrier batching, `snap_alpha_valid`, tight dirty bbox for `<=24` verts, skip unused `zrt` splits, `last_pipe_key` + `bound_raw_sc` + once-per-CB `vkCmdSetLineWidth`, and Android texture soft-cap `1,536 / 96 MB`.
- **Vulkan Pass 3 (`ea56e29`):** Added `rp_hint_t`, `quad_covers_rect()`, `rp_compute_hint()`, `begin_rendering_ex()` (tight `renderArea`, `VK_ATTACHMENT_STORE_OP_NONE` on depth-readonly passes, safe `LOAD_OP_DONT_CARE`), `color_sampled_mask`/`depth_sampled_mask` targeted barriers, hoisted frame-constant `gs_push`, and 4-byte delta push constants.
- **Vulkan Pass 4 (`d1272cb`):**
  - **Adreno 732 (`dualSrcBlend=1`):** `AF3_1PASS` in [gs.frag](runtime/shaders/gs.frag) & [ps2_video.c](runtime/src/ps2_video.c) merges `afail=3 (RGB_ONLY)` split pairs into 1 `NO_DISCARD` (`gs_fs_opaque`) draw using `SRC1_COLOR` for RGB and `ONE / ONE_MINUS_SRC1_ALPHA` for alpha. Span `#052` dropped `10.662 ms -> 3.941 ms` (`-63.0%`).
  - **Mali-G615 MC6 (`dualSrcBlend=0`):** `af3_defer` emits the coalesced RGB-only `NO_DISCARD` pass and defers alpha-only writes into `af3_a_draws[4096]` / `af3_a_verts[65536]`, flushed before `present`/non-deferred draws. Span `#052` dropped `10.580 ms -> 9.528 ms` (`-9.9%`).
- **`mediump` Regression Lesson:** Adding `mediump` qualifiers to fragment shaders regressed Adreno 732 by `+30.6%` (`+5.55 ms`); all 4 shaders were reverted to `50cfb50` prior to Pass 4.

---

## 3. Hardware Verification Results (Xiaomi 14T)

- **Device:** Xiaomi 14T (`2406APNFAG` / `degas_global`, Android 16, Dimensity 8300-Ultra, **ARM Mali-G615 MC6**, `1220x2712 @ 520dpi`).
- **ISO Verified:** `/sdcard/Android/data/com.ac5recomp.android/files/ac5.iso` (`4,440,719,360` bytes exact match), `waiting_for_disc=false`.
- **Live Telemetry (`PID 17521`):**
  - `ok=true`, `ui_mode="game"`, `vblank_fields=2403`, `host_fps=81.8`.
  - `viewport=2712x1220` (`904x407dp`, `safe_l=138`, `safe_b=78`, `compact_landscape`).
  - `vk: features: dualSrcBlend=0 shaderClipDistance=0 wideLines=0 largePoints=1`.
  - `vk: swapchain 2712x1220 preTransform=0x1 (surface current=0x2)`.
  - Logcat confirmed `mesh_noclip.vert.spv` loaded cleanly.
- **Automated UI Audit & Visual QA:**
  - `.\scripts\ac5_adb.ps1 audit-ui`: **`12/12 PASS`** (`native`, `phone_20_9`, `phone_16_9`, `foldable_4_3` × `game`/`settings`/`touch_editor`; `overlap_count=0`, `out_of_bounds_count=0`).
  - All 4 touch presets via `ui-dump`: `Default Flight`, `Dogfight Pro`, `Claw / Tablet`, `Compact Thumbs` all reported `cl=9, ct=19, hasL3=L3, hasR3=R3, valid=True, ov=0, oob=0`.
  - Visual screenshot checks confirmed upright landscape rendering, clean settings modal, `Alpha 55%` readability, and symmetrical `L3`/`R3` placement near analog sticks.

---

## 4. Root-Cause & Fix Summary Table

| Symptom / Error | Root Cause | Fix |
| :--- | :--- | :--- |
| `error: unknown host service` / `offline` Wireless ADB | Third-party `adb.exe` (Iriun Webcam) hijacking TCP port `5037` without Android 11+ Wireless Debugging support | Run Android SDK `adb.exe` on port `5038` via `$env:ANDROID_ADB_SERVER_PORT = "5038"` (`adb.exe -P 5038 nodaemon server`) |
| Immediate exit at startup on Xiaomi 14T | Mali-G615 reports `dualSrcBlend=0` while GS/mesh shaders required dual-source blending | Added `-DNO_DUAL_SRC_BLEND` shaders (`*_nodual.frag.spv`) & `SRC_ALPHA` fallback in [ps2_video.c](runtime/src/ps2_video.c) |
| Setup screen rotated 90° and squished | Portrait-native panel reported `ROTATE_90_BIT_KHR` (`0x2`) in landscape | Selected `VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR` on Android + `swap_identity_fallback` guard for `VK_SUBOPTIMAL_KHR` |
| Multi-word `AGENT_CMD` returned `unknown_command` | Unquoted `--es cmd` split on spaces by Android `mksh` | Wrapped `--es cmd '$escaped'` in single quotes in [ac5_adb.ps1](scripts/ac5_adb.ps1) and [live_patch.ps1](scripts/live_patch.ps1) |
| Deterministic `SIGSEGV` entering Cutscene 1 / Mission 1 | Tombstone resolved to `get_pipeline_ex` -> `libGLES_mali.so (cmpbe_v2_compile_multiple_shaders)`: `mesh.vert` used `gl_ClipDistance[1]` with `shaderClipDistance=0` | Enabled `f2.features.shaderClipDistance` only when supported; loaded `mesh_noclip.vert.spv` (`-DNO_CLIP_DISTANCE`) when unsupported |
| `DOWN+LSTICK` overlap in `touch_editor`, `X+RSTICK` in presets, `Alpha 1%` bug | `!g_editor_active` disabled adaptive clamps; `0..1` formatted with `%.0f%%`; tight preset offsets | Replaced with drag-only guard, scaled opacity slider `15..95`, and adjusted preset offsets |
| Adreno 732 `+30.6%` (`+5.55 ms`) GPU regression during shader experiment | Adding `mediump` / precision qualifiers hurt Adreno shader scheduling/math | Reverted all 4 GLSL shaders to `50cfb50` before Pass 4 (`d1272cb`) |
| Transient `vulkan_init_failed` during parallel ADB `replay-bench` launches | Two devices raced ADB startup while launching replay simultaneously | Run `replay-bench` sequentially per device after `adb start-server` |

---

## 5. Active Checklist (Performance Focus & Pending Hardware Verification)

- Follow the phased optimization roadmap in [ANDROID_PERF_PLAN.md](ANDROID_PERF_PLAN.md):
  1. **Phase 0 (Done):** Standardized all repository docs and guidelines to English-only.
  2. **Phase 1 (Done):** Added ARM64 `cntvct_el0` timing, runtime-toggleable telemetry, `AGENT_CMD perf`, `ac5_adb.ps1 bench`, deployed to both **Xiaomi 14T (Mali-G615)** & **Xiaomi Pad 7 (Adreno 732)** (`12/12 PASS` Pad 7 `audit-ui` + `touch reset`), and recorded Phase 1 hardware baselines in [ANDROID_PERF_PLAN.md](ANDROID_PERF_PLAN.md).
  3. **Phase 2 (Done):** Memory & I/O overhaul completed (`FRAMES_IN_FLIGHT=2`, mobile Vulkan/display-list arenas, `16 MB` `gfxq` ring, `16 MB` `TEXMEM_BLOCK`, lazy `rgba_alt` + post-upload native texture release, `24 MB` `uprecs` cap + lost reclamation, `R16G16B16A16_SFLOAT` colclip, Android background trimming + `pipe_cache_save(1)`, `pread` 2 MB VFS cache + zero-bounce guest RAM reads, 128 KB streaming `ps2_nustream`, `noCompress` `ps2_image.bin`, and removal of hot-loop FUSE/capture polling). Startup/menu RSS dropped from `933.6 -> 388.7 MB` on Xiaomi 14T (`-58%`) and `526.8 -> 278.8–318.5 MB` on Xiaomi Pad 7; `12/12 PASS` UI audit + background/resume verified on hardware.
  4. **Phase 3 (Done — Passes 1–4 Complete, Paused for 4-Scene Suite):** Completed LRU texture recycling (`1,536 / 96 MB` Android soft-cap), `-DNO_DISCARD` Early-Z variants, `rn_vis.frag` `64 -> 16`, `sampler_mip` AF fix, ImGui `pipe_cache`, deterministic `GSCAP2` replay benchmark + per-pass GPU profiler (`e964741`), TBDR render-pass hints / targeted barriers / delta push constants (`ea56e29`), and `AF3_1PASS` dual-src coalescing + Mali `af3_defer` (`d1272cb`). All runs verified `exact_match=True` (`0` mismatch fields).
  5. **Phase 4 (Next Week — 4-Scene Multi-Altitude Suite & Pass 5+):** Capture 4 distinct heavy Stage 1 scenes covering live `< 20 FPS` drops across high/low altitudes and locations, run `replay-bench -ProfilePasses` on both devices, then resume Pass 5+ targeting Mali Span `#052` 2nd-pass elimination and Adreno `host_record_ms` (`7.125 ms`) + Span `#010` (`1,242` `mesh_mat` draws), followed by ARM64 CPU/NEON optimizations.
  6. **Phase 5:** Mid-range preset calibration and sustained Android thermal validation.
