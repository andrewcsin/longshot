"""HOS_NATIVE_CROWD: the collision avoidance routines' hooks (host/oot_crowd.c, host/crowd_kernels.c,
nx2/oot_patches.py patch_crowd_native).

- nx2/oot_patches.py puts the capsule routine's hook (f_820e2520) and the neighbour routine's (f_820e1d60) first in their
  functions once, and f_820e3140's loop hooks after its head and exit labels once, with their declarations once, on the
  supported build only; a second run changes nothing; without the function report() names it.
- host/oot_crowd.c with host/crowd_kernels.c, built as they are over a guest window of their own (and the page of the
  constants' pointer at 0x84ca4680), the lifted routines stood in for by the kernels' own answers (an exact lift) or a
  wrong one, on made-up townspeople and capsules of every kind (behind, beside, inside, beyond an end, thin) and pairs of
  townspeople (apart, overlapping, a zero weight, the neighbour first by priority), and f_820e3140's loop entered at its
  head (no monitor stream, a stream that is off; declined with the stream on, no monitor yet, not the first entry):
  - off (0 or off): the hook answers 0, writes nothing, calls nothing;
  - on (unset or 1): a call is answered with the kernel's bytes (its answer into a buffer says what they are), x0, NZCV, FPSR ORed,
    the pages written marked; which buffers a call writes follows the geometry (none when the character is behind the
    capsule or s0 is 0, the score table, the accumulator too when the character is inside); MXCSR is as it was;
    another float mode, FPSR.IXC clear, a zero-length capsule, memory past the window, a score table over the
    candidates' bytes, a tiny value under FZ, a NaN that would be stored: left to the lifted code, nothing written;
  - guest memory: with s0 == 0 or the neighbour's weight 0 only the one range the routine reads is read (every other
    pointer, cell and the stack argument on a page without access: a read there faults); a cell, a table or the
    accumulator on a page nothing mapped, or a table to store into in the image: left to the lifted code (range),
    nothing read there, nothing written;
  - check: the lifted code runs and stays; an exact lift counts as compared, a byte or x0 that differs is a MISMATCH
    (logged once, counted), an NZCV difference alone is the lift's (counted apart); the "oot: crowd" line every 10 s.
- The fixture's answers built twice (for this CPU and for plain x86-64: the AVX and SSE2 forms of the compares) are the
  same bytes.
The gate the hook uses is the lift's own RECOMP_FPX_OPEN, cut from the vendored translator (third_party/a64-kit).
Exactness against the game's own routine is proved offline (Unicorn), not here: nothing made from the game is in this
repository.

python -I -B tests/test_oot_crowd.py [--cc clang]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "clang"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches  # noqa: E402

HOOK = "    if (hos_crowd_820e2520(c, f_820e2520)) return;"
DECL = "extern int hos_crowd_820e2520(Ctx *A64_NOESC c, A64Fn lifted);\n"
HOOK2 = "    if (hos_crowd_820e1d60(c, f_820e1d60)) return;"
DECL2 = "extern int hos_crowd_820e1d60(Ctx *A64_NOESC c, A64Fn lifted);\n"


def lifted_text(with_fn=True):
    body = ("void f_820e2520(Ctx *__restrict A64_NOESC c) {\n    /* nop/hint */\n    c->x[0] = 0;\nL_820e2be8:;\n}\n"
            if with_fn else "") + "void f_820e1d60(Ctx *__restrict A64_NOESC c) {\n    c->x[0] = 1;\n}\n" + loop_fn()
    return '#include "a64.h"\n' + "void f_820e2350(Ctx *__restrict A64_NOESC c) {\n    c->x[1] = 1;\n}\n" + body


def loop_fn(head=True):
    """f_820e3140 as far as the patch reads it: its loop's head and exit labels (the head's line with the lift's poll)"""
    return ("void f_820e3140(Ctx *__restrict A64_NOESC c) {\n    c->x[26] = 0;\n    goto L_820e33d4;\nL_820e338c:;\n"
            "    c->x[26] += 1;\n" + ("L_820e33d4:; A64_POLL(c);\n" if head else "") + "    if (c->x[26] != 32) goto L_820e338c;\n"
            "L_820e35d4:;\n    c->x[0] = 2;\n}\n")


def check_patches():
    import contextlib
    import io
    text = lifted_text()
    out, counts, _ = oot_patches.patch_file(text, "code_026.c", True)
    fn = out[out.index("void f_820e2520(Ctx *__restrict A64_NOESC c) {"):]
    assert fn.split("\n")[1] == HOOK + oot_patches.CROWD_NATIVE_TAG.rstrip("\n"), "the hook is not first in f_820e2520"
    assert out.count(HOOK) == 1 and out.count(DECL) == 1, "the hook or its declaration is not there once"
    assert counts["crowd native 820e2520"] == 1
    fn2 = out[out.index("void f_820e1d60(Ctx *__restrict A64_NOESC c) {"):]
    assert fn2.split("\n")[1] == HOOK2 + oot_patches.CROWD_NATIVE_TAG.rstrip("\n"), "the hook is not first in f_820e1d60"
    assert out.count(HOOK2) == 1 and out.count(DECL2) == 1 and counts["crowd native 820e1d60"] == 1
    fn3 = out[out.index("void f_820e3140(Ctx *__restrict A64_NOESC c) {"):]
    lines = fn3.split("\n")
    i = lines.index("L_820e33d4:; A64_POLL(c);")
    assert lines[i + 1].startswith("    if (c->x[26] == 0 && hos_crowd_820e3140(c)) { A64_POLL(c); goto L_820e35d4; }"), lines[i + 1]
    i = lines.index("L_820e35d4:;")
    assert lines[i + 1].startswith("    hos_crowd_820e3140_exit(c);"), lines[i + 1]
    assert out.count("hos_crowd_820e3140(c)") == 1 and out.count("extern int hos_crowd_820e3140(Ctx *A64_NOESC c);") == 1
    assert counts["crowd native 820e3140"] == 1
    import contextlib as _cl
    import io as _io
    broken = text.replace("L_820e33d4:; A64_POLL(c);\n", "")
    out_b, counts_b, _ = oot_patches.patch_file(broken, "code_026.c", True)
    assert "hos_crowd_820e3140" not in out_b and not counts_b["crowd native 820e3140"], "hooked without its head label"
    buf = _io.StringIO()
    with _cl.redirect_stdout(buf):
        oot_patches.report(["code_026.c"], [counts_b], True)
    assert "f_820e3140 was hooked 0 times" in buf.getvalue(), buf.getvalue()
    assert "c->x[1] = 1;" in out and out.index(DECL) < out.index("void f_820e2350(Ctx *__restrict A64_NOESC c) {"), "other code moved"
    again, counts2, _ = oot_patches.patch_file(out, "code_026.c", True)
    assert again == out and counts2["crowd native 820e2520"] == 1, "a second run changed the file"
    plain, counts3, _ = oot_patches.patch_file(text, "code_026.c", False)
    assert HOOK not in plain and not counts3["crowd native 820e2520"], "hooked in a build that is not the supported one"
    print("PASS: nx2/oot_patches.py: the hooks first in f_820e2520 and f_820e1d60, and at f_820e3140's loop head and exit, "
          "once, declared once; idempotent; the supported build only; a loop whose head label is missing left as lifted "
          "and named")
    _, c_none, _ = oot_patches.patch_file(lifted_text(False), "code_026.c", True)
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        oot_patches.report(["code_026.c"], [c_none], True)
    assert "f_820e2520 was hooked 0 times" in buf.getvalue() and "f_820e1d60" not in buf.getvalue(), buf.getvalue()
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        oot_patches.report(["code_026.c"], [counts], True)
    assert "f_820e2520" not in buf.getvalue()
    print("PASS: nx2/oot_patches.py: report() names the routine when it is not hooked once")


HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef struct { uint64_t x[32]; uint8_t n, z, c, v; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; } Ctx;
typedef void (*A64Fn)(Ctx *);
#define WINDOW 0x400000ull   /* (4 MB of guest memory, and the page of the constants' pointer at 0x84ca4000) */
#define TABLE_PAGE 0x84ca4000ull
#define CONST_PAGE 0x83eb0000ull   /* (f_820e1d60 reads two of its constants by address) */
#define GUARD 0x200000ull   /* a page of the window nothing mapped: no access, a read there faults */
#define IMG 0x300000ull     /* a page of the window the fixture calls the image: mapped, but not for stores */
enum { HOS_MEM_IMAGE = 1, HOS_MEM_SYSTEM, HOS_MEM_HEAP, HOS_MEM_REGION };
int hos_mem_region(uint64_t addr, uint64_t size);
extern uint8_t *window, table_page[0x1000], const_page[0x1000];
extern uint8_t marks[WINDOW >> 12];
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a >= TABLE_PAGE && a < TABLE_PAGE + 0x1000) return n <= TABLE_PAGE + 0x1000 - a ? table_page + (a - TABLE_PAGE) : (void *)0;
    if (a >= CONST_PAGE && a < CONST_PAGE + 0x1000) return n <= CONST_PAGE + 0x1000 - a ? const_page + (a - CONST_PAGE) : (void *)0;
    return a < WINDOW && n <= WINDOW - a ? (void *)(window + a) : (void *)0;
}
void test_written(const void *p, size_t n);
#define GP(a) hos_guest_range((a), 1)
#define A64_MARK(a, n) test_written(GP(a), (n))
static inline void hos_guest_copy(uint64_t a, const void *src, uint64_t n) {
    void *const p = hos_guest_range(a, n);
    memcpy(p, src, (size_t)n);
    test_written(p, (size_t)n);
}
void hos_log(const char *fmt, ...);
int64_t hos_now_ns(void);
@GATE@
'''

FIXTURE = r'''
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <xmmintrin.h>
#include "hos.h"
#include "oot_crowd.c"   /* (its statics: the counts are read) */
uint8_t *window, table_page[0x1000], const_page[0x1000];
uint8_t marks[WINDOW >> 12];
static int64_t now_ns = 1;
static int logged_first, logged_lines;
static char last_line[2048];
int64_t hos_now_ns(void) { return now_ns; }
/* the window's map: the two constant pages and IMG are the image, GUARD is not mapped, the rest is the heap */
static long mem_asks;
int hos_mem_region(uint64_t a, uint64_t n) {
    mem_asks++;
    if (!n || a + n < a || !hos_guest_range(a, n)) return 0;
    if (a >= CONST_PAGE) return HOS_MEM_IMAGE;   /* (the constants' pages) */
    if (a < GUARD + 0x1000 && GUARD < a + n) return 0;
    if (a >= IMG && a + n <= IMG + 0x1000) return HOS_MEM_IMAGE;
    return HOS_MEM_HEAP;
}
#ifdef _WIN32
__declspec(dllimport) void *__stdcall VirtualAlloc(void *, size_t, unsigned long, unsigned long);
__declspec(dllimport) int __stdcall VirtualProtect(void *, size_t, unsigned long, unsigned long *);
#else
#include <sys/mman.h>
#endif
/* the window, its GUARD page without access (a read there ends the test with a fault) */
static uint8_t *window_alloc(void) {
#ifdef _WIN32
    uint8_t *w = (uint8_t *)VirtualAlloc(NULL, WINDOW, 0x3000 /* MEM_COMMIT | MEM_RESERVE */, 0x04 /* PAGE_READWRITE */);
    unsigned long old;
    if (!w || !VirtualProtect(w + GUARD, 0x1000, 0x01 /* PAGE_NOACCESS */, &old)) { fprintf(stderr, "FAIL: no window\n"); exit(1); }
#else
    uint8_t *w = (uint8_t *)mmap(NULL, WINDOW, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (w == MAP_FAILED || mprotect(w + GUARD, 0x1000, PROT_NONE)) { fprintf(stderr, "FAIL: no window\n"); exit(1); }
#endif
    return w;
}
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
    if (strstr(line, "oot: crowd (HOS_NATIVE_CROWD=")) logged_lines++, strcpy(last_line, line);
    printf("  log: %.300s\n", line);
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
static void putf(uint64_t a, float f) { memcpy(window + a, &f, 4); }
static void put64(uint64_t a, uint64_t v) { memcpy(window + a, &v, 8); }

/* the call's places in the window: the frame block (x5), its byte table, the score table and its cell (x6), the
   character and the capsule (x0..x3), the pair at x4, the accumulator and its cell at SP */
enum { S5 = 0x1000, CELL = 0x1100, P0 = 0x1200, ACC = 0x1300, TB = 0x2000, BT = 0x3000, CONST = 0x5000, SP = 0x100000 };

static uint32_t rng = 12345;
static float rnd(float lo, float hi) { rng = rng * 1664525u + 1013904223u; return lo + (hi - lo) * (float)(rng >> 8) / 16777216.0f; }

enum { K_BEHIND, K_FAR, K_THIN, K_MID, K_END, K_S0, K_KINDS };
static void setup(int kind) {
    memset(window, 0, 0x110000), memset(table_page, 0, sizeof table_page), memset(marks, 0, sizeof marks);
    const uint64_t cst = CONST;
    memcpy(table_page + 0x680, &cst, 8);   /* [0x84ca4680]: the constants */
    for (int q = 0; q < 4; q++) putf(CONST + 0x40 + 4 * q, -1.0f), putf(CONST + 0x60 + 4 * q, 1.0f);
    putf(CONST + 0x1e0, 1.0f / 127.0f), putf(CONST + 0x1e4, 1.0f / 127.0f);
    for (int q = 0; q < 4; q++) putf(CONST + 0x250 + 4 * q, 3.4e38f);
    putf(CONST + 0x2a0, -3.4e38f), putf(CONST + 0x2a4, -3.4e38f);
    memset(const_page, 0, sizeof const_page);
    for (int q = 0; q < 4; q++) { const float m1 = -1.0f; memcpy(const_page + 0xa10 + 4 * q, &m1, 4); }
    { const float s = 1.0f / 127.0f; memcpy(const_page + 0xbb0, &s, 4), memcpy(const_page + 0xbb4, &s, 4); }
    put64(S5, BT);
    putf(S5 + 0x10, 1.0f), putf(S5 + 0x28, 1.0f);   /* the plane's axes: x and z */
    for (int i = 0; i < 8; i++) putf(S5 + 0x30 + 4 * i, rnd(-1, 1));
    putf(S5 + 0x50, kind == K_S0 ? 0.0f : 1.0f), putf(S5 + 0x54, 1.0f);
    for (int i = 0; i < 256; i++) rng = rng * 1664525u + 1013904223u, window[BT + 8 + i] = (uint8_t)(rng >> 24);
    for (int i = 0; i < 128; i++) putf(TB + 4 * i, i % 3 ? 3.4e38f : rnd(0.5f, 20));
    put64(CELL, TB), put64(SP, ACC);
    for (int i = 0; i < 4; i++) putf(ACC + 4 * i, rnd(-1, 1));
    putf(P0 + 0x40, 1.0f), putf(P0 + 0x44, 1.0f);
    /* a capsule from (10, 0, 10) to (14, 0, 10), radius 0.6; the character placed by kind */
    const float ax = 10, az = 10, len = 4, r = kind == K_THIN ? 5e-5f : 0.6f;
    putf(P0 + 0x10, ax), putf(P0 + 0x18, az), putf(P0 + 0x20, ax + len), putf(P0 + 0x28, az);
    putf(P0 + 0x30, r), putf(P0 + 0x34, r);
    float px = ax + rnd(0.5f, 3.5f), pz = az;
    switch (kind) {
    case K_BEHIND: pz = az - rnd(1.0f, 3.0f); break;     /* (the cross product's sign: behind the capsule's line) */
    case K_FAR: case K_S0: pz = az + rnd(1.0f, 3.0f); break;
    case K_THIN: pz = az + rnd(0.5f, 2.0f); break;
    case K_MID: pz = az + rnd(-0.5f, 0.5f); break;
    case K_END: px = ax + len + rnd(0.7f, 0.9f), pz = az + rnd(0.0f, 0.1f); break;
    }
    putf(P0, px), putf(P0 + 8, pz);
}
static Ctx ctx0(void) {
    Ctx c;
    memset(&c, 0, sizeof c);
    c.fpsr = 0x10;
    for (int r = 0; r < 31; r++) c.x[r] = 0x1111ull * (uint64_t)r;
    c.x[0] = P0, c.x[1] = P0 + 0x10, c.x[2] = P0 + 0x20, c.x[3] = P0 + 0x30, c.x[4] = P0 + 0x40, c.x[5] = S5, c.x[6] = CELL;
    c.x[31] = SP;
    return c;
}

/* the stand-in for the lifted routine: the kernel's own answer stored (an exact lift), or with a fault */
static int lifted_calls, lift_fault;
static void lifted(Ctx *c) {
    lifted_calls++;
    CrowdOut o;
    int why;
    if (!crowd_capsule_820e2520(c->x, c->x[31], (int)(c->fpcr >> 24 & 1), crowd_range, &o, &why)) return;
    if (o.acc_w) memcpy(window + o.acc_at, o.acc, 16);
    if (o.table_w) memcpy(window + o.table_at, o.table, 512), window[o.table_at + 77] ^= (uint8_t)(lift_fault == 1);
    c->x[0] = o.w0 ^ (uint64_t)(lift_fault == 2);
    c->fpsr |= o.fpsr_or;
    c->n = (uint8_t)(o.nzcv >> 3 & 1), c->z = (uint8_t)((o.nzcv >> 2 & 1) ^ (lift_fault == 3)), c->c = (uint8_t)(o.nzcv >> 1 & 1);
    c->v = (uint8_t)(o.nzcv & 1);
}
static uint8_t snap[0x110000];
static int changed(void) { return memcmp(snap, window, sizeof snap) != 0; }

/* ---- f_820e1d60: a character and one neighbour; the candidate block is the capsule calls' (S5) ---- */
enum { AG0 = 0x6000, AG1 = 0x6100, UPV = 0x6200, X4P = 0x6210, X5P = 0x6218, CELL7 = 0x6220, PEN = 0x4000 };
enum { AG_APART, AG_OVERLAP, AG_W0, AG_PRIO, AG_KINDS };
static void setup_agent(int kind) {
    setup(K_FAR);
    memset(window + AG0, 0, 0x300);
    putf(UPV + 4, 1.0f);
    const float d = kind == AG_OVERLAP ? rnd(0.1f, 0.9f) : rnd(1.2f, 5.0f);
    putf(AG0 + 0x30, 10.0f), putf(AG0 + 0x38, 10.0f), putf(AG1 + 0x30, 10.0f + d), putf(AG1 + 0x38, 10.0f + rnd(-0.2f, 0.2f));
    putf(AG0 + 0x40, rnd(0.5f, 2.0f)), putf(AG0 + 0x48, rnd(-0.5f, 0.5f)), putf(AG1 + 0x40, -rnd(0.5f, 2.0f));
    putf(AG0 + 0xa0, 0.5f), putf(AG1 + 0xa0, 0.5f);
    putf(AG1 + 0xd8, kind == AG_W0 ? 0.0f : 1.0f);
    const int32_t p0 = kind == AG_PRIO ? 0 : 1, p1 = kind == AG_PRIO ? 2 : 0;
    memcpy(window + AG0 + 0xdc, &p0, 4), memcpy(window + AG1 + 0xdc, &p1, 4);
    putf(X4P, 1.0f), putf(X4P + 4, 1.0f), putf(X5P, 0.5f), putf(X5P + 4, 0.5f);
    put64(CELL7, PEN);
    for (int i = 0; i < 128; i++) putf(PEN + 4 * i, rnd(-1, 1));
}
static Ctx ctx_agent(void) {
    Ctx c = ctx0();
    c.x[0] = AG0, c.x[1] = AG1, c.x[2] = UPV, c.x[3] = S5, c.x[4] = X4P, c.x[5] = X5P, c.x[6] = CELL, c.x[7] = CELL7;
    c.vreg[8][1] = 0x5555, c.vreg[9][1] = 0x6666;
    return c;
}
static void lifted_agent(Ctx *c) {
    lifted_calls++;
    CrowdOut o;
    int why;
    if (!crowd_agent_820e1d60(c->x, c->x[31], (int)(c->fpcr >> 24 & 1), crowd_range, &o, &why)) return;
    if (o.acc_w) memcpy(window + o.acc_at, o.acc, 16);
    if (o.pen_w) memcpy(window + o.pen_at, o.pen, 512), window[o.pen_at + 33] ^= (uint8_t)(lift_fault == 1);
    if (o.table_w) memcpy(window + o.table_at, o.table, 512);
    c->x[0] = o.w0;
    c->fpsr |= o.fpsr_or;
    c->n = (uint8_t)(o.nzcv >> 3 & 1), c->z = (uint8_t)(o.nzcv >> 2 & 1), c->c = (uint8_t)(o.nzcv >> 1 & 1), c->v = (uint8_t)(o.nzcv & 1);
    if (o.clear_v89 && lift_fault != 2) c->vreg[8][1] = 0, c->vreg[9][1] = 0;
}

static void run_on_agent(FILE *dump) {
    const int want_w[AG_KINDS][3] = {{1, 1, 0}, {1, 0, 1}, {0, 0, 0}, {1, 1, 0}};   /* table, penalty, accumulator */
    for (int kind = 0; kind < AG_KINDS; kind++)
        for (int fz = 0; fz < 2; fz++)
            for (int k = 0; k < 40; k++) {
                setup_agent(kind);
                Ctx c = ctx_agent();
                c.fpcr = fz ? 1u << 24 : 0;
                CrowdOut o;
                int why = -1;
                if (!crowd_agent_820e1d60(c.x, c.x[31], fz, crowd_range, &o, &why)) {
                    fprintf(stderr, "FAIL: agent kind %d (fz %d, call %d) declined: %d\n", kind, fz, k, why);
                    exit(1);
                }
                if (o.table_w != want_w[kind][0] || o.pen_w != want_w[kind][1] || o.acc_w != want_w[kind][2]) {
                    fprintf(stderr, "FAIL: agent kind %d (fz %d, call %d): path %d writes %d %d %d\n", kind, fz, k, o.path,
                            o.table_w, o.pen_w, o.acc_w);
                    exit(1);
                }
                memcpy(snap, window, sizeof snap);
                memset(marks, 0, sizeof marks);
                lifted_calls = 0;
                CHECK(hos_crowd_820e1d60(&c, lifted_agent) == 1 && !lifted_calls);
                CHECK(c.x[0] == o.w0 && c.fpsr == (0x10u | o.fpsr_or) && (uint32_t)(c.n << 3 | c.z << 2 | c.c << 1 | c.v) == o.nzcv);
                CHECK(c.x[0] == (kind == AG_OVERLAP));
                CHECK(kind == AG_W0 ? (c.vreg[8][1] == 0x5555 && c.vreg[9][1] == 0x6666) : (!c.vreg[8][1] && !c.vreg[9][1]));
                CHECK(!memcmp(window + TB, o.table_w ? o.table : snap + TB, 512));
                CHECK(!memcmp(window + PEN, o.pen_w ? o.pen : snap + PEN, 512));
                CHECK(!memcmp(window + ACC, o.acc_w ? o.acc : snap + ACC, 16));
                CHECK(marks[TB >> 12] == o.table_w && marks[PEN >> 12] == o.pen_w && marks[ACC >> 12] == o.acc_w);
                memcpy(window + TB, snap + TB, 512), memcpy(window + PEN, snap + PEN, 512), memcpy(window + ACC, snap + ACC, 16);
                CHECK(!changed());
                if (o.table_w) fwrite(o.table, 1, 512, dump);
                if (o.pen_w) fwrite(o.pen, 1, 512, dump);
                if (o.acc_w) fwrite(o.acc, 1, 16, dump);
                fwrite(&o.w0, 4, 1, dump), fwrite(&o.fpsr_or, 4, 1, dump);
            }
    printf("PASS: on (f_820e1d60): apart, overlapping, a zero weight, the neighbour first by priority: the kernel's bytes "
           "(score, penalty, accumulator), x0, NZCV, FPSR, v8 / v9's upper halves, the pages marked, nothing else written\n");
    setup_agent(AG_APART);
    Ctx c = ctx_agent();
    put64(CELL7, TB + 0x100);   /* (the penalty table over the score table) */
    memcpy(snap, window, sizeof snap);
    const long before = crowd_local[K_AGENT][S_WHY0 + CROWD_ALIAS];
    lifted_calls = 0;
    CHECK(hos_crowd_820e1d60(&c, lifted_agent) == 0 && !changed() && !lifted_calls);
    CHECK(crowd_local[K_AGENT][S_WHY0 + CROWD_ALIAS] == before + 1 && c.vreg[8][1] == 0x5555);
    printf("PASS: on (f_820e1d60): the penalty table over the score table: declined, nothing written\n");
}

static void run_check_agent(void) {
    for (int fault = 0; fault <= 2; fault++) {
        lift_fault = fault;
        const long m0 = crowd_local[K_AGENT][S_MISMATCH], k0 = crowd_local[K_AGENT][S_CHECKED];
        setup_agent(AG_APART);
        Ctx c = ctx_agent();
        lifted_calls = 0;
        CHECK(hos_crowd_820e1d60(&c, lifted_agent) == 1 && lifted_calls == 1);
        CHECK(crowd_local[K_AGENT][S_CHECKED] == k0 + 1 && crowd_local[K_AGENT][S_MISMATCH] == m0 + (fault != 0));
    }
    lift_fault = 0;
    printf("PASS: check (f_820e1d60): an exact lift compared; a penalty byte or v8 / v9 off a MISMATCH\n");
}

/* ---- f_820e3140's loop: the registers at its head, as the routine's start leaves them ---- */
enum { FR = 0x7000, X29 = 0x7100, TLSB = 0x7200, MONO = 0x7300, STRM = 0x7400, FLGB = 0x7500 };
static void setup_loop(int stream, int flag) {
    setup(K_FAR);
    put64(X29 - 0xb0, BT);
    putf(X29 - 0x38, 1.0f), putf(X29 - 0x34, 1.0f), putf(X29 - 0xb8, rnd(0.2f, 2)), putf(X29 - 0xb4, rnd(0.2f, 2));
    putf(X29 - 0x60, 1.0f), putf(X29 - 0x5c, 1.0f);
    for (int i = 0; i < 128; i++) putf(PEN + 4 * i, rnd(-2, 2));
    put64(TLSB + 0x20, MONO);
    put64(MONO + 0x3e8, stream ? STRM : 0);
    put64(STRM + 0x30, FLGB);
    window[FLGB + 8] = (uint8_t)flag;
}
static Ctx ctx_loop(void) {
    Ctx c = ctx0();
    c.x[26] = 0, c.x[29] = X29, c.x[24] = TB, c.x[25] = PEN, c.x[27] = TLSB + 0x20;
    for (int r = 0; r < 32; r++)
        for (int l = 0; l < 4; l++) { const float f = rnd(-2, 2); memcpy((uint8_t *)c.vreg[r] + 4 * l, &f, 4); }
    for (int l = 0; l < 4; l++) {
        const float m = -3.4e38f, s = 1.0f / 127.0f, e = 1e-4f;
        const uint32_t one = 1, zero = 0;
        memcpy((uint8_t *)c.vreg[21] + 4 * l, &m, 4), memcpy((uint8_t *)c.vreg[20] + 4 * l, &s, 4);
        memcpy((uint8_t *)c.vreg[30] + 4 * l, &one, 4), memcpy((uint8_t *)c.vreg[8] + 4 * l, &zero, 4);
        memcpy((uint8_t *)c.vreg[28] + 4 * l, &zero, 4), memcpy((uint8_t *)c.vreg[16] + 4 * l, &e, 4);
    }
    memset(c.vreg[31], 0, 16);
    return c;
}

static void run_on_loop(FILE *dump) {
    for (int k = 0; k < 40; k++)
        for (int fz = 0; fz < 2; fz++) {
            setup_loop(k & 1, 0);
            Ctx c = ctx_loop();
            c.fpcr = fz ? 1u << 24 : 0;
            const Ctx c0 = c;
            memcpy(snap, window, sizeof snap);
            _mm_setcsr(0x9fc0);
            CHECK(hos_crowd_820e3140(&c) == 1);
            CHECK(_mm_getcsr() == 0x9fc0);
            _mm_setcsr(0x1f80);
            CHECK(!changed());   /* (the loop stores nothing) */
            CHECK(c.x[26] == 32 && c.x[24] == TB + 512 && c.x[25] == PEN + 512 && c.x[0] == MONO && c.z == 1 && c.c == 1);
            CHECK(c.x[22] == ((k & 1) ? (uint64_t)STRM : 0) && c.x[8] == ((k & 1) ? 0 : BT + 31 * 8));
            for (int l = 0; l < 4; l++) {   /* (the index words count iterations: 0..31) */
                uint32_t ix;
                memcpy(&ix, (uint8_t *)c.vreg[28] + 4 * l, 4);
                CHECK(ix < 32);
            }
            for (int r = 0; r < 32; r++)   /* (the registers the loop does not write are as they were) */
                if (!(r <= 3 || (r >= 8 && r <= 14) || r == 21 || r == 28)) CHECK(!memcmp(c.vreg[r], c0.vreg[r], 16));
            CHECK(c.x[1] == c0.x[1] && c.x[19] == c0.x[19] && c.x[27] == c0.x[27]);
            fwrite(c.vreg[21], 16, 1, dump), fwrite(c.vreg[28], 16, 1, dump), fwrite(&c.fpsr, 8, 1, dump);
        }
    printf("PASS: on (f_820e3140's loop): with no monitor stream and with one that is off, the 32 iterations on the host: "
           "x0 / x8 / x22 / x24-x26, v21 and v28 (iteration indices), NZCV as cmp x26, #0x20, nothing stored, MXCSR kept\n");
    struct { const char *what; int why; } d[] = {{"the monitor stream on", CROWD_MONITOR}, {"no monitor yet", CROWD_MONITOR},
        {"not the first entry", CROWD_STATE}, {"the penalty table past the window", CROWD_RANGE}, {"FPSR.IXC clear", CROWD_FPX}};
    for (unsigned i = 0; i < sizeof d / sizeof d[0]; i++) {
        setup_loop(1, i == 0);
        Ctx c = ctx_loop();
        if (i == 1) put64(TLSB + 0x20, 0);
        if (i == 2) c.x[26] = 5;
        if (i == 3) c.x[25] = WINDOW - 0x100;
        if (i == 4) c.fpsr = 0;
        const Ctx c0 = c;
        const long before = crowd_local[K_CHOOSE][S_WHY0 + d[i].why];
        if (hos_crowd_820e3140(&c) != 0 || memcmp(&c, &c0, sizeof c)) { fprintf(stderr, "FAIL: %s not declined\n", d[i].what); exit(1); }
        if (d[i].why != CROWD_STATE && crowd_local[K_CHOOSE][S_WHY0 + d[i].why] != before + 1) {
            fprintf(stderr, "FAIL: %s not counted\n", d[i].what);
            exit(1);
        }
    }
    printf("PASS: on (f_820e3140's loop): the monitor stream on, no monitor yet, not the first entry, a table past the "
           "window, FPSR.IXC clear: declined, registers untouched\n");
}

static void run_check_loop(void) {
    for (int fault = 0; fault <= 2; fault++) {
        setup_loop(0, 0);
        Ctx c = ctx_loop();
        const long m0 = crowd_local[K_CHOOSE][S_MISMATCH], k0 = crowd_local[K_CHOOSE][S_CHECKED];
        CHECK(hos_crowd_820e3140(&c) == 0);   /* (check mode: the lifted loop runs) */
        /* the stand-in for the lifted loop: the kernel's own exit registers, or one lane off, or FPSR off */
        CrowdLoop o;
        int why;
        Ctx lift = ctx_loop();
        lift = c;
        CHECK(crowd_choose_820e3140(lift.x, (const uint64_t (*)[2])lift.vreg, 0, crowd_range, &o, &why));
        memcpy(lift.vreg, o.v, sizeof o.v);
        lift.x[0] = o.x0, lift.x[8] = o.x8, lift.x[22] = o.x22, lift.x[24] = o.x24, lift.x[25] = o.x25, lift.x[26] = o.x26;
        lift.fpsr |= o.fpsr_or, lift.z = 1;
        if (fault == 1) lift.vreg[21][0] ^= 1;
        if (fault == 2) lift.fpsr |= 0x80;
        hos_crowd_820e3140_exit(&lift);
        CHECK(crowd_local[K_CHOOSE][S_CHECKED] == k0 + 1 && crowd_local[K_CHOOSE][S_MISMATCH] == m0 + (fault != 0));
        hos_crowd_820e3140_exit(&lift);   /* (disarmed: a second exit compares nothing) */
        CHECK(crowd_local[K_CHOOSE][S_CHECKED] == k0 + 1);
    }
    printf("PASS: check (f_820e3140's loop): the loop's exit compared with the kernel's registers; v21 or FPSR off a MISMATCH\n");
}

/* ---- memory the routine would not read, and ranges that are not mapped or not for stores ---- */
static void run_guard(void) {
    /* f_820e2520 with s0 == 0 reads only the block at x5: every other pointer argument, the score table's cell and the
       stack argument on the page without access */
    setup(K_S0);
    Ctx c = ctx0();
    c.x[0] = c.x[1] = c.x[2] = c.x[3] = c.x[4] = c.x[6] = GUARD, c.x[31] = GUARD + 0x800;
    memcpy(snap, window, sizeof snap);
    lifted_calls = 0;
    const long asked = mem_asks;
    CHECK(hos_crowd_820e2520(&c, lifted) == 1 && !lifted_calls && c.x[0] == 0 && c.z == 1 && !changed());
    CHECK(mem_asks == asked + 1);   /* (the block at x5 alone) */
    /* f_820e1d60 with the neighbour's weight 0 reads only the weight */
    setup_agent(AG_W0);
    c = ctx_agent();
    c.x[0] = c.x[2] = c.x[3] = c.x[4] = c.x[5] = c.x[6] = c.x[7] = GUARD, c.x[31] = GUARD + 0x800;
    memcpy(snap, window, sizeof snap);
    CHECK(hos_crowd_820e1d60(&c, lifted_agent) == 1 && !lifted_calls && c.x[0] == 0 && !changed());
    CHECK(c.vreg[8][1] == 0x5555 && c.vreg[9][1] == 0x6666);
    printf("PASS: on: s0 == 0 and a zero weight: answered from the one range the routine reads, the other pointers and "
           "cells on a page without access never read\n");
    /* a range the call reads or stores to on a page nothing mapped, or a table to store into in the image: declined
       (range), nothing read there, nothing written, registers as they were */
    enum { CAP, AGT };
    struct { const char *what; int fn, kind; } d[] = {
        {"the score table's cell", CAP, K_FAR}, {"the score table", CAP, K_FAR}, {"the accumulator (stored to)", CAP, K_MID},
        {"the score table in the image (stored to)", CAP, K_FAR}, {"the penalty table's cell", AGT, AG_APART},
        {"the penalty table", AGT, AG_APART}, {"the accumulator (stored to)", AGT, AG_OVERLAP},
        {"the penalty table in the image (stored to)", AGT, AG_APART}};
    for (unsigned i = 0; i < sizeof d / sizeof d[0]; i++) {
        if (d[i].fn == CAP) setup(d[i].kind), c = ctx0();
        else setup_agent(d[i].kind), c = ctx_agent();
        switch (i) {
        case 0: c.x[6] = GUARD; break;
        case 1: put64(CELL, GUARD); break;
        case 2: case 6: put64(SP, GUARD); break;
        case 3: memcpy(window + IMG, window + TB, 512), put64(CELL, IMG); break;
        case 4: c.x[7] = GUARD; break;
        case 5: put64(CELL7, GUARD); break;
        case 7: memcpy(window + IMG + 0x200, window + PEN, 512), put64(CELL7, IMG + 0x200); break;
        }
        memcpy(snap, window, sizeof snap);
        uint8_t img[0x400];
        memcpy(img, window + IMG, sizeof img);
        const Ctx c0 = c;
        const int k = d[i].fn == CAP ? K_CAPSULE : K_AGENT;
        const long before = crowd_local[k][S_WHY0 + CROWD_RANGE];
        lifted_calls = 0;
        const int r = d[i].fn == CAP ? hos_crowd_820e2520(&c, lifted) : hos_crowd_820e1d60(&c, lifted_agent);
        if (r != 0 || changed() || memcmp(img, window + IMG, sizeof img) || lifted_calls || memcmp(&c, &c0, sizeof c)) {
            fprintf(stderr, "FAIL: %s (%s) not declined untouched\n", d[i].what, d[i].fn == CAP ? "f_820e2520" : "f_820e1d60");
            exit(1);
        }
        if (crowd_local[k][S_WHY0 + CROWD_RANGE] != before + 1) { fprintf(stderr, "FAIL: %s not counted as range\n", d[i].what); exit(1); }
    }
    printf("PASS: on: a cell, a table or the accumulator on a page nothing mapped, a table to store into in the image: "
           "declined as range, nothing read there, nothing written, registers untouched\n");
}

static void run_off(void) {
    setup(K_FAR);
    memcpy(snap, window, sizeof snap);
    Ctx c = ctx0();
    lifted_calls = 0;
    CHECK(hos_crowd_820e2520(&c, lifted) == 0 && !changed() && !lifted_calls);
    setup_agent(AG_APART);
    memcpy(snap, window, sizeof snap);
    c = ctx_agent();
    CHECK(hos_crowd_820e1d60(&c, lifted_agent) == 0 && !changed() && !lifted_calls && c.vreg[8][1] == 0x5555);
    setup_loop(0, 0);
    c = ctx_loop();
    const Ctx c3 = c;
    CHECK(hos_crowd_820e3140(&c) == 0 && !memcmp(&c, &c3, sizeof c));
    printf("PASS: off: the hooks answer 0, write nothing and call nothing\n");
}

static void run_on(void) {
    FILE *dump = fopen("answers.bin", "wb");
    const int want_w[K_KINDS][2] = {{0, 0}, {1, 0}, {1, 0}, {1, 1}, {1, 0}, {0, 0}};   /* table, accumulator */
    for (int kind = 0; kind < K_KINDS; kind++)
        for (int fz = 0; fz < 2; fz++)
            for (int k = 0; k < 40; k++) {
                setup(kind);
                Ctx c = ctx0();
                c.fpcr = fz ? 1u << 24 : 0;
                CrowdOut o;
                int why = -1;
                const int ok = crowd_capsule_820e2520(c.x, c.x[31], fz, crowd_range, &o, &why);
                CHECK(ok && why == CROWD_OK);
                if (o.table_w != want_w[kind][0] || o.acc_w != want_w[kind][1]) {
                    fprintf(stderr, "FAIL: kind %d (fz %d, call %d): path %d writes table %d accumulator %d\n", kind, fz, k, o.path,
                            o.table_w, o.acc_w);
                    exit(1);
                }
                memcpy(snap, window, sizeof snap);
                memset(marks, 0, sizeof marks);
                _mm_setcsr(0x9fc0);   /* (another float environment: FTZ, DAZ, flags set) */
                lifted_calls = 0;
                CHECK(hos_crowd_820e2520(&c, lifted) == 1 && !lifted_calls);
                CHECK(_mm_getcsr() == 0x9fc0);
                _mm_setcsr(0x1f80);
                CHECK(c.x[0] == o.w0 && c.fpsr == (0x10u | o.fpsr_or) && c.x[1] == P0 + 0x10 && c.x[7] == 0x1111ull * 7 && c.x[31] == SP);
                CHECK((uint32_t)(c.n << 3 | c.z << 2 | c.c << 1 | c.v) == o.nzcv);
                if (kind == K_BEHIND) CHECK(c.x[0] == 0 && o.nzcv == 0x8);
                if (kind == K_S0) CHECK(c.x[0] == 0 && o.nzcv == 0x6);
                if (kind == K_MID) CHECK(c.x[0] == 1);
                CHECK(!memcmp(window + TB, o.table_w ? o.table : snap + TB, 512));
                CHECK(!memcmp(window + ACC, o.acc_w ? o.acc : snap + ACC, 16));
                CHECK(marks[TB >> 12] == o.table_w && marks[ACC >> 12] == o.acc_w);
                memcpy(window + TB, snap + TB, 512), memcpy(window + ACC, snap + ACC, 16);
                CHECK(!changed());   /* (nothing else written) */
                if (o.table_w) fwrite(o.table, 1, 512, dump);
                if (o.acc_w) fwrite(o.acc, 1, 16, dump);
                fwrite(&o.w0, 4, 1, dump), fwrite(&o.fpsr_or, 4, 1, dump);
            }
    run_on_agent(dump);
    run_on_loop(dump);
    fclose(dump);
    printf("PASS: on: behind, s0 == 0, far, thin, beside and beyond the end: the kernel's bytes, x0, NZCV, FPSR, the pages "
           "marked, nothing else written, MXCSR kept\n");
    /* declines: nothing written, the lifted routine's to do */
    struct { const char *what; int why; } d[] = {{"FPSR.IXC clear", CROWD_FPX}, {"FPCR rounding mode", CROWD_FPX},
        {"a zero-length capsule", CROWD_POINT}, {"the score table past the window", CROWD_RANGE},
        {"the score table over the candidates' bytes", CROWD_ALIAS}, {"a tiny value read under FZ", CROWD_FLAGS},
        {"a NaN that reaches the score table", CROWD_OUT}, {"a tiny product", CROWD_FLAGS}};
    for (unsigned i = 0; i < sizeof d / sizeof d[0]; i++) {
        setup(K_FAR);
        Ctx c = ctx0();
        switch (i) {
        case 0: c.fpsr = 0; break;
        case 1: c.fpcr = 1u << 22; break;
        case 2: memcpy(window + P0 + 0x20, window + P0 + 0x10, 16); break;
        case 3: put64(CELL, WINDOW - 0x100); break;
        case 4: put64(CELL, BT + 0x40); break;
        case 5: c.fpcr = 1u << 24, putf(P0 + 4, 1e-35f); break;
        case 6:   /* (inside beside the segment: the score table's entries are kept where a candidate is not chosen) */
            setup(K_MID);
            for (int q = 0; q < 128; q++) putf(TB + 4 * q, NAN);
            break;
        case 7: putf(S5 + 0x10, 1e-17f), putf(S5 + 0x28, 1e-17f); break;   /* (the axes so short that the squares fall below 2^-100) */
        }
        memcpy(snap, window, sizeof snap);
        const long before = crowd_local[K_CAPSULE][S_WHY0 + d[i].why];
        lifted_calls = 0;
        if (hos_crowd_820e2520(&c, lifted) != 0 || changed() || lifted_calls) { fprintf(stderr, "FAIL: %s not declined\n", d[i].what); exit(1); }
        if (crowd_local[K_CAPSULE][S_WHY0 + d[i].why] != before + 1) { fprintf(stderr, "FAIL: %s not counted as %d\n", d[i].what, d[i].why); exit(1); }
        CHECK(c.x[0] == P0);   /* (registers untouched) */
    }
    printf("PASS: on: FPSR.IXC clear, another FPCR mode, a zero-length capsule, a table past the window or over the bytes, a "
           "tiny value read under FZ, a NaN that would be stored, a tiny product: declined, nothing written, counted by reason\n");
    run_guard();
    now_ns += 11000000000LL;
    crowd_flush();
    now_ns += 11000000000LL;
    crowd_flush();
    CHECK(logged_lines >= 1 && strstr(last_line, "native") && strstr(last_line, "point 1"));
    printf("PASS: on: the oot: crowd line with the counts\n");
}

static void run_check(void) {
    for (int fault = 0; fault <= 3; fault++) {
        lift_fault = fault;
        const long m0 = crowd_local[K_CAPSULE][S_MISMATCH], n0 = crowd_local[K_CAPSULE][S_NZCV], k0 = crowd_local[K_CAPSULE][S_CHECKED];
        setup(K_MID);
        Ctx c = ctx0();
        lifted_calls = 0;
        CHECK(hos_crowd_820e2520(&c, lifted) == 1 && lifted_calls == 1);
        CHECK(crowd_local[K_CAPSULE][S_CHECKED] == k0 + 1);
        CHECK(crowd_local[K_CAPSULE][S_MISMATCH] == m0 + (fault == 1 || fault == 2));
        CHECK(crowd_local[K_CAPSULE][S_NZCV] == n0 + (fault == 3));
    }
    lift_fault = 0;
    CHECK(logged_first == 1);
    now_ns += 11000000000LL;
    crowd_flush();
    now_ns += 11000000000LL;
    crowd_flush();
    CHECK(strstr(last_line, "compared 4") && strstr(last_line, "MISMATCHES 2") && strstr(last_line, "(the lift's) 1"));
    printf("PASS: check: an exact lift compared, a byte or x0 off a MISMATCH (logged once), NZCV alone the lift's\n");
    run_check_agent();
    run_check_loop();
}

int main(int argc, char **argv) {
    window = window_alloc();
    _mm_setcsr(0x1f80);
    const char *m = argc > 1 ? argv[1] : "off";
    if (!strcmp(m, "off")) run_off();
    else if (!strcmp(m, "on")) run_on();
    else run_check();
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
    p.add_argument("--cc", default="clang")
    a = p.parse_args()
    check_patches()
    cc = shutil.which(a.cc)
    if not cc:
        print("SKIP: no C compiler")
        return
    version = subprocess.run([cc, "--version"], capture_output=True, text=True, check=True).stdout
    if "clang" not in version.lower():
        raise SystemExit("This strict-FP fixture requires Clang")
    probe = subprocess.run([cc, "-dM", "-E", "-x", "c", "-"], input="", capture_output=True, text=True).stdout
    if "__x86_64__" not in probe:
        print("SKIP: the kernels are x86-64 (SSE2) code")
        return
    with tempfile.TemporaryDirectory(prefix="oot-crowd-") as tmp:
        tmp = Path(tmp)
        (tmp / "hos.h").write_text(HOS_H.replace("@GATE@", gate()), encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        for f in ("oot_crowd.c", "crowd_kernels.c", "crowd_kernels.h"):
            (tmp / f).write_text((ROOT / "host" / f).read_text(encoding="utf-8"), encoding="utf-8")
        native = ["-march=native"] if subprocess.run([cc, "-march=native", "-x", "c", "-c", "-o", os.devnull, "-"], input="int x;\n",
                                                     capture_output=True, text=True).returncode == 0 else []
        dumps = []
        for tag, march in (("native", native), ("x86-64", ["-march=x86-64"])):
            exe = tmp / ("fixture_%s%s" % (tag, ".exe" if os.name == "nt" else ""))
            # (built as the host files are: C, -O2, -ffp-contract=off; longshot_env.h for env_on)
            subprocess.run([cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-ffp-contract=off",
                            "-include", str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h"), "-I", str(tmp)] + march +
                           [str(tmp / "fixture.c"), str(tmp / "crowd_kernels.c"), "-o", str(exe)] +
                           ([] if os.name == "nt" else ["-lm"]), check=True)
            env = {k: v for k, v in os.environ.items() if k != "HOS_NATIVE_CROWD"}
            for mode, value in (("on", None), ("off", "0"), ("off", "off"), ("on", "1"), ("check", "check")):
                run_env = dict(env) if value is None else dict(env, HOS_NATIVE_CROWD=value)
                r = subprocess.run([str(exe), mode], env=run_env, capture_output=True, text=True, cwd=str(tmp))
                if tag == "native":
                    print("\n".join(line for line in r.stdout.splitlines() if line.startswith("PASS")))
                if r.returncode:
                    raise SystemExit("FAIL (%s, HOS_NATIVE_CROWD=%s, %s):\n%s%s" % (tag, value, mode, r.stdout, r.stderr))
            dumps.append((tmp / "answers.bin").read_bytes())
        assert dumps[0] == dumps[1] and len(dumps[0]) > 10000, "the answers differ between the two builds"
        print("PASS: the answers are the same bytes built for this CPU and for plain x86-64")
    print("ALL PASS")


if __name__ == "__main__":
    main()
