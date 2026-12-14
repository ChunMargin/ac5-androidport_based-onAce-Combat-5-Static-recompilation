# Ace Combat 5 Android Port — Progress & Handoff Log

Engineering progress log, hardware verification results, root-cause bug fixes, and active checklists for the **Ace Combat 5: The Unsung War** (`SLUS-20851` NTSC-U) Android (`arm64-v8a`) unofficial port, based on [sal063/Ace-Combat-5-Static-recompilation](https://github.com/sal063/Ace-Combat-5-Static-recompilation).

---

## 1. Current Status Summary

- **Target & Scope:** **Android-only (`arm64-v8a`)** (`compileSdk 35`, `minSdk 29`), **Vulkan 1.3 + SDL3 + Dear ImGui**. There is no Desktop target or parity plan in this repository (Desktop users should use upstream [sal063/Ace-Combat-5-Static-recompilation](https://github.com/sal063/Ace-Combat-5-Static-recompilation)).
- **Git Branch & Release:** `main` (tagged `v0.1.0-alpha` prerelease; copyrighted/local build artifacts remain ignored via `.gitignore`).
- **Latest Release APK (`-DPS2_CLEANROOM=ON` default):** `android/app/build/outputs/apk/release/app-release.apk` (`6,020,581` bytes, `0` bundled `ps2_image.bin` entries / `0` `func_00100*` static guest symbols, SHA-256 `762EDEF71F6A543EF9317DED902D021D850F34B5505524BD3F40D9D2BEB936B4`, `BUILD SUCCESSFUL in 11s`).
- **Launcher & CI Additions (`main`):** Added Android-only RecompLauncher verified save-sync ([RecompSaveDoor.java](android/app/src/main/java/com/recomplauncher/savedoor/RecompSaveDoor.java)), Android TV `LEANBACK_LAUNCHER` banner ([tv_banner.xml](android/app/src/main/res/drawable/tv_banner.xml)), configurable release signing/versioning in [build.gradle.kts](android/app/build.gradle.kts), and [.github/workflows/android-release.yml](.github/workflows/android-release.yml).
- **Device Status (Milestone 2 — Native ARM64 JIT + Native VU1):**
  - **Xiaomi Pad 7 (`2410CRP4CG`, Snapdragon 7+ Gen 3 / Adreno 732):** Verified both Welcome Screen / SAF picker (`ui_mode="setup"`, `waiting_for_disc=true`, `DocumentsUI` `PickActivity` launched cleanly) and live Stage 1 Mission 1 (`PID 8716`, `jit.active=true`, `25,554` blocks / `7,318 KiB`, `cache_hit=true`, **`59.88 fields/s` / 100.0% real-time EE clock, `0` dropped fields**; Vulkan `2x` display `52.23`–`53.15 fps`, GPU `17.08`–`18.75 ms`, `404.5`–`450.2 MB` RSS, `3,527` draws/frame, `17.0` self-reads/frame).
  - **Xiaomi 14T (`2406APNFAG`, Dimensity 8300-Ultra / ARM Mali-G615 MC6):** Verified live Stage 1 Mission 1 (`PID 19556`, `jit.active=true`, `25,470` blocks / `7,345 KiB`, **`59.87 fields/s` / 100.0% real-time EE clock, `0` dropped fields**; Vulkan `2x` display `29.39`–`33.93 fps` GPU-bound at `27.46`–`32.99 ms`, `1,171`–`1,186 MB` RSS across `7,320` tex slots, `3,198`–`3,744` draws/frame, `17.0` self-reads/frame).
- **Current Focus:** EE CPU emulation slowdown is resolved (`100.0%` real-time guest clock via ARM64 JIT + native `rn_vp` VU1). The remaining Stage 1 frame-rate bottleneck at `2x` resolution is purely Vulkan GPU cost (`17 selfreads/frame` render-pass splits, `3,500+ draws/frame`, and Mali texture cache RSS), tracked next alongside [ANDROID_PERF_PLAN.md](ANDROID_PERF_PLAN.md).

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

---

## 5. Active Checklist (Performance Focus & Pending Hardware Verification)

- Follow the phased optimization roadmap in [ANDROID_PERF_PLAN.md](ANDROID_PERF_PLAN.md):
  1. **Phase 0 (Done):** Standardized all repository docs and guidelines to English-only.
  2. **Phase 1 (Done):** Added ARM64 `cntvct_el0` timing, runtime-toggleable telemetry, `AGENT_CMD perf`, `ac5_adb.ps1 bench`, deployed to both **Xiaomi 14T (Mali-G615)** & **Xiaomi Pad 7 (Adreno 732)** (`12/12 PASS` Pad 7 `audit-ui` + `touch reset`), and recorded Phase 1 hardware baselines in [ANDROID_PERF_PLAN.md](ANDROID_PERF_PLAN.md).
  3. **Phase 2 (Done):** Memory & I/O overhaul completed (`FRAMES_IN_FLIGHT=2`, mobile Vulkan/display-list arenas, `16 MB` `gfxq` ring, `16 MB` `TEXMEM_BLOCK`, lazy `rgba_alt` + post-upload native texture release, `24 MB` `uprecs` cap + lost reclamation, `R16G16B16A16_SFLOAT` colclip, Android background trimming + `pipe_cache_save(1)`, `pread` 2 MB VFS cache + zero-bounce guest RAM reads, 128 KB streaming `ps2_nustream`, `noCompress` `ps2_image.bin`, and removal of hot-loop FUSE/capture polling). Startup/menu RSS dropped from `933.6 -> 388.7 MB` on Xiaomi 14T (`-58%`) and `526.8 -> 278.8–318.5 MB` on Xiaomi Pad 7; `12/12 PASS` UI audit + background/resume verified on hardware.
  4. **Phase 3 (Done):** Added thread-safe LRU texture recycling in [ps2_video.c](runtime/src/ps2_video.c) (soft-cap exact `(w,h,levels)` reuse + hard-cap deferred-destruction fallback via `trash_img` ring), compiled `-DNO_DISCARD` Early-Z/LRZ/FPK shader variants ([gs.frag](runtime/shaders/gs.frag), [mesh.frag](runtime/shaders/mesh.frag), [CMakeLists.txt](CMakeLists.txt)), removed the 416-byte struct copy in [mesh.vert](runtime/shaders/mesh.vert), reduced [rn_vis.frag](runtime/shaders/rn_vis.frag) sample grid `64 -> 16`, fixed the hidden 16x AF bug in `sampler_mip`, wired ImGui `pipe_cache` ([ps2_ui.h](runtime/include/ps2_ui.h), [ps2_ui.cpp](runtime/src/ps2_ui.cpp)), capped Android `ov_prepare()` scale with `TRANSIENT_ATTACHMENT_BIT` depth + state deduplication, fixed TBDR barrier / render-pass / `d->date` invalidation order / `colclip_resolve` `DONT_CARE`, and guarded Android background `stall_drops`. Verified `12/12 PASS` UI audit, Main Menu (`60.07–60.08 fps`, `0` frames > 16.68ms), and Stage 1 Mission 1 on both Xiaomi 14T & Xiaomi Pad 7 (eliminated `8,192` texture slot exhaustion: `4,942` slots on Pad 7 and `7,256` on 14T, `-20%` `gfxq` time on Pad 7, `-17%` Vulkan host record time on 14T).
  5. **Phase 4 (Next):** ARM64 CPU optimizations (compiler flags `-O3`/`-fvisibility=hidden`/`-moutline-atomics`, `ps2_gs.c` LRU `TEXCACHE` & `trx` speedup, NEON VU/VU0, fast integer/NEON IPU IDCT, direct RAM fast-path, lock/audio fixes, Android ADPF).
  6. **Phase 5:** Mid-range preset calibration and sustained Android thermal validation.
