/*
 * Based on upstream PS2 runtime by sal063 (Apache-2.0).
 * Android port modifications Copyright (c) 2026 Noe Marley Ginting.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef RN_VP_INT_H
#define RN_VP_INT_H

#include "rn_int.h"

#include <math.h>
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#define VP_QW_MASK 0x3FFu

typedef struct {
    ps2_vf *vf;
    u16 *vi;
    u8 *mem;
    u32 top;
    u32 tpc;
    u32 clip;
    u32 r;
    float q, p;
    int native;
} vpx;

typedef int (*vp_fn)(vpx *x, u32 pc, u32 *kick_at);

enum { VP_MX = 8, VP_MY = 4, VP_MZ = 2, VP_MW = 1, VP_MXYZ = 14, VP_MALL = 15 };

static inline float *vp_F(vpx *x, int r) { return x->vf[r].f; }

static inline const u8 *vp_q(vpx *x, u32 a) { return x->mem + ((a & VP_QW_MASK) * 16u); }

static inline void vp_lq(vpx *x, int r, u32 a, u32 mask) {
    const u8 *p = vp_q(x, a);
    if (mask == VP_MALL) { memcpy(x->vf[r].f, p, 16); return; }
    if (mask == VP_MXYZ) { memcpy(x->vf[r].f, p, 12); return; }
    for (int i = 0; i < 4; i++)
        if ((mask >> (3 - i)) & 1) memcpy(&x->vf[r].f[i], p + i * 4, 4);
}
static inline void vp_rd(vpx *x, u32 a, float *out) { memcpy(out, vp_q(x, a), 16); }
static inline float vp_rd_lane(vpx *x, u32 a, int lane) {
    float f;
    memcpy(&f, vp_q(x, a) + (u32)lane * 4u, 4);
    return f;
}
static inline void vp_sq(vpx *x, u32 a, const float *v, u32 mask) {
    u8 *p = x->mem + ((a & VP_QW_MASK) * 16u);
    if (mask == VP_MALL) { memcpy(p, v, 16); return; }
    if (mask == VP_MXYZ) { memcpy(p, v, 12); return; }
    for (int i = 0; i < 4; i++)
        if ((mask >> (3 - i)) & 1) memcpy(p + i * 4, &v[i], 4);
}
static inline u16 vp_ilw(vpx *x, u32 a, int lane) {
    u16 v;
    memcpy(&v, vp_q(x, a) + (u32)lane * 4u, 2);
    return v;
}
static inline void vp_isw(vpx *x, u32 a, int lane, u16 v16) {
    u32 v = v16;
    memcpy(x->mem + ((a & VP_QW_MASK) * 16u) + (u32)lane * 4u, &v, 4);
}

static inline void vp_rows(float *o, const float *r0, const float *r1,
                           const float *r2, const float *r3,
                           float a, float b, float c, float d, u32 mask) {
#if defined(__aarch64__)
    if (mask == VP_MALL || mask == VP_MXYZ) {
        /* Strictly non-fused vmul + vadd for IEEE-754 bit-exactness with scalar. */
        float32x4_t acc = vmulq_n_f32(vld1q_f32(r0), a);
        acc = vaddq_f32(acc, vmulq_n_f32(vld1q_f32(r1), b));
        acc = vaddq_f32(acc, vmulq_n_f32(vld1q_f32(r2), c));
        acc = vaddq_f32(acc, vmulq_n_f32(vld1q_f32(r3), d));
        if (mask == VP_MALL) {
            vst1q_f32(o, acc);
        } else {
            float tmp[4];
            vst1q_f32(tmp, acc);
            memcpy(o, tmp, 12);
        }
        return;
    }
#endif
    for (int i = 0; i < 4; i++) {
        float acc;
        if (!((mask >> (3 - i)) & 1)) continue;
        acc = r0[i] * a;
        acc = acc + r1[i] * b;
        acc = acc + r2[i] * c;
        o[i] = acc + r3[i] * d;
    }
}

