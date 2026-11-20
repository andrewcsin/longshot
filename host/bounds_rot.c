/* (longshot) The transform history's rotation step (inside f_80021ca0) on host code, bit for bit. See bounds_kernels.h;
   the splice is host/oot_bounds.c (HOS_NATIVE_BOUNDS) at the lifted label L_800232c0.

   What the game does there (0x800232c0 .. 0x80023870 / 0x80023890 and the branch blocks at 0x80024bdc .. 0x80024cc4,
   0x8002527c .. 0x800252d4, 0x8002587c, 0x8002683c, 0x80026848, 0x80028234), read from the game's code: the
   rotation parts of two 3x4 float matrices, A = the previous transform (in s0, s1, s2 / s3, s4, s5 / s6, s7, s16,
   loaded from [x24+0x80 ..]) and B = the latest (s19, s20, s21 / s22, s23, s15 / s13, s14, s12, from [x24+0xb0 ..]),
   each turned into a quaternion in binary64 by the trace method (four cases by the largest of (1 + trace) / 4 and
   the diagonal terms, FSQRT, 0.25 / root, sums and differences of the off-diagonal terms), then the relative
   rotation q = qB * conj(qA) (FMUL / FMADD / FMSUB, fused), its normalisation (|q|^2 by FMADD, FSQRT, 1 / |q|, a
   tiny-norm path that skips it), the sign making w >= 0 (w and the axis negated), the axis normalised (or zero), and
   then: w > 1 -> the angle 2 pi; w < -1 -> 0; else on to the library's acos at 0x80023870 (left to the lifted code).
   Before the maths, it stores s8 at [sp+0x104] and s11, s10 at [sp+0xe8]; it reloads s15 from [sp+0x10c] and s11
   from [sp+0xe8], s17 from [x24+0xdc] (NaN-checked first: a NaN goes to the game's error report).
   This kernel computes the same values, every register the stretch writes along the path it takes (d0-d17, d24-d27
   as binary64 with the vector register's upper half cleared, s11 / s15 / s17 reloaded, x8-x10), NZCV of its last
   FCMP, and the three words it stores; it answers only on the paths that end at 0x80023870 or 0x80023890, and only
   when every operation passes the lift's FPX1 keep rule (a64_suyu.h, binary64) or, for a fused multiply-add, is an
   exact zero proven by magnitudes (each operand zero or of magnitude at least 2^-480: then a zero result is the exact
   value, both IEEE and Arm give +0 for opposite signs and no flag). Then Arm raises no flag but IXC (already set).
   The paths to the game's error report, a NaN root (the library sqrt), an infinite or tiny norm (0x80028240,
   0x80028390, 0x800283cc) are declined: the lifted code runs from the label as before. Needs a hardware FMA (FMA3
   or AArch64): without it every call is declined. */
#include "bounds_kernels.h"
#include <float.h>
#include <string.h>

#if defined(__FAST_MATH__) || (defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0)
#error "bounds_rot.c needs IEEE binary64 arithmetic (no -ffast-math, FLT_EVAL_METHOD 0)"
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif
#if defined(__FMA__) || defined(__aarch64__)
#define ROT_FMA 1
#else
#define ROT_FMA 0
#endif
#if defined(__GNUC__) || defined(__clang__)
#define RI static inline __attribute__((always_inline))
#else
#define RI static inline
#endif

