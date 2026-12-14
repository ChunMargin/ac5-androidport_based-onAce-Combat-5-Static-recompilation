---
name: ac5-android-adb-workflow
description: >-
  Autonomous Android development, building, ADB debugging, live monitoring,
  synthetic DualShock 2 input injection, and multi-aspect UI/Touch layout
  auditing workflow for the Ace Combat 5 Android static recompilation port.
  Use whenever building the Android APK, editing Android UI or touch controls,
  debugging runtime/Vulkan/audio issues, or interacting with a connected
  Android device via ADB.
---

# AC5 Android Autonomous Development, Debugging & ADB Monitoring Workflow

This skill defines the standard operating procedure for developing, building, deploying, monitoring, and auditing the **Ace Combat 5 (`SLUS-20851`) Android (`arm64-v8a`)** port autonomously via ADB.

---

## 1. Prerequisites & Environment Rules

- **PowerShell 5.1 Only:** Do NOT chain commands with `&&` or `||`. Use `;` and check `$LASTEXITCODE`.
- **Windows Port-5037 Conflict Avoidance:** If a third-party `adb.exe` (such as Iriun Webcam) hijacks TCP port `5037` and breaks Wireless Debugging (`error: unknown host service` or `offline` devices), pass `-ServerPort 5038` to `.\scripts\ac5_adb.ps1` (and ensure Android SDK `%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe -P 5038 nodaemon server` is running).
- **Use Unified CLI (`scripts/ac5_adb.ps1`):** Do NOT hardcode Wireless ADB IP/ports or run raw blocking `adb logcat`. Always use `.\scripts\ac5_adb.ps1`, which automatically:
  1. Uses `-Device <serial>` or `$env:AC5_ADB_DEVICE` if specified.
  2. Selects an online device from `adb devices`.
  3. Auto-discovers Android 11+ Wireless Debugging endpoints via `adb mdns services` (`_adb-tls-connect._tcp`) and runs `adb connect`.
  4. Falls back to `out/last_adb_device.txt`.
  5. Wraps `adb` stderr safely under `$ErrorActionPreference = "Stop"`.

---

## 2. Build, Deploy & Verify Cycle

When C/C++ runtime, shaders, or Java files change:

```powershell
.\scripts\ac5_adb.ps1 build-deploy -Release -Launch
```

- **Flags:**
  - `-Release`: Builds `android\app\build\outputs\apk\release\app-release.apk` (optimized native `-O2/-O3/-O1`, `isDebuggable=true` so `AGENT_CMD` and logcat remain active).
  - Omit `-Release` for Debug APK (`app-debug.apk`).
  - Add `-Stub` when testing without `generated/` (`-Pps2AndroidStub=ON`).
- **Verify:** `-Launch` force-stops, starts `com.ac5recomp.android/.AC5Activity`, polls `AGENT_CMD status`, and prints live JSON (`pid`, `ui_mode`, `vblank_fields`, `viewport`).

---

## 3. Synchronous Agentic ADB Bridge (`AGENT_CMD`)

Because Vulkan/ImGui renders without Android `View` nodes, `AC5Activity.java` exposes a debuggable-only `BroadcastReceiver` (`com.ac5recomp.android.AGENT_CMD`) backed by `ps2_android_agent.cpp` on the SDL/Vulkan render thread (`<= 800 ms` bounded wait, zero ANR risk).

### Send Any Live Command
```powershell
.\scripts\ac5_adb.ps1 cmd "status"
.\scripts\ac5_adb.ps1 ui-dump
```

### Complete `AGENT_CMD` Reference

| Category | Command | Purpose |
| :--- | :--- | :--- |
| **Telemetry** | `ping` / `status` | Returns JSON: `pid`, `ui_mode`, `tab`, `waiting_for_disc`, `vblank_fields`, `host_fps`, `internal_scale`, `viewport`, `reloads`. |
| **Perf Bench** | `perf start [phases\|nophases]` / `perf snapshot` / `perf stop` | Controls live CPU phase (`cntvct_el0`), `gfxq`, `vu1`, `vk-speed`, `gpu-speed` timestamps, and `/proc/self/status` memory counters; also writes `<external>/agent_perf.json`. |
| **Introspection** | `ui dump` | Returns full `status` + `validation` (`valid`, `overlap_count`, `out_of_bounds_count`, `overlaps`, `oob`) + all 9 `clusters` + all 19 `controls` (`cx,cy,hw,hh,visible,held`), and writes `/sdcard/Android/data/com.ac5recomp.android/files/agent_state.json`. |
| **UI Mode & Menu** | `ui mode <game\|settings\|touch_editor>` | Switches UI mode directly without guessing screen tap coordinates. |
| | `menu open` / `menu close` / `menu toggle` / `menu tab <0..4>` | Controls Mobile Settings tabs (`0=Quick, 1=Display, 2=Graphics, 3=Touch, 4=Gamepad`). |
| **Viewport Sim** | `viewport <w> <h> [dpi]` / `viewport reset` | Simulates another device resolution/aspect/cutout on the connected hardware; always `viewport reset` when done. |
| **Touch Config** | `touch on\|off` / `touch opacity <0.15..0.95>` / `touch scale <0.65..1.45>` | Adjusts overlay visibility, transparency, and global scale (`touch_layout.ini` auto-saves). |
| | `touch floating <0\|1>` / `touch diagonal <0\|1>` | Toggles floating stick origin and 8-way D-Pad diagonal sweep. |
| | `touch preset <default\|dogfight\|claw\|compact\|0..3>` | Applies an ergonomic preset. |
| | `touch editor <open\|save\|cancel>` / `touch select <cluster>` | Opens/saves/cancels **Configure Touch Layout** and selects a cluster (`lstick`, `rstick`, `dpad`, `face`, `lshoulder`, `rshoulder`, `system`, `l3`, `r3`). |
| | `touch set <cluster> <ox> <oy> [scale] [spread] [visible]` | Sets exact `u`-unit offset, per-cluster scale, spread, and visibility. |
| | `touch mirror <cluster>` / `touch reset [cluster]` / `touch save` / `touch reload` | Mirrors L/R pairs, resets a cluster or entire layout, or saves/reloads `touch_layout.ini`. |
| **Pad Injection** | `pad press <action> [ms]` | Injects synthetic DualShock 2 button press (`start, select, cross/x, circle/o, triangle/t, square/s, up, down, left, right, l1, r1, l2, r2, l3, r3`). |
| | `pad stick <left\|right> <x> <y> [ms]` | Deflects stick (`-1.0..1.0`) for `ms` milliseconds (`20..10000`). |
| | `pad clear` | Immediately releases all synthetic pad overrides. |
| **Runtime** | `preset <0..3>` / `fps on\|off` / `rescan` / `reload` | Switches graphics preset (`0=Low..3=Ultra`), FPS HUD, triggers ISO rescan, or forces `ui_theme.ini` + `touch_layout.ini` reload. |

