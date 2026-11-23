"""HOS_NATIVE_CLOTH: the cloth passes' hooks (host/oot_cloth.c, nx2/oot_patches.py patch_cloth_native).

- nx2/oot_patches.py puts each pass's hooks in once (the bending and anchor passes' first in the function, the link,
  bend link and tether loops' entry and exit labels), on the supported build only; a second run changes nothing; a
  function whose labels are not all there is left as it is and report() warns about it by name.
- host/oot_cloth.c, built as it is with the kernels over a guest window of its own (and the solver's constants' page at
  0x84ca4000), the lifted routines stood in for by the hook's own answer (an exact lift) or a wrong one:
  - off (0 or off): every hook answers 0 and writes nothing; the lifted routines are not called by the hooks;
  - on (unset or 1): each pass's call is answered with the kernel's bytes (the kernel run on a copy says what they are),
    the label passes with the registers the loop leaves, the two leaf routines (bending, anchor) with no register written
    but FPSR, the written pages marked; a record the kernel cannot take: the records before it are the host's and the
    lifted code resumes at it (the label passes: x9, x10 for the loop's head; the bending pass: the lifted routine called
    for the rest, x0 and x3 given back); the anchor pass is answered whole or declined whole (a NaN radius is done, a
    negative count declined); another float mode, FPSR.IXC clear and memory past the window are left to the lifted code,
    untouched;
  - check: the lifted code runs and stays; the host's copy is compared with it at the loop's exit (the label passes) or
    after the lifted routine (the bending and anchor passes): an exact lift counts as compared, a byte or register that
    differs is a MISMATCH (logged once, counted); the leaf routines are compared on what a caller can see (memory, FPSR,
    the callee-saved registers: NZCV or a scratch register off is not looked at); the anchor's slots are kept and put
    back around its kernel; records among the particles a call writes: not compared; the "oot: cloth" line every 10 s
    with the counts;
  - HOS_CLOTH_DECLINES=1 with HOS_CLOTH_CAPTURE (a folder) and HOS_CLOTH_CAPTURE_N=3: the hooks answer as without them;
    each declined call is put down to its reason (the kernel's first failing value: its name, lane and class, e.g. a NaN
    rest length, a subnormal stiffness, D under the link kernel's 2^-74 floor; the bending kernel's own reason; or the
    whole call's: the gate, memory, the anchor kernel's negative count) with the records it left to the lifted code; an "oot: cloth declines" line a pass with the
    "oot: cloth" line and at the end (hos_cloth_end), the failing values' range as powers of two; the capture files hold
    at most 3 calls a pass and one a reason, each from its declined record (x0/x3 or x9 for the rest), with its regions
    and reason, read back here as the replay tool reads them. Without the switches nothing is counted or logged.
The gate the hooks use is the lift's own RECOMP_FPX_OPEN, cut from the vendored translator (third_party/a64-kit).

python -I -B tests/test_oot_cloth.py [--cc gcc] [--cxx c++]
"""
import argparse
import contextlib
import io
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from compiler_command import parse_compiler  # noqa: E402
import cloth_tables  # noqa: E402  (the tables nx2/cloth_gen.py makes from the game's image, into the test's folder)

