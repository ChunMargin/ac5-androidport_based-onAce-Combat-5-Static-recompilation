#version 450
#extension GL_GOOGLE_include_directive : require
/*
 * Based on upstream PS2 runtime by sal063 (Apache-2.0).
 * Android port modifications Copyright (c) 2026 Noe Marley Ginting.
 * SPDX-License-Identifier: Apache-2.0
 */

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec3 v_stq;
layout(location = 2) in float v_fog;
layout(location = 3) flat in uint v_round_uv;

#ifndef NO_DUAL_SRC_BLEND
layout(location = 0, index = 0) out vec4 out_color;
layout(location = 0, index = 1) out vec4 out_blend;
#else
layout(location = 0) out vec4 out_color;
#endif

layout(set = 0, binding = 0) uniform sampler2D tex;
#if defined(DATE_SUBPASS) || defined(AF3_ROAA_SUBPASS)
layout(input_attachment_index = 0, set = 1, binding = 0) uniform subpassInput dsttex;
#endif

#include "gs_push.glsl"

bool gs_alpha_pass(uint atst, float ca, float aref) {
    if      (atst == 0u) return false;
    else if (atst == 1u) return true;
    else if (atst == 2u) return ca <  aref;
    else if (atst == 3u) return ca <= aref;
    else if (atst == 4u) return abs(ca - aref) < (0.5 / 128.0);
    else if (atst == 5u) return ca >= aref;
    else if (atst == 6u) return ca >  aref;
    return abs(ca - aref) >= (0.5 / 128.0);
}

#ifndef GS_FAST_LINEAR
const uint RUV_SPRITE = 1u << 29;

float gs_wrap(float t, uint mode, float lo, float hi, float size, bool own) {
    if (mode == 0u) return own ? mod(t, max(size, 1.0)) : t;
    if (mode == 1u) return clamp(t, 0.0, max(size - 1.0, 0.0));
    if (mode == 2u) return clamp(t, lo, max(hi, lo));
    return float((int(floor(t)) & int(lo)) | int(hi));
}

float sprite_round(float t, uint mode, int origin, int pixel) {
    if (mode == 0u) return t + 1.0 / 1024.0;
    float halftexel = floor(t * 2.0 + 0.5) * 0.5;
    if (abs(t - halftexel) > 1.0 / 64.0) return t;
    return halftexel + ((mode == 1u || pixel == origin) ? 1.0 : -1.0) / 64.0;
}

vec4 sample_region_repeat(vec2 tc) {
    vec2 lo = floor(tc), hi = lo + 1.0, w = fract(tc);
    ivec2 a, b, size = textureSize(tex, 0);
    a.x = int(gs_wrap(lo.x, pc.flags.z & 3u, float(pc.clamp_uv.x), float(pc.clamp_uv.y), pc.tex_size.x, true));
    b.x = int(gs_wrap(hi.x, pc.flags.z & 3u, float(pc.clamp_uv.x), float(pc.clamp_uv.y), pc.tex_size.x, true));
    a.y = int(gs_wrap(lo.y, (pc.flags.z >> 2) & 3u, float(pc.clamp_uv.z), float(pc.clamp_uv.w), pc.tex_size.y, true));
    b.y = int(gs_wrap(hi.y, (pc.flags.z >> 2) & 3u, float(pc.clamp_uv.z), float(pc.clamp_uv.w), pc.tex_size.y, true));
    a = ((a % size) + size) % size;
    b = ((b % size) + size) % size;
    return mix(mix(texelFetch(tex, a, 0), texelFetch(tex, ivec2(b.x, a.y), 0), w.x),
               mix(texelFetch(tex, ivec2(a.x, b.y), 0), texelFetch(tex, b, 0), w.x), w.y);
}

int wrap_up(int k, uint mode, int lo, int hi, int size, int s) {
    if (mode == 0u) {
        int period = max(size, 1) * s;
        return k - period * int(floor(float(k) / float(period)));
    }
    if (mode == 1u) return clamp(k, 0, max(size, 1) * s - 1);
    if (mode == 2u) return clamp(k, lo * s, max(hi, lo) * s + s - 1);
    int g = int(floor(float(k) / float(s)));
    return ((g & lo) | hi) * s + (k - g * s);
}

