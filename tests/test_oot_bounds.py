"""HOS_NATIVE_BOUNDS: the model box's hook (host/oot_bounds.c, nx2/oot_patches.py patch_bounds_native).

- nx2/oot_patches.py puts "if (hos_bounds_80ba37a0(c, f_80ba37a0)) return;" first in f_80ba37a0 once, with its
  declaration, on the supported build only; a second run changes nothing; another function is not touched; report()
  warns when the function was not hooked once.
- host/oot_bounds.c, built as it is with the kernel over a guest window of its own, the lifted routine stood in for by
  an exact lift (the plain C kernel's answer written to x1) or a wrong one:
  - off (unset or 0): the hook answers 0 and writes nothing; the stand-in is not called by the hook;
  - on: the call is answered with the kernel's six words at x1, its page marked, NZCV as the routine's last CMP leaves
    it (equal) when the model has a mesh and as it was when not, FPSR and every other register as they were; another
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
          "void f_80ba6d80(Ctx *__restrict A64_NOESC c) {\n    c->x[8] = 3;\n}\n")


def check_patches():
    out, counts, _ = oot_patches.patch_file(LIFTED, "code_hot.c", True)
    assert counts["bounds native"] == 1
    at = out.index(oot_patches.BOUNDS_NATIVE_HEAD)
    body = out[at + len(oot_patches.BOUNDS_NATIVE_HEAD):]
    assert body.startswith(oot_patches.BOUNDS_NATIVE_CALL + oot_patches.BOUNDS_NATIVE_TAG), "the hook is not the first statement"
    assert out.count("hos_bounds_80ba37a0(c, f_80ba37a0)") == 1 and out.count(oot_patches.BOUNDS_NATIVE_DECL) == 1
    assert out.index(oot_patches.BOUNDS_NATIVE_DECL) < out.index("void f_80ba3700("), "the declaration is not before the code"
    for other in ("void f_80ba3700(", "void f_80ba6d80("):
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


HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef struct { uint64_t x[32]; uint8_t n, z, c, v; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; } Ctx;
typedef void (*A64Fn)(Ctx *);
#define WINDOW 0x200000ull
extern uint8_t *window;
extern uint8_t marks[WINDOW >> 12];
#define A64_MEM window
#define GP(a) ((void *)(window + (uint32_t)(a)))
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
#include "oot_bounds.c"   /* (its statics: the counts are read) */
uint8_t *window;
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
static void p64(uint64_t a, uint64_t v) { memcpy(window + a, &v, 8); }
static void p32(uint64_t a, uint32_t v) { memcpy(window + a, &v, 4); }
static void p16(uint64_t a, uint16_t v) { memcpy(window + a, &v, 2); }
enum { M = 0x1000, VT = 0x2000, IDX = 0x3000, TBL = 0x3100, SHP = 0x3400, ENT = 0x4000, SREC = 0x6000, BIDX = 0x8000,
       BOX = 0xa000, PH = 0xb000, PAL = 0x10000, SP = 0x1f0000, OUT = SP + 0x18 };

static void model(int meshes) {   /* meshes of 3 bones and of one bone, rotated and moved boxes */
    memset(window, 0, WINDOW), memset(marks, 0, sizeof marks);
    p64(M, VT), p16(M + 0x24, (uint16_t)meshes), p64(M + 0x30, IDX), p64(M + 0xf8, PH), p64(M + 0x100, ENT), p64(M + 0x158, TBL);
    p64(VT + 0x1f8, 0x835ba2e0u), p64(VT + 0x2f8, 0x835b6f90u), p64(PH + 0x20, PAL);
    for (int i = 0; i < meshes; i++) {
        const uint64_t s = SREC + 0x60 * i;
        p16(IDX + 2 * i, (uint16_t)i), p64(TBL + 8 * i, SHP + 0x20 * i), p16(SHP + 0x20 * i + 0x18, (uint16_t)i);
        p64(ENT + 0x70 * i, s), p32(s + 4, 0x10), p64(s + 0x20, BIDX + 0x80 * i), p64(s + 0x38, BOX + 0x18 * i);
        window[s + 0x5a] = (uint8_t)(i & 1 ? 0 : 1), p16(s + 0x54, (uint16_t)i), p16(s + 0x58, 3);
        for (int j = 0; j < 3; j++) p16(BIDX + 0x80 * i + 2 * j, (uint16_t)(i + j));
        const float b[6] = {1.5f * (float)i, -2.0f, 0.25f, 3.0f, 4.5f + (float)i, 0.75f};
        memcpy(window + BOX + 0x18 * i, b, 24);
    }
    for (int j = 0; j < 16; j++) {
        const float c = 0.6f + 0.01f * (float)j, s = 0.8f;
        const float m[16] = {c, s, 0, 0, -s, c, 0, 0, 0, 0, 1.25f, 0, 100.0f + (float)j, -35.5f, 7.0f * (float)j, 1};
        memcpy(window + PAL + 64 * j, m, 64);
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
static int want_of(void) {   /* the plain C kernel's answer (nothing written) */
    BoundsBox b;
    memset(&b, 0, sizeof b);
    b.mem = window, b.model = M, b.out = OUT, b.sp = SP;
    const int ok = bounds_model_box_80ba37a0_scalar(&b);
    memcpy(want, b.box, 24);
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
    memcpy(window + c->x[1], w, 24);
    c->n = 0, c->z = 1, c->c = 1, c->v = 0;
    for (int r = 0; r < 19; r++) c->x[r] = 0x5555;   /* (the caller-saved registers: dead after the call) */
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
    CHECK(c.n == 1 && c.v == 1 && lifted_calls == 0 && !marks[OUT >> 12]);
    for (int k = 0; k < 6; k++) CHECK(*(uint32_t *)(window + OUT + 4 * k) == 0xdeadbeefu);
    printf("PASS: off: the hook answers 0 and writes nothing\n");
}

static void test_on(void) {
    model(4);
    CHECK(want_of());
    Ctx c = ctx0(), c0 = c;
    CHECK(hos_bounds_80ba37a0(&c, lifted) == 1);
    CHECK(!memcmp(window + OUT, want, 24) && marks[OUT >> 12] && lifted_calls == 0);
    same_regs(&c, &c0);
    CHECK(c.n == 0 && c.z == 1 && c.c == 1 && c.v == 0);
    CHECK(want[0] != 0x7f7fffffu && want[3] != 0xff7fffffu);   /* (a box was found) */
    model(0);
    c = ctx0(), c0 = c;
    CHECK(hos_bounds_80ba37a0(&c, lifted) == 1);
    CHECK(c.n == 1 && c.z == 0 && c.c == 0 && c.v == 1);   /* (no mesh: NZCV as at entry) */
    const uint32_t empty[6] = {0x7f7fffffu, 0x7f7fffffu, 0x7f7fffffu, 0xff7fffffu, 0xff7fffffu, 0xff7fffffu};
    CHECK(!memcmp(window + OUT, empty, 24));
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
        CHECK(c.n == 1 && c.v == 1 && !marks[OUT >> 12]);
        if (k != 4) for (int w = 0; w < 6; w++) CHECK(*(uint32_t *)(window + OUT + 4 * w) == 0xdeadbeefu);
    }
    printf("PASS: on: the kernel's six words at x1, marked, NZCV as the routine leaves it; declines write nothing\n");
}

static void test_check(void) {
    model(4);
    Ctx c = ctx0();
    lifted_bad = 0;
    CHECK(hos_bounds_80ba37a0(&c, lifted) == 1 && lifted_calls == 1);
    CHECK(!memcmp(window + OUT, want, 24));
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

int main(int argc, char **argv) {
    window = (uint8_t *)calloc(1, WINDOW);
    const char *mode = argc > 1 ? argv[1] : "off";
    if (!strcmp(mode, "off")) test_off();
    else if (!strcmp(mode, "on")) {
        test_on();
        test_log();
        CHECK(strstr(last_line, "native 2") && strstr(last_line, "FPCR/FPSR 2") && strstr(last_line, "virtual 1") &&
              strstr(last_line, "float 1") && strstr(last_line, "alias 1"));
    } else {
        test_check();
        test_log();
        CHECK(strstr(last_line, "compared 3, MISMATCHES 1"));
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
        for f in ("oot_bounds.c", "bounds_kernels.h", "bounds_kernels.c"):
            (tmp / f).write_text((ROOT / "host" / f).read_text(encoding="utf-8"), encoding="utf-8")
        native = ["-march=native"] if subprocess.run([cc, "-march=native", "-x", "c", "-c", "-o", os.devnull, "-"], input="int x;\n",
                                                     capture_output=True, text=True).returncode == 0 else []
        exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
        # (oot_bounds.c is built inside the fixture: -include longshot_env.h as the build's host files get env_on)
        subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-ffp-contract=off",
                        "-include", str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h"), "-I", str(tmp)] + native +
                       [str(tmp / "fixture.c"), str(tmp / "bounds_kernels.c"), "-o", str(exe)], check=True)
        env = {k: v for k, v in os.environ.items() if k != "HOS_NATIVE_BOUNDS"}
        for mode, value in (("off", None), ("off", "0"), ("on", "1"), ("check", "check")):
            run_env = dict(env) if value is None else dict(env, HOS_NATIVE_BOUNDS=value)
            r = subprocess.run([str(exe), mode], env=run_env, capture_output=True, text=True)
            print("\n".join(line for line in r.stdout.splitlines() if line.startswith("PASS")))
            if r.returncode:
                raise SystemExit("FAIL (HOS_NATIVE_BOUNDS=%s):\n%s%s" % (value, r.stdout, r.stderr))


if __name__ == "__main__":
    main()
