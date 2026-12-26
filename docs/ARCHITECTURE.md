# AeroEE Android Runtime — Architecture Reference

Canonical orientation document for contributors working on **`ChunMargin/aeroee-android`**. Read this before grepping across `runtime/` to locate owning modules, thread boundaries, hook registries, shader variants, cache schemas, and known footguns.

For build/ADB commands, see [ANDROID_PORT.md](ANDROID_PORT.md). For GPU/CPU benchmark history, see [ANDROID_PERF_PLAN.md](ANDROID_PERF_PLAN.md) and [ANDROID_PORT_PROGRESS.md](ANDROID_PORT_PROGRESS.md).

---

## 1. Scope & Core Architectural Invariants

- **Target:** Exclusively **Android (`arm64-v8a`)**, `compileSdk 35`, `minSdk 29` (Android 10+), **Vulkan 1.3 + SDL3 + Dear ImGui + Touch Overlay**. There is no Desktop (`ac5` / `gsreplay`) target or parity roadmap in this repository.
- **Default Execution Mode (`-DPS2_CLEANROOM=ON`):** Zero bundled game binaries or `generated/` guest C sources. Extracts and SHA-256-verifies `SLUS_208.51` (NTSC-U) from the user's ISO/CHD on-device, executes via the native **ARM64 block-chained JIT** (`ps2_arm64_jit.c`) backed by the R5900 differential oracle (`ps2_r5900_interp.c`), and compiles with **`PS2_NO_MODS=1`** (Lua/mod loaders stripped). Optional static AOT builds use `-Pps2Cleanroom=OFF`.
- **Language & Compiler Rules (`CMakeLists.txt`):**
  - C sources compile as **C23**; C++ sources compile as **C++17** with `-fno-exceptions -fno-rtti`, `-fno-strict-aliasing`, `-fwrapv`, `-Wall -Wextra`.
  - Never use C++ exceptions, `dynamic_cast`, or `typeid`.
  - Headers included by C files (`ps2_android.h`, `ps2_ui.h`, `ps2_touch.h`, `ps2_cam_touch.h`, `ps2_gyro.h`, `ps2_menu_touch.h`, `ps2_mc_import.h`, `ps2_android_agent.h`) must remain valid C23 inside `#ifdef __cplusplus extern "C" { #endif`.
- **Build Guardrails:** Never clean the build (`--clean-first`, `--target clean`, deleting `android/app/.cxx/`). Never modify `third_party/` or `generated/`.

---

## 2. Build Matrix, Gradle Variants & Compilation Hotspots

Configured in [android/app/build.gradle.kts](../android/app/build.gradle.kts) and [CMakeLists.txt](../CMakeLists.txt).

### Gradle `buildTypes`

| Variant | `isDebuggable` | `AGENT_ENABLED` | Output APK | `ac5_adb.ps1` Flag | Use Case |
| :--- | :---: | :---: | :--- | :--- | :--- |
| `debug` | `true` | `true` | `app-debug.apk` | *(default)* | Debug symbols, JDWP, `AGENT_CMD` |
| `benchmark` | `false` | `true` | `app-benchmark.apk` | `-Release` | Optimized `-O2/-O3/-O1` with live `AGENT_CMD` & `PS2_REPLAY_*` telemetry |
| `release` | `false` | `false` | `app-release.apk` | `-PureRelease` / CI | Production signed APK (`AGENT_CMD` and replay extras disabled) |

> **Version & Signing Overrides:** `-Pps2VersionCode=<int>` / `AC5_VERSION_CODE`, `-Pps2VersionName=<str>` / `AC5_VERSION_NAME`, and `ANDROID_KEYSTORE_{PATH,PASSWORD}` / `ANDROID_KEY_{ALIAS,PASSWORD}`. Automated builds run via [.github/workflows/android-release.yml](../.github/workflows/android-release.yml) with pinned `SDL3` (`7de38f2d`) and `libchdr` (`72db1971`).

### CMake Options

- `PS2_CLEANROOM` (Gradle default `ON` unless `ps2AndroidStub=ON`): builds `ps2_cleanroom.c`, `ps2_r5900_interp.c`, `ps2_arm64_jit.c`, defines `PS2_CLEANROOM=1 PS2_NO_MODS=1`, removes `ps2_lua.c`, `ps2_mod.c`, `ps2_modapi.c`, `ps2_patch.c`, `ps2_params.c`, and omits `lua54`. Removes any stale `ps2_image.bin` from APK assets.
- `PS2_ANDROID_STUB` (`-Pps2AndroidStub=ON`): smoke-test stub (`ps2_stub_gen.c`) when `generated/` is absent.
- `PS2_ENABLE_CHD=1`: auto-enabled when `third_party/libchdr/CMakeLists.txt` exists; compiles `chdr-static` (`-O3 -w`, `WITH_SYSTEM_ZLIB=ON`, bundled `chdr-lzma` & `zstd`) and `runtime/src/ps2_chd.c` (`-O3`).
- `PS2_DIAG` (default `OFF`): compiles guest-store watch and entry histogram checks (do not enable for perf runs).

