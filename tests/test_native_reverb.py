"""HOS_NATIVE_REVERB: the native two-, four- and six-channel reverb (host/reverb_kernel.c, host/oot_reverb.c,
nx2/oot_patches.py
patch_fxtriggers), compiled as it is over a small stand-in guest memory (no game data: the constant vectors, the
interpolation table and every parameter are made here):

- nx2/oot_patches.py wraps f_8372a5a0 (once, again on a patched text changes nothing), leaving its body eligible for
  register locals, with its declarations on the supported build only;
- the kernel through the hook (HOS_NATIVE_REVERB unset or 1) against a second model of the routine written here by what it
  computes (plain C, one float at a time, fmaf for the fused steps), on SEQUENCES of calls that carry the state: an
  effect object with fourteen delay lines, hundreds of consecutive buffers of 1 to 300 samples, both stages on and
  off, the three modes, the mute byte, the delay targets moved between calls (the slew), loud input, impulses,
  silence and a decay into the subnormal range: after every call every byte of the object, of the six sample buffers
  and of every delay line equal; the registers the routine leaves as arguments' successors (x8..x16), NZCV, FPSR.UFC
  set once a result underflows; the pages marked;
- declines, with every byte put back and nothing marked: a NaN and an infinity in a delay line and in a parameter, a
  result past s32, FPCR with FZ or another rounding, FPSR.IXC clear, the effect off, a delay
  place outside its length, a buffer past the window, more than 4096 samples (only the routine's own bytes are saved
  and put back, never the object as a block);
- check: the lifted routine (the model) runs and its result stays; a difference in a sample, in a delay line or in a
  register is logged; a parameter changed between the two runs is reported as such, not as a difference;
- 0 or off: the hook answers nothing and its gate reads 0 after the first call; another game build: off; built
  without SSE4.1 and fused multiply-add: every call is left to the lifted routine.

Bit-for-bit equality with the game's own routine (Unicorn on the game's image, long sequences) needs the game:
checked locally, not here (longshot-dev notes of the fxtriggers session).

    python -I -B tests/test_native_reverb.py [--cc clang]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
ENV_ON_H = str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")
sys.path.insert(0, str(ROOT / "tests"))
from compiler_command import parse_compiler  # noqa: E402
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches  # noqa: E402

LIFTED = ('#include "a64.h"\n'
          "void f_8372a5a0(Ctx *__restrict A64_NOESC c) {\n"
          "    c->x[8]=recomp_load8(c,c->x[0] + 672);\n"
          "}\n"
          "void f_8372af30(Ctx *__restrict A64_NOESC c) {\n"
          "}\n")

HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
typedef struct { uint64_t x[32]; uint64_t pc; uint8_t n, z, c, v; int halted; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; } Ctx;
typedef void (*A64Fn)(Ctx *);
#define WINDOW 0x100000ull   /* (1 MB of guest memory) */
extern uint8_t *window;
extern uint64_t guest_base;
extern uint8_t img_vec[0x2000], img_mono[0x1000], img_tab[0x2000];   /* (the image's pages at 0x83e40000, 0x83e60000, 0x83f83000) */
#define A64_NOESC
#define GP(a) ((void *)((uintptr_t)window - (uintptr_t)guest_base + (uint64_t)(a)))
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a >= 0x83e40000ull && n <= 0x2000 && a - 0x83e40000ull <= 0x2000 - n) return img_vec + (a - 0x83e40000ull);
    if (a >= 0x83e60000ull && n <= 0x1000 && a - 0x83e60000ull <= 0x1000 - n) return img_mono + (a - 0x83e60000ull);
    if (a >= 0x83f83000ull && n <= 0x2000 && a - 0x83f83000ull <= 0x2000 - n) return img_tab + (a - 0x83f83000ull);
    return a >= guest_base && a - guest_base < WINDOW && n <= WINDOW - (a - guest_base) ? window + (a - guest_base) : (void *)0;
}
void test_written(const void *p, size_t n);
#define HOS_WRITTEN(p, n) test_written((p), (n))
#define A64_MEM window
extern int watch_mode, unwatched_page;
#define A64_GPU_PAGE(a) (watch_mode == 0 || (watch_mode == 2 && ((uint64_t)(a) >> 12) != (uint64_t)unwatched_page))
#define A64_MARK(a, n) do { if (A64_GPU_PAGE(a)) test_written(window + (uint64_t)(a), (size_t)(n)); } while (0)
extern char hos_main_build_id[];
void hos_log(const char *fmt, ...);
'''

FIXTURE = r'''
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hos.h"
#include "reverb_kernel.h"
int hos_reverb_8372a5a0(Ctx *A64_NOESC c, A64Fn lifted, A64Fn helper);
extern int hos_reverb_on_8372a5a0;
uint8_t *window;
uint64_t guest_base;
int watch_mode, unwatched_page;
uint8_t img_vec[0x2000], img_mono[0x1000], img_tab[0x2000];
char hos_main_build_id[64] = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";
static int logged_diff, logged_params, marks;
static uint8_t marked[256];   /* (one flag a 4 KB page of the window) */
void test_written(const void *p, size_t n) {
    const size_t a = (size_t)((const uint8_t *)p - window);
    for (size_t pg = a >> 12; pg <= (a + n - 1) >> 12; pg++) marked[pg] = 1;
    marks++;
}
void hos_log(const char *fmt, ...) {
    char line[700];
    va_list ap;
    va_start(ap, fmt), vsnprintf(line, sizeof line, fmt, ap), va_end(ap);
    if (strstr(line, "DIFFERENT from")) logged_diff++;
    if (strstr(line, "changed between the two runs")) logged_params++;
    if (logged_diff + logged_params <= 6) printf("  log: %s\n", line);
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
#if defined(__SSE4_1__) && defined(__FMA__) && !defined(REVERB_NO_SIMD)
#define HAVE_SIMD 1
#else
#define HAVE_SIMD 0
#endif

static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(void) { rs ^= rs << 13, rs ^= rs >> 7, rs ^= rs << 17; return (uint32_t)rs; }
static float fr(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() >> 8) / 16777216.0f; }
static void pf(uint8_t *p, float f) { memcpy(p, &f, 4); }
static void pi(uint8_t *p, int32_t v) { memcpy(p, &v, 4); }
static void pq(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static float gf(const uint8_t *p) { float f; memcpy(&f, p, 4); return f; }
static int32_t gi(const uint8_t *p) { int32_t v; memcpy(&v, p, 4); return v; }
static uint64_t gq(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

/* ---- the layout: the object, the pointers' block, six sample buffers, fourteen delay lines ---- */
enum { OBJ = 0x10000, BLK = 0x12000, IO = 0x20000, IO_STEP = 0x2000, LINES = 0x40000, LINE_STEP = 0x1000, ASP = 0xf0000,
       USED = 0x60000 };
static const int n1 = 37, lv1 = 5, lv2 = 3, la[4] = {7, 11, 13, 17}, lb[4] = {5, 9, 15, 19};
static uint32_t line_at(int k) { return LINES + LINE_STEP * (uint32_t)k; }   /* 0..3 stage 1, 4 its cells, 5 stage 2's cells, 6..9, 10..13 */
static uint8_t *hp(uint8_t *w, uint64_t a) { return w + (a - guest_base); }
/* the image's constants: six mixing vectors, the table's 128 rows (a four-tap interpolation), the mono scale */
static void image(void) {
    static const uint32_t at[6] = {0x1600, 0x0740, 0x0cf0, 0x0990, 0x1820, 0x0750};
    for (int i = 0; i < 6; i++)
        for (int k = 0; k < 4; k++) pf(img_vec + at[i] + 4 * k, fr(-0.7f, 0.7f));
    for (int r = 0; r < 128; r++) {
        const float t = (float)r / 128.0f, w[4] = {-t * (1 - t) * (1 - t) / 2, 1 - t * t, t * (1 + t * (1 - t)) / 1, -t * t * (1 - t) / 2};
        for (int k = 0; k < 4; k++) pf(img_tab + 0xf20 + 16 * r + 4 * k, w[k]);
    }
    pf(img_mono + 0x7fc, 0.25f);
}
static void q4(uint8_t *p, float lo, float hi) { for (int k = 0; k < 4; k++) pf(p + 4 * k, fr(lo, hi)); }
static void object(uint8_t *w) {
    uint8_t *o = w + OBJ;
    memset(w, 0, USED), memset(w + ASP - 0x100, 0, 0x200);
    o[0x2a0] = 1, pi(o + 0x2a4, 2), pf(o + 0x2f8, 1.0f), o[0x300] = 1, o[0x450] = 1;
    for (int i = 0; i < 4; i++) pq(o + 0x350 + 8 * i, guest_base + line_at(i)), pi(o + 0x378 + 4 * i, (int32_t)(1024 + rnd() % ((n1 - 5) << 10)));
    pi(o + 0x370, n1), pi(o + 0x374, n1 << 10), pi(o + 0x388, (int32_t)(rnd() % n1));
    memcpy(o + 0x38c, o + 0x378, 16);
    pq(o + 0x3a0, guest_base + line_at(4)), pi(o + 0x3d0, lv1), pi(o + 0x3d4, (int32_t)(rnd() % lv1)), pi(o + 0x3d8, (int32_t)(rnd() % lv1));
    q4(o + 0x3b0, -0.6f, 0.6f), q4(o + 0x3c0, -0.6f, 0.6f), q4(o + 0x3e0, 0.1f, 0.5f), q4(o + 0x400, 0.3f, 0.7f);
    for (int k = 0; k < 4; k++) q4(o + 0x410 + 16 * k, -0.3f, 0.3f), q4(o + 0x580 + 16 * k, -0.6f, 0.6f), q4(o + 0x5c0 + 16 * k, -0.6f, 0.6f);
    pq(o + 0x490, guest_base + line_at(5)), pi(o + 0x49c, lv2), pi(o + 0x4a0, (int32_t)(rnd() % lv2));
    for (int i = 0; i < 4; i++) {
        pq(o + 0x4a8 + 8 * i, guest_base + line_at(6 + i)), pi(o + 0x4c8 + 4 * i, la[i]), pi(o + 0x4d8 + 4 * i, (int32_t)(rnd() % (uint32_t)la[i]));
        pq(o + 0x520 + 8 * i, guest_base + line_at(10 + i)), pi(o + 0x550 + 4 * i, lb[i]), pi(o + 0x540 + 4 * i, (int32_t)(rnd() % (uint32_t)lb[i]));
    }
    q4(o + 0x4f0, 0.1f, 0.4f), q4(o + 0x510, 0.2f, 0.5f), q4(o + 0x560, -0.5f, 0.5f), q4(o + 0x570, 0.2f, 0.8f);
    pf(o + 0x600, 0.7f), pf(o + 0x604, 0.4f), pf(o + 0x608, 0.5f);
    for (int i = 0; i < 6; i++) pq(w + BLK + 8 * i, guest_base + IO + IO_STEP * (uint32_t)i);
}

/* ---- the model: the routine by what it computes, one float at a time. No class: for finite values without a
   conversion past s32 the host's float is Arm's ---- */
typedef struct { float f[4]; } V;
static V ldv(const uint8_t *p) { V v; memcpy(&v, p, 16); return v; }
static V splat(float s) { V v = {{s, s, s, s}}; return v; }
static V scale(V a, float s) { V r; for (int k = 0; k < 4; k++) r.f[k] = a.f[k] * s; return r; }
static V fmla_s(V acc, V a, float s) { V r; for (int k = 0; k < 4; k++) r.f[k] = fmaf(a.f[k], s, acc.f[k]); return r; }
static V fmla_v(V acc, V a, V b) { V r; for (int k = 0; k < 4; k++) r.f[k] = fmaf(a.f[k], b.f[k], acc.f[k]); return r; }
static V add(V a, V b) { V r; for (int k = 0; k < 4; k++) r.f[k] = a.f[k] + b.f[k]; return r; }
static V mulv(V a, V b) { V r; for (int k = 0; k < 4; k++) r.f[k] = a.f[k] * b.f[k]; return r; }
/* the constant mix (the lanes of in taken in the order given), a 4x4 of the object, the fold */
static V mix(const V *cv, V in, const int *order, const uint8_t *m4, V *mid) {
    V t = scale(cv[0], in.f[order[0]]);
    for (int k = 1; k < 4; k++) t = fmla_s(t, cv[k], in.f[order[k]]);
    V u = scale(ldv(m4), t.f[0]);
    for (int k = 1; k < 4; k++) u = fmla_s(u, ldv(m4 + 16 * k), t.f[k]);
    *mid = u;
    V d = splat(u.f[0]);
    d = fmla_s(d, cv[4], u.f[1]);
    return fmla_s(d, cv[5], u.f[2]);
}
static void advance(uint8_t *place, const uint8_t *len) { int32_t p = gi(place) + 1; if (p >= gi(len)) p = 0; pi(place, p); }
static int32_t f2i(float f) { return (int32_t)f; }

static uint64_t model_args[4];
static int model_uses_args;
static void model(uint8_t *w, uint32_t count, uint32_t channels) {
    uint8_t *o = w + OBJ;
    V cv[6];
    static const uint32_t at[6] = {0x1600, 0x0740, 0x0cf0, 0x0990, 0x1820, 0x0750};
    for (int i = 0; i < 6; i++) cv[i] = ldv(img_vec + at[i]);
    static const int in_order[4] = {0, 1, 2, 3}, out_order[4] = {0, 2, 3, 1};
    for (uint32_t n = 0; n < count; n++) {
        uint8_t *s[6] = {0};
        if (channels == 6) {
            for (int i = 0; i < 6; i++) s[i] = hp(w, gq(w + BLK + 8 * i)) + 4 * n;
        } else {
            const uint64_t fl = model_uses_args ? model_args[0] : gq(w + BLK);
            const uint64_t fr = model_uses_args ? model_args[1] : gq(w + BLK + 8);
            const uint64_t rl = model_uses_args ? model_args[2] : channels == 2 ? guest_base + ASP - 4 : gq(w + BLK + 0x20);
            const uint64_t rr = model_uses_args ? model_args[3] : channels == 2 ? guest_base + ASP - 8 : gq(w + BLK + 0x28);
            s[0] = hp(w, fl) + 4 * n, s[1] = hp(w, fr) + 4 * n;
            s[4] = hp(w, rl) + (channels == 2 ? 0 : 4 * n), s[5] = hp(w, rr) + (channels == 2 ? 0 : 4 * n);
        }
        if (o[0x2a1] == 1) {
            pi(s[0], 0), pi(s[1], 0);
            if (channels != 2) pi(s[4], 0), pi(s[5], 0);
            if (channels == 6) pi(s[2], 0), pi(s[3], 0);
            continue;
        }
        if (channels == 2) pi(s[4], 0), pi(s[5], 0);
        if (channels == 6) {
            const int32_t fold = f2i(gf(o + 0x608) * (float)gi(s[2]));
            pi(s[0], (int32_t)((uint32_t)gi(s[0]) + (uint32_t)fold)), pi(s[1], (int32_t)((uint32_t)gi(s[1]) + (uint32_t)fold));
            pi(s[2], 0), pi(s[3], 0);
        }
        const uint32_t mode = (uint32_t)gi(o + 0x2a4);
        V in, acc, last = ldv(o + 0x5b0);
        const float a = (float)gi(s[0]), b = (float)gi(s[1]);
        if (mode == 2) in.f[0] = a, in.f[1] = b, in.f[2] = (float)gi(s[4]), in.f[3] = (float)gi(s[5]);
        else in.f[0] = gf(o + 0x600) * a, in.f[1] = gf(o + 0x600) * b, in.f[2] = gf(o + 0x604) * a, in.f[3] = gf(o + 0x604) * b;
        const V dry = mix(cv, in, in_order, o + 0x580, &acc);
        if (o[0x300]) {
            /* stage 1: four lines read at slewed distances with four taps */
            const int32_t N = gi(o + 0x370), pos = gi(o + 0x388);
            V d4;
            for (int k = 0; k < 4; k++) {
                int32_t cur = gi(o + 0x38c + 4 * k);
                const int32_t tgt = gi(o + 0x378 + 4 * k);
                cur = cur >= tgt ? (tgt > cur - 16 ? tgt : cur - 16) : (tgt < cur + 16 ? tgt : cur + 16);
                pi(o + 0x38c + 4 * k, cur);
                int32_t d = (int32_t)((uint32_t)pos << 10) - cur;
                if (d < 0) d += gi(o + 0x374);
                const int32_t i0 = d >> 10;
                const uint8_t *row = img_tab + 0xf20 + 16 * ((d >> 3) & 0x7f), *buf = hp(w, gq(o + 0x350 + 8 * k));
                const int32_t a1 = (i0 < 1 ? N : i0), i1 = a1 - 1, i2 = a1 - 2 < 0 ? N - 1 : a1 - 2, i3 = (i2 < 1 ? N : i2) - 1;
                const float p0 = gf(row) * gf(buf + 4 * i0), p1 = gf(row + 4) * gf(buf + 4 * i1);
                const float p2 = gf(row + 8) * gf(buf + 4 * i2), p3 = gf(row + 12) * gf(buf + 4 * i3);
                d4.f[k] = (p0 + p1) + (p2 + p3);
            }
            uint8_t *cells = hp(w, gq(o + 0x3a0));
            const V rd = ldv(cells + 16 * gi(o + 0x3d8)), old = ldv(cells + 16 * gi(o + 0x3d4));
            memcpy(cells + 16 * gi(o + 0x3d4), &d4, 16);
            V y = fmla_v(d4, ldv(o + 0x3b0), rd);
            y = fmla_v(y, ldv(o + 0x3c0), old);
            y = mulv(y, ldv(o + 0x400));
            y = fmla_v(y, ldv(o + 0x3f0), ldv(o + 0x3e0));
            memcpy(o + 0x3f0, &y, 16);
            V fb = scale(ldv(o + 0x410), y.f[0]);
            for (int k = 1; k < 4; k++) fb = fmla_s(fb, ldv(o + 0x410 + 16 * k), y.f[k]);
            pf(hp(w, gq(o + 0x350)) + 4 * pos, dry.f[0] + fb.f[0]);
            pf(hp(w, gq(o + 0x358)) + 4 * pos, dry.f[3] + fb.f[1]);
            pf(hp(w, gq(o + 0x360)) + 4 * pos, dry.f[1] + fb.f[2]);
            pf(hp(w, gq(o + 0x368)) + 4 * pos, dry.f[2] + fb.f[3]);
            advance(o + 0x388, o + 0x370), advance(o + 0x3d4, o + 0x3d0), advance(o + 0x3d8, o + 0x3d0);
            acc = y, last = add(dry, splat(fb.f[3]));
        }
        if (o[0x450]) {
            /* stage 2: a cell line and eight lines */
            uint8_t *cells = hp(w, gq(o + 0x490)) + 16 * gi(o + 0x4a0);
            const V cell = ldv(cells);
            V ta, tb;
            uint8_t *pa[4], *pb[4];
            for (int k = 0; k < 4; k++) {
                pa[k] = hp(w, gq(o + 0x4a8 + 8 * k)) + 4 * gi(o + 0x4d8 + 4 * k), pb[k] = hp(w, gq(o + 0x520 + 8 * k)) + 4 * gi(o + 0x540 + 4 * k);
                ta.f[k] = gf(pa[k]), tb.f[k] = gf(pb[k]);
            }
            V z = mulv(ta, ldv(o + 0x510));
            z = fmla_v(z, ldv(o + 0x500), ldv(o + 0x4f0));
            const V into = {{dry.f[0], dry.f[3], dry.f[1], dry.f[2]}};
            memcpy(cells, &into, 16);
            pf(pa[0], cell.f[0] + (z.f[2] + z.f[3]));
            pf(pa[2], cell.f[2] + ((-z.f[0]) - z.f[1]));
            pf(pa[1], cell.f[1] + (z.f[2] - z.f[3]));
            pf(pa[3], cell.f[3] + (z.f[0] - z.f[1]));
            memcpy(o + 0x500, &z, 16);
            const V g = ldv(o + 0x560), wv = fmla_v(z, g, tb);
            for (int k = 0; k < 4; k++) pf(pb[k], wv.f[k]);
            for (int k = 0; k < 4; k++) advance(o + 0x540 + 4 * k, o + 0x550 + 4 * k), advance(o + 0x4d8 + 4 * k, o + 0x4c8 + 4 * k);
            advance(o + 0x4a0, o + 0x49c);
            V e;
            for (int k = 0; k < 4; k++) e.f[k] = fmaf(-g.f[k], wv.f[k], tb.f[k]);
            last = scale(e, gf(o + 0x570));
        }
        if (channels != 6 && !o[0x450]) last = dry;   /* f_8372af30's live operand differs from the inline path */
        V mid;
        V out = mix(cv, add(acc, last), out_order, o + 0x5c0, &mid);
        out = scale(out, gf(o + 0x2f8));
        if (mode == 2) {
            pi(s[0], f2i(out.f[0])), pi(s[1], f2i(out.f[1])), pi(s[4], f2i(out.f[2])), pi(s[5], f2i(out.f[3]));
        } else if (mode == 0) {
            const int32_t m = f2i(gf(img_mono + 0x7fc) * (out.f[3] + (out.f[2] + (out.f[0] + out.f[1]))));
            pi(s[0], m), pi(s[1], m), pi(s[4], 0), pi(s[5], 0);
        } else {
            pi(s[0], f2i(out.f[0] + out.f[2])), pi(s[1], f2i(out.f[1] + out.f[3])), pi(s[4], 0), pi(s[5], 0);
        }
    }
}

/* ---- the hook against the model ---- */
static uint8_t *shadow;   /* (the model's copy of the window) */
static int lifted_calls, helper_calls, lifted_bad;
/* A stand-in for the real one-sample f_8372af30. Its memory result is the independent model above; its deterministic
   scratch-register result lets the wrapper test prove that the last real helper call is the architectural result. */
static void helper(Ctx *c) {
    for (int i = 0; i < 4; i++) model_args[i] = c->x[i + 1];
    model_uses_args = 1, model(window, 1, 4), model_uses_args = 0;
    const uint64_t tag = c->x[1] ^ (c->x[2] << 1) ^ (c->x[3] << 2) ^ (c->x[4] << 3) ^ (uint64_t)window[OBJ + 0x2a4];
    for (int i = 5; i <= 18; i++) if (i != 7) c->x[i] = tag ^ (0x9e3779b97f4a7c15ull * (uint64_t)i);
    for (int i = 0; i < 25; i++) if (i < 8 || i > 15) {
        c->vreg[i][0] = tag + (uint64_t)i, c->vreg[i][1] = ~tag - (uint64_t)i;
    }
    c->fpsr |= 8;
    helper_calls++;
}

/* The model as the lifted outer routine. Six-channel registers come from a kernel run on a copy (their independent
   game proof is offline); the two/four outer loops below are a direct statement of f_8372a5a0's wrapper. */
static void lifted(Ctx *c) {
    const uint32_t channels = (uint32_t)c->x[1], count = (uint32_t)c->x[3];
    (void)channels, (void)count;
#if HAVE_SIMD
    if (channels == 6) {
        static uint8_t *copy;
        if (!copy) copy = malloc(WINDOW);
        memcpy(copy, window, WINDOW);
        static const uint32_t at[6] = {0x1600, 0x0740, 0x0cf0, 0x0990, 0x1820, 0x0750};
        ReverbMem m;
        m.bias = (uintptr_t)copy - (uintptr_t)guest_base, m.table = img_tab + 0xf20, m.mono = img_mono + 0x7fc;
        for (int i = 0; i < 6; i++) m.vec[i] = img_vec + at[i];
        ReverbRegs r;
        int ufc = 0;
        memcpy(r.x, c->x, sizeof r.x), memcpy(r.v, c->vreg, sizeof r.v);
        CHECK(reverb_run(&m, &r, count, 6, 0, &ufc) == REVERB_OK);
        for (int i = 1; i <= 18; i++) if (i != 7) c->x[i] = r.x[i];
        memcpy(c->vreg[0], r.v[0], 8 * 16), memcpy(c->vreg[16], r.v[16], 9 * 16);
        if (ufc) c->fpsr |= 8;
        model(window, count, 6);
    } else {
        const Ctx entry = *c;
        const uint8_t *blk = hp(window, entry.x[2]);
        const uint64_t fl = gq(blk), fr = gq(blk + 8), rl = gq(blk + 0x20), rr = gq(blk + 0x28), sp = entry.x[31];
        pq(hp(window, sp - 0x20), entry.x[29]), pq(hp(window, sp - 0x18), entry.x[30]);
        pq(hp(window, sp - 0x10), entry.x[19]), pq(hp(window, sp - 0x38), entry.x[0]);
        c->x[29] = sp - 0x20, c->x[31] = sp - 0x50, c->x[12] = rl, c->x[16] = rr, c->x[19] = count;
        if (channels == 2) {
            uint64_t lf = fl, rf = fr;
            c->x[10] = entry.x[0], c->x[11] = fl, c->x[9] = fl;
            for (uint32_t n = 0; n < count; n++) {
                pq(hp(window, sp - 0x30), rf), pq(hp(window, sp - 0x28), lf);
                c->x[8] = window[OBJ + 0x2a1];
                if (c->x[8] == 1) {
                    pi(hp(window, lf), 0), pi(hp(window, rf), 0);
                } else {
                    memset(hp(window, sp - 8), 0, 8);
                    c->x[0] = entry.x[0], c->x[1] = lf, c->x[2] = rf, c->x[3] = sp - 4, c->x[4] = sp - 8;
                    helper(c);
                }
                c->x[8] = rf + 4, c->x[9] = lf + 4, c->x[10] = entry.x[0];
                lf += 4, rf += 4, c->x[19] = count - n - 1;
            }
        } else {
            uint64_t lf = fl, rf = fr, lr = rl, rr0 = rr;
            for (uint32_t n = 0; n < count; n++) {
                pq(hp(window, sp - 0x48), rr0), pq(hp(window, sp - 0x40), lr);
                pq(hp(window, sp - 0x30), rf), pq(hp(window, sp - 0x28), lf);
                c->x[0] = entry.x[0], c->x[1] = lf, c->x[2] = rf, c->x[3] = lr, c->x[4] = rr0;
                c->x[8] = rr0, c->x[9] = lr, c->x[10] = rf, c->x[11] = lf;
                helper(c);
                lf += 4, rf += 4, lr += 4, rr0 += 4;
                c->x[8] = rr0, c->x[9] = lr, c->x[10] = rf, c->x[11] = lf, c->x[19] = count - n - 1;
            }
        }
        c->x[19] = entry.x[19], c->x[29] = entry.x[29], c->x[30] = entry.x[30], c->x[31] = sp;
        c->n = 0, c->z = 1, c->c = 1, c->v = 0;
    }
#endif
    if (lifted_bad == 1) window[IO + 5] ^= 1;
    if (lifted_bad == 2) window[line_at(7) + 9] ^= 1;
    if (lifted_bad == 3) c->x[9] = 77;
    if (lifted_bad == 4) window[OBJ + 0x5c4] ^= 1;   /* (a parameter: as if another thread set it between the runs) */
    lifted_calls++;
}
static Ctx ctx(uint32_t count) {
    Ctx c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < 32; i++) c.x[i] = 0x1000 + i, c.vreg[i][0] = 0x5500000000ull + i, c.vreg[i][1] = 0x77 + i;
    c.x[0] = guest_base + OBJ, c.x[1] = 6 | 0xab00000000ull, c.x[2] = guest_base + BLK;
    c.x[3] = count | 0xcd00000000ull, c.x[31] = guest_base + ASP;
    c.fpsr = 0x10, c.n = 1, c.v = 1;
    return c;
}
static void input(uint32_t count, int kind) {
    for (int i = 0; i < 6; i++)
        for (uint32_t n = 0; n < count; n++) {
            int32_t v = 0;
            if (kind == 0) v = (int32_t)(rnd() >> 6) - (1 << 25);
            if (kind == 1 && rnd() % 97 == 0) v = (int32_t)(rnd() >> 3) - (1 << 28);
            pi(window + IO + IO_STEP * (uint32_t)i + 4 * n, v), pi(shadow + IO + IO_STEP * (uint32_t)i + 4 * n, v);
        }
}
static void same(void) { CHECK(!memcmp(window, shadow, USED)); }
__attribute__((unused)) static void poke(uint32_t at, const void *p, size_t n) { memcpy(window + at, p, n), memcpy(shadow + at, p, n); }

static void sequences(void) {
#if HAVE_SIMD
    long calls = 0, samples = 0;
    uint64_t fpsr = 0x10;
    int saw_ufc = 0;
    for (int seq = 0; seq < 6; seq++) {
        object(window), memcpy(shadow, window, WINDOW);
        for (int k = 0; k < 400; k++) {
            if (seq >= 2 && k % 7 == 3) {   /* a parameter changed between calls */
                const uint32_t r = rnd() % 8;
                int32_t t[4];
                for (int i = 0; i < 4; i++) t[i] = (int32_t)(1024 + rnd() % ((n1 - 5) << 10));
                const uint32_t mode = rnd() % 4;
                const uint8_t bit = (uint8_t)(rnd() & 1);
                float g[4];
                for (int i = 0; i < 4; i++) g[i] = fr(-0.6f, 0.6f);
                if (r == 0) poke(OBJ + 0x378, t, 16);
                else if (r == 1) poke(OBJ + 0x2a4, &mode, 4);
                else if (r == 2) poke(OBJ + 0x300, &bit, 1);
                else if (r == 3) poke(OBJ + 0x450, &bit, 1);
                else if (r == 4) poke(OBJ + 0x2a1, &bit, 1);
                else poke(OBJ + (uint32_t[]){0x3b0, 0x410, 0x560}[r - 5], g, 16);
            }
            const uint32_t count = seq == 5 ? 1 + rnd() % 300 : (uint32_t[]){240, 1, 16, 64, 300, 7}[k % 6];
            input(count, seq == 1 || seq == 4 ? (k < 6 ? 0 : 2) : seq == 3 ? 1 : 0);
            if (seq == 4 && k == 6)   /* silence on a state of tiny values: straight into the subnormal range */
                for (uint32_t a = LINES; a < LINES + 14 * LINE_STEP; a += 4) { const float f = fr(-1, 1) * 1e-37f; poke(a, &f, 4); }
            Ctx c = ctx(count), k0 = c;
            c.fpsr = fpsr;
            memset(marked, 0, sizeof marked), marks = 0;
            CHECK(hos_reverb_8372a5a0(&c, lifted, helper) == 1 && lifted_calls == 0 && helper_calls == 0);
            model(shadow, count, 6);
            /* the frame's three words: x29, x30, x19 at SP-0x20 */
            pq(shadow + ASP - 0x20, k0.x[29]), pq(shadow + ASP - 0x18, k0.x[30]), pq(shadow + ASP - 0x10, k0.x[19]);
            same();
            CHECK(!memcmp(window + ASP - 0x100, shadow + ASP - 0x100, 0x200));
            CHECK(c.x[8] == guest_base + OBJ + 0x2f8 && c.x[9] == 0 && c.x[13] == 0x83f83f20ull && c.x[0] == guest_base + OBJ && c.x[19] == k0.x[19]);
            static const int ptr_reg[6] = {10, 11, 14, 15, 12, 16};
            for (int i = 0; i < 6; i++) CHECK(c.x[ptr_reg[i]] == guest_base + IO + IO_STEP * (uint32_t)i + 4ull * count);
            CHECK(c.n == 0 && c.z == 1 && c.c == 1 && c.v == 0 && (c.fpsr & ~8ull) == (fpsr & ~8ull) && c.fpcr == 0);
            CHECK(!memcmp(c.vreg[8], k0.vreg[8], 8 * 16) && !memcmp(c.vreg[25], k0.vreg[25], 7 * 16));
            CHECK(marked[IO >> 12] && marked[(IO + 5 * IO_STEP) >> 12] && !marked[ASP >> 12] && !marked[(ASP - 0x20) >> 12]);
            const int stage1 = window[OBJ + 0x300] && window[OBJ + 0x2a1] != 1, stage2 = window[OBJ + 0x450] && window[OBJ + 0x2a1] != 1;
            CHECK(marked[line_at(0) >> 12] == stage1 && marked[line_at(4) >> 12] == stage1);
            CHECK(marked[line_at(5) >> 12] == stage2 && marked[line_at(13) >> 12] == stage2 && marked[OBJ >> 12] == (stage1 || stage2));
            fpsr = c.fpsr, saw_ufc |= (fpsr & 8) != 0;
            calls++, samples += count;
        }
    }
    printf("  %ld calls, %ld samples in six sequences; FPSR.UFC set by a decaying tail: %s\n", calls, samples, saw_ufc ? "yes" : "no");
    CHECK(saw_ufc);
    puts("PASS: on: six sequences of 400 consecutive buffers (loud, decay to silence, parameters and delay targets changed between calls, impulses, tiny values, every length): every byte of the object, the sample buffers, the delay lines and the frame equal to the model after every call; registers, NZCV, UFC and page marks");
    const uint64_t saved_rng = rs;
    object(window), memcpy(shadow, window, WINDOW), input(64, 0);
    Ctx none = ctx(64);
    marks = 0, watch_mode = 1;
    CHECK(hos_reverb_8372a5a0(&none, lifted, helper) == 1 && marks == 0);
    /* A sample buffer across a bitmap boundary must decline before any guest write. */
    object(window), memcpy(shadow, window, WINDOW);
    Ctx mixed = ctx(64), saved = mixed;
    const uint64_t crossing = guest_base + IO + 0x1000 - 4;
    memcpy(GP(mixed.x[2]), &crossing, 8);
    memcpy(shadow, window, WINDOW);
    watch_mode = 2, unwatched_page = (int)((IO >> 12) + 1), marks = 0;
    CHECK(hos_reverb_8372a5a0(&mixed, lifted, helper) == 0 && !memcmp(&mixed, &saved, sizeof mixed) && marks == 0);
    same();
    watch_mode = 0, rs = saved_rng;
    puts("PASS: uniform unwatched buffers are unmarked; mixed bitmap buffers decline before writing");
#else
    object(window), memcpy(shadow, window, WINDOW), input(64, 0);
    Ctx c = ctx(64), keep = c;
    CHECK(hos_reverb_8372a5a0(&c, lifted, helper) == 0 && !memcmp(&c, &keep, sizeof c) && !lifted_calls);
    same();
    puts("PASS: on, built without SSE4.1 and fused multiply-add: every call is left to the lifted routine, nothing written");
#endif
}

__attribute__((unused)) static void reference(Ctx *c) {
    uint8_t *const real = window;
    const int lc = lifted_calls, hc = helper_calls;
    window = shadow, lifted(c), window = real;
    lifted_calls = lc, helper_calls = hc;
}

__attribute__((unused)) static void sequences24_at(uint64_t base, int calls_per_layout) {
#if HAVE_SIMD
    guest_base = base;
    long calls = 0, samples = 0;
    for (uint32_t channels = 2; channels <= 4; channels += 2) {
        object(window), memcpy(shadow, window, WINDOW);
        uint64_t fpsr = 0x10;
        for (int k = 0; k < calls_per_layout; k++) {
            if (k % 9 == 2) {
                const uint32_t mode = rnd() % 4;
                const uint8_t stage1 = (uint8_t)(rnd() & 1), stage2 = (uint8_t)(rnd() & 1), mute = (uint8_t)(rnd() % 5 == 0);
                int32_t target[4];
                for (int i = 0; i < 4; i++) target[i] = (int32_t)(1024 + rnd() % ((n1 - 5) << 10));
                poke(OBJ + 0x2a4, &mode, 4), poke(OBJ + 0x300, &stage1, 1), poke(OBJ + 0x450, &stage2, 1);
                poke(OBJ + 0x2a1, &mute, 1), poke(OBJ + 0x378, target, 16);
            }
            const uint32_t count = (uint32_t[]){1, 2, 7, 64, 240, 300}[k % 6];
            input(count, k % 13 == 4 ? 1 : k > calls_per_layout - 8 ? 2 : 0);
            Ctx c = ctx(count), expected;
            c.x[1] = channels | 0xab00000000ull, c.fpsr = fpsr;
            expected = c, reference(&expected);
            memset(marked, 0, sizeof marked), marks = 0;
            const int hc = helper_calls;
            CHECK(hos_reverb_8372a5a0(&c, lifted, helper) == 1 && lifted_calls == 0);
            const int want_helper = channels == 4 || window[OBJ + 0x2a1] != 1;
            CHECK(helper_calls - hc == want_helper);
            same();
            CHECK(!memcmp(window + ASP - 0x100, shadow + ASP - 0x100, 0x200));
            CHECK(!memcmp(&c, &expected, sizeof c));
            CHECK(marked[IO >> 12] && marked[(IO + IO_STEP) >> 12]);
            CHECK(marked[(IO + 4 * IO_STEP) >> 12] == (channels == 4));
            CHECK(marked[(IO + 5 * IO_STEP) >> 12] == (channels == 4));
            const int stage1 = window[OBJ + 0x300] && window[OBJ + 0x2a1] != 1;
            const int stage2 = window[OBJ + 0x450] && window[OBJ + 0x2a1] != 1;
            CHECK(marked[line_at(0) >> 12] == stage1 && marked[line_at(4) >> 12] == stage1);
            CHECK(marked[line_at(5) >> 12] == stage2 && marked[line_at(13) >> 12] == stage2);
            fpsr = c.fpsr, calls++, samples += count;
        }
    }
    printf("  %ld consecutive two/four-channel buffers, %ld samples, guest base %#llx\n", calls, samples,
           (unsigned long long)base);
#else
    (void)base, (void)calls_per_layout;
#endif
}

static void sequences24(void) {
#if HAVE_SIMD
    sequences24_at(0, 1200);
    sequences24_at(0x1000000000ull, 80);      /* the audio heap may be above 64 GB */
    sequences24_at(0x7f00000000ull, 80);      /* stacks may be near 2^39 */
    guest_base = 0;
    puts("PASS: on: long two- and four-channel sequences carry the state across every buffer; every sample, every state and frame byte, registers, NZCV, FPSR and page marks equal the independent model after every call, including 64-bit guest addresses");
#endif
}

static void declines(void) {
#if HAVE_SIMD
    static uint8_t before[WINDOW];
    const uint32_t nan = 0x7fc00000u, inf = 0x7f800000u;
    const float big = 3e9f;
    struct { const char *why; uint32_t at; const void *bytes; size_t n; uint64_t fpcr, fpsr, x1, x3; } no[] = {
        {"a NaN in a delay line", LINES + LINE_STEP + 8, &nan, 4, 0, 0x10, 6, 240},
        {"an infinity in the cell line", LINES + 4 * LINE_STEP + 4, &inf, 4, 0, 0x10, 6, 240},
        {"a NaN in a parameter", OBJ + 0x414, &nan, 4, 0, 0x10, 6, 240},
        {"a NaN in stage 2's filter state", OBJ + 0x504, &nan, 4, 0, 0x10, 6, 64},
        {"a level that takes the results past s32", OBJ + 0x2f8, &big, 4, 0, 0x10, 6, 240},
        {"FPCR with FZ", 0, 0, 0, 1u << 24, 0x10, 6, 240},
        {"round toward zero", 0, 0, 0, 3u << 22, 0x10, 6, 240},
        {"FPSR.IXC clear", 0, 0, 0, 0, 0x8f, 6, 240},
        {"no sample", 0, 0, 0, 0, 0x10, 6, 0},
        {"more than 4096 samples", 0, 0, 0, 0, 0x10, 6, 4097},
        {"the effect off", OBJ + 0x2a0, "", 1, 0, 0x10, 6, 240},
        {"a place outside its line", OBJ + 0x4dc, &(int32_t){11}, 4, 0, 0x10, 6, 240},
        {"a line of length 0", OBJ + 0x3d0, &(int32_t){0}, 4, 0, 0x10, 6, 240},
        {"a delay line past the window", OBJ + 0x358, &(uint64_t){WINDOW - 16}, 8, 0, 0x10, 6, 240},
        {"a sample buffer past the window", BLK + 0x20, &(uint64_t){WINDOW - 64}, 8, 0, 0x10, 6, 240},
    };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        object(window), memcpy(shadow, window, WINDOW), input(300, 0);
        Ctx c = ctx(300);
        CHECK(hos_reverb_8372a5a0(&c, lifted, helper) == 1);   /* (a state in use: the lines hold a tail) */
        if (no[i].n) memcpy(window + no[i].at, no[i].bytes, no[i].n);
        input(240, 0);
        memcpy(before, window, WINDOW);
        c = ctx((uint32_t)no[i].x3), c.x[1] = no[i].x1, c.fpcr = no[i].fpcr, c.fpsr = no[i].fpsr;
        Ctx keep = c;
        memset(marked, 0, sizeof marked), marks = 0;
        const int answered = hos_reverb_8372a5a0(&c, lifted, helper);
        const int ctx_diff = memcmp(&c, &keep, sizeof c) != 0, mem_diff = memcmp(before, window, WINDOW) != 0;
        if (answered || ctx_diff || mem_diff || marks) {
            fprintf(stderr, "FAIL: decline %s: answered %d, context %d, memory %d, marks %d\n",
                    no[i].why, answered, ctx_diff, mem_diff, marks);
            exit(1);
        }
    }
    CHECK(lifted_calls == 0);
    puts("PASS: on: a NaN or an infinity in the state or a parameter, results past s32, FPCR not 0, IXC clear, the effect off, a bad place or length, memory past the window and too long a buffer are left to the lifted routine with every byte put back and nothing marked");
#endif
}

static void check_mode(void) {
#if HAVE_SIMD
    object(window), memcpy(shadow, window, WINDOW);
    for (int k = 0; k < 120; k++) {
        const uint32_t count = (uint32_t[]){240, 3, 64}[k % 3];
        input(count, k % 5 == 4 ? 2 : 0);
        Ctx c = ctx(count);
        marks = 0;
        CHECK(hos_reverb_8372a5a0(&c, lifted, helper) == 1 && lifted_calls == k + 1 && !logged_diff && !logged_params && !marks);
        model(shadow, count, 6);
        same();   /* (the lifted routine's result is in memory, and it is the model's) */
    }
    for (int bad = 1; bad <= 3; bad++) {
        lifted_bad = bad;
        input(64, 0);
        Ctx c = ctx(64);
        CHECK(hos_reverb_8372a5a0(&c, lifted, helper) == 1 && logged_diff == bad && !logged_params);
    }
    lifted_bad = 4;
    input(64, 0);
    Ctx c = ctx(64);
    CHECK(hos_reverb_8372a5a0(&c, lifted, helper) == 1 && logged_diff == 3 && logged_params == 1);
    lifted_bad = 0;
    for (uint32_t channels = 2; channels <= 4; channels += 2) {
        object(window), memcpy(shadow, window, WINDOW);
        for (int k = 0; k < 80; k++) {
            const uint32_t count = (uint32_t[]){1, 7, 64, 240}[k % 4];
            input(count, k % 7 == 1 ? 1 : 0);
            Ctx got = ctx(count), expected;
            got.x[1] = channels | 0xab00000000ull, expected = got, reference(&expected);
            const int lc = lifted_calls;
            marks = 0;
            CHECK(hos_reverb_8372a5a0(&got, lifted, helper) == 1 && lifted_calls == lc + 1 && logged_diff == 3 &&
                  logged_params == 1 && !marks);
            same();
            CHECK(!memcmp(window + ASP - 0x100, shadow + ASP - 0x100, 0x200));
            CHECK(!memcmp(&got, &expected, sizeof got));
        }
    }
    object(window), input(64, 0), lifted_bad = 1;
    c = ctx(64), c.x[1] = 4;
    CHECK(hos_reverb_8372a5a0(&c, lifted, helper) == 1 && logged_diff == 4 && logged_params == 1);
    puts("PASS: check: all three layouts keep the lifted result; sample, delay-line and register differences are logged (including a broken four-channel result); a changed parameter is reported separately");
#else
    puts("PASS: check, built without SSE4.1 and fused multiply-add: nothing to compare");
#endif
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "off";
    window = calloc(1, WINDOW), shadow = calloc(1, WINDOW);
    CHECK(window && shadow);
    image();
    if (!strcmp(mode, "off") || !strcmp(mode, "other")) {
        if (!strcmp(mode, "other")) strcpy(hos_main_build_id, "0123456789abcdef");
        object(window), memcpy(shadow, window, WINDOW), input(64, 0);
        Ctx c = ctx(64), keep = c;
        CHECK(hos_reverb_8372a5a0(&c, lifted, helper) == 0 && !memcmp(&c, &keep, sizeof c) && hos_reverb_on_8372a5a0 == 0 && !marks);
        same();
        puts(strcmp(mode, "other") ? "PASS: off: the hook answers nothing and its gate reads 0 after the first call" : "PASS: another game build: off");
        return 0;
    }
    if (!strcmp(mode, "on")) {
        sequences();
        declines();
        sequences24();
        return 0;
    }
    check_mode();
    return 0;
}
'''


def cpu_supports(cc, tmp, features):
    probe = tmp / "cpu.c"
    exe = tmp / ("cpu.exe" if os.name == "nt" else "cpu")
    checks = " && ".join('__builtin_cpu_supports("%s")' % f for f in features)
    probe.write_text('#if defined(__i386__) || defined(__x86_64__)\nint main(void) { __builtin_cpu_init(); return !(%s); }\n#else\nint main(void) { return 1; }\n#endif\n' % checks, encoding="utf-8")
    built = subprocess.run(cc + [str(probe), "-o", str(exe)], capture_output=True)
    return built.returncode == 0 and subprocess.run([str(exe)], capture_output=True).returncode == 0


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or "cc")
    a = p.parse_args()

    out, counts, _ = oot_patches.patch_file(LIFTED, "code_hot.c", True)
    assert counts["fxtriggers gates"] == len(oot_patches.REVERB_GATES) == 1
    head = "void f_8372a5a0(Ctx *__restrict A64_NOESC c) {\n"
    g = oot_patches.REVERB_GATE % (("8372a5a0",) * 3)
    assert out.count(g) == 1 and out.index(g) == out.index(head) + len(head), "the gate is not f_8372a5a0's first statement"
    assert out.count(oot_patches.REVERB_DECL % ("8372a5a0", "8372a5a0")) == 1
    assert "static __attribute__((noinline)) void reverb_lifted_8372a5a0(Ctx *__restrict A64_NOESC c) {\n    c->x[8]=recomp_load8(c,c->x[0] + 672);\n}" in out
    assert "    reverb_lifted_8372a5a0(c);\n" in out
    assert not oot_patches.touches(LIFTED.split('#include "a64.h"\n', 1)[1].split("void f_8372af30", 1)[0])
    assert int("8372a5a0", 16) not in oot_patches.mentioned_addresses()
    assert int("8372af30", 16) not in oot_patches.mentioned_addresses()
    assert "hos_reverb_" not in out[out.index("void f_8372af30(Ctx *__restrict A64_NOESC c) {"):], "another function was gated"
    again, counts2, _ = oot_patches.patch_file(out, "code_hot.c", True)
    assert again == out and counts2["fxtriggers gates"] == 1, "a second run changed the text"
    plain, counts3, _ = oot_patches.patch_file(LIFTED, "code_hot.c", False)
    assert plain == LIFTED and not counts3["fxtriggers gates"], "the gate is made on builds other than the supported one"
    print("PASS: nx2/oot_patches.py: the gate first in f_8372a5a0, once, with its declarations, the supported build only")

    cc = parse_compiler(a.cc)
    if not cc or not shutil.which(cc[0]):
        print("SKIP: no C compiler")
        return
    with tempfile.TemporaryDirectory(prefix="native-reverb-") as tmp:
        tmp = Path(tmp)
        (tmp / "hos.h").write_text(HOS_H, encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        for f in ("oot_reverb.c", "reverb_kernel.c", "reverb_kernel.h"):
            (tmp / f).write_text((ROOT / "host" / f).read_text(encoding="utf-8"), encoding="utf-8")
        simd = ["-msse4.1", "-mfma"]
        variants = [("neither", ["-DREVERB_NO_SIMD"])]
        if cpu_supports(cc, tmp, ("sse4.1", "fma")) and not subprocess.run(cc + ["-x", "c"] + simd + ["-fsyntax-only", str(tmp / "reverb_kernel.c")], capture_output=True).returncode:
            variants.insert(0, ("SSE4.1 and fused multiply-add", simd))
        else:
            print("SKIP: SSE4.1/FMA variant requires compiler and CPU support")
        for tag, extra in variants:
            exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
            subprocess.run(cc + ["-x", "c", "-std=gnu11", "-O2", "-ffp-contract=off", "-Wall", "-Wextra", "-Werror", "-include",
                            ENV_ON_H, "-I", str(tmp)] + extra + [str(tmp / "fixture.c"), str(tmp / "oot_reverb.c"),
                            str(tmp / "reverb_kernel.c"), "-lm", "-o", str(exe)], check=True)
            env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_NATIVE_REVERB")}
            print("built with %s:" % tag)
            for mode, value in (("on", None), ("off", "0"), ("off", "off"), ("on", "1"), ("check", "check"), ("other", "1")):
                run_env = dict(env) if value is None else dict(env, HOS_NATIVE_REVERB=value)
                r = subprocess.run([str(exe), mode], env=run_env, capture_output=True, text=True)
                print("\n".join(line for line in r.stdout.splitlines() if line.startswith(("PASS", "  "))))
                if r.returncode:
                    raise SystemExit("FAIL (%s, %s):\n%s%s" % (mode, value, r.stdout[-2000:], r.stderr[-2000:]))


if __name__ == "__main__":
    main()
