# AeroEE — Android Runtime (`arm64-v8a`)

Clean-room **Android-only (`arm64-v8a`, Vulkan 1.3 + SDL3 + Dear ImGui + Touch Overlay)** PS2 runtime (see [NOTICE](../NOTICE) for upstream attribution).

> **Android-Only Scope:** This repository targets **Android (`arm64-v8a`)** exclusively, with no Desktop (Windows/Linux/macOS) builds or roadmap.

> **Legal Notice:** This repository does not include game files or copyrighted assets. You must supply your own personal USA NTSC-U (`SLUS-20851`) PS2 disc image.

---

## Prerequisites

- **Android SDK** (`compileSdk 35`, `minSdk 29` / Android 10+)
- **Android NDK** (r27+ recommended with Clang 18+ for full `__attribute__((musttail))` support)
- **CMake** >= 3.22.1 & **Ninja**
- **JDK 17** or **JDK 21** (for Gradle)
- **Gradle** 8.x (or included Gradle wrapper)
- **SDL3** source tree under `third_party/SDL3` (`release-3.4.x` / `3.2.x` or `main` branch):
  ```powershell
  git clone --depth 1 --branch release-3.4.x https://github.com/libsdl-org/SDL.git third_party/SDL3
  ```
- **libchdr** source tree under `third_party/libchdr` for CHD support (optional; CI pins commit `72db197125ab29f1ef3bec4066884ec0e10851c8`):
  ```powershell
  git clone --depth 1 https://github.com/rtissera/libchdr.git third_party/libchdr
  ```
- **Python 3.12+** (only needed for optional static AOT builds with `-Pps2Cleanroom=OFF`)
- Personal **`SLUS-20851`** USA NTSC-U PS2 ISO or CHD (`createdvd` and legacy `createcd` both supported; `SLUS_208.51` is extracted and verified on-device at runtime)

---

## 1. Build APK

### A. Default Build (Zero Bundled Game Binaries, ARM64 JIT)

The default Android Gradle configuration enables `-DPS2_CLEANROOM=ON`, producing a lightweight `~6 MB` APK with no bundled PS2 binaries (`ps2_image.bin` is omitted). Recommended automated build/deploy command (automatically sets `JAVA_HOME`, builds the optimized `benchmark` APK `app-benchmark.apk` with `-O2/-O3/-O1`, `isDebuggable=false`, and `BuildConfig.AGENT_ENABLED=true`, installs via ADB, launches, and verifies `status` telemetry JSON):

```powershell
.\scripts\ac5_adb.ps1 build-deploy -Release -Launch
# Production release APK (AGENT_ENABLED=false):
.\scripts\ac5_adb.ps1 build-deploy -PureRelease -Launch
```

Or manually via Gradle:

```powershell
cd android
.\gradlew.bat assembleRelease    # app-release.apk (isDebuggable=false, AGENT_ENABLED=false)
.\gradlew.bat assembleBenchmark  # app-benchmark.apk (isDebuggable=false, AGENT_ENABLED=true)
.\gradlew.bat assembleDebug      # app-debug.apk (isDebuggable=true, AGENT_ENABLED=true)
```

During Android builds, CMake compiles **26 SPIR-V shaders** into `android/app/src/main/assets/shaders/` using the NDK `glslc` (11 base shaders + 3 mobile GPU compatibility variants: `gs_nodual.frag.spv`, `mesh_nodual.frag.spv`, `mesh_noclip.vert.spv` + 4 `-DNO_DISCARD` Early-Z opaque variants: `gs_opaque.frag.spv`, `gs_nodual_opaque.frag.spv`, `mesh_opaque.frag.spv`, `mesh_nodual_opaque.frag.spv` + 4 `-DDATE_SUBPASS` tile-local `DATE` variants: `gs_date.frag.spv`, `gs_nodual_date.frag.spv`, `mesh_date.frag.spv`, `mesh_nodual_date.frag.spv` + 4 Pass 5E Mali `AF3_ROAA` & lean `GS_FAST_LINEAR` variants: `gs_fast.frag.spv`, `gs_nodual_fast.frag.spv`, `gs_nodual_af3_roaa.frag.spv`, `gs_nodual_af3_roaa_fast.frag.spv`).