### Compilation Cost & Hotspots

- **`-O3` Sources (`HOT_SOURCES` + clean-room/CHD):** `ps2_vu.c`, `ps2_gs.c`, `ps2_hw.c`, `ps2_ipu.c`, `ps2_video.c`, `ps2_gfxq.c`, `ps2_spu2.c`, `ps2_nustream.c`, `ps2_r5900_interp.c`, `ps2_arm64_jit.c`, `ps2_chd.c`.
- **Rebuild Cost Warning:** Editing `runtime/include/ps2_runtime.h`, `ps2_mmi.h`, or `ps2_vu0.h` triggers a full rebuild of the runtime (and all 43 `generated/ps2_code_*.c` files under `-Pps2Cleanroom=OFF`). Prefer narrow headers such as `ps2_perf.h`, `ps2_aspect.h`, or `ps2_android.h`.

---

## 3. System Topology, Boot Lifecycle & Threading Model

```mermaid
flowchart TD
    UI["1. Android UI / Main Thread\nAeroActivity.java, UpdateChecker (daemon),\nRecompSaveDoor, WindowInsets, DisplayListener,\nSAF ISO/Save Pickers, AGENT_CMD Receiver"]
    RENDER["2. SDL / Vulkan Render Thread\nmain() -> ps2_video_run_inline()\npump_events -> ps2_agent_tick -> UI/Touch/Gyro\npoll_pad -> render_list -> present_frame + ImGui"]
    BOOT["3. Clean-Room Boot Thread (transient, 8 MB stack)\nandroid_cleanroom_boot_main()\nSAF FD / scan -> ps2_vfs_open -> ps2_cleanroom_process_disc\n-> rn_vp_preparse -> spawns ee_th"]
    EE["4. EE Guest Thread(s) & 59.94 Hz vblank_th\nandroid_guest_main() -> deferred rn_*_init()\n-> ps2_dispatch(&ps2_cpu, entry)\nps2_kernel.c (threads[256], semas[256])"]
    GFXQ["5. gfxq Worker Thread (16 MB ring)\nDMA/VIF/GIF/GS -> ps2_vu.c / rn_vp\n-> ps2_gs.c / rn_2d + rn_hud_layout + rn_sun\n-> LIST_SLOTS = 3 display lists"]
    AUDIO["6. SDL Audio Callback Thread (48 kHz s16)\naudio_cb() -> ps2_spu2_mix() + ps2_nustream.c\n(64 KB CHD / 128 KB ISO refill)"]

    UI -- "JNI atomics + SAF FDs" --> RENDER
    UI -- "AGENT_CMD mailbox (<= 800 ms)" --> RENDER
    RENDER -- "spawns" --> BOOT
    BOOT -- "loads ps2_ram & spawns" --> EE
    EE -- "DMA / VIF / GIF records (q_lock)" --> GFXQ
    GFXQ -- "pub_slot / list_lock" --> RENDER
    EE -- "SIF RPC (g_mc_lock)" --> UI
    AUDIO -- "VFS/CHD reads (vfs_lock)" --> BOOT
```

### Critical Clean-Room Boot Ordering (`runtime/src/ps2_main.c`)

1. `main()` runs `ps2_android_init_paths()`, `ps2_touch_init()`, `ps2_mem_init()`, `ps2_gs_init()`, `ps2_vu1_init()`. If `PS2_REPLAY_BENCH` is configured (`benchmark`/`debug` build), `main()` enters `ps2_android_replay_bench_run()` and exits without booting the guest.
2. Initializes IPU, SIF, CDVD, IOP services, pad, kernel, `ps2_gfxq_init()`, `ps2_settings_load()`, `ps2_video_init_inline()`, and `ps2_audio_start()`.
3. Spawns `android_cleanroom_boot_main()` on an **8 MB stack** (`ps2_android_pthread_create()`).
4. Once `ps2_cleanroom_process_disc()` populates `ps2_ram`, `cleanroom_try_boot()` calls `rn_vp_preparse()`, starts `ps2_mod_start()` (no-op under `PS2_NO_MODS`), clears the setup overlay, and spawns `android_guest_main()`.
5. **Deferred Native Renderer Init:** `rn_init()`, `rn_dump_init()`, `rn_vp_init()`, `rn_intent_init()`, `rn_fixes_init()`, `rn_hud_layout_init()`, and `ps2_aspect_install_hooks()` run **inside `android_guest_main()`** after `ps2_kernel_attach_main_thread()` and after `ps2_ram` is populated. Moving them back into `main()` breaks native VU1/aspect/sun initialization in clean-room builds.

