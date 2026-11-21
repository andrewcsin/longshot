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
anim_blend_7080 (the game's f_814f7080, the same blend whose rotation may be a quaternion) against a model of its
quaternion path written the same way, on 200,000 random quaternions (unit, scaled, the identity).
anim_rot_rows (the game's f_814f5430, a bone's rotation to its matrix rows) against a model of both its paths (the
angles' reduction, folding and polynomial lane by lane), on 200,000 random rotations.
anim_skin_palette (f_81500200's two loops, the skinning matrix palette) against a model of their lanes on 2,000 random
skeletons (smooth and rigid matrices).
anim_bone_curves (the game's f_814f0620, one bone's animation curves at a frame) against a reference written here as plain
g3d curve maths in binary64, on inputs where every step is exact (small dyadic frames, keys, scales): every frame type
(float, s16 in 1/32, u8), key type (float, u16, u8), cubic, linear and step curves, every pre and post wrap mode (clamp, repeat,
mirror, relative repeat), frames before, inside and after the span, with the cache records carried from call to call (the
searches' neighbour and full paths) and fresh; and its declines (a vector first curve, f_814ee4a0's own path, table
entries it does not know, a NaN / infinite / subnormal frame, a NaN key frame, a zero span, writes over what it reads,
memory past the window). The tables' entries here are the game's function addresses.
The sine table here is made by the test (any table will do for the arithmetic). The game itself is not run here: that is
the job of an exactness run against the game's code, outside this repository (it needs the game).

python -I -B tests/test_anim_kernels.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from anim_test_support import compiler, cpu_features  # noqa: E402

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

/* the game's f_814f7080, its quaternion path (main+0x14d70b0..0x14d7218, then f_814f6c60's tail), register by register */
static void model_q(const uint8_t *b, uint8_t *r, float s21) {
    float s1 = ld(b, 0x20), s0 = ld(b, 0x24), s4 = ld(b, 0x28), s5 = ld(b, 0x2c);
    float s2 = s0 + s0, s7 = s1 + s1, s6 = s4 + s4;
    float s3 = s0 * s2, s18 = s2 * s4;
    s2 = s5 + s5;
    const float s16 = s1 * s7, s17 = s0 * s7;
    s7 = s4 * s7, s6 = s4 * s6, s0 = s0 * s2, s4 = s4 * s2, s5 = s1 * s2;
    s2 = 1.0f;
    s1 = s2 - s3, s2 = s2 - s16, s7 = s7 + s0, s3 = s17 - s4, s1 = s1 - s6, s2 = s2 - s6;
    const float v0[4] = {s1, s3, s7, 0.0f};
    s1 = s17 + s4, s3 = s18 - s5;
    const float v4[4] = {s1, s2, s3, 0.0f};
    const float sc[4] = {ld(b, 4), ld(b, 8), ld(b, 0xc), 0.0f}, tr[4] = {ld(b, 0x10), ld(b, 0x14), ld(b, 0x18), 0.0f};
    for (int k = 0; k < 4; k++) {
        const float a = v0[k] * s21, c = v4[k] * s21;
        st(r, 0x20 + 4 * k, ld(r, 0x20 + 4 * k) + a), st(r, 0x30 + 4 * k, c + ld(r, 0x30 + 4 * k));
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

/* the game's f_814f5430 (main+0x14d5430), lane by lane (the coefficients g3d's, made up here: any will do) */
static const float SC[5] = {2.4728431e-08f, 2.7582978e-06f, 0.00019842289f, 0.0083333459f, 0.16666667f};
static const float CC[5] = {2.6211953e-07f, 2.4770297e-05f, 0.0013888587f, 0.041666657f, 0.5f};
static void model_rot(const uint8_t *b, uint8_t *o) {
    float rows[12];
    if (b[2] & 0x30) {
        const float x = ld(b, 0x20), y = ld(b, 0x24), z = ld(b, 0x28), w = ld(b, 0x2c);
        float B[3] = {y * y, x * x, x * x}, Cc[3] = {z * z, z * z, y * y}, A[3] = {y * x, z * y, x * z}, W[3] = {z * w, x * w, y * w};
        float D[4], P[3], M[3];
        for (int i = 0; i < 3; i++) {
            B[i] = B[i] + B[i], Cc[i] = Cc[i] + Cc[i], A[i] = A[i] + A[i], W[i] = W[i] + W[i];
            D[i] = 1.0f - (Cc[i] + B[i]), P[i] = A[i] + W[i], M[i] = A[i] - W[i];
        }
        D[3] = 0.0f - ((0.0f * 0.0f + 0.0f * 0.0f) + (0.0f * 0.0f + 0.0f * 0.0f));
        const float r[12] = {D[0], P[0], M[2], D[3], M[0], D[1], P[1], D[3], P[2], M[1], D[2], D[3]};
        memcpy(rows, r, 48);
    } else {
        float s[3], c[3];
        for (int i = 0; i < 3; i++) {
            const float a = ld(b, 0x20 + 4 * i);
            const float n = nearbyintf(a * 0.159154937f);
            float r = fmaf(-6.28318548f, n, a);
            int flip = 0;
            if (r > 1.57079637f) r = 3.14159274f - r, flip = 1;
            if (-1.57079637f > r) r = -3.14159274f - r, flip = 1;
            const float r2 = r * r;
            float t = fmaf(-r2, SC[0], SC[1]), u = fmaf(r2, t, -SC[2]);
            t = fmaf(r2, u, SC[3]), u = fmaf(r2, t, -SC[4]);
            s[i] = r * fmaf(r2, u, 1.0f);
            t = fmaf(-r2, CC[0], CC[1]), u = fmaf(r2, t, -CC[2]);
            t = fmaf(r2, u, CC[3]), u = fmaf(r2, t, -CC[4]);
            const float co = fmaf(r2, u, 1.0f);
            c[i] = flip ? -co : co;
        }
        /* (main+0x14d5698..0x14d572c, all four lanes as the game's vectors hold them) */
        const float x2[4] = {c[1], c[1], s[1], 0.0f}, x6[4] = {c[2], s[2], -1.0f, 0.0f};
        const float x3[4] = {s[1], s[1], c[1], 0.0f}, x5[4] = {c[2], s[2], 1.0f, 0.0f};
        const float x4[4] = {s[2], c[2], 0.0f, 0.0f}, k7[4] = {-1.0f, 1.0f, 0.0f, 0.0f}, k3[4] = {1.0f, -1.0f, 0.0f, 0.0f};
        float r[12];
        for (int l = 0; l < 4; l++) {
            const float v3 = x3[l] * x5[l], v6 = (x4[l] * c[0]) * k7[l], v0 = (x4[l] * s[0]) * k3[l];
            r[l] = x2[l] * x6[l];
            r[4 + l] = v3 * s[0] + v6;
            r[8 + l] = v3 * c[0] + v0;
        }
        memcpy(rows, r, 48);
    }
    memcpy(o, rows, 48);
}

/* f_81500200's loops, lane by lane: smooth row j = ((A0 M0[j]) fused+ A1 M1[j]) fused+ A2 M2[j], then (0,0,0,M3[j]) + it;
   rigid: the world matrix's 3x4 rows */
static void model_palette(const float *world, const int16_t *idx, const float *ibm, uint32_t smooth, uint32_t rigid, float *out) {
    for (uint32_t i = 0; i < smooth + rigid; i++) {
        const float *m = world + 16 * idx[i];
        for (int j = 0; j < 3; j++)
            for (int l = 0; l < 4; l++) {
                if (i >= smooth) { out[12 * i + 4 * j + l] = m[4 * l + j]; continue; }
                const float *a = ibm + 12 * i;
                float p = a[l] * m[j];
                p = fmaf(a[4 + l], m[4 + j], p);
                p = fmaf(a[8 + l], m[8 + j], p);
                out[12 * i + 4 * j + l] = (l == 3 ? m[12 + j] : 0.0f) + p;
            }
    }
}
static uint8_t pal_mem[0x20000];
static void *pmem(uint64_t a, uint64_t n) { return a >= 0x1000 && n <= sizeof pal_mem && a - 0x1000 <= sizeof pal_mem - n ? pal_mem + (a - 0x1000) : NULL; }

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
    long qtaken = 0;   /* (f_814f7080: quaternions, unit and not; its angle path is f_814f6c60's, checked above) */
    for (int i = 0; i < 200000; i++) {
        make(b, r);
        b[2] = (uint8_t)((b[2] & ~0x30) | (1 + rnd() % 3) << 4);
        float q[4], n = 0.0f;
        for (int k = 0; k < 4; k++) q[k] = unit() * 2.0f - 1.0f, n += q[k] * q[k];
        n = sqrtf(n);
        for (int k = 0; k < 4; k++) q[k] = i % 7 == 0 ? q[k] * 1.5f : n > 0.0f ? q[k] / n : 0.0f;
        if (i % 11 == 0) q[0] = q[1] = q[2] = 0.0f, q[3] = 1.0f;
        memcpy(b + 0x20, q, 16);
        uint8_t want[80], got[80];
        memcpy(want, r, 80), memcpy(got, r, 80);
        const float w = i % 3 ? unit() : 1.0f;
        if (!anim_blend_7080(b, got, table, w)) { CHECK(!memcmp(got, r, 80)); continue; }
        model_q(b, want, w);
        CHECK(!memcmp(got, want, 80));
        qtaken++;
    }
    CHECK(qtaken > 190000);
    printf("PASS: 200000 random quaternion blends (f_814f7080), %ld taken, every record byte the model's\n", qtaken);
    long rtaken = 0;   /* (f_814f5430: angles and quaternions to rows) */
    for (int i = 0; i < 200000; i++) {
        make(b, r);
        if (i % 2) {
            b[2] = (uint8_t)((b[2] & ~0x30) | 0x20);
            float q[4], n = 0.0f;
            for (int k = 0; k < 4; k++) q[k] = unit() * 2.0f - 1.0f, n += q[k] * q[k];
            n = sqrtf(n);
            for (int k = 0; k < 4; k++) q[k] = n > 0.0f ? q[k] / n : 0.0f;
            memcpy(b + 0x20, q, 16);
        } else {
            b[2] &= (uint8_t)~0x30;
        }
        uint8_t want[48], got[48];
        memcpy(got, r, 48);
        if (!anim_rot_rows(b, got, (const uint8_t *)SC, (const uint8_t *)CC)) { CHECK(!memcmp(got, r, 48)); continue; }
        model_rot(b, want);
        CHECK(!memcmp(got, want, 48));
        rtaken++;
    }
    CHECK(rtaken > 190000);
    printf("PASS: 200000 random rotations to rows (f_814f5430), %ld taken, every byte the model's\n", rtaken);
    {   /* f_81500200's loops: guest memory at 0x1000.. (object, resource, indices, inverse binds, world matrices, palette) */
        enum { OBJ = 0x1000, RES = 0x1100, IDX = 0x1200, IBM = 0x2000, WORLD = 0x8000, PAL = 0x10000 };
        static uint8_t scratch[1024 * 48];
        static float want[200 * 12];
        long mats = 0;
        for (int round = 0; round < 2000; round++) {
            memset(pal_mem, 0, sizeof pal_mem);
            const uint32_t smooth = rnd() % 100, rigid = rnd() % 60, nb = 1 + rnd() % 60;
            float *w = (float *)(pal_mem + (WORLD - 0x1000)), *a = (float *)(pal_mem + (IBM - 0x1000));
            int16_t *ix = (int16_t *)(pal_mem + (IDX - 0x1000));
            for (uint32_t i = 0; i < 16 * nb; i++) w[i] = (unit() - 0.5f) * 4;
            for (uint32_t i = 0; i < 12 * smooth; i++) a[i] = (unit() - 0.5f) * 4;
            for (uint32_t i = 0; i < smooth + rigid; i++) ix[i] = (int16_t)(rnd() % nb);
            const uint64_t res = RES, world = WORLD, idx = IDX, ibm = IBM;
            memcpy(pal_mem + (OBJ - 0x1000), &res, 8), memcpy(pal_mem + (OBJ - 0x1000) + 0x20, &world, 8);
            memcpy(pal_mem + (RES - 0x1000) + 0x18, &idx, 8), memcpy(pal_mem + (RES - 0x1000) + 0x20, &ibm, 8);
            const uint16_t c2[2] = {(uint16_t)smooth, (uint16_t)rigid};
            memcpy(pal_mem + (RES - 0x1000) + 0x3a, c2, 4);
            uint32_t bytes = 0;
            CHECK(anim_skin_palette(pmem, OBJ, PAL, scratch, sizeof scratch, &bytes) == 1 && bytes == 48 * (smooth + rigid));
            model_palette(w, ix, a, smooth, rigid, want);
            CHECK(!memcmp(scratch, want, bytes));
            mats += smooth + rigid;
            if (round == 0) {   /* (declined: the palette over the world matrices; more than the room) */
                CHECK(!anim_skin_palette(pmem, OBJ, WORLD + 32, scratch, sizeof scratch, &bytes) || smooth + rigid == 0);
                CHECK(!anim_skin_palette(pmem, OBJ, PAL, scratch, 48, &bytes) || smooth + rigid <= 1);
            }
        }
        printf("PASS: %ld skinning palette matrices (f_81500200's loops) equal to the model\n", mats);
    }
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

CURVES_FIXTURE = r'''
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "anim_kernels.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

/* guest memory: the bones at 0x10000000, the g3d table slots' page 0x84cb4000 and the tables' page 0x8489a000 */
#define BASE 0x10000000ull
static uint8_t win[0x10000], slots[0x1000], tabs[0x1000];
static void *mem(uint64_t a, uint64_t n) {
    if (a >= BASE && n <= sizeof win && a - BASE <= sizeof win - n) return win + (a - BASE);
    if (a >= 0x84cb4000ull && n <= 0x1000 && a - 0x84cb4000ull <= 0x1000 - n) return slots + (a - 0x84cb4000ull);
    if (a >= 0x8489a000ull && n <= 0x1000 && a - 0x8489a000ull <= 0x1000 - n) return tabs + (a - 0x8489a000ull);
    return NULL;
}
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static void tables(void) {   /* (g3d's tables at 0x8489a600.., as the game has them) */
    memset(slots, 0, sizeof slots), memset(tabs, 0, sizeof tabs);
    put64(slots + 0xdb0, 0x8489a600ull), put64(slots + 0xda8, 0x8489a660ull);
    const uint64_t search[6] = {0x814ef080, 0x814ef200, 0x814ef380, 0x814ef080, 0x814ef500, 0x814ef6c0};
    const uint64_t cubic[4] = {0x814ef870, 0x814ef920, 0x814efa00, 0x814efae0};
    for (int i = 0; i < 6; i++) put64(tabs + 0x600 + 16 * i, search[i]);
    for (int i = 0; i < 4; i++) put64(tabs + 0x660 + 16 * i, cubic[i]);
    /* (the linear table at 0x8489a690 and the step table at 0x8489a6c0 follow it: each table's fourth entry is the next
       table's first, as in the game) */
    put64(slots + 0xd98, 0x8489a690ull), put64(slots + 0xda0, 0x8489a6c0ull);
    const uint64_t rest[7] = {0x814efb50, 0x814efbe0, 0x814efc70, 0x814efca0, 0x814efce0, 0x814edc10, 0};
    for (int i = 0; i < 6; i++) put64(tabs + 0x6a0 + 16 * i, rest[i]);
}

/* one bone of one curve: frames (in frame units) and keys (value, slope) as given, laid out as the frame type ft (0 float,
   1 s16 in 1/32, 2 u8) and key type kt (0 float, 1 u16, 2 u8, with value scale 0.5 offset -4, slope scale 0.25 offset -2);
   type 2 (linear, one key a frame) has float keys */
enum { ANIM = 0x0, RES = 0x40, CACHE = 0x100, CURVES = 0x400, FRAMES = 0x800, KEYS = 0xc00 };
static void bone(int ft, int kt, int type, int pre, int post, const double *fr, const int *kv, const int *ks, int nk,
                 double start, double end, float delta) {
    memset(win, 0, sizeof win);
    put64(win + ANIM + 8, BASE + CURVES), win[ANIM + 0x2e] = 1;
    uint8_t *c = win + CURVES;
    const uint16_t flags = (uint16_t)(0x4000 | ft | (kt << 2) | (type << 4) | (pre << 8) | (post << 12)), n16 = (uint16_t)nk;
    put64(c, BASE + FRAMES), put64(c + 8, BASE + KEYS);
    memcpy(c + 0x10, &flags, 2), memcpy(c + 0x12, &n16, 2);
    const uint32_t off = 8;
    const float se[2] = {(float)start, (float)end}, vso[2] = {0.5f, -4.0f};
    memcpy(c + 0x14, &off, 4), memcpy(c + 0x18, se, 8), memcpy(c + 0x24, vso, 8), memcpy(c + 0x2c, &delta, 4);
    const int nf = type == 2 ? 5 : nk;
    for (int i = 0; i <= nf; i++) {
        const double f = i < nf ? fr[i] : fr[nf - 1] + 1;
        if (ft == 0) { const float v = (float)f; memcpy(win + FRAMES + 4 * i, &v, 4); }
        if (ft == 1) { const int16_t v = (int16_t)lrint(f * 32); memcpy(win + FRAMES + 2 * i, &v, 2); }
        if (ft == 2) win[FRAMES + i] = (uint8_t)lrint(f);
    }
    const float sso[2] = {0.25f, -2.0f};
    if (type == 2 || ((type == 1 || type == 3) && kt == 0)) {
        for (int i = 0; i < nk; i++) { const float v = (float)kv[i]; memcpy(win + KEYS + 4 * i, &v, 4); }
    } else if (type == 1 || type == 3) {   /* (linear and step: plain u16 or u8 keys, no head) */
        for (int i = 0; i < nk; i++) {
            if (kt == 1) { const uint16_t v = (uint16_t)kv[i]; memcpy(win + KEYS + 2 * i, &v, 2); }
            else win[KEYS + i] = (uint8_t)kv[i];
        }
    } else if (kt == 0) {
        for (int i = 0; i < nk; i++) { const float v[2] = {(float)kv[i], (float)ks[i]}; memcpy(win + KEYS + 8 * i, v, 8); }
    } else {
        memcpy(win + KEYS, sso, 8);
        for (int i = 0; i < nk; i++) {
            if (kt == 1) { const uint16_t v[2] = {(uint16_t)kv[i], (uint16_t)ks[i]}; memcpy(win + KEYS + 8 + 4 * i, v, 4); }
            else win[KEYS + 8 + 2 * i] = (uint8_t)kv[i], win[KEYS + 8 + 2 * i + 1] = (uint8_t)ks[i];
        }
    }
}

/* the reference: g3d's curve as plain maths in binary64, exact on these inputs (small dyadic numbers) */
static double key_value(int kt, int type, int v) { return type == 2 || kt == 0 ? v : v * 0.5 - 4; }
static double key_slope(int kt, int s) { return kt == 0 ? s : s * 0.25 - 2; }
static double reference(int kt, int type, int pre, int post, const double *fr, const int *kv, const int *ks, int nk,
                        double start, double end, double delta, double frame) {
    double fw = frame, acc = 0;
    if (frame > end || frame < start) {
        const int p = frame > end, m = p ? post : pre;
        const double len = end - start, d = p ? frame - start : start - frame, q = d / len;
        const int qi = (int)q;
        const double rem = d - len * qi;
        if (m == 0) fw = p ? end : start;
        else if (m == 1) fw = p ? start + rem : end - rem;
        else if (m == 2) fw = (qi & 1) ? end - rem : start + rem;
        else fw = p ? start + rem : end - rem, acc = delta * (p ? qi : ~qi);
    }
    if (type == 2) {
        const int i = (int)(fw - start);
        if (i >= nk - 1) return kv[nk - 1] + acc;
        return kv[i] + (kv[i + 1] - kv[i]) * (fw - (start + i)) + acc;
    }
    int i = 0;
    if (fw >= fr[nk - 1]) i = nk - 1;
    else while (i + 1 < nk && fr[i + 1] <= fw) i++;
    const double v0 = key_value(kt, type, kv[i]);
    if (type == 3 || i == nk - 1) return v0 + acc;
    if (type == 1) return v0 + (key_value(kt, type, kv[i + 1]) - v0) * (fw - fr[i]) / (fr[i + 1] - fr[i]) + acc;
    const double v1 = key_value(kt, type, kv[i + 1]), s0 = key_slope(kt, ks[i]), s1 = key_slope(kt, ks[i + 1]);
    const double len = fr[i + 1] - fr[i], dv = v1 - v0, t = (fw - fr[i]) / len;
    const double c3 = (s0 + s1) * len - 2 * dv, c2 = 3 * dv - len * (2 * s0 + s1), c1 = len * s0;
    return v0 + c1 * t + (c2 + c3 * t) * t * t + acc;
}

static AnimCurvesPlan plan;
static int eval(float frame, float *v, int carry) {
    if (!carry) memset(win + CACHE, 0, 32);
    if (!anim_bone_curves(mem, BASE + ANIM, BASE + RES, BASE + CACHE, frame, &plan)) return 0;
    CHECK(plan.n == 1 && plan.off[0] == 8);
    if (plan.changed[0]) memcpy(win + CACHE, plan.rec[0], 32);
    *v = plan.val[0];
    return 1;
}

int main(int argc, char **argv) {
    tables();
    const double fr[5] = {0, 2, 4, 8, 12};
    const int kv[13] = {8, 24, 4, 16, 10, 8, 2, 30, 14, 12, 6, 20, 8}, ks[5] = {8, 12, 4, 16, 6};
    float v;
    if (argc > 1 && !strcmp(argv[1], "nofma")) {
        bone(2, 2, 0, 0, 0, fr, kv, ks, 5, 0, 12, 0);
        CHECK(!eval(3.0f, &v, 0));
        puts("PASS: curves: built without FMA, every call is declined");
        return 0;
    }
    long n = 0;
    for (int ft = 0; ft < 3; ft++)
        for (int kt = 0; kt < 3; kt++)
            for (int type = 0; type <= 3; type++)
                for (int pre = 0; pre < 4; pre++)
                    for (int post = 0; post < 4; post++)
                        for (int carry = 0; carry < 2; carry++) {
                            const int nk = type == 2 ? 13 : 5;
                            bone(ft, kt, type, pre, post, fr, kv, ks, nk, 0, 12, 2.0f);
                            for (double f = -30; f <= 42; f += carry ? 0.25 : 0.75) {
                                if (!eval((float)f, &v, carry)) {
                                    fprintf(stderr, "FAIL: declined ft %d kt %d type %d pre %d post %d frame %g\n", ft, kt,
                                            type, pre, post, f);
                                    exit(1);
                                }
                                const double want = reference(kt, type, pre, post, fr, kv, ks, nk, 0, 12, 2.0, f);
                                if ((double)v != want) {
                                    fprintf(stderr, "FAIL: ft %d kt %d type %d pre %d post %d frame %g carry %d: %.9g, want "
                                            "%.9g\n", ft, kt, type, pre, post, f, carry, (double)v, want);
                                    exit(1);
                                }
                                n++;
                            }
                        }
    printf("PASS: curves: %ld evaluations (frames float, s16, u8; keys float, u16, u8; cubic, linear, linear one key a frame and step; every wrap mode before "
           "and after the span; the cache carried and fresh) equal to the reference\n", n);
    /* declined */
    bone(2, 2, 0, 1, 1, fr, kv, ks, 5, 0, 12, 0);
    win[CURVES + 0x10] |= 0x80;
    CHECK(!eval(3.0f, &v, 0));   /* (a vector first curve) */
    bone(2, 2, 0, 1, 1, fr, kv, ks, 5, 0, 12, 0);
    win[CURVES + 0x11] &= (uint8_t)~0x40;
    CHECK(!eval(3.0f, &v, 0));   /* (flags bit 14 clear: f_814ee4a0's own evaluation) */
    bone(2, 3, 3, 1, 1, fr, kv, ks, 5, 0, 12, 0);
    CHECK(!eval(3.0f, &v, 0));   /* (step curve, key type 3: f_814edc10, not taken) */
    bone(2, 2, 0, 1, 1, fr, kv, ks, 5, 0, 12, 0);
    win[CURVES + 0x11] |= 0x04;
    CHECK(!eval(3.0f, &v, 0));   /* (the second search table, u8: f_814ef6c0) */
    bone(2, 2, 0, 1, 1, fr, kv, ks, 5, 0, 12, 0);
    CHECK(!eval(NAN, &v, 0) && !eval(INFINITY, &v, 0) && !eval(1e-40f, &v, 0));   /* (the frame) */
    bone(0, 0, 0, 1, 1, fr, kv, ks, 5, 0, 12, 0);
    { const uint32_t nan = 0x7fc00000u; memcpy(win + FRAMES + 4, &nan, 4); }
    CHECK(!eval(3.0f, &v, 0));   /* (a NaN key frame met by a search) */
    bone(2, 2, 0, 1, 1, fr, kv, ks, 5, 5, 5, 0);
    CHECK(!eval(9.0f, &v, 0));   /* (a span of zero length: the wrap divides by it) */
    bone(2, 2, 0, 1, 1, fr, kv, ks, 5, 0, 12, 0);
    CHECK(!anim_bone_curves(mem, BASE + ANIM, BASE + CACHE - 8, BASE + CACHE, 3.0f, &plan));    /* (a value over a record) */
    CHECK(!anim_bone_curves(mem, BASE + ANIM, BASE + CURVES + 0x10, BASE + CACHE, 3.0f, &plan));   /* (over the curve) */
    CHECK(!anim_bone_curves(mem, BASE + ANIM, BASE + RES, BASE + CURVES - 16, 3.0f, &plan));   /* (a record over it) */
    CHECK(!anim_bone_curves(mem, BASE + ANIM, 0x9000000000ull, BASE + CACHE, 3.0f, &plan));   /* (past the memory) */
    puts("PASS: curves: a vector first curve, bit 14 clear, a table entry it does not know (f_814edc10), a NaN, infinite or subnormal "
         "frame, a NaN key frame, a zero span, writes over what is read, memory past the window: declined");
    bone(2, 3, 1, 1, 1, fr, kv, ks, 5, 0, 12, 0);   /* (linear, key type 3: the table's next entry, step on float keys) */
    { const float k[5] = {8, 24, 4, 16, 10}; memcpy(win + KEYS, k, sizeof k); }
    CHECK(eval(5.0f, &v, 0) && v == 4.0f);
    puts("PASS: curves: a table entry past the key types is followed as the game follows it (linear key type 3: step)");
    {   /* Signed frame subtraction wraps as a 32-bit guest instruction before the estimate. */
        const double positive[5] = {1, 2, 4, 8, 12};
        bone(1, 0, 3, 0, 0, positive, kv, ks, 5, -67108864.0, 12, 0);
        CHECK(eval(-67108864.0f, &v, 0) && v == 10.0f);
    }
    puts("PASS: curves: the s16 search estimate wraps at INT32_MIN");
    win[ANIM + 0x2e] = 0;
    CHECK(anim_bone_curves(mem, BASE + ANIM, BASE + RES, BASE + CACHE, 3.0f, &plan) == 1 && plan.n == 0);
    puts("PASS: curves: a bone with no curves is answered (the game returns at once)");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc")
    a = p.parse_args()
    cc = compiler(a.cc)
    if not cc:
        return
    probe = subprocess.run(cc + ["-mfma", "-x", "c", "-c", "-o", os.devnull, "-"], input="int x;\n", capture_output=True,
                           text=True)
    if probe.returncode:
        print("SKIP: the compiler has no -mfma; testing the fallback")
    with tempfile.TemporaryDirectory(prefix="anim-kernels-") as tmp:
        tmp = Path(tmp)
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        (tmp / "curves.c").write_text(CURVES_FIXTURE, encoding="utf-8")
        src = ROOT / "host" / "anim_kernels.c"
        builds = []
        if not probe.returncode and cpu_features(cc, tmp, "fma"):
            builds += [("as built", ["-mfma"], "fma"), ("-ffp-contract=fast", ["-mfma", "-ffp-contract=fast"], "fma")]
        else:
            print("SKIP: FMA variants require compiler and CPU support")
        builds.append(("without FMA", ["-mno-fma"] if not probe.returncode else [], "nofma"))
        base = cc + ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host")]
        for label, flags, arg in builds:
            exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
            # (the model always as written: -ffp-contract=fast disregards a file's pragmas, so it is the kernel's alone)
            subprocess.run(base + [f for f in flags if "contract" not in f] + ["-ffp-contract=off", "-c", str(tmp / "fixture.c"),
                           "-o", str(tmp / "fixture.o")], check=True)
            subprocess.run(base + flags + ["-c", str(src), "-o", str(tmp / "kernels.o")], check=True)
            subprocess.run(cc + [str(tmp / "fixture.o"), str(tmp / "kernels.o"), "-lm", "-o", str(exe)], check=True)
            cexe = tmp / ("curves.exe" if os.name == "nt" else "curves")
            subprocess.run(base + [f for f in flags if "contract" not in f] + ["-ffp-contract=off", str(tmp / "curves.c"),
                           str(tmp / "kernels.o"), "-lm", "-o", str(cexe)], check=True)
            for e in (exe, cexe):
                r = subprocess.run([str(e), arg], capture_output=True, text=True)
                print("\n".join("%s (%s)" % (line, label) for line in r.stdout.splitlines() if line.startswith("PASS")))
                if r.returncode:
                    sys.exit("FAIL (%s):\n%s%s" % (label, r.stdout, r.stderr))


if __name__ == "__main__":
    main()