### B. Release Signing, Versioning & GitHub Actions CI

- Versioning overrides in `android/app/build.gradle.kts`: `-Pps2VersionCode=<int>` / `AC5_VERSION_CODE` and `-Pps2VersionName=<str>` / `AC5_VERSION_NAME`.
- Release keystore signing overrides: `-PandroidKeystorePath`, `-PandroidKeystorePassword`, `-PandroidKeyAlias`, `-PandroidKeyPassword` (or `ANDROID_KEYSTORE_*` env vars).
- Gradle `buildTypes`: `debug` (`isDebuggable=true`, `AGENT_ENABLED=true`), `benchmark` (`isDebuggable=false`, `AGENT_ENABLED=true`), and `release` (`isDebuggable=false`, `AGENT_ENABLED=false`).
- Automated CI APK builds run via `.github/workflows/android-release.yml` (`workflow_dispatch`).

### C. Optional Static AOT Build (with `generated/`)

If you want to bundle AOT-compiled C functions from `tools/ps2recomp` instead of using the on-device ARM64 JIT, first extract `SLUS_208.51` (`3,634,092` bytes, SHA-256 `C3594227605307806592416DBD723BF5771952E279EE281A40DA305426667385`) and run:

```powershell
.\scripts\recomp_ac5.ps1 -ElfPath "C:\path\to\SLUS_208.51"
cd android
.\gradlew.bat assembleRelease -Pps2Cleanroom=OFF
```

### D. Stub Smoke-Test Build (without `generated/`)

To test the Vulkan 1.3 pipeline, Dear ImGui, and Touch Overlay without guest execution:

```powershell
cd android
.\gradlew.bat assembleDebug -Pps2AndroidStub=ON
```

---

## 2. Install & Import ISO / CHD

1. Install the APK (`adb install -r android\app\build\outputs\apk\release\app-release.apk`).
2. **Recommended (In-App Picker):** Launch the app and tap **Import ISO / CHD** on the Welcome Screen to pick your USA NTSC-U (`SLUS-20851`) ISO or CHD via Android SAF (`ACTION_OPEN_DOCUMENT`). Permission is persisted across launches.
3. **Alternative (ADB Push):** Launch once or push the disc image directly to the app's external files directory:
   ```powershell
   adb push "C:\path\to\ac5.iso" /sdcard/Android/data/com.aeroee.android/files/ac5.iso
   # or CHD:
   adb push "C:\path\to\ac5.chd" /sdcard/Android/data/com.aeroee.android/files/ac5.chd
   ```
   *(Tip: both `chdman createdvd` and legacy `createcd` CHDs are auto-detected via LSN 16 `"CD001"` probing; `chdman createdvd -c zstd` offers minimal loading overhead. Alternative: extract the disc contents into `/sdcard/Android/data/com.aeroee.android/files/disc/` containing `SYSTEM.CNF`.)*
4. If the app is already open on the setup overlay, tap **Re-scan Storage** (or send `.\scripts\ac5_adb.ps1 cmd "rescan"`).

### Android File Locations

- **Settings & Disc Pointer (Internal):** `/data/data/com.aeroee.android/files/` (`ac5_settings.ini`, `disc_path.txt`)
- **ELF, JIT & Pipeline Caches (Cache, auto-migrated from internal):** `/data/data/com.aeroee.android/cache/` (`ps2_image.bin`, `ps2_image.meta`, `ac5_arm64_cache.bin`, `ac5_pipelines.{cache,keys}`)
- **ISO / CHD / Disc, Memory Cards, Layouts & Mods (External):** `/sdcard/Android/data/com.aeroee.android/files/` (`ac5.iso`, `ac5.chd`, `saves/card0.ps2mc`, `saves/backups/card0_YYYYMMDD_HHMMSS.ps2mc`, `hud_layout.ini`, `touch_layout.ini`, `ui_theme.ini`, `mods/` *(active on `-Pps2Cleanroom=OFF` builds)*)
- **Android Launcher & TV Support:** Supports Android TV (`LEANBACK_LAUNCHER` + `tv_banner.xml`) and Android-only RecompLauncher save-sync via `RecompSaveDoor` (`{applicationId}.recompsaves` exposing `{external}/saves`, plus `RECOMPLAUNCHER=1` launch extra).