### Locks & Thread-Ownership Boundaries

| Primitive | File | Protects / Rule |
| :--- | :--- | :--- |
| `ee_lock` | `ps2_kernel.c` | Guest cooperative thread scheduler (`threads[256]`, `semas[256]`, `vblank_pending`). |
| `q_lock` | `ps2_gfxq.c` | 16 MB DMA ring buffer (`q_head`/`q_tail`), `q_field_depth = 2`, perf counters. |
| `list_lock` | `ps2_video.c` | Display-list slot handoff (`LIST_SLOTS = 3`: `pub_slot` / `rep_*`). |
| `gpu_lock` | `ps2_video.c` | Vulkan device, swapchain teardown/recreation, and background trimming. |
| `g_present_rect_lock` | `ps2_video.c` | Last presented screen rect shared with touch/menu coordinate projection. |
| `g_jit_lock` | `ps2_arm64_jit.c` | JIT block compilation, arena allocation, and `ac5_arm64_cache.bin` writes. |
| `g_mc_lock` | `ps2_memcard.c` | Serializes guest `ps2_memcard_rpc()` with host import/export/backup APIs. |
| `g_setup_lock` | `ps2_android.c` | Welcome/setup overlay phase, progress, and picked SAF ISO FD. |
| `vfs_lock` / `bounce_lock` | `ps2_vfs.c` | 2 MB `pread` sector cache (`32 × 64 KB`) and CHD/ISO reads. |
| `stream_lock` | `ps2_nustream.c` | Audio streaming ring/refill state. |
| Atomic state | `ps2_android.c` | `g_safe_insets[4]`, `g_display_rotation` (`0..3`), `g_rescan_req`. |
| `AGENT_CMD` mailbox | `ps2_android_agent.cpp` | `AeroActivity` waits `<= 800 ms`; executed exclusively by `ps2_agent_tick()` inside `pump_events()`. **Never poll or dispatch inside `ps2_ui_draw()`.** |

---

## 4. Clean-Room Execution Engine, Memory Map & Hook Registry

### Guest Memory Map (`ps2_runtime.h`, `ps2_core.c`, `ps2_gs.c`)

- **EE RDRAM (`ps2_ram`):** `32 MB` (`PS2_RAM_SIZE = 0x02000000u`), mapped via `ps2_pt` page table (`0x00000000`, `0x20000000`, `0x30000000` mirrors).
- **Scratchpad (`ps2_spr`):** `16 KB` (`PS2_SPR_SIZE = 0x00004000u`).
- **IOP RAM (`ps2_iop_ram`):** `2 MB` (`PS2_IOP_RAM_SIZE = 0x00200000u`).
- **Vector Units:** `VU0` `4 KB` data + `4 KB` micro; `VU1` `16 KB` data + `16 KB` micro.
- **GS VRAM (`gs_vram`):** `4 MB` (`GS_VRAM_SIZE = 4 * 1024 * 1024`).

### On-Device ELF Loader (`runtime/src/ps2_cleanroom.c`)

- Locates `SLUS_208.51` inside the opened ISO/CHD, enforces exact size **`3,634,092` bytes** and **SHA-256 `C3594227605307806592416DBD723BF5771952E279EE281A40DA305426667385`** (NTSC-U only).
- Parses `PT_LOAD` segments directly into `ps2_ram`, computes `.text` bounds excluding `.vutext`, and caches **`ps2_image.bin`** + **`ps2_image.meta`** (`AC5_META_MAGIC = "AC5M"`, v1) in Android's cache directory.

### Native ARM64 Block-Chained JIT (`runtime/src/ps2_arm64_jit.c`, `ps2_arm64_emit.h`)

