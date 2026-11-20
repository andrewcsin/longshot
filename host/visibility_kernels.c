/* (longshot) Native versions of the game's visibility routines, bit for bit: see visibility_kernels.h. The game's
   instruction order is kept (nothing fused: -ffp-contract=off in the build, and the pragmas below for any other). */
#include "visibility_kernels.h"
#include <float.h>
#include <string.h>
#if (defined(__SSE2__) || defined(_M_X64)) && !defined(VIS_NO_SSE2)   /* (VIS_NO_SSE2: the plain C one, for tests) */
#include <emmintrin.h>
#define VIS_SSE2 1
#endif

#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif
#ifdef __FAST_MATH__
#error "visibility_kernels.c needs IEEE float: no -ffast-math"
#endif

static inline uint32_t ld32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
static inline float f32(uint32_t b) {
    float f;
    memcpy(&f, &b, 4);
    return f;
}
static inline uint32_t b32(float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
}
/* the class (visibility_kernels.h): a multiplied lane or the distance; a sum; a compared lane */
#define IN_LO 0x20800000u   /* 2^-62 */
#define IN_HI 0x5e800000u   /* 2^62 */
static inline int in_ok(uint32_t b) {
    const uint32_t a = b & 0x7fffffffu;
    return a == 0 || a - IN_LO < IN_HI - IN_LO;
}
static inline int sum_ok(uint32_t b) {
    const uint32_t a = b & 0x7fffffffu;
    return a == 0 || a >= 0x00800000u;
}
static inline int cmp_ok(uint32_t b) {
    const uint32_t a = b & 0x7fffffffu;
    return a == 0 || (a >= 0x00800000u && a <= 0x7f800000u);
}
/* NZCV of Arm's CMP w, #1 and of FCMP s, #0.0 (s not NaN) */
static inline uint32_t nzcv_cmp1(uint32_t w) {
    const uint32_t res = w - 1;
    return (res >> 31) << 3 | (uint32_t)(res == 0) << 2 | (uint32_t)(w >= 1) << 1 | ((w ^ 1) & (w ^ res)) >> 31;
}
static inline uint32_t nzcv_fcmp0(float s) { return s < 0.0f ? 8u : s == 0.0f ? 6u : 2u; }

/* one of the two box steps: LDR q0, a; LDR q1, b; FCMGT v0.4s; ADDV s0; FMOV w8, s0. 0 when a lane is out of class */
static int box_step(const uint8_t *a, const uint8_t *b, VisBoxRegs *o) {
    uint32_t sum = 0;
    for (int k = 0; k < 4; k++) {
        const uint32_t ua = ld32(a + 4 * k), ub = ld32(b + 4 * k);
        if (!cmp_ok(ua) || !cmp_ok(ub)) return 0;
        if (f32(ua) > f32(ub)) sum += 0xffffffffu;
    }
    o->x8 = sum;
    o->q[0][0] = sum, o->q[0][1] = 0;   /* (ADDV writes the whole register: the sum, the rest zero) */
    memcpy(o->q[1], b, 16);
    return 1;
}

typedef int (*BoxStep)(const uint8_t *a, const uint8_t *b, VisBoxRegs *o);
/* the part both versions share: the box test, the count; *go = 1 when the planes are to be tested */
static inline int head(const uint8_t *obj, uint64_t obj_n, const uint8_t *box, VisBoxRegs *o, uint32_t *n, int *go, BoxStep step) {
    *go = 0;
    if (obj_n < 0xe8) return 0;
    if (ld32(obj + 0xe4)) {
        if (!step(obj, box + 16, o)) return 0;
        if (o->x8) return o->x0 = 0, 1;
        if (!step(box, obj + 16, o)) return 0;
        if (o->x8) return o->x0 = 0, 1;
    }
    *n = ld32(obj + 0xe0);
    o->x8 = *n;
    o->nzcv = nzcv_cmp1(*n);
    if ((int32_t)*n < 1) return o->x0 = 1, 1;
    memcpy(o->q[0], box, 16), memcpy(o->q[1], box + 16, 16);
    *go = 1;
    return 1;
}

