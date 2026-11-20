/* (longshot) Bit-exact native kernels (hos_math_kernels.h has the rules and where they come from). Ported from Hookshot's
   native engine, Hookshot commit 60a53da7 (NotRexed; the engine from the HeyListen fork of Hookshot, GPL-3.0-or-later):
   native/include/hl/math/Exact.h, native/src/math/Bounds.cpp and BodyBox.cpp, C++20 to C, operation for operation. Each
   line is one guest operation, in the guest's order; the comments name the guest function a sequence is read from. */
#include "hos_math_kernels.h"

#include <math.h>
#include <string.h>

#if defined(__clang__)
#pragma clang fp contract(off)
#endif
#pragma STDC FP_CONTRACT OFF

/* ---- the exactness rules (Exact.h) ---- */

static inline uint32_t hm_b32(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline uint64_t hm_b64(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static inline float hm_f32(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static inline double hm_f64(uint64_t b) { double d; memcpy(&d, &b, 8); return d; }

static inline int hm_zero32(float f) { return (hm_b32(f) & 0x7fffffffu) == 0; }
static inline int hm_zero64(double d) { return (hm_b64(d) & 0x7fffffffffffffffull) == 0; }
/* finite and not subnormal (a zero is ordinary) */
static inline int hm_ordinary32(float f) {
    const uint32_t e = hm_b32(f) & 0x7f800000u;
    return e != 0x7f800000u && (e != 0 || hm_zero32(f));
}
/* finite and above the smallest normal (the translation's "big" test: a result there is the same under FZ or not) */
static inline int hm_big32(float f) { return (hm_b32(f) & 0x7fffffffu) - 0x00800001u < 0x7effffffu; }
static inline int hm_big64(double d) {
    return (hm_b64(d) & 0x7fffffffffffffffull) - 0x0010000000000001ull < 0x7fdfffffffffffffull;
}

/* the calling thread's first reason a guard gave up, and that operation's operands and result */
static _Thread_local int hm_why;
static _Thread_local uint64_t hm_why_values[3];

/* whether every value a kernel used and made is one x86 and the translated Arm code agree on */
typedef struct {
    int ok;
} HmGuard;

static void hm_fail(HmGuard *g, int why, uint64_t a, uint64_t b, uint64_t r) {
    if (!g->ok) return;
    g->ok = 0;
    hm_why = why;
    hm_why_values[0] = a;
    hm_why_values[1] = b;
    hm_why_values[2] = r;
}
static int hm_bad_sum32(float t) {
    return (hm_b32(t) & 0x7f800000u) == 0x7f800000u ? HOS_MATH_WHY_SUM_OVERFLOW : HOS_MATH_WHY_SUM_TINY;
}
static int hm_bad_sum64(double t) {
    return (hm_b64(t) & 0x7ff0000000000000ull) == 0x7ff0000000000000ull ? HOS_MATH_WHY_SUM_OVERFLOW : HOS_MATH_WHY_SUM_TINY;
}

static inline float hm_in32(HmGuard *g, float a) {
    if (!hm_ordinary32(a))
        hm_fail(g, hm_zero32(hm_f32(hm_b32(a) & 0x7f800000u)) ? HOS_MATH_WHY_IN_SUBNORMAL : HOS_MATH_WHY_IN_NAN_INF,
                hm_b32(a), 0, 0);
    return a;
}
static inline double hm_in64(HmGuard *g, double a) {
    const uint64_t e = hm_b64(a) & 0x7ff0000000000000ull;
    if (!(e != 0x7ff0000000000000ull && (e != 0 || hm_zero64(a))))
        hm_fail(g, e ? HOS_MATH_WHY_IN_NAN_INF : HOS_MATH_WHY_IN_SUBNORMAL, hm_b64(a), 0, 0);
    return a;
}
/* FADD / FSUB: an exact zero is fine (an IEEE sum never rounds to zero) */
static inline float hm_add32(HmGuard *g, float a, float b) {
    const float t = a + b;
    if (!(hm_big32(t) || hm_zero32(t))) hm_fail(g, hm_bad_sum32(t), hm_b32(a), hm_b32(b), hm_b32(t));
    return t;
}
static inline float hm_sub32(HmGuard *g, float a, float b) {
    const float t = a - b;
    if (!(hm_big32(t) || hm_zero32(t))) hm_fail(g, hm_bad_sum32(t), hm_b32(a), hm_b32(b), hm_b32(t));
    return t;
}
static inline double hm_add64(HmGuard *g, double a, double b) {
    const double t = a + b;
    if (!(hm_big64(t) || hm_zero64(t))) hm_fail(g, hm_bad_sum64(t), hm_b64(a), hm_b64(b), hm_b64(t));
    return t;
}
static inline double hm_sub64(HmGuard *g, double a, double b) {
    const double t = a - b;
    if (!(hm_big64(t) || hm_zero64(t))) hm_fail(g, hm_bad_sum64(t), hm_b64(a), hm_b64(b), hm_b64(t));
    return t;
}
/* FMUL: a zero only as the product of a zero */
static inline float hm_mul32(HmGuard *g, float a, float b) {
    const float t = a * b;
    if (!(hm_big32(t) || (hm_zero32(t) && (hm_zero32(a) || hm_zero32(b)))))
        hm_fail(g, (hm_b32(t) & 0x7f800000u) == 0x7f800000u ? HOS_MATH_WHY_MUL_OVERFLOW : HOS_MATH_WHY_MUL_UNDERFLOW,
                hm_b32(a), hm_b32(b), hm_b32(t));
    return t;
}
/* FMLA / FMADD: w + a * b rounded once, through binary64: the product is exact there, and the sum's one rounding
   differs from Arm's single rounding only when the binary64 sum was inexact and fell on a binary32 midpoint. A midpoint
   the sum reached exactly (its rounding error, by Knuth's two-sum, is zero) rounds to nearest-even as Arm's does */
static inline float hm_fma32(HmGuard *g, float w, float a, float b) {
    const double p = (double)a * (double)b, s = p + (double)w;
    if ((hm_b64(s) & 0x1fffffffull) == 0x10000000ull) {
        const double back = s - p;
        if ((p - (s - back)) + ((double)w - back) != 0.0) hm_fail(g, HOS_MATH_WHY_FMA_MIDPOINT, hm_b32(a), hm_b32(b), hm_b32(w));
    }
    const float t = (float)s;
    if (!(hm_big32(t) || (hm_zero32(t) && (hm_zero32(a) || hm_zero32(b)) && hm_zero32(w))))
        hm_fail(g, HOS_MATH_WHY_FMA_RANGE, hm_b32(a), hm_b32(b), hm_b32(w));
    return t;
}
/* FDIV: a zero only as the quotient of a zero by a non-zero */
static inline float hm_div32(HmGuard *g, float a, float b) {
    const float t = a / b;
    if (!(hm_big32(t) || (hm_zero32(t) && hm_zero32(a) && !hm_zero32(b))))
        hm_fail(g, HOS_MATH_WHY_DIV_RANGE, hm_b32(a), hm_b32(b), hm_b32(t));
    return t;
}
/* FSQRT (correctly rounded on both): of a zero or a positive normal */
static inline float hm_sqrt32(HmGuard *g, float a) {
    if (!(hm_zero32(a) || (hm_big32(a) && !(hm_b32(a) & 0x80000000u)))) hm_fail(g, HOS_MATH_WHY_SQRT_RANGE, hm_b32(a), 0, 0);
    return __builtin_sqrtf(a);
}
/* FCVT double -> single, to nearest: a zero is fine (Arm with or without FZ gives the same signed zero) */
static inline float hm_narrow(HmGuard *g, double d) {
    const float t = (float)d;
    if (!(hm_big32(t) || hm_zero32(t)))
        hm_fail(g, (hm_b32(t) & 0x7f800000u) == 0x7f800000u ? HOS_MATH_WHY_NARROW_OVERFLOW : HOS_MATH_WHY_NARROW_TINY,
                hm_b64(d), 0, hm_b32(t));
    return t;
}

/* FCVTZS binary32 -> int32 of an ordinary value: toward zero, saturating as Arm does (x86 gives 0x80000000 out of range) */
static inline int32_t hm_cvtzs(float f) {
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f < -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}
/* FABS: the sign bit cleared (exact, any value) */
static inline float hm_fabs(float a) { return hm_f32(hm_b32(a) & 0x7fffffffu); }
static inline float hm_neg(float a) { return hm_f32(hm_b32(a) ^ 0x80000000u); }

/* Arm's FMIN / FMAX of binary32 with FPCR's FZ and DN clear: a signalling NaN operand gives that NaN quieted (the first
   operand's first), else a quiet NaN operand is returned (the first's first); min(+0, -0) = -0 and max(+0, -0) = +0 in
   either order; otherwise the smaller / larger */
static inline float hm_fmin(float a, float b) {
    const uint32_t x = hm_b32(a), y = hm_b32(b);
    const int xn = (x & 0x7fffffffu) > 0x7f800000u, yn = (y & 0x7fffffffu) > 0x7f800000u;
    if (xn || yn) {
        const int xs = xn && !(x & 0x00400000u), ys = yn && !(y & 0x00400000u);
        if (xs || ys) return hm_f32((xs ? x : y) | 0x00400000u);
        return hm_f32((xn ? x : y) | 0x00400000u);
    }
    if (hm_zero32(a) && hm_zero32(b)) return hm_f32(x | y);
    return a < b ? a : b;
}
static inline float hm_fmax(float a, float b) {
    const uint32_t x = hm_b32(a), y = hm_b32(b);
    const int xn = (x & 0x7fffffffu) > 0x7f800000u, yn = (y & 0x7fffffffu) > 0x7f800000u;
    if (xn || yn) {
        const int xs = xn && !(x & 0x00400000u), ys = yn && !(y & 0x00400000u);
        if (xs || ys) return hm_f32((xs ? x : y) | 0x00400000u);
        return hm_f32((xn ? x : y) | 0x00400000u);
    }
    if (hm_zero32(a) && hm_zero32(b)) return hm_f32(x & y);
    return a > b ? a : b;
}

/* Havok's outward rounding of a box corner from binary64 to binary32: 2^28 units in the last place of the double is half a
   float's last place, so moving the double's bit pattern by it before rounding to nearest rounds away from the box's
   inside. As the guest selects the step: for a minimum, down when the value compares greater than zero (an unordered
   compare selects that too), else up; for a maximum, up when it compares greater or equal to zero, else down */
static inline double hm_out_min(double a) { return hm_f64(hm_b64(a) + (!(a <= 0.0) ? 0xfffffffff0000000ull : 0x10000000ull)); }
static inline double hm_out_max(double a) { return hm_f64(hm_b64(a) + (a >= 0.0 ? 0x10000000ull : 0xfffffffff0000000ull)); }

int hos_math_last_why(uint64_t values[3]) {
    const int w = hm_why;
    hm_why = HOS_MATH_WHY_NONE;
    for (int k = 0; k < 3; k++) values[k] = hm_why_values[k];
    return w;
}

/* ---- the box kernels (Bounds.cpp) ---- */

static int hm_inputs(HmGuard *g, const float *v, int n) {
    for (int i = 0; i < n; i++) hm_in32(g, v[i]);
    return g->ok;
}

/* the binary64 corners of a box rounded outward to binary32 (0x81746440, 0x81a040bc share it) */
static void hm_outward(HmGuard *g, const double lo[4], const double hi[4], HosMathBox *out) {
    for (int k = 0; k < 4; k++) {
        out->min[k] = hm_narrow(g, hm_out_min(lo[k]));
        out->max[k] = hm_narrow(g, hm_out_max(hi[k]));
    }
}

/* the binary64 position of a precise transform: high + low per lane, the w lane adding the low z */
static void hm_position(HmGuard *g, const HosMathXf *t, double p[4]) {
    const float lo[4] = {t->lo[0], t->lo[1], t->lo[2], t->lo[2]};
    for (int k = 0; k < 4; k++) p[k] = hm_add64(g, (double)t->hi[k], (double)lo[k]);
}

/* 0x81746440 */
int hos_math_vertex_set_box(const float *vertices, int32_t n, const HosMathXf *t, const float start[4], HosMathBox *out) {
    HmGuard g = {1};
    if (n < 0 || !hm_inputs(&g, &t->row[0][0], 19) || !hm_inputs(&g, start, 4)) return 0;
    float mn[4], mx[4];
    for (int k = 0; k < 4; k++) {
        mn[k] = start[k];
        mx[k] = hm_neg(start[k]);
    }
    for (int32_t i = 0; i < n; i++) {
        const float *p = vertices + 3 * (int64_t)i;
        const float x = hm_in32(&g, p[0]), y = hm_in32(&g, p[1]), z = hm_in32(&g, p[2]);
        for (int k = 0; k < 4; k++) {
            const float a = hm_mul32(&g, t->row[0][k], x);
            const float b = hm_mul32(&g, t->row[1][k], y);
            const float c = hm_mul32(&g, t->row[2][k], z);
            const float v = hm_add32(&g, c, hm_add32(&g, a, b));
            mn[k] = hm_fmin(mn[k], v);
            mx[k] = hm_fmax(mx[k], v);
        }
        if (!g.ok) return 0;
    }
    double p[4], lo[4], hi[4];
    hm_position(&g, t, p);
    for (int k = 0; k < 4; k++) {
        lo[k] = hm_add64(&g, p[k], (double)mn[k]);
        hi[k] = hm_add64(&g, p[k], (double)mx[k]);
    }
    HosMathBox r;
    hm_outward(&g, lo, hi, &r);
    if (!g.ok) return 0;
    *out = r;
    return 1;
}

/* 0x8174bb00 */
int hos_math_segment_box(const float v[6], const HosMathXf *t, float radius, HosMathBox *out) {
    HmGuard g = {1};
    hm_in32(&g, radius);
    if (!hm_inputs(&g, &t->row[0][0], 19) || !hm_inputs(&g, v, 6)) return 0;
    const float lo[4] = {t->lo[0], t->lo[1], t->lo[2], t->lo[2]};
    HosMathBox r;
    for (int k = 0; k < 4; k++) {
        const float a = hm_mul32(&g, t->row[0][k], v[0]);
        const float b = hm_mul32(&g, t->row[1][k], v[1]);
        const float c0 = hm_mul32(&g, t->row[0][k], v[3]);
        const float c1 = hm_mul32(&g, t->row[1][k], v[4]);
        const float e = hm_mul32(&g, t->row[2][k], v[2]);
        const float f = hm_mul32(&g, t->row[2][k], v[5]);
        const float p0 = hm_add32(&g, e, hm_add32(&g, a, b));
        const float q0 = hm_add32(&g, hm_add32(&g, c0, c1), f);
        const float p = hm_add32(&g, t->hi[k], hm_add32(&g, p0, lo[k]));
        const float q = hm_add32(&g, t->hi[k], hm_add32(&g, lo[k], q0));
        r.min[k] = hm_sub32(&g, hm_fmin(p, q), radius);
        r.max[k] = hm_add32(&g, hm_fmax(p, q), radius);
    }
    if (!g.ok) return 0;
    *out = r;
    return 1;
}

/* 0x81a040bc, with 0x8170341c (the composition of the body's frame with A) */
int hos_math_oriented_box_box(const HosMathXf *a, const float q[4][4], float radius, const float gx[2], HosMathBox *out) {
    HmGuard g = {1};
    hm_in32(&g, radius);
    if (!hm_inputs(&g, &a->row[0][0], 19) || !hm_inputs(&g, &q[0][0], 16) || !hm_inputs(&g, gx, 2)) return 0;
    /* 0x8170341c: T = A composed with q (rows of q[3], q[2], q[1], q[0], each (A0 qx + A1 qy) + A2 qz), then the precise
       translation: s = T3 + low, high' = high + s, low' = s - (high' - high) */
    HosMathXf tr;
    float t3[4];
    for (int r = 3; r >= 0; r--) {
        float *d = r == 3 ? t3 : tr.row[r];
        for (int k = 0; k < 4; k++) {
            const float x = hm_mul32(&g, a->row[0][k], q[r][0]);
            const float y = hm_mul32(&g, a->row[1][k], q[r][1]);
            const float z = hm_mul32(&g, a->row[2][k], q[r][2]);
            d[k] = hm_add32(&g, z, hm_add32(&g, x, y));
        }
    }
    const float low[4] = {a->lo[0], a->lo[1], a->lo[2], a->lo[2]};
    float s[4];
    for (int k = 0; k < 4; k++) {
        s[k] = hm_add32(&g, t3[k], low[k]);
        tr.hi[k] = hm_add32(&g, a->hi[k], s[k]);
    }
    for (int k = 0; k < 3; k++) tr.lo[k] = hm_sub32(&g, s[k], hm_sub32(&g, tr.hi[k], a->hi[k]));
    /* 0x81a040bc: half extents e = (q0.w, q1.w, q2.w) + radius; the extents (C + |T0 ex|) + (|T1 ey| + |T2 ez|) with
       C = (g0, g1, g0, g1); the box around the binary64 centre */
    const float ex = hm_add32(&g, q[0][3], radius), ey = hm_add32(&g, q[1][3], radius), ez = hm_add32(&g, q[2][3], radius);
    const float cl[4] = {gx[0], gx[1], gx[0], gx[1]};
    float e[4];
    for (int k = 0; k < 4; k++) {
        const float a1 = hm_fabs(hm_mul32(&g, tr.row[1][k], ey));
        const float a0 = hm_fabs(hm_mul32(&g, tr.row[0][k], ex));
        const float a2 = hm_fabs(hm_mul32(&g, tr.row[2][k], ez));
        e[k] = hm_add32(&g, hm_add32(&g, cl[k], a0), hm_add32(&g, a1, a2));
    }
    double p[4], lo[4], hi[4];
    hm_position(&g, &tr, p);
    for (int k = 0; k < 4; k++) {
        lo[k] = hm_sub64(&g, p[k], (double)e[k]);
        hi[k] = hm_add64(&g, p[k], (double)e[k]);
    }
    HosMathBox r;
    hm_outward(&g, lo, hi, &r);
    if (!g.ok) return 0;
    *out = r;
    return 1;
}

/* 0x80ba6d80 */
int hos_math_affine_box(const float ce[6], const float m[4][4], HosMathBox *out) {
    HmGuard g = {1};
    if (!hm_inputs(&g, ce, 6) || !hm_inputs(&g, &m[0][0], 16)) return 0;
    HosMathBox r;
    for (int k = 0; k < 4; k++) {
        float c = hm_mul32(&g, m[0][k], ce[0]);
        c = hm_fma32(&g, c, m[1][k], ce[1]);
        c = hm_fma32(&g, c, m[2][k], ce[2]);
        c = hm_add32(&g, c, m[3][k]);
        float e = hm_mul32(&g, hm_fabs(m[0][k]), ce[3]);
        e = hm_add32(&g, e, hm_mul32(&g, hm_fabs(m[1][k]), ce[4]));
        e = hm_add32(&g, e, hm_mul32(&g, hm_fabs(m[2][k]), ce[5]));
        r.min[k] = hm_sub32(&g, c, e);
        r.max[k] = hm_add32(&g, c, e);
    }
    if (!g.ok) return 0;
    *out = r;
    return 1;
}

/* 0x800a8400 */
int hos_math_model_sphere(const float (*s)[4], const uint16_t *bone, int n, const float (*palette)[4][4],
                          const uint8_t stale[12], HosMathSphere *out) {
    const float min_gap = hm_f32(0x38d1b717u);   /* (1e-4 as the guest builds it) */
    HmGuard g = {1};
    if (n < 1) return 0;
    HosMathSphere rec = *out;
    for (int i = 0; i < n; i++) {
        const float (*m)[4] = palette[bone[i]];
        if (!hm_inputs(&g, s[i], 4) || !hm_inputs(&g, &m[0][0], 16)) return 0;
        float ci[4];
        for (int k = 0; k < 4; k++) {
            float c = hm_mul32(&g, m[0][k], s[i][0]);
            c = hm_fma32(&g, c, m[1][k], s[i][1]);
            c = hm_fma32(&g, c, m[2][k], s[i][2]);
            ci[k] = hm_add32(&g, c, m[3][k]);
        }
        float len[3];
        for (int j = 0; j < 3; j++) {
            float sq[4];
            for (int k = 0; k < 4; k++) sq[k] = hm_mul32(&g, m[j][k], m[j][k]);
            len[j] = hm_sqrt32(&g, hm_add32(&g, hm_add32(&g, sq[2], sq[0]), hm_add32(&g, sq[3], sq[1])));
        }
        float scale = len[0];
        if (scale < len[1]) scale = len[1];
        if (scale < len[2]) scale = len[2];
        const float ri = hm_mul32(&g, s[i][3], scale);
        if (!g.ok) return 0;
        if (i == 0) {
            for (int k = 0; k < 4; k++) rec.centre[k] = ci[k];
            rec.radius = ri;
            continue;
        }
        const float R = rec.radius;
        float d[4], dd[4];
        for (int k = 0; k < 4; k++) {
            d[k] = hm_sub32(&g, ci[k], rec.centre[k]);
            dd[k] = hm_mul32(&g, d[k], d[k]);
        }
        const float d2 = hm_add32(&g, hm_add32(&g, dd[2], dd[0]), hm_add32(&g, dd[3], dd[1]));
        float gap = hm_sub32(&g, ri, R);
        gap = hm_mul32(&g, gap, gap);
        if (gap < min_gap) gap = min_gap;
        if (!g.ok) return 0;
        if (d2 < gap) {   /* one inside the other: the larger stays */
            if (!(R > ri)) {
                for (int k = 0; k < 4; k++) rec.centre[k] = ci[k];
                rec.radius = ri;
                for (int k = 0; k < 12; k++) rec.tail[k] = stale[k];
            }
            continue;
        }
        const float dist = hm_sqrt32(&g, d2);
        const float q = hm_mul32(&g, d2, hm_div32(&g, 1.0f, dist));
        const float grown = hm_mul32(&g, hm_add32(&g, q, hm_add32(&g, ri, R)), 0.5f);
        const float t = hm_div32(&g, hm_sub32(&g, grown, R), q);
        rec.radius = grown;
        for (int k = 0; k < 4; k++) rec.centre[k] = hm_add32(&g, rec.centre[k], hm_mul32(&g, d[k], t));
        if (!g.ok) return 0;
    }
    *out = rec;
    return 1;
}

/* ---- the per-body box update of the last substep, 0x817d9d80 (BodyBox.cpp; and 0x80168130, 0x8173e2ac it calls).
   Lanes the function computes but never uses are left out (their values reach nothing the game reads) ---- */

#define HM_BYTE 0x3b808081u    /* (about 1/255) */
#define HM_SPEED 0x4722f8e0u
#define HM_ROUND 0x3f7fbe77u   /* (about 0.999: added before the conversions) */
#define HM_CAST 0x3c33abb1u

static inline float hm_high_half(uint16_t h) { return hm_f32((uint32_t)h << 16); }
static inline uint16_t hm_umin_ffff(int32_t v) { return (uint32_t)v < 0xffffu ? (uint16_t)v : 0xffff; }
static inline uint16_t hm_smin_ffff(int32_t v) { return (uint16_t)(v < 0xffff ? v : 0xffff); }
static inline uint16_t hm_sqxtun16(int32_t v) { return (uint16_t)(v < 0 ? 0 : v > 0xffff ? 0xffff : v); }
static void hm_mark(HosMathBodyOut *o, size_t off, size_t n) { memset(o->written + off, 1, n); }

/* 0x80168130: rotation rows from a quaternion (x, y, z, w); only the lanes the caller stores are kept */
static void hm_rows_from_quaternion(HmGuard *g, const float q[4], float r[3][3]) {
    const float t[4] = {hm_add32(g, q[0], q[0]), hm_add32(g, q[1], q[1]), hm_add32(g, q[2], q[2]), hm_add32(g, q[3], q[3])};
    const float xx = hm_mul32(g, t[0], q[0]), yx = hm_mul32(g, t[1], q[0]), zx = hm_mul32(g, t[2], q[0]);
    const float yy = hm_mul32(g, t[1], q[1]), zy = hm_mul32(g, t[2], q[1]);
    const float xw = hm_mul32(g, t[0], q[3]), yw = hm_mul32(g, t[1], q[3]), zw = hm_mul32(g, t[2], q[3]);
    const float zz = hm_mul32(g, q[2], t[2]);
    const float one_zz = hm_sub32(g, 1.0f, zz);
    r[0][0] = hm_sub32(g, one_zz, yy);
    r[0][1] = hm_add32(g, yx, zw);
    r[0][2] = hm_sub32(g, zx, yw);
    r[1][0] = hm_sub32(g, yx, zw);
    r[1][1] = hm_sub32(g, one_zz, xx);
    r[1][2] = hm_add32(g, zy, xw);
    r[2][0] = hm_add32(g, zx, yw);
    r[2][1] = hm_sub32(g, zy, xw);
    r[2][2] = hm_sub32(g, hm_sub32(g, 1.0f, xx), yy);
}

int hos_math_body_box_update(const HosMathBodyIn *in, HosMathBodyOut *out, int *why) {
    HmGuard g = {1};
    out->body = in->body;
    memset(out->written, 0, sizeof out->written);
    out->append1 = out->append2 = 0;
    HosMathBody *b = &out->body;
#define HM_DECLINE(w) do { *why = (w); return 0; } while (0)
#define HM_VALUES() HM_DECLINE(HOS_MATH_BODY_VALUES)

    if (!(b->flags & 0x400)) {   /* not moving: the quantised speeds cleared */
        b->q94 = 0;
        b->q76 = b->q78 = 0;
        hm_mark(out, 94, 2);
        hm_mark(out, 76, 4);
    } else {
        /* the quantised speeds: from the motion's +96 pair and the state's +40 .. +60 */
        const float a = hm_in32(&g, in->m96[0]);
        const float s40 = hm_in32(&g, in->s40[0]), s44 = hm_in32(&g, in->s40[1]), s48 = hm_in32(&g, in->s40[2]);
        const float s52 = hm_in32(&g, in->s40[3]), s56 = hm_in32(&g, in->s40[4]), s60 = hm_in32(&g, in->s40[5]);
        const float q = hm_add32(&g, hm_mul32(&g, s56, s56), hm_mul32(&g, s60, s60));
        const float a0 = hm_mul32(&g, s40, a), a1 = hm_mul32(&g, s44, in->m96[1]), a2 = hm_mul32(&g, s48, a);
        hm_in32(&g, in->m96[1]);
        const float l = hm_add32(&g, hm_add32(&g, hm_mul32(&g, a0, a0), hm_mul32(&g, a1, a1)), hm_mul32(&g, a2, a2));
        const float w = hm_add32(&g, hm_add32(&g, hm_mul32(&g, s52, s52), q), hm_in32(&g, in->g640[0]));
        const float len = hm_sqrt32(&g, l);
        const float wa = hm_sqrt32(&g, w);
        const float mn = hm_fmin(len, hm_in32(&g, in->g96[0]));
        const float aw = hm_mul32(&g, a, wa);
        float sc = hm_mul32(&g, (float)b->b156, hm_f32(HM_BYTE));
        sc = hm_add32(&g, sc, 0.0f);
        sc = hm_mul32(&g, sc, hm_in32(&g, hm_high_half(b->scale154)));
        const float v4 = hm_mul32(&g, mn, sc);
        float s1 = hm_mul32(&g, hm_f32(HM_SPEED), mn);
        float v0 = hm_add32(&g, v4, aw);
        const float m64 = hm_in32(&g, in->m64[0]);
        float s6 = hm_mul32(&g, m64, v4);
        s1 = hm_add32(&g, s1, hm_f32(HM_ROUND));
        v0 = hm_mul32(&g, m64, v0);
        s6 = hm_add32(&g, s6, hm_f32(HM_ROUND));
        v0 = hm_add32(&g, v0, hm_f32(HM_ROUND));
        if (!g.ok) HM_VALUES();
        b->q78 = hm_smin_ffff(hm_cvtzs(s6));
        b->q94 = hm_umin_ffff(hm_cvtzs(s1));
        b->q76 = hm_umin_ffff(hm_cvtzs(v0));
        hm_mark(out, 76, 4);
        hm_mark(out, 94, 2);

        /* the orientation: the motion's quaternion times the conjugate of the body's own, then rows */
        float m[4], c[4];
        for (int k = 0; k < 4; k++) {
            m[k] = hm_in32(&g, in->orient[k]);
            c[k] = hm_in32(&g, b->orient[k]);
        }
        for (int k = 0; k < 3; k++) c[k] = hm_neg(c[k]);
        const float m1[4] = {m[0], m[2], m[3], m[1]}, m2[4] = {m[3], m[1], m[0], m[2]};
        const float c1[4] = {c[0], c[3], c[1], c[2]}, c2[4] = {c[3], c[0], c[2], c[1]};
        float d[4], e[4];
        for (int k = 0; k < 4; k++) {
            const float p5 = hm_mul32(&g, m1[k], c1[k]);
            const float p4 = hm_mul32(&g, m2[k], c2[k]);
            const float p0 = hm_mul32(&g, m1[k], c2[k]);
            const float p1 = hm_mul32(&g, m2[k], c1[k]);
            d[k] = hm_sub32(&g, p4, p5);
            e[k] = hm_add32(&g, p1, p0);
        }
        const float dp[4] = {d[3], d[2], d[1], d[0]};
        float qn[4];
        for (int k = 0; k < 4; k++) qn[k] = hm_sub32(&g, dp[k], e[k]);
        for (int k = 0; k < 3; k++) qn[k] = hm_neg(qn[k]);
        float r[3][3];
        hm_rows_from_quaternion(&g, qn, r);
        /* the centre of mass rotated (the rows' w lanes hold it locally), the precise position from the state's */
        const float cx = hm_in32(&g, b->xf.row[0][3]), cy = hm_in32(&g, b->xf.row[1][3]), cz = hm_in32(&g, b->xf.row[2][3]);
        float cm[3];
        for (int k = 0; k < 3; k++)
            cm[k] = hm_add32(&g, hm_mul32(&g, r[2][k], cz), hm_add32(&g, hm_mul32(&g, r[0][k], cx), hm_mul32(&g, r[1][k], cy)));
        for (int j = 0; j < 3; j++)
            for (int k = 0; k < 3; k++) b->xf.row[j][k] = r[j][k];
        for (int k = 0; k < 3; k++) {
            const double p = hm_sub64(&g, hm_in64(&g, in->com[k]), (double)cm[k]);
            const float hi = hm_narrow(&g, p);
            b->xf.hi[k] = hi;
            b->xf.lo[k] = hm_narrow(&g, hm_sub64(&g, p, (double)hi));
        }
        if (!g.ok) HM_VALUES();
        hm_mark(out, 0, 12);
        hm_mark(out, 16, 12);
        hm_mark(out, 32, 12);
        hm_mark(out, 48, 12);
        hm_mark(out, 64, 12);
    }

    /* the margin pair: max(max(p - m48 g336, m48 g336), r76) with p the position's w lane */
    float f[2];
    const float hw = hm_in32(&g, b->xf.hi[3]);
    for (int k = 0; k < 2; k++) {
        const float t = hm_mul32(&g, hm_in32(&g, in->m48[k]), hm_in32(&g, in->g336[k]));
        f[k] = hm_fmax(hm_fmax(hm_sub32(&g, hw, t), t), hm_in32(&g, in->r76));
    }

    /* the shape's box under the body's transform: min, max */
    HosMathBox box;
    if (!(b->flags140 & 8)) {
        if (in->shape_kind == 1) {   /* 0x8173e2ac: the vertex set's box, then the convex radius */
            if (!hos_math_vertex_set_box(in->vertices, in->vertex_count, &b->xf, in->vertex_start, &box)) HM_VALUES();
            const float rr = hm_mul32(&g, hm_in32(&g, in->convex_radius), hm_in32(&g, hm_high_half(in->radius_scale)));
            for (int k = 0; k < 4; k++) {
                box.max[k] = hm_add32(&g, box.max[k], rr);
                box.min[k] = hm_sub32(&g, box.min[k], rr);
            }
        } else if (in->shape_kind == 2) {   /* 0x81a040bc */
            float frame[4][4];
            memcpy(frame, in->box_frame, sizeof frame);
            const float bias[2] = {in->g80[0], in->g80[1]};
            if (!hos_math_oriented_box_box(&b->xf, (const float (*)[4])frame, in->box_radius, bias, &box)) HM_VALUES();
        } else if (in->shape_kind == 3) {   /* 0x8174bb00 */
            if (!hos_math_segment_box(in->vertices, &b->xf, in->convex_radius, &box)) HM_VALUES();
        } else {
            HM_DECLINE(HOS_MATH_BODY_SHAPE);
        }
    } else {   /* inline: the quantised local box, rotated, around the precise position plus the rotated centre */
        const float s154 = hm_in32(&g, hm_high_half(b->scale154));
        float e[3];
        for (int k = 0; k < 3; k++) e[k] = hm_mul32(&g, hm_mul32(&g, hm_in32(&g, in->g512[k & 1]), s154), (float)b->ext157[k]);
        float row[3][4];
        for (int j = 0; j < 3; j++)
            for (int k = 0; k < 4; k++) row[j][k] = hm_in32(&g, b->xf.row[j][k]);
        const double lo[4] = {(double)hm_in32(&g, b->xf.lo[0]), (double)hm_in32(&g, b->xf.lo[1]), (double)hm_in32(&g, b->xf.lo[2]),
                              (double)b->xf.lo[2]};
        for (int k = 0; k < 4; k++) {
            const float a1 = hm_fabs(hm_mul32(&g, row[1][k], e[1]));
            const float a0 = hm_fabs(hm_mul32(&g, row[0][k], e[0]));
            const float a2 = hm_fabs(hm_mul32(&g, row[2][k], e[2]));
            float ext = hm_add32(&g, a2, hm_add32(&g, a0, a1));
            if ((int32_t)hm_b32(ext) > (int32_t)hm_b32(s154)) ext = s154;
            const float cl = hm_add32(&g, hm_mul32(&g, row[2][k], row[2][3]),
                                      hm_add32(&g, hm_mul32(&g, row[0][k], row[0][3]), hm_mul32(&g, row[1][k], row[1][3])));
            const double p = hm_add64(&g, hm_add64(&g, (double)hm_in32(&g, b->xf.hi[k]), lo[k]), (double)cl);
            box.min[k] = hm_narrow(&g, hm_out_min(hm_add64(&g, p, (double)hm_neg(ext))));
            box.max[k] = hm_narrow(&g, hm_out_max(hm_add64(&g, p, (double)ext)));
        }
    }
    if (!g.ok) HM_VALUES();

    /* grown by the margin, then by the motion */
    const float f4[4] = {f[0], f[1], f[0], f[1]};
    float up[4], dn[4];
    for (int k = 0; k < 4; k++) {
        up[k] = hm_add32(&g, f4[k], box.max[k]);
        dn[k] = hm_sub32(&g, box.min[k], f4[k]);
    }
    float sv[12];
    for (int k = 0; k < 12; k++) sv[k] = hm_in32(&g, in->s40[k]);
    const float lin[3] = {sv[6], sv[7], sv[8]};     /* state +64, +68, +72 */
    const float ang[3] = {sv[10], sv[11], sv[9]};   /* state +80, +84, +76 (the guest's lane order) */
    int still = 1;
    for (int k = 0; k < 3; k++) still = still && lin[k] == 0.0f && ang[k] == 0.0f;
    float v8 = 0.0f;
    const float m64 = hm_in32(&g, in->m64[0]);
    if (!still) {
        const float lin2 = hm_add32(&g, hm_mul32(&g, lin[2], lin[2]),
                                    hm_add32(&g, hm_mul32(&g, lin[0], lin[0]), hm_mul32(&g, lin[1], lin[1])));
        const float ang2 = hm_add32(&g, hm_mul32(&g, ang[2], ang[2]),
                                    hm_add32(&g, hm_mul32(&g, ang[0], ang[0]), hm_mul32(&g, ang[1], ang[1])));
        const float la = hm_sqrt32(&g, ang2);
        const float m120[2] = {hm_in32(&g, in->m120[0]), hm_in32(&g, in->m120[1])};
        float add2[2];
        if (lin2 > 0.0f) {   /* the motion's box, bounded by the box around the centre of mass it can reach */
            const float ll = hm_sqrt32(&g, lin2);
            float sc = hm_mul32(&g, (float)b->b156, hm_f32(HM_BYTE));
            sc = hm_add32(&g, sc, 0.0f);
            sc = hm_mul32(&g, sc, hm_in32(&g, hm_high_half(b->scale154)));
            const double reach = (double)hm_add32(&g, f[0], hm_high_half(b->scale154));
            float pad[2];
            for (int k = 0; k < 2; k++) pad[k] = hm_mul32(&g, hm_fmin(hm_mul32(&g, m120[k], ll), hm_in32(&g, in->g96[k])), sc);
            const double com[4] = {hm_in64(&g, in->com[0]), hm_in64(&g, in->com[1]), hm_in64(&g, in->com[2]), 0.0};
            for (int k = 0; k < 4; k++) {
                const float lo = hm_narrow(&g, hm_out_min(hm_sub64(&g, com[k], reach)));
                const float hi = hm_narrow(&g, hm_out_max(k < 3 ? hm_add64(&g, com[k], reach) : hm_add64(&g, reach, 0.0)));
                up[k] = hm_fmin(hm_add32(&g, up[k], pad[k & 1]), hi);
                dn[k] = hm_fmax(hm_sub32(&g, dn[k], pad[k & 1]), lo);
            }
            add2[0] = pad[0];
            add2[1] = pad[1];
        } else {
            add2[0] = hm_in32(&g, in->g80[0]);
            add2[1] = hm_in32(&g, in->g80[1]);
        }
        v8 = hm_mul32(&g, m120[0], la);
        for (int k = 0; k < 2; k++) f[k] = hm_add32(&g, f[k], add2[k]);
        const float v6[4] = {hm_mul32(&g, m120[0], ang[0]), hm_mul32(&g, m120[1], ang[1]), hm_mul32(&g, m120[0], ang[2]),
                             hm_mul32(&g, m120[1], ang[1])};
        if ((in->r32 & 0x380) == 0x80) {
            const float t = hm_add32(&g, hm_mul32(&g, v6[2], v6[2]), hm_add32(&g, hm_mul32(&g, v6[0], v6[0]), hm_mul32(&g, v6[1], v6[1])));
            const float s = hm_sqrt32(&g, t);
            for (int k = 0; k < 4; k++) {
                const float gk = hm_in32(&g, in->g336[k & 1]);
                const float v1 = hm_mul32(&g, gk, v6[k]);
                const float a0 = hm_mul32(&g, gk, s);
                const float lo = hm_sub32(&g, v1, a0), hi = hm_add32(&g, v1, a0);
                up[k] = hm_add32(&g, up[k], hi);
                dn[k] = hm_add32(&g, dn[k], lo);
            }
        } else if ((in->r32 & 0x20000) && lin2 > hm_mul32(&g, hm_f32(HM_CAST), hm_mul32(&g, hm_in32(&g, in->m104[0]), in->m104[0]))) {
            HM_DECLINE(HOS_MATH_BODY_CAST);
        } else {
            for (int k = 0; k < 4; k++) {
                const float hi = hm_add32(&g, v6[k], up[k]);
                const float lo = hm_add32(&g, dn[k], v6[k]);
                up[k] = hm_fmax(up[k], hi);
                dn[k] = hm_fmin(dn[k], lo);
            }
        }
    }
    const float z0 = hm_mul32(&g, hm_add32(&g, v8, f[0]), m64);
    const float z1 = hm_mul32(&g, f[0], m64);
    if (!g.ok) HM_VALUES();
    b->q148 = hm_sqxtun16(hm_cvtzs(z0));
    b->q150 = hm_sqxtun16(hm_cvtzs(z1));
    hm_mark(out, 148, 4);

    float om[3], oM[3];
    for (int k = 0; k < 3; k++) oM[k] = hm_in32(&g, b->box_hi[k]);
    om[0] = hm_in32(&g, b->box_lo[0]);
    om[1] = hm_in32(&g, b->box_lo[1]);
    om[2] = hm_in32(&g, b->box_hi[3]);
    float pm[3], pM[3];
    for (int k = 0; k < 3; k++) {
        pm[k] = hm_in32(&g, in->prev[k]);
        pM[k] = hm_in32(&g, in->prev[4 + k]);
    }
    if (!g.ok) HM_VALUES();

    const float m80 = hm_in32(&g, in->m80);
    if (!still && m80 > 0.0f) {   /* slow enough: kept inside the stored box, or grown by +80 */
        const float t[3] = {hm_mul32(&g, hm_in32(&g, in->m104[0]), m80), hm_mul32(&g, hm_in32(&g, in->m104[1]), m80),
                            hm_mul32(&g, in->m104[0], m80)};
        const float sp[3] = {hm_fabs(sv[4]), hm_fabs(sv[5]), hm_fabs(sv[3])};   /* state +56, +60, +52 */
        if (!g.ok) HM_VALUES();
        int slow = 1;
        for (int k = 0; k < 3; k++) slow = slow && t[k] > sp[k] && t[k] > hm_fabs(ang[k]);
        if (slow) {
            int inside = 1, inside_prev = 1;
            for (int k = 0; k < 3; k++) inside = inside && oM[k] >= up[k] && dn[k] >= om[k];
            for (int k = 0; k < 3; k++) inside_prev = inside_prev && pM[k] >= up[k] && dn[k] >= pm[k];
            if (inside && inside_prev) {
                *why = HOS_MATH_BODY_NONE;
                return 1;
            }
            for (int k = 0; k < 4; k++) {
                up[k] = hm_add32(&g, up[k], m80);
                dn[k] = hm_sub32(&g, dn[k], m80);
            }
            if (!g.ok) HM_VALUES();
        }
    }

    if (!in->has_ctx) HM_DECLINE(HOS_MATH_BODY_NO_CTX);
    uint32_t h1 = in->header1;
    int held = 1;
    for (int k = 0; k < 3; k++) held = held && oM[k] >= box.max[k] && box.min[k] >= om[k];
    if (!held) {
        if ((h1 & 0xffff) >= 4048) HM_DECLINE(HOS_MATH_BODY_BLOCK_FULL);
        out->append1 = 1;
        out->add1.at = 32 + (h1 & 0xffff);
        h1 = h1 + 0x10000 + 16;
        out->add1.header = h1;
        const uint64_t tag = 0x0000000403000010ull;
        memcpy(out->add1.rec, &tag, 8);
        memcpy(out->add1.rec + 8, &b->id, 4);
        out->add1.len = 12;
    }
    int overlaps = 1;
    for (int k = 0; k < 3; k++) overlaps = overlaps && pM[k] >= dn[k] && up[k] >= pm[k];
    if (!overlaps && in->has_stream2) {
        const uint32_t h2 = in->same_block && out->append1 ? h1 : in->header2;
        if ((h2 & 0xffff) >= 4048) HM_DECLINE(HOS_MATH_BODY_BLOCK_FULL);
        out->append2 = 1;
        out->add2.at = 32 + (h2 & 0xffff);
        out->add2.header = h2 + 0x10000 + 16;
        const uint64_t tag = 0x0000000d04000010ull;
        memcpy(out->add2.rec, &tag, 8);
        memcpy(out->add2.rec + 8, &b->at176, 8);
        out->add2.len = 16;
    }
    up[3] = dn[2];
    if (still) {
        int same = 1;
        for (int k = 0; k < 3; k++) same = same && oM[k] == up[k] && (k < 2 ? b->box_lo[k] : b->box_hi[3]) == dn[k];
        if (same) {
            *why = HOS_MATH_BODY_NONE;
            return 1;
        }
    }
    b->flags |= 0x10;
    hm_mark(out, 92, 2);
    for (int k = 0; k < 4; k++) b->box_hi[k] = up[k];
    b->box_lo[0] = dn[0];
    b->box_lo[1] = dn[1];
    hm_mark(out, 96, 24);
    *why = HOS_MATH_BODY_NONE;
    return 1;
#undef HM_VALUES
#undef HM_DECLINE
}

_Static_assert(sizeof(HosMathXf) == 76, "the precise transform");
_Static_assert(sizeof(HosMathBox) == 32, "a box");
_Static_assert(sizeof(HosMathSphere) == 32, "a sphere record");
_Static_assert(sizeof(HosMathBody) == 192, "the body");
_Static_assert(__builtin_offsetof(HosMathXf, hi) == 48 && __builtin_offsetof(HosMathXf, lo) == 64, "the transform's parts");
_Static_assert(__builtin_offsetof(HosMathBody, q76) == 76 && __builtin_offsetof(HosMathBody, id) == 88 &&
                   __builtin_offsetof(HosMathBody, flags) == 92 && __builtin_offsetof(HosMathBody, q94) == 94 &&
                   __builtin_offsetof(HosMathBody, box_hi) == 96 && __builtin_offsetof(HosMathBody, box_lo) == 112 &&
                   __builtin_offsetof(HosMathBody, shape) == 120 && __builtin_offsetof(HosMathBody, flags140) == 140 &&
                   __builtin_offsetof(HosMathBody, q148) == 148 && __builtin_offsetof(HosMathBody, scale154) == 154 &&
                   __builtin_offsetof(HosMathBody, b156) == 156 && __builtin_offsetof(HosMathBody, ext157) == 157 &&
                   __builtin_offsetof(HosMathBody, orient) == 160 && __builtin_offsetof(HosMathBody, at176) == 176,
               "the body's fields");

/* ---- the relative placement of two precise transforms, 0x817036a0 (relxf) ----
   Ported from HeyListen's engine/native/src/math/Support.cpp, relative_transform (commit 7412a10f, by Sacrappy; the same
   code in Hookshot since 732c2bd1, merged by NotRexed), and Exact.h's binary64 multiply, C++20 to C operation for
   operation. GPL-3.0-or-later. The guest (111 instructions; x1 = a, x2 = b, x0 = the result) stores the zero word first,
   then reads everything, then stores the rest: host/hos_math.c declines a zero word that lands on an input. */

/* FMUL (binary64): a zero only as the product of a zero */
static inline double hm_mul64(HmGuard *g, double a, double b) {
    const double t = a * b;
    if (!(hm_big64(t) || (hm_zero64(t) && (hm_zero64(a) || hm_zero64(b)))))
        hm_fail(g, (hm_b64(t) & 0x7ff0000000000000ull) == 0x7ff0000000000000ull ? HOS_MATH_WHY_MUL_OVERFLOW
                                                                                 : HOS_MATH_WHY_MUL_UNDERFLOW,
                hm_b64(a), hm_b64(b), hm_b64(t));
    return t;
}

int hos_math_relative_transform(const HosMathXf *a, const HosMathXf *b, HosMathRelXf *out) {
    HmGuard g = {1};
    /* (the inputs something reads: a's and b's rotation, a's row 2 w lane, both translations' x, y, z) */
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) {
            hm_in32(&g, a->row[r][c]);
            hm_in32(&g, b->row[r][c]);
        }
    hm_in32(&g, a->row[2][3]);
    for (int k = 0; k < 3; k++) {
        hm_in32(&g, a->hi[k]);
        hm_in32(&g, a->lo[k]);
        hm_in32(&g, b->hi[k]);
        hm_in32(&g, b->lo[k]);
    }
    if (!g.ok) return 0;
    /* the translation difference, in binary64: (b high + b low) - (a high + a low) */
    double dv[3];
    for (int k = 0; k < 3; k++) {
        const double pb = hm_add64(&g, (double)b->hi[k], (double)b->lo[k]);
        const double pa = hm_add64(&g, (double)a->hi[k], (double)a->lo[k]);
        dv[k] = hm_sub64(&g, pb, pa);
    }
    /* rotated by a's rows, each as z + (x + y), split into a float and what the float left */
    float hi[3], lo[3];
    for (int k = 0; k < 3; k++) {
        const double x = hm_mul64(&g, dv[0], (double)a->row[k][0]);
        const double y = hm_mul64(&g, dv[1], (double)a->row[k][1]);
        const double z = hm_mul64(&g, dv[2], (double)a->row[k][2]);
        const double t = hm_add64(&g, z, hm_add64(&g, x, y));
        hi[k] = hm_narrow(&g, t);
        lo[k] = hm_narrow(&g, hm_sub64(&g, t, (double)hi[k]));
    }
    /* a's columns (the guest builds them by lane shuffles: the fourth lanes are the second and last of a's third row) */
    const float col[3][4] = {
        {a->row[0][0], a->row[1][0], a->row[2][0], a->row[2][1]},
        {a->row[0][1], a->row[1][1], a->row[2][1], a->row[2][3]},
        {a->row[0][2], a->row[1][2], a->row[2][2], a->row[2][3]},
    };
    HosMathRelXf r;
    for (int row = 0; row < 3; row++)
        for (int k = 0; k < 4; k++) {
            const float p0 = hm_mul32(&g, col[0][k], b->row[row][0]);
            const float p1 = hm_mul32(&g, col[1][k], b->row[row][1]);
            const float p2 = hm_mul32(&g, col[2][k], b->row[row][2]);
            r.row[row][k] = hm_add32(&g, p2, hm_add32(&g, p0, p1));
        }
    r.hi[0] = hi[0];
    r.hi[1] = hi[1];
    r.hi[2] = r.hi[3] = hi[2];
    for (int k = 0; k < 3; k++) r.lo[k] = lo[k];
    r.zero = 0;
    if (!g.ok) return 0;
    *out = r;
    return 1;
}

_Static_assert(sizeof(HosMathRelXf) == 80 && __builtin_offsetof(HosMathRelXf, hi) == 48 &&
                   __builtin_offsetof(HosMathRelXf, lo) == 64 && __builtin_offsetof(HosMathRelXf, zero) == 76,
               "the relative placement");
/* ---- the support point (0x817472e0): HeyListen's native/src/math/Support.cpp (Sacrappy, 7412a10f with 1bc4239a and
   4bb9c91d; in Hookshot since 732c2bd1, NotRexed), C++20 to C, operation for operation in the guest's order ---- */

/* (x dx + y dy) + z dz, each product rounded: the guest's lane arithmetic (the sum of the first two, then the third) */
static inline float hm_support_dot(HmGuard *g, const uint8_t *v, int64_t i, const float d[3]) {
    float p[3];
    memcpy(p, v + i * 12, 12);
    const float x = hm_in32(g, p[0]), y = hm_in32(g, p[1]), z = hm_in32(g, p[2]);
    const float a = hm_mul32(g, x, d[0]), b = hm_mul32(g, y, d[1]), c = hm_mul32(g, z, d[2]);
    return hm_add32(g, hm_add32(g, a, b), c);
}

/* 0x817472e0. Only the comparisons of the dot products decide the answer (and a signed zero compares as zero), so Arm's
   FMAX / FMAXP / FCMGE / FCMGT on ordinary values are C's > and >= here; the bytes written are the chosen vertex's own. */
int hos_math_support_point(const uint8_t *vertices, int32_t n, const float dir[4], const HosMathSupportTables *t,
                           uint8_t out[16]) {
    if (!vertices || n < 1) return 0;
    HmGuard g = {1};
    const float d[3] = {hm_in32(&g, dir[0]), hm_in32(&g, dir[1]), hm_in32(&g, dir[2])};
    float best[4];
    uint32_t idx[4], chosen;
    int32_t start;
    const uint8_t jump = t->jump[n & 3];
    /* The guest enters by a jump on n & 3: one vertex, two, three (when n is exactly 3; another n of 3 mod 4 takes the
       four-vertex start), or the first four. The cases start the lane maxima; the rounds then take four vertices each from
       `start`, which is congruent to n mod 4, so the rounds end exactly at n and read nothing past it. */
    if (jump == 88 || (jump == 40 && n != 3)) {   /* the first four vertices, then the rounds from the fifth (a count of 0
                                                     mod 4) or the fourth (3 mod 4: the guest's second entry, which sets 3) */
        for (int k = 0; k < 4; k++) {
            best[k] = hm_support_dot(&g, vertices, k, d);
            idx[k] = t->index[k];
        }
        start = jump == 88 ? 4 : 3;
    } else if (jump == 0) {   /* the first vertex in all lanes, the rounds from the second */
        const float d0 = hm_support_dot(&g, vertices, 0, d);
        for (int k = 0; k < 4; k++) {
            best[k] = d0;
            idx[k] = 0;
        }
        start = 1;
    } else if (jump == 14) {   /* two vertices, the other two lanes padded, the rounds from the third */
        best[0] = hm_support_dot(&g, vertices, 0, d);
        best[1] = hm_support_dot(&g, vertices, 1, d);
        /* (the module's padding is minus infinity in the game: an infinity compares the same on x86 and Arm, so only a NaN
           or a subnormal padding is given up on) */
        if (isnan(t->pad) || (!hm_zero32(t->pad) && (hm_b32(t->pad) & 0x7f800000u) == 0)) return 0;
        best[2] = best[3] = t->pad;
        for (int k = 0; k < 4; k++) idx[k] = t->index[k];
        start = 2;
    } else if (jump == 40) {   /* exactly three: the lanes at the maximum are told by a mask, the table gives the index */
        const float d0 = hm_support_dot(&g, vertices, 0, d), d1 = hm_support_dot(&g, vertices, 1, d),
                    d2 = hm_support_dot(&g, vertices, 2, d);
        if (!g.ok) return 0;
        const float m01 = d0 > d1 ? d0 : d1;
        const float m = d2 > m01 ? d2 : m01;
        const int mask = (d0 >= m ? 1 : 0) + (d1 >= m ? 2 : 0);
        chosen = (uint32_t)(int32_t)t->select[mask | (d2 >= m ? 4 : 0)];
        goto done;
    } else {
        return 0;
    }
    if (start < n) {
        uint32_t lane[4];
        for (int k = 0; k < 4; k++) lane[k] = (uint32_t)start + t->index[k];
        int64_t s = start;
        do {
            for (int k = 0; k < 4; k++) {
                const float dk = hm_support_dot(&g, vertices, s + k, d);
                if (dk > best[k]) {
                    best[k] = dk;
                    idx[k] = lane[k];
                }
            }
            for (int k = 0; k < 4; k++) lane[k] += t->step[k];
            s += 4;
        } while (s < n);   /* (the guest counts from `start` by four against n) */
    }
    {
        /* the lanes' pairs, then the better pair (the first of a tie each time) */
        const uint32_t s01 = best[0] >= best[1] ? idx[0] : idx[1];
        const uint32_t s23 = best[2] >= best[3] ? idx[2] : idx[3];
        const float m01 = best[0] > best[1] ? best[0] : best[1];
        const float m23 = best[2] > best[3] ? best[2] : best[3];
        chosen = m01 >= m23 ? s01 : s23;
    }
done:
    if (!g.ok) return 0;
    memcpy(out, vertices + (int64_t)(int32_t)chosen * 12, 12);
    const uint32_t id = chosen | 0x3f000000u;
    memcpy(out + 12, &id, 4);
    return 1;
}

_Static_assert(sizeof(HosMathSupportTables) == 48, "the support point's tables");