- **Arena:** `48 MiB` (`JIT_ARENA_SIZE`) dual-mapped W^X (`memfd_create` giving `g_arena` RX + `g_arena_rw` RW, falling back to `mprotect`), max `96` guest insns/block, `JIT_PREEMPT_BUDGET = 2048`.
- **Optimizations (`12u -> 13u`):** Page-0 shared stubs, hot/cold block split, NEON COP2/MMI lowering, bidirectional direct block linking with pending-link backpatching, inline `FDIV`/`FSQRT`/`VDIV`/`VSQRT`/`VRSQRT` page-0 leaf stubs, and inline SPR/mirrors/unaligned loads-stores.
- **Pinned ARM64 Register Contract:**
  - `x19 = ps2_ctx *ctx`, `x20 = ps2_ram`, `x21 = block_tbl`, `x22 = ps2_arm64_helpers *`
  - `w23 = text_lo`, `w24 = text_span`, `w25 = preempt_budget`, `w27 = delay_target`, `x28 = &dispatch_loop`
- **Oracle & Differential Self-Test:** `ps2_r5900_interp.c` executes CPU/MMI/COP0/COP1/COP2 fallbacks and verifies JIT output on startup (`arm64-jit selftest: PASSED`, incl. Test 11).
- **Disk Cache:** `ac5_arm64_cache.bin` in Android cache dir (`AC5_JIT_MAGIC = "AC5J"`, **`AC5_JIT_VERSION = 14u`**, validated by `text_lo`, `text_hi`, `ctx_size`, `abi_hash`, `elf_sha256`).

### Clean-Room Override & Hook Registry (`runtime/src/ps2_cleanroom.c`)

- **`k_cleanroom_overrides[73]`** (`0x0032FF68..0x0033F938`): replaces PS2 SDK functions (`write`, `sceSif*`, `sceDeci2*`, `kputs`, `scePad2*`, `sceVib*`, `sceCd*`).
- **`k_cleanroom_hooks[83]`** (`9` gated by `#ifdef __ANDROID__`):

| Group | Count | Guest PC Range / Addresses | Owning Module(s) |
| :--- | :---: | :--- | :--- |
| Sun occlusion & flare clipping | 8 | `0x001140BC`, `0x001146AC`, `0x00114788`, `0x001148AC`, `0x00118BC8`, `0x0011A888`, `0x0011AAF0`, `0x001B0680` | `rn_tap.c`, `rn_fixes.c`, `rn_sun.c` |
| Android touch camera, menu input & radar | 3* | `0x00126168` (`hook_cam_touch_flight`), `0x001281B8` (`hook_menu_player_control`), `0x00146568` (`hook_radar_map_cycle`) | `ps2_cam_touch.c`, `ps2_menu_touch.c` |
| Stage HUD groups (`rn_tap_cr_group_0..31`) | 32 | `0x00134598..0x00149298`, `0x002D6E00` | `rn_tap.c`, `rn_hud_layout.c` |
| Per-target / per-arrow HUD isolation | 2 | `0x00137DE8` (`rn_tap_cr_target_item`), `0x00138C88` (`rn_tap_cr_arrow_item`) | `rn_tap.c`, `rn_hud_layout.c` |
| Special weapon (SPW) HUD icons | 7 | `0x00142708`, `0x00142F48`, `0x001431E0`, `0x00143808`, `0x00143B98`, `0x00143D00`, `0x00143E60` | `rn_tap.c`, `rn_hud_layout.c` |
| Android title prompt & direct menu tree | 6* | `0x00288D8C`, `0x002B0390`, `0x002B8AA8`, `0x002CFFE0`, `0x002D2B50`, `0x002D2C18` | `ps2_menu_touch.c` |
| Mission, radio, scene & I/O | 10 | `0x00160698`, `0x002E6068`/`6F50`/`7B70`, `0x0031CF00`/`CF88`, `0x0034B998`, `0x0035A974`/`B804`/`ED24` | `ps2_hle_iop.c`, `ps2_aspect.c`, `ps2_menu_touch.c` |
| Native renderer DB/OT/2D & aspect/FOV | 12 | `0x00320098`/`00D8`/`0538`, `0x003265E8`/`92B8`/`9A90`, `0x0032B3F0..0x0032B928` | `rn_tap.c`, `ps2_aspect.c` |
| Replay SLERP / `acosf` domain clamp | 3 | `0x00310450`, `0x0032A808`, `0x00372570` | `ps2_cleanroom.c` |

*\*`#ifdef __ANDROID__` hooks (`3 + 6 = 9`).*

> **Hard Invariant:** Both `k_cleanroom_overrides[]` and `k_cleanroom_hooks[]` **must stay strictly sorted in ascending PC order** (binary-searched). Whenever you add, remove, or change any hook PC, **bump `AC5_JIT_VERSION`** in `runtime/src/ps2_arm64_jit.c` so stale disk caches rebuild automatically.

---

## 5. Graphics Pipeline: DMA/VIF → `rn/` → Vulkan 1.3 TBDR

