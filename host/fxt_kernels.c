/* (longshot) HOS_NATIVE_FXTRIGGERS' kernels: see fxt_kernels.h. IEEE arithmetic only: no -ffast-math, no contraction. */
#include "fxt_kernels.h"
#include <string.h>
#if defined(__SSE2__) && !defined(FXT_NO_SSE2)
#include <emmintrin.h>
#define FXT_SSE2 1
#else
#include <math.h>
#define FXT_SSE2 0
#endif

#if defined(__FAST_MATH__)
#error "the effect trigger kernels must not be built with -ffast-math: they rely on IEEE arithmetic"
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

static inline uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

/* IEEE square root, rounded once (SQRTSS; plain C: sqrtf, which IEEE 754 requires to be the same) */
static inline float sqrt1(float x) {
#if FXT_SSE2
    return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x)));
#else
    return sqrtf(x);
#endif
}

/* FRSQRTE's table (the Arm pseudocode's RecipSqrtEstimate on 9 bits: the exponent's parity and the top eight fraction
   bits), made once; single precision, positive normal input only */
static uint8_t rsq_tab[512];
static int rsq_made;
static void rsq_make(void) {
    for (uint32_t idx = 0; idx < 512; idx++) {
        const uint32_t a = idx >= 256 ? 2 * (128 + ((idx & 0xff) >> 1)) + 1 : 2 * ((256 + idx) | 1);
        uint32_t lo = 512, hi = 1024;
        while (lo + 1 < hi) {
            const uint32_t mid = (lo + hi) / 2;
            if ((uint64_t)a * mid * mid < (UINT64_C(1) << 28)) lo = mid; else hi = mid;
        }
        rsq_tab[idx] = (uint8_t)(((lo + 1) / 2) & 255);
    }
    __atomic_store_n(&rsq_made, 1, __ATOMIC_RELEASE);   /* (two threads at once write the same bytes) */
}
static inline float frsqrte1(float x) {
    const uint32_t u = fb(x), e = u >> 23, f = u & 0x7fffffu;
    return bf((((380u - e) >> 1) << 23) | ((uint32_t)rsq_tab[((e & 1u) << 8) | (f >> 15)] << 15));
}
/* FRSQRTS: (3 - a*b) / 2 rounded once; exact in binary64 while a*b is in [1/8, 8] (else *bad) */
static inline float frsqrts1(float a, float b, unsigned *bad) {
    const double p = (double)a * (double)b;
    *bad |= !(p >= 0.125 && p <= 8.0);
    return (float)(3.0 - p) * 0.5f;
}

/* zero, or magnitude in [2^-31, 2^31) */
static inline unsigned in_class(uint32_t u) {
    const uint32_t a = u & 0x7fffffffu;
    return a == 0 || a - 0x30000000u < 0x1f000000u;
}

int fxt_mtx_8012ba70(const uint8_t *src, FxtMtxRegs *r) {
    static const uint8_t x_from[7] = {0x38, 0x28, 0x18, 0x30, 0x20, 0x10, 0x00};   /* x8..x14: the copy's loads */
    if (!__atomic_load_n(&rsq_made, __ATOMIC_ACQUIRE)) rsq_make();
    float m[4][4];
    uint32_t mu[3][4];
    memcpy(m, src, 64);
    memcpy(mu, src, 48);
    unsigned ok = 1, bad = 0;
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 4; k++) ok &= in_class(mu[i][k]);
    if (!ok) return 0;
    float L[3], S[3], unit[3][4], step[3] = {0.0f, 0.0f, 0.0f};
    for (int i = 0; i < 3; i++) {
        const float *a = m[i];
        const float q0 = a[0] * a[0], q1 = a[1] * a[1], q2 = a[2] * a[2], q3 = a[3] * a[3];   /* FMUL .4s */
        const float t0 = q2 + q0, t1 = q3 + q1;                                               /* EXT #8, FADD .2s */
        L[i] = t0 + t1;                                                                       /* FADDP */
        S[i] = sqrt1(L[i]);                                                                   /* FSQRT */
        if (S[i] > 0.0f) {                                                                    /* FCMP #0.0, B.GT */
            float e = frsqrte1(L[i]);
            float s = frsqrts1(e, L[i] * e, &bad);
            e = e * s;
            s = frsqrts1(e, L[i] * e, &bad);
            e = e * s;
            step[i] = s;
            for (int k = 0; k < 4; k++) unit[i][k] = a[k] * e;   /* (the BIC by FCMEQ L, 0 clears nothing: L > 0) */
        } else {
            for (int k = 0; k < 4; k++) unit[i][k] = 0.0f;       /* (MOVI: +0) */
        }
    }
    if (bad) return 0;
    for (int k = 0; k < 7; k++) memcpy(&r->x[k], src + x_from[k], 8);
    const uint32_t s0 = fb(S[0]), s1 = fb(S[1]), s2 = fb(S[2]);
    const int on0 = S[0] > 0.0f, on1 = S[1] > 0.0f, on2 = S[2] > 0.0f;
    uint32_t v[8][4], w[4][4];
    v[0][0] = s0, v[0][1] = s1, v[0][2] = s2, v[0][3] = 0;                 /* ZIP1, MOV v0.d[1] */
    v[1][0] = s2, v[1][1] = v[1][2] = v[1][3] = 0;                         /* MOVI d1, MOV v1.s[0] */
    for (int k = 0; k < 4; k++) v[2][k] = s1, v[4][k] = s2;                /* FSQRT .4s of the broadcast L */
    memcpy(v[3], m[3], 16);                                                /* LDR q3, [x0, #0xa0] */
    memcpy(v[5], unit[1], 16), memcpy(v[7], unit[0], 16), memcpy(w[0], unit[2], 16);
    for (int k = 0; k < 4; k++) v[6][k] = on2 ? 0 : fb(L[2]);              /* FCMEQ's mask (L > 0: clear), else L */
    for (int k = 0; k < 4; k++)                                            /* v17: the last FRSQRTS, the mask, or the first axis */
        w[1][k] = on2 ? fb(step[2]) : on1 ? fb(step[1]) : on0 ? 0 : mu[0][k];
    for (int k = 0; k < 4; k++) w[2][k] = fb(L[0]);                        /* v18 */
    memcpy(w[3], r->w[3], 16);
    if (on0)
        for (int k = 0; k < 4; k++) w[3][k] = fb(step[0]);                 /* v19 */
    memcpy(r->v, v, sizeof v), memcpy(r->w, w, sizeof w);
    r->nzcv = on2 ? 2u : 6u;                                               /* FCMP s4, #0.0: greater, or equal */
    memcpy(r->out, v[7], 16), memcpy(r->out + 0x10, v[5], 16), memcpy(r->out + 0x20, w[0], 16);
    memcpy(r->out + 0x30, v[3], 16), memcpy(r->out + 0x40, v[0], 16);
    return 1;
}
