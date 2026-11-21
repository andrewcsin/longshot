/* (longshot) host/anim_kernels.c: native kernels for the game's skeletal animation. What each promises and the float
   rules they share: anim_kernels.h. Written from the game's instructions (main+0x14d6c60 ...), not from any source.

   x86 with SSE4.1 and FMA3 (the build for this PC's CPU at x86-64-v3 or newer); anywhere else every call is declined.
   Each lane of a vector operation here is one Arm instruction's operation on that value, in the game's order: products and
   sums rounded apart where the game rounds them apart, fused where the game fuses. The checks are vector too: every value
   read and every value made goes through ACC (its magnitude's bits into a running minimum, zero counted as fine, and a
   running maximum), and every product through ZERO_OK (a zero only from a zero operand), looked at once at the end. */
#include "anim_kernels.h"
#include <string.h>

#if defined(__FAST_MATH__)
#error "host/anim_kernels.c must not be built with -ffast-math: it gives the game's float bits"
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#if defined(__FMA__) && defined(__SSE4_1__)
#include <immintrin.h>
#define ANIM_HAVE_KERNELS 1

/* a value the compiler must take as it is: an empty asm the value passes through, so that no product is fused into the
   sum that uses it even under -ffp-contract=fast, which disregards the pragmas above (the game rounds such a product, then
   the sum). Costs no instruction */
#define OPAQUE(v) __asm__("" : "+x"(v))

/* the accepted values: zero, or a magnitude from 2^-125 (biased exponent 2: no subnormal, and nothing FZ's flush before
   rounding could treat apart from IEEE's rounding) up to below infinity. Tested on the bits shifted left by one (the sign
   gone): a running maximum (below 0xff000000: finite) and a running minimum of the shifted bits less one (a zero wraps to
   the top; from 0x01ffffff: exponent 2 or more) */
#define SHIFTED_MIN_LESS_ONE 0x01ffffff
#define SHIFTED_INF 0xff000000u

typedef struct Checks { __m128i mn, mx; __m128 zbad; } Checks;

static inline void checks_init(Checks *k) {
    k->mn = _mm_set1_epi32(-1), k->mx = _mm_setzero_si128(), k->zbad = _mm_setzero_ps();
}
/* a vector of values read or made, into the running minimum and maximum */
static inline void ACC(Checks *k, __m128 v) {
    const __m128i s = _mm_slli_epi32(_mm_castps_si128(v), 1);
    k->mx = _mm_max_epu32(k->mx, s);
    k->mn = _mm_min_epu32(k->mn, _mm_sub_epi32(s, _mm_set1_epi32(1)));
}
/* a product r = a * b: a zero result with both operands nonzero has underflowed (Arm: UFC) */
static inline void ZERO_OK(Checks *k, __m128 r, __m128 a, __m128 b) {
    const __m128 z = _mm_setzero_ps();
    k->zbad = _mm_or_ps(k->zbad, _mm_and_ps(_mm_cmpeq_ps(r, z), _mm_and_ps(_mm_cmpneq_ps(a, z), _mm_cmpneq_ps(b, z))));
}
static inline int checks_fail(const Checks *k) {
    const __m128i flip = _mm_set1_epi32((int)0x80000000u);   /* (unsigned compares as signed ones) */
    const __m128i lo = _mm_cmplt_epi32(_mm_xor_si128(k->mn, flip), _mm_set1_epi32((int)(SHIFTED_MIN_LESS_ONE ^ 0x80000000u)));
    const __m128i hi = _mm_cmpgt_epi32(_mm_xor_si128(k->mx, flip), _mm_set1_epi32((int)((SHIFTED_INF - 1u) ^ 0x80000000u)));
    return _mm_movemask_ps(_mm_or_ps(_mm_castsi128_ps(_mm_or_si128(lo, hi)), k->zbad)) != 0;
}
static inline __m128 mul(Checks *k, __m128 a, __m128 b) {
    __m128 r = _mm_mul_ps(a, b);
    OPAQUE(r);
    ACC(k, r);
    ZERO_OK(k, r, a, b);
    return r;
}
/* a fused multiply-add, lane by lane one rounding; a zero result is looked at closely (rare): exact only when a * b + c is
   zero in binary64, where a product of two floats is exact and a zero sum stays zero; else it underflowed */
static inline __m128 fma4(Checks *k, __m128 a, __m128 b, __m128 c) {
    const __m128 r = _mm_fmadd_ps(a, b, c);
    ACC(k, r);
    if (_mm_movemask_ps(_mm_cmpeq_ps(r, _mm_setzero_ps()))) {
        float fa[4], fb[4], fc[4], fr[4];
        _mm_storeu_ps(fa, a), _mm_storeu_ps(fb, b), _mm_storeu_ps(fc, c), _mm_storeu_ps(fr, r);
        for (int i = 0; i < 4; i++)
            if (fr[i] == 0.0f) {
                volatile double p = (double)fa[i] * (double)fb[i];   /* (exact; volatile: kept apart from the sum) */
                if (p + (double)fc[i] != 0.0) k->zbad = _mm_castsi128_ps(_mm_set1_epi32(-1));
            }
    }
    return r;
}
static inline __m128 lane3_zero(__m128 v) { return _mm_blend_ps(v, _mm_setzero_ps(), 8); }
#else
#define ANIM_HAVE_KERNELS 0
#endif

#if ANIM_HAVE_KERNELS
static inline int blend_tail(Checks *kp, const uint8_t *res, uint8_t *rec, float w, __m128 RA, __m128 RB);
#endif

