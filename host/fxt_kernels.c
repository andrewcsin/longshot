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
static int rsq_made;   /* 0: unstarted, 1: being made, 2: ready */
static void rsq_make(void) {
    int expected = 0;
    if (!__atomic_compare_exchange_n(&rsq_made, &expected, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&rsq_made, __ATOMIC_ACQUIRE) != 2) { }
        return;
    }
    for (uint32_t idx = 0; idx < 512; idx++) {
        const uint32_t a = idx >= 256 ? 2 * (128 + ((idx & 0xff) >> 1)) + 1 : 2 * ((256 + idx) | 1);
        uint32_t lo = 512, hi = 1024;
        while (lo + 1 < hi) {
            const uint32_t mid = (lo + hi) / 2;
            if ((uint64_t)a * mid * mid < (UINT64_C(1) << 28)) lo = mid; else hi = mid;
        }
        rsq_tab[idx] = (uint8_t)(((lo + 1) / 2) & 255);
    }
    __atomic_store_n(&rsq_made, 2, __ATOMIC_RELEASE);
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
    if (__atomic_load_n(&rsq_made, __ATOMIC_ACQUIRE) != 2) rsq_make();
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

/* ---- f_806fe5f0: the routine's instructions in their order on a copy of its registers (fxt_kernels.h) ------------- */
#if defined(__FMA__) && !defined(FXT_NO_FMA)
#define FXT_FMA 1
#else
#define FXT_FMA 0
#endif

typedef struct { uint32_t V[25][4]; unsigned bad; } AngleK;
/* zero, or magnitude in [2^-63, 2^63) */
static inline unsigned out_of_r(uint32_t u) {
    const uint32_t a = u & 0x7fffffffu;
    return !(a == 0 || a - 0x20000000u < 0x3f000000u);
}
/* a scalar write clears the register's upper lanes */
static inline void ak_move(AngleK *k, int n, float f) { k->V[n][0] = fb(f), k->V[n][1] = k->V[n][2] = k->V[n][3] = 0; }
static inline void ak_set(AngleK *k, int n, float f) { ak_move(k, n, f), k->bad |= out_of_r(k->V[n][0]); }
static inline void ak_load(AngleK *k, int n, const uint8_t *p) {
    memcpy(&k->V[n][0], p, 4), k->V[n][1] = k->V[n][2] = k->V[n][3] = 0, k->bad |= out_of_r(k->V[n][0]);
}
static inline uint32_t flags_sub(uint32_t a, uint32_t b) {
    const uint32_t d = a - b;
    return (d >> 31) << 3 | (uint32_t)(d == 0) << 2 | (uint32_t)(a >= b) << 1 | ((a ^ b) & (a ^ d)) >> 31;
}
static inline void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static inline uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

