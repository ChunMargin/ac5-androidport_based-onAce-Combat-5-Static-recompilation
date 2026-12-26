/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ps2_cleanroom.h"
#include "ps2_arm64_jit.h"
#include "ps2_vfs.h"
#include "ps2_hle.h"
#include "ps2_aspect.h"
#include "rn.h"
#ifdef PS2_NO_MODS
#include "ps2_mod.h"
#include "ps2_modapi.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>

/* Placeholder link symbols expected by runtime/src/ps2_core.c, ps2_hook.c, rn_tap.c, ps2_main.c */
const u32 ps2_image_base = 0x00100000u;
const u32 ps2_image_size = 0u;

const ps2_func_entry ps2_func_table[] = {
    { 0u, NULL }
};
const unsigned ps2_func_count = 0u;
const u32 ps2_entry_point = 0x00100000u;

/* Forward declarations for the 73 native HLE overrides & 9 entry hooks */
void hle_kputs(ps2_ctx *ctx);
void hle_sceCdBreak(ps2_ctx *ctx);
void hle_sceCdCallback(ps2_ctx *ctx);
void hle_sceCdDiskReady(ps2_ctx *ctx);
void hle_sceCdGetError(ps2_ctx *ctx);
void hle_sceCdGetToc(ps2_ctx *ctx);
void hle_sceCdInit(ps2_ctx *ctx);
void hle_sceCdInitEeCB(ps2_ctx *ctx);
void hle_sceCdLayerSearchFile(ps2_ctx *ctx);
void hle_sceCdMmode(ps2_ctx *ctx);
void hle_sceCdPOffCallback(ps2_ctx *ctx);
void hle_sceCdRead(ps2_ctx *ctx);
void hle_sceCdReadIOPm(ps2_ctx *ctx);
void hle_sceCdSearchFile(ps2_ctx *ctx);
void hle_sceCdSeek(ps2_ctx *ctx);
void hle_sceCdStatus(ps2_ctx *ctx);
void hle_sceCdSync(ps2_ctx *ctx);
void hle_sceCdSyncS(ps2_ctx *ctx);
void hle_sceDeci2Close(ps2_ctx *ctx);
void hle_sceDeci2ExRecv(ps2_ctx *ctx);
void hle_sceDeci2ExSend(ps2_ctx *ctx);
void hle_sceDeci2Open(ps2_ctx *ctx);
void hle_sceDeci2Poll(ps2_ctx *ctx);
void hle_sceDeci2ReqSend(ps2_ctx *ctx);
void hle_scePad2CheckDma(ps2_ctx *ctx);
void hle_scePad2CreateSocket(ps2_ctx *ctx);
void hle_scePad2DeleteSocket(ps2_ctx *ctx);
void hle_scePad2End(ps2_ctx *ctx);
void hle_scePad2GetButtonProfile(ps2_ctx *ctx);
void hle_scePad2GetSide(ps2_ctx *ctx);
void hle_scePad2GetSide2(ps2_ctx *ctx);
void hle_scePad2GetState(ps2_ctx *ctx);
void hle_scePad2Init(ps2_ctx *ctx);
void hle_scePad2InitDmaDBuff(ps2_ctx *ctx);
void hle_scePad2LinkDriver(ps2_ctx *ctx);
void hle_scePad2Read(ps2_ctx *ctx);
void hle_scePad2SetButtonOrder(ps2_ctx *ctx);
void hle_sceSifAllocIopHeap(ps2_ctx *ctx);
void hle_sceSifAllocSysMemory(ps2_ctx *ctx);
void hle_sceSifBindRpc(ps2_ctx *ctx);
void hle_sceSifCallRpc(ps2_ctx *ctx);
void hle_sceSifCheckStatRpc(ps2_ctx *ctx);
void hle_sceSifExitCmd(ps2_ctx *ctx);
void hle_sceSifExitRpc(ps2_ctx *ctx);
void hle_sceSifFreeIopHeap(ps2_ctx *ctx);
void hle_sceSifFreeSysMemory(ps2_ctx *ctx);
void hle_sceSifGetOtherData(ps2_ctx *ctx);
void hle_sceSifInitCmd(ps2_ctx *ctx);
void hle_sceSifInitIopHeap(ps2_ctx *ctx);
void hle_sceSifInitRpc(ps2_ctx *ctx);
void hle_sceSifIsAliveIop(ps2_ctx *ctx);
void hle_sceSifLoadElf(ps2_ctx *ctx);
void hle_sceSifLoadElfPart(ps2_ctx *ctx);
void hle_sceSifLoadFileReset(ps2_ctx *ctx);
void hle_sceSifLoadModule(ps2_ctx *ctx);
void hle_sceSifLoadModuleBuffer(ps2_ctx *ctx);
void hle_sceSifLoadStartModule(ps2_ctx *ctx);
void hle_sceSifLoadStartModuleBuffer(ps2_ctx *ctx);
void hle_sceSifQueryMaxFreeMemSize(ps2_ctx *ctx);
void hle_sceSifQueryMemSize(ps2_ctx *ctx);
void hle_sceSifQueryTotalFreeMemSize(ps2_ctx *ctx);
void hle_sceSifRebootIop(ps2_ctx *ctx);
void hle_sceSifResetIop(ps2_ctx *ctx);
void hle_sceSifSearchModuleByAddress(ps2_ctx *ctx);
void hle_sceSifSearchModuleByName(ps2_ctx *ctx);
void hle_sceSifSetRpcQueue(ps2_ctx *ctx);
void hle_sceSifStopModule(ps2_ctx *ctx);
void hle_sceSifSyncIop(ps2_ctx *ctx);
void hle_sceSifUnloadModule(ps2_ctx *ctx);
void hle_sceSifWriteBackDCache(ps2_ctx *ctx);
void hle_sceVibGetProfile(ps2_ctx *ctx);
void hle_write(ps2_ctx *ctx);

void hook_mission_render(ps2_ctx *ctx);
void hook_radio_queue(ps2_ctx *ctx);
void hook_radio_request(ps2_ctx *ctx);
void hook_radio_select(ps2_ctx *ctx);
void hook_scene(ps2_ctx *ctx);
void hook_scene_next(ps2_ctx *ctx);
void hook_sound_load(ps2_ctx *ctx);
void hook_file_open(ps2_ctx *ctx);
void hook_path_split(ps2_ctx *ctx);
void hook_dev_lookup(ps2_ctx *ctx);
#ifdef __ANDROID__
void hook_cam_touch_flight(ps2_ctx *ctx);
void hook_radar_map_cycle(ps2_ctx *ctx);
void hook_menu_player_control(ps2_ctx *ctx);
void hook_title_prompt_main(ps2_ctx *ctx);
void hook_title_prompt_arcade(ps2_ctx *ctx);
void hook_menu_tree_input(ps2_ctx *ctx);
void hook_menu_tree_draw_item(ps2_ctx *ctx);
void hook_menu_tree_draw_begin(ps2_ctx *ctx);
void hook_menu_tree_draw_end(ps2_ctx *ctx);
#endif

