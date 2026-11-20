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

int anim_blend_euler(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w) {
#if ANIM_HAVE_KERNELS
    Checks k;
    checks_init(&k);
    const __m128 W = _mm_set1_ps(w);
    /* the inputs: the scale, translation and angles (lane 3 the game's zero), the record's four rows and weight sum */
    const __m128 S = lane3_zero(_mm_loadu_ps((const float *)(res + 4)));
    const __m128 T = lane3_zero(_mm_loadu_ps((const float *)(res + 0x10)));
    const __m128 A = lane3_zero(_mm_loadu_ps((const float *)(res + 0x20)));
    const __m128 R0 = _mm_loadu_ps((const float *)rec), R1 = _mm_loadu_ps((const float *)(rec + 0x10));
    const __m128 R2 = _mm_loadu_ps((const float *)(rec + 0x20)), R3 = _mm_loadu_ps((const float *)(rec + 0x30));
    float wsum0;
    memcpy(&wsum0, rec + 0x44, 4);
    ACC(&k, W), ACC(&k, S), ACC(&k, T), ACC(&k, A), ACC(&k, R0), ACC(&k, R1), ACC(&k, R2), ACC(&k, R3);
    ACC(&k, _mm_set_ss(wsum0));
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
    /* the vector FMUL by the weight and FADD into the record, each lane two roundings, lane 3 too */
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
#else
    (void)res, (void)rec, (void)sincos, (void)w;
    return 0;
#endif
}