int fxt_angle_806fe5f0(const uint8_t *pos, const uint8_t *mtx, const uint8_t *tab, uint64_t tab_addr, const uint8_t *eps,
                       uint64_t sp, uint32_t w2, uint32_t w3, uint32_t w4, uint32_t w5, FxtAngleRegs *r) {
#if !FXT_FMA
    (void)pos, (void)mtx, (void)tab, (void)tab_addr, (void)eps, (void)sp, (void)w2, (void)w3, (void)w4, (void)w5, (void)r;
    (void)ak_set, (void)ak_load, (void)flags_sub, (void)put32, (void)put64, (void)get32;
    return 0;
#else
#define S(n) bf(k.V[n][0])
#define W(n, e) ak_set(&k, n, (e))          /* a float result: tested */
#define M(n, e) ak_move(&k, n, (e))         /* a move, a negation, a select, a constant */
#define L(n, p) ak_load(&k, n, (p))         /* a float loaded: tested */
#define FMA(a, b, c) __builtin_fmaf((a), (b), (c))
    if (w4 > 2 || w5 > 2) return 0;         /* (other numbers index past the routine's own tables) */
    AngleK k;
    k.bad = 0;
    memcpy(k.V[0], r->v, sizeof r->v), memcpy(k.V[16], r->w, sizeof r->w);
    uint64_t x8, x9, x10, x11 = r->x[3];
    uint32_t nzcv;
    uint8_t fr[0x60];
    memcpy(fr, r->frame, sizeof fr);
    const uint64_t spf = sp - 0x60;         /* (SUB sp, sp, #0x60) */
    k.bad |= out_of_r(k.V[0][0]);           /* (s0, the argument: compared, then an operand) */
    /* 806fe5f0: the matrix's cofactors and its determinant */
    L(2, mtx + 0x24), L(3, mtx + 0x28);
    L(20, mtx + 0x10);
    L(18, mtx + 0x14), L(1, mtx + 0x18);
    W(5, -(S(3) * S(20)));
    L(19, mtx + 0x20);
    L(21, mtx), L(22, mtx + 4);
    W(4, -(S(1) * S(2)));
    L(6, mtx + 8);
    W(7, -(S(18) * S(19)));
    W(5, FMA(S(1), S(19), S(5)));
    W(4, FMA(S(18), S(3), S(4)));
    W(23, FMA(S(20), S(2), S(7)));
    W(5, S(22) * S(5));
    W(5, FMA(S(21), S(4), S(5)));
    W(5, FMA(S(6), S(23), S(5)));
    if (k.bad || S(5) == 0.0f) return 0;    /* (B.EQ: a zero determinant goes on with registers the caller left) */
    M(16, 1.0f);
    M(7, -S(1));
    W(24, S(16) / S(5));
    W(5, S(4) * S(24));
    W(4, -(S(6) * S(2)));
    W(4, FMA(S(22), S(3), S(4)));
    W(17, -(S(4) * S(24)));
    W(4, -(S(6) * S(18)));
    W(4, FMA(S(22), S(1), S(4)));
    W(16, S(4) * S(24));
    W(4, S(19) * S(7));
    W(7, -(S(6) * S(19)));
    W(4, FMA(S(20), S(3), S(4)));
    W(3, FMA(S(21), S(3), S(7)));
    W(7, S(3) * S(24));
    W(3, -(S(6) * S(20)));
    W(4, -(S(4) * S(24)));
    W(1, FMA(S(21), S(1), S(3)));
    W(3, -(S(22) * S(19)));
    W(2, FMA(S(21), S(2), S(3)));
    W(6, -(S(1) * S(24)));
    W(1, S(23) * S(24));
    W(3, -(S(2) * S(24)));
    W(2, -(S(22) * S(20)));
    L(22, mtx + 0x2c);
    W(2, FMA(S(21), S(18), S(2)));
    L(21, mtx + 0x1c);
    L(18, mtx + 0xc);
    W(2, S(2) * S(24));
    W(19, -(S(21) * S(17)));
    W(19, FMA(-S(5), S(18), S(19)));        /* FMSUB: s19 - s5 * s18 */
    W(20, FMA(-S(16), S(22), S(19)));
    W(19, -(S(21) * S(7)));
    W(21, -(S(21) * S(3)));
    W(19, FMA(-S(4), S(18), S(19)));
    W(18, FMA(-S(1), S(18), S(21)));
    W(19, FMA(-S(6), S(22), S(19)));
    W(18, FMA(-S(2), S(22), S(18)));
    /* 806fe6cc: the position through the inverse */
    L(21, pos), L(22, pos + 4);
    L(23, pos + 8);
    W(17, S(17) * S(22));
    W(7, S(7) * S(22));
    W(3, S(3) * S(22));
    W(5, FMA(S(5), S(21), S(17)));
    W(4, FMA(S(4), S(21), S(7)));
    W(1, FMA(S(1), S(21), S(3)));
    W(5, FMA(S(16), S(23), S(5)));
    W(4, FMA(S(6), S(23), S(4)));
    W(1, FMA(S(2), S(23), S(1)));
    W(5, S(20) + S(5));
    W(4, S(19) + S(4));
    W(2, S(18) + S(1));
    if (k.bad) return 0;                    /* (no NaN from here: the B.VS to "answer 0" is not taken) */
    put32(fr + 0x50, k.V[5][0]), put32(fr + 0x54, k.V[4][0]), put32(fr + 0x58, k.V[2][0]);
    /* 806fe730: the unit axes on the frame, axis w4 */
    put64(fr + 0x38, 0), put64(fr + 0x40, 0), put64(fr + 0x30, 0);
    put64(fr + 0x48, UINT64_C(0x3f80000000000000));
    put32(fr + 0x2c, 0x3f800000u), put32(fr + 0x3c, 0x3f800000u);
    x10 = spf + 0x2c;
    const uint8_t *ax = fr + 0x2c + 12 * w4;
    L(7, ax + 8);
    L(3, ax), L(6, ax + 4);
    W(1, S(4) * S(6));
    W(16, -(S(6) * S(2)));
    W(16, FMA(S(4), S(7), S(16)));
    W(1, FMA(S(5), S(3), S(1)));
    W(1, FMA(S(2), S(7), S(1)));
    W(7, -(S(7) * S(5)));
    W(2, FMA(S(2), S(3), S(7)));
    W(3, -(S(3) * S(4)));
    memset(k.V[4], 0, 16);                  /* MOVI d4, #0 */
    W(3, FMA(S(5), S(6), S(3)));
    W(2, S(2) * S(2));
    W(2, FMA(S(16), S(16), S(2)));
    W(3, FMA(S(3), S(3), S(2)));
    W(2, sqrt1(S(3)));
    if (k.bad) return 0;
    const int both0 = S(3) == 0.0f && S(1) == 0.0f;   /* FCMP s3, #0.0; FCCMP s1, s4, #0, eq; CSET w9, eq */
    x8 = 0, x9 = (uint64_t)both0;
    if (!both0) {
        /* 806fe7b4: neither is infinite (the class); the quadrant, then the table */
        uint32_t w10 = 0;
        int kind;                           /* 0: base + part; 1: w10 - base - part; 2: base + w10 + part */
        if (S(1) < 0.0f) {                  /* 806fe8fc */
            M(1, -S(1));
            if (S(2) <= S(1)) { W(1, S(2) / S(1)), w10 = 0x80000000u, kind = 1; }     /* 806fea94 */
            else { W(1, S(1) / S(2)), w10 = 0x40000000u, kind = 2; }                  /* 806fe910 */
        } else if (S(1) < S(2)) {           /* 806fe87c */
            W(1, S(1) / S(2)), w10 = 0x40000000u, kind = 1;
        } else {                            /* 806fe7f0 */
            W(1, S(2) / S(1)), kind = 0;
        }
        if (kind) x10 = w10;
        k.V[2][0] = k.V[2][1] = 0x43000000u, k.V[2][2] = k.V[2][3] = 0;   /* MOVI v2.2s: 128.0 */
        if (k.bad || !(S(1) >= 0.0f && S(1) <= 1.0f)) return 0;
        W(2, S(1) * S(2));
        const int32_t row = (int32_t)(S(1) * 128.0f);        /* FCVTZS w8, s1, #7 (exact: a power of two times s1) */
        k.V[1][0] = (uint32_t)(int32_t)S(2), k.V[1][1] = k.V[1][2] = k.V[1][3] = 0;   /* FCVTZS s1, s2 */
        const uint8_t *e = tab + 8 * (uint32_t)row;
        uint32_t w9 = get32(e);
        M(1, (float)(int32_t)k.V[1][0]);    /* SCVTF (a small integer: exact) */
        W(1, S(2) - S(1));
        L(2, e + 4);
        W(1, S(2) * S(1));
        if (k.bad || !(S(1) >= 0.0f && S(1) < 4294967296.0f)) return 0;
        uint32_t w8 = (uint32_t)(uint64_t)S(1);              /* FCVTZU */
        if (kind == 0) w8 = w9 + w8;
        else if (kind == 1) w9 = w10 - w9, w8 = w9 - w8;
        else w9 = w9 + w10, w8 = w9 + w8;
        /* 806fe82c: the angle's magnitude */
        if (w8 >= 0x80000001u) w8 = 0u - w8;
        x8 = w8, x9 = 0x80000001u;
    }
    (void)tab_addr;                         /* (x8 and x9 hold the table's addresses only between instructions) */
    /* 806fe838 */
    M(1, 1.0f);
    if (S(0) < 1.0f && w5 != w4) {
        /* 806fe97c: the third axis's number from a table on the frame, then the spread */
        put64(fr + 0x18, 0), put64(fr + 0x20, 0);
        L(1, fr + 0x50 + 4 * w5);
        put32(fr + 0x28, 2);
        put64(fr + 8, 0), put64(fr + 0x10, UINT64_C(0x200000001));
        put32(fr + 0xc, 2);
        x11 = spf + 8;
        put32(fr + 0x18, 1), put32(fr + 0x20, 1);
        x10 = (uint64_t)(int64_t)(int32_t)get32(fr + 8 + 12 * w4 + 4 * w5);
        M(2, -S(1));
        M(1, S(1) < 0.0f ? S(2) : S(1));
        L(2, fr + 0x50 + 4 * x10);
        x9 = 0x83e60000u;
        L(4, eps);
        M(3, -S(2));
        M(2, S(2) < 0.0f ? S(3) : S(2));
        W(3, S(1) * S(1));
        W(3, FMA(S(2), S(2), S(3)));
        W(3, sqrt1(S(3)));
        if (k.bad) return 0;
        if (S(3) <= S(4)) {
            memset(k.V[1], 0, 16);          /* 806feb08: MOVI d1, #0 */
        } else {
            x9 = 0x7f800000u;
            k.V[4][0] = 0x7f800000u, k.V[4][1] = k.V[4][2] = k.V[4][3] = 0;
            M(2, 1.0f);                     /* (s3 is not infinite: the class) */
            W(2, S(2) / S(3));
            W(1, S(1) * S(2));
        }
        M(2, 1.0f);
        W(3, S(2) - S(0));
        W(1, S(2) - S(1));
        W(0, FMA(S(3), S(1), S(0)));
        if (k.bad) return 0;
        if (S(0) == 0.0f) {                 /* 806fea44: the answer 0 */
            nzcv = 6;
            memset(k.V[0], 0, 16);
            goto done;
        }
        W(1, (float)(uint32_t)x8);          /* UCVTF */
        W(0, S(1) / S(0));
        k.V[1][0] = k.V[1][1] = 0x4f000000u, k.V[1][2] = k.V[1][3] = 0;   /* MOVI v1.2s: 2^31 */
        if (k.bad || !(S(0) >= 0.0f)) return 0;
        M(0, S(0) > S(1) ? S(1) : S(0));
        x8 = (uint32_t)(uint64_t)S(0);      /* FCVTZU (at most 2^31) */
    }
    /* 806fe84c: the answer between the limits */
    {
        const uint32_t w8 = (uint32_t)x8, w9 = w8 - w2;
        x9 = w9;
        nzcv = flags_sub(w8, w2);
        if (w8 <= w2) {
            memset(k.V[0], 0, 16);
        } else {
            nzcv = flags_sub(w8, w3);
            if (w8 >= w3) {
                M(0, 1.0f);
            } else {
                x8 = (uint32_t)(w3 - w2);
                W(0, (float)w9);
                W(1, (float)(uint32_t)x8);
                W(0, S(0) / S(1));
            }
        }
    }
done:
    if (k.bad) return 0;
    r->x[0] = x8, r->x[1] = x9, r->x[2] = x10, r->x[3] = x11;
    memcpy(r->v, k.V[0], sizeof r->v), memcpy(r->w, k.V[16], sizeof r->w);
    r->nzcv = nzcv;
    memcpy(r->frame, fr, sizeof fr);
    return 1;
#undef S
#undef W
#undef M
#undef L
#undef FMA
#endif
}
