#version 450
/*
 * Based on upstream PS2 runtime by sal063 (Apache-2.0).
 * Android port modifications Copyright (c) 2026 Noe Marley Ginting.
 * SPDX-License-Identifier: Apache-2.0
 */

layout(set = 0, binding = 0) uniform sampler2D depth_img;
layout(set = 1, binding = 0) uniform sampler2D color_img;

layout(push_constant) uniform PC {
    vec4  box;
    vec2  color_off;
    float sun_z;
    float use_alpha;
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

void main() {
    if (pc.sun_z < 0.0 || pc.box.z <= pc.box.x || pc.box.w <= pc.box.y) {
        out_color = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    ivec2 dsize = textureSize(depth_img, 0);
    ivec2 csize = textureSize(color_img, 0);
    vec2 span = max(pc.box.zw - pc.box.xy, vec2(0.0));
    int nx = clamp(int(ceil(span.x)), 1, 24);
    int ny = clamp(int(ceil(span.y)), 1, 24);
    float sum = 0.0;
    for (int j = 0; j < ny; j++) {
        for (int i = 0; i < nx; i++) {
            vec2 rel = ((vec2(i, j) + 0.5) / vec2(nx, ny)) * span;
            ivec2 qd = clamp(ivec2(floor(pc.box.xy + rel)), ivec2(0), dsize - 1);
            float d = texelFetch(depth_img, qd, 0).r;
            float w = (d <= pc.sun_z) ? 1.0 : 0.0;
            if (w > 0.0 && pc.use_alpha > 0.5) {
                ivec2 qc = clamp(ivec2(floor(pc.color_off + rel)), ivec2(0), csize - 1);
                w *= clamp(1.0 - 2.0 * texelFetch(color_img, qc, 0).a, 0.0, 1.0);
            }
            sum += w;
        }
    }
    float frac = sum / float(nx * ny);
    out_color = vec4(frac, frac, frac, 1.0);
}
