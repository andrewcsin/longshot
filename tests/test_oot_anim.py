"""HOS_NATIVE_ANIM: the animation maths' hooks (host/oot_anim.c, nx2/oot_patches.py patch_anim).

- nx2/oot_patches.py puts a hook first in f_814f6c60 and in f_814f0620, once each, on the supported build only, and a
  second run changes nothing.
- host/oot_anim.c, built as it is with host/anim_kernels.c over a small guest window of its own (and the page of main's
  pointer to the sine table), with a stand-in for the lifted routine that counts its calls:
  - off (0 or off): the hook never answers; the lifted routine runs;
  - on (unset or 1): a blend is answered with the kernel's bytes in the record x1 + 0x50 * w3 (w3 negative too), the record's page
    marked for the GPU mirror, FPSR left as it was; the hook leaves to the lifted routine (writing nothing) the blender's
    multiplicative mode, an FPCR other than the default (FZ apart), FPSR.IXC clear, a record or result past the window, a
    record over the result or the blender's flag byte, and inputs the kernel declines;
  - on, f_814f0620: a bone's curves are answered with the kernel's values in the result and its cache records, their
    pages marked; left to the lifted routine: the float mode, and what the kernel declines (a curve kind it does not take);
  - check: the lifted routines run and their results stay; a difference from the host kernel is logged.
The gate the hook uses is the lift's own RECOMP_FPX_OPEN, cut from the vendored translator (third_party/a64-kit).

python -I -B tests/test_oot_anim.py [--cc gcc]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from anim_test_support import compiler, cpu_features  # noqa: E402
# (env_on, the switches' rule, before the code: gpu/vk/compat/longshot_env.h)
ENV_ON_H = str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches  # noqa: E402

LIFTED = ('#include "a64.h"\n'
          "void f_814f6c00(Ctx *__restrict A64_NOESC c) {\n"
          "}\n"
          "void f_814f6c60(Ctx *__restrict A64_NOESC c) {\n"
          "    /* nop/hint */\n"
          "    { uint64_t _a=c->x[31], _b=80ULL; uint64_t _r=_a-_b; c->x[31]=_r; }\n"
          "}\n"
          "void f_814f6ea0(Ctx *__restrict A64_NOESC c) {\n"
          "}\n"
          "void f_814f7080(Ctx *__restrict A64_NOESC c) {\n"
          "    /* nop/hint */\n"
          "}\n"
          "void f_814f5430(Ctx *__restrict A64_NOESC c) {\n"
          "    /* nop/hint */\n"
          "}\n"
          "void f_81500200(Ctx *__restrict A64_NOESC c) {\n"
          "c->x[30] = 0x81500230ULL; f_800a8df0(c);\n"
          "    c->x[11]=recomp_load64(c,c->x[19] + 0);\n"
          "L_81500530:;\n"
          "    c->x[8]=0;\n"
          "}\n"
          "void f_814f0620(Ctx *__restrict A64_NOESC c) {\n"
          "    /* nop/hint */\n"
          "}\n")

HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
typedef struct { uint64_t x[32]; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; } Ctx;
typedef void (*A64Fn)(Ctx *);
#define WINDOW 0x40000ull   /* (64 pages of guest memory) */
#define HIGH 0x84cb4000ull  /* (and the page of main's pointers to the sine table and g3d's curve tables) */
#define TABS 0x8489a000ull  /* (and the page of the curve tables) */
#define COEF 0x84ca2000ull  /* (and the page of main's pointers to the sine and cosine coefficients) */
extern uint8_t *window, *high, *tabs, *coef;
extern uint8_t marks[WINDOW >> 12];
#define A64_MARK_BITMAP 1
#define A64_DIRTY_PAGES (WINDOW >> 12)
extern uint8_t a64_gpu_pages[A64_DIRTY_PAGES / 8];
#define A64_GPU_PAGE(a) ((a64_gpu_pages[((uint64_t)(a) >> 12) >> 3] >> (((uint64_t)(a) >> 12) & 7)) & 1)
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a < WINDOW && n <= WINDOW - a) return window + a;
    if (a >= HIGH && a - HIGH < 0x1000 && n <= 0x1000 - (a - HIGH)) return high + (a - HIGH);
    if (a >= TABS && a - TABS < 0x1000 && n <= 0x1000 - (a - TABS)) return tabs + (a - TABS);
    if (a >= COEF && a - COEF < 0x1000 && n <= 0x1000 - (a - COEF)) return coef + (a - COEF);
    return (void *)0;
}
void test_written(const void *p, size_t n);
#define HOS_WRITTEN(p, n) test_written((p), (n))
#define A64_MARK(a, n) do { if (A64_GPU_PAGE(a)) test_written(window + (uint64_t)(a), (size_t)(n)); } while (0)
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
#include "anim_kernels.h"
int hos_anim_814f6c60(Ctx *c, A64Fn lifted);
int hos_anim_814f0620(Ctx *c, A64Fn lifted);
int hos_anim_814f7080(Ctx *c, A64Fn lifted);
int hos_anim_814f5430(Ctx *c, A64Fn lifted);
int hos_anim_81500200(Ctx *c);
void hos_anim_81500200_exit(Ctx *c);
uint8_t *window, *high, *tabs, *coef;
uint8_t marks[WINDOW >> 12];
uint8_t a64_gpu_pages[A64_DIRTY_PAGES / 8];
static int lifted_calls, logged_diff, lifted_bad;
void test_written(const void *p, size_t n) {
    const size_t a = (size_t)((const uint8_t *)p - window);
    for (size_t q = a >> 12; q <= (a + n - 1) >> 12; q++) marks[q] = 1;
}
void hos_log(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt), vsnprintf(line, sizeof line, fmt, ap), va_end(ap);
    if (strstr(line, "DIFFERENT from")) logged_diff++;
    printf("  log: %s\n", line);
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
static uint8_t before[WINDOW];
enum { BLEND = 0x100, RES = 0x200, TABLE = 0x1000, RECS = 0x8000 };

static uint64_t table_at(void) { uint64_t t; memcpy(&t, high + 0xdc8, 8); return t; }
/* the lifted routine's stand-in: the kernel's own result (a bad variant flips one byte), counted */
static void lifted_blend(Ctx *c) {
    float w;
    memcpy(&w, &c->vreg[0][0], 4);
    uint8_t *rec = window + c->x[1] + (int64_t)(int32_t)c->x[3] * 0x50;
    lifted_calls++;
    if (anim_blend_euler(window + c->x[2], rec, window + table_at(), w) && lifted_bad) rec[0x24] ^= 1;
}
static void scene(void) {
    memset(window, 0, WINDOW), memset(high, 0, 0x1000);
    const uint64_t t = TABLE;
    memcpy(high + 0xdc8, &t, 8);
    for (int i = 0; i < 256; i++) {
        const double a = 6.283185307179586 * i / 256, a1 = 6.283185307179586 * (i + 1) / 256;
        const float e[4] = {(float)cos(a), (float)sin(a), (float)(cos(a1) - cos(a)), (float)(sin(a1) - sin(a))};
        memcpy(window + TABLE + 16 * i, e, 16);
    }
    const float v[11] = {1.0f, 2.0f, 0.5f, 3.0f, -4.0f, 5.0f, 0.0f, 0.5f, -1.25f, 2.0f, 0.0f};
    const uint32_t flags = 0x0f800000u;
    memcpy(window + RES, &flags, 4), memcpy(window + RES + 4, v, 44);
    for (int b = 0; b < 4; b++)
        for (int k = 0; k < 16; k++) { const float x = 0.25f * k - 1.0f + b; memcpy(window + RECS + 0x50 * b + 4 * k, &x, 4); }
    memset(marks, 0, sizeof marks), memset(a64_gpu_pages, 0xff, sizeof a64_gpu_pages);
}
static Ctx ctx(uint64_t recs, uint64_t res, int32_t bone) {
    Ctx c;
    memset(&c, 0, sizeof c);
    const float w = 0.5f;
    c.x[0] = BLEND, c.x[1] = recs, c.x[2] = res, c.x[3] = (uint32_t)bone | 0xdead000000000000ull;   /* (only w3 counts) */
    memcpy(&c.vreg[0][0], &w, 4);
    c.fpsr = 0x10;
    return c;
}

static void on(void) {
    scene();
    static uint8_t want[0x50];
    memcpy(want, window + RECS + 0x50 * 2, 0x50);
    CHECK(anim_blend_euler(window + RES, want, window + TABLE, 0.5f) == 1);
    Ctx c = ctx(RECS, RES, 2);
    CHECK(hos_anim_814f6c60(&c, lifted_blend) == 1 && lifted_calls == 0 && c.fpsr == 0x10);
    CHECK(!memcmp(window + RECS + 0x50 * 2, want, 0x50));
    CHECK(marks[RECS >> 12] && !marks[(RECS >> 12) - 1] && !marks[(RECS >> 12) + 1]);
    puts("PASS: on: a blend is answered with the kernel's bytes, its page marked, FPSR as it was");
    scene(), a64_gpu_pages[((RECS + 0x50) >> 12) >> 3] &= ~(1u << (((RECS + 0x50) >> 12) & 7));
    c = ctx(RECS, RES, 1);
    CHECK(hos_anim_814f6c60(&c, lifted_blend) == 1 && !marks[(RECS + 0x50) >> 12]);
    puts("PASS: marks use the lifted store's GPU-page filter");
    for (unsigned off = 0x1000 - 72; off < 0x1000; off++) for (unsigned bits = 0; bits < 4; bits++) {
        scene();
        const uint64_t dst = RECS + off;
        memcpy(window + dst, window + RECS, 0x50);
        memset(a64_gpu_pages, 0, sizeof a64_gpu_pages);
        a64_gpu_pages[(RECS >> 12) >> 3] = (uint8_t)(bits << ((RECS >> 12) & 7));
        c = ctx(dst, RES, 0);
        CHECK(hos_anim_814f6c60(&c, lifted_blend) == 1);
        uint8_t expected[WINDOW >> 12] = {0};
        const unsigned offsets[3] = {32, 0, 64}, sizes[3] = {32, 32, 8};
        for (int g = 0; g < 3; g++) if (A64_GPU_PAGE(dst + offsets[g])) {
            expected[(dst + offsets[g]) >> 12] = 1;
            expected[(dst + offsets[g] + sizes[g] - 1) >> 12] = 1;
        }
        CHECK(!memcmp(marks, expected, sizeof marks));
    }
    puts("PASS: a blend crossing a bitmap boundary keeps its three lifted mark groups");
    scene(), memcpy(want, window + RECS, 0x50);
    CHECK(anim_blend_euler(window + RES, want, window + TABLE, 0.5f) == 1);
    c = ctx(RECS + 0x50, RES, -1), c.fpcr = 1u << 24;   /* (a negative bone: SMADDL; FZ is no reason to decline) */
    CHECK(hos_anim_814f6c60(&c, lifted_blend) == 1 && !memcmp(window + RECS, want, 0x50));
    puts("PASS: on: the bone index is signed (x1 + 0x50 * w3), FZ is taken");
    scene();
    {   /* (f_814f7080: a result with a quaternion, byte +2 bits 4-5) */
        const float q[4] = {0.5f, -0.5f, 0.5f, 0.5f};
        memcpy(window + RES + 0x20, q, 16), window[RES + 2] = 0x10;
    }
    memcpy(want, window + RECS + 0x50, 0x50);
    CHECK(anim_blend_7080(window + RES, want, window + TABLE, 0.5f) == 1);
    c = ctx(RECS, RES, 1);
    CHECK(hos_anim_814f7080(&c, lifted_blend) == 1 && !memcmp(window + RECS + 0x50, want, 0x50) && lifted_calls == 0);
    c = ctx(RECS, RES, 1), c.fpsr = 0;
    CHECK(hos_anim_814f7080(&c, lifted_blend) == 0);
    puts("PASS: on: f_814f7080 answers a quaternion blend with its kernel's bytes, and leaves FPSR.IXC clear to the lifted routine");
    struct { const char *why; uint64_t fpcr, fpsr, recs, res; int32_t bone; int mode; } no[] = {
        {"the multiplicative scale mode", 0, 0x10, RECS, RES, 0, 1},
        {"default NaN", 1u << 25, 0x10, RECS, RES, 0, 0},
        {"round toward +inf", 1u << 22, 0x10, RECS, RES, 0, 0},
        {"the host's inhibit bit", 1ull << 32, 0x10, RECS, RES, 0, 0},
        {"FPSR.IXC clear", 0, 0x9f & ~0x10u, RECS, RES, 0, 0},
        {"a record past the window", 0, 0x10, WINDOW - 0x40, RES, 0, 0},
        {"a result past the window", 0, 0x10, RECS, WINDOW - 0x20, 0, 0},
        {"a record over the result", 0, 0x10, RES - 0x20, RES, 0, 0},
        {"a record over the blender's flag byte", 0, 0x10, BLEND - 0x10, RES, 0, 0},
        {"a NaN angle", 0, 0x10, RECS, RES, 0, 2},
        {"a subnormal weight", 0, 0x10, RECS, RES, 0, 3},
    };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        scene();
        if (no[i].mode == 1) window[BLEND + 0xc] = 1;
        if (no[i].mode == 2) { const uint32_t nan = 0x7fc00000u; memcpy(window + RES + 0x24, &nan, 4); }
        memcpy(before, window, WINDOW);
        c = ctx(no[i].recs, no[i].res, no[i].bone), c.fpcr = no[i].fpcr, c.fpsr = no[i].fpsr;
        if (no[i].mode == 3) { const uint32_t sub = 0x00000123u; memcpy(&c.vreg[0][0], &sub, 4); }
        if (hos_anim_814f6c60(&c, lifted_blend) != 0 || memcmp(before, window, WINDOW)) {
            fprintf(stderr, "FAIL: the hook answered (or wrote) for %s\n", no[i].why);
            exit(1);
        }
    }
    CHECK(lifted_calls == 0);
    puts("PASS: on: the multiplicative mode, another float mode, memory past the window, overlaps and declined inputs are left to the lifted routine, untouched");
}

/* ---- f_814f0620 ---- */
enum { ANIM = 0x10000, CRES = 0x10100, CCACHE = 0x10200, CURV = 0x10400, CFR = 0x10800, CKEYS = 0x10c00 };
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
/* a bone of three cubic curves (u8 frames 0, 4, 8, 12; u8 keys), g3d's tables as the game's image has them */
static void curves_scene(void) {
    memset(window + ANIM, 0, 0x2000);
    put64(high + 0xdb0, 0x8489a600ull), put64(high + 0xda8, 0x8489a660ull);
    put64(tabs + 0x600 + 32, 0x814ef380ull), put64(tabs + 0x660 + 32, 0x814efa00ull);
    put64(window + ANIM + 8, CURV), window[ANIM + 0x2e] = 3;
    for (int i = 0; i < 4; i++) window[CFR + i] = (uint8_t)(4 * i);
    const float h[2] = {0.25f, -2.0f}, vso[2] = {0.5f, -4.0f}, se[2] = {0.0f, 12.0f};
    memcpy(window + CKEYS, h, 8);
    for (int i = 0; i < 8; i++) window[CKEYS + 8 + i] = (uint8_t)(3 * i + 5);
    for (int k = 0; k < 3; k++) {
        uint8_t *c = window + CURV + 0x30 * k;
        const uint16_t flags = 0x4000 | 2 | (2 << 2) | (1 << 8) | (1 << 12), nk = 4;
        const uint32_t off = 4 * (uint32_t)k;
        put64(c, CFR), put64(c + 8, CKEYS);
        memcpy(c + 0x10, &flags, 2), memcpy(c + 0x12, &nk, 2), memcpy(c + 0x14, &off, 4);
        memcpy(c + 0x18, se, 8), memcpy(c + 0x24, vso, 8);
    }
    memset(marks, 0, sizeof marks);
}
static void *test_mem(uint64_t a, uint64_t n) { return hos_guest_range(a, n); }
static void lifted_curves(Ctx *c) {   /* (the stand-in: the kernel's own answer, stored as the game would; a bad one flips a bit) */
    static AnimCurvesPlan p;
    float f;
    memcpy(&f, &c->vreg[0][0], 4);
    lifted_calls++;
    if (!anim_bone_curves(test_mem, c->x[0], c->x[1], c->x[2], f, &p)) return;
    for (uint32_t i = 0; i < p.n; i++) {
        if (p.changed[i]) memcpy(window + c->x[2] + 32 * i, p.rec[i], 32);
        memcpy(window + c->x[1] + p.off[i], &p.val[i], 4);
    }
    if (lifted_bad) window[c->x[1] + 4] ^= 1;
}
static Ctx curves_ctx(float frame) {
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = ANIM, c.x[1] = CRES, c.x[2] = CCACHE, c.fpsr = 0x10;
    memcpy(&c.vreg[0][0], &frame, 4);
    return c;
}
static void curves_on(void) {
    static uint8_t want[0x300];
    curves_scene();
    Ctx c = curves_ctx(5.0f);
    lifted_curves(&c), lifted_calls = 0;
    memcpy(want, window + CRES, 0x300);
    curves_scene();
    c = curves_ctx(5.0f);
    CHECK(hos_anim_814f0620(&c, lifted_curves) == 1 && lifted_calls == 0 && c.fpsr == 0x10);
    CHECK(!memcmp(window + CRES, want, 0x300));
    CHECK(marks[CRES >> 12]);
    puts("PASS: on: a bone's curves are answered with the kernel's values and cache records, their page marked");
    curves_scene();
    memcpy(before, window, WINDOW);
    c = curves_ctx(5.0f), c.fpcr = 1u << 25;
    CHECK(hos_anim_814f0620(&c, lifted_curves) == 0 && !memcmp(before, window, WINDOW));
    curves_scene();
    window[CURV + 0x30 + 0x11] &= (uint8_t)~0x40;   /* (the second curve evaluated by f_814ee4a0 itself) */
    memcpy(before, window, WINDOW);
    c = curves_ctx(5.0f);
    CHECK(hos_anim_814f0620(&c, lifted_curves) == 0 && !memcmp(before, window, WINDOW) && lifted_calls == 0);
    puts("PASS: on: the curves' float mode and a curve the kernel does not take are left to the lifted routine, untouched");
}

/* ---- f_814f5430 ---- */
enum { RROUT = 0x12000, RRES = 0x12100, SINC = 0x12200, COSC = 0x12220 };
static void lifted_rot(Ctx *c) {   /* (the stand-in: the kernel's answer and the game's return value) */
    lifted_calls++;
    if (anim_rot_rows(window + c->x[1], window + c->x[0], window + SINC, window + COSC)) c->x[0] = 1;
    if (lifted_bad) window[RROUT + 4] ^= 1;
}
static void rot_scene(void) {
    memset(window + RROUT, 0, 0x300);
    const uint64_t sp = SINC, cp = COSC;
    memcpy(coef + 0xbe8, &sp, 8), memcpy(coef + 0xbf0, &cp, 8);
    const float sc[5] = {2.4728431e-08f, 2.7582978e-06f, 0.00019842289f, 0.0083333459f, 0.16666667f};
    const float cc[5] = {2.6211953e-07f, 2.4770297e-05f, 0.0013888587f, 0.041666657f, 0.5f};
    const float ang[3] = {0.5f, -1.25f, 2.0f};
    memcpy(window + SINC, sc, 20), memcpy(window + COSC, cc, 20), memcpy(window + RRES + 0x20, ang, 12);
    memset(marks, 0, sizeof marks);
}
static void rot_on(void) {
    rot_scene();
    uint8_t want[48];
    CHECK(anim_rot_rows(window + RRES, want, window + SINC, window + COSC) == 1);
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = RROUT, c.x[1] = RRES, c.fpsr = 0x10;
    CHECK(hos_anim_814f5430(&c, lifted_rot) == 1 && c.x[0] == 1 && !memcmp(window + RROUT, want, 48) && marks[RROUT >> 12]);
    rot_scene();
    memcpy(before, window, WINDOW);
    c.x[0] = RROUT, c.fpcr = 1u << 25;
    CHECK(hos_anim_814f5430(&c, lifted_rot) == 0 && !memcmp(before, window, WINDOW) && c.x[0] == RROUT);
    puts("PASS: on: f_814f5430 answers a bone's rotation rows with the kernel's bytes and returns 1; another float mode runs lifted");
}

/* ---- f_81500200's loops ---- */
enum { POBJ = 0x14000, PRES = 0x14100, PIDX = 0x14200, PIBM = 0x14400, PWORLD = 0x15000, PPAL = 0x18000 };
static void palette_scene(void) {
    memset(window + POBJ, 0, 0x8000);
    const uint64_t res = PRES, world = PWORLD, idx = PIDX, ibm = PIBM;
    memcpy(window + POBJ, &res, 8), memcpy(window + POBJ + 0x20, &world, 8);
    memcpy(window + PRES + 0x18, &idx, 8), memcpy(window + PRES + 0x20, &ibm, 8);
    const uint16_t n[2] = {3, 2};
    memcpy(window + PRES + 0x3a, n, 4);
    for (int i = 0; i < 4 * 16; i++) { const float v = 0.25f * (float)(i % 7) - 0.5f; memcpy(window + PWORLD + 4 * i, &v, 4); }
    for (int i = 0; i < 3 * 12; i++) { const float v = 0.5f * (float)(i % 5) - 1.0f; memcpy(window + PIBM + 4 * i, &v, 4); }
    const int16_t ix[5] = {0, 2, 1, 3, 0};
    memcpy(window + PIDX, ix, 10);
    memset(marks, 0, sizeof marks);
}
static Ctx palette_ctx(void) {
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = PPAL, c.x[19] = POBJ, c.x[20] = 0xffffffffu, c.fpsr = 0x10;   /* (w20 = -1: x10 = sxtw) */
    return c;
}
static void palette_on(void) {
    palette_scene();
    static uint8_t scratch[1024 * 48];
    uint32_t bytes = 0;
    CHECK(anim_skin_palette(test_mem, POBJ, PPAL, scratch, sizeof scratch, &bytes) == 1 && bytes == 5 * 48);
    Ctx c = palette_ctx();
    CHECK(hos_anim_81500200(&c) == 1 && c.x[10] == ~0ull && !memcmp(window + PPAL, scratch, bytes) && marks[PPAL >> 12]);
    /* Three smooth / two rigid matrices: the lift batches the first two smooth matrices,
       then one smooth, then its differently grouped rigid pair. Vary every page offset
       and both bitmap bits, so a group starting on a watched page must mark its tail too. */
    static const unsigned groups[][2] = {{0,96}, {96,48}, {160,16}, {176,16}, {144,16},
                                         {192,4}, {196,4}, {200,4}, {204,4}, {208,16}, {224,16}};
    for (unsigned off = 0; off < 4096; off++) for (unsigned bits = 0; bits < 4; bits++) {
        memset(marks, 0, sizeof marks), memset(a64_gpu_pages, 0, sizeof a64_gpu_pages);
        a64_gpu_pages[(PPAL >> 12) >> 3] = (uint8_t)(bits << ((PPAL >> 12) & 7));
        c = palette_ctx(), c.x[0] += off;
        CHECK(hos_anim_81500200(&c) == 1 && !memcmp(window + c.x[0], scratch, bytes));
        uint8_t want[WINDOW >> 12] = {0};
        for (unsigned i = 0; i < sizeof groups / sizeof groups[0]; i++) {
            const uint64_t a = c.x[0] + groups[i][0], last = a + groups[i][1] - 1;
            if (A64_GPU_PAGE(a)) want[a >> 12] = want[last >> 12] = 1;
        }
        CHECK(!memcmp(marks, want, sizeof marks));
    }
    memset(a64_gpu_pages, 0xff, sizeof a64_gpu_pages);
    puts("PASS: palette first/last pages match lifted groups at every alignment and mixed bitmap");
    /* Exercise the remaining smooth and rigid tails on both sides of a page boundary. */
    for (unsigned smooth = 0; smooth <= 3; smooth++) for (unsigned rigid = 0; rigid <= 2; rigid++) {
        palette_scene();
        const uint16_t counts[2] = {(uint16_t)smooth, (uint16_t)rigid};
        memcpy(window + PRES + 0x3a, counts, sizeof counts);
        for (unsigned off = 4096 - 240; off < 4096; off++) for (unsigned bits = 0; bits < 4; bits++) {
            memset(marks, 0, sizeof marks), memset(a64_gpu_pages, 0, sizeof a64_gpu_pages);
            a64_gpu_pages[(PPAL >> 12) >> 3] = (uint8_t)(bits << ((PPAL >> 12) & 7));
            c = palette_ctx(), c.x[0] += off;
            CHECK(hos_anim_81500200(&c) == 1);
            uint8_t want[WINDOW >> 12] = {0};
            uint64_t a = c.x[0];
#define EXPECT_MARK(addr, size) do { uint64_t q = (addr), end = q + (size) - 1; \
    if (A64_GPU_PAGE(q)) want[q >> 12] = want[end >> 12] = 1; } while (0)
            unsigned s = smooth, r = rigid;
            for (; s >= 2; s -= 2, a += 96) EXPECT_MARK(a, 96);
            if (s) { EXPECT_MARK(a, 48); a += 48; }
            if (r & 1) { EXPECT_MARK(a, 48); a += 48; r--; }
            for (; r; r -= 2, a += 96) {
                EXPECT_MARK(a + 16, 16); EXPECT_MARK(a + 32, 16); EXPECT_MARK(a, 16);
                for (unsigned j = 48; j < 64; j += 4) EXPECT_MARK(a + j, 4);
                EXPECT_MARK(a + 64, 16); EXPECT_MARK(a + 80, 16);
            }
#undef EXPECT_MARK
            CHECK(!memcmp(marks, want, sizeof marks));
        }
    }
    puts("PASS: palette marking for smooth and rigid tails across watched boundaries");
    memset(a64_gpu_pages, 0xff, sizeof a64_gpu_pages);
    palette_scene();
    memcpy(before, window, WINDOW);
    c = palette_ctx(), c.fpsr = 0;
    CHECK(hos_anim_81500200(&c) == 0 && !memcmp(before, window, WINDOW));
    c = palette_ctx(), c.x[0] = PWORLD + 16;   /* (the palette over the world matrices) */
    CHECK(hos_anim_81500200(&c) == 0 && !memcmp(before, window, WINDOW));
    c = palette_ctx(), c.x[0] = WINDOW - 100;
    CHECK(hos_anim_81500200(&c) == 0 && !memcmp(before, window, WINDOW));
    puts("PASS: on: f_81500200's loops are answered with the kernel's palette, x10 = sxtw(w20), the page marked; the float "
         "mode and an overlap run lifted");
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "off";
    window = calloc(1, WINDOW), high = calloc(1, 0x1000), tabs = calloc(1, 0x1000), coef = calloc(1, 0x1000);
    CHECK(window != NULL && high != NULL && tabs != NULL && coef != NULL);
    if (!strcmp(mode, "off")) {
        scene();
        memcpy(before, window, WINDOW);
        Ctx c = ctx(RECS, RES, 1);
        CHECK(hos_anim_814f6c60(&c, lifted_blend) == 0 && !memcmp(before, window, WINDOW) && lifted_calls == 0);
        curves_scene();
        memcpy(before, window, WINDOW);
        c = curves_ctx(5.0f);
        CHECK(hos_anim_814f0620(&c, lifted_curves) == 0 && !memcmp(before, window, WINDOW) && lifted_calls == 0);
        puts("PASS: off: the hooks leave every call to the lifted routines");
        return 0;
    }
    if (!strcmp(mode, "on")) {
        on();
        curves_on();
        rot_on();
        palette_on();
        return 0;
    }
    /* check */
    scene();
    Ctx c = ctx(RECS, RES, 1);
    CHECK(hos_anim_814f6c60(&c, lifted_blend) == 1 && lifted_calls == 1 && logged_diff == 0);
    lifted_bad = 1;
    scene(), c = ctx(RECS, RES, 1);
    CHECK(hos_anim_814f6c60(&c, lifted_blend) == 1 && lifted_calls == 2 && logged_diff == 1);
    static uint8_t want[0x50];
    scene(), memcpy(want, window + RECS + 0x50, 0x50);
    CHECK(anim_blend_euler(window + RES, want, window + TABLE, 0.5f) == 1);
    want[0x24] ^= 1;
    lifted_bad = 1, c = ctx(RECS, RES, 1);
    CHECK(hos_anim_814f6c60(&c, lifted_blend) == 1 && !memcmp(window + RECS + 0x50, want, 0x50));   /* (the lifted result kept) */
    lifted_bad = 0, curves_scene(), c = curves_ctx(5.0f);
    const int calls = lifted_calls, diffs = logged_diff;
    CHECK(hos_anim_814f0620(&c, lifted_curves) == 1 && lifted_calls == calls + 1 && logged_diff == diffs);
    lifted_bad = 1, curves_scene(), c = curves_ctx(5.0f);
    CHECK(hos_anim_814f0620(&c, lifted_curves) == 1 && lifted_calls == calls + 2 && logged_diff == diffs + 1);
    {   /* (the palette in check mode: the entry hook lets the loops run, the label after them compares) */
        static uint8_t scratch[1024 * 48];
        uint32_t bytes = 0;
        palette_scene();
        Ctx pc = palette_ctx();
        const int diffs = logged_diff;
        CHECK(hos_anim_81500200(&pc) == 0);
        CHECK(anim_skin_palette(test_mem, POBJ, PPAL, scratch, sizeof scratch, &bytes) == 1);
        memcpy(window + PPAL, scratch, bytes);   /* (the lifted loops' work, as they would leave it) */
        hos_anim_81500200_exit(&pc);
        CHECK(logged_diff == diffs);
        palette_scene(), pc = palette_ctx();
        CHECK(hos_anim_81500200(&pc) == 0);
        memcpy(window + PPAL, scratch, bytes), window[PPAL + 5] ^= 1;
        hos_anim_81500200_exit(&pc);
        CHECK(logged_diff == diffs + 1);
    }
    puts("PASS: check: the lifted routines run and are kept, a difference from the host kernels is logged");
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
    p.add_argument("--cc")
    a = p.parse_args()

    out, counts, _ = oot_patches.patch_file(LIFTED, "code_hot.c", True)
    assert oot_patches.ANIM_FUNCS == ("814f6c60", "814f7080", "814f0620", "814f5430")
    for f in oot_patches.ANIM_FUNCS:
        assert counts["anim hook " + f] == 1, f
        head, call = oot_patches.ANIM_HEAD % f, oot_patches.ANIM_CALL % (f, f)
        assert out.count(call) == 1 and out.count(oot_patches.ANIM_DECLS[f]) == 1, f
        assert out.index(call) == out.index(head) + len(head), "the hook is not f_%s's first statement" % f
    assert "hos_anim_" not in out[out.index("void f_814f6c00(Ctx *__restrict A64_NOESC c) {"):out.index("void f_814f6c60(Ctx *__restrict A64_NOESC c) {")], "another function was hooked"
    assert "hos_anim_" not in out[out.index("void f_814f6ea0(Ctx *__restrict A64_NOESC c) {"):out.index("void f_814f7080(Ctx *__restrict A64_NOESC c) {")], "another function was hooked"
    assert counts["anim hook 81500200"] == 1
    body = out[out.index("void f_81500200(Ctx *__restrict A64_NOESC c) {"):out.index("void f_814f0620(Ctx *__restrict A64_NOESC c) {")]
    assert body.index("if (hos_anim_81500200(c)) goto L_81500530;") > body.index("f_800a8df0(c);") and \
        body.index("hos_anim_81500200_exit(c);") > body.index("L_81500530:;"), "the palette's hooks are not in their places"
    again, counts2, _ = oot_patches.patch_file(out, "code_hot.c", True)
    assert again == out and all(counts2["anim hook " + f] == 1 for f in oot_patches.ANIM_FUNCS + tuple(oot_patches.ANIM_PLACES)), \
        "a second run changed the text"
    plain, counts3, _ = oot_patches.patch_file(LIFTED, "code_hot.c", False)
    assert plain == LIFTED and not counts3["anim hook 814f6c60"], "the hooks are made on builds other than the supported one"
    print("PASS: nx2/oot_patches.py: the hooks first in f_814f6c60, f_814f7080, f_814f0620 and f_814f5430, once each, the "
          "supported build only")

    cc = compiler(a.cc)
    if not cc:
        return
    with tempfile.TemporaryDirectory(prefix="oot-anim-") as tmp:
        tmp = Path(tmp)
        (tmp / "hos.h").write_text(HOS_H.replace("@GATE@", gate()), encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        # (beside the stand-in hos.h: an include in quotes looks in the including file's folder first)
        for f in ("oot_anim.c", "anim_kernels.c", "anim_kernels.h"):
            (tmp / f).write_text((ROOT / "host" / f).read_text(encoding="utf-8"), encoding="utf-8")
        exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
        # (x86-64-v3 where the compiler takes it: the kernel needs SSE4.1 and a fused multiply-add, as the game's build has)
        v3 = ["-march=x86-64-v3"] if subprocess.run(cc + ["-march=x86-64-v3", "-x", "c", "-c", "-o", os.devnull, "-"],
                                                    input="int x;\n", capture_output=True, text=True).returncode == 0 else []
        if not v3:
            print("SKIP: the compiler has no -march=x86-64-v3 (an x86 build is what this checks)")
            return
        if not cpu_features(cc, tmp, "v3"):
            print("SKIP: CPU does not support x86-64-v3")
            return
        subprocess.run(cc + ["-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-include", ENV_ON_H, "-I", str(tmp)] + v3 +
                       [str(tmp / "fixture.c"), str(tmp / "oot_anim.c"), str(tmp / "anim_kernels.c"), "-lm", "-o", str(exe)],
                       check=True)
        env = {k: v for k, v in os.environ.items() if k != "HOS_NATIVE_ANIM"}
        for mode, value in (("on", None), ("off", "0"), ("off", "off"), ("on", "1"), ("check", "check")):
            run_env = dict(env) if value is None else dict(env, HOS_NATIVE_ANIM=value)
            r = subprocess.run([str(exe), mode], env=run_env, capture_output=True, text=True)
            print("\n".join(line for line in r.stdout.splitlines() if line.startswith("PASS")))
            if r.returncode:
                raise SystemExit("FAIL (%s):\n%s%s" % (value, r.stdout, r.stderr))


if __name__ == "__main__":
    main()
