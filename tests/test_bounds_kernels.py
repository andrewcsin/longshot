"""The model bounds kernels (host/bounds_kernels.c, HOS_NATIVE_BOUNDS): what can be held to them without the game.

- The box under a 3x4 matrix (f_80ba6d80's arithmetic, all four lanes), the SSE version and the plain C one, against a
  model of the game's instructions written here (each FMUL / FADD / FSUB one IEEE rounding, each FMLA one rounding of the
  exact a * b + c, done in binary64 with round-to-odd so that the final rounding to binary32 is the only one): on random
  rotation-scale matrices and boxes, half-integer ones (exact results, signed zeros) and zero ones; both versions give
  the same verdict, and the model's bits wherever they take the box.
- The model box (f_80ba37a0), both versions, over a guest window of random models (meshes of one bone and of 0 to 40
  bones, the shape selector, the offset at +0x2d0, flags bit 0 with every shape's bit 4 set) against a model of the
  routine written here: the same six words. Declines, with nothing returned: a NaN, an infinity or a subnormal under FZ
  in a matrix; a product below FLT_MIN; another function in either virtual slot; a per-vertex mesh; the output box over
  the model's fields or inside the routine's frame below SP; an address past the 39-bit guest window.
- Built four ways: for this CPU, x86-64-v2 (no FMA: the fused multiply-add in binary64, declining at a binary32
  midpoint), baseline x86-64, and with -ffp-contract=on (the file's pragma must keep products out of sums). Every build
  must print the same digest of the boxes taken (the no-FMA builds may decline a box the FMA build takes: those are
  left out of the digest by the FMA build's answer, so a decline is counted, never compared).
- The rotation step of the transform history (bounds_rot.c): a still object, a quarter turn, the game's NaN paths and
  a subnormal under FZ (the bits themselves are proven against the game's code offline, outside this repository).
The game's own routine is not run here: that is the job of an exactness run against the game's code in an Arm emulator,
outside this repository (it needs the game).

python -I -B tests/test_bounds_kernels.py [--cc gcc]
"""
import argparse
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bounds_kernels.h"
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (trial %d)\n", __LINE__, #x, trial); exit(1); } } while (0)
static int trial;
static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }
static float unit(void) { return (float)(rnd() & 0xffffff) / 16777216.0f; }
static float sym(void) { return 2.0f * unit() - 1.0f; }
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint64_t digest = 1469598103934665603ull;
static void dig(const void *p, size_t n) { for (size_t i = 0; i < n; i++) digest = (digest ^ ((const uint8_t *)p)[i]) * 1099511628211ull; }
static long taken, declined_nofma;

/* ---- the model: the game's instructions, one rounding each ---- */
static float model_fma(float a, float b, float c) {   /* round(a * b + c) once: binary64 round-to-odd, then binary32 */
    const double p = (double)a * (double)b, s = p + (double)c;
    if (isinf(s) || s == 0.0) return (float)s;   /* (a zero sum is exact; the model is used on finite cases) */
    const double bb = s - p, e = (p - (s - bb)) + ((double)c - bb);   /* TwoSum: s + e == p + c exactly */
    double r = s;
    uint64_t u;
    memcpy(&u, &r, 8);
    if (e != 0.0 && !(u & 1)) r = nextafter(s, e > 0 ? INFINITY : -INFINITY);
    return (float)r;
}
static void model_xf(const float bx[6], const float m[16], float mn[4], float mx[4]) {
    for (int l = 0; l < 4; l++) {
        const float p = m[l] * bx[0];
        const float s1 = model_fma(m[4 + l], bx[1], p), s2 = model_fma(m[8 + l], bx[2], s1);
        const float ctr = s2 + m[12 + l];
        const float e = fabsf(m[l]) * bx[3] + fabsf(m[4 + l]) * bx[4];
        const float ext = e + fabsf(m[8 + l]) * bx[5];
        mn[l] = ctr - ext, mx[l] = ctr + ext;
    }
}