int anim_blend_euler(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w) {
#if ANIM_HAVE_KERNELS
    Checks k;
    checks_init(&k);
    /* the angles (lane 3 the game's zero); the scale, translation, record and weight are read by blend_tail */
    const __m128 A = lane3_zero(_mm_loadu_ps((const float *)(res + 0x20)));
    ACC(&k, A);
    /* g3d's cosine and sine of each angle (main+0x14d6c88..0x14d6d18): the angle times 2^32 / 2 pi (0x4e22f983), FCVTZS to
       64 bits; the low 32 bits' top byte picks a table entry (cos, sin, and their steps to the next entry), the low 24 bits
       are the fraction (UCVTF #24: exact); cos and sin by FMADD. A turn count at or past 2^63 (FCVTZS would saturate and
       raise IOC) is declined */
    const __m128 AK = mul(&k, A, _mm_set1_ps(683565248.0f));
    const __m128i big = _mm_cmpgt_epi32(_mm_and_si128(_mm_castps_si128(AK), _mm_set1_epi32(0x7fffffff)), _mm_set1_epi32(0x5effffff));
    if (_mm_movemask_ps(_mm_castsi128_ps(big))) return 0;
    const int64_t i0 = _mm_cvttss_si64(AK), i1 = _mm_cvttss_si64(_mm_shuffle_ps(AK, AK, 1)),
                  i2 = _mm_cvttss_si64(_mm_shuffle_ps(AK, AK, 2));   /* (toward zero) */
    __m128 E0 = _mm_loadu_ps((const float *)(sincos + 16u * (uint8_t)((uint64_t)i0 >> 24)));
    __m128 E1 = _mm_loadu_ps((const float *)(sincos + 16u * (uint8_t)((uint64_t)i1 >> 24)));
    __m128 E2 = _mm_loadu_ps((const float *)(sincos + 16u * (uint8_t)((uint64_t)i2 >> 24)));
    __m128 E3 = _mm_setzero_ps();
    _MM_TRANSPOSE4_PS(E0, E1, E2, E3);   /* (now: cos, sin, dcos, dsin of the three angles, lane 3 zero) */
    ACC(&k, E0), ACC(&k, E1), ACC(&k, E2), ACC(&k, E3);
    const __m128 F = _mm_mul_ps(_mm_cvtepi32_ps(_mm_setr_epi32((int)(i0 & 0xffffff), (int)(i1 & 0xffffff), (int)(i2 & 0xffffff), 0)),
                                _mm_set1_ps(1.0f / 16777216.0f));
    const __m128 CO = fma4(&k, E2, F, E0);   /* (co0, co1, co2, 0) */
    const __m128 SI = fma4(&k, E3, F, E1);   /* (si0, si1, si2, 0) */
    /* the rows (main+0x14d6cf0..0x14d6d50; the game's names: si0 s3, co0 s1, si1 s5, co1 s2, si2 s16, co2 s0):
       (p6, q7, q4, q1) = (si0 si1, co1 co2, co0 co2, co0 si2); (q2, q18, n, 0) = (co1 si2, si0 si2, co2 si0, 0) */
    const __m128 P = mul(&k, _mm_blend_ps(_mm_shuffle_ps(SI, CO, _MM_SHUFFLE(0, 0, 0, 0)), CO, 0x2),          /* (si0, co1, co0, co0) */
                         _mm_blend_ps(_mm_shuffle_ps(SI, CO, _MM_SHUFFLE(2, 2, 2, 1)),                      /* (si1, co2, co2, si2) */
                                      _mm_shuffle_ps(CO, SI, _MM_SHUFFLE(2, 2, 2, 2)), 0xa));   /* = (p6, q7, q4, q1) */
    const __m128 Q = mul(&k, _mm_blend_ps(_mm_shuffle_ps(CO, CO, _MM_SHUFFLE(3, 2, 2, 1)), _mm_shuffle_ps(SI, SI, 0), 0x2),
                         _mm_shuffle_ps(SI, SI, _MM_SHUFFLE(3, 0, 2, 2)));   /* (co1, si0, co2, 0) (si2, si2, si0, 0) = (q2, q18, n, 0) */
    /* (r17, r18, r4, r0) = (p6 co2 - q1 [FNMSUB], q4 si1 + q18, p6 si2 + q4, q1 si1 + -n [FMADD of the FNMUL]); the
       negations are exact, so FNMSUB is the fused sum with -q1 */
    const __m128 c4 = _mm_shuffle_ps(_mm_shuffle_ps(P, Q, _MM_SHUFFLE(2, 1, 2, 3)), _mm_shuffle_ps(P, Q, _MM_SHUFFLE(2, 1, 2, 3)),
                                     _MM_SHUFFLE(3, 1, 2, 0));   /* (q1, q18, q4, n) */
    const __m128 Z = fma4(&k, _mm_shuffle_ps(P, P, _MM_SHUFFLE(3, 0, 2, 0)),                                  /* (p6, q4, p6, q1) */
                          _mm_blend_ps(_mm_shuffle_ps(CO, SI, _MM_SHUFFLE(1, 2, 0, 2)), SI, 0x2),              /* (co2, si1, si2, si1) */
                          _mm_xor_ps(c4, _mm_castsi128_ps(_mm_setr_epi32((int)0x80000000u, 0, 0, (int)0x80000000u))));
    const __m128 RA = lane3_zero(_mm_blend_ps(_mm_shuffle_ps(Z, Z, _MM_SHUFFLE(3, 1, 0, 0)), _mm_shuffle_ps(P, P, 0x55), 0x1));
    const __m128 RB = lane3_zero(_mm_blend_ps(_mm_shuffle_ps(Z, Z, _MM_SHUFFLE(3, 3, 2, 2)), Q, 0x1));   /* (q7, r17, r18, 0) (q2, r4, r0, 0) */
    return blend_tail(&k, res, rec, w, RA, RB);
#else
    (void)res, (void)rec, (void)sincos, (void)w;
    return 0;
#endif
}

#if ANIM_HAVE_KERNELS
/* the end of both blends (f_814f6c60 from main+0x14d6d54, f_814f7080 from main+0x14d71f4): the rows RA and RB, the scale and
   the translation times the weight (vector FMUL by element), each added into the record (FADD, lane 3 too), the flags ORed
   with the result's inverted ones, the weight added to the sum at +0x44. Reads the record and the result again, so the
   inputs' checks are here; writes only when every check passed */
static inline int blend_tail(Checks *kp, const uint8_t *res, uint8_t *rec, float w, __m128 RA, __m128 RB) {
    Checks k = *kp;
    const __m128 W = _mm_set1_ps(w);
    const __m128 S = lane3_zero(_mm_loadu_ps((const float *)(res + 4)));
    const __m128 T = lane3_zero(_mm_loadu_ps((const float *)(res + 0x10)));
    const __m128 R0 = _mm_loadu_ps((const float *)rec), R1 = _mm_loadu_ps((const float *)(rec + 0x10));
    const __m128 R2 = _mm_loadu_ps((const float *)(rec + 0x20)), R3 = _mm_loadu_ps((const float *)(rec + 0x30));
    float wsum0;
    memcpy(&wsum0, rec + 0x44, 4);
    ACC(&k, W), ACC(&k, S), ACC(&k, T), ACC(&k, R0), ACC(&k, R1), ACC(&k, R2), ACC(&k, R3);
    ACC(&k, _mm_set_ss(wsum0));
    /* the vector FMUL by the weight and FADD into the record, each lane two roundings, lane 3 too */
    (void)kp;
    const __m128 M0 = mul(&k, S, W), M1 = mul(&k, T, W), M2 = mul(&k, RA, W), M3 = mul(&k, RB, W);
    const __m128 O0 = _mm_add_ps(R0, M0), O1 = _mm_add_ps(R1, M1), O2 = _mm_add_ps(R2, M2), O3 = _mm_add_ps(R3, M3);
    const float wsum = w + wsum0;
    ACC(&k, O0), ACC(&k, O1), ACC(&k, O2), ACC(&k, O3), ACC(&k, _mm_set_ss(wsum));   /* (a zero sum is exact) */
    if (checks_fail(&k)) return 0;
    uint32_t flags, rflags;
    memcpy(&flags, rec + 0x40, 4), memcpy(&rflags, res, 4);
    flags |= ~rflags;   /* (ORN) */
    /* (the game's order: +0x20 and +0x30 first, then +0, +0x10, +0x40, +0x44; nothing it reads afterwards is written, as
       res and rec do not overlap) */
    _mm_storeu_ps((float *)(rec + 0x20), O2), _mm_storeu_ps((float *)(rec + 0x30), O3);
    _mm_storeu_ps((float *)rec, O0), _mm_storeu_ps((float *)(rec + 0x10), O1);
    memcpy(rec + 0x40, &flags, 4), memcpy(rec + 0x44, &wsum, 4);
    return 1;
}
#endif

