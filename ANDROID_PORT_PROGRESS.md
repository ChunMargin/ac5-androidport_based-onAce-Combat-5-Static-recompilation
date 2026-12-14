# Ace Combat 5 Android Port — Progress & Handoff Log

Engineering progress log, hardware verification results, root-cause bug fixes, and active checklists for the **Ace Combat 5: The Unsung War** (`SLUS-20851` NTSC-U) Android (`arm64-v8a`) unofficial port, based on [sal063/Ace-Combat-5-Static-recompilation](https://github.com/sal063/Ace-Combat-5-Static-recompilation).

---

## 1. Current Status Summary

- **Target & Stack:** Android `arm64-v8a` (`compileSdk 35`, `minSdk 29`), **Vulkan 1.3 + SDL3 + Dear ImGui**.
- **Git Branch:** `android-port` (copyrighted/local build artifacts remain ignored via `.gitignore`).
- **Latest Release APK:** `android/app/build/outputs/apk/release/app-release.apk` (`112,127,727` bytes, `BUILD SUCCESSFUL in 29s`, `0` errors, only 2 pre-existing `-Wsign-compare` warnings in `ps2_video.c`).
- **Device Status:**
  - **Xiaomi 14T (`2406APNFAG`, ARM Mali-G615 MC6):** Phase 3 Release APK + ISO deployed and verified live across both Main Menu (`PID 753`, `audit-ui` `12/12 PASS`, `60.08 fps`, GPU `4.28 ms` at `2x`, `412.9 MB` RSS) and Stage 1 Mission 1 (`59.87 fps`, `record=2.92 ms` `-17%`, `gfxq=12.03 ms/f`, `tex_count=7,256` below `8,192` cap, `0` dropped fields).
  - **Xiaomi Pad 7 (`2410CRP4CG`, Snapdragon 7+ Gen 3 / Adreno 732):** Phase 3 Release APK + ISO deployed and verified live across both Main Menu (`PID 21384`, `audit-ui` `12/12 PASS`, `60.07 fps`, `0/620` frames > 16.68ms, `268.8 MB` RSS) and Stage 1 Mission 1 (`60.02 fps`, `445.5 MB` RSS `-34.5 MB`, `tex_count=4,942` `-39.7%` vs `8,192` exhaustion, `gfxq=12.04 ms/f` `-20%` with `0.00 ms` `wait_field`).
- **Current Focus Shift:** UI/touch layout work is stabilized; engineering focus has shifted to **CPU performance, ARM64 NEON/compiler optimization, RAM/VRAM footprint reduction, I/O streaming, and Vulkan 3D TBDR graphics optimization** targeting mid-range Android devices (tracked in [ANDROID_PERF_PLAN.md](ANDROID_PERF_PLAN.md)).

---

## 2. Completed & Verified Work

### A. Modular UI Architecture & Safe-Area Insets
- **Clean Module Split:** Separated cross-platform UI state management ([ps2_ui.cpp](runtime/src/ps2_ui.cpp), [ps2_ui.h](runtime/include/ps2_ui.h), [ps2_ui_internal.h](runtime/include/ps2_ui_internal.h)) from Android Mobile UI ([ps2_ui_mobile.cpp](runtime/src/ps2_ui_mobile.cpp), [ps2_ui_mobile.h](runtime/include/ps2_ui_mobile.h)).
- **Explicit UI State Machine & Event Consumption:** Implemented `GAME`, `SETUP`, `SETTINGS`, `TOUCH_EDITOR` states, strict `ps2_ui_event()` input consumption outside `GAME`, preserved Desktop 7-tab menu under `#ifndef __ANDROID__`, and ensured `MENU` / Android **Back** remain accessible.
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
  6. **Phase 5:** Mid-range preset calibration, sustained thermal validation, and Desktop parity checks.