RUN_ALL_ARGS = ["--cc", "{cc}", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches  # noqa: E402

KERNELS = ("cloth_bend", "cloth_link", "cloth_bend_link", "cloth_anchor", "cloth_tether", "cloth_aabb", "cloth_cull",
           "cloth_matrices", "cloth_verlet", "cloth_capsule", "cloth_lastrec", "cloth_skin", "cloth_bones")


def lifted_text(skip_label=None):
    """A lifted file with the hooked functions as the lift writes them, as far as the patch reads them"""
    def fn(addr, labels):
        body = "".join("%s:;\n    c->x[9] = c->x[9];\n" % l for l in labels if l != skip_label)
        return "void f_%s(Ctx *__restrict A64_NOESC c) {\n    /* nop/hint */\n%s}\n" % (addr, body)
    return ('#include "a64.h"\n' +
            fn("81c7f880", ["L_81c7f8a0"]) +
            fn("81c7bd00", ["L_81c7bd60", "L_81c7be4c", "L_81c7bf2c", "L_81c7c020", "L_81c7c0f0"]) +
            fn("81c86720", ["L_81c868a8", "L_81c868c0", "L_81c86978"]) +
            "void f_81c86a00(Ctx *__restrict A64_NOESC c) {\nL_81c868a8:;\n}\n" +
            fn("81c7d2e0", ["L_81c7d468", "L_81c7d480", "L_81c7d55c"]) +
            fn("81c88940", ["L_81c88ac0", "L_81c88ae0", "L_81c88b68"]) +
            fn("81b38800", ["L_81b3893c", "L_81b389ac", "L_81b38a14"]) +
            fn("81b5a3c0", ["L_81b5a638", "L_81b5a674", "L_81b5a75c"]) +
            fn("81cdff40", ["L_81ce190c"]) +
            fn("81c66a60", ["L_81c66ec8", "L_81c66f00", "L_81c670b0"]) +
            fn("81b8c000", ["L_81b8c39c", "L_81b918b4", "L_81b918bc", "L_81b918e8", "L_81b9d068"]) +
            fn("81c1a240", ["L_81c1a59c", "L_81c1f84c", "L_81c1f854", "L_81c2acac"]) +
            fn("81db9a40", ["L_81dc0620", "L_81dc0638", "L_81dc0680", "L_81dc1270"]) +
            fn("81ce6500", ["L_81ce6624", "L_81ce666c", "L_81ce685c"]))


def check_patches():
    text = lifted_text()
    out, counts, _ = oot_patches.patch_file(text, "code_hot.c", True)
    for addr, (head, labels) in oot_patches.CLOTH_NATIVE.items():
        assert counts["cloth native " + addr] == 1, addr
        at = out.index(oot_patches.CLOTH_NATIVE_HEAD % addr)
        end = out.find("\nvoid f_", at + 1)
        body = out[at:end if end > 0 else len(out)]
        if head:
            first = len(oot_patches.CLOTH_NATIVE_HEAD % addr)
            assert body[first:].startswith(head + oot_patches.CLOTH_NATIVE_TAG), "f_%s: the hook is not its first statement" % addr
        for label, call in labels:
            assert body.count(label + ":;\n" + call + oot_patches.CLOTH_NATIVE_TAG) == 1, "f_%s: %s" % (addr, label)
        assert out.count(oot_patches.CLOTH_NATIVE_DECLS[addr]) == 1, addr
    other = out[out.index("void f_81c86a00("):out.index("void f_81c7d2e0(")]
    assert "hos_cloth" not in other, "another function's label of the same name was hooked"
    again, counts2, _ = oot_patches.patch_file(out, "code_hot.c", True)
    assert again == out and all(counts2["cloth native " + a] == 1 for a in oot_patches.CLOTH_NATIVE), "a second run changed the text"
    plain, counts3, _ = oot_patches.patch_file(text, "code_hot.c", False)
    assert "hos_cloth" not in plain and not any(counts3["cloth native " + a] for a in oot_patches.CLOTH_NATIVE), \
        "the hooks are made on builds other than the supported one"
    print("PASS: nx2/oot_patches.py: each cloth pass's hooks once, in place, the supported build only, a second run the same")
    short, counts4, _ = oot_patches.patch_file(lifted_text(skip_label="L_81c868c0"), "code_hot.c", True)
    start = short.index("void f_81c86720(")
    assert "hos_cloth" not in short[start:short.index("void f_81c86a00(")], "a function missing a label was patched"
    assert counts4["cloth native 81c86720"] == 0 and counts4["cloth native missed 81c86720"] == 1
    assert counts4["cloth native 81c7d2e0"] == 1
    log = io.StringIO()
    with contextlib.redirect_stdout(log):
        oot_patches.report(["code_hot.c"], [counts4], True)
    assert re.search(r"WARNING: the cloth pass f_81c86720 was hooked 0 times", log.getvalue()), log.getvalue()
    assert "f_81c7d2e0 was hooked" not in log.getvalue()
    print("PASS: nx2/oot_patches.py: a pass whose loop label is missing is left as lifted, and report() names it")
    check_counts_patch()


def counts_text(drop=None):
    """the three counted functions as the lift writes them, as far as the counting lines read them: every label of
    CLOTH_COUNT_SITES and each group's switch (its first case elsewhere, as the lift sorts them)"""
    out = '#include "a64.h"\n'
    for addr, sites in oot_patches.CLOTH_COUNT_SITES.items():
        body = ""
        if addr == "81db9a40":
            body += "".join("L_%s:;\n    c->x[9] = 1;\n" % h for h in sites if h != drop)
        else:
            for mode, (nxt, contact, tail, groups) in sites.items():
                body += "".join("L_%s:;\n    c->x[9] = 2;\n" % lab for lab in (nxt, contact, tail) if lab != drop)
                for case, reg, idx in groups:
                    body += "    c->x[%d] = 3;\nswitch (c->x[%d]) { case 0x81000000ULL: goto L_81000000; case 0x%sULL: goto L_%s; " \
                            "default: A64_IJUMP(c, c->x[%d]); return; }\nL_%s:;\n" % (idx, reg, case, case, reg, case)
        out += "void f_%s(Ctx *__restrict A64_NOESC c) {\n%s}\n" % (addr, body)
    return out


def check_counts_patch():
    text = counts_text()
    saved = os.environ.pop("A64_CLOTH_COUNTS", None)
    try:
        plain, counts, _ = oot_patches.patch_file(text, "code_hot.c", True)
        assert plain == text, "the counting lines were made without A64_CLOTH_COUNTS"
        for addr in oot_patches.CLOTH_COUNT_SITES:
            at = text.index(oot_patches.CLOTH_NATIVE_HEAD % addr)
            assert not oot_patches.touches(text[at:text.index("\n}\n", at) + 3]), "f_%s touched without A64_CLOTH_COUNTS" % addr
            size = {"81b8c000": 17427, "81c1a240": 17052, "81db9a40": 13526}[addr]   # (instructions)
            assert addr in oot_patches.CLOTH_NATIVE or not [   # (a hooked function is named on purpose)
                a for a in oot_patches.mentioned_addresses() if int(addr, 16) <= a < int(addr, 16) + 4 * size],                 "f_%s: an address of it named in the patch file (its locals form lost in every build)" % addr
        os.environ["A64_CLOTH_COUNTS"] = "1"
        out, counts, _ = oot_patches.patch_file(text, "code_hot.c", True)
        for addr, sites in oot_patches.CLOTH_COUNT_SITES.items():
            assert counts["cloth native counts:" + addr] == 1, addr
            at = out.index(oot_patches.CLOTH_NATIVE_HEAD % addr)
            body = out[at:out.index("\n}\n", at)]
            heads = sites if addr == "81db9a40" else [lab for s in sites.values() for lab in s[:3]]
            for lab in heads:
                assert re.search(r"^L_%s:;\n    hos_cloth_cnt\(" % lab, body, re.M), "f_%s: L_%s not counted" % (addr, lab)
            if addr != "81db9a40":
                for mode, (_, _, _, groups) in sites.items():
                    for g, (case, reg, idx) in enumerate(groups):
                        want = "    hos_cloth_cnt(%du, %du + (uint32_t)c->x[%d], 0u);%sswitch (c->x[%d]) {" % (
                            0 if addr == "81b8c000" else 1, 256 * mode + 64 + 16 * g, idx, oot_patches.CLOTH_NATIVE_TAG, reg)
                        assert body.count(want) == 1, "f_%s: mode %d group %d's switch" % (addr, mode, g)
            assert oot_patches.touches(text[text.index(oot_patches.CLOTH_NATIVE_HEAD % addr):]
                                       .split("\n}\n", 1)[0] + "\n}\n"), "f_%s not touched with A64_CLOTH_COUNTS" % addr
        assert out.count(oot_patches.CLOTH_COUNTS_DECL) == 1
        again, _, _ = oot_patches.patch_file(out, "code_hot.c", True)
        assert again == out, "a second run changed the counting lines"
        # (step 12) Object Space Deform hooked and counted together: the block loop's hook and its counting lines both in
        t2 = counts_text()
        at = t2.index(oot_patches.CLOTH_NATIVE_HEAD % "81db9a40")
        end = t2.index("\n}\n", at)
        t2 = t2[:end] + "\nL_81dc0638:;\n    c->x[9] = 1;\nL_81dc1270:;\n    c->x[9] = 1;" + t2[end:]
        out2, counts2, _ = oot_patches.patch_file(t2, "code_hot.c", True)
        assert counts2["cloth native 81db9a40"] == 1 and counts2["cloth native counts:81db9a40"] == 1, counts2
        body = out2[out2.index(oot_patches.CLOTH_NATIVE_HEAD % "81db9a40"):]
        body = body[:body.index("\n}\n")]
        assert "L_81dc0638:;\n    if (hos_cloth_81db9a40(c)) goto L_81dc1270;" in body
        assert re.search(r"^L_81dc0620:;\n    hos_cloth_cnt\(2u, 44u, 0x81dc0620u\);", body, re.M)
        assert oot_patches.patch_file(out2, "code_hot.c", True)[0] == out2, "a second run changed the hooked, counted text"
        short, counts2, _ = oot_patches.patch_file(counts_text(drop="81dc0f00"), "code_hot.c", True)
        assert counts2["cloth native missed counts:81db9a40"] == 1 and counts2["cloth native counts:81b8c000"] == 1
        assert "hos_cloth_cnt(2u" not in short
    finally:
        os.environ.pop("A64_CLOTH_COUNTS", None)
        if saved is not None:
            os.environ["A64_CLOTH_COUNTS"] = saved
    print("PASS: nx2/oot_patches.py: HOS_CLOTH_COUNTS' counting lines only with A64_CLOTH_COUNTS=1 (once each: every label "
          "and each group's switch of the batch kernels, Object Space Deform's loops; a function missing a place left as "
          "it is); without it the three functions are untouched and none of their addresses is named in the file")


HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef struct { uint64_t x[32]; uint8_t n, z, c, v; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; } Ctx;
typedef void (*A64Fn)(Ctx *);
#define WINDOW 0x400000ull   /* (4 MB of guest memory, and the constants' page at 0x84ca4000) */
#define TABLE_PAGE 0x84ca4000ull
extern uint8_t *window, table_page[0x1000];
extern uint8_t marks[WINDOW >> 12];
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a >= TABLE_PAGE && a < TABLE_PAGE + 0x1000) return n <= TABLE_PAGE + 0x1000 - a ? table_page + (a - TABLE_PAGE) : (void *)0;
    return a < WINDOW && n <= WINDOW - a ? (void *)(window + a) : (void *)0;
}
void test_written(const void *p, size_t n);
#define HOS_WRITTEN(p, n) test_written((p), (n))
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
#include "oot_cloth.c"   /* (its statics: the answers stand in for an exact lift, the counts are read) */
uint8_t *window, table_page[0x1000];
uint8_t marks[WINDOW >> 12];
static int64_t now_ns = 1;
static int logged_first, logged_lines, dx_lines;
static char last_line[2048], dx_last[K_COUNT][2048], cap_line[2048], all_lines[8192];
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
    if (strstr(line, "oot: cloth (HOS_NATIVE_CLOTH=")) {   /* (the counts: one line or more, whole passes each) */
        logged_lines++, strcpy(last_line, line);
        if (strlen(line) > 1023) { fprintf(stderr, "FAIL: a count line over the logger's 1023 characters\n"); exit(1); }
        if (strlen(all_lines) + strlen(line) + 2 < sizeof all_lines) strcat(all_lines, line), strcat(all_lines, "\n");
    }
    for (int k = 0; k < K_COUNT; k++)   /* (HOS_CLOTH_DECLINES: each pass's last line) */
        if (!strncmp(line, "oot: cloth declines ", 20) && !strncmp(line + 20, cloth_name[k], strlen(cloth_name[k])) &&
            line[20 + strlen(cloth_name[k])] == ':')
            strcpy(dx_last[k], line), dx_lines++;
    if (strstr(line, "oot: cloth capture: ")) strcpy(cap_line, line);
    printf("  log: %.300s\n", line);
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
static uint32_t fbits_(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void put32(uint64_t a, uint32_t v) { memcpy(window + a, &v, 4); }
static void put64(uint64_t a, uint64_t v) { memcpy(window + a, &v, 8); }
static void putf(uint64_t a, float f) { memcpy(window + a, &f, 4); }
static void put16(uint64_t a, uint16_t v) { memcpy(window + a, &v, 2); }

#undef CONST   /* (windows.h, which host/oot_cloth.c includes on Windows, defines a macro of this name) */
enum { OBJ = 0x1000, TH = 0x2000, KP = 0x2010, X4A = 0x2020, CONST = 0x3000, SKIN = 0x5000, AOBJ = 0x6000, REC = 0x10000,
       SLOTS = 0x100000, PDATA = 0x200000, VERTS = 0x300000, SIDE = 8, NP = SIDE * SIDE };
#define SPAN (0x10000u * 16u)
static uint8_t *want_slots, *before;

static void setup(void) {
    memset(window, 0, WINDOW), memset(table_page, 0, sizeof table_page), memset(marks, 0, sizeof marks);
    const uint64_t cst = CONST;
    memcpy(table_page + 0x680, &cst, 8);
    putf(CONST + 0x60, 1.0f), putf(CONST + 0x64, 1.0f);
    for (int q = 0; q < 4; q++) put32(CONST + 0x270 + 4 * q, 0x34800000u);   /* (a small value: the hook reads it) */
    for (int i = 0; i < NP; i++) {   /* a gently folded 8 x 8 sheet, 0.5 apart; the first row pinned */
        const float x = (float)(i % SIDE) * 0.5f, y = (float)(i / SIDE) * 0.5f;
        const float p[4] = {x + 0.01f * (float)(i % 3), y * 0.9f, 0.2f * y + 0.003f * (float)(i % 5), 1.0f};
        memcpy(window + SLOTS + 16 * i, p, 16);
        putf(PDATA + 16 * i + 4, i < SIDE ? 0.0f : 1.0f);
    }
}
static Ctx ctx0(void) { Ctx c; memset(&c, 0, sizeof c); c.fpsr = 0x10; for (int r = 0; r < 31; r++) c.x[r] = 0x1111ull * (uint64_t)r; return c; }
static void begin(void) { memcpy(want_slots, window + SLOTS, SPAN), memset(marks, 0, sizeof marks); }
static int marked(uint64_t a) { return marks[a >> 12]; }

/* ---- the passes' calls ---- */
static uint32_t link_recs(uint32_t n) {   /* structural links along the rows, rest 0.55 */
    for (uint32_t i = 0; i < n; i++) {
        const uint16_t a = (uint16_t)(i + i / (SIDE - 1)), b = (uint16_t)(a + 1);
        put16(REC + 12 * i, a), put16(REC + 12 * i + 2, b), putf(REC + 12 * i + 4, 0.55f), putf(REC + 12 * i + 8, 0.7f);
    }
    put64(OBJ + 0x28, REC);
    return n;
}
static Ctx link_ctx(uint32_t n) {
    Ctx c = ctx0();
    c.x[9] = n, c.x[20] = OBJ, c.x[23] = SLOTS, c.x[24] = PDATA, c.vreg[0][0] = fbits_(0.9f);
    return c;
}
static ClothLink link_want(uint32_t n) {
    ClothLink b;
    memset(&b, 0, sizeof b);
    b.pos = want_slots, b.pdata = window + PDATA, b.rec = window + REC, b.n = n, b.s0 = fbits_(0.9f);
    cloth_link_81c86720_scalar(&b);
    return b;
}
static void bend_link_recs(uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        const uint16_t a = (uint16_t)(i % (NP - 2 * SIDE)), b = (uint16_t)(a + 2 * SIDE);
        put16(REC + 20 * i, a), put16(REC + 20 * i + 2, b);
        putf(REC + 20 * i + 4, 0.8f), putf(REC + 20 * i + 8, 0.9f), putf(REC + 20 * i + 12, 0.5f), putf(REC + 20 * i + 16, 0.5f);
    }
    put64(OBJ + 0x28, REC);
}
static void tether_recs(uint32_t n) {
    for (uint32_t i = 0; i < n; i++)
        put16(REC + 12 * i, 0), put16(REC + 12 * i + 2, (uint16_t)(i + 1)), putf(REC + 12 * i + 4, 0.3f * (float)(i + 1) * 0.5f),
        putf(REC + 12 * i + 8, 0.6f);
    put64(OBJ + 0x28, REC);
}
static void bend_recs(uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        const uint16_t a = (uint16_t)(i % (SIDE - 1) + SIDE * (i / (SIDE - 1))), s[4] = {a, (uint16_t)(a + SIDE + 1), (uint16_t)(a + 1), (uint16_t)(a + SIDE)};
        const float w[6] = {0.25f, 0.25f, -0.25f, -0.25f, 0.5f, 0.1f};
        memcpy(window + REC + 32 * i, w, 24), memcpy(window + REC + 32 * i + 24, s, 8);
    }
    putf(TH, 0.01f), putf(TH + 4, 0.01f), putf(KP, 0.5f);
}
static Ctx bend_ctx(uint32_t n) {
    Ctx c = ctx0();
    c.x[0] = n, c.x[1] = SLOTS, c.x[2] = PDATA, c.x[3] = REC, c.x[4] = TH, c.x[5] = KP;
    return c;
}
static void anchor_setup(uint32_t n) {
    put64(AOBJ + 0x28, REC), put32(AOBJ + 0x30, n), put64(AOBJ + 0x38, 0), put32(AOBJ + 0x40, 0), putf(AOBJ + 0x6c, 1.0f);
    putf(X4A, 0.5f), putf(X4A + 4, 0.25f);
    put64(SKIN + 0x18, VERTS), window[SKIN + 0x24] = 16;
    const float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.125f, 0.25f, 0.375f, 1};
    memcpy(window + SKIN + 0x90, m, 64);
    for (uint32_t i = 0; i < n; i++) {
        float p[4];
        memcpy(p, window + SLOTS + 16 * i, 16);
        const float v[4] = {p[0] - 0.125f + 0.2f, p[1] - 0.25f - 0.1f, p[2] - 0.375f + 0.05f, 1.0f};
        memcpy(window + VERTS + 16 * i, v, 16);
        put16(REC + 16 * i, (uint16_t)i), put16(REC + 16 * i + 2, (uint16_t)i), putf(REC + 16 * i + 4, 0.05f);
    }
}
static Ctx anchor_ctx(void) {
    Ctx c = ctx0();
    c.x[0] = AOBJ, c.x[1] = SLOTS, c.x[3] = SKIN, c.x[4] = X4A, c.x[5] = 0;
    return c;
}

