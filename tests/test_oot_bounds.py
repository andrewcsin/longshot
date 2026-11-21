"""HOS_NATIVE_BOUNDS: the model box's hook (host/oot_bounds.c, nx2/oot_patches.py patch_bounds_native).

- nx2/oot_patches.py puts "if (hos_bounds_80ba37a0(c, f_80ba37a0)) return;" first in f_80ba37a0 once, with its
  declaration, on the supported build only; a second run changes nothing; another function is not touched; report()
  warns when the function was not hooked once.
- host/oot_bounds.c, built as it is with the kernel over a guest window of its own, the lifted routine stood in for by
  an exact lift (the plain C kernel's answer written to x1) or a wrong one:
  - off (0 or off): the hook answers 0 and writes nothing; the stand-in is not called by the hook;
  - on (unset or 1): the call is answered with the kernel's six words at x1, its page marked, NZCV as the routine's last CMP leaves
    it (equal) when the model has a mesh and as it was when not, x0 as the routine leaves it, FPSR and every other
    register as they were; another
    float mode, FPSR.IXC clear, another function in a virtual slot, a NaN in a matrix: answered 0, nothing written;
  - check: the stand-in runs and its result stays; an exact one is counted as compared, a word that differs is a
    MISMATCH (logged once, counted); the "oot: bounds" line every 10 s with the counts.
The gate the hook uses is the lift's own RECOMP_FPX_OPEN, cut from the vendored translator (third_party/a64-kit).

python -I -B tests/test_oot_bounds.py [--cc gcc]
"""
import argparse
import contextlib
import io
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches  # noqa: E402

LIFTED = ('#include "a64.h"\n'
          "void f_80ba3700(Ctx *__restrict A64_NOESC c) {\n    /* nop/hint */\n    c->x[9] = 1;\n}\n"
          "void f_80ba37a0(Ctx *__restrict A64_NOESC c) {\n    /* nop/hint */\n    c->x[8] = 2;\nL_80ba4600:;\n    return;\n}\n"
          "void f_80ba6d80(Ctx *__restrict A64_NOESC c) {\n    c->x[8] = 3;\n}\n"
          "void f_80021ca0(Ctx *__restrict A64_NOESC c) {\n    c->x[8] = 4;\nL_800232c0:;\n    c->x[9] = 5;\n"
          "L_80023870:; A64_POLL(c);\n    c->x[9] = 6;\nL_80023890:;\n    c->x[9] = 7;\n}\n"
          "void f_800a8000(Ctx *__restrict A64_NOESC c) {\n    c->x[8] = 8;\n}\n")


