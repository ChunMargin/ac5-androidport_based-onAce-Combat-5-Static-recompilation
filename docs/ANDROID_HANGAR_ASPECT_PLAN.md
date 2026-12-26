# AeroEE Android Runtime — Dynamic Fullscreen Hangar Investigation & Revival Plan (Option 2 Archive)

Status: **Archived / Deferred** (currently shipping **Option 1**: Hangar locked to `4:3` pillarbox, Stage Missions running verified fullscreen dynamic aspect ratio with 15+ clean-room safe-area-anchored HUD widgets).

This document preserves every verified hardware finding, settled draw-list capture, disproven hypothesis, MIPS call map, and ordered fix ladder so **Option 2 (Dynamic Fullscreen Hangar)** can be resumed cold without repeating prior work.

---

## 1. Context & Why Hangar Was Deferred

Under our Android-only (`arm64-v8a`, `-DPS2_CLEANROOM=ON`) dynamic aspect ratio implementation:
- **Upstream `nemesis2000` 16:9 patch**: 100% removed.
- **Boot / Title / Main Menu / Intro / FMV (IPU) / Briefing / Debriefing**: strictly `4:3` pillarboxed (`k_horiz = 1.0000`), zero stretched assets.
- **Stage Missions (`mission_Render`)**: verified fullscreen dynamic aspect ratio on **Xiaomi 14T (`2712×1220`, `20:9`, `K = 1.6672`)** at 60–62 FPS with zero tilted 3D frustum black edges (`ClipScreenMatrix` `0x00329A90` `fabsf(f12) > 100000.0f` fix), zero stretched assets, individually split clean-room HUD widgets anchored inside hardware cutouts (`safe_l = 138px`), and aligned `RN_G_WORLD` 3D markers.
- **Hangar UI**: already solved and verified aligned/zero-stretch via `claim_frontend()` (`if (xformed) { hand_over(&h, 0); return 1; }` in `runtime/src/rn/rn_2d.c`).
- **Remaining blocker**: Hangar 3D room walls/windows and aircraft were clipped sharply to inner `4:3` X bounds while the floor briefly leaked outside for 5–10 seconds and multi-quad post-process strips remained compressed. Under **Option 1**, Hangar is temporarily kept at `4:3` for a 100% artifact-free release while keeping the hook infrastructure (`PS2_SCENE_ASPECT_HANGAR`, `ps2_aspect_note_hangar_vp()`, `rn_vp_hangar()`) intact.

---

## 2. Exact Observed Symptoms

Tested on two physical Android devices:
- **Xiaomi 14T** (`6PC6VS59ZLLVWCLB`, `2406APNFAG`, Mali-G615 MC6, `2712×1220`, `A_dev = 2.2230`, `K = 1.6672`, `inv_k = 0.5998`, `safe_l = 138px` / `0.0509` norm)
- **Xiaomi Pad 7** (`8e30cfb7`, `2410CRP4CG`, Adreno 732, `3200×2136`, `A_dev = 1.4981`, `K = 1.1236`, `inv_k = 0.8900`)

Observed visual behavior when `PS2_SCENE_ASPECT_HANGAR` was enabled:
1. **Hard vertical clip on 3D room & aircraft**:
   - On Xiaomi 14T (`inv_k = 0.5998`), walls/windows (`i=5..10`) and aircraft (`i=12..185`) are sliced flat at `x_gs = [128..512]` (`x = 542..2169` px). Pixels at `(400, 500)` read `(1,1,1)` while `(550, 500)` reads `(166,184,191)`.
   - On Xiaomi Pad 7 (`inv_k = 0.8900`), the cut scales proportionally with `inv_k` to `x_gs = [35..605]` (`5.5%..94.5%`).
   - Even with `aspect cam 0`, the stretched F-15S/MTD nose is still sliced flat at `x = 542` (`x_gs = 128`).