---

## 4. JSON-Only UI Auditing & Live Hot-Patch Workflow

Never tune UI layouts blindly or capture routine menu screenshots:

1. **Automated Multi-Aspect Structural Audit (4 Landscape Form Factors × 3 Modes):**
   ```powershell
   .\scripts\ac5_adb.ps1 audit-ui
   ```
   Checks `native`, `phone_20_9` (`2400x1080 @ 3.0`), `phone_16_9` (`1920x1080 @ 3.0`), and `foldable_4_3` (`2208x1840 @ 2.75`) across `game`, `settings`, and `touch_editor`. Verifies `overlap_count == 0` and `out_of_bounds_count == 0`, then automatically resets `viewport reset` and `ui mode game`.
2. **Screenshots Only When Requested or Triaging Rendering Artifacts:**
   Do NOT capture menu/UI screenshots as part of regular checks. Only use `.\scripts\ac5_adb.ps1 screenshot -OutFile out/screen.png` (or `-CaptureScreenshots`) when explicitly requested by the user or investigating a visual rendering glitch.
3. **Theme / Settings Hot-Patch Without Recompiling:**
   Edit `out/ui_theme.ini` or `out/touch_layout.ini` locally and push:
   ```powershell
   .\scripts\live_patch.ps1 -Theme out/ui_theme.ini
   ```

---

## 5. Autonomous Input & Gameplay Navigation

- **Tap an On-Screen Control by Name (Uses `ui dump` Exact Coordinates):**
  ```powershell
  .\scripts\ac5_adb.ps1 tap-control -Control MENU
  .\scripts\ac5_adb.ps1 tap-control -Control R1 -DurationMs 600
  ```
- **Navigate PS2 Menus / Test Flight Controls Deterministically (No Touch Needed):**
  ```powershell
  .\scripts\ac5_adb.ps1 pad "press start 150"
  .\scripts\ac5_adb.ps1 pad "press cross 150"
  .\scripts\ac5_adb.ps1 pad "stick left -0.7 0.2 800"
  ```

---

## 6. Runtime Monitoring & Crash Triage

- **Automated CPU/GPU/Memory A/B Benchmarking:**
  ```powershell
  .\scripts\ac5_adb.ps1 bench -Seconds 10 -OutFile out/bench.json
  .\scripts\ac5_adb.ps1 bench -Seconds 10 -NoPhases -ServerPort 5038
  ```
- **Non-Blocking Logcat Tail:**
  ```powershell
  .\scripts\ac5_adb.ps1 logcat -Lines 150
  ```
- **Noisy-ROM Filtering (e.g., HyperOS):** `adb logcat -d -t <N>` truncates the global system log buffer before tag filtering, which can hide `AC5Recomp` output. For reliable PID-scoped and crash logs, run:
  ```powershell
  adb logcat -d --pid=<pid> -s AC5Recomp:* AC5Agent:*
  adb logcat -d -b crash -t 80
  ```
- **What Healthy Telemetry Looks Like:**
  - `alive: vblank pump at field ... -- 59.9 fields/s ... 0 dropped, guest clock at 100% of real time`
  - `alive: present #... closed=0`
  - `vk: features: dualSrcBlend=... shaderClipDistance=... wideLines=... largePoints=...`
  - `vk: ... pipelines (... cache on)`
- **Triage Checklist:**
  - App missing ISO (`waiting_for_disc=true`): push ISO to `/sdcard/Android/data/com.ac5recomp.android/files/ac5.iso` and run `.\scripts\ac5_adb.ps1 cmd "rescan"`.
  - Swapchain / surface black screen or rotated frame after startup/backgrounding: inspect `vk: swapchain ... preTransform=...` and lines around `DID_ENTER_FOREGROUND` / `destroy_swapchain_and_surface`.
  - GPU driver shader crash (`SIGSEGV` / `SIGABRT` inside `vkCreateGraphicsPipelines`): inspect `vk: features:` and the last `vk: pipe[...]` line, pull `DEBUG` tombstone lines via `logcat` / `-b crash`, and match offsets against `android/app/build/intermediates/cxx/.../obj/arm64-v8a/libmain.so` using NDK `llvm-addr2line`.