int vis_box_80029240_scalar(const uint8_t *obj, uint64_t obj_n, const uint8_t *box, VisBoxRegs *r) {
#if FLT_EVAL_METHOD != 0
    (void)obj, (void)obj_n, (void)box, (void)r;
    return 0;
#else
    VisBoxRegs o = *r;
    uint32_t n;
    int go;
    if (!head(obj, obj_n, box, &o, &n, &go, box_step)) return 0;
    if (go) {
        float mn[4], mx[4];
        uint32_t mnb[4], mxb[4];
        memcpy(mnb, box, 16), memcpy(mxb, box + 16, 16);
        for (int k = 0; k < 4; k++) mn[k] = f32(mnb[k]), mx[k] = f32(mxb[k]);
        uint64_t x8 = (uint64_t)n - 1, x9 = r->x0 + 0x30, i = 0;
        uint32_t t_b = 0, d_b = 0;
        for (;; i++) {
            if (0x34 + 32 * i > obj_n) return 0;
            const uint8_t *pl = obj + 0x20 + 32 * i;
            const uint64_t carry = x8 >= 1;
            x8 -= 1;
            float pr[4];
            for (int k = 0; k < 4; k++) {
                const uint32_t pb = ld32(pl + 4 * k);
                const float p = f32(pb);
                const int ge = p >= 0.0f;   /* (FCMGE #0.0: -0 counts as >= 0) */
                if (!in_ok(pb) || !in_ok(ge ? mnb[k] : mxb[k])) return 0;
                pr[k] = p * (ge ? mn[k] : mx[k]);
            }
            d_b = ld32(pl + 0x10);
            const float a = pr[2] + pr[0], b = pr[3] + pr[1];   /* (EXT #8 then FADD .2s: lanes 2+0 and 3+1) */
            const float s = a + b;                              /* (FADDP) */
            const float t = s + f32(d_b);                       /* (FADD s2, s2, s3) */
            if (!in_ok(d_b) || !sum_ok(b32(a)) || !sum_ok(b32(b)) || !sum_ok(b32(s)) || !sum_ok(b32(t))) return 0;
            x9 += 32;
            o.x10 = carry;
            t_b = b32(t);
            o.nzcv = nzcv_fcmp0(t);
            o.x0 = t <= 0.0f;
            if (t > 0.0f || !carry) break;
        }
        o.x8 = x8, o.x9 = x9;
        o.q[2][0] = t_b, o.q[2][1] = 0;   /* (FADD s: the sum, the rest zero) */
        o.q[3][0] = d_b, o.q[3][1] = 0;   /* (LDR s3: the distance, the rest zero) */
    }
    *r = o;
    return 1;
#endif
}

#ifdef VIS_SSE2
#define ABS_I(v) _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff))
/* lanes in the class: a multiplied value or the distance (zero or [2^-62, 2^62)); a sum (zero or not tiny); a compared
   value (no NaN, no subnormal) */
static inline __m128i in_ok_v(__m128 v) {
    const __m128i a = ABS_I(v);
    return _mm_or_si128(_mm_cmpeq_epi32(a, _mm_setzero_si128()),
                        _mm_and_si128(_mm_cmpgt_epi32(a, _mm_set1_epi32((int)(IN_LO - 1))), _mm_cmplt_epi32(a, _mm_set1_epi32((int)IN_HI))));
}
static inline __m128i sum_ok_v(__m128 v) {
    const __m128i a = ABS_I(v);
    return _mm_or_si128(_mm_cmpeq_epi32(a, _mm_setzero_si128()), _mm_cmpgt_epi32(a, _mm_set1_epi32(0x007fffff)));
}
static inline __m128i cmp_ok_v(__m128 v) {
    const __m128i a = ABS_I(v);
    return _mm_or_si128(_mm_cmpeq_epi32(a, _mm_setzero_si128()),
                        _mm_and_si128(_mm_cmpgt_epi32(a, _mm_set1_epi32(0x007fffff)), _mm_cmplt_epi32(a, _mm_set1_epi32(0x7f800001))));
}
static int box_step_v(const uint8_t *a, const uint8_t *b, VisBoxRegs *o) {
    const __m128 va = _mm_loadu_ps((const float *)a), vb = _mm_loadu_ps((const float *)b);
    if (_mm_movemask_ps(_mm_castsi128_ps(_mm_and_si128(cmp_ok_v(va), cmp_ok_v(vb)))) != 0xf) return 0;
    const uint32_t sum = 0u - (uint32_t)__builtin_popcount((unsigned)_mm_movemask_ps(_mm_cmpgt_ps(va, vb)));   /* (FCMGT, ADDV) */
    o->x8 = sum;
    o->q[0][0] = sum, o->q[0][1] = 0;
    memcpy(o->q[1], b, 16);
    return 1;
}

/* four planes at once, one a lane (plane j of the group in lane j): the same operations on the same operands as the
   game's for each plane, so each lane's bits are that plane's. Planes past the count (or past 6) are zero lanes and
   not looked at. Out: T (the sums plus distance), D (the distances), bad (a bit a plane out of class), gt (t > 0) */
