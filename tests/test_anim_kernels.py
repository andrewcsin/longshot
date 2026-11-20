"""The animation kernels give the game's arithmetic bit for bit, and decline what they do not take (host/anim_kernels.c).

anim_blend_euler (the game's f_814f6c60, the additive blend of one bone with its rotation as three angles) against a model
of the game's instructions written here register by register from their order (each FMUL, FADD one rounding; FMADD,
FNMSUB one fused rounding; FNMUL a rounded product negated; the vector adds lane by lane, lane 3 included):
- random blends (angles anywhere in a turn, at the quarter turns, large and tiny; scales, translations, weights from 0 to
  1 and negative; records fresh or holding earlier sums), every record byte equal, the result untouched;
- the edges of what it takes: an infinity, a NaN or a subnormal anywhere it reads, a product that underflows to zero, an
  angle whose turn count overflows 64 bits, a result at FLT_MIN: declined, nothing written; an exact zero sum is taken;
- built twice: as the build builds it, and with -ffp-contract=fast. The file keeps the compiler from fusing a product
  into a sum (its pragmas, and an empty asm each product passes through, which -ffp-contract=fast cannot see past: a fused
  multiply-add rounds once where the game rounds twice), and fuses where the game does;
- built without FMA: every call declined.
The sine table here is made by the test (any table will do for the arithmetic). The game itself is not run here: that is
the job of an exactness run against the game's code, outside this repository (it needs the game).

python -I -B tests/test_anim_kernels.py [--cc gcc]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "anim_kernels.h"
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }
static float unit(void) { return (float)(rnd() & 0xffffff) / 16777216.0f; }
static float flt(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static float ld(const uint8_t *p, int o) { float f; memcpy(&f, p + o, 4); return f; }
static void st(uint8_t *p, int o, float f) { memcpy(p + o, &f, 4); }
static uint8_t table[4096];

/* the game's f_814f6c60, its additive path, register by register (main+0x14d6c74..0x14d6e88) */
static void model(const uint8_t *b, uint8_t *r, const uint8_t *t, float s21) {
    const float K = flt(0x4e22f983u);
    float s1 = ld(b, 0x20), s2 = ld(b, 0x24);
    s1 = s1 * K, s2 = s2 * K;
    int64_t x8 = (int64_t)s1;
    const uint8_t *x9 = t + 16 * (uint8_t)((uint64_t)x8 >> 24);
    s1 = (float)(uint32_t)((uint64_t)x8 & 0xffffff) / 16777216.0f;
    float s4 = ld(x9, 0), s3 = ld(x9, 4), s6 = ld(x9, 8), s5 = ld(x9, 12);
    int64_t x9i = (int64_t)s2;
    const uint8_t *x9b = t + 16 * (uint8_t)((uint64_t)x9i >> 24);
    s2 = (float)(uint32_t)((uint64_t)x9i & 0xffffff) / 16777216.0f;
    s3 = fmaf(s5, s1, s3);
    s1 = fmaf(s6, s1, s4);
    float s7 = ld(x9b, 0);
    s5 = ld(x9b, 4);
    float s17 = ld(x9b, 8), s16 = ld(x9b, 12);
    s5 = fmaf(s16, s2, s5);
    s16 = ld(b, 0x28);
    s2 = fmaf(s17, s2, s7);
    s6 = s3 * s5;
    float s0 = s16 * K;
    x9i = (int64_t)s0;
    const uint8_t *x8b = t + 16 * (uint8_t)((uint64_t)x9i >> 24);
    s0 = (float)(uint32_t)((uint64_t)x9i & 0xffffff) / 16777216.0f;
    float s18 = ld(x8b, 0);
    s16 = ld(x8b, 4);
    float s20 = ld(x8b, 8), s19 = ld(x8b, 12);
    s16 = fmaf(s19, s0, s16);
    s0 = fmaf(s20, s0, s18);
    s7 = s2 * s0;
    s4 = s1 * s0;
    s1 = s1 * s16;
    s2 = s2 * s16;
    s18 = s3 * s16;
    s17 = fmaf(s6, s0, -s1);    /* fnmsub */
    s18 = fmaf(s4, s5, s18);
    s4 = fmaf(s6, s16, s4);
    s0 = -(s0 * s3);            /* fnmul */
    s0 = fmaf(s1, s5, s0);
    const float v20[4] = {s7, s17, s18, 0.0f}, v19[4] = {s2, s4, s0, 0.0f};
    const float sc[4] = {ld(b, 4), ld(b, 8), ld(b, 0xc), 0.0f}, tr[4] = {ld(b, 0x10), ld(b, 0x14), ld(b, 0x18), 0.0f};
    for (int k = 0; k < 4; k++) {
        const float a = v20[k] * s21, c = v19[k] * s21;
        st(r, 0x20 + 4 * k, ld(r, 0x20 + 4 * k) + a), st(r, 0x30 + 4 * k, ld(r, 0x30 + 4 * k) + c);
    }
    for (int k = 0; k < 4; k++) {
        const float a = sc[k] * s21, c = tr[k] * s21;
        st(r, 4 * k, ld(r, 4 * k) + a), st(r, 0x10 + 4 * k, ld(r, 0x10 + 4 * k) + c);
    }
    uint32_t w9, w8;
    memcpy(&w9, r + 0x40, 4), memcpy(&w8, b, 4);
    w8 = w9 | ~w8;
    memcpy(r + 0x40, &w8, 4);
    st(r, 0x44, s21 + ld(r, 0x44));
}

static float angle(void) {
    const uint32_t k = rnd() % 10;
    if (k == 0) return 0.0f;
    if (k == 1) return (float)((int)(rnd() % 9) - 4) * 1.57079632679f;
    if (k == 2) return (unit() - 0.5f) * 2000.0f;
    if (k == 3) return (unit() - 0.5f) * 1e-3f;
    return (unit() - 0.5f) * 6.2831853f;
}
static void make(uint8_t *b, uint8_t *r) {
    for (int i = 0; i < 48; i++) b[i] = (uint8_t)rnd();
    for (int i = 0; i < 80; i++) r[i] = (uint8_t)rnd();
    for (int k = 0; k < 3; k++) {
        st(b, 4 + 4 * k, rnd() % 3 ? 1.0f : 0.2f + 3.0f * unit());
        st(b, 0x10 + 4 * k, rnd() % 5 ? (unit() - 0.5f) * 400.0f : 0.0f);
        st(b, 0x20 + 4 * k, angle());
    }
    const int fresh = rnd() % 3 == 0;
    for (int k = 0; k < 16; k++) st(r, 4 * k, fresh ? 0.0f : (unit() - 0.5f) * 6.0f);
    st(r, 0x44, fresh ? 0.0f : unit());
}

static int run(uint8_t *b, uint8_t *r, float w, int expect) {
    uint8_t want[80], got[80], b0[48];
    memcpy(want, r, 80), memcpy(got, r, 80), memcpy(b0, b, 48);
    const int took = anim_blend_euler(b, got, table, w);
    CHECK(!memcmp(b, b0, 48));
    if (!took) { CHECK(!memcmp(got, r, 80)); return 0; }
    model(b, want, table, w);
    if (memcmp(got, want, 80)) {
        int k = 0;
        while (got[k] == want[k]) k++;
        fprintf(stderr, "FAIL: byte %#x differs (kernel %02x, model %02x)\n", k, got[k], want[k]);
        exit(1);
    }
    (void)expect;
    return 1;
}

int main(int argc, char **argv) {
    const int fma = argc > 1 && !strcmp(argv[1], "fma");
    for (int i = 0; i < 256; i++) {   /* (a sine table of the game's shape: cos, sin, and the steps to the next entry) */
        const double a = 6.283185307179586 * i / 256, a1 = 6.283185307179586 * (i + 1) / 256;
        st(table, 16 * i, (float)cos(a)), st(table, 16 * i + 4, (float)sin(a));
        st(table, 16 * i + 8, (float)(cos(a1) - cos(a))), st(table, 16 * i + 12, (float)(sin(a1) - sin(a)));
    }
    st(table, 64 * 16 + 0, 0.0f), st(table, 128 * 16 + 4, 0.0f), st(table, 192 * 16 + 0, 0.0f);   /* (exact zeros) */
    uint8_t b[48], r[80];
    if (!fma) {
        for (int i = 0; i < 1000; i++) { make(b, r); CHECK(run(b, r, 1.0f, 0) == 0); }
        puts("PASS: built without FMA, every call is declined and nothing written");
        return 0;
    }
    long taken = 0;
    for (int i = 0; i < 200000; i++) {
        make(b, r);
        const uint32_t k = rnd() % 6;
        const float w = k < 2 ? 1.0f : k < 4 ? unit() : k == 4 ? -unit() : 0.0f;
        taken += run(b, r, w, 1);
    }
    CHECK(taken > 190000);
    printf("PASS: 200000 random blends, %ld taken, every record byte the model's\n", taken);
    /* the edges: each declined, nothing written */
    const uint32_t bad[] = {0x7f800000u, 0xff800000u, 0x7fc00000u, 0x7f800001u, 0x00000001u, 0x007fffffu, 0x80400000u,
                            0x00800000u, 0x80ffffffu};
    for (unsigned j = 0; j < sizeof bad / sizeof bad[0]; j++) {
        for (int slot = 0; slot < 3; slot++) {
            make(b, r);
            if (slot == 0) memcpy(b + 0x20 + 4 * (rnd() % 3), &bad[j], 4);   /* (an angle) */
            if (slot == 1) memcpy(b + 4 + 4 * (rnd() % 6), &bad[j], 4);      /* (a scale or translation) */
            if (slot == 2) memcpy(r + (rnd() % 2 ? 4 * (rnd() % 16) : 0x44), &bad[j], 4);   /* (a record's float) */
            CHECK(run(b, r, 1.0f, 0) == 0);
        }
        make(b, r);
        CHECK(run(b, r, flt(bad[j]), 0) == 0);   /* (the weight) */
    }
    make(b, r), st(b, 8, 1e-20f);
    CHECK(run(b, r, 1e-30f, 0) == 0);   /* (a product that underflows to zero: Arm raises UFC) */
    make(b, r), st(b, 0x24, 2e10f);
    CHECK(run(b, r, 1.0f, 0) == 0);     /* (a turn count at or past 2^63: FCVTZS would saturate) */
    make(b, r), st(b, 0x24, 1e10f);
    CHECK(run(b, r, 1.0f, 1) == 1);     /* (just below: taken) */
    puts("PASS: an infinity, a NaN or a subnormal anywhere read, an underflow to zero, a turn count past 2^63: declined");
    make(b, r), st(b, 0x10, 3.0f), st(r, 0x10, -3.0f);
    CHECK(run(b, r, 1.0f, 1) == 1 && ld(r, 0x10) == -3.0f);
    puts("PASS: an exact zero sum is taken");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    cc = shutil.which(a.cc) or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        print("SKIP: no C compiler")
        return
    probe = subprocess.run([cc, "-mfma", "-x", "c", "-c", "-o", os.devnull, "-"], input="int x;\n", capture_output=True,
                           text=True)
    if probe.returncode:
        print("SKIP: the compiler has no -mfma (an x86 build is what this checks)")
        return
    with tempfile.TemporaryDirectory(prefix="anim-kernels-") as tmp:
        tmp = Path(tmp)
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        src = ROOT / "host" / "anim_kernels.c"
        builds = (("as built", ["-mfma"], "fma"), ("-ffp-contract=fast", ["-mfma", "-ffp-contract=fast"], "fma"),
                  ("without FMA", ["-mno-fma"], "nofma"))
        base = [cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host")]
        for label, flags, arg in builds:
            exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
            # (the model always as written: -ffp-contract=fast disregards a file's pragmas, so it is the kernel's alone)
            subprocess.run(base + [f for f in flags if "contract" not in f] + ["-ffp-contract=off", "-c", str(tmp / "fixture.c"),
                           "-o", str(tmp / "fixture.o")], check=True)
            subprocess.run(base + flags + ["-c", str(src), "-o", str(tmp / "kernels.o")], check=True)
            subprocess.run([cc, str(tmp / "fixture.o"), str(tmp / "kernels.o"), "-lm", "-o", str(exe)], check=True)
            r = subprocess.run([str(exe), arg], capture_output=True, text=True)
            print("\n".join("%s (%s)" % (line, label) for line in r.stdout.splitlines() if line.startswith("PASS")))
            if r.returncode:
                sys.exit("FAIL (%s):\n%s%s" % (label, r.stdout, r.stderr))


if __name__ == "__main__":
    main()
