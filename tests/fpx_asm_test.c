/* tests/test_fpx_asm.py's driver: FPX1's ten wrappers as lifted code calls them with A64_FPX_ASM: host/asm/fpx.S's
   binary32 a64_fpx_fma32_fma32 (FMLA family), a64_fpx_add32_add32, a64_fpx_sub32_sub32, a64_fpx_sqrt32_sqrt32 and
   binary64 a64_fpx_add64_add64, a64_fpx_sub64_sub64 (IN_ASM), and the C leaves that stay beside them,
   a64_fpx_mul32_fma32 (FMUL / FNMUL), a64_fpx_div32_div32, a64_fpx_mul64_fma64, a64_fpx_fma64_fma64, against the exact
   bodies (recomp_fpe_<op>) and the C wrappers built without A64_FPX_ASM (tests/fpx_asm_ref.c): value and FPSR. Each
   call that leaves a kernel's fast path is counted in the rest (A64_FPX_REST_PROBE, tests/test_fpx_asm.py's a64_suyu.c
   wrapper), and it must leave it exactly where the C's fast path declines: the gate (RECOMP_FPX_OPEN) closed, or
   recomp_fpx_<op> returning 0, as built at this level. fpx_asm_run is called by the C++ fixture of tests/asm_kit.py, in
   each level and convention. */
#include "a64.h"
#include "host/asm/fpx.h"
#include <stdio.h>
#include <stddef.h>
#if !A64_FPX_ASM_ON
#error "build with -DA64_FPX_ASM: the lifted code's declarations of host/asm/fpx.S"
#endif
_Static_assert(offsetof(Ctx, fpcr) == FPX_CTX_FPCR && offsetof(Ctx, fpsr) == FPX_CTX_FPSR, "host/asm/fpx.h's layout");
_Static_assert(RECOMP_FPX_FPCR_MASK == FPX_GATE_FPCR, "host/asm/fpx.h's gate");
uint64_t ref_mul32_fma32(Ctx *c, uint64_t a, uint64_t b, uint64_t z);
uint64_t ref_fma32_fma32(Ctx *c, uint64_t a, uint64_t b, uint64_t z);
uint64_t ref_add32_add32(Ctx *c, uint64_t a, uint64_t b);
uint64_t ref_sub32_sub32(Ctx *c, uint64_t a, uint64_t b);
uint64_t ref_div32_div32(Ctx *c, uint64_t a, uint64_t b);
uint64_t ref_sqrt32_sqrt32(Ctx *c, uint64_t a);
uint64_t ref_add64_add64(Ctx *c, uint64_t a, uint64_t b);
uint64_t ref_sub64_sub64(Ctx *c, uint64_t a, uint64_t b);
uint64_t ref_mul64_fma64(Ctx *c, uint64_t a, uint64_t b, uint64_t z);
uint64_t ref_fma64_fma64(Ctx *c, uint64_t a, uint64_t b, uint64_t z);
extern unsigned long long g_rest;

static uint64_t rs;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static uint32_t r32(void) { return (uint32_t)(rnd() >> 16); }
static uint32_t rbelow(uint32_t n) { return (uint32_t)(((rnd() >> 32) * n) >> 32); }
static uint32_t mkf(uint32_t sign, int e, uint32_t frac) { return (sign << 31) | ((uint32_t)e << 23) | (frac & 0x7fffff); }
static float F(uint32_t x) { float f; memcpy(&f, &x, 4); return f; }
static uint32_t B(float f) { uint32_t x; memcpy(&x, &f, 4); return x; }
static uint64_t mkd(uint64_t sign, int e, uint64_t frac) { return sign << 63 | (uint64_t)e << 52 | (frac & 0xfffffffffffffULL); }
static double FD(uint64_t x) { double f; memcpy(&f, &x, 8); return f; }
static uint64_t BD(double f) { uint64_t x; memcpy(&x, &f, 8); return x; }

enum { FMLA, FMUL, FADD, FSUB, FDIV, FSQRT, DADD, DSUB, DMUL, DFMA, OPS };
static const char *const OP_NAME[OPS] = {"FMLA", "FMUL", "FADD", "FSUB", "FDIV", "FSQRT", "FADD.D", "FSUB.D", "FMUL.D",
                                         "FMLA.D"};
static const int IN_ASM[OPS] = {1, 0, 1, 1, 0, 1, 1, 1, 0, 0};   /* (nx2/fpx_helpers.py ASM_SHAPES) */
static uint64_t checks, mismatches, fast_kept[OPS], left[OPS];
static int reports = 20;