/* ---- the stand-ins for the lifted routines: an exact lift (the hook's own answer), or one that is wrong ---- */
static int lifted_calls, lifted_bad;   /* (lifted_bad: 1 a byte, 2 a callee-saved register, 3 NZCV alone, 4 a scratch register) */
static uint64_t lifted_x0, lifted_x3;
static void spoil(Ctx *c, uint8_t *slot) {
    if (lifted_bad == 1) slot[3] ^= 1;
    if (lifted_bad == 2) c->x[19] ^= 4;
    if (lifted_bad == 3) c->n ^= 1;
    if (lifted_bad == 4) c->vreg[5][1] ^= 4;
}
static void lifted_bend(Ctx *c) {
    lifted_calls++, lifted_x0 = c->x[0], lifted_x3 = c->x[3];
    if (mode_is_check) { uint32_t d; CHECK(bend_answer(c, NULL, &d) == 1); spoil(c, window + SLOTS + 16 * 9); }
}
static void lifted_anchor(Ctx *c) {
    lifted_calls++;
    if (mode_is_check) { ClothAnchorResult r; CHECK(anchor_answer(c, &r) == 1); spoil(c, window + SLOTS + 16 * 2); }
}
/* the registers of two contexts the same (the whole-function hooks write none but FPSR) */
static int regs_same(const Ctx *a, const Ctx *b) {
    return !memcmp(a->x, b->x, sizeof a->x) && !memcmp(a->vreg, b->vreg, sizeof a->vreg) && a->n == b->n && a->z == b->z &&
           a->c == b->c && a->v == b->v && a->fpcr == b->fpcr;
}
/* the anchor kernel run directly on the window (its bytes into want_slots, the window as it was): its result */
static ClothAnchorResult anchor_want(void) {
    memcpy(before, window, WINDOW);
    ClothAnchorCall k = {AOBJ, SLOTS, SKIN, X4A, 0, 0, 0x10, cloth_range};
    ClothAnchorResult r;
    memset(&r, 0, sizeof r);
    CHECK(cloth_anchor_81c7bd00(&k, &r) == 1);
    memcpy(want_slots, window + SLOTS, SPAN), memcpy(window, before, WINDOW), memset(marks, 0, sizeof marks);
    return r;
}
'''

FIXTURE_MAIN = r'''
static void run_off(void) {
    setup(), begin();
    const uint32_t n = link_recs(40);
    memcpy(before, window, WINDOW);
    Ctx c = link_ctx(n);
    CHECK(hos_cloth_81c86720(&c) == 0);
    bend_link_recs(30), c = link_ctx(30);
    CHECK(hos_cloth_81c7d2e0(&c) == 0);
    tether_recs(20), c = link_ctx(20);
    CHECK(hos_cloth_81c88940(&c) == 0);
    bend_recs(20), c = bend_ctx(20);
    CHECK(hos_cloth_81c7f880(&c, lifted_bend) == 0);
    anchor_setup(30), c = anchor_ctx();
    CHECK(hos_cloth_81c7bd00(&c, lifted_anchor) == 0);
    hos_cloth_81c86720_exit(&c);
    CHECK(!memcmp(before + SLOTS, window + SLOTS, SPAN) && lifted_calls == 0);
    puts("PASS: off: every hook answers 0 and writes nothing");
}

