"""HOS_NATIVE_VISIBILITY: the native box-against-view test and occlusion grid (host/visibility_kernels.c,
host/visibility_occlusion.c, host/oot_visibility.c, nx2/oot_patches.py patch_visibility), compiled as they are over a small
stand-in guest memory (no game data):

- nx2/oot_patches.py puts one gate first in f_80029240 and one in f_808226e0 (once, again on a patched text changes
  nothing), with their declarations, on the supported build only;
- the kernel, both versions (SSE2 and plain C), against a model of the game's instructions written here (FCMGT / ADDV,
  CMP, FCMGE / BSL / FMUL, EXT + FADD .2s, FADDP, FADD, FCMP, CSET, the loop's SUBS / CSET HS; every register they
  leave), on random view frusta with model boxes inside, outside and across them, boxes exactly on a plane (zeros of
  both signs), the volume's box touching or apart, every plane count: both answer and equal the model; the two
  versions agree on every input; both decline, leaving the registers, on a NaN, an infinity or a subnormal a plane
  multiplies, a NaN or subnormal compared, a value past 2^62 or below 2^-62, a sum that cancels below 2^-126, a plane
  past the bytes they were given;
- the hook: 0 or off, it answers nothing and its gate reads 0 after the first call; on (unset or 1), it answers with the kernel's
  registers (x0, x8, x9, x10, v0..v3, NZCV), FPSR as it was, nothing else touched; it leaves to the lifted routine,
  writing nothing, an FPCR with a bit but FZ (the host's inhibit bit too), FPSR.IXC clear, a volume or box past the
  window, planes past the window, a volume across a 4 GB line, a NaN plane; check: the lifted routine runs and its
  registers stay, a difference is logged; another game build: off.
- the occlusion grid's build (host/visibility_occlusion.c, f_808226e0's gate): off, it answers nothing; on, the path that
  is off writes the source's value into both depth bounds; an empty scene (no occluder columns) gives the game's result
  worked out by hand: every cell partial (flag 2, the far value), the counts 0 / 1 / 0 / 0, both depth bounds the far
  value, every tile of both levels (far, far), the top level byte, v8..v15's upper halves cleared, the pages marked; a
  NaN height, the cycle counter's and the set-up's flags, a grid over the object, another float mode are left to the
  lifted routine with memory as it was (every byte); check: the lifted routine's result stays, a difference is logged.
Bit-for-bit equality with the game's own routine (Unicorn on the game's image: every register, NZCV, FPSR, memory)
needs the game: checked locally, not here (longshot-dev notes of the visibility session).

    python -I -B tests/test_native_visibility.py [--cxx clang++]
"""
import argparse
import os
import re
import shlex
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
          "void f_80029240(Ctx *__restrict A64_NOESC c) {\n"
          "    c->x[8]=recomp_load32(c,c->x[0] + 228);\n"
          "}\n"
          "void f_800292f0(Ctx *__restrict A64_NOESC c) {\n"
          "}\n"
          "void f_808226e0(Ctx *__restrict A64_NOESC c) {\n"
          "}\n")

HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
typedef struct { uint64_t x[32]; uint64_t pc; uint8_t n, z, c, v; int halted; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; } Ctx;
typedef void (*A64Fn)(Ctx *);
#define WINDOW 0x40000ull   /* (64 pages of guest memory) */
extern uint8_t *window;
extern int alias_4g;   /* (the 4 GB line's test: every address answered by its low 16 bits, so only the hook's own rule declines) */
extern uint8_t image_k[0x1000], image_l[0x1000];   /* (the two image pages the grid's build reads its constants from) */
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a >= 0x83e60000ull && a < 0x83e61000ull) return n <= 0x83e61000ull - a ? image_k + (a - 0x83e60000ull) : (void *)0;
    if (a >= 0x85c7e000ull && a < 0x85c7f000ull) return n <= 0x85c7f000ull - a ? image_l + (a - 0x85c7e000ull) : (void *)0;
    if (alias_4g) return n <= WINDOW - (a & 0xffffull) ? window + (a & 0xffffull) : (void *)0;
    return a < WINDOW && n <= WINDOW - a ? window + a : (void *)0;
}
extern char hos_main_build_id[];
void hos_log(const char *fmt, ...);
void test_written(const void *p, size_t n);
#define HOS_WRITTEN(p, n) test_written((p), (n))
#define A64_MEM window
extern int unwatched_page;
#define A64_GPU_PAGE(a) (((uint64_t)(a) >> 12) != (uint64_t)unwatched_page)
#define A64_MARK(a, n) do { if ((uint64_t)(a) >> 12 != (uint64_t)unwatched_page) test_written(window + (uint64_t)(a), (size_t)(n)); } while (0)
@GATE@
'''

FIXTURE = r'''
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hos.h"
#include "visibility_kernels.h"
int hos_vis_80029240(Ctx *c, A64Fn lifted);
extern int hos_vis_on_80029240;
uint8_t *window;
int unwatched_page = -1;
int alias_4g;
uint8_t image_k[0x1000], image_l[0x1000];
void test_written(const void *p, size_t n) { (void)p, (void)n; }
char hos_main_build_id[64] = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";
static int logged_diff, lifted_calls, lifted_bad;
void hos_log(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt), vsnprintf(line, sizeof line, fmt, ap), va_end(ap);
    if (strstr(line, "DIFFERENT from")) logged_diff++;
    printf("  log: %s\n", line);
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

/* ---- the model: the game's instructions one by one, plain IEEE single precision (no class: for ordinary values the
   host's float is Arm's) ---- */