int anim_blend_7080(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w) {
    if (!(res[2] & 0x30)) return anim_blend_euler(res, rec, sincos, w);   /* (its angle path: f_814f6c60's, op for op) */
#if ANIM_HAVE_KERNELS
    /* the rotation as a quaternion (x, y, z, w) at res+0x20 (main+0x14d70b0..0x14d7120), no fused operation:
       x2 = x+x, y2 = y+y, z2 = z+z, w2 = w+w; rows (1 - y*y2 - z*z2, y*x2 - z*w2, z*x2 + y*w2) and
       (y*x2 + z*w2, 1 - x*x2 - z*z2, y2*z - x*w2), the differences from 1 as the game pairs them */
    Checks k;
    checks_init(&k);
    const __m128 X = _mm_loadu_ps((const float *)(res + 0x20));
    ACC(&k, X);
    const __m128 D = _mm_add_ps(X, X);   /* (x2, y2, z2, w2) */
    ACC(&k, D);
    const __m128 M1 = mul(&k, lane3_zero(X), lane3_zero(D));   /* (x x2, y y2, z z2, 0) */
    const __m128 M2 = mul(&k, lane3_zero(_mm_shuffle_ps(X, X, _MM_SHUFFLE(3, 2, 2, 1))),   /* (y x2, z y2, z x2, 0) */
                          lane3_zero(_mm_shuffle_ps(D, D, _MM_SHUFFLE(3, 0, 1, 0))));
    const __m128 M3 = mul(&k, lane3_zero(_mm_shuffle_ps(X, X, _MM_SHUFFLE(3, 0, 2, 1))),   /* (y w2, z w2, x w2, 0) */
                          lane3_zero(_mm_shuffle_ps(D, D, _MM_SHUFFLE(3, 3, 3, 3))));
    float m1[4], m2[4], m3[4];
    _mm_storeu_ps(m1, M1), _mm_storeu_ps(m2, M2), _mm_storeu_ps(m3, M3);
    const float t0 = 1.0f - m1[1], t1 = 1.0f - m1[0];
    const float a0 = t0 - m1[2], a1 = m2[0] - m3[1], a2 = m2[2] + m3[0];
    const float b0 = m2[0] + m3[1], b1 = t1 - m1[2], b2 = m2[1] - m3[2];
    ACC(&k, _mm_setr_ps(t0, t1, a0, a1)), ACC(&k, _mm_setr_ps(a2, b0, b1, b2));   /* (a zero sum is exact) */
    return blend_tail(&k, res, rec, w, _mm_setr_ps(a0, a1, a2, 0.0f), _mm_setr_ps(b0, b1, b2, 0.0f));
#else
    (void)res, (void)rec, (void)sincos, (void)w;
    return 0;
#endif
}