static inline void vp_rows_ps2(float *o, const float *r0, const float *r1,
                               const float *r2, const float *r3, const float *p) {
    float q[4] = { p[0], p[1], p[2], p[3] };
#if defined(__aarch64__)
    {
        const uint32x4_t abs_mask = vdupq_n_u32(0x7FFFFFFFu);
        const uint32x4_t one = vdupq_n_u32(1u);
        float32x4_t v0 = vld1q_f32(r0);
        float32x4_t v1 = vld1q_f32(r1);
        float32x4_t v2 = vld1q_f32(r2);
        float32x4_t v3 = vld1q_f32(r3);
        float32x4_t qv = vld1q_f32(q);
        float32x4_t m0 = vmulq_laneq_f32(v0, qv, 0);
        float32x4_t m1 = vmulq_laneq_f32(v1, qv, 1);
        float32x4_t m2 = vmulq_laneq_f32(v2, qv, 2);
        float32x4_t m3 = vmulq_laneq_f32(v3, qv, 3);
        float32x4_t s1 = vaddq_f32(m0, m1);
        float32x4_t s2 = vaddq_f32(s1, m2);
        float32x4_t s3 = vaddq_f32(s2, m3);
        uint32x4_t a, hi, lo;
        /* Track max |x| and min (|x| - 1): +0/-0 wrap to 0xFFFFFFFF (normal-safe),
         * subnormals stay < 0x007FFFFF, Inf/NaN stay >= 0x7F800000. */
        a = vandq_u32(vreinterpretq_u32_f32(v0), abs_mask); hi = a; lo = vsubq_u32(a, one);
        a = vandq_u32(vreinterpretq_u32_f32(v1), abs_mask); hi = vmaxq_u32(hi, a); lo = vminq_u32(lo, vsubq_u32(a, one));
        a = vandq_u32(vreinterpretq_u32_f32(v2), abs_mask); hi = vmaxq_u32(hi, a); lo = vminq_u32(lo, vsubq_u32(a, one));
        a = vandq_u32(vreinterpretq_u32_f32(v3), abs_mask); hi = vmaxq_u32(hi, a); lo = vminq_u32(lo, vsubq_u32(a, one));
        a = vandq_u32(vreinterpretq_u32_f32(qv), abs_mask); hi = vmaxq_u32(hi, a); lo = vminq_u32(lo, vsubq_u32(a, one));
        a = vandq_u32(vreinterpretq_u32_f32(m0), abs_mask); hi = vmaxq_u32(hi, a); lo = vminq_u32(lo, vsubq_u32(a, one));
        a = vandq_u32(vreinterpretq_u32_f32(m1), abs_mask); hi = vmaxq_u32(hi, a); lo = vminq_u32(lo, vsubq_u32(a, one));
        a = vandq_u32(vreinterpretq_u32_f32(m2), abs_mask); hi = vmaxq_u32(hi, a); lo = vminq_u32(lo, vsubq_u32(a, one));
        a = vandq_u32(vreinterpretq_u32_f32(m3), abs_mask); hi = vmaxq_u32(hi, a); lo = vminq_u32(lo, vsubq_u32(a, one));
        a = vandq_u32(vreinterpretq_u32_f32(s1), abs_mask); hi = vmaxq_u32(hi, a); lo = vminq_u32(lo, vsubq_u32(a, one));
        a = vandq_u32(vreinterpretq_u32_f32(s2), abs_mask); hi = vmaxq_u32(hi, a); lo = vminq_u32(lo, vsubq_u32(a, one));
        a = vandq_u32(vreinterpretq_u32_f32(s3), abs_mask); hi = vmaxq_u32(hi, a); lo = vminq_u32(lo, vsubq_u32(a, one));
        uint32x4_t bad = vorrq_u32(vcgeq_u32(hi, vdupq_n_u32(0x7F800000u)),
                                   vcltq_u32(lo, vdupq_n_u32(0x007FFFFFu)));
        if (PS2_LIKELY(vmaxvq_u32(bad) == 0u)) {
            vst1q_f32(o, s3);
            return;
        }
    }
#endif
    for (int i = 0; i < 4; i++) {
        float acc = ps2_fmul(r0[i], q[0]);
        acc = ps2_fadd(acc, ps2_fmul(r1[i], q[1]));
        acc = ps2_fadd(acc, ps2_fmul(r2[i], q[2]));
        o[i] = ps2_fadd(acc, ps2_fmul(r3[i], q[3]));
    }
}

