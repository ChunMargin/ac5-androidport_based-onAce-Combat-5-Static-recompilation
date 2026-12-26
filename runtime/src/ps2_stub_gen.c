/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ps2_runtime.h"

/*
 * Stub symbols used only when building Android smoke tests (-DPS2_ANDROID_STUB=ON)
 * before the user generates the recompiled C files from SLUS_208.51.
 */
const u32 ps2_image_base = 0x00100000u;
const u32 ps2_image_size = 0u;

const ps2_func_entry ps2_func_table[] = {
    { 0u, NULL }
};
const unsigned ps2_func_count = 0u;
const u32 ps2_entry_point = 0x00100000u;

const ps2_symbol ps2_symbols[] = {
    { 0u, "" }
};
const unsigned ps2_symbol_count = 0u;
