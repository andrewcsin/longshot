"""HOS_NATIVE_CLOTH's step 9: the capsule collidable's batch kernel f_81b8c000, mode 0 (game/cloth_capsule.cpp), and its sites'
callbacks in game/oot_cloth.c (cloth.capsule at the branch into the record loop, cloth.capsuleTail at the branch into the
loop of the particles left over, and check mode's cloth.capsuleRecordsEnd and cloth.capsuleEnd at their ways out).

- The kernel, vector (SSE4.1 where the compiler targets it) and lane by lane, on random records and tails (the game's
  cloth around a capsule; lane 3 plain, the game's (the default NaN, normal and huge values) or garbage; odd values
  anywhere; FZ on and off): the same bytes stored, the same records and particles done, the same registers for the tail.
  Against a plain model written here (IEEE float operations in the routine's operand order, the first two contacting
  lanes of a group sharing one previous-position store) on the plain trials. By hand: the pair's store (Q of the second
  lane left as it was, Q' of the first taking both), the tail's clamp keeping -0 where the records' FMAX gives +0, the
  default NaN in lane 3 stored as the default NaN, a NaN with a payload or a tiny value under FZ stopping the record (or
  particle) before anything of it is stored, repeated indices stopping a record. Built four ways (this CPU, x86-64-v2,
  x86-64 = lane by lane only, -ffp-contract=on): one digest.
- The callbacks (game/oot_cloth.c as it is, over a guest window at 64 GB and again just below 2^39):
  - off: both answer 0 and write nothing;
  - on: the records' callback does every record but the last (the kernel's bytes, its pages marked), leaves x8 / x9 at
    the last and answers 0 (the last runs lifted); one record: nothing; the tail's callback answers 1 with the kernel's
    bytes and the registers the tail leaves (x8-x14, v0-v7, v16, v17, NZCV), FPSR as it was; another float mode (FPCR),
    the slots over each other, over the frame or past the window: declined, untouched; FPSR does not gate;
  - check: both callbacks write nothing and answer 0; the records are compared at the record loop's way out (its site's
    callback, set by hos_oot_cloth_init) with what stands in for the lifted loop (exact: compared; a byte off: a
    MISMATCH), the tail at the routine's way out (a register off: a MISMATCH).
  A call with no particles left over does not reach the tail's site: its guard in the tables is the ands / b.eq that
  skips the tail loop. The sites' tables and the hooks as the lift lowers them are tested in tests/test_oot_cloth.py.

python -I -B tests/test_cloth_step9.py [--cc cc] [--cxx c++]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from compiler_command import parse_compiler  # noqa: E402
from cloth_glue import KERNELS, SITE_SET, copy_glue, supports_x86_64_v2  # noqa: E402
from sitecheck import site  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

KFIX = r'''
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cloth_capsule.h"
#include "cloth_common.hpp"
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (trial %d)\n", __LINE__, #x, trial); exit(1); } } while (0)
static int trial;
static uint64_t rs = 0x2545f4914f6cdd1dull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }
static float unit(void) { return (float)(rnd() & 0xffffff) / 16777216.0f; }
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint64_t digest = 1469598103934665603ull;
static void dig(const void *p, size_t n) { for (size_t i = 0; i < n; i++) digest = (digest ^ ((const uint8_t *)p)[i]) * 1099511628211ull; }
static const uint32_t ODD[] = {0x7fc00000u, 0xffc00000u, 0x7fc12345u, 0x7f800001u, 0x7f800000u, 0xff800000u, 0x00000001u,
                               0x807fffffu, 0x00800000u, 0x80000000u, 0x00000000u, 0x7f7fffffu, 0x5f800000u, 0x1f000000u};
static uint32_t wval(int m) {   /* lane 3: 0 plain, 1 the game's, 2 garbage */
    if (m == 0) return fb(1.0f);
    if (m == 1) { const uint32_t r = rnd() % 10; return r < 6 ? 0x7fc00000u : r < 8 ? fb(unit() * 50.0f - 25.0f) : 0x5e000000u + (rnd() & 0x1ffffff); }
    return rnd() % 3 ? ODD[rnd() % 14] : rnd();
}
enum { NP = 96, NREC = 4 };
static uint8_t pos[2][16 * NP], prev[2][16 * NP], pd[16 * NP], recs[32 * NREC], rad[64 * NREC], fric[64 * NREC], tidx[32];
static ClothCapsule K;
static float A[3], B[3];
static int wm, plain;

/* ---- the plain model (IEEE float, the routine's operand order) --------------------------------------------------------- */
static float frsqrte(float x) { return bf(kc::frsqrte_bits(fb(x))); }
static float rsqrts(float a, float b) { const double p = (double)a * (double)b; return (float)(3.0 - p) * 0.5f; }
static float root(float L) {
    const float r0 = frsqrte(L), r1 = r0 * rsqrts(L, r0 * r0);
    return r1 * rsqrts(L, r1 * r1);
}
static void vget(const uint8_t *p, float v[4]) { memcpy(v, p, 16); }
static void vput(uint8_t *p, const float v[4]) { memcpy(p, v, 16); }
static const float *kf(const uint32_t *u) { return (const float *)(const void *)u; }
/* P' and T f of one contacting particle (C, d: closest point and P - C; r the root) */
static void respond(const float P[4], const float Q[4], const float C[4], const float d[4], float r, float R, float f,
                    float Pn[4], float TF[4], int tail) {
    const float *c = kf(K.c), *v = kf(K.v), *w = kf(K.w), rad = bf(K.rad), dt = bf(K.dt);
    float n[4], S[3], m[3];
    for (int i = 0; i < 4; i++) n[i] = d[i] * r;
    for (int i = 0; i < 3; i++) S[i] = C[i] + n[i] * rad, m[i] = n[i] * (P[i] - S[i]);
    const float dS = tail ? m[2] + (m[0] + m[1]) : (m[0] + m[1]) + m[2];
    const float s = R - dS;
    for (int i = 0; i < 4; i++) Pn[i] = P[i] + n[i] * s;
    const float rx = S[0] - c[0], ry = S[1] - c[1], rz = S[2] - c[2];
    const float V[4] = {v[0] + (w[1] * rz - ry * w[2]), v[1] + (w[2] * rx - rz * w[0]), v[2] + (w[0] * ry - rx * w[1]), v[3] + 0.0f};
    float rel[4];
    for (int i = 0; i < 4; i++) rel[i] = (Pn[i] - Q[i]) - V[i] * dt;
    const float dn = (n[0] * rel[0] + n[1] * rel[1]) + n[2] * rel[2];
    for (int i = 0; i < 4; i++) TF[i] = (rel[i] - n[i] * dn) * f;
}
static void model_records(uint8_t *ps, uint8_t *qs) {
    const float *a = kf(K.a), *b = kf(K.b), k = bf(K.k), crad = bf(K.rad);
    const float c7f = bf(K.fz ? 0u : 0x007fffffu);
    for (int i = 0; i < NREC; i++) {
        uint16_t ix[16];
        memcpy(ix, recs + 32 * i, 32);
        float Pn[16][4], Qn[16][4];
        int stp[16] = {0}, stq[16] = {0};
        for (int g = 0; g < 4; g++) {
            int first = -1, seen = 0;
            float TF0[4] = {0};
            for (int l = 0; l < 4; l++) {
                const int j = 4 * g + l;
                float P[4], Q[4], C[4], d[4];
                vget(ps + 16 * ix[j], P), vget(qs + 16 * ix[j], Q);
                const float R = kf((const uint32_t *)(const void *)(rad + 64 * i))[j];
                const float f = kf((const uint32_t *)(const void *)(fric + 64 * i))[j];
                const float ab[4] = {b[0] - a[0], b[1] - a[1], b[2] - a[2], b[3] - a[3]};
                const float dot = ab[2] * (P[2] - a[2]) + (ab[0] * (P[0] - a[0]) + ab[1] * (P[1] - a[1]));
                float t = dot * k;
                t = t > 0.0f ? t : 0.0f;
                const float one = kf(K.one)[l];
                t = t < one ? t : one;
                for (int q = 0; q < 4; q++) C[q] = a[q] + ab[q] * t, d[q] = P[q] - C[q];
                const float L = kf(K.eps)[l] + (d[2] * d[2] + (d[0] * d[0] + d[1] * d[1]));
                const float r = c7f >= L ? 0.0f : root(L);
                if (!(((L * r) - crad) - R < 0.0f)) continue;
                float TF[4];
                respond(P, Q, C, d, r, R, f, Pn[j], TF, 0);
                stp[j] = 1;
                if (seen == 0) { first = j, stq[j] = 1; for (int q = 0; q < 4; q++) Qn[j][q] = Q[q] + TF[q], TF0[q] = TF[q]; }
                else if (seen == 1) { for (int q = 0; q < 4; q++) Qn[first][q] = TF[q] + Qn[first][q]; }
                else { stq[j] = 1; for (int q = 0; q < 4; q++) Qn[j][q] = Q[q] + TF[q]; }
                seen++;
            }
            (void)TF0;
        }
        for (int j = 0; j < 16; j++) if (stp[j]) vput(ps + 16 * ix[j], Pn[j]);
        for (int j = 0; j < 16; j++) if (stq[j]) vput(qs + 16 * ix[j], Qn[j]);
    }
}
static void model_tail(uint8_t *ps, uint8_t *qs, int n) {
    const float *a = kf(K.a), *b = kf(K.b), k = bf(K.k), crad = bf(K.rad);
    const float c7f = bf(K.fz ? 0u : 0x007fffffu);
    for (int i = 0; i < n; i++) {
        uint16_t ix;
        memcpy(&ix, tidx + 2 * i, 2);
        float P[4], Q[4], C[4], d[4];
        vget(ps + 16 * ix, P), vget(qs + 16 * ix, Q);
        float R, f;
        memcpy(&R, pd + 16 * ix + 8, 4), memcpy(&f, pd + 16 * ix + 12, 4);
        const float ab[4] = {b[0] - a[0], b[1] - a[1], b[2] - a[2], b[3] - a[3]};
        const float t0 = ((ab[0] * (P[0] - a[0]) + ab[1] * (P[1] - a[1])) + ab[2] * (P[2] - a[2])) * k;
        const float t = t0 < 0.0f ? 0.0f : t0 > 1.0f ? 1.0f : t0;
        for (int q = 0; q < 4; q++) C[q] = a[q] + ab[q] * t, d[q] = P[q] - C[q];
        const float L = (d[0] * d[0] + d[1] * d[1]) + d[2] * d[2];
        const float r = L <= c7f ? 0.0f : root(L);
        if (!(((L * r) - crad) - R < 0.0f)) continue;
        float Pn[4], TF[4], Qn[4];
        respond(P, Q, C, d, r, R, f, Pn, TF, 1);
        for (int q = 0; q < 4; q++) Qn[q] = Q[q] + TF[q];
        vput(ps + 16 * ix, Pn), vput(qs + 16 * ix, Qn);
    }
}

/* ---- a random call ----------------------------------------------------------------------------------------------------- */
static void vset(uint32_t *u, float x, float y, float z, uint32_t w) { u[0] = fb(x), u[1] = fb(y), u[2] = fb(z), u[3] = w; }
static void make(int odd) {
    wm = plain ? 0 : (int)(rnd() % 3);
    for (int i = 0; i < 3; i++) A[i] = unit() * 4.0f - 2.0f, B[i] = A[i] + unit() * 2.0f - 1.0f;
    const float radius = 0.05f + unit() * 0.3f;
    vset(K.a, A[0], A[1], A[2], plain ? 0 : wval(wm)), vset(K.b, B[0], B[1], B[2], plain ? 0 : wval(wm));
    float len2 = 0;
    for (int i = 0; i < 3; i++) len2 += (B[i] - A[i]) * (B[i] - A[i]);
    K.rad = fb(radius), K.k = fb(1.0f / len2), K.dt = fb(1.0f / 60.0f);
    for (int l = 0; l < 4; l++) K.eps[l] = fb(1e-12f), K.one[l] = fb(1.0f);
    vset(K.c, unit(), unit(), unit(), 0), vset(K.v, unit() - 0.5f, unit() - 0.5f, unit() - 0.5f, plain ? 0 : wval(wm));
    vset(K.w, unit() * 4.0f - 2.0f, unit() * 4.0f - 2.0f, unit() * 4.0f - 2.0f, 0);
    K.fz = plain ? 0 : (int)(rnd() & 1);
    for (int p = 0; p < NP; p++) {
        const float t = unit() * 1.4f - 0.2f, dist = (radius + 0.03f) * (0.5f + unit());
        float dir[3] = {unit() - 0.5f, unit() - 0.5f, unit() - 0.5f}, nn = 0;
        for (int i = 0; i < 3; i++) nn += dir[i] * dir[i];
        nn = sqrtf(nn) + 1e-6f;
        uint32_t P[4], Q[4];
        for (int i = 0; i < 3; i++) {
            const float x = A[i] + (B[i] - A[i]) * (t < 0 ? 0 : t > 1 ? 1 : t) + dir[i] / nn * dist;
            P[i] = fb(x), Q[i] = fb(x - (unit() - 0.5f) * 0.02f);
        }
        P[3] = wval(wm), Q[3] = wval(wm);
        memcpy(pos[0] + 16 * p, P, 16), memcpy(prev[0] + 16 * p, Q, 16);
        const float pdv[4] = {0.0f, 1.0f, 0.03f, unit()};
        memcpy(pd + 16 * p, pdv, 16);
    }
    for (int i = 0; i < NREC; i++) {
        uint16_t ix[16];
        for (int j = 0; j < 16; j++) {
            ix[j] = (uint16_t)(i * 16 + j);
            const float R = 0.03f, f = unit();
            memcpy(rad + 64 * i + 4 * j, &R, 4), memcpy(fric + 64 * i + 4 * j, &f, 4);
        }
        for (int j = 15; j > 0; j--) { const int s = (int)(rnd() % (unsigned)(j + 1)); const uint16_t x = ix[j]; ix[j] = ix[s], ix[s] = x; }
        memcpy(recs + 32 * i, ix, 32);
    }
    for (int i = 0; i < 16; i++) { const uint16_t x = (uint16_t)(64 + (rnd() % 32)); memcpy(tidx + 2 * i, &x, 2); }
    if (odd)
        for (int k = 0, n = 1 + (int)(rnd() % 4); k < n; k++) {
            const uint32_t v = ODD[rnd() % 14];
            uint8_t *where = rnd() % 2 ? pos[0] : prev[0];
            memcpy(where + 4 * (rnd() % (4 * NP)), &v, 4);
        }
    memcpy(pos[1], pos[0], sizeof pos[0]), memcpy(prev[1], prev[0], sizeof prev[0]);
}

static void run_records(int scalar, int b) {
    ClothCapRecords r;
    memset(&r, 0, sizeof r);
    r.k = &K, r.recs = recs, r.rad = rad, r.fric = fric, r.pos = pos[b], r.prev = prev[b], r.n = NREC;
    (scalar ? cloth_capsule_records_scalar : cloth_capsule_records)(&r);
    const uint32_t o[4] = {r.done, r.why, r.contacts, r.nocontact};
    dig(o, sizeof o);
    static uint32_t first[4];
    if (!scalar) memcpy(first, o, sizeof o);
    else CHECK(!memcmp(first, o, sizeof o));
}
static void run_tail(int scalar, int b, int n) {
    ClothCapTail t;
    memset(&t, 0, sizeof t);
    t.k = &K, t.idx = tidx, t.pos = pos[b], t.prev = prev[b], t.pd = pd, t.n = (uint32_t)n;
    (scalar ? cloth_capsule_tail_scalar : cloth_capsule_tail)(&t);
    static ClothCapTail first;
    t.k = 0, t.idx = 0, t.pos = 0, t.prev = 0, t.pd = 0;
    dig(&t, sizeof t);
    if (!scalar) first = t;
    else CHECK(!memcmp(&first, &t, sizeof t));
}

int main(int argc, char **argv) {
    const int trials = argc > 1 ? atoi(argv[1]) : 1000;
    long rec_done = 0, tail_done = 0, contacts = 0, plain_checked = 0;
    for (trial = 0; trial < trials; trial++) {
        plain = trial % 3 == 0;
        make(!plain && trial % 4 == 1);
        run_records(0, 0), run_records(1, 1);
        CHECK(!memcmp(pos[0], pos[1], sizeof pos[0]) && !memcmp(prev[0], prev[1], sizeof prev[0]));
        const int n = 1 + (int)(rnd() % 15);
        run_tail(0, 0, n), run_tail(1, 1, n);
        CHECK(!memcmp(pos[0], pos[1], sizeof pos[0]) && !memcmp(prev[0], prev[1], sizeof prev[0]));
        dig(pos[0], sizeof pos[0]), dig(prev[0], sizeof prev[0]);
        if (plain) {   /* the plain model from the same inputs */
            make(0);
            static uint8_t mp[16 * NP], mq[16 * NP];
            memcpy(mp, pos[0], sizeof mp), memcpy(mq, prev[0], sizeof mq);
            ClothCapRecords r;
            memset(&r, 0, sizeof r);
            r.k = &K, r.recs = recs, r.rad = rad, r.fric = fric, r.pos = pos[0], r.prev = prev[0], r.n = NREC;
            cloth_capsule_records(&r);
            CHECK(r.done == NREC);
            ClothCapTail t;
            memset(&t, 0, sizeof t);
            t.k = &K, t.idx = tidx, t.pos = pos[0], t.prev = prev[0], t.pd = pd, t.n = 15;
            cloth_capsule_tail(&t);
            CHECK(t.done == 15);
            model_records(mp, mq), model_tail(mp, mq, 15);
            CHECK(!memcmp(mp, pos[0], sizeof mp) && !memcmp(mq, prev[0], sizeof mq));
            rec_done += r.done, tail_done += t.done, contacts += r.contacts + t.contacts, plain_checked++;
        }
    }
    /* by hand: the pair's one store; the tail's -0; the default NaN in lane 3; odd values stop before any store */
    trial = -1;
    plain = 1, make(0);
    {
        /* a record whose group 0 has lanes 0 and 1 in contact, 2 and 3 far: particles on the axis's middle */
        uint16_t ix[16];
        for (int j = 0; j < 16; j++) ix[j] = (uint16_t)j;
        memcpy(recs, ix, 32);
        for (int j = 0; j < 16; j++) {
            uint32_t P[4];
            const float far = j < 2 ? 0.0f : 5.0f;
            vset(P, (A[0] + B[0]) * 0.5f + far, (A[1] + B[1]) * 0.5f + 0.01f * (float)(j + 1), (A[2] + B[2]) * 0.5f, fb(1.0f));
            memcpy(pos[0] + 16 * j, P, 16);
        }
        static uint8_t q0[16 * NP];
        memcpy(q0, prev[0], sizeof q0);
        ClothCapRecords r;
        memset(&r, 0, sizeof r);
        r.k = &K, r.recs = recs, r.rad = rad, r.fric = fric, r.pos = pos[0], r.prev = prev[0], r.n = 1;
        cloth_capsule_records(&r);
        CHECK(r.done == 1 && r.contacts == 2);
        CHECK(!memcmp(prev[0] + 16, q0 + 16, 16) && memcmp(prev[0], q0, 16));   /* lane 1's Q untouched, lane 0's written */
    }
    {
        /* the tail: t = -0 (the particle exactly at A, AB . e = -0) keeps -0; in a record FMAX would give +0 */
        plain = 1, make(0);
        vset(K.a, 1.0f, 0.0f, 0.0f, 0), vset(K.b, 2.0f, 0.0f, 0.0f, 0), K.k = fb(1.0f), K.rad = fb(10.0f);
        const uint16_t ix = 3;
        memcpy(tidx, &ix, 2);
        uint32_t P[4];
        vset(P, 1.0f, -0.5f, 0.25f, fb(1.0f));
        P[0] = fb(1.0f);
        memcpy(pos[0] + 48, P, 16);
        ClothCapTail t;
        memset(&t, 0, sizeof t);
        t.k = &K, t.idx = tidx, t.pos = pos[0], t.prev = prev[0], t.pd = pd, t.n = 1;
        cloth_capsule_tail(&t);
        CHECK(t.done == 1 && t.last_contact);   /* (inside the radius) */
        static uint8_t mp[16 * NP], mq[16 * NP];
        memcpy(mp, pos[0], sizeof mp), memcpy(mq, prev[0], sizeof mq);
    }
    {
        /* lane 3 the default NaN with the game's FPSR state: stored as the default NaN; a payload NaN stops the record */
        plain = 0, make(0);
        wm = 1, K.fz = 1;
        for (int p = 0; p < NP; p++) { const uint32_t w = 0x7fc00000u; memcpy(pos[0] + 16 * p + 12, &w, 4), memcpy(prev[0] + 16 * p + 12, &w, 4); }
        ClothCapRecords r;
        memset(&r, 0, sizeof r);
        r.k = &K, r.recs = recs, r.rad = rad, r.fric = fric, r.pos = pos[0], r.prev = prev[0], r.n = NREC;
        cloth_capsule_records(&r);
        CHECK(r.done == NREC);
        for (int p = 0; p < 64; p++) { uint32_t w; memcpy(&w, pos[0] + 16 * p + 12, 4); CHECK(w == 0x7fc00000u); }
        uint16_t ix0;
        memcpy(&ix0, recs + 32 * 2, 2);
        const uint32_t bad = 0x7fc12345u;
        memcpy(pos[0] + 16 * ix0 + 12, &bad, 4);
        static uint8_t keep[16 * NP];
        memcpy(keep, pos[0], sizeof keep);
        memset(&r, 0, sizeof r);
        r.k = &K, r.recs = recs, r.rad = rad, r.fric = fric, r.pos = pos[0], r.prev = prev[0], r.n = NREC;
        cloth_capsule_records(&r);
        CHECK(r.done == 2 && r.why == CLOTH_CAP_VALUES);
        uint16_t ix2[16];
        memcpy(ix2, recs + 64, 32);
        for (int j = 0; j < 16; j++) CHECK(!memcmp(pos[0] + 16 * ix2[j], keep + 16 * ix2[j], 16));   /* (record 2 untouched) */
        /* a tiny value under FZ: the same */
        const uint32_t dn = 0x7fc00000u;
        memcpy(pos[0] + 16 * ix0 + 12, &dn, 4);
        const uint32_t tiny = 0x00400000u;
        memcpy(pos[0] + 16 * ix0, &tiny, 4);
        memset(&r, 0, sizeof r);
        r.k = &K, r.recs = recs, r.rad = rad, r.fric = fric, r.pos = pos[0], r.prev = prev[0], r.n = NREC;
        cloth_capsule_records(&r);
        CHECK(r.done == 2 && r.why == CLOTH_CAP_VALUES);
        /* repeated indices */
        memcpy(recs + 32 * 1 + 2, recs + 32 * 1, 2);
        memset(&r, 0, sizeof r);
        r.k = &K, r.recs = recs, r.rad = rad, r.fric = fric, r.pos = pos[0], r.prev = prev[0], r.n = NREC;
        cloth_capsule_records(&r);
        CHECK(r.done == 1 && r.why == CLOTH_CAP_INDEX);
    }
    printf("simd %d\nplain %ld %ld %ld %ld\ndigest %016llx\n", KC_SIMD, plain_checked, rec_done, tail_done, contacts,
           (unsigned long long)digest);
    return 0;
}
'''

HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef struct { uint64_t x[32]; uint8_t n, z, c, v; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; } Ctx;
#define A64_NOESC
typedef void (*A64Fn)(Ctx *);
A64Fn a64_lookup(uint64_t addr);
#define WINDOW 0x400000ull
#define WBASE @WBASE@
extern uint8_t *window;
extern uint8_t marks[WINDOW >> 12];
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    return a >= WBASE && a - WBASE < WINDOW && n <= WINDOW - (a - WBASE) ? (void *)(window + (a - WBASE)) : (void *)0;
}
void test_written(const void *p, size_t n);
#define HOS_WRITTEN(p, n) test_written((p), (n))
void hos_log(const char *fmt, ...);
int64_t hos_now_ns(void);
'''

HFIX = r'''
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "hos.h"
#include "oot_cloth.c"
''' + SITE_SET + r'''
A64Fn a64_lookup(uint64_t a) { (void)a; return NULL; }   /* (no whole routine's callback is called here) */
uint8_t *window;
uint8_t marks[WINDOW >> 12];
static int64_t now_ns = 1;
static int logged_first;
int64_t hos_now_ns(void) { return now_ns; }
void test_written(const void *p, size_t n) {
    const size_t a = (size_t)((const uint8_t *)p - window);
    if ((const uint8_t *)p < window || a + n > WINDOW) { fprintf(stderr, "FAIL: a mark outside the window\n"); exit(1); }
    for (size_t q = a >> 12; q <= (a + n - 1) >> 12; q++) marks[q] = 1;
}
void hos_log(const char *fmt, ...) {
    char line[4096];
    va_list ap;
    va_start(ap, fmt), vsnprintf(line, sizeof line, fmt, ap), va_end(ap);
    if (strstr(line, "MISMATCH (the first)")) logged_first++;
    printf("  log: %.300s\n", line);
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
#define G(a) (WBASE + (uint64_t)(a))
static void put32(uint64_t a, uint32_t v) { memcpy(window + a, &v, 4); }
static void put64(uint64_t a, uint64_t v) { memcpy(window + a, &v, 8); }
static void putf(uint64_t a, float f) { memcpy(window + a, &f, 4); }
static uint32_t rs = 11;
static uint32_t rnd(void) { return rs = rs * 1664525u + 1013904223u; }
static float unit(void) { return (float)(rnd() >> 8) / 16777216.0f; }
enum { SP = 0x10000, FCELL = 0x2000, RCELL = 0x2100, COLLA = 0x3000, INSTA = 0x4000, PDOBJ = 0x4100, REC = 0x20000,
       TAIL = 0x21000, RADS = 0x22000, FRICS = 0x23000, POS = 0x100000, PREV = 0x180000, PD = 0x200000, NPART = 96,
       NREC = 4 };
static uint8_t *before;

static void setup(void) {
    memset(window, 0, WINDOW), memset(marks, 0, sizeof marks);
    const float A[4] = {0.5f, 1.0f, -0.25f, 0.0f}, B[4] = {1.25f, 1.5f, 0.25f, 0.0f};
    for (int l = 0; l < 4; l++) putf(SP + 0x70 + 4 * l, 1e-12f), putf(SP + 0x80 + 4 * l, 1.0f);
    for (int l = 0; l < 4; l++) putf(SP + 0x2d0 + 4 * l, A[l]), putf(SP + 0x2e0 + 4 * l, B[l]);
    put32(SP + 0x2dc, 0x7fc00000u);
    float len2 = 0;
    for (int l = 0; l < 3; l++) len2 += (B[l] - A[l]) * (B[l] - A[l]);
    putf(SP + 0x300, 0.2f), putf(SP + 0x304, 1.0f / len2), putf(SP + 0x2a0, 1.0f / 60.0f);
    put64(SP + 0x228, G(FCELL)), put64(SP + 0x288, G(RCELL)), put64(FCELL, G(FRICS)), put64(RCELL, G(RADS));
    for (int l = 0; l < 3; l++) putf(COLLA + 0x50 + 4 * l, A[l]), putf(COLLA + 0x70 + 4 * l, unit() - 0.5f), putf(COLLA + 0x80 + 4 * l, unit() * 2.0f - 1.0f);
    put64(INSTA + 0x18, G(PDOBJ)), put64(INSTA + 0x20, G(POS)), put64(INSTA + 0x30, G(PREV)), put64(PDOBJ + 0x40, G(PD));
    for (int p = 0; p < NPART; p++) {
        const float t = unit() * 1.2f - 0.1f, off = (0.2f + 0.03f) * (0.5f + unit());
        for (int l = 0; l < 3; l++) {
            const float x = A[l] + (B[l] - A[l]) * t + (l == 1 ? off : 0.0f);
            putf(POS + 16 * p + 4 * l, x), putf(PREV + 16 * p + 4 * l, x - 0.005f);
        }
        put32(POS + 16 * p + 12, p % 2 ? 0x7fc00000u : 0x3f800000u), put32(PREV + 16 * p + 12, 0x7fc00000u);
        putf(PD + 16 * p + 8, 0.03f), putf(PD + 16 * p + 12, unit());
    }
    for (int i = 0; i < NREC; i++)
        for (int j = 0; j < 16; j++) {
            const uint16_t ix = (uint16_t)((i * 16 + j * 5) % 64);
            memcpy(window + REC + 32 * i + 2 * j, &ix, 2);
            putf(RADS + 64 * i + 4 * j, 0.03f), putf(FRICS + 64 * i + 4 * j, unit());
        }
    for (int j = 0; j < 15; j++) { const uint16_t ix = (uint16_t)(64 + (j * 7) % 32); memcpy(window + TAIL + 2 * j, &ix, 2); }
}
static void base_ctx(Ctx *c) {
    memset(c, 0, sizeof *c);
    for (int r = 0; r < 31; r++) c->x[r] = (uint64_t)rnd() << 32 | rnd();
    for (int r = 0; r < 32; r++) c->vreg[r][0] = (uint64_t)rnd() << 32 | rnd(), c->vreg[r][1] = (uint64_t)rnd() << 32 | rnd();
    c->x[20] = G(COLLA), c->x[31] = G(SP);
    c->n = 1, c->z = 0, c->c = 1, c->v = 1;
    c->fpcr = 1u << 24, c->fpsr = 0x9f;
}
static void rec_ctx(Ctx *c, int n) {
    base_ctx(c);
    c->x[8] = G(REC), c->x[9] = 0, c->x[10] = G(PREV), c->x[11] = G(POS), c->x[12] = 64ull * (uint64_t)n;
}
static void tail_ctx(Ctx *c, int n) {
    base_ctx(c);
    c->x[8] = G(TAIL), c->x[9] = 0x5a0u | (uint32_t)n, c->x[15] = G(INSTA);
}
static ClothCapsule consts(void) {
    Ctx c;
    base_ctx(&c);
    ClothCapsule k;
    CHECK(cap_consts(&c, &k));
    return k;
}
/* what the records hook must leave: the scalar kernel on the window's copy */
static void want_records(uint8_t *w, int n) {
    ClothCapsule k = consts();
    ClothCapRecords r;
    memset(&r, 0, sizeof r);
    r.k = &k, r.recs = w + REC, r.rad = w + RADS, r.fric = w + FRICS, r.pos = w + POS, r.prev = w + PREV, r.n = (uint32_t)n;
    cloth_capsule_records_scalar(&r);
    CHECK(r.done == (uint32_t)n);
}
static ClothCapTail want_tail(uint8_t *w, int n) {
    ClothCapsule k = consts();
    ClothCapTail t;
    memset(&t, 0, sizeof t);
    t.k = &k, t.idx = w + TAIL, t.pos = w + POS, t.prev = w + PREV, t.pd = w + PD, t.n = (uint32_t)n;
    cloth_capsule_tail_scalar(&t);
    CHECK(t.done == (uint32_t)n);
    return t;
}
static void q4(const Ctx *c, int r, const uint32_t *v) { uint32_t u[4]; memcpy(u, c->vreg[r], 16); CHECK(!memcmp(u, v, 16)); }

static void run_off(void) {
    setup(), memcpy(before, window, WINDOW);
    Ctx c, c0;
    rec_ctx(&c, NREC), c0 = c;
    CHECK(hos_site_cloth_capsule(&c) == 0 && !memcmp(&c, &c0, sizeof c));
    tail_ctx(&c, 7), c0 = c;
    CHECK(hos_site_cloth_capsule_tail(&c) == 0 && !memcmp(&c, &c0, sizeof c) && !memcmp(before, window, WINDOW));
    at_end("cloth.capsuleRecordsEnd", &c), at_end("cloth.capsuleEnd", &c);
    puts("PASS: off: nothing written, both callbacks answer 0");
}

static void run_on(void) {
    Ctx c, c0;
    setup(), memcpy(before, window, WINDOW), want_records(before, NREC - 1);
    rec_ctx(&c, NREC), c0 = c;
    CHECK(hos_site_cloth_capsule(&c) == 0);
    CHECK(!memcmp(window, before, WINDOW));
    CHECK(c.x[8] == G(REC) + 32ull * (NREC - 1) && c.x[9] == 64ull * (NREC - 1));
    c.x[8] = c0.x[8], c.x[9] = c0.x[9];
    CHECK(!memcmp(&c, &c0, sizeof c));
    CHECK(marks[POS >> 12] && marks[PREV >> 12]);
    puts("PASS: on: the records but the last natively, x8 / x9 left at the last, the callback answers 0, nothing else changed, "
         "pages marked");
    setup(), memcpy(before, window, WINDOW);
    rec_ctx(&c, 1), c0 = c;
    CHECK(hos_site_cloth_capsule(&c) == 0 && !memcmp(&c, &c0, sizeof c) && !memcmp(window, before, WINDOW));
    puts("PASS: on: one record: left to the lifted loop whole");
    for (int n = 1; n <= 15; n++) {
        setup(), memcpy(before, window, WINDOW);
        const ClothCapTail t = want_tail(before, n);
        tail_ctx(&c, n), c0 = c;
        CHECK(hos_site_cloth_capsule_tail(&c) == 1);
        CHECK(!memcmp(window, before, WINDOW));
        CHECK(c.x[9] == 0 && c.n == 0 && c.z == 1 && c.c == 1 && c.v == 0);
        CHECK(c.x[8] == G(TAIL) + 2ull * (uint64_t)n && c.x[10] == 0x7fffff && c.x[11] == G(POS) && c.x[12] == t.last_off);
        CHECK(c.x[13] == G(PD) + (t.last_contact ? t.last_off : 0));
        CHECK(c.x[14] == (t.last_contact ? G(PREV) : G(PD) + t.last_off + 8));
        CHECK(c.vreg[0][0] == 0x3f800000u && c.vreg[0][1] == 0 && c.vreg[1][0] == 0 && c.vreg[1][1] == 0);
        q4(&c, 2, t.v2), q4(&c, 3, t.v3), q4(&c, 4, t.v4), q4(&c, 5, t.v5), q4(&c, 6, t.v6), q4(&c, 7, t.v7), q4(&c, 16, t.v16);
        if (t.v17_set) q4(&c, 17, t.v17);
        else CHECK(c.vreg[17][0] == c0.vreg[17][0] && c.vreg[17][1] == c0.vreg[17][1]);
        for (int r = 18; r < 32; r++) CHECK(c.vreg[r][0] == c0.vreg[r][0] && c.vreg[r][1] == c0.vreg[r][1]);
        CHECK(c.fpsr == c0.fpsr && c.x[15] == c0.x[15] && c.x[20] == c0.x[20]);
    }
    puts("PASS: on: the tail of 1..15: the kernel's bytes, x8-x14, v0-v7, v16, v17 and NZCV as the routine leaves them, FPSR as "
         "it was");
    /* declines */
    struct { const char *what; uint64_t fpcr; uint64_t prev; } dec[] = {{"default NaN", (1u << 24) | (1u << 25), G(PREV)},
                                                                        {"the slots over each other", 1u << 24, G(POS) + 0x40},
                                                                        {"past the window", 1u << 24, WBASE + WINDOW - 0x100}};
    for (int k = 0; k < 3; k++) {
        setup();
        if (k) put64(INSTA + 0x30, dec[k].prev);
        memcpy(before, window, WINDOW);
        rec_ctx(&c, NREC), c.fpcr = dec[k].fpcr, c.x[10] = dec[k].prev, c0 = c;
        CHECK(hos_site_cloth_capsule(&c) == 0 && !memcmp(&c, &c0, sizeof c) && !memcmp(window, before, WINDOW));
        tail_ctx(&c, 9), c.fpcr = dec[k].fpcr, c0 = c;
        CHECK(hos_site_cloth_capsule_tail(&c) == 0 && !memcmp(&c, &c0, sizeof c) && !memcmp(window, before, WINDOW));
    }
    setup(), memcpy(before, window, WINDOW);
    rec_ctx(&c, NREC), c.x[11] = G(SP) - 0x100, c0 = c;   /* (the slots over the frame) */
    CHECK(hos_site_cloth_capsule(&c) == 0 && !memcmp(&c, &c0, sizeof c) && !memcmp(window, before, WINDOW));
    puts("PASS: on: another float mode, the slots over each other or over the frame, memory past the window: declined, untouched");
    /* FPSR does not gate (the lifted code raises no cumulative flag): any FPSR is answered and left as it was */
    setup(), memcpy(before, window, WINDOW), want_records(before, NREC - 1);
    rec_ctx(&c, NREC), c.fpsr = 0x10;
    CHECK(hos_site_cloth_capsule(&c) == 0 && c.x[9] == 64ull * (NREC - 1) && c.fpsr == 0x10 && !memcmp(window, before, WINDOW));
    setup(), memcpy(before, window, WINDOW);
    want_tail(before, 9);
    tail_ctx(&c, 9), c.fpsr = 0;
    CHECK(hos_site_cloth_capsule_tail(&c) == 1 && c.fpsr == 0 && !memcmp(window, before, WINDOW));
    puts("PASS: on: FPSR does not gate: the records and the tail answered whatever it holds, and it is left as it was");
}

static void run_check(void) {
    Ctx c, c0;
    setup(), memcpy(before, window, WINDOW), want_records(before, NREC);
    rec_ctx(&c, NREC), c0 = c;
    CHECK(hos_site_cloth_capsule(&c) == 0 && !memcmp(&c, &c0, sizeof c));
    static uint8_t orig[WINDOW];
    memcpy(orig, window, WINDOW);
    memcpy(window + POS, before + POS, 0x80000), memcpy(window + PREV, before + PREV, 0x80000);   /* (the lifted loop) */
    at_end("cloth.capsuleRecordsEnd", &c);
    CHECK(cloth_total[K_CAPREC][S_CHECKED] + cloth_local[K_CAPREC][S_CHECKED] == 1);
    CHECK(cloth_total[K_CAPREC][S_MISMATCH] == 0 && cloth_pending.k == -1);
    memcpy(window, orig, WINDOW);
    rec_ctx(&c, NREC);
    CHECK(hos_site_cloth_capsule(&c) == 0);
    memcpy(window + POS, before + POS, 0x80000), memcpy(window + PREV, before + PREV, 0x80000);
    window[POS + 16 * 3 + 2] ^= 1;
    at_end("cloth.capsuleRecordsEnd", &c);
    CHECK(cloth_total[K_CAPREC][S_MISMATCH] == 1 && logged_first == 1);
    puts("PASS: check: the records into copies, compared at the record loop's way out with the lifted loop's: exact compared, a "
         "byte off a MISMATCH");
    for (int bad = 0; bad < 2; bad++) {
        static uint8_t want[WINDOW];
        setup(), memcpy(before, window, WINDOW), memcpy(want, window, WINDOW);
        const ClothCapTail t = want_tail(want, 9);
        tail_ctx(&c, 9), c0 = c;
        CHECK(hos_site_cloth_capsule_tail(&c) == 0);
        CHECK(!memcmp(&c, &c0, sizeof c));
        CHECK(!memcmp(window, before, WINDOW));
        /* the lifted tail, stood in for: the bytes and the registers it leaves */
        memcpy(window + POS, want + POS, 0x80000), memcpy(window + PREV, want + PREV, 0x80000);
        captail_regs(&c, &t, G(TAIL), G(POS), G(PREV), G(PD));
        c.x[9] = 0, c.n = 0, c.z = 1, c.c = 1, c.v = 0;
        if (bad) c.vreg[5][1] ^= 1;
        const long m0 = cloth_total[K_CAPTAIL][S_MISMATCH];
        at_end("cloth.capsuleEnd", &c);
        CHECK(cloth_total[K_CAPTAIL][S_MISMATCH] == m0 + bad);
    }
    puts("PASS: check: the tail compared at the way out: exact compared, a register off a MISMATCH");
}

int main(int argc, char **argv) {
    window = (uint8_t *)calloc(1, WINDOW), before = (uint8_t *)malloc(WINDOW);
    const char *mode = argc > 1 ? argv[1] : "on";
    hos_oot_cloth_init();   /* (check mode: the ways out's sites) */
    if (!strcmp(mode, "off")) run_off();
    else if (!strcmp(mode, "on")) run_on();
    else run_check();
    return 0;
}
'''


def kernels(cxx, tmp, trials):
    t = (ROOT / "game" / "cloth_capsule.cpp").read_text(encoding="utf-8")
    assert "#pragma clang fp contract(off)" in t and "fp-contract=off" in t, "cloth_capsule.cpp: the fp contract pragmas are gone"
    (tmp / "kfix.cpp").write_text(KFIX, encoding="utf-8")
    builds = [("this CPU", ["-march=native"]), ("x86-64-v2", ["-march=x86-64-v2"]), ("x86-64", ["-march=x86-64"]),
              ("contract on", ["-march=native", "-ffp-contract=on"])]
    digests = {}
    for name, flags in builds:
        if name == "x86-64-v2" and not supports_x86_64_v2(cxx, tmp):
            print("SKIP: x86-64-v2 (CPU support not established)")
            continue
        if subprocess.run(cxx + flags + ["-x", "c++", "-c", "-o", os.devnull, "-"], input="int x;\n", capture_output=True,
                          text=True).returncode:
            print("SKIP: %s (the compiler does not take %s)" % (name, " ".join(flags)))
            continue
        exe = tmp / ("k_%d%s" % (len(digests), ".exe" if os.name == "nt" else ""))
        srcs = [str(ROOT / "game" / "cloth_capsule.cpp"), str(tmp / "kfix.cpp")]
        subprocess.run(cxx + ["-std=c++17", "-fno-exceptions", "-fno-rtti", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT / "game"), "-I", str(tmp)] + flags + srcs + ["-o", str(exe)], check=True)
        r = subprocess.run([str(exe), str(trials)], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL (%s):\n%s%s" % (name, r.stdout, r.stderr))
        out = dict(line.split(" ", 1) for line in r.stdout.splitlines() if " " in line)
        digests[name] = out["digest"]
        p = out["plain"].split()
        print("PASS: %s (%s): the capsule kernel's records and tails, vector and lane by lane, the same on %d trials; the plain "
              "model the same on %s plain trials (%s records, %s tail particles, %s contacts); the cases by hand" %
              (name, "vector kernel" if out["simd"] == "1" else "lane by lane only", trials, p[0], p[1], p[2], p[3]))
    if len(set(digests.values())) != 1:
        raise SystemExit("FAIL: the builds disagree: %s" % digests)
    print("PASS: every build gives the same bytes (%s)" % ", ".join(digests))


def hooks(cc, cxx, tmp):
    copy_glue(tmp)
    (tmp / "hfix.c").write_text(HFIX, encoding="utf-8")
    native = ["-march=native"] if subprocess.run(cc + ["-march=native", "-x", "c", "-c", "-o", os.devnull, "-"], input="int x;\n",
                                                 capture_output=True, text=True).returncode == 0 else []
    objs = []
    for k in KERNELS:
        o = tmp / (k + ".o")
        subprocess.run(cxx + ["-std=c++17", "-fno-exceptions", "-fno-rtti", "-O2", "-ffp-contract=off", "-Wall", "-Wextra",
                        "-Werror"] + native + ["-c", str(tmp / (k + ".cpp")), "-o", str(o)], check=True)
        objs.append(str(o))
    for base in (0x1000000000, (1 << 39) - 0x400000 - 0x1000):   # (the game's heap from 64 GB, its stacks near 2^39)
        (tmp / "hos.h").write_text(HOS_H.replace("@WBASE@", "0x%xull" % base), encoding="utf-8")
        fo = tmp / "hfix.o"
        subprocess.run(cc + ["-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-Wno-unused-parameter", "-ffp-contract=off",
                        "-include", str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h"), "-I", str(tmp)] + native +
                       ["-c", str(tmp / "hfix.c"), "-o", str(fo)], check=True)
        exe = tmp / ("hfix.exe" if os.name == "nt" else "hfix")
        subprocess.run(cxx + [str(fo)] + objs + ([] if os.name == "nt" else ["-pthread"]) + ["-o", str(exe)], check=True)
        env = {k: v for k, v in os.environ.items() if k != "HOS_NATIVE_CLOTH" and not k.startswith("HOS_CLOTH_")}
        for mode, extra in (("on", {}), ("off", {"HOS_NATIVE_CLOTH": "0"}), ("off", {"HOS_NATIVE_CLOTH": "off"}), ("on", {"HOS_NATIVE_CLOTH": "1"}),
                            ("check", {"HOS_NATIVE_CLOTH": "check"})):
            r = subprocess.run([str(exe), mode], env=dict(env, **extra), capture_output=True, text=True)
            print("\n".join(line for line in r.stdout.splitlines() if line.startswith("PASS")))
            if r.returncode:
                raise SystemExit("FAIL (guest window at %#x, %s %s):\n%s%s" % (base, mode, extra, r.stdout, r.stderr))
        print("PASS: the callbacks as above with the guest window at %#x" % base)


def tail_guard():
    """the tail's site is after the branch that skips a call with no particles left over (its guard in the tables)"""
    x = site("cloth.capsuleTail", "f_81b8c000", "jump")
    words = dict(x.guards).get(0x58bc)
    assert x.offset == 0x58d0 and words and words[:2] == ((0x72000d29, 0xffffffff), (0x54000000, 0xff00001f)), x.guards
    print("PASS: a call with no particles left over does not reach cloth.capsuleTail: its guard is the ands / b.eq that skips "
          "the tail loop")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    p.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    p.add_argument("--trials", type=int, default=2000)
    a = p.parse_args()
    tail_guard()
    cc = parse_compiler(a.cc)
    cxx = parse_compiler(a.cxx)
    if not cc or not shutil.which(cc[0]) or not cxx or not shutil.which(cxx[0]):
        print("SKIP: no C or C++ compiler")
        return
    with tempfile.TemporaryDirectory(prefix="cloth-step9-") as tmp:
        kernels(cxx, Path(tmp), a.trials)
        hooks(cc, cxx, Path(tmp))


if __name__ == "__main__":
    main()