static void run_on(void) {
    /* the link loop: answered whole */
    setup();
    uint32_t n = link_recs(SIDE * (SIDE - 1));
    begin();
    ClothLink w = link_want(n);
    CHECK(w.done == n);
    Ctx c = link_ctx(n);
    CHECK(hos_cloth_81c86720(&c) == 1);
    CHECK(!memcmp(window + SLOTS, want_slots, SPAN) && marked(SLOTS) && !marked(PDATA) && c.fpsr == 0x10);
    CHECK(c.x[9] == 0 && c.x[10] == REC + 4 + 12ull * n && c.x[11] == 0x7fffff && c.x[13] == (uint64_t)w.last.ia << 4);
    CHECK(c.n == 0 && c.z == 1 && c.c == 1 && c.v == 0);
    puts("PASS: on: the link loop is answered with the kernel's bytes and the registers it leaves, its pages marked");
    /* a NaN in link 5: links 0-4 the host's, the lifted loop resumes at 5 */
    setup(), n = link_recs(SIDE * (SIDE - 1)), put32(REC + 12 * 5 + 4, 0x7fc00000u), begin();
    w = link_want(n);
    CHECK(w.done == 5);
    c = link_ctx(n);
    CHECK(hos_cloth_81c86720(&c) == 2 && c.x[9] == n - 5 && c.x[10] == REC + 4 + 60 && c.x[11] == 0x7fffff);
    CHECK(!memcmp(window + SLOTS, want_slots, SPAN));
    puts("PASS: on: a NaN in a link: the links before it are the host's, the lifted loop resumes at it (x9, x10, x11)");
    struct { const char *why; uint64_t fpcr, fpsr, x23; } no[] = {
        {"default NaN", 1u << 25, 0x10, SLOTS}, {"round toward zero", 3u << 22, 0x10, SLOTS}, {"the host's inhibit bit", 1ull << 32, 0x10, SLOTS},
        {"FPSR.IXC clear", 0, 0x9f & ~0x10u, SLOTS}, {"particles past the window", 0, 0x10, WINDOW - 0x1000},
    };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        setup(), n = link_recs(20), memcpy(before, window, WINDOW);
        c = link_ctx(n), c.fpcr = no[i].fpcr, c.fpsr = no[i].fpsr, c.x[23] = no[i].x23;
        if (hos_cloth_81c86720(&c) != 0 || memcmp(before, window, WINDOW)) { fprintf(stderr, "FAIL: answered for %s\n", no[i].why); exit(1); }
    }
    setup(), n = link_recs(20), begin(), c = link_ctx(n), c.fpcr = 1u << 24;
    CHECK(hos_cloth_81c86720(&c) == 1 && c.fpsr == (0x10 | 0x80));   /* (FZ: the compare's IDC, as the game raises it) */
    puts("PASS: on: another float mode, FPSR.IXC clear and memory past the window are left to the lifted loop, untouched; FZ adds IDC");

    /* the bend link and tether loops */
    setup(), bend_link_recs(40), begin();
    ClothBendLink bl;
    memset(&bl, 0, sizeof bl);
    bl.pos = want_slots, bl.pdata = window + PDATA, bl.rec = window + REC, bl.n = 40, bl.s0 = fbits_(0.9f);
    cloth_link_81c7d2e0_scalar(&bl);
    CHECK(bl.done == 40);
    c = link_ctx(40);
    CHECK(hos_cloth_81c7d2e0(&c) == 1 && !memcmp(window + SLOTS, want_slots, SPAN) && c.x[9] == 0 && c.x[10] == REC + 20 * 40);
    CHECK(c.vreg[16][0] == 0 && c.x[14] == PDATA + ((uint64_t)bl.last.p2 << 4));
    setup(), tether_recs(30), begin();
    ClothTether t;
    memset(&t, 0, sizeof t);
    t.pos = want_slots, t.rec = window + REC, t.n = 30, t.s0 = fbits_(0.9f);
    cloth_tether_81c88940_scalar(&t);
    CHECK(t.done == 30);
    c = link_ctx(30);
    CHECK(hos_cloth_81c88940(&c) == 1 && !memcmp(window + SLOTS, want_slots, SPAN) && c.x[9] == 0 && c.x[12] == t.last.j);
    setup(), tether_recs(30), put32(REC + 12 * 7 + 8, 0x00000001u), begin(), c = link_ctx(30);
    CHECK(hos_cloth_81c88940(&c) == 2 && c.x[9] == 23 && c.x[10] == REC + 4 + 12 * 7 && c.vreg[7][0] == 0);
    puts("PASS: on: the bend link and tether loops are answered with the kernels' bytes; a subnormal resumes the lifted loop there");

    /* the bending pass: whole, then an infinite weight in record 3 (the lifted routine does the rest, x0 and x3 given
       back); no register written but FPSR */
    setup(), bend_recs(SIDE - 1), begin();
    ClothBendPass bb;
    memset(&bb, 0, sizeof bb);
    float k = 0.5f;
    bb.slots = want_slots, bb.particles = window + PDATA, bb.records = window + REC, bb.scale = (const uint8_t *)&k, bb.n = SIDE - 1;
    bb.threshold[0] = bb.threshold[1] = fbits_(0.01f), bb.numerator[0] = bb.numerator[1] = fbits_(1.0f), bb.fpsr_in = 0x10;
    cloth_bend_pass(&bb);
    CHECK(bb.done == SIDE - 1);
    Ctx c0 = bend_ctx(SIDE - 1);
    c = c0;
    CHECK(hos_cloth_81c7f880(&c, lifted_bend) == 1 && lifted_calls == 0 && !memcmp(window + SLOTS, want_slots, SPAN));
    CHECK(regs_same(&c, &c0) && c.fpsr == (0x10 | bb.fpsr) && marked(SLOTS));
    setup(), bend_recs(SIDE - 1), put32(REC + 32 * 3, 0x7f800000u), begin(), c = bend_ctx(SIDE - 1);
    CHECK(hos_cloth_81c7f880(&c, lifted_bend) == 1 && lifted_calls == 1 && lifted_x0 == SIDE - 1 - 3 && lifted_x3 == REC + 96);
    CHECK(c.x[0] == SIDE - 1 && c.x[3] == REC);
    c0 = bend_ctx(0), c = c0;
    CHECK(hos_cloth_81c7f880(&c, lifted_bend) == 1 && regs_same(&c, &c0) && c.fpsr == c0.fpsr);   /* (a count below 1: nothing) */
    puts("PASS: on: the bending pass is answered whole, no register but FPSR written; at a record it cannot take, the "
         "lifted routine does the rest");

    /* the anchor pass: answered whole (a NaN radius included: the kernel takes every value), no register but FPSR
       written; a float mode the kernel does not take, a negative count or memory past the window: declined whole,
       nothing written */
    setup(), anchor_setup(40);
    ClothAnchorResult ar = anchor_want();
    CHECK(ar.records == 40 && memcmp(window + SLOTS, want_slots, SPAN));
    c0 = anchor_ctx(), c = c0, lifted_calls = 0;
    CHECK(hos_cloth_81c7bd00(&c, lifted_anchor) == 1 && !memcmp(window + SLOTS, want_slots, SPAN) && lifted_calls == 0);
    CHECK(regs_same(&c, &c0) && c.fpsr == (0x10 | ar.fpsr) && marked(SLOTS));
    setup(), anchor_setup(40), put32(REC + 16 * 4 + 4, 0x7fc00000u);
    ar = anchor_want();
    c = anchor_ctx();
    CHECK(hos_cloth_81c7bd00(&c, lifted_anchor) == 1 && !memcmp(window + SLOTS, want_slots, SPAN) && lifted_calls == 0);
    for (int i = 0; i < 3; i++) {
        setup(), anchor_setup(40), memcpy(before, window, WINDOW), c0 = anchor_ctx();
        if (i == 0) c0.fpcr = 1u << 25;
        if (i == 1) put32(AOBJ + 0x30, 0xffffffffu), memcpy(before, window, WINDOW);
        if (i == 2) put64(SKIN + 0x18, WINDOW - 0x100), memcpy(before, window, WINDOW);
        c = c0;
        CHECK(hos_cloth_81c7bd00(&c, lifted_anchor) == 0 && !memcmp(before, window, WINDOW) && regs_same(&c, &c0) && c.fpsr == c0.fpsr);
    }
    puts("PASS: on: the anchor pass is answered whole (a NaN radius too), no register but FPSR written; another float mode, "
         "a negative count, memory past the window: declined whole, nothing written");
    cloth_flush();
    CHECK(cloth_total[K_LINK][S_ALL] >= 2 && cloth_total[K_LINK][S_PART] == 1 && cloth_total[K_LINK][S_GATE] >= 4);
    CHECK(cloth_total[K_BEND][S_PART] == 1 && cloth_total[K_TETHER][S_PART] == 1);
    CHECK(cloth_total[K_ANCHOR][S_ALL] == 2 && cloth_total[K_ANCHOR][S_PART] == 0 && cloth_total[K_ANCHOR][S_DECLINED] == 3 &&
          cloth_total[K_ANCHOR][S_GATE] == 1 && cloth_total[K_ANCHOR][S_REC_NATIVE] == 80);
    puts("PASS: on: the counts (native, partly, lifted and why)");
    CHECK(cloth_dx_now == 0 && dx_lines == 0 && !cap_line[0] && cloth_dn.has == 0);
    for (int k = 0; k < K_COUNT; k++) CHECK(cloth_dx_tab[k].calls == 0 && cloth_dx_tab[k].nkeys == 0);
    hos_cloth_end();
    CHECK(dx_lines == 0);
    puts("PASS: on without HOS_CLOTH_DECLINES: no decline is counted, noted or logged");
}

