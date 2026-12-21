# Ace Combat 5 — Unofficial Android Port (`arm64-v8a`)

Unofficial **Android-only (`arm64-v8a`)** port and mobile optimization fork of *Ace Combat 5: The Unsung War* (`SLUS-20851` NTSC-U), powered by **Vulkan 1.3 + SDL3 + Dear ImGui + Touch Overlay**.

> **Status — Very Early Development / Experimental Alpha Preview (`v0.2.0-alpha`):** This port is under active early development. Static Stage 1 replay performance improved significantly in Vulkan Passes 1–4, but live gameplay across varying altitudes and locations still encounters drops **below 20 FPS**.

> **Android-Only Scope:** This repository is strictly focused on **Android (`arm64-v8a`)**. There is **no Desktop support** (Windows, Linux, macOS, or AppImage) and no plan to implement or maintain Desktop features. If you are looking for Windows or Desktop builds, please use the upstream project directly: **[sal063/Ace-Combat-5-Static-recompilation](https://github.com/sal063/Ace-Combat-5-Static-recompilation)**.

> **Upstream Base Repository:** Built directly on **[sal063/Ace-Combat-5-Static-recompilation](https://github.com/sal063/Ace-Combat-5-Static-recompilation)** (Apache License 2.0). All credit for the original MIPS-to-C static recompiler (`tools/ps2recomp`), VU1 microprogram recompiler (`tools/vurecomp`), native renderer (`runtime/src/rn/`), and HLE PS2 kernel/IOP/GS/SPU2 runtime goes to **sal063** and upstream contributors.

> **Legal Notice:** There is no copyrighted game code or asset data in this repository (`SLUS_208.51`, `ac5.iso`, `ps2_image.bin`, and `generated/` are never included or committed). You must supply your own personal NTSC-U (`SLUS-20851`) disc image, which is imported directly on your Android device.

The default Android build (`-DPS2_CLEANROOM=ON`) ships a lightweight `~6 MB` APK with zero bundled game binaries or copyrighted disc assets: at first launch, users import their own NTSC-U (`SLUS-20851`) ISO through the in-app **Import ISO** (Android SAF) flow or ADB, and the Android runtime extracts/validates the PS2 executable on-device and runs it via a native **ARM64 block-chained JIT** (`ps2_arm64_jit.c`) with persistent relocatable disk caching (`ac5_arm64_cache.bin`). The runtime handles GS (Vulkan 1.3), VU vector units / native VU1 (`rn_vp`), SPU2 + NuStream audio, MPEG2 IPU video, IOP modules, memory cards, and touch/gamepad controllers. Aircraft, cockpit, terrain, ground objects, sky, and HUD elements render natively through Vulkan, with remaining screens handled through the GS path.

---

## Documentation Index

| Document | Purpose |
| :--- | :--- |
| [ANDROID_PORT.md](ANDROID_PORT.md) | Full Android build, ADB installation, controls, mobile Vulkan compatibility, and troubleshooting guide. |
| [ANDROID_PERF_PLAN.md](ANDROID_PERF_PLAN.md) | 6-phase mid-range mobile optimization roadmap and hardware A/B benchmark log (Mali-G615 & Adreno 732). |
| [ANDROID_PORT_PROGRESS.md](ANDROID_PORT_PROGRESS.md) | Engineering changelog, device verification telemetry, root-cause fixes, and checklist. |
| [AGENTS.md](AGENTS.md) | Repository Android-only scope rules, compiler invariants, and safety guardrails. |
| [.agents/skills/ac5-android-adb-workflow/SKILL.md](.agents/skills/ac5-android-adb-workflow/SKILL.md) | Autonomous Android build, wireless ADB, synthetic input, and benchmark workflow guide. |

---

## Android Port Highlights (`arm64-v8a`)

- **Lightweight Zero-Asset Android Package & ARM64 JIT (`-DPS2_CLEANROOM=ON` Default):** Default Android builds produce an `~6 MB` APK with zero bundled PS2 binaries (`ps2_image.bin` absent), validate/extract `SLUS_208.51` directly from the user's ISO on-device, run a native **ARM64 block-chained JIT** backed by an R5900 differential oracle (`ps2_r5900_interp.c`) and persistent cache (`ac5_arm64_cache.bin`), and arm native VU1 programs (`rn_vp`). Optional static AOT Android builds remain available via `-Pps2Cleanroom=OFF`.
- **In-App ISO Picker (SAF) & Mobile-First Responsive UI:** Welcome Screen supports Android Storage Access Framework (**Import ISO**) plus automatic disc scanning (`ac5.iso`), landscape-only layouts (`COMPACT_LANDSCAPE` phones & `TABLET`), hardware cutout/gesture `WindowInsets` awareness, external gamepad auto-hide/resume, and an edge-anchored 12-cluster / 18-control touch engine with independently configurable shoulder and system buttons, PlayStation face-button symbols, no L3 touch button, 8-way D-Pad diagonal sweep, floating sticks, 4 ergonomic presets, and a live WYSIWYG **Configure Touch Layout** editor.
- **Mobile GPU Vulkan 1.3 Compatibility:**
  - `NO_DUAL_SRC_BLEND` (`*_nodual.frag.spv`) single-source alpha fallback for GPUs without `dualSrcBlend` (e.g., ARM Mali-G615 MC6).
  - `NO_CLIP_DISTANCE` (`mesh_noclip.vert.spv`) non-clip vertex variant when `shaderClipDistance=0`.
  - Android portrait-native swapchain `preTransform` identity handling (`swap_identity_fallback`).
- **Mid-Range Memory, I/O, TBDR & Vulkan Optimization Passes 1–4:**
  - Thread-safe LRU texture slot & `VkImage` recycling (`VK_MAX_TEXTURES = 8,192` + Android `1,536` / `96 MB` soft-cap reuse) preventing late-stage texture exhaustion.
  - `-DNO_DISCARD` (`*_opaque.frag.spv`) fragment variants restoring hardware Early-Z / LRZ / FPK, `AF3_1PASS` dual-source alpha-fail coalescing on Adreno (`dualSrcBlend=1`), `af3_defer` alpha-only draw deferral on Mali (`dualSrcBlend=0`), TBDR render-pass hints (`VK_ATTACHMENT_STORE_OP_NONE`, tight `renderArea`, safe `LOAD_OP_DONT_CARE`), targeted color/depth barriers, 4-byte delta push constants, mesh pre-bias + draw coalescing, paired barrier batching, `R16G16B16A16_SFLOAT` color-clip targets, transient `ov_comp` depth, `pread()` 2 MB VFS read-ahead cache, and `128 KB` chunked NuStream audio streaming.
  - Deterministic `GSCAP2` DMA capture/replay benchmark runner (`ps2_android_replay.c`) and hardware per-pass Vulkan GPU timestamp profiler (`-ProfilePasses`). On the static Stage 1 capture (`180` fields, `scale=2x`, `exact_match=True`), Pass 4 (`d1272cb`) vs baseline (`50cfb50`) achieved:
    - **Xiaomi Pad 7 (Adreno 732, `3200x2136`):** `gpu_scene` `19.637 -> 12.923 ms` (`-34.2%`, `72.66` GPU FPS), `draws/f` `3,542.7 -> 1,519.1` (`-57.1%`).
    - **Xiaomi 14T (Mali-G615 MC6, `2712x1220`):** `gpu_scene` `22.990 -> 19.156 ms` (`-16.7%`, `50.71` GPU FPS), `draws/f` `3,542.7 -> 1,540.9` (`-56.5%`).
  - **Known Issues & Next Roadmap:** While EE CPU runs at `100.0%` real-time guest clock (`59.9 fields/s`) and the single static Stage 1 replay improved substantially, live gameplay across different Stage 1 altitudes and locations still hits severe drops **below 20 FPS**. Next week's optimization cycle will capture a **4-scene** deterministic `GSCAP2` suite covering those scenes before resuming Pass 5+.
- **Android Launcher & CI Release Support:** Includes Android-only RecompLauncher verified save-sync ([RecompSaveDoor.java](android/app/src/main/java/com/recomplauncher/savedoor/RecompSaveDoor.java) serving `{external}/saves`), Android TV `LEANBACK_LAUNCHER` banner ([tv_banner.xml](android/app/src/main/res/drawable/tv_banner.xml)), configurable release signing/versioning in [build.gradle.kts](android/app/build.gradle.kts), and automated APK release builds via [.github/workflows/android-release.yml](.github/workflows/android-release.yml).

---

## Android Quick Start

For full step-by-step instructions, see **[ANDROID_PORT.md](ANDROID_PORT.md)**.

### 1. Prerequisites
- **Android SDK** (`compileSdk 35`, `minSdk 29`), **Android NDK r27+** (`27.3.13750724`), **CMake >= 3.22.1**, **Ninja**, **JDK 17 or 21**.
- Your personal NTSC-U copy of *Ace Combat 5: The Unsung War* (`SLUS-20851`) ISO.
- **SDL3** source checkout in `third_party/SDL3` (not vendored in git):
  ```powershell
  git clone --depth 1 --branch release-3.4.x https://github.com/libsdl-org/SDL.git third_party/SDL3
  ```

### 2. Build & Install APK
Build & deploy the default ~6 MB Release APK directly (no `generated/` required):
```powershell
.\scripts\ac5_adb.ps1 build-deploy -Release -Launch
```
*(Or manually inside `android/`: `.\gradlew.bat assembleRelease`, then `adb install -r app\build\outputs\apk\release\app-release.apk`. To build with static AOT sources in `generated/` instead, run `.\scripts\recomp_ac5.ps1` and pass `-Pps2Cleanroom=OFF`.)*

### 3. Supply Your ISO
Launch the app and tap **Import ISO** on the Welcome Screen to select your NTSC-U *Ace Combat 5* (`SLUS-20851`) ISO via Android's system file picker, **or** push it over ADB:
```powershell
adb push "C:\path\to\ac5.iso" /sdcard/Android/data/com.ac5recomp.android/files/ac5.iso
```

---

## Mods (Android)

Mods can be placed in `/sdcard/Android/data/com.ac5recomp.android/files/mods/`, one folder per mod (see `mods/README.md` and `runtime/include/ac5mod.h` for format details):

- Replace files, including files inside `DATA.PAC`, under `files/`
- Adjust named tuning parameters with `params.txt`
- Apply data-only `.pnach` patches
- Run Lua scripts that hook game functions, read/write RDRAM, and rewrite pad input

---

## Repository Layout

- `.github/workflows/android-release.yml`: GitHub Actions workflow to build & sign release Android APKs
- `android/`: Android Gradle / Kotlin-free `SDLActivity` wrapper ([AC5Activity.java](android/app/src/main/java/com/ac5recomp/android/AC5Activity.java)), Android-only [RecompSaveDoor.java](android/app/src/main/java/com/recomplauncher/savedoor/RecompSaveDoor.java), manifest (incl. Android TV banner), and resources
- `runtime/`: Core runtime (GS/Vulkan 1.3, ARM64 JIT + R5900 oracle, on-device ISO/ELF loader, VU, IPU, SPU2/NuStream, kernel/HLE, Mobile UI, touch overlay, ADB agent bridge)
- `runtime/src/rn/`: Native 3D/HUD/sky/sun renderer
- `runtime/shaders/`: GLSL shaders compiled into SPIR-V at Android build time
- `config/`: Symbol tables, overrides, and hooks
- `scripts/`: PowerShell helpers for Android builds & wireless ADB testing (`ac5_adb.ps1`, `recomp_ac5.ps1`)
- `third_party/imgui/` & `third_party/lua/`: Dear ImGui & Lua 5.4.9 (plus untracked `third_party/SDL3/` checkout required for Android builds)
- `mods/`: User mod directory & documentation
- `tools/`: Legacy upstream tooling (unused by default Android builds)

---

## Troubleshooting

- **Android build cannot find SDL3:** Clone SDL3 into `third_party/SDL3` (`release-3.4.x` branch).
- **Android NDK / `glslc` errors:** Ensure Android NDK `27.3.13750724`, CMake `3.22.1`, and `compileSdk 35` are installed in `%LOCALAPPDATA%\Android\Sdk`.
- **ISO not detected at startup:** Tap **Import ISO** on the Welcome Screen to select your NTSC-U (`SLUS-20851`) ISO via Android's file picker, or push `ac5.iso` to `/sdcard/Android/data/com.ac5recomp.android/files/ac5.iso` and tap **Re-scan Storage**.
- **Wireless ADB shows `offline` or `unknown host service` on Windows:** A third-party `adb.exe` (such as Iriun Webcam) may occupy port `5037`; run Android SDK `adb.exe -P 5038 nodaemon server` and pass `-ServerPort 5038` to `.\scripts\ac5_adb.ps1`.
- **Optional static AOT build fails looking for `generated/ps2_func_table.c`:** Only applies if `-Pps2Cleanroom=OFF` is passed explicitly; extract `SLUS_208.51` and run `.\scripts\recomp_ac5.ps1` first.

---

## Legal & Credits

- **Base Static Recompilation Project:** [sal063/Ace-Combat-5-Static-recompilation](https://github.com/sal063/Ace-Combat-5-Static-recompilation) (Apache License 2.0).
- **Trademark Notice:** *Ace Combat* is a trademark of Bandai Namco Entertainment. This unofficial project is not affiliated with or endorsed by Bandai Namco Entertainment. No copyrighted game files are included.
- **Third-Party Licenses:** Repository source code is released under the **Apache License 2.0** (see [LICENSE](LICENSE)). Dear ImGui is MIT licensed ([third_party/imgui/LICENSE.txt](third_party/imgui/LICENSE.txt)), Lua is MIT licensed ([third_party/lua/LICENSE.html](third_party/lua/LICENSE.html)), and SDL3 (fetched separately) is licensed under the zlib License.