static void check(uint64_t cr, uint64_t sr, uint64_t a, uint64_t b, uint64_t z, int op) {
    Ctx ref, got, c;
    memset(&ref, 0, sizeof ref);
    ref.fpcr = cr; ref.fpsr = sr;
    got = c = ref;
    if (op == FMUL) z = (a ^ b) & 0x80000000u;   /* (the lifter's FMUL addend: a zero of the product's sign) */
    if (op == DMUL) z = (a ^ b) & UINT64_C(0x8000000000000000);
    uint64_t t, want, v, r;
    const uint32_t fz = RECOMP_FPX_FZ(&ref);
    int fast = 0;
    if (RECOMP_FPX_OPEN(&ref))   /* (before the exact body raises IXC) */
        switch (op) {
        case FMUL: fast = recomp_fpx_mul32(a, b, fz, &t); break;
        case FMLA: fast = recomp_fpx_fma32(a, b, z, fz, &t); break;
        case FADD: fast = recomp_fpx_add32(a, b, fz, &t); break;
        case FSUB: fast = recomp_fpx_sub32(a, b, fz, &t); break;
        case FDIV: fast = recomp_fpx_div32(a, b, fz, &t); break;
        case FSQRT: fast = recomp_fpx_sqrt32(a, fz, &t); break;
        case DADD: fast = recomp_fpx_add64(a, b, fz, &t); break;
        case DSUB: fast = recomp_fpx_sub64(a, b, fz, &t); break;
        case DMUL: fast = recomp_fpx_mul64(a, b, fz, &t); break;
        default: fast = recomp_fpx_fma64(a, b, z, fz, &t); break;
        }
    const unsigned long long before = g_rest;
    switch (op) {
    case FMUL: want = recomp_fpe_fma32(&ref, a, b, z); v = a64_fpx_mul32_fma32(&got, a, b, z); break;
    case FMLA: want = recomp_fpe_fma32(&ref, a, b, z); v = a64_fpx_fma32_fma32(&got, a, b, z); break;
    case FADD: want = recomp_fpe_add32(&ref, a, b); v = a64_fpx_add32_add32(&got, a, b); break;
    case FSUB: want = recomp_fpe_sub32(&ref, a, b); v = a64_fpx_sub32_sub32(&got, a, b); break;
    case FDIV: want = recomp_fpe_div32(&ref, a, b); v = a64_fpx_div32_div32(&got, a, b); break;
    case FSQRT: want = recomp_fpe_sqrt32(&ref, a); v = a64_fpx_sqrt32_sqrt32(&got, a); break;
    case DADD: want = recomp_fpe_add64(&ref, a, b); v = a64_fpx_add64_add64(&got, a, b); break;
    case DSUB: want = recomp_fpe_sub64(&ref, a, b); v = a64_fpx_sub64_sub64(&got, a, b); break;
    case DMUL: want = recomp_fpe_fma64(&ref, a, b, z); v = a64_fpx_mul64_fma64(&got, a, b, z); break;
    default: want = recomp_fpe_fma64(&ref, a, b, z); v = a64_fpx_fma64_fma64(&got, a, b, z); break;
    }
    const int went = g_rest != before;
    switch (op) {
    case FMUL: r = ref_mul32_fma32(&c, a, b, z); break;
    case FMLA: r = ref_fma32_fma32(&c, a, b, z); break;
    case FADD: r = ref_add32_add32(&c, a, b); break;
    case FSUB: r = ref_sub32_sub32(&c, a, b); break;
    case FDIV: r = ref_div32_div32(&c, a, b); break;
    case FSQRT: r = ref_sqrt32_sqrt32(&c, a); break;
    case DADD: r = ref_add64_add64(&c, a, b); break;
    case DSUB: r = ref_sub64_sub64(&c, a, b); break;
    case DMUL: r = ref_mul64_fma64(&c, a, b, z); break;
    default: r = ref_fma64_fma64(&c, a, b, z); break;
    }
    checks++;
    const int leaves = IN_ASM[op] ? went : !fast;   /* (a C leaf's rest is not counted: its own C's answer) */
    fast_kept[op] += !leaves;
    left[op] += leaves;
    if (v != want || got.fpsr != ref.fpsr || r != want || c.fpsr != ref.fpsr || (IN_ASM[op] && went == fast)) {
        mismatches++;
        if (reports-- > 0)
            printf("MISMATCH %s a=%llx b=%llx z=%llx fpcr=%llx fpsr=%llx: exact %llx/%llx asm %llx/%llx C %llx/%llx;"
                   " the C's fast path %s, the kernel's %s\n", OP_NAME[op], (unsigned long long)a, (unsigned long long)b,
                   (unsigned long long)z, (unsigned long long)cr, (unsigned long long)sr, (unsigned long long)want,
                   (unsigned long long)ref.fpsr, (unsigned long long)v, (unsigned long long)got.fpsr,
                   (unsigned long long)r, (unsigned long long)c.fpsr, fast ? "keeps" : "declines", went ? "left" : "kept");
    }
}
/* every binary32 op on the operands: FMUL, FMLA (z the addend), FADD and FSUB of a and b and of a and its near
   negation / near copy (cancellation, tiny differences), FDIV of a by b and z by a, FSQRT of a and of |a| */
