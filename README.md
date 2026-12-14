# Ace Combat 5: Static Recompilation — Unofficial Android Port (`arm64-v8a`)

Unofficial **Android (`arm64-v8a`)** port and mobile optimization fork of *Ace Combat 5: The Unsung War* (`SLUS-20851` NTSC-U), powered by **Vulkan 1.3 + SDL3 + Dear ImGui + Touch Overlay** alongside full Windows/Desktop parity.

> **Upstream Base Repository:** Built directly on **[sal063/Ace-Combat-5-Static-recompilation](https://github.com/sal063/Ace-Combat-5-Static-recompilation)** (Apache License 2.0). All credit for the original MIPS-to-C static recompiler (`tools/ps2recomp`), VU1 microprogram recompiler (`tools/vurecomp`), native renderer (`runtime/src/rn/`), HLE PS2 kernel/IOP/GS/SPU2 runtime, and Windows build goes to **sal063** and upstream contributors.

> **Legal Notice:** There is no copyrighted game code or asset data in this repository (`SLUS_208.51`, `ac5.iso`, and `generated/` are never included or committed). You must supply your own personal NTSC-U (`SLUS-20851`) disc image, and the recompiler builds the C sources locally on your machine.

The default Android build (`-DPS2_CLEANROOM=ON`) ships a lightweight `~6 MB` APK with zero bundled game binaries or copyrighted disc assets: at first launch, users import their own NTSC-U (`SLUS-20851`) ISO through the in-app **Import ISO** (Android SAF) flow or ADB, and the runtime extracts/validates the PS2 executable on-device and executes it via a native **ARM64 block-chained JIT** (`ps2_arm64_jit.c`) with persistent relocatable disk caching (`ac5_arm64_cache.bin`), while Desktop builds (`ac5`, `gsreplay`) continue using ahead-of-time C sources in `generated/` emitted by `tools/ps2recomp`. In both modes, the runtime handles GS (Vulkan), VU vector units / native VU1 (`rn_vp`), SPU2 + NuStream audio, MPEG2 IPU video, IOP modules, memory cards, and controllers. Aircraft, cockpit, terrain, ground objects, sky, and HUD elements render natively through Vulkan, with remaining screens emulated seamlessly through the GS path.

---

## Documentation Index

| Document | Purpose |
| :--- | :--- |
| [ANDROID_PORT.md](ANDROID_PORT.md) | Full Android build, ADB installation, controls, mobile Vulkan compatibility, and troubleshooting guide. |
| [ANDROID_PERF_PLAN.md](ANDROID_PERF_PLAN.md) | 6-phase mid-range mobile optimization roadmap and hardware A/B benchmark log (Mali-G615 & Adreno 732). |
| [ANDROID_PORT_PROGRESS.md](ANDROID_PORT_PROGRESS.md) | Engineering changelog, device verification telemetry, root-cause fixes, and checklist. |
| [AGENTS.md](AGENTS.md) | Repository architecture rules, compiler/parity invariants, and static-recomp safety guardrails. |
| [.agents/skills/ac5-android-adb-workflow/SKILL.md](.agents/skills/ac5-android-adb-workflow/SKILL.md) | Autonomous Android build, wireless ADB, synthetic input, and benchmark workflow guide. |

---

## Android Port Highlights (`arm64-v8a`)

- **Lightweight Zero-Asset Android Package & ARM64 JIT (`-DPS2_CLEANROOM=ON` Default):** Default Android builds produce an `~6 MB` APK with zero bundled PS2 binaries (`ps2_image.bin` absent), validate/extract `SLUS_208.51` directly from the user's ISO on-device, run a native **ARM64 block-chained JIT** backed by an R5900 differential oracle (`ps2_r5900_interp.c`) and persistent cache (`ac5_arm64_cache.bin`), and arm native VU1 programs (`rn_vp`). Optional static AOT Android builds remain available via `-Pps2Cleanroom=OFF`.
- **In-App ISO Picker (SAF) & Mobile-First Responsive UI:** Welcome Screen supports Android Storage Access Framework (**Import ISO**) plus automatic disc scanning (`ac5.iso`), landscape-only layouts (`COMPACT_LANDSCAPE` phones & `TABLET`), hardware cutout/gesture `WindowInsets` awareness, external gamepad auto-hide/resume, and an edge-anchored 9-cluster / 19-control touch engine (`L3`/`R3` included, 8-way D-Pad diagonal sweep, floating sticks, 4 ergonomic presets, plus a live WYSIWYG **Configure Touch Layout** editor).
- **Mobile GPU Vulkan 1.3 Compatibility:**
  - `NO_DUAL_SRC_BLEND` (`*_nodual.frag.spv`) single-source alpha fallback for GPUs without `dualSrcBlend` (e.g., ARM Mali-G615 MC6).
  - `NO_CLIP_DISTANCE` (`mesh_noclip.vert.spv`) non-clip vertex variant when `shaderClipDistance=0`.
  - Android portrait-native swapchain `preTransform` identity handling (`swap_identity_fallback`).
- **Mid-Range Memory, I/O & TBDR Optimizations (Phases 1–3 Complete):**
  - Thread-safe LRU texture slot & `VkImage` recycling (`VK_MAX_TEXTURES = 8,192` + Android exact-size soft-cap reuse) preventing late-stage texture exhaustion.
  - `-DNO_DISCARD` (`*_opaque.frag.spv`) fragment variants restoring hardware Early-Z / LRZ / FPK, `R16G16B16A16_SFLOAT` color-clip targets, transient `ov_comp` depth, `pread()` 2 MB VFS read-ahead cache, and `128 KB` chunked NuStream audio streaming.
  - Verified live in Stage 1 (Mission 1) at **100.0% real-time guest EE clock (`59.9 fields/s`, `0` dropped fields)** with `arm64-jit` + persistent cache active on both **Xiaomi Pad 7 (Adreno 732)** (`~52–53 fps` host display at `2x` internal res, slightly GPU-bound) and **Xiaomi 14T (Mali-G615 MC6)** (`~29–34 fps` GPU-bound at `2x` due to framebuffer self-reads and high draw count), alongside **12/12 PASS** multi-aspect UI audits. **(Very early development — GPU/display-rate optimizations ongoing.)**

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

## Windows / Desktop Build & Play (Upstream Guide)

Every change in this fork maintains Desktop (`ac5` and `gsreplay`) target parity.

### What you need

- **The game.** The US release, serial SLUS-20851, as an ISO or as the extracted disc files. Other regions won't work because the config files are tied to addresses in the US executable.
- **64-bit Windows** and a GPU with a Vulkan driver.
- **[MSYS2](https://www.msys2.org)**, for GCC and SDL3. In the MSYS2 UCRT64 shell run:

  ```powershell
  pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-sdl3 mingw-w64-ucrt-x86_64-pkgconf
  ```

  It has to be GCC 15 or newer. The generated code relies on guaranteed tail calls (`[[gnu::musttail]]`), and with an older compiler you get a CMake warning and an exe that can run out of stack.
- **CMake** 3.20 or newer, and **Ninja** (`pip install ninja` is the easiest way to get it).
- **The [Vulkan SDK](https://vulkan.lunarg.com)**. The build uses its `glslc` to compile the shaders.
- **Python 3.** Only the standard library is used, there's nothing to pip install.

### Step 1: get the executable off the disc

The recompiler only needs one file from the disc, `SLUS_208.51`, which is the game's main executable. It's in the root of the ISO. Mount the ISO in Explorer (double-click it) or open it with 7-Zip, and copy that file somewhere.

Make sure it's the right one before going any further:

```powershell
Get-FileHash .\SLUS_208.51 -Algorithm SHA256
```

You should get:

```
C3594227605307806592416DBD723BF5771952E279EE281A40DA305426667385
```

The file should also be exactly 3,634,092 bytes. If the hash doesn't match, stop here. You've got a different region or a modified executable, and the recompile won't line up with the config files.

Keep the ISO around. The executable is just the code; the game still loads its models, textures, sound, and movies off the disc while you play.

### Step 2: set up a terminal

Everything from here on is PowerShell, run from the root of this repo. Put MSYS2's UCRT64 `bin` folder at the front of your PATH first, so CMake can find `gcc` and `pkg-config`:

```powershell
$env:PATH = "C:\msys64\ucrt64\bin;$env:PATH"
```

That only applies to the window you're in. Change the path if MSYS2 isn't installed in `C:\msys64`. If you only just installed the Vulkan SDK, open a new terminal so it picks up the `VULKAN_SDK` variable.

### Step 3: recompile

```powershell
$env:PYTHONPATH = "tools"
python -m ps2recomp "C:\path\to\SLUS_208.51" -o generated `
    --ida-db config/ida_db.json `
    --ida-seeds config/ida_seeds.json `
    --symbols config/sdk_symbols.json `
    --symbols config/manual_symbols.json `
    --overrides config/overrides.json `
    --hooks config/hooks.json
```

*(On Windows you can also run `.\scripts\recomp_ac5.ps1 -ElfPath "C:\path\to\SLUS_208.51"`.)*

This takes about 15 seconds, and the last line should be:

```
emitted 10742 functions into 43 files in 15.0s
```

That gives you a `generated/` folder of about 50 MB:

- `ps2_code_0000.c` through `ps2_code_0042.c`: the recompiled functions
- `ps2_func_table.c` and `ps2_funcs.h`: the address-to-function table the runtime dispatches through
- `ps2_symbols.c`: names for the functions that have one
- `ps2_image.bin`: the executable's memory image, which the runtime loads at startup (`ps2_image.c` just records where it goes and how big it is)

Use all of those flags (the overrides and hooks are required for SIF RPC, CDVD, pads, and native handlers in `runtime/src/ps2_hle_*.c`). Add `--comments` if you want the original MIPS instructions written next to each line.

### Step 4: build

```powershell
cmake -S . -B build/gcc -G Ninja -DCMAKE_BUILD_TYPE=Release `
    -DCMAKE_C_COMPILER=C:/msys64/ucrt64/bin/gcc.exe `
    -DCMAKE_CXX_COMPILER=C:/msys64/ucrt64/bin/c++.exe
cmake --build build/gcc
```

The shaders get compiled into a `shaders` folder right next to `ac5.exe`, and that's where the game looks for them. Build time is typically 3 to 5 minutes on a multi-core CPU because each generated file is one large C function.

When it's done you'll have:

- `build/gcc/ac5.exe`: the game
- `build/gcc/shaders/`: the compiled shaders
- `build/gcc/gsreplay.exe`: a dev tool that replays graphics captures, not needed to play

### Step 5: play

Still in the repo root:

```powershell
.\build\gcc\ac5.exe --data generated --disc "C:\path\to\Ace Combat 5 - The Unsung War (USA) (En,Ja).iso" --watchdog 0
```

- `--data` is the folder that has `ps2_image.bin` in it, so `generated`.
- `--disc` takes the ISO or a folder with the extracted disc.
- `--watchdog 0` switches the watchdog off so the runtime doesn't exit during long pauses.

If you start `ac5.exe` outside that terminal, copy `SDL3.dll` and `libwinpthread-1.dll` from `C:\msys64\ucrt64\bin` into `build\gcc` next to `ac5.exe`.

Where your files are stored:

- Saves go to `saves/` inside your launch directory (set `PS2_SAVE_DIR` to override). These use this runtime's own format, not PCSX2 memory cards.
- Settings are saved to `ac5_settings.ini`.
- Compiled graphics pipelines are cached in `ac5_pipelines.cache` and `ac5_pipelines.keys`.

### Controls (Desktop)

Controllers go through SDL, so anything SDL recognizes as a gamepad works automatically.

Keyboard defaults (rebindable via **F4** Settings Menu):

| PS2 | Keyboard |
| --- | --- |
| D-pad | Arrow keys |
| Cross, Circle, Square, Triangle | X, S, Z, A |
| L1, R1 | Q, E |
| L2, R2 | 1, 3 |
| Left stick | Numpad 8, 4, 2, 6 (`W` also works for up) |
| Start, Select | Enter, Right Shift |

- **F4**: Toggle settings menu
- **F11** / **Alt+Enter**: Toggle fullscreen
- **Esc**: Quit (or close settings menu)
- **F6–F10**: Debugging hotkeys (captures / draw trace / state dump)

---

## Mods

Mods go in a `mods/` folder in your launch directory, one folder per mod. See `mods/README.md` for full details and `runtime/include/ac5mod.h` for the documented Lua API.

A mod can:

- Replace files, including files inside `DATA.PAC`, under `files/`
- Adjust named tuning parameters with `params.txt`
- Apply data-only `.pnach` patches
- Run Lua scripts that hook game functions, read/write RDRAM, and rewrite pad input
- Run native C/C++ plugins when `mod.toml` sets `native = true`

Set `PS2_NO_MODS=1` to disable mods for troubleshooting, or `PS2_MOD_DIR` to load mods from a custom path. Use `python -m modkit export_names` / `extract` (`PYTHONPATH=tools`) and `python tools/make_test_mods.py` for disc-derived mod tooling.

---

## Optional: Recompile VU1 Microprograms

Native rendering (`runtime/src/rn/`) replaces the common 3D VU1 programs directly; the remaining programs are interpreted or can be recompiled with `tools/vurecomp`:

1. Record with `$env:PS2_VU_CENSUS = "1"` during gameplay -> writes `out\vu_programs\`.
2. Generate C include:
   ```powershell
   Remove-Item Env:PS2_VU_CENSUS
   $env:PYTHONPATH = "tools"
   python -m vurecomp --programs out/vu_programs -o generated/ps2_vu1_progs.inc
   ```
3. Touch `runtime\src\ps2_vu.c` (`(Get-Item runtime\src\ps2_vu.c).LastWriteTime = Get-Date`) and rebuild.

---

## Repository Layout

- `android/`: Android Gradle / Kotlin-free `SDLActivity` Java wrapper (`AC5Activity.java`), manifest, and resources
- `runtime/`: Console runtime (GS/Vulkan, VU, IPU, SPU2/NuStream, kernel/HLE, UI, touch overlay, ADB agent bridge)
- `runtime/src/rn/`: Native 3D/HUD/sky/sun renderer
- `runtime/shaders/`: GLSL shaders compiled into SPIR-V at build time
- `tools/ps2recomp/` & `tools/vurecomp/`: MIPS and VU1 static recompilers
- `tools/modkit/`: `DATA.PAC` extraction and name tools
- `config/`: IDA exports, symbol tables, overrides, and hooks
- `scripts/`: PowerShell helpers for Windows (`recomp_ac5.ps1`, `ac5_adb.ps1`, `live_patch.ps1`)
- `third_party/imgui/` & `third_party/lua/`: Dear ImGui & Lua 5.4.9 (plus untracked `third_party/SDL3/` checkout for Android)
- `mods/` & `tests/mods/`: Mod directory and mod-layer test fixtures
- `generated/`: Local recompiler output (gitignored)

---

## Troubleshooting

- **CMake says `Cannot find source file: .../generated/ps2_func_table.c`:** Run the recompiler step (`recomp_ac5.ps1` / `ps2recomp`) first.
- **Android build cannot find SDL3:** Clone SDL3 into `third_party/SDL3` (`release-3.4.x` branch).
- **CMake can't find Vulkan, `sdl3`, or `glslc` (Desktop):** Verify MSYS2 UCRT64 `bin` is in `PATH` and `VULKAN_SDK` is set in a fresh terminal.
- **Compiler warns `no musttail attribute`:** Upgrade to GCC 15+ (Desktop) or Android NDK r27+ / Clang 18+ (Android).
- **`vk: cannot open shader`:** Keep the compiled `shaders/` directory next to `ac5.exe` (or set `PS2_SHADER_DIR`).
- **`WATCHDOG: the guest delivered no field for 10 seconds`:** Pass `--watchdog 0` on Desktop.

---

## Supported Launchers

This port includes integration metadata and save-sync compatibility for compatible frontends/launchers:

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

---

## Legal & Credits

- **Base Static Recompilation Project:** [sal063/Ace-Combat-5-Static-recompilation](https://github.com/sal063/Ace-Combat-5-Static-recompilation) (Apache License 2.0).
- **Trademark Notice:** *Ace Combat* is a trademark of Bandai Namco Entertainment. This unofficial project is not affiliated with or endorsed by Bandai Namco Entertainment. No copyrighted game files are included.
- **Third-Party Licenses:** Repository source code is released under the **Apache License 2.0** (see [LICENSE](LICENSE)). Dear ImGui is MIT licensed ([third_party/imgui/LICENSE.txt](third_party/imgui/LICENSE.txt)), Lua is MIT licensed ([third_party/lua/LICENSE.html](third_party/lua/LICENSE.html)), and SDL3 (fetched separately) is licensed under the zlib License.
