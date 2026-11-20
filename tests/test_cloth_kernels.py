"""The cloth kernels (host/cloth_*.cpp, HOS_NATIVE_CLOTH): what can be held to them without the game.

- FRSQRTE: the three exported copies of the kernels' reciprocal square root estimate against the Arm pseudocode's
  RecipSqrtEstimate (written here in Python) on every table entry (the exponent's parity and the fraction's top 8 bits)
  at the lowest, middle and highest exponents, with random low fraction bits.
- Each of the five kernels, vector (SSE4.1 where the compiler targets it) and scalar, on the same random cloth (grids,
  folded and stretched; records sharing particles so each sees what the one before wrote; FZ on and off): the same records
  done, the same particle bytes, the same registers left (the Last structs), the same FPSR bits and slot range. Edge
  values (NaN, infinity, subnormal, huge) put into a record or a particle: both stop at the same record and write nothing
  of it.
- Two kernels against a plain model of the game's instructions written here (the link constraints and the tethers: each
  operation one IEEE rounding, FRSQRTS as one rounding of 3 - L*e then halved, Arm's FMIN), record by record.
- Built four ways: for this CPU, for x86-64-v2 (SSE4.1 without FMA: FRSQRTS in binary64), for baseline x86-64 (the scalar
  kernels alone) and with -ffp-contract=on, the compilers' default (the files' pragmas must keep products from being fused
  into sums; -ffp-contract=fast disregards pragmas by design, so the build itself passes -ffp-contract=off). Every
  build must print the same digest of all of the above.
The game's own routines are not run here: that is the job of an exactness run against the game's code in an Arm emulator,
outside this repository (it needs the game).

python -I -B tests/test_cloth_kernels.py [--cxx c++]
"""
import argparse
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
KERNELS = ("cloth_bend", "cloth_link", "cloth_bend_link", "cloth_anchor", "cloth_tether")

