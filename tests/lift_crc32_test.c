/* tests/test_lift_crc32.py's driver: nx2/insn.py's CRC32B/H/W/X and CRC32CB/CH/CW/CX lowering (crc_cases.h: each guest
   word as the lifter emits it now, g_new, and as suyu's translator emitted it before, its bit-at-a-time loop, g_old)
   against each other and against Arm's CRC32 pseudocode written out here (ref_crc). Built against the real rt/a64.h with
   the a64_suyu.h / a64_suyu.c the generators write (with nx2/insn.py installed: the helpers and their tables).

   lift_crc32_test kat               the CRC-32 and CRC-32C check values of "123456789" (0xCBF43926, 0xE3069283), through
                                     the reference and through every width of the helpers, with the usual pre- and
                                     post-inversion done here (the instruction does neither)
   lift_crc32_test check <n> <seed>  every case on n random register files (random words, zeros, all ones, single bits,
                                     high garbage above the 32-bit operands): the whole Ctx after g_new equal to it after
                                     g_old, and Xd the reference's result zero-extended, every other register unchanged
   lift_crc32_test bench <n>         ns per CRC32X / CRC32CX in a chain of dependent ones (Xd = Xn), g_new and g_old
                                     (information only: the game-free cost of the draw-list key hash's 14-step chain)

   -DEXPECT_SSE42=0/1: whether this build's CRC32C is SSE4.2's crc32 (A64_CRC32C_SSE42; the -march decides).
   Exit 0: no mismatch. 1: a mismatch. 2: usage. 3: the CPU lacks SSE4.2 (an EXPECT_SSE42=1 build). 4: the wrong path. */
#include "a64.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <cpuid.h>
#if !defined(EXPECT_SSE42) || A64_CRC32C_SSE42 != EXPECT_SSE42
#define WRONG_PATH 1
#else
#define WRONG_PATH 0
#endif
#include "crc_cases.h"

static uint64_t rs;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

/* ---- Arm's pseudocode (CRC32/CRC32C, shared/functions/crc/Poly32Mod2), a bit at a time, no tables ---- */
static uint64_t rev(uint64_t x, int n) {
    uint64_t r = 0;
    for (int i = 0; i < n; i++)
        if (x >> i & 1) r |= 1ULL << (n - 1 - i);
    return r;
}
static uint32_t ref_crc(int castagnoli, int size, uint32_t acc, uint64_t val) {
    const uint32_t poly = castagnoli ? 0x1EDC6F41u : 0x04C11DB7u;
    if (size < 64) val &= (1ULL << size) - 1;
    /* tempacc = BitReverse(acc):Zeros(size); tempval = BitReverse(val):Zeros(32); each size + 32 bits */
    unsigned __int128 data = ((unsigned __int128)rev(acc, 32) << size) ^ ((unsigned __int128)rev(val, size) << 32);
    for (int i = size + 32 - 1; i >= 32; i--)   /* Poly32Mod2: data<i-1:0> EOR= poly:Zeros(i-32) where data<i> */
        if ((uint64_t)(data >> i) & 1) data ^= (unsigned __int128)poly << (i - 32);
    return (uint32_t)rev((uint32_t)data, 32);
}

static uint64_t operand(void) {
    switch (rnd() % 8) {
    case 0: return 0;
    case 1: return ~0ULL;
    case 2: return 1ULL << (rnd() % 64);
    case 3: return ~(1ULL << (rnd() % 64));
    case 4: return rnd() & 0xFF;
    case 5: return rnd() & 0xFFFFFFFFu;
    default: return rnd();
    }
}

