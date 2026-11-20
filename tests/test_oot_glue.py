"""HOS_NATIVE_GLUE: the physics glue routines' hooks (host/oot_glue.c, host/glue_kernels.c, nx2/oot_patches.py
patch_glue_native).

- nx2/oot_patches.py puts each routine's hook first in its lifted function once, on the supported build only; a second
  run changes nothing; a routine that is not there is named by report().
- host/oot_glue.c with the kernels, built as they are over a guest window of their own (and the vector constants' page
  at 0x84ca4000), against results worked out here in Python (IEEE single operations as one rounding of the exact double
  result, the boxes' bounds in double and their 2^28-unit nudge on the bit pattern, rounded to single):
  - off (unset or 0): every hook answers 0 and writes nothing;
  - on: each routine's bytes (the quaternion through both copies of its routine, the box, the transformed point), the
    registers checked here (the quaternion's x8 and NZCV, the box's NZCV, the point's x8), FPSR unchanged, the written
    pages marked; a bound of exactly zero converts to the signed zero with IDC under FZ and UFC otherwise; an empty box
    is copied as it is, in place too; a NaN in a lane no float operation reads is done; declined, with nothing written:
    a NaN or a value of 2^64 where a float operation reads it, another float mode, FPSR.IXC clear, memory outside the
    window;
  - check: the lifted routine (stood in for by the kernel itself, or by a wrong copy) runs and stays; an exact one counts
    as compared, an NZCV difference alone as the lift's, a byte or register that differs as a MISMATCH (logged once,
    counted); the "oot: glue" line every 10 s with the counts.
Exactness against the game's own routines is proven offline in Unicorn (OoT-Modding longshot-dev\\glue-rewrite.md);
this test needs no game. The gate the hooks use is the lift's own RECOMP_FPX_OPEN, cut from the vendored translator.

python -I -B tests/test_oot_glue.py [--cxx c++]
"""
import argparse
import contextlib
import io
import math
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches  # noqa: E402


def lifted_text(missing=None, powf_calls=2):
    """A lifted file with the routines as the lift writes them, as far as the patches read them (f_8003d320 with its first
    powf_calls powf calls)"""
    fns = "".join("void f_%s(Ctx *__restrict A64_NOESC c) {\n    c->x[8] = c->x[8];\n}\n" % a
                  for a in oot_patches.GLUE_NATIVE if a != missing)
    damping = ("void f_8003d320(Ctx *__restrict A64_NOESC c) {\n" +
               "".join("    %s\n    c->x[8] = c->x[8];\n" % old for old, _ in oot_patches.GLUE_POWF_CALLS[:powf_calls]) + "}\n")
    return '#include "a64.h"\nvoid f_80000000(Ctx *__restrict A64_NOESC c) {\n}\n' + fns + damping


def check_patches():
    text = lifted_text()
    out, counts, _ = oot_patches.patch_file(text, "code_hot.c", True)
    for addr in oot_patches.GLUE_NATIVE:
        assert counts["glue native " + addr] == 1, addr
        head = "void f_%s(Ctx *__restrict A64_NOESC c) {\n" % addr
        hook = oot_patches.GLUE_NATIVE_HOOK % (addr, addr) + oot_patches.GLUE_NATIVE_TAG
        assert out.count(head + hook) == 1, "f_%s: the hook is not its first statement" % addr
        assert out.count(oot_patches.GLUE_NATIVE_DECL % addr) == 1, addr
    assert "hos_glue" not in out[out.index("void f_80000000(Ctx *__restrict A64_NOESC c) {"):out.index("void f_801c0d7c(Ctx *__restrict A64_NOESC c) {")], "another function was hooked"
    again, counts2, _ = oot_patches.patch_file(out, "code_hot.c", True)
    assert again == out and all(counts2["glue native " + a] == 1 for a in oot_patches.GLUE_NATIVE), "a second run changed the text"
    plain, counts3, _ = oot_patches.patch_file(text, "code_hot.c", False)
    assert "hos_glue" not in plain and not any(counts3["glue native " + a] for a in oot_patches.GLUE_NATIVE), \
        "the hooks are made on builds other than the supported one"
    print("PASS: nx2/oot_patches.py: each glue routine's hook once, first in it, the supported build only, a second run the same")
    _, counts4, _ = oot_patches.patch_file(lifted_text(missing="80825860"), "code_hot.c", True)
    log = io.StringIO()
    with contextlib.redirect_stdout(log):
        oot_patches.report(["code_hot.c"], [counts4], True)
    assert re.search(r"WARNING: the physics glue routine f_80825860 was hooked 0 times", log.getvalue()), log.getvalue()
    assert "f_801c0d7c was hooked" not in log.getvalue()
    print("PASS: nx2/oot_patches.py: report() names a glue routine that was not hooked")
    memo = out[out.index(oot_patches.GLUE_POWF_HEAD):]
    for old, site in oot_patches.GLUE_POWF_CALLS:
        assert old not in memo and memo.count("hos_glue_powf_memo(c, f_85751000, %d);" % site) == 1, site
    assert counts["glue powf memo"] == 1 and out.count(oot_patches.GLUE_POWF_DECL) == 1
    assert counts2["glue powf memo"] == 1 and "hos_glue_powf_memo" not in plain
    short, counts5, _ = oot_patches.patch_file(lifted_text(powf_calls=1), "code_hot.c", True)
    assert "hos_glue_powf_memo" not in short and counts5["glue powf memo missed"] == 1
    log = io.StringIO()
    with contextlib.redirect_stdout(log):
        oot_patches.report(["code_hot.c"], [counts5], True)
    assert "f_8003d320's powf calls were made memo calls 0 times, not once (a call it needs is not there)" in log.getvalue()
    print("PASS: nx2/oot_patches.py: f_8003d320's two powf calls made memo calls, both or neither, once, reported when not")