FIXTURE = r'''
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cloth_anchor.h"
#include "cloth_bend.h"
#include "cloth_bend_link.h"
#include "cloth_link.h"
#include "cloth_tether.h"
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (trial %d)\n", __LINE__, #x, trial); exit(1); } } while (0)
static int trial;
static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }
static float unit(void) { return (float)(rnd() & 0xffffff) / 16777216.0f; }   /* [0, 1) */
static float sym(void) { return 2.0f * unit() - 1.0f; }
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint64_t digest = 1469598103934665603ull;
static void dig(const void *p, size_t n) { for (size_t i = 0; i < n; i++) digest = (digest ^ ((const uint8_t *)p)[i]) * 1099511628211ull; }

#define SLOTS (0x10000u * 16u)
static uint8_t *pos0, *posA, *posB, *pdata, *verts;
static uint8_t rec[64 * 1024];
static const uint32_t EDGE[] = {0x7fc00000u, 0xff812345u, 0x7f800000u, 0xff800000u, 0x00000001u, 0x807fffffu, 0x7f7fffffu, 0x5f800000u, 0x1f000000u};

/* a side x side sheet, folded and jittered, w lanes random */
static void sheet(int side, float spacing) {
    memset(pos0, 0, SLOTS);
    const float fold = sym() * 0.8f;
    for (int i = 0; i < side * side; i++) {
        const float x = (float)(i % side) * spacing, y = (float)(i / side) * spacing;
        const float p[4] = {x + sym() * 0.1f * spacing, y * cosf(fold) + sym() * 0.1f * spacing, y * sinf(fold) + 3.0f, 0.5f + unit()};
        memcpy(pos0 + 16 * i, p, 16);
        const float d[4] = {0.0f, (i < side && (rnd() & 1)) ? 0.0f : 0.5f + unit(), 0.0f, 0.0f};
        memcpy(pdata + 16 * i, d, 16);
    }
}
static void edge_into(uint8_t *p, int floats) { const uint32_t e = EDGE[rnd() % 9]; memcpy(p + 4 * (rnd() % floats), &e, 4); }
static void ab(void) { memcpy(posA, pos0, SLOTS), memcpy(posB, pos0, SLOTS); }

/* ---- the plain models (the game's instructions, one IEEE rounding each) ---- */
static uint32_t rsqrte(uint32_t bits) { return cloth_link_81c86720_frsqrte(bits); }   /* (checked against the pseudocode) */
static float rsq(float L) {   /* FRSQRTE, x*x, FRSQRTS (one rounding of 3 - L*e, halved), x*step */
    if (!(L > 0.0f)) return 0.0f;
    const float v = bf(rsqrte(fb(L))), e = v * v;
    const float s = (float)(3.0 - (double)L * (double)e) * 0.5f;
    return v * s;
}
static float fmin_arm(float a, float b) { return a < b ? a : b < a ? b : bf(fb(a) | fb(b)); }   /* (no NaN here) */
static void model_link(uint8_t *pos, const uint8_t *pd, const uint8_t *r, float s0) {
    uint16_t ia, ib;
    float A[4], B[4], D[4], SQ[4], rl, k, ima, imb;
    memcpy(&ia, r, 2), memcpy(&ib, r + 2, 2), memcpy(&rl, r + 4, 4), memcpy(&k, r + 8, 4);
    memcpy(B, pos + 16 * ib, 16), memcpy(A, pos + 16 * ia, 16);
    for (int q = 0; q < 4; q++) D[q] = B[q] - A[q], SQ[q] = D[q] * D[q];
    const float L = (SQ[0] + SQ[1]) + SQ[2], rr = rsq(L), len = L * rr;
    memcpy(&ima, pd + 16 * ia + 4, 4), memcpy(&imb, pd + 16 * ib + 4, 4);
    const float cc = ((len - rl) * k) * s0;
    float A2[4], B2[4];
    for (int q = 0; q < 4; q++) A2[q] = A[q] + (D[q] * rr * cc) * ima;
    memcpy(pos + 16 * ia, A2, 16);
    memcpy(B, pos + 16 * ib, 16);   /* (the reload) */
    for (int q = 0; q < 4; q++) B2[q] = B[q] - (D[q] * rr * cc) * imb;
    memcpy(pos + 16 * ib, B2, 16);
}
static void model_tether(uint8_t *pos, const uint8_t *r, float s0) {
    uint16_t i, j;
    float Pi[4], Pj[4], D[4], rest, stiff;
    memcpy(&i, r, 2), memcpy(&j, r + 2, 2), memcpy(&rest, r + 4, 4), memcpy(&stiff, r + 8, 4);
    memcpy(Pj, pos + 16 * j, 16), memcpy(Pi, pos + 16 * i, 16);
    for (int q = 0; q < 4; q++) D[q] = Pj[q] - Pi[q];
    const float L = (D[0] * D[0] + D[1] * D[1]) + D[2] * D[2], rr = rsq(L), len = L * rr;
    const float g = (stiff * fmin_arm(rest - len, 0.0f)) * s0;
    for (int q = 0; q < 4; q++) Pj[q] = Pj[q] + (D[q] * rr) * g;
    memcpy(pos + 16 * j, Pj, 16);
}

/* ---- each kernel, vector against scalar (and the models) ---- */
static int side_of(void) { return 3 + (int)(rnd() % 30); }

static void t_link(void) {
    const int side = side_of(), edge = rnd() % 4 == 0;
    sheet(side, 0.05f + unit() * 2.0f);
    uint32_t n = 0;
    for (int i = 0; i < side * side && n < 4000; i++) {
        const int nb[2] = {i % side + 1 < side ? i + 1 : -1, i + side < side * side ? i + side : -1};
        for (int k = 0; k < 2; k++) if (nb[k] >= 0) {
            uint8_t *r = rec + 12 * n++;
            const uint16_t a = (uint16_t)i, b = (uint16_t)nb[k];
            const float rl = (rnd() & 7) ? 0.9f + 0.2f * unit() : 0.0f, kk = unit();
            memcpy(r, &a, 2), memcpy(r + 2, &b, 2), memcpy(r + 4, &rl, 4), memcpy(r + 8, &kk, 4);
        }
    }
    if (edge) { if (rnd() & 1) edge_into(rec + 12 * (rnd() % n) + 4, 2); else edge_into(pos0 + 16 * (rnd() % (side * side)), 4); }
    ab();
    const float s0 = 0.5f + unit();
    ClothLink a, b;
    memset(&a, 0, sizeof a), memset(&b, 0, sizeof b);
    a.pos = posA, a.pdata = pdata, a.rec = rec, a.n = n, a.s0 = fb(s0), a.fz = (int)(rnd() & 1);
    b = a, b.pos = posB;
    cloth_link_81c86720(&a), cloth_link_81c86720_scalar(&b);
    CHECK(a.done == b.done && a.fpsr == b.fpsr && !memcmp(posA, posB, SLOTS));
    if (a.done) CHECK(a.slot_lo == b.slot_lo && a.slot_hi == b.slot_hi);
    if (a.done == n) CHECK(!memcmp(&a.last, &b.last, sizeof a.last));
    if (!edge) CHECK(a.done == n);
    memcpy(posB, pos0, SLOTS);
    for (uint32_t i = 0; i < a.done; i++) model_link(posB, pdata, rec + 12 * i, s0);
    CHECK(!memcmp(posA, posB, SLOTS));
    dig(&a.done, 4), dig(&a.fpsr, 4), dig(posA, 16 * side * side);
}

static void t_tether(void) {
    const int side = side_of(), edge = rnd() % 4 == 0;
    sheet(side, 0.05f + unit() * 2.0f);
    uint32_t n = 0;
    for (int i = 1; i < side * side; i++) {
        uint8_t *r = rec + 12 * n++;
        const uint16_t a = (uint16_t)(rnd() % 3), b = (uint16_t)i;
        float d[4], p[4];
        memcpy(d, pos0 + 16 * a, 16), memcpy(p, pos0 + 16 * b, 16);
        const float dist = sqrtf((p[0] - d[0]) * (p[0] - d[0]) + (p[1] - d[1]) * (p[1] - d[1]) + (p[2] - d[2]) * (p[2] - d[2]));
        const float rest = (rnd() & 7) ? dist * (0.4f + unit()) : -0.0f, st = unit();
        memcpy(r, &a, 2), memcpy(r + 2, &b, 2), memcpy(r + 4, &rest, 4), memcpy(r + 8, &st, 4);
    }
    if (edge) edge_into(rec + 12 * (rnd() % n) + 4, 2);
    ab();
    const float s0 = 0.5f + unit();
    ClothTether a, b;
    memset(&a, 0, sizeof a), memset(&b, 0, sizeof b);
    a.pos = posA, a.rec = rec, a.n = n, a.s0 = fb(s0), a.fz = (int)(rnd() & 1);
    b = a, b.pos = posB;
    cloth_tether_81c88940(&a), cloth_tether_81c88940_scalar(&b);
    CHECK(a.done == b.done && a.fpsr == b.fpsr && !memcmp(posA, posB, SLOTS));
    if (a.done) CHECK(a.slot_lo == b.slot_lo && a.slot_hi == b.slot_hi);
    if (a.done == n) CHECK(!memcmp(&a.last, &b.last, sizeof a.last));
    if (!edge) CHECK(a.done == n);
    memcpy(posB, pos0, SLOTS);
    for (uint32_t i = 0; i < a.done; i++) model_tether(posB, rec + 12 * i, s0);
    CHECK(!memcmp(posA, posB, SLOTS));
    dig(&a.done, 4), dig(&a.fpsr, 4), dig(posA, 16 * side * side);
}

static void t_bend_link(void) {
    const int side = side_of(), edge = rnd() % 4 == 0;
    sheet(side, 0.05f + unit() * 2.0f);
    uint32_t n = 0;
    for (int i = 0; i < side * side; i++) {
        const int nb[2] = {i % side + 2 < side ? i + 2 : -1, i + 2 * side < side * side ? i + 2 * side : -1};
        for (int k = 0; k < 2; k++) if (nb[k] >= 0) {
            uint8_t *r = rec + 20 * n++;
            const uint16_t a = (uint16_t)i, b = (uint16_t)nb[k];
            const float lo = 0.5f + unit(), hi = lo + unit(), klo = unit(), khi = unit();
            memcpy(r, &a, 2), memcpy(r + 2, &b, 2), memcpy(r + 4, &lo, 4), memcpy(r + 8, &hi, 4), memcpy(r + 12, &klo, 4), memcpy(r + 16, &khi, 4);
        }
    }
    if (!n) return;
    if (edge) edge_into(rec + 20 * (rnd() % n) + 4, 4);
    ab();
    ClothBendLink a, b;
    memset(&a, 0, sizeof a), memset(&b, 0, sizeof b);
    a.pos = posA, a.pdata = pdata, a.rec = rec, a.n = n, a.s0 = fb(0.5f + unit()), a.fz = (int)(rnd() & 1);
    b = a, b.pos = posB;
    cloth_link_81c7d2e0(&a), cloth_link_81c7d2e0_scalar(&b);
    CHECK(a.done == b.done && a.fpsr == b.fpsr && !memcmp(posA, posB, SLOTS));
    if (a.done) CHECK(a.slot_lo == b.slot_lo && a.slot_hi == b.slot_hi);
    if (a.done == n) CHECK(!memcmp(&a.last, &b.last, sizeof a.last));
    if (!edge) CHECK(a.done == n);
    dig(&a.done, 4), dig(&a.fpsr, 4), dig(posA, 16 * side * side);
}

static void t_bend(void) {
    const int side = side_of(), edge = rnd() % 4 == 0;
    sheet(side, 0.05f + unit() * 2.0f);
    uint32_t n = 0;
    for (int y = 0; y + 1 < side; y++)
        for (int x = 0; x + 1 < side; x++) {
            uint8_t *r = rec + 32 * n++;
            const uint16_t s[4] = {(uint16_t)(y * side + x), (uint16_t)((y + 1) * side + x + 1), (uint16_t)(y * side + x + 1),
                                   (uint16_t)((y + 1) * side + x)};   /* (a, d, b, c) */
            float w[6];
            for (int q = 0; q < 6; q++) w[q] = sym();
            memcpy(r, w, 24), memcpy(r + 24, s, 8);
        }
    if (edge) edge_into(rec + 32 * (rnd() % n), 6);
    ab();
    float k = unit();
    ClothBend a, b;
    memset(&a, 0, sizeof a), memset(&b, 0, sizeof b);
    a.pos = posA, a.pdata = pdata, a.rec = rec, a.k = (const uint8_t *)&k, a.n = n, a.fz = (int)(rnd() & 1);
    a.v0[0] = a.v0[1] = fb(unit() * 0.1f), a.v1[0] = a.v1[1] = fb(1.0f), a.v2[0] = a.v2[1] = 0;
    b = a, b.pos = posB;
    cloth_bend_81c7f880(&a), cloth_bend_81c7f880_scalar(&b);
    CHECK(a.done == b.done && a.fpsr == b.fpsr && !memcmp(posA, posB, SLOTS));
    if (a.done) CHECK(a.slot_lo == b.slot_lo && a.slot_hi == b.slot_hi);
    if (a.done == n) CHECK(!memcmp(&a.last, &b.last, sizeof a.last));
    dig(&a.done, 4), dig(&a.fpsr, 4), dig(posA, 16 * side * side);
}

static void t_anchor(void) {
    const int side = side_of(), edge = rnd() % 4 == 0, s20 = (int)(rnd() & 1), scaled = (int)(rnd() & 1);
    sheet(side, 0.05f + unit() * 2.0f);
    const uint32_t stride = 16 + 4 * (rnd() % 4), n = (uint32_t)(side * side);
    const float ang = sym() * 3.0f, sc = 0.5f + unit(), ca = cosf(ang) * sc, sa = sinf(ang) * sc;
    const float m[16] = {ca, sa, 0.0f, 0.0f, -sa, ca, 0.0f, 0.0f, 0.0f, 0.0f, sc, 0.0f, sym() * 10.0f, sym() * 10.0f, sym(), 1.0f};
    for (uint32_t i = 0; i < n; i++) {   /* (vertices the skin maps near the particles: the sheet's, inverse-transformed, moved) */
        float p[4], v[4];
        memcpy(p, pos0 + 16 * i, 16);
        const float x = p[0] - m[12], y = p[1] - m[13], z = p[2] - m[14];
        v[0] = (ca * x + sa * y) / (sc * sc) + sym() * 0.3f, v[1] = (-sa * x + ca * y) / (sc * sc) + sym() * 0.3f, v[2] = z / sc, v[3] = 1.0f;
        memcpy(verts + stride * i, v, 16);
        uint8_t *r = rec + (s20 ? 20 : 16) * i;
        const uint16_t pi = (uint16_t)i, vi = (uint16_t)i;
        const float rad = unit() * 0.4f, st = unit();
        memset(r, 0, s20 ? 20 : 16);
        memcpy(r, &pi, 2), memcpy(r + 2, &vi, 2), memcpy(r + 4, &rad, 4);
        if (s20) memcpy(r + 16, &st, 4);   /* (the 20-byte records' stiffness) */
    }
    if (edge) edge_into(rec + (s20 ? 20 : 16) * (rnd() % n) + 4, 1);
    ab();
    ClothAnchor a, b;
    memset(&a, 0, sizeof a), memset(&b, 0, sizeof b);
    a.pos = posA, a.rec = rec, a.anchor = verts, a.stride = stride, a.n = n, a.size = s20 ? 20 : 16, a.scaled = scaled;
    for (int q = 0; q < 16; q++) a.m[q] = fb(m[q]);
    for (int q = 0; q < 4; q++) a.eps[q] = 0x34000000u;   /* 2^-23 */
    a.v2[0] = a.v2[1] = 0, a.s0 = fb(0.25f + unit()), a.sel = scaled ? fb(0.5f + unit()) : 0, a.fz = (int)(rnd() & 1);
    b = a, b.pos = posB;
    cloth_anchor_81c7bd00(&a), cloth_anchor_81c7bd00_scalar(&b);
    CHECK(a.done == b.done && a.fpsr == b.fpsr && !memcmp(posA, posB, SLOTS));
    if (a.done) CHECK(a.slot_lo == b.slot_lo && a.slot_hi == b.slot_hi);
    if (a.done == n) CHECK(!memcmp(&a.last, &b.last, sizeof a.last));
    if (!edge) CHECK(a.done == n);
    dig(&a.done, 4), dig(&a.fpsr, 4), dig(posA, 16 * n);
}

int main(int argc, char **argv) {
    pos0 = (uint8_t *)calloc(1, SLOTS), posA = (uint8_t *)calloc(1, SLOTS), posB = (uint8_t *)calloc(1, SLOTS);
    pdata = (uint8_t *)calloc(1, SLOTS), verts = (uint8_t *)calloc(1, 64 * SLOTS / 16);
    if (!pos0 || !posA || !posB || !pdata || !verts) return 2;
    if (argc > 1 && !strcmp(argv[1], "rsqrte")) {   /* every (parity, top 8 bits) at a few exponents, random low bits */
        static const uint32_t ex[] = {1, 2, 3, 63, 64, 126, 127, 128, 200, 253, 254};
        for (unsigned e = 0; e < sizeof ex / sizeof ex[0]; e++)
            for (uint32_t t = 0; t < 256; t++) {
                const uint32_t u = (ex[e] << 23) | (t << 15) | (rnd() & 0x7fff);
                printf("%08x %08x %08x %08x\n", u, cloth_frsqrte32(u), cloth_link_frsqrte32(u), cloth_link_81c86720_frsqrte(u));
            }
        return 0;
    }
    const int trials = argc > 1 ? atoi(argv[1]) : 300;
    for (trial = 0; trial < trials; trial++) t_link(), t_tether(), t_bend_link(), t_bend(), t_anchor();
    printf("simd %d %d %d %d\n", cloth_bend_has_simd(), cloth_link_81c86720_has_simd(), cloth_link_81c7d2e0_has_simd(), trials);
    printf("digest %016llx\n", (unsigned long long)digest);
    return 0;
}
'''


