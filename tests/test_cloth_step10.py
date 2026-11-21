"""HOS_NATIVE_CLOTH's step 10: a batch kernel's last record with its exit state (host/cloth_lastrec.cpp and its tables,
for the capsule f_81b8c000 and the sphere f_81c1a240, mode 0), and the hooks in host/oot_cloth.c that use it. The tables
are made from the game's image (nx2/cloth_gen.py, as a build makes them: tests/cloth_tables.py says where the image is
looked for); without an image the test says SKIP.

- The evaluator, vector (SSE4.1 where the compiler targets it) and lane by lane, on random records of both routines (odd
  values anywhere, FZ on and off, contacts by geometry): the same answer, the same stores, frame words and registers.
  By hand: repeated indices, a NaN with a payload, a tiny value under FZ and a jump table that does not match stop the
  record before anything is written; a record that is not the last (regs 0) writes no register and only the sticky frame
  words (the sphere's case 15). Built
  four ways (this CPU, x86-64-v2, x86-64 = lane by lane only, -ffp-contract=on): one digest.
- The hooks (host/oot_cloth.c as it is, over a guest window at 64 GB and again just below 2^39, the image's jump tables and
  mask constant at their addresses):
  - capsule, on: every record done (the kernel's, then the last by the tables), the hook answers 1 with x8 / x9 past the
    records, NZCV of cmp x12, x9 and the registers and frame words the tables give; the last record's indices repeating:
    the records but the last, x8 / x9 at the last, the hook answers 0;
  - capsule, check: nothing written; compared at the tail's head with what stands in for the lifted loop (exact: no
    MISMATCH; a frame byte off, a register off: a MISMATCH);
  - sphere, on: every record by the tables, the hook answers 1 with the state at the loop's way out; check: the same
    compare at the tail's head; off: nothing;
  - HOS_CLOTH_COUNTS=1: every record done natively counted as the lifted lines count them.

python -I -B tests/test_cloth_step10.py [--cc gcc] [--cxx c++]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from compiler_command import parse_compiler  # noqa: E402
import cloth_tables  # noqa: E402  (the tables nx2/cloth_gen.py makes from the game's image, into the test's folder)

RUN_ALL_ARGS = ["--cc", "{cc}", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
KERNELS = ("cloth_bend", "cloth_link", "cloth_bend_link", "cloth_anchor", "cloth_tether", "cloth_aabb", "cloth_cull",
           "cloth_matrices", "cloth_verlet", "cloth_capsule", "cloth_lastrec", "cloth_skin", "cloth_bones")

# the guest memory both fixtures use: data (WBASE, 4 MB) and the image's corner with the mask and the jump tables
MEM = r'''
#define IMG 0x83e40000ull
#define IMG_N 0x80000ull
static uint8_t *window, *image;
static void *gmem(uint64_t a, uint64_t n) {
    if (a >= WBASE && a - WBASE < WINDOW && n <= WINDOW - (a - WBASE)) return window + (a - WBASE);
    if (a >= IMG && a - IMG < IMG_N && n <= IMG_N - (a - IMG)) return image + (a - IMG);
    return 0;
}
/* the image's mask constant (read from the image when the test runs) and both routines' jump tables, from the tables'
   own targets */
static void image_fill(void) {
    const uint32_t m[4] = @MASK@;
    memcpy(image + 0xbc0, m, 16);
    const ClothLrProg *ps[2] = {&cloth_lr_81b8c000, &cloth_lr_81c1a240};
    for (int k = 0; k < 2; k++)
        for (int g = 0; g < 4; g++)
            for (int e = 0; e < 15; e++) {
                const uint16_t v = (uint16_t)((ps[k]->ctrl->target[g][e] - ps[k]->ctrl->base[g]) / 4);
                memcpy(image + (ps[k]->ctrl->table[g] - IMG) + 2 * e, &v, 2);
            }
}
'''

KFIX = r'''
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cloth_lastrec.h"
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif
#define WBASE 0x1000000000ull
#define WINDOW 0x100000ull
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (trial %d)\n", __LINE__, #x, trial); exit(1); } } while (0)
static int trial;
''' + MEM + r'''
static uint64_t rs = 0x2545f4914f6cdd1dull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }
static float unit(void) { return (float)(rnd() & 0xffffff) / 16777216.0f; }
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static uint64_t digest = 1469598103934665603ull;
static void dig(const void *p, size_t n) { for (size_t i = 0; i < n; i++) digest = (digest ^ ((const uint8_t *)p)[i]) * 1099511628211ull; }
static const uint32_t ODD[] = {0x7fc00000u, 0xffc00000u, 0x7fc12345u, 0x7f800001u, 0x7f800000u, 0xff800000u, 0x00000001u,
                               0x807fffffu, 0x00800000u, 0x80000000u, 0x00000000u, 0x7f7fffffu, 0x5f800000u, 0x1f000000u};
enum { POS = 0x10000, PREV = 0x20000, COLL = 0x30000, CELL = 0x31000, NP = 64 };
static uint8_t frame[2][0x400], slots[2][0x40000];
static uint8_t idx[32], rad[64], fric[64];
static uint64_t xr[32];
static int odd_rate;
static uint32_t val(float lo, float hi) { return odd_rate && rnd() % odd_rate == 0 ? ODD[rnd() % 14] : fb(lo + (hi - lo) * unit()); }
static void put(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void setup(const ClothLrProg *p, int capsule) {
    memset(window, 0, WINDOW);
    for (uint32_t o = 0; o < p->frame; o += 4) put(frame[0] + o, val(-1.0f, 1.0f));
    for (int l = 0; l < 4; l++) put(frame[0] + p->lane_off[0] + 4 * l, rnd() % 4 ? 0x33800000u : val(0, 1e-6f));
    if (p->lane_off[1]) for (int l = 0; l < 4; l++) put(frame[0] + p->lane_off[1] + 4 * l, fb(1.0f));
    float A[3], B[3], len2 = 0;
    for (int l = 0; l < 3; l++) A[l] = unit() * 2 - 1, B[l] = A[l] + unit() - 0.5f, len2 += (B[l] - A[l]) * (B[l] - A[l]);
    if (capsule) {
        for (int l = 0; l < 3; l++) put(frame[0] + 0x2d0 + 4 * l, fb(A[l])), put(frame[0] + 0x2e0 + 4 * l, fb(B[l]));
        put(frame[0] + 0x300, fb(0.3f)), put(frame[0] + 0x304, fb(1.0f / len2));
    } else {
        for (int l = 0; l < 3; l++) put(frame[0] + 0x1c0 + 4 * l, fb(A[l]));
    }
    const uint64_t fcell = WBASE + CELL;
    memcpy(frame[0] + (capsule ? 0x228 : 0x148), &fcell, 8), memcpy(frame[0] + (capsule ? 0x288 : 0x178), &fcell, 8);
    const uint64_t fptr = WBASE + CELL + 0x100;
    memcpy(window + CELL, &fptr, 8);
    for (int o = 0x50; o < 0x90; o += 4) put(window + COLL + o, val(-1.0f, 1.0f));
    for (int s = 0; s < NP; s++)
        for (int l = 0; l < 4; l++) {
            const float t = unit() * 1.2f - 0.1f;
            const float x = l < 3 ? A[l] + (B[l] - A[l]) * t + (unit() - 0.5f) * 0.9f : 0.0f;
            put(slots[0] + POS + 16 * s + 4 * l, l == 3 ? (rnd() % 3 ? 0x7fc00000u : val(-50, 50)) : odd_rate && rnd() % (4 * odd_rate) == 0 ? ODD[rnd() % 14] : fb(x));
            put(slots[0] + PREV + 16 * s + 4 * l, l == 3 ? 0x7fc00000u : fb(x - 0.01f * (unit() - 0.5f)));
        }
    uint16_t perm[NP];
    for (int s = 0; s < NP; s++) perm[s] = (uint16_t)s;
    for (int s = NP - 1; s > 0; s--) { const int j = (int)(rnd() % (uint32_t)(s + 1)); const uint16_t q = perm[s]; perm[s] = perm[j], perm[j] = q; }
    memcpy(idx, perm, 32);
    for (int j = 0; j < 16; j++) put(rad + 4 * j, val(0.01f, 0.4f)), put(fric + 4 * j, val(0, 1));
    for (int r = 0; r < 32; r++) xr[r] = (uint64_t)rnd() << 32 | rnd();
    xr[10] = WBASE + PREV, xr[11] = WBASE + POS, xr[16] = IMG, xr[17] = cloth_lr_81b8c000.ctrl->table[0], xr[20] = WBASE + COLL;
    xr[15] = cloth_lr_81b8c000.ctrl->table[1];   /* (the capsule's loop invariants: the mask's page, groups 0 and 1's tables) */
}
static void lr_init(ClothLr *L, const ClothLrProg *p, int k, int fz, int regs) {
    memset(L, 0, sizeof *L);
    L->p = p, L->fz = fz, L->x = xr, L->frame = frame[k], L->idx = idx, L->rad = rad, L->fric = fric;
    L->pos = slots[k] + POS, L->prev = slots[k] + PREV, L->gpos = WBASE + POS, L->gprev = WBASE + PREV, L->span = 16 * NP;
    L->mem = gmem, L->regs = regs;
}
static long done_n, contacts, why_n[5];
static void one(const ClothLrProg *p, int capsule, int fz) {
    setup(p, capsule);
    memcpy(frame[1], frame[0], sizeof frame[0]), memcpy(slots[1], slots[0], sizeof slots[0]);
    /* (the window's copies of the collidable are the same for both: read only) */
    ClothLr a, b;
    lr_init(&a, p, 0, fz, 1), lr_init(&b, p, 1, fz, 1);
    const int ra = cloth_lastrec(&a), rb = cloth_lastrec_scalar(&b);
    CHECK(ra == rb && a.why == b.why);
    CHECK(!memcmp(frame[0], frame[1], sizeof frame[0]) && !memcmp(slots[0], slots[1], sizeof slots[0]));
    if (ra) {
        CHECK(a.contact == b.contact && a.xset == b.xset && a.vset == b.vset);
        CHECK(!memcmp(a.xo, b.xo, sizeof a.xo) && !memcmp(a.vo, b.vo, sizeof a.vo));
        done_n++, contacts += __builtin_popcount(a.contact);
        dig(a.xo, sizeof a.xo), dig(a.vo, sizeof a.vo), dig(&a.contact, 2);
    }
    why_n[a.why]++;
    dig(&ra, sizeof ra), dig(frame[0], p->frame), dig(slots[0] + POS, 16 * NP), dig(slots[0] + PREV, 16 * NP);
}
int main(int argc, char **argv) {
    const int trials = argc > 1 ? atoi(argv[1]) : 2000;
    window = (uint8_t *)calloc(1, WINDOW), image = (uint8_t *)calloc(1, IMG_N);
    image_fill();
    const ClothLrProg *ps[2] = {&cloth_lr_81b8c000, &cloth_lr_81c1a240};
    for (trial = 0; trial < trials; trial++) {
        odd_rate = trial % 3 == 0 ? 0 : trial % 3 == 1 ? 50 : 8;
        one(ps[trial & 1], !(trial & 1), (trial >> 1) & 1);
    }
    /* by hand: each stop writes nothing */
    for (int k = 0; k < 2; k++) {
        const ClothLrProg *p = ps[k];
        for (int c = 0; c < 4; c++) {
            for (int tries = 0;; tries++) {   /* (a record with a contact, done) */
                odd_rate = 0, setup(p, !k);
                ClothLr L;
                lr_init(&L, p, 0, 1, 1);
                memcpy(frame[1], frame[0], sizeof frame[0]), memcpy(slots[1], slots[0], sizeof slots[0]);
                if (cloth_lastrec(&L) && L.contact) break;
                if (tries >= 1000) {
                    fprintf(stderr, "FAIL: no record with a contact (routine %d, last why %u; random: %ld done, %ld contacts, "
                            "stops %ld %ld %ld %ld)\n", k, L.why, done_n, contacts, why_n[1], why_n[2], why_n[3], why_n[4]);
                    exit(1);
                }
            }
            memcpy(frame[0], frame[1], sizeof frame[0]), memcpy(slots[0], slots[1], sizeof slots[0]);
            uint16_t ix[16];
            memcpy(ix, idx, 32);
            if (c == 0) memcpy(idx + 6, idx + 2, 2);                                       /* repeated indices */
            if (c == 1) put(slots[0] + POS + 16 * ix[5] + 4, 0x7fc12345u);                  /* a payload NaN */
            if (c == 2) put(slots[0] + POS + 16 * ix[9] + 8, 0x00400000u);                  /* tiny under FZ */
            if (c == 3) { const ClothLrCtrl *ct = p->ctrl; for (int g = 0; g < 4; g++) memset(image + (ct->table[g] - IMG), 0x7f, 30); }
            memcpy(frame[1], frame[0], sizeof frame[0]), memcpy(slots[1], slots[0], sizeof slots[0]);
            ClothLr L;
            lr_init(&L, p, 0, 1, 1);
            CHECK(!cloth_lastrec(&L));
            CHECK(L.why == (c == 0 ? CLOTH_LR_INDEX : c == 3 ? CLOTH_LR_BRANCH : CLOTH_LR_VALUES));
            CHECK(!memcmp(frame[0], frame[1], sizeof frame[0]) && !memcmp(slots[0], slots[1], sizeof slots[0]));
            if (c == 3) image_fill();
        }
        /* regs 0: the stores alone */
        odd_rate = 0, setup(p, !k);
        memcpy(frame[1], frame[0], sizeof frame[0]);
        ClothLr L;
        lr_init(&L, p, 0, 1, 0);
        if (cloth_lastrec(&L)) {   /* (only the sticky frame words: those a case writes and the header does not) */
            CHECK(!L.xset && !L.vset);
            for (uint32_t o = 0; o < p->frame; o += 4) {
                if (!memcmp(frame[0] + o, frame[1] + o, 4)) continue;
                int sticky = 0;
                for (int t = 1; t < 65; t++)
                    for (int l = p->tab[t].loc_lo; l < p->tab[t].loc_hi; l++)
                        sticky |= p->loc[l].dest == 256 + o / 4 && (p->loc[l].pf & 2);
                CHECK(sticky);
            }
        }
    }
    printf("simd %d\ndone %ld %ld %ld %ld %ld %ld\ndigest %016llx\n", KC_SIMD_ON, done_n, contacts, why_n[1], why_n[2], why_n[3],
           why_n[4], (unsigned long long)digest);
    return 0;
}
'''

HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef struct { uint64_t x[32]; uint8_t n, z, c, v; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; } Ctx;
typedef void (*A64Fn)(Ctx *);
#define WINDOW 0x400000ull
#define WBASE @WBASE@
#define IMG 0x83e40000ull
#define IMG_N 0x80000ull
extern uint8_t *window, *image;
extern uint8_t marks[WINDOW >> 12];
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a >= WBASE && a - WBASE < WINDOW && n <= WINDOW - (a - WBASE)) return window + (a - WBASE);
    if (a >= IMG && a - IMG < IMG_N && n <= IMG_N - (a - IMG)) return image + (a - IMG);
    return 0;
}
void test_written(const void *p, size_t n);
#define HOS_WRITTEN(p, n) test_written((p), (n))
void hos_log(const char *fmt, ...);
int64_t hos_now_ns(void);
@GATE@
'''

HFIX = r'''
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "hos.h"
#include "oot_cloth.c"
uint8_t *window, *image;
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
enum { SP = 0x10000, FCELL = 0x2000, RCELL = 0x2100, COLLA = 0x3000, LIST = 0x3800, INSTA = 0x4000, REC = 0x20000,
       RADS = 0x22000, FRICS = 0x23000, POS = 0x100000, PREV = 0x180000, NPART = 96, NREC = 4 };
static uint8_t *before;
static int sph;   /* the routine: 0 the capsule, 1 the sphere */
static const ClothLrProg *prog(void) { return sph ? &cloth_lr_81c1a240 : &cloth_lr_81b8c000; }
''' + MEM.split('static uint8_t *window, *image;')[1].replace('static void *gmem', 'static void *gmem_unused') + r'''
static void setup(void) {
    memset(window, 0, WINDOW), memset(marks, 0, sizeof marks), memset(image, 0, IMG_N);
    image_fill();
    const float A[4] = {0.5f, 1.0f, -0.25f, 0.0f}, B[4] = {1.25f, 1.5f, 0.25f, 0.0f};
    const ClothLrProg *p = prog();
    for (uint32_t o = 0; o < p->frame; o += 4) putf(SP + o, unit() - 0.5f);
    for (int l = 0; l < 4; l++) putf(SP + p->lane_off[0] + 4 * l, 1e-12f);
    if (p->lane_off[1]) for (int l = 0; l < 4; l++) putf(SP + p->lane_off[1] + 4 * l, 1.0f);
    float len2 = 0;
    for (int l = 0; l < 3; l++) len2 += (B[l] - A[l]) * (B[l] - A[l]);
    if (!sph) {
        for (int l = 0; l < 4; l++) putf(SP + 0x2d0 + 4 * l, A[l]), putf(SP + 0x2e0 + 4 * l, B[l]);
        put32(SP + 0x2dc, 0x7fc00000u);
        putf(SP + 0x300, 0.2f), putf(SP + 0x304, 1.0f / len2), putf(SP + 0x2a0, 1.0f / 60.0f);
        put64(SP + 0x228, G(FCELL)), put64(SP + 0x288, G(RCELL));
        put64(SP + 0x38, G(LIST)), put64(SP + 0x40, G(INSTA));
    } else {
        for (int l = 0; l < 3; l++) putf(SP + 0x1c0 + 4 * l, A[l]);
        putf(SP + 0x1cc, 0.4f), putf(SP + 0x1d0, 0.4f), putf(SP + 0x190, 1.0f / 60.0f);
        put64(SP + 0x148, G(FCELL)), put64(SP + 0x178, G(RCELL));
        put64(SP + 0x40, G(LIST)), put64(SP + 0x48, G(INSTA));
    }
    put32(LIST + 8, 0x45);
    put64(FCELL, G(FRICS)), put64(RCELL, G(RADS));
    for (int l = 0; l < 3; l++) putf(COLLA + 0x50 + 4 * l, A[l]), putf(COLLA + 0x70 + 4 * l, unit() - 0.5f), putf(COLLA + 0x80 + 4 * l, unit() * 2.0f - 1.0f);
    for (int p2 = 0; p2 < NPART; p2++) {
        const float t = unit() * 1.2f - 0.1f, off = (0.2f + 0.03f) * (0.5f + unit());
        for (int l = 0; l < 3; l++) {
            const float x = A[l] + (B[l] - A[l]) * t * (sph ? 0.0f : 1.0f) + (l == 1 ? off : 0.0f);
            putf(POS + 16 * p2 + 4 * l, x), putf(PREV + 16 * p2 + 4 * l, x - 0.005f);
        }
        put32(POS + 16 * p2 + 12, p2 % 2 ? 0x7fc00000u : 0x3f800000u), put32(PREV + 16 * p2 + 12, 0x7fc00000u);
    }
    for (int i = 0; i < NREC; i++)
        for (int j = 0; j < 16; j++) {
            const uint16_t ix = (uint16_t)((i * 16 + j * 5) % 64);
            memcpy(window + REC + 32 * i + 2 * j, &ix, 2);
            putf(RADS + 64 * i + 4 * j, 0.03f), putf(FRICS + 64 * i + 4 * j, unit());
        }
}
static void rec_ctx(Ctx *c, int n) {
    memset(c, 0, sizeof *c);
    for (int r = 0; r < 31; r++) c->x[r] = (uint64_t)rnd() << 32 | rnd();
    for (int r = 0; r < 32; r++) c->vreg[r][0] = (uint64_t)rnd() << 32 | rnd(), c->vreg[r][1] = (uint64_t)rnd() << 32 | rnd();
    c->x[20] = G(COLLA), c->x[31] = G(SP), c->x[16] = IMG, c->x[17] = cloth_lr_81b8c000.ctrl->table[0],
        c->x[15] = cloth_lr_81b8c000.ctrl->table[1];
    c->n = 1, c->z = 0, c->c = 1, c->v = 1;
    c->fpcr = 1u << 24, c->fpsr = 0x9f;
    c->x[8] = G(REC), c->x[9] = 0, c->x[10] = G(PREV), c->x[11] = G(POS), c->x[12] = 64ull * (uint64_t)n;
}
static void *tmem(uint64_t a, uint64_t n) { return hos_guest_range(a, n); }
/* what the records hook must leave, made on a copy of the window (w) and the context (o): the capsule's kernel for the
   records but the last, then the tables (lane by lane) for the last; the sphere's every record by the tables */
static void want(uint8_t *w, int n, Ctx *o) {
    uint8_t *keep = (uint8_t *)malloc(WINDOW);
    memcpy(keep, window, WINDOW), memcpy(window, w, WINDOW);   /* (the evaluator's other reads through hos_guest_range) */
    int first = 0;
    if (!sph) {
        Ctx t = *o;
        ClothCapsule k;
        CHECK(cap_consts(&t, &k));
        ClothCapRecords r;
        memset(&r, 0, sizeof r);
        r.k = &k, r.recs = window + REC, r.rad = window + RADS, r.fric = window + FRICS, r.pos = window + POS, r.prev = window + PREV;
        r.n = (uint32_t)(n - 1);
        cloth_capsule_records_scalar(&r);
        CHECK(r.done == (uint32_t)(n - 1));
        first = n - 1;
    }
    uint64_t xr[32];
    memcpy(xr, o->x, sizeof xr);
    ClothLr L;
    for (int i = first; i < n; i++) {
        memset(&L, 0, sizeof L);
        xr[8] = G(REC) + 32ull * i, xr[9] = 64ull * i;
        L.p = prog(), L.fz = 1, L.x = xr, L.frame = window + SP, L.idx = window + REC + 32 * i, L.rad = window + RADS + 64 * i;
        L.fric = window + FRICS + 64 * i, L.pos = window + POS, L.prev = window + PREV, L.gpos = G(POS), L.gprev = G(PREV);
        L.span = 16 * 64, L.mem = tmem, L.regs = i == n - 1;
        CHECK(cloth_lastrec_scalar(&L));
    }
    for (int q = 0; q < 31; q++)
        if (L.xset >> q & 1) o->x[q] = L.xo[q];
    for (int q = 0; q < 32; q++)
        if (L.vset >> q & 1) memcpy(o->vreg[q], L.vo[q], 16);
    o->x[8] = G(REC) + 32ull * n, o->x[9] = 64ull * n, o->n = 0, o->z = 1, o->c = 1, o->v = 0;
    memcpy(w, window, WINDOW), memcpy(window, keep, WINDOW);
    free(keep);
}
static int hook(Ctx *c) { return sph ? hos_cloth_81c1a240(c) : hos_cloth_81b8c000(c); }
static void tail_head(Ctx *c) {   /* (the lifted block at the loop's way out, then the tail's head) */
    const uint64_t lst = sph ? 0x40 : 0x38;
    uint64_t lp, ins;
    memcpy(&lp, window + SP + lst, 8), memcpy(&ins, window + SP + lst + 8, 8);
    uint32_t cnt;
    memcpy(&cnt, window + (lp - WBASE) + 8, 4);
    c->x[9] = cnt, c->x[15] = ins;
    if (sph) hos_cloth_81c1a240_tail(c);
    else hos_cloth_81b8c000_tail(c);
}

static void run_off(void) {
    for (sph = 0; sph < 2; sph++) {
        setup(), memcpy(before, window, WINDOW);
        Ctx c, c0;
        rec_ctx(&c, NREC), c0 = c;
        CHECK(hook(&c) == 0 && !memcmp(&c, &c0, sizeof c) && !memcmp(before, window, WINDOW));
    }
    puts("PASS: off: both hooks answer 0, nothing written");
}

static void run_on(void) {
    for (sph = 0; sph < 2; sph++) {
        for (int n = 1; n <= NREC; n++) {
            Ctx c, w;
            setup(), memcpy(before, window, WINDOW);
            rec_ctx(&c, n), w = c;
            want(before, n, &w);
            CHECK(hook(&c) == 1);
            CHECK(!memcmp(window, before, WINDOW));
            CHECK(!memcmp(&c, &w, sizeof c));
            CHECK(marks[POS >> 12] && marks[PREV >> 12] && marks[SP >> 12]);
        }
        printf("PASS: on: %s: every record of 1..%d, the hook answers 1 with the slots, the frame and every register the "
               "tables give at the loop's way out\n", sph ? "sphere" : "capsule", NREC);
    }
    sph = 0;
    {   /* the capsule's last record not proven: its indices repeat */
        Ctx c, c0;
        setup();
        memcpy(window + REC + 32 * (NREC - 1) + 2, window + REC + 32 * (NREC - 1), 2);
        memcpy(before, window, WINDOW);
        rec_ctx(&c, NREC), c0 = c;
        CHECK(hook(&c) == 0);
        CHECK(c.x[8] == G(REC) + 32ull * (NREC - 1) && c.x[9] == 64ull * (NREC - 1));
        c.x[8] = c0.x[8], c.x[9] = c0.x[9];
        CHECK(!memcmp(&c, &c0, sizeof c));
        puts("PASS: on: capsule: the last record's indices repeat: the records but the last, x8 / x9 at the last, answer 0");
    }
    for (sph = 0; sph < 2; sph++) {   /* declines */
        Ctx c, c0;
        setup(), memcpy(before, window, WINDOW);
        rec_ctx(&c, NREC), c.fpsr = 0x10, c0 = c;
        CHECK(hook(&c) == 0 && !memcmp(&c, &c0, sizeof c) && !memcmp(window, before, WINDOW));
        rec_ctx(&c, NREC), c.x[10] = G(POS) + 0x40, c0 = c;
        CHECK(hook(&c) == 0 && !memcmp(&c, &c0, sizeof c) && !memcmp(window, before, WINDOW));
        rec_ctx(&c, NREC), c.x[11] = G(SP) - 0x100, c0 = c;   /* (the slots over the frame) */
        CHECK(hook(&c) == 0 && !memcmp(&c, &c0, sizeof c) && !memcmp(window, before, WINDOW));
    }
    puts("PASS: on: another float state, the slots over each other or over the frame: declined, untouched");
}

static void run_check(void) {
    for (sph = 0; sph < 2; sph++)
        for (int bad = 0; bad < 3; bad++) {
            Ctx c, c0, w;
            setup(), memcpy(before, window, WINDOW);
            rec_ctx(&c, NREC), c0 = c, w = c;
            want(before, NREC, &w);
            CHECK(hook(&c) == 0 && !memcmp(&c, &c0, sizeof c));
            /* the lifted loop, stood in for: the bytes and the registers it leaves */
            static uint8_t orig[WINDOW];
            memcpy(orig, window, WINDOW);
            memcpy(window, before, WINDOW);
            if (bad == 1) window[SP + 0x1d4 - (sph ? 0x100 : 0)] ^= 1;
            if (bad == 2) w.vreg[5][1] ^= 1;
            const long m0 = cloth_total[sph ? K_SPHREC : K_CAPREC][S_MISMATCH];
            tail_head(&w);
            CHECK(cloth_total[sph ? K_SPHREC : K_CAPREC][S_MISMATCH] == m0 + (bad ? 1 : 0));
            CHECK(!bad || logged_first == 1);   /* (the first mismatch logged, once) */
        }
    puts("PASS: check: both routines' records into copies, compared at the tail's head: exact compared, a frame byte or a "
         "register off a MISMATCH");
}

static void run_counts(void) {
    for (sph = 0; sph < 2; sph++) {
        Ctx c;
        setup(), rec_ctx(&c, NREC);
        CHECK(hook(&c) == 1);
    }
    cloth_cnt_flush();
    CHECK(cloth_cnt_total[0][0] == NREC && cloth_cnt_total[1][0] == NREC);
    for (int f = 0; f < 2; f++) {
        long sets = 0;
        for (int s = 64; s < 128; s++) sets += cloth_cnt_total[f][s];
        CHECK(sets >= cloth_cnt_total[f][1]);
    }
    puts("PASS: HOS_CLOTH_COUNTS=1: every record done natively counted as the lifted lines count them (both routines)");
}

int main(int argc, char **argv) {
    window = (uint8_t *)calloc(1, WINDOW), before = (uint8_t *)malloc(WINDOW), image = (uint8_t *)calloc(1, IMG_N);
    const char *mode = argc > 1 ? argv[1] : "on";
    if (!strcmp(mode, "off")) run_off();
    else if (!strcmp(mode, "on")) run_on();
    else if (!strcmp(mode, "check")) run_check();
    else run_counts();
    return 0;
}
'''


def gate():
    t = (ROOT / "third_party" / "a64-kit" / "lift" / "suyu" / "arm64_to_c.h").read_text(encoding="utf-8")
    lines = [m.group(0) for name in ("INHIBIT", "FPCR_MASK", "OPEN")
             for m in [re.search(r"^#define RECOMP_FPX_%s\b.*$" % name, t, re.M)] if m]
    assert len(lines) == 3, "the translator's RECOMP_FPX_OPEN gate was not found"
    return "\n".join(lines)


def evaluator(cxx, tmp, trials):
    t = (ROOT / "host" / "cloth_lastrec.cpp").read_text(encoding="utf-8")
    assert "#pragma clang fp contract(off)" in t and "fp-contract=off" in t, "cloth_lastrec.cpp: the fp contract pragmas are gone"
    (tmp / "kfix.cpp").write_text(KFIX.replace("KC_SIMD_ON", "kc_simd()"), encoding="utf-8")
    (tmp / "ksimd.cpp").write_text('#include "cloth_common.hpp"\nint kc_simd() { return KC_SIMD; }\n', encoding="utf-8")
    kf = (tmp / "kfix.cpp").read_text(encoding="utf-8").replace('#include "cloth_lastrec.h"', '#include "cloth_lastrec.h"\nint kc_simd();')
    (tmp / "kfix.cpp").write_text(kf, encoding="utf-8")
    builds = [("this CPU", ["-march=native"]), ("x86-64-v2", ["-march=x86-64-v2"]), ("x86-64", ["-march=x86-64"]),
              ("contract on", ["-march=native", "-ffp-contract=on"])]
    digests = {}
    for name, flags in builds:
        if name == "x86-64-v2" and not cloth_tables.supports_x86_64_v2(cxx, tmp):
            print("SKIP: x86-64-v2 (CPU support not established)")
            continue
        if subprocess.run(cxx + flags + ["-x", "c++", "-c", "-o", os.devnull, "-"], input="int x;\n", capture_output=True,
                          text=True).returncode:
            print("SKIP: %s (the compiler does not take %s)" % (name, " ".join(flags)))
            continue
        exe = tmp / ("k_%d%s" % (len(digests), ".exe" if os.name == "nt" else ""))
        srcs = [str(ROOT / "host" / "cloth_lastrec.cpp"), str(tmp / "kfix.cpp"), str(tmp / "ksimd.cpp")]
        subprocess.run(cxx + ["-std=c++17", "-fno-exceptions", "-fno-rtti", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT / "host"), "-I", str(tmp)] + flags + srcs + ["-o", str(exe)], check=True)
        r = subprocess.run([str(exe), str(trials)], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL (%s):\n%s%s" % (name, r.stdout, r.stderr))
        out = dict(line.split(" ", 1) for line in r.stdout.splitlines() if " " in line)
        digests[name] = out["digest"]
        d = out["done"].split()
        print("PASS: %s (%s): the last-record evaluator, vector and lane by lane, the same on %d trials of both routines "
              "(%s records done, %s particles in contact; stopped: values %s, indices %s, memory %s, branches %s); the "
              "stops by hand write nothing" % (name, "vector" if out["simd"] == "1" else "lane by lane only", trials, *d))
    if len(set(digests.values())) != 1:
        raise SystemExit("FAIL: the builds disagree: %s" % digests)
    print("PASS: every build gives the same bytes (%s)" % ", ".join(digests))


def hooks(cc, cxx, tmp):
    for f in ["oot_cloth.c", "cloth_common.hpp", "cloth_wlane.hpp", "cloth_why.h"] + \
            [k + ext for k in KERNELS for ext in (".h", ".cpp")]:
        (tmp / f).write_text((ROOT / "host" / f).read_text(encoding="utf-8"), encoding="utf-8")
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
        (tmp / "hos.h").write_text(HOS_H.replace("@GATE@", gate()).replace("@WBASE@", "0x%xull" % base), encoding="utf-8")
        fo = tmp / "hfix.o"
        subprocess.run(cc + ["-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-ffp-contract=off",
                        "-include", str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h"), "-I", str(tmp)] + native +
                       ["-c", str(tmp / "hfix.c"), "-o", str(fo)], check=True)
        exe = tmp / ("hfix.exe" if os.name == "nt" else "hfix")
        subprocess.run(cxx + [str(fo)] + objs + ([] if os.name == "nt" else ["-pthread"]) + ["-o", str(exe)], check=True)
        env = {k: v for k, v in os.environ.items() if k != "HOS_NATIVE_CLOTH" and not k.startswith("HOS_CLOTH_")}
        for mode, extra in (("on", {}), ("off", {"HOS_NATIVE_CLOTH": "0"}), ("off", {"HOS_NATIVE_CLOTH": "off"}), ("on", {"HOS_NATIVE_CLOTH": "1"}),
                            ("check", {"HOS_NATIVE_CLOTH": "check"}), ("counts", {"HOS_NATIVE_CLOTH": "1", "HOS_CLOTH_COUNTS": "1"})):
            r = subprocess.run([str(exe), mode], env=dict(env, **extra), capture_output=True, text=True)
            print("\n".join(line for line in r.stdout.splitlines() if line.startswith("PASS")))
            if r.returncode:
                raise SystemExit("FAIL (guest window at %#x, %s %s):\n%s%s" % (base, mode, extra, r.stdout, r.stderr))
        print("PASS: the hooks as above with the guest window at %#x" % base)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    p.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    p.add_argument("--trials", type=int, default=2000)
    a = p.parse_args()
    cc = parse_compiler(a.cc)
    cxx = parse_compiler(a.cxx)
    if not cc or not shutil.which(cc[0]) or not cxx or not shutil.which(cxx[0]):
        print("SKIP: no C or C++ compiler")
        return
    with tempfile.TemporaryDirectory(prefix="cloth-step10-") as tmp:
        made, why = cloth_tables.make(tmp)
        if not made:   # (the last record's evaluator runs on tables made from the game's image, and no test carries them)
            print("SKIP: %s" % why)
            return
        mask = cloth_tables.image_words(0x83e40bc0, 4)   # (the dispatch's mask constant, CAP_MASK_CONST in host/oot_cloth.c)
        if not mask:
            print("SKIP: the image has no mask constant at 0x83e40bc0")
            return
        global KFIX, HFIX
        KFIX = KFIX.replace("@MASK@", "{%s}" % ", ".join("%#xu" % v for v in mask))
        HFIX = HFIX.replace("@MASK@", "{%s}" % ", ".join("%#xu" % v for v in mask))
        evaluator(cxx, Path(tmp), a.trials)
        hooks(cc, cxx, Path(tmp))


if __name__ == "__main__":
    main()
