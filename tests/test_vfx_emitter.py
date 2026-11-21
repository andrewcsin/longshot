"""host/vfx_emitter.c (HOS_NATIVE_VFX: an emitter's per-frame update, the game's f_8125f0e0) on emitters made up here,
with nothing from the game: every call the routine makes lands on a stand-in that logs its return address (the game's
place of the call) and arguments and answers from a script; the float steps are plain host floats (the real build uses
the lift's own helpers). Checked against the routine's instructions as written out here:

- a decline (the emitter or the frame out of range) writes nothing and calls nothing;
- the prologue's frame (the saved registers at SP-0xe0+0x70..), the registers it leaves (x19-x30, SP, d8 / d9 from the
  frame, the upper halves of v8 / v9 cleared, x0 the last callee's), x29 / SP at each call;
- the order of the calls by their return addresses for the routine's ways through: the matrix block after f_81260460,
  the end test (f_8126a170) and the twin, f_8125ff80, the early way out when a module call sets +0x25; the module calls
  of each list only for the modules flagged for them, with the step in s0 and the frame's struct in x1;
- the times: +0xe4 (and +0xdc for kind 2) plus the step, +0xe8 plus the step on the end test's way; the matrix copied
  to +0xac0; the masks or'ed into +0x28 / +0xa0 / +0xa8; [x1+0x38] = the second tick less the first; the ring walk's
  live list (+0x2c8, its count +0xd0, the start +0xcc) for a ring of particle times;
- the block: by the kernel when it takes it, else by the lift's statements (the function handed in) with x20 and
  x24 = x20 + 0xac0, and in check mode both, the lift's kept and compared.

python -I -B tests/test_vfx_emitter.py [--cc clang]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from vfx_test_support import compiler

HEADER = r'''
/* the test's stand-ins for the lift's runtime: a flat memory at 0x20000000, plain float steps */
#include <stdint.h>
#include <string.h>
typedef struct Ctx { uint64_t x[32]; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; uint8_t n, z, c, v; } Ctx;
#define MEM_BASE 0x20000000ull
#define MEM_N 0x400000ull
extern uint8_t mem[MEM_N];
#define A64_PTR(a) (mem + ((uint64_t)(a) - MEM_BASE))
static inline uint64_t recomp_load64(Ctx *c, uint64_t a) { uint64_t v; (void)c; memcpy(&v, A64_PTR(a), 8); return v; }
static inline uint64_t recomp_load32(Ctx *c, uint64_t a) { uint32_t v; (void)c; memcpy(&v, A64_PTR(a), 4); return v; }
static inline uint64_t recomp_load8(Ctx *c, uint64_t a) { (void)c; return *A64_PTR(a); }
static inline void recomp_store32(Ctx *c, uint64_t a, uint64_t v) { uint32_t w = (uint32_t)v; (void)c; memcpy(A64_PTR(a), &w, 4); }
static inline void recomp_store64(Ctx *c, uint64_t a, uint64_t v) { (void)c; memcpy(A64_PTR(a), &v, 8); }
static inline void recomp_store8(Ctx *c, uint64_t a, uint64_t v) { (void)c; *A64_PTR(a) = (uint8_t)v; }
static inline float t_f(uint64_t b) { float f; uint32_t w = (uint32_t)b; memcpy(&f, &w, 4); return f; }
static inline uint64_t t_b(float f) { uint32_t w; memcpy(&w, &f, 4); return w; }
static inline uint64_t a64_fpx_hot_add32_add32(Ctx *c, uint64_t a, uint64_t b) { (void)c; return t_b(t_f(a) + t_f(b)); }
static inline uint64_t a64_fpx_hot_sub32_sub32(Ctx *c, uint64_t a, uint64_t b) { (void)c; return t_b(t_f(a) - t_f(b)); }
static inline uint64_t recomp_fixed_to_fp(uint64_t v, unsigned a, unsigned b, unsigned f, int s, uint64_t fpcr, uint64_t *fpsr) {
    (void)a, (void)b, (void)f, (void)s, (void)fpcr, (void)fpsr; return t_b((float)(int32_t)(uint32_t)v);
}
extern int t_fpx_open;
#define RECOMP_FPX_OPEN(c) ((void)(c), t_fpx_open)
void a64_icall(Ctx *c, uint64_t target);
#define A64_ICALL(c, t) a64_icall(c, t)
void *test_range(uint64_t a, uint64_t n);
#define VFX_RANGE_FN test_range
void test_mark(void *p, size_t n);
#define VFX_MARK(p, n) test_mark(p, n)
'''

FIXTURE = r'''
#include <stdio.h>
#include <stdlib.h>
#include "vfx_emitter_test.h"
#include "vfx_emitter.h"

uint8_t mem[MEM_N];
static int marked_rows[2];
void test_mark(void *p, size_t n) {
    if (n == 0x40 && p == A64_PTR(MEM_BASE + 0x10520 + 0xa80)) marked_rows[0]++;
    if (n == 0x40 && p == A64_PTR(MEM_BASE + 0x10520 + 0xb00)) marked_rows[1]++;
}
int t_fpx_open = 1;
static uint64_t no_range_at;   /* (a range made to fail: the emitter's or the frame's) */
void *test_range(uint64_t a, uint64_t n) {
    if (no_range_at && a == no_range_at) return NULL;
    return a >= MEM_BASE && n <= MEM_N && a - MEM_BASE <= MEM_N - n ? A64_PTR(a) : NULL;
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (%s)\n", __LINE__, #x, scene); exit(1); } } while (0)
static const char *scene = "";
static uint64_t g64(uint64_t a) { uint64_t v; memcpy(&v, A64_PTR(a), 8); return v; }
static uint32_t g32(uint64_t a) { uint32_t v; memcpy(&v, A64_PTR(a), 4); return v; }
static float gf(uint64_t a) { float v; memcpy(&v, A64_PTR(a), 4); return v; }
static void p64(uint64_t a, uint64_t v) { memcpy(A64_PTR(a), &v, 8); }
static void p32(uint64_t a, uint32_t v) { memcpy(A64_PTR(a), &v, 4); }
static void pf(uint64_t a, float v) { memcpy(A64_PTR(a), &v, 4); }

#define X19 (MEM_BASE + 0x2000)
#define R (MEM_BASE + 0x3000)
#define MSRC (MEM_BASE + 0x3800)
#define VT (MEM_BASE + 0x4000)
#define MODS (MEM_BASE + 0x5000)
#define LA (MEM_BASE + 0x6000)
#define LB (MEM_BASE + 0x6100)
#define IDX (MEM_BASE + 0x6200)
#define TA (MEM_BASE + 0x7000)
#define LL (MEM_BASE + 0xa000)
#define EM (MEM_BASE + 0x10520)   /* the two output spans lie on different pages */
#define SP (MEM_BASE + MEM_N - 0x1000)
#define S (SP - 0xe0)
#define SLOT(s) (0x30000000ull + (s))

/* the stand-ins: each call logged (its return address, x0-x2, s0), answered by rules the scenes set */
typedef struct { uint64_t ret, t, x0, x1, x2, x29, sp; uint32_t s0; } Call;
static Call calls[512];
static int ncalls;
static uint64_t tick = 1000;
static int ret_list = 0, ret_hook = 0, set_exit_at = -1, life = 5, mask_q = 1;
void a64_icall(Ctx *c, uint64_t t) {
    Call *l = &calls[ncalls++];
    l->ret = c->x[30], l->t = t, l->x0 = c->x[0], l->x1 = c->x[1], l->x2 = c->x[2], l->x29 = c->x[29], l->sp = c->x[31];
    l->s0 = (uint32_t)c->vreg[0][0];
    for (int i = 3; i < 19; i++) c->x[i] = 0xdead0000ull + (uint64_t)i;   /* (the caller's scratch: lost at a call) */
    switch (t) {
    case 0x85106370: c->x[0] = tick, tick += 77; return;
    case 0x851063b0: c->x[0] = c->x[0] * 3; return;
    case 0x812ac880: case 0x812ac890: case 0x812ac780: c->x[0] = ret_hook; return;
    case 0x812f0100: c->x[0] = ret_list; return;
    case 0x812eecb0: p64(c->x[0] + 0x10, c->x[2]), p64(c->x[0] + 0x18, c->x[3]); c->x[0] = 9; return;
    case 0x8572f300: memset(A64_PTR(c->x[0]), (int)(c->x[1] & 0xff), c->x[2]); return;
    case 0x8126a170: c->x[0] = (uint64_t)life; return;
    case SLOT(0x3c0): c->x[0] = c->x[0] & 0xff0; return;   /* (a module's mask: from its address) */
    case SLOT(0x3d8): case SLOT(0x3e0): case SLOT(0x350): case SLOT(0x378): c->x[0] = mask_q; return;
    case SLOT(0x338):
        if (set_exit_at == 0) mem[EM + 0x25 - MEM_BASE] = 1;   /* (the first such call says the emitter is done) */
        c->x[0] = 4; return;
    default: c->x[0] = 4; return;
    }
}
/* the block: a stand-in kernel (taken unless told) and the lift's statements (another mark), both logged */
static int kernel_takes = 1, rows_by_kernel, rows_by_lift;
static uint64_t rows_x20, rows_x24;
int vfx_emitter_rows_8125f840(uint64_t x20, uint64_t x24, VfxRange range, int *why) {
    (void)range;
    if (!kernel_takes || x24 != x20 + 0xac0) return *why = VFX_CLASS, 0;
    rows_by_kernel++;
    memset(A64_PTR(x20 + 0xa80), 0x11, 0x40), memset(A64_PTR(x20 + 0xb00), 0x22, 0x40);
    *why = VFX_OK;
    return 1;
}
static void lifted_rows(Ctx *c) {
    rows_by_lift++, rows_x20 = c->x[20], rows_x24 = c->x[24];
    memset(A64_PTR(c->x[20] + 0xa80), 0x11, 0x40), memset(A64_PTR(c->x[20] + 0xb00), 0x22, 0x40);
}

/* an emitter: na / nb modules (each flagged for every kind of call), index lists of nl, np particles in a ring */
static void world(int na, int nb, int nl, int np, int kind, int path) {
    memset(mem, 0, sizeof mem);
    for (uint32_t i = 0; i < 0x40000; i += 4) p32(MEM_BASE + 0x100000 + i, i * 2654435761u);   /* (noise elsewhere) */
    p64(X19, 0x77), p64(X19 + 8, MSRC), p64(X19 + 0x18, 0x1818), p32(X19 + 0x30, 0x3030);
    for (int i = 0; i < 64; i++) mem[MSRC + 0x70 + (uint64_t)i - MEM_BASE] = (uint8_t)(0x40 + i);
    static const int slots[] = {0x3c0, 0x3d8, 0x3e0, 0x370, 0x390, 0x330, 0x358, 0x338, 0x360, 0x4d8, 0x340, 0x368, 0x4e0, 0x350, 0x378};
    for (size_t k = 0; k < sizeof slots / sizeof slots[0]; k++) p64(VT + (uint64_t)slots[k], SLOT((uint64_t)slots[k]));
    for (int i = 0; i < 12; i++) {
        p64(MODS + 0x40 * (uint64_t)i, VT);
        mem[MODS + 0x40 * (uint64_t)i + 8 - MEM_BASE] = (uint8_t)(i % 2 ? 0x10 : 0x00);   /* (every other one flagged) */
        mem[MODS + 0x40 * (uint64_t)i + 9 - MEM_BASE] = (uint8_t)(i % 2 ? 0x11 : 0x00);
    }
    for (int i = 0; i < 6; i++) p64(LA + 8 * (uint64_t)i, MODS + 0x40 * (uint64_t)i), p64(LB + 8 * (uint64_t)i, MODS + 0x40 * (uint64_t)(6 + i));
    p64(EM + 0x38, LA), p32(EM + 0x40, (uint32_t)na), p64(EM + 0x50, LB), p32(EM + 0x58, (uint32_t)nb);
    const uint32_t lo[4] = {0x5f0, 0x6b0, 0x608, 0x6c8};
    for (int k = 0; k < 4; k++) {
        const int of = (k & 1) ? nb : na;
        for (int j = 0; j < nl && of; j++) mem[IDX + 0x40 * (uint64_t)k + (uint64_t)j - MEM_BASE] = (uint8_t)(j % of);
        p64(EM + lo[k], IDX + 0x40 * (uint64_t)k), p32(EM + lo[k] + 8, of ? (uint32_t)nl : 0);
    }
    p64(EM + 0x88, R), p32(EM + 0x20, (uint32_t)kind);
    mem[R + 0x19 - MEM_BASE] = (uint8_t)(path ? 1 : 0);
    pf(EM + 0xe4, 1.0f), pf(EM + 0xdc, 2.0f), pf(EM + 0xe8, 50.0f), pf(EM + 0xec, 10.0f), pf(EM + 0xc0, 100.0f), pf(EM + 0xc4, 100.0f);
    p32(EM + 0x7c, (uint32_t)np), p64(EM + 0x970, TA), p64(EM + 0x2c8, LL), p32(EM + 0x2d0, 16);
    p32(EM + 0xc8, np ? (uint32_t)(np - 1) : 0xffffffffu), p32(EM + 0xcc, np ? 0 : 0xffffffffu);
    for (int i = 0; i < np; i++) pf(TA + 8 * (uint64_t)i, i == 0 ? -1.0f : 50.0f - (float)i), p32(TA + 8 * (uint64_t)i + 4, 30);
    ncalls = 0, tick = 1000, rows_by_kernel = rows_by_lift = 0;
}
static VfxEmitterStats st;
static void run(Ctx *c, int expect_done) {
    memset(c, 0, sizeof *c);
    for (int i = 0; i < 31; i++) c->x[i] = 0x1000ull * (uint64_t)i + 7;
    for (int i = 0; i < 32; i++) c->vreg[i][0] = 0xabc0ull + (uint64_t)i, c->vreg[i][1] = 0xdef0ull + (uint64_t)i;
    c->x[0] = EM, c->x[1] = X19, c->x[31] = SP, c->vreg[0][0] = t_b(0.5f), c->vreg[0][1] = 0;
    const int check = st.check;
    memset(&st, 0, sizeof st);
    st.check = check;
    CHECK(vfx_emitter_8125f0e0(c, lifted_rows, &st) == expect_done);
}
static int find(uint64_t ret, int from) { for (int i = from; i < ncalls; i++) if (calls[i].ret == ret) return i; return -1; }
static int count(uint64_t ret) { int n = 0; for (int i = 0; i < ncalls; i++) n += calls[i].ret == ret; return n; }

int main(void) {
    Ctx c;
    /* a decline: nothing written, nothing called */
    scene = "decline";
    world(2, 2, 2, 4, 2, 0);
    static uint8_t before[MEM_N];
    for (int which = 0; which < 2; which++) {
        no_range_at = which ? S : EM;
        memcpy(before, mem, sizeof mem);
        run(&c, 0);
        CHECK(ncalls == 0 && !memcmp(before, mem, sizeof mem) && c.x[31] == SP && c.x[0] == EM);
    }
    no_range_at = 0;

    /* the block's way, no modules, kind 2: the calls in order, the times, the copy, the registers left */
    scene = "block";
    world(0, 0, 0, 0, 2, 0);
    marked_rows[0] = marked_rows[1] = 0;
    run(&c, 1);
    {
        static const uint64_t want[] = {0x8125f118, 0x8125f124, 0x8125f258, 0x8125f264, 0x8125f5ac, 0x8125f604, 0x8125f840,
                                        0x8125ff2c, 0x8125ff34, 0x8125ff40};
        CHECK(ncalls == (int)(sizeof want / sizeof want[0]));
        for (int i = 0; i < ncalls; i++) CHECK(calls[i].ret == want[i] && calls[i].sp == S && calls[i].x29 == S + 0x80);
        CHECK(calls[2].x0 == EM + 0x128 && calls[2].x1 == S + 8 && g64(S + 8) == 0x77);   /* (the frame: the last struct, [x1]) */
        CHECK(calls[3].x0 == EM + 0x1f8 && calls[4].x0 == EM + 0x1f8);
        CHECK(calls[5].x0 == LL && calls[5].x2 == 16 * 16 && (calls[5].x1 & 0xff) == 0);
        CHECK(calls[6].x0 == EM && calls[6].x1 == X19);
        CHECK(gf(EM + 0xe4) == 1.5f && gf(EM + 0xdc) == 2.5f && gf(EM + 0xe8) == 50.0f);
        CHECK(!memcmp(A64_PTR(EM + 0xac0), A64_PTR(MSRC + 0x70), 0x40));
        CHECK(g64(X19 + 0x38) == 77 * 3 && rows_by_kernel == 1 && rows_by_lift == 0 && st.done == 1);
        CHECK(marked_rows[0] && marked_rows[1]);
        CHECK(g64(EM + 0x28) == 0);
        /* the frame and the registers left */
        CHECK(g64(S + 0x70) == 0xabc9 && g64(S + 0x78) == 0xabc8 && g64(S + 0x80) == 0x1d007 && g64(S + 0x88) == 0x1e007);
        CHECK(g64(S + 0xd8) == 0x13007 && g64(S + 0xd0) == 0x14007 && g64(S + 0x90) == 0x1b007 && g64(S + 0xa0) == 0x1a007);
        for (int r = 19; r <= 30; r++) CHECK(c.x[r] == 0x1000ull * (uint64_t)r + 7);
        CHECK(c.x[31] == SP && c.vreg[8][0] == 0xabc8 && c.vreg[8][1] == 0 && c.vreg[9][0] == 0xabc9 && c.vreg[9][1] == 0);
        CHECK(c.x[0] == 0);   /* (f_812ac890's answer: the last callee's x0) */
    }

    /* the end test and the twin (+0xe8 + the step), kind 1: the profiler hooks, the second list's questions */
    scene = "end test";
    world(3, 4, 2, 0, 1, 1);
    mem[EM + 0x26 - MEM_BASE] = 1;   /* (+0x26 set, +0x82 / +0x83 clear: the limit is +0xc4, and +0xc8 < 0 ends it) */
    ret_hook = 1, mask_q = 1;
    run(&c, 1);
    CHECK(find(0x8125f138, 0) == 2 && find(0x8125ff54, 0) == ncalls - 1);
    CHECK(gf(EM + 0xe4) == 1.5f && gf(EM + 0xdc) == 2.0f && gf(EM + 0xe8) == 50.5f);
    CHECK(count(0x8125f1c0) == 4 && count(0x8125f1e0) == 4 && count(0x8125f21c) == 4 && count(0x8125f1f4) == 0);
    CHECK(g64(EM + 0x28) == ((MODS + 0x180) & 0xff0 | (MODS + 0x1c0) & 0xff0 | (MODS + 0x200) & 0xff0 | (MODS + 0x240) & 0xff0));
    CHECK(g64(EM + 0xa0) == g64(EM + 0x28) && g64(EM + 0xa8) == g64(EM + 0x28));
    CHECK(find(0x8125fb28, 0) >= 0 && find(0x8125f840, 0) < 0 && rows_by_kernel == 1);
    {   /* the end: 50.5 >= 100 + 5 is false, +0xc8 < 0 (no particles): the end's module calls, flagged ones only */
        CHECK(count(0x8125fbf4) == 1 && count(0x8125fc74) == 2);   /* (list a: module 1 of 3; list b: 7, 9 of 6..9) */
        CHECK(mem[EM + 0x25 - MEM_BASE] == 1 && g32(EM + 0xd0) == 0);   /* (each answered 1: the emitter is done) */
        const int k = find(0x8125fbf4, 0);
        CHECK(calls[k].x0 == MODS + 0x40 && calls[k].x1 == S + 8);
    }
    /* the frame's module calls: flagged ones only, the step in s0, the struct in x1 */
    CHECK(count(0x8125f44c) == 1 && count(0x8125f4ac) == 2);
    CHECK(count(0x8125f520) == 2 && count(0x8125f580) == 2 && count(0x8125f59c) == 2 && count(0x8125f780) == 2);
    for (int i = 0; i < ncalls; i++)
        if (calls[i].ret == 0x8125f44c || calls[i].ret == 0x8125f520 || calls[i].ret == 0x8125f7fc)
            CHECK(calls[i].s0 == t_b(0.5f) && calls[i].x1 == S + 8);
    ret_hook = 0;

    /* the early way out: a module call through slot 0x338 sets +0x25 */
    scene = "exit";
    world(3, 4, 3, 0, 2, 0);
    set_exit_at = 0;
    {
        Ctx d;
        run(&d, 1);
        (void)d;
    }
    {
        const int k = find(0x8125f520, 0);
        CHECK(k >= 0 && count(0x8125f520) == 1 && calls[k + 1].ret == 0x8125ff2c && find(0x8125f580, 0) < 0);
        CHECK(rows_by_kernel == 0 && rows_by_lift == 0);
    }
    set_exit_at = -1;

    /* f_8125ff80's way (kind 1, the list says so) */
    scene = "f_8125ff80";
    world(0, 0, 0, 0, 1, 0);
    ret_list = 1;
    run(&c, 1);
    CHECK(find(0x8125f5ec, 0) >= 0 && find(0x8125f604, 0) < 0 && calls[find(0x8125f5ec, 0)].s0 == t_b(0.5f));
    CHECK(find(0x8125f28c, 0) >= 0);   /* (the walker, for the removed particles: none here) */

    /* the ring walk: kind 2, x1+0x50 != 1, particles 1..5 alive (age < 30), particle 0 dead */
    scene = "ring";
    world(0, 0, 0, 6, 2, 0);
    mem[X19 + 0x50 - MEM_BASE] = 0;
    p32(EM + 0xcc, 0), p32(EM + 0xc8, 5);
    run(&c, 1);
    CHECK(g32(EM + 0xcc) == 1 && g32(EM + 0xd0) == 5);   /* (from the first alive one, 1, to the end, 5) */
    for (int i = 0; i < 4; i++) CHECK(g32(LL + 0x10 * (uint64_t)i) == (uint32_t)(i + 1));
    CHECK(g32(LL + 0x40) == 5);
    ret_list = 0;

    /* the block by the lift's statements when the kernel declines; check mode: both, the lift's kept */
    scene = "lifted rows";
    world(0, 0, 0, 0, 2, 0);
    kernel_takes = 0;
    run(&c, 1);
    CHECK(rows_by_kernel == 0 && rows_by_lift == 1 && rows_x20 == EM && rows_x24 == EM + 0xac0 && st.rows_lifted == 1);
    kernel_takes = 1, t_fpx_open = 0;
    world(0, 0, 0, 0, 2, 0);
    run(&c, 1);
    CHECK(rows_by_kernel == 0 && rows_by_lift == 1 && st.rows_why[VFX_FPX] == 1);
    t_fpx_open = 1;
    scene = "check";
    world(0, 0, 0, 0, 2, 0);
    st.check = 1;
    run(&c, 1);
    CHECK(rows_by_kernel == 1 && rows_by_lift == 1 && st.rows_same == 1 && st.rows_diff == 0);
    st.check = 0;
    printf("emitter: the decline, the block, the end test and twin, the early way out, f_8125ff80, the ring walk, the "
           "lifted block and check mode as written out\n");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc")
    a = p.parse_args()
    cc = compiler(a.cc)
    if not cc:
        print("SKIP: no C compiler")
        return
    with tempfile.TemporaryDirectory(prefix="vfx-emitter-") as tmp:
        tmp = Path(tmp)
        (tmp / "vfx_emitter_test.h").write_text(HEADER, encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
        r = subprocess.run([cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-DVFX_EMITTER_TEST", "-I", str(tmp), "-I",
                            str(ROOT / "host"), str(tmp / "fixture.c"), str(ROOT / "host" / "vfx_emitter.c"), "-o", str(exe)],
                           capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL: the build:\n" + r.stderr)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stdout.write(r.stdout)
        if r.returncode:
            raise SystemExit("FAIL:\n" + r.stderr)
        print("PASS")


if __name__ == "__main__":
    main()