```mermaid
flowchart LR
    EE["EE DMA\n(VIF/GIF)"] --> Q["gfxq Worker\n16 MB Ring"]
    Q --> VU["ps2_vu.c (NEON SIMD\n+ vif_unpack_bulk)\nor rn_vp (15 native progs)"]
    VU --> GS["ps2_gs.c (bulk TRX)\nrn_2d / rn_hud_layout / rn_sun"]
    GS --> DL["LIST_SLOTS = 3\nslot_verts/draws/mesh"]
    DL --> OPT["optimize_draw_list()\nPass A/B/C + rep_mesh->idx"]
    OPT --> REN["render_list()\nVkRenderPass tile-local DATE\nov_comp / colclip"]
    REN --> PRES["present_frame()\npresent_rp + Dear ImGui\nSwapchain"]
```

### Native Renderer (`runtime/src/rn/`)

- **Hooks & Classification:** `rn_tap.c` (emitters, `cr_wstack[]` nesting), `rn_intent.c`, `rn_fixes.c` (ARM64 clean-room sun flare clipping), `rn_census.c`, `rn_dump.c`.
- **2D, HUD & Aspect:** `rn_2d.c` (`claim_frontend()`), `rn_hud_layout.c` (15 Stage HUD widgets + `RN_G_WORLD` un-stretch + `hud_layout.ini` v2), `rn_screen.c`.
- **Effects & Geometry:** `rn_sun.c` (occlusion, flare, `PS2_VK_NATIVE_SUN_GHOST_SUB`), `rn_sky.c`, `rn_tri3d.c`, `rn_billboard.c`, `rn_worldtri.c`.
- **Native VU1 Programs (`rn_vp.c`, 19 registered):**
  - **15 Implemented:** `39DB10` model, `3A0080` part, `3A1110` shadow, `3A1D40` skin, `3A40C0` aircraft, `3A6610` hangar (`mesh.vert` `k.prog == 6u`), `3A9350` flat, `3B4080` terrain, `3BABD0` detail, `3BE3E0` loadmap, `3BEF10` lit, `3C06F0` fx1, `3C2240` rain, `3C3D80` fx2, `3C5220` trees.
  - **4 Unimplemented (NEON VU1 fallback):** `3AA410`, `3ACFE0`, `3AE110`, `3BC600`. *(Primary Mission 2+ QA watch list.)*
  - Submodules: `rn_vp_model.c`, `rn_vp_terrain.c`, `rn_vp_shadow.c`, `rn_vp_sprite.c`, `rn_vp_load.c`, `rn_vp_lit.c`, `rn_vp_fx.c`, `rn_vp_flat.c`, `rn_vpfuzz.c`.

### Vulkan 1.3 TBDR Arenas & Pass Pipeline (`runtime/src/ps2_video.c`)

- **Android Arenas:** `FRAMES_IN_FLIGHT = 2`, `LIST_SLOTS = 3`, `VK_MAX_VERTS = 262,144`, `VK_MAX_DRAWS = 16,384`, `VK_MAX_TEXTURES = 8,192` + `VK_FMV_SLOTS = 240`, `VK_TEX_BYTES = 192 MB` ceiling (`64 MB` Android soft cap, O(1) `(w,h,levels)` dimension hash index for texture recycling, `TEXMEM_BLOCK = 16 MB`, `VK_TEX_RECLAIM_TARGET = 75%`), `VK_STAGING_BYTES = 12 MB`, `VK_COLCLIP_FMT = R16G16B16A16_SFLOAT`, `PIPE_KEYS_MAGIC = "AC5PIPE3"`.
- **Frame Optimization Passes (`Passes 1–5E`):**
  - `optimize_draw_list()`: Pass A stable-partitions `prog == 1` terrain runs by pass; Pass B de-interleaves opaque diffuse bases vs additive env-map overlays; Pass C compacts `opt_idx`/`opt_verts`, coalesces draws via `draws_mergeable()`, and **writes compacted indices back into `rep_mesh->idx`** so paused MENU Settings re-renders remain valid.
  - Hardware bilinear fast-path routes in-bounds `fst=1` region-repeat draws to 1-tap TMU `texture()`, hoisted with `pc.tex_size`/`pc.img_size` before `get_pipeline_ex()` so `GS_FAST_LINEAR` (`fast_flag` bit `53`) applies to `rt=1` draws.
  - Classic `VkRenderPass` swapchain presentation (`present_rp` + Dear ImGui) with per-image `swap_rendered[8]` semaphores and `VK_EXT_device_fault` logging.

### 26 SPIR-V Shaders & Mobile GPU Capability Matrix

