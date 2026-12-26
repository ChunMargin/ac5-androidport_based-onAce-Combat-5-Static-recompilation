/*
 * Shared 96-byte push-constant layout matching gs_push in runtime/src/ps2_video.c.
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

layout(push_constant) uniform PC {
    vec2  inv_size;
    vec2  tex_size;
    uvec4 flags;
    vec4  fogcol;
    uvec4 clamp_uv;
    vec2  img_size;
    float scale;
    float point_size;
    float tex_scale;
    float scale_x;
    uint  mesh_block;
    uint  mesh_pad;
} pc;