static float ldf(const uint8_t *p) { float f; memcpy(&f, p, 4); return f; }
static uint32_t ldu(const uint8_t *p) { uint32_t u; memcpy(&u, p, 4); return u; }
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void model(const uint8_t *obj, const uint8_t *box, VisBoxRegs *r) {
    const uint64_t x0 = r->x0;
    if (ldu(obj + 0xe4)) {   /* LDR w8, [x0, #0xe4]; CBZ */
        for (int step = 0; step < 2; step++) {
            const uint8_t *a = step ? box : obj, *b = step ? obj + 16 : box + 16;
            uint32_t s = 0;
            for (int k = 0; k < 4; k++) s += ldf(a + 4 * k) > ldf(b + 4 * k) ? 0xffffffffu : 0;   /* FCMGT, ADDV */
            r->q[0][0] = s, r->q[0][1] = 0;
            memcpy(r->q[1], b, 16);
            r->x8 = s;
            if (s) { r->x0 = 0; return; }
        }
    }
    const uint32_t n = ldu(obj + 0xe0);
    r->x8 = n;
    const uint32_t res = n - 1;   /* CMP w8, #1 */
    r->nzcv = (res >> 31) << 3 | (uint32_t)(res == 0) << 2 | (uint32_t)(n >= 1) << 1 | ((n ^ 1) & (n ^ res)) >> 31;
    if ((int32_t)n < 1) { r->x0 = 1; return; }
    memcpy(r->q[0], box, 16), memcpy(r->q[1], box + 16, 16);
    r->x8 = (uint64_t)n - 1, r->x9 = x0 + 0x30;
    for (;;) {
        const uint8_t *pl = obj + (r->x9 - x0) - 0x10;
        float v2[4], v3[4];
        for (int k = 0; k < 4; k++) v2[k] = ldf(pl + 4 * k);
        const uint64_t carry = r->x8 >= 1;
        r->x8 -= 1;
        r->x10 = carry;
        for (int k = 0; k < 4; k++) v3[k] = v2[k] >= 0.0f ? ldf(box + 4 * k) : ldf(box + 16 + 4 * k);   /* FCMGE, BSL */
        for (int k = 0; k < 4; k++) v2[k] = v2[k] * v3[k];                                              /* FMUL */
        const float e0 = v2[2], e1 = v2[3];                                                                /* EXT #8 */
        const float a0 = e0 + v2[0], a1 = e1 + v2[1];                                                      /* FADD .2s */
        const float d = ldf(obj + (r->x9 - x0));                                                           /* LDR s3, post */
        r->x9 += 32;
        const float p = a0 + a1;                                                                           /* FADDP */
        const float t = p + d;                                                                             /* FADD */
        r->q[2][0] = fb(t), r->q[2][1] = 0, r->q[3][0] = fb(d), r->q[3][1] = 0;
        r->nzcv = t < 0 ? 8 : t == 0 ? 6 : 2;                                                              /* FCMP #0.0 */
        r->x0 = t <= 0;                                                                                    /* CSET le */
        if (t > 0 || !carry) return;
    }
}

/* ---- inputs ---- */
static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(void) { rs ^= rs << 13, rs ^= rs >> 7, rs ^= rs << 17; return (uint32_t)rs; }
static float fr(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() >> 8) / 16777216.0f; }
static void putf(uint8_t *p, float f) { memcpy(p, &f, 4); }
enum { VOL = 0x1000, BOX = 0x2000, VOL_N = 0x200 };
/* a camera's six planes (normals out of the view: inside means dot + d <= 0) and its reach as the volume's box */
static void frustum(uint8_t *vol, int use_box) {
    memset(vol, 0, VOL_N);
    const float cx = fr(-2000, 2000), cy = fr(-500, 500), cz = fr(-2000, 2000), tx = fr(0.5f, 1.5f), ty = fr(0.3f, 0.8f);
    const float far = fr(500, 20000);
    const float nr[6][3] = {{0, 0, -1}, {0, 0, 1}, {1, 0, -tx}, {-1, 0, -tx}, {0, 1, -ty}, {0, -1, -ty}};
    const float pt[6][3] = {{cx, cy, cz + 1}, {cx, cy, cz + far}, {cx, cy, cz}, {cx, cy, cz}, {cx, cy, cz}, {cx, cy, cz}};
    for (int i = 0; i < 6; i++) {
        const float l = sqrtf(nr[i][0] * nr[i][0] + nr[i][1] * nr[i][1] + nr[i][2] * nr[i][2]);
        const float a = nr[i][0] / l, b = nr[i][1] / l, c = nr[i][2] / l;
        putf(vol + 0x20 + 32 * i, a), putf(vol + 0x24 + 32 * i, b), putf(vol + 0x28 + 32 * i, c);
        putf(vol + 0x2c + 32 * i, rnd() % 8 ? 0.0f : fr(-1, 1));
        putf(vol + 0x30 + 32 * i, -(a * pt[i][0] + b * pt[i][1] + c * pt[i][2]));
    }
    putf(vol, cx - far * tx), putf(vol + 4, cy - far * ty), putf(vol + 8, cz);
    putf(vol + 16, cx + far * tx), putf(vol + 20, cy + far * ty), putf(vol + 24, cz + far);
    const int32_t six = 6;
    const uint32_t ub = (uint32_t)use_box;
    memcpy(vol + 0xe0, &six, 4), memcpy(vol + 0xe4, &ub, 4);
    float bx = cx + fr(-1.5f, 1.5f) * far * tx, by = cy + fr(-1.5f, 1.5f) * far * ty, bz = cz + fr(-0.2f, 1.2f) * far, h = fr(0.5f, 300);
    uint8_t *box = window + BOX;
    putf(box, bx - h), putf(box + 4, by - h), putf(box + 8, bz - h), putf(box + 12, rnd() % 8 ? 0.0f : fr(-1, 1));
    putf(box + 16, bx + h), putf(box + 20, by + h), putf(box + 24, bz + h), putf(box + 28, rnd() % 8 ? 0.0f : fr(-1, 1));
}
/* a box exactly on plane k: integer corners and normals, so the corner's dot product is exact and the distance makes it 0 */
static void on_plane(uint8_t *vol) {
    frustum(vol, 0);
    uint8_t *box = window + BOX;
    const float pick[] = {0.0f, -0.0f, 1.0f, -1.0f, 2.0f, -2.0f, 0.5f, -0.5f};
    float nrm[3], mn[3], mx[3], dot = 0;
    for (int k = 0; k < 3; k++) {
        nrm[k] = pick[rnd() % 8];
        mn[k] = (float)((int)(rnd() % 128) - 64), mx[k] = mn[k] + (float)(rnd() % 64);
        dot += nrm[k] * (signbit(nrm[k]) ? mx[k] : mn[k]);
    }
    const int k = (int)(rnd() % 6);
    for (int j = 0; j < 6; j++) putf(vol + 0x30 + 32 * j, -1e6f);
    putf(vol + 0x20 + 32 * k, nrm[0]), putf(vol + 0x24 + 32 * k, nrm[1]), putf(vol + 0x28 + 32 * k, nrm[2]), putf(vol + 0x2c + 32 * k, 0);
    putf(vol + 0x30 + 32 * k, rnd() & 1 ? -dot : -dot + 0.5f);
    for (int j = 0; j < 3; j++) putf(box + 4 * j, mn[j]), putf(box + 16 + 4 * j, mx[j]);
    putf(box + 12, rnd() & 1 ? 0.0f : -0.0f), putf(box + 28, rnd() & 1 ? 0.0f : -0.0f);
}
static VisBoxRegs regs0(void) {
    VisBoxRegs r;
    r.x0 = VOL, r.x8 = 0x1111, r.x9 = 0x2222, r.x10 = 0x3333, r.nzcv = rnd() & 15;
    for (int i = 0; i < 4; i++) r.q[i][0] = ((uint64_t)rnd() << 32) | rnd(), r.q[i][1] = ((uint64_t)rnd() << 32) | rnd();
    return r;
}