static int kat(void) {
    static const char s[] = "123456789";
    int bad = 0;
    for (int cg = 0; cg < 2; cg++) {
        const uint32_t want = cg ? 0xE3069283u : 0xCBF43926u;
        uint32_t r = ~0u, b = ~0u, h = ~0u, w = ~0u, x = ~0u;
        uint64_t q;
        uint32_t d;
        uint16_t e;
        for (int i = 0; i < 9; i++) r = ref_crc(cg, 8, r, (uint8_t)s[i]);
        for (int i = 0; i < 9; i++) b = cg ? a64_crc32cb(b, (uint8_t)s[i]) : a64_crc32b(b, (uint8_t)s[i]);
        for (int i = 0; i < 8; i += 2) { memcpy(&e, s + i, 2); h = cg ? a64_crc32ch(h, e) : a64_crc32h(h, e); }
        h = cg ? a64_crc32cb(h, (uint8_t)s[8]) : a64_crc32b(h, (uint8_t)s[8]);
        for (int i = 0; i < 8; i += 4) { memcpy(&d, s + i, 4); w = cg ? a64_crc32cw(w, d) : a64_crc32w(w, d); }
        w = cg ? a64_crc32cb(w, (uint8_t)s[8]) : a64_crc32b(w, (uint8_t)s[8]);
        memcpy(&q, s, 8);
        x = cg ? a64_crc32cx(x, q) : a64_crc32x(x, q);
        x = cg ? a64_crc32cb(x, (uint8_t)s[8]) : a64_crc32b(x, (uint8_t)s[8]);
        printf("crc32 kat: %s ref %08x b %08x h %08x w %08x x %08x (want %08x)\n", cg ? "CRC-32C" : "CRC-32 ", ~r, ~b, ~h,
               ~w, ~x, want);
        bad += (~r != want) + (~b != want) + (~h != want) + (~w != want) + (~x != want);
    }
    return bad ? 1 : 0;
}

static int check(long n, uint64_t seed) {
    long bad = 0, runs = 0;
    rs = seed | 1;
    for (unsigned k = 0; k < sizeof CASES / sizeof CASES[0]; k++) {
        const struct crc_case *t = &CASES[k];
        long bad_here = 0;
        for (long i = 0; i < n; i++) {
            Ctx a, b, before;
            memset(&before, 0, sizeof before);
            for (int r = 0; r < 32; r++) before.x[r] = operand();
            memcpy(&a, &before, sizeof a);   /* (memcpy, not =: the padding too, for the memcmp) */
            memcpy(&b, &before, sizeof b);
            t->new_fn(&a);
            t->old_fn(&b);
            const uint32_t acc = t->rn == 31 ? 0 : (uint32_t)before.x[t->rn];
            const uint64_t val = t->rm == 31 ? 0 : before.x[t->rm];
            Ctx want;
            memcpy(&want, &before, sizeof want);
            want.x[t->rd] = ref_crc(t->castagnoli, 8 << t->sz, acc, val);
            runs++;
            if (memcmp(&a, &b, sizeof a) || memcmp(&a, &want, sizeof a)) {
                if (bad_here++ < 3)
                    printf("crc32 check: %s: acc %08x val %016llx: new %016llx old %016llx ref %016llx\n", t->name, acc,
                           (unsigned long long)val, (unsigned long long)a.x[t->rd], (unsigned long long)b.x[t->rd],
                           (unsigned long long)want.x[t->rd]);
            }
        }
        bad += bad_here;
    }
    printf("crc32 check: %u cases x %ld register files: %ld runs, %ld mismatches\n",
           (unsigned)(sizeof CASES / sizeof CASES[0]), n, runs, bad);
    return bad ? 1 : 0;
}

static double now_ns(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return ts.tv_sec * 1e9 + ts.tv_nsec;
}

static int bench(long n) {
    for (unsigned k = 0; k < sizeof BENCH / sizeof BENCH[0]; k++) {
        const struct crc_bench *t = &BENCH[k];
        double ns[2];
        uint64_t out[2];
        for (int which = 0; which < 2; which++) {
            Ctx c;
            memset(&c, 0, sizeof c);
            const double t0 = now_ns();
            out[which] = (which ? t->old_fn : t->new_fn)(&c, n);
            ns[which] = (now_ns() - t0) / n;
        }
        printf("crc32 bench: %s: %.2f ns now, %.2f ns with suyu's loop (%.1fx)%s\n", t->name, ns[0], ns[1], ns[1] / ns[0],
               out[0] == out[1] ? "" : " MISMATCH");
        if (out[0] != out[1]) return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (WRONG_PATH) {
        printf("crc32: this build's CRC32C path is %s, not the one EXPECT_SSE42 names\n",
               A64_CRC32C_SSE42 ? "SSE4.2" : "the tables");
        return 4;
    }
#if EXPECT_SSE42
    {
        unsigned a, b, c, d;
        if (!__get_cpuid(1, &a, &b, &c, &d) || !(c & bit_SSE4_2)) return 3;
    }
#endif
    if (argc >= 2 && !strcmp(argv[1], "kat")) return kat();
    if (argc >= 4 && !strcmp(argv[1], "check")) return check(atol(argv[2]), strtoull(argv[3], NULL, 10));
    if (argc >= 3 && !strcmp(argv[1], "bench")) return bench(atol(argv[2]));
    fprintf(stderr, "usage: lift_crc32_test kat | check <n> <seed> | bench <n>\n");
    return 2;
}