static void both(uint64_t cr, uint64_t sr, uint32_t a, uint32_t b, uint32_t z) {
    const uint32_t d = (z & 7) - 3;   /* (a few ulps) */
    check(cr, sr, a, b, z, FMUL);
    check(cr, sr, a, b, z, FMLA);
    check(cr, sr, a, b, z, FADD);
    check(cr, sr, a, (uint32_t)((a ^ 0x80000000u) + d), z, FADD);
    check(cr, sr, a, b, z, FSUB);
    check(cr, sr, a, (uint32_t)(a + d), z, FSUB);
    check(cr, sr, a, b, z, FDIV);
    check(cr, sr, z, a, b, FDIV);
    check(cr, sr, a, 0, 0, FSQRT);
    check(cr, sr, a & 0x7fffffffu, 0, 0, FSQRT);
}
/* the binary64 ops alike */
static void both64(uint64_t cr, uint64_t sr, uint64_t a, uint64_t b, uint64_t z) {
    const uint64_t d = (z & 7) - 3;
    check(cr, sr, a, b, z, DMUL);
    check(cr, sr, a, b, z, DFMA);
    check(cr, sr, a, b, z, DADD);
    check(cr, sr, a, (a ^ UINT64_C(0x8000000000000000)) + d, z, DADD);
    check(cr, sr, a, b, z, DSUB);
    check(cr, sr, a, a + d, z, DSUB);
}

/* operands (tests/fpx_sticky_test.c's classes): zeros, subnormals, the extreme normals, inf, NaNs, near 1 */
static uint32_t sparse_frac(void) {
    switch (rbelow(4)) { case 0: return 0; case 1: return (uint32_t)1 << rbelow(23); case 2: return r32() & 0x7ff000; default: return r32() & 0x7fffff; }
}
static uint32_t any_operand(void) {
    const uint32_t s = r32() & 1;
    switch (rbelow(16)) {
    case 0: return s << 31;
    case 1: return mkf(s, 0, r32() | 1);
    case 2: return mkf(s, 0, rbelow(8) + 1);
    case 3: return mkf(s, 0, 0x7fffff - rbelow(8));
    case 4: return mkf(s, 1 + rbelow(3), sparse_frac());
    case 5: return mkf(s, 254 - rbelow(3), sparse_frac());
    case 6: return mkf(s, 255, 0);
    case 7: return mkf(s, 255, (r32() | 1) & 0x7fffff);
    case 8: return mkf(s, 255, 0x400000 | (r32() & 0x3fffff));
    case 9: case 10: return mkf(s, 120 + rbelow(15), sparse_frac());
    default: return mkf(s, 1 + rbelow(254), r32());
    }
}
static void tiny_pair(uint32_t *a, uint32_t *b) {   /* products near the bottom of the normal range, or the overflow edge */
    const int target = (rbelow(8) == 0) ? 255 - (int)rbelow(3) : (int)rbelow(60) - 30;
    int ea = 1 + (int)rbelow(253), eb = target - ea + 127;
    if (eb < 1 || eb > 254) { eb = 1 + (int)rbelow(254); ea = target - eb + 127; }
    if (ea < 1) ea = rbelow(4) ? 1 : 0;
    if (ea > 254) ea = 254;
    *a = mkf(r32() & 1, ea, rbelow(2) ? sparse_frac() : r32());
    *b = mkf(r32() & 1, eb, rbelow(2) ? sparse_frac() : r32());
}
static uint32_t addend_for(uint32_t a, uint32_t b) {
    const double p = (double)F(a) * (double)F(b);
    switch (rbelow(9)) {
    case 0: return any_operand();
    case 1: return B((float)-p);                                     /* near (often exact) cancellation */
    case 2: return B((float)-p) + (uint32_t)((int)rbelow(9) - 4);
    case 3: return r32() & 0x80000000u;
    case 4: return mkf(r32() & 1, 0, r32());                         /* subnormal */
    case 5: return mkf(r32() & 1, 1 + rbelow(4), r32());
    default: return mkf(r32() & 1, 1 + rbelow(254), r32());
    }
}
static void gen_state(uint64_t *fpcr, uint64_t *fpsr) {
    uint64_t cr = rbelow(2) ? 0x01000000u : 0, sr = 0;
    if (rbelow(8) == 0) cr |= 1u << 25;                   /* DN */
    if (rbelow(8) == 0) cr |= (uint64_t)rbelow(4) << 22;  /* RMode */
    if (rbelow(16) == 0) cr |= 1u << rbelow(3);           /* FIZ, AH or NEP */
    if (rbelow(32) == 0) cr |= r32() & 0x07ff9f07u;
    if (rbelow(64) == 0) cr |= RECOMP_FPX_INHIBIT;
    static const uint32_t bits[6] = {1, 2, 4, 8, 16, 128};
    for (int k = 0; k < 6; k++)
        if (k == 4 ? rbelow(10) != 0 : rbelow(3) != 0) sr |= bits[k];
    if (rbelow(8) == 0) sr |= 1u << 27;                   /* QC */
    *fpcr = cr; *fpsr = sr;
}