/* ---- f_814f5430: a bone's rotation (angles or quaternion) to the three rows of its local matrix ---- */
int anim_rot_rows(const uint8_t *res, uint8_t *out, const uint8_t *sin_coef, const uint8_t *cos_coef) {
#if ANIM_HAVE_KERNELS
    Checks k;
    checks_init(&k);
    __m128 R0, R1, R2;
    if (res[2] & 0x30) {
        /* the quaternion (x, y, z, w) at res+0x20 (main+0x14d543c..0x14d5564): f_814f9460's quaternion rows, nothing fused.
           B = (y y, x x, x x) doubled, C = (z z, z z, y y) doubled, S = C + B, D = (1, 1, 1, 0) - S; A = (y x, z y, x z)
           doubled; W = (z w, x w, y w) doubled; P = A + W, M = A - W; rows (D0, P0, M2, D3), (M0, D1, P1, D3),
           (P2, M1, D2, D3) */
        const __m128 Q = _mm_loadu_ps((const float *)(res + 0x20));
        ACC(&k, Q);
        const __m128 V = lane3_zero(Q);                                          /* (x, y, z, 0) */
        const __m128 b0 = _mm_shuffle_ps(V, V, _MM_SHUFFLE(3, 0, 0, 1));         /* (y, x, x, 0) */
        const __m128 c0 = _mm_shuffle_ps(V, V, _MM_SHUFFLE(3, 1, 2, 2));         /* (z, z, y, 0) */
        __m128 B = mul(&k, b0, b0), C = mul(&k, c0, c0);
        B = _mm_add_ps(B, B), C = _mm_add_ps(C, C);
        const __m128 S = _mm_add_ps(C, B);
        const __m128 D = _mm_sub_ps(_mm_setr_ps(1.0f, 1.0f, 1.0f, 0.0f), S);
        __m128 A = mul(&k, _mm_shuffle_ps(V, V, _MM_SHUFFLE(3, 0, 2, 1)), V);   /* (y x, z y, x z, 0) */
        A = _mm_add_ps(A, A);
        __m128 W = mul(&k, _mm_shuffle_ps(V, V, _MM_SHUFFLE(3, 1, 0, 2)), _mm_shuffle_ps(Q, Q, 0xff));   /* (z w, x w, y w, 0 w) */
        W = _mm_add_ps(W, W);
        const __m128 P = _mm_add_ps(A, W), M = _mm_sub_ps(A, W);
        ACC(&k, B), ACC(&k, C), ACC(&k, S), ACC(&k, D), ACC(&k, A), ACC(&k, W), ACC(&k, P), ACC(&k, M);
        float d[4], p[4], m[4];
        _mm_storeu_ps(d, D), _mm_storeu_ps(p, P), _mm_storeu_ps(m, M);
        R0 = _mm_setr_ps(d[0], p[0], m[2], d[3]);
        R1 = _mm_setr_ps(m[0], d[1], p[1], d[3]);
        R2 = _mm_setr_ps(p[2], m[1], d[2], d[3]);
    } else {
        /* the angles (a0, a1, a2) at res+0x20 (main+0x14d5570..0x14d5730): each reduced by FRINTN of a / 2 pi to [-pi, pi]
           (one FMLA), folded into [-pi/2, pi/2] (pi - r above pi/2, -pi - r below -pi/2, the cosine's sign flipped there),
           sine and cosine by the coefficients at [0x84ca2be8] and [0x84ca2bf0] (FMLS, then FMLA by the negated ones),
           then the rotation rows by products (no fused one) */
        const __m128 A = lane3_zero(_mm_loadu_ps((const float *)(res + 0x20)));
        ACC(&k, A);
        float sc[5], cc[5];
        memcpy(sc, sin_coef, 20), memcpy(cc, cos_coef, 20);
        ACC(&k, _mm_loadu_ps(sc)), ACC(&k, _mm_loadu_ps(sc + 1)), ACC(&k, _mm_loadu_ps(cc)), ACC(&k, _mm_loadu_ps(cc + 1));
        const __m128 T = mul(&k, A, _mm_set1_ps(0.159154937f));   /* (0x3e22f983) */
        const __m128 N = _mm_round_ps(T, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);   /* (FRINTN) */
        ACC(&k, N);
        __m128 r = fma4(&k, _mm_set1_ps(-6.28318548f), N, A);   /* (0xc0c90fdb) */
        const __m128 m1 = _mm_cmpgt_ps(r, _mm_set1_ps(1.57079637f));   /* (0x3fc90fdb) */
        const __m128 f1 = _mm_sub_ps(_mm_set1_ps(3.14159274f), r);      /* (0x40490fdb) */
        ACC(&k, f1);
        r = _mm_blendv_ps(r, f1, m1);
        const __m128 m2 = _mm_cmpgt_ps(_mm_set1_ps(-1.57079637f), r);
        const __m128 f2 = _mm_sub_ps(_mm_set1_ps(-3.14159274f), r);
        ACC(&k, f2);
        r = _mm_blendv_ps(r, f2, m2);
        const __m128 pos = _mm_andnot_ps(m2, _mm_andnot_ps(m1, _mm_castsi128_ps(_mm_set1_epi32(-1))));
        const __m128 r2 = mul(&k, r, r);
        __m128 t = fma4(&k, _mm_xor_ps(r2, _mm_set1_ps(-0.0f)), _mm_set1_ps(sc[0]), _mm_set1_ps(sc[1]));   /* (FMLS) */
        __m128 u = fma4(&k, r2, t, _mm_set1_ps(-sc[2]));
        t = fma4(&k, r2, u, _mm_set1_ps(sc[3]));
        u = fma4(&k, r2, t, _mm_set1_ps(-sc[4]));
        const __m128 si = mul(&k, r, fma4(&k, r2, u, _mm_set1_ps(1.0f)));
        t = fma4(&k, _mm_xor_ps(r2, _mm_set1_ps(-0.0f)), _mm_set1_ps(cc[0]), _mm_set1_ps(cc[1]));
        u = fma4(&k, r2, t, _mm_set1_ps(-cc[2]));
        t = fma4(&k, r2, u, _mm_set1_ps(cc[3]));
        u = fma4(&k, r2, t, _mm_set1_ps(-cc[4]));
        const __m128 c4 = fma4(&k, r2, u, _mm_set1_ps(1.0f));
        const __m128 co = _mm_blendv_ps(_mm_xor_ps(c4, _mm_set1_ps(-0.0f)), c4, pos);   /* (FNEG, BSL) */
        float s[4], c[4];
        _mm_storeu_ps(s, si), _mm_storeu_ps(c, co);
        R0 = mul(&k, _mm_setr_ps(c[1], c[1], s[1], 0.0f), _mm_setr_ps(c[2], s[2], -1.0f, 0.0f));   /* (c1 c2, c1 s2, -s1, 0) */
        const __m128 v3 = mul(&k, _mm_setr_ps(s[1], s[1], c[1], 0.0f), _mm_setr_ps(c[2], s[2], 1.0f, 0.0f));   /* (s1 c2, s1 s2, c1, 0) */
        const __m128 v4 = _mm_setr_ps(s[2], c[2], 0.0f, 0.0f);
        const __m128 v6 = mul(&k, mul(&k, v4, _mm_set1_ps(c[0])), _mm_setr_ps(-1.0f, 1.0f, 0.0f, 0.0f));   /* (-s2 c0, c2 c0, 0, 0) */
        R1 = _mm_add_ps(mul(&k, v3, _mm_set1_ps(s[0])), v6);
        R2 = _mm_add_ps(mul(&k, v3, _mm_set1_ps(c[0])), mul(&k, mul(&k, v4, _mm_set1_ps(s[0])), _mm_setr_ps(1.0f, -1.0f, 0.0f, 0.0f)));
    }
    ACC(&k, R0), ACC(&k, R1), ACC(&k, R2);
    if (checks_fail(&k)) return 0;
    _mm_storeu_ps((float *)out, R0), _mm_storeu_ps((float *)(out + 0x10), R1), _mm_storeu_ps((float *)(out + 0x20), R2);
    return 1;
#else
    (void)res, (void)out, (void)sin_coef, (void)cos_coef;
    return 0;
#endif
}

/* ---- the animation curves of one bone (f_814f0620 and the curve evaluation below it) ----
   Scalar: a curve is a handful of operations. Each float the game reads into an operation (not a plain copy, which moves
   bits only) and each result goes through chk(); the checks are the file's rule, the same as ACC's. Control flow follows
   the game's compares, which see no NaN once the operands passed (a NaN operand declines first). */
#if ANIM_HAVE_KERNELS
static inline uint32_t chk(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    const uint32_t s = u << 1;   /* (the sign gone) */
    return ((s - 1u) < 0x01ffffffu) | (s >= 0xff000000u);   /* (nonzero below 2^-125; infinity or NaN) */
}
typedef struct Cx { uint32_t bad; } Cx;
static inline float in_(Cx *x, float f) { x->bad |= chk(f); return f; }
static inline float add_(Cx *x, float a, float b) { float r = a + b; x->bad |= chk(r); return r; }   /* (a zero sum is exact) */
static inline float sub_(Cx *x, float a, float b) { float r = a - b; x->bad |= chk(r); return r; }
static inline float mul_(Cx *x, float a, float b) {
    float r = a * b;
    OPAQUE(r);
    x->bad |= chk(r) | ((r == 0.0f) & (a != 0.0f) & (b != 0.0f));
    return r;
}
static inline float div_(Cx *x, float a, float b) {   /* (a zero divisor: DZC or IOC) */
    x->bad |= (b == 0.0f);
    float r = a / b;
    OPAQUE(r);
    x->bad |= chk(r) | ((r == 0.0f) & (a != 0.0f));
    return r;
}
static inline float fma_(Cx *x, float a, float b, float c) {
    const float r = __builtin_fmaf(a, b, c);
    x->bad |= chk(r);
    if (r == 0.0f) {   /* (exact only when a * b + c is zero in binary64) */
        volatile double p = (double)a * (double)b;
        if (p + (double)c != 0.0) x->bad = 1;
    }
    return r;
}
/* FCVTZS / FCVTMS to 32 bits of a value that passed chk(): declined at or past 2^31 in magnitude (the game's would
   saturate and raise IOC) */