vec4 sample_region_repeat_up(vec2 tc) {
    int s = int(pc.tex_scale + 0.5);
    vec2 c = (tc + 0.5) * pc.tex_scale - 0.5;
    vec2 lo = floor(c), w = c - lo;
    ivec2 size = textureSize(tex, 0);
    uint mu = pc.flags.z & 3u, mv = (pc.flags.z >> 2) & 3u;
    int tw = int(pc.tex_size.x), th = int(pc.tex_size.y);
    int x0 = int(lo.x), y0 = int(lo.y);
    ivec2 a = ivec2(wrap_up(x0, mu, int(pc.clamp_uv.x), int(pc.clamp_uv.y), tw, s),
                    wrap_up(y0, mv, int(pc.clamp_uv.z), int(pc.clamp_uv.w), th, s));
    ivec2 b = ivec2(wrap_up(x0 + 1, mu, int(pc.clamp_uv.x), int(pc.clamp_uv.y), tw, s),
                    wrap_up(y0 + 1, mv, int(pc.clamp_uv.z), int(pc.clamp_uv.w), th, s));
    a -= size * ivec2(floor(vec2(a) / vec2(size)));
    b -= size * ivec2(floor(vec2(b) / vec2(size)));
    return mix(mix(texelFetch(tex, a, 0), texelFetch(tex, ivec2(b.x, a.y), 0), w.x),
               mix(texelFetch(tex, ivec2(a.x, b.y), 0), texelFetch(tex, b, 0), w.x), w.y);
}
#endif