Compiled at build time via NDK `glslc` into `android/app/src/main/assets/shaders/` (uncompressed via `noCompress += listOf("bin", "spv")`):

- **11 Base Shaders:** `gs.vert`, `gs.frag`, `gs_zcopy.frag`, `colclip.frag`, `present.vert`, `present.frag`, `rn_vis.frag`, `rn_sun.vert`, `rn_sun.frag`, `mesh.vert`, `mesh.frag`.
- **15 Mobile / Pass Variants:** `{gs,mesh}_nodual.frag` (`-DNO_DUAL_SRC_BLEND`), `{gs,mesh}_opaque.frag` (`-DNO_DISCARD`), `{gs,mesh}_nodual_opaque.frag`, `{gs,mesh}_date.frag` (`-DDATE_SUBPASS`), `{gs,mesh}_nodual_date.frag`, `mesh_noclip.vert` (`-DNO_CLIP_DISTANCE`), `gs_fast.frag` (`-DGS_FAST_LINEAR`), `gs_nodual_fast.frag`, `gs_nodual_af3_roaa.frag` (`-DAF3_ROAA_SUBPASS`), `gs_nodual_af3_roaa_fast.frag`.

| GPU Family | `dualSrcBlend` | `shaderClipDistance` | `roaa` | Key Runtime Strategy |
| :--- | :---: | :---: | :---: | :--- |
| **Adreno 7xx** (e.g., Pad 7 / 732) | `1` | `1` | `0` | `AF3_1PASS` dual-source coalescing + `GS_FAST_LINEAR` (`gs_fast.frag.spv`); **per-pipeline `is_src1_blend_factor()` guard** forces `*_nodual*` on non-`SRC1_*` / unblended pipelines (prevents screen-recording `VK_ERROR_DEVICE_LOST`); zero-copy RP split when `date_dirty`. |
| **ARM Mali-G615** (e.g., Xiaomi 14T) | `0` | `0` | `1` | Loads `*_nodual*` and `mesh_noclip.vert`; **`AF3_ROAA_1PASS`** single-pass `AFAIL=3` via `subpassLoad(dsttex)` + `VK_ARM_rasterization_order_attachment_access` (fallback to `af3_defer` for unsupported blend modes) + lean `GS_FAST_LINEAR` (`gs_nodual_fast`, `gs_nodual_af3_roaa_fast`); `swap_identity_fallback` for portrait-native `ROTATE_90` `preTransform`. |

### Deterministic `GSCAP2` Capture & Replay

- `ps2_capture.c` records deterministic DMA streams (`GSCAP2`, `.gscap`).
- `ps2_android_replay.c` replays streams headlessly or with `PS2_REPLAY_SHOT`, verifying field-exact fidelity and emitting per-pass GPU timestamps (`PS2_REPLAY_PROFILE_PASSES=1`).
- `AeroActivity.java` forwards `PS2_REPLAY_*`, `PS2_UPSCALE`, `PS2_PRESENT_MODE`, and `PS2_ASYNC_GFX` intent extras **only when `isAgentEnabled()`** (`debug` / `benchmark`), rejecting out-of-scope paths for `PS2_REPLAY_OUT` / `PS2_REPLAY_SHOT`.

---

## 6. Subsystems & Data Flow