### In-App PS2 Save Import, Auto-Backup & `.psu` Export

- Manage Slot 1 saves directly in **Settings -> Quick -> SAVES & MEMORY CARD** (`Import Save (.ps2 / .psu)`, `Export Save (.psu)`, and `Backup Memory Card`).
- Supports PCSX2/ARMSX2 `.ps2`/`.mcd`/`.bin` memory card images (plain and ECC) as well as EMS `.psu` single-save containers via Android SAF (`ACTION_OPEN_DOCUMENT` / `ACTION_CREATE_DOCUMENT`).
- Opening a save displays the **`Import PS2 Save?`** preview modal with decoded Shift-JIS `icon.sys` titles, automatic NTSC-U (`BASLUS-20851*`) recommendation, PAL (`BESLES-53020`) / JP (`BISLPS-25418`) region mismatch warnings, and Slot 1 overwrite warnings.
- Before modifying Slot 1, the runtime guards against open guest memory card handles, automatically creates a timestamped backup under `{external}/saves/backups/card0_YYYYMMDD_HHMMSS.ps2mc`, updates the live card in RAM, and commits `saves/card0.ps2mc` atomically (`.tmp` + `fsync` + `rename`).
- For headless verification and automation, use `AGENT_CMD mc status|backup|export|inspect` (file paths are restricted to `{external}/saves/`).

---

## 3. Controls on Android