static inline s32 vp_ftoi(float f, int sh) { return ps2_cvt_w_s(f * (float)(1u << sh)); }
static inline float vp_itof(s32 v, int sh) { return (float)v / (float)(1u << sh); }
static inline float vp_lane_itof(float bits, int sh) {
    s32 v;
    memcpy(&v, &bits, 4);
    return vp_itof(v, sh);
}
static inline float vp_lane_ftoi(float f, int sh) {
    s32 v = vp_ftoi(f, sh);
    float r;
    memcpy(&r, &v, 4);
    return r;
}
static inline void vp_ftoi4_neon(const float *in, int sh, float *out_bits) {
#if defined(__aarch64__)
    float32x4_t v = vmulq_n_f32(vld1q_f32(in), (float)(1u << sh));
    uint32x4_t nan_m = vmvnq_u32(vceqq_f32(v, v));
    if (PS2_LIKELY(vmaxvq_u32(nan_m) == 0u)) {
        s32 tmp[4];
        vst1q_s32(tmp, vcvtq_s32_f32(v));
        memcpy(out_bits, tmp, 16);
        return;
    }
#endif
    for (int i = 0; i < 4; i++) out_bits[i] = vp_lane_ftoi(in[i], sh);
}
static inline float vp_max(float a, float b) { return a > b ? a : b; }
static inline float vp_min(float a, float b) { return a < b ? a : b; }

void pkt_put(u32 idx, const u32 w[4]);
void pkt_putf(u32 idx, const float *f);
void pkt_put_xyzf(u32 idx, const float *pre, s32 wlane);
u32 pkt_len(void);
void pkt_flush(void);
void pkt_kick(u32 at);

int  rn_vp_model(vpx *x, u32 pc, u32 *kick_at);
int  rn_vp_aircraft(vpx *x, u32 pc, u32 *kick_at);
int  rn_vp_hangar(vpx *x, u32 pc, u32 *kick_at);
int  rn_vp_part(vpx *x, u32 pc, u32 *kick_at);
int  rn_vp_terrain(vpx *x, u32 pc, u32 *kick_at);
int  rn_vp_detail(vpx *x, u32 pc, u32 *kick_at);
int  rn_vp_shadow(vpx *x, u32 pc, u32 *kick_at);
int  rn_vp_trees(vpx *x, u32 pc, u32 *kick_at);
int  rn_vp_loadmap(vpx *x, u32 pc, u32 *kick_at);
int  rn_vp_lit(vpx *x, u32 pc, u32 *kick_at);
int  rn_vp_skin(vpx *x, u32 pc, u32 *kick_at);
int  rn_vp_fx1(vpx *x, u32 pc, u32 *kick_at);
int  rn_vp_fx2(vpx *x, u32 pc, u32 *kick_at);
int  rn_vp_rain(vpx *x, u32 pc, u32 *kick_at);
int  rn_vp_flat(vpx *x, u32 pc, u32 *kick_at);
void rn_vp_model_report(void);
void rn_vp_terrain_report(void);
void rn_vp_shadow_report(void);
void rn_vp_sprite_report(void);
void rn_vp_load_report(void);
void rn_vp_lit_report(void);
void rn_vp_fx_report(void);
void rn_vp_flat_report(void);

int vp_mesh_wanted(void);

static inline int vp_tag_prim(vpx *x, u32 tmpl, u32 *prim) {
    u64 tag;
    memcpy(&tag, vp_q(x, tmpl), 8);
    if (!((tag >> 46) & 1u)) return 0;
    *prim = (u32)((tag >> 47) & 0x7FFu);
    return 1;
}

static inline int vp_prim_tris(u32 prim) {
    u32 t = prim & 7u;
    return t == 3u || t == 4u || t == 5u;
}

