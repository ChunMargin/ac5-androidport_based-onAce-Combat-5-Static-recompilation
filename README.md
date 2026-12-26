# AeroEE — Clean-Room Android (`arm64-v8a`) PS2 Runtime

Experimental clean-room **Android-only (`arm64-v8a`)** Emotion Engine ARM64 JIT + **Vulkan 1.3 + SDL3 + Dear ImGui** HLE runtime, supporting user-supplied USA NTSC-U (`SLUS-20851`) PlayStation 2 disc images (ISO or CHD).

> **Repositories:** GitHub [github.com/ChunMargin/aeroee-android](https://github.com/ChunMargin/aeroee-android) · Codeberg mirror [codeberg.org/ChunMargin/aeroee-android](https://codeberg.org/ChunMargin/aeroee-android). Download APKs from [GitHub Releases](https://github.com/ChunMargin/aeroee-android/releases) or [Codeberg Releases](https://codeberg.org/ChunMargin/aeroee-android/releases).

> **Status — Active Development (`v0.3.1`):** This runtime is under active development. `v0.3.1` completes the full rebrand to **AeroEE** with a new original vector launcher icon, standalone Android package ID (`com.aeroee.android`, `AeroActivity`), updated repository slug (`ChunMargin/aeroee-android`), Codeberg mirror, and repository hygiene cleanup (removing unused legacy metadata and tooling directories). If upgrading from an older `com.ac5recomp.android` build, export your saves as `.psu` first before installing the new standalone package. **Vulkan Passes 1–5B** brought all 4 heavy Stage 1 and Hangar `2x` benchmark scenes under **`16.67 ms` GPU (`> 62 GPU FPS`)** on both Xiaomi 14T (Mali-G615 MC6) and Xiaomi Pad 7 (Adreno 732), **Pass 5C** (`9f45b48`) added ARM64 NEON VU SIMD, native VU1 Hangar `3A6610` (`0` VU1 fallback), and fixed Adreno 732 screen-recording `VK_ERROR_DEVICE_LOST` freezes, **Pass 5D** (`480d71d`) added `GS TRX` and `VIF UNPACK` bulk fast-paths so live Hangar holds **60 FPS** on both devices, **Passes 6A–6F.1 + Pass 6D** (`3ef89ab`..`7537c37`, `AC5_JIT_VERSION = 13u`) lowered ARM64 JIT/EE/`gfxq` overhead (`fp_helper_calls -98.2%`, `cop2_calls -67.8%`, O(1) texture recycling), **Vulkan Pass 5E** (`9a6f7ac`, `AC5PIPE3`) added Mali `AF3_ROAA_1PASS` + lean `GS_FAST_LINEAR` shaders (`Span #048 -53.5%`, live Mission Stage 5 on Xiaomi 14T `35.76 -> 46.10 FPS`, `gpu_ms 26.922 -> 20.161 ms`), `8e4d874` moved gyroscope head-tracking controls into a dedicated **Gyro** settings tab, and `b3897ff` (`AC5_JIT_VERSION = 14u`) fixed post-mission replay heading snaps with surgical clean-room quaternion SLERP/`acosf` domain clamps.

> **Android-Only Scope:** This repository is strictly focused on **Android (`arm64-v8a`)**. There is **no Desktop support** (Windows, Linux, macOS, or AppImage) and no plan to implement or maintain Desktop features.

> **Upstream Attribution:** Derived from the Apache-2.0 PS2 runtime architecture originally created by **sal063** and upstream contributors (see [NOTICE](NOTICE)). Credit for the original native renderer architecture (`runtime/src/rn/`) and HLE PS2 kernel/IOP/GS/SPU2 runtime goes to **sal063** and upstream contributors.

> **Legal Notice:** There is no copyrighted game code, disc asset, artwork, or symbol dump in this repository (`SLUS_208.51`, `ac5.iso`, `ac5.chd`, `ps2_image.bin`, and `generated/` are never included or committed). You must supply your own personal USA NTSC-U (`SLUS-20851`) disc image (ISO or CHD), which is processed strictly locally on your Android device.

The default Android build (`-DPS2_CLEANROOM=ON`) ships a lightweight `~6 MB` APK with zero bundled game binaries or copyrighted disc assets: at first launch, users select their own USA NTSC-U (`SLUS-20851`) ISO or CHD through the in-app **Import ISO / CHD** (Android SAF) flow or ADB, and the Android runtime validates the executable on-device and executes it via a native **ARM64 block-chained JIT** (`ps2_arm64_jit.c`) with persistent relocatable disk caching (`ac5_arm64_cache.bin`). The runtime handles GS (Vulkan 1.3), VU vector units / native VU1 (`rn_vp`), SPU2 + NuStream audio, MPEG2 IPU video, IOP modules, virtual memory cards, and touch/gamepad controllers.

---

## Documentation Index

| Document | Purpose |
| :--- | :--- |
| [ARCHITECTURE.md](docs/ARCHITECTURE.md) | Canonical architecture reference (threading model, clean-room JIT/hook registry, native VU1 programs, Vulkan shader/GPU matrix, cache schemas, task routing, and footguns). |
| [ANDROID_PORT.md](docs/ANDROID_PORT.md) | Full Android build, ADB installation, controls, mobile Vulkan compatibility, and troubleshooting guide. |
| [ANDROID_PERF_PLAN.md](docs/ANDROID_PERF_PLAN.md) | 6-phase mid-range mobile optimization roadmap and hardware A/B benchmark log (Mali-G615 & Adreno 732). |
| [ANDROID_PORT_PROGRESS.md](docs/ANDROID_PORT_PROGRESS.md) | Engineering changelog, device verification telemetry, root-cause fixes, and checklist. |
| [ANDROID_HANGAR_ASPECT_PLAN.md](docs/ANDROID_HANGAR_ASPECT_PLAN.md) | Archived investigation and revival plan for fullscreen Hangar dynamic aspect ratio (Option 2). |

---

## Technical Highlights (`arm64-v8a`)

- **Clean-Room Zero-Asset Android Package & ARM64 JIT (`-DPS2_CLEANROOM=ON` Default):** Default Android builds produce an `~6 MB` APK with zero bundled PS2 binaries (`ps2_image.bin` absent), validate `SLUS_208.51` directly from the user's ISO/CHD on-device, run a native **ARM64 block-chained JIT** backed by an R5900 differential oracle interpreter (`ps2_r5900_interp.c`) and persistent cache (`ac5_arm64_cache.bin`), and arm native VU1 programs (`rn_vp`).
- **Post-Mission Replay Heading-Snap Fix (Clean-Room SLERP/`acosf` Clamp):** Fixes intermittent replay heading snaps via 3 surgical clean-room entry hooks (`0x00310450`, `0x0032A808`, `0x00372570`, `AC5_JIT_VERSION = 14u`) in [ps2_cleanroom.c](runtime/src/ps2_cleanroom.c). Clamps IEEE-754 RN +1 ULP dot-product overshoots (`> 1.0f`) before `1.0f - dot*dot` (plus an epsilon-domain `acosf` safety net) without altering global `FPCR`/JIT rounding.
- **In-App ISO / CHD Picker (SAF) & Mobile-First Responsive UI:** Welcome Screen supports Android Storage Access Framework (**Import ISO / CHD**) plus automatic disc scanning (`ac5.iso` / `ac5.chd`), native **CHD (`v1–v5`, `createdvd` & legacy `createcd`)** streaming via `rtissera/libchdr` (`ps2_chd.c`, 4 MB LRU hunk cache, 1 MB compressed read-ahead), landscape-only layouts (`COMPACT_LANDSCAPE` phones & `TABLET`), hardware cutout/gesture `WindowInsets` awareness, external gamepad auto-hide/resume, and an edge-anchored 12-cluster / 18-control touch engine with 4 presets and a live WYSIWYG **Configure Touch Layout** editor.
- **In-App PS2 Save Importer, Auto-Backup & `.psu` Exporter:** Pure C23 `.ps2`/`.mcd`/`.bin` (plain & ECC) and EMS `.psu` parser/exporter ([ps2_mc_import.c](runtime/src/ps2_mc_import.c)) wired to Android SAF pickers/exporters ([AeroActivity.java](android/app/src/main/java/com/aeroee/android/AeroActivity.java)) under **Settings -> Quick -> SAVES & MEMORY CARD**. Decodes Shift-JIS `icon.sys` titles for preview, auto-detects `BASLUS-20851*` saves with region mismatch and overwrite warnings, and performs mutex-guarded live Slot 1 injection with automatic timestamped backups and atomic `.ps2mc` commits.
- **Experimental Direct Touch Menus, Clean Overlay & Native 360° Touch Camera Look:** Clean-room experimental direct touch selection (`ps2_menu_touch.c`, `PAD`/`TOUCH` toggle), MENU-only overlay with tap-to-skip for FMVs, configurable idle auto-hide (`0–30 s`), native 360° flight camera look hook (`ps2_cam_touch.c`, `0x00126168`), **`Dual Control Mode [Experimental]`** for gamepad + touch look coexistence, and native 4-mode Square (`□`) map zoom cycling (`0x00146568`).
- **60 Hz Android Gyroscope Head-Tracking:** Lazy SDL3 sensor integration (`ps2_gyro.c`, `SDL_INIT_SENSOR`, zero battery usage when `Off` or backgrounded) with `0/90/180/270°` display rotation remapping, gravity-projected **World-Space Yaw**, per-view flight filtering, and automatic yielding to Target-Look and physical Right-Stick input.
- **Mobile GPU Vulkan 1.3 Compatibility & Optimization Passes 1–5E:**
  - `NO_DUAL_SRC_BLEND`, `NO_CLIP_DISTANCE`, and Android portrait-native swapchain `preTransform` identity handling.
  - Tile-local `DATE` subpass reads (`date_snaps = 0`), Mali `AF3_ROAA_1PASS` + lean `GS_FAST_LINEAR` shaders (`26` SPIR-V variants), hardware bilinear fast-path, draw de-interleaving/coalescing, ARM64 NEON VU1 SIMD, native VU1 Hangar `3A6610`, `GS TRX` / `VIF UNPACK` bulk fast-paths, and O(1) `(w,h,levels)` texture recycling.
  - Verified on Xiaomi 14T (Mali-G615 MC6) and Xiaomi Pad 7 (Adreno 732) using deterministic `GSCAP2` replay benchmarks (`ps2_android_replay.c`, `-ProfilePasses`).
- **Experimental Dynamic Aspect Ratio & Safe-Area HUD Positioner:** Keeps menus, FMV, briefings, debriefings, and Hangar in strict **`4:3`**, expands active missions to full device aspect ratio with 15 repositionable safe-area HUD widgets (`hud_layout.ini`), and includes experimental custom flight FOV (`85%–135%`) & dynamic afterburner/airbrake FOV kick (`ps2_aspect.c`).
- **Native Clean-Room Sun Occlusion & Visibility Sampling:** Resolves sun bleed-through natively with subpixel-accurate GPU depth + cloud-alpha visibility sampling (`rn_vis.frag`, `rn_sun.frag`) and tight-rect `rn_vis_box_img` copies.
- **Android Launcher & CI Release Support:** Includes Android-only RecompLauncher verified save-sync ([RecompSaveDoor.java](android/app/src/main/java/com/recomplauncher/savedoor/RecompSaveDoor.java) serving `{external}/saves`), Android TV `LEANBACK_LAUNCHER` banner ([tv_banner.xml](android/app/src/main/res/drawable/tv_banner.xml)), configurable release signing/versioning in [build.gradle.kts](android/app/build.gradle.kts), and automated APK release builds via [.github/workflows/android-release.yml](.github/workflows/android-release.yml).

---

## Android Quick Start

For full step-by-step instructions, see **[ANDROID_PORT.md](docs/ANDROID_PORT.md)**.

### 1. Prerequisites
- **Android SDK** (`compileSdk 35`, `minSdk 29`), **Android NDK r27+** (`27.3.13750724`), **CMake >= 3.22.1**, **Ninja**, **JDK 17 or 21**.
- Your personal USA NTSC-U (`SLUS-20851`) PS2 disc image (ISO or CHD).
- **SDL3** source checkout in `third_party/SDL3` (not vendored in git):
  ```powershell
  git clone --depth 1 --branch release-3.4.x https://github.com/libsdl-org/SDL.git third_party/SDL3
  ```
- **libchdr** source checkout in `third_party/libchdr` for CHD support (optional, not vendored in git; CI pins commit `72db197125ab29f1ef3bec4066884ec0e10851c8`):
  ```powershell
  git clone --depth 1 https://github.com/rtissera/libchdr.git third_party/libchdr
  ```

### 2. Build & Install APK
Build & deploy the default `~6 MB` optimized `benchmark` APK (with `AGENT_CMD` telemetry enabled):
```powershell
.\scripts\ac5_adb.ps1 build-deploy -Release -Launch
```
*(Pass `-PureRelease` for the final `release` APK `app-release.apk` with `AGENT_ENABLED=false`, or run `.\gradlew.bat assembleRelease` inside `android/` and install `app\build\outputs\apk\release\app-release.apk` via `adb install -r`.)*

### 3. Supply Your Disc Image (ISO or CHD)
Launch AeroEE and tap **Import ISO / CHD** on the Welcome Screen to select your personal USA NTSC-U (`SLUS-20851`) ISO or CHD via Android's system file picker, **or** push it over ADB:
```powershell
adb push "C:\path\to\ac5.iso" /sdcard/Android/data/com.aeroee.android/files/ac5.iso
# or CHD:
adb push "C:\path\to\ac5.chd" /sdcard/Android/data/com.aeroee.android/files/ac5.chd
```
*(Both `chdman createdvd` and legacy `createcd` CHDs are detected automatically.)*

---

## Repository Layout

- `.github/workflows/`: Android CI invariant checks (`android-ci.yml`) and signed release APK workflow (`android-release.yml`)
- `android/`: Android Gradle / `SDLActivity` wrapper ([AeroActivity.java](android/app/src/main/java/com/aeroee/android/AeroActivity.java)), Android-only [RecompSaveDoor.java](android/app/src/main/java/com/recomplauncher/savedoor/RecompSaveDoor.java), manifest (incl. Android TV banner), and original vector icons
- `runtime/`: Core runtime (GS/Vulkan 1.3, ARM64 JIT + R5900 oracle interpreter, on-device ISO/CHD/ELF loader, VU, IPU, SPU2/NuStream, kernel/HLE, Mobile UI, touch overlay, ADB agent bridge)
- `runtime/src/rn/`: Native 3D/HUD/sky/sun renderer
- `runtime/shaders/`: GLSL shaders compiled into SPIR-V at Android build time
- `scripts/`: PowerShell helpers for Android builds, wireless ADB testing, and `GSCAP2` scene capture (`ac5_adb.ps1`, `capture_scene.ps1`)
- `third_party/imgui/` & `third_party/lua/`: Dear ImGui & Lua 5.4.9 (plus untracked `third_party/SDL3/` and `third_party/libchdr/` checkouts required for Android builds with CHD support)
- `tools/`: Host invariant checks run by Android CI (`check_gfxq_model.py`, `check_texture_index.py`, `check_upload_streams.py`, `check_gs_sampling.py`) and standalone runtime tests

---

## Troubleshooting

- **Android build cannot find SDL3 (or CHD disabled):** Clone SDL3 into `third_party/SDL3` (`release-3.4.x` branch) and `rtissera/libchdr` into `third_party/libchdr` for CHD support.
- **Android NDK / `glslc` errors:** Ensure Android NDK `27.3.13750724`, CMake `3.22.1`, and `compileSdk 35` are installed in `%LOCALAPPDATA%\Android\Sdk`.
- **ISO / CHD not detected at startup:** Tap **Import ISO / CHD** on the Welcome Screen to select your personal USA NTSC-U (`SLUS-20851`) ISO or CHD via Android's file picker, or push `ac5.iso` / `ac5.chd` to `/sdcard/Android/data/com.aeroee.android/files/` and tap **Re-scan Storage**.
- **Wireless ADB shows `offline` or `unknown host service` on Windows:** A third-party `adb.exe` may occupy port `5037`; run Android SDK `adb.exe -P 5038 nodaemon server` and pass `-ServerPort 5038` to `.\scripts\ac5_adb.ps1`.

---

## Legal & Credits

- **Author & Notice:** AeroEE Copyright (c) 2026 **Noe Marley Ginting**, licensed under the **Apache License 2.0**. Forks and redistributions must retain [LICENSE](LICENSE) and [NOTICE](NOTICE) per Apache-2.0 Section 4(c)–(d).
- **Upstream Attribution:** Original PS2 HLE runtime and native renderer architecture by **sal063** and upstream contributors (Apache License 2.0; see [NOTICE](NOTICE)).
- **Trademark Notice:** All third-party product names, console names, and trademarks belong to their respective owners. AeroEE is an independent, unofficial open-source runtime project not affiliated with or endorsed by any hardware manufacturer or game publisher. No copyrighted game files or disc assets are included.
- **Third-Party Licenses:** Repository source code is released under the **Apache License 2.0** (see [LICENSE](LICENSE) and [NOTICE](NOTICE)). Dear ImGui is MIT licensed ([third_party/imgui/LICENSE.txt](third_party/imgui/LICENSE.txt)), Lua is MIT licensed ([third_party/lua/LICENSE.html](third_party/lua/LICENSE.html)), SDL3 (fetched separately) is licensed under the zlib License, and `libchdr` (fetched separately into `third_party/libchdr`) is licensed under the BSD 3-Clause License (with bundled LZMA SDK, Zstd, and `dr_flac`).