- **Screen Orientation:** Locked to **Landscape-Only** (`android:screenOrientation="sensorLandscape"` + `SDL_HINT_ORIENTATIONS="LandscapeLeft LandscapeRight"`), using breakpoint-driven layouts for `COMPACT_LANDSCAPE` (phones) and `TABLET` (`dp_h >= 500`).
- **Bluetooth/USB Gamepads:** Automatically detected by SDL3 (DualSense, DualShock 4, Xbox, telescopic controllers, etc.). When an external gamepad is actively used, the touch overlay auto-hides and reappears on screen touch (or on gamepad disconnect). Enable **`Dual Control Mode [Experimental]`** in **Settings -> Touch** (`dual_control_mode` in `touch_layout.ini`) to keep virtual touch buttons hidden while retaining full-screen **Native 360° Touch Camera Look** in flight; deflecting the physical Right Analog Stick immediately yields camera control back (`ps2_cam_touch_yield_to_rstick()`).
- **Native 4-Mode Square (`□`) Map Zoom Cycling (`AC5_JIT_VERSION = 10u`):** Replaces DualShock 2 analog pressure-sensitive Square hold with AC5's native 4-step tap-to-cycle radar/map zoom (`0x00146568` `Radar_Update`, `0%` default mini-map -> `33%` / `0.125` -> `66%` / `0.250` -> `100%` / `0.500` full battlefield map -> `0%`) on every Square press. Works seamlessly across modern physical gamepads, Touch Overlay `□`, and keyboard `Z`, runs exclusively in flight (leaving Square untouched in menus/Hangar/Briefing/Pause), and resets automatically on mission start/restart. Enabled by default on Android (`square_map_cycle = 1` in `ac5_settings.ini`); toggleable in **Settings -> Gamepad**.
- **Direct Touch Menu Selection `[Experimental]`:** In unified tree menus (Main Menu, Campaign Menu, Arcade Menu, Options, and Yes/Cancel submenus), menu options can be tapped directly on screen—input automatically steps along the shortest wrapping path and confirms with original game SFX and animations. Tap a visible parent column item or the bottom-right `BACK` pill to return, or tap the `PAD`/`TOUCH` toggle next to `MENU` to switch between direct touch and the virtual gamepad overlay at any time.
- **Boot Screen, Title Screen & FMV Clean Overlay:** On Boot logos (`ui_major = 17`, with a `90`-field safety timeout for Memory Card warnings at `17.4`), Title Screens (Main Title `15` & Arcade Title `42`), and all MPEG2 IPU FMVs (`ps2_perf_ipu_active()` plus Opening Movie `18`), all touch controls are hidden except `MENU`. Tapping anywhere on screen starts the game from Title Screen or skips any FMV (`START` pulse). On Title Screens, clean-room hooks (`0x00288D8C` / `0x002B0390`, `AC5_JIT_VERSION = 8u`) hide `[ PRESS START BUTTON ]` in touch mode and render an AC5-matched olive-green serif **`[ TAP SCREEN TO START ]`** prompt (`NotoSerif-Regular.ttf`, `#848A3C`, synced to native fade/breathing); uncheck **Replace Title Prompt** in **Settings -> Touch** (or connect a physical gamepad) to show the original graphic.
- **Idle Touch Auto-Hide:** Optional **Auto-Hide Controls When Idle** slider (`0 = Off` to `30 s`, persisted as `idle_hide_sec` in `touch_layout.ini`) in **Settings -> Touch** smoothly fades out touch controls after inactivity while keeping `MENU` softly visible (`>= 25%` alpha). Touch anywhere to wake controls immediately.
- **On-Screen Touch Overlay (`responsive_v4`, 12 Clusters / 18 Controls):**
  - Left Stick (bottom-left) = Pitch / Roll
  - D-Pad (mid-left) = Wingman commands (supports 8-way diagonal sweep)
  - `L2` / `R2` (top-left/right) = Left / Right Yaw (independent positions)
  - `L1` / `R1` (top-left/right) = Airbrake / Throttle (independent positions)
  - Face Buttons (`□`/`△`/`○`/`✕`) = Square, Triangle, Circle, Cross
  - **Native 360° Touch Camera Look `[Experimental]`** (default, replaces Right Stick in flight) = Clean-room direct flight camera hook (`0x00126168`, `ps2_cam_touch.c`, `AC5_JIT_VERSION = 7u`) providing zero-deadzone 1:1 360° free-look on the open right 55% of the screen. Smoothly auto-recenters on release by default (or optional persistent Stay 360° mode with quick-tap recenter); in Cockpit view, applies AC5's per-aircraft canopy yaw and piecewise-linear downward dashboard/sill pitch limits with `+90°` upward canopy look. Automatically yields to Target-Look (`Triangle`), takeoff/landing locks, and physical gamepad Right-Stick deflection (in **`Dual Control Mode [Experimental]`**), and falls back to right-stick drag outside flight (e.g., Replay/Viewer). Configure *Dual Control Mode [Experimental]*, *Right Stick Mode* (Virtual Analog Stick vs Native Touch Look), *Camera Touch Zone* (Right 55% vs Full Open Screen), *Look Sensitivity* (`0.30x–2.50x`), *Auto-Recenter Camera on Release*, *Invert Horizontal/Vertical Look*, and *Double-Tap Open Screen to Switch View (R3)* in **Settings -> Touch**.
  - **Gyroscope Head-Tracking (Free-Look):** Configured in the dedicated **Settings -> Gyro** tab and persisted in `ac5_settings.ini` (`gyro_mode`, `gyro_sensitivity`, `gyro_invert_x`, `gyro_invert_y`, `gyro_world_yaw`, `gyro_view_mask`). Supports three modes: **`Off`** (default, hardware sensors closed for zero battery usage), **`Always in Flight`** (continuous tilt tracking with single-tap open-screen recenter), and **`Hold Camera Zone`** (active only while holding the camera touch zone). Enabling Gyro automatically pairs with **Native Touch Look** and grays out *Virtual Analog Stick*. Choose which flight views activate Gyro via the **Active Flight Views** checkboxes (**Cockpit**, **HUD (1st-Person)**, **3rd-Person**), adjust **Gyro Sensitivity** (`0.30x–3.00x`), **Invert Horizontal/Vertical Gyro**, and **World-Space Yaw (Gravity-Projected)** (keeps yaw natural upright, reclined at 45°, or flat). Uses `DisplayManager.DisplayListener` to track `0/90/180/270°` display rotation (including 180° Landscape-Left ↔ Reverse-Landscape flips), yields cleanly to Target-Look (`Triangle`) and physical Right-Stick input, pauses sensors automatically when backgrounded, and exposes `AGENT_CMD gyro status|mode|views|sens|invert|world|recenter|reset`.
  - `R3` (bottom-inner side of Right Stick by default) = Right Stick Click (`R3`)
  - `MENU` + `SEL` / `START` (top-center, independent positions) or Android **Back** button = Open/close the Dear ImGui Settings modal (replacing `F4`). Full touch settings live in the **Touch** tab, including **Configure Touch Layout (Drag & Resize)** for live WYSIWYG positioning, per-cluster scaling, spacing, visibility, L/R mirroring, 4 ergonomic presets (*Default Flight*, *Dogfight Pro*, *Claw / Tablet*, *Compact Thumbs*), floating sticks, and 8-way D-Pad toggles. `L3` is not a touch control (supported via external gamepads and `pad press l3` for testing).

