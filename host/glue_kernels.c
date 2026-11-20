/* (longshot) The physics glue's leaf routines on host code, bit for bit: see glue_kernels.h for what each is and the
   proof rule. Each kernel below is the routine's instructions in order, one statement each (the Arm instruction is in
   the comment where it is not plain), on 128-bit register values held in locals; the registers are copied out only
   once the call is known to be done. Plain C (no float contraction, FLT_EVAL_METHOD 0: SSE on x86-64); any IEEE host
   gives the same bits under the rule, so there is no vector code to choose at build time. */
#include "glue_kernels.h"
#include <string.h>

#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#define GI static inline __attribute__((always_inline))   /* (the helpers: each one an instruction, always inlined) */

typedef union GQ {   /* one 128-bit register: four singles or two doubles, as bits */
    uint32_t s[4];
    uint64_t d[2];
} GQ;

GI float f32(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
GI uint32_t b32(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
GI double f64(uint64_t b) { double f; memcpy(&f, &b, 8); return f; }
GI uint64_t b64(double f) { uint64_t b; memcpy(&b, &f, 8); return b; }
GI uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
GI uint64_t ld64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
GI void st64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
GI GQ ldq(const uint8_t *p) { GQ q; memcpy(q.s, p, 16); return q; }

/* the rule: 1 when the operand is outside the proven class (not zero and |x| outside [2^-63, 2^63)) */
GI unsigned bad32(uint32_t b) { return (b & 0x7fffffffu) != 0 && (((b >> 23) & 0xffu) - 64u) >= 126u; }
GI unsigned bad64(uint64_t b) {
    return (b << 1) != 0 && (unsigned)(((b >> 52) & 0x7ffu) - 960u) >= 126u;
}
/* a comparison's operand: 1 when NaN or subnormal (the only values for which a comparison can raise a flag or FZ can
   change its result) */
GI unsigned badcmp32(uint32_t b) {
    const uint32_t e = (b >> 23) & 0xffu, f = b & 0x7fffffu;
    return (e == 0xffu || e == 0) && f != 0;
}

GI GQ zero(void) { GQ q = {{0, 0, 0, 0}}; return q; }
GI GQ scal(uint32_t a) { GQ q = {{a, 0, 0, 0}}; return q; }          /* a scalar write: the rest cleared */
GI GQ dreg(uint64_t a) { GQ q; q.d[0] = a, q.d[1] = 0; return q; }   /* a d-register write */
GI GQ dup2(uint32_t a) { GQ q = {{a, a, 0, 0}}; return q; }          /* dup .2s */
GI GQ dup4(uint32_t a) { GQ q = {{a, a, a, a}}; return q; }          /* dup .4s */
GI GQ zip1_2(GQ a, GQ b) { GQ q = {{a.s[0], b.s[0], 0, 0}}; return q; }
GI GQ ext16(GQ a, GQ b, int k) {   /* ext .16b by k lanes of 4 bytes: (a.s[k..3], b.s[0..k-1]) */
    GQ q;
    for (int i = 0; i < 4; i++) q.s[i] = i + k < 4 ? a.s[i + k] : b.s[i + k - 4];
    return q;
}
GI GQ ext8(GQ a, GQ b) { GQ q = {{a.s[1], b.s[0], 0, 0}}; return q; }   /* ext .8b by 4 bytes */

/* float operations, each checking its operands into *bad */
GI uint32_t add1(uint32_t a, uint32_t b, unsigned *bad) { *bad |= bad32(a) | bad32(b); return b32(f32(a) + f32(b)); }
GI uint32_t sub1(uint32_t a, uint32_t b, unsigned *bad) { *bad |= bad32(a) | bad32(b); return b32(f32(a) - f32(b)); }
GI uint32_t mul1(uint32_t a, uint32_t b, unsigned *bad) { *bad |= bad32(a) | bad32(b); return b32(f32(a) * f32(b)); }
GI uint32_t div1(uint32_t a, uint32_t b, unsigned *bad) { *bad |= bad32(a) | bad32(b); return b32(f32(a) / f32(b)); }
GI uint32_t sqrt1(uint32_t a, unsigned *bad) { *bad |= bad32(a) | (a >> 31); return b32(__builtin_sqrtf(f32(a))); }
GI GQ mul2(GQ a, GQ b, unsigned *bad) { GQ q = {{mul1(a.s[0], b.s[0], bad), mul1(a.s[1], b.s[1], bad), 0, 0}}; return q; }
GI GQ add2(GQ a, GQ b, unsigned *bad) { GQ q = {{add1(a.s[0], b.s[0], bad), add1(a.s[1], b.s[1], bad), 0, 0}}; return q; }
GI GQ sub2(GQ a, GQ b, unsigned *bad) { GQ q = {{sub1(a.s[0], b.s[0], bad), sub1(a.s[1], b.s[1], bad), 0, 0}}; return q; }
GI GQ add4(GQ a, GQ b, unsigned *bad) {
    GQ q;
    for (int i = 0; i < 4; i++) q.s[i] = add1(a.s[i], b.s[i], bad);
    return q;
}
GI GQ sub4(GQ a, GQ b, unsigned *bad) {
    GQ q;
    for (int i = 0; i < 4; i++) q.s[i] = sub1(a.s[i], b.s[i], bad);
    return q;
}
GI GQ mul4(GQ a, GQ b, unsigned *bad) {
    GQ q;
    for (int i = 0; i < 4; i++) q.s[i] = mul1(a.s[i], b.s[i], bad);
    return q;
}
GI GQ mul4e(GQ a, uint32_t e, unsigned *bad) {   /* fmul .4s by element */
    GQ q;
    for (int i = 0; i < 4; i++) q.s[i] = mul1(a.s[i], e, bad);
    return q;
}
GI GQ div4(GQ a, GQ b, unsigned *bad) {
    GQ q;
    for (int i = 0; i < 4; i++) q.s[i] = div1(a.s[i], b.s[i], bad);
    return q;
}
/* The same operations on whole vectors, the rule's check of all four lanes kept in a vector accumulator (*vb, a lane
   set to ~0 where an operand of that lane is outside the class) that the kernel tests once at its end. One vector
   operation is four IEEE operations, the same bits as the scalar ones above (GCC / clang vector extensions: SSE). */
typedef uint32_t GU4 __attribute__((vector_size(16)));
typedef float GF4 __attribute__((vector_size(16)));
GI GU4 u4(GQ a) { GU4 v; memcpy(&v, a.s, 16); return v; }
GI GF4 f4(GQ a) { GF4 v; memcpy(&v, a.s, 16); return v; }
GI GQ q4(GF4 v) { GQ q; memcpy(q.s, &v, 16); return q; }
GI GU4 badv(GQ a) {   /* per lane: not zero and |x| outside [2^-63, 2^63) */
    const GU4 t = u4(a) & 0x7fffffffu;
    return (GU4)((t - 0x20000000u) >= 0x3f000000u) & (GU4)(t != 0);
}
GI GQ add4v(GQ a, GQ b, GU4 *vb) { *vb |= badv(a) | badv(b); return q4(f4(a) + f4(b)); }
GI GQ sub4v(GQ a, GQ b, GU4 *vb) { *vb |= badv(a) | badv(b); return q4(f4(a) - f4(b)); }
GI GQ mul4v(GQ a, GQ b, GU4 *vb) { *vb |= badv(a) | badv(b); return q4(f4(a) * f4(b)); }
GI GQ mul4ev(GQ a, uint32_t e, GU4 *vb) { return mul4v(a, dup4(e), vb); }   /* fmul .4s by element */
GI unsigned anyv(GU4 v) { return (v[0] | v[1] | v[2] | v[3]) != 0; }

GI GQ abs4(GQ a) {
    for (int i = 0; i < 4; i++) a.s[i] &= 0x7fffffffu;
    return a;
}
/* doubles */
GI GQ cvtsd(uint32_t a, unsigned *bad) { *bad |= bad32(a); return dreg(b64((double)f32(a))); }        /* fcvt d, s */
GI GQ cvtds(uint64_t a, unsigned *bad) { *bad |= bad64(a); return scal(b32((float)f64(a))); }         /* fcvt s, d */
/* fcvt s, d of a bound in f_80825860: also a bound of zero, which the routine's nudge has made the double 2^28 units of
   the last place from a zero (bits 0x10000000 or 0x8000000010000000; only a zero becomes a subnormal: any other value
   the rule admits keeps its exponent). Arm: a subnormal input; under FZ it is flushed (IDC) and converts to the signed
   zero, otherwise it rounds to the signed zero, tiny and inexact (UFC, IXC). *zf gets the flag (FPSR bit) it raises. */
GI GQ cvtds_b(uint64_t a, int fz, unsigned *bad, unsigned *zf) {
    if ((a & 0x7fffffffffffffffull) == 0x10000000ull) {
        *zf |= fz ? 0x80u : 0x08u;
        return scal((uint32_t)(a >> 32) & 0x80000000u);
    }
    return cvtds(a, bad);
}
GI GQ addd(GQ a, GQ b, unsigned *bad) { *bad |= bad64(a.d[0]) | bad64(b.d[0]); return dreg(b64(f64(a.d[0]) + f64(b.d[0]))); }
GI GQ subd(GQ a, GQ b, unsigned *bad) { *bad |= bad64(a.d[0]) | bad64(b.d[0]); return dreg(b64(f64(a.d[0]) - f64(b.d[0]))); }
/* fcmp d, #0.0 on a value the rule admits (no NaN): NZCV as four bits */
GI unsigned fcmpz64(GQ a, unsigned *bad) {
    *bad |= bad64(a.d[0]);
    const double v = f64(a.d[0]);
    return v < 0 ? 8u : v == 0 ? 6u : 2u;
}
GI int ls(unsigned nzcv) { return !(nzcv & 2u) || (nzcv & 4u); }          /* C == 0 || Z */
GI int ge(unsigned nzcv) { return ((nzcv >> 3) & 1u) == (nzcv & 1u); }    /* N == V */

GI void put(GlueRegs r, int i, GQ q) { r.v[i][0] = q.d[0], r.v[i][1] = q.d[1]; }
GI void put_nzcv(GlueRegs r, unsigned f) {
    r.nzcv[0] = (uint8_t)(f >> 3 & 1u), r.nzcv[1] = (uint8_t)(f >> 2 & 1u), r.nzcv[2] = (uint8_t)(f >> 1 & 1u), r.nzcv[3] = (uint8_t)(f & 1u);
}

/* ---- f_801c0d7c: rotation matrix to normalised quaternion ------------------------------------------------------------
   The rule's guarantee by a shorter proof (K: zero or a magnitude in [2^-63, 2^63); the checks are numbered in the code):
   (1) the nine inputs c0.xyz, c1.xyz, c2.xyz are in K (the lanes w are only moved). (2) Every addition and subtraction
   before q adds two of them or one of them and 1.0, or two such results: its operands are finite multiples of 2^-86
   below 2^65, so its result is zero or a normal below 2^65; the comparisons read inputs. (3) q is in K, so each q*q is
   zero or normal in [2^-126, 2^126). (4) The pairwise sums of those squares cannot cancel (all >= 0) and so cannot be
   tiny; |q|^2 finite means none of them overflowed. Its exponent is zero only for |q|^2 = 0: then q * 0, products of K
   values and zero. (5) Otherwise sqrt of a positive normal, and |q| in K makes each q / |q| normal in [2^-126, 2^126]
   (no division by zero). So nothing is tiny, infinite or NaN and nothing but IXC is raised, as the rule asks. */
int glue_quat_801c0d7c(const uint8_t *m, uint8_t *out, GlueRegs r) {
    unsigned bad = 0, nc = 0;   /* (nc: the per-operation checks this proof makes unnecessary; never read) */
    GQ v0, v1, v2, v3, v4, v5, v6, v7, v16, v17, v18, v19;
    v19 = ldq(m + 32);                         /* ldr q19, [x1, #0x20] */
    v7 = dup2(v19.s[2]);
    v1 = dup2(v19.s[0]);
    v4 = ldq(m), v18 = ldq(m + 16);            /* ldp q4, q18, [x1] */
    v3 = dup2(v19.s[1]);
    for (int i = 0; i < 3; i++) bad |= bad32(v4.s[i]) | bad32(v18.s[i]) | bad32(v19.s[i]);   /* (1) the nine inputs */
    v19 = scal(v19.s[2]);                      /* mov s19, v19.s[2] */
    v6 = dup2(v18.s[1]);
    v17 = dup2(v18.s[0]);
    v2 = dup2(v18.s[2]);
    v18 = scal(v18.s[1]);
    v5 = dup2(v4.s[0]);
    v16 = dup2(v4.s[1]);
    v0 = dup2(v4.s[2]);
    if (!(f32(v19.s[0]) < 0.0f)) {
        v19 = dup2(0x3f800000u);               /* fmov v19.2s, #1.0 */
        v6 = add2(v5, v6, &nc);
        v5 = sub2(v16, v17, &nc);
        v16 = scal(v18.s[0] ^ 0x80000000u);    /* fneg s16, s18 */
        v7 = add2(v7, v19, &nc);
        /* fcmp s4, s16; b.pl (inputs) */
        if (f32(v4.s[0]) < f32(v16.s[0])) {
            v0 = add2(v0, v1, &nc);
            v1 = add2(v2, v3, &nc);
            v2 = sub2(v7, v6, &nc);
            v0 = zip1_2(v0, v1);
            v1 = zip1_2(v2, v5);
        } else {
            v2 = sub2(v2, v3, &nc);
            v0 = sub2(v1, v0, &nc);
            v1 = add2(v6, v7, &nc);
            v0 = zip1_2(v2, v0);
            v1 = zip1_2(v5, v1);
        }
    } else {
        v5 = sub2(v5, v6, &nc);
        v6 = dup2(0x3f800000u);                /* fmov v6.2s, #1.0 */
        v16 = add2(v16, v17, &nc);
        /* fcmp s4, s18 (inputs) */
        const int le = !(f32(v4.s[0]) > f32(v18.s[0]));
        v6 = sub2(v6, v7, &nc);
        if (!le) {                             /* b.le not taken */
            v4 = add2(v5, v6, &nc);
            v1 = add2(v0, v1, &nc);
            v2 = sub2(v2, v3, &nc);
            v0 = zip1_2(v4, v16);
            v1 = zip1_2(v1, v2);
        } else {
            v4 = sub2(v6, v5, &nc);
            v2 = add2(v2, v3, &nc);
            v1 = sub2(v1, v0, &nc);
            v0 = zip1_2(v16, v4);
            v1 = zip1_2(v2, v1);
        }
    }
    v0.d[1] = v1.d[0];                         /* mov v0.d[1], v1.d[0] */
    for (int i = 0; i < 4; i++) bad |= bad32(v0.s[i]);   /* (3) q */
    v1 = mul4(v0, v0, &nc);
    {                                          /* faddp v1.4s, v1.4s, v1.4s */
        const uint32_t a = add1(v1.s[0], v1.s[1], &nc), b = add1(v1.s[2], v1.s[3], &nc);
        GQ t = {{a, b, a, b}};
        v1 = t;
    }
    v1 = dup2(add1(v1.s[0], v1.s[1], &nc));   /* faddp v1.2s, v1.2s, v1.2s */
    const uint32_t w8 = v1.s[0];               /* fmov w8, s1 */
    bad |= (w8 & 0x7f800000u) == 0x7f800000u;  /* (4) |q|^2 finite */
    const unsigned z = (w8 & 0x7f800000u) == 0;   /* tst w8, #0x7f800000 */
    if (!z) {
        v1 = dup2(sqrt1(v1.s[0], &nc));       /* fsqrt v1.2s (both lanes the same) */
        bad |= bad32(v1.s[0]);                 /* (5) |q| */
        v1.d[1] = v1.d[0];
        v0 = div4(v0, v1, &nc);
    } else {
        v1 = zero();                           /* movi v1.2d, #0 */
        v0 = mul4(v0, v1, &nc);
    }
    if (bad) return 0;
    memcpy(out, v0.s, 16);                     /* str q0, [x0] */
    r.x[8] = w8;
    put(r, 0, v0), put(r, 1, v1), put(r, 2, v2), put(r, 3, v3), put(r, 4, v4), put(r, 5, v5), put(r, 6, v6), put(r, 7, v7);
    put(r, 16, v16), put(r, 17, v17), put(r, 18, v18), put(r, 19, v19);
    put_nzcv(r, z ? 4u : 0u);
    return 1;
}

/* ---- f_80825860: a box under a transform, rounded outwards ------------------------------------------------------------ */
int glue_aabb_80825860(const uint8_t *xf, const uint8_t *box, uint8_t *out, const uint8_t *half, const uint8_t *bias, int fz,
                       GlueRegs r) {
    unsigned bad = 0, zf = 0;
    GQ v0 = ldq(box), v1 = ldq(box + 16), v2, v3, v4, v5, v6, v7, v16, v17, v18, v19, v20, v21, v22;   /* ldp q0, q1, [x1] */
    for (int i = 0; i < 4; i++) bad |= badcmp32(v0.s[i]) | badcmp32(v1.s[i]);   /* fcmgt v2.4s, v0.4s, v1.4s */
    if (bad) return 0;
    for (int i = 0; i < 4; i++) v2.s[i] = f32(v0.s[i]) > f32(v1.s[i]) ? 0xffffffffu : 0u;
    v3 = dup4(v2.s[1]);
    v4 = dup4(v2.s[2]);
    for (int i = 0; i < 4; i++) v3.s[i] |= v4.s[i];
    for (int i = 0; i < 4; i++) v2.s[i] |= v3.s[i];
    if (v2.s[0]) {   /* fmov w8, s2; cbz w8: the empty box, copied as it is, in the routine's order */
        uint64_t x8 = ld64(box + 0x18), x9 = ld64(box + 8);
        st64(out + 8, x9), st64(out + 0x18, x8);
        x8 = ld64(box), x9 = ld64(box + 0x10);
        st64(out + 0x10, x9), st64(out, x8);
        r.x[8] = x8, r.x[9] = x9;
        put(r, 0, v0), put(r, 1, v1), put(r, 2, v2), put(r, 3, v3), put(r, 4, v4);
        return 1;
    }
    uint64_t x8, x9, x10, x11;
    unsigned f;
    v2 = add4(v0, v1, &bad);
    v0 = sub4(v1, v0, &bad);
    v6 = ldq(xf + 0x20);
    v20 = dreg(ld64(xf + 0x40));               /* ldr d20, [x0, #0x40] */
    x10 = 0xfffffffff0000000ull;
    v16 = scal(ld32(xf + 0x30)), v17 = scal(ld32(xf + 0x34));
    v17 = cvtsd(v17.s[0], &bad);
    v21 = scal(ld32(xf + 0x48));
    v18 = scal(ld32(xf + 0x38)), v19 = scal(ld32(xf + 0x3c));
    v19 = cvtsd(v19.s[0], &bad);
    v3.d[0] = v3.d[1] = ld64(half);            /* ld1r {v3.2d}, [T + 0x150] */
    v16 = cvtsd(v16.s[0], &bad);
    v7.d[0] = v7.d[1] = ld64(bias);            /* ld1r {v7.2d}, [T + 0x50] */
    v18 = cvtsd(v18.s[0], &bad);
    v22 = scal(v20.s[1]);
    v20 = cvtsd(v20.s[0], &bad);
    v21 = cvtsd(v21.s[0], &bad);
    x9 = 0x10000000u;
    v16 = addd(v16, v20, &bad);
    v18 = addd(v18, v21, &bad);
    v19 = addd(v19, v21, &bad);
    v22 = cvtsd(v22.s[0], &bad);
    v2 = mul4(v2, v3, &bad);
    v17 = addd(v17, v22, &bad);
    v0 = mul4(v0, v3, &bad);
    v1 = ldq(xf), v3 = ldq(xf + 16);           /* ldp q1, q3, [x0] */
    v5 = abs4(mul4e(v3, v0.s[1], &bad));
    v4 = abs4(mul4e(v1, v0.s[0], &bad));
    v0 = abs4(mul4e(v6, v0.s[2], &bad));
    v1 = mul4e(v1, v2.s[0], &bad);
    v3 = mul4e(v3, v2.s[1], &bad);
    v2 = mul4e(v6, v2.s[2], &bad);
    v1 = add4(v1, v3, &bad);
    v4 = add4(v7, v4, &bad);
    v0 = add4(v5, v0, &bad);
    v1 = add4(v2, v1, &bad);
    v2 = cvtsd(v1.s[0], &bad);
    v0 = add4(v4, v0, &bad);
    v2 = addd(v16, v2, &bad);
    v7 = scal(v0.s[3]);
    v6 = cvtsd(v7.s[0], &bad);
    v3 = scal(v1.s[1]);
    v3 = cvtsd(v3.s[0], &bad);
    v4 = scal(v0.s[1]);
    v4 = cvtsd(v4.s[0], &bad);
    v7 = scal(v1.s[2]);
    v3 = addd(v17, v3, &bad);
    v5 = scal(v0.s[2]);
    v0 = cvtsd(v0.s[0], &bad);
    v1 = scal(v1.s[3]);
    v16 = subd(v2, v0, &bad);
    v5 = cvtsd(v5.s[0], &bad);
    v0 = addd(v2, v0, &bad);
    x8 = v16.d[0];
    f = fcmpz64(v16, &bad);
    v17 = subd(v3, v4, &bad);
    x11 = ls(f) ? x9 : x10;
    v2 = addd(v3, v4, &bad);
    v7 = cvtsd(v7.s[0], &bad);
    v1 = cvtsd(v1.s[0], &bad);
    x8 = x11 + x8;
    v4 = dreg(x8);                             /* fmov d4, x8 */
    x8 = v17.d[0];
    f = fcmpz64(v17, &bad);
    v7 = addd(v18, v7, &bad);
    v1 = addd(v19, v1, &bad);
    x11 = ls(f) ? x9 : x10;
    v4 = cvtds_b(v4.d[0], fz, &bad, &zf);
    x8 = x11 + x8;
    v18 = subd(v7, v5, &bad);
    v3 = addd(v7, v5, &bad);
    v5 = dreg(x8);
    v19 = subd(v1, v6, &bad);
    v1 = addd(v1, v6, &bad);
    x8 = v18.d[0];
    f = fcmpz64(v18, &bad);
    v5 = cvtds_b(v5.d[0], fz, &bad, &zf);
    x11 = ls(f) ? x9 : x10;
    f = fcmpz64(v19, &bad);
    x8 = x11 + x8;
    v6 = dreg(x8);
    x8 = v19.d[0];
    x11 = ls(f) ? x9 : x10;
    f = fcmpz64(v0, &bad);
    v4.s[1] = v5.s[0];
    x8 = x11 + x8;
    x11 = ge(f) ? x9 : x10;
    f = fcmpz64(v2, &bad);
    v6 = cvtds_b(v6.d[0], fz, &bad, &zf);
    v5 = dreg(x8);
    x8 = v0.d[0];
    x8 = x11 + x8;
    x11 = ge(f) ? x9 : x10;
    f = fcmpz64(v3, &bad);
    v5 = cvtds_b(v5.d[0], fz, &bad, &zf);
    v4.s[2] = v6.s[0];
    v0 = dreg(x8);
    x8 = v2.d[0];
    x8 = x11 + x8;
    v0 = cvtds_b(v0.d[0], fz, &bad, &zf);
    x11 = ge(f) ? x9 : x10;
    f = fcmpz64(v1, &bad);
    v2 = dreg(x8);
    x8 = v3.d[0];
    v4.s[3] = v5.s[0];
    x9 = ge(f) ? x9 : x10;
    v2 = cvtds_b(v2.d[0], fz, &bad, &zf);
    x8 = x11 + x8;
    v3 = dreg(x8);
    x8 = v1.d[0];
    v3 = cvtds_b(v3.d[0], fz, &bad, &zf);
    v0.s[1] = v2.s[0];
    x8 = x9 + x8;
    v1 = dreg(x8);
    v1 = cvtds_b(v1.d[0], fz, &bad, &zf);
    v0.s[2] = v3.s[0];
    v0.s[3] = v1.s[0];
    if (bad) return 0;
    memcpy(out, v4.s, 16), memcpy(out + 16, v0.s, 16);   /* stp q4, q0, [x2] */
    r.x[8] = x8, r.x[9] = x9, r.x[10] = x10, r.x[11] = x11;
    put(r, 0, v0), put(r, 1, v1), put(r, 2, v2), put(r, 3, v3), put(r, 4, v4), put(r, 5, v5), put(r, 6, v6), put(r, 7, v7);
    put(r, 16, v16), put(r, 17, v17), put(r, 18, v18), put(r, 19, v19), put(r, 20, v20), put(r, 21, v21), put(r, 22, v22);
    put_nzcv(r, f);
    *r.fpsr |= zf;
    return 1;
}

/* ---- f_80171890: a point under a QsTransform (translation, rotation quaternion, scale) ---------------------------------- */
int glue_qst_80171890(const uint8_t *xf, const uint8_t *p, uint8_t *out, const uint8_t *half, GlueRegs r) {
    unsigned bad = 0;
    GU4 vb = {0, 0, 0, 0};   /* (the four-lane operations' checks) */
    GQ v0 = ldq(p), v1, v2, v3, v4, v5, v6;    /* ldr q0, [x2] */
    v1 = ldq(xf + 0x20);
    v1 = mul4v(v0, v1, &vb);                   /* p * s */
    v2 = ldq(xf), v0 = ldq(xf + 0x10);         /* ldp q2, q0, [x1]: t, q */
    v3 = ext16(v0, v0, 2);                     /* ext v3.16b, v0.16b, v0.16b, #8 */
    v5 = dreg(ld64(half));                     /* ldr d5, [T, #0x150] */
    v4 = mul2(v3, v3, &bad);
    v3 = ext8(v0, v3);                         /* ext v3.8b, v0.8b, v3.8b, #4 */
    v4 = dup2(v4.s[1]);
    v3.d[1] = v0.d[0];
    v4 = sub2(v4, v5, &bad);
    v5 = mul4v(v0, v1, &vb);
    v6 = dup2(v5.s[2]);
    v5 = dup2(add1(v5.s[0], v5.s[1], &bad));   /* faddp v5.2s, v5.2s, v5.2s */
    v4.d[1] = v4.d[0];
    v5 = add2(v5, v6, &bad);
    v4 = mul4v(v1, v4, &vb);
    v5.d[1] = v5.d[0];
    v5 = mul4v(v0, v5, &vb);
    v4 = add4v(v4, v5, &vb);
    v5 = ext16(v1, v1, 1);                     /* ext v5.16b, v1.16b, v1.16b, #4 */
    v5.d[1] = v1.d[0];
    v1 = mul4v(v1, v3, &vb);
    v5 = mul4v(v0, v5, &vb);
    v1 = sub4v(v5, v1, &vb);
    v3 = ext16(v1, v1, 1);
    v1.s[1] = 0;                               /* mov v1.s[1], wzr */
    v3.d[1] = v1.d[0];
    v0 = mul4ev(v3, v0.s[3], &vb);
    v0 = add4v(v4, v0, &vb);
    v0 = add4v(v0, v0, &vb);
    v0 = add4v(v2, v0, &vb);
    if (bad | anyv(vb)) return 0;
    memcpy(out, v0.s, 16);                     /* str q0, [x0] */
    put(r, 0, v0), put(r, 1, v1), put(r, 2, v2), put(r, 3, v3), put(r, 4, v4), put(r, 5, v5), put(r, 6, v6);
    return 1;
}