static inline int fits32(Cx *x, float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    const int ok = (u & 0x7fffffffu) < 0x4f000000u;
    x->bad |= !ok;
    return ok;
}
static inline float f32at(const uint8_t *p) { float f; memcpy(&f, p, 4); return f; }
static inline void f32to(uint8_t *p, float f) { memcpy(p, &f, 4); }
static inline int32_t i32at(const uint8_t *p) { int32_t v; memcpy(&v, p, 4); return v; }
static inline uint16_t u16at(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline uint64_t u64at(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline int32_t arm_sdiv(int32_t a, int32_t b) {   /* (SDIV: by zero 0; INT_MIN / -1 INT_MIN) */
    if (b == 0) return 0;
    if (a == INT32_MIN && b == -1) return INT32_MIN;
    return a / b;
}

static inline int over(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a < b + bn && b < a + an; }

/* the guest ranges a call reads, for the test that nothing it writes lands on them */
typedef struct Reads { uint32_t n; uint64_t at[2 * ANIM_MAX_CURVES + 16], len[2 * ANIM_MAX_CURVES + 16]; } Reads;
static inline const uint8_t *rd(AnimMem mem, Reads *r, uint64_t a, uint64_t n) {
    const uint8_t *p = (const uint8_t *)mem(a, n);
    if (p && r->n < sizeof r->at / sizeof r->at[0]) r->at[r->n] = a, r->len[r->n] = n, r->n++;
    else p = NULL;
    return p;
}
/* a function pointer of g3d's member-function tables: [slot] is the table, +off the entry (pointer, adjustment), both
   read by the game's call. An entry with a nonzero adjustment (a moved this, or a virtual entry) is not one the kernel
   knows: 0, declined */
static inline uint64_t table_fn(AnimMem mem, Reads *r, uint64_t slot, uint64_t off) {
    const uint8_t *s = rd(mem, r, slot, 8);
    if (!s) return 0;
    const uint8_t *e = rd(mem, r, u64at(s) + off, 16);
    return e && !u64at(e + 8) ? u64at(e) : 0;
}
/* (the entries a call has looked up: the game reads them again for every curve; nothing it writes may land on them, so
   they stay what was read) */
typedef struct Fns { uint64_t fn[20]; uint32_t have; } Fns;
static inline uint64_t fn_of(Fns *f, AnimMem mem, Reads *r, int k, uint64_t slot, uint64_t off) {
    if (!(f->have & (1u << k))) f->fn[k] = table_fn(mem, r, slot, off), f->have |= 1u << k;
    return f->fn[k];
}
#define CURVE_SEARCH_TABLE 0x84cb4db0ull   /* (frame type: flags bits 0-1, and bit 10 a second table 0x30 on) */
#define CURVE_CUBIC_TABLE 0x84cb4da8ull    /* (curve type 0; key type: flags bits 2-3) */
#define CURVE_LINEAR_TABLE 0x84cb4d98ull   /* (curve type 1) */
#define CURVE_STEP_TABLE 0x84cb4da0ull     /* (curve type 3) */
#define FN_SEARCH_F32 0x814ef080ull
#define FN_SEARCH_S16 0x814ef200ull
#define FN_SEARCH_U8 0x814ef380ull
#define FN_CUBIC_F32 0x814ef870ull
#define FN_CUBIC_U16 0x814ef920ull
#define FN_CUBIC_U8 0x814efa00ull
#define FN_LINEAR_F32 0x814efae0ull
#define FN_LINEAR_U16 0x814efb50ull
#define FN_LINEAR_U8 0x814efbe0ull
#define FN_STEP_F32 0x814efc70ull
#define FN_STEP_U16 0x814efca0ull
#define FN_STEP_U8 0x814efce0ull

/* f_814ef200 (frames s16 in 1/32) and f_814ef380 (frames u8): the cache record r moved to the segment of the frame fw.
   frames holds nk + 1 elements (the game reads one past the last). 0: declined */
static int search_int(Cx *x, const uint8_t *c, const uint8_t *frames, int s16, uint8_t *r, float fw) {
    const uint32_t nk = u16at(c + 0x12);
    if (!nk) return 0;
#define E(i) (s16 ? (int32_t)(int16_t)u16at(frames + 2 * (uint32_t)(i)) : (int32_t)frames[(uint32_t)(i)])
#define LE(a, b) (s16 ? (int32_t)(a) <= (int32_t)(b) : (uint32_t)(a) <= (uint32_t)(b))
#define CVT(v) (s16 ? (float)(int32_t)(v) * 0.03125f : (float)(uint32_t)(v))   /* (SCVTF #5 / UCVTF: exact) */
    const float xf = s16 ? mul_(x, fw, 32.0f) : fw;
    if (x->bad || !fits32(x, xf)) return 0;
    const int32_t w9 = (int32_t)__builtin_floorf(xf);   /* (FCVTMS) */
    const int32_t last = (int32_t)nk - 1;
    const int32_t w12 = E(last);
    if (LE(w12, w9)) {   /* (at or past the last key) */
        const float f0 = CVT(w12);
        memcpy(r + 8, &last, 4), r[0x1c] = 0;
        f32to(r, f0), f32to(r + 4, add_(x, f0, 1.0f));
        return 1;
    }
    const int32_t w13 = E(0);
    if (r[0x1c] == 1) {   /* (the cached segment's neighbours first) */
        const int32_t idx = i32at(r + 8);
        if (idx < 0 || (uint32_t)idx > nk) return 0;
        const int32_t w16 = E(idx);
        if (!LE(w16, w9) || w16 == w9) {   /* (b.hs / b.ge: the key at idx is at or past the frame: the one before?) */
            const int32_t w14 = idx - 1;
            if (w14 >= 0 && LE(E(w14), w9)) {
                const float f0 = f32at(r);
                memcpy(r + 8, &w14, 4), memcpy(r + 4, &f0, 4);
                r[0x1c] = 0;
                f32to(r, CVT(E(w14)));
                return 1;
            }
        } else if (idx < last) {
            if (!LE(E(idx + 2), w9)) {   /* (the next segment) */
                const int32_t i1 = idx + 1;
                const float f1 = f32at(r + 4);
                memcpy(r + 8, &i1, 4), memcpy(r, &f1, 4);
                r[0x1c] = 0;
                f32to(r + 4, CVT(E(idx + 2)));
                return 1;
            }
        }
    }
    r[0x1c] = 0;   /* (a full search: from an estimate, then a scan) */
    const int32_t est = arm_sdiv((int32_t)(((uint32_t)w9 - (uint32_t)w13) * nk), w12 - w13);
    if (est >= (int32_t)nk) {
        const float f0 = in_(x, f32at(c + 0x1c));
        memcpy(r + 8, &last, 4);
        memcpy(r, &f0, 4), f32to(r + 4, add_(x, f0, 1.0f));
        return 1;
    }
    if (est < 0) return 0;   /* (the game would read before the frames) */
    int32_t i = est;
    if (LE(E(i), w9)) {
        while (i + 1 <= last && LE(E(i + 1), w9)) i++;   /* (E(last) is past the frame: the scan stops at last - 1) */
    } else {
        do {
            if (i == 0) return 0;   /* (the game would read before the frames) */
            i--;
        } while (!LE(E(i), w9));
    }
    memcpy(r + 8, &i, 4);
    f32to(r, CVT(E(i))), f32to(r + 4, CVT(E(i + 1)));
    return 1;
#undef E
#undef LE
#undef CVT
}

/* f_814ef080 (frames float): the same with float frames and float compares */
static int search_f32(Cx *x, const uint8_t *c, const uint8_t *frames, uint8_t *r, float fw) {
    const uint32_t nk = u16at(c + 0x12);
    if (!nk) return 0;
#define F(i) f32at(frames + 4 * (uint32_t)(i))
    const int32_t last = (int32_t)nk - 1;
    const float s1 = in_(x, F(last));
    if (x->bad) return 0;
    if (fw >= s1) {
        memcpy(r + 8, &last, 4), r[0x1c] = 0;
        memcpy(r, &s1, 4), f32to(r + 4, add_(x, s1, 1.0f));
        return 1;
    }
    const float s2 = in_(x, F(0));
    if (x->bad) return 0;
    if (r[0x1c] == 1) {
        const int32_t idx = i32at(r + 8);
        if (idx < 0 || (uint32_t)idx > nk) return 0;
        const float s3 = in_(x, F(idx));
        if (x->bad) return 0;
        if (s3 >= fw) {   /* (b.pl) */
            const int32_t w11 = idx - 1;
            if (w11 >= 0) {
                const float p = in_(x, F(w11));
                if (x->bad) return 0;
                if (fw >= p) {
                    const float f0 = f32at(r);
                    memcpy(r + 8, &w11, 4), memcpy(r + 4, &f0, 4), r[0x1c] = 0;
                    memcpy(r, &p, 4);
                    return 1;
                }
            }
        } else if (idx < last) {
            const float n2 = in_(x, F(idx + 2));
            if (x->bad) return 0;
            if (!(n2 <= fw)) {
                const int32_t i1 = idx + 1;
                const float f1 = f32at(r + 4);
                memcpy(r + 8, &i1, 4), memcpy(r, &f1, 4), r[0x1c] = 0;
                memcpy(r + 4, &n2, 4);
                return 1;
            }
        }
    }
    r[0x1c] = 0;
    const float q = div_(x, mul_(x, sub_(x, fw, s2), (float)nk), sub_(x, s1, s2));
    if (x->bad || !fits32(x, q)) return 0;
    const int32_t est = (int32_t)q;   /* (FCVTZS) */
    if ((int32_t)nk <= est) {
        const float f0 = in_(x, f32at(c + 0x1c));
        memcpy(r + 8, &last, 4);
        memcpy(r, &f0, 4), f32to(r + 4, add_(x, f0, 1.0f));
        return 1;
    }
    if (est < 0) return 0;
    int32_t i = est;
    if (fw >= in_(x, F(i))) {   /* (b.pl) */
        while (1) {
            if (x->bad || i + 1 > last) return 0;   /* (F(last) is past the frame: never reached) */
            if (in_(x, F(i + 1)) <= fw) i++;
            else break;
        }
    } else {
        do {
            if (x->bad || i == 0) return 0;
            i--;
        } while (fw < in_(x, F(i)));
    }
    if (x->bad) return 0;
    memcpy(r + 8, &i, 4);
    const float f0 = F(i), f1 = F(i + 1);
    memcpy(r, &f0, 4), memcpy(r + 4, &f1, 4);
    return 1;
#undef F
}

/* f_814efa00 / f_814ef920 / f_814ef870: a cubic curve's value at fw, its segment's coefficients made (and cached) when
   the record has none. kt: 0 float keys (value and slope), 1 u16 keys, 2 u8 keys (with the curve's value scale and
   offset at +0x24, the slopes' at the keys' head). 0: declined */
static int cubic(Cx *x, const uint8_t *c, const uint8_t *keys, uint32_t kbytes, int kt, uint8_t *r, float fw, float *v) {
    const float f0 = in_(x, f32at(r)), f1 = in_(x, f32at(r + 4));
    const float len = sub_(x, f1, f0);
    float c0, c1, c2, c3;
    if (r[0x1c]) {
        c2 = in_(x, f32at(r + 0x14)), c3 = in_(x, f32at(r + 0x18)), c0 = in_(x, f32at(r + 0xc)), c1 = in_(x, f32at(r + 0x10));
    } else {
        const int32_t idx = i32at(r + 8), last = (int32_t)u16at(c + 0x12) - 1;
        if (idx < 0 || idx > last) return 0;   /* (a key index out of the keys) */
        const uint32_t ks = kt == 0 ? 8 : kt == 1 ? 4 : 2, head = kt == 0 ? 0 : 8;
        if (head + ks * ((uint32_t)idx + (idx < last ? 2 : 1)) > kbytes) return 0;
        const uint8_t *k0 = keys + head + ks * (uint32_t)idx, *k1 = k0 + ks;
        float v0, v1 = 0.0f, sl0 = 0.0f, sl1 = 0.0f;
        if (kt == 0) {
            v0 = in_(x, f32at(k0));
        } else {
            const float vs = in_(x, f32at(c + 0x24)), vo = in_(x, f32at(c + 0x28));
            v0 = fma_(x, (float)(kt == 1 ? u16at(k0) : k0[0]), vs, vo);
            if (idx != last) {
                const float ss = in_(x, f32at(keys)), so = in_(x, f32at(keys + 4));
                sl0 = fma_(x, (float)(kt == 1 ? u16at(k0 + 2) : k0[1]), ss, so);
                v1 = fma_(x, (float)(kt == 1 ? u16at(k1) : k1[0]), vs, vo);
                sl1 = fma_(x, (float)(kt == 1 ? u16at(k1 + 2) : k1[1]), ss, so);
            }
        }
        if (idx == last) {   /* (the last key: its value, nothing cached) */
            *v = v0;
            return !x->bad;
        }
        if (kt == 0) sl0 = in_(x, f32at(k0 + 4)), v1 = in_(x, f32at(k1)), sl1 = in_(x, f32at(k1 + 4));
        r[0x1c] = 1;
        const float dv = sub_(x, v1, v0);
        c3 = fma_(x, dv, -2.0f, mul_(x, len, add_(x, sl0, sl1)));
        c2 = fma_(x, dv, 3.0f, -mul_(x, len, fma_(x, sl0, 2.0f, sl1)));   /* (FNMUL, then FMADD) */
        c1 = mul_(x, len, sl0);
        c0 = v0;
        f32to(r + 0xc, c0), f32to(r + 0x10, c1), f32to(r + 0x14, c2), f32to(r + 0x18, c3);
    }
    const float t = div_(x, sub_(x, fw, f0), len);
    const float a = fma_(x, c3, t, c2), b = fma_(x, c1, t, c0);
    *v = fma_(x, mul_(x, t, a), t, b);
    return !x->bad;
}

/* one curve (f_814ee4a0's tail call f_814efd20): the value at the frame, the record r brought up to date. 0: declined */
static int curve(Cx *x, AnimMem mem, Reads *rs, Fns *fns, const uint8_t *c, uint8_t *r, float frame, float *out) {
    const uint16_t flags = u16at(c + 0x10);
    const uint32_t type = (flags >> 4) & 15u, nk = u16at(c + 0x12);
    if (type > 3) return 0;   /* (the game aborts; bit 7 is a vector curve's, declined before) */
    const float start = in_(x, f32at(c + 0x18)), end = in_(x, f32at(c + 0x1c));
    if (x->bad) return 0;
    /* f_814efe40: the frame wrapped into [start, end] (the stack float acc takes a relative repeat's whole periods) */
    float acc = 0.0f, fw;
    if (frame > end || frame < start) {
        const int post = frame > end;
        const float len = sub_(x, end, start), d = post ? sub_(x, frame, start) : sub_(x, start, frame);
        const float q = div_(x, d, len);
        if (x->bad || !fits32(x, q)) return 0;
        const int32_t qi = (int32_t)q;   /* (FCVTZS, toward zero) */
        const float qf = (float)qi;      /* (SCVTF) */
        const float rem = fma_(x, -len, qf, d);   /* (FMSUB: d - len * qf, one rounding) */
        const uint32_t m = post ? (flags >> 12) & 3u : (flags >> 8) & 3u;
        if (m == 0) fw = post ? end : start;                     /* clamp */
        else if (m == 1) fw = post ? add_(x, start, rem) : sub_(x, end, rem);   /* repeat */
        else if (m == 2) {                                       /* mirror */
            const float a = add_(x, start, rem), b = sub_(x, end, rem);
            fw = (qi & 1) ? b : a;
        } else {                                                 /* relative repeat */
            const float delta = in_(x, f32at(c + 0x2c));
            fw = post ? add_(x, start, rem) : sub_(x, end, rem);
            acc = add_(x, mul_(x, delta, post ? qf : (float)~qi), acc);
        }
    } else {
        fw = frame;
    }
    if (x->bad) return 0;
    const float f1 = in_(x, f32at(r + 4));
    int search = !(f1 > fw);
    if (!search) search = fw < in_(x, f32at(r));
    if (x->bad) return 0;
    if (search) {
        if (type == 2) {   /* (one key a frame: the segment from the frame's offset) */
            const float t = sub_(x, fw, start);
            if (x->bad || !fits32(x, t)) return 0;
            const int32_t ti = (int32_t)t;
            const float s1 = add_(x, start, (float)ti);
            memcpy(r + 8, &ti, 4), r[0x1c] = 0;
            f32to(r, s1), f32to(r + 4, add_(x, s1, 1.0f));
        } else {
            const uint64_t fn = fn_of(fns, mem, rs, (int)(((flags >> 10) & 1u) * 3u + (flags & 3u)), CURVE_SEARCH_TABLE,
                                      ((flags >> 10) & 1u) * 0x30u + (flags & 3u) * 16u);
            const uint32_t es = fn == FN_SEARCH_F32 ? 4 : fn == FN_SEARCH_S16 ? 2 : fn == FN_SEARCH_U8 ? 1 : 0;
            if (!es) return 0;
            const uint8_t *frames = rd(mem, rs, u64at(c), (uint64_t)es * (nk + 1u));
            if (!frames) return 0;
            if (!(es == 4 ? search_f32(x, c, frames, r, fw) : search_int(x, c, frames, es == 2, r, fw))) return 0;
        }
        if (x->bad) return 0;
    }
    /* the value: curve type 2 in f_814efd20 itself (linear, float keys); 0, 1 and 3 by the function g3d's table gives for
       the key type: cubic (f_814ef870 / f_814ef920 / f_814efa00), linear (f_814efae0 / f_814efb50 / f_814efbe0), step
       (f_814efc70 / f_814efca0 / f_814efce0), whichever table it sits in */
    uint64_t fn = FN_LINEAR_F32;
    if (type != 2) {
        const uint32_t kt = (flags >> 2) & 3u;
        fn = fn_of(fns, mem, rs, (type == 0 ? 8 : type == 1 ? 12 : 16) + (int)kt,
                   type == 0 ? CURVE_CUBIC_TABLE : type == 1 ? CURVE_LINEAR_TABLE : CURVE_STEP_TABLE, kt * 16u);
    }
    float v;
    const int cub = fn == FN_CUBIC_F32 ? 0 : fn == FN_CUBIC_U16 ? 1 : fn == FN_CUBIC_U8 ? 2 : -1;
    const int lin = fn == FN_LINEAR_F32 ? 0 : fn == FN_LINEAR_U16 ? 1 : fn == FN_LINEAR_U8 ? 2 : -1;
    const int stp = fn == FN_STEP_F32 ? 0 : fn == FN_STEP_U16 ? 1 : fn == FN_STEP_U8 ? 2 : -1;
    if (cub >= 0) {
        const uint32_t kbytes = cub == 0 ? 8u * nk : 8u + (cub == 1 ? 4u : 2u) * nk;
        const uint8_t *keys = r[0x1c] ? NULL : rd(mem, rs, u64at(c + 8), kbytes);
        if (!r[0x1c] && !keys) return 0;
        if (!cubic(x, c, keys, kbytes, cub, r, fw, &v)) return 0;
    } else if (lin >= 0 || stp >= 0) {
        /* a key's value: float, or u16 / u8 times the curve's scale (+0x24) plus its offset (+0x28), by FMADD; no head */
        const int kt = lin >= 0 ? lin : stp;
        const uint32_t ks = kt == 0 ? 4 : kt == 1 ? 2 : 1;
#define KEY(k) (kt == 0 ? in_(x, f32at(keys + 4u * (uint32_t)(k))) \
                        : fma_(x, (float)(kt == 1 ? u16at(keys + 2u * (uint32_t)(k)) : keys[(uint32_t)(k)]), \
                               in_(x, f32at(c + 0x24)), in_(x, f32at(c + 0x28))))
        if (stp >= 0) {   /* (the key's value as it is, cached) */
            if (r[0x1c]) {
                v = in_(x, f32at(r + 0xc));
            } else {
                const int32_t idx = i32at(r + 8);
                if (idx < 0 || idx > (int32_t)nk - 1) return 0;
                const uint8_t *keys = rd(mem, rs, u64at(c + 8), (uint64_t)ks * nk);
                if (!keys) return 0;
                v = KEY(idx);
                r[0x1c] = 1, memcpy(r + 0xc, &v, 4);
            }
        } else {   /* (linear: the value and the step to the next key, cached) */
            float s1, s2;
            if (r[0x1c]) {
                s1 = in_(x, f32at(r + 0xc)), s2 = in_(x, f32at(r + 0x10));
            } else {
                const int32_t idx = i32at(r + 8), last = (int32_t)nk - 1;
                if (idx < 0 || idx > last) return 0;
                const uint8_t *keys = rd(mem, rs, u64at(c + 8), (uint64_t)ks * nk);
                if (!keys) return 0;
                s1 = KEY(idx);
                if (idx == last) {
                    *out = add_(x, s1, acc);
                    return !x->bad;
                }
                memcpy(r + 0xc, &s1, 4);
                s2 = sub_(x, KEY(idx + 1), s1);
                r[0x1c] = 1, f32to(r + 0x10, s2);
            }
            const float g0 = in_(x, f32at(r)), g1 = in_(x, f32at(r + 4));
            v = add_(x, s1, div_(x, mul_(x, s2, sub_(x, fw, g0)), sub_(x, g1, g0)));
        }
#undef KEY
    } else {
        return 0;   /* (a function the kernel does not know) */
    }
    *out = add_(x, v, acc);   /* (FADD value, then the periods) */
    return !x->bad;
}
#endif

int anim_bone_curves(AnimMem mem, uint64_t anim, uint64_t result, uint64_t cache, float frame, AnimCurvesPlan *p) {
#if ANIM_HAVE_KERNELS
    Reads rs;   /* (on the stack: 8 KB, nothing initialised but its count) */
    rs.n = 0;
    const uint8_t *cnt = rd(mem, &rs, anim + 0x2e, 1);
    if (!cnt) return 0;
    const uint32_t n = cnt[0];
    p->n = n;
    if (!n) return 1;   /* (the game returns at once) */
    const uint8_t *ap = rd(mem, &rs, anim + 8, 8);
    if (!ap) return 0;
    const uint8_t *cv = rd(mem, &rs, u64at(ap), 0x30ull * n);
    const uint8_t *cr = (const uint8_t *)mem(cache, 32ull * n);
    if (!cv || !cr) return 0;
    if (u16at(cv + 0x10) & 0x80) return 0;   /* (a vector first curve: f_814ee5c0, not taken) */
    Cx x = {chk(frame)};
    if (x.bad) return 0;
    Fns fns;
    fns.have = 0;
    uint32_t omin = 0xffffffffu, omax = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *c = cv + 0x30u * i;
        if (!(u16at(c + 0x10) & 0x4000)) return 0;   /* (f_814ee4a0's own evaluation: not taken) */
        memcpy(p->rec[i], cr + 32u * i, 32);
        float v;
        if (!curve(&x, mem, &rs, &fns, c, p->rec[i], frame, &v) || x.bad) return 0;
        p->changed[i] = memcmp(p->rec[i], cr + 32u * i, 32) != 0;
        memcpy(&p->off[i], c + 0x14, 4), p->val[i] = v;
        if (p->off[i] < omin) omin = p->off[i];
        if (p->off[i] > omax) omax = p->off[i];
    }
    /* nothing written may land on what the routine reads (later curves would read it changed), nor a value on a record */
    const uint64_t ra = result + omin, rn = (uint64_t)(omax - omin) + 4;
    if (!mem(ra, rn) || over(ra, rn, cache, 32ull * n)) return 0;
    for (uint32_t k = 0; k < rs.n; k++)
        if (over(cache, 32ull * n, rs.at[k], rs.len[k]) || over(ra, rn, rs.at[k], rs.len[k])) return 0;
    return 1;
#else
    (void)mem, (void)anim, (void)result, (void)cache, (void)frame, (void)p;
    return 0;
#endif
}