2. **Temporary 3D floor leak (first 5–10 seconds)**:
   - On initial entry into Hangar on 14T, the 3D Hangar grey floor (`i=3`, rendered *before* the first `sc=[128..512]` draw `i=4`) leaks all the way to `x = 0` and `x = 2712` at certain orbit angles. After 5–10 seconds, the floor leak stops appearing or becomes rare.
3. **Post-process / CRT filter layers**:
   - The full-width single-quad green scanline pass (`i=242..243`, `tex=33`, `sc=[0..639]`, `vx=[0.0..640.0]`) successfully unlocked to full `0..2712` when exempted via `x0 <= 2.0f && x1 >= (float)fbw - 2.0f`.
   - Multi-quad/tiled passes (`i=11` reflection, `i=186..187` contrast/vignette, `i=240..241`, `i=244..249`) remained shrunk to `[128..512]` because AC5 submits them as narrower GS page-coherent strips before `ps2_video.c` coalesces them.

---

## 3. Complete Settled Hangar Draw List (`hangar-dump`)

Captured on Xiaomi 14T (PID `14216`), settled frame (`ndraws = 250`, `present_rt = 3`, `rt = 640×448`, `disp = 640×448`, `ov_show = 1`, `k = 1.6672`):

```text
aspect: viewscreen 003292B8 ra=003209A4 mode=hangar k=1.6672 ax=0.8000 ay=0.9333 scrz=512.00
aspect: clipscreen 00329A90 mode=hangar k=1.6672 f12=640.0000 f13=480.0000 f14=512.00 a1=1
```

| Run | Draws | `rt` | `tex_rt` | `nat` | `tex` | `b` (`full_blend`) | `d` (`depth_key`) | `em (site)` | `sc` | `vx` | `vy` | Notes |
| :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| 00 | `0..0` | 3 | 1 | 0 | 65535 | `048` | `119` | `1 (00000000)` | `[0..639, 0..447]` | `[0.0..640.0]` | `[0.5..448.5]` | Copies `rt=0` -> `rt=3` (present target) |
| 01 | `1..1` | 4 | 0 | 0 | 65535 | `048` | `019` | `1 (00000000)` | `[0..639, 0..447]` | `[0.0..640.0]` | `[0.5..448.5]` | `rt=4` clear |
| 02 | `2..2` | 0 | 0 | 0 | 65535 | `048` | `019` | `1 (00000000)` | `[0..639, 0..447]` | `[0.0..640.0]` | `[0.5..448.5]` | `rt=0` clear black |
| 03 | `3..3` | 0 | 0 | 4 | 66 | `044` | `01F` | `42 (0029577C)` | `[0..639, 0..447]` | `[253.8..1007.7]` | `[-7.4..855.8]` | **[MESH]** 3D floor (`prog=6 m00=-1206.15 xoff=1728.0 yoff=1824.0`) |
| 04 | `4..4` | 0 | 0 | 3 | 67 | `148` | `009` | `42 (0029577C)` | `[128..512, 0..447]` | `[239.8..305.8]` | `[410.8..512.8]` | First narrowed scissor draw |
| 05 | `5..10` | 0 | 0 | 4 | 66 | `044` | `01F` | `42 (0029577C)` | `[0..639, 0..447]` | `[-175.4..1159.8]` | `[-321.0..580.8]` | **[MESH]** 3D walls/windows (`prog=6 m00=-1206.15 xoff=1728.0 yoff=1824.0`) — projects past `0` and `640`! |
| 06 | `11..11` | 0 | 0 | 3 | 71 | `142` | `009` | `42 (0029577C)` | `[128..512, 0..447]` | `[127.0..513.9]` | `[197.9..450.2]` | Tiled floor reflection pass |
| 07 | `12..185` | 0 | 0 | 4 | 72 | `044` | `01F` | `42 (0029577C)` | `[0..639, 0..447]` | `[230.0..386.5]` | `[152.4..301.8]` | **[MESH]** 3D aircraft (`prog=6 m00=-1206.15 xoff=1728.0 yoff=1824.0`) |
| 08 | `186..187` | 0 | 0 | 3 | 65535 / 40 | `1A9` / `189` | `009` | `42 (0029577C)` | `[128..512, 0..447]` | `[128.3..512.1]` | `[0.5..448.5]` | Tiled contrast/vignette (`i=186 tex=65535 b=1A9`, `i=187 tex=40 b=189`) |
| 09 | `188..189` | 0 | 0 | 0 | 65535 / 55 | `148` / `144` | `01E` | `42 (0029577C)` | `[128..512, 0..447]` | `[152.6..487.8]` | `[37.5..411.5]` | Hangar UI panel backdrop |
| 10 | `190..190` | 0 | 0 | 3 | 65535 | `14A` | `01D` | `42 (0029577C)` | `[128..512, 0..447]` | `[171.4..257.8]` | `[71.5..104.5]` | Hangar UI element |
| 11 | `191..191` | 0 | 0 | 0 | 65535 | `148` | `01E` | `42 (0029577C)` | `[128..512, 0..447]` | `[162.2..382.9]` | `[68.5..87.5]` | Hangar UI element |
| 12 | `192..194` | 0 | 0 | 3 | 47 | `14A` | `01D` | `42 (0029577C)` | `[128..512, 0..447]` | `[176.5..252.7]` | `[79.5..97.5]` | Hangar UI element |
| 13 | `195..238` | 0 | 0 | 0 | mixed | `148` / `144` | `01E` | `42 (0029577C)` | `[128..512, 0..447]` | `[146.0..492.6]` | `[68.5..983.5]` | Hangar UI tabs, text, portraits, emblems |
| 14 | `239..239` | 0 | 0 | 3 | 65535 | `158` | `01D` | `42 (0029577C)` | `[128..512, 0..447]` | `[171.4..257.8]` | `[71.5..104.5]` | Hangar UI highlight |
| 15 | `240..241` | 0 | 0 | 0 | 65535 | `148` | `01E` | `42 (0029577C)` | `[128..512, 0..447]` | `[128.6..512.4]` | `[0.5..448.5]` | **Full-height non-mesh Z-write / mask (`d=01E`)!** |
| 16 | `242..243` | 0 | 0 | 3 | 33 | `168` | `009` | `42 (0029577C)` | `[0..639, 0..447]` | `[0.0..640.0]` | `[0.5..448.0]` | Green CRT scanline filter (already unlocked to full `0..2712`!) |
| 17 | `244..249` | 0 | 0 | 3 | 39 | `168` | `009` | `42 (0029577C)` | `[128..512, 0..447]` | `[128.3..512.1]` | `[-72.0..520.9]` | Tiled green/CRT glow overlay |

