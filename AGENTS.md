# AGENTS.md — Ace Combat 5 Android Port Rules

Always-on repository rules for AI agents operating in this workspace (`ac5-androidport_based-onAce-Combat-5-Static-recompilation`).

---

## 1. Project Identity & Core Constraints

- **Target & Android-Only Repository Scope (Hard Rule):**
  - This fork is **exclusively for Android (`arm64-v8a`)** using **Vulkan 1.3 + SDL3 + Dear ImGui + Touch Overlay**.
  - **NO Desktop Support / NO Parity Roadmap:** There are **zero** Windows, Linux, macOS, or AppImage targets in scope, **no** Desktop parity requirements, and **no plans** to implement or maintain Desktop features. Users or contributors looking for Windows/Desktop builds must use upstream [sal063/Ace-Combat-5-Static-recompilation](https://github.com/sal063/Ace-Combat-5-Static-recompilation).
  - **Do NOT Implement Desktop Work:** Never add or modify Desktop code, Desktop launcher manifests (`recomplauncher.json`), Desktop user-data/AppImage path routing, or `ac5`/`gsreplay` changes. Every integration (for example, Android-only RecompLauncher save-sync via `RecompSaveDoor`), UI change, shader fix, and optimization must target **Android (`arm64-v8a`) only**.
  - Default Android builds compile with `-DPS2_CLEANROOM=ON` (`ps2_cleanroom.c` on-device ISO/ELF extraction, `ps2_r5900_interp.c` R5900 oracle, and `ps2_arm64_jit.c` native ARM64 JIT with `ac5_arm64_cache.bin`), bundling zero copyrighted game binaries. Optional static AOT A/B builds use `-Pps2Cleanroom=OFF`.
- **Compiler & Language Rules (`CMakeLists.txt`):**
  - C sources compile as **C23**; C++ sources compile as **C++17 with `-fno-exceptions -fno-rtti`** and `-Wall -Wextra`.
  - Never use C++ exceptions (`try`/`catch`/`throw`), `dynamic_cast`, or `typeid`.
  - Headers included by C files (`ps2_android.h`, `ps2_ui.h`, `ps2_touch.h`, `ps2_android_agent.h`) MUST remain valid C23 inside `#ifdef __cplusplus extern "C" { #endif`.
- **Inherited Upstream Code Guardrail:**
  - Inherited desktop source files/branches from upstream remain in the tree solely as legacy base code — do not expand, test, or route Android integrations into Desktop codepaths. Keep Android additions cleanly gated behind `#ifdef __ANDROID__` where shared runtime C/C++ files are built by Gradle/CMake.
  - Never modify `third_party/` (`SDL3`, `imgui`, `lua`).
- **Static Recompilation Build & Debug Guardrails:**
  - **Never Clean the Build:** Never run `--clean-first`, `--target clean`, or delete `android/app/.cxx/`; always rely on incremental Ninja builds.
  - **Never Edit or Wildcard-Scan `generated/`:** Recompiled guest C files (`ps2_code_*.c`) and generated headers are read-only outputs of `tools/ps2recomp`.
  - **Avoid Editing Shared Guest Headers (`ps2_runtime.h`, `ps2_mmi.h`, `ps2_vu0.h`):** Editing them triggers a multi-minute rebuild of all 43 generated files; prefer narrow runtime headers (such as `ps2_perf.h`) or batch unavoidable changes cleanly.
  - **Three-Strike Circuit Breaker:** After 2 failed fix attempts on the same runtime/Vulkan/build issue, stop and re-read exact source lines and logs/tombstones; on strike 3, stop guessing and analyze with the user.
- **Legal & Git Hygiene:**
  - NEVER commit, stage, or distribute copyrighted assets or local outputs: `generated/`, `ps2_image.bin`, `SLUS_208.51`, `*.iso`, `*.apk`, or `out/`.
- **Documentation & Codebase Language Policy:**
  - All repository documentation (`*.md`), source comments, skills, scripts, and commit messages MUST be written in **English**.
  - Non-English languages are strictly for interactive chat with the user.

---

## 2. Shell & Environment Rules (Windows)

- **Shell:** Windows PowerShell 5.1 (`run_command`). Never use `&&` or `||`; use `;` and check `$LASTEXITCODE`.
- **ADB Error Handling:** `adb.exe` writes informational messages and connection errors to `stderr`. Always run ADB through `.\scripts\ac5_adb.ps1` (or temporarily wrap `$ErrorActionPreference = "Continue"` around raw `adb` calls).
- **Java / Android Toolchain:**
  - JDK 21: `C:\Program Files\Eclipse Adoptium\jdk-21.0.13.10002-hotspot`
  - Android SDK: `%LOCALAPPDATA%\Android\Sdk` (`compileSdk 35`, `minSdk 29`, `ndk 27.3.13750724`, `cmake 3.22.1`)
  - Prefer `.\scripts\ac5_adb.ps1 build-deploy -Release -Launch` (auto-sets `JAVA_HOME`, builds `app-release.apk` with `-O2/-O3/-O1`, installs, launches, and verifies `status` JSON).

---

## 3. UI & Touch Architecture Map

Do not re-introduce monolithic UI code or device-specific hardcoded pixel layouts. Respect the clean module boundaries:

| Module | Responsibility |
| :--- | :--- |
| [AC5Activity.java](android/app/src/main/java/com/ac5recomp/android/AC5Activity.java) | Android `SDLActivity`, immersive bars, cutout/gesture `WindowInsets` JNI forwarding (`nativeSetSafeInsets`), SAF `ACTION_OPEN_DOCUMENT` ISO picker, `RECOMPLAUNCHER=1` intent forwarding, and debuggable-only `AGENT_CMD` `BroadcastReceiver` (`nativeAgentCommand`). |
| [RecompSaveDoor.java](android/app/src/main/java/com/recomplauncher/savedoor/RecompSaveDoor.java) | Android-only RecompLauncher verified save-sync `ContentProvider` serving `{external}/saves`. |
| [ps2_android.c](runtime/src/ps2_android.c) | Internal/external storage paths, ISO/SAF FD discovery, atomic safe-area insets, setup overlay state, and 8 MB stack pthread helper. |
| [ps2_cleanroom.c](runtime/src/ps2_cleanroom.c) | On-device ISO/ELF extractor, SHA-256 verification, ELF segment loader (`ac5_image_cache.bin`), and HLE override/hook dispatcher (`-DPS2_CLEANROOM`). |
| [ps2_r5900_interp.c](runtime/src/ps2_r5900_interp.c) | R5900 EE interpreter (CPU, MMI, COP0, COP1 FPU, COP2 VU0) used as the differential oracle and JIT helper/fallback engine. |
| [ps2_arm64_jit.c](runtime/src/ps2_arm64_jit.c) | Native ARM64 block-chained JIT compiler ([ps2_arm64_emit.h](runtime/include/ps2_arm64_emit.h)), W^X `mmap`/`mprotect` arena, differential self-test, and relocatable disk cache (`ac5_arm64_cache.bin`). |
| [ps2_ui.cpp](runtime/src/ps2_ui.cpp) | Explicit UI state machine (`ps2_ui_mode`: `GAME`, `SETUP`, `SETTINGS`, `TOUCH_EDITOR`), shared Dear ImGui widgets, setup overlay, and strict event consumption. |
| [ps2_ui_mobile.cpp](runtime/src/ps2_ui_mobile.cpp) | Android breakpoint-driven Mobile UI (`TABLET`, `COMPACT_LANDSCAPE`, landscape-only), `ui_theme.ini` live parser, `SimViewport`, and typography-scaled controls. |
| [ps2_touch.cpp](runtime/src/ps2_touch.cpp) | Edge-anchored isotropic `responsive_v3` 9-cluster touch engine (incl. `L3`/`R3`), presets, floating sticks, 8-way D-Pad diagonal sweep, sticky hold hysteresis, and WYSIWYG **Configure Touch Layout** editor. |
| [ps2_android_agent.cpp](runtime/src/ps2_android_agent.cpp) | Synchronous JNI `AGENT_CMD` JSON mailbox, render-thread ticker (`ps2_agent_tick()`), `ui dump` + layout validation serializer, and synthetic DualShock 2 pad injector. |

### Non-Negotiable UI Design Invariants
1. **No Static Pixel Positions:** All touch clusters use edge-anchored isotropic thumb units (`u`) inside the hardware safe-area `[safe_l, safe_t, safe_r, safe_b]`.
2. **Never Poll Inside `ps2_ui_draw()`:** Hot-patch polling and `AGENT_CMD` execution belong in `ps2_agent_tick()` inside `pump_events()`, NEVER inside Vulkan render functions.
3. **Never Lock Out Settings:** `MENU` button visibility and `Back` / `F4` handling must always remain accessible; `ps2_ui_event()` must consume events when not in `GAME` mode.
4. **Typography-Proportional Controls:** Interactive button/header/nav heights must scale with `ps2_cfg.ui_scale * theme.font_scale` so text never overflows at `1.85x`.

---

## 4. Mandatory Autonomous ADB & Verification Loop

When modifying Android UI, Touch Overlay, Vulkan rendering, or runtime behavior:

1. **Read the Project Skill First:** Load `.agents/skills/ac5-android-adb-workflow/SKILL.md` for full CLI flags, `AGENT_CMD` commands, and multi-aspect audit procedures.
2. **JSON & Telemetry-Driven Verification (No Regular Screenshots):**
   - Dear ImGui + Touch Overlay render inside Vulkan, so Android Accessibility (`uiautomator` / `android layout`) sees zero elements.
   - Always inspect UI state, exact control coordinates, and overlaps via `.\scripts\ac5_adb.ps1 ui-dump` or `.\scripts\ac5_adb.ps1 audit-ui` (JSON-only).
   - When optimizing CPU, memory, or Vulkan 3D rendering, measure A/B telemetry and memory via `.\scripts\ac5_adb.ps1 bench` (`AGENT_CMD perf start/snapshot/stop`).
   - Do NOT capture menu/UI screenshots during regular verification workflows; use `.\scripts\ac5_adb.ps1 screenshot` + `read_file` ONLY when explicitly requested by the user or when diagnosing a specific visual rendering bug.
3. **Simulated Viewport Cleanup:** Any command or script that switches `viewport <w> <h> [dpi]` MUST restore `viewport reset` and `ui mode game` inside a `finally` block.
4. **Non-Blocking Logcat:** Never run bare blocking `adb logcat`. Always pass `-d -t <N>` (or `.\scripts\ac5_adb.ps1 logcat`).
5. **No Unverified Claims:** Never report an APK build, ADB action, or runtime/UI change as working unless you executed it after your final edit and directly observed the passing build, ADB, or JSON telemetry output.