---

## 4. Mobile GPU Vulkan Compatibility (ARM Mali & Adreno)

The Vulkan runtime (`runtime/src/ps2_video.c`) and shaders (`runtime/shaders/`) include hardware-capability-gated fallback paths while keeping Adreno dual-source blending unchanged:

- **Single-Source Alpha Fallback (`NO_DUAL_SRC_BLEND`):** GPUs such as ARM Mali-G615 MC6 report `dualSrcBlend=0`. When unsupported, the runtime loads `gs_nodual.frag.spv` and `mesh_nodual.frag.spv`, switches to `VK_BLEND_FACTOR_SRC_ALPHA` / `VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA`, and adjusts the `fba` bit in `pc.flags[0]`. GPUs with `dualSrcBlend=1` (e.g., Adreno) keep dual-source blending.
- **Non-Clip Mesh Fallback (`NO_CLIP_DISTANCE`):** When `shaderClipDistance=0` is reported, `VkPhysicalDeviceFeatures2.shaderClipDistance` stays disabled and pipelines load `mesh_noclip.vert.spv`, avoiding `OpCapability ClipDistance` shader compiler crashes on Mali GPUs during 3D mesh/cutscene pipeline creation.
- **Android Portrait-Native Swapchain `preTransform` (`swap_identity_fallback`):** Portrait-native panels (e.g., Xiaomi 14T) report `caps.currentTransform = ROTATE_90_BIT_KHR` (`0x2`) in landscape. On Android, `create_swapchain()` selects `VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR` sized from `SDL_GetWindowSizeInPixels` and avoids swapchain rebuild loops on `VK_SUBOPTIMAL_KHR` when `swap_identity_fallback == 1`.
- **Experimental Dynamic Aspect Ratio (Stage Missions) & Custom HUD Layout:** Replaces the removed upstream `nemesis2000` 16:9 patch with a clean-room implementation ([ps2_aspect.c](../runtime/src/ps2_aspect.c), [rn_hud_layout.c](../runtime/src/rn/rn_hud_layout.c)). Original `SLUS-20851` output is `4:3`, so Settings clearly label Dynamic/Custom Aspect Ratio and HUD Layout as **`[Experimental]`**. Boot, Title, Intro, FMV (IPU), Main Menu, Briefings, Debriefings, and Hangar remain strictly **`4:3` pillarboxed** with zero stretching; Stage Missions expand to full device aspect ratio with 15 independently repositionable safe-area HUD widgets persisted in `hud_layout.ini` (configurable in **Display -> Customize HUD Layout [Experimental]** or via `AGENT_CMD aspect`/`hud`). The game's own built-in anamorphic `16:9` Options toggle is locked to `4:3` across all three Options menus with a runtime save-flag guard so legacy PS2 saves cannot shrink 3D/HUD elements. Fullscreen Hangar research is archived in [ANDROID_HANGAR_ASPECT_PLAN.md](ANDROID_HANGAR_ASPECT_PLAN.md).
- **Experimental Custom Flight FOV & Dynamic Afterburner FOV Kick (`[Experimental]`):** Configured under **Settings -> Display -> FLIGHT CAMERA FOV [EXPERIMENTAL]** and persisted in `ac5_settings.ini` (`flight_fov_scale` `0.85–1.35`, default `1.00`; `flight_fov_cockpit` default `1` with safe Cockpit cap `max 1.18x`; `dynamic_fov_kick` `0.00–1.00`, default `0.00` / Off). Uses zero-mutation register scaling in `ViewScreenMatrix` (`0x003292B8`) and `ClipScreenMatrix` (`0x00329A90`) inside [ps2_aspect.c](../runtime/src/ps2_aspect.c) (0% extra GPU/CPU cost, zero JIT cache invalidation, `AC5_JIT_VERSION` unchanged at `10u`). Gated strictly to active player flight (`ps2_cam_touch_is_flight_active() && !locked`) so menus, Hangar, Briefings, FMVs, and cutscenes stay at original framing. Works in both Dynamic Aspect and original `4:3` modes while keeping 3D-projected HUD markers aligned and preserving original green HUD colors. Supports live inspection and control via `AGENT_CMD fov status|set|cockpit|kick|reset`.
- **Mobile Memory, TBDR & Vulkan Optimization Passes 1–5D:** Thread-safe LRU texture slot recycling (`VK_MAX_TEXTURES = 8,192` + `VK_FMV_SLOTS = 240`, `VK_TEX_BYTES = 192 MB`), `-DNO_DISCARD` Early-Z/LRZ/FPK fragment variants, `AF3_1PASS` dual-source alpha-fail coalescing on Adreno (`dualSrcBlend=1`) and `af3_defer` alpha-only draw deferral on Mali (`dualSrcBlend=0`), TBDR render-pass hints (`VK_ATTACHMENT_STORE_OP_NONE` on depth-readonly passes, tight `renderArea`, safe `LOAD_OP_DONT_CARE`), targeted color/depth barriers, 4-byte delta push constants, mesh pre-bias + draw coalescing, paired barrier batching, `R16G16B16A16_SFLOAT` color-clip targets, transient `ov_comp` depth (`LAZILY_ALLOCATED` preferred), `sampler_mip` anisotropy honoring `ps2_cfg.anisotropy`, `128 KB` NuStream chunked audio streaming (`64 KB` on CHD), `pread()` 2 MB VFS read-ahead cache, **Pass 5A** tile-local `DATE` (`subpassLoad` on `roaa=1` / zero-copy RP split on `roaa=0`), **Pass 5B** hardware bilinear fast-path + `optimize_draw_list()` draw de-interleaving/coalescing, **Pass 5C** ARM64 NEON VU SIMD + native VU1 Hangar `3A6610` + per-pipeline `is_src1_blend_factor()` screen-recording fix, and **Pass 5D** bulk `GS TRX` / `VIF UNPACK` fast-paths.