### `depth_key` & `full_blend` Decoding (`runtime/src/ps2_video.c`)
- `depth_key = (ztst & 3) | (write_z << 2) | (write_rgb << 3) | (write_a << 4) | (mask_bits << 5)`:
  - `0x019` (`ztst=1 ALWAYS`, `rgb=1`, `a=1`, `z=0`): color-only clear/copy.
  - `0x009` (`ztst=1 ALWAYS`, `rgb=1`, `a=0`, `z=0`): color-only overlay/filter.
  - `0x01D` (`ztst=1 ALWAYS`, `z=1`, `rgb=1`, `a=1`): unconditional RGB+A+Z write.
  - `0x01E` (`ztst=2 GEQUAL`, `z=1`, `rgb=1`, `a=1`): depth-tested RGB+A+Z write (used at `240..241` across full height `[0.5..448.5]`!).
  - `0x01F` (`ztst=3 GREATER`, `z=1`, `rgb=1`, `a=1`): standard 3D mesh depth test + write (`i=3, 5..10, 12..185`).
- `full_blend = (abe << 8) | A | (B << 2) | (C << 4) | (D << 6)`:
  - `0x1A9` (`abe=1, A=1 Cd, B=2 0, C=2 FIX, D=2 0` -> `Cd * FIX`): multiplicative darken/contrast pass (`i=186`).
  - `0x189` (`abe=1, A=1 Cd, B=2 0, C=0 As, D=2 0` -> `Cd * As`): multiplicative vignette/mask pass (`i=187`).
  - `0x142` (`abe=1`): tiled floor reflection pass (`i=11`).
  - `0x168` (`abe=1`): additive CRT/scanline overlay (`i=242..249`).