RI uint64_t db(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
RI double bd(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
RI float fs(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

#define A64(x) ((x) & UINT64_C(0x7fffffffffffffff))
#define FIN(t) (A64(t) < UINT64_C(0x7ff0000000000000))
#define BIG(t) (A64(t) - UINT64_C(0x0010000000000001) < UINT64_C(0x7fdfffffffffffff))
#define ZERO(x) (A64(x) == 0)
#define SUBN(x) ((((uint64_t)(x) << 1) - 1u) < UINT64_C(0x001fffffffffffff))
#define TINY(x) (A64(x) != 0 && A64(x) < UINT64_C(0x21f0000000000000))   /* nonzero below 2^-480 */

typedef struct Rot {
    int fz, ok;
} Rot;

RI double r_add(Rot *r, double a, double b) {
    const double t = a + b;
    const uint64_t T = db(t), A = db(a), B = db(b);
    r->ok &= FIN(T) && (!r->fz || (!SUBN(A) && !SUBN(B) && (BIG(T) || ZERO(T))));
    return t;
}
RI double r_sub(Rot *r, double a, double b) {
    const double t = a - b;
    const uint64_t T = db(t), A = db(a), B = db(b);
    r->ok &= FIN(T) && (!r->fz || (!SUBN(A) && !SUBN(B) && (BIG(T) || ZERO(T))));
    return t;
}
RI double r_mul(Rot *r, double a, double b) {
    const double t = a * b;
    const uint64_t T = db(t), A = db(a), B = db(b);
    r->ok &= (BIG(T) || ((ZERO(A) || ZERO(B)) && FIN(T))) && (!r->fz || (!SUBN(A) && !SUBN(B)));
    return t;
}
RI double r_nmul(Rot *r, double a, double b) { return -r_mul(r, a, b); }   /* FNMUL: the product negated */
/* FMADD d = a * b + c, one rounding; FMSUB d = c - a * b = fma(-a, b, c) */
RI double r_fma(Rot *r, double a, double b, double c) {
#if ROT_FMA
    const double t = __builtin_fma(a, b, c);
#else
    const double t = 0.0;
    r->ok = 0;
#endif
    const uint64_t T = db(t), A = db(a), B = db(b), C = db(c);
    const int keep = BIG(T) || ((ZERO(A) || ZERO(B)) && FIN(T)) ||
                     (ZERO(T) && !TINY(A) && !TINY(B) && !TINY(C) && FIN(A) && FIN(B) && FIN(C));   /* exact zero */
    r->ok &= keep && (!r->fz || (!SUBN(A) && !SUBN(B) && !SUBN(C)));
    return t;
}
RI double r_div(Rot *r, double a, double b) {
    const double t = a / b;
    const uint64_t T = db(t), A = db(a), B = db(b);
    r->ok &= (BIG(T) || (ZERO(A) && FIN(T))) && !ZERO(B) && (!r->fz || (!SUBN(A) && !SUBN(B)));
    return t;
}
/* FSQRT: the game tests the root for NaN itself (a NaN goes to the library sqrt): declined there */
RI double r_sqrt(Rot *r, double a) {
    const uint64_t A = db(a);
    r->ok &= !(A >> 63) || ZERO(A);
    const double t = __builtin_sqrt(a);
    r->ok &= (BIG(db(t)) || ZERO(A)) && FIN(A) && (!r->fz || !SUBN(A));
    return t;
}
/* FCVT d, s: exact; under FZ a subnormal input is flushed (IDC): declined */
RI double r_cvt(Rot *r, uint32_t s) {
    r->ok &= !r->fz || ((uint32_t)((s << 1) - 1u) >= 0x00ffffffu);
    r->ok &= (s & 0x7f800000u) != 0x7f800000u || !(s & 0x7fffffu);   /* (no NaN: the game tested them) */
    return (double)fs(s);
}
/* FCMP: NZCV (no NaN in the class) */
RI uint32_t r_cmp(double a, double b) { return a == b ? 0x6u : a < b ? 0x8u : 0x2u; }
#define LE(f) (((f) & 4) || (((f) >> 3) != (((f) & 1))))   /* Z or N != V */
#define GT(f) (!((f) & 4) && (((f) >> 3) == ((f) & 1)))
#define MI(f) ((f) >> 3)
#define PL(f) (!((f) >> 3))
#define LS(f) (!((f) & 2) || ((f) & 4))                    /* C clear or Z */
#define EQ(f) ((f) & 4)

int bounds_rot_80021ca0(BoundsRot *b) {
    Rot r = {b->fz, 1};
    const uint32_t *s = b->s;   /* the low words of v0..v31 at the label */
    b->exit = 0;
    if (b->w9 & 1) return b->why = BOUNDS_PATH, 0;   /* (800232c0: tbnz w9 -> the error report) */
    const uint32_t s17 = b->x24_dc;
    if ((s17 & 0x7f800000u) == 0x7f800000u && (s17 & 0x7fffffu)) return b->why = BOUNDS_PATH, 0;   /* (b.vs: the error report) */
    uint32_t f = 0;
    double d0, d1, d2, d3, d4, d5, d6, d7, d8, d9, d10, d11, d12, d13, d14, d15, d16, d17, d24, d25, d26, d27;
    uint64_t x10 = 0;
    /* ---- qA ---- */
    d0 = r_cvt(&r, s[0]);
    d9 = 0.25;
    d17 = r_cvt(&r, s[1]);
    d1 = r_cvt(&r, s[4]);
    d27 = r_cvt(&r, s[5]);
    d5 = r_add(&r, d0, d1);
    d4 = r_cvt(&r, s[16]);
    d1 = r_add(&r, d1, d4);
    d0 = r_add(&r, d0, d4);
    d25 = r_cvt(&r, s[2]);
    d2 = r_add(&r, d5, d4);
    d24 = r_cvt(&r, s[3]);
    d3 = 1.0;
    d2 = r_add(&r, d2, d3);
    d2 = r_mul(&r, d2, d9);
    d26 = r_cvt(&r, s[6]);
    d6 = -0.5;
    d7 = r_cvt(&r, s[7]);
    d3 = r_fma(&r, d1, d6, d2);
    d1 = r_fma(&r, d0, d6, d2);
    d0 = r_fma(&r, d5, d6, d2);
    if (!r.ok) goto declined;
    f = r_cmp(d2, d3);
    if (LE(f)) {   /* 80024bdc */
        f = r_cmp(d3, d1);
        if (LE(f)) goto a_c28;
        f = r_cmp(d3, d0);
        if (LE(f)) goto a_27c;
        d10 = r_sqrt(&r, d3);
        d0 = r_div(&r, d9, d10);
        d1 = r_sub(&r, d7, d27);
        d6 = 0.25;
        d8 = r_mul(&r, d1, d0);
        d1 = r_add(&r, d17, d24);
        d9 = r_mul(&r, d1, d0);
        d1 = r_add(&r, d25, d26);
        d11 = r_mul(&r, d1, d0);   /* (8002337c) */
        goto b_start;
    }
    f = r_cmp(d2, d1);
    if (LE(f)) {
    a_c28:   /* 80024c28 */
        f = r_cmp(d1, d0);
        if (LE(f)) goto a_27c;
        d9 = r_sqrt(&r, d1);
        d6 = 0.25;
        d1 = r_sub(&r, d25, d26);
        d0 = r_div(&r, d6, d9);
        d8 = r_mul(&r, d1, d0);
        d1 = r_add(&r, d27, d7);
        d11 = r_mul(&r, d1, d0);
        d1 = r_add(&r, d17, d24);
        d10 = r_mul(&r, d1, d0);
        goto b_start;
    }
    f = r_cmp(d2, d0);
    if (LE(f)) {
    a_27c:   /* 8002527c */
        d11 = r_sqrt(&r, d0);
        d0 = r_div(&r, d9, d11);
        d1 = r_sub(&r, d24, d17);
        d6 = 0.25;
        d8 = r_mul(&r, d1, d0);
        d1 = r_add(&r, d25, d26);
        d10 = r_mul(&r, d1, d0);
        d1 = r_add(&r, d27, d7);
        d9 = r_mul(&r, d1, d0);
        goto b_start;
    }
    d8 = r_sqrt(&r, d2);
    d0 = r_div(&r, d9, d8);
    d1 = r_sub(&r, d7, d27);
    d6 = 0.25;
    d10 = r_mul(&r, d1, d0);
    d1 = r_sub(&r, d25, d26);
    d9 = r_mul(&r, d1, d0);
    d1 = r_sub(&r, d24, d17);
    d11 = r_mul(&r, d1, d0);
b_start:   /* ---- qB (80023380) ---- */
    if (!r.ok) goto declined;
    d0 = r_cvt(&r, s[19]);
    d4 = 1.0;
    d1 = r_cvt(&r, s[23]);
    d5 = r_add(&r, d0, d1);
    d3 = r_cvt(&r, s[12]);
    d1 = r_add(&r, d1, d3);
    d0 = r_add(&r, d0, d3);
    d7 = r_cvt(&r, s[20]);
    d17 = r_cvt(&r, s[21]);
    d12 = 0.25;
    d2 = r_add(&r, d5, d3);
    d16 = r_cvt(&r, s[22]);
    d15 = r_cvt(&r, s[15]);
    d2 = r_add(&r, d2, d4);
    d2 = r_mul(&r, d2, d6);
    d6 = -0.5;
    d13 = r_cvt(&r, s[13]);
    d14 = r_cvt(&r, s[14]);
    d4 = r_fma(&r, d1, d6, d2);
    d0 = r_fma(&r, d0, d6, d2);
    d1 = r_fma(&r, d5, d6, d2);
    if (!r.ok) goto declined;
    f = r_cmp(d2, d4);
    if (LE(f)) {   /* 80024c60 */
        f = r_cmp(d4, d0);
        if (LE(f)) goto b_c94;
        f = r_cmp(d4, d1);
        if (LE(f)) goto b_2ac;
        d3 = r_sqrt(&r, d4);
        d0 = r_div(&r, d12, d3);
        d1 = r_sub(&r, d14, d15);
        d2 = r_add(&r, d7, d16);
        d4 = r_add(&r, d17, d13);
        d1 = r_mul(&r, d1, d0);
        goto b_40c;
    }
    f = r_cmp(d2, d0);
    if (LE(f)) {
    b_c94:   /* 80024c94 */
        f = r_cmp(d0, d1);
        if (LE(f)) goto b_2ac;
        d2 = r_sqrt(&r, d0);
        d3 = r_div(&r, d12, d2);
        d0 = r_sub(&r, d17, d13);
        d4 = r_add(&r, d7, d16);
        d1 = r_mul(&r, d0, d3);
        d0 = r_add(&r, d15, d14);
        d0 = r_mul(&r, d0, d3);
        d3 = r_mul(&r, d4, d3);
        goto b_414;
    }
    f = r_cmp(d2, d1);
    if (LE(f)) {
    b_2ac:   /* 800252ac */
        d0 = r_sqrt(&r, d1);
        d2 = r_div(&r, d12, d0);
        d1 = r_sub(&r, d16, d7);
        d3 = r_add(&r, d17, d13);
        d4 = r_add(&r, d15, d14);
        d1 = r_mul(&r, d1, d2);
        d3 = r_mul(&r, d3, d2);
        d2 = r_mul(&r, d4, d2);
        goto b_414;
    }
    d1 = r_sqrt(&r, d2);
    d0 = r_div(&r, d12, d1);
    d2 = r_sub(&r, d14, d15);
    d4 = r_sub(&r, d16, d7);
    d3 = r_mul(&r, d2, d0);
    d2 = r_sub(&r, d17, d13);
b_40c:   /* 8002340c */
    d2 = r_mul(&r, d2, d0);
    d0 = r_mul(&r, d4, d0);
b_414:   /* 80023414 */
    d4 = r_mul(&r, d3, d3);
    x10 = UINT64_C(0x3cb0000000000000);
    d15 = (double)0; /* (placeholder: s15 is reloaded below as a word) */
    d5 = bd(x10);
    d4 = r_fma(&r, d1, d1, d4);
    d4 = r_fma(&r, d2, d2, d4);
    d4 = r_fma(&r, d0, d0, d4);
    if (!r.ok) goto declined;
    f = r_cmp(d4, d5);
    if (LE(f)) {   /* 80023714: unit enough, negated as it is */
        d4 = -d3, d5 = -d2, d6 = -d0;
    } else {
        d5 = 1.0;
        d6 = r_div(&r, d5, d4);
        d1 = r_mul(&r, d1, d6);
        d4 = r_nmul(&r, d3, d6);
        d5 = r_nmul(&r, d2, d6);
        d6 = r_nmul(&r, d0, d6);
    }
    /* 80023720: q = qB * conj(qA) */
    d2 = r_mul(&r, d10, d1);
    d0 = r_nmul(&r, d4, d10);
    d0 = r_fma(&r, d8, d1, d0);
    d2 = r_fma(&r, d8, d4, d2);
    d0 = r_fma(&r, -d9, d5, d0);
    d2 = r_fma(&r, d9, d6, d2);
    d0 = r_fma(&r, -d11, d6, d0);
    d3 = r_fma(&r, -d11, d5, d2);
    d2 = r_nmul(&r, d6, d10);
    d2 = r_fma(&r, d8, d5, d2);
    d5 = r_mul(&r, d10, d5);
    d2 = r_fma(&r, d9, d1, d2);
    d5 = r_fma(&r, d8, d6, d5);
    d2 = r_fma(&r, d11, d4, d2);
    d4 = r_fma(&r, -d9, d4, d5);
    x10 = UINT64_C(0x83ca3000);
    d5 = bd(b->eps);
    d1 = r_fma(&r, d11, d1, d4);
    d4 = r_mul(&r, d3, d3);
    d4 = r_fma(&r, d0, d0, d4);
    d4 = r_fma(&r, d2, d2, d4);
    d4 = r_fma(&r, d1, d1, d4);
    d4 = r_sqrt(&r, d4);
    if (!r.ok) goto declined;
    f = r_cmp(d4, d5);
    if (LS(f)) {   /* 80028234: no normalisation */
        d11 = (double)0;   /* (s11 reloaded below) */
        d6 = 1.0;
    } else {
        x10 = UINT64_C(0x7ff0000000000000);
        d6 = bd(x10);
        f = r_cmp(d4, d6);
        d6 = 1.0;
        if (EQ(f)) goto declined_inf;   /* 80028240 */
        d4 = r_div(&r, d6, d4);   /* 8002379c */
        d0 = r_mul(&r, d0, d4);
        d3 = r_mul(&r, d3, d4);
        d2 = r_mul(&r, d2, d4);
        d1 = r_mul(&r, d1, d4);
    }
    /* 800237b0 */
    if (!r.ok) goto declined;
    f = r_cmp(d0, 0.0);
    if (!PL(f)) {   /* w < 0: everything negated */
        d4 = r_mul(&r, d2, d2);
        d4 = r_fma(&r, d3, d3, d4);
        d4 = r_fma(&r, d1, d1, d4);
        d4 = r_sqrt(&r, d4);
        if (!r.ok) goto declined;
        f = r_cmp(d4, d5);
        if (LS(f)) {   /* 8002587c */
            d8 = 0.0, d3 = 1.0, d9 = 0.0, d10 = 0.0;
        } else {
            x10 = UINT64_C(0x7ff0000000000000);
            d5 = bd(x10);
            f = r_cmp(d4, d5);
            if (EQ(f)) goto declined_inf;   /* 80028390 */
            d4 = r_div(&r, d6, d4);
            d3 = -d3, d2 = -d2, d1 = -d1;
            d8 = r_mul(&r, d4, d3);
            d9 = r_mul(&r, d4, d2);
            d10 = r_mul(&r, d4, d1);
            d3 = 1.0;
        }
        /* 80023800 */
        f = r_cmp(d0, d3);
        if (GT(f)) {   /* 8002683c */
            x10 = UINT64_C(0x83ca3000);
            d4 = bd(b->two_pi);
            b->exit = 2;
        } else {
            d1 = -1.0;
            f = r_cmp(d0, d1);
            if (MI(f)) {   /* 80026848 */
                d4 = 0.0;
                b->exit = 2;
            } else {
                d0 = -d0;
                b->exit = 1;
            }
        }
    } else {   /* 8002381c */
        d4 = r_mul(&r, d2, d2);
        d7 = 1.0;
        d8 = 0.0, d9 = 0.0, d10 = 0.0;
        d4 = r_fma(&r, d3, d3, d4);
        d4 = r_fma(&r, d1, d1, d4);
        d6 = r_sqrt(&r, d4);
        d4 = 0.0;
        if (!r.ok) goto declined;
        f = r_cmp(d6, d5);
        if (!LS(f)) {
            x10 = UINT64_C(0x7ff0000000000000);
            d5 = bd(x10);
            f = r_cmp(d6, d5);
            if (EQ(f)) goto declined_inf;   /* 800283cc */
            d5 = r_div(&r, d7, d6);
            d8 = r_mul(&r, d3, d5);
            d9 = r_mul(&r, d2, d5);
            d10 = r_mul(&r, d1, d5);
        }
        /* 80023868 */
        f = r_cmp(d0, d7);
        b->exit = GT(f) ? 2 : 1;
    }
    if (!r.ok) goto declined;
    /* the registers as the stretch leaves them (binary64 in the low half, the upper half cleared by the scalar writes) */
    {
        double v[32];
        uint32_t written = 0;
#define W(n, val) (v[n] = (val), written |= 1u << (n))
        W(0, d0), W(1, d1), W(2, d2), W(3, d3), W(4, d4), W(5, d5), W(6, d6), W(7, d7), W(8, d8), W(9, d9), W(10, d10);
        W(12, d12), W(13, d13), W(14, d14), W(16, d16), W(17, d17), W(24, d24), W(25, d25), W(26, d26), W(27, d27);
#undef W
        for (int k = 0; k < 32; k++) b->d[k] = (written >> k & 1) ? db(v[k]) : 0;
        b->d[11] = s[11];        /* (ldr s11, [sp, #0xe8]: the s11 the stretch stored there) */
        b->d[15] = b->sp_10c;    /* (ldr s15, [sp, #0x10c]) */
        written |= 1u << 11 | 1u << 15;
        b->written = written;
        (void)d11, (void)d15;
    }
    b->x8 = 0x3ba3d70au, b->x9 = 0x3cf5c28fu, b->x10 = x10, b->nzcv = f;
    b->why = BOUNDS_OK;
    return 1;
declined_inf:
    r.ok = 0;
declined:
    b->exit = 0;
    b->why = BOUNDS_CLASS;
    return 0;
}