/* ---- f_81500200's loops: the skinning matrix palette ---- */
int anim_skin_palette(AnimMem mem, uint64_t obj, uint64_t out, uint8_t *scratch, size_t room, uint32_t *bytes) {
#if ANIM_HAVE_KERNELS
    *bytes = 0;
    const uint8_t *o = (const uint8_t *)mem(obj, 0x28);
    if (!o) return 0;
    const uint64_t res = u64at(o), world = u64at(o + 0x20);
    const uint8_t *r = (const uint8_t *)mem(res + 0x18, 0x26);   /* (+0x18 the indices, +0x20 the inverse binds, +0x3a, +0x3c) */
    if (!r) return 0;
    const uint64_t idxa = u64at(r), ibma = u64at(r + 8);
    const uint32_t smooth = u16at(r + 0x22), rigid = u16at(r + 0x24), n = smooth + rigid;
    if ((uint64_t)n * 48 > room) return 0;
    const uint8_t *idx = n ? (const uint8_t *)mem(idxa, 2ull * n) : NULL;
    const uint8_t *ibm = smooth ? (const uint8_t *)mem(ibma, 48ull * smooth) : NULL;
    if ((n && !idx) || (smooth && !ibm)) return 0;
    /* what the loops write may not land on anything they (or the code after them, up to the label) read: the object's two
       words, the resource's words, the indices, the inverse binds, any world matrix read */
    const uint64_t wn = 48ull * n;
    if (n && !mem(out, wn)) return 0;
    if (n && (over(out, wn, obj, 8) || over(out, wn, obj + 0x20, 8) || over(out, wn, res + 0x18, 0x26) ||
              over(out, wn, idxa, 2ull * n) || (smooth && over(out, wn, ibma, 48ull * smooth))))
        return 0;
    Checks k;
    checks_init(&k);
    for (uint32_t i = 0; i < n; i++) {
        const int16_t b = (int16_t)u16at(idx + 2u * i);
        const uint64_t ma = world + (uint64_t)((int64_t)b * 64);
        const float *m = (const float *)mem(ma, 64);
        if (!m || over(out, wn, ma, 64)) return 0;
        const __m128 M0 = _mm_loadu_ps(m), M1 = _mm_loadu_ps(m + 4), M2 = _mm_loadu_ps(m + 8), M3 = _mm_loadu_ps(m + 12);
        float *d = (float *)(scratch + 48u * i);
        if (i >= smooth) {   /* (rigid: the world matrix's 3x4 rows, by moves; no float operation) */
            __m128 a = M0, bb = M1, c = M2, e = M3;
            _MM_TRANSPOSE4_PS(a, bb, c, e);
            _mm_storeu_ps(d, a), _mm_storeu_ps(d + 4, bb), _mm_storeu_ps(d + 8, c);
            continue;
        }
        /* smooth: row j = A0 M0[j], then FMLA A1 M1[j], FMLA A2 M2[j] (each one rounding), then (0, 0, 0, M3[j]) + that */
        const float *a = (const float *)(ibm + 48u * i);
        const __m128 A0 = _mm_loadu_ps(a), A1 = _mm_loadu_ps(a + 4), A2 = _mm_loadu_ps(a + 8);
        ACC(&k, M0), ACC(&k, M1), ACC(&k, M2), ACC(&k, M3), ACC(&k, A0), ACC(&k, A1), ACC(&k, A2);
#define ROW(j, at)                                                                                                       \
        do {                                                                                                             \
            __m128 p = mul(&k, A0, _mm_shuffle_ps(M0, M0, _MM_SHUFFLE(j, j, j, j)));                                     \
            p = fma4(&k, A1, _mm_shuffle_ps(M1, M1, _MM_SHUFFLE(j, j, j, j)), p);                                        \
            p = fma4(&k, A2, _mm_shuffle_ps(M2, M2, _MM_SHUFFLE(j, j, j, j)), p);                                        \
            const __m128 t = _mm_add_ps(_mm_blend_ps(_mm_setzero_ps(), _mm_shuffle_ps(M3, M3, _MM_SHUFFLE(j, j, j, j)), 8), p); \
            ACC(&k, t);                                                                                                  \
            _mm_storeu_ps(d + (at), t);                                                                                  \
        } while (0)
        ROW(0, 0);
        ROW(1, 4);
        ROW(2, 8);
#undef ROW
    }
    if (checks_fail(&k)) return 0;
    *bytes = (uint32_t)wn;
    return 1;
#else
    (void)mem, (void)obj, (void)out, (void)scratch, (void)room, (void)bytes;
    return 0;
#endif
}
