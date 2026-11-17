"""The native maths units (host/hos_math.c and host/hos_math_kernels.c, HOS_MATH), compiled as they are over a small stand-in
guest memory (no game data):

- the kernels against references written straight from what each guest function computes (no guard), on random ordinary
  inputs: the vertex set's box, the oriented box's, the segment's, the affine box, the model sphere (both branches, the
  stale tail); the fused multiply-add against the C library's correctly rounded fmaf on 2 million random triples, the
  midpoint case where rounding twice is wrong (given up) and a midpoint reached exactly (answered); Arm's FMIN / FMAX
  truth table (signed zeros, NaNs quieted, the first operand's first); the outward rounding steps; every kernel gives up,
  writing nothing, on a NaN, an infinity or a subnormal input;
- the gates: with HOS_MATH unset each answers nothing, writes nothing and leaves its switch 0 after the first call (so the
  lifted code's gate is one load and a branch from then on); with HOS_MATH=1 each unit reads its function's arguments where
  the function has them (x0..x5, SP; the relative vertex array, the model's descriptor single and several, the global bias
  object, the body's thread streams) and writes what the kernel computes, every byte it changes marked for the GPU mirror
  (HOS_WRITTEN), FPSR and the registers left as they were; an FPCR with any bit but FZ (the host's inhibit bit too), FPSR.IXC
  clear, no vertex array, no sphere record, no thread context are left to the lifted function, writing nothing; HOS_MATH_UNITS picks units; another game build turns
  every unit off;
- the check (HOS_MATH_CHECK=1): the lifted function (a stand-in here) runs and its bytes are what the game keeps, a
  difference is counted as a mismatch, and a gate called from inside the lifted function answers nothing (no recursion);
- nx2/oot_patches.py puts one gate first in each of the five functions (once, again on a patched text), and every gate's
  switch and function is defined in host/hos_math.c;
- broken copies must fail: the midpoint rule taken out, the marks taken out, the check giving the game the native bytes.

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
int wild;
void *tm_gp(uint64_t a) {
    if (a >= LOW && a - LOW < LOW_SIZE) return low + (a - LOW);
    if (a >= GLOB1 && a - GLOB1 < 4096) return g1 + (a - GLOB1);
    if (a >= GLOB2 && a - GLOB2 < 4096) return g2 + (a - GLOB2);
    if (a >= GLOB3 && a - GLOB3 < 4096) return g3 + (a - GLOB3);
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
A64Fn a64_lookup(uint64_t addr) { (void)addr; return lifted; }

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
    Ctx c = ctx_for(OUT, A1, A2);
    start_call();
    chk(!gate[1](&c) && !changed(), "off: the affine gate answered or wrote");
    for (int i = 0; i < 5; i++) chk(*on[i] == 0, "off: gate %d's switch is %d after the first call", i, *on[i]);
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

int main(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "";
    if (!strcmp(what, "kernels")) kernels();
    else if (!strcmp(what, "off")) gates_off();
    else if (!strcmp(what, "on")) gates_on(1);
    else if (!strcmp(what, "units")) units_only_sphere();
    else if (!strcmp(what, "check")) check_mode();
    else if (!strcmp(what, "build")) { strcpy(hos_main_build_id, "0123456789abcdef"); other_build(); }
    else { printf("FAIL unknown %s\n", what); return 2; }
    printf("DONE %s passed %d failed %d\n", what, passed, failed);
    return failed != 0;
}
'''

# (old, new) faults the checks must see
BROKEN_MID = ("hos_math_kernels.c", "!= 0.0) hm_fail(g, HOS_MATH_WHY_FMA_MIDPOINT", "!= 0.0 && 0) hm_fail(g, HOS_MATH_WHY_FMA_MIDPOINT")
BROKEN_MARK = ("hos_math.c", "    HOS_WRITTEN(GP(out), 32);\n", "")
BROKEN_CHECK = ("hos_math.c", "        compare(u, c, out, mine);\n        return 1;", "        compare(u, c, out, mine);\n"
                "        memcpy(GP(out), mine, 32);\n        return 1;")
RUNS = (("kernels", {}), ("off", {}), ("on", {"HOS_MATH": "1"}), ("units", {"HOS_MATH": "1", "HOS_MATH_UNITS": "sphere"}),
        ("check", {"HOS_MATH_CHECK": "1", "HOS_MATH_UNITS": "affine"}), ("build", {"HOS_MATH": "1"}))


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
    if n != 5 or n2 != 5 or again != out:
        fails.append("oot_patches: the gates were put in %d / %d times, or again on a patched text" % (n, n2))
    for a in oot_patches.MATH_GATES:
        gate = oot_patches.MATH_GATE % (a, a)
        if out.count(gate) != 1 or "void f_%s(Ctx *__restrict A64_NOESC c) {\n%s" % (a, gate) not in out:
            fails.append("oot_patches: f_%s's gate is not first in it, once" % a)
        if out.count("extern volatile int hos_math_on_%s;" % a) != 1 or out.count("extern int hos_math_%s(Ctx *c);" % a) != 1:
            fails.append("oot_patches: f_%s's declarations not there once" % a)
    if oot_patches.patch_file(text, "x.c", False)[0] != text:
        fails.append("oot_patches: the gates put into a build that is not the supported one")
    if oot_patches.patch_file(text, "x.c", True)[1]["math gates"] != 5:
        fails.append("oot_patches: patch_file does not count the five gates")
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
    print("PASS: nx2/oot_patches.py puts one gate first in each of the five functions, defined in host/hos_math.c")
    with tempfile.TemporaryDirectory(prefix="native-math-") as tmp:
        exe = build(a.cxx, tmp)
        for what, env in RUNS:
            fails, last = run(exe, what, env)
            if fails:
                raise SystemExit("FAIL (%s):\n  %s" % (what, "\n  ".join(fails[:20])))
            print("PASS: %s (%s)" % (what, last))
        for name, fault, what, env in (("the midpoint rule taken out", BROKEN_MID, "kernels", {}),
                                       ("the marks taken out", BROKEN_MARK, "on", {"HOS_MATH": "1"}),
                                       ("the check gives the game the native bytes", BROKEN_CHECK, "check",
                                        {"HOS_MATH_CHECK": "1", "HOS_MATH_UNITS": "affine"})):
            fails, _ = run(build(a.cxx, tmp, fault), what, env)
            if not fails:
                raise SystemExit("FAIL: the broken copy (%s) passed: the checks prove nothing" % name)
            print("PASS: the broken copy (%s) fails (%d checks, e.g. %s)" % (name, len(fails), fails[0]))


if __name__ == "__main__":
    main()