static _Atomic u64 g_slerp_clamps = 0u;
static _Atomic u64 g_acosf_clamps = 0u;

static void hook_slerp_clamp_dot(ps2_ctx *ctx) {
    /* Clamp IEEE-754 RN +1 ULP dot-product overshoot in sub_3102B0 (0x00310450)
     * and sub_32A6B0 (0x0032A808) before (1.0f - dot*dot) so near-identical
     * quaternions take the game's fast-return path instead of sqrt(-eps)/acosf(>1)
     * -> PS2 FMAX heading snaps during post-mission replays (upstream Issue #4). */
    int clamped = 0;
    if (ctx->f[20].f > 1.0f) { ctx->f[20].f = 1.0f; clamped = 1; }
    if (ctx->f[1].f  > 1.0f) { ctx->f[1].f  = 1.0f; clamped = 1; }
    if (clamped) atomic_fetch_add_explicit(&g_slerp_clamps, 1u, memory_order_relaxed);
}

static void hook_acosf_clamp_domain(ps2_ctx *ctx) {
    /* Safety net across all 9 acosf (0x00372570) callers in SLUS_208.51:
     * clamp tiny RN domain overshoots (<= 1e-4) into [-1.0f, 1.0f] so
     * __ieee754_acosf never divides 0.0f/0.0f -> PS2 FMAX. */
    float x = ctx->f[12].f;
    if (x > 1.0f && x <= 1.0001f) {
        ctx->f[12].f = 1.0f;
        atomic_fetch_add_explicit(&g_acosf_clamps, 1u, memory_order_relaxed);
    } else if (x < -1.0f && x >= -1.0001f) {
        ctx->f[12].f = -1.0f;
        atomic_fetch_add_explicit(&g_acosf_clamps, 1u, memory_order_relaxed);
    }
}

static const ps2_cleanroom_binding k_cleanroom_overrides[73] = {
    { 0x0032FF68u, hle_write },
    { 0x00331320u, hle_sceSifInitRpc },
    { 0x003314C0u, hle_sceSifExitRpc },
    { 0x00331800u, hle_sceSifGetOtherData },
    { 0x00331AB8u, hle_sceSifBindRpc },
    { 0x00331C88u, hle_sceSifCallRpc },
    { 0x00331E80u, hle_sceSifCheckStatRpc },
    { 0x00331EC0u, hle_sceSifSetRpcQueue },
    { 0x00335AC8u, hle_sceSifInitIopHeap },
    { 0x00335B50u, hle_sceSifAllocIopHeap },
    { 0x00335BC0u, hle_sceSifAllocSysMemory },
    { 0x00335C40u, hle_sceSifFreeSysMemory },
    { 0x00335CB8u, hle_sceSifFreeIopHeap },
    { 0x00335DC8u, hle_sceSifQueryMemSize },
    { 0x00335E38u, hle_sceSifQueryMaxFreeMemSize },
    { 0x00335EA8u, hle_sceSifQueryTotalFreeMemSize },
    { 0x003361A8u, hle_sceSifLoadFileReset },
    { 0x003363E8u, hle_sceSifStopModule },
    { 0x003365F0u, hle_sceSifUnloadModule },
    { 0x00336680u, hle_sceSifSearchModuleByName },
    { 0x00336720u, hle_sceSifSearchModuleByAddress },
    { 0x003367B0u, hle_sceSifLoadModuleBuffer },
    { 0x003367D0u, hle_sceSifLoadStartModuleBuffer },
    { 0x00336A18u, hle_sceSifLoadModule },
    { 0x00336A38u, hle_sceSifLoadStartModule },
    { 0x00336B60u, hle_sceSifLoadElfPart },
    { 0x00336B80u, hle_sceSifLoadElf },
    { 0x00336D78u, hle_sceSifResetIop },
    { 0x00336ED0u, hle_sceSifIsAliveIop },
    { 0x00336EF8u, hle_sceSifSyncIop },
    { 0x00336F48u, hle_sceSifRebootIop },
    { 0x003396C0u, hle_sceDeci2Open },
    { 0x00339708u, hle_sceDeci2Close },
    { 0x00339730u, hle_sceDeci2ReqSend },
    { 0x00339760u, hle_sceDeci2Poll },
    { 0x003397E0u, hle_sceDeci2ExRecv },
    { 0x00339818u, hle_sceDeci2ExSend },
    { 0x003398D0u, hle_kputs },
    { 0x00339970u, hle_sceSifInitCmd },
    { 0x00339BF0u, hle_sceSifExitCmd },
    { 0x0033A020u, hle_sceSifWriteBackDCache },
    { 0x0033B880u, hle_scePad2Init },
    { 0x0033B8C0u, hle_scePad2End },
    { 0x0033B928u, hle_scePad2CreateSocket },
    { 0x0033BA30u, hle_scePad2DeleteSocket },
    { 0x0033BA88u, hle_scePad2Read },
    { 0x0033BB60u, hle_scePad2GetButtonProfile },
    { 0x0033BC30u, hle_scePad2GetState },
    { 0x0033BE50u, hle_scePad2InitDmaDBuff },
    { 0x0033BEC8u, hle_scePad2LinkDriver },
    { 0x0033BF20u, hle_scePad2GetSide },
    { 0x0033BF88u, hle_scePad2GetSide2 },
    { 0x0033BFF0u, hle_scePad2CheckDma },
    { 0x0033C050u, hle_scePad2SetButtonOrder },
    { 0x0033C138u, hle_sceVibGetProfile },
    { 0x0033DAA8u, hle_sceCdCallback },
    { 0x0033DC80u, hle_sceCdInitEeCB },
    { 0x0033DF60u, hle_sceCdPOffCallback },
    { 0x0033E0B0u, hle_sceCdLayerSearchFile },
    { 0x0033E3C8u, hle_sceCdSearchFile },
    { 0x0033E558u, hle_sceCdDiskReady },
    { 0x0033E5F0u, hle_sceCdSync },
    { 0x0033E690u, hle_sceCdSyncS },
    { 0x0033E920u, hle_sceCdInit },
    { 0x0033EDF8u, hle_sceCdDiskReady },
    { 0x0033F000u, hle_sceCdRead },
    { 0x0033F1E0u, hle_sceCdReadIOPm },
    { 0x0033F338u, hle_sceCdGetToc },
    { 0x0033F5C8u, hle_sceCdSeek },
    { 0x0033F730u, hle_sceCdGetError },
    { 0x0033F7C8u, hle_sceCdStatus },
    { 0x0033F880u, hle_sceCdBreak },
    { 0x0033F938u, hle_sceCdMmode },
};