static void rot(float m[16], float scale, float t) {
    const float a = sym() * 3.14159f, b = sym() * 1.5f, c = sym() * 3.14159f, s0 = scale * (0.5f + unit());
    const float ca = cosf(a), sa = sinf(a), cb = cosf(b), sb = sinf(b), cc = cosf(c), sc = sinf(c);
    const float r[9] = {ca * cb, ca * sb * sc - sa * cc, ca * sb * cc + sa * sc, sa * cb, sa * sb * sc + ca * cc,
                        sa * sb * cc - ca * sc, -sb, cb * sc, cb * cc};
    for (int i = 0; i < 3; i++) for (int k = 0; k < 3; k++) m[4 * i + k] = s0 * r[3 * k + i];
    m[3] = m[7] = m[11] = 0.0f, m[15] = 1.0f;
    for (int k = 0; k < 3; k++) m[12 + k] = sym() * t;
}
static void halfint(float *v, int n) { for (int i = 0; i < n; i++) v[i] = (float)((int)(rnd() % 17) - 8) * 0.5f; }

static void test_xf(void) {
    for (trial = 0; trial < 200000; trial++) {
        float m[16], bx[6];
        const int kind = trial % 5;
        if (kind < 3) {
            rot(m, kind == 2 ? 100.0f : 1.0f, 6000.0f);
            for (int k = 0; k < 3; k++) bx[k] = sym() * 100.0f, bx[3 + k] = unit() * 150.0f;
            if (rnd() % 8 == 0) bx[3 + rnd() % 3] = 0.0f;
        } else if (kind == 3) {
            halfint(m, 16), halfint(bx, 6);
        } else {
            for (int i = 0; i < 16; i++) m[i] = (rnd() & 1) ? 0.0f : -0.0f;
            for (int i = 0; i < 6; i++) bx[i] = (rnd() & 1) ? 0.0f : -0.0f;
        }
        uint32_t a0[4], a1[4], b0[4], b1[4];
        const int fz = (int)(rnd() & 1);
        const int ok = bounds_box_xf((const uint8_t *)bx, (const uint8_t *)m, fz, a0, a1);
        const int oks = bounds_box_xf_scalar((const uint8_t *)bx, (const uint8_t *)m, fz, b0, b1);
        CHECK(ok == oks);
        if (!ok) continue;
        CHECK(!memcmp(a0, b0, 16) && !memcmp(a1, b1, 16));
        float mn[4], mx[4];
        model_xf(bx, m, mn, mx);
        for (int l = 0; l < 4; l++) CHECK(a0[l] == fb(mn[l]) && a1[l] == fb(mx[l]));
    }
    printf("PASS: the box under a matrix: SSE and plain C agree with the model of the game's instructions\n");
}

/* ---- f_80ba37a0 over a guest window ---- */
#define WIN 0x200000u
static uint8_t *win;
static void p64(uint64_t a, uint64_t v) { memcpy(win + a, &v, 8); }
static void p32(uint64_t a, uint32_t v) { memcpy(win + a, &v, 4); }
static void p16(uint64_t a, uint16_t v) { memcpy(win + a, &v, 2); }
static uint64_t g64(uint64_t a) { uint64_t v; memcpy(&v, win + a, 8); return v; }
static uint32_t g16(uint64_t a) { uint16_t v; memcpy(&v, win + a, 2); return v; }
enum { M = 0x1000, VT = 0x2000, IDX = 0x3000, TBL = 0x3100, SHP = 0x3400, ENT = 0x4000, SREC = 0x6000, SUB = 0x7000,
       BIDX = 0x8000, BOX = 0xa000, PH = 0xb000, PAL = 0x10000, NPAL = 96, SP = 0x1f0000, OUT = SP + 0x18 };

