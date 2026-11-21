"""The native particle kernels keep their rule (host/vfx_kernels.c, host/vfx_powf.c; HOS_NATIVE_VFX, host/oot_vfx.c).

What is checked here, with nothing from the game (the kernels' exactness against the game's own routines is an exactness
run outside this repository, which needs the game):
- vfx_frecpe32 against a model of Arm's FPRecipEstimate (the 9-bit RecipEstimate of '1':fraction<22:15>, exponent
  253 - exp) for every sign, exponent and top fraction byte of the kernels' class, and a few values pinned from Arm's
  own description (FRECPE(1.0) = 0x3f7f8000, FRECPE(2.0) = 0x3eff8000, FRECPE(-0.5) = 0xbfff8000);
- vfx_game_powf: y = +1 gives x untouched, y = -1 gives 1 / x (the game's shortcut), and other y the source's powf;
- the gravity step's plain path (no world coordinates) against a scalar model of its instructions: [x0+0x98] =
  powf(air, t), [x0+0x9c..] = t * (scale * 0.01) * direction, each product one rounding;
- the emitter matrix region and the draw-constant block compute the same rotation-scale rows from the same angles,
  scale and vectors (the game has the same instructions in both): their rows must be equal, bit for bit;
- every kernel declines an input outside its class (a NaN, an infinity, a subnormal, a value at 2^63 or below 2^-63),
  a changed constant, an address it cannot reach and an output over one of its inputs, and a declined call writes
  nothing;
- built twice: as the build builds it (the host's -ffp-contract=off) and with fusing allowed everywhere the files do not
  forbid it (clang: -ffp-contract=fast-honor-pragmas, since plain =fast disregards the pragmas; gcc: =fast); the files
  keep the compiler from fusing a product into a sum where the game rounds twice (their pragmas, checked by text), so
  both builds must give the same bytes. A compiler without FMA builds kernels that decline everything: then only that is checked.

python -I -B tests/test_vfx_kernels.py [--cc clang]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from vfx_test_support import compiler, supports_v3

FIXTURE = r'''
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vfx_kernels.h"
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

float vfx_game_powf(float x, float y);
float vfx_or_powf(float x, float y);

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }
static float unit(void) { return (float)(rnd() & 0xffffff) / 16777216.0f; }
static float range_f(float lo, float hi) { return lo + (hi - lo) * unit(); }
static uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float flt(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

/* a guest memory: 0x200000 bytes at 0x20000000, and the image's few constants and pointers the kernels read */
#define MEM_BASE 0x20000000ull
#define MEM_N 0x200000ull
static uint8_t mem[MEM_N];
static uint8_t img_c1[0x5e0], img_c2[16], img_c3[16], img_got[16], img_g[8];
static uint64_t TAB1 = MEM_BASE + 0x1f0000, TAB2 = MEM_BASE + 0x1f0100;
static void *range(uint64_t a, uint64_t n) {
    if (a >= MEM_BASE && n <= MEM_N && a - MEM_BASE <= MEM_N - n) return mem + (a - MEM_BASE);
    if (a >= 0x83ca3000ull && a + n <= 0x83ca3000ull + sizeof img_c1) return img_c1 + (a - 0x83ca3000ull);
    if (a >= 0x83e3ff70ull && a + n <= 0x83e3ff80ull) return img_c2 + (a - 0x83e3ff70ull);
    if (a >= 0x83e412b0ull && a + n <= 0x83e412c0ull) return img_c3 + (a - 0x83e412b0ull);
    if (a >= 0x84ca2be8ull && a + n <= 0x84ca2bf8ull) return img_got + (a - 0x84ca2be8ull);
    if (a >= 0x84cad728ull && a + n <= 0x84cad730ull) return img_g + (a - 0x84cad728ull);
    return NULL;
}
static void put32(uint64_t a, uint32_t v) { memcpy(range(a, 4), &v, 4); }
static void putf(uint64_t a, float v) { memcpy(range(a, 4), &v, 4); }
static void put64(uint64_t a, uint64_t v) { memcpy(range(a, 8), &v, 8); }

static void setup_image(void) {
    static const uint8_t tbl[32] = {4, 5, 6, 7, 8, 9, 10, 11, 0, 1, 2, 3, 12, 13, 14, 15,
                                    8, 9, 10, 11, 0, 1, 2, 3, 4, 5, 6, 7, 12, 13, 14, 15};
    memset(img_c1, 0, sizeof img_c1);
    memcpy(img_c1 + 0x40, tbl, 8), memcpy(img_c1 + 0x180, tbl + 8, 8), memcpy(img_c1 + 0xf8, tbl + 16, 8);
    memcpy(img_c1 + 0x5d8, tbl + 24, 8);
    const float m1[2] = {-1.0f, 0.0f}, p1[2] = {1.0f, 0.0f}, mp[4] = {-1.0f, 1.0f, 0, 0}, pm[4] = {1.0f, -1.0f, 0, 0};
    memcpy(img_c1 + 0x3e0, m1, 8), memcpy(img_c1 + 0x138, p1, 8), memcpy(img_c2, mp, 16), memcpy(img_c3, pm, 16);
    memcpy(img_got, &TAB1, 8), memcpy(img_got + 8, &TAB2, 8);
    /* a sine / cosine polynomial's coefficients (any: the kernels read them; these are the Taylor ones) */
    const float s[5] = {2.48e-8f, 2.7557e-6f, 1.98413e-4f, 8.33333e-3f, 0.1666667f};
    const float c[5] = {2.6e-7f, 2.48016e-5f, 1.388889e-3f, 4.166667e-2f, 0.5f};
    memcpy(range(TAB1, 20), s, 20), memcpy(range(TAB2, 20), c, 20);
    const uint64_t g = MEM_BASE + 0x1f0200;
    memcpy(img_g, &g, 8);
}

/* Arm FPRecipEstimate, single precision, for a normal x whose 1/x is normal (the Arm ARM's pseudocode, by long hand) */
static uint32_t model_frecpe(uint32_t x) {
    const uint32_t e = (x >> 23) & 0xff, top = (x >> 15) & 0xff;
    const uint64_t a = 2 * (256 + top) + 1, b = (1ull << 19) / a, r = (b + 1) >> 1;
    return (x & 0x80000000u) | ((253 - e) << 23) | ((uint32_t)(r - 256) << 15);
}

/* out: what the run leaves, to compare the two builds' */
static FILE *out;

static void test_frecpe(void) {
    int n = 0;
    for (uint32_t s = 0; s < 2; s++)
        for (uint32_t e = 64; e < 190; e++)
            for (uint32_t t = 0; t < 256; t++) {
                const uint32_t x = s << 31 | e << 23 | t << 15 | (rnd() & 0x7fff);
                CHECK(vfx_frecpe32(x) == model_frecpe(x));
                n++;
            }
    CHECK(vfx_frecpe32(0x3f800000u) == 0x3f7f8000u);
    CHECK(vfx_frecpe32(0x40000000u) == 0x3eff8000u);
    CHECK(vfx_frecpe32(0xbf000000u) == 0xbfff8000u);
    printf("frecpe: %d patterns equal to the model\n", n);
}

static void test_powf(void) {
    for (int i = 0; i < 20000; i++) {
        const float x = range_f(1e-3f, 4.0f);
        CHECK(bits(vfx_game_powf(x, 1.0f)) == bits(x));
        CHECK(bits(vfx_game_powf(x, -1.0f)) == bits(1.0f / x));
        const float y = range_f(-4.0f, 4.0f);
        if (fabsf(y) != 1.0f) CHECK(bits(vfx_game_powf(x, y)) == bits(vfx_or_powf(x, y)));
        fwrite(&(float){vfx_or_powf(x, y)}, 4, 1, out);
    }
    printf("powf: the shortcut for y = +-1, the source's for the rest\n");
}

/* the gravity module: M at +0, its vectors at +0x100; the update context X at +0x200 */
#define M (MEM_BASE + 0x1000)
#define X (MEM_BASE + 0x2000)
#define EM (MEM_BASE + 0x3000)
#define ES (MEM_BASE + 0x4000)
#define V (MEM_BASE + 0x6000)

static void grav_scene(int world, float air, float scale, const float g[3]) {
    put64(M + 0x30, V), put64(M + 0x38, V + 0x10), put64(M + 0x40, V + 0x20);
    mem[M + 0x48 - MEM_BASE] = (uint8_t)world;
    putf(V, g[0]), putf(V + 4, g[1]), putf(V + 8, g[2]), putf(V + 0x10, scale), putf(V + 0x20, air);
    put64(X + 8, EM), put64(X + 0x10, ES);
    const float a = range_f(-3, 3);
    const float m[12] = {cosf(a), -sinf(a), 0, range_f(-500, 500), sinf(a), cosf(a), 0, range_f(-500, 500), 0, 0, 1, 7};
    memcpy(range(EM + 0x70, 48), m, 48);
    put64(ES + 0x530, V + 0x30), put64(ES + 0x538, V + 0x40), put64(ES + 0x540, V + 0x50);
    putf(ES + 0x548, 0.5f), putf(ES + 0x54c, 0.25f), putf(ES + 0x550, 0.0f);
    for (int k = 0; k < 3; k++) putf(V + 0x30 + 4 * k, range_f(0.2f, 3)), putf(V + 0x40 + 4 * k, range_f(-360, 360)),
                                putf(V + 0x50 + 4 * k, range_f(-60, 60));
    for (int k = 0; k < 4; k++) putf(MEM_BASE + 0x1f0200 + 0x30 + 4 * k, range_f(-1, 1));
}

static void test_gravity(void) {
    int taken = 0, world_taken = 0;
    for (int i = 0; i < 20000; i++) {
        const int world = (rnd() & 3) == 0 ? 0 : 1;
        const float g[3] = {range_f(-1, 1), range_f(-1, 1), range_f(-1, 1)};
        const float air = range_f(0.5f, 1.0f), scale = range_f(0.1f, 20.0f), t = (rnd() & 1) ? 1.0f : range_f(0.1f, 3.0f);
        grav_scene(world, air, scale, g);
        uint32_t fp = 0, nzcv = 0;
        int why = 0;
        memset(range(M + 0x98, 16), 0xa5, 16);
        const int done = vfx_gravity_81281850(M, X, bits(t), 0, range, &fp, &nzcv, &why);
#ifdef VFX_EXPECT_FMA
        CHECK(done);
#endif
        if (!done) { CHECK(why != 0); continue; }
        taken++;
        CHECK(fp == 0);
        CHECK(nzcv == (world == 1 ? 0x6u : 0x8u));   /* cmp w8, #1: equal (Z C) or below (N) */
        uint32_t o[4];
        memcpy(o, range(M + 0x98, 16), 16);
        fwrite(o, 4, 4, out);
        CHECK(o[0] == bits(vfx_game_powf(air, t)));
        if (world != 1) {   /* the model: t * (scale * 0.01), then each component, one rounding each */
            float k = scale * flt(0x3c23d70au);
            k = t * k;
            for (int c = 0; c < 3; c++) CHECK(o[1 + c] == bits(k * g[c]));
        } else {
            world_taken++;
        }
    }
#ifdef VFX_EXPECT_FMA
    CHECK(taken > 15000);
#endif
    printf("gravity: %d calls taken (%d in world coordinates), the plain path equal to the model\n", taken, world_taken);
}

/* the emitter for the draw block and the region: E at +0x8000 */
#define E2 (MEM_BASE + 0x8000)
#define VV (MEM_BASE + 0xa000)
static void emitter_vectors(void) {
    put64(E2 + 0x530, VV), put64(E2 + 0x538, VV + 0x10), put64(E2 + 0x540, VV + 0x20), put64(E2 + 0x558, VV + 0x30),
        put64(E2 + 0x560, VV + 0x40);
    for (int k = 0; k < 3; k++) {
        putf(VV + 4 * k, range_f(0.1f, 4)), putf(VV + 0x10 + 4 * k, range_f(-720, 720)), putf(VV + 0x20 + 4 * k, range_f(-90, 90));
        putf(VV + 0x30 + 4 * k, range_f(-50, 50)), putf(VV + 0x40 + 4 * k, range_f(-5, 5));
        putf(E2 + 0x548 + 4 * k, range_f(0, 3)), putf(E2 + 0x568 + 4 * k, range_f(0, 3));
    }
    for (int k = 0; k < 16; k++) putf(E2 + 0xac0 + 4 * k, range_f(-2, 2));
}

static void fill_draw_in(VfxDrawIn *in) {
    const uint8_t *E = (const uint8_t *)range(E2, 0x600);
    memcpy(in->base, range(VV + 0x10, 12), 12), memcpy(in->rate, range(VV + 0x20, 12), 12), memcpy(in->k, E + 0x548, 12);
    memcpy(in->base2, range(VV + 0x30, 12), 12), memcpy(in->rate2, range(VV + 0x40, 12), 12), memcpy(in->k2, E + 0x568, 12);
    memcpy(in->scale, range(VV, 12), 12);
    for (int k = 0; k < 16; k++) in->m70[k] = bits(range_f(-2, 2)), in->m270[k] = rnd();
    in->m70[15] = bits(1.0f);
    for (int k = 0; k < 4; k++) in->q2b0[k] = rnd(), in->q300[k] = rnd(), in->ea0[k] = rnd();
    for (int k = 0; k < 8; k++) in->g320[k] = rnd();
    in->e4 = rnd(), in->dc = rnd(), in->e0 = rnd(), in->d4 = rnd(), in->d8 = rnd();
    memcpy(&in->c1, range(TAB1, 4), 4), memcpy(in->t1, range(TAB1 + 4, 16), 16);
    memcpy(&in->c2, range(TAB2, 4), 4), memcpy(in->t2, range(TAB2 + 4, 16), 16);
}

static void test_rows(void) {
    int n = 0;
    static uint8_t buf[0x1d0], frame[0x90];
    for (int i = 0; i < 20000; i++) {
        emitter_vectors();
        VfxDrawIn in;
        fill_draw_in(&in);
        int why = 0;
        const int a = vfx_draw_block_81260600(&in, buf, frame, &why);
        const int b = vfx_emitter_rows_8125f840(E2, E2 + 0xac0, range, &why);
#ifdef VFX_EXPECT_FMA
        CHECK(a && b);
#endif
        if (!a || !b) continue;
        n++;
        const uint8_t *rows = (const uint8_t *)range(E2 + 0xa80, 0x40);
        /* the draw block's first pass: rows at +0xc0, +0xd0, +0xe0 and the vector at +0xf0 (w 1 there, 0 in the region) */
        CHECK(!memcmp(rows, buf + 0xc0, 0x30));
        CHECK(!memcmp(rows + 0x30, buf + 0xf0, 12));
        CHECK(!memcmp(range(E2 + 0xb00, 0x40), range(E2 + 0xac0, 0x40), 0x40));
        fwrite(buf, 1, sizeof buf, out), fwrite(frame, 1, sizeof frame, out), fwrite(rows, 1, 0x40, out);
    }
    printf("rows: %d pairs, the region's rows equal to the draw block's\n", n);
}

static int wrote(const uint8_t *before, uint64_t a, size_t n) { return memcmp(before, range(a, n), n) != 0; }

static void test_declines(void) {
    static const uint32_t bad[] = {0x7fc00000u, 0xff800000u, 0x7f800000u, 0x00000001u, 0x807fffffu, 0x5f000000u,
                                   0xdf000000u, 0x1fffffffu, 0x9fffffffu};
    int n = 0;
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        /* gravity: a bad scale, direction component or time factor */
        const float g[3] = {0.0f, -1.0f, 0.0f};
        for (int where = 0; where < 3; where++) {
            grav_scene(where == 2 ? 0 : 1, 0.98f, 9.8f, g);
            if (where == 0) put32(V + 0x10, bad[i]);
            if (where == 1) put32(V + 4, bad[i]);
            uint8_t before[16];
            memcpy(before, range(M + 0x98, 16), 16);
            uint32_t fp, nz;
            int why = 0;
            CHECK(!vfx_gravity_81281850(M, X, where == 2 ? bad[i] : bits(1.0f), 0, range, &fp, &nz, &why));
            CHECK(!wrote(before, M + 0x98, 16));
            n++;
        }
        /* the region: a bad angle or scale */
        emitter_vectors();
        put32((i & 1) ? VV + 0x14 : VV + 4, bad[i]);
        uint8_t b1[0x40], b2[0x40];
        memcpy(b1, range(E2 + 0xa80, 0x40), 0x40), memcpy(b2, range(E2 + 0xb00, 0x40), 0x40);
        int why = 0;
        CHECK(!vfx_emitter_rows_8125f840(E2, E2 + 0xac0, range, &why));
        CHECK(!wrote(b1, E2 + 0xa80, 0x40) && !wrote(b2, E2 + 0xb00, 0x40));
        /* the draw block: a bad matrix entry */
        VfxDrawIn in;
        emitter_vectors();
        fill_draw_in(&in);
        in.m70[rnd() % 15] = bad[i];
        static uint8_t buf[0x1d0], frame[0x90];
        CHECK(!vfx_draw_block_81260600(&in, buf, frame, &why));
        n += 2;
    }
    /* an output over an input, an address out of reach, a changed constant */
    emitter_vectors();
    put64(E2 + 0x530, E2 + 0xa84);   /* (the scale read where the rows go) */
    int why = 0;
    uint8_t b1[0x40];
    memcpy(b1, range(E2 + 0xa80, 0x40), 0x40);
    CHECK(!vfx_emitter_rows_8125f840(E2, E2 + 0xac0, range, &why) && !wrote(b1, E2 + 0xa80, 0x40));
    emitter_vectors();
    put64(E2 + 0x538, 0x12345678ull);
    CHECK(!vfx_emitter_rows_8125f840(E2, E2 + 0xac0, range, &why));
    emitter_vectors();
    img_c3[0] ^= 1;
    vfx_kernels_reset_consts();
    CHECK(!vfx_emitter_rows_8125f840(E2, E2 + 0xac0, range, &why));
    img_c3[0] ^= 1;
    vfx_kernels_reset_consts();
    n += 3;
    printf("declines: %d cases declined, nothing written\n", n);
}

int main(int argc, char **argv) {
    out = fopen(argc > 1 ? argv[1] : "out.bin", "wb");
    setup_image();
    test_frecpe();
    test_powf();
    test_gravity();
    test_rows();
    test_declines();
    fclose(out);
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc")
    a = p.parse_args()
    for f, want in (("vfx_kernels.c", ("#pragma clang fp contract(off)", '#pragma GCC optimize("fp-contract=off")')),
                    ("vfx_powf.c", ("#pragma clang fp contract(on)",))):
        src = (ROOT / "host" / f).read_text(encoding="utf-8")
        for w in want:
            assert w in src, "host/%s no longer holds %s" % (f, w)
    cc = compiler(a.cc)
    if not cc:
        print("SKIP: no C compiler")
        return
    with tempfile.TemporaryDirectory(prefix="vfx-kernels-") as tmp:
        tmp = Path(tmp)
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        exe = tmp / ("fixture_nofma" + (".exe" if os.name == "nt" else ""))
        r = subprocess.run([cc, "-std=gnu11", "-O2", "-march=x86-64-v2", "-I", str(ROOT / "host"),
                            str(tmp / "fixture.c"), str(ROOT / "host" / "vfx_kernels.c"), str(ROOT / "host" / "vfx_powf.c"),
                            "-o", str(exe), "-lm"], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL: the build without FMA:\n%s" % r.stderr)
        r = subprocess.run([str(exe), str(tmp / "out_nofma.bin")], capture_output=True, text=True)
        if r.returncode or "gravity: 0 calls taken" not in r.stdout:
            raise SystemExit("FAIL: without FMA the kernels must decline every call:\n%s%s" % (r.stdout, r.stderr))
        print("PASS: without FMA every call declined")
        if not supports_v3(cc, tmp):
            print("SKIP: v3 fixtures (CPU or OS does not support them)")
            return
        outs = []
        fast = "-ffp-contract=fast-honor-pragmas" if "clang" in os.path.basename(cc) else "-ffp-contract=fast"
        for tag, extra in (("as built", ["-ffp-contract=off"]), (fast[1:], [fast])):
            exe = tmp / ("fixture_%d%s" % (len(outs), ".exe" if os.name == "nt" else ""))
            r = subprocess.run([cc, "-std=gnu11", "-O2", "-march=x86-64-v3", "-DVFX_EXPECT_FMA", "-Wall", "-Wextra",
                                "-I", str(ROOT / "host")] + extra +
                               [str(tmp / "fixture.c"), str(ROOT / "host" / "vfx_kernels.c"),
                                str(ROOT / "host" / "vfx_powf.c"), "-o", str(exe), "-lm"], capture_output=True, text=True)
            if r.returncode:
                raise SystemExit("FAIL: the build (%s):\n%s" % (tag, r.stderr))
            o = tmp / ("out_%d.bin" % len(outs))
            r = subprocess.run([str(exe), str(o)], capture_output=True, text=True)
            sys.stdout.write(r.stdout)
            if r.returncode:
                raise SystemExit("FAIL (%s):\n%s" % (tag, r.stderr))
            outs.append(o.read_bytes())
        if outs[0] != outs[1]:
            raise SystemExit("FAIL: the kernels give other bytes with %s: a product got fused" % fast)
        print("PASS: the same bytes with %s" % fast)


if __name__ == "__main__":
    main()
