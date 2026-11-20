/* tests/test_fp_estimate.py's driver: FRECPE / FRSQRTE S and D, recomp_fp_estimate (nx2/suyu_rt_fixes.py's table fast
   path) against suyu's exact body it falls back to (recomp_fp_estimate_exact, static in the generated a64_suyu.c, which
   this file includes for it), value and FPSR, from the same context.

   fp_estimate_test sweep            every sign, biased exponent and top 9 fraction bits of a binary32 and a binary64
                                     input, with the fraction's other bits clear, set, or random, under FPCR states
                                     (FZ, DN, each RMode) and FPSR states (clear, every flag set)
   fp_estimate_test random <n> <seed>  n random inputs of each width and op, random FPCR and FPSR
   Exit 0: no mismatch, and the fast path's domain (a normal input with a normal estimate) seen in every width and op.
   1: a mismatch. 3: the CPU lacks this build's -march. */
#include "a64_suyu.c"
#include <stdio.h>
#include <stdlib.h>

static uint64_t rs;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static uint64_t checks, mismatches, fast[2][2];
static int report_left = 20;

/* the inputs the fast path takes (its own statement of them, from the exact body's cases) */
static int fast_domain(uint64_t bits, unsigned width, int rsqrt) {
    const unsigned e = width == 32 ? (unsigned)(bits >> 23) & 0xffu : (unsigned)(bits >> 52) & 0x7ffu;
    const int neg = width == 32 ? (int)(bits >> 31 & 1) : (int)(bits >> 63);
    if (rsqrt) return !neg && e >= 1 && e <= (width == 32 ? 254u : 2046u);
    return e >= 1 && e <= (width == 32 ? 252u : 2044u);
}

static void check(uint64_t bits, unsigned width, int rsqrt, uint64_t fpcr, uint64_t fpsr) {
    Ctx a, b;
    memset(&a, 0, sizeof a);
    a.fpcr = fpcr; a.fpsr = fpsr;
    b = a;
    uint64_t r = recomp_fp_estimate(&a, bits, width, rsqrt), x = recomp_fp_estimate_exact(&b, bits, width, rsqrt);
    if (width == 32) { r = (uint32_t)r; x = (uint32_t)x; }   /* (the lane is a uint32_t: the lifted code keeps the low half) */
    checks++;
    fast[width == 64][rsqrt] += fast_domain(bits, width, rsqrt);
    if (r != x || a.fpsr != b.fpsr) {
        mismatches++;
        if (report_left-- > 0)
            printf("MISMATCH %s%u in=%016llx fpcr=%llx fpsr=%llx: exact %016llx/%llx table %016llx/%llx\n",
                   rsqrt ? "FRSQRTE" : "FRECPE", width, (unsigned long long)bits, (unsigned long long)fpcr,
                   (unsigned long long)fpsr, (unsigned long long)x, (unsigned long long)b.fpsr, (unsigned long long)r,
                   (unsigned long long)a.fpsr);
    }
}

static const uint64_t FPCR[] = {0, 0x01000000u, 0x02000000u, 0x03000000u, 0x00400000u, 0x01800000u, 0x00c00000u};
static const uint64_t FPSR[] = {0, 0x9fu};

static void all_states(uint64_t bits, unsigned width) {
    for (int op = 0; op < 2; op++)
        for (unsigned k = 0; k < sizeof FPCR / sizeof FPCR[0]; k++)
            check(bits, width, op, FPCR[k], FPSR[(k + op) & 1]);
}

static void sweep(void) {
    rs = 0x9E3779B97F4A7C15ULL;
    for (uint64_t s = 0; s < 2; s++)
        for (uint64_t e = 0; e < 256; e++)
            for (uint64_t f = 0; f < 512; f++) {
                const uint64_t lows[3] = {0, 0x3fff, rnd() & 0x3fff};
                for (int l = 0; l < 3; l++) all_states(s << 31 | e << 23 | f << 14 | lows[l], 32);
            }
    for (uint64_t s = 0; s < 2; s++)
        for (uint64_t e = 0; e < 2048; e++)
            for (uint64_t f = 0; f < 512; f++) {
                const uint64_t lows[3] = {0, (UINT64_C(1) << 43) - 1, rnd() & ((UINT64_C(1) << 43) - 1)};
                for (int l = 0; l < 3; l++) all_states(s << 63 | e << 52 | f << 43 | lows[l], 64);
            }
}

static void random_cases(uint64_t n, uint64_t seed) {
    rs = seed * 0x9E3779B97F4A7C15ULL + 1;
    for (uint64_t i = 0; i < n; i++) {
        const uint64_t fpcr = rnd() & 0x07ff9f07u, fpsr = rnd() & 0x0800009fu;
        check(rnd() & 0xffffffffu, 32, 0, fpcr, fpsr);
        check(rnd() & 0xffffffffu, 32, 1, fpcr, fpsr);
        check(rnd(), 64, 0, fpcr, fpsr);
        check(rnd(), 64, 1, fpcr, fpsr);
    }
}

int main(int argc, char **argv) {
    __builtin_cpu_init();
#if defined(__AVX2__)
    if (!__builtin_cpu_supports("avx2") || !__builtin_cpu_supports("bmi2") || !__builtin_cpu_supports("fma")) return 3;
#else
    if (!__builtin_cpu_supports("sse4.2") || !__builtin_cpu_supports("popcnt")) return 3;
#endif
    if (argc == 2 && !strcmp(argv[1], "sweep")) sweep();
    else if (argc == 4 && !strcmp(argv[1], "random")) random_cases(strtoull(argv[2], 0, 0), strtoull(argv[3], 0, 0));
    else { fprintf(stderr, "usage: sweep | random <n> <seed>\n"); return 2; }
    printf("%s: %llu checks, %llu mismatches; in the table's domain: FRECPE32 %llu, FRSQRTE32 %llu, FRECPE64 %llu, "
           "FRSQRTE64 %llu\n", argv[1], (unsigned long long)checks, (unsigned long long)mismatches,
           (unsigned long long)fast[0][0], (unsigned long long)fast[0][1], (unsigned long long)fast[1][0],
           (unsigned long long)fast[1][1]);
    if (mismatches) return 1;
    return fast[0][0] && fast[0][1] && fast[1][0] && fast[1][1] ? 0 : 1;
}
