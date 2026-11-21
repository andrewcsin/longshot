"""host/vfx_emission.c (HOS_NATIVE_VFX: an emitter's emission step, the game's f_8128b800), with nothing from the game:

- the fmodf it absorbs (the game's f_85758cc0, FPCR 0): fmod's result is always exactly representable, so for finite x
  and finite nonzero y it must be the C library's fmodf bit for bit, the sign of a zero result included: random pairs
  over every exponent, near multiples, subnormals, equal magnitudes, and huge quotients;
- fmodf of an infinite x or a zero y takes the game's x * y / (x * y) (through the lift's helpers, here stand-ins with
  Arm's default NaN): 0x7fc00000;
- the routine declines with nothing written when the module, the context or the frame is not in a host range.
The routine's results are proven against the game in Unicorn offline (the OoT-Modding tools); not here.

python -I -B tests/test_vfx_emission.py [--cc clang]
"""
import argparse
import os
import random
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from vfx_test_support import compiler, supports_v3

HEADER = r'''
#include <stdint.h>
#include <string.h>
typedef struct Ctx { uint64_t x[32]; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; uint8_t n, z, c, v; } Ctx;
#define A64_POLL(c) ((void)0)
#define RECOMP_FPX_OPEN(c) ((void)(c), 1)
void a64_icall(Ctx *c, uint64_t t);
#define A64_ICALL(c, t) a64_icall(c, t)
void *test_range(uint64_t a, uint64_t n);
#define VE8_RANGE_FN test_range
#define VE8_MARK(p, n) ((void)0)
static inline float t_f(uint64_t b) { float f; uint32_t w = (uint32_t)b; memcpy(&f, &w, 4); return f; }
static inline uint64_t t_b(float f) { uint32_t w; memcpy(&w, &f, 4); return w; }
static inline uint64_t a64_fpx_hot_add32_add32(Ctx *c, uint64_t a, uint64_t b) { (void)c; return t_b(t_f(a) + t_f(b)); }
static inline uint64_t a64_fpx_hot_sub32_sub32(Ctx *c, uint64_t a, uint64_t b) { (void)c; return t_b(t_f(a) - t_f(b)); }
/* (the lift's divide: Arm's default NaN for an invalid operation, where x86 would give 0xffc00000) */
static inline uint64_t a64_fpx_hot_div32_div32(Ctx *c, uint64_t a, uint64_t b) {
    (void)c; const float r = t_f(a) / t_f(b); return r != r && t_f(a) == t_f(a) && t_f(b) == t_f(b) ? 0x7fc00000u : t_b(r);
}
static inline uint64_t a64_fpx_hot_mul32_fma32(Ctx *c, uint64_t a, uint64_t b, uint64_t z) { (void)c, (void)z; return t_b(t_f(a) * t_f(b)); }
static inline uint64_t a64_fpx_hot_fma32_fma32(Ctx *c, uint64_t a, uint64_t b, uint64_t d) { (void)c; return t_b(__builtin_fmaf(t_f(a), t_f(b), t_f(d))); }
static inline uint64_t recomp_fp_to_int(uint64_t b, unsigned fb, unsigned ib, unsigned s, unsigned rm, uint64_t fpcr, uint64_t *fpsr) {
    (void)fb, (void)ib, (void)s, (void)rm, (void)fpcr, (void)fpsr; return (uint64_t)(int64_t)(int32_t)t_f(b);
}
static inline uint64_t recomp_fixed_to_fp(uint64_t b, unsigned fb, unsigned ib, unsigned f, unsigned s, uint64_t fpcr, uint64_t *fpsr) {
    (void)fb, (void)ib, (void)f, (void)fpcr, (void)fpsr; return s ? t_b((float)(int32_t)(uint32_t)b) : t_b((float)(uint32_t)b);
}
extern uint8_t t_mem[1 << 16];
static inline uint64_t recomp_load64(Ctx *c, uint64_t a) { uint64_t v; (void)c; memcpy(&v, t_mem + (a & 0xffff), 8); return v; }
static inline uint64_t recomp_load32(Ctx *c, uint64_t a) { uint32_t v; (void)c; memcpy(&v, t_mem + (a & 0xffff), 4); return v; }
static inline uint64_t recomp_load8(Ctx *c, uint64_t a) { (void)c; return t_mem[a & 0xffff]; }
'''

FIXTURE = r'''
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "vfx_emission_test.h"
#include "vfx_emission.h"
uint8_t t_mem[1 << 16];
void a64_icall(Ctx *c, uint64_t t) { (void)c, (void)t; abort(); }
void *test_range(uint64_t a, uint64_t n) { (void)a, (void)n; return NULL; }   /* (nothing in range: the routine declines) */
int main(void) {
    char op[16];
    unsigned long long a, b;
    while (scanf("%15s", op) == 1) {
        if (!strcmp(op, "fmodf")) {
            scanf("%llx %llx", &a, &b);
            Ctx c;
            memset(&c, 0, sizeof c);
            c.fpsr = 0x10;
            const uint32_t r = vfx_emission_fmodf(&c, (uint32_t)a, (uint32_t)b);
            printf("%08x %08x\n", r, (uint32_t)t_b(fmodf(t_f(a), t_f(b))));
        } else if (!strcmp(op, "decline")) {
            static uint8_t before[sizeof t_mem];
            for (size_t i = 0; i < sizeof t_mem; i++) t_mem[i] = (uint8_t)(i * 13 + 5);
            memcpy(before, t_mem, sizeof t_mem);
            Ctx k;
            memset(&k, 0, sizeof k);
            k.x[0] = 0x2000, k.x[1] = 0x3000, k.x[31] = 0x8000, k.fpsr = 0x10;
            const Ctx k0 = k;
            VfxEmissionStats st;
            memset(&st, 0, sizeof st);
            const int done = vfx_emission_8128b800(&k, (VfxEmitBlockFn)0x1, &st);
            printf("%d\n", done == 0 && !memcmp(before, t_mem, sizeof t_mem) && !memcmp(&k, &k0, sizeof k));
        }
        fflush(stdout);
    }
    return 0;
}
'''


