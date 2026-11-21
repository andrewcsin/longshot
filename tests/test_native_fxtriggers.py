"""HOS_NATIVE_FXTRIGGERS: the native "set the emitter's matrix" of the game's effect link and the native "angle against an
axis as a fraction between two limits" of its per-sound update (host/fxt_kernels.c, host/oot_fxtriggers.c,
nx2/oot_patches.py patch_fxtriggers), compiled as they are over a small stand-in guest memory (no game data):

- nx2/oot_patches.py puts one gate first in f_8012ba70 and in f_806fe5f0 (once, again on a patched text changes
  nothing), with their declarations, on the supported build only;
- the kernel against a model of the game's instructions written here, lane by lane (the copy's loads, FMUL / EXT / FADD
  .2s / FADDP, FSQRT, FCMP and the three branches, FRSQRTE from the Arm pseudocode's estimate written out a second
  way, FRSQRTS by a fused multiply-add, FCMEQ / BIC, ZIP1 and the moves; every register the routine leaves and the 80
  bytes it stores), on rotations times scales, zero axes of both signs, fourth lanes, single-lane axes and scales to
  the class's edges: equal; it declines, writing nothing, on a NaN, an infinity, a subnormal or a value outside
  [2^-31, 2^31) in an axis, and takes any bits in the fourth row;
- concurrent first calls to the emitter kernel agree with the instruction model;
- the hook: 0 or off, it answers nothing and its gate reads 0 after the first call; on (unset or 1), it writes the copy, the 80
  result bytes, x8..x14, v0..v7, v16..v19 and NZCV, marks both blocks written, and touches nothing else (FPSR as it
  was); a matrix inside the object is read as the game reads it (on the copy's place; on its later words), and one
  across the word the routine stores early is left to the lifted routine; it leaves to the lifted routine, writing
  nothing, an FPCR with a bit but FZ, FPSR.IXC clear, an object or matrix past the window or across a 4 GB line, a
  NaN axis; check: the lifted routine runs and its result stays, a difference in memory or registers or a new FPSR
  flag is logged;
  another game build: off.
- the routine is a leaf (88 instructions, no call): the hook calls nothing but the lifted routine in check mode.
- f_806fe5f0, built with the host's fused multiply-add: the kernel against a second, differently written model of the
  routine (the matrix's inverse by cofactors, the position through it, the angle against the axis from a table, the
  spread, the fraction between the limits; every register the routine leaves and its frame of 0x60 bytes) over a
  stand-in arctangent table made here, on listeners' matrices and positions around them, exact positions on the
  axes and diagonals, the matrix's own origin, every axis pair, limits in and out of order: equal; it declines,
  writing nothing, a singular matrix, a NaN, a subnormal or an out-of-range value, an axis number above 2. The hook
  on: the frame, x8..x11, v0..v7, v16..v24 and NZCV written, the lifted paired stack store marked,
  nothing else; declines for the float
  mode, memory past the window, a position or a matrix inside the routine's own frame; check: a difference in the
  answer, the frame or a register is logged. Built without fused multiply-add every call is declined.

Bit-for-bit equality with the game's own routine (Unicorn on the game's image: every register, NZCV, FPSR, memory, no
call out) needs the game: checked locally, not here (longshot-dev notes of the fxtriggers session).

    python -I -B tests/test_native_fxtriggers.py [--cc clang]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
ENV_ON_H = str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")
sys.path.insert(0, str(ROOT / "tests"))
from compiler_command import parse_compiler  # noqa: E402
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches  # noqa: E402

LIFTED = ('#include "a64.h"\n'
          "void f_8012ba70(Ctx *__restrict A64_NOESC c) {\n"
          "    c->x[11]=recomp_load64(c,c->x[1] + 8);\n"
          "}\n"
          "void f_8012bbd0(Ctx *__restrict A64_NOESC c) {\n"
          "}\n"
          "void f_806fe5f0(Ctx *__restrict A64_NOESC c) {\n"
          "    c->x[8]=recomp_load32(c,c->x[1] + 36);\n"
          "}\n"
          "void f_806feb40(Ctx *__restrict A64_NOESC c) {\n"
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
extern uint8_t image_const[0x1000], image_slot[0x1000];   /* (the image's pages at 0x83e60000 and 0x84cb4000) */
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a >= 0x83e60000ull && n <= 0x1000 && a - 0x83e60000ull <= 0x1000 - n) return image_const + (a - 0x83e60000ull);
    if (a >= 0x84cb4000ull && n <= 0x1000 && a - 0x84cb4000ull <= 0x1000 - n) return image_slot + (a - 0x84cb4000ull);
    if (alias_4g) return n <= WINDOW - (a & 0xffffull) ? window + (a & 0xffffull) : (void *)0;
    return a < WINDOW && n <= WINDOW - a ? window + a : (void *)0;
}
void test_written(const void *p, size_t n);
#define HOS_WRITTEN(p, n) test_written((p), (n))
extern int filter_off;
#define A64_MARK(a, n) do { if (!filter_off) test_written(window + (uint64_t)(a), (size_t)(n)); } while (0)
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
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif
#include "hos.h"
#include "fxt_kernels.h"
int hos_fxt_8012ba70(Ctx *c, A64Fn lifted);
extern int hos_fxt_on_8012ba70;
uint8_t *window;
uint8_t image_const[0x1000], image_slot[0x1000];
int alias_4g;
int hos_fxt_806fe5f0(Ctx *c, A64Fn lifted);
extern int hos_fxt_on_806fe5f0;
char hos_main_build_id[64] = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";
static int logged_diff, lifted_calls, lifted_bad;
static uint64_t marked[8][2];
static int marks;
int filter_off;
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

/* All threads enter the kernel together before any other call has made its estimate table. */
static int concurrent_ready, concurrent_go;
#ifdef _WIN32
static DWORD WINAPI concurrent_mtx(LPVOID unused) {
#else
static void *concurrent_mtx(void *unused) {
#endif
    (void)unused;
    const float m[4][4] = {{1.0f, 2.0f, 3.0f, 4.0f}, {2.0f, 3.0f, 4.0f, 5.0f},
                           {3.0f, 4.0f, 5.0f, 6.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    FxtMtxRegs got, want;
    memset(&got, 0, sizeof got);
    want = got;
    model((const uint8_t *)m, &want);
    __atomic_add_fetch(&concurrent_ready, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&concurrent_go, __ATOMIC_ACQUIRE)) { }
    CHECK(fxt_mtx_8012ba70((const uint8_t *)m, &got));
    CHECK(!memcmp(got.x, want.x, sizeof got.x) && !memcmp(got.v, want.v, sizeof got.v) &&
          !memcmp(got.w, want.w, sizeof got.w) && got.nzcv == want.nzcv && !memcmp(got.out, want.out, sizeof got.out));
    return 0;
}

static void concurrent_first(void) {
    enum { N = 16 };
#ifdef _WIN32
    HANDLE threads[N];
    for (int i = 0; i < N; i++) CHECK((threads[i] = CreateThread(NULL, 0, concurrent_mtx, NULL, 0, NULL)) != NULL);
#else
    pthread_t threads[N];
    for (int i = 0; i < N; i++) CHECK(pthread_create(&threads[i], NULL, concurrent_mtx, NULL) == 0);
#endif
    while (__atomic_load_n(&concurrent_ready, __ATOMIC_ACQUIRE) != N) { }
    __atomic_store_n(&concurrent_go, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < N; i++) {
#ifdef _WIN32
        CHECK(WaitForSingleObject(threads[i], INFINITE) == WAIT_OBJECT_0);
        CHECK(CloseHandle(threads[i]));
#else
        CHECK(pthread_join(threads[i], NULL) == 0);
#endif
    }
    puts("PASS: concurrent first emitter calls match the model");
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

/* ==== f_806fe5f0: the angle against an axis as a fraction between two limits ==== */
#if (defined(__FMA__) && !defined(FXT_NO_FMA))
#define HAVE_FMA 1
#else
#define HAVE_FMA 0
#endif
enum { APOS = 0x5000, AMTX = 0x5100, ATAB = 0x6000, ASP = 0x8000 };
static struct { float s0; uint32_t lo, hi, ax, ax2; } an;
static int angle_lifted_calls, angle_lifted_bad;
/* a stand-in arctangent table (129 rows of {u32 angle, float slope to the next row}), the pointer to it and the
   short-length constant, where the routine looks for them in the image */
static void angle_image(void) {
    uint32_t base[130];
    for (int i = 0; i < 130; i++) base[i] = (uint32_t)(atan(i / 128.0) / 6.283185307179586 * 4294967296.0);
    for (int i = 0; i < 129; i++) {
        const float slope = (float)(base[i + 1] - base[i]);
        memcpy(window + ATAB + 8 * i, &base[i], 4), memcpy(window + ATAB + 8 * i + 4, &slope, 4);
    }
    const uint64_t at = ATAB;
    const float eps = 9.094947e-14f;
    memcpy(image_slot + 0xa78, &at, 8), memcpy(image_const + 0x4ac, &eps, 4);
}
static uint32_t nzcv_sub(uint32_t a, uint32_t b) {
    const int64_t wide = (int64_t)(int32_t)a - (int64_t)(int32_t)b;
    return (uint32_t)((int32_t)(a - b) < 0) << 3 | (uint32_t)(a == b) << 2 | (uint32_t)(a >= b) << 1 |
           (uint32_t)(wide > 2147483647 || wide < -2147483647 - 1);
}
/* The routine written a second way: by what it computes, each value named, the operations in the game's order (FMADD
   and FMSUB as fmaf: one rounding), and at the end every register and frame byte it leaves. No class: for ordinary
   values the host's float is Arm's. r: in s0 (v0), x11, the frame; out everything */
static void model_angle(const uint8_t *pos, const uint8_t *mtx, const uint8_t *tab, float eps, uint64_t sp, uint32_t lo,
                        uint32_t hi, uint32_t ax, uint32_t ax2, FxtAngleRegs *r) {
    float m[12], p[3], s0;
    memcpy(m, mtx, 48), memcpy(p, pos, 12), memcpy(&s0, &r->v[0][0], 4);
    /* the inverse by cofactors over the determinant, and minus the inverse times the translation */
    const float c0 = fmaf(m[6], m[8], -(m[10] * m[4])), c1 = fmaf(m[5], m[10], -(m[6] * m[9])), c2 = fmaf(m[4], m[9], -(m[5] * m[8]));
    const float det = fmaf(m[2], c2, fmaf(m[0], c1, m[1] * c0));
    const float inv = 1.0f / det;
    const float A = c1 * inv;
    const float B = -(fmaf(m[1], m[10], -(m[2] * m[9])) * inv);
    const float Cc = fmaf(m[1], m[6], -(m[2] * m[5])) * inv;
    const float E = -(fmaf(m[4], m[10], m[8] * -m[6]) * inv);
    const float D = fmaf(m[0], m[10], -(m[2] * m[8])) * inv;
    const float F = -(fmaf(m[0], m[6], -(m[2] * m[4])) * inv);
    const float G = c2 * inv;
    const float H = -(fmaf(m[0], m[9], -(m[1] * m[8])) * inv);
    const float I = fmaf(m[0], m[5], -(m[1] * m[4])) * inv;
    const float tx = fmaf(-Cc, m[11], fmaf(-A, m[3], -(m[7] * B)));
    const float ty = fmaf(-F, m[11], fmaf(-E, m[3], -(m[7] * D)));
    const float tz = fmaf(-I, m[11], fmaf(-G, m[3], -(m[7] * H)));
    const float Bp = B * p[1];
    float q[3];
    q[0] = tx + fmaf(Cc, p[2], fmaf(A, p[0], Bp));
    q[1] = ty + fmaf(F, p[2], fmaf(E, p[0], D * p[1]));
    q[2] = tz + fmaf(I, p[2], fmaf(G, p[0], H * p[1]));
    /* q against the axis: the dot product and the cross product's length */
    static const float unit[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    const float *a = unit[ax];
    const float dot = fmaf(q[2], a[2], fmaf(q[0], a[0], q[1] * a[1]));
    const float cx = fmaf(q[1], a[2], -(a[1] * q[2]));
    const float n7 = -(a[2] * q[0]);
    const float cy = fmaf(q[2], a[0], n7), cz = fmaf(q[0], a[1], -(a[0] * q[1]));
    const float len2 = fmaf(cz, cz, fmaf(cx, cx, cy * cy));
    const float y = sqrtf(len2);
    uint64_t x8 = 0, x9 = 1, x10 = sp - 0x60 + 0x2c, x11 = r->x[3];
    uint32_t ang = 0, v1hi = 0, s4b = 0, nz = 0;
    float s1, s2 = y, s3 = len2, ans = 0;
    if (!(len2 == 0 && dot == 0)) {   /* the arctangent by the table, by quadrant, folded to 0..2^31 */
        float ratio;
        uint32_t off = 0, base;
        int mode;
        if (dot < 0) {
            if (y <= -dot) ratio = y / -dot, off = 0x80000000u, mode = 1;
            else ratio = -dot / y, off = 0x40000000u, mode = 2;
        } else if (dot < y) {
            ratio = dot / y, off = 0x40000000u, mode = 1;
        } else {
            ratio = y / dot, mode = 0;
        }
        if (mode) x10 = off;
        const float scaled = ratio * 128.0f;
        const int row = (int)scaled;
        float slope;
        memcpy(&base, tab + 8 * row, 4), memcpy(&slope, tab + 8 * row + 4, 4);
        const uint32_t part = (uint32_t)(slope * (scaled - (float)row));
        ang = mode == 0 ? base + part : mode == 1 ? off - base - part : base + off + part;
        if (ang >= 0x80000001u) ang = 0u - ang;
        x8 = ang, x9 = 0x80000001u, s2 = slope;
    }
    s1 = 1.0f;
    uint8_t *frm = r->frame;
    const uint32_t one = 0x3f800000u;
    memset(frm + 0x2c, 0, 0x24);
    memcpy(frm + 0x2c, &one, 4), memcpy(frm + 0x3c, &one, 4), memcpy(frm + 0x4c, &one, 4), memcpy(frm + 0x50, q, 12);
    int answered = 0;
    if (s0 < 1.0f && ax2 != ax) {     /* the spread: the angle over (1 - s0) (1 - |q[ax2]| / length) + s0 */
        static const int32_t third[3][3] = {{0, 2, 1}, {2, 1, 0}, {1, 0, 2}};
        memcpy(frm + 8, third, 36);
        x11 = sp - 0x60 + 8, x10 = (uint64_t)third[ax][ax2], x9 = 0x83e60000u;
        float u = q[ax2], v = q[third[ax][ax2]], share = 0;
        if (u < 0) u = -u;
        if (v < 0) v = -v;
        const float len = sqrtf(fmaf(v, v, u * u));
        memcpy(&s4b, &eps, 4);
        if (!(len <= eps)) x9 = 0x7f800000u, s4b = 0x7f800000u, share = u * (1.0f / len);
        s2 = 1.0f, s3 = 1.0f - s0, s1 = 1.0f - share;
        s0 = fmaf(s3, s1, s0);
        if (s0 == 0) {
            answered = 1, nz = 6, ans = 0;
        } else {
            float f = (float)ang / s0;
            const float cap = 2147483648.0f;
            if (f > cap) f = cap;
            ang = (uint32_t)f, x8 = ang, s1 = cap, v1hi = 0x4f000000u;
        }
    }
    if (!answered) {                  /* the fraction between the limits */
        x9 = (uint32_t)(ang - lo), nz = nzcv_sub(ang, lo);
        if (ang <= lo) {
            ans = 0;
        } else {
            nz = nzcv_sub(ang, hi);
            if (ang >= hi) ans = 1.0f;
            else x8 = (uint32_t)(hi - lo), s1 = (float)(hi - lo), v1hi = 0, ans = (float)(ang - lo) / s1;
        }
    }
    const float lane0[8] = {ans, s1, s2, s3, 0, q[0], a[1], n7}, wide[9] = {cx, Bp, tz, ty, tx, p[0], p[1], p[2], inv};
    memset(r->v, 0, sizeof r->v), memset(r->w, 0, sizeof r->w);
    for (int i = 0; i < 8; i++) memcpy(&r->v[i][0], &lane0[i], 4);
    for (int i = 0; i < 9; i++) memcpy(&r->w[i][0], &wide[i], 4);
    r->v[1][0] |= (uint64_t)v1hi << 32, r->v[4][0] = s4b;
    r->x[0] = x8, r->x[1] = x9, r->x[2] = x10, r->x[3] = x11, r->nzcv = nz;
}
/* a listener's matrix and a position near it; kind 1: the identity with whole-number positions (on the axes, on
   diagonals, behind); 2: the position at the matrix's own origin; 3: a scaled rotation */
static void angle_case(int kind, int it) {
    float q[4], n = 0, m[12], p[3], t[3] = {fr(-4000, 4000), fr(-50, 400), fr(-4000, 4000)};
    for (int k = 0; k < 4; k++) q[k] = fr(-1, 1), n += q[k] * q[k];
    n = sqrtf(n) + 1e-9f;
    const float w = q[0] / n, x = q[1] / n, y = q[2] / n, z = q[3] / n, sc = kind == 3 ? fr(0.2f, 5.0f) : 1.0f;
    const float rot[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
                             {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
                             {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}};
    const float dist = (float[]){0.5f, 3.0f, 20.0f, 150.0f, 2000.0f}[rnd() % 5];
    for (int i = 0; i < 3; i++) {
        for (int k = 0; k < 3; k++) m[4 * i + k] = rot[i][k] * sc;
        m[4 * i + 3] = t[i], p[i] = t[i] + fr(-1, 1) * dist;
    }
    if (kind == 1 || kind == 2) {
        for (int i = 0; i < 12; i++) m[i] = (i % 5 == 0) ? 1.0f : 0.0f;
        const float pick[] = {0, 0, 1, -1, 2, -2, 3, 5, -7, 0.5f, 100};
        for (int i = 0; i < 3; i++) p[i] = pick[rnd() % 11];
        if (kind == 2) for (int i = 0; i < 3; i++) m[4 * i + 3] = p[i] = (float)((int)(rnd() % 128) - 64);
    }
    memcpy(window + AMTX, m, 48), memcpy(window + APOS, p, 12);
    an.s0 = (float[]){1.0f, 1.0f, 0.0f, 0.5f, 0.25f, 0.9f, 1.5f, 0.75f}[rnd() % 8];
    an.lo = rnd() >> 1, an.hi = an.lo + (rnd() >> 2);
    if (an.hi > 0x80000000u) an.hi = 0x80000000u;
    if (it % 11 == 3) { const uint32_t sw = an.lo; an.lo = an.hi, an.hi = sw; }
    if (it % 13 == 5) an.hi = an.lo;
    if (it % 7 == 2) an.lo = 0, an.hi = 0x40000000u;
    an.ax = rnd() % 3, an.ax2 = rnd() % 3;
    for (int i = 0; i < 0x60; i++) window[ASP - 0x60 + i] = (uint8_t)rnd();
}
static Ctx angle_ctx(void) {
    Ctx c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < 32; i++) c.x[i] = 0x1000 + i, c.vreg[i][0] = 0x5500000000ull + i, c.vreg[i][1] = 0x77 + i;
    c.x[0] = APOS, c.x[1] = AMTX, c.x[31] = ASP, c.fpsr = 0x10, c.n = 1, c.v = 1;
    c.x[2] = an.lo | 0xabcd00000000ull, c.x[3] = an.hi | 0x1200000000ull, c.x[4] = an.ax | 0x3400000000ull, c.x[5] = an.ax2;
    memcpy(&c.vreg[0][0], &an.s0, 4);
    return c;
}
static FxtAngleRegs angle_regs(const Ctx *c) {
    FxtAngleRegs r;
    memset(&r, 0, sizeof r);
    memcpy(r.x, &c->x[8], sizeof r.x), memcpy(r.v, c->vreg[0], sizeof r.v), memcpy(r.w, c->vreg[16], sizeof r.w);
    r.nzcv = 9;
    memcpy(r.frame, window + ASP - 0x60, 0x60);
    return r;
}
static float eps_now(void) { float e; memcpy(&e, image_const + 0x4ac, 4); return e; }
static void lifted_angle(Ctx *c) {   /* (the model as the lifted routine: the frame and the registers) */
    FxtAngleRegs r = angle_regs(c);
    model_angle(window + c->x[0], window + c->x[1], window + ATAB, eps_now(), c->x[31], (uint32_t)c->x[2], (uint32_t)c->x[3],
                (uint32_t)c->x[4], (uint32_t)c->x[5], &r);
    if (angle_lifted_bad == 1) r.v[0][0] ^= 1;
    if (angle_lifted_bad == 2) r.frame[0x51] ^= 1;
    if (angle_lifted_bad == 3) r.x[1] ^= 4;
    memcpy(window + c->x[31] - 0x60, r.frame, 0x60);
    memcpy(&c->x[8], r.x, sizeof r.x), memcpy(c->vreg[0], r.v, sizeof r.v), memcpy(c->vreg[16], r.w, sizeof r.w);
    angle_lifted_calls++;
}
static int angle_direct(const Ctx *c, FxtAngleRegs *r) {
    return fxt_angle_806fe5f0(window + APOS, window + AMTX, window + ATAB, ATAB, image_const + 0x4ac, ASP, (uint32_t)c->x[2],
                              (uint32_t)c->x[3], (uint32_t)c->x[4], (uint32_t)c->x[5], r);
}
static void angle_kernel(void) {
#if HAVE_FMA
    long taken = 0, kinds[3] = {0}, spread = 0;
    for (int it = 0; it < 120000; it++) {
        angle_case(it % 4, it);
        const Ctx c = angle_ctx();
        FxtAngleRegs want = angle_regs(&c), a = want, keep = want;
        model_angle(window + APOS, window + AMTX, window + ATAB, eps_now(), ASP, an.lo, an.hi, an.ax, an.ax2, &want);
        if (!angle_direct(&c, &a)) { CHECK(!memcmp(&a, &keep, sizeof a)); continue; }   /* (a tiny product now and then) */
        CHECK(!memcmp(a.x, want.x, sizeof a.x) && a.nzcv == want.nzcv);
        CHECK(!memcmp(a.v, want.v, sizeof a.v) && !memcmp(a.w, want.w, sizeof a.w));
        CHECK(!memcmp(a.frame, want.frame, sizeof a.frame));
        const uint32_t ans = (uint32_t)a.v[0][0];
        taken++, kinds[ans == 0 ? 0 : ans == 0x3f800000u ? 1 : 2]++, spread += a.x[2] < 3;
    }
    printf("  f_806fe5f0: %ld of 120000 taken: answer 0 %ld, answer 1 %ld, a fraction %ld; with the spread %ld\n", taken, kinds[0],
           kinds[1], kinds[2], spread);
    CHECK(taken > 118000 && kinds[0] > 5000 && kinds[1] > 5000 && kinds[2] > 5000 && spread > 5000);
    puts("PASS: f_806fe5f0 kernel: equal to the second model (every register, NZCV, the frame's 0x60 bytes) on listeners' matrices, exact positions, the origin, scaled matrices, every axis pair and limit order");
    struct { const char *why; int in_pos, off; uint32_t bits; uint32_t ax; } no[] = {
        {"a NaN position", 1, 4, 0x7fc00000u, 0}, {"an infinite matrix lane", 0, 0x14, 0x7f800000u, 0},
        {"a subnormal matrix lane", 0, 0x8, 0x00000001u, 0}, {"a translation at 2^63", 0, 0xc, 0x5f000000u, 0},
        {"a lane below 2^-63", 0, 0x20, 0x1fffffffu, 0}, {"an axis number of 3", 0, 0x0, 0x3f800000u, 3},
    };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        angle_case(1, 1);
        memcpy(window + (no[i].in_pos ? APOS : AMTX) + no[i].off, &no[i].bits, 4);
        if (no[i].ax) an.ax = no[i].ax;
        const Ctx c = angle_ctx();
        FxtAngleRegs a = angle_regs(&c), keep = a;
        if (angle_direct(&c, &a) || memcmp(&a, &keep, sizeof a)) {
            fprintf(stderr, "FAIL: the angle kernel answered (or wrote) for %s\n", no[i].why);
            exit(1);
        }
    }
    angle_case(0, 0);
    memset(window + AMTX + 0x10, 0, 16);   /* (a zero row: determinant 0) */
    const Ctx c = angle_ctx();
    FxtAngleRegs a = angle_regs(&c), keep = a;
    CHECK(!angle_direct(&c, &a) && !memcmp(&a, &keep, sizeof a));
    puts("PASS: f_806fe5f0 kernel: a singular matrix, a NaN, an infinity, a subnormal, a value outside [2^-63, 2^63) and an axis number above 2 are declined, nothing written");
#else
    angle_case(0, 0);
    const Ctx c = angle_ctx();
    FxtAngleRegs a = angle_regs(&c), keep = a;
    CHECK(!angle_direct(&c, &a) && !memcmp(&a, &keep, sizeof a));
    puts("PASS: f_806fe5f0 kernel: built without fused multiply-add it declines every call");
#endif
}
static void angle_hook_on(void) {
    static uint8_t before[0x10000];
#if HAVE_FMA
    long taken = 0;
    for (int it = 0; it < 4000; it++) {
        angle_case(it % 4, it);
        filter_off = it & 1;
        Ctx c = angle_ctx(), k = c;
        if (it & 1) c.fpcr = k.fpcr = 1u << 24;   /* (FZ is no reason to decline) */
        FxtAngleRegs w = angle_regs(&c), d = w;
        memcpy(before, window, sizeof before);
        marks = 0;
        const int t = hos_fxt_806fe5f0(&c, lifted_angle);
        CHECK(t == angle_direct(&k, &d) && angle_lifted_calls == 0);
        if (!t) { CHECK(!memcmp(&c, &k, sizeof c) && !memcmp(before, window, sizeof before) && !marks); continue; }
        model_angle(before + APOS, before + AMTX, before + ATAB, eps_now(), ASP, an.lo, an.hi, an.ax, an.ax2, &w);
        memcpy(before + ASP - 0x60, w.frame, 0x60);
        CHECK(!memcmp(before, window, sizeof before));           /* (the frame, and not a byte besides) */
        memcpy(&k.x[8], w.x, sizeof w.x), memcpy(k.vreg[0], w.v, sizeof w.v), memcpy(k.vreg[16], w.w, sizeof w.w);
        k.n = (uint8_t)(w.nzcv >> 3 & 1), k.z = (uint8_t)(w.nzcv >> 2 & 1), k.c = (uint8_t)(w.nzcv >> 1 & 1), k.v = (uint8_t)(w.nzcv & 1);
        CHECK(!memcmp(&c, &k, sizeof c));                        /* (x8..x11, v0..v7, v16..v24, NZCV; the rest as it was) */
        CHECK(marks == !filter_off);
        if (marks) CHECK(marked[0][0] == ASP - 0x10 && marked[0][1] == 8);
        taken++;
    }
    CHECK(taken > 3900);
    filter_off = 0;
    puts("PASS: f_806fe5f0 on: the frame, x8..x11, v0..v7, v16..v24 and NZCV as the routine leaves them, paired store marked, FPSR and everything else as it was");
    struct { const char *why; uint64_t pos, mtx, sp, fpcr, fpsr; int nan; } no[] = {
        {"default NaN", APOS, AMTX, ASP, 1u << 25, 0x10, 0},
        {"round toward zero", APOS, AMTX, ASP, 3u << 22, 0x10, 0},
        {"FPSR.IXC clear", APOS, AMTX, ASP, 0, 0x8f, 0},
        {"a position past the window", WINDOW - 8, AMTX, ASP, 0, 0x10, 0},
        {"a matrix past the window", APOS, WINDOW - 0x2f, ASP, 0, 0x10, 0},
        {"a frame below the window", APOS, AMTX, 0x40, 0, 0x10, 0},
        {"a position inside the frame", ASP - 0x10, AMTX, ASP, 0, 0x10, 0},
        {"a matrix ending in the frame", APOS, ASP - 0x60 - 0x2f, ASP, 0, 0x10, 0},
        {"a NaN matrix lane", APOS, AMTX, ASP, 0, 0x10, 1},
    };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        angle_case(0, 0);
        if (no[i].nan) memcpy(window + AMTX + 0x18, "\x00\x00\xc0\x7f", 4);
        Ctx c = angle_ctx();
        c.x[0] = no[i].pos, c.x[1] = no[i].mtx, c.x[31] = no[i].sp, c.fpcr = no[i].fpcr, c.fpsr = no[i].fpsr;
        Ctx keep = c;
        memcpy(before, window, sizeof before);
        marks = 0;
        if (hos_fxt_806fe5f0(&c, lifted_angle) != 0 || memcmp(&c, &keep, sizeof c) || memcmp(before, window, sizeof before) || marks) {
            fprintf(stderr, "FAIL: the angle hook answered (or wrote) for %s\n", no[i].why);
            exit(1);
        }
    }
    CHECK(angle_lifted_calls == 0);
    puts("PASS: f_806fe5f0 on: another float mode, IXC clear, memory past the window, a position or a matrix in the routine's own frame and a NaN are left to the lifted routine, nothing written or marked");
#else
    angle_case(0, 0);
    Ctx c = angle_ctx(), keep = c;
    memcpy(before, window, sizeof before);
    marks = 0;
    CHECK(hos_fxt_806fe5f0(&c, lifted_angle) == 0 && !memcmp(&c, &keep, sizeof c) && !memcmp(before, window, sizeof before) && !marks);
    puts("PASS: f_806fe5f0 on, built without fused multiply-add: every call is left to the lifted routine");
#endif
}
static void angle_hook_check(void) {
#if HAVE_FMA
    int ran = 0;
    const int logged = logged_diff;
    for (int it = 0; it < 600; it++) {
        angle_case(it % 4, it);
        Ctx c = angle_ctx(), k = c;
        FxtAngleRegs d = angle_regs(&c);
        marks = 0;
        const int t = hos_fxt_806fe5f0(&c, lifted_angle);
        CHECK(t == angle_direct(&k, &d) && logged_diff == logged && marks == 0);
        ran += t;
        CHECK(angle_lifted_calls == ran);
        if (t) CHECK(!memcmp(window + ASP - 0x60, d.frame, 0x60) && !memcmp(c.vreg[0], d.v, sizeof d.v));   /* (the lifted result, equal) */
    }
    CHECK(ran > 580);
    for (int bad = 1; bad <= 3; bad++) {
        angle_lifted_bad = bad;
        FxtAngleRegs d;
        Ctx c;
        do angle_case(0, bad), c = angle_ctx(), d = angle_regs(&c); while (!angle_direct(&c, &d));
        CHECK(hos_fxt_806fe5f0(&c, lifted_angle) == 1 && logged_diff == logged + bad);
        if (bad == 1) CHECK(c.vreg[0][0] == (d.v[0][0] ^ 1));   /* (the lifted result is the one kept) */
    }
    puts("PASS: f_806fe5f0 check: the lifted routine runs and is kept; a difference in the answer, in the frame or in a register is logged");
#else
    puts("PASS: f_806fe5f0 check, built without fused multiply-add: nothing to compare");
#endif
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "off";
    window = calloc(1, WINDOW);
    CHECK(window != NULL);
    angle_image();
    if (!strcmp(mode, "kernels")) {
        concurrent_first();
        kernels();
        angle_kernel();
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
        angle_case(0, 0);
        Ctx a = angle_ctx(), akeep = a;
        memcpy(before, window, sizeof before);
        CHECK(hos_fxt_806fe5f0(&a, lifted_angle) == 0 && !memcmp(&a, &akeep, sizeof a) && hos_fxt_on_806fe5f0 == 0);
        CHECK(!memcmp(before, window, sizeof before) && !marks && !angle_lifted_calls);
        puts("PASS: off: the hooks answer nothing and their gates read 0 after the first call");
        return 0;
    }
    if (!strcmp(mode, "other")) {
        strcpy(hos_main_build_id, "0123456789abcdef");
        fill(), matrix(window + MTX, 0);
        Ctx c = ctx(OBJ, MTX);
        CHECK(hos_fxt_8012ba70(&c, lifted) == 0 && hos_fxt_on_8012ba70 == 0 && hos_fxt_on_806fe5f0 == 0);
        puts("PASS: another game build: off");
        return 0;
    }
    if (!strcmp(mode, "on")) {
        CHECK(hos_fxt_on_8012ba70 == 1);
        hook_on();
        CHECK(hos_fxt_on_8012ba70 == 1);
        angle_hook_on();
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
    angle_hook_check();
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


def cpu_supports(cc, tmp, features):
    probe = tmp / "cpu.c"
    exe = tmp / ("cpu.exe" if os.name == "nt" else "cpu")
    checks = " && ".join('__builtin_cpu_supports("%s")' % f for f in features)
    probe.write_text('#if defined(__i386__) || defined(__x86_64__)\nint main(void) { __builtin_cpu_init(); return !(%s); }\n#else\nint main(void) { return 1; }\n#endif\n' % checks, encoding="utf-8")
    built = subprocess.run(cc + [str(probe), "-o", str(exe)], capture_output=True)
    return built.returncode == 0 and subprocess.run([str(exe)], capture_output=True).returncode == 0


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or "cc")
    a = p.parse_args()

    out, counts, _ = oot_patches.patch_file(LIFTED, "code_hot.c", True)
    assert counts["fxtriggers gates"] == len(oot_patches.FXT_GATES) == 2
    for addr in oot_patches.FXT_GATES:
        head = "void f_%s(Ctx *__restrict A64_NOESC c) {\n" % addr
        g = oot_patches.FXT_GATE % ((addr,) * 3)
        assert out.count(g) == 1 and out.index(g) == out.index(head) + len(head), "the gate is not f_%s's first statement" % addr
        assert out.count(oot_patches.FXT_DECL % (addr, addr)) == 1
    between = out[out.index("void f_8012bbd0(Ctx *__restrict A64_NOESC c) {"):out.index("void f_806fe5f0(Ctx *__restrict A64_NOESC c) {")]
    assert "hos_fxt_" not in between and "hos_fxt_" not in out[out.index("void f_806feb40(Ctx *__restrict A64_NOESC c) {"):], "another function was gated"
    again, counts2, _ = oot_patches.patch_file(out, "code_hot.c", True)
    assert again == out and counts2["fxtriggers gates"] == 2, "a second run changed the text"
    plain, counts3, _ = oot_patches.patch_file(LIFTED, "code_hot.c", False)
    assert plain == LIFTED and not counts3["fxtriggers gates"], "the gate is made on builds other than the supported one"
    print("PASS: nx2/oot_patches.py: the gates first in f_8012ba70 and f_806fe5f0, once, with their declarations, the supported build only")

    cc = parse_compiler(a.cc)
    if not cc or not shutil.which(cc[0]):
        print("SKIP: no C compiler")
        return
    with tempfile.TemporaryDirectory(prefix="native-fxtriggers-") as tmp:
        tmp = Path(tmp)
        (tmp / "hos.h").write_text(HOS_H.replace("@GATE@", gate()), encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        # (beside the stand-in hos.h: an include in quotes looks in the including file's folder first)
        for f in ("oot_fxtriggers.c", "fxt_kernels.c", "fxt_kernels.h"):
            (tmp / f).write_text((ROOT / "host" / f).read_text(encoding="utf-8"), encoding="utf-8")
        variants = [("plain C, no fused multiply-add", ["-DFXT_NO_SSE2", "-DFXT_NO_FMA"])]
        if cpu_supports(cc, tmp, ("fma",)) and not subprocess.run(cc + ["-x", "c", "-mfma", "-fsyntax-only", str(tmp / "fxt_kernels.c")], capture_output=True).returncode:
            variants.insert(0, ("SQRTSS and fused multiply-add", ["-mfma"]))
        else:
            print("SKIP: FMA variant requires compiler and CPU support")
        for tag, extra in variants:
            exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
            subprocess.run(cc + ["-x", "c", "-std=gnu11", "-O2", "-ffp-contract=off", "-Wall", "-Wextra", "-Werror", "-include",
                            ENV_ON_H, "-I", str(tmp)] + extra + [str(tmp / "fixture.c"), str(tmp / "oot_fxtriggers.c"),
                            str(tmp / "fxt_kernels.c"), "-lm"] + ([] if os.name == "nt" else ["-pthread"]) + ["-o", str(exe)], check=True)
            env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_NATIVE_FXTRIGGERS")}
            print("the kernels built with %s:" % tag)
            for mode, value in (("kernels", None), ("on", None), ("off", "0"), ("off", "off"), ("on", "1"), ("check", "check"), ("other", "1")):
                run_env = dict(env) if value is None else dict(env, HOS_NATIVE_FXTRIGGERS=value)
                r = subprocess.run([str(exe), mode], env=run_env, capture_output=True, text=True)
                print("\n".join(line for line in r.stdout.splitlines() if line.startswith(("PASS", "  "))))
                if r.returncode:
                    raise SystemExit("FAIL (%s, %s):\n%s%s" % (mode, value, r.stdout, r.stderr))


if __name__ == "__main__":
    main()