def check_patches():
    out, counts, _ = oot_patches.patch_file(LIFTED, "code_hot.c", True)
    assert counts["bounds native"] == 1
    at = out.index(oot_patches.BOUNDS_NATIVE_HEAD)
    body = out[at + len(oot_patches.BOUNDS_NATIVE_HEAD):]
    assert body.startswith(oot_patches.BOUNDS_NATIVE_CALL + oot_patches.BOUNDS_NATIVE_TAG), "the hook is not the first statement"
    assert out.count("hos_bounds_80ba37a0(c, f_80ba37a0)") == 1 and out.count(oot_patches.BOUNDS_NATIVE_DECL) == 1
    assert out.index(oot_patches.BOUNDS_NATIVE_DECL) < out.index("void f_80ba3700(Ctx *__restrict A64_NOESC c) {"), "the declaration is not before the code"
    for other in ("void f_80ba3700(Ctx *__restrict A64_NOESC c) {", "void f_80ba6d80(Ctx *__restrict A64_NOESC c) {"):
        start = out.index(other)
        end = out.find("\nvoid f_", start + 1)
        assert "hos_bounds" not in out[start:end if end > 0 else len(out)], other
    again, counts2, _ = oot_patches.patch_file(out, "code_hot.c", True)
    assert again == out and counts2["bounds native"] == 1, "a second run changed the text"
    plain, counts3, _ = oot_patches.patch_file(LIFTED, "code_hot.c", False)
    assert "hos_bounds" not in plain and not counts3["bounds native"], "the hook is made on builds other than the supported one"
    print("PASS: nx2/oot_patches.py: the model box's hook once, first in f_80ba37a0, the supported build only, a second run the same")
    _, counts4, _ = oot_patches.patch_file(LIFTED.replace("f_80ba37a0", "f_80ba37a4"), "code_hot.c", True)
    log = io.StringIO()
    with contextlib.redirect_stdout(log):
        oot_patches.report(["code_hot.c"], [counts4], True)
    assert re.search(r"WARNING: the model box f_80ba37a0 was hooked 0 times", log.getvalue()), log.getvalue()
    log = io.StringIO()
    with contextlib.redirect_stdout(log):
        oot_patches.report(["code_hot.c"], [counts], True)
    assert "model box" not in log.getvalue(), log.getvalue()
    print("PASS: nx2/oot_patches.py: report() warns when the model box is not hooked once, and not when it is")
    # the rotation step: a hook after each of its three labels, once
    assert counts["bounds rot"] == 1 and out.count(oot_patches.BOUNDS_ROT_DECL) == 1
    for label, text in oot_patches.BOUNDS_ROT:
        assert re.search(r"^" + label + r":;[^\n]*\n" + re.escape(text + oot_patches.BOUNDS_NATIVE_TAG), out, re.M), label
        assert out.count(text) == 1, label
    assert again.count("hos_bounds_80021ca0_rot(c)") == 1 and counts2["bounds rot"] == 1
    assert "hos_bounds_80021ca0" not in plain and not counts3["bounds rot"]
    short, counts5, _ = oot_patches.patch_file(LIFTED.replace("L_80023890:;\n", ""), "code_hot.c", True)
    assert "hos_bounds_80021ca0" not in short and counts5["bounds rot"] == 0, "a function missing a label was patched"
    log = io.StringIO()
    with contextlib.redirect_stdout(log):
        oot_patches.report(["code_hot.c"], [counts5], True)
    assert "rotation step (f_80021ca0) was hooked 0 times" in log.getvalue(), log.getvalue()
    assert "rotation step" not in io.StringIO().getvalue()
    # the sphere merge: its splice made by patch_bounds_native when asked, and not made by patch_file while
    # BOUNDS_SPHERE_SPLICE is off (it did not beat main's form offline)
    assert ("hos_bounds_800a8000" in out) == oot_patches.BOUNDS_SPHERE_SPLICE and not counts3["bounds sphere"]
    sph, n_sph = oot_patches.patch_bounds_native(LIFTED, oot_patches.BOUNDS_SPHERE_HEAD, oot_patches.BOUNDS_SPHERE_CALL,
                                                 oot_patches.BOUNDS_SPHERE_DECL)
    at = sph.index(oot_patches.BOUNDS_SPHERE_HEAD)
    assert n_sph == 1 and sph[at + len(oot_patches.BOUNDS_SPHERE_HEAD):].startswith(oot_patches.BOUNDS_SPHERE_CALL + oot_patches.BOUNDS_NATIVE_TAG)
    assert sph.count(oot_patches.BOUNDS_SPHERE_DECL) == 1 and sph.index(oot_patches.BOUNDS_SPHERE_DECL) < at
    print("PASS: nx2/oot_patches.py: the rotation step's three hooks once each after their labels, the supported build only, "
          "a second run the same; a missing label leaves the function as lifted, with a warning")


HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef struct { uint64_t x[32]; uint8_t n, z, c, v; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; } Ctx;
typedef void (*A64Fn)(Ctx *);
#define WINDOW 0x200000ull
extern uint8_t *window, const_page[0x1000];   /* (const_page: the image's page at 0x83ca3000) */
extern uint8_t marks[WINDOW >> 12];
#ifndef GBASE
#define GBASE 0ull   /* (the window's first guest address: the test runs again with the game's heap and stack bases) */
#endif
#define A64_MEM ((uint8_t *)((uintptr_t)window - (uintptr_t)GBASE))
#define GP(a) ((void *)(A64_MEM + (uint64_t)(a)))
#define HOS_SPACE_END (1ull << 39)
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a >= 0x83ca3000ull && a < 0x83ca4000ull) return n <= 0x83ca4000ull - a ? const_page + (a - 0x83ca3000ull) : (void *)0;
    return a >= GBASE && a - GBASE < WINDOW && n <= WINDOW - (a - GBASE) ? (void *)(window + (a - GBASE)) : (void *)0;
}
void test_written(const void *p, size_t n);
#define HOS_WRITTEN(p, n) test_written((p), (n))
#define A64_MARK(a, n) test_written(GP(a), (n))
void hos_log(const char *fmt, ...);
int64_t hos_now_ns(void);
@GATE@
'''

FIXTURE = r'''
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "hos.h"
#include "oot_bounds.c"   /* (its statics: the counts are read) */
uint8_t *window, const_page[0x1000];
uint8_t marks[WINDOW >> 12];
static int64_t now_ns = 1;
static int logged_first, logged_lines;
static char last_line[2048];
int64_t hos_now_ns(void) { return now_ns; }
void test_written(const void *p, size_t n) {
    const size_t a = (size_t)((const uint8_t *)p - window);
    if ((const uint8_t *)p < window || a + n > WINDOW) { fprintf(stderr, "FAIL: a mark outside the window\n"); exit(1); }
    for (size_t q = a >> 12; q <= (a + n - 1) >> 12; q++) marks[q] = 1;
}
void hos_log(const char *fmt, ...) {
    char line[2048];
    va_list ap;
    va_start(ap, fmt), vsnprintf(line, sizeof line, fmt, ap), va_end(ap);
    if (strstr(line, "MISMATCH (the first)")) logged_first++;
    if (strstr(line, "oot: bounds (HOS_NATIVE_BOUNDS=")) logged_lines++, strcpy(last_line, line);
    printf("  log: %.300s\n", line);
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
#define W(a) (window + ((a) - GBASE))   /* (host pointer of a guest address in the window) */
#define MK(a) marks[((a) - GBASE) >> 12]
static void p64(uint64_t a, uint64_t v) { memcpy(W(a), &v, 8); }
static void p32(uint64_t a, uint32_t v) { memcpy(W(a), &v, 4); }
static void p16(uint64_t a, uint16_t v) { memcpy(W(a), &v, 2); }
#define M (GBASE + 0x1000)
#define VT (GBASE + 0x2000)
#define IDX (GBASE + 0x3000)
#define TBL (GBASE + 0x3100)
#define SHP (GBASE + 0x3400)
#define ENT (GBASE + 0x4000)
#define SREC (GBASE + 0x6000)
#define BIDX (GBASE + 0x8000)
#define BOX (GBASE + 0xa000)
#define PH (GBASE + 0xb000)
#define PAL (GBASE + 0x10000)
#define SP (GBASE + 0x1f0000)
#define OUT (SP + 0x18)

static void model(int meshes) {   /* meshes of 3 bones and of one bone, rotated and moved boxes */
    memset(window, 0, WINDOW), memset(marks, 0, sizeof marks);
    p64(M, VT), p16(M + 0x24, (uint16_t)meshes), p64(M + 0x30, IDX), p64(M + 0xf8, PH), p64(M + 0x100, ENT), p64(M + 0x158, TBL);
    p64(VT + 0x1f8, 0x835ba2e0u), p64(VT + 0x2f8, 0x835b6f90u), p64(PH + 0x20, PAL);
    for (int i = 0; i < meshes; i++) {
        const uint64_t s = SREC + 0x60 * i;
        p16(IDX + 2 * i, (uint16_t)i), p64(TBL + 8 * i, SHP + 0x20 * i), p16(SHP + 0x20 * i + 0x18, (uint16_t)i);
        p64(ENT + 0x70 * i, s), p32(s + 4, 0x10), p64(s + 0x20, BIDX + 0x80 * i), p64(s + 0x38, BOX + 0x18 * i);
        *W(s + 0x5a) = (uint8_t)(i & 1 ? 0 : 1), p16(s + 0x54, (uint16_t)i), p16(s + 0x58, 3);
        for (int j = 0; j < 3; j++) p16(BIDX + 0x80 * i + 2 * j, (uint16_t)(i + j));
        const float b[6] = {1.5f * (float)i, -2.0f, 0.25f, 3.0f, 4.5f + (float)i, 0.75f};
        memcpy(W(BOX) + 0x18 * i, b, 24);
    }
    for (int j = 0; j < 16; j++) {
        const float c = 0.6f + 0.01f * (float)j, s = 0.8f;
        const float m[16] = {c, s, 0, 0, -s, c, 0, 0, 0, 0, 1.25f, 0, 100.0f + (float)j, -35.5f, 7.0f * (float)j, 1};
        memcpy(W(PAL) + 64 * j, m, 64);
    }
    for (int k = 0; k < 6; k++) p32(OUT + 4 * k, 0xdeadbeefu);
}
static Ctx ctx0(void) {
    Ctx c;
    memset(&c, 0, sizeof c);
    for (int r = 0; r < 31; r++) c.x[r] = 0x1111ull * (uint64_t)r;
    for (int r = 0; r < 32; r++) c.vreg[r][0] = 0x2222ull * (uint64_t)r, c.vreg[r][1] = ~c.vreg[r][0];
    c.x[0] = M, c.x[1] = OUT, c.x[2] = 0, c.x[31] = SP, c.fpsr = 0x10, c.n = 1, c.z = 0, c.c = 0, c.v = 1;
    return c;
}
static uint32_t want[6];
static uint64_t want_x0;
static int want_of(void) {   /* the plain C kernel's answer (nothing written) */
    BoundsBox b;
    memset(&b, 0, sizeof b);
    b.mem = A64_MEM, b.end = HOS_SPACE_END, b.model = M, b.out = OUT, b.sp = SP;
    const int ok = bounds_model_box_80ba37a0_scalar(&b);
    memcpy(want, b.box, 24);
    want_x0 = b.x0;
    return ok;
}

/* the stand-in for the lifted routine: an exact lift, or one word off */
static int lifted_calls, lifted_bad;
static void lifted(Ctx *c) {
    lifted_calls++;
    CHECK(want_of());
    uint32_t w[6];
    memcpy(w, want, 24);
    if (lifted_bad) w[4] ^= 1;
    memcpy(W(c->x[1]), w, 24);
    c->n = 0, c->z = 1, c->c = 1, c->v = 0;
    for (int r = 1; r < 19; r++) c->x[r] = 0x5555;   /* (the caller-saved registers: dead after the call) */
    c->x[0] = want_x0;
}

static void same_regs(const Ctx *a, const Ctx *b) {
    for (int r = 0; r < 32; r++) CHECK(a->x[r] == b->x[r]);
    CHECK(!memcmp(a->vreg, b->vreg, sizeof a->vreg));
    CHECK(a->fpsr == b->fpsr && a->fpcr == b->fpcr);
}

static void test_off(void) {
    model(4);
    Ctx c = ctx0(), c0 = c;
    CHECK(hos_bounds_80ba37a0(&c, lifted) == 0);
    same_regs(&c, &c0);
    CHECK(c.n == 1 && c.v == 1 && lifted_calls == 0 && !MK(OUT));
    for (int k = 0; k < 6; k++) CHECK(*(uint32_t *)(W(OUT) + 4 * k) == 0xdeadbeefu);
    printf("PASS: off: the hook answers 0 and writes nothing\n");
}

static void test_on(void) {
    model(4);
    CHECK(want_of());
    Ctx c = ctx0(), c0 = c;
    CHECK(hos_bounds_80ba37a0(&c, lifted) == 1);
    CHECK(!memcmp(W(OUT), want, 24) && MK(OUT) && lifted_calls == 0);
    CHECK(c.x[0] == want_x0 && want_x0 == SP - 0x180);   /* (mesh 3, the last, transformed a box) */
    c.x[0] = c0.x[0];
    same_regs(&c, &c0);
    CHECK(c.n == 0 && c.z == 1 && c.c == 1 && c.v == 0);
    CHECK(want[0] != 0x7f7fffffu && want[3] != 0xff7fffffu);   /* (a box was found) */
    model(0);
    c = ctx0(), c0 = c;
    CHECK(hos_bounds_80ba37a0(&c, lifted) == 1);
    CHECK(c.n == 1 && c.z == 0 && c.c == 0 && c.v == 1 && c.x[0] == M);   /* (no mesh: NZCV and x0 as at entry) */
    const uint32_t empty[6] = {0x7f7fffffu, 0x7f7fffffu, 0x7f7fffffu, 0xff7fffffu, 0xff7fffffu, 0xff7fffffu};
    CHECK(!memcmp(W(OUT), empty, 24));
    /* declines: nothing written, every register as it was */
    for (int k = 0; k < 5; k++) {
        model(4);
        c = ctx0();
        if (k == 0) c.fpcr = 1u << 25;   /* DN */
        if (k == 1) c.fpsr = 0;          /* IXC clear */
        if (k == 2) p64(VT + 0x2f8, 0x80021a00u);
        if (k == 3) p32(PAL + 64 + 8, 0x7fc00000u);   /* a NaN in bone 1's matrix */
        if (k == 4) c.x[1] = M + 0x2d0;   /* the output box over the model's offset */
        c0 = c;
        CHECK(hos_bounds_80ba37a0(&c, lifted) == 0);
        same_regs(&c, &c0);
        CHECK(c.n == 1 && c.v == 1 && !MK(OUT));
        if (k != 4) for (int w = 0; w < 6; w++) CHECK(*(uint32_t *)(W(OUT) + 4 * w) == 0xdeadbeefu);
    }
    printf("PASS: on: the kernel's six words at x1, marked, NZCV as the routine leaves it; declines write nothing\n");
}

static void test_check(void) {
    model(4);
    Ctx c = ctx0();
    lifted_bad = 0;
    CHECK(hos_bounds_80ba37a0(&c, lifted) == 1 && lifted_calls == 1);
    CHECK(!memcmp(W(OUT), want, 24));
    model(4);
    c = ctx0();
    lifted_bad = 1;
    CHECK(hos_bounds_80ba37a0(&c, lifted) == 1 && lifted_calls == 2);
    model(4);
    c = ctx0();
    lifted_bad = 0;
    CHECK(hos_bounds_80ba37a0(&c, lifted) == 1 && lifted_calls == 3);
    CHECK(logged_first == 1);
    model(4);
    c = ctx0();
    c.fpsr = 0;   /* declined: the lifted routine runs from the splice, not from the hook */
    CHECK(hos_bounds_80ba37a0(&c, lifted) == 0 && lifted_calls == 3);
    printf("PASS: check: the lifted result stays; an exact lift is compared, a word off is a MISMATCH, logged once\n");
}

static void test_log(void) {
    bounds_flush();
    now_ns += 11000000000LL;
    bounds_flush();
    CHECK(logged_lines == 1);
    CHECK(strstr(last_line, "model box f_80ba37a0: calls "));
    printf("PASS: the oot: bounds line after 10 s: %s\n", last_line);
}

/* ---- the rotation step: the state at L_800232c0 (A = the identity, B = a quarter turn about z) ---- */
#define RSP (GBASE + 0x1e0000)
#define RX24 (GBASE + 0x1d0000)
static Ctx rot_ctx(void) {
    Ctx c = ctx0();
    static const int ra[9] = {0, 1, 2, 3, 4, 5, 6, 7, 16}, rb[9] = {19, 20, 21, 22, 23, 15, 13, 14, 12};
    const float a[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, b[9] = {0, -1, 0, 1, 0, 0, 0, 0, 1};
    for (int k = 0; k < 9; k++) {
        uint32_t u;
        memcpy(&u, &a[k], 4), c.vreg[ra[k]][0] = (c.vreg[ra[k]][0] & ~0xffffffffull) | u;
        memcpy(&u, &b[k], 4), c.vreg[rb[k]][0] = (c.vreg[rb[k]][0] & ~0xffffffffull) | u;
    }
    c.x[9] = 0, c.x[24] = RX24, c.x[31] = RSP;
    p32(RX24 + 0xdc, 0x3f000000u), p32(RSP + 0x10c, 0x44444444u);
    for (int k = 0; k < 0x24; k += 4) p32(RSP + 0xe8 + k, 0xdeadbeefu);
    return c;
}
static void rot_consts(void) {   /* the image's constants (eps, 2 pi) on the test's page at 0x83ca3000 */
    const double e = 6.717876107565926e-140, t = 6.283185307179586;
    memcpy(const_page + 0x340, &e, 8), memcpy(const_page + 0x5b8, &t, 8);
}
static Ctx rot_want;
static void rot_expect(void) {   /* the kernel's own answer applied to a copy: what the lifted code must leave */
    Ctx c = rot_ctx();
    BoundsRot b;
    memset(&b, 0, sizeof b);
    for (int k = 0; k < 32; k++) b.s[k] = (uint32_t)c.vreg[k][0];
    b.x24_dc = 0x3f000000u, b.sp_10c = 0x44444444u;
    memcpy(&b.eps, const_page + 0x340, 8), memcpy(&b.two_pi, const_page + 0x5b8, 8);
    CHECK(bounds_rot_80021ca0(&b) == 1);
    rot_registers(&c, &b);
    rot_want = c;
}
static int rot_stored(void) {   /* (the registers' words, without rot_ctx's writes) */
    Ctx c = ctx0();
    return *(uint32_t *)(W(RSP) + 0x104) == (uint32_t)c.vreg[8][0] &&
           *(uint32_t *)(W(RSP) + 0xe8) == (uint32_t)c.vreg[11][0] && *(uint32_t *)(W(RSP) + 0xec) == (uint32_t)c.vreg[10][0];
}
static void test_rot_on(void) {
    rot_consts(), rot_expect();
    Ctx c = rot_ctx();
    CHECK(hos_bounds_80021ca0_rot(&c) == 1);
    CHECK(!memcmp(c.x, rot_want.x, sizeof c.x) && !memcmp(c.vreg, rot_want.vreg, sizeof c.vreg) && c.fpsr == 0x10);
    CHECK(c.n == rot_want.n && c.z == rot_want.z && c.c == rot_want.c && c.v == rot_want.v && rot_stored());
    hos_bounds_80021ca0_rot_exit(&c, 1);   /* (the exit hook after the label: nothing pending outside check mode) */
    c = rot_ctx(), c.fpsr = 0;
    const Ctx c0 = c;
    CHECK(hos_bounds_80021ca0_rot(&c) == 0 && !memcmp(&c, &c0, sizeof c) && !rot_stored());
    c = rot_ctx(), c.x[9] = 1;   /* (the game's NaN flag: its error report) */
    CHECK(hos_bounds_80021ca0_rot(&c) == 0 && !rot_stored());
    printf("PASS: on: the rotation step answered with every register and the three stored words; declines write nothing\n");
}
/* ---- the sphere merge f_800a8000 ---- */
#define SA (GBASE + 0x5000)
#define SB (GBASE + 0x5100)
static void sphere_setup(float rb) {
    const float a[5] = {10, 20, 30, 0, 5}, b[5] = {14, 20, 33, 0, 0};
    memcpy(W(SA), a, 20), memcpy(W(SB), b, 20);
    memcpy(W(SB) + 16, &rb, 4);
}
static Ctx sphere_ctx(void) { Ctx c = ctx0(); c.x[0] = SA, c.x[1] = SA, c.x[2] = SB; return c; }
static uint8_t sphere_want[0x200];
static Ctx sphere_want_ctx;
static int sphere_lifted_calls, sphere_lifted_bad;
static void sphere_expect(void) {   /* the kernel on a copy of the window's spheres */
    static uint8_t copy[WINDOW];
    memcpy(copy, window, WINDOW);
    BoundsSphere b;
    memset(&b, 0, sizeof b);
    b.mem = (uint8_t *)((uintptr_t)copy - (uintptr_t)GBASE), b.x0 = SA, b.x1 = SA, b.x2 = SB;
    CHECK(bounds_sphere_800a8000(&b) == 1);
    memcpy(sphere_want, copy + (SA - GBASE), sizeof sphere_want);
    sphere_want_ctx = sphere_ctx();
    sphere_registers(&sphere_want_ctx, &b);
}
static void sphere_lifted(Ctx *c) {   /* the stand-in for the lifted routine: the game's result, or a byte off */
    sphere_lifted_calls++;
    memcpy(W(SA), sphere_want, sizeof sphere_want);
    if (sphere_lifted_bad) *W(SA + 3) ^= 1;
    for (int k = 0; k < 32; k++) c->vreg[k][0] = sphere_want_ctx.vreg[k][0], c->vreg[k][1] = sphere_want_ctx.vreg[k][1];
    c->x[8] = sphere_want_ctx.x[8], c->x[9] = sphere_want_ctx.x[9], c->x[10] = sphere_want_ctx.x[10];
}
static void test_sphere_on(void) {
    for (int k = 0; k < 2; k++) {   /* 0: merged (5^2 apart, radii 5 and 2), 1: B inside A (radius 0.5, 5 apart: no, 9 big) */
        sphere_setup(k ? 20.0f : 2.0f), sphere_expect();
        Ctx c = sphere_ctx();
        CHECK(hos_bounds_800a8000(&c, sphere_lifted) == 1 && sphere_lifted_calls == 0);
        CHECK(!memcmp(W(SA), sphere_want, sizeof sphere_want) && !memcmp(c.vreg, sphere_want_ctx.vreg, sizeof c.vreg));
        CHECK(c.x[8] == sphere_want_ctx.x[8] && c.x[9] == sphere_want_ctx.x[9] && c.x[10] == sphere_want_ctx.x[10] && MK(SA));
    }
    sphere_setup(2.0f);
    Ctx c = sphere_ctx();
    c.fpsr = 0;
    const Ctx c0 = c;
    uint8_t before[0x200];
    memcpy(before, W(SA), sizeof before);
    CHECK(hos_bounds_800a8000(&c, sphere_lifted) == 0 && !memcmp(&c, &c0, sizeof c) && !memcmp(before, W(SA), sizeof before));
    printf("PASS: on: the sphere merge, both paths (merged, the larger copied), memory and registers; a decline writes nothing\n");
}
static void test_sphere_check(void) {
    for (int k = 0; k < 2; k++) {
        sphere_setup(2.0f), sphere_expect();
        Ctx c = sphere_ctx();
        sphere_lifted_bad = k;
        CHECK(hos_bounds_800a8000(&c, sphere_lifted) == 1 && sphere_lifted_calls == k + 1);
    }
    sphere_lifted_bad = 0;
    printf("PASS: check: the sphere merge compared with the lifted routine (kept); a byte off is a MISMATCH\n");
}

static void test_rot_check(void) {
    rot_consts(), rot_expect();
    for (int k = 0; k < 2; k++) {
        Ctx c = rot_ctx();
        CHECK(hos_bounds_80021ca0_rot(&c) == 0 && !rot_stored());   /* (the lifted code runs) */
        c = rot_want;   /* the stand-in for the lifted stretch: the game's state, or one register off */
        if (k) c.vreg[9][0] ^= 1;
        p32(RSP + 0x104, (uint32_t)ctx0().vreg[8][0]), p32(RSP + 0xe8, (uint32_t)ctx0().vreg[11][0]);
        p32(RSP + 0xec, (uint32_t)ctx0().vreg[10][0]);
        hos_bounds_80021ca0_rot_exit(&c, 1);
    }
    printf("PASS: check: the rotation step compared at its exit; a register off is a MISMATCH\n");
}

int main(int argc, char **argv) {
    window = (uint8_t *)calloc(1, WINDOW);
    const char *mode = argc > 1 ? argv[1] : "off";
    if (!strcmp(mode, "off")) {
        test_off();
        Ctx c = rot_ctx(), c0 = c;
        CHECK(hos_bounds_80021ca0_rot(&c) == 0 && !memcmp(&c, &c0, sizeof c));
    } else if (!strcmp(mode, "on")) {
        test_on();
        test_rot_on();
        test_sphere_on();
        test_log();
        CHECK(strstr(last_line, "native 2") && strstr(last_line, "FPCR/FPSR 2") && strstr(last_line, "virtual 1") &&
              strstr(last_line, "float 1") && strstr(last_line, "alias 1"));
        CHECK(strstr(last_line, "rotation step f_80021ca0: calls 3 (native 1, lifted 2: FPCR/FPSR 1, float 0, path 1, range 0)"));
        /* (no call declined for range, wherever the guest window's addresses are: the game's heap is above 4 GB) */
        CHECK(strstr(last_line, "(native 2, lifted 5: FPCR/FPSR 2, range 0,") &&
              strstr(last_line, "sphere merge f_800a8000: calls 3 (native 2, lifted 1: FPCR/FPSR 1, float 0, range 0, apart 0)"));
    } else {
        test_check();
        test_rot_check();
        test_sphere_check();
        test_log();
        CHECK(strstr(last_line, "compared 3, MISMATCHES 1"));
        CHECK(strstr(last_line, "compared 2, lift's flags 0, MISMATCHES 1"));
        CHECK(strstr(last_line, "sphere merge f_800a8000: calls 2 (native 2, lifted 0: FPCR/FPSR 0, float 0, range 0, apart 0), compared 2, MISMATCHES 1"));
    }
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
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    check_patches()
    cc = shutil.which(a.cc) or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        print("SKIP: no C compiler")
        return
    with tempfile.TemporaryDirectory(prefix="oot-bounds-") as tmp:
        tmp = Path(tmp)
        (tmp / "hos.h").write_text(HOS_H.replace("@GATE@", gate()), encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        # (beside the stand-in hos.h: an include in quotes looks in the including file's folder first)
        for f in ("oot_bounds.c", "bounds_kernels.h", "bounds_kernels.c", "bounds_rot.c", "bounds_sphere.c"):
            (tmp / f).write_text((ROOT / "host" / f).read_text(encoding="utf-8"), encoding="utf-8")
        native = ["-march=native"] if subprocess.run([cc, "-march=native", "-x", "c", "-c", "-o", os.devnull, "-"], input="int x;\n",
                                                     capture_output=True, text=True).returncode == 0 else []
        # the guest window at 0, at the game's heap base (HOS_HEAP_BASE, 64 GB) and just below the top of the 39-bit window
        # where the threads' stacks are (regions are handed out top-down from HOS_SPACE_END): every hook must answer the
        # same calls at each (the on and check lines name every decline: a call declined for "range" fails them)
        for base in ("0ull", "0x1000000000ull", "0x7ffe000000ull"):
            exe = tmp / ("fixture_%s%s" % (base[:-3], ".exe" if os.name == "nt" else ""))
            # (oot_bounds.c is built inside the fixture: -include longshot_env.h as the build's host files get env_on)
            subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-ffp-contract=off",
                            "-DGBASE=" + base, "-include", str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h"),
                            "-I", str(tmp)] + native +
                           [str(tmp / "fixture.c"), str(tmp / "bounds_kernels.c"), str(tmp / "bounds_rot.c"),
                            str(tmp / "bounds_sphere.c"), "-o", str(exe)], check=True)
            env = {k: v for k, v in os.environ.items() if k != "HOS_NATIVE_BOUNDS"}
            for mode, value in (("on", None), ("off", "0"), ("off", "off"), ("on", "1"), ("check", "check")):
                run_env = dict(env) if value is None else dict(env, HOS_NATIVE_BOUNDS=value)
                r = subprocess.run([str(exe), mode], env=run_env, capture_output=True, text=True)
                print("\n".join("[guest base %s] %s" % (base[:-3], line) for line in r.stdout.splitlines() if line.startswith("PASS")))
                if r.returncode:
                    raise SystemExit("FAIL (guest base %s, HOS_NATIVE_BOUNDS=%s):\n%s%s" % (base[:-3], value, r.stdout, r.stderr))


if __name__ == "__main__":
    main()