static void random_cases(uint64_t n) {
    for (uint64_t i = 0; i < n; i++) {
        uint32_t a, b; uint64_t cr, sr;
        if (rbelow(2)) tiny_pair(&a, &b);
        else { a = any_operand(); b = any_operand(); }
        gen_state(&cr, &sr);
        both(cr, sr, a, b, addend_for(a, b));
    }
}
/* every a with biased exponent <= 2 or >= 252 whose fraction is a multiple of 509 or within 64 of either end, x b, x
   addends, x FZ / flags states: the fast path's every boundary */
static const uint32_t B_SET[] = {0x3f800000, 0x3f000000, 0x3fc00001, 0x00800000, 0x7f7fffff, 0x80000001, 0x007fffff,
                                 0x7f800000, 0x00000000, 0x5f000000, 0x3fffffff, 0x1f800000, 0x3f800800};
static void sweep(void) {
    for (unsigned bi = 0; bi < sizeof B_SET / sizeof B_SET[0]; bi++)
        for (uint32_t hi = 0; hi < 512; hi++) {
            const uint32_t e = hi & 255;
            if (!(e <= 2 || e >= 252)) continue;
            for (uint32_t f = 0; f < (1u << 23); f++) {
                if (f >= 64 && f < (1u << 23) - 64 && f % 509) continue;
                const uint32_t a = (hi >> 8) << 31 | e << 23 | f, b = B_SET[bi];
                const uint32_t z = (f & 3) == 0 ? B(-(float)((double)F(a) * (double)F(b))) : (f & 3) == 1 ? 0x00800000u :
                                   (f & 3) == 2 ? 0x00000003u : 0x80000000u;
                both((f & 4) ? 0x01000000u : 0, (f & 8) ? 0x9fu : 0x10u, a, b, z);
                both((f & 4) ? 0 : 0x01000000u, (f & 8) ? 0x10u : 0x9fu, a, b, z);
            }
        }
}

