"""HOS_NATIVE_SOLVER: the rigid-body physics pieces' hooks (host/oot_solver.c, nx2/oot_patches.py patch_solver_native).

- nx2/oot_patches.py puts the wired pieces' hooks in once (WIRED below: the triangle set-up's and the tolerance test's,
  first in their function, declared with the context as not escaping), on the supported build only; a second run changes nothing; report()
  warns by name about a piece that is not found. The mesh triangle walk is NOT wired: the patch leaves its function as
  lifted and names no address of it (so the lift keeps its locals); its two label splices are made here with the
  patch's own splice code from a table of this test's (WALK_UNWIRED), so that code and the host's body stay tested. A
  leaf that is not wired is held the same way (LEAVES_UNWIRED).
- the leaves added on 2026-11-20 (within f_803be11c: three vectors within a tolerance of three others; corner
  f_81a043b0: a box's support vertex, not wired; capbox f_8174bb00: a capsule's bounding box under a transform, not
  wired, with Arm's FMIN and FMAX of zeros of different signs) are tested as the first two are: a scalar reference, a few thousand random inputs with zeros of both signs among them, the calls
  left to the lifted code, and check mode with an exact and a wrong stand-in.
- host/oot_solver.c, built as it is over a guest window of its own (and the page of the triangle set-up's constant),
  against references written here in plain scalar C from the routines' instructions:
  - off (0 or off): every hook answers 0, writes nothing and clears hos_solver_live, the splices' gate;
  - on (unset or 1): each piece's bytes and registers are the reference's over a few thousand random inputs each (the walk: 16-bit and
    float vertices, quads and triangles, both triangles of a quad, a mirroring scale, the section's bit array, the
    material by search and by the two-entry shortcut); the pages written are marked and the stack's are not; another
    float mode, FPSR.IXC clear, a NaN, a value outside the proven range, memory past the window and a write that a later
    read would see are left to the lifted code with nothing written (the walk's body with the frame's vertices needs no
    float mode: it does no arithmetic);
  - check: the lifted code runs and stays; the host's answer is compared with it (the walk at its body's end label, the
    two leaves after the lifted routine): an exact lift counts as compared, a byte or a register that differs is a
    MISMATCH (logged once, counted); the "oot: solver" line with the counts.
The gate the hooks use is the lift's own RECOMP_FPX_OPEN, cut from the vendored translator (third_party/a64-kit).

python -I -B tests/test_oot_solver.py [--cc gcc]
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

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches  # noqa: E402


# The mesh triangle walk's splices: not in nx2/oot_patches.py's table (they cost more with the switch off than the host's
# body saves with it on), kept here so that the splice code and the host's body stay tested, and for the offline proof.
# In the patch file itself the function and its labels must not be named at all: the lift keeps every function whose
# address that file names with its registers in the context.
WALK_UNWIRED = {
    "81a012e0": (None, (("L_81a013a0", "    if (__builtin_expect(hos_solver_live, 0) && hos_solver_81a012e0(c)) goto L_81a015b0;"),
                        ("L_81a015b0", "    if (__builtin_expect(hos_solver_live, 0)) hos_solver_81a012e0_exit(c);"))),
}
WALK_UNWIRED_DECLS = {
    "81a012e0": "extern volatile int hos_solver_live;\nextern int hos_solver_81a012e0(Ctx *A64_NOESC c);\n"
                "extern void hos_solver_81a012e0_exit(Ctx *A64_NOESC c);\n",
}
# The leaves that are not wired, the same way, with their function's size in instructions: a leaf whose hook first in
# its function does not save enough goes here and out of the patch file. corner (f_81a043b0, a box's support vertex):
# main's lifter already writes it with fast float paths, 14 to 17 ns a call, and the host's hook takes 18. capbox
# (f_8174bb00, a capsule's bounding box): the hook halves main's 49 to 61 ns, but its line alone costs that text 17 to
# 21 % with the switch off.
LEAVES_UNWIRED = {
    "80168130": ("    if (__builtin_expect(hos_solver_live, 0) && hos_solver_80168130(c, f_80168130)) return;", ()),
    "81a043b0": ("    if (__builtin_expect(hos_solver_live, 0) && hos_solver_81a043b0(c, f_81a043b0)) return;", ()),
    "8174bb00": ("    if (__builtin_expect(hos_solver_live, 0) && hos_solver_8174bb00(c, f_8174bb00)) return;", ()),
}
LEAVES_UNWIRED_DECLS = {
    "80168130": "extern volatile int hos_solver_live;\nextern int hos_solver_80168130(Ctx *A64_NOESC c, A64Fn lifted);\n",
    "81a043b0": "extern volatile int hos_solver_live;\nextern int hos_solver_81a043b0(Ctx *A64_NOESC c, A64Fn lifted);\n",
    "8174bb00": "extern volatile int hos_solver_live;\nextern int hos_solver_8174bb00(Ctx *A64_NOESC c, A64Fn lifted);\n",
}
LEAVES_UNWIRED_SIZE = {"80168130": 38, "81a043b0": 39, "8174bb00": 33}
# The pieces nx2/oot_patches.py wires: a hook first in the function.
WIRED = ["80171a90", "803be11c"]


def lifted_text(skip_label=None, skip_fn=None):
    """A lifted file with the three functions as the lift writes them, as far as the patch reads them"""
    def fn(addr, labels):
        if addr == skip_fn:
            return ""
        body = "".join("%s:;\n    c->x[9] = c->x[9];\n" % l for l in labels if l != skip_label)
        return "void f_%s(Ctx *__restrict A64_NOESC c) {\n    /* nop/hint */\n%s}\n" % (addr, body)
    return ('#include "a64.h"\n' +
            fn("81a012e0", ["L_81a01374", "L_81a013a0", "L_81a014c0", "L_81a015b0", "L_81a01658"]) +
            "void f_81a016c0(Ctx *__restrict A64_NOESC c) {\nL_81a013a0:;\nL_81a015b0:;\n}\n" +
            fn("80171a90", ["L_80171b64"]) +
            fn("80168130", []) +
            "".join(fn(addr, []) for addr in sorted(set(WIRED + list(LEAVES_UNWIRED)) - {"80171a90", "80168130"})))


def function_text(text, addr):
    at = text.index(oot_patches.SOLVER_NATIVE_HEAD % addr)
    end = text.find("\nvoid f_", at + 1)
    return text[at:end + 1 if end > 0 else len(text)]


def check_patches():
    text = lifted_text()
    out, counts, _ = oot_patches.patch_file(text, "code_hot.c", True)
    assert sorted(oot_patches.SOLVER_NATIVE) == sorted(WIRED), "the wired pieces are not the ones this test knows"
    assert not set(WIRED) & set(LEAVES_UNWIRED), "a leaf is both wired and not"
    for addr, (head, labels) in oot_patches.SOLVER_NATIVE.items():
        assert counts["solver native " + addr] == 1, addr
        body = function_text(out, addr)
        first = len(oot_patches.SOLVER_NATIVE_HEAD % addr)
        assert head and not labels and body[first:].startswith(head + oot_patches.SOLVER_NATIVE_TAG), \
            "f_%s: the hook is not its first statement" % addr
        for line in oot_patches.SOLVER_NATIVE_DECLS[addr].splitlines():
            assert line + "\n" in out, (addr, line)
        assert "hos_solver_live" in head, "f_%s: the splice does not ask the gate first" % addr
        assert oot_patches.touches(function_text(text, addr)), "f_%s is not named as a function the patches change" % addr
    again, counts2, _ = oot_patches.patch_file(out, "code_hot.c", True)
    assert again == out and all(counts2["solver native " + a] == 1 for a in oot_patches.SOLVER_NATIVE), "a second run changed the text"
    plain, counts3, _ = oot_patches.patch_file(text, "code_hot.c", False)
    assert "hos_solver" not in plain and not any(counts3["solver native " + a] for a in oot_patches.SOLVER_NATIVE), \
        "the hooks are made on builds other than the supported one"
    print("PASS: nx2/oot_patches.py: the %d wired leaves' hooks once, first in their function, behind the gate, the supported "
          "build only, a second run the same" % len(WIRED))
    # the walk: no splice, and nothing in the patch file that would cost its function its locals in the lift
    assert function_text(out, "81a012e0") == function_text(text, "81a012e0"), "the mesh triangle walk was changed"
    assert not oot_patches.touches(function_text(text, "81a012e0")), "the patches would change the mesh triangle walk"
    named = oot_patches.mentioned_addresses()
    walk_addresses = [a for a in named if 0x81a012e0 <= a < 0x81a012e0 + 4 * 241] + [a for a in named if 0x818a0d60 <= a < 0x818a0d60 + 4 * 38]
    assert not walk_addresses, "nx2/oot_patches.py names an address inside the mesh triangle walk: %s" % [hex(a) for a in walk_addresses]
    print("PASS: nx2/oot_patches.py: the mesh triangle walk is left as lifted, and the patch file names no address of it (the "
          "lift keeps its locals)")
    gone, counts4, _ = oot_patches.patch_file(lifted_text(skip_fn="803be11c"), "code_hot.c", True)
    assert counts4["solver native 803be11c"] == 0 and counts4["solver native 80171a90"] == 1
    log = io.StringIO()
    with contextlib.redirect_stdout(log):
        oot_patches.report(["code_hot.c"], [counts4], True)
    assert re.search(r"WARNING: the physics piece f_803be11c was hooked 0 times", log.getvalue()), log.getvalue()
    assert "f_80171a90 was hooked" not in log.getvalue()
    print("PASS: nx2/oot_patches.py: a piece whose function is not there is named by report()")
    # the splice code itself, with the walk's table: its label splices in place, another function's labels of the same
    # name untouched, a missing label = the function left alone
    walk, done, missed = oot_patches.patch_solver_native(text, WALK_UNWIRED, WALK_UNWIRED_DECLS)
    assert done == ["81a012e0"] and not missed
    body = function_text(walk, "81a012e0")
    for label, call in WALK_UNWIRED["81a012e0"][1]:
        assert body.count(label + ":;\n" + call + oot_patches.SOLVER_NATIVE_TAG) == 1, label
    assert "hos_solver" not in walk[walk.index("void f_81a016c0(Ctx *__restrict A64_NOESC c) {"):walk.index("void f_80171a90(Ctx *__restrict A64_NOESC c) {")], \
        "another function's label of the same name was hooked"
    assert WALK_UNWIRED_DECLS["81a012e0"] in walk
    assert oot_patches.patch_solver_native(walk, WALK_UNWIRED, WALK_UNWIRED_DECLS)[0] == walk, "a second run changed the text"
    short, done, missed = oot_patches.patch_solver_native(lifted_text(skip_label="L_81a015b0"), WALK_UNWIRED, WALK_UNWIRED_DECLS)
    assert not done and missed == ["81a012e0"] and "hos_solver" not in short
    # the leaves that are not wired: left as lifted, no address of theirs in the patch file, and the splice code puts
    # their hook first from this test's table
    for addr, (head, labels) in LEAVES_UNWIRED.items():
        assert function_text(out, addr) == function_text(text, addr), "f_%s was changed" % addr
        assert not oot_patches.touches(function_text(text, addr)), "the patches would change f_%s" % addr
        inside = [a for a in named if int(addr, 16) <= a < int(addr, 16) + 4 * LEAVES_UNWIRED_SIZE[addr]]
        assert not inside, "nx2/oot_patches.py names an address inside f_%s: %s" % (addr, [hex(a) for a in inside])
        leaf, done, missed = oot_patches.patch_solver_native(text, {addr: (head, labels)}, LEAVES_UNWIRED_DECLS)
        first = len(oot_patches.SOLVER_NATIVE_HEAD % addr)
        assert done == [addr] and not missed and not labels and "hos_solver_live" in head
        assert function_text(leaf, addr)[first:].startswith(head + oot_patches.SOLVER_NATIVE_TAG), addr
        assert LEAVES_UNWIRED_DECLS[addr] in leaf
        assert oot_patches.patch_solver_native(leaf, {addr: (head, labels)}, LEAVES_UNWIRED_DECLS)[0] == leaf
    if LEAVES_UNWIRED:
        print("PASS: nx2/oot_patches.py: the leaves that are not wired (%s) are left as lifted, the patch file names no address "
              "of theirs, and the splice code puts their hook first from this test's table" % " ".join("f_" + a for a in LEAVES_UNWIRED))
    print("PASS: nx2/oot_patches.py: the splice code places label hooks once (the walk's table, not wired), leaves another "
          "function's labels and a function with a label missing alone")


HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef struct { uint64_t x[32]; uint8_t n, z, c, v; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; } Ctx;
typedef void (*A64Fn)(Ctx *);
#define WINDOW 0x400000ull   /* (4 MB of guest memory, and the constant's page at 0x83eb0000) */
#define ONE_PAGE 0x83eb0000ull
extern uint8_t *window, one_page[0x1000];
extern uint8_t marks[WINDOW >> 12];
static inline void *test_gp(uint64_t a) { return a >= ONE_PAGE ? (void *)(one_page + (a - ONE_PAGE)) : (void *)(window + a); }
#define GP(a) test_gp(a)
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a >= ONE_PAGE && a < ONE_PAGE + 0x1000) return n <= ONE_PAGE + 0x1000 - a ? (void *)(one_page + (a - ONE_PAGE)) : (void *)0;
    return a < WINDOW && n <= WINDOW - a ? (void *)(window + a) : (void *)0;
}
void test_written(const void *p, size_t n);
#define HOS_WRITTEN(p, n) test_written((p), (n))
#define A64_MARK(a, n) test_written(window + (uint64_t)(a), (size_t)(n))
void hos_log(const char *fmt, ...);
int64_t hos_now_ns(void);
@GATE@
'''

FIXTURE = r'''
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "hos.h"
#include "oot_solver.c"   /* (its statics: the answers stand in for an exact lift, the counts are read) */
uint8_t *window, one_page[0x1000];
uint8_t marks[WINDOW >> 12];
static int64_t now_ns = 1;
static int logged_first, logged_lines;
static char last_line[2048], first_line[2048];   /* (the counts come as two lines: the one with the walk, the last one) */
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
    if (strstr(line, "oot: solver (HOS_NATIVE_SOLVER=")) {
        logged_lines++, strcpy(last_line, line);
        if (strstr(line, "walk f_81a012e0")) strcpy(first_line, line);
    }
    if (strlen(line) >= 1000) { fprintf(stderr, "FAIL: a log line of %d characters\n", (int)strlen(line)); exit(1); }
    printf("  log: %.400s\n", line);
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
static uint32_t seed = 2026;
static uint32_t rnd(void) { uint32_t x = seed = seed * 1664525u + 1013904223u; x ^= x >> 16, x *= 0x7feb352du, x ^= x >> 15; return x; }
static float frand(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() >> 8) / 16777216.0f; }
static void put16(uint64_t a, uint16_t v) { memcpy(window + a, &v, 2); }
static void put32(uint64_t a, uint32_t v) { memcpy(window + a, &v, 4); }
static void put64(uint64_t a, uint64_t v) { memcpy(window + a, &v, 8); }
static void putf(uint64_t a, float f) { memcpy(window + a, &f, 4); }
static uint16_t get16(uint64_t a) { uint16_t v; memcpy(&v, window + a, 2); return v; }
static uint32_t get32(uint64_t a) { uint32_t v; memcpy(&v, window + a, 4); return v; }
static float getf(uint64_t a) { float f; memcpy(&f, window + a, 4); return f; }
static void ctx_fill(Ctx *c) {
    for (int i = 0; i < 32; i++) c->x[i] = (uint64_t)rnd() << 32 | rnd(), c->vreg[i][0] = (uint64_t)rnd() << 32 | rnd(), c->vreg[i][1] = rnd();
    c->n = c->z = c->c = c->v = 1, c->fpcr = (rnd() & 1) ? 0x01000000u : 0, c->fpsr = 0x10;
}
static uint8_t *snap;
static void snapshot(void) { memcpy(snap, window, WINDOW); }
static int untouched(void) { return !memcmp(snap, window, WINDOW); }

/* ---- the mesh triangle walk: a shape of two sections (16-bit vertices, float vertices), the walk's state, the frame */
#define SH 0x10000ull
#define ST 0x20000ull
#define BUF 0x30000ull
#define SEC 0x40000ull
#define PRIM 0x41000ull
#define VERT 0x44000ull
#define BITS 0x48000ull
#define MAT 0x49000ull
#define SPF 0x60000ull
#define NPRIM 64
#define NVERT 200
static void walk_scene(int table_count) {
    memset(window + SH, 0, 0x90);
    window[SH + 0x1c] = 24;
    for (int i = 0; i < 4; i++) putf(SH + 0x50 + 4 * i, i < 3 ? 1.0f / 128 : 1.0f);
    put32(SH + 0x60, (uint32_t)(MAT - (SH + 0x60))), put32(SH + 0x64, (uint32_t)table_count);
    put32(SH + 0x88, (uint32_t)(SEC - (SH + 0x88)));
    for (int i = 0; i < 12; i++) put32(MAT + 8 * i, i < 9 ? (uint32_t)i * 150 : 0xffffffffu), put16(MAT + 8 * i + 4, (uint16_t)(700 + i));
    for (int s = 0; s < 2; s++) {
        const uint64_t a = SEC + 0x40 * s, prim = PRIM + 0x400 * s, vert = VERT + 0x1000 * s, bits = BITS + 0x100 * s;
        put32(a + 8, (uint32_t)(prim - (a + 8))), put32(a + 0x10, (uint32_t)(vert - (a + 0x10)));
        put32(a + 0x18, (uint32_t)(bits - (a + 0x18))), put32(a + 0x1c, 1);
        put32(a + 0x20, s ? 0x7fffffffu : (uint32_t)-3000), put32(a + 0x24, 50), put32(a + 0x28, (uint32_t)-70000), put32(a + 0x2c, 7);
        for (int i = 0; i < NPRIM; i++) {
            const uint32_t v0 = rnd() % NVERT, v1 = rnd() % NVERT, v2 = rnd() % NVERT, v3 = (rnd() & 1) ? v2 : rnd() % NVERT;
            put32(prim + 4 * i, v0 | v1 << 8 | v2 << 16 | v3 << 24);
            window[bits + i / 4] = (uint8_t)rnd();
        }
        for (int i = 0; i < NVERT; i++)
            for (int j = 0; j < 3; j++) {
                if (s) putf(vert + 12 * i + 4 * j, frand(-40, 40) + 500);
                else put16(vert + 6 * i + 2 * j, (uint16_t)rnd());
            }
    }
    put64(ST, BUF);
}
/* the reference: one body, from the routine's instructions. Returns the triangle (48 bytes), flags, material; the
   frame's five vertex slots are written to fr5 when the quad is decoded (decoded = 1) */
typedef struct { uint8_t tri[48], fr5[5][16]; uint16_t flags, material; int decoded; uint32_t quad, w25; uint64_t x24, x1; } RefWalk;
static void ref_walk(const Ctx *c, RefWalk *r) {
    const uint64_t x20 = c->x[20], x21 = c->x[21], sp = c->x[31];
    const uint64_t x1 = (uint64_t)get32(x20 + 0x28) >> ((32u - window[x21 + 0x1c]) & 63);
    const uint32_t tri = (uint32_t)x1 & 1;
    float v[4][4];
    uint64_t x24 = c->x[24];
    uint32_t w25 = (uint32_t)c->x[25], quad = (uint32_t)c->x[26] & 1, w22 = (uint32_t)c->x[22];
    r->decoded = (uint32_t)c->x[27] != ((uint32_t)x1 & ~1u);
    if (r->decoded) {
        uint64_t tab;
        memcpy(&tab, window + sp + 8, 8);
        x24 = tab + (uint64_t)(int64_t)(int32_t)get32(tab) + (x1 >> 9) * 64;
        w25 = ((uint32_t)x1 >> 1) & 0xff;
        const uint64_t prims = x24 + 8 + (uint64_t)(int64_t)(int32_t)get32(x24 + 8);
        const uint64_t verts = x24 + 0x10 + (uint64_t)(int64_t)(int32_t)get32(x24 + 0x10);
        const uint32_t pw = get32(prims + 4 * w25);
        const uint32_t ix[4] = {pw & 0xff, (pw >> 8) & 0xff, (pw >> 16) & 0xff, pw >> 24};
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++) {
                float f;
                if (get32(x24 + 0x20) != 0x7fffffffu)
                    f = (float)(int32_t)(get32(x24 + 0x20 + 4 * j) + get16(verts + 6 * ix[i] + 2 * j)) * getf(x21 + 0x50 + 4 * j);
                else
                    f = getf(verts + 12 * ix[i] + 4 * (j < 3 ? j : 2));
                v[i][j] = f * getf(sp + 0x10 + 4 * j);
            }
        quad = ix[3] < ix[1] && ix[2] != ix[3];
        w22 = quad ? 0x6c3 : 0x2c3;
        memcpy(r->fr5[0], v[0], 16), memcpy(r->fr5[1], v[3], 16), memcpy(r->fr5[2], v[1], 16), memcpy(r->fr5[3], v[2], 16);
        memcpy(r->fr5[4], v[3], 16);
    } else {
        memcpy(v[0], window + sp + 0x30, 16), memcpy(v[1], window + sp + 0x60, 16), memcpy(v[2], window + sp + 0x70, 16);
        memcpy(v[3], window + sp + 0x80, 16);
    }
    float d[4];
    if (quad) memcpy(d, r->decoded ? (const void *)v[3] : (const void *)(window + sp + 0x40), 16);
    else memcpy(d, v[0], 16);
    const float *t[4] = {v[0], v[1 + tri], v[2 + tri], d};
    if (get32(sp + 0x2c)) { const float *k = t[1]; t[1] = t[quad ? 3 : 2], t[quad ? 3 : 2] = k; }
    for (int i = 0; i < 4; i++) memcpy(r->tri + 12 * i, t[i], 12);
    r->flags = (uint16_t)w22;
    if (get32(x24 + 0x1c)) {
        const uint8_t byte = window[x24 + 0x18 + (uint64_t)(int64_t)(int32_t)get32(x24 + 0x18) + (w25 >> 2)];
        if ((byte >> (tri | (w25 & 3) << 1)) & 1) r->flags |= 0x20;
    }
    const uint64_t table = x21 + 0x60 + (uint64_t)(int64_t)(int32_t)get32(x21 + 0x60);
    const uint32_t count = get32(x21 + 0x64);
    if (count == 2) r->material = get16(table + 4);
    else {   /* the last entry whose key is not above the triangle's (the table here is sorted, a key above all after it) */
        uint32_t i = 0;
        while (get32(table + 8 * (i + 1)) <= (uint32_t)x1) i++;
        r->material = get16(table + 8 * i + 4);
    }
    r->quad = quad, r->w25 = w25, r->x24 = x24, r->x1 = x1;
}
static void walk_ctx(Ctx *c, uint32_t key, int mirror) {
    ctx_fill(c);
    c->x[19] = 0x70000, c->x[20] = ST, c->x[21] = SH, c->x[28] = 6, c->x[31] = SPF;
    put32(ST + 0x28, key << 8);
    put64(SPF + 8, SH + 0x88), put32(SPF + 0x2c, (uint32_t)mirror);
    for (int i = 0; i < 4; i++) putf(SPF + 0x10 + 4 * i, i == 0 && mirror ? -1.0f : i == 3 ? 0.0f : 1.5f);
}
static void walk_same(const Ctx *c, const RefWalk *r) {
    CHECK(!memcmp(window + BUF + 0x950, r->tri, 48));
    CHECK(get16(BUF + 0x98c) == r->flags && get16(BUF + 0x118) == r->material);
    if (r->decoded) {
        static const int at[5] = {0x30, 0x40, 0x60, 0x70, 0x80};
        for (int i = 0; i < 5; i++) CHECK(!memcmp(window + SPF + at[i], r->fr5[i], 16));
        CHECK(c->x[22] == r->flags - (r->flags & 0x20u) && c->x[26] == r->quad);
    }
    CHECK(c->x[24] == r->x24 && (uint32_t)c->x[25] == r->w25 && (uint32_t)c->x[27] == ((uint32_t)r->x1 & ~1u));
    CHECK(c->x[0] == r->material && c->x[1] == r->x1 && c->x[23] == (r->x1 & 1) && c->x[8] == BUF + 0x95c && c->x[30] == 0x81a01514ull);
    CHECK(c->n == 0 && c->c == 0 && c->v == 0 && c->z == !r->quad);
    CHECK(c->x[19] == 0x70000 && c->x[20] == ST && c->x[21] == SH && c->x[28] == 6 && c->x[31] == SPF);
}

/* ---- the triangle set-up and the quaternion matrix: references */
#define TBUF 0x80000ull
#define SHP 0x90000ull
static void tri_scene(float size) {
    const float cx = frand(-2000, 2000), cy = frand(-50, 300), cz = frand(-2000, 2000);
    for (int v = 0; v < 4; v++)
        for (int j = 0; j < 3; j++) putf(TBUF + 0x950 + 12 * v + 4 * j, (j == 0 ? cx : j == 1 ? cy : cz) + frand(-size, size));
    put64(TBUF + 0x980, 0xabcdef0123ull + rnd()), putf(TBUF + 0x988, 0.05f), put16(TBUF + 0x98c, (rnd() & 1) ? 0x6c3 : 0x2e3);
    memset(window + SHP, 0x5a, 0x100);
    put32(SHP + 0x38, 0x70 - 0x38), put32(SHP + 0x40, 0xa0 - 0x40), put32(SHP + 0x50, 0xe0 - 0x50);
}
static void ref_tri(uint8_t *shape) {   /* what f_80171a90(TBUF, SHP) leaves at SHP, into a copy */
    float a[3], b[3], cc[3], e1[3], e2[3], n[3], pl[4];
    memcpy(shape, window + SHP, 0x100);
    memcpy(a, window + TBUF + 0x950, 12), memcpy(b, window + TBUF + 0x95c, 12), memcpy(cc, window + TBUF + 0x968, 12);
    for (int i = 0; i < 3; i++) e1[i] = b[i] - a[i], e2[i] = cc[i] - a[i];
    n[0] = e1[1] * e2[2] - e2[1] * e1[2], n[1] = e1[2] * e2[0] - e2[2] * e1[0], n[2] = e1[0] * e2[1] - e2[0] * e1[1];
    const float len2 = (n[0] * n[0] + n[1] * n[1]) + n[2] * n[2];
    uint32_t lb;
    memcpy(&lb, &len2, 4);
    const float inv = (lb & 0x7f800000u) ? 1.0f / sqrtf(len2) : 0.0f;
    const float dot = a[2] * n[2] + (a[0] * n[0] + a[1] * n[1]);
    for (int i = 0; i < 3; i++) pl[i] = inv * n[i];
    pl[3] = inv * -dot;
    const uint16_t flags = get16(TBUF + 0x98c);
    memcpy(shape + 0x70, window + TBUF + 0x950, 48);
    if (!(flags & 0x400)) memcpy(shape + 0x70 + 36, shape + 0x70 + 24, 12);
    const uint32_t count = (flags & 0x400) ? 4 : 3;
    memcpy(shape + 0x3c, &count, 4);
    shape[0xe0 + 3] = 3, shape[0xe0 + 7] = 3;
    for (int i = 0; i < 4; i++) {
        float p[4];
        for (int j = 0; j < 4; j++) p[j] = i == 1 ? -pl[j] : pl[j];
        memcpy(shape + 0xa0 + 16 * i, p, 16);
    }
    memcpy(shape + 0x1a, &flags, 2), memcpy(shape + 0x30, window + TBUF + 0x980, 8), memcpy(shape + 0x68, window + TBUF + 0x988, 4);
}
#define QIN 0xa0000ull
#define QOUT 0xa1000ull
static void ref_quat(float m[12]) {
    float q[4], d[4];
    memcpy(q, window + QIN, 16);
    for (int i = 0; i < 4; i++) d[i] = q[i] + q[i];
    const float pz = q[2] * d[2], ax = d[0] * q[0], ay = d[1] * q[0], az = d[2] * q[0], by = d[1] * q[1], bz = d[2] * q[1];
    const float ex = d[0] * q[3], ey = d[1] * q[3], ez = d[2] * q[3];
    m[0] = (1.0f - pz) - by, m[1] = ay + ez, m[2] = az - ey, m[3] = bz - ex;
    m[4] = ay - ez, m[5] = (1.0f - pz) - ax, m[6] = bz + ex, m[7] = az + ey;
    m[8] = az + ey, m[9] = bz - ex, m[10] = (1.0f - ax) - by, m[11] = 0.0f;
}
static void quat_scene(void) {
    float q[4], n2 = 0;
    for (int j = 0; j < 4; j++) q[j] = frand(-1, 1), n2 += q[j] * q[j];
    for (int j = 0; j < 4; j++) putf(QIN + 4 * j, (rnd() % 9 == 0) ? 0.0f : q[j] / sqrtf(n2));
    memset(window + QOUT, 0x77, 64);
}
static int lifted_calls, lifted_wrong;
static void lifted_tri(Ctx *c) {   /* the stand-in for the lifted f_80171a90: the host's own answer (an exact lift), or a wrong one */
    SolverTri t;
    lifted_calls++;
    CHECK(tri_answer(c, &t) > 0);
    tri_apply(c, &t);
    if (lifted_wrong) window[t.plane + 5] ^= 1;
}
static void lifted_quat(Ctx *c) {
    SolverQuat t;
    lifted_calls++;
    CHECK(quat_answer(c, &t) > 0);
    memcpy(GP(t.out), t.m, 48);
    for (int i = 0; i < 13; i++) memcpy(c->vreg[quat_vreg[i]], t.v[i], 16);
    if (lifted_wrong) c->vreg[7][0] ^= 0x100;
}
static void lifted_count(Ctx *c) { (void)c; lifted_calls++; }
static void lifted_never(Ctx *c) { (void)c; fprintf(stderr, "FAIL: the lifted routine was called\n"); exit(1); }

/* ---- within, f_803be11c(x0 = B, x1 = A, x2 = the tolerance): the reference, from its instructions: per lane the
   largest of the three |A - B| (FABD, FMAX), all ones where the tolerance is not below it (FCMGE) */
#define WA 0xb0000ull
#define WB 0xb1000ull
#define WT 0xb2000ull
static float signed_zero(void) { return (rnd() & 1) ? -0.0f : 0.0f; }
static void within_scene(int kind) {   /* 0 close or not, 1 zeros of both signs and exact differences, 2 the same vectors */
    const float tol = kind == 1 ? ((rnd() & 1) ? signed_zero() : 0.5f) : 1e-3f;
    for (int j = 0; j < 12; j++) {
        float a = frand(-50, 50), b = a + ((rnd() % 8) ? frand(-1e-3f, 1e-3f) * 0.9f : frand(-4e-3f, 4e-3f));
        if (kind == 1) a = (rnd() & 1) ? signed_zero() : 0.25f * (float)(int)(rnd() % 9), b = (rnd() & 1) ? signed_zero() : a + 0.5f * (float)((int)(rnd() % 3) - 1);
        if (kind == 2) b = a;
        putf(WA + 4 * j, a), putf(WB + 4 * j, b);
    }
    putf(WT, tol);
}
static uint32_t ref_within(uint64_t a, uint64_t b, uint64_t t, uint32_t k[4]) {
    for (int j = 0; j < 4; j++) {
        float m = 0;
        for (int i = 0; i < 3; i++) {
            const float d = fabsf(getf(a + 16 * i + 4 * j) - getf(b + 16 * i + 4 * j));
            if (i == 0 || d > m) m = d;
        }
        k[j] = getf(t) >= m ? 0xffffffffu : 0;
    }
    return k[0] & k[1] & k[2];
}
/* ---- corner, f_81a043b0(x0 = a box shape, x1 = a direction, x2 = out): the reference, from its instructions: the
   index's bit i is set where R_i . D < 0, summed as z + (x + y); the vertex's 12 bytes and the word index | 0x3f000000 */
#define CSH 0xc0000ull
#define CVT 0xc0400ull
#define CDR 0xc1000ull
#define COUT 0xc2000ull
static void corner_scene(int kind) {   /* 0 any rows and direction, 1 zeros of both signs and unit values */
    static const float unit[6] = {1.0f, -1.0f, 0.5f, 0.0f, -0.0f, 2.0f};
    for (uint64_t a = CSH; a < CSH + 0xb0; a += 4) put32(a, rnd());
    put32(CSH + 0x38, (uint32_t)(CVT - (CSH + 0x38)));
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 4; j++) putf(CSH + 0x80 + 16 * i + 4 * j, kind ? ((rnd() & 1) ? signed_zero() : unit[rnd() % 6]) : frand(-1, 1));
    for (int j = 0; j < 4; j++) putf(CDR + 4 * j, kind ? ((rnd() & 1) ? signed_zero() : unit[rnd() % 6]) : frand(-1, 1));
    put32(CSH + 0x8c, rnd()), put32(CSH + 0x9c, rnd()), put32(CDR + 12, rnd());   /* (R0.w, R1.w, D.w: no operands, any bits) */
    for (int i = 0; i < 24; i++) put32(CVT + 4 * i, rnd());                       /* (the vertices are copied: any bits) */
    memset(window + COUT - 16, 0x66, 48);
}
static uint32_t ref_corner(uint64_t shape, uint64_t dir, uint8_t out[16]) {
    const uint64_t x0 = shape + 0x38, verts = x0 + (uint64_t)(int64_t)(int32_t)get32(x0);
    uint32_t index = 0;
    for (int i = 0; i < 3; i++) {
        const uint64_t r = x0 + 0x48 + 16 * i;
        const float sum = getf(r + 8) * getf(dir + 8) + (getf(r) * getf(dir) + getf(r + 4) * getf(dir + 4));
        if (sum < 0.0f) index |= 1u << i;
    }
    const uint32_t word = index | 0x3f000000u;
    memcpy(out, window + verts + 12 * index, 12), memcpy(out + 12, &word, 4);
    return index;
}
static void lifted_corner(Ctx *c) {   /* the stand-in for the lifted f_81a043b0: the host's answer, or a wrong byte */
    SolverCorner t;
    lifted_calls++;
    CHECK(corner_answer(c, &t) > 0);
    corner_apply(c, &t);
    if (lifted_wrong) window[t.out + 13] ^= 1;
}
/* ---- capbox, f_8174bb00(x0 = a shape of two vertices and a radius, x1 = a transform, x2 = out): the reference, from
   its instructions, a lane at a time. Returns the lanes whose two points are zeros of different signs */
#define PSH 0xd0000ull
#define PVT 0xd0400ull
#define PTR 0xd1000ull
#define POUT 0xd2000ull
static void capbox_scene(int kind) {   /* 0 any transform and points, 1 zeros of both signs and unit values, 2 see below */
    static const float unit[6] = {1.0f, -1.0f, 0.5f, 0.0f, -0.0f, 2.0f};
    for (uint64_t a = PSH; a < PSH + 0x70; a += 4) put32(a, rnd());
    put32(PSH + 0x38, (uint32_t)(PVT - (PSH + 0x38)));
    putf(PSH + 0x68, kind ? ((rnd() % 3) ? signed_zero() : 0.5f) : 0.25f);
    for (int j = 0; j < 12; j++) putf(PTR + 4 * j, kind ? ((rnd() % 3) ? signed_zero() : unit[rnd() % 6]) : frand(-1, 1));
    for (int j = 0; j < 8; j++) putf(PTR + 0x30 + 4 * j, kind ? ((rnd() % 4) ? signed_zero() : unit[rnd() % 6]) : j < 4 ? frand(-500, 500) : frand(-1, 1));
    for (int j = 0; j < 6; j++) putf(PVT + 4 * j, kind ? ((rnd() & 1) ? signed_zero() : unit[rnd() % 6]) : frand(-1, 1));
    if (kind == 2) {   /* one point -0 in every lane whose position is -0, the other +0: columns of zeros of the sign that
                          makes each product with the first point -0, the second point the first with one coordinate negated */
        const int flip = (int)(rnd() % 3), swap = (int)(rnd() & 1);
        for (int i = 0; i < 3; i++) {
            const float a = (rnd() & 1) ? frand(0.5f, 2) : -frand(0.5f, 2);
            for (int l = 0; l < 4; l++) putf(PTR + 0x10 * i + 4 * l, a > 0 ? -0.0f : 0.0f);
            putf(PVT + (swap ? 12 : 0) + 4 * i, a), putf(PVT + (swap ? 0 : 12) + 4 * i, i == flip ? -a : a);
        }
        for (int l = 0; l < 4; l++) putf(PTR + 0x30 + 4 * l, (rnd() % 4) ? -0.0f : 0.0f), putf(PTR + 0x40 + 4 * l, -0.0f);
        putf(PSH + 0x68, (rnd() & 1) ? signed_zero() : 0.5f);
    }
    memset(window + POUT - 16, 0x55, 64);
}
typedef struct { float box[8], lo[4], az[4], bz[4]; } RefCapbox;
static int ref_capbox(uint64_t shape, uint64_t tr, RefCapbox *w) {
    const uint64_t verts = shape + 0x38 + (uint64_t)(int64_t)(int32_t)get32(shape + 0x38);
    const float r = getf(shape + 0x68);
    int mixed = 0;
    for (int l = 0; l < 4; l++) {
        const float t0 = getf(tr + 4 * l), t1 = getf(tr + 0x10 + 4 * l), t2 = getf(tr + 0x20 + 4 * l), t3 = getf(tr + 0x30 + 4 * l);
        const float e = getf(tr + 0x40 + 4 * (l < 3 ? l : 2));
        w->az[l] = t2 * getf(verts + 8), w->bz[l] = t2 * getf(verts + 20);
        const float pa = t3 + ((w->az[l] + (t0 * getf(verts) + t1 * getf(verts + 4))) + e);
        const float pb = t3 + (e + ((t0 * getf(verts + 12) + t1 * getf(verts + 16)) + w->bz[l]));
        float lo = pa < pb ? pa : pb, hi = pa > pb ? pa : pb;
        if (pa == 0.0f && pb == 0.0f) {   /* (Arm's FMIN, FMAX of two zeros: -0 if either is, +0 unless both are -0) */
            lo = signbit(pa) || signbit(pb) ? -0.0f : 0.0f, hi = signbit(pa) && signbit(pb) ? -0.0f : 0.0f;
            mixed += !signbit(pa) != !signbit(pb);
        }
        w->lo[l] = lo, w->box[l] = lo - r, w->box[4 + l] = hi + r;
    }
    return mixed;
}
static void lifted_capbox(Ctx *c) {   /* the stand-in for the lifted f_8174bb00: the host's answer, or a wrong byte */
    SolverCapbox t;
    lifted_calls++;
    CHECK(capbox_answer(c, &t) > 0);
    capbox_apply(c, &t);
    if (lifted_wrong) window[t.out + 0x1b] ^= 0x80;
}
static void lifted_within(Ctx *c) {   /* the stand-in for the lifted f_803be11c: the host's answer, or a wrong register */
    SolverWithin t;
    lifted_calls++;
    CHECK(within_answer(c, &t) > 0);
    within_apply(c, &t);
    if (lifted_wrong) c->vreg[1][1] ^= 1ull << 40;
}
static long total(int k, int s) { return solver_total[k][s] + solver_local[k][s]; }

static void run_off(void) {
    Ctx c, before;
    walk_scene(9), tri_scene(3), quat_scene(), within_scene(0), corner_scene(0), capbox_scene(0);
    walk_ctx(&c, 5, 0);
    snapshot(), before = c;
    CHECK(hos_solver_live == 1);
    CHECK(hos_solver_81a012e0(&c) == 0 && hos_solver_live == 0);
    hos_solver_81a012e0_exit(&c);
    c.x[0] = TBUF, c.x[1] = SHP;
    before = c;
    CHECK(hos_solver_80171a90(&c, lifted_never) == 0);
    c.x[0] = QOUT, c.x[1] = QIN;
    CHECK(hos_solver_80168130(&c, lifted_never) == 0);
    c.x[0] = WB, c.x[1] = WA, c.x[2] = WT;
    CHECK(hos_solver_803be11c(&c, lifted_never) == 0);
    c.x[0] = CSH, c.x[1] = CDR, c.x[2] = COUT;
    CHECK(hos_solver_81a043b0(&c, lifted_never) == 0);
    c.x[0] = PSH, c.x[1] = PTR, c.x[2] = POUT;
    CHECK(hos_solver_8174bb00(&c, lifted_never) == 0);
    c.x[0] = before.x[0], c.x[1] = before.x[1], c.x[2] = before.x[2];
    CHECK(untouched() && !memcmp(&c, &before, sizeof c) && !logged_lines);
    printf("PASS: off: every hook answers 0, writes nothing and clears the splices' gate\n");
}

static void run_on(void) {
    Ctx c, before;
    RefWalk r;
    long walked = 0, decoded = 0, quads = 0, flagged = 0, mirrored = 0;
    /* ---- the walk: every key of both sections, both triangles, with and without a mirroring scale, two table kinds */
    for (int pass = 0; pass < 4; pass++) {
        walk_scene(pass == 3 ? 2 : 9);
        uint32_t x27 = 0xffffffffu;
        Ctx keep;
        memset(&keep, 0, sizeof keep);
        for (uint32_t i = 0; i < 4 * NPRIM; i++) {
            const uint32_t sec = i / (2 * NPRIM), key = pass == 2 ? (sec << 9 | (rnd() % NPRIM) << 1 | (rnd() & 1)) : (sec << 9 | (i % (2 * NPRIM)));
            walk_ctx(&c, key, pass == 1);
            if (x27 != 0xffffffffu) c.x[22] = keep.x[22], c.x[24] = keep.x[24], c.x[25] = keep.x[25], c.x[26] = keep.x[26];
            c.x[27] = x27;
            ref_walk(&c, &r);
            memset(marks, 0, sizeof marks);
            CHECK(hos_solver_81a012e0(&c) == 1);
            walk_same(&c, &r);
            CHECK(marks[BUF >> 12] && !marks[SPF >> 12]);
            keep = c, x27 = (uint32_t)c.x[27];
            walked++, decoded += r.decoded, quads += r.quad, flagged += (r.flags >> 5) & 1, mirrored += pass == 1;
        }
    }
    CHECK(walked == 16 * NPRIM && decoded > walked / 3 && decoded < walked && quads > 20 && quads < walked - 20 && flagged > 20);
    CHECK(total(K_WALK, S_NATIVE) == walked);
    printf("PASS: on: the walk's body is the reference's over %ld triangles (%ld decoded, %ld of quads, %ld flagged, %ld mirrored): "
           "bytes, registers, flags, the buffer's page marked and the stack's not\n", walked, decoded, quads, flagged, mirrored);
    /* left to the lifted code, untouched: float modes and values (a decode), addresses, overlap */
    walk_scene(9);
#define WALK_LEFT(setup, why) do { walk_ctx(&c, 7, 0); c.x[27] = 0xffffffffu; setup; snapshot(), before = c; \
        const long was = total(K_WALK, why); CHECK(hos_solver_81a012e0(&c) == 0 && untouched() && !memcmp(&c, &before, sizeof c)); \
        CHECK(total(K_WALK, why) == was + 1); } while (0)
    WALK_LEFT(c.fpcr = 1u << 25, S_GATE);                       /* default NaN */
    WALK_LEFT(c.fpcr = 3u << 22, S_GATE);                       /* round towards zero */
    WALK_LEFT(c.fpcr = 1ull << 32, S_GATE);                     /* the lift's own inhibit bit */
    WALK_LEFT(c.fpsr = 0, S_GATE);                              /* IXC not set yet */
    WALK_LEFT(put32(SPF + 0x10, 0x7fc00000u), S_CLASS);         /* a NaN scale */
    WALK_LEFT(put32(SH + 0x54, 0x00000001u), S_CLASS);          /* a subnormal quantum */
    WALK_LEFT(putf(SH + 0x58, 0x1p70f), S_CLASS);               /* a product past the proven range */
    putf(SH + 0x54, 1.0f / 128), putf(SH + 0x58, 1.0f / 128);
    WALK_LEFT(put64(ST, WINDOW - 0x900), S_RANGE);              /* the buffer's triangle past the window */
    WALK_LEFT(put64(ST, MAT - 0x118), S_ALIAS);                 /* the buffer's material word on the table the search reads */
    WALK_LEFT(put64(ST, SPF + 0x40 - 0x950), S_ALIAS);          /* the buffer's triangle on the frame's vertices */
    put64(ST, BUF);
    WALK_LEFT(c.x[28] = 12, S_OTHER);                           /* the stride register not the routine's 6 */
    WALK_LEFT(put32(SH + 0x64, 0x80000), S_RANGE);              /* a material table that runs past the window */
    WALK_LEFT(put32(SH + 0x64, 0x7fffffff), S_OTHER);           /* ... of more entries than the host takes */
    WALK_LEFT(put32(SH + 0x64, 9); put32(MAT, 100), S_OTHER);   /* ... whose first key is above the triangle's: no end */
    put32(SH + 0x64, 9), put32(MAT, 0);
    /* the frame's vertices again: no arithmetic, so any float mode */
    walk_ctx(&c, 6, 0);
    c.x[27] = 0xffffffffu;
    CHECK(hos_solver_81a012e0(&c) == 1);
    {
        Ctx k2 = c;
        walk_ctx(&c, 7, 0);
        c.x[22] = k2.x[22], c.x[24] = k2.x[24], c.x[25] = k2.x[25], c.x[26] = k2.x[26], c.x[27] = k2.x[27];
        c.fpcr = 1u << 25, c.fpsr = 0;
        ref_walk(&c, &r);
        CHECK(!r.decoded && hos_solver_81a012e0(&c) == 1);
        walk_same(&c, &r);
        CHECK(c.fpsr == 0);
    }
    printf("PASS: on: another float mode, IXC clear, a NaN, a subnormal, a value past the range, memory past the window and a "
           "write a later read would see are left to the lifted code untouched; the frame's vertices need no float mode\n");
    /* ---- the triangle set-up */
    uint8_t want[0x100];
    long tris = 0, quads3 = 0;
    for (int i = 0; i < 4000; i++) {
        tri_scene(i % 5 == 0 ? 0.05f : 4.0f);
        if (i % 50 == 0) memcpy(window + TBUF + 0x95c, window + TBUF + 0x950, 12);   /* a degenerate triangle: no plane */
        ctx_fill(&c);
        c.x[0] = TBUF, c.x[1] = SHP;
        ref_tri(want);
        before = c;
        memset(marks, 0, sizeof marks);
        CHECK(hos_solver_80171a90(&c, lifted_never) == 1);
        CHECK(!memcmp(window + SHP, want, 0x100));
        CHECK(c.x[0] == SHP && c.x[9] == 3 && c.x[11] == SHP + 0x50 && c.x[12] == ((uint64_t)get32(TBUF + 0x984) << 32 | get32(TBUF + 0x980)));
        CHECK(c.fpsr == before.fpsr && c.x[19] == before.x[19] && c.x[30] == before.x[30] && c.z == 0 && c.c == 1 && c.v == 0 && c.n == 0);
        CHECK(!memcmp(c.vreg[1], want + 0xb0, 16) && (uint32_t)c.vreg[0][0] == get32(TBUF + 0x988) && c.vreg[0][1] == 0);
        CHECK(marks[SHP >> 12] && !marks[TBUF >> 12]);
        tris++, quads3 += (get16(TBUF + 0x98c) >> 10) & 1;
    }
    CHECK(total(K_TRI, S_NATIVE) == tris && quads3 > 500 && quads3 < 3500);
    tri_scene(3);
#define TRI_LEFT(setup, why) do { tri_scene(3); ctx_fill(&c); c.x[0] = TBUF, c.x[1] = SHP; setup; snapshot(), before = c; \
        const long was = total(K_TRI, why); CHECK(hos_solver_80171a90(&c, lifted_never) == 0 && untouched() && !memcmp(&c, &before, sizeof c)); \
        CHECK(total(K_TRI, why) == was + 1); } while (0)
    TRI_LEFT(c.fpcr = 1u << 25, S_GATE);
    TRI_LEFT(c.fpsr = 0x0f, S_GATE);
    TRI_LEFT(put32(TBUF + 0x960, 0x7f800000u), S_CLASS);        /* an infinite coordinate */
    TRI_LEFT(for (int j = 0; j < 9; j++) putf(TBUF + 0x950 + 4 * j, 1e-18f * (float)(j * j + 1)), S_CLASS);   /* a normal too small */
    TRI_LEFT(put32(SHP + 0x40, 0), S_OTHER);                    /* a plane array at offset 0 */
    TRI_LEFT(put32(SHP + 0x38, (uint32_t)(0xa0 + 0x10 - 0x38)), S_ALIAS);   /* the vertices on the planes */
    TRI_LEFT(put32(SHP + 0x40, (uint32_t)(0x60 - 0x40)), S_ALIAS);          /* the planes on the shape's float word */
    TRI_LEFT(c.x[1] = WINDOW - 0x40, S_RANGE);
    TRI_LEFT(memset(one_page + 0xa30, 0xff, 4), S_CLASS);       /* the constant not a number */
    memcpy(one_page + 0xa30, (float[]){1.0f, 1.0f}, 8);
    printf("PASS: on: the triangle set-up is the reference's over %ld triangles (%ld quads): the shape's bytes, registers, flags, "
           "marks; float modes, values, a missing array, overlaps and the window's end are left to the lifted code untouched\n", tris, quads3);
    /* ---- the quaternion matrix */
    long quats = 0;
    for (int i = 0; i < 4000; i++) {
        float m[12];
        quat_scene();
        ctx_fill(&c);
        c.x[0] = QOUT, c.x[1] = QIN;
        ref_quat(m);
        before = c;
        CHECK(hos_solver_80168130(&c, lifted_never) == 1);
        CHECK(!memcmp(window + QOUT, m, 48) && window[QOUT + 48] == 0x77);
        CHECK(!memcmp(c.x, before.x, sizeof c.x) && c.fpsr == before.fpsr && c.n == 1 && c.z == 1);
        CHECK(!memcmp(c.vreg[17], m, 16) && !memcmp(c.vreg[7], m + 4, 16) && !memcmp(c.vreg[18], m + 8, 16) && c.vreg[8][0] == before.vreg[8][0]);
        quats++;
    }
    CHECK(total(K_QUAT, S_NATIVE) == quats);
#define QUAT_LEFT(setup, why) do { quat_scene(); putf(QIN, 0.5f), putf(QIN + 4, 0.5f), putf(QIN + 8, 0.5f), putf(QIN + 12, 0.5f); \
        ctx_fill(&c); c.x[0] = QOUT, c.x[1] = QIN; setup; snapshot(), before = c; \
        const long was = total(K_QUAT, why); CHECK(hos_solver_80168130(&c, lifted_never) == 0 && untouched() && !memcmp(&c, &before, sizeof c)); \
        CHECK(total(K_QUAT, why) == was + 1); } while (0)
    QUAT_LEFT(c.fpcr = 2u << 22, S_GATE);
    QUAT_LEFT(c.fpsr = 0, S_GATE);
    QUAT_LEFT(put32(QIN + 4, 0x7fc00000u), S_CLASS);
    QUAT_LEFT(putf(QIN + 8, 1e-25f), S_CLASS);                  /* a product below the proven range */
    QUAT_LEFT(c.x[0] = WINDOW - 40, S_RANGE);
    printf("PASS: on: the quaternion's matrix is the reference's over %ld quaternions; float modes, values and the window's end "
           "are left to the lifted code untouched\n", quats);
    /* ---- within: three vectors within a tolerance of three others */
    long withins = 0, held = 0, zeroed = 0;
    for (int i = 0; i < 6000; i++) {
        uint32_t k[4];
        const int kind = i % 3 == 1 ? 1 : i % 10 == 0 ? 2 : 0;
        within_scene(kind);
        ctx_fill(&c);
        c.x[0] = WB, c.x[1] = WA, c.x[2] = WT;
        if (i % 7 == 0) c.x[0] = WA;                      /* (the two sets the same memory: nothing is written, any overlap is fine) */
        if (i % 11 == 0) c.x[2] = WA + 4 * (rnd() % 12);  /* (the tolerance one of the floats) */
        const uint32_t w8 = ref_within(c.x[1], c.x[0], c.x[2], k);
        const uint64_t b2[2] = {(uint64_t)get32(c.x[0] + 0x24) << 32 | get32(c.x[0] + 0x20), (uint64_t)get32(c.x[0] + 0x2c) << 32 | get32(c.x[0] + 0x28)};
        snapshot(), before = c;
        memset(marks, 0, sizeof marks);
        CHECK(hos_solver_803be11c(&c, lifted_never) == 1);
        CHECK(c.x[0] == (w8 ? 1u : 0u) && c.x[8] == w8 && c.n == !!w8 && c.z == !w8 && c.c == 1 && c.v == 0);
        CHECK(c.vreg[0][0] == ((uint64_t)(k[1] & k[2]) << 32 | w8) && c.vreg[0][1] == ((uint64_t)(k[1] & k[2] & k[3]) << 32 | (k[1] & k[2])));
        CHECK(c.vreg[1][0] == ((uint64_t)(k[1] & k[2]) << 32 | (k[1] & k[2])) && c.vreg[1][1] == c.vreg[1][0]);
        CHECK(c.vreg[2][0] == ((uint64_t)k[2] << 32 | k[2]) && c.vreg[2][1] == c.vreg[2][0] && !memcmp(c.vreg[3], b2, 16));
        c.x[0] = before.x[0], c.x[8] = before.x[8], c.n = c.z = c.c = c.v = 1;
        memcpy(c.vreg, before.vreg, 4 * 16);
        CHECK(!memcmp(&c, &before, sizeof c) && untouched());   /* (nothing else changed, no memory written) */
        for (size_t q = 0; q < sizeof marks; q++) CHECK(!marks[q]);
        withins++, held += w8 & 1, zeroed += kind == 1;
    }
    CHECK(total(K_WITHIN, S_NATIVE) == withins && held > 1000 && held < withins - 1000 && zeroed > 1500);
#define WITHIN_LEFT(setup, why) do { within_scene(0); ctx_fill(&c); c.x[0] = WB, c.x[1] = WA, c.x[2] = WT; setup; snapshot(), before = c; \
        const long was = total(K_WITHIN, why); CHECK(hos_solver_803be11c(&c, lifted_never) == 0 && untouched() && !memcmp(&c, &before, sizeof c)); \
        CHECK(total(K_WITHIN, why) == was + 1); } while (0)
    WITHIN_LEFT(c.fpcr = 1u << 25, S_GATE);
    WITHIN_LEFT(c.fpcr = 1u << 22, S_GATE);
    WITHIN_LEFT(c.fpsr = 0, S_GATE);
    WITHIN_LEFT(put32(WA + 0x2c, 0x7fc00000u), S_CLASS);         /* a NaN in the lane that is not part of the answer */
    WITHIN_LEFT(put32(WB + 4, 0x7f800001u), S_CLASS);            /* a signalling NaN */
    WITHIN_LEFT(put32(WT, 0xff800000u), S_CLASS);                /* an infinite tolerance */
    WITHIN_LEFT(put32(WT, 0x00000001u), S_CLASS);                /* a subnormal tolerance */
    WITHIN_LEFT(putf(WB + 0x14, 0x1p63f), S_CLASS);              /* a value past the proven range */
    WITHIN_LEFT(c.x[1] = WINDOW - 0x2c, S_RANGE);
    WITHIN_LEFT(c.x[2] = WINDOW - 2, S_RANGE);
    printf("PASS: on: the tolerance test is the reference's over %ld calls (%ld within, %ld of zeros of both signs and exact "
           "differences): registers, flags, no memory and no mark; float modes, values and the window's end are left to the "
           "lifted code untouched\n", withins, held, zeroed);
    /* ---- corner: a box's support vertex */
    long corners = 0, seen[8] = {0}, on_input = 0;
    for (int i = 0; i < 6000; i++) {
        uint8_t want[16];
        corner_scene(i % 3 == 1);
        ctx_fill(&c);
        c.x[0] = CSH, c.x[1] = CDR, c.x[2] = COUT;
        /* (everything is read before the write: the vertex over the direction, the rows, the vertices, the array's offset) */
        if (i % 8 == 0) c.x[2] = (uint64_t[]){CDR, CSH + 0x80, CSH + 0x9c, CVT + 12 * (rnd() % 8) - 4, CSH + 0x38, CSH + 0x34}[rnd() % 6], on_input++;
        const uint32_t index = ref_corner(CSH, CDR, want);
        const uint64_t out = c.x[2];
        uint32_t vz;
        memcpy(&vz, want + 8, 4);
        snapshot(), before = c;
        memset(marks, 0, sizeof marks);
        CHECK(hos_solver_81a043b0(&c, lifted_never) == 1);
        CHECK(!memcmp(window + out, want, 16));
        memcpy(snap + out, want, 16);
        CHECK(untouched());                             /* (those 16 bytes and nothing else) */
        CHECK(c.x[0] == CSH + 0x38 && c.x[8] == (index | 0x3f000000u) && c.x[9] == index && c.x[10] == CVT + 12 * index + 8 && c.x[11] == 12);
        CHECK(c.vreg[0][0] == ((uint64_t)vz << 32 | vz) && c.vreg[0][1] == 0 && !memcmp(c.vreg[1], want, 12) && (uint32_t)(c.vreg[1][1] >> 32) == vz);
        CHECK(c.fpsr == before.fpsr && c.x[1] == before.x[1] && c.x[2] == before.x[2] && c.x[12] == before.x[12] && c.n == 1 && c.z == 1 &&
              !memcmp(c.vreg[6], before.vreg[6], 16 * 26));
        for (size_t q = 0; q < sizeof marks; q++) CHECK(marks[q] == (q == out >> 12 || q == (out + 15) >> 12));
        corners++, seen[index]++;
    }
    for (int i = 0; i < 8; i++) CHECK(seen[i] > 100);
    CHECK(total(K_CORNER, S_NATIVE) == corners && on_input == 750);
#define CORNER_LEFT(setup, why) do { corner_scene(0); ctx_fill(&c); c.x[0] = CSH, c.x[1] = CDR, c.x[2] = COUT; setup; snapshot(), before = c; \
        const long was = total(K_CORNER, why); CHECK(hos_solver_81a043b0(&c, lifted_never) == 0 && untouched() && !memcmp(&c, &before, sizeof c)); \
        CHECK(total(K_CORNER, why) == was + 1); } while (0)
    CORNER_LEFT(c.fpcr = 1u << 25, S_GATE);
    CORNER_LEFT(c.fpsr = 0x8f, S_GATE);
    CORNER_LEFT(put32(CSH + 0x94, 0x7fc00000u), S_CLASS);        /* a NaN in a row */
    CORNER_LEFT(put32(CSH + 0xac, 0x7f800000u), S_CLASS);        /* R2.w: an operand of lane 3, whose sum nobody reads */
    CORNER_LEFT(put32(CDR + 4, 0x00400000u), S_CLASS);           /* a subnormal direction */
    CORNER_LEFT(putf(CSH + 0x80, 0x1p40f); putf(CDR, 0x1p40f), S_CLASS);   /* a product past the proven range */
    CORNER_LEFT(c.x[2] = WINDOW - 12, S_RANGE);
    CORNER_LEFT(put32(CSH + 0x38, (uint32_t)(WINDOW - 8 - (CSH + 0x38))), S_RANGE);   /* every vertex past the window's end */
    printf("PASS: on: the box's support vertex is the reference's over %ld calls (every index, %ld with the vertex written over "
           "what was read): the 16 bytes and no other, registers, the mark; float modes, values and the window's end are left "
           "to the lifted code untouched\n", corners, on_input);
    /* ---- capbox: a capsule's bounding box under a transform */
    long boxes = 0, mixed = 0, box_on_input = 0;
    for (int i = 0; i < 6000; i++) {
        RefCapbox w;
        capbox_scene(i % 6 == 5 ? 2 : i % 3 == 1);
        ctx_fill(&c);
        c.x[0] = PSH, c.x[1] = PTR, c.x[2] = POUT;
        /* (everything is read before the write: the box over the transform, the vertices, the array's offset, the radius) */
        if (i % 8 == 0) c.x[2] = (uint64_t[]){PTR, PTR + 0x10, PTR + 0x38, PVT - 0x14, PVT + 8, PSH + 0x38, PSH + 0x50}[rnd() % 7], box_on_input++;
        mixed += ref_capbox(PSH, PTR, &w);
        const uint64_t out = c.x[2], e2[2] = {(uint64_t)get32(PTR + 0x4c) << 32 | get32(PTR + 0x48), 0};
        const uint32_t rb = get32(PSH + 0x68);
        uint8_t t3[16];
        memcpy(t3, window + PTR + 0x30, 16);
        snapshot(), before = c;
        memset(marks, 0, sizeof marks);
        CHECK(hos_solver_8174bb00(&c, lifted_never) == 1);
        CHECK(!memcmp(window + out, w.box, 32));
        memcpy(snap + out, w.box, 32);
        CHECK(untouched());                             /* (those 32 bytes and nothing else) */
        CHECK(c.x[0] == PSH + 0x38 && c.x[8] == PSH + 0x68);
        CHECK(!memcmp(c.vreg[0], w.box + 4, 16) && !memcmp(c.vreg[1], w.box, 16) && !memcmp(c.vreg[3], w.lo, 16));
        CHECK(c.vreg[2][0] == ((uint64_t)rb << 32 | rb) && c.vreg[2][1] == c.vreg[2][0] && !memcmp(c.vreg[4], w.bz, 16));
        CHECK(!memcmp(c.vreg[5], t3, 16) && !memcmp(c.vreg[6], w.az, 16) && !memcmp(c.vreg[7], e2, 16));
        CHECK(c.fpsr == before.fpsr && c.x[1] == before.x[1] && c.x[2] == before.x[2] && c.x[9] == before.x[9] && c.n == 1 && c.z == 1 &&
              !memcmp(c.vreg[8], before.vreg[8], 16 * 24));
        for (size_t q = 0; q < sizeof marks; q++) CHECK(marks[q] == (q == out >> 12 || q == (out + 31) >> 12));
        boxes++;
    }
    CHECK(total(K_CAPBOX, S_NATIVE) == boxes && mixed > 2000 && box_on_input == 750);
#define CAPBOX_LEFT(setup, why) do { capbox_scene(0); ctx_fill(&c); c.x[0] = PSH, c.x[1] = PTR, c.x[2] = POUT; setup; snapshot(), before = c; \
        const long was = total(K_CAPBOX, why); CHECK(hos_solver_8174bb00(&c, lifted_never) == 0 && untouched() && !memcmp(&c, &before, sizeof c)); \
        CHECK(total(K_CAPBOX, why) == was + 1); } while (0)
    CAPBOX_LEFT(c.fpcr = 1u << 25, S_GATE);
    CAPBOX_LEFT(c.fpcr = 2u << 22, S_GATE);
    CAPBOX_LEFT(c.fpsr = 0, S_GATE);
    CAPBOX_LEFT(put32(PTR + 0x1c, 0x7fc00000u), S_CLASS);        /* a NaN in a column's fourth lane */
    CAPBOX_LEFT(put32(PSH + 0x68, 0x00000100u), S_CLASS);        /* a subnormal radius */
    CAPBOX_LEFT(put32(PSH + 0x68, 0x7f800000u), S_CLASS);        /* an infinite radius */
    CAPBOX_LEFT(putf(PTR, 0x1p40f); putf(PVT, 0x1p40f), S_CLASS);   /* a product past the proven range */
    CAPBOX_LEFT(putf(PTR + 0x34, 0x1p62f); putf(PTR + 0x44, 0x1p62f), S_CLASS);   /* a sum past it */
    CAPBOX_LEFT(c.x[2] = WINDOW - 0x1c, S_RANGE);
    CAPBOX_LEFT(c.x[1] = WINDOW - 0x4c, S_RANGE);
    CAPBOX_LEFT(put32(PSH + 0x38, (uint32_t)(WINDOW - 0x14 - (PSH + 0x38))), S_RANGE);   /* the second vertex past the window's end */
    printf("PASS: on: the capsule's bounding box is the reference's over %ld calls (%ld lanes of zeros of different signs, %ld "
           "calls with the box written over what was read): the 32 bytes and no other, registers, the mark; float modes, "
           "values and the window's end are left to the lifted code untouched\n", boxes, mixed, box_on_input);
    hos_solver_end();
    CHECK(logged_lines == 2 && strstr(first_line, "(HOS_NATIVE_SOLVER=1)") && strstr(first_line, "walk f_81a012e0: on the host 1026"));
    CHECK(strstr(last_line, "within f_803be11c: on the host 6000, lifted for FPCR/FPSR 3, addresses 2, overlap 0, values 5, other 0"));
    CHECK(strstr(last_line, "; corner f_81a043b0: on the host 6000, lifted for FPCR/FPSR 2, addresses 2, overlap 0, values 4, other 0"));
    CHECK(strstr(last_line, "; capbox f_8174bb00: on the host 6000, lifted for FPCR/FPSR 3, addresses 3, overlap 0, values 5, other 0"));
    CHECK(!strstr(first_line, "MISMATCHES") && !strstr(last_line, "MISMATCHES"));
    printf("PASS: on: the log line counts each piece's calls on the host and those left to the lifted code by reason\n");
}

static void run_check(void) {
    Ctx c, before;
    SolverWalk w;
    /* ---- the walk: the head's hook answers 0 and keeps its answer; the lifted body (here: the host's own answer applied,
       an exact lift) runs; the exit's hook compares */
    walk_scene(9);
    for (uint32_t key = 0; key < 40; key++) {
        walk_ctx(&c, key, key & 4);
        c.x[27] = 0xffffffffu;
        snapshot(), before = c;
        CHECK(hos_solver_81a012e0(&c) == 0 && untouched() && !memcmp(&c, &before, sizeof c));
        CHECK(walk_answer(&c, &w) > 0);
        walk_apply(&c, &w);
        if (key == 20) window[BUF + 0x957] ^= 0x10;   /* a wrong lift: one byte of the triangle */
        if (key == 30) c.x[12] ^= 8;                  /* ... and one register */
        hos_solver_81a012e0_exit(&c);
    }
    CHECK(total(K_WALK, S_CHECKED) == 40 && total(K_WALK, S_MISMATCH) == 2 && logged_first == 1);
    hos_solver_81a012e0_exit(&c);   /* (an exit with no answer kept: nothing compared) */
    CHECK(total(K_WALK, S_CHECKED) == 40);
    walk_ctx(&c, 3, 0);
    c.x[27] = 0xffffffffu, c.fpcr = 1u << 25;
    CHECK(hos_solver_81a012e0(&c) == 0);
    hos_solver_81a012e0_exit(&c);   /* (the host had no answer: the lifted body's result is not compared) */
    CHECK(total(K_WALK, S_CHECKED) == 40 && total(K_WALK, S_GATE) == 1);
    printf("PASS: check: the walk's lifted body runs and stays; an exact lift is compared equal, a wrong byte and a wrong "
           "register are MISMATCHES (the first logged), a body the host has no answer for is not compared\n");
    /* ---- the leaves: the hook runs the lifted routine itself and compares after it */
    for (int i = 0; i < 30; i++) {
        tri_scene(3);
        ctx_fill(&c);
        c.x[0] = TBUF, c.x[1] = SHP;
        lifted_wrong = i == 12;
        CHECK(hos_solver_80171a90(&c, lifted_tri) == 1);
    }
    CHECK(lifted_calls == 30 && total(K_TRI, S_CHECKED) == 30 && total(K_TRI, S_MISMATCH) == 1);
    lifted_calls = 0;
    for (int i = 0; i < 30; i++) {
        quat_scene();
        ctx_fill(&c);
        c.x[0] = QOUT, c.x[1] = QIN;
        lifted_wrong = i == 7;
        CHECK(hos_solver_80168130(&c, lifted_quat) == 1);
    }
    lifted_calls = 0;
    for (int i = 0; i < 30; i++) {
        within_scene(i % 3);
        ctx_fill(&c);
        c.x[0] = WB, c.x[1] = WA, c.x[2] = WT;
        lifted_wrong = i == 21;
        CHECK(hos_solver_803be11c(&c, lifted_within) == 1);
    }
    CHECK(lifted_calls == 30 && total(K_WITHIN, S_CHECKED) == 30 && total(K_WITHIN, S_MISMATCH) == 1);
    within_scene(0), ctx_fill(&c);
    c.x[0] = WB, c.x[1] = WA, c.x[2] = WT, c.fpsr = 0, lifted_calls = 0, lifted_wrong = 1;
    CHECK(hos_solver_803be11c(&c, lifted_count) == 1);   /* (a call the host has no answer for: the lifted routine runs, nothing compared) */
    CHECK(lifted_calls == 1 && total(K_WITHIN, S_CHECKED) == 30 && total(K_WITHIN, S_MISMATCH) == 1 && total(K_WITHIN, S_GATE) == 1);
    lifted_calls = 0;
    for (int i = 0; i < 30; i++) {
        corner_scene(i & 1);
        ctx_fill(&c);
        c.x[0] = CSH, c.x[1] = CDR, c.x[2] = COUT;
        lifted_wrong = i == 4;
        CHECK(hos_solver_81a043b0(&c, lifted_corner) == 1);
    }
    CHECK(lifted_calls == 30 && total(K_CORNER, S_CHECKED) == 30 && total(K_CORNER, S_MISMATCH) == 1);
    lifted_calls = 0;
    for (int i = 0; i < 30; i++) {
        capbox_scene(i % 3);
        ctx_fill(&c);
        c.x[0] = PSH, c.x[1] = PTR, c.x[2] = POUT;
        lifted_wrong = i == 17;
        CHECK(hos_solver_8174bb00(&c, lifted_capbox) == 1);
    }
    CHECK(lifted_calls == 30 && total(K_CAPBOX, S_CHECKED) == 30 && total(K_CAPBOX, S_MISMATCH) == 1);
    lifted_wrong = 0;
    CHECK(total(K_QUAT, S_CHECKED) == 30 && total(K_QUAT, S_MISMATCH) == 1 && logged_first == 1);
    printf("PASS: check: the leaves run their lifted routine once and compare after it: equal for an exact lift, a MISMATCH "
           "for a wrong byte or register; a call the host has no answer for runs lifted and is not compared\n");
    now_ns += 11000000000ll;
    hos_solver_end();
    CHECK(logged_lines >= 2 && strstr(first_line, "(HOS_NATIVE_SOLVER=check)") && strstr(first_line, "compared 40, MISMATCHES 2") &&
          strstr(last_line, "within f_803be11c: host answers 30,") && strstr(last_line, "compared 30, MISMATCHES 1; corner f_81a043b0: host answers 30,") &&
          strstr(last_line, "compared 30, MISMATCHES 1; capbox f_8174bb00: host answers 30,") &&
          strstr(last_line, "compared 30, MISMATCHES 1; MISMATCHES in all 7"));
    printf("PASS: check: the log line has each piece's compared calls and MISMATCHES, and their sum\n");
}

int main(int argc, char **argv) {
    window = (uint8_t *)calloc(1, WINDOW), snap = (uint8_t *)malloc(WINDOW);
    memcpy(one_page + 0xa30, (float[]){1.0f, 1.0f}, 8);
    const char *mode = argc > 1 ? argv[1] : "on";
#if !SOLVER_HOST
    printf("PASS: no SSE2 on this host: the hooks answer 0\n");
    (void)mode, (void)run_on, (void)run_check;
    run_off();
    return 0;
#else
    if (!strcmp(mode, "off")) run_off();
    else if (!strcmp(mode, "on")) run_on();
    else run_check();
    return 0;
#endif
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
    with tempfile.TemporaryDirectory(prefix="oot-solver-") as tmp:
        tmp = Path(tmp)
        (tmp / "hos.h").write_text(HOS_H.replace("@GATE@", gate()), encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        # (beside the stand-in hos.h: an include in quotes looks in the including file's folder first)
        (tmp / "oot_solver.c").write_text((ROOT / "host" / "oot_solver.c").read_text(encoding="utf-8"), encoding="utf-8")
        exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
        # (oot_solver.c is built inside the fixture: -include longshot_env.h as the build's host files get env_on)
        subprocess.run([cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-ffp-contract=off", "-include", str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h"), "-I", str(tmp),
                        str(tmp / "fixture.c"), "-o", str(exe), "-lm"], check=True)
        env = {k: v for k, v in os.environ.items() if k != "HOS_NATIVE_SOLVER"}
        for mode, value in (("on", None), ("off", "0"), ("off", "off"), ("on", "1"), ("check", "check")):
            run_env = dict(env) if value is None else dict(env, HOS_NATIVE_SOLVER=value)
            r = subprocess.run([str(exe), mode], env=run_env, capture_output=True, text=True)
            print("\n".join(line for line in r.stdout.splitlines() if line.startswith("PASS")))
            if r.returncode:
                raise SystemExit("FAIL (HOS_NATIVE_SOLVER=%s, %s):\n%s%s" % (value, mode, r.stdout, r.stderr))


if __name__ == "__main__":
    main()