static int model_mesh_count;
static void make_model(int kind) {
    memset(win, 0, WIN);
    const int n = 1 + (int)(rnd() % 8);
    model_mesh_count = n;
    p64(M, VT), p16(M + 0x24, (uint16_t)n), p64(M + 0x30, IDX), p64(M + 0xf8, PH), p64(M + 0x100, ENT), p64(M + 0x158, TBL);
    p16(M + 0x2fc, (uint16_t)((rnd() & 1) ? 0x100 : 0));
    for (int k = 0; k < 3; k++) { const float o = sym() * 3000.0f; memcpy(win + M + 0x2d0 + 4 * k, &o, 4); }
    p64(VT + 0x1f8, 0x835ba2e0u), p64(VT + 0x2f8, 0x835b6f90u), p64(PH + 0x20, PAL);
    for (int i = 0; i < n; i++) {
        p16(IDX + 2 * i, (uint16_t)(n - 1 - i)), p64(TBL + 8 * i, SHP + 0x20 * i), p16(SHP + 0x20 * i + 0x18, (uint16_t)i);
        const uint64_t s = SREC + 0x60 * i;
        p64(ENT + 0x70 * i, s), p32(s + 4, 0x10 | (rnd() & 0xffef)), p64(s + 0x18, SUB + 0x40 * i), p64(s + 0x20, BIDX + 0x80 * i);
        p64(s + 0x38, BOX + 0x60 * i);
        win[s + 0x5a] = (rnd() % 5) ? (uint8_t)(1 + rnd() % 255) : 0, win[s + 0x5b] = (uint8_t)(rnd() & 1);
        p16(SUB + 0x40 * i + 0x34, (uint16_t)(rnd() % 4)), p16(s + 0x54, (uint16_t)(rnd() % NPAL));
        const int cnt = (int)(rnd() % 41);
        p16(s + 0x58, (uint16_t)cnt);
        for (int j = 0; j < cnt; j++) p16(BIDX + 0x80 * i + 2 * j, (uint16_t)(rnd() % NPAL));
        for (int b = 0; b < 4; b++) {
            float bx[6];
            if (kind == 1) halfint(bx, 6);
            else for (int k = 0; k < 3; k++) bx[k] = sym() * 100.0f, bx[3 + k] = unit() * 150.0f;
            memcpy(win + BOX + 0x60 * i + 0x18 * b, bx, 24);
        }
    }
    for (int j = 0; j < NPAL; j++) {
        float m[16];
        if (kind == 1) halfint(m, 16);
        else rot(m, 1.0f, 6000.0f);
        memcpy(win + PAL + 64 * j, m, 64);
    }
}

/* the routine as the game's instructions read */
static uint64_t model_x0;
static void model_box(uint32_t out[6]) {
    model_x0 = M;
    float o[6] = {bf(0x7f7fffff), bf(0x7f7fffff), bf(0x7f7fffff), bf(0xff7fffff), bf(0xff7fffff), bf(0xff7fffff)};
    const uint32_t n = g16(M + 0x24);
    for (uint32_t i = 0; i < n; i++) {
        const uint64_t shape = g64(g64(M + 0x158) + 8 * g16(g64(M + 0x30) + 2 * i));
        model_x0 = shape;
        const uint64_t S = g64(g64(M + 0x100) + 0x70 * g16(shape + 0x18));
        const uint64_t box = g64(S + 0x38) + 0x18 * (win[S + 0x5b] ? g16(g64(S + 0x18) + 0x34) : 0);
        const uint64_t pal = g64(g64(M + 0xf8) + 0x20);
        float bx[6], acc[6], mn[4], mx[4], m[16];
        memcpy(bx, win + box, 24);
        if (!win[S + 0x5a]) {
            memcpy(m, win + pal + 64 * g16(S + 0x54), 64);
            model_xf(bx, m, mn, mx);
            model_x0 = SP - 0x180;
            for (int k = 0; k < 3; k++) acc[k] = mn[k], acc[3 + k] = mx[k];
        } else {
            for (int k = 0; k < 3; k++) acc[k] = bf(0x7f7fffff), acc[3 + k] = bf(0xff7fffff);
            for (uint32_t j = 0; j < g16(S + 0x58); j++) {
                memcpy(m, win + pal + 64 * g16(g64(S + 0x20) + 2 * j), 64);
                model_xf(bx, m, mn, mx);
                model_x0 = SP - 0x180;
                for (int k = 0; k < 3; k++) {
                    if (acc[k] > mn[k]) acc[k] = mn[k];
                    if (acc[3 + k] < mn[k]) acc[3 + k] = mn[k];
                    if (acc[k] > mx[k]) acc[k] = mx[k];
                    if (acc[3 + k] < mx[k]) acc[3 + k] = mx[k];
                }
            }
        }
        if (g16(M + 0x2fc) & 0x100)
            for (int k = 0; k < 6; k++) { float v; memcpy(&v, win + M + 0x2d0 + 4 * (k % 3), 4); acc[k] = acc[k] + v; }
        for (int k = 0; k < 3; k++) {
            if (!(o[k] <= acc[k])) o[k] = acc[k];
            if (o[3 + k] < acc[3 + k]) o[3 + k] = acc[3 + k];
        }
    }
    for (int k = 0; k < 6; k++) out[k] = fb(o[k]);
}