---

## 4. Verified Facts & Disproven Hypotheses (Do Not Re-Test)

- **`present_frame()` is NOT letterboxing Hangar**: logs confirm `scale 1.000,1.000 letterboxed=0 shaded 0,0 2712x1220`, and both `i=3` floor leak and `i=242..243` green scanlines appear cleanly at `x=100, 400, 2500`.
- **`ViewScreenMatrix` / `ClipScreenMatrix` hooks DO fire in Hangar**: `0x003292B8` (`ra=0x003209A4`) and `0x00329A90` (`f12=640.0`) both run with `mode=hangar`. Disabling the camera hook (`aspect cam 0`) does NOT remove the `542..2169` cut.
- **`st->tex_rt != 0` skip is unrelated**: none of `i=3..249` sample a render target (`tex_rt == 0` for all of them).
- **Hangar UI alignment is already solved**: `claim_frontend()` in `runtime/src/rn/rn_2d.c` must keep `if (xformed) { hand_over(&h, 0); return 1; }` so rejected primitives do not drop their affine transform.

---

## 5. Option 2 Revival & 4-Stage Fix Ladder

### Quick Re-Enable
1. In `runtime/src/ps2_aspect.c`, re-enable the Hangar branch inside `classify_scene_mode()`:
   ```c
   /* Hangar aircraft/SPW selection (driven directly by Hangar VU1 3A6610). */
   u64 hf = atomic_load_explicit(&g_hangar_vp_field, memory_order_relaxed);
   if (hf > 0u && now_f <= hf + 4u)
       return PS2_SCENE_ASPECT_HANGAR;
   ```
2. Optionally re-add the 3 lightweight live diagnostic toggles (`aspect fe <0|1>`, `aspect drawlim <N>`, `aspect dump`) in `ps2_aspect.{h,c}`, `rn_hud_layout.c`, `ps2_video.c` (clamp `rep_ndraws` *after* `optimize_draw_list()`), and `ps2_android_agent.cpp`.
3. Optionally restore `{ "hangar", "Hangar UI", 0x0029577Cu, RN_HUD_ANCHOR_CENTER, 0.0f, 0.0f, 0.0f, 1.0f, 1 }` in `runtime/src/rn/rn_hud_layout.c`.

### Stage 2A — 5-Second Live Isolation (Zero Rebuilds)
Once parked inside Hangar on Xiaomi 14T (never send automated `pad` commands — let the user navigate manually):
1. Run `aspect dump` and capture `zrt`, `n`, `clip`, and `mode` for `i=0..249`.
2. Run `aspect fe 0` + screenshot (`14t_hangar_fe0.png`), then restore `aspect fe 1`:
   - Definitively proves whether `rn_hud_transform_frontend_prim()` causes the `542..2169` cut.
3. Run progressive draw-index bisection with screenshots:
   - `aspect drawlim 4` (clear `i=2` + floor `i=3` alone)
   - `aspect drawlim 11` (walls/windows `i=5..10` immediately after `i=4`)
   - `aspect drawlim 186` (aircraft `i=12..185` *before* `i=186..187`)
   - `aspect drawlim 188` (after `i=186..187` contrast/vignette)
   - `aspect drawlim 242` (after `i=240..241` `d=01E` Z-write, before scanlines `i=242..243`)
   - `aspect drawlim 0` (restore full frame)

### Stage 2B — Ordered Fix Paths