static const ps2_cleanroom_binding k_cleanroom_hooks[] = {
    { 0x001140BCu, rn_tap_cr_sun_zsample_after },
    { 0x001146ACu, rn_tap_cr_sun_chain_after },
    { 0x00114788u, rn_tap_cr_sun_flare_after },
    { 0x001148ACu, rn_tap_cr_sun_ghost_after },
    { 0x00118BC8u, rn_tap_cr_sun_flare_enter },
    { 0x0011A888u, rn_tap_cr_sun_zsample_enter },
    { 0x0011AAF0u, rn_tap_cr_sun_chain_enter },
#ifdef __ANDROID__
    { 0x00126168u, hook_cam_touch_flight },
    { 0x001281B8u, hook_menu_player_control },
#endif
    { 0x00134598u, rn_tap_cr_group_0 },
    { 0x00134EB0u, rn_tap_cr_group_1 },
    { 0x00135378u, rn_tap_cr_group_2 },
    { 0x001354D0u, rn_tap_cr_group_3 },
    { 0x00135928u, rn_tap_cr_group_4 },
    { 0x00135EC0u, rn_tap_cr_group_5 },
    { 0x00136330u, rn_tap_cr_group_6 },
    { 0x00136688u, rn_tap_cr_group_7 },
    { 0x00136A68u, rn_tap_cr_group_8 },
    { 0x00136E88u, rn_tap_cr_group_9 },
    { 0x00137010u, rn_tap_cr_group_10 },
    { 0x00137258u, rn_tap_cr_group_11 },
    { 0x00137C10u, rn_tap_cr_group_12 },
    { 0x00137DE8u, rn_tap_cr_target_item },
    { 0x00138A58u, rn_tap_cr_group_13 },
    { 0x00138C88u, rn_tap_cr_arrow_item },
    { 0x00139250u, rn_tap_cr_group_14 },
    { 0x0013DBD8u, rn_tap_cr_group_15 },
    { 0x0013DE38u, rn_tap_cr_group_16 },
    { 0x0013E300u, rn_tap_cr_group_17 },
    { 0x0013E6F8u, rn_tap_cr_group_18 },
    { 0x0013E920u, rn_tap_cr_group_19 },
    { 0x0013F660u, rn_tap_cr_group_20 },
    { 0x0013F878u, rn_tap_cr_group_21 },
    { 0x0013FB70u, rn_tap_cr_group_22 },
    { 0x00140780u, rn_tap_cr_group_23 },
    { 0x00140A20u, rn_tap_cr_group_24 },
    { 0x001410D0u, rn_tap_cr_group_25 },
    { 0x00141478u, rn_tap_cr_group_26 },
    { 0x00141AC8u, rn_tap_cr_group_27 },
    { 0x00141EC8u, rn_tap_cr_group_28 },
    { 0x00142708u, rn_tap_cr_spw_saam },
    { 0x00142A38u, rn_tap_cr_group_29 },
    { 0x00142F48u, rn_tap_cr_spw_rcl },
    { 0x001431E0u, rn_tap_cr_spw_bdsp },
    { 0x00143808u, rn_tap_cr_spw_rcam },
    { 0x00143B98u, rn_tap_cr_spw_ecmp },
    { 0x00143D00u, rn_tap_cr_spw_tls },
    { 0x00143E60u, rn_tap_cr_spw_gpb },
#ifdef __ANDROID__
    { 0x00146568u, hook_radar_map_cycle },
#endif
    { 0x00149298u, rn_tap_cr_group_30 },
    { 0x00160698u, hook_mission_render },
    { 0x001B0680u, rn_tap_cr_sun_ghost_enter },
#ifdef __ANDROID__
    { 0x00288D8Cu, hook_title_prompt_main },
    { 0x002B0390u, hook_title_prompt_arcade },
    { 0x002B8AA8u, hook_menu_tree_input },
    { 0x002CFFE0u, hook_menu_tree_draw_item },
    { 0x002D2B50u, hook_menu_tree_draw_begin },
    { 0x002D2C18u, hook_menu_tree_draw_end },
#endif
    { 0x002D6E00u, rn_tap_cr_group_31 },
    { 0x002E6068u, hook_radio_queue },
    { 0x002E6F50u, hook_radio_request },
    { 0x002E7B70u, hook_radio_select },
    { 0x00310450u, hook_slerp_clamp_dot },
    { 0x0031CF00u, hook_scene },
    { 0x0031CF88u, hook_scene_next },
    { 0x00320098u, rn_tap_cr_db_open },
    { 0x003200D8u, rn_tap_cr_db_close },
    { 0x00320538u, rn_tap_cr_ot_open },
    { 0x003265E8u, hook_aspect_flush },
    { 0x003292B8u, hook_aspect_viewscreen },
    { 0x00329A90u, hook_aspect_clipscreen },
    { 0x0032A808u, hook_slerp_clamp_dot },
    { 0x0032B3F0u, rn_tap_cr_2d_0 },
    { 0x0032B5B0u, rn_tap_cr_2d_1 },
    { 0x0032B650u, rn_tap_cr_2d_2 },
    { 0x0032B6F0u, rn_tap_cr_2d_3 },
    { 0x0032B850u, rn_tap_cr_2d_4 },
    { 0x0032B928u, rn_tap_cr_2d_5 },
    { 0x0034B998u, hook_sound_load },
    { 0x0035A974u, hook_file_open },
    { 0x0035B804u, hook_path_split },
    { 0x0035ED24u, hook_dev_lookup },
    { 0x00372570u, hook_acosf_clamp_domain },
};