def f2b(x):
    return struct.unpack('<I', struct.pack('<f', x))[0]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc")
    a = p.parse_args()
    cc = compiler(a.cc)
    if not cc:
        print("SKIP: no C compiler")
        return
    rng = random.Random(11)
    with tempfile.TemporaryDirectory(prefix="vfx-emission-") as tmp:
        tmp = Path(tmp)
        (tmp / "vfx_emission_test.h").write_text(HEADER, encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
        base = tmp / ("fixture_base.exe" if os.name == "nt" else "fixture_base")
        r = subprocess.run([cc, "-std=gnu11", "-O2", "-march=x86-64-v2", "-ffp-contract=off", "-DVFX_EMISSION_TEST",
                            "-I", str(tmp), "-I", str(ROOT / "host"), str(tmp / "fixture.c"),
                            str(ROOT / "host" / "vfx_emission.c"), str(ROOT / "host" / "vfx_kernels.c"),
                            str(ROOT / "host" / "vfx_powf.c"), "-o", str(base)] + (["-lm"] if os.name != "nt" else []),
                           capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL: baseline build:\n" + r.stderr)
        r = subprocess.run([str(base)], input="decline\n", capture_output=True, text=True)
        if r.returncode or r.stdout.strip() != "1":
            raise SystemExit("FAIL: baseline decline: " + r.stdout + r.stderr)
        v3 = supports_v3(cc, tmp)
        r = subprocess.run([cc, "-std=gnu11", "-O2", "-march=x86-64-v3" if v3 else "-march=x86-64-v2", "-ffp-contract=off", "-Wall", "-Wextra",
                            "-DVFX_EMISSION_TEST", "-I", str(tmp), "-I", str(ROOT / "host"), str(tmp / "fixture.c"),
                            str(ROOT / "host" / "vfx_emission.c"), str(ROOT / "host" / "vfx_kernels.c"),
                            str(ROOT / "host" / "vfx_powf.c"), "-o", str(exe)] + (["-lm"] if os.name != "nt" else []),
                           capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL: the build:\n" + r.stderr)
        if not v3:
            print("SKIP: v3 fixture (CPU or OS does not support it); checking baseline")
        pairs = []
        for _ in range(60000):   # (any finite x, any finite nonzero y: every exponent pair)
            x = rng.randrange(1 << 31) & 0x7f7fffff | (rng.randrange(2) << 31)
            y = rng.randrange(1 << 31) & 0x7f7fffff | (rng.randrange(2) << 31)
            if y & 0x7fffffff:
                pairs.append((x, y))
        for _ in range(20000):   # (near multiples, equal magnitudes, small quotients: the usual time / rate case)
            y = rng.uniform(0.001, 1000.0)
            k = rng.randrange(0, 2000)
            x = y * k + rng.choice([0.0, 1e-7, -1e-7, y / 2, y * 0.999999])
            pairs.append((f2b(x), f2b(y)))
            pairs.append((f2b(-x), f2b(y)))
            pairs.append((f2b(y), f2b(y)))
        for _ in range(5000):    # (subnormals)
            pairs.append((rng.randrange(1, 1 << 23), rng.randrange(1, 1 << 23)))
            pairs.append((rng.randrange(1 << 31) & 0x7f7fffff, rng.randrange(1, 1 << 23)))
        qs = ["fmodf %x %x" % xy for xy in pairs]
        nan_cases = [(0x7f800000, f2b(3.0)), (0xff800000, f2b(3.0)), (f2b(5.0), 0), (f2b(5.0), 0x80000000)]
        qs += ["fmodf %x %x" % xy for xy in nan_cases]
        qs.append("decline")
        r = subprocess.run([str(exe)], input="\n".join(qs) + "\n", capture_output=True, text=True)
        out = r.stdout.split("\n")
        bad = [(q, o) for q, o in zip(qs[:len(pairs)], out) if len(o.split()) != 2 or o.split()[0] != o.split()[1]]
        nans = [o.split()[0] for o in out[len(pairs):len(pairs) + len(nan_cases)]]
        print("emission: fmodf %d finite pairs against the C library's, %d NaN cases; the decline" % (len(pairs), len(nan_cases)))
        if r.returncode or bad or nans != ["7fc00000"] * len(nan_cases) or out[len(qs) - 1].strip() != "1":
            raise SystemExit("FAIL: %d differ (e.g. %s); NaNs %s; decline %r" % (len(bad), bad[:4], nans, out[len(qs) - 1:len(qs)]))
        print("PASS")


if __name__ == "__main__":
    main()