- **Disc, VFS & CHD:** `AeroActivity.java` (SAF `REQ_PICK_ISO = 4201`) → `ps2_android.c` (persisted FD or storage scan for `ac5.iso`/`ac5.chd`/`disc/`) → `ps2_vfs.c` (2 MB `pread` cache: `32 × 64 KB`) → `ps2_chd.c` (`libchdr`, `"MComprHD"` magic probe, auto `createdvd`/`createcd` LSN 16 `"CD001"` offset, 4 MB LRU hunk cache `16–256` slots, 1 MB compressed read-ahead) → `ps2_hle_cdvd.c` / `ps2_hle_iop.c` (`NUFILE`).
- **Audio & FMV:** `ps2_audio.c` (48 kHz s16 stereo SDL3 stream) → `ps2_spu2.c` + `ps2_nustream.c` (`128 KB` refill window on ISO, capped to **`64 KB`** when `ps2_vfs_is_chd() == 1`); `ps2_ipu.c` (MPEG2 IPU).
- **Memory Cards & Save Sync:** `ps2_memcard.c` (`g_mc_lock`, refuses live import while guest handles `0..31` are open, automatic timestamped backups, atomic `.tmp` + `fsync` + `rename`) + `ps2_mc_import.c` (`.ps2`/`.mcd`/`.bin`/`.psu`, Shift-JIS `icon.sys` decoder, NTSC-U/PAL/JP warnings) + `AeroActivity.java` (`REQ_PICK_SAVE = 4202`, `REQ_EXPORT_SAVE = 4203`) + `RecompSaveDoor.java` (`{applicationId}.recompsaves` exposing `{external}/saves` to `com.recomplauncher.app`).
- **Mobile UI, Touch, Menu, Camera & Gyro:** `ps2_ui.cpp` (state machine `GAME`/`SETUP`/`SETTINGS`/`TOUCH_EDITOR`, strict event consumption outside `GAME`) → `ps2_ui_mobile.cpp` (`COMPACT_LANDSCAPE`/`TABLET`, `ui_theme.ini`, serif font for Title prompt) → `ps2_touch.cpp` (`responsive_v4` 12 clusters / 18 controls, Dual Control Mode, idle auto-hide) → `ps2_menu_touch.c` (direct tree-menu touch, Boot/Title/FMV screen tracker, `[ TAP SCREEN TO START ]` hooks) → `ps2_cam_touch.c` (`0x00126168` 360° look + `0x00146568` 4-mode Square map zoom cycle) → `ps2_gyro.c` (lazy 60 Hz SDL3 gyro/accel, `DisplayManager.DisplayListener` `0/90/180/270°` remapping, gravity-projected World-Space Yaw, per-view mask).
- **Aspect Ratio & Flight FOV:** `ps2_aspect.c` (strict `4:3` for Boot/Title/FMV/Menus/Hangar vs fullscreen Stage Missions, guest `16:9` lock + save-flag guard, zero-mutation register scaling for `flight_fov_scale` `0.85–1.35`, safe-capped Cockpit `max 1.18x`, and R1/L1 dynamic FOV kick) + `rn_hud_layout.c` (15 safe-area widgets, `hud_layout.ini` v2). *(Deferred Hangar fullscreen notes: [ANDROID_HANGAR_ASPECT_PLAN.md](ANDROID_HANGAR_ASPECT_PLAN.md).)*
- **Update Check:** `UpdateChecker.java` queries `api.github.com/repos/ChunMargin/aeroee-android/releases?per_page=5` on a daemon thread (24 h cooldown, strict URL prefix allowlist, never downloads/installs APKs).

---

## 7. On-Disk Storage, Configuration & Cache Schema Map

| Storage Tier | Android Path | Files / Keys |
| :--- | :--- | :--- |
| **Internal** | `/data/data/com.aeroee.android/files/` | `ac5_settings.ini`, `disc_path.txt` |
| **Cache** *(auto-migrated from internal)* | `/data/data/com.aeroee.android/cache/` | `ps2_image.bin`, `ps2_image.meta` (`AC5M` v1), `ac5_arm64_cache.bin` (`AC5J` v14), `ac5_pipelines.cache`, `ac5_pipelines.keys` (`AC5PIPE3`) |
| **External** | `/sdcard/Android/data/com.aeroee.android/files/` | `ac5.iso` / `ac5.chd` / `disc/`, `saves/card0.ps2mc`, `saves/backups/card0_YYYYMMDD_HHMMSS.ps2mc`, `hud_layout.ini` (v2), `touch_layout.ini` (`responsive_v4`), `ui_theme.ini`, `mods/` *(inactive under `PS2_CLEANROOM=ON`)*, `agent_state.json`, `agent_perf.json`, `*.gscap`, `replay_bench_result.json`, `replay_pass_profile.txt` |
| **`SharedPreferences`** | `ac5_prefs` | `iso_uri`, `iso_name`, `update_last_check_ms`, `update_cached_tag`, `update_cached_url` |

---

## 8. Agentic Task-Routing Matrix & Known Footguns

### Where to Touch What