static void kernels(void) {
    long taken = 0, visible = 0, onp = 0;
    for (int it = 0; it < 60000; it++) {
        uint8_t *vol = window + VOL;
        const int kind = it % 4;
        if (kind == 3) on_plane(vol), onp++;
        else frustum(vol, kind == 1);
        if (kind == 2) { const int32_t n = (int32_t)(rnd() % 9) - 1; memcpy(vol + 0xe0, &n, 4); }
        VisBoxRegs want = regs0(), a = want, b = want;
        model(vol, window + BOX, &want);
        const int ta = vis_box_80029240(vol, VOL_N, window + BOX, &a), tb = vis_box_80029240_scalar(vol, VOL_N, window + BOX, &b);
        CHECK(ta == tb && !memcmp(&a, &b, sizeof a));
        if (!ta) continue;   /* (a frustum's own sums can cancel below 2^-126 now and then: declined, checked below) */
        CHECK(!memcmp(&a, &want, sizeof a));
        taken++, visible += (long)a.x0;
    }
    printf("  %ld of 60000 taken (%ld visible, %ld on a plane)\n", taken, visible, onp);
    CHECK(taken > 59000 && visible > 5000 && visible < taken - 5000);
    puts("PASS: kernels: both versions equal the model of the game's instructions on frusta, on-plane boxes, the volume's box, every count");
    /* declines: each changes one value the routine reads */
    /* (plane 0, the near plane, is always tested: its lanes, its distance, and the corner lanes it multiplies; with the
       volume's box in use, the model box's max is compared first) */
    struct { const char *why; uint32_t off; int in_box, use_box; uint32_t bits; } no[] = {
        {"a NaN plane lane", 0x24, 0, 0, 0x7fc00000u}, {"an infinite plane lane", 0x28, 0, 0, 0x7f800000u},
        {"a subnormal plane lane", 0x20, 0, 0, 0x00000001u}, {"a plane lane at 2^62", 0x20, 0, 0, 0x5e800000u},
        {"a plane lane below 2^-62", 0x24, 0, 0, 0x207fffffu}, {"a NaN distance", 0x30, 0, 0, 0xffc00000u},
        {"a huge corner", 0x0, 1, 0, 0x7f7fffffu}, {"a NaN corner compared", 0x14, 1, 1, 0x7fc00001u},
        {"a subnormal corner compared", 0x18, 1, 1, 0x80000010u},
    };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        frustum(window + VOL, no[i].use_box);
        uint8_t *at = window + (no[i].in_box ? BOX : VOL) + no[i].off;
        if (no[i].in_box) {   /* (the corner lane the first plane multiplies, both corners) */
            memcpy(at, &no[i].bits, 4), memcpy(at + 16 * (no[i].off < 16), &no[i].bits, 4);
        } else {
            memcpy(at, &no[i].bits, 4);
        }
        VisBoxRegs a = regs0(), b = a, keep = a;
        if (vis_box_80029240(window + VOL, VOL_N, window + BOX, &a) || vis_box_80029240_scalar(window + VOL, VOL_N, window + BOX, &b) ||
            memcmp(&a, &keep, sizeof a) || memcmp(&b, &keep, sizeof b)) {
            fprintf(stderr, "FAIL: a kernel answered (or wrote) for %s\n", no[i].why);
            exit(1);
        }
    }
    /* the volume's box: a NaN or subnormal compared; a sum cancelling below 2^-126; planes past the bytes given */
    frustum(window + VOL, 1);
    const uint32_t nan = 0x7fc00000u, sub = 0x00400000u;
    memcpy(window + VOL + 4, &nan, 4);
    VisBoxRegs a = regs0();
    CHECK(!vis_box_80029240(window + VOL, VOL_N, window + BOX, &a) && !vis_box_80029240_scalar(window + VOL, VOL_N, window + BOX, &a));
    frustum(window + VOL, 1);
    memcpy(window + BOX + 24, &sub, 4);
    CHECK(!vis_box_80029240(window + VOL, VOL_N, window + BOX, &a) && !vis_box_80029240_scalar(window + VOL, VOL_N, window + BOX, &a));
    frustum(window + VOL, 0);
    const float p = ldexpf(1.0f, -62), m1 = ldexpf(1.0f, -62), m0 = ldexpf(1.0f + ldexpf(1.0f, -20), -62);
    putf(window + VOL + 0x20, p), putf(window + VOL + 0x24, -p), putf(window + VOL + 0x28, 0), putf(window + VOL + 0x2c, 0);
    putf(window + VOL + 0x30, 0);
    putf(window + BOX, m0), putf(window + BOX + 4, 0), putf(window + BOX + 8, 0), putf(window + BOX + 12, 0);
    putf(window + BOX + 16, 1), putf(window + BOX + 20, m1), putf(window + BOX + 24, 1), putf(window + BOX + 28, 0);
    CHECK(!vis_box_80029240(window + VOL, VOL_N, window + BOX, &a) && !vis_box_80029240_scalar(window + VOL, VOL_N, window + BOX, &a));
    putf(window + BOX, m1);   /* (now the products cancel exactly: zero, answered; one plane, so it is the last FCMP) */
    const int32_t one = 1;
    memcpy(window + VOL + 0xe0, &one, 4);
    VisBoxRegs w = regs0(), k1 = w, k2 = w;
    model(window + VOL, window + BOX, &w);
    CHECK(vis_box_80029240(window + VOL, VOL_N, window + BOX, &k1) && vis_box_80029240_scalar(window + VOL, VOL_N, window + BOX, &k2));
    CHECK(!memcmp(&k1, &w, sizeof w) && !memcmp(&k2, &w, sizeof w) && w.q[2][0] == 0 && w.nzcv == 6);
    frustum(window + VOL, 0);
    const int32_t seven = 7;
    memcpy(window + VOL + 0xe0, &seven, 4);
    for (int j = 0; j < 6; j++) putf(window + VOL + 0x30 + 32 * j, -1e6f);   /* (inside all six: the seventh is read) */
    CHECK(!vis_box_80029240(window + VOL, 0xe8, window + BOX, &a) && !vis_box_80029240_scalar(window + VOL, 0xe8, window + BOX, &a));
    puts("PASS: kernels: NaN, infinite, subnormal and out-of-range values, a sum below 2^-126 and planes past the bytes given are declined, nothing written");
}