/* Sorted symbol table for clean-room trace and diagnostics */
const ps2_symbol ps2_symbols[] = {
#ifdef __ANDROID__
    { 0x00126168u, "hook_cam_touch_flight" },
    { 0x001281B8u, "hook_menu_player_control" },
    { 0x00146568u, "hook_radar_map_cycle" },
#endif
    { 0x00160698u, "hook_mission_render" },
#ifdef __ANDROID__
    { 0x00288D8Cu, "hook_title_prompt_main" },
    { 0x002B0390u, "hook_title_prompt_arcade" },
    { 0x002B8AA8u, "hook_menu_tree_input" },
    { 0x002CFFE0u, "hook_menu_tree_draw_item" },
    { 0x002D2B50u, "hook_menu_tree_draw_begin" },
    { 0x002D2C18u, "hook_menu_tree_draw_end" },
#endif
    { 0x002E6068u, "hook_radio_queue" },
    { 0x002E6F50u, "hook_radio_request" },
    { 0x002E7B70u, "hook_radio_select" },
    { 0x00310450u, "hook_slerp_clamp_dot_3102B0" },
    { 0x0031CF00u, "hook_scene" },
    { 0x0031CF88u, "hook_scene_next" },
    { 0x0032A808u, "hook_slerp_clamp_dot_32A6B0" },
    { 0x0032FF68u, "write" },
    { 0x00331320u, "sceSifInitRpc" },
    { 0x003314C0u, "sceSifExitRpc" },
    { 0x00331800u, "sceSifGetOtherData" },
    { 0x00331AB8u, "sceSifBindRpc" },
    { 0x00331C88u, "sceSifCallRpc" },
    { 0x00331E80u, "sceSifCheckStatRpc" },
    { 0x00331EC0u, "sceSifSetRpcQueue" },
    { 0x00335AC8u, "sceSifInitIopHeap" },
    { 0x00335B50u, "sceSifAllocIopHeap" },
    { 0x00335BC0u, "sceSifAllocSysMemory" },
    { 0x00335C40u, "sceSifFreeSysMemory" },
    { 0x00335CB8u, "sceSifFreeIopHeap" },
    { 0x00335DC8u, "sceSifQueryMemSize" },
    { 0x00335E38u, "sceSifQueryMaxFreeMemSize" },
    { 0x00335EA8u, "sceSifQueryTotalFreeMemSize" },
    { 0x003361A8u, "sceSifLoadFileReset" },
    { 0x003363E8u, "sceSifStopModule" },
    { 0x003365F0u, "sceSifUnloadModule" },
    { 0x00336680u, "sceSifSearchModuleByName" },
    { 0x00336720u, "sceSifSearchModuleByAddress" },
    { 0x003367B0u, "sceSifLoadModuleBuffer" },
    { 0x003367D0u, "sceSifLoadStartModuleBuffer" },
    { 0x00336A18u, "sceSifLoadModule" },
    { 0x00336A38u, "sceSifLoadStartModule" },
    { 0x00336B60u, "sceSifLoadElfPart" },
    { 0x00336B80u, "sceSifLoadElf" },
    { 0x00336D78u, "sceSifResetIop" },
    { 0x00336ED0u, "sceSifIsAliveIop" },
    { 0x00336EF8u, "sceSifSyncIop" },
    { 0x00336F48u, "sceSifRebootIop" },
    { 0x003396C0u, "sceDeci2Open" },
    { 0x00339708u, "sceDeci2Close" },
    { 0x00339730u, "sceDeci2ReqSend" },
    { 0x00339760u, "sceDeci2Poll" },
    { 0x003397E0u, "sceDeci2ExRecv" },
    { 0x00339818u, "sceDeci2ExSend" },
    { 0x003398D0u, "kputs" },
    { 0x00339970u, "sceSifInitCmd" },
    { 0x00339BF0u, "sceSifExitCmd" },
    { 0x0033A020u, "sceSifWriteBackDCache" },
    { 0x0033B880u, "scePad2Init" },
    { 0x0033B8C0u, "scePad2End" },
    { 0x0033B928u, "scePad2CreateSocket" },
    { 0x0033BA30u, "scePad2DeleteSocket" },
    { 0x0033BA88u, "scePad2Read" },
    { 0x0033BB60u, "scePad2GetButtonProfile" },
    { 0x0033BC30u, "scePad2GetState" },
    { 0x0033BE50u, "scePad2InitDmaDBuff" },
    { 0x0033BEC8u, "scePad2LinkDriver" },
    { 0x0033BF20u, "scePad2GetSide" },
    { 0x0033BF88u, "scePad2GetSide2" },
    { 0x0033BFF0u, "scePad2CheckDma" },
    { 0x0033C050u, "scePad2SetButtonOrder" },
    { 0x0033C138u, "sceVibGetProfile" },
    { 0x0033DAA8u, "sceCdCallback" },
    { 0x0033DC80u, "sceCdInitEeCB" },
    { 0x0033DF60u, "sceCdPOffCallback" },
    { 0x0033E0B0u, "sceCdLayerSearchFile" },
    { 0x0033E3C8u, "sceCdSearchFile" },
    { 0x0033E558u, "sceCdDiskReady" },
    { 0x0033E5F0u, "sceCdSync" },
    { 0x0033E690u, "sceCdSyncS" },
    { 0x0033E920u, "sceCdInit" },
    { 0x0033EDF8u, "sceCdNcmdDiskReady" },
    { 0x0033F000u, "sceCdRead" },
    { 0x0033F1E0u, "sceCdReadIOPm" },
    { 0x0033F338u, "sceCdGetToc" },
    { 0x0033F5C8u, "sceCdSeek" },
    { 0x0033F730u, "sceCdGetError" },
    { 0x0033F7C8u, "sceCdStatus" },
    { 0x0033F880u, "sceCdBreak" },
    { 0x0033F938u, "sceCdMmode" },
    { 0x0034B998u, "hook_sound_load" },
    { 0x0035A974u, "hook_file_open" },
    { 0x0035B804u, "hook_path_split" },
    { 0x0035ED24u, "hook_dev_lookup" },
    { 0x00372570u, "hook_acosf_clamp_domain" },
};
const unsigned ps2_symbol_count = (unsigned)(sizeof(ps2_symbols) / sizeof(ps2_symbols[0]));

/* Expected SLUS_208.51 (NTSC-U) exact size & SHA-256 */
#define AC5_EXPECTED_ELF_SIZE 3634092u
static const u8 AC5_EXPECTED_ELF_SHA256[32] = {
    0xC3, 0x59, 0x42, 0x27, 0x60, 0x53, 0x07, 0x80,
    0x65, 0x92, 0x41, 0x6D, 0xBD, 0x72, 0x3B, 0xF5,
    0x77, 0x19, 0x52, 0xE2, 0x79, 0xEE, 0x28, 0x1A,
    0x40, 0xDA, 0x30, 0x54, 0x26, 0x66, 0x73, 0x85
};