static inline void plane_group(const uint8_t *obj, uint32_t first, uint32_t n, __m128 mn, __m128 mx, __m128 *T, __m128 *D,
                               int *bad, int *gt) {
    __m128 r[4], d[4];
    for (uint32_t k = 0; k < 4; k++) {
        const uint32_t i = first + k;
        if (i < n) {
            r[k] = _mm_loadu_ps((const float *)(obj + 0x20 + 32 * i));
            d[k] = _mm_load_ss((const float *)(obj + 0x30 + 32 * i));
        } else {
            r[k] = _mm_setzero_ps(), d[k] = _mm_setzero_ps();
        }
    }
    __m128 X = r[0], Y = r[1], Z = r[2], W = r[3];
    _MM_TRANSPOSE4_PS(X, Y, Z, W);
    const __m128 dd = _mm_movelh_ps(_mm_unpacklo_ps(d[0], d[1]), _mm_unpacklo_ps(d[2], d[3]));
    const __m128 zero = _mm_setzero_ps();
#define SEL(P, L) _mm_or_ps(_mm_and_ps(_mm_cmpge_ps(P, zero), _mm_shuffle_ps(mn, mn, L)), \
                            _mm_andnot_ps(_mm_cmpge_ps(P, zero), _mm_shuffle_ps(mx, mx, L)))   /* (FCMGE #0.0, BSL) */
    const __m128 sx = SEL(X, 0x00), sy = SEL(Y, 0x55), sz = SEL(Z, 0xaa), sw = SEL(W, 0xff);
#undef SEL
    const __m128 px = _mm_mul_ps(X, sx), py = _mm_mul_ps(Y, sy), pz = _mm_mul_ps(Z, sz), pw = _mm_mul_ps(W, sw);   /* (FMUL) */
    const __m128 a = _mm_add_ps(pz, px), b = _mm_add_ps(pw, py);   /* (EXT #8, FADD .2s: lanes 2+0, 3+1) */
    const __m128 s = _mm_add_ps(a, b);                             /* (FADDP) */
    const __m128 t = _mm_add_ps(s, dd);                            /* (FADD) */
    __m128i ok = _mm_and_si128(_mm_and_si128(in_ok_v(X), in_ok_v(Y)), _mm_and_si128(in_ok_v(Z), in_ok_v(W)));
    ok = _mm_and_si128(ok, _mm_and_si128(_mm_and_si128(in_ok_v(sx), in_ok_v(sy)), _mm_and_si128(in_ok_v(sz), in_ok_v(sw))));
    ok = _mm_and_si128(ok, _mm_and_si128(in_ok_v(dd), _mm_and_si128(_mm_and_si128(sum_ok_v(a), sum_ok_v(b)),
                                                                   _mm_and_si128(sum_ok_v(s), sum_ok_v(t)))));
    *T = t, *D = dd;
    *bad = ~_mm_movemask_ps(_mm_castsi128_ps(ok)) & 0xf;
    *gt = _mm_movemask_ps(_mm_cmpgt_ps(t, zero));
}

int vis_box_80029240(const uint8_t *obj, uint64_t obj_n, const uint8_t *box, VisBoxRegs *r) {
    VisBoxRegs o = *r;
    uint32_t n;
    int go;
    if (!head(obj, obj_n, box, &o, &n, &go, box_step_v)) return 0;
    if (go && n > 6) return vis_box_80029240_scalar(obj, obj_n, box, r);   /* (planes past the volume's six: one at a time) */
    if (go) {
        const __m128 mn = _mm_loadu_ps((const float *)box), mx = _mm_loadu_ps((const float *)(box + 16));
        __m128 T[2], D[2];
        int bad[2], gt[2];
        plane_group(obj, 0, n, mn, mx, &T[0], &D[0], &bad[0], &gt[0]);
        if (n > 4) plane_group(obj, 4, n, mn, mx, &T[1], &D[1], &bad[1], &gt[1]);
        else bad[1] = gt[1] = 0, T[1] = D[1] = _mm_setzero_ps();
        const unsigned gts = (unsigned)(gt[0] | gt[1] << 4) & ((1u << n) - 1), bads = (unsigned)(bad[0] | bad[1] << 4);
        const uint32_t e = gts ? (uint32_t)__builtin_ctz(gts) : n - 1;   /* (the plane the game stops at) */
        if (bads & ((2u << e) - 1)) return 0;   /* (a plane the game tests is out of class) */
        float ts[8], ds[8];
        _mm_storeu_ps(ts, T[0]), _mm_storeu_ps(ts + 4, T[1]), _mm_storeu_ps(ds, D[0]), _mm_storeu_ps(ds + 4, D[1]);
        const float t = ts[e];
        o.x8 = (uint64_t)n - 2 - e;
        o.x9 = r->x0 + 0x30 + 32 * (uint64_t)(e + 1);
        o.x10 = (uint64_t)n - 1 - e >= 1;
        o.nzcv = nzcv_fcmp0(t);
        o.x0 = t <= 0.0f;
        o.q[2][0] = b32(t), o.q[2][1] = 0;
        o.q[3][0] = b32(ds[e]), o.q[3][1] = 0;
    }
    *r = o;
    return 1;
}
#else
int vis_box_80029240(const uint8_t *obj, uint64_t obj_n, const uint8_t *box, VisBoxRegs *r) {
    return vis_box_80029240_scalar(obj, obj_n, box, r);
}
#endif