void main() {
#ifndef NO_DUAL_SRC_BLEND
    out_blend = vec4(1.0);
#endif
    uint f = pc.flags.x;
    bool fst = ((f >> 2) & 1u) != 0u;
    uint tfx  = f & 3u;
    bool ate  = ((f >> 3) & 1u) != 0u;
    uint atst = (f >> 4) & 7u;
    float aref = float((f >> 8) & 0xFFu) / 128.0;
    bool fge  = ((f >> 16) & 1u) != 0u;
    bool tcc  = ((f >> 17) & 1u) != 0u;
    bool afkeep = ((f >> 18) & 1u) != 0u;
    bool afonly = ((f >> 20) & 1u) != 0u;
    bool fba   = ((f >> 21) & 1u) != 0u;
    vec4 c = v_color;

#ifdef GS_FAST_LINEAR
    if (pc.flags.y != 0u) {
        vec2 tc = fst ? v_stq.xy : (v_stq.xy / max(v_stq.z, 1e-9)) * pc.tex_size;
        if ((f & (1u << 25)) != 0u) tc -= 0.5;
        uint wms = pc.flags.z & 3u, wmt = (pc.flags.z >> 2) & 3u;
        if (wms == 1u) tc.x = clamp(tc.x, 0.0, max(pc.tex_size.x - 1.0, 0.0));
        else if (wms == 2u) tc.x = clamp(tc.x, float(pc.clamp_uv.x), max(float(pc.clamp_uv.y), float(pc.clamp_uv.x)));
        if (wmt == 1u) tc.y = clamp(tc.y, 0.0, max(pc.tex_size.y - 1.0, 0.0));
        else if (wmt == 2u) tc.y = clamp(tc.y, float(pc.clamp_uv.z), max(float(pc.clamp_uv.w), float(pc.clamp_uv.z)));
        vec4 t = texture(tex, (tc + 0.5) / pc.img_size);
        float af = c.a;
        vec3 rgb;
        float a;
        if (tfx == 1u) {
            rgb = t.rgb;
            a   = tcc ? t.a : af;
        } else if (tfx == 0u) {
            rgb = t.rgb * c.rgb;
            a   = tcc ? t.a * af : af;
        } else if (tfx == 2u) {
            rgb = t.rgb * c.rgb + af * (128.0 / 255.0);
            a   = tcc ? t.a + af : af;
        } else {
            rgb = t.rgb * c.rgb + af * (128.0 / 255.0);
            a   = tcc ? t.a : af;
        }
        c = vec4(rgb, a);
    } else {
        c.rgb *= 128.0 / 255.0;
    }
#else
    bool point = ((f >> 19) & 1u) != 0u;
    vec2 uv_q = (pc.flags.y != 0u && !fst)
              ? (v_stq.xy / max(v_stq.z, 1e-9)) * pc.tex_size : v_stq.xy;
    vec2 tdx = vec2(0.0), tdy = vec2(0.0);
    if (point && pc.scale > 1.0 && pc.flags.y != 0u) {
        tdx = dFdx(uv_q);
        tdy = dFdy(uv_q);
    }
    if (pc.flags.w == 1u) { out_color = vec4(1.0, 0.0, 1.0, 1.0); return; }
    if (pc.flags.w == 2u) { out_color = vec4(v_color.rgb, 1.0); return; }
    if ((f & (1u << 24)) != 0u) {
        vec2 rg = texelFetch(tex, ivec2(gl_FragCoord.xy), 0).rg;
        uint green = uint(round(rg.y * 255.0));
        uint ta = (f >> ((green & 128u) != 0u ? 27u : 26u)) & 1u;
        if ((f & (1u << 28)) != 0u && uint(round(rg.x * 255.0)) == 0u && (green & 127u) == 0u)
            ta = 0u;
        green = (green & 127u) | (ta << 7);
        out_color = vec4(rg.x, float(green) / 255.0, rg.x, float(green) / 128.0);
#ifndef NO_DUAL_SRC_BLEND
        out_blend = vec4(1.0);
#endif
        return;
    }
    bool point_rows = point && ((f >> 29) & 1u) != 0u;
#ifdef DATE_SUBPASS
    bool datm = ((f >> 23) & 1u) != 0u;
    float ad = subpassLoad(dsttex).a;
    if ((ad >= 1.0) != datm) discard;
#endif

    if (pc.flags.y != 0u) {
        vec2 tc = uv_q;
        uint ruv = v_round_uv & (RUV_SPRITE - 1u);
        bool rt_up = pc.tex_scale > 1.0;
        ivec2 pix = ivec2(0);
        vec2 sub = vec2(0.0);
        if (point) {
            bool sprite = (v_round_uv & RUV_SPRITE) != 0u;
            pix = ivec2(gl_FragCoord.xy);
            vec2 scale_xy = vec2(pc.scale_x > 0.0 ? pc.scale_x : pc.scale, pc.scale);
            if (scale_xy.x > 1.0 || scale_xy.y > 1.0) {
                vec2 nat = floor(gl_FragCoord.xy / scale_xy);
                sub = gl_FragCoord.xy - 0.5 - nat * scale_xy;
                pix = ivec2(nat);
                if (sprite || rt_up)
                    tc += (point_rows ? vec2(0.0) : tdx * ((nat.x + 0.5) * scale_xy.x - gl_FragCoord.x))
                        + tdy * ((nat.y + 0.5) * scale_xy.y - gl_FragCoord.y);
            }
            if (ruv != 0u) {
                if (!point_rows)
                    tc.x = sprite_round(tc.x, ruv & 3u,
                        int((ruv >> 4) & 4095u) - 2048, pix.x);
                tc.y = sprite_round(tc.y, (ruv >> 2) & 3u,
                    int((ruv >> 16) & 4095u) - 2048, pix.y);
            }
        } else if ((f & (1u << 25)) != 0u) {
            tc -= 0.5;
        }
        vec2 unwrapped_tc = tc;
        bool own = any(notEqual(pc.img_size, pc.tex_size));
        tc.x = gs_wrap(tc.x, pc.flags.z & 3u,
                       float(pc.clamp_uv.x), float(pc.clamp_uv.y),
                       pc.tex_size.x, own);
        tc.y = gs_wrap(tc.y, (pc.flags.z >> 2) & 3u,
                       float(pc.clamp_uv.z), float(pc.clamp_uv.w),
                       pc.tex_size.y, own);
        vec4 t;
        if (point) {
            ivec2 size = textureSize(tex, 0);
            ivec2 p = ivec2(floor(tc + (ruv == 0u ? 1.0 / 32.0 : 0.0)));
            if (rt_up) {
                int s = int(pc.tex_scale + 0.5);
                ivec2 k = clamp(ivec2(sub + 0.5), ivec2(0), ivec2(s - 1));
                if (tdx.x < 0.0) k.x = s - 1 - k.x;
                if (tdy.y < 0.0) k.y = s - 1 - k.y;
                p = p * s + k;
            }
            p = ((p % size) + size) % size;
            t = texelFetch(tex, p, 0);
        } else if ((pc.flags.z & 3u) == 3u || ((pc.flags.z >> 2) & 3u) == 3u
                   || (own && ((pc.flags.z & 3u) == 0u
                               || ((pc.flags.z >> 2) & 3u) == 0u))) {
            if (rt_up) t = sample_region_repeat_up(unwrapped_tc);
            else       t = sample_region_repeat(unwrapped_tc);
        } else {
            t = texture(tex, (tc + 0.5) / pc.img_size);
        }
        float af = c.a;
        vec3 rgb;
        float a;
        if (tfx == 1u) {
            rgb = t.rgb;
            a   = tcc ? t.a : af;
        } else if (tfx == 0u) {
            rgb = t.rgb * c.rgb;
            a   = tcc ? t.a * af : af;
        } else if (tfx == 2u) {
            rgb = t.rgb * c.rgb + af * (128.0 / 255.0);
            a   = tcc ? t.a + af : af;
        } else {
            rgb = t.rgb * c.rgb + af * (128.0 / 255.0);
            a   = tcc ? t.a : af;
        }
        c = vec4(rgb, a);
    } else {
        c.rgb *= 128.0 / 255.0;
    }
#endif

    if (fge) c.rgb = mix(pc.fogcol.rgb, c.rgb, clamp(v_fog, 0.0, 1.0));

#ifndef NO_DISCARD
    if (ate) {
        bool pass = gs_alpha_pass(atst, c.a, aref);
        if (afonly ? pass : (!pass && afkeep)) discard;
    }
#endif

#ifdef AF3_ROAA_SUBPASS
    vec4 dst = subpassLoad(dsttex);
    bool pass = gs_alpha_pass(atst, c.a, aref);
    float src_a_out = clamp(fba ? max(c.a, 1.0) : c.a, 0.0, 1.0);
    float out_a = pass ? src_a_out : dst.a;
    uint rbm = pc.mesh_pad;
    if (rbm == 0u) {
        out_color = vec4(clamp(c.rgb, 0.0, 2.0), out_a);
    } else {
        vec3 cs = clamp(c.rgb, 0.0, 1.0);
        float as = clamp(c.a, 0.0, 1.0);
        vec3 rgb;
        if      (rbm == 1u) rgb = cs * as + dst.rgb * (1.0 - as);
        else if (rbm == 2u) rgb = cs * as + dst.rgb;
        else if (rbm == 3u) rgb = cs * as;
        else if (rbm == 4u) rgb = dst.rgb - cs * as;
        else if (rbm == 5u) rgb = cs * (1.0 - as) + dst.rgb * as;
        else if (rbm == 6u) rgb = (cs - dst.rgb) * as;
        else if (rbm == 7u) rgb = cs + dst.rgb * as;
        else                rgb = dst.rgb * (1.0 - as);
        out_color = vec4(clamp(rgb, 0.0, 1.0), out_a);
    }
#elif !defined(NO_DUAL_SRC_BLEND)
    if ((f & (1u << 30)) != 0u) {
        bool pass = gs_alpha_pass(atst, c.a, aref);
        float src_a = clamp(c.a, 0.0, 1.0);
        if (fba) c.a = max(c.a, 1.0);
        out_blend = vec4(src_a, src_a, src_a, pass ? 1.0 : 0.0);
        out_color = vec4(clamp(c.rgb, 0.0, 2.0), pass ? clamp(c.a, 0.0, 1.0) : 0.0);
    } else {
        out_blend = vec4(0.0, 0.0, 0.0, clamp(c.a, 0.0, 1.0));
        if (fba) c.a = max(c.a, 1.0);
        out_color = clamp(c, vec4(0.0), vec4(2.0));
    }
#else
    if (fba) c.a = max(c.a, 1.0);
    out_color = vec4(clamp(c.rgb, 0.0, 2.0), clamp(c.a, 0.0, 1.0));
#endif
}