/* Binary metadata header stored alongside ps2_image.bin in cache_dir */
#define AC5_META_MAGIC   0x4D354341u /* "AC5M" LE */
#define AC5_META_VERSION 1u

typedef struct {
    u32 magic;
    u32 version;
    u32 entry_point;
    u32 image_base;
    u32 image_size;
    u32 text_lo;
    u32 text_hi;
    u8  elf_sha256[32];
} ac5_elf_meta;

static atomic_int g_ready = 0;
static u32 g_entry_point = 0x00100000u;
static u32 g_text_lo     = 0x00100000u;
static u32 g_text_hi     = 0x00399230u;

/* ---- Minimal FIPS-180-4 SHA-256 ---- */

typedef struct {
    u32 state[8];
    u64 count;
    u8  buf[64];
} sha256_ctx;

static u32 rotr32(u32 x, unsigned n) { return (x >> n) | (x << (32u - n)); }

static void sha256_transform(sha256_ctx *c, const u8 blk[64]) {
    static const u32 K[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    u32 w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((u32)blk[i * 4 + 0] << 24) | ((u32)blk[i * 4 + 1] << 16)
             | ((u32)blk[i * 4 + 2] << 8)  | (u32)blk[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        u32 s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        u32 s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    u32 a = c->state[0], b = c->state[1], cv = c->state[2], d = c->state[3];
    u32 e = c->state[4], f = c->state[5], g = c->state[6], h = c->state[7];
    for (int i = 0; i < 64; i++) {
        u32 S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        u32 ch = (e & f) ^ ((~e) & g);
        u32 t1 = h + S1 + ch + K[i] + w[i];
        u32 S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        u32 maj = (a & b) ^ (a & cv) ^ (b & cv);
        u32 t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = cv; cv = b; b = a; a = t1 + t2;
    }
    c->state[0] += a; c->state[1] += b; c->state[2] += cv; c->state[3] += d;
    c->state[4] += e; c->state[5] += f; c->state[6] += g;  c->state[7] += h;
}

static void sha256_init(sha256_ctx *c) {
    c->state[0] = 0x6a09e667u; c->state[1] = 0xbb67ae85u;
    c->state[2] = 0x3c6ef372u; c->state[3] = 0xa54ff53au;
    c->state[4] = 0x510e527fu; c->state[5] = 0x9b05688cu;
    c->state[6] = 0x1f83d9abu; c->state[7] = 0x5be0cd19u;
    c->count = 0;
}

static void sha256_update(sha256_ctx *c, const void *data, size_t len) {
    const u8 *p = (const u8 *)data;
    size_t idx = (size_t)(c->count & 63u);
    c->count += len;
    if (idx) {
        size_t fill = 64u - idx;
        if (len < fill) {
            memcpy(c->buf + idx, p, len);
            return;
        }
        memcpy(c->buf + idx, p, fill);
        sha256_transform(c, c->buf);
        p += fill;
        len -= fill;
    }
    while (len >= 64u) {
        sha256_transform(c, p);
        p += 64u;
        len -= 64u;
    }
    if (len) memcpy(c->buf, p, len);
}

static void sha256_final(sha256_ctx *c, u8 out[32]) {
    u64 bits = c->count * 8ull;
    u8 pad = 0x80;
    sha256_update(c, &pad, 1);
    pad = 0;
    while ((c->count & 63u) != 56u) sha256_update(c, &pad, 1);
    u8 len_be[8];
    for (int i = 0; i < 8; i++) len_be[i] = (u8)(bits >> ((7 - i) * 8));
    sha256_update(c, len_be, 8);
    for (int i = 0; i < 8; i++) {
        out[i * 4 + 0] = (u8)(c->state[i] >> 24);
        out[i * 4 + 1] = (u8)(c->state[i] >> 16);
        out[i * 4 + 2] = (u8)(c->state[i] >> 8);
        out[i * 4 + 3] = (u8)(c->state[i]);
    }
}

/* ---- Helpers ---- */

static u16 rd16le(const u8 *p) { u16 v; memcpy(&v, p, 2); return v; }
static u32 rd32le(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }

static void report_progress(ps2_cleanroom_progress_fn cb, void *user, float p, const char *detail) {
    if (cb) cb(p, detail, user);
}

static void set_err(char *buf, size_t cap, const char *msg) {
    if (buf && cap > 0) snprintf(buf, cap, "%s", msg ? msg : "unknown error");
}

static int try_load_cached_image(const char *cache_dir, ac5_elf_meta *out_meta) {
    char meta_path[1200], img_path[1200];
    FILE *fp;
    ac5_elf_meta m;
    if (!cache_dir || !*cache_dir || !ps2_ram) return -1;

    snprintf(meta_path, sizeof meta_path, "%s/ps2_elf_meta.bin", cache_dir);
    fp = fopen(meta_path, "rb");
    if (!fp) return -1;
    if (fread(&m, 1, sizeof m, fp) != sizeof m) {
        fclose(fp);
        return -1;
    }
    fclose(fp);

    if (m.magic != AC5_META_MAGIC || m.version != AC5_META_VERSION) return -1;
    if (memcmp(m.elf_sha256, AC5_EXPECTED_ELF_SHA256, 32) != 0) return -1;
    if (m.image_size == 0 || m.text_hi <= m.text_lo) return -1;

    u32 base_off = m.image_base & (PS2_RAM_SIZE - 1u);
    if ((u64)base_off + m.image_size > PS2_RAM_SIZE) return -1;

    snprintf(img_path, sizeof img_path, "%s/ps2_image.bin", cache_dir);
    fp = fopen(img_path, "rb");
    if (!fp) return -1;
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (fsz != (long)m.image_size) {
        fclose(fp);
        return -1;
    }
    memset(ps2_ram + base_off, 0, m.image_size);
    if (fread(ps2_ram + base_off, 1, m.image_size, fp) != m.image_size) {
        fclose(fp);
        return -1;
    }
    fclose(fp);

    *out_meta = m;
    ps2_log("cleanroom: loaded cached memory image (%u bytes at %08X, text %08X..%08X)",
            m.image_size, m.image_base, m.text_lo, m.text_hi);
    return 0;
}

static void save_cached_image(const char *cache_dir, const ac5_elf_meta *m) {
    char tmp_path[1200], final_path[1200];
    FILE *fp;
    if (!cache_dir || !*cache_dir || !ps2_ram) return;

    u32 base_off = m->image_base & (PS2_RAM_SIZE - 1u);
    if ((u64)base_off + m->image_size > PS2_RAM_SIZE) return;

    snprintf(tmp_path, sizeof tmp_path, "%s/ps2_image.bin.tmp", cache_dir);
    snprintf(final_path, sizeof final_path, "%s/ps2_image.bin", cache_dir);
    fp = fopen(tmp_path, "wb");
    if (fp) {
        size_t wr = fwrite(ps2_ram + base_off, 1, m->image_size, fp);
        fclose(fp);
        if (wr == m->image_size) rename(tmp_path, final_path);
        else remove(tmp_path);
    }

    snprintf(tmp_path, sizeof tmp_path, "%s/ps2_elf_meta.bin.tmp", cache_dir);
    snprintf(final_path, sizeof final_path, "%s/ps2_elf_meta.bin", cache_dir);
    fp = fopen(tmp_path, "wb");
    if (fp) {
        size_t wr = fwrite(m, 1, sizeof *m, fp);
        fclose(fp);
        if (wr == sizeof *m) rename(tmp_path, final_path);
        else remove(tmp_path);
    }
}

static int parse_and_load_elf(const u8 *elf, u32 elf_size, ac5_elf_meta *out_meta,
                              char *err_buf, size_t err_cap) {
    if (elf_size < 52u || elf[0] != 0x7F || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F') {
        set_err(err_buf, err_cap, "SLUS_208.51 is not a valid ELF executable.");
        return -1;
    }
    if (elf[4] != 1u || elf[5] != 1u) {
        set_err(err_buf, err_cap, "SLUS_208.51 is not a 32-bit little-endian ELF.");
        return -1;
    }
    u16 e_machine   = rd16le(elf + 0x12);
    u32 e_entry     = rd32le(elf + 0x18);
    u32 e_phoff     = rd32le(elf + 0x1C);
    u32 e_shoff     = rd32le(elf + 0x20);
    u16 e_phentsize = rd16le(elf + 0x2A);
    u16 e_phnum     = rd16le(elf + 0x2C);
    u16 e_shentsize = rd16le(elf + 0x2E);
    u16 e_shnum     = rd16le(elf + 0x30);
    u16 e_shstrndx  = rd16le(elf + 0x32);

    if (e_machine != 8u) {
        set_err(err_buf, err_cap, "SLUS_208.51 is not a MIPS ELF binary.");
        return -1;
    }
    if (e_phnum == 0 || e_phentsize < 32u || (u64)e_phoff + (u64)e_phnum * e_phentsize > elf_size) {
        set_err(err_buf, err_cap, "SLUS_208.51 has invalid ELF program headers.");
        return -1;
    }

    u32 img_base = 0xFFFFFFFFu, img_top = 0u;
    u32 exec_lo = 0xFFFFFFFFu, exec_hi = 0u;
    int load_count = 0;

    for (u16 i = 0; i < e_phnum; i++) {
        const u8 *ph = elf + e_phoff + (u32)i * e_phentsize;
        u32 p_type   = rd32le(ph + 0x00);
        u32 p_offset = rd32le(ph + 0x04);
        u32 p_vaddr  = rd32le(ph + 0x08);
        u32 p_filesz = rd32le(ph + 0x10);
        u32 p_memsz  = rd32le(ph + 0x14);
        u32 p_flags  = rd32le(ph + 0x18);
        if (p_type != 1u || p_memsz == 0u) continue;
        if (p_filesz > p_memsz || (u64)p_offset + p_filesz > elf_size) {
            set_err(err_buf, err_cap, "SLUS_208.51 PT_LOAD segment out of bounds.");
            return -1;
        }
        if ((u64)p_vaddr + p_memsz > PS2_RAM_SIZE) {
            set_err(err_buf, err_cap, "SLUS_208.51 segment exceeds 32 MB EE RAM.");
            return -1;
        }
        if (p_vaddr < img_base) img_base = p_vaddr;
        if (p_vaddr + p_memsz > img_top) img_top = p_vaddr + p_memsz;
        if ((p_flags & 1u) && p_filesz > 0u) {
            if (p_vaddr < exec_lo) exec_lo = p_vaddr;
            if (p_vaddr + p_filesz > exec_hi) exec_hi = p_vaddr + p_filesz;
        }
        load_count++;
    }
    if (load_count == 0 || img_top <= img_base) {
        set_err(err_buf, err_cap, "SLUS_208.51 contains no loadable segments.");
        return -1;
    }

    memset(ps2_ram + img_base, 0, img_top - img_base);
    for (u16 i = 0; i < e_phnum; i++) {
        const u8 *ph = elf + e_phoff + (u32)i * e_phentsize;
        u32 p_type   = rd32le(ph + 0x00);
        u32 p_offset = rd32le(ph + 0x04);
        u32 p_vaddr  = rd32le(ph + 0x08);
        u32 p_filesz = rd32le(ph + 0x10);
        u32 p_memsz  = rd32le(ph + 0x14);
        if (p_type != 1u || p_memsz == 0u || p_filesz == 0u) continue;
        memcpy(ps2_ram + p_vaddr, elf + p_offset, p_filesz);
    }

    /* Refine .text bounds from section headers (excluding .vutext, matching tools/ps2recomp/elf.py) */
    u32 text_lo = 0xFFFFFFFFu, text_hi = 0u;
    if (e_shoff && e_shnum > 0 && e_shentsize >= 40u
        && (u64)e_shoff + (u64)e_shnum * e_shentsize <= elf_size
        && e_shstrndx < e_shnum) {
        const u8 *shstr_hdr = elf + e_shoff + (u32)e_shstrndx * e_shentsize;
        u32 shstr_off  = rd32le(shstr_hdr + 0x10);
        u32 shstr_size = rd32le(shstr_hdr + 0x14);
        const char *shstr = ((u64)shstr_off + shstr_size <= elf_size)
                          ? (const char *)(elf + shstr_off) : NULL;
        for (u16 i = 0; i < e_shnum; i++) {
            const u8 *sh = elf + e_shoff + (u32)i * e_shentsize;
            u32 sh_name  = rd32le(sh + 0x00);
            u32 sh_flags = rd32le(sh + 0x08);
            u32 sh_addr  = rd32le(sh + 0x0C);
            u32 sh_size  = rd32le(sh + 0x14);
            if (!(sh_flags & 0x2u) || !(sh_flags & 0x4u) || sh_size == 0u) continue;
            if (shstr && sh_name < shstr_size) {
                size_t max_len = shstr_size - sh_name;
                if (strncmp(shstr + sh_name, ".vutext", max_len) == 0) continue;
            }
            if (sh_addr < text_lo) text_lo = sh_addr;
            if (sh_addr + sh_size > text_hi) text_hi = sh_addr + sh_size;
        }
    }
    if (text_hi <= text_lo) {
        text_lo = exec_lo;
        text_hi = exec_hi;
    }
    if (text_hi <= text_lo) {
        set_err(err_buf, err_cap, "SLUS_208.51 has no executable .text range.");
        return -1;
    }

    memset(out_meta, 0, sizeof *out_meta);
    out_meta->magic = AC5_META_MAGIC;
    out_meta->version = AC5_META_VERSION;
    out_meta->entry_point = e_entry;
    out_meta->image_base = img_base;
    out_meta->image_size = img_top - img_base;
    out_meta->text_lo = text_lo;
    out_meta->text_hi = text_hi;
    memcpy(out_meta->elf_sha256, AC5_EXPECTED_ELF_SHA256, 32);

    ps2_log("cleanroom: ELF loaded entry=%08X image=%08X..%08X (%u bytes) text=%08X..%08X",
            e_entry, img_base, img_top, out_meta->image_size, text_lo, text_hi);
    return 0;
}

/* ---- Public API ---- */

void ps2_cleanroom_init_tables(void) {
    /* Tables are initialized once the user's ELF is processed by ps2_cleanroom_process_disc(). */
}

int ps2_cleanroom_process_disc(const char *cache_dir,
                                 ps2_cleanroom_progress_fn cb,
                                 void *user,
                                 char *err_buf,
                                 size_t err_cap) {
    if (!ps2_vfs_ready()) {
        set_err(err_buf, err_cap, "Disc filesystem is not open.");
        return -1;
    }
    if (!ps2_ram) {
        set_err(err_buf, err_cap, "Guest RAM has not been initialized.");
        return -1;
    }

    report_progress(cb, user, 0.05f, "Locating SLUS_208.51 on disc...");
    const ps2_disc_file *elf_file = ps2_vfs_find("SLUS_208.51");
    if (!elf_file) {
        if (ps2_vfs_find("SCES_524.24")) {
            set_err(err_buf, err_cap,
                    "This is the PAL (SCES-52424) version. Only the USA NTSC-U (SLUS-20851) disc is supported.");
        } else if (ps2_vfs_find("SLPS_254.18")) {
            set_err(err_buf, err_cap,
                    "This is the Japanese (SLPS-25418) version. Only the USA NTSC-U (SLUS-20851) disc is supported.");
        } else {
            set_err(err_buf, err_cap,
                    "SLUS_208.51 not found. Please select a valid USA NTSC-U (SLUS-20851) PS2 ISO or CHD.");
        }
        return -1;
    }
    if (elf_file->size != AC5_EXPECTED_ELF_SIZE) {
        char msg[256];
        snprintf(msg, sizeof msg,
                 "Invalid SLUS_208.51 size (%u bytes; expected %u bytes for NTSC-U SLUS-20851).",
                 elf_file->size, AC5_EXPECTED_ELF_SIZE);
        set_err(err_buf, err_cap, msg);
        return -1;
    }

    ac5_elf_meta meta;
    if (try_load_cached_image(cache_dir, &meta) == 0) {
        report_progress(cb, user, 0.80f, "Loaded cached ELF image. Initializing R5900 tables...");
    } else {
        u8 *elf_buf = (u8 *)malloc(AC5_EXPECTED_ELF_SIZE);
        if (!elf_buf) {
            set_err(err_buf, err_cap, "Out of memory allocating 3.5 MB ELF buffer.");
            return -1;
        }

        sha256_ctx sha;
        sha256_init(&sha);
        u32 pos = 0;
        const u32 chunk_sz = 64u * 1024u;
        while (pos < AC5_EXPECTED_ELF_SIZE) {
            u32 take = AC5_EXPECTED_ELF_SIZE - pos;
            if (take > chunk_sz) take = chunk_sz;
            int got = ps2_vfs_read(elf_file, pos, take, elf_buf + pos);
            if (got <= 0) {
                free(elf_buf);
                set_err(err_buf, err_cap, "Failed reading SLUS_208.51 from disc.");
                return -1;
            }
            sha256_update(&sha, elf_buf + pos, (size_t)got);
            pos += (u32)got;
            float frac = 0.10f + 0.45f * ((float)pos / (float)AC5_EXPECTED_ELF_SIZE);
            report_progress(cb, user, frac, "Reading & hashing SLUS_208.51...");
        }

        u8 digest[32];
        sha256_final(&sha, digest);
        report_progress(cb, user, 0.60f, "Verifying NTSC-U SLUS-20851 SHA-256...");
        if (memcmp(digest, AC5_EXPECTED_ELF_SHA256, 32) != 0) {
            free(elf_buf);
            set_err(err_buf, err_cap,
                    "SLUS_208.51 SHA-256 mismatch. Only the USA NTSC-U (SLUS-20851) disc image is supported.");
            return -2;
        }

        report_progress(cb, user, 0.68f, "Extracting ELF segments into EE RAM...");
        if (parse_and_load_elf(elf_buf, AC5_EXPECTED_ELF_SIZE, &meta, err_buf, err_cap) != 0) {
            free(elf_buf);
            return -1;
        }
        free(elf_buf);

        report_progress(cb, user, 0.78f, "Saving local binary cache...");
        save_cached_image(cache_dir, &meta);
    }

    g_entry_point = meta.entry_point;
    g_text_lo = meta.text_lo;
    g_text_hi = meta.text_hi;

    report_progress(cb, user, 0.94f, "Initializing native ARM64 recompiler...");
    ps2_arm64_jit_init(cache_dir, meta.text_lo, meta.text_hi, meta.elf_sha256,
                       k_cleanroom_overrides,
                       (unsigned)(sizeof(k_cleanroom_overrides) / sizeof(k_cleanroom_overrides[0])),
                       k_cleanroom_hooks,
                       (unsigned)(sizeof(k_cleanroom_hooks) / sizeof(k_cleanroom_hooks[0])));

    report_progress(cb, user, 0.97f, "Binding HLE overrides & R5900 execution engine...");
    if (ps2_r5900_init(meta.text_lo, meta.text_hi,
                       k_cleanroom_overrides,
                       (unsigned)(sizeof(k_cleanroom_overrides) / sizeof(k_cleanroom_overrides[0])),
                       k_cleanroom_hooks,
                       (unsigned)(sizeof(k_cleanroom_hooks) / sizeof(k_cleanroom_hooks[0]))) != 0) {
        set_err(err_buf, err_cap, "Failed initializing R5900 execution engine.");
        return -1;
    }

    atomic_store_explicit(&g_ready, 1, memory_order_release);
    report_progress(cb, user, 1.0f, "Ready to boot guest executable.");
    return 0;
}

int ps2_cleanroom_is_ready(void) {
    return atomic_load_explicit(&g_ready, memory_order_acquire);
}

u32 ps2_cleanroom_entry_point(void) {
    return g_entry_point;
}

void ps2_cleanroom_dispatch(ps2_ctx *ctx, u32 addr) {
    if (!ps2_cleanroom_is_ready()) {
        ps2_log("cleanroom: dispatch to %08X before disc processed", addr);
        return;
    }
    if (ps2_arm64_jit_is_active()) {
        ps2_arm64_jit_dispatch(ctx, addr);
    } else {
        ps2_r5900_dispatch(ctx, addr);
    }
}

ps2_fn ps2_cleanroom_lookup(u32 addr) {
    for (unsigned i = 0; i < sizeof(k_cleanroom_overrides) / sizeof(k_cleanroom_overrides[0]); i++) {
        if (k_cleanroom_overrides[i].addr == addr) return k_cleanroom_overrides[i].fn;
    }
    return NULL;
}

int ps2_cleanroom_fn_known(u32 addr) {
    return (addr >= g_text_lo && addr < g_text_hi && (addr & 3u) == 0u);
}

void ps2_cleanroom_text_bounds(u32 *lo, u32 *hi) {
    if (lo) *lo = g_text_lo;
    if (hi) *hi = g_text_hi;
}

void ps2_cleanroom_slerp_stats(u64 *slerp_clamps, u64 *acosf_clamps) {
    if (slerp_clamps) *slerp_clamps = atomic_load_explicit(&g_slerp_clamps, memory_order_relaxed);
    if (acosf_clamps) *acosf_clamps = atomic_load_explicit(&g_acosf_clamps, memory_order_relaxed);
}

int ps2_cleanroom_selftest(void) {
    int fails = 0;
    /* FIPS-180-4 SHA-256(""); e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855 */
    static const u8 k_empty[32] = {
        0xe3,0xb0,0xc4,0x42,0x98,0xfc,0x1c,0x14,0x9a,0xfb,0xf4,0xc8,0x99,0x6f,0xb9,0x24,
        0x27,0xae,0x41,0xe4,0x64,0x9b,0x93,0x4c,0xa4,0x95,0x99,0x1b,0x78,0x52,0xb8,0x55
    };
    /* FIPS-180-4 SHA-256("abc"); ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad */
    static const u8 k_abc[32] = {
        0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
        0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad
    };
    sha256_ctx c;
    u8 out[32];

    sha256_init(&c);
    sha256_final(&c, out);
    if (memcmp(out, k_empty, 32) != 0) {
        ps2_log("cleanroom selftest: SHA-256 empty failed");
        fails++;
    }

    sha256_init(&c);
    sha256_update(&c, "abc", 3);
    sha256_final(&c, out);
    if (memcmp(out, k_abc, 32) != 0) {
        ps2_log("cleanroom selftest: SHA-256 'abc' failed");
        fails++;
    }

    if (ps2_r5900_selftest() != 0) fails++;
    if (ps2_arm64_jit_selftest() != 0) fails++;
    {
        u64 saved_slerp = atomic_load_explicit(&g_slerp_clamps, memory_order_relaxed);
        u64 saved_acosf = atomic_load_explicit(&g_acosf_clamps, memory_order_relaxed);
        atomic_store_explicit(&g_slerp_clamps, 0u, memory_order_relaxed);
        atomic_store_explicit(&g_acosf_clamps, 0u, memory_order_relaxed);

        ps2_ctx tctx;
        memset(&tctx, 0, sizeof tctx);
        tctx.f[20].u = 0x3F800001u; /* +1.00000012f */
        tctx.f[1].u  = 0x3F7FFFFFu; /* +0.99999994f */
        hook_slerp_clamp_dot(&tctx);
        if (tctx.f[20].u != 0x3F800000u || tctx.f[1].u != 0x3F7FFFFFu) {
            ps2_log("cleanroom selftest: hook_slerp_clamp_dot failed (f20=%08X f1=%08X)",
                    tctx.f[20].u, tctx.f[1].u);
            fails++;
        }

        tctx.f[12].f = 1.00000012f;
        hook_acosf_clamp_domain(&tctx);
        if (tctx.f[12].f != 1.0f) {
            ps2_log("cleanroom selftest: hook_acosf_clamp_domain(+eps) failed (%08X)", tctx.f[12].u);
            fails++;
        }
        tctx.f[12].f = -1.00000012f;
        hook_acosf_clamp_domain(&tctx);
        if (tctx.f[12].f != -1.0f) {
            ps2_log("cleanroom selftest: hook_acosf_clamp_domain(-eps) failed (%08X)", tctx.f[12].u);
            fails++;
        }
        tctx.f[12].f = 1.5f;
        hook_acosf_clamp_domain(&tctx);
        if (tctx.f[12].f != 1.5f) {
            ps2_log("cleanroom selftest: hook_acosf_clamp_domain(1.5) failed (%08X)", tctx.f[12].u);
            fails++;
        }
        if (atomic_load_explicit(&g_slerp_clamps, memory_order_relaxed) != 1u
            || atomic_load_explicit(&g_acosf_clamps, memory_order_relaxed) != 2u) {
            ps2_log("cleanroom selftest: clamp counters unexpected");
            fails++;
        }

        atomic_store_explicit(&g_slerp_clamps, saved_slerp, memory_order_relaxed);
        atomic_store_explicit(&g_acosf_clamps, saved_acosf, memory_order_relaxed);
    }
    ps2_log("cleanroom selftest: %s", fails ? "FAILED" : "PASSED");
    return fails ? 1 : 0;
}

#ifdef PS2_NO_MODS
void ps2_mod_init(void) {}
void ps2_mod_start(void) {}
void ps2_mod_report(void) {}
void ps2_lua_report(void) {}
void ps2_modapi_field_tick(void) {}
void ps2_modapi_input(ps2_pad_state *pads, int ports) { (void)pads; (void)ports; }
#endif