---

## 5. Logcat Debugging, Autonomous ADB CLI & Troubleshooting

All runtime logs (`ps2_log` / `ps2_fatal`) are forwarded to Android Logcat under tag `AC5Recomp` (and `AC5Agent` for command bridge telemetry):

```powershell
.\scripts\ac5_adb.ps1 status
.\scripts\ac5_adb.ps1 bench -Seconds 10 -OutFile out/bench.json
.\scripts\ac5_adb.ps1 capture -Frames 180 -OutFile out/bench_stage1.gscap
.\scripts\ac5_adb.ps1 replay-bench -CapFile out/bench_stage1.gscap -Loops 3 -Warmup 1 -Scale 2 -ProfilePasses
.\scripts\ac5_adb.ps1 pad "press cross 150"
.\scripts\ac5_adb.ps1 logcat -Lines 150
```

Manual `adb` logcat commands:

```powershell
adb logcat -d --pid=<pid> -s AC5Recomp:* AC5Agent:* SDL:*
adb logcat -d -b crash -t 80
```

> **Tip for Noisy ROMs (e.g., HyperOS):** `-t <N>` truncates the global system log buffer before applying tag filters, which can drop `AC5Recomp` entries. Use `--pid=<pid>` and `-b crash` for consistent crash triage.

> **Windows ADB Port 5037 Conflict Troubleshooting (Iriun Webcam / Third-Party `adb.exe`):** If a third-party `adb.exe` (such as Iriun Webcam) hijacks TCP port `5037`, `adb pair` and `adb mdns services` fail with `error: unknown host service` or devices appear `offline`. Run the Android SDK `adb.exe` on port `5038`:
> ```powershell
> $env:ANDROID_ADB_SERVER_PORT = "5038"
> & "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe" -P 5038 nodaemon server
> ```
> Or pass `-ServerPort 5038` to `.\scripts\ac5_adb.ps1`.