static inline int vp_tri_of(u32 prim_type, u32 k, u32 idx[3]) {
    if (k < 2u) return 0;
    if (prim_type == 3u) {
        if (k % 3u != 2u) return 0;
        idx[0] = k - 2u; idx[1] = k - 1u; idx[2] = k;
    } else if (prim_type == 5u) {
        idx[0] = 0; idx[1] = k - 1u; idx[2] = k;
    } else {
        idx[0] = k - 2u; idx[1] = k - 1u; idx[2] = k;
    }
    return 1;
}

static inline u32 vp_tri_indices(u32 prim_type, u32 count, int cull, u16 parity_base,
                                 u16 flags, u32 *idx) {
    u32 ni = 0;
    if (prim_type == 4u) {
        if (!cull) {
            for (u32 k = 2; k < count; k++) {
                idx[ni++] = k - 2u;
                idx[ni++] = k - 1u;
                idx[ni++] = k;
            }
        } else {
            u32 flip = (u32)(((flags & 0x80u) ? !((parity_base + 2u) & 1u)
                                              : ((parity_base + 2u) & 1u)) != 0);
            for (u32 k = 2; k < count; k++, flip ^= 1u) {
                idx[ni++] = k - 2u;
                idx[ni++] = flip ? k : (k - 1u);
                idx[ni++] = flip ? (k - 1u) : k;
            }
        }
        return ni;
    }
    if (prim_type == 3u) {
        for (u32 k = 2; k < count; k += 3u) {
            u32 a = k - 2u, b = k - 1u, c = k;
            if (cull) {
                u16 par = (u16)(parity_base + k);
                int negate = (flags & 0x80u) ? !(par & 1u) : (par & 1u);
                if (negate) { u32 tmp = b; b = c; c = tmp; }
            }
            idx[ni++] = a; idx[ni++] = b; idx[ni++] = c;
        }
        return ni;
    }
    if (prim_type == 5u) {
        for (u32 k = 2; k < count; k++) {
            u32 b = k - 1u, c = k;
            if (cull) {
                u16 par = (u16)(parity_base + k);
                int negate = (flags & 0x80u) ? !(par & 1u) : (par & 1u);
                if (negate) { u32 tmp = b; b = c; c = tmp; }
            }
            idx[ni++] = 0u; idx[ni++] = b; idx[ni++] = c;
        }
        return ni;
    }
    for (u32 k = 2; k < count; k++) {
        u32 t[3];
        if (!vp_tri_of(prim_type, k, t)) continue;
        if (cull) {
            u16 par = (u16)(parity_base + k);
            int negate = (flags & 0x80u) ? !(par & 1u) : (par & 1u);
            if (negate) { u32 tmp = t[1]; t[1] = t[2]; t[2] = tmp; }
        }
        idx[ni++] = t[0]; idx[ni++] = t[1]; idx[ni++] = t[2];
    }
    return ni;
}

static inline u32 vp_tri_index_bound(u32 count) {
    return count >= 3u ? (count - 2u) * 3u : 0u;
}

static inline void vp_copy_records(vpx *x, u32 rec0, u32 stride, u32 count, u8 *recs) {
    u32 a0 = rec0 & VP_QW_MASK;
    if (count && a0 + (count - 1u) * stride + 4u <= 1024u) {
        const u8 *src = x->mem + a0 * 16u;
        if (stride == 4u) {
            memcpy(recs, src, (size_t)count * 64u);
            return;
        }
        size_t step = (size_t)stride * 16u;
        for (u32 k = 0; k < count; k++, src += step)
            memcpy(recs + k * 64u, src, 64);
        return;
    }
    for (u32 k = 0; k < count; k++) memcpy(recs + k * 64u, vp_q(x, rec0 + stride * k), 64);
}

static inline u32 vp_signbit_u32(float f) {
    u32 u;
    memcpy(&u, &f, 4);
    return u >> 31;
}

static inline u16 vp_clip_code(const float *c) {
    return (u16)((vp_signbit_u32(c[0] + c[3]) << 10)
               | (vp_signbit_u32(c[1] + c[3]) << 9)
               | (vp_signbit_u32(c[2] + c[3]) << 8)
               | (vp_signbit_u32(c[3] - c[0]) << 7)
               | (vp_signbit_u32(c[3] - c[1]) << 6));
}

#endif