/* ---- HOS_CLOTH_DECLINES=1, HOS_CLOTH_CAPTURE=<folder>, HOS_CLOTH_CAPTURE_N=3 (the test's environment) ---- */
static ClothDxKey *find_key(int k, const char *what, int lane, int cls) {
    for (int i = 0; i < cloth_dx_tab[k].nkeys; i++) {
        ClothDxKey *e = &cloth_dx_tab[k].key[i];
        if (!strcmp(e->why.what, what) && e->why.lane == lane && e->why.cls == cls) return e;
    }
    fprintf(stderr, "FAIL: no reason \"%s\" lane %d %s in %s; there are:\n", what, lane, cloth_why_class_name(cls), cloth_name[k]);
    for (int i = 0; i < cloth_dx_tab[k].nkeys; i++)
        fprintf(stderr, "  %s lane %d %s\n", cloth_dx_tab[k].key[i].why.what, cloth_dx_tab[k].key[i].why.lane,
                cloth_why_class_name(cloth_dx_tab[k].key[i].why.cls));
    exit(1);
}
static uint64_t fnv(const uint8_t *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

static void run_declines(void) {
    CHECK(cloth_dx() == 1 && !strcmp(cloth_cap_dir, getenv("HOS_CLOTH_CAPTURE")) && cloth_cap_max == 3);
    /* the link loop, a NaN rest length at link 5, three times: the same answer as without the switch; one reason, three
       calls, 3 x 51 records; one captured (a quarter of HOS_CLOTH_CAPTURE_N a reason) */
    uint32_t n = 0;
    Ctx c;
    for (int rep = 0; rep < 3; rep++) {
        setup(), n = link_recs(SIDE * (SIDE - 1)), put32(REC + 12 * 5 + 4, 0x7fc00000u), begin();
        CHECK(link_want(n).done == 5);
        c = link_ctx(n);
        CHECK(hos_cloth_81c86720(&c) == 2 && c.x[9] == n - 5 && c.x[10] == REC + 4 + 60 && c.x[11] == 0x7fffff);
        CHECK(!memcmp(window + SLOTS, want_slots, SPAN));
        if (!rep) printf("EXPECT link slots %016llx\n", (unsigned long long)fnv(window + SLOTS + 16 * 5, 16 * 59));
    }
    ClothDxKey *e = find_key(K_LINK, "rest length", -1, CW_NAN);
    CHECK(e->calls == 3 && e->records == 3 * (long)(n - 5) && e->captured == 1);
    /* a subnormal stiffness at link 0 (the call declined whole after the kernel ran), D = B - A of 2^-80 at link 0 (under
       the product operands' floor 2^-74), a third reason for the link file (now full: 3 a pass) */
    setup(), n = link_recs(20), put32(REC + 8, 0x00000003u), c = link_ctx(n);
    CHECK(hos_cloth_81c86720(&c) == 0);
    e = find_key(K_LINK, "stiffness", -1, CW_POS_SUB);
    CHECK(e->calls == 1 && e->records == 20 && e->captured == 1 && e->lo == 3 && e->hi == 3);
    setup(), n = link_recs(20), memset(window + SLOTS, 0, 32), putf(SLOTS + 16, 0x1p-80f), c = link_ctx(n);
    CHECK(hos_cloth_81c86720(&c) == 0);
    CHECK(find_key(K_LINK, "D = B-A", 0, CW_FLOOR)->captured == 1);
    setup(), n = link_recs(20), put32(REC + 12 * 2 + 8, 0x7f800000u), c = link_ctx(n);
    CHECK(hos_cloth_81c86720(&c) == 2 && find_key(K_LINK, "stiffness", -1, CW_INF)->captured == 0 && cloth_dx_tab[K_LINK].captured == 3);
    /* whole calls before the kernel: counted, not captured */
    setup(), n = link_recs(20), c = link_ctx(n), c.fpcr = 1u << 25;
    CHECK(hos_cloth_81c86720(&c) == 0);
    setup(), n = link_recs(20), c = link_ctx(n), c.x[23] = WINDOW - 0x1000;
    CHECK(hos_cloth_81c86720(&c) == 0);
    CHECK(find_key(K_LINK, "gate: FPCR/FPSR", -1, CW_CALL)->records == 20);
    CHECK(find_key(K_LINK, "memory: particle slots (1 MB)", -1, CW_CALL)->calls == 1);
    /* all native: counted, not declined */
    setup(), n = link_recs(20), c = link_ctx(n);
    CHECK(hos_cloth_81c86720(&c) == 1);
    CHECK(cloth_dx_tab[K_LINK].calls == 9 && cloth_dx_tab[K_LINK].declined == 8 && cloth_dx_tab[K_LINK].nkeys == 6);
    puts("PASS: declines: the link loop's reasons (a value, its lane and class; the gate; memory), the same answers as without");

    /* the other passes: a subnormal stiffness at tether 7, a huge max length at bend link 2, an infinite weight at bend
       record 3 (the bending kernel's own reason), the anchor's whole calls (the gate, the kernel's negative count) */
    setup(), tether_recs(30), put32(REC + 12 * 7 + 8, 1u), c = link_ctx(30);
    CHECK(hos_cloth_81c88940(&c) == 2 && c.x[9] == 23);
    CHECK(find_key(K_TETHER, "stiffness", -1, CW_POS_SUB)->records == 23);
    setup(), bend_link_recs(40), putf(REC + 20 * 2 + 8, 1e30f), c = link_ctx(40);
    CHECK(hos_cloth_81c7d2e0(&c) == 2 && c.x[9] == 38);
    CHECK(find_key(K_BEND_LINK, "hi (max length)", -1, CW_HUGE)->records == 38);
    lifted_calls = 0;
    setup(), bend_recs(SIDE - 1), put32(REC + 32 * 3, 0x7f800000u), c = bend_ctx(SIDE - 1);
    CHECK(hos_cloth_81c7f880(&c, lifted_bend) == 1 && lifted_calls == 1 && lifted_x0 == SIDE - 1 - 3 && c.x[0] == SIDE - 1);
    CHECK(find_key(K_BEND, bend_why_name[CLOTH_BEND_CLASS], -1, CW_KERNEL)->records == SIDE - 1 - 3);
    setup(), anchor_setup(40), put32(REC + 16 * 4 + 4, 0x7fc00000u), c = anchor_ctx();
    CHECK(hos_cloth_81c7bd00(&c, lifted_anchor) == 1);   /* (a NaN radius: done whole) */
    setup(), anchor_setup(40), c = anchor_ctx(), c.fpcr = 1u << 25;
    CHECK(hos_cloth_81c7bd00(&c, lifted_anchor) == 0);
    CHECK(find_key(K_ANCHOR, "gate: FPCR/FPSR", -1, CW_CALL)->calls == 1);
    setup(), anchor_setup(40), put32(AOBJ + 0x30, 0xffffffffu), c = anchor_ctx();
    CHECK(hos_cloth_81c7bd00(&c, lifted_anchor) == 0);
    CHECK(find_key(K_ANCHOR, "kernel: a negative record count", -1, CW_CALL)->calls == 1);
    CHECK(cloth_dx_tab[K_ANCHOR].calls == 3 && cloth_dx_tab[K_ANCHOR].declined == 2 && cloth_dx_tab[K_ANCHOR].records == 40);
    for (int k = 0; k < K_COUNT; k++) CHECK(cloth_dx_tab[k].cap_failed == 0 && cloth_dx_tab[k].cap_skipped == 0);
    CHECK(cloth_dx_tab[K_TETHER].captured == 1 && cloth_dx_tab[K_BEND_LINK].captured == 1 && cloth_dx_tab[K_BEND].captured == 1);
    CHECK(cloth_dx_tab[K_ANCHOR].captured == 0);
    puts("PASS: declines: the tether, bend link, bending and anchor passes' reasons (the bending kernel's own; the anchor's "
         "whole calls, counted, not captured)");

    /* the lines: with the "oot: cloth" line every 10 s, and at the end of the run */
    cloth_flush();   /* (the first starts the clock) */
    now_ns += CLOTH_LOG_NS * 2;
    cloth_flush();
    CHECK(strstr(dx_last[K_LINK], "oot: cloth declines link f_81c86720: calls 9 (declined 8), records ") &&
          strstr(dx_last[K_LINK], "; rest length NaN: calls 3, records 153 (") && strstr(dx_last[K_LINK], "; D = B-A [x] under 2^-74: calls 1"));
    CHECK(strstr(dx_last[K_LINK], "stiffness +subnormal: calls 1, records 20 (") && strstr(dx_last[K_LINK], "|v| 2^-148..2^-148") &&
          strstr(dx_last[K_LINK], "under 2^-74: calls 1, records 20 (6.9 %), |v| 2^-80..2^-80"));
    CHECK(strstr(dx_last[K_BEND], "; a record value outside the exactness class (kernel): calls 1, records 4 (") &&
          strstr(dx_last[K_ANCHOR], "; kernel: a negative record count call: calls 1"));
    CHECK(strstr(cap_line, "bend f_81c7f880 1 (skipped 0), link f_81c86720 3 (skipped 0)"));
    const int before = dx_lines;
    hos_cloth_end();
    CHECK(dx_lines == before + K_COUNT);
    puts("PASS: declines: an oot: cloth declines line a pass every 10 s and at the end, by records, with the values' range");
    printf("EXPECT bend x0 %d x3 %llu\n", SIDE - 1 - 3, (unsigned long long)(REC + 96));
}

static void run_check(void) {
    /* the link loop: the hook answers 0 (the lifted loop runs), the exit compares */
    for (int bad = 0; bad <= 2; bad++) {
        setup(), link_recs(SIDE * (SIDE - 1)), begin();
        Ctx c = link_ctx(SIDE * (SIDE - 1));
        CHECK(hos_cloth_81c86720(&c) == 0 && !memcmp(window + SLOTS, want_slots, SPAN) && cloth_pending.k == K_LINK);
        uint32_t d;
        CHECK(link_answer(&c, NULL, &d) == 1);   /* (the lifted loop, exactly) */
        lifted_bad = bad, spoil(&c, window + SLOTS + 16 * 12), lifted_bad = 0;
        hos_cloth_81c86720_exit(&c);
        CHECK(cloth_pending.k == -1);
        hos_cloth_81c86720_exit(&c);   /* (once only) */
    }
    cloth_flush();
    CHECK(cloth_total[K_LINK][S_CHECKED] == 3 && cloth_total[K_LINK][S_MISMATCH] == 2 && logged_first == 1);
    puts("PASS: check: the link loop runs lifted, its exit compares: an exact lift passes, a byte or a register off is a MISMATCH");
    /* links among the particles the call writes: not compared */
    setup(), link_recs(20);
    memcpy(window + SLOTS + 16 * 4, window + REC, 12 * 20), put64(OBJ + 0x28, SLOTS + 16 * 4);   /* (slots 4-18: within 0-22) */
    Ctx c = link_ctx(20);
    CHECK(hos_cloth_81c86720(&c) == 0 && cloth_pending.k == -1);
    cloth_flush();
    CHECK(cloth_total[K_LINK][S_UNCHECKED] == 1);
    puts("PASS: check: links stored among the particles the call writes are not compared (counted)");
    /* the bend link and tether loops: an exact lift passes */
    setup(), bend_link_recs(40), c = link_ctx(40);
    CHECK(hos_cloth_81c7d2e0(&c) == 0);
    uint32_t d;
    CHECK(bend_link_answer(&c, NULL, &d) == 1);
    hos_cloth_81c7d2e0_exit(&c);
    setup(), tether_recs(30), c = link_ctx(30);
    CHECK(hos_cloth_81c88940(&c) == 0);
    CHECK(tether_answer(&c, NULL, &d) == 1);
    hos_cloth_81c88940_exit(&c);
    cloth_flush();
    CHECK(cloth_total[K_BEND_LINK][S_CHECKED] == 1 && cloth_total[K_TETHER][S_CHECKED] == 1);
    CHECK(cloth_total[K_BEND_LINK][S_MISMATCH] == 0 && cloth_total[K_TETHER][S_MISMATCH] == 0);
    /* the bending and anchor passes: the lifted routine called by the hook, compared after it on what a caller can see:
       a byte or a callee-saved register off is a MISMATCH, NZCV or a scratch register is not looked at */
    lifted_calls = 0;
    for (int bad = 0; bad <= 4; bad++) {
        setup(), bend_recs(SIDE - 1), c = bend_ctx(SIDE - 1), lifted_bad = bad;
        CHECK(hos_cloth_81c7f880(&c, lifted_bend) == 1);
        setup(), anchor_setup(40), memcpy(before, window, WINDOW), c = anchor_ctx();
        CHECK(hos_cloth_81c7bd00(&c, lifted_anchor) == 1);
    }
    lifted_bad = 0;
    cloth_flush();
    CHECK(lifted_calls == 10);
    CHECK(cloth_total[K_BEND][S_CHECKED] == 5 && cloth_total[K_BEND][S_MISMATCH] == 2 && cloth_total[K_BEND][S_FLAGS] == 0);
    CHECK(cloth_total[K_ANCHOR][S_CHECKED] == 5 && cloth_total[K_ANCHOR][S_MISMATCH] == 2 && cloth_total[K_ANCHOR][S_FLAGS] == 0);
    puts("PASS: check: the bend link, tether, bending and anchor passes compared; the two leaf routines on memory, FPSR and "
         "the callee-saved registers only");
    /* the anchor's kernel writes guest memory itself: check mode keeps the slots and puts them back before the lifted
       routine, so the lifted routine starts from the game's bytes (a stand-in that sees the kernel's bytes fails) */
    setup(), anchor_setup(40), c = anchor_ctx();
    {
        ClothCopy cp = {0};
        ClothAnchorResult r;
        memcpy(before, window, WINDOW);
        CHECK(anchor_check(&c, &cp, &r) == 1 && !memcmp(before, window, WINDOW) && r.records == 40);
        CHECK(cp.sparse && memcmp(cp.buf + 16 * 3, window + SLOTS + 16 * 3, 16));   /* (the kernel's bytes in the copy) */
    }
    puts("PASS: check: the anchor's slots kept and put back around its kernel: the lifted routine starts from the game's bytes");
    now_ns += CLOTH_LOG_NS * 2;
    cloth_flush();
    CHECK(logged_lines == 3 && strstr(all_lines, "link f_81c86720: calls 4 (native 3") && strstr(last_line, "MISMATCHES in all 6"));   /* (three lines: eleven passes) */
    puts("PASS: check: the oot: cloth line, every 10 s, with each pass's counts and the mismatches");
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "off";
    window = (uint8_t *)calloc(1, WINDOW), want_slots = (uint8_t *)calloc(1, SPAN), before = (uint8_t *)calloc(1, WINDOW);
    CHECK(window && want_slots && before);
    mode_is_check = !strcmp(mode, "check");
    if (!strcmp(mode, "off")) run_off();
    else if (!strcmp(mode, "on")) run_on();
    else if (!strcmp(mode, "declines")) run_declines();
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
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    p.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    a = p.parse_args()
    check_patches()
    cc = parse_compiler(a.cc)
    cxx = parse_compiler(a.cxx)
    if not cc or not shutil.which(cc[0]) or not cxx or not shutil.which(cxx[0]):
        print("SKIP: no C or C++ compiler")
        return
    with tempfile.TemporaryDirectory(prefix="oot-cloth-") as tmp:
        tmp = Path(tmp)
        made, why = cloth_tables.make(tmp)   # (linked: the last record's evaluator and Prepare Matrices)
        print("PASS: " if made else "NOTE: ", "the cloth tables made from the game's image" if made else
              "no cloth tables (%s): the last record and Prepare Matrices are linked declining" % why, sep="")
        (tmp / "hos.h").write_text(HOS_H.replace("@GATE@", gate()), encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE.replace("static int lifted_calls", "static int mode_is_check;\nstatic int lifted_calls")
                                       + FIXTURE_MAIN, encoding="utf-8")
        # (beside the stand-in hos.h: an include in quotes looks in the including file's folder first)
        for f in ["oot_cloth.c", "cloth_common.hpp", "cloth_wlane.hpp", "cloth_why.h"] + [k + ext for k in KERNELS for ext in (".h", ".cpp")]:
            (tmp / f).write_text((ROOT / "host" / f).read_text(encoding="utf-8"), encoding="utf-8")
        native = ["-march=native"] if subprocess.run(cc + ["-march=native", "-x", "c", "-c", "-o", os.devnull, "-"], input="int x;\n",
                                                     capture_output=True, text=True).returncode == 0 else []
        objs = []
        for k in KERNELS:
            o = tmp / (k + ".o")
            subprocess.run(cxx + ["-std=c++17", "-fno-exceptions", "-fno-rtti", "-O2", "-ffp-contract=off", "-Wall", "-Wextra",
                            "-Werror"] + native + ["-c", str(tmp / (k + ".cpp")), "-o", str(o)], check=True)
            objs.append(str(o))
        fo = tmp / "fixture.o"
        # (oot_cloth.c is built inside the fixture: -include longshot_env.h as the build's host files get env_on)
        subprocess.run(cc + ["-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-ffp-contract=off",
                        "-include", str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h"), "-I", str(tmp)] + native +
                       ["-c", str(tmp / "fixture.c"), "-o", str(fo)], check=True)
        exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
        subprocess.run(cxx + [str(fo)] + objs + ([] if os.name == "nt" else ["-pthread"]) + ["-o", str(exe)], check=True)
        env = {k: v for k, v in os.environ.items() if k != "HOS_NATIVE_CLOTH" and not k.startswith("HOS_CLOTH_")}
        cap = tmp / "capture"
        for mode, value in (("on", None), ("off", "0"), ("off", "off"), ("on", "1"), ("check", "check"), ("declines", "1")):
            run_env = dict(env) if value is None else dict(env, HOS_NATIVE_CLOTH=value)
            if mode == "declines":
                run_env.update(HOS_CLOTH_DECLINES="1", HOS_CLOTH_CAPTURE=str(cap), HOS_CLOTH_CAPTURE_N="3")
            r = subprocess.run([str(exe), mode], env=run_env, capture_output=True, text=True)
            print("\n".join(line for line in r.stdout.splitlines() if line.startswith("PASS")))
            if r.returncode:
                raise SystemExit("FAIL (HOS_NATIVE_CLOTH=%s, %s):\n%s%s" % (value, mode, r.stdout, r.stderr))
            if mode == "declines":
                check_capture(cap, r.stdout)


def fnv(data):
    h = 1469598103934665603
    for b in data:
        h = ((h ^ b) * 1099511628211) & (2 ** 64 - 1)
    return h


def read_capture(path):
    """A HOS_CLOTH_CAPTURE file (host/oot_cloth.c, cloth_cap_write): (version, pass, name, cases)"""
    data = path.read_bytes()
    assert data[:8] == b"OOTCLCAP", path
    ver, pas = struct.unpack_from("<II", data, 8)
    name = data[16:40].rstrip(b"\0").decode()
    at, cases = 40, []
    while at < len(data):
        assert data[at:at + 4] == b"CASE", (path, at)
        nreg, n, done = struct.unpack_from("<3I", data, at + 4)
        meta = struct.unpack_from("<4Q", data, at + 16)
        why = data[at + 48:at + 144].rstrip(b"\0").decode()
        x = struct.unpack_from("<32Q", data, at + 144)
        nzcv, fpcr, fpsr, _ = struct.unpack_from("<4I", data, at + 912)
        at += 928
        regions = []
        for _ in range(nreg):
            a, ln, role = struct.unpack_from("<QII", data, at)
            regions.append((a, role, data[at + 16:at + 16 + ln]))
            at += 16 + ln
        cases.append(dict(n=n, done=done, meta=meta, why=why, x=x, nzcv=nzcv, fpcr=fpcr, fpsr=fpsr, regions=regions))
    return ver, pas, name, cases


def check_capture(cap, out):
    """The declines run's capture files against what the fixture did (its EXPECT lines)"""
    expect = dict((line.split()[1], line.split()[2:]) for line in out.splitlines() if line.startswith("EXPECT "))
    REC, OBJ, SLOTS = 0x10000, 0x1000, 0x100000
    files = sorted(p.name for p in cap.iterdir())
    assert files == ["cloth_81c7d2e0.bin", "cloth_81c7f880.bin", "cloth_81c86720.bin", "cloth_81c88940.bin"], files
    ver, pas, name, link = read_capture(cap / "cloth_81c86720.bin")
    assert (ver, pas, name) == (1, 1, "link f_81c86720") and len(link) == 3, (ver, pas, name, len(link))
    c = link[0]
    assert (c["n"], c["done"], c["why"], c["x"][9], c["meta"][:2], c["fpsr"]) == (56, 5, "rest length NaN", 51, (REC + 60, 51), 0x10), c
    roles = {r: (a, b) for a, r, b in c["regions"]}
    assert sorted(roles) == [1, 2, 3, 4], roles.keys()
    assert roles[3][0] == REC + 60 and len(roles[3][1]) == 12 * 51
    assert roles[1][0] == SLOTS + 16 * 5 and len(roles[1][1]) == 16 * 59 and "%016x" % fnv(roles[1][1]) == expect["link"][1]
    assert roles[4] == (OBJ + 0x28, struct.pack("<Q", REC)), roles[4]
    assert [k["why"] for k in link[1:]] == ["stiffness +subnormal", "D = B-A [x] under 2^-74"] and link[1]["done"] == 0
    _, _, _, bend = read_capture(cap / "cloth_81c7f880.bin")
    b = bend[0]
    assert len(bend) == 1 and b["why"] == "a record value outside the exactness class (kernel)", b
    assert b["x"][0] == int(expect["bend"][1]) and b["x"][3] == int(expect["bend"][3])
    assert b["meta"][0] == REC + 96 and sorted(r for _, r, _ in b["regions"]) == [1, 2, 3, 5, 6, 7, 8]
    _, _, _, tether = read_capture(cap / "cloth_81c88940.bin")
    assert (len(tether), tether[0]["why"], tether[0]["x"][9]) == (1, "stiffness +subnormal", 23)
    _, _, _, bl = read_capture(cap / "cloth_81c7d2e0.bin")
    assert (len(bl), bl[0]["why"], bl[0]["x"][9]) == (1, "hi (max length) huge", 38)
    assert sorted(r for _, r, _ in bl[0]["regions"]) == [1, 2, 3, 4, 7, 8]
    print("PASS: declines: the capture files (HOS_CLOTH_CAPTURE_N=3, a quarter a reason): each declined call from its declined "
          "record, its registers (x0/x3, x9 for the rest), regions and reason")


if __name__ == "__main__":
    main()