# ---- the routines in Python: one rounding of each single operation (exact in double first: 53 >= 2 * 24 + 2) -----------
def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def bits32(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def quat(m):
    """f_801c0d7c: the 16 bytes stored, x8, NZCV (four bits) for the columns m (12 floats, lanes w unused)"""
    c0, c1, c2 = m[0:4], m[4:8], m[8:12]
    a, s_, mu = (lambda x, y: f32(x + y)), (lambda x, y: f32(x - y)), (lambda x, y: f32(x * y))
    if c2[2] < 0:
        t5, t6, v16 = s_(c0[0], c1[1]), s_(1.0, c2[2]), a(c0[1], c1[0])
        q = [a(t5, t6), v16, a(c0[2], c2[0]), s_(c1[2], c2[1])] if c0[0] > c1[1] else \
            [v16, s_(t6, t5), a(c1[2], c2[1]), s_(c2[0], c0[2])]
    else:
        t6, t5, t7 = a(c0[0], c1[1]), s_(c0[1], c1[0]), a(c2[2], 1.0)
        q = [a(c0[2], c2[0]), a(c1[2], c2[1]), s_(t7, t6), t5] if c0[0] < -c1[1] else \
            [s_(c1[2], c2[1]), s_(c2[0], c0[2]), t5, a(t6, t7)]
    sq = [mu(x, x) for x in q]
    s = a(a(sq[0], sq[1]), a(sq[2], sq[3]))
    z = (bits32(s) & 0x7f800000) == 0
    if z:
        out = [mu(x, 0.0) for x in q]
    else:
        r = f32(math.sqrt(s))
        out = [f32(x / r) for x in q]
    return struct.pack("<4f", *out), bits32(s), 4 if z else 0


def nudge(v, up):
    b = struct.unpack("<Q", struct.pack("<d", v))[0]
    b = (b + (0x10000000 if up else -0x10000000)) & (2 ** 64 - 1)
    return struct.unpack("<d", struct.pack("<Q", b))[0]


def aabb(xf, box, half=(0.5, 0.5), bias=(0.0, 0.0)):
    """f_80825860: the 32 bytes stored, NZCV and whether a bound is zero, for the transform xf (19 floats: three
    columns, t, o) and the box (8)"""
    mn, mx = box[0:4], box[4:8]
    if any(mn[i] > mx[i] for i in range(3)):
        return struct.pack("<8f", *box), None, 0
    hl, bl = [half[0], half[1]] * 2, [bias[0], bias[1]] * 2
    a, mu = (lambda x, y: f32(x + y)), (lambda x, y: f32(x * y))
    c = [mu(a(mn[i], mx[i]), hl[i]) for i in range(4)]
    h = [mu(f32(mx[i] - mn[i]), hl[i]) for i in range(4)]
    col = [xf[0:4], xf[4:8], xf[8:12]]
    t, o = xf[12:16], xf[16:19]
    C = [a(mu(col[2][i], c[2]), a(mu(col[0][i], c[0]), mu(col[1][i], c[1]))) for i in range(4)]
    E = [a(a(bl[i], abs(mu(col[0][i], h[0]))), a(abs(mu(col[1][i], h[1])), abs(mu(col[2][i], h[2])))) for i in range(4)]
    base = [t[0] + o[0], t[1] + o[1], t[2] + o[2], t[3] + o[2]]
    lo, hi, zero = [], [], 0
    for i in range(4):
        X = base[i] + C[i]
        lv, hv = X - E[i], X + E[i]
        lo.append(f32(nudge(lv, lv <= 0)))
        hi.append(f32(nudge(hv, hv >= 0)))
        zero |= lv == 0 or hv == 0
    nzcv = 8 if hv < 0 else 6 if hv == 0 else 2   # (the last comparison: the bound hi of lane w)
    return struct.pack("<8f", *(lo + hi)), nzcv, int(zero)


def qst(xf, p, half=(0.5, 0.5)):
    """f_80171890: the 16 bytes stored for the transform xf (12 floats: t, q, s) and the point p (4)"""
    t, q, s = xf[0:4], xf[4:8], xf[8:12]
    a, sb, mu = (lambda x, y: f32(x + y)), (lambda x, y: f32(x - y)), (lambda x, y: f32(x * y))
    ps = [mu(p[i], s[i]) for i in range(4)]
    q3 = mu(q[3], q[3])
    w = [sb(q3, half[0]), sb(q3, half[1])] * 2
    v5 = [mu(q[i], ps[i]) for i in range(4)]
    d = a(a(v5[0], v5[1]), v5[2])
    v4 = [a(mu(ps[i], w[i]), mu(q[i], d)) for i in range(4)]
    qs, pss = [q[1], q[2], q[0], q[1]], [ps[1], ps[2], ps[0], ps[1]]
    v1 = [sb(mu(q[i], pss[i]), mu(ps[i], qs[i])) for i in range(4)]
    v3 = [v1[1], v1[2], v1[0], 0.0]
    v0 = [a(v4[i], mu(v3[i], q[3])) for i in range(4)]
    v0 = [a(t[i], a(v0[i], v0[i])) for i in range(4)]
    return struct.pack("<4f", *v0)


def c_bytes(b):
    return "{" + ",".join("0x%02x" % x for x in b) + "}"


def vectors():
    """vectors.h: known answers worked out above, as C arrays the fixture checks"""
    rng = random.Random(20261120)
    out = ["/* (made by tests/test_oot_glue.py) */"]
    qs = []
    for k in range(48):
        ax = [rng.uniform(-1, 1) for _ in range(3)]
        n = math.sqrt(sum(x * x for x in ax))
        ax = [x / n for x in ax]
        ang = math.pi + rng.uniform(-0.3, 0.3) if k % 3 == 0 else rng.uniform(0, 2 * math.pi)
        cs, sn, kk = math.cos(ang), math.sin(ang), 1 - math.cos(ang)
        x, y, z = ax
        r = [[cs + x * x * kk, x * y * kk - z * sn, x * z * kk + y * sn], [y * x * kk + z * sn, cs + y * y * kk, y * z * kk - x * sn],
             [z * x * kk - y * sn, z * y * kk + x * sn, cs + z * z * kk]]
        m = []
        for col in range(3):
            m += [f32(r[0][col]), f32(r[1][col]), f32(r[2][col]), 0.0]
        if k == 47:
            m = [0.0] * 12
        mem, x8, nzcv = quat(m)
        qs.append("{%s, %s, 0x%x, %d}" % (c_bytes(struct.pack("<12f", *m)), c_bytes(mem), x8, nzcv))
    out.append("static const struct { uint8_t m[48], out[16]; uint32_t x8; int nzcv; } QV[] = {%s};" % ",\n".join(qs))
    av = []
    for k in range(48):
        ang = rng.uniform(0, 2 * math.pi)
        s = rng.uniform(0.5, 3)
        cs, sn = math.cos(ang) * s, math.sin(ang) * s
        cols = [[f32(cs), f32(sn), 0.0, 0.0], [f32(-sn), f32(cs), 0.0, 0.0], [0.0, 0.0, f32(s), 0.0]]
        t = [f32(rng.uniform(-4000, 4000)) for _ in range(3)] + [0.0 if k % 2 else 1.0]
        o = [f32(rng.uniform(-50, 50)) for _ in range(3)] if k % 4 else [0.0, 0.0, 0.0]
        if k in (9, 13):   # (lane w's bounds zero: t.w + o.z = 0)
            o[2] = 0.0
        xf =cols[0] + cols[1] + cols[2] + t + o
        ctr = [f32(rng.uniform(-3000, 3000)) for _ in range(3)]
        he = [f32(rng.uniform(0, 30)) for _ in range(3)]
        box = [f32(ctr[i] - he[i]) for i in range(3)] + [0.0] + [f32(ctr[i] + he[i]) for i in range(3)] + [0.0]
        if k == 5:   # empty: min above max in z
            box[2], box[6] = f32(box[6] + 1), box[2]
        mem, nzcv, zero = aabb(xf, box)
        av.append("{%s, %s, %s, %d, %d}" % (c_bytes(struct.pack("<19f", *xf)), c_bytes(struct.pack("<8f", *box)), c_bytes(mem),
                                             -1 if nzcv is None else nzcv, zero))
    out.append("static const struct { uint8_t xf[76], box[32], out[32]; int nzcv, zero; } AV[] = {%s};" % ",\n".join(av))
    tv = []
    for k in range(32):
        q = [rng.gauss(0, 1) for _ in range(4)]
        n = math.sqrt(sum(x * x for x in q))
        q = [f32(x / n) for x in q]
        t = [f32(rng.uniform(-4000, 4000)) for _ in range(3)] + [0.0]
        sc = [f32(rng.uniform(0.5, 2)) for _ in range(3)] + [1.0 if k % 2 else 0.0]
        pt = [f32(rng.uniform(-80, 80)) for _ in range(3)] + [0.0 if k % 3 else 1.0]
        xf = t + q + sc
        tv.append("{%s, %s, %s}" % (c_bytes(struct.pack("<12f", *xf)), c_bytes(struct.pack("<4f", *pt)), c_bytes(qst(xf, pt))))
    out.append("static const struct { uint8_t xf[48], p[16], out[16]; } TV[] = {%s};" % ",\n".join(tv))
    return "\n".join(out) + "\n"


HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef struct { uint64_t x[32]; uint64_t pc; uint8_t n, z, c, v; int halted; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; } Ctx;
typedef void (*A64Fn)(Ctx *);
#define WINDOW 0x100000ull   /* (1 MB of guest memory, and the vector constants' page at 0x84ca4000) */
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
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "hos.h"
#include "oot_glue.c"   /* (its statics: the counts are read) */
#include "vectors.h"
uint8_t *window, table_page[0x1000];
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
    if (strstr(line, "oot: glue (HOS_NATIVE_GLUE=")) logged_lines++, strcpy(last_line, line);
    printf("  log: %.300s\n", line);
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
#define W(a) (window + (a))

enum { QM = 0x1000, QO = 0x2000, AX = 0x3000, AB = 0x4000, AO = 0x5000, TAB = 0x6000, TX = 0x8000, TP = 0x9000,
       TO = 0xa000 };

static void table(void) {   /* the vector constants: [0x84ca4680] -> TAB, (0, 0) at +0x50, (0.5, 0.5) at +0x150 */
    const uint64_t t = TAB;
    const float half[2] = {0.5f, 0.5f};
    memcpy(table_page + 0x680, &t, 8);
    memset(W(TAB + 0x50), 0, 8);
    memcpy(W(TAB + 0x150), half, 8);
}
static void ctx(Ctx *c, uint64_t fpcr, uint64_t fpsr) {
    memset(c, 0, sizeof *c);
    for (int r = 0; r < 32; r++) c->x[r] = 0x1111111111111111ull * (uint64_t)(r + 1), c->vreg[r][0] = c->vreg[r][1] = ~(uint64_t)r;
    c->n = 1, c->z = 0, c->c = 1, c->v = 1, c->fpcr = fpcr, c->fpsr = fpsr;
}
static void quat_args(Ctx *c, int i) {
    memcpy(W(QM), QV[i].m, 48);
    memset(W(QO), 0xee, 16);
    c->x[0] = QO, c->x[1] = QM;
}
static void aabb_args(Ctx *c, int i) {
    memcpy(W(AX), AV[i].xf, 76), memcpy(W(AB), AV[i].box, 32), memset(W(AO), 0xee, 32);
    c->x[0] = AX, c->x[1] = AB, c->x[2] = AO;
}
static void qst_args(Ctx *c, int i) {
    memcpy(W(TX), TV[i].xf, 48), memcpy(W(TP), TV[i].p, 16), memset(W(TO), 0xee, 16);
    c->x[0] = TO, c->x[1] = TX, c->x[2] = TP;
}

static void run_off(void) {
    Ctx c, k;
    for (int i = 0; i < 4; i++) {
        ctx(&c, 0, 0x10), quat_args(&c, i), k = c;
        CHECK(hos_glue_801c0d7c(&c, NULL) == 0 && !memcmp(&c, &k, sizeof c) && W(QO)[0] == 0xee);
        ctx(&c, 0, 0x10), aabb_args(&c, i), k = c;
        CHECK(hos_glue_80825860(&c, NULL) == 0 && !memcmp(&c, &k, sizeof c) && W(AO)[0] == 0xee);
        ctx(&c, 0, 0x10), quat_args(&c, i), k = c;
        CHECK(hos_glue_804f8990(&c, NULL) == 0 && !memcmp(&c, &k, sizeof c) && W(QO)[0] == 0xee);
        ctx(&c, 0, 0x10), qst_args(&c, i), k = c;
        CHECK(hos_glue_80171890(&c, NULL) == 0 && !memcmp(&c, &k, sizeof c) && W(TO)[0] == 0xee);
    }
    for (size_t q = 0; q < sizeof marks; q++) CHECK(!marks[q]);
    puts("PASS: off: every hook answers 0 and writes nothing");
}

static void run_on(void) {
    Ctx c;
    for (int fz = 0; fz < 2; fz++) {
        const uint64_t fpcr = fz ? 1u << 24 : 0;
        for (size_t i = 0; i < sizeof QV / sizeof QV[0]; i++) {
            ctx(&c, fpcr, 0x10), quat_args(&c, (int)i);
            memset(marks, 0, sizeof marks);
            CHECK(hos_glue_801c0d7c(&c, NULL) == 1);
            CHECK(!memcmp(W(QO), QV[i].out, 16) && c.x[8] == QV[i].x8 && c.fpsr == 0x10 && marks[QO >> 12]);
            CHECK(c.n == 0 && c.z == (QV[i].nzcv >> 2 & 1) && c.c == 0 && c.v == 0);
            CHECK(!memcmp(c.vreg[0], QV[i].out, 16) && c.x[0] == QO && c.x[9] == 0x1111111111111111ull * 10);
            Ctx d;   /* (the copy of the routine elsewhere: the same answer) */
            ctx(&d, fpcr, 0x10), quat_args(&d, (int)i);
            CHECK(hos_glue_804f8990(&d, NULL) == 1 && !memcmp(W(QO), QV[i].out, 16) && !memcmp(&c, &d, sizeof c));
        }
        for (size_t i = 0; i < sizeof AV / sizeof AV[0]; i++) {
            ctx(&c, fpcr, 0x10), aabb_args(&c, (int)i);
            CHECK(hos_glue_80825860(&c, NULL) == 1);
            CHECK(!memcmp(W(AO), AV[i].out, 32));
            if (AV[i].nzcv >= 0) {   /* (a bound of zero: flagged as Arm flags it) */
                CHECK(c.fpsr == (!AV[i].zero ? 0x10u : fz ? 0x90u : 0x18u));
                CHECK((c.n << 3 | c.z << 2 | c.c << 1 | c.v) == AV[i].nzcv);
            } else {   /* (the empty box: copied, NZCV and FPSR as they were) */
                CHECK(c.fpsr == 0x10 && c.n == 1 && c.c == 1 && c.v == 1 && c.x[8] == ((uint64_t *)AV[i].box)[0]);
            }
        }
        for (size_t i = 0; i < sizeof TV / sizeof TV[0]; i++) {
            ctx(&c, fpcr, 0x10), qst_args(&c, (int)i);
            memset(marks, 0, sizeof marks);
            CHECK(hos_glue_80171890(&c, NULL) == 1);
            CHECK(!memcmp(W(TO), TV[i].out, 16) && !memcmp(c.vreg[0], TV[i].out, 16) && c.x[8] == TAB && c.fpsr == 0x10 &&
                  marks[TO >> 12]);
        }
    }
    puts("PASS: on: the quaternions (both copies), boxes and points worked out in Python, x8, NZCV, FPSR and the marks");

    ctx(&c, 0, 0x10), aabb_args(&c, 1);   /* in place: out = the box */
    c.x[2] = AB;
    CHECK(hos_glue_80825860(&c, NULL) == 1 && !memcmp(W(AB), AV[1].out, 32));
    ctx(&c, 0, 0x10), aabb_args(&c, 5);
    c.x[2] = AB + 8;   /* (the empty box over itself: the routine's order of loads and stores) */
    uint8_t want[40];
    memcpy(want, W(AB), 32), memcpy(want + 32, W(AB + 32), 8);
    {
        uint64_t q[5];
        memcpy(q, want, 40);
        const uint64_t a = q[3], b = q[1];
        q[2] = b, q[4] = a;   /* str x9 -> +8+8, str x8 -> +8+0x18 */
        const uint64_t a2 = q[0], b2 = q[2];
        q[3] = b2, q[1] = a2;
        memcpy(want, q, 40);
    }
    CHECK(hos_glue_80825860(&c, NULL) == 1 && !memcmp(W(AB), want, 40));
    puts("PASS: on: a box transformed in place, an empty box copied over itself in the routine's order");

    const float nan = __builtin_nanf(""), big = 18446744073709551616.0f;
    ctx(&c, 0, 0x10), quat_args(&c, 1);
    memcpy(W(QM + 8), &nan, 4);
    CHECK(hos_glue_801c0d7c(&c, NULL) == 0 && W(QO)[0] == 0xee);
    ctx(&c, 0, 0x10), quat_args(&c, 1);
    memcpy(W(QM + 16), &big, 4);
    CHECK(hos_glue_801c0d7c(&c, NULL) == 0 && W(QO)[0] == 0xee);
    ctx(&c, 0, 0x10), quat_args(&c, 1);
    memcpy(W(QM + 12), &nan, 4);   /* (a lane w: read by no float operation) */
    CHECK(hos_glue_801c0d7c(&c, NULL) == 1);
    ctx(&c, 1u << 25, 0x10), quat_args(&c, 1);
    CHECK(hos_glue_801c0d7c(&c, NULL) == 0);
    ctx(&c, 0, 0), quat_args(&c, 1);
    CHECK(hos_glue_801c0d7c(&c, NULL) == 0);
    ctx(&c, 0, 0x10), quat_args(&c, 1);
    c.x[0] = WINDOW - 8;
    CHECK(hos_glue_801c0d7c(&c, NULL) == 0);
    ctx(&c, 0, 0x10), aabb_args(&c, 2);
    memcpy(W(AX + 0x30), &big, 4);
    CHECK(hos_glue_80825860(&c, NULL) == 0 && W(AO)[0] == 0xee);
    ctx(&c, 0, 0x10), aabb_args(&c, 2);
    memcpy(W(AB + 4), &nan, 4);
    CHECK(hos_glue_80825860(&c, NULL) == 0 && W(AO)[0] == 0xee);
    ctx(&c, 0, 0x10), aabb_args(&c, 2);
    memset(table_page + 0x680, 0x7f, 8);   /* (the constants' pointer outside guest memory) */
    CHECK(hos_glue_80825860(&c, NULL) == 0);
    table();
    ctx(&c, 0, 0x10), qst_args(&c, 3);
    memcpy(W(TP + 12), &nan, 4);   /* (p.w: s.w * p.w is a float operation) */
    CHECK(hos_glue_80171890(&c, NULL) == 0 && W(TO)[0] == 0xee);
    ctx(&c, 0, 0x10), qst_args(&c, 3);
    memcpy(W(TX + 12), &nan, 4);   /* (t.w: added last, also a float operation) */
    CHECK(hos_glue_80171890(&c, NULL) == 0 && W(TO)[0] == 0xee);
    ctx(&c, 3u << 22, 0x10), qst_args(&c, 3);
    CHECK(hos_glue_80171890(&c, NULL) == 0);
    ctx(&c, 0, 0x10), qst_args(&c, 3);
    c.x[2] = WINDOW;
    CHECK(hos_glue_80171890(&c, NULL) == 0);
    glue_flush();
    CHECK(glue_total[K_QUAT][S_VALUES] == 2 && glue_total[K_QUAT][S_GATE] == 2 && glue_total[K_QUAT][S_RANGE] == 1);
    CHECK(glue_total[K_AABB][S_VALUES] == 2 && glue_total[K_AABB][S_RANGE] == 1);
    CHECK(glue_total[K_QST][S_VALUES] == 2 && glue_total[K_QST][S_GATE] == 1 && glue_total[K_QST][S_RANGE] == 1);
    puts("PASS: on: NaN, 2^64, another float mode, IXC clear, memory outside: declined, nothing written");
}

/* check mode's stand-ins for the lifted routines: the kernel itself (an exact lift), the same with NZCV the lift's, a
   wrong byte */
static int lifted_calls, lifted_bad;
static void lifted_quat(Ctx *c) {
    lifted_calls++;
    if (!glue_quat_801c0d7c(W(c->x[1]), W(c->x[0]), regs_of(c))) return;   /* (a NaN: the lift's own answer, here none) */
    if (lifted_bad == 1) c->c ^= 1;
    if (lifted_bad == 2) W(c->x[0])[3] ^= 1;
}
static void lifted_aabb(Ctx *c) {
    lifted_calls++;
    CHECK(glue_aabb_80825860(W(c->x[0]), W(c->x[1]), W(c->x[2]), W(TAB + 0x150), W(TAB + 0x50), (int)(c->fpcr >> 24 & 1), regs_of(c)));
    if (lifted_bad == 2) c->vreg[21][1] ^= 1;
}

/* ---- the powf memo: stand-ins for the lifted powf. fake: a function of s0, s1 alone (writes s0 and clears v0's other
   lanes, x8, v2, NZCV; raises IXC). leaky: also copies x5 into x6 (depends on a register that is not an argument).
   ovf: also raises OFC. With powf_other set, fake's x8 differs (check mode must see it) */
static int powf_calls, powf_other;
static void fake_powf(Ctx *c) {
    powf_calls++;
    float a, b;
    memcpy(&a, c->vreg[0], 4), memcpy(&b, c->vreg[1], 4);
    const float r = a * b + 0.25f;
    c->vreg[0][0] = 0, c->vreg[0][1] = 0;
    memcpy(c->vreg[0], &r, 4);
    c->x[8] = (c->vreg[1][0] & 0xffffffffu) * 3 + (uint64_t)powf_other;
    c->vreg[2][0] = 0x1234, c->vreg[2][1] = 0;
    c->n = 0, c->z = 1, c->c = 1, c->v = 0;
    c->fpsr |= 0x10;
}
static void leaky_powf(Ctx *c) { fake_powf(c), c->x[6] = c->x[5]; }
static void ovf_powf(Ctx *c) { fake_powf(c), c->fpsr |= 0x4; }
static void powf_ctx(Ctx *c, float a, float b, uint64_t seed) {
    ctx(c, 0, 0x10);
    for (int r = 0; r < 32; r++) c->x[r] ^= seed * (uint64_t)(r + 3), c->vreg[r][0] ^= seed, c->vreg[r][1] ^= seed * 7;
    c->x[31] = 0x8000;
    c->n = (uint8_t)(seed & 1), c->z = (uint8_t)(seed >> 1 & 1);
    c->vreg[0][0] = (c->vreg[0][0] & ~0xffffffffull), c->vreg[1][0] = (c->vreg[1][0] & ~0xffffffffull);
    memcpy(c->vreg[0], &a, 4), memcpy(c->vreg[1], &b, 4);
}
/* the memo call against the stand-in run straight on a copy: 1 when the contexts are the same */
static int powf_same(Ctx *c, A64Fn fn, int site) {
    Ctx want = *c;
    const int keep = powf_calls;
    fn(&want);
    powf_calls = keep;
    hos_glue_powf_memo(c, fn, site);
    return !memcmp(c, &want, sizeof want);
}

static void run_powf(int mode_on) {
    Ctx c;
    powf_ctx(&c, 0.95f, 1.3f, 1);
    if (!mode_on) {
        CHECK(powf_same(&c, fake_powf, 0) && powf_calls == 1);
        powf_ctx(&c, 0.95f, 1.3f, 2);
        CHECK(powf_same(&c, fake_powf, 0) && powf_calls == 2);
        puts("PASS: off: the powf calls run as lifted");
        return;
    }
    CHECK(powf_same(&c, fake_powf, 0) && powf_calls == 3);   /* (the fill: the call and its two pattern copies) */
    for (uint64_t k = 2; k < 6; k++) {
        powf_ctx(&c, 0.95f, 1.3f, k);
        CHECK(powf_same(&c, fake_powf, 0) && powf_calls == 3);   /* (replays, whatever the other registers hold) */
    }
    powf_ctx(&c, 0.95f, 1.3f, 9);
    CHECK(powf_same(&c, fake_powf, 1) && powf_calls == 6);   /* (the other site has its own memo) */
    powf_ctx(&c, 0.95f, 1.0f, 9);
    CHECK(powf_same(&c, fake_powf, 0) && powf_calls == 7);   /* (y = 1: straight to powf) */
    powf_ctx(&c, 0.95f, 1.3f, 9);
    c.fpsr = 0;
    CHECK(powf_same(&c, fake_powf, 0) && powf_calls == 8);   /* (IXC clear: straight to powf) */
    powf_ctx(&c, 0.95f, 1.3f, 9);
    c.fpcr = 1u << 22;
    CHECK(powf_same(&c, fake_powf, 0) && powf_calls == 11);  /* (another FPCR: a new key) */
    powf_ctx(&c, 0.9f, 1.3f, 10);
    CHECK(powf_same(&c, leaky_powf, 0) && powf_calls == 14);
    powf_ctx(&c, 0.9f, 1.3f, 11);
    CHECK(powf_same(&c, leaky_powf, 0) && powf_calls == 15);   /* (depends on x5: not memoised, runs) */
    powf_ctx(&c, 0.8f, 1.3f, 12);
    CHECK(powf_same(&c, ovf_powf, 0) && powf_calls == 18);
    powf_ctx(&c, 0.8f, 1.3f, 13);
    CHECK(powf_same(&c, ovf_powf, 0) && powf_calls == 19);   /* (raises a flag but IXC: not memoised, runs) */
    glue_flush();
    CHECK(glue_total[K_POWF0][S_NATIVE] == 4 && glue_total[K_POWF0][S_GATE] == 1 && glue_total[K_POWF0][S_VALUES] == 4);
    puts("PASS: on: a powf call replayed exactly after its fill; y = 1, IXC clear, another FPCR, a register dependence or a "
         "raised flag run as lifted");
}

static void run_check(void) {
    Ctx c;
    for (int i = 0; i < 4; i++) {
        ctx(&c, 0, 0x10), quat_args(&c, i);
        CHECK(hos_glue_801c0d7c(&c, lifted_quat) == 1 && !memcmp(W(QO), QV[i].out, 16));
        ctx(&c, 0, 0x10), aabb_args(&c, i);
        CHECK(hos_glue_80825860(&c, lifted_aabb) == 1 && !memcmp(W(AO), AV[i].out, 32));
    }
    glue_flush();
    CHECK(lifted_calls == 8 && glue_total[K_QUAT][S_CHECKED] == 4 && glue_total[K_AABB][S_CHECKED] == 4);
    CHECK(glue_total[K_QUAT][S_MISMATCH] == 0 && glue_total[K_AABB][S_MISMATCH] == 0 && !logged_first);
    puts("PASS: check: the lifted routine runs and stays, the host's copy compared equal");
    lifted_bad = 1;
    ctx(&c, 0, 0x10), quat_args(&c, 0);
    CHECK(hos_glue_801c0d7c(&c, lifted_quat) == 1);
    lifted_bad = 2;
    ctx(&c, 0, 0x10), quat_args(&c, 0);
    CHECK(hos_glue_801c0d7c(&c, lifted_quat) == 1);
    ctx(&c, 0, 0x10), aabb_args(&c, 0);
    CHECK(hos_glue_80825860(&c, lifted_aabb) == 1);
    lifted_bad = 0;
    ctx(&c, 0, 0x10), quat_args(&c, 0);
    memcpy(W(QM), &(float){__builtin_nanf("")}, 4);   /* (declined: not compared, the lifted routine still runs) */
    CHECK(hos_glue_801c0d7c(&c, lifted_quat) == 1);
    glue_flush();
    CHECK(glue_total[K_QUAT][S_FLAGS] == 1 && glue_total[K_QUAT][S_MISMATCH] == 1 && glue_total[K_AABB][S_MISMATCH] == 1);
    CHECK(glue_total[K_QUAT][S_UNCHECKED] == 1 && logged_first == 1);
    puts("PASS: check: an NZCV difference alone is the lift's; a byte or a register off is a MISMATCH, logged once");
    now_ns += GLUE_LOG_NS * 2;
    glue_flush();
    CHECK(logged_lines == 1 && strstr(last_line, "quat f_801c0d7c: calls 7 (native 6") && strstr(last_line, "MISMATCHES in all 2"));
    puts("PASS: check: the oot: glue line, every 10 s, with each routine's counts and the mismatches");
    Ctx p;
    powf_ctx(&p, 0.95f, 1.3f, 1);
    hos_glue_powf_memo(&p, fake_powf, 0);
    powf_ctx(&p, 0.95f, 1.3f, 2);
    CHECK(powf_same(&p, fake_powf, 0) && powf_calls == 4);   /* (check: the replay and the real call, the real one kept) */
    powf_other = 1;
    powf_ctx(&p, 0.95f, 1.3f, 3);
    CHECK(powf_same(&p, fake_powf, 0));
    powf_other = 0;
    glue_flush();
    CHECK(glue_total[K_POWF0][S_CHECKED] == 2 && glue_total[K_POWF0][S_MISMATCH] == 1);
    puts("PASS: check: a powf replay compared with the call itself, a difference counted");
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "off";
    window = (uint8_t *)calloc(1, WINDOW);
    CHECK(window);
    table();
    if (!strcmp(mode, "off")) run_off();
    else if (!strcmp(mode, "on")) run_on();
    else run_check();
    if (strcmp(mode, "check")) run_powf(!strcmp(mode, "on"));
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
    p.add_argument("--cxx", default="c++")
    a = p.parse_args()
    check_patches()
    cc = shutil.which(a.cxx) or shutil.which("clang++") or shutil.which("g++")
    if not cc:
        print("SKIP: no C compiler")
        return
    with tempfile.TemporaryDirectory(prefix="oot-glue-") as tmp:
        tmp = Path(tmp)
        (tmp / "hos.h").write_text(HOS_H.replace("@GATE@", gate()), encoding="utf-8")
        (tmp / "vectors.h").write_text(vectors(), encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        # (beside the stand-in hos.h: an include in quotes looks in the including file's folder first)
        for f in ("oot_glue.c", "glue_kernels.c", "glue_kernels.h"):
            (tmp / f).write_text((ROOT / "host" / f).read_text(encoding="utf-8"), encoding="utf-8")
        exes = []
        for opt in ("-O2", "-O0"):   # (the kernels' bits must not depend on the optimiser)
            objs = []
            for src, extra in (("glue_kernels.c", []), ("fixture.c", ["-include", str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")])):
                o = tmp / ("%s%s.o" % (src[:-2], opt))
                subprocess.run([cc, "-x", "c", "-std=gnu11", opt, "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                                "-ffp-contract=off"] + extra + ["-I", str(tmp), "-c", str(tmp / src), "-o", str(o)], check=True)
                objs.append(str(o))
            exe = tmp / ("fixture%s%s" % (opt, ".exe" if os.name == "nt" else ""))
            subprocess.run([cc] + objs + ["-o", str(exe)], check=True)
            exes.append(exe)
        env = {k: v for k, v in os.environ.items() if k != "HOS_NATIVE_GLUE"}
        for exe in exes:
            for mode, value in (("off", None), ("off", "0"), ("on", "1"), ("check", "check")):
                run_env = dict(env) if value is None else dict(env, HOS_NATIVE_GLUE=value)
                r = subprocess.run([str(exe), mode], env=run_env, capture_output=True, text=True)
                print("\n".join(line for line in r.stdout.splitlines() if line.startswith("PASS")))
                if r.returncode:
                    raise SystemExit("FAIL (%s, HOS_NATIVE_GLUE=%s):\n%s%s" % (exe.name, value, r.stdout, r.stderr))


if __name__ == "__main__":
    main()