/* ---- the hook ---- */
static void lifted(Ctx *c) {
    VisBoxRegs r;
    r.x0 = c->x[0], r.x8 = c->x[8], r.x9 = c->x[9], r.x10 = c->x[10], r.nzcv = 0;
    memcpy(r.q, c->vreg, sizeof r.q);
    model(window + (c->x[0] & 0xffffull), window + c->x[1], &r);
    c->x[0] = r.x0 ^ (uint64_t)lifted_bad, c->x[8] = r.x8, c->x[9] = r.x9, c->x[10] = r.x10;
    memcpy(c->vreg, r.q, sizeof r.q);
    lifted_calls++;
}
static Ctx ctx(uint64_t vol, uint64_t box) {
    Ctx c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < 32; i++) c.x[i] = 0x1000 + i, c.vreg[i][0] = 0x55 + i, c.vreg[i][1] = 0x77 + i;
    c.x[0] = vol, c.x[1] = box, c.fpsr = 0x10, c.n = 1, c.v = 1;
    return c;
}
static void hook_on(void) {
    frustum(window + VOL, 1);
    Ctx c = ctx(VOL, BOX), before = c;
    CHECK(hos_vis_80029240(&c, lifted) == 1 && lifted_calls == 0 && c.fpsr == 0x10);
    VisBoxRegs w;
    w.x0 = VOL, w.x8 = before.x[8], w.x9 = before.x[9], w.x10 = before.x[10], w.nzcv = 0x9;
    memcpy(w.q, before.vreg, sizeof w.q);
    model(window + VOL, window + BOX, &w);
    CHECK(c.x[0] == w.x0 && c.x[8] == w.x8 && c.x[9] == w.x9 && c.x[10] == w.x10 && !memcmp(c.vreg, w.q, sizeof w.q));
    CHECK(((uint32_t)c.n << 3 | (uint32_t)c.z << 2 | (uint32_t)c.c << 1 | c.v) == w.nzcv);
    for (int i = 1; i < 32; i++) if (i < 8 || i > 10) CHECK(c.x[i] == before.x[i]);
    CHECK(!memcmp(c.vreg[4], before.vreg[4], sizeof c.vreg - 4 * sizeof c.vreg[0]));
    puts("PASS: on: answered with the kernel's registers (x0, x8, x9, x10, v0..v3, NZCV), FPSR and the rest as they were");
    c = ctx(VOL, BOX), c.fpcr = 1u << 24;
    CHECK(hos_vis_80029240(&c, lifted) == 1);   /* (FZ is no reason to decline) */
    struct { const char *why; uint64_t vol, box, fpcr, fpsr; int32_t n; int nan, alias; } no[] = {
        {"default NaN", VOL, BOX, 1u << 25, 0x10, 6, 0, 0},
        {"round toward +inf", VOL, BOX, 1u << 22, 0x10, 6, 0, 0},
        {"the host's inhibit bit", VOL, BOX, 1ull << 32, 0x10, 6, 0, 0},
        {"FPSR.IXC clear", VOL, BOX, 0, 0x9f & ~0x10u, 6, 0, 0},
        {"a volume past the window", WINDOW - 0x80, BOX, 0, 0x10, 6, 0, 0},
        {"a box past the window", VOL, WINDOW - 0x10, 0, 0x10, 6, 0, 0},
        {"planes past the window", VOL, BOX, 0, 0x10, 0x7fffffff, 0, 0},
        {"a NaN plane", VOL, BOX, 0, 0x10, 6, 1, 0},
        {"a volume across a 4 GB line", 0xffffff80ull, BOX, 0, 0x10, 6, 0, 1},
    };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        frustum(window + VOL, 0);
        memcpy(window + VOL + 0xe0, &no[i].n, 4);
        if (no[i].nan) memcpy(window + VOL + 0x24, "\x00\x00\xc0\x7f", 4);
        alias_4g = no[i].alias;
        c = ctx(no[i].vol, no[i].box), c.fpcr = no[i].fpcr, c.fpsr = no[i].fpsr;
        Ctx keep = c;
        if (hos_vis_80029240(&c, lifted) != 0 || memcmp(&c, &keep, sizeof c)) {
            fprintf(stderr, "FAIL: the hook answered (or wrote) for %s\n", no[i].why);
            exit(1);
        }
    }
    alias_4g = 1;   /* (the same volume above the 4 GB line, not across it: answered) */
    frustum(window + VOL, 0);
    c = ctx(0x100000000ull + VOL, BOX);
    CHECK(hos_vis_80029240(&c, lifted) == 1);
    alias_4g = 0;
    CHECK(lifted_calls == 0);
    puts("PASS: on: another float mode, IXC clear, memory past the window or across a 4 GB line and a NaN are left to the lifted routine, untouched");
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
        frustum(window + VOL, 1);
        Ctx c = ctx(VOL, BOX), keep = c;
        CHECK(hos_vis_80029240(&c, lifted) == 0 && !memcmp(&c, &keep, sizeof c) && hos_vis_on_80029240 == 0);
        puts("PASS: off: the hook answers nothing and its gate reads 0 after the first call");
        return 0;
    }
    if (!strcmp(mode, "other")) {
        strcpy(hos_main_build_id, "0123456789abcdef");
        frustum(window + VOL, 1);
        Ctx c = ctx(VOL, BOX);
        CHECK(hos_vis_80029240(&c, lifted) == 0 && hos_vis_on_80029240 == 0);
        puts("PASS: another game build: off");
        return 0;
    }
    if (!strcmp(mode, "on")) {
        CHECK(hos_vis_on_80029240 == 1);
        hook_on();
        CHECK(hos_vis_on_80029240 == 1);
        return 0;
    }
    /* check */
    frustum(window + VOL, 1);
    Ctx c = ctx(VOL, BOX);
    CHECK(hos_vis_80029240(&c, lifted) == 1 && lifted_calls == 1 && logged_diff == 0);
    lifted_bad = 1;
    frustum(window + VOL, 0);
    c = ctx(VOL, BOX);
    VisBoxRegs w;
    memset(&w, 0, sizeof w);
    w.x0 = VOL;
    model(window + VOL, window + BOX, &w);
    CHECK(hos_vis_80029240(&c, lifted) == 1 && lifted_calls == 2 && logged_diff == 1);
    CHECK(c.x[0] == (w.x0 ^ 1));   /* (the lifted result is the one kept) */
    puts("PASS: check: the lifted routine runs and is kept, a difference from the host kernel is logged");
    return 0;
}
'''


OCC_FIXTURE = r'''
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hos.h"
#include "visibility_occlusion.h"
int hos_vis_808226e0(Ctx *c, A64Fn lifted);
extern int hos_vis_on_808226e0;
uint8_t *window;
int unwatched_page = -1;
int alias_4g;
uint8_t image_k[0x1000], image_l[0x1000];
static uint8_t marks[0x40];
void test_written(const void *p, size_t n) {
    const size_t a = (size_t)((const uint8_t *)p - window);
    if (a < WINDOW) for (size_t q = a >> 12; q <= (a + n - 1) >> 12 && q < 0x40; q++) marks[q] = 1;
}
char hos_main_build_id[64] = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";
static int logged_diff, lifted_calls, lifted_bad;
void hos_log(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt), vsnprintf(line, sizeof line, fmt, ap), va_end(ap);
    if (strstr(line, "DIFFERENT from")) logged_diff++;
    printf("  log: %s\n", line);
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
static void putf(uint64_t a, float v) { memcpy(window + a, &v, 4); }
static void put32(uint64_t a, uint32_t v) { memcpy(window + a, &v, 4); }
static void put64(uint64_t a, uint64_t v) { memcpy(window + a, &v, 8); }
static float getf(uint64_t a) { float v; memcpy(&v, window + a, 4); return v; }
enum { O = 0x1000, S = 0x2000, G = 0x3000, T = 0x5000, L = 0x6000, B = 0x6800, C1 = 0x9000, R1 = 0xa000, C2 = 0xb000,
       R2 = 0xc000, H = 0xd000, F = 0xe000, GC = 6, GR = 4, SUB = 2 };
