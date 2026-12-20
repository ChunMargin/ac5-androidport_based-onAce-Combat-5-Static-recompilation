# Ace Combat 5 — Android Port (`arm64-v8a`)

Unofficial **Android-only (`arm64-v8a`, Vulkan 1.3 + SDL3 + Dear ImGui + Touch Overlay)** port based on [sal063/Ace-Combat-5-Static-recompilation](https://github.com/sal063/Ace-Combat-5-Static-recompilation).

> **Android-Only Scope:** This repository targets **Android (`arm64-v8a`)** exclusively, with no Desktop (Windows/Linux/macOS) builds or roadmap. For Desktop builds, see upstream [sal063/Ace-Combat-5-Static-recompilation](https://github.com/sal063/Ace-Combat-5-Static-recompilation).

> **Legal Notice:** This repository does not include game files or copyrighted assets. You must supply your own personal copy of *Ace Combat 5: The Unsung War* (USA / `SLUS-20851`).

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
- **Python 3.12+** (only needed for optional static AOT builds with `-Pps2Cleanroom=OFF`)
- Personal **`Ace Combat 5 (SLUS-20851)`** NTSC-U ISO (`SLUS_208.51` is extracted and verified on-device at runtime)

---

## 1. Build APK

### A. Default Build (Zero Bundled Game Binaries, ARM64 JIT)

The default Android Gradle configuration enables `-DPS2_CLEANROOM=ON`, producing a lightweight `~6 MB` APK with no bundled PS2 binaries (`ps2_image.bin` is omitted). Recommended automated build/deploy command (automatically sets `JAVA_HOME`, builds Release APK with `-O2/-O3/-O1`, installs via ADB, launches, and verifies `status` telemetry JSON):

```powershell
.\scripts\ac5_adb.ps1 build-deploy -Release -Launch
```

Or manually via Gradle:

```powershell
cd android
.\gradlew.bat assembleRelease
# or for a debug build:
.\gradlew.bat assembleDebug
```

Output APK: `android/app/build/outputs/apk/release/app-release.apk` (or `debug/app-debug.apk`). Both variants currently enable `isDebuggable=true` during development so `AGENT_CMD` and logcat diagnostics remain active.
During Android builds, CMake compiles **18 SPIR-V shaders** into `android/app/src/main/assets/shaders/` using the NDK `glslc` (11 standard shaders + 3 mobile GPU compatibility variants: `gs_nodual.frag.spv`, `mesh_nodual.frag.spv`, `mesh_noclip.vert.spv` + 4 `-DNO_DISCARD` Early-Z opaque variants: `gs_opaque.frag.spv`, `gs_nodual_opaque.frag.spv`, `mesh_opaque.frag.spv`, `mesh_nodual_opaque.frag.spv`).

### B. Release Signing, Versioning & GitHub Actions CI

- Versioning overrides in `android/app/build.gradle.kts`: `-Pps2VersionCode=<int>` / `AC5_VERSION_CODE` and `-Pps2VersionName=<str>` / `AC5_VERSION_NAME`.
- Release keystore signing overrides: `-PandroidKeystorePath`, `-PandroidKeystorePassword`, `-PandroidKeyAlias`, `-PandroidKeyPassword` (or `ANDROID_KEYSTORE_*` env vars), plus optional `-Pps2Debuggable=false`.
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

## 2. Install & Import ISO

1. Install the APK (`adb install -r android\app\build\outputs\apk\release\app-release.apk`).
2. **Recommended (In-App Picker):** Launch the app and tap **Import ISO** on the Welcome Screen to pick your NTSC-U *Ace Combat 5* (`SLUS-20851`) ISO via Android SAF (`ACTION_OPEN_DOCUMENT`). Permission is persisted across launches.
3. **Alternative (ADB Push):** Launch once or push the ISO directly to the app's external files directory:
   ```powershell
   adb push "C:\path\to\ac5.iso" /sdcard/Android/data/com.ac5recomp.android/files/ac5.iso
   ```
   *(Alternative: extract the disc contents into `/sdcard/Android/data/com.ac5recomp.android/files/disc/` containing `SYSTEM.CNF`.)*
4. If the app is already open on the setup overlay, tap **Re-scan Storage** (or send `.\scripts\ac5_adb.ps1 cmd "rescan"`).

### Android File Locations

- **Settings, JIT & Pipeline Caches (Internal):** `/data/data/com.ac5recomp.android/files/` (`ac5_settings.ini`, `ac5_pipelines.{cache,keys}`, `ac5_arm64_cache.bin`, `ac5_image_cache.bin`)
- **ISO / Disc, Memory Cards & Mods (External):** `/sdcard/Android/data/com.ac5recomp.android/files/` (`ac5.iso`, `saves/`, `mods/`)
- **Android Launcher & TV Support:** Supports Android TV (`LEANBACK_LAUNCHER` + `tv_banner.xml`) and Android-only RecompLauncher save-sync via `RecompSaveDoor` (`{applicationId}.recompsaves` exposing `{external}/saves`, plus `RECOMPLAUNCHER=1` launch extra).

---

## 3. Controls on Android

- **Screen Orientation:** Locked to **Landscape-Only** (`android:screenOrientation="sensorLandscape"` + `SDL_HINT_ORIENTATIONS="LandscapeLeft LandscapeRight"`), using breakpoint-driven layouts for `COMPACT_LANDSCAPE` (phones) and `TABLET` (`dp_h >= 500`).
- **Bluetooth/USB Gamepads:** Automatically detected by SDL3 (DualSense, DualShock 4, Xbox, etc.). When an external gamepad is actively used, the touch overlay auto-hides and reappears on screen touch.
- **On-Screen Touch Overlay (9 Clusters, 19 Controls):**
  - Left Stick (bottom-left) = Pitch / Roll
  - `L3` (bottom-inner side of Left Stick by default) = Left Stick Click (`L3`)
  - D-Pad (mid-left) = Wingman commands (supports 8-way diagonal sweep)
  - `L2` / `R2` (top-left/right) = Left / Right Yaw
  - `L1` / `R1` (top-left/right) = Airbrake / Throttle
  - Face Buttons (`T`/`O`/`X`/`S`) = Triangle, Circle, Cross, Square
  - Right Stick (bottom-right) = Camera
  - `R3` (bottom-inner side of Right Stick by default) = Right Stick Click (`R3`)
  - `MENU` + `SEL` / `START` (top-center) or Android **Back** button = Open/close the Dear ImGui Settings modal (replacing `F4`). Full touch settings live in the **Touch** tab, including **Configure Touch Layout (Drag & Resize)** for live WYSIWYG positioning, per-cluster scaling, spacing, visibility, L/R mirroring (`L3 <-> R3` included), 4 ergonomic presets (*Default Flight*, *Dogfight Pro*, *Claw / Tablet*, *Compact Thumbs*), floating sticks, and 8-way D-Pad toggles.

---

## 4. Mobile GPU Vulkan Compatibility (ARM Mali & Adreno)

The Vulkan runtime (`runtime/src/ps2_video.c`) and shaders (`runtime/shaders/`) include hardware-capability-gated fallback paths while keeping Adreno dual-source blending unchanged:

- **Single-Source Alpha Fallback (`NO_DUAL_SRC_BLEND`):** GPUs such as ARM Mali-G615 MC6 report `dualSrcBlend=0`. When unsupported, the runtime loads `gs_nodual.frag.spv` and `mesh_nodual.frag.spv`, switches to `VK_BLEND_FACTOR_SRC_ALPHA` / `VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA`, and adjusts the `fba` bit in `pc.flags[0]`. GPUs with `dualSrcBlend=1` (e.g., Adreno) keep dual-source blending.
- **Non-Clip Mesh Fallback (`NO_CLIP_DISTANCE`):** When `shaderClipDistance=0` is reported, `VkPhysicalDeviceFeatures2.shaderClipDistance` stays disabled and pipelines load `mesh_noclip.vert.spv`, avoiding `OpCapability ClipDistance` shader compiler crashes on Mali GPUs during 3D mesh/cutscene pipeline creation.
- **Android Portrait-Native Swapchain `preTransform` (`swap_identity_fallback`):** Portrait-native panels (e.g., Xiaomi 14T) report `caps.currentTransform = ROTATE_90_BIT_KHR` (`0x2`) in landscape. On Android, `create_swapchain()` selects `VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR` sized from `SDL_GetWindowSizeInPixels` and avoids swapchain rebuild loops on `VK_SUBOPTIMAL_KHR` when `swap_identity_fallback == 1`.
- **Mobile Memory, TBDR & Vulkan Optimization Passes 1–4:** Thread-safe LRU texture slot recycling (`VK_MAX_TEXTURES = 8,192` + Android `1,536` / `96 MB` soft-cap exact-size reuse), `-DNO_DISCARD` Early-Z/LRZ/FPK fragment variants, `AF3_1PASS` dual-source alpha-fail coalescing on Adreno (`dualSrcBlend=1`) and `af3_defer` alpha-only draw deferral on Mali (`dualSrcBlend=0`), TBDR render-pass hints (`VK_ATTACHMENT_STORE_OP_NONE` on depth-readonly passes, tight `renderArea`, safe `LOAD_OP_DONT_CARE`), targeted color/depth barriers, 4-byte delta push constants, mesh pre-bias + draw coalescing, paired barrier batching, `R16G16B16A16_SFLOAT` color-clip targets, transient `ov_comp` depth (`LAZILY_ALLOCATED` preferred), `sampler_mip` anisotropy honoring `ps2_cfg.anisotropy`, `128 KB` NuStream chunked audio streaming, and `pread()` 2 MB VFS read-ahead cache.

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
| [AC5Activity.java](android/app/src/main/java/com/ac5recomp/android/AC5Activity.java) | `SDLActivity`, immersive bars, `WindowInsets` JNI forwarding (`nativeSetSafeInsets`), SAF `ACTION_OPEN_DOCUMENT` ISO picker, `RECOMPLAUNCHER=1` forwarding, and `AGENT_CMD` `BroadcastReceiver`. |
| [RecompSaveDoor.java](android/app/src/main/java/com/recomplauncher/savedoor/RecompSaveDoor.java) | Android-only RecompLauncher verified save-sync `ContentProvider` serving `{external}/saves`. |
| [ps2_android.c](runtime/src/ps2_android.c) | Internal/external storage paths, ISO/SAF FD discovery, atomic safe-area insets, setup overlay state, and 8 MB stack pthread helper. |
| [ps2_cleanroom.c](runtime/src/ps2_cleanroom.c) | On-device ISO/ELF extractor, SHA-256 verification, ELF segment loader (`ac5_image_cache.bin`), and HLE override/hook dispatcher (`-DPS2_CLEANROOM`). |
| [ps2_r5900_interp.c](runtime/src/ps2_r5900_interp.c) | R5900 EE interpreter (CPU, MMI, COP0, COP1 FPU, COP2 VU0) used as the differential oracle and JIT helper/fallback engine. |
| [ps2_arm64_jit.c](runtime/src/ps2_arm64_jit.c) | Native ARM64 block-chained JIT compiler ([ps2_arm64_emit.h](runtime/include/ps2_arm64_emit.h)), W^X `mmap`/`mprotect` arena, differential self-test, and relocatable disk cache (`ac5_arm64_cache.bin`). |
| [ps2_ui.cpp](runtime/src/ps2_ui.cpp) | UI state machine (`GAME`, `SETUP`, `SETTINGS`, `TOUCH_EDITOR`), setup overlay, and shared Dear ImGui widgets. |
| [ps2_ui_mobile.cpp](runtime/src/ps2_ui_mobile.cpp) | Breakpoint-driven Mobile UI (`TABLET`, `COMPACT_LANDSCAPE`), `ui_theme.ini` parser, and `SimViewport`. |
| [ps2_touch.cpp](runtime/src/ps2_touch.cpp) | Edge-anchored `responsive_v3` touch engine (9 clusters / 19 controls incl. `L3`/`R3`), 4 presets, and **Configure Touch Layout** editor. |
| [ps2_android_agent.cpp](runtime/src/ps2_android_agent.cpp) | Synchronous `AGENT_CMD` JNI mailbox, `perf` / `cap` telemetry, and DualShock 2 pad injector. |
| [ps2_android_replay.c](runtime/src/ps2_android_replay.c) | Deterministic `GSCAP2` DMA replay runner, fidelity verifier, and per-pass GPU benchmark JSON output. |

- Hardware progress log & checklist: [ANDROID_PORT_PROGRESS.md](ANDROID_PORT_PROGRESS.md)
- Mid-range performance optimization plan & benchmarks: [ANDROID_PERF_PLAN.md](ANDROID_PERF_PLAN.md)
- Repository agent rules: [AGENTS.md](AGENTS.md)
- Autonomous ADB workflow skill: [.agents/skills/ac5-android-adb-workflow/SKILL.md](.agents/skills/ac5-android-adb-workflow/SKILL.md)