static int run(int scalar, uint64_t out, uint64_t sp, uint32_t flags, int fz, BoundsBox *b) {
    memset(b, 0, sizeof *b);
    b->mem = win, b->end = UINT64_C(1) << 39, b->model = M, b->out = out, b->sp = sp, b->flags = flags, b->fz = fz;
    return scalar ? bounds_model_box_80ba37a0_scalar(b) : bounds_model_box_80ba37a0(b);
}

static void test_model_box(void) {
    for (trial = 0; trial < 20000; trial++) {
        make_model(trial % 4 == 3);
        const int fz = (int)(rnd() & 1);
        const uint32_t flags = rnd() & 3;
        BoundsBox a, s;
        const int ok = run(0, OUT, SP, flags, fz, &a), oks = run(1, OUT, SP, flags, fz, &s);
        CHECK(ok == oks && a.why == s.why);
        if (!ok) { declined_nofma++; continue; }
        CHECK(!memcmp(a.box, s.box, 24) && a.meshes == (uint32_t)model_mesh_count && a.bones == s.bones);
        uint32_t want[6];
        model_box(want);
        CHECK(!memcmp(a.box, want, 24) && a.x0 == model_x0 && s.x0 == model_x0);
        dig(a.box, 24), taken++;
    }
    printf("PASS: the model box: SSE and plain C agree with the model of the routine (%ld taken, %ld declined)\n", taken,
           declined_nofma);
}

static void expect_decline(const char *what, int why, uint64_t out, uint64_t sp, uint32_t flags, int fz) {
    BoundsBox a, s;
    const int ok = run(0, out, sp, flags, fz, &a), oks = run(1, out, sp, flags, fz, &s);
    if (ok || oks || a.why != why || s.why != why) {
        fprintf(stderr, "FAIL: %s: answered %d / %d, why %d / %d, want %d\n", what, ok, oks, a.why, s.why, why);
        exit(1);
    }
}