---

## 6. Module Architecture & References

| Module | Primary Role |
| :--- | :--- |
| [AeroActivity.java](../android/app/src/main/java/com/aeroee/android/AeroActivity.java) | `SDLActivity`, immersive bars, `WindowInsets` JNI forwarding (`nativeSetSafeInsets`), `DisplayManager.DisplayListener` display rotation forwarding (`nativeSetDisplayRotation`), SAF `ACTION_OPEN_DOCUMENT` ISO/CHD picker, SAF save import/export pickers (`ACTION_OPEN_DOCUMENT` / `ACTION_CREATE_DOCUMENT`), `RECOMPLAUNCHER=1` forwarding, and agent-enabled (`debug`/`benchmark`) `AGENT_CMD` `BroadcastReceiver`. |
| [UpdateChecker.java](../android/app/src/main/java/com/aeroee/android/UpdateChecker.java) | Lightweight GitHub Releases HTTPS update notifier (24 h cooldown, strict URL allowlist, browser handoff). |
| [RecompSaveDoor.java](../android/app/src/main/java/com/recomplauncher/savedoor/RecompSaveDoor.java) | Android-only RecompLauncher verified save-sync `ContentProvider` serving `{external}/saves`. |
| [ps2_android.c](../runtime/src/ps2_android.c) | Internal/cache/external storage paths, ISO/CHD/SAF FD discovery, SAF save picker/exporter JNI glue, atomic safe-area insets and display rotation (`0..3`), setup overlay state, and 8 MB stack pthread helper. |
| [ps2_chd.c](../runtime/src/ps2_chd.c) | `libchdr`-backed CHD v1–v5 disc image backend over POSIX/SAF `pread` (`chd_open_core_file_callbacks`), automatic `createdvd`/`createcd` LSN 16 `"CD001"` offset detection, dynamic 4 MB LRU hunk cache, and 1 MB compressed read-ahead budget. |
| [ps2_cleanroom.c](../runtime/src/ps2_cleanroom.c) | On-device ISO/CHD ELF extractor, SHA-256 verification, ELF segment loader (`ps2_image.bin` / `ps2_image.meta` in Android cache dir), and HLE override/hook dispatcher (`-DPS2_CLEANROOM`). |
| [ps2_r5900_interp.c](../runtime/src/ps2_r5900_interp.c) | R5900 EE interpreter (CPU, MMI, COP0, COP1 FPU, COP2 VU0) used as the differential oracle and JIT helper/fallback engine. |
| [ps2_arm64_jit.c](../runtime/src/ps2_arm64_jit.c) | Native ARM64 block-chained JIT compiler ([ps2_arm64_emit.h](../runtime/include/ps2_arm64_emit.h)), W^X `mmap`/`mprotect` arena, differential self-test, and relocatable disk cache (`ac5_arm64_cache.bin`). |
| [ps2_ui.cpp](../runtime/src/ps2_ui.cpp) | UI state machine (`GAME`, `SETUP`, `SETTINGS`, `TOUCH_EDITOR`), setup overlay, and shared Dear ImGui widgets. |
| [ps2_ui_mobile.cpp](../runtime/src/ps2_ui_mobile.cpp) | Breakpoint-driven Mobile UI (`TABLET`, `COMPACT_LANDSCAPE`), `ui_theme.ini` parser, and `SimViewport`. |
| [ps2_touch.cpp](../runtime/src/ps2_touch.cpp) | Edge-anchored `responsive_v4` touch engine (12 clusters / 18 controls with independent shoulder/system buttons, native 360° touch camera look drag with non-flight right-stick fallback, Dual Control Mode `[Experimental]` for gamepad + touch look coexistence, direct menu touch overlay switching, Boot/Title/FMV clean MENU-only overlay with serif `[ TAP SCREEN TO START ]` prompt, configurable idle auto-hide timer `0–30 s`, 4 presets, and **Configure Touch Layout** editor). |
| [ps2_cam_touch.c](../runtime/src/ps2_cam_touch.c) | Clean-room experimental native 360° flight camera look hook (`0x00126168`), native 4-mode Square (`□`) map/radar zoom cycle hook (`0x00146568`, `AC5_JIT_VERSION = 10u`), zero-deadzone radian integration, gyro hold/delta integration (`ps2_cam_touch_set_gyro_hold` / `ps2_cam_touch_gyro_add_delta`), per-aircraft Cockpit canopy/dashboard pitch limits (`+90°` up), smooth auto-recenter, and automatic Target-Look/lock/physical Right-Stick yielding. |
| [ps2_gyro.c](../runtime/src/ps2_gyro.c) | Lazy SDL3 60 Hz Android gyroscope/accelerometer head-tracking engine (`SDL_INIT_SENSOR`), display rotation remapping (`0/90/180/270°`), gravity-projected World-Space Yaw, per-view flight mask filtering (`HUD`/`3rd-Person`/`Cockpit`), `0.015 rad/s` deadband, background pause/resume, and automatic Native Touch Look pairing. |
| [ps2_menu_touch.c](../runtime/src/ps2_menu_touch.c) | Clean-room experimental direct touch menu controller & screen-mode tracker (`AC5_JIT_VERSION = 8u`), PS2 menu tree projection, shortest-path stepping, `PAD`/`TOUCH` toggle, `AC5_UI_SCENE_TABLE` (`0x003C7F88`) Boot/Title/FMV detection, and Title prompt hooks (`0x00288D8C` / `0x002B0390`). |
| [ps2_android_agent.cpp](../runtime/src/ps2_android_agent.cpp) | Synchronous `AGENT_CMD` JNI mailbox, `perf` / `cap` / `fov` / `mc` / `gyro` handlers, and DualShock 2 pad injector. |
| [ps2_mc_import.c](../runtime/src/ps2_mc_import.c) | Pure C23 `.ps2`/`.mcd`/`.psu` parser, Shift-JIS `icon.sys` title decoder, preview session, and EMS `.psu` exporter. |
| [ps2_memcard.c](../runtime/src/ps2_memcard.c) | Mutex-guarded Slot 1/2 virtual memory card engine, host import/export/list APIs, automatic timestamped backups, and atomic `.ps2mc` persistence. |
| [ps2_android_replay.c](../runtime/src/ps2_android_replay.c) | Deterministic `GSCAP2` DMA replay runner, fidelity verifier, and per-pass GPU benchmark JSON output. |
| [ps2_aspect.c](../runtime/src/ps2_aspect.c) | Clean-room dynamic aspect ratio controller, scene classifier (`4:3` menus/FMV/Hangar vs fullscreen Stage Missions), experimental custom flight FOV (`85%–135%`, safe-capped Cockpit `max 118%`) & dynamic R1/L1 afterburner/airbrake kick, and ARM64 matrix hooks. |
| [rn_hud_layout.c](../runtime/src/rn/rn_hud_layout.c) | Zero-stretch Stage HUD layout engine (15 safe-area widgets, `RN_G_WORLD` marker un-stretch, `hud_layout.ini` persistence). |

- Architecture reference (threading, hooks, shaders, cache schemas, task routing): [ARCHITECTURE.md](ARCHITECTURE.md)
- Hardware progress log & checklist: [ANDROID_PORT_PROGRESS.md](ANDROID_PORT_PROGRESS.md)
- Mid-range performance optimization plan & benchmarks: [ANDROID_PERF_PLAN.md](ANDROID_PERF_PLAN.md)
- Archived Hangar dynamic aspect plan (Option 2): [ANDROID_HANGAR_ASPECT_PLAN.md](ANDROID_HANGAR_ASPECT_PLAN.md)