/* binary64 operands: the binary32 classes at binary64's edges */
static uint64_t sparse_frac64(void) {
    switch (rbelow(4)) { case 0: return 0; case 1: return UINT64_C(1) << rbelow(52); case 2: return rnd() & UINT64_C(0xfffffff000000); default: return rnd(); }
}
static uint64_t any_operand64(void) {
    const uint64_t s = rnd() & 1;
    switch (rbelow(16)) {
    case 0: return s << 63;
    case 1: return mkd(s, 0, rnd() | 1);
    case 2: return mkd(s, 0, rbelow(8) + 1);
    case 3: return mkd(s, 0, UINT64_C(0xfffffffffffff) - rbelow(8));
    case 4: return mkd(s, 1 + rbelow(3), sparse_frac64());
    case 5: return mkd(s, 2046 - rbelow(3), sparse_frac64());
    case 6: return mkd(s, 2047, 0);
    case 7: return mkd(s, 2047, (rnd() | 1) & UINT64_C(0x7ffffffffffff));
    case 8: return mkd(s, 2047, UINT64_C(0x8000000000000) | rnd());
    case 9: case 10: return mkd(s, 1016 + rbelow(15), sparse_frac64());
    default: return mkd(s, 1 + rbelow(2046), rnd());
    }
}
static void tiny_pair64(uint64_t *a, uint64_t *b) {   /* products near the bottom of the normal range, or the overflow edge */
    const int target = (rbelow(8) == 0) ? 2047 - (int)rbelow(3) : (int)rbelow(120) - 60;
    int ea = 1 + (int)rbelow(2045), eb = target - ea + 1023;
    if (eb < 1 || eb > 2046) { eb = 1 + (int)rbelow(2046); ea = target - eb + 1023; }
    if (ea < 1) ea = rbelow(4) ? 1 : 0;
    if (ea > 2046) ea = 2046;
    *a = mkd(rnd() & 1, ea, rbelow(2) ? sparse_frac64() : rnd());
    *b = mkd(rnd() & 1, eb, rbelow(2) ? sparse_frac64() : rnd());
}
static uint64_t addend_for64(uint64_t a, uint64_t b) {
    const double p = FD(a) * FD(b);
    switch (rbelow(8)) {
    case 0: return any_operand64();
    case 1: return BD(-p);                                               /* near (often exact) cancellation */
    case 2: return BD(-p) + (uint64_t)((int)rbelow(9) - 4);
    case 3: return rnd() & UINT64_C(0x8000000000000000);
    case 4: return mkd(rnd() & 1, 0, rnd());                             /* subnormal */
    default: return mkd(rnd() & 1, 1 + rbelow(2046), rnd());
    }
}
static void random_cases64(uint64_t n) {
    for (uint64_t i = 0; i < n; i++) {
        uint64_t a, b, cr, sr;
        if (rbelow(2)) tiny_pair64(&a, &b);
        else { a = any_operand64(); b = any_operand64(); }
        gen_state(&cr, &sr);
        both64(cr, sr, a, b, addend_for64(a, b));
    }
}
/* every a with biased exponent <= 2 or >= 2045, fractions at both ends and spread, x b, x addends, x FZ / flags */
static const uint64_t B_SET64[] = {UINT64_C(0x3ff0000000000000), UINT64_C(0x3fe0000000000000), UINT64_C(0x3ff8000000000001),
                                   UINT64_C(0x0010000000000000), UINT64_C(0x7fefffffffffffff), UINT64_C(0x8000000000000001),
                                   UINT64_C(0x000fffffffffffff), UINT64_C(0x7ff0000000000000), 0,
                                   UINT64_C(0x5ff0000000000000), UINT64_C(0x3fffffffffffffff), UINT64_C(0x1ff0000000000000)};
static void sweep64(void) {
    for (unsigned bi = 0; bi < sizeof B_SET64 / sizeof B_SET64[0]; bi++)
        for (uint32_t hi = 0; hi < 4096; hi++) {
            const uint32_t e = hi & 2047;
            if (!(e <= 2 || e >= 2045)) continue;
            for (uint32_t k = 0; k < 4096; k++) {
                const uint64_t f = k < 64 ? k : k < 128 ? UINT64_C(0xfffffffffffff) - (k - 64) : rnd() & UINT64_C(0xfffffffffffff);
                const uint64_t a = (uint64_t)(hi >> 11) << 63 | (uint64_t)e << 52 | f, b = B_SET64[bi];
                const uint64_t z = (k & 3) == 0 ? BD(-(FD(a) * FD(b))) : (k & 3) == 1 ? UINT64_C(0x0010000000000000) :
                                   (k & 3) == 2 ? 3 : UINT64_C(0x8000000000000000);
                both64((k & 4) ? 0x01000000u : 0, (k & 8) ? 0x9fu : 0x10u, a, b, z);
                both64((k & 4) ? 0 : 0x01000000u, (k & 8) ? 0x10u : 0x9fu, a, b, z);
            }
        }
}

int fpx_asm_run(void) {
    if ((_mm_getcsr() & 0xffc0) != 0x1f80) { printf("MXCSR %x: not the FPX1 host contract\n", _mm_getcsr()); return 2; }
    rs = UINT64_C(0x9E3779B97F4A7C15);
    random_cases(2000000);
    sweep();
    random_cases64(2000000);
    sweep64();
    both(0, 0x10, 0x3f800800u, 0x3f800800u, 0);   /* a binary32 midpoint: the FMA body keeps it, the binary64 one leaves */
    printf("fpx asm (%s): %llu checks, %llu mismatches; kept / left:",
#if defined(__AVX2__)
           "avx2",
#else
           "sse2",
#endif
           (unsigned long long)checks, (unsigned long long)mismatches);
    int seen = 1;
    for (int op = 0; op < OPS; op++) {
        printf(" %s %llu / %llu", OP_NAME[op], (unsigned long long)fast_kept[op], (unsigned long long)left[op]);
        seen &= (fast_kept[op] || (op == DFMA && !RECOMP_FPX_FMA64)) && left[op];   /* (no binary64 FMA below v3) */
    }
    printf("\n");
    return mismatches || !seen ? 1 : 0;
}