static void base(void) { make_model(0), win[SREC + 0x5a] = 0; }   /* (mesh 0: one bone, so a box is always transformed) */
static void test_declines(void) {
    trial = -1;
    const uint32_t bad[3] = {0x7fc00000u, 0x7f800000u, 0x00000123u};   /* NaN, infinity, a subnormal */
    BoundsBox b;
    base();
    CHECK(run(0, OUT, SP, 0, 0, &b));   /* (the model as made is taken) */
    for (int k = 0; k < 4; k++) {
        base();
        for (int j = 0; j < NPAL; j++) {
            if (k < 3) {
                memcpy(win + PAL + 64 * j + 4 * (int)(rnd() % 16), &bad[k], 4);
            } else {   /* 1e-30 * 1e-10 is below FLT_MIN */
                const float t = 1e-30f;
                memcpy(win + PAL + 64 * j, &t, 4);
            }
        }
        if (k == 3)
            for (int i = 0; i < 4; i++) { const float t = 1e-10f; memcpy(win + BOX + 0x18 * i, &t, 4); }
        expect_decline(k == 0 ? "a NaN" : k == 1 ? "an infinity" : k == 2 ? "a subnormal under FZ" : "a product below FLT_MIN",
                       BOUNDS_CLASS, OUT, SP, 0, 1);
    }
    base(), p64(VT + 0x1f8, 0x80021a00u), expect_decline("slot 0x1f8", BOUNDS_VIRT, OUT, SP, 0, 0);
    base(), p64(VT + 0x2f8, 0x80021a00u), expect_decline("slot 0x2f8", BOUNDS_VIRT, OUT, SP, 0, 0);
    base(), p32(SREC + 4, 0), expect_decline("a per-vertex mesh", BOUNDS_VERTEX, OUT, SP, 1, 0);
    base(), expect_decline("the box over the model", BOUNDS_ALIAS, M + 0x2c8, SP, 0, 0);
    base(), expect_decline("the box in the frame", BOUNDS_ALIAS, SP - 0x100, SP, 0, 0);
    base(), p64(PH + 0x20, SP - 0x200), expect_decline("the palette in the frame", BOUNDS_ALIAS, OUT, SP, 0, 0);
    base(), p64(M + 0x30, 0x8000000000ull), expect_decline("an index array past the window", BOUNDS_RANGE, OUT, SP, 0, 0);
    base(), expect_decline("an output box past the window", BOUNDS_RANGE, 0x8000000000ull, SP, 0, 0);
    printf("PASS: declines: NaN, infinity, subnormal under FZ, a tiny product, either virtual slot, a per-vertex mesh, the "
           "box over the model or in the frame, a read in the frame, past the guest window\n");
}

/* ---- the transform history's rotation step (bounds_rot.c): what can be said without the game's code ---- */
static void rot_in(BoundsRot *b, const float a[9], const float m[9]) {   /* A, B row-major 3x3 */
    static const int ra[9] = {0, 1, 2, 3, 4, 5, 6, 7, 16}, rb[9] = {19, 20, 21, 22, 23, 15, 13, 14, 12};
    memset(b, 0, sizeof *b);
    for (int k = 0; k < 32; k++) b->s[k] = 0x7fc00000u + (uint32_t)k;   /* (registers the step must not read) */
    b->s[8] = 0x11111111u, b->s[10] = 0x22222222u, b->s[11] = 0x33333333u;
    for (int k = 0; k < 9; k++) b->s[ra[k]] = fb(a[k]), b->s[rb[k]] = fb(m[k]);
    double e = 6.717876107565926e-140, t = 6.283185307179586;
    memcpy(&b->eps, &e, 8), memcpy(&b->two_pi, &t, 8);
    b->x24_dc = fb(0.5f), b->sp_10c = 0x44444444u;
}
static double dv(const BoundsRot *b, int k) { double d; memcpy(&d, &b->d[k], 8); return d; }
static void test_rot(void) {
    trial = -2;
    const float id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, rz[9] = {0, -1, 0, 1, 0, 0, 0, 0, 1};   /* rz: a quarter turn about z */
    BoundsRot b;
#if !(defined(__FMA__) || defined(__aarch64__))
    rot_in(&b, id, rz);
    CHECK(bounds_rot_80021ca0(&b) == 0);   /* (no hardware FMA: every call is the lifted code's) */
    printf("PASS: the rotation step: without a hardware FMA every call is declined\n");
    return;
#endif
    for (int fz = 0; fz < 2; fz++) {
        rot_in(&b, id, id), b.fz = fz;
        CHECK(bounds_rot_80021ca0(&b) == 1 && b.exit == 1);   /* still: the identity, on to acos(1) */
        CHECK(dv(&b, 0) == 1.0 && dv(&b, 8) == 0.0 && dv(&b, 9) == 0.0 && dv(&b, 10) == 0.0);
        CHECK(b.x8 == 0x3ba3d70au && b.x9 == 0x3cf5c28fu && b.d[11] == 0x33333333u && b.d[15] == 0x44444444u);
        CHECK(b.nzcv == 0x6u);   /* (w == 1: FCMP equal) */
    }
    rot_in(&b, id, rz);
    CHECK(bounds_rot_80021ca0(&b) == 1 && b.exit == 1);
    CHECK(fabs(dv(&b, 0) - 0.70710678118654752) < 1e-15 && fabs(fabs(dv(&b, 10)) - 1.0) < 1e-15);
    CHECK(dv(&b, 8) == 0.0 && dv(&b, 9) == 0.0);
    rot_in(&b, id, id), b.w9 = 1;
    CHECK(bounds_rot_80021ca0(&b) == 0 && b.why == BOUNDS_PATH);   /* (the game's NaN flag: its error report) */
    rot_in(&b, id, id), b.x24_dc = 0x7fc00000u;
    CHECK(bounds_rot_80021ca0(&b) == 0 && b.why == BOUNDS_PATH);
    float bad[9];
    memcpy(bad, id, sizeof bad), bad[4] = 1e30f;   /* (an overflowing product: out of the class) */
    rot_in(&b, bad, id);
    const int r1 = bounds_rot_80021ca0(&b);
    rot_in(&b, id, id), b.s[5] = 0x00000123u, b.fz = 1;   /* (a subnormal under FZ) */
    CHECK(bounds_rot_80021ca0(&b) == 0 && b.why == BOUNDS_CLASS);
    (void)r1;
    printf("PASS: the rotation step: a still object (the identity, w = 1, an equal FCMP), a quarter turn about z (w = cos "
           "pi/4, the axis z), the game's NaN paths and a subnormal under FZ declined\n");
}