static const float FAR = 2.5f;
/* an empty scene: a 6x4 grid of 2x2 sub-cells, two tile levels (3x2 then 2x1), no occluder column (a row of none) */
static void scene(uint32_t flags) {
    memset(window, 0, WINDOW);
    memset(window + G, 0x5a, 0x1000), memset(window + T, 0xa5, 0x400);   /* (stale contents: the game clears them) */
    put32(O, flags);
    put32(O + 0x5c0, GC), put32(O + 0x5c4, GR), window[O + 0x6dd] = SUB;
    put32(O + 0x510, 0), put32(O + 0x514, 1);
    putf(O + 0x1d8, 0.5f), putf(O + 0x1dc, 4.0f), putf(O + 0x1ec, 1.0f);           /* (near, far, P1+0x1dc) */
    putf(S + 0x1c8, 0.25f), putf(S + 0x1cc, FAR), putf(S + 0x1dc, 1.0f);           /* (O+0x448, the far value, P2+0x1dc) */
    for (int k = 0; k < 2; k++) {   /* (the strips' corners: P1 = O+0x10 and P2, copied from S) */
        const uint64_t p = k ? S : O + 0x10;
        putf(p + 0x4c, -1), putf(p + 0x54, -1), putf(p + 0x58, 1), putf(p + 0x5c, 0.5f), putf(p + 0x60, 1);
        putf(p + 0x7c, -1), putf(p + 0x84, -1), putf(p + 0x88, 1), putf(p + 0x8c, -0.5f), putf(p + 0x90, 1);
    }
    put64(O + 0x668, G), put32(O + 0x6b0, 8), put64(O + 0x6b8, T), put32(O + 0x6c0, 2), put64(O + 0x6c8, L);
    const uint16_t lv[6] = {3, 2, 0, 2, 1, 6};
    memcpy(window + L, lv, sizeof lv);
    window[O + 0x6d8] = 2, window[O + 0x6d9] = 7;
    put32(O + 0x6e8, 4), put64(O + 0x6f0, B);
    put32(O + 0x4f0, 1), put64(O + 0x4f8, C1), put32(O + 0x500, 1), put64(O + 0x508, R1);
    put32(O + 0x5a0, GC), put64(O + 0x5a8, C2), put32(O + 0x5b0, GR), put64(O + 0x5b8, R2);
    put64(O + 0x650, H), put64(O + 0x658, F);
    const float k = 0.999f;
    memcpy(image_k + 0xac4, &k, 4);   /* (the threshold factor at 0x83e60ac4; logf's table: zeros, a plain -1 result) */
    memset(marks, 0, sizeof marks);
}
static Ctx ctx(void) {
    Ctx c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < 32; i++) c.x[i] = 0x1000 + i, c.vreg[i][0] = 0x55 + i, c.vreg[i][1] = 0x77 + i;
    c.x[0] = O, c.x[1] = S, c.fpsr = 0x10;
    return c;
}
static void *rng(uint64_t a, uint64_t n) { return hos_guest_range(a, n); }
/* the lifted routine's stand-in: the kernel's own result (a bad variant changes one cell's depth), counted */
static void lifted(Ctx *c) {
    lifted_calls++;
    CHECK(vis_occlusion_808226e0(c->x[0], c->x[1], rng, 0, 0, 0) == VIS_OCC_OK);
    if (lifted_bad) putf(G + 8, 9.0f);
}
static uint8_t before[WINDOW];

