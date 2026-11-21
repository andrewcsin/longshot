"""The native maths units (host/hos_math.c and host/hos_math_kernels.c, HOS_MATH), compiled as they are over a small stand-in
guest memory (no game data):

- the kernels against references written straight from what each guest function computes (no guard), on random ordinary
  inputs: the vertex set's box, the oriented box's, the segment's, the affine box, the model sphere (both branches, the
  stale tail); the fused multiply-add against the C library's correctly rounded fmaf on 2 million random triples, the
  midpoint case where rounding twice is wrong (given up) and a midpoint reached exactly (answered); Arm's FMIN / FMAX
  truth table (signed zeros, NaNs quieted, the first operand's first); the outward rounding steps; every kernel gives up,
  writing nothing, on a NaN, an infinity or a subnormal input;
- the gates: with HOS_MATH=0 (or off) each answers nothing, writes nothing and leaves its switch 0 after the first call (so the
  lifted code's gate is one load and a branch from then on); with HOS_MATH unset (on by default) or 1 each unit reads its function's arguments where
  the function has them (x0..x5, SP; the relative vertex array, the model's descriptor single and several, the global bias
  object, the body's thread streams) and writes what the kernel computes, every byte it changes marked for the GPU mirror
  (A64_MARK, with the lifted store's watched-page filter), FPSR and the registers left as they were; an FPCR with any bit but FZ (the host's inhibit bit too), FPSR.IXC
  clear, no vertex array, no sphere record, no thread context are left to the lifted function, writing nothing; HOS_MATH_UNITS picks units; another game build turns
  every unit off;
- the check (HOS_MATH_CHECK=1): the lifted function (a stand-in here) runs and its bytes are what the game keeps, a
  difference is counted as a mismatch, and a gate called from inside the lifted function answers nothing (no recursion);
- nx2/oot_patches.py puts one gate first in each of the five functions (once, again on a patched text), and every gate's
  switch and function is defined in host/hos_math.c;
- broken copies must fail: the midpoint rule taken out, the marks taken out, the check giving the game the native bytes.
- relxf (0x817036a0, 80 bytes): the kernel against a reference from the guest's instructions on 200,000 random transform
  pairs, a at the origin giving b, every used input that is a NaN, an infinity or a subnormal given up and one in an unused
  lane answered, a subnormal remainder given up; its gate (the result over a or b answered, the zero word the guest stores
  first over an input left to the lifted function, another float state left), its switch off, HOS_MATH_UNITS=relxf, its
  check over all 80 bytes; broken copies (the rows' sum in another order, the overlap rule and the marks taken out) fail.
- the support point (0x817472e0, unit support): the kernel against a reference written from the guest's lanes (every count
  1 to 40 and longer, small-integer coordinates for ties, a zero direction, garbage past the n-th vertex), its give-ups;
  the gate's reading of the relative array and the module's tables, the 16 bytes marked, its declines; its check mode;
  broken copies (a tie taken by the second lane, the rounds started at the fourth vertex again, the mark taken out) fail.

Bit-for-bit equality with the game's own functions (run in Unicorn on the game's image, every byte they write) needs the
game: checked locally, not here.

    python -I -B tests/test_native_math.py [--cxx g++]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
ENV_ON_H = ROOT / "gpu/vk/compat/longshot_env.h"

HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
typedef struct { uint64_t x[32]; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; } Ctx;
typedef void (*A64Fn)(Ctx *);
void *tm_gp(uint64_t a);
void tm_mark(const void *p, size_t n);
#define GP(a) tm_gp((uint64_t)(a))
#define G64(a) (*(uint64_t *)GP(a))
#define G32(a) (*(uint32_t *)GP(a))
#define HOS_WRITTEN(p, n) tm_mark((p), (n))
#define A64_MARK(a, n) tm_mark(GP(a), (n))
A64Fn a64_lookup(uint64_t addr);
void hos_log(const char *fmt, ...);
int64_t hos_now_ns(void);
extern char hos_main_build_id[];
'''

FIXTURE = r'''
#include <math.h>
#include <stdio.h>
#include <stdarg.h>
#include "hos.h"
#include "hos_math_kernels.h"

/* ---- a stand-in guest memory: a low window and the pages of the globals the units read ---- */
#define LOW 0x10000ull
#define LOW_SIZE 0x40000u
#define GLOB1 0x84ca4000ull   /* (BOX_BIAS_PTR 0x84ca4680) */
#define GLOB2 0x84ca7000ull   /* (SHAPE_TABLE_PTR 0x84ca78c8) */
#define GLOB3 0x83eb0000ull   /* (VERTEX_START 0x83eb0c20) */
static uint8_t low[LOW_SIZE], g1[4096], g2[4096], g3[4096], marks[LOW_SIZE], before[LOW_SIZE];
#define GLOB4 0x83eb4000ull   /* (support: the jump table 0x83eb4560) */
#define GLOB5 0x84cb8000ull   /* (support: the lanes' pointer 0x84cb8120) */
static uint8_t g4[4096], g5[4096];
int wild;
void *tm_gp(uint64_t a) {
    if (a >= LOW && a - LOW < LOW_SIZE) return low + (a - LOW);
    if (a >= GLOB1 && a - GLOB1 < 4096) return g1 + (a - GLOB1);
    if (a >= GLOB2 && a - GLOB2 < 4096) return g2 + (a - GLOB2);
    if (a >= GLOB3 && a - GLOB3 < 4096) return g3 + (a - GLOB3);
    if (a >= GLOB4 && a - GLOB4 < 4096) return g4 + (a - GLOB4);
    if (a >= GLOB5 && a - GLOB5 < 4096) return g5 + (a - GLOB5);
    wild = 1;
    static uint8_t junk[256];
    return junk;
}
void tm_mark(const void *p, size_t n) {
    const uint8_t *q = (const uint8_t *)p;
    if (q >= low && q + n <= low + LOW_SIZE) memset(marks + (q - low), 1, n);
}
char hos_main_build_id[64] = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";
void hos_log(const char *fmt, ...) { (void)fmt; }
int64_t hos_now_ns(void) { return 0; }
static int lifted_calls, nested_answer = -1;
static uint8_t lifted_box[32];
static int lifted_writes = 1;
static void lifted(Ctx *c);
static void lifted_relxf(Ctx *c);
A64Fn a64_lookup(uint64_t addr) { return addr == 0x817036a0ull ? lifted_relxf : lifted; }

#include "hos_math.c"

static void lifted(Ctx *c) {   /* (the check's stand-in for the lifted 0x80ba6d80: writes lifted_box to x0's) */
    lifted_calls++;
    nested_answer = hos_math_80ba6d80(c);   /* (a gate inside the lifted function answers nothing) */
    if (lifted_writes) memcpy(GP(c->x[0]), lifted_box, 32);
}

static int failed, passed;
static void chk(int ok, const char *fmt, ...) {
    if (ok) { passed++; return; }
    va_list ap;
    va_start(ap, fmt);
    printf("FAIL ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    failed++;
}

static uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint64_t rs = 0x243f6a8885a308d3ull;
static uint64_t next(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static float uniform(float lo, float hi) { return lo + (hi - lo) * (float)((next() >> 40) * (1.0 / 16777216.0)); }
static float pick(float lo, float hi) { const uint64_t r = next() % 32; return r == 0 ? 0.0f : r == 1 ? -0.0f : uniform(lo, hi); }

/* ---- references written from what the guest functions compute, without the guard (after Hookshot's math_test.cpp) ---- */
static float ref_narrow_min(double a) { uint64_t u; memcpy(&u, &a, 8); u += (a > 0.0 || a != a) ? (uint64_t)-0x10000000ll : 0x10000000ull; double d; memcpy(&d, &u, 8); return (float)d; }
static float ref_narrow_max(double a) { uint64_t u; memcpy(&u, &a, 8); u += a >= 0.0 ? 0x10000000ull : (uint64_t)-0x10000000ll; double d; memcpy(&d, &u, 8); return (float)d; }
static float ref_min(float a, float b) { return (a == 0 && b == 0) ? (signbit(a) ? a : b) : (a < b ? a : b); }
static float ref_max(float a, float b) { return (a == 0 && b == 0) ? (signbit(a) ? b : a) : (a > b ? a : b); }

static HosMathBox ref_vertex_set_box(const float *v, int n, const HosMathXf *t, const float big[4]) {
    float mn[4], mx[4];
    for (int k = 0; k < 4; k++) { mn[k] = big[k]; mx[k] = -big[k]; }
    for (int i = 0; i < n; i++)
        for (int k = 0; k < 4; k++) {
            const float tt = t->row[0][k] * v[3 * i], u = t->row[1][k] * v[3 * i + 1], w = t->row[2][k] * v[3 * i + 2];
            const float tu = tt + u, s = tu + w;
            mn[k] = ref_min(mn[k], s);
            mx[k] = ref_max(mx[k], s);
        }
    const double p[4] = {(double)t->hi[0] + t->lo[0], (double)t->hi[1] + t->lo[1], (double)t->hi[2] + t->lo[2], (double)t->hi[3] + t->lo[2]};
    HosMathBox b;
    for (int k = 0; k < 4; k++) { b.min[k] = ref_narrow_min(p[k] + (double)mn[k]); b.max[k] = ref_narrow_max(p[k] + (double)mx[k]); }
    return b;
}
static HosMathBox ref_oriented_box_box(const HosMathXf *A, const float B[4][4], float r, const float G[2]) {
    float T[4][4];
    for (int q = 0; q < 4; q++)
        for (int k = 0; k < 4; k++) {
            const float x = A->row[0][k] * B[q][0], y = A->row[1][k] * B[q][1], z = A->row[2][k] * B[q][2];
            const float xy = x + y;
            T[q][k] = xy + z;
        }
    const float L[4] = {A->lo[0], A->lo[1], A->lo[2], A->lo[2]};
    float hi[4], lo[3];
    for (int k = 0; k < 4; k++) {
        const float s = T[3][k] + L[k];
        hi[k] = A->hi[k] + s;
        if (k < 3) { const float back = hi[k] - A->hi[k]; lo[k] = s - back; }
    }
    const float e[3] = {B[0][3] + r, B[1][3] + r, B[2][3] + r};
    const float C[4] = {G[0], G[1], G[0], G[1]};
    HosMathBox b;
    for (int k = 0; k < 4; k++) {
        const float a0 = fabsf(T[0][k] * e[0]), a1 = fabsf(T[1][k] * e[1]), a2 = fabsf(T[2][k] * e[2]);
        const float l = C[k] + a0, rr = a1 + a2, E = l + rr;
        const double P = (double)hi[k] + (double)lo[k < 3 ? k : 2];
        b.min[k] = ref_narrow_min(P - (double)E);
        b.max[k] = ref_narrow_max(P + (double)E);
    }
    return b;
}
static HosMathBox ref_segment_box(const float v[6], const HosMathXf *t, float radius) {
    HosMathBox b;
    const float lo[4] = {t->lo[0], t->lo[1], t->lo[2], t->lo[2]};
    for (int k = 0; k < 4; k++) {
        const float ab = t->row[0][k] * v[0] + t->row[1][k] * v[1], p0 = t->row[2][k] * v[2] + ab;
        const float cd = t->row[0][k] * v[3] + t->row[1][k] * v[4], q0 = cd + t->row[2][k] * v[5];
        const float p = t->hi[k] + (p0 + lo[k]), q = t->hi[k] + (lo[k] + q0);
        b.min[k] = ref_min(p, q) - radius;
        b.max[k] = ref_max(p, q) + radius;
    }
    return b;
}
static HosMathBox ref_affine_box(const float ce[6], const float m[4][4]) {
    HosMathBox b;
    for (int k = 0; k < 4; k++) {
        const float c0 = m[0][k] * ce[0], c1 = fmaf(m[1][k], ce[1], c0), c2 = fmaf(m[2][k], ce[2], c1), c = c2 + m[3][k];
        const float e0 = fabsf(m[0][k]) * ce[3], e1 = fabsf(m[1][k]) * ce[4], e2 = fabsf(m[2][k]) * ce[5];
        const float e01 = e0 + e1, e = e01 + e2;
        b.min[k] = c - e;
        b.max[k] = c + e;
    }
    return b;
}
static HosMathSphere ref_model_sphere(const float (*s)[4], const uint16_t *bone, int n, const float (*pal)[4][4],
                                      const uint8_t stale[12], HosMathSphere rec) {
    for (int i = 0; i < n; i++) {
        const float (*m)[4] = pal[bone[i]];
        float c[4];
        for (int k = 0; k < 4; k++) c[k] = fmaf(m[2][k], s[i][2], fmaf(m[1][k], s[i][1], m[0][k] * s[i][0])) + m[3][k];
        float big = 0;
        for (int j = 0; j < 3; j++) {
            const float x = m[j][0] * m[j][0], y = m[j][1] * m[j][1], z = m[j][2] * m[j][2], w = m[j][3] * m[j][3];
            const float zx = z + x, wy = w + y, len = sqrtf(zx + wy);
            if (j == 0 || big < len) big = len;
        }
        const float r = s[i][3] * big;
        if (i == 0) { memcpy(rec.centre, c, 16); rec.radius = r; continue; }
        float d[4];
        for (int k = 0; k < 4; k++) d[k] = c[k] - rec.centre[k];
        const float z2 = d[2] * d[2], x2 = d[0] * d[0], w2 = d[3] * d[3], y2 = d[1] * d[1];
        const float a = z2 + x2, bb = w2 + y2, d2 = a + bb;
        const float gap0 = r - rec.radius;
        float gap = gap0 * gap0;
        if (gap < 1e-4f) gap = 1e-4f;
        if (d2 < gap) {
            if (rec.radius <= r) { memcpy(rec.centre, c, 16); rec.radius = r; memcpy(rec.tail, stale, 12); }
            continue;
        }
        const float inv = 1.0f / sqrtf(d2), q = d2 * inv, both = r + rec.radius, sum = q + both, grown = sum * 0.5f;
        const float diff = grown - rec.radius, t = diff / q;
        rec.radius = grown;
        for (int k = 0; k < 4; k++) { const float step = d[k] * t; rec.centre[k] = rec.centre[k] + step; }
    }
    return rec;
}

static HosMathXf random_transform(void) {
    HosMathXf t;
    for (int j = 0; j < 3; j++) for (int k = 0; k < 4; k++) t.row[j][k] = pick(-1.0f, 1.0f);
    for (int k = 0; k < 4; k++) t.hi[k] = uniform(-4000.0f, 4000.0f);
    for (int k = 0; k < 3; k++) t.lo[k] = uniform(-1e-4f, 1e-4f);
    return t;
}
static int same(const void *a, const void *b, size_t n) { return !memcmp(a, b, n); }

static void kernels(void) {
    const float big[4] = {f32(0x7f7fffeeu), f32(0x7f7fffeeu), f32(0x7f7fffeeu), f32(0x7f7fffeeu)};
    float v[3 * 40];
    int taken = 0;
    for (int i = 0; i < 20000; i++) {
        const HosMathXf t = random_transform();
        const int n = (int)(next() % 40);
        for (int j = 0; j < 3 * n; j++) v[j] = pick(-50.0f, 50.0f);
        HosMathBox got;
        if (!hos_math_vertex_set_box(v, n, &t, big, &got)) continue;
        HosMathBox want = ref_vertex_set_box(v, n, &t, big);
        chk(same(&got, &want, 32), "vertex set box %d differs from the reference", i);
        taken++;
    }
    chk(taken > 19000, "vertex set box answered %d of 20000", taken);
    static const uint32_t bad[] = {0x7fc00000u, 0x7f800000u, 0x00000010u, 0xffa00001u};
    for (int b = 0; b < 4; b++) {
        HosMathXf t = random_transform();
        for (int j = 0; j < 9; j++) v[j] = 1.0f;
        v[4] = f32(bad[b]);
        HosMathBox got;
        memset(&got, 0xab, sizeof got);
        chk(!hos_math_vertex_set_box(v, 3, &t, big, &got) && ((uint8_t *)&got)[0] == 0xab && ((uint8_t *)&got)[31] == 0xab,
            "vertex set box: input %#x not given up, or written", bad[b]);
        t.hi[1] = f32(bad[b]);
        v[4] = 1.0f;
        chk(!hos_math_vertex_set_box(v, 3, &t, big, &got), "vertex set box: transform %#x not given up", bad[b]);
    }
    { HosMathXf t = random_transform(); HosMathBox got; chk(!hos_math_vertex_set_box(v, -1, &t, big, &got), "a negative count answered"); }

    taken = 0;
    for (int i = 0; i < 100000; i++) {
        const HosMathXf a = random_transform();
        float q[4][4];
        for (int j = 0; j < 4; j++) for (int k = 0; k < 4; k++) q[j][k] = pick(-2.0f, 2.0f);
        for (int k = 0; k < 3; k++) q[k][3] = uniform(0.0f, 3.0f);
        for (int k = 0; k < 3; k++) q[3][k] = uniform(-20.0f, 20.0f);
        const float radius = uniform(0.0f, 0.1f), g[2] = {uniform(0.0f, 0.05f), uniform(0.0f, 0.05f)};
        HosMathBox got;
        if (!hos_math_oriented_box_box(&a, (const float (*)[4])q, radius, g, &got)) continue;
        HosMathBox want = ref_oriented_box_box(&a, (const float (*)[4])q, radius, g);
        chk(same(&got, &want, 32), "oriented box %d differs from the reference", i);
        taken++;
    }
    chk(taken > 95000, "oriented box answered %d of 100000", taken);

    taken = 0;
    for (int i = 0; i < 100000; i++) {
        const HosMathXf t = random_transform();
        float s[6];
        for (int k = 0; k < 6; k++) s[k] = pick(-3.0f, 3.0f);
        const float radius = uniform(0.0f, 0.5f);
        HosMathBox got;
        if (!hos_math_segment_box(s, &t, radius, &got)) continue;
        HosMathBox want = ref_segment_box(s, &t, radius);
        chk(same(&got, &want, 32), "segment box %d differs from the reference", i);
        taken++;
    }
    chk(taken > 95000, "segment box answered %d of 100000", taken);

    taken = 0;
    for (int i = 0; i < 200000; i++) {
        float m[4][4], ce[6];
        for (int c = 0; c < 3; c++) for (int k = 0; k < 3; k++) m[c][k] = pick(-3.0f, 3.0f);
        for (int k = 0; k < 3; k++) m[3][k] = uniform(-5000.0f, 5000.0f);
        m[0][3] = m[1][3] = m[2][3] = 0.0f;
        m[3][3] = 1.0f;
        for (int k = 0; k < 3; k++) ce[k] = uniform(-100.0f, 100.0f);
        for (int k = 3; k < 6; k++) ce[k] = uniform(0.0f, 50.0f);
        HosMathBox got;
        if (!hos_math_affine_box(ce, (const float (*)[4])m, &got)) continue;
        HosMathBox want = ref_affine_box(ce, (const float (*)[4])m);
        chk(same(&got, &want, 32), "affine box %d differs from the reference", i);
        taken++;
    }
    chk(taken > 190000, "affine box answered %d of 200000", taken);

    {
        float pal[6][4][4], s[12][4];
        uint16_t bone[12];
        uint8_t stale[12];
        for (int k = 0; k < 12; k++) stale[k] = (uint8_t)(0xa0 + k);
        int kept = 0, grown = 0;
        taken = 0;
        for (int it = 0; it < 30000; it++) {
            for (int p = 0; p < 6; p++) {
                for (int c = 0; c < 3; c++) for (int k = 0; k < 3; k++) pal[p][c][k] = pick(-1.5f, 1.5f);
                for (int k = 0; k < 3; k++) pal[p][3][k] = uniform(-30.0f, 30.0f);
                pal[p][0][3] = pal[p][1][3] = pal[p][2][3] = 0.0f;
                pal[p][3][3] = 1.0f;
            }
            const int n = 1 + (int)(next() % 12);
            for (int i = 0; i < n; i++) {
                for (int k = 0; k < 3; k++) s[i][k] = uniform(-2.0f, 2.0f);
                s[i][3] = uniform(0.0f, next() % 4 ? 0.5f : 20.0f);
                bone[i] = (uint16_t)(next() % 6);
            }
            HosMathSphere got, start;
            memset(&start, 0x5c, sizeof start);
            got = start;
            if (!hos_math_model_sphere((const float (*)[4])s, bone, n, (const float (*)[4][4])pal, stale, &got)) continue;
            HosMathSphere want = ref_model_sphere((const float (*)[4])s, bone, n, (const float (*)[4][4])pal, stale, start);
            chk(same(&got, &want, 32), "model sphere %d differs from the reference", it);
            taken++;
            kept += got.tail[0] == stale[0];
            grown += n > 1;
        }
        chk(taken > 28000 && kept > 100 && grown > 20000, "model sphere: answered %d, the stale tail taken %d, grown %d", taken, kept, grown);
        HosMathSphere out;
        memset(&out, 0, sizeof out);
        chk(!hos_math_model_sphere((const float (*)[4])s, bone, 0, (const float (*)[4][4])pal, stale, &out), "no sphere answered");
    }

    /* the fused multiply-add through binary64 against the C library's correctly rounded one */
    {
        int ok = 0, gave_up = 0, wrong = 0;
        for (int i = 0; i < 2000000; i++) {
            const uint32_t e[3] = {100 + (uint32_t)(next() % 54), 100 + (uint32_t)(next() % 54), 100 + (uint32_t)(next() % 54)};
            float x[3];
            for (int k = 0; k < 3; k++) x[k] = f32(((uint32_t)next() & 0x807fffffu) | e[k] << 23);
            float ce[6] = {1.0f, x[1], 0.0f, 0.0f, 0.0f, 0.0f}, m[4][4] = {{0}};
            m[0][0] = x[0];
            m[1][0] = x[2];
            HosMathBox got;
            if (!hos_math_affine_box(ce, (const float (*)[4])m, &got)) { gave_up++; continue; }
            ok++;
            wrong += bits(got.min[0]) != bits(fmaf(x[2], x[1], x[0]));
        }
        chk(wrong == 0 && ok > 1900000 && gave_up < 100000, "fma: %d of %d answered differ from fmaf (%d given up)", wrong, ok, gave_up);
        /* (1 + 2^-23) + (1 + 2^-23)(2^-24 (1 - 2^-23)): binary64 rounds onto the midpoint, the tie then goes up: given up */
        float ce[6] = {1.0f, f32(0x337ffffeu), 0, 0, 0, 0}, m[4][4] = {{0}};
        m[0][0] = f32(0x3f800001u);
        m[1][0] = f32(0x3f800001u);
        HosMathBox got;
        chk(bits((float)((double)m[1][0] * (double)ce[1] + (double)m[0][0])) != bits(fmaf(m[1][0], ce[1], m[0][0])),
            "the midpoint case does not round twice wrongly here");
        chk(!hos_math_affine_box(ce, (const float (*)[4])m, &got), "the inexact midpoint answered");
        uint64_t why[3];
        chk(hos_math_last_why(why) == HOS_MATH_WHY_FMA_MIDPOINT, "the midpoint's reason not counted");
        /* a midpoint reached exactly rounds as Arm's single rounding: answered */
        m[0][0] = f32(0x30c3f2efu);
        ce[1] = f32(0x31000000u);
        m[1][0] = f32(0xb3c00000u);
        chk(hos_math_affine_box(ce, (const float (*)[4])m, &got) && bits(got.min[0]) == bits(fmaf(m[1][0], ce[1], m[0][0])),
            "the exact midpoint not answered as fmaf");
    }
}

/* ---- the gates over the stand-in memory ---- */
#define OUT 0x10000ull
#define A1 0x11000ull
#define A2 0x12000ull
#define A3 0x13000ull
#define SPV 0x4f000ull
static Ctx ctx_for(uint64_t x0, uint64_t x1, uint64_t x2) {
    Ctx c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < 31; i++) c.x[i] = 0x1111111111111111ull * (i & 15);
    c.x[0] = x0;
    c.x[1] = x1;
    c.x[2] = x2;
    c.x[31] = SPV;
    c.fpsr = 0x10;   /* (IXC set, as on a thread once anything was inexact) */
    return c;
}
static void put(uint64_t a, const void *p, size_t n) { memcpy(GP(a), p, n); }
static void start_call(void) { memcpy(before, low, LOW_SIZE); memset(marks, 0, LOW_SIZE); wild = 0; }
static int unmarked(void) { int n = 0; for (uint32_t i = 0; i < LOW_SIZE; i++) n += low[i] != before[i] && !marks[i]; return n; }
static int changed(void) { int n = 0; for (uint32_t i = 0; i < LOW_SIZE; i++) n += low[i] != before[i]; return n; }

static void set_affine(float ce[6], float m[4][4]) {
    for (int k = 0; k < 3; k++) ce[k] = uniform(-100.0f, 100.0f);
    for (int k = 3; k < 6; k++) ce[k] = uniform(0.0f, 50.0f);
    for (int c = 0; c < 4; c++) for (int k = 0; k < 4; k++) m[c][k] = uniform(-3.0f, 3.0f);
    put(A1, ce, 24);
    put(A2, m, 64);
    memset(GP(OUT), 0x77, 32);
}

static void gates_off(void) {
    float ce[6], m[4][4];
    set_affine(ce, m);
    int (*const gate[5])(Ctx *) = {hos_math_81a040bc, hos_math_80ba6d80, hos_math_81746440, hos_math_800a8400, hos_math_817d9d80};
    volatile int *const on[5] = {&hos_math_on_81a040bc, &hos_math_on_80ba6d80, &hos_math_on_81746440, &hos_math_on_800a8400,
                                 &hos_math_on_817d9d80};
    for (int i = 0; i < 5; i++) chk(*on[i] == 1, "gate %d's switch does not start at 1 (the first call reads the switches)", i);
    chk(hos_math_on_817472e0 == 1, "the support gate's switch does not start at 1");
    Ctx c = ctx_for(OUT, A1, A2);
    start_call();
    chk(!gate[1](&c) && !changed(), "off: the affine gate answered or wrote");
    for (int i = 0; i < 5; i++) chk(*on[i] == 0, "off: gate %d's switch is %d after the first call", i, *on[i]);
    chk(hos_math_on_817472e0 == 0, "off: the support gate's switch is %d after the first call", hos_math_on_817472e0);
}

static void gates_on(int all) {
    float ce[6], m[4][4];
    HosMathBox want, got;
    for (int it = 0; it < 200; it++) {
        set_affine(ce, m);
        Ctx c = ctx_for(OUT, A1, A2), c0;
        c.fpcr = it & 1 ? (1u << 24) : 0;
        c0 = c;
        start_call();
        const int ans = hos_math_80ba6d80(&c);
        const int ok = hos_math_affine_box(ce, (const float (*)[4])m, &want);
        memcpy(&got, GP(OUT), 32);
        chk(ans == ok && (!ok || same(&got, &want, 32)), "affine: the gate's box is not the kernel's (%d)", it);
        chk(!unmarked(), "affine: %d bytes changed without a mark", unmarked());
        chk(c.fpsr == c0.fpsr, "affine: FPSR changed");
        chk(!memcmp(c.x, c0.x, sizeof c.x), "affine: the registers changed");
        chk(changed() <= 32, "affine: wrote outside the box");
    }
    chk(hos_math_on_80ba6d80 == 1, "on: the affine gate's switch is not 1");
    if (!all) return;
    for (int mode = 0; mode < 5; mode++) {   /* (any FPCR bit but FZ, or FPSR.IXC clear: left to the lifted function) */
        set_affine(ce, m);
        Ctx c = ctx_for(OUT, A1, A2);
        c.fpcr = mode == 1 ? (1u << 25) : mode == 2 ? (2u << 22) : mode == 3 ? (1u << 26) : mode == 4 ? (1ull << 32) : 0;
        if (mode == 0) c.fpsr = 0;
        start_call();
        chk(!hos_math_80ba6d80(&c) && !changed(), "affine: FPCR %#llx answered", (unsigned long long)c.fpcr);
    }
    /* box (0x81a040bc): x0 the body (radius +104, frame +128), x1 the transform, x2 the box; the bias through the global */
    {
        const HosMathXf xf = random_transform();
        float q[4][4], radius = 0.05f, g[2] = {0.01f, 0.02f};
        for (int j = 0; j < 4; j++) for (int k = 0; k < 4; k++) q[j][k] = uniform(-2.0f, 2.0f);
        for (int k = 0; k < 3; k++) q[k][3] = uniform(0.1f, 3.0f);
        uint64_t bias = A3;
        put(A1 + 104, &radius, 4);
        put(A1 + 128, q, 64);
        put(A2, &xf, 76);
        put(bias + 80, g, 8);
        put(0x84ca4680ull, &bias, 8);
        Ctx c = ctx_for(A1, A2, OUT);
        start_call();
        chk(hos_math_81a040bc(&c), "box: not answered");
        want = ref_oriented_box_box(&xf, (const float (*)[4])q, radius, g);
        chk(same(GP(OUT), &want, 32) && !unmarked(), "box: not the reference's box, or unmarked");
    }
    /* verts (0x81746440): x0 the relative array (offset from itself, count), x1 the transform, x2 the box */
    {
        const HosMathXf xf = random_transform();
        float v[30], start[4] = {f32(0x7f7fffeeu), f32(0x7f7fffeeu), f32(0x7f7fffeeu), f32(0x7f7fffeeu)};
        for (int k = 0; k < 30; k++) v[k] = uniform(-10.0f, 10.0f);
        put(0x83eb0c20ull, start, 16);
        const int32_t head[2] = {(int32_t)(A3 - A1), 10};
        put(A1, head, 8);
        put(A3, v, sizeof v);
        put(A2, &xf, 76);
        Ctx c = ctx_for(A1, A2, OUT);
        start_call();
        chk(hos_math_81746440(&c), "verts: not answered");
        want = ref_vertex_set_box(v, 10, &xf, start);
        chk(same(GP(OUT), &want, 32) && !unmarked(), "verts: not the reference's box, or unmarked");
        const int32_t none[2] = {0, 3};   /* (no array but a count: the guest walks from 0; left to it) */
        put(A1, none, 8);
        start_call();
        chk(!hos_math_81746440(&c) && !changed(), "verts: no array with a count answered");
        const int32_t empty[2] = {0, 0};
        put(A1, empty, 8);
        chk(hos_math_81746440(&c), "verts: no array and no vertex not answered");
    }
    /* sphere (0x800a8400): x0 the bounds (+0 descriptor, +56 record), x1 the holder (+32 palette); the stale tail at SP-28 */
    {
        const uint64_t bounds = A1, desc = A1 + 0x100, holder = A1 + 0x200, pal = A2, spheres = A3, bones = A3 + 0x400, rec = OUT;
        float P[3][4][4], s[4][4];
        for (int p = 0; p < 3; p++) {
            for (int cc = 0; cc < 3; cc++) for (int k = 0; k < 3; k++) P[p][cc][k] = uniform(-1.5f, 1.5f);
            for (int k = 0; k < 3; k++) P[p][3][k] = uniform(-30.0f, 30.0f);
            P[p][0][3] = P[p][1][3] = P[p][2][3] = 0.0f;
            P[p][3][3] = 1.0f;
        }
        for (int i = 0; i < 4; i++) { for (int k = 0; k < 3; k++) s[i][k] = uniform(-0.01f, 0.01f); s[i][3] = 0.5f + i; }
        const uint16_t bone[4] = {2, 2, 2, 2};   /* (one matrix, nested spheres growing: each replaces the record whole) */
        uint8_t stale[12];
        for (int k = 0; k < 12; k++) stale[k] = (uint8_t)(0xc0 + k);
        put(SPV - 28, stale, 12);
        put(pal, P, sizeof P);
        put(spheres, s, sizeof s);
        put(bones, bone, 8);
        put(desc + 32, &bones, 8);
        put(desc + 64, &spheres, 8);
        const uint16_t one = 1, count = 4;
        put(desc + 84, &one, 2);
        put(desc + 88, &count, 2);
        *(uint8_t *)GP(desc + 90) = 1;
        put(bounds, &desc, 8);
        put(bounds + 56, &rec, 8);
        put(holder + 32, &pal, 8);
        memset(GP(rec), 0x5c, 32);
        HosMathSphere start;
        memset(&start, 0x5c, 32);
        Ctx c = ctx_for(bounds, holder, 0);
        start_call();
        chk(hos_math_800a8400(&c), "sphere: several not answered");
        HosMathSphere w = ref_model_sphere((const float (*)[4])s, bone, 4, (const float (*)[4][4])P, stale, start);
        chk(same(GP(rec), &w, 32) && !unmarked(), "sphere: several not the reference's, or unmarked");
        chk(!memcmp(((HosMathSphere *)GP(rec))->tail, stale, 12), "sphere: the stale tail from SP-28 not taken (test data)");
        *(uint8_t *)GP(desc + 90) = 0;   /* (one: the descriptor's own index, whatever the count) */
        memset(GP(rec), 0x5c, 32);
        start_call();
        chk(hos_math_800a8400(&c), "sphere: one not answered");
        w = ref_model_sphere((const float (*)[4])s, &one, 1, (const float (*)[4][4])P, stale, start);
        chk(same(GP(rec), &w, 32), "sphere: one not the reference's");
        const uint64_t zero = 0;
        put(bounds + 56, &zero, 8);
        start_call();
        chk(!hos_math_800a8400(&c) && !changed(), "sphere: no record answered");
    }
    /* body (0x817d9d80): the inline path, moving, the thread's moved-bodies stream; and without a thread context */
    {
        const uint64_t tctx = 0x20000, motion = 0x21000, record = 0x22000, prev = 0x23000, body = 0x24000, state = 0x25000;
        const uint64_t block1 = 0x26000, holder = 0x28000, G = 0x29000;
        HosMathBodyIn in;
        memset(&in, 0, sizeof in);
        HosMathBody *b = &in.body;
        const HosMathXf xf = random_transform();
        b->xf = xf;
        for (int j = 0; j < 3; j++) b->xf.row[j][3] = uniform(-0.1f, 0.1f);
        b->flags = 0x400;
        b->flags140 = 8;
        b->scale154 = (uint16_t)(bits(4.0f) >> 16);
        b->b156 = 200;
        b->ext157[0] = 10, b->ext157[1] = 20, b->ext157[2] = 30;
        b->id = 0xabcd1234u;
        for (int k = 0; k < 4; k++) b->box_hi[k] = 0.0f;
        b->box_lo[0] = b->box_lo[1] = 0.0f;
        const float qn[4] = {0.5f, 0.5f, 0.5f, 0.5f};
        memcpy(b->orient, qn, 16);
        const float st[4] = {0.0f, 0.0f, 0.70710677f, 0.70710677f};
        memcpy(in.orient, st, 16);
        for (int k = 0; k < 3; k++) in.com[k] = xf.hi[k] + 0.25;
        for (int k = 0; k < 12; k++) in.s40[k] = uniform(-2.0f, 2.0f);
        in.m48[0] = 0.5f, in.m48[1] = 0.25f, in.m64[0] = 60.0f, in.m64[1] = 1.0f, in.m80 = 0.0f;
        in.m96[0] = 0.3f, in.m96[1] = 0.4f, in.m104[0] = 1.0f, in.m104[1] = 2.0f, in.m120[0] = 0.1f, in.m120[1] = 0.2f;
        in.r76 = 0.01f;
        in.r32 = 0;
        for (int k = 0; k < 8; k++) in.prev[k] = k < 4 ? -1e4f : 1e4f;
        for (int k = 0; k < 4; k++) in.g80[k] = 0.01f;
        in.g96[0] = 50.0f, in.g96[1] = 60.0f, in.g336[0] = 0.02f, in.g336[1] = 0.03f, in.g512[0] = 0.04f, in.g512[1] = 0.05f;
        in.g640[0] = 0.001f, in.g640[1] = 0.002f;
        in.has_ctx = 1;
        in.header1 = (3u << 16) | 48;
        put(body, b, 192);
        uint8_t mo[128] = {0};
        memcpy(mo + 48, in.m48, 8), memcpy(mo + 64, in.m64, 8), memcpy(mo + 80, &in.m80, 4), memcpy(mo + 96, in.m96, 8);
        memcpy(mo + 104, in.m104, 8), memcpy(mo + 120, in.m120, 8);
        put(motion, mo, 128);
        put(record + 32, &in.r32, 4);
        put(record + 76, &in.r76, 4);
        put(prev, in.prev, 32);
        put(state, in.orient, 16);
        put(state + 16, in.com, 24);
        put(state + 40, in.s40, 48);
        put(G + 80, in.g80, 16), put(G + 96, in.g96, 8), put(G + 336, in.g336, 8), put(G + 512, in.g512, 8), put(G + 640, in.g640, 8);
        put(0x84ca4680ull, &G, 8);
        put(tctx + 1568, &block1, 8);
        put(tctx + 1888, &holder, 8);
        const uint64_t no_entries = 0;
        put(tctx + 1896, &no_entries, 8);
        *(uint8_t *)GP(holder + 677) = 0xff;
        put(block1, &in.header1, 4);
        HosMathBodyOut want_out;
        int why = -1;
        const int ok = hos_math_body_box_update(&in, &want_out, &why);
        Ctx c = ctx_for(tctx, motion, record);
        c.x[3] = prev, c.x[4] = body, c.x[5] = state;
        start_call();
        const int ans = hos_math_817d9d80(&c);
        chk(ok && ans, "body: not answered (kernel %d, why %d; gate %d)", ok, why, ans);
        int body_same = 1;
        for (int i = 0; i < 192; i++)
            if (want_out.written[i]) body_same &= ((uint8_t *)GP(body))[i] == ((uint8_t *)&want_out.body)[i];
            else body_same &= ((uint8_t *)GP(body))[i] == ((uint8_t *)b)[i];
        chk(body_same, "body: the body's bytes are not the kernel's");
        chk(want_out.append1 && G32(block1) == want_out.add1.header &&
                !memcmp((uint8_t *)GP(block1) + want_out.add1.at, want_out.add1.rec, want_out.add1.len) &&
                want_out.add1.at == 32 + 48,
            "body: the moved-bodies record not appended at the block's end with its header");
        chk(!unmarked(), "body: %d bytes changed without a mark", unmarked());
        const uint64_t nil = 0;
        c = ctx_for(nil, motion, record);
        c.x[3] = prev, c.x[4] = body, c.x[5] = state;
        put(body, b, 192);
        start_call();
        chk(!hos_math_817d9d80(&c) && !changed(), "body: no thread context answered");
    }
}

static void units_only_sphere(void) {
    float ce[6], m[4][4];
    set_affine(ce, m);
    Ctx c = ctx_for(OUT, A1, A2);
    start_call();
    chk(!hos_math_80ba6d80(&c) && !changed() && hos_math_on_80ba6d80 == 0 && hos_math_on_800a8400 == 1,
        "HOS_MATH_UNITS=sphere: affine answered, or the switches are not (affine 0, sphere 1)");
}

static void check_mode(void) {
    float ce[6], m[4][4];
    HosMathBox want;
    set_affine(ce, m);
    hos_math_affine_box(ce, (const float (*)[4])m, &want);
    memcpy(lifted_box, &want, 32);
    Ctx c = ctx_for(OUT, A1, A2);
    start_call();
    chk(hos_math_80ba6d80(&c) == 1 && lifted_calls == 1 && nested_answer == 0, "check: the lifted function not run once, "
        "or a gate inside it answered (calls %d, nested %d)", lifted_calls, nested_answer);
    chk(same(GP(OUT), &want, 32) && units[U_AFFINE].compared == 1 && units[U_AFFINE].mismatches == 0,
        "check: the same box counted as a mismatch");
    memcpy(lifted_box, &want, 32);
    lifted_box[5] ^= 1;   /* (a lifted function that writes another box: counted, and the game keeps its bytes) */
    set_affine(ce, m);
    hos_math_affine_box(ce, (const float (*)[4])m, &want);
    memcpy(lifted_box, &want, 32);
    lifted_box[5] ^= 1;
    start_call();
    hos_math_80ba6d80(&c);
    chk(units[U_AFFINE].mismatches == 1 && same(GP(OUT), lifted_box, 32), "check: a different box not counted, or not the lifted bytes kept");
}

static void other_build(void) {
    float ce[6], m[4][4];
    set_affine(ce, m);
    Ctx c = ctx_for(OUT, A1, A2);
    start_call();
    chk(!hos_math_80ba6d80(&c) && !changed() && hos_math_on_80ba6d80 == 0, "another build: the affine unit answered");
}

/* ---- relxf (0x817036a0): the placement of b relative to a ---- */
static int relxf_lifted_calls, relxf_nested = -1;
static uint8_t lifted_rel[80];
static void lifted_relxf(Ctx *c) {   /* (the check's stand-in for the lifted 0x817036a0: writes lifted_rel to x0's) */
    relxf_lifted_calls++;
    relxf_nested = hos_math_817036a0(c);
    memcpy(GP(c->x[0]), lifted_rel, 80);
}

/* the reference, from the guest's instructions (no guard): the columns by its lane shuffles, each row's lanes
   c2 b_z + (c0 b_x + c1 b_y); the translation per lane in binary64, ((b hi + b lo) - (a hi + a lo)), rotated by a's row k as
   z + (x + y), narrowed, and the remainder narrowed */
static HosMathRelXf ref_relative_transform(const HosMathXf *a, const HosMathXf *b) {
    HosMathRelXf r;
    const float *A0 = a->row[0], *A1r = a->row[1], *A2r = a->row[2];
    const float c0[4] = {A0[0], A1r[0], A2r[0], A2r[1]}, c1[4] = {A0[1], A1r[1], A2r[1], A2r[3]},
                c2[4] = {A0[2], A1r[2], A2r[2], A2r[3]};
    for (int row = 0; row < 3; row++)
        for (int k = 0; k < 4; k++) {
            const float x = c0[k] * b->row[row][0], y = c1[k] * b->row[row][1], z = c2[k] * b->row[row][2];
            const float xy = x + y;
            r.row[row][k] = z + xy;
        }
    double d[3];
    for (int k = 0; k < 3; k++) {
        const double pb = (double)b->hi[k] + (double)b->lo[k], pa = (double)a->hi[k] + (double)a->lo[k];
        d[k] = pb - pa;
    }
    for (int k = 0; k < 3; k++) {
        const double x = d[0] * (double)a->row[k][0], y = d[1] * (double)a->row[k][1], z = d[2] * (double)a->row[k][2];
        const double xy = x + y, t = z + xy;
        const float h = (float)t;
        r.hi[k] = h;
        r.lo[k] = (float)(t - (double)h);
    }
    r.hi[3] = r.hi[2];
    r.zero = 0;
    return r;
}

static void relxf_kernel(void) {
    int taken = 0, lo_nonzero = 0;
    for (int i = 0; i < 200000; i++) {
        const HosMathXf a = random_transform(), b = random_transform();
        HosMathRelXf got;
        if (!hos_math_relative_transform(&a, &b, &got)) continue;
        const HosMathRelXf want = ref_relative_transform(&a, &b);
        chk(same(&got, &want, 80), "relxf %d differs from the reference", i);
        taken++;
        lo_nonzero += got.lo[0] != 0.0f;
    }
    chk(taken > 190000 && lo_nonzero > 100000, "relxf answered %d of 200000 (a low part %d)", taken, lo_nonzero);
    /* a at the origin without rotation: b's rows (w lanes 0) and b's position */
    {
        HosMathXf a, b = random_transform();
        memset(&a, 0, sizeof a);
        a.row[0][0] = a.row[1][1] = a.row[2][2] = 1.0f;
        for (int k = 0; k < 3; k++) b.hi[k] = (float)(int)uniform(-2000.0f, 2000.0f), b.lo[k] = 0.25f;
        for (int r = 0; r < 3; r++) for (int k = 0; k < 4; k++) b.row[r][k] = uniform(0.1f, 1.0f);   /* (no zero: +0 lanes) */
        HosMathRelXf got;
        int ok = hos_math_relative_transform(&a, &b, &got);
        for (int r = 0; r < 3; r++) for (int k = 0; k < 4; k++) ok &= bits(got.row[r][k]) == bits(k < 3 ? b.row[r][k] : 0.0f);
        for (int k = 0; k < 3; k++) ok &= got.hi[k] == b.hi[k] + 0.25f && got.lo[k] == 0.0f;
        chk(ok && got.hi[3] == got.hi[2] && got.zero == 0, "relxf: a at the origin does not give b's rows and position");
    }
    /* any NaN, infinity or subnormal in an input the guest uses is given up, writing nothing; one in a lane it never uses is
       answered (a's rows 0 and 1 w lanes, b's w lanes, both high parts' w lane) */
    static const uint32_t bad[] = {0x7fc00000u, 0xff800000u, 0x00000010u, 0xffa00001u};
    static const int used[] = {0, 1, 2, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 16, 17, 18};   /* (float index in the 76 bytes) */
    static const int unused[] = {3, 7, 11, 15};
    for (int w = 0; w < 2; w++)
        for (int b = 0; b < 4; b++) {
            for (int j = 0; j < 16; j++) {
                if (w == 1 && used[j] == 11) continue;   /* (b's row 2 w lane: unused, below) */
                HosMathXf x[2] = {random_transform(), random_transform()};
                ((float *)&x[w])[used[j]] = f32(bad[b]);
                HosMathRelXf got;
                memset(&got, 0xab, sizeof got);
                chk(!hos_math_relative_transform(&x[0], &x[1], &got) && ((uint8_t *)&got)[0] == 0xab &&
                        ((uint8_t *)&got)[79] == 0xab,
                    "relxf: %#x at float %d of %c not given up, or written", bad[b], used[j], "ab"[w]);
            }
            for (int j = 0; j < 4; j++) {
                if (w == 0 && unused[j] == 11) continue;   /* (a's row 2 w lane is used: a column's fourth lane) */
                HosMathXf x[2] = {random_transform(), random_transform()};
                ((float *)&x[w])[unused[j]] = f32(bad[b]);
                HosMathRelXf got;
                const HosMathRelXf want = ref_relative_transform(&x[0], &x[1]);
                chk(hos_math_relative_transform(&x[0], &x[1], &got) && same(&got, &want, 80),
                    "relxf: %#x at unused float %d of %c not answered as the reference", bad[b], unused[j], "ab"[w]);
            }
        }
    /* a result that rounds to a subnormal float is given up (FZ would flush it): a remainder below the smallest normal */
    {
        HosMathXf a, b;
        memset(&a, 0, sizeof a);
        memset(&b, 0, sizeof b);
        a.row[0][0] = a.row[1][1] = a.row[2][2] = 1.0f;
        b.hi[0] = f32(0x08800000u);   /* (2^-110) */
        b.lo[0] = f32(0x00800001u);   /* (2^-126 (1 + 2^-23): the sum's float leaves 2^-149, a subnormal) */
        HosMathRelXf got;
        uint64_t why[3];
        hos_math_last_why(why);
        chk(!hos_math_relative_transform(&a, &b, &got) && hos_math_last_why(why) == HOS_MATH_WHY_NARROW_TINY,
            "relxf: a subnormal remainder answered, or not given up as a tiny narrowing");
        b.lo[0] = f32(0x00c00000u);   /* (1.5 x 2^-126: the float holds the sum, the remainder is an exact zero) */
        chk(hos_math_relative_transform(&a, &b, &got) && got.lo[0] == 0.0f && !signbit(got.lo[0]),
            "relxf: a remainder of zero not answered as +0");
    }
}

static void put_relxf(HosMathXf *a, HosMathXf *b) {
    *a = random_transform();
    *b = random_transform();
    put(A1, a, 76);
    put(A2, b, 76);
    memset(GP(OUT), 0x77, 80);
}

static void relxf_on(void) {
    HosMathXf a, b;
    HosMathRelXf want;
    int answered = 0;
    for (int it = 0; it < 200; it++) {
        put_relxf(&a, &b);
        Ctx c = ctx_for(OUT, A1, A2), c0;
        c.fpcr = it & 1 ? (1u << 24) : 0;
        c0 = c;
        start_call();
        const int ans = hos_math_817036a0(&c);
        const int ok = hos_math_relative_transform(&a, &b, &want);
        answered += ans;
        chk(ans == ok && (!ok || same(GP(OUT), &want, 80)), "relxf: the gate's result is not the kernel's (%d)", it);
        const HosMathRelXf ref = ref_relative_transform(&a, &b);
        chk(!ok || same(GP(OUT), &ref, 80), "relxf: the gate's result is not the reference's (%d)", it);
        chk(!unmarked(), "relxf: %d bytes changed without a mark", unmarked());
        chk(c.fpsr == c0.fpsr && !memcmp(c.x, c0.x, sizeof c.x), "relxf: FPSR or the registers changed");
        chk(changed() <= 80, "relxf: wrote outside the result");
    }
    chk(answered > 190 && hos_math_on_817036a0 == 1, "relxf: answered %d of 200, or its switch is not 1", answered);
    /* the result over a, or over b: the guest reads them all before its stores but the zero word's, which falls past them */
    for (int over = 1; over <= 2; over++) {
        put_relxf(&a, &b);
        const uint64_t at = over == 1 ? A1 : A2;
        Ctx c = ctx_for(at, A1, A2);
        start_call();
        chk(hos_math_817036a0(&c) && hos_math_relative_transform(&a, &b, &want) && same(GP(at), &want, 80) && !unmarked(),
            "relxf: the result over %c not answered as the kernel's on the inputs as they were", "ab"[over - 1]);
    }
    /* the zero word (stored first) on bytes the guest reads later: left to the lifted function */
    static const int64_t zero_on[] = {(int64_t)A1 - 76, (int64_t)A1 - 4, (int64_t)A2 - 79, (int64_t)A2 - 3};
    for (int i = 0; i < 4; i++) {
        put_relxf(&a, &b);
        Ctx c = ctx_for((uint64_t)zero_on[i], A1, A2);
        start_call();
        chk(!hos_math_817036a0(&c) && !changed(), "relxf: the zero word at %#llx (over an input) answered",
            (unsigned long long)(zero_on[i] + 76));
    }
    {   /* (just before a: the zero word ends where a starts: answered) */
        put_relxf(&a, &b);
        Ctx c = ctx_for(A1 - 80, A1, A2);
        start_call();
        chk(hos_math_817036a0(&c) && hos_math_relative_transform(&a, &b, &want) && same(GP(A1 - 80), &want, 80),
            "relxf: a result that ends where a starts not answered");
    }
    for (int mode = 0; mode < 3; mode++) {   /* (another float state: left to the lifted function) */
        put_relxf(&a, &b);
        Ctx c = ctx_for(OUT, A1, A2);
        c.fpcr = mode == 1 ? (1u << 25) : mode == 2 ? (1ull << 32) : 0;
        if (mode == 0) c.fpsr = 0;
        start_call();
        chk(!hos_math_817036a0(&c) && !changed(), "relxf: float state %d answered", mode);
    }
}

static void relxf_off(void) {
    HosMathXf a, b;
    put_relxf(&a, &b);
    chk(hos_math_on_817036a0 == 1, "relxf: its switch does not start at 1");
    Ctx c = ctx_for(OUT, A1, A2);
    start_call();
    chk(!hos_math_817036a0(&c) && !changed() && hos_math_on_817036a0 == 0, "relxf off: answered, wrote, or its switch not 0");
}

static void relxf_units(void) {   /* (HOS_MATH_UNITS=relxf: affine off, relxf on) */
    float ce[6], m[4][4];
    set_affine(ce, m);
    Ctx c = ctx_for(OUT, A1, A2);
    start_call();
    chk(!hos_math_80ba6d80(&c) && !changed() && hos_math_on_80ba6d80 == 0, "HOS_MATH_UNITS=relxf: affine answered");
    HosMathXf a, b;
    put_relxf(&a, &b);
    c = ctx_for(OUT, A1, A2);
    chk(hos_math_817036a0(&c) && hos_math_on_817036a0 == 1, "HOS_MATH_UNITS=relxf: relxf not answered");
}

static void relxf_check(void) {
    HosMathXf a, b;
    HosMathRelXf want;
    put_relxf(&a, &b);
    hos_math_relative_transform(&a, &b, &want);
    memcpy(lifted_rel, &want, 80);
    Ctx c = ctx_for(OUT, A1, A2);
    start_call();
    chk(hos_math_817036a0(&c) == 1 && relxf_lifted_calls == 1 && relxf_nested == 0, "relxf check: the lifted function not run "
        "once, or a gate inside it answered (calls %d, nested %d)", relxf_lifted_calls, relxf_nested);
    chk(same(GP(OUT), &want, 80) && units[U_RELXF].compared == 1 && units[U_RELXF].mismatches == 0,
        "relxf check: the same result counted as a mismatch");
    put_relxf(&a, &b);
    hos_math_relative_transform(&a, &b, &want);
    memcpy(lifted_rel, &want, 80);
    lifted_rel[78] ^= 1;   /* (a difference in the last word: the whole 80 bytes are compared) */
    start_call();
    hos_math_817036a0(&c);
    chk(units[U_RELXF].mismatches == 1 && same(GP(OUT), lifted_rel, 80), "relxf check: a different result not counted, or "
        "not the lifted bytes kept");
}

/* ---- the support point (0x817472e0) ---- */
/* a reference written from the guest's lanes (its instructions, not the kernel): four lanes; for a count of 1 mod 4 all
   four start with vertex 0, for 2 mod 4 lanes 0 and 1 with vertices 0 and 1 and lanes 2 and 3 with the padding (minus
   infinity) as vertices 2 and 3, otherwise lane k with vertex k; the vertices from s (1, 2, 3 or 4: n mod 4, 4 for 0) go
   round the lanes, vertex s + j into lane j mod 4, and take a lane only when greater. Then lane 0 against 1 and 2 against
   3, the first on a tie, and the pair with the greater, the first pair on a tie. Exactly three vertices: the last of
   them at the maximum. Dots: (x dx + y dy) + z dz, each operation rounded. */
static float sref_dot(const float *v, int i, const float d[4]) {
    const float a = v[3 * i] * d[0], b = v[3 * i + 1] * d[1], c = v[3 * i + 2] * d[2];
    const float ab = a + b;
    return ab + c;
}
static int sref_pick(const float *v, int n, const float d[4]) {
    if (n == 3) {
        const float x[3] = {sref_dot(v, 0, d), sref_dot(v, 1, d), sref_dot(v, 2, d)};
        float m = x[0];
        for (int i = 1; i < 3; i++) if (x[i] > m) m = x[i];
        int pick = 0;
        for (int i = 0; i < 3; i++) if (x[i] >= m) pick = i;
        return pick;
    }
    float best[4];
    int idx[4], s;
    const int r = n & 3;
    if (r == 1) {
        for (int k = 0; k < 4; k++) best[k] = sref_dot(v, 0, d), idx[k] = 0;
        s = 1;
    } else if (r == 2) {
        best[0] = sref_dot(v, 0, d), best[1] = sref_dot(v, 1, d), best[2] = best[3] = -INFINITY;
        for (int k = 0; k < 4; k++) idx[k] = k;
        s = 2;
    } else {
        for (int k = 0; k < 4; k++) best[k] = sref_dot(v, k, d), idx[k] = k;
        s = r == 3 ? 3 : 4;
    }
    for (int i = s; i < n; i++) {
        const int k = (i - s) & 3;
        const float x = sref_dot(v, i, d);
        if (x > best[k]) best[k] = x, idx[k] = i;
    }
    const int s01 = best[0] >= best[1] ? idx[0] : idx[1], s23 = best[2] >= best[3] ? idx[2] : idx[3];
    const float m01 = best[0] >= best[1] ? best[0] : best[1], m23 = best[2] >= best[3] ? best[2] : best[3];
    return m01 >= m23 ? s01 : s23;
}
static int sfirst_max(const float *v, int n, const float d[4]) {   /* (a plain argmax, the first of equal: to count ties) */
    int w = 0;
    for (int i = 1; i < n; i++) if (sref_dot(v, i, d) > sref_dot(v, w, d)) w = i;
    return w;
}
/* the module's constants as the image has them: the jump bytes, the mask table, the lanes block (step, indices), the
   padding block (minus infinity at +0x30) and the two pointers */
#define S_LANES 0x83eb08c0ull
#define S_PADBLK 0x83eb09d0ull
static HosMathSupportTables stables(void) {
    HosMathSupportTables t = {{88, 0, 14, 40}, -INFINITY, {0, 1, 2, 3}, {4, 4, 4, 4}, {0, 0, 1, 1, 2, 2, 2, 2}};
    return t;
}
static void sput_tables(void) {
    const HosMathSupportTables t = stables();
    put(0x83eb4560ull, t.jump, 4);
    put(0x83eb09b0ull, t.select, 8);
    put(S_LANES + 0x40, t.step, 16);
    put(S_LANES + 0x50, t.index, 16);
    const uint64_t lanes = S_LANES, padblk = S_PADBLK;
    put(0x84cb8120ull, &lanes, 8);
    put(0x84ca4680ull, &padblk, 8);
    const float pad[2] = {-INFINITY, -INFINITY};
    put(padblk + 0x30, pad, 8);
}
static void sfill(float *v, int n, int mode) {   /* mode 0 floats, 1 small integers (ties), 2 a few values repeated */
    for (int i = 0; i < 3 * n; i++)
        v[i] = mode == 0 ? uniform(-4.0f, 4.0f) : mode == 1 ? (float)((int)(next() % 5) - 2) : (float)(next() % 3) * 0.5f;
    for (int i = 3 * n; i < 3 * n + 9; i++) v[i] = f32(0x7fc00000u);   /* (three vertices of NaN past the end: never read) */
}
static int sid(const uint8_t out[16]) { uint32_t id; memcpy(&id, out + 12, 4); return (id & 0xff000000u) == 0x3f000000u ? (int)(id & 0xffffff) : -1; }

static uint8_t lifted16[16];
static int lifted16_calls, nested16 = -1;
static void lifted_support(Ctx *c) {   /* (the check's stand-in for the lifted 0x817472e0: writes lifted16 to x2's) */
    lifted16_calls++;
    nested16 = hos_math_817472e0(c);
    memcpy(GP(c->x[2]), lifted16, 16);
}

static void support_unit(void) {
    const HosMathSupportTables t = stables();
    static float v[3 * 310];
    uint8_t out[16];
    float d[4];
    int taken = 0, ties = 0, lane_ties = 0;
    /* the kernel against the reference: every count 1 to 40, then longer ones; floats, small integers, few values, a zero
       direction, a direction along one axis */
    for (int n = 1; n <= 300; n += n < 40 ? 1 : 37) {
        for (int rep = 0; rep < 600; rep++) {
            const int mode = rep % 3;
            sfill(v, n, mode);
            for (int k = 0; k < 4; k++) d[k] = mode == 1 ? (float)((int)(next() % 3) - 1) : uniform(-2.0f, 2.0f);
            if (rep % 50 == 7) d[0] = d[1] = d[2] = 0.0f;
            if (rep % 50 == 9) d[3] = f32(0x7fc00000u);   /* (w is not used) */
            memset(out, 0xab, 16);
            if (!hos_math_support_point((const uint8_t *)v, n, d, &t, out)) {
                chk(0, "support: n %d rep %d not answered", n, rep);
                continue;
            }
            const int want = sref_pick(v, n, d);
            chk(sid(out) == want && !memcmp(out, v + 3 * want, 12), "support: n %d rep %d picked %d, the guest's lanes %d", n,
                rep, sid(out), want);
            taken++;
            ties += want != sfirst_max(v, n, d);
            lane_ties += n >= 2 && sref_dot(v, want, d) == sref_dot(v, sfirst_max(v, n, d), d) && want != sfirst_max(v, n, d);
        }
    }
    chk(taken == 47 * 600 && ties > 3000 && lane_ties == ties, "support: answered %d, ties where the lanes' choice is not the "
        "first maximum %d (%d of them equal dots)", taken, ties, lane_ties);
    /* ties, by hand (after Hookshot's support_test.cpp, and one the plain argmax gets wrong) */
    {
        const float dx[4] = {1, 0, 0, 0};
        float w[(8 + 3) * 3] = {0};
        w[3] = 1, w[6] = 1;   /* (four vertices: the second and third equal and the largest: the second) */
        chk(hos_math_support_point((const uint8_t *)w, 4, dx, &t, out) && sid(out) == 1, "support: tie of four, %d", sid(out));
        memset(w, 0, sizeof w);
        w[0] = 2, w[3] = 1, w[6] = 2;   /* (three: the first and the last equal and the largest: the last) */
        chk(hos_math_support_point((const uint8_t *)w, 3, dx, &t, out) && sid(out) == 2, "support: tie of three, %d", sid(out));
        chk(hos_math_support_point((const uint8_t *)w, 1, dx, &t, out) && sid(out) == 0, "support: one vertex, %d", sid(out));
        memset(w, 0, sizeof w);
        w[3 * 1] = 5, w[3 * 4] = 5;   /* (eight: vertex 1 in lane 1, vertex 4 in lane 0, equal: lane 0's, vertex 4) */
        chk(hos_math_support_point((const uint8_t *)w, 8, dx, &t, out) && sid(out) == 4, "support: tie across lanes, %d", sid(out));
        memset(w, 0, sizeof w);
        w[3 * 2] = 5, w[3 * 1] = 5;   /* (two of 2 mod 4: lanes 0 and 1 hold vertices 0, 1; then vertex 2 in lane 0) */
        chk(hos_math_support_point((const uint8_t *)w, 6, dx, &t, out) && sid(out) == 2, "support: tie, six, %d", sid(out));
        const float zero[4] = {0, 0, 0, 0};   /* (a zero direction: every dot 0, the lanes' rules pick) */
        sfill(v, 9, 0);
        chk(hos_math_support_point((const uint8_t *)v, 9, zero, &t, out) && sid(out) == sref_pick(v, 9, zero),
            "support: zero direction, %d", sid(out));
    }
    /* give-ups: nothing written */
    {
        float dd[4] = {1, 2, 3, 4};
        sfill(v, 6, 0);
        HosMathSupportTables bad = t;
        bad.jump[1] = 7;
        memset(out, 0xab, 16);
        chk(!hos_math_support_point((const uint8_t *)v, 0, dd, &t, out) && !hos_math_support_point((const uint8_t *)v, -3, dd, &t, out) &&
                !hos_math_support_point(NULL, 5, dd, &t, out) && !hos_math_support_point((const uint8_t *)v, 5, dd, &bad, out) &&
                out[0] == 0xab && out[15] == 0xab,
            "support: no vertex, no array or an unknown case answered, or written");
        static const uint32_t badv[] = {0x7fc00000u, 0xff800000u, 0x00000010u, 0x80400000u, 0x7fa00000u};
        for (int b = 0; b < 5; b++) {
            for (int n = 1; n <= 9; n++) {
                sfill(v, n, 0);
                v[3 * (n - 1) + (b % 3)] = f32(badv[b]);   /* (in the last vertex: the rounds' or a case's) */
                chk(!hos_math_support_point((const uint8_t *)v, n, dd, &t, out), "support: vertex %#x, n %d answered", badv[b], n);
            }
            float bd[4] = {1, 2, 3, 4};
            bd[b % 3] = f32(badv[b]);
            sfill(v, 5, 0);
            chk(!hos_math_support_point((const uint8_t *)v, 5, bd, &t, out), "support: direction %#x answered", badv[b]);
        }
        sfill(v, 5, 0);
        v[4] = 1e-30f, dd[1] = 1e-20f;   /* (a product below the smallest normal) */
        chk(!hos_math_support_point((const uint8_t *)v, 5, dd, &t, out), "support: an underflowing product answered");
        v[4] = 1e30f, dd[1] = 1e30f;   /* (one that overflows) */
        chk(!hos_math_support_point((const uint8_t *)v, 5, dd, &t, out), "support: an overflowing product answered");
        HosMathSupportTables nanpad = t;
        nanpad.pad = f32(0x7fc00000u);
        float d1[4] = {1, 0.5f, 0.25f, 0};
        sfill(v, 6, 0);
        chk(!hos_math_support_point((const uint8_t *)v, 6, d1, &nanpad, out), "support: a NaN padding answered");
        chk(hos_math_support_point((const uint8_t *)v, 6, d1, &t, out), "support: the minus-infinity padding not answered");
    }
    /* the gate: x0 the relative array's header, x1 the direction, x2 the answer; the module's constants in memory */
    sput_tables();
    for (int it = 0; it < 400; it++) {
        const int n = 1 + it % 45;
        sfill(v, n, it % 3);
        for (int k = 0; k < 4; k++) d[k] = uniform(-2.0f, 2.0f);
        const int32_t head[2] = {(int32_t)(A3 - A1), n};
        put(A1, head, 8);
        put(A2, d, 16);
        put(A3, v, (size_t)(3 * n + 9) * 4);
        memset(GP(OUT), 0x77, 64);
        Ctx c = ctx_for(A1, A2, OUT), c0;
        c.fpcr = it & 1 ? (1u << 24) : 0;
        c0 = c;
        start_call();
        const int want = sref_pick(v, n, d);
        chk(hos_math_817472e0(&c), "support gate: n %d not answered", n);
        chk(sid(GP(OUT)) == want && !memcmp(GP(OUT), v + 3 * want, 12), "support gate: n %d picked %d, the lanes %d", n,
            sid(GP(OUT)), want);
        chk(!unmarked() && changed() <= 16 && !memcmp((uint8_t *)GP(OUT) + 16, before + (OUT - LOW) + 16, 48),
            "support gate: %d bytes changed unmarked, or written past the 16 bytes", unmarked());
        chk(c.fpsr == c0.fpsr && !memcmp(c.x, c0.x, sizeof c.x) && !wild, "support gate: FPSR or a register changed, or a wild read");
    }
    {   /* the answer over the vertex array itself (read before it is written, as the guest does) */
        sfill(v, 7, 0);
        d[0] = 1, d[1] = d[2] = d[3] = 0;
        const int32_t head[2] = {(int32_t)(A3 - A1), 7};
        put(A1, head, 8), put(A2, d, 16), put(A3, v, 7 * 12);
        const int want = sref_pick(v, 7, d);
        Ctx c = ctx_for(A1, A2, A3 + 12);
        chk(hos_math_817472e0(&c) && sid(GP(A3 + 12)) == want && !memcmp(GP(A3 + 12), v + 3 * want, 12),
            "support gate: the answer over the vertices not the reference's");
    }
    {   /* declines: nothing written */
        sfill(v, 7, 0);
        put(A3, v, 7 * 12);
        const float dir[4] = {1, 2, 3, 0};
        put(A2, dir, 16);
        const int32_t none[2] = {0, 7}, empty[2] = {(int32_t)(A3 - A1), 0}, ok[2] = {(int32_t)(A3 - A1), 7};
        Ctx c = ctx_for(A1, A2, OUT);
        put(A1, none, 8);
        start_call();
        chk(!hos_math_817472e0(&c) && !changed(), "support gate: no array answered");
        put(A1, empty, 8);
        start_call();
        chk(!hos_math_817472e0(&c) && !changed(), "support gate: no vertex answered");
        put(A1, ok, 8);
        const uint64_t elsewhere = S_LANES + 0x100;   /* (the rounds' indices elsewhere than the starts' block) */
        put(0x84cb8120ull, &elsewhere, 8);
        start_call();
        chk(!hos_math_817472e0(&c) && !changed(), "support gate: the lanes' pointer moved, answered");
        sput_tables();
        for (int mode = 0; mode < 5; mode++) {
            c = ctx_for(A1, A2, OUT);
            c.fpcr = mode == 1 ? (1u << 25) : mode == 2 ? (2u << 22) : mode == 3 ? (1u << 26) : mode == 4 ? (1ull << 32) : 0;
            if (mode == 0) c.fpsr = 0;
            start_call();
            chk(!hos_math_817472e0(&c) && !changed(), "support gate: FPCR %#llx / FPSR %#llx answered",
                (unsigned long long)c.fpcr, (unsigned long long)c.fpsr);
        }
        c = ctx_for(A1, A2, OUT);
        start_call();
        chk(hos_math_817472e0(&c), "support gate: the declines' inputs not answered in the open float state");
    }
}

static void support_check(void) {
    const HosMathSupportTables t = stables();
    static float v[3 * 20];
    sput_tables();
    sfill(v, 11, 0);
    const float d[4] = {0.5f, -1.0f, 0.25f, 0.0f};
    const int32_t head[2] = {(int32_t)(A3 - A1), 11};
    put(A1, head, 8), put(A2, d, 16), put(A3, v, sizeof v);
    uint8_t want[16];
    chk(hos_math_support_point((const uint8_t *)v, 11, d, &t, want), "support check: the kernel declined");
    start();
    units[U_SUPPORT].lifted = lifted_support;
    memcpy(lifted16, want, 16);
    Ctx c = ctx_for(A1, A2, OUT);
    start_call();
    chk(hos_math_817472e0(&c) == 1 && lifted16_calls == 1 && nested16 == 0, "support check: the lifted function not run once, "
        "or the gate inside it answered (calls %d, nested %d)", lifted16_calls, nested16);
    chk(same(GP(OUT), want, 16) && units[U_SUPPORT].compared == 1 && units[U_SUPPORT].mismatches == 0,
        "support check: the same answer counted as a mismatch");
    lifted16[3] ^= 1;   /* (a lifted function that writes another answer: counted, and the game keeps its bytes) */
    start_call();
    hos_math_817472e0(&c);
    chk(units[U_SUPPORT].mismatches == 1 && same(GP(OUT), lifted16, 16), "support check: a different answer not counted, or "
        "not the lifted bytes kept");
}

int main(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "";
    if (!strcmp(what, "kernels")) kernels();
    else if (!strcmp(what, "off")) gates_off();
    else if (!strcmp(what, "on")) gates_on(1);
    else if (!strcmp(what, "units")) units_only_sphere();
    else if (!strcmp(what, "check")) check_mode();
    else if (!strcmp(what, "build")) { strcpy(hos_main_build_id, "0123456789abcdef"); other_build(); }
    else if (!strcmp(what, "relxf-kernel")) relxf_kernel();
    else if (!strcmp(what, "relxf-on")) relxf_on();
    else if (!strcmp(what, "relxf-off")) relxf_off();
    else if (!strcmp(what, "relxf-units")) relxf_units();
    else if (!strcmp(what, "relxf-check")) relxf_check();
    else if (!strcmp(what, "support")) support_unit();
    else if (!strcmp(what, "check-support")) support_check();
    else { printf("FAIL unknown %s\n", what); return 2; }
    printf("DONE %s passed %d failed %d\n", what, passed, failed);
    return failed != 0;
}
'''

# (old, new) faults the checks must see
BROKEN_MID = ("hos_math_kernels.c", "!= 0.0) hm_fail(g, HOS_MATH_WHY_FMA_MIDPOINT", "!= 0.0 && 0) hm_fail(g, HOS_MATH_WHY_FMA_MIDPOINT")
BROKEN_MARK = ("hos_math.c", "    A64_MARK(out, 32);\n", "")
BROKEN_CHECK = ("hos_math.c", "        compare(u, c, out, mine);\n        return 1;", "        compare(u, c, out, mine);\n"
                "        memcpy(GP(out), mine, 32);\n        return 1;")
RUNS = (("kernels", {}), ("off", {"HOS_MATH": "0"}), ("off", {"HOS_MATH": "off"}), ("on", {}), ("on", {"HOS_MATH": "1"}),
        ("units", {"HOS_MATH": "1", "HOS_MATH_UNITS": "sphere"}),
        ("check", {"HOS_MATH_CHECK": "1", "HOS_MATH_UNITS": "affine"}), ("build", {"HOS_MATH": "1"}))
# relxf (0x817036a0)
BROKEN_RELXF_SUM = ("hos_math_kernels.c", "r.row[row][k] = hm_add32(&g, p2, hm_add32(&g, p0, p1));",
                    "r.row[row][k] = hm_add32(&g, hm_add32(&g, p2, p0), p1);")
BROKEN_RELXF_ZERO = ("hos_math.c", "zero_at < c->x[i] + 76) return 0;", "zero_at < c->x[i] + 76) (void)0;")
BROKEN_RELXF_MARK = ("hos_math.c", "    A64_MARK(out, len);\n", "")
RUNS += (("relxf-kernel", {}), ("relxf-on", {}), ("relxf-on", {"HOS_MATH": "1"}), ("relxf-off", {"HOS_MATH": "0"}),
         ("relxf-off", {"HOS_MATH": "off"}),
         ("relxf-units", {"HOS_MATH": "1", "HOS_MATH_UNITS": "relxf"}),
         ("relxf-check", {"HOS_MATH_CHECK": "1", "HOS_MATH_UNITS": "relxf"}))
BROKEN = (("relxf: the rows' sum in another order", BROKEN_RELXF_SUM, "relxf-kernel", {}),
          ("relxf: the zero word's overlap rule taken out", BROKEN_RELXF_ZERO, "relxf-on", {"HOS_MATH": "1"}),
          ("relxf: the marks taken out", BROKEN_RELXF_MARK, "relxf-on", {"HOS_MATH": "1"}))
# support (0x817472e0)
BROKEN_SUPPORT_TIE = ("hos_math_kernels.c", "best[0] >= best[1] ? idx[0] : idx[1]", "best[0] > best[1] ? idx[0] : idx[1]")
BROKEN_SUPPORT_START = ("hos_math_kernels.c", "start = jump == 88 ? 4 : 3;", "start = 3;")
BROKEN_SUPPORT_MARK = ("hos_math.c", "    A64_MARK(out, 16);\n", "")
RUNS += (("support", {}), ("support", {"HOS_MATH": "1"}), ("check-support", {"HOS_MATH_CHECK": "1", "HOS_MATH_UNITS": "support"}))
BROKEN += (("support: a tie of lanes 0 and 1 taken by lane 1", BROKEN_SUPPORT_TIE, "support", {"HOS_MATH": "1"}),
           ("support: the rounds start at the fourth vertex for a count of 0 mod 4", BROKEN_SUPPORT_START, "support",
            {"HOS_MATH": "1"}),
           ("support: the answer's mark taken out", BROKEN_SUPPORT_MARK, "support", {"HOS_MATH": "1"}))


def build(cxx, tmp, broken=None):
    stem, ext = os.path.splitext(cxx) if cxx.lower().endswith(".exe") else (cxx, "")
    cc = stem[:-2] + ext if stem.endswith("++") else "cc"   # (the C compiler beside the C++ one)
    if Path(cc).name == "g" or cc.endswith("-g"):
        cc += "cc"
    d = Path(tmp) / ("broken%d" % len(list(Path(tmp).glob("broken*"))) if broken else "ok")
    d.mkdir()
    for f in ("hos_math.c", "hos_math_kernels.c", "hos_math_kernels.h"):
        src = (ROOT / "host" / f).read_text(encoding="utf-8")
        if broken and broken[0] == f:
            if src.count(broken[1]) != 1:
                raise SystemExit("FAIL: the broken variant's line is not in host/%s: %r" % (f, broken[1]))
            src = src.replace(broken[1], broken[2])
        (d / f).write_text(src, encoding="utf-8")   # (beside the stand-in hos.h: quotes look there first)
    (d / "hos.h").write_text(HOS_H, encoding="utf-8")
    (d / "fixture.c").write_text(FIXTURE, encoding="utf-8")
    exe = d / "fixture.exe"
    # (the host's flags that matter here: optimised, no contraction; -march as the build's where the compiler takes it)
    flags = ["-O2", "-ffp-contract=off", "-D_CRT_SECURE_NO_WARNINGS"]
    subprocess.run([cc, "-std=gnu11", "-include", str(ENV_ON_H), "-Wall", "-Wextra", "-Wno-unused-parameter",
                    "-Wno-unused-function", "-I", str(d), str(d / "fixture.c"), str(d / "hos_math_kernels.c"), "-o", str(exe)]
                   + flags + ([] if os.name == "nt" else ["-lm"]), check=True)
    return exe


def run(exe, what, env):
    e = {k: v for k, v in os.environ.items() if not k.startswith("HOS_MATH")}
    e.update(env)
    r = subprocess.run([str(exe), what], capture_output=True, text=True, env=e)
    out = r.stdout.splitlines()
    fails = [ln[5:] for ln in out if ln.startswith("FAIL ")]
    if r.returncode and not fails:
        fails = ["%s: exit %d %s" % (what, r.returncode, r.stderr[-300:])]
    return fails, (out[-1] if out else "")


def patches_check():
    sys.path.insert(0, str(ROOT / "nx2"))
    import oot_patches
    fails = []
    heads = "".join("void f_%s(Ctx *__restrict A64_NOESC c) {\n    c->x[0] = 1;\n}\n" % a for a in oot_patches.MATH_GATES)
    text = '#include "a64.h"\n' + heads
    out, n = oot_patches.patch_math_gates(text)
    again, n2 = oot_patches.patch_math_gates(out)
    if n != len(oot_patches.MATH_GATES) or n2 != n or again != out:
        fails.append("oot_patches: the gates were put in %d / %d times, or again on a patched text" % (n, n2))
    for a in oot_patches.MATH_GATES:
        gate = oot_patches.MATH_GATE % (a, a)
        if out.count(gate) != 1 or "void f_%s(Ctx *__restrict A64_NOESC c) {\n%s" % (a, gate) not in out:
            fails.append("oot_patches: f_%s's gate is not first in it, once" % a)
        if (out.count("extern volatile int hos_math_on_%s;" % a) != 1
                or out.count("extern int hos_math_%s(Ctx *A64_NOESC c);" % a) != 1):
            fails.append("oot_patches: f_%s's declarations not there once" % a)
    if oot_patches.patch_file(text, "x.c", False)[0] != text:
        fails.append("oot_patches: the gates put into a build that is not the supported one")
    if oot_patches.patch_file(text, "x.c", True)[1]["math gates"] != len(oot_patches.MATH_GATES):
        fails.append("oot_patches: patch_file does not count every gate")
    host = (ROOT / "host" / "hos_math.c").read_text(encoding="utf-8")
    for a in oot_patches.MATH_GATES:
        if ("hos_math_on_%s = 1" % a) not in host or ("int hos_math_%s(Ctx *c) {" % a) not in host:
            fails.append("host/hos_math.c: the gate of %s (its switch at 1, its function) is not defined" % a)
    return fails


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    fails = patches_check()
    if fails:
        raise SystemExit("FAIL:\n  " + "\n  ".join(fails))
    print("PASS: nx2/oot_patches.py puts one gate first in each of the %d functions, defined in host/hos_math.c"
          % len(sys.modules["oot_patches"].MATH_GATES))
    with tempfile.TemporaryDirectory(prefix="native-math-") as tmp:
        exe = build(a.cxx, tmp)
        for what, env in RUNS:
            fails, last = run(exe, what, env)
            if fails:
                raise SystemExit("FAIL (%s):\n  %s" % (what, "\n  ".join(fails[:20])))
            print("PASS: %s%s (%s)" % (what, "".join(" %s=%s" % kv for kv in env.items()), last))
        for name, fault, what, env in (("the midpoint rule taken out", BROKEN_MID, "kernels", {}),
                                       ("the marks taken out", BROKEN_MARK, "on", {"HOS_MATH": "1"}),
                                       ("the check gives the game the native bytes", BROKEN_CHECK, "check",
                                        {"HOS_MATH_CHECK": "1", "HOS_MATH_UNITS": "affine"})) + BROKEN:
            fails, _ = run(build(a.cxx, tmp, fault), what, env)
            if not fails:
                raise SystemExit("FAIL: the broken copy (%s) passed: the checks prove nothing" % name)
            print("PASS: the broken copy (%s) fails (%d checks, e.g. %s)" % (name, len(fails), fails[0]))


if __name__ == "__main__":
    main()