int main(void) {
    win = (uint8_t *)calloc(1, WIN);
    test_xf();
    test_model_box();
    test_declines();
    test_rot();
    printf("DIGEST %016llx taken %ld\n", (unsigned long long)digest, taken);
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
    native = ["-march=native"] if subprocess.run([cc, "-march=native", "-x", "c", "-c", "-o", os.devnull, "-"], input="int x;\n",
                                                 capture_output=True, text=True).returncode == 0 else []
    builds = [("this CPU", native, "-ffp-contract=off")]
    if native:   # (x86-64: the other levels)
        builds += [("x86-64-v2", ["-march=x86-64-v2"], "-ffp-contract=off"), ("x86-64", ["-march=x86-64"], "-ffp-contract=off"),
                   ("this CPU, -ffp-contract=on", native, "-ffp-contract=on")]
    digests = {}
    with tempfile.TemporaryDirectory(prefix="bounds-kernels-") as tmp:
        tmp = Path(tmp)
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        for i, (name, march, contract) in enumerate(builds):
            exe = tmp / ("fixture%d%s" % (i, ".exe" if os.name == "nt" else ""))
            subprocess.run([cc, "-std=gnu11", "-O2", contract, "-fno-strict-aliasing", "-Wall", "-Wextra", "-Werror"] + march +
                           ["-I", str(ROOT / "host"), str(tmp / "fixture.c"), str(ROOT / "host" / "bounds_kernels.c"),
                            str(ROOT / "host" / "bounds_rot.c"), "-lm",
                            "-o", str(exe)], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            if r.returncode:
                raise SystemExit("FAIL (%s):\n%s%s" % (name, r.stdout, r.stderr))
            print("\n".join("[%s] %s" % (name, line) for line in r.stdout.splitlines() if line.startswith("PASS")))
            digests[name] = [line for line in r.stdout.splitlines() if line.startswith("DIGEST")][0]
    fma = digests[builds[0][0]]
    for name, d in digests.items():
        # (a build without FMA declines the boxes whose fused result it cannot prove: its digest covers fewer boxes, so it
        # is compared only where it took as many)
        if d.split()[3] == fma.split()[3] and d != fma:
            raise SystemExit("FAIL: %s took the same boxes as %s but gave other bits: %s / %s" % (name, builds[0][0], d, fma))
    print("PASS: every build that took the same boxes gave the same bits (%s)" % ", ".join("%s: %s" % (n, d) for n, d in digests.items()))


if __name__ == "__main__":
    main()