static void empty_scene_on(void) {
    scene(0x1);
    Ctx c = ctx(), keep = c;
    CHECK(hos_vis_808226e0(&c, lifted) == 1 && lifted_calls == 0 && c.fpsr == 0x10);
    for (int i = 0; i < GC * GR; i++) {
        const uint8_t *cell = window + G + 8 * i;
        CHECK(getf(G + 8 * i) == FAR && cell[4] == 0 && cell[5] == 0 && cell[6] == 2 && cell[7] == 0);
    }
    CHECK(getf(O + 0x690) == 0.0f && getf(O + 0x694) == 1.0f && getf(O + 0x698) == 0.0f && getf(O + 0x69c) == 0.0f);
    CHECK(getf(O + 0x6a0) == FAR && getf(O + 0x6a4) == FAR && window[O + 0x6a8] == 0);
    for (int i = 0; i < 8; i++) CHECK(getf(T + 12 * i) == FAR && getf(T + 12 * i + 4) == FAR && window[T + 12 * i + 8] == 0);
    CHECK(window[O + 0x6da] == 1);   /* (min(7, 2) - 1) */
    for (int i = 0; i < 32; i++) if (i < 8 || i > 15) CHECK(c.vreg[i][0] == keep.vreg[i][0] && c.vreg[i][1] == keep.vreg[i][1]);
    for (int i = 8; i <= 15; i++) CHECK(c.vreg[i][0] == keep.vreg[i][0] && c.vreg[i][1] == 0);
    for (int i = 0; i < 32; i++) CHECK(c.x[i] == keep.x[i]);
    CHECK(marks[G >> 12] && marks[O >> 12] && marks[T >> 12]);
    CHECK(!marks[C1 >> 12] && !marks[B >> 12]);   /* no stores to the zero-count plane array or bounds capacity */
    /* Sparse level offsets, a tile straddling a page, and a non-page-aligned allocation.
       Only records 0..5 and 341..342 are written, irrespective of the capacity. */
    for (unsigned offset = 0; offset < 3; offset++) for (int unwatched = -1; unwatched <= 1; unwatched++) {
        scene(0x1), c = ctx();
        unwatched_page = unwatched < 0 ? -1 : 0x18 + unwatched;
        const uint64_t ta = 0x18000 + (offset == 0 ? 0 : offset == 1 ? 0x100 : 0xffc);
        put64(O + 0x6b8, ta), put32(O + 0x6b0, 700);
        const uint16_t top_at = 341;
        memcpy(window + L + 10, &top_at, 2);
        memset(window + ta, 0xa5, 700 * 12);
        if (unwatched >= 0) {
            memcpy(before, window, WINDOW);
            CHECK(hos_vis_808226e0(&c, lifted) == 0 && !memcmp(before, window, WINDOW));
            for (unsigned q = 0; q < sizeof marks; q++) CHECK(!marks[q]);
            continue;
        }
        CHECK(hos_vis_808226e0(&c, lifted) == 1);
        uint8_t want[0x40] = {0};
        for (int tile = 0; tile <= 342; tile++) if (tile < 6 || tile >= 341) {
            const uint64_t first = ta + 12 * tile;
            if ((first >> 12) != (uint64_t)unwatched_page)
                for (uint64_t q = first >> 12; q <= (first + 8) >> 12; q++) want[q] = 1;
        }
        for (unsigned q = 0x18; q < 0x1c; q++) CHECK(marks[q] == want[q]);
    }
    unwatched_page = -1;
    puts("PASS: sparse tiles mark both sides of a store across a page, without marking unused capacity");
    puts("PASS: on: an empty scene gives the game's result worked out by hand (cells, counts, bounds, tiles, top level), "
         "v8..v15's upper halves cleared, the pages marked");
    scene(0x21), c = ctx();
    CHECK(hos_vis_808226e0(&c, lifted) == 1 && getf(O + 0x6a0) == FAR && getf(O + 0x6a4) == FAR && window[O + 0x6a8] == 0);
    puts("PASS: on: the path that is off writes the source's value into both depth bounds");
    struct { const char *why; uint32_t flags; uint64_t fpcr; int nan, overlap; } no[] = {
        {"the cycle counter's flag", 0x101, 0, 0, 0}, {"the set-up's flag", 0x81, 0, 0, 0},
        {"default NaN", 0x1, 1u << 25, 0, 0}, {"a NaN height", 0x1, 0, 1, 0}, {"a grid over the object", 0x1, 0, 0, 1},
    };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        scene(no[i].flags);
        if (no[i].nan) {   /* (one occluder column of height NaN, seen through a plain view) */
            put32(O + 0x510, 1), put32(O + 0x514, 1), put32(H, 0x7fc00000u);
            const float rows[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            memcpy(window + S + 0xa8, rows, sizeof rows), memcpy(window + O + 0xe8, rows, sizeof rows);
            putf(S + 0x148, 1), putf(S + 0x15c, 1), putf(S + 0x184, 1);
        }
        if (no[i].overlap) put64(O + 0x668, O + 0x100);
        memcpy(before, window, WINDOW);
        Ctx c2 = ctx();
        c2.fpcr = no[i].fpcr;
        if (hos_vis_808226e0(&c2, lifted) != 0 || memcmp(before, window, WINDOW)) {
            fprintf(stderr, "FAIL: the grid's hook answered (or wrote) for %s\n", no[i].why);
            exit(1);
        }
    }
    CHECK(lifted_calls == 0);
    for (int grid = 0; grid < 2; grid++) {
        scene(0x1), c = ctx();
        const uint64_t dims = O + (grid ? 0x5c0 : 0x510);
        put32(dims, 50000), put32(dims + 4, 50000);
        memcpy(before, window, WINDOW);
        CHECK(hos_vis_808226e0(&c, lifted) == 0 && !memcmp(before, window, WINDOW));
    }
    puts("PASS: on: the cycle counter's and the set-up's flags, another float mode, a NaN height and a grid over the "
         "object are left to the lifted routine, memory as it was");
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "off";
    window = calloc(1, WINDOW);
    CHECK(window != NULL);
    if (!strcmp(mode, "off")) {
        scene(0x1);
        memcpy(before, window, WINDOW);
        Ctx c = ctx();
        CHECK(hos_vis_808226e0(&c, lifted) == 0 && !memcmp(before, window, WINDOW) && hos_vis_on_808226e0 == 0);
        puts("PASS: off: the grid's hook answers nothing and its gate reads 0 after the first call");
        return 0;
    }
    if (!strcmp(mode, "on")) {
        empty_scene_on();
        return 0;
    }
    scene(0x1);
    Ctx c = ctx();
    CHECK(hos_vis_808226e0(&c, lifted) == 1 && lifted_calls == 1 && logged_diff == 0);
    lifted_bad = 1;
    scene(0x1), c = ctx();
    CHECK(hos_vis_808226e0(&c, lifted) == 1 && lifted_calls == 2 && logged_diff == 1 && getf(G + 8) == 9.0f);
    puts("PASS: check: the grid's lifted routine runs and is kept, a difference from the host is logged");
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
    p.add_argument("--cxx", default=None)
    a = p.parse_args()

    out, counts, _ = oot_patches.patch_file(LIFTED, "code_hot.c", True)
    assert counts["visibility gates"] == len(oot_patches.VIS_GATES) == 2
    for f in oot_patches.VIS_GATES:
        head = "void f_%s(Ctx *__restrict A64_NOESC c) {\n" % f
        g = oot_patches.VIS_GATE % ((f,) * 3)
        assert out.count(g) == 1 and out.index(g) == out.index(head) + len(head), "the gate is not f_%s's first statement" % f
        assert out.count(oot_patches.VIS_DECL % (f, f)) == 1
        # (the function named at file scope before its head: nx2/split_giants.py may put the gate in a piece function
        # written before f_<addr>, which must still name it)
        fwd = oot_patches.VIS_FWD % f
        assert out.count(fwd) == 1 and out.index(fwd) < out.index(head), "f_%s is not declared before its head" % f
    assert "hos_vis_" not in out[out.index("void f_800292f0(Ctx *__restrict A64_NOESC c) {"):out.index("void f_808226e0(Ctx *__restrict A64_NOESC c) {")], "another function was gated"
    again, counts2, _ = oot_patches.patch_file(out, "code_hot.c", True)
    assert again == out and counts2["visibility gates"] == 2, "a second run changed the text"
    plain, counts3, _ = oot_patches.patch_file(LIFTED, "code_hot.c", False)
    assert plain == LIFTED and not counts3["visibility gates"], "the gates are made on builds other than the supported one"
    print("PASS: nx2/oot_patches.py: a gate first in f_80029240 and in f_808226e0, once each, with their declarations and "
          "the function's own at file scope, the supported build only")

    requested = os.environ.get("CC") or a.cxx
    cc = shlex.split(requested) if requested else []
    if cc and not shutil.which(cc[0]):
        raise SystemExit("FAIL: requested C compiler unavailable: %s" % cc[0])
    if not cc:
        found = next((shutil.which(name) for name in ("cc", "clang", "gcc", "clang++", "g++") if shutil.which(name)), None)
        cc = [found] if found else []
    if not cc:
        print("SKIP: no C compiler")
        return
    with tempfile.TemporaryDirectory(prefix="native-visibility-") as tmp:
        tmp = Path(tmp)
        (tmp / "hos.h").write_text(HOS_H.replace("@GATE@", gate()), encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        # (beside the stand-in hos.h: an include in quotes looks in the including file's folder first)
        (tmp / "occ_fixture.c").write_text(OCC_FIXTURE, encoding="utf-8")
        for f in ("oot_visibility.c", "visibility_kernels.c", "visibility_kernels.h", "visibility_occlusion.c",
                  "visibility_occlusion.h"):
            (tmp / f).write_text((ROOT / "host" / f).read_text(encoding="utf-8"), encoding="utf-8")
        exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
        occ = tmp / ("occ_fixture.exe" if os.name == "nt" else "occ_fixture")
        # Probe CPU support in a baseline executable before compiling or running any FMA code.
        probe = tmp / ("cpu_probe.exe" if os.name == "nt" else "cpu_probe")
        probe_src = """int main(void) {
#if (defined(__i386__) || defined(__x86_64__)) && (defined(__GNUC__) || defined(__clang__))
    __builtin_cpu_init(); return !__builtin_cpu_supports("fma");
#else
    return 1;
#endif
}
"""
        built = subprocess.run(cc + ["-x", "c", "-o", str(probe), "-"], input=probe_src, capture_output=True, text=True)
        cpu_fma = built.returncode == 0 and subprocess.run([str(probe)], capture_output=True).returncode == 0
        fma = ["-mfma"] if cpu_fma and subprocess.run(cc + ["-mfma", "-x", "c", "-c", "-o", os.devnull, "-"], input="int x;\n",
                                                       capture_output=True, text=True).returncode == 0 else []
        for fx, out_exe in (("fixture.c", exe), ("occ_fixture.c", occ)):
            flags = fma if fx == "occ_fixture.c" else []
            subprocess.run(cc + ["-x", "c", "-std=gnu11", "-O2", "-ffp-contract=off", "-Wall", "-Wextra", "-Werror", "-include",
                            ENV_ON_H, "-I", str(tmp)] + flags + [str(tmp / fx), str(tmp / "oot_visibility.c"),
                            str(tmp / "visibility_kernels.c"), str(tmp / "visibility_occlusion.c"), "-lm", "-o", str(out_exe)],
                           check=True)
        env = {k: v for k, v in os.environ.items() if k != "HOS_NATIVE_VISIBILITY"}
        for mode, value in (("kernels", None), ("on", None), ("off", "0"), ("off", "off"), ("on", "1"), ("check", "check"),
                            ("other", "1")):
            run_env = dict(env) if value is None else dict(env, HOS_NATIVE_VISIBILITY=value)
            r = subprocess.run([str(exe), mode], env=run_env, capture_output=True, text=True)
            print("\n".join(line for line in r.stdout.splitlines() if line.startswith(("PASS", "  "))))
            if r.returncode:
                raise SystemExit("FAIL (%s, %s):\n%s%s" % (mode, value, r.stdout, r.stderr))
        modes = [("off", "0"), ("off", "off")]
        if fma:
            modes += [("on", None), ("on", "1"), ("check", "check")]
        else:
            print("SKIP: the grid's build: FMA unavailable on the CPU or compiler (the kernel declines the build path)")
        for mode, value in modes:
            run_env = dict(env) if value is None else dict(env, HOS_NATIVE_VISIBILITY=value)
            r = subprocess.run([str(occ), mode], env=run_env, capture_output=True, text=True)
            print("\n".join(line for line in r.stdout.splitlines() if line.startswith(("PASS", "  "))))
            if r.returncode:
                raise SystemExit("FAIL (grid %s, %s):\n%s%s" % (mode, value, r.stdout, r.stderr))


if __name__ == "__main__":
    main()