#### Path 2B-1 (Top Hypothesis) — Frontend Non-UI & Multi-Tile Strip Exclusion (`rn_2d.c`, `rn_hud_layout.c`)
- **Hypothesis**: AC5 submits Hangar Z-write masks (`i=240..241`, `d=01E`), floor reflection (`i=11`, `b=142`), and contrast/vignette/CRT passes (`i=186..187` `b=1A9`/`189`, `i=244..249` `b=168`) as multi-quad vertical strips. Per-primitive `x0 <= 2 && x1 >= fbw - 2` misses individual strips and shrinks them into `[128..512]`. If a `d=01E` Z-write pass is shrunk or `186..187` masks `Cd * FIX`/`Cd * As`, the sides `[0..128]` and `[512..640]` either retain stale depth (explaining the 5–10s disappearing floor leak!) or get multiplied to black.
- **Fix**: Exempt from `claim_frontend()` compression:
  - primitives that write depth (`st->zwrite`),
  - multiplicative/reflection post-process blends (`b=1A9`, `b=189`, `b=142`),
  - contiguous full-width multi-tile strips (collect or track per-emitter horizontal span across a frame).

#### Path 2B-2 — Vulkan `renderArea` / `zrt` / `ov_compose` Audit (`ps2_video.c`)
- If `drawlim 11` or `186` is *still* clipped with `fe 0`, audit `rp_compute_hint()`, `begin_rendering_ex()`, `target_snapshot_ex()`, and `ov_compose()` for narrowed `renderArea` or stale depth load/store on `rt=0` / `zrt`.
- Force full-width `renderArea` and clean depth clear/store lifecycle when `rep_aspect.mode == PS2_SCENE_ASPECT_HANGAR`.

#### Path 2B-3 — Hangar MIPS & VU1 (`prog=6`) Frustum Audit (`ps2_image.bin`, `rn_vp_model.c`, `ps2_aspect.c`)
- If 3D vertices themselves are clipped before rasterization, inspect `mb0->c`, `mb0->clip` (`gl_ClipDistance[0]`), and `vp_clip_code(c)` inside `rn_vp_hangar()` (`runtime/src/rn/rn_vp_model.c`).
- Disassemble Hangar rendering functions around `0x00295600..0x00295900` and `0x002947E8` in local `ps2_image.bin` (never commit `ps2_image.bin`!). Known `jal` sites extracted around `0x0029577C`:
  - `00295608 -> 002BDF30`, `00295650 -> 002CCA90`, `00295664 -> 002CCC70`, `0029567C -> 002CCEF8`, `00295694 -> 002CCEF8`, `002956BC -> 00380978`, `002956DC -> 002C1840`, `002956F8 -> 002BDF30`
  - `00295764 -> 001F0350`, `00295774 -> 00320538`, `00295784 -> 003211A8`, `00295790 -> 001F04C0`, `002957B4 -> 002CC2A8`
  - `00295800 -> 002C73C0`, `0029580C -> 002C3AB0`, `00295830 -> 002947E8`, `00295850 -> 002C7388`, `00295870 -> 002C73A8`, `00295890 -> 002CF650`, `002958C8 -> 002CF018`, `002958E8 -> 002CF018`, `002958F8 -> 002C74A0`
- Check for any Hangar-specific secondary clip matrix, frustum-cull box, or custom `SCISSOR_1` (`0x40`) packet independent of `0x003292B8`/`0x00329A90`.

#### Path 2B-4 — Align All 5 Hangar CRT / Green Filter Layers
- Once 3D walls and aircraft fill `0..2712`, verify all 5 Hangar filter passes (`i=11`, `186..187`, `240..241`, `242..243`, `244..249`) expand seamlessly edge-to-edge while keeping all Hangar UI panels, text, portraits, emblems, and the 3D aircraft strictly zero-stretch.

### Circuit Breaker & Verification
- Follow the repository **Three-Strike Circuit Breaker**: if Stage 2A + 2 targeted fix attempts prove the PS2 Hangar world geometry or baked 4:3 masks physically terminate at 4:3, keep Option 1 (`4:3` pillarbox).
- When testing, never inject automated `pad` inputs into menus; keep `touch on`, verify both Xiaomi 14T (`20:9`) and Xiaomi Pad 7 (`3:2`), check PID-scoped logcat for zero Vulkan/ImGui/shader errors, and confirm `~60 FPS` via `ac5_adb.ps1 bench`.
