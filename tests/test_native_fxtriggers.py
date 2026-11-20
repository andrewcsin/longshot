"""HOS_NATIVE_FXTRIGGERS: the native "set the emitter's matrix" of the game's effect link (host/fxt_kernels.c,
host/oot_fxtriggers.c, nx2/oot_patches.py patch_fxtriggers), compiled as it is over a small stand-in guest memory (no
game data):

- nx2/oot_patches.py puts one gate first in f_8012ba70 (once, again on a patched text changes nothing), with its
  declarations, on the supported build only;
- the kernel against a model of the game's instructions written here, lane by lane (the copy's loads, FMUL / EXT / FADD
  .2s / FADDP, FSQRT, FCMP and the three branches, FRSQRTE from the Arm pseudocode's estimate written out a second
  way, FRSQRTS by a fused multiply-add, FCMEQ / BIC, ZIP1 and the moves; every register the routine leaves and the 80
  bytes it stores), on rotations times scales, zero axes of both signs, fourth lanes, single-lane axes and scales to
  the class's edges: equal; it declines, writing nothing, on a NaN, an infinity, a subnormal or a value outside
  [2^-31, 2^31) in an axis, and takes any bits in the fourth row;
- the hook: unset or 0, it answers nothing and its gate reads 0 after the first call; on, it writes the copy, the 80
  result bytes, x8..x14, v0..v7, v16..v19 and NZCV, marks both blocks written, and touches nothing else (FPSR as it
  was); a matrix inside the object is read as the game reads it (on the copy's place; on its later words), and one
  across the word the routine stores early is left to the lifted routine; it leaves to the lifted routine, writing
  nothing, an FPCR with a bit but FZ, FPSR.IXC clear, an object or matrix past the window or across a 4 GB line, a
  NaN axis; check: the lifted routine runs and its result stays, a difference in memory or registers or a new FPSR
  flag is logged;
  another game build: off.
- the routine is a leaf (88 instructions, no call): the hook calls nothing but the lifted routine in check mode.

Bit-for-bit equality with the game's own routine (Unicorn on the game's image: every register, NZCV, FPSR, memory, no
call out) needs the game: checked locally, not here (longshot-dev notes of the fxtriggers session).

    python -I -B tests/test_native_fxtriggers.py [--cxx clang++]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
ENV_ON_H = str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches  # noqa: E402

LIFTED = ('#include "a64.h"\n'
          "void f_8012ba70(Ctx *__restrict A64_NOESC c) {\n"
          "    c->x[11]=recomp_load64(c,c->x[1] + 8);\n"
          "}\n"
          "void f_8012bbd0(Ctx *__restrict A64_NOESC c) {\n"
          "}\n")

HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
typedef struct { uint64_t x[32]; uint64_t pc; uint8_t n, z, c, v; int halted; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; } Ctx;
typedef void (*A64Fn)(Ctx *);
#define WINDOW 0x40000ull   /* (64 pages of guest memory) */
extern uint8_t *window;
extern int alias_4g;   /* (the 4 GB line's test: every address answered by its low 16 bits, so only the hook's own rule declines) */
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (alias_4g) return n <= WINDOW - (a & 0xffffull) ? window + (a & 0xffffull) : (void *)0;
    return a < WINDOW && n <= WINDOW - a ? window + a : (void *)0;
}
void test_written(const void *p, size_t n);
#define HOS_WRITTEN(p, n) test_written((p), (n))
extern char hos_main_build_id[];
void hos_log(const char *fmt, ...);
@GATE@
'''

FIXTURE = r'''
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hos.h"
#include "fxt_kernels.h"
int hos_fxt_8012ba70(Ctx *c, A64Fn lifted);
extern volatile int hos_fxt_on_8012ba70;
uint8_t *window;
int alias_4g;
char hos_main_build_id[64] = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";
static int logged_diff, lifted_calls, lifted_bad;
static uint64_t marked[8][2];
static int marks;
void test_written(const void *p, size_t n) {
    if (marks < 8) marked[marks][0] = (uint64_t)((const uint8_t *)p - window), marked[marks][1] = n;
    marks++;
}
void hos_log(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt), vsnprintf(line, sizeof line, fmt, ap), va_end(ap);
    if (strstr(line, "DIFFERENT from")) logged_diff++;
    printf("  log: %s\n", line);
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

/* ---- the model: the game's instructions one by one on registers of four lanes, plain IEEE single precision (for
   the class's values the host's float is Arm's). Written apart from the kernel: FRSQRTE by the Arm pseudocode's
   integer estimate, FRSQRTS by fmaf (one rounding) ---- */
typedef struct { float f[4]; } V;
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static float frsqrte(float x) {   /* (positive normal x) */
    const uint32_t u = fb(x);
    int exp = (int)(u >> 23);
    uint64_t frac = ((uint64_t)(u & 0x7fffff)) << 29;           /* the fraction as binary64's 52 bits */
    uint32_t scaled = (exp & 1) ? (uint32_t)(0x80 | (frac >> 45)) : (uint32_t)(0x100 | (frac >> 44));   /* 9 bits, 128..511 */
    /* RecipSqrtEstimate(a): a in 128..511 */
    uint32_t a = scaled;
    if (a < 256) a = a * 2 + 1; else a = ((a >> 1) << 1), a = (a + 1) * 2;
    uint32_t b = 512;
    while (a * (b + 1) * (b + 1) < (1u << 28)) b++;
    const uint32_t est = (b + 1) / 2;                            /* 256..511 */
    const int rexp = (3 * 127 - 1 - exp) / 2;
    return bf(((uint32_t)rexp << 23) | ((est & 0xff) << 15));
}
static float frsqrts(float a, float b) { return fmaf(-a, b, 3.0f) * 0.5f; }
static V mul(V a, V b) { V r; for (int k = 0; k < 4; k++) r.f[k] = a.f[k] * b.f[k]; return r; }
static V zero(void) { V r = {{0, 0, 0, 0}}; return r; }
static V rsq(V L, V row, V *last) {   /* FRSQRTE, two steps, the product with the row, BIC by FCMEQ L, 0 */
    V e, t, s, r;
    for (int k = 0; k < 4; k++) e.f[k] = frsqrte(L.f[k]);
    t = mul(L, e);
    for (int k = 0; k < 4; k++) s.f[k] = frsqrts(e.f[k], t.f[k]);
    e = mul(e, s);
    t = mul(L, e);
    for (int k = 0; k < 4; k++) s.f[k] = frsqrts(e.f[k], t.f[k]);
    e = mul(e, s);
    r = mul(row, e);
    for (int k = 0; k < 4; k++) if (L.f[k] == 0.0f) r.f[k] = 0.0f;
    *last = s;
    return r;
}
static V len2(V row) {   /* FMUL .4s; EXT #8; FADD .2s; FADDP .2s; MOV d[1], d[0] */
    const V q = mul(row, row);
    const float t0 = q.f[2] + q.f[0], t1 = q.f[3] + q.f[1], L = t0 + t1;
    V r = {{L, L, L, L}};
    return r;
}
static V vsqrt(V a) { V r; for (int k = 0; k < 4; k++) r.f[k] = sqrtf(a.f[k]); return r; }
/* src: the matrix (64 bytes); r: in v19, out everything the routine leaves */
static void model(const uint8_t *src, FxtMtxRegs *r) {
    uint64_t w[8];
    memcpy(w, src, 64);
    r->x[0] = w[7], r->x[1] = w[5], r->x[2] = w[3], r->x[3] = w[6], r->x[4] = w[4], r->x[5] = w[2], r->x[6] = w[0];
    V v0, v1, v2, v3, v4, v5, v6, v7, v16, v17, v18, v19;
    memcpy(&v19, r->w[3], 16);
    v7 = zero();
    memcpy(&v17, src, 16), memcpy(&v3, src + 16, 16), memcpy(&v0, src + 32, 16);
    v18 = len2(v17);
    v16 = len2(v3);
    v1 = vsqrt(v18);
    v5 = zero();
    v6 = len2(v0);
    v2 = vsqrt(v16);
    v4 = vsqrt(v6);
    if (v1.f[0] > 0.0f) {                                   /* B.GT 0x8012bb64 */
        v7 = rsq(v18, v17, &v19);
        for (int k = 0; k < 4; k++) v17.f[k] = bf(v18.f[k] == 0.0f ? 0xffffffffu : 0);   /* FCMEQ's mask */
    }
    if (v2.f[0] > 0.0f) {                                   /* B.GT 0x8012bb94 */
        v5 = rsq(v16, v3, &v17);
    }
    memcpy(&v3, src + 48, 16);                              /* LDR q3, [x0, #0xa0] */
    v16 = zero();
    if (v4.f[0] > 0.0f) {                                   /* B.GT 0x8012bb1c */
        const V L = v6;
        v16 = rsq(L, v0, &v17);
        for (int k = 0; k < 4; k++) v6.f[k] = bf(L.f[k] == 0.0f ? 0xffffffffu : 0);
    }
    r->nzcv = v4.f[0] > 0.0f ? 2 : v4.f[0] == 0.0f ? 6 : 8;
    v0.f[0] = v1.f[0], v0.f[1] = v2.f[0], v0.f[2] = v4.f[0], v0.f[3] = 0.0f;   /* ZIP1 .2s; MOVI d1; MOV v1.s[0]; MOV v0.d[1] */
    v1 = zero(), v1.f[0] = v4.f[0];
    const V *v[8] = {&v0, &v1, &v2, &v3, &v4, &v5, &v6, &v7}, *wv[4] = {&v16, &v17, &v18, &v19};
    for (int i = 0; i < 8; i++) memcpy(r->v[i], v[i], 16);
    for (int i = 0; i < 4; i++) memcpy(r->w[i], wv[i], 16);
    memcpy(r->out, &v7, 16), memcpy(r->out + 0x10, &v5, 16), memcpy(r->out + 0x20, &v16, 16);
    memcpy(r->out + 0x30, &v3, 16), memcpy(r->out + 0x40, &v0, 16);
}

/* ---- inputs ---- */
static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(void) { rs ^= rs << 13, rs ^= rs >> 7, rs ^= rs << 17; return (uint32_t)rs; }
static float fr(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() >> 8) / 16777216.0f; }
enum { OBJ = 0x1000, MTX = 0x3000 };
/* a rotation (from a random unit quaternion) times a scale per axis, a position; kind picks the variation */
static void matrix(uint8_t *out, int kind) {
    float q[4], n = 0, m[4][4];
    for (int k = 0; k < 4; k++) q[k] = fr(-1, 1), n += q[k] * q[k];
    n = sqrtf(n) + 1e-9f;
    const float w = q[0] / n, x = q[1] / n, y = q[2] / n, z = q[3] / n;
    const float rot[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)},
                             {2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)},
                             {2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)}};
    for (int i = 0; i < 3; i++) {
        float s = kind == 1 ? ldexpf(fr(1, 2), (int)(rnd() % 40) - 20) : fr(0.05f, 20.0f);
        for (int k = 0; k < 3; k++) m[i][k] = rot[i][k] * s;
        m[i][3] = kind == 2 ? fr(-3, 3) : 0.0f;
        if (kind == 3 && rnd() % 2) for (int k = 0; k < 4; k++) m[i][k] = rnd() % 2 ? 0.0f : -0.0f;
        if (kind == 4) { const int one = (int)(rnd() % 4); for (int k = 0; k < 4; k++) m[i][k] = k == one ? fr(-8, 8) : 0.0f; }
    }
    for (int k = 0; k < 3; k++) m[3][k] = fr(-5000, 5000);
    m[3][3] = 1.0f;
    memcpy(out, m, 64);
    if (kind == 5) for (int k = 0; k < 4; k++) { const uint32_t u = rnd(); memcpy(out + 48 + 4 * k, &u, 4); }   /* (the fourth row: any bits) */
}
/* the kernel's class, written again: every lane of the three axes zero or of magnitude in [2^-31, 2^31) */
static int in_class(const uint8_t *m) {
    for (int k = 0; k < 12; k++) {
        uint32_t u;
        memcpy(&u, m + 4 * k, 4);
        u &= 0x7fffffffu;
        if (u != 0 && (u < 0x30000000u || u >= 0x4f000000u)) return 0;
    }
    return 1;
}
static FxtMtxRegs regs0(void) {
    FxtMtxRegs r;
    memset(&r, 0xa5, sizeof r);
    for (int i = 0; i < 4; i++) r.w[i][0] = ((uint64_t)rnd() << 32) | rnd(), r.w[i][1] = ((uint64_t)rnd() << 32) | rnd();
    return r;
}

static void kernels(void) {
    long taken = 0, paths[8] = {0};
    uint8_t src[64];
    for (int it = 0; it < 120000; it++) {
        matrix(src, it % 6);
        FxtMtxRegs want = regs0(), a = want, keep = want;
        model(src, &want);
        const int t = fxt_mtx_8012ba70(src, &a);
        CHECK(t == in_class(src));   /* (a rotation's lane can fall below 2^-31: declined, as every value outside the class) */
        if (!t) { CHECK(!memcmp(&a, &keep, sizeof a)); continue; }
        CHECK(!memcmp(a.x, want.x, sizeof a.x) && !memcmp(a.v, want.v, sizeof a.v) && !memcmp(a.w, want.w, sizeof a.w));
        CHECK(a.nzcv == want.nzcv && !memcmp(a.out, want.out, sizeof a.out));
        float len[4];
        memcpy(len, a.out + 0x40, 16);
        paths[(len[0] > 0) | (len[1] > 0) << 1 | (len[2] > 0) << 2]++, taken++;
    }
    printf("  %ld of 120000 taken; by which axes are not zero (bit 0 the first): %ld %ld %ld %ld %ld %ld %ld %ld\n", taken,
           paths[0], paths[1], paths[2], paths[3], paths[4], paths[5], paths[6], paths[7]);
    CHECK(taken > 118000);
    for (int k = 0; k < 8; k++) CHECK(paths[k] > 100);
    puts("PASS: kernel: equal to the model of the game's instructions (registers, flags, the 80 bytes) on rotations and scales, zero axes, fourth lanes, single-lane axes, scales to 2^+-20, any fourth row");
    /* declines: one lane of an axis outside the class; the registers and bytes untouched */
    struct { const char *why; uint32_t bits; } no[] = {
        {"a NaN", 0x7fc00000u}, {"an infinity", 0xff800000u}, {"a subnormal", 0x00000001u}, {"2^31", 0x4f000000u},
        {"below 2^-31", 0x2fffffffu}, {"FLT_MAX", 0x7f7fffffu}, {"a negative subnormal", 0x807fffffu},
    };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++)
        for (int lane = 0; lane < 12; lane++) {
            matrix(src, 0);
            memcpy(src + 4 * lane, &no[i].bits, 4);
            FxtMtxRegs a = regs0(), keep = a;
            if (fxt_mtx_8012ba70(src, &a) || memcmp(&a, &keep, sizeof a)) {
                fprintf(stderr, "FAIL: the kernel answered (or wrote) for %s in lane %d\n", no[i].why, lane);
                exit(1);
            }
        }
    /* the class's edges are inside: 2^-31 and just below 2^31 */
    matrix(src, 4);
    const uint32_t lo = 0x30000000u, hi = 0x4effffffu;
    memset(src, 0, 48);
    memcpy(src, &lo, 4), memcpy(src + 20, &hi, 4), memcpy(src + 40, &lo, 4), memcpy(src + 44, &hi, 4);
    FxtMtxRegs want = regs0(), a = want;
    model(src, &want);
    CHECK(fxt_mtx_8012ba70(src, &a) == 1 && !memcmp(&a, &want, sizeof a));
    puts("PASS: kernel: a NaN, an infinity, a subnormal or a value outside [2^-31, 2^31) in any lane of an axis is declined, nothing written; the edges themselves are taken");
}

/* ---- the hook ---- */
static void lifted(Ctx *c) {   /* (the model as the lifted routine: memory and registers) */
    FxtMtxRegs r;
    uint8_t m[64];
    memcpy(r.w, c->vreg[16], sizeof r.w);
    memcpy(m, window + (c->x[1] & 0xffffull), 64);
    model(m, &r);
    uint8_t *o = window + (c->x[0] & 0xffffull);
    memcpy(o + 0x70, m, 64), memcpy(o + 0x270, r.out, 0x50);
    if (lifted_bad == 1) o[0x271] ^= 1;
    if (lifted_bad == 2) r.v[5][0] ^= 1;
    if (lifted_bad == 3) c->fpsr |= 1;
    memcpy(&c->x[8], r.x, sizeof r.x), memcpy(c->vreg[0], r.v, sizeof r.v), memcpy(c->vreg[16], r.w, sizeof r.w);
    lifted_calls++;
}
static Ctx ctx(uint64_t obj, uint64_t mtx) {
    Ctx c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < 32; i++) c.x[i] = 0x1000 + i, c.vreg[i][0] = 0x55 + i, c.vreg[i][1] = 0x77 + i;
    c.x[0] = obj, c.x[1] = mtx, c.fpsr = 0x10, c.n = 1, c.v = 1;
    return c;
}
static void fill(void) { for (unsigned i = 0; i < 0x4000; i++) window[i] = (uint8_t)rnd(); }
/* the hook's result against the model's, the whole window and context compared */
static void expect_taken(uint64_t obj, uint64_t mtx, int kind, uint64_t fpcr) {
    fill();
    uint8_t m[64];
    do matrix(m, kind); while (!in_class(m));
    memcpy(window + mtx, m, 64);
    static uint8_t before[0x4000];
    memcpy(before, window, sizeof before);
    Ctx c = ctx(obj, mtx), k = c;
    c.fpcr = k.fpcr = fpcr;
    marks = 0;
    CHECK(hos_fxt_8012ba70(&c, lifted) == 1 && lifted_calls == 0);
    FxtMtxRegs w;
    memcpy(w.w, k.vreg[16], sizeof w.w);
    model(m, &w);
    memcpy(before + obj + 0x70, m, 64), memcpy(before + obj + 0x270, w.out, 0x50);
    CHECK(!memcmp(window, before, sizeof before));           /* (the two blocks, and not a byte besides) */
    memcpy(&k.x[8], w.x, sizeof w.x), memcpy(k.vreg[0], w.v, sizeof w.v), memcpy(k.vreg[16], w.w, sizeof w.w);
    k.n = (uint8_t)(w.nzcv >> 3 & 1), k.z = (uint8_t)(w.nzcv >> 2 & 1), k.c = (uint8_t)(w.nzcv >> 1 & 1), k.v = (uint8_t)(w.nzcv & 1);
    CHECK(!memcmp(&c, &k, sizeof c));                        /* (x8..x14, v0..v7, v16..v19, NZCV; FPSR and the rest as they were) */
    CHECK(marks == 2 && marked[0][0] == obj + 0x70 && marked[0][1] == 64 && marked[1][0] == obj + 0x270 && marked[1][1] == 0x50);
}
static void hook_on(void) {
    for (int it = 0; it < 3000; it++) expect_taken(OBJ, MTX, it % 6, it & 1 ? 1u << 24 : 0);   /* (FZ is no reason to decline) */
    puts("PASS: on: the copy and the 80 result bytes written and marked, x8..x14, v0..v7, v16..v19 and NZCV as the game's routine leaves them, FPSR and everything else as it was");
    /* the matrix inside the object: on the copy's place, on the copy's later words, before it, on the results */
    const int offs[] = {0x70, 0x80, 0x90, 0xb0, 0x38, 0x30, 0x270, 0x260, 0x2a0, 0x230};
    for (unsigned i = 0; i < sizeof offs / sizeof offs[0]; i++)
        for (int it = 0; it < 200; it++) expect_taken(OBJ, OBJ + (uint64_t)offs[i], it % 6, 0);
    puts("PASS: on: a matrix inside the object (the copy's own place, its later words, the results' place) is read as the game reads it: before any store but the early one");
    struct { const char *why; uint64_t obj, mtx, fpcr, fpsr; int nan, alias; } no[] = {
        {"default NaN", OBJ, MTX, 1u << 25, 0x10, 0, 0},
        {"round toward +inf", OBJ, MTX, 1u << 22, 0x10, 0, 0},
        {"the host's inhibit bit", OBJ, MTX, 1ull << 32, 0x10, 0, 0},
        {"FPSR.IXC clear", OBJ, MTX, 0, 0x9f & ~0x10u, 0, 0},
        {"an object past the window", WINDOW - 0x2b0, MTX, 0, 0x10, 0, 0},
        {"a matrix past the window", OBJ, WINDOW - 0x3f, 0, 0x10, 0, 0},
        {"a NaN axis", OBJ, MTX, 0, 0x10, 1, 0},
        {"an object across a 4 GB line", 0xfffffe00ull, MTX, 0, 0x10, 0, 1},
        {"a matrix across a 4 GB line", OBJ, 0xffffffe0ull, 0, 0x10, 0, 1},
        {"a matrix across the early store (first byte)", OBJ, OBJ + 0x7f, 0, 0x10, 0, 0},
        {"a matrix across the early store (four bytes on)", OBJ, OBJ + 0x74, 0, 0x10, 0, 0},
        {"a matrix ending in the early store", OBJ, OBJ + 0x39, 0, 0x10, 0, 0},
        {"a matrix on the early store's word", OBJ, OBJ + 0x78, 0, 0x10, 0, 0},
    };
    static uint8_t before[0x40000];
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        fill();
        matrix(window + MTX, 0);
        if (!no[i].alias && no[i].mtx < 0x4000) matrix(window + no[i].mtx, 0);
        if (no[i].nan) memcpy(window + MTX + 0x24, "\x00\x00\xc0\x7f", 4);
        alias_4g = no[i].alias;
        Ctx c = ctx(no[i].obj, no[i].mtx);
        c.fpcr = no[i].fpcr, c.fpsr = no[i].fpsr;
        Ctx keep = c;
        memcpy(before, window, WINDOW);
        marks = 0;
        if (hos_fxt_8012ba70(&c, lifted) != 0 || memcmp(&c, &keep, sizeof c) || memcmp(before, window, WINDOW) || marks) {
            fprintf(stderr, "FAIL: the hook answered (or wrote) for %s\n", no[i].why);
            exit(1);
        }
    }
    alias_4g = 1;   /* (the same object above the 4 GB line, not across it: answered) */
    fill();
    do matrix(window + MTX, 0); while (!in_class(window + MTX));
    Ctx c = ctx(0x100000000ull + OBJ, MTX);
    CHECK(hos_fxt_8012ba70(&c, lifted) == 1);
    alias_4g = 0;
    /* a matrix that ends just before, or starts just after, the early store's word is not across it */
    expect_taken(OBJ, OBJ + 0x38, 0, 0), expect_taken(OBJ, OBJ + 0x80, 0, 0);
    CHECK(lifted_calls == 0);
    puts("PASS: on: another float mode, IXC clear, memory past the window or across a 4 GB line, a NaN and a matrix across the word stored early are left to the lifted routine, nothing written or marked");
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "off";
    window = calloc(1, WINDOW);
    CHECK(window != NULL);
    if (!strcmp(mode, "kernels")) {
        kernels();
        return 0;
    }
    if (!strcmp(mode, "off")) {
        fill();
        do matrix(window + MTX, 0); while (!in_class(window + MTX));
        static uint8_t before[0x4000];
        memcpy(before, window, sizeof before);
        Ctx c = ctx(OBJ, MTX), keep = c;
        CHECK(hos_fxt_8012ba70(&c, lifted) == 0 && !memcmp(&c, &keep, sizeof c) && hos_fxt_on_8012ba70 == 0);
        CHECK(!memcmp(before, window, sizeof before) && !marks);
        puts("PASS: off: the hook answers nothing and its gate reads 0 after the first call");
        return 0;
    }
    if (!strcmp(mode, "other")) {
        strcpy(hos_main_build_id, "0123456789abcdef");
        fill(), matrix(window + MTX, 0);
        Ctx c = ctx(OBJ, MTX);
        CHECK(hos_fxt_8012ba70(&c, lifted) == 0 && hos_fxt_on_8012ba70 == 0);
        puts("PASS: another game build: off");
        return 0;
    }
    if (!strcmp(mode, "on")) {
        CHECK(hos_fxt_on_8012ba70 == 1);
        hook_on();
        CHECK(hos_fxt_on_8012ba70 == 1);
        return 0;
    }
    /* check: the hook writes nothing itself; the lifted routine's memory and registers stay */
    int ran = 0;
    for (int it = 0; it < 500; it++) {
        fill(), matrix(window + MTX, it % 6);
        Ctx c = ctx(OBJ, MTX), k = c;
        marks = 0;
        CHECK(hos_fxt_8012ba70(&c, lifted) == in_class(window + MTX) && logged_diff == 0 && marks == 0);
        if (in_class(window + MTX)) {   /* (taken: the lifted routine ran once, and what it wrote is there) */
            FxtMtxRegs w;
            memcpy(w.w, k.vreg[16], sizeof w.w);
            model(window + MTX, &w);
            CHECK(lifted_calls == ++ran && !memcmp(window + OBJ + 0x70, window + MTX, 64) && !memcmp(window + OBJ + 0x270, w.out, 0x50));
            CHECK(!memcmp(&c.x[8], w.x, sizeof w.x) && !memcmp(c.vreg[0], w.v, sizeof w.v) && !memcmp(c.vreg[16], w.w, sizeof w.w));
        } else {
            CHECK(lifted_calls == ran);
        }
    }
    CHECK(ran > 480);
    for (int bad = 1; bad <= 3; bad++) {
        lifted_bad = bad;
        fill();
        do matrix(window + MTX, 0); while (!in_class(window + MTX));
        Ctx c = ctx(OBJ, MTX);
        const int calls = lifted_calls;
        CHECK(hos_fxt_8012ba70(&c, lifted) == 1 && lifted_calls == calls + 1 && logged_diff == bad);
        FxtMtxRegs w;
        memcpy(w.w, ctx(OBJ, MTX).vreg[16], sizeof w.w);
        model(window + MTX, &w);
        if (bad == 1) CHECK(window[OBJ + 0x271] == (uint8_t)(w.out[1] ^ 1));     /* (the lifted result is the one kept) */
        if (bad == 2) CHECK(c.vreg[5][0] == (w.v[5][0] ^ 1));
        if (bad == 3) CHECK(c.fpsr == 0x11);
    }
    puts("PASS: check: the lifted routine runs and is kept; a difference in the stored bytes, in a register or a new FPSR flag is logged");
    return 0;
}
'''


def gate():
    """RECOMP_FPX_OPEN and its masks, as the vendored translator defines them for the lifted code"""
    t = (ROOT / "third_party" / "a64-kit" / "lift" / "suyu" / "arm64_to_c.h").read_text(encoding="utf-8")
    lines = [m.group(0) for name in ("INHIBIT", "FPCR_MASK", "OPEN")
             for m in [re.search(r"^#define RECOMP_FPX_%s\b.*$" % name, t, re.M)] if m]
    assert len(lines) == 3, "the translator's RECOMP_FPX_OPEN gate was not found"
    return "\n".join(lines)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++")
    a = p.parse_args()

    out, counts, _ = oot_patches.patch_file(LIFTED, "code_hot.c", True)
    assert counts["fxtriggers gates"] == len(oot_patches.FXT_GATES) == 1
    head = "void f_8012ba70(Ctx *__restrict A64_NOESC c) {\n"
    g = oot_patches.FXT_GATE % (("8012ba70",) * 3)
    assert out.count(g) == 1 and out.index(g) == out.index(head) + len(head), "the gate is not f_8012ba70's first statement"
    assert out.count(oot_patches.FXT_DECL % ("8012ba70", "8012ba70")) == 1
    assert "hos_fxt_" not in out[out.index("void f_8012bbd0("):], "another function was gated"
    again, counts2, _ = oot_patches.patch_file(out, "code_hot.c", True)
    assert again == out and counts2["fxtriggers gates"] == 1, "a second run changed the text"
    plain, counts3, _ = oot_patches.patch_file(LIFTED, "code_hot.c", False)
    assert plain == LIFTED and not counts3["fxtriggers gates"], "the gate is made on builds other than the supported one"
    print("PASS: nx2/oot_patches.py: the gate first in f_8012ba70, once, with its declarations, the supported build only")

    cc = shutil.which(a.cxx) or shutil.which("clang++") or shutil.which("g++")
    if not cc:
        print("SKIP: no C compiler")
        return
    with tempfile.TemporaryDirectory(prefix="native-fxtriggers-") as tmp:
        tmp = Path(tmp)
        (tmp / "hos.h").write_text(HOS_H.replace("@GATE@", gate()), encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        # (beside the stand-in hos.h: an include in quotes looks in the including file's folder first)
        for f in ("oot_fxtriggers.c", "fxt_kernels.c", "fxt_kernels.h"):
            (tmp / f).write_text((ROOT / "host" / f).read_text(encoding="utf-8"), encoding="utf-8")
        for tag, extra in (("SQRTSS", []), ("plain C", ["-DFXT_NO_SSE2"])):
            exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
            subprocess.run([cc, "-x", "c", "-std=gnu11", "-O2", "-ffp-contract=off", "-Wall", "-Wextra", "-Werror", "-include",
                            ENV_ON_H, "-I", str(tmp)] + extra + [str(tmp / "fixture.c"), str(tmp / "oot_fxtriggers.c"),
                            str(tmp / "fxt_kernels.c"), "-lm", "-o", str(exe)], check=True)
            env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_NATIVE_FXTRIGGERS")}
            print("the kernel's square root by %s:" % tag)
            for mode, value in (("kernels", None), ("off", None), ("off", "0"), ("on", "1"), ("check", "check"), ("other", "1")):
                run_env = dict(env) if value is None else dict(env, HOS_NATIVE_FXTRIGGERS=value)
                r = subprocess.run([str(exe), mode], env=run_env, capture_output=True, text=True)
                print("\n".join(line for line in r.stdout.splitlines() if line.startswith(("PASS", "  "))))
                if r.returncode:
                    raise SystemExit("FAIL (%s, %s):\n%s%s" % (mode, value, r.stdout, r.stderr))


if __name__ == "__main__":
    main()