def recip_sqrt_estimate(a):
    """The Arm pseudocode's RecipSqrtEstimate (no FEAT_RPRES): 128 <= a < 512 -> 256 <= r < 512"""
    if a < 256:
        a = a * 2 + 1
    else:
        a = (a >> 1) << 1
        a = (a + 1) * 2
    b = 512
    while a * (b + 1) * (b + 1) < (1 << 28):
        b += 1
    return (b + 1) // 2


def frsqrte_single(u):
    """FRSQRTE of a positive normal single, as the Arm pseudocode's FPRSqrtEstimate computes it"""
    exp, frac = u >> 23, u & 0x7fffff
    scaled = (256 | (frac >> 15)) if exp % 2 == 0 else (128 | (frac >> 16))
    est = recip_sqrt_estimate(scaled)
    return (((380 - exp) // 2) << 23) | ((est & 0xff) << 15)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="c++")
    p.add_argument("--trials", type=int, default=300)
    a = p.parse_args()
    cxx = shutil.which(a.cxx) or shutil.which("clang++") or shutil.which("g++")
    if not cxx:
        print("SKIP: no C++ compiler")
        return
    for k in KERNELS:   # (the kernels' guard against fusing, by text: a fused multiply-add rounds once where the game rounds twice)
        t = (ROOT / "host" / (k + ".cpp")).read_text(encoding="utf-8") + (ROOT / "host" / "cloth_common.hpp").read_text(encoding="utf-8")
        assert "#pragma clang fp contract(off)" in t and "fp-contract=off" in t, k + ": the fp contract pragmas are gone"
    with tempfile.TemporaryDirectory(prefix="cloth-kernels-") as tmp:
        tmp = Path(tmp)
        (tmp / "fixture.cpp").write_text(FIXTURE, encoding="utf-8")
        builds = [("this CPU", ["-march=native"]), ("x86-64-v2", ["-march=x86-64-v2"]), ("x86-64", ["-march=x86-64"]),
                  ("contract on", ["-march=native", "-ffp-contract=on"])]
        digests = {}
        for name, flags in builds:
            if subprocess.run([cxx] + flags + ["-x", "c++", "-c", "-o", os.devnull, "-"], input="int x;\n", capture_output=True,
                              text=True).returncode:
                print("SKIP: %s (the compiler does not take %s)" % (name, " ".join(flags)))
                continue
            exe = tmp / ("k_%d%s" % (len(digests), ".exe" if os.name == "nt" else ""))
            srcs = [str(ROOT / "host" / (k + ".cpp")) for k in KERNELS] + [str(tmp / "fixture.cpp")]
            subprocess.run([cxx, "-std=c++17", "-fno-exceptions", "-fno-rtti", "-O2", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "host")] + flags + srcs + ["-o", str(exe)], check=True)
            if not digests:
                out = subprocess.run([str(exe), "rsqrte"], capture_output=True, text=True, check=True).stdout.split("\n")
                rows = [line.split() for line in out if line.strip()]
                for u, e1, e2, e3 in rows:
                    want = frsqrte_single(int(u, 16))
                    if not int(e1, 16) == int(e2, 16) == int(e3, 16) == want:
                        raise SystemExit("FAIL: FRSQRTE of %s: kernels %s %s %s, the Arm pseudocode %08x" % (u, e1, e2, e3, want))
                print("PASS: FRSQRTE: the kernels' three copies give the Arm pseudocode's estimate on %d inputs (every table "
                      "entry at 11 exponents)" % len(rows))
            r = subprocess.run([str(exe), str(a.trials)], capture_output=True, text=True)
            if r.returncode:
                raise SystemExit("FAIL (%s):\n%s%s" % (name, r.stdout, r.stderr))
            simd = [line for line in r.stdout.splitlines() if line.startswith("simd")][0]
            digests[name] = [line for line in r.stdout.splitlines() if line.startswith("digest")][0]
            print("PASS: %s (%s): vector and scalar kernels the same on %d trials of each, the link and tether models too"
                  % (name, "vector kernels" if simd.split()[1] == "1" else "scalar only", a.trials))
        if len(set(digests.values())) != 1:
            raise SystemExit("FAIL: the builds disagree: %s" % digests)
        print("PASS: every build gives the same bytes (%s)" % ", ".join(digests))


if __name__ == "__main__":
    main()