| Task | Primary File(s) | Thread Context | Version / Cache Bump | Verification |
| :--- | :--- | :--- | :--- | :--- |
| Add/modify clean-room hook | `ps2_cleanroom.c` (sorted PC!), owning module | EE guest thread | **Bump `AC5_JIT_VERSION`** in `ps2_arm64_jit.c` | `build-deploy -Release -Launch`, check `jit` cache rebuild + `status` |
| Add persisted setting + UI | `ps2_settings.{h,c}`, `ps2_ui_mobile.cpp` | Render thread | None | `ac5_adb.ps1 cmd "reload"` + `status` |
| Add `AGENT_CMD` handler | `ps2_android_agent.cpp` | Render thread (`ps2_agent_tick`) | None | `ac5_adb.ps1 cmd "<new_cmd>"` |
| Modify touch / dual control / idle hide | `ps2_touch.{h,cpp}`, `ps2_ui_mobile.cpp` | Render thread | Bump migration if `touch_layout.ini` schema changes | `ui dump` (`valid=true, overlaps=0, oob=0`) |
| Modify gyro / 360° camera / map zoom | `ps2_gyro.c`, `ps2_cam_touch.c`, `ps2_touch.cpp` | Render (gyro/touch) + EE (hooks) | Bump `AC5_JIT_VERSION` **only** if hook PC changes | `gyro status`, `touchcam dump`, `status` |
| Change aspect ratio / FOV / HUD layout | `ps2_aspect.c`, `rn_hud_layout.c`, `rn_2d.c` | EE (matrix/hooks) + `gfxq` (HUD) | Bump `hud_layout.ini` migration if defaults change | `aspect status`, `fov status`, `hud dump` |
| Implement native VU1 program | `rn_vp.c`, `rn_vp_*.c`, `mesh.vert` | `gfxq` worker | None | `replay-bench -ProfilePasses` (`0` left to VU1) + pixel-diff |
| Edit Vulkan shaders / render passes | `runtime/shaders/*`, `ps2_video.c`, `CMakeLists.txt` | Render thread (`gpu_lock`) | Bump `PIPE_KEYS_MAGIC` if pipe key bits change | `replay-bench` on **both** Adreno & Mali + pixel-diff |
| Modify VFS / CHD / audio streaming | `ps2_vfs.c`, `ps2_chd.c`, `ps2_nustream.c`, `ps2_spu2.c` | Boot/EE/`audio_cb` (`vfs_lock`) | None | `bench` (`realtime_pct: 100.0`, `0 dropped`) |
| Modify save import / export / backup | `ps2_mc_import.c`, `ps2_memcard.c`, `AeroActivity.java` | Main (SAF) / Render / EE (`g_mc_lock`) | None | `mc status`, `mc backup`, round-trip `mc export` + `mc inspect` |

### Top Known Footguns (Do Not Re-Introduce or Re-Test)

1. **Unsorted hook tables / stale JIT cache:** Inserting into `k_cleanroom_hooks[]` or `k_cleanroom_overrides[]` out of ascending PC order breaks binary search; changing hook PCs without bumping `AC5_JIT_VERSION` runs stale cached blocks.
2. **GLSL `mediump` / FP16 qualifiers:** Previously A/B-tested on Adreno 732 and **rejected** after a `+30.6%` (`+5.55 ms`) GPU regression. Do not re-add them blindly.
3. **Dual-source shaders on non-`SRC1_*` pipelines:** Binding `index=1` `out_blend` shaders when `!blendEnable` or no `SRC1_*` factor is used triggers Adreno 732 `VK_ERROR_DEVICE_LOST` (`READ_INVALID`) during screen recording. Always route through `is_src1_blend_factor()`.
4. **`subpassLoad()` on `roaa=0` GPUs:** Adreno 732 does not flush GMEM color-alpha writes to `subpassLoad()` in the same render pass even with barriers/self-dependencies. Keep the zero-copy RP split on `!roaa_color_ok && dt->date_dirty`.
5. **Paused display-list mutation:** Rewriting `rep_draws` indices in `optimize_draw_list()` without writing compacted `opt_idx` back into `rep_mesh->idx` corrupts background 3D polygons when opening **MENU Settings** mid-stage.
6. **Polling inside `ps2_ui_draw()`:** Execute `AGENT_CMD` and hot-reloads only inside `ps2_agent_tick()` (`pump_events()`), never inside Vulkan rendering functions.
7. **Early `rn_*_init()` in clean-room mode:** Calling `rn_*_init()` before `ps2_ram` is populated breaks native VU1, sun occlusion, and aspect hooks.
8. **Assuming mods work by default:** Default `-DPS2_CLEANROOM=ON` Android builds set `PS2_NO_MODS=1`. Lua/`.pnach`/file mods only run under `-Pps2Cleanroom=OFF`.
9. **Using `-PureRelease` for ADB tests:** `release` sets `AGENT_ENABLED=false` (so `AGENT_CMD` and `PS2_REPLAY_*` are disabled). Use `-Release` (`benchmark` variant) for telemetry.
10. **Shared header edits & clean builds:** Avoid touching `ps2_runtime.h` / `ps2_mmi.h` / `ps2_vu0.h` casually, and never clean `android/app/.cxx/`.
11. **HyperOS logcat & Windows port 5037:** On HyperOS, global `adb logcat -d -t N` drops `AC5Recomp` entries—use `--pid=<pid>` and `-b crash`. If third-party `adb.exe` hijacks port `5037`, pass `-ServerPort 5038` to `ac5_adb.ps1`.
