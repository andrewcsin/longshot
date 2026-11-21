"""host/vfx_velocity.c (HOS_NATIVE_VFX: the initial-velocity particle module's emit callback, the game's f_8127a980): its
exact pieces against models written here from their definitions, and its declines, with nothing from the game:

- FRSQRTE (single precision, positive normal inputs): every exponent with every 8-bit fraction prefix (the estimate
  depends on nothing else) and the low bits varied, against Arm's FPRSqrtEstimate / RecipSqrtEstimate pseudo-code
  (without FEAT_RPRES), written out here;
- FRINTA (round to the nearest integer, ties away from zero, single precision): halves, near-halves, large values,
  zeros and random values, against exact rational rounding;
- one TinyMT32 step with the parameters of nn::util::TinyMt (mat1 0x8f7011ee, mat2 0xfc78ff1f, tmat 0x3793fdff): next
  state then temper, on random states, against TinyMT32's reference algorithm written out here;
- the routine declines with nothing written when the fast-float gate is closed or the module is not in a host range.
The whole routine's results are proven against the game in Unicorn offline (the OoT-Modding tools); not here.

python -I -B tests/test_vfx_velocity.py [--cc clang]
"""
import argparse
import os
import random
import struct
import subprocess
import sys
import tempfile
from fractions import Fraction
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from vfx_test_support import compiler, supports_v3

HEADER = r'''
#include <stdint.h>
#include <string.h>
typedef struct Ctx { uint64_t x[32]; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; uint8_t n, z, c, v; } Ctx;
extern int t_gate;
#define RECOMP_FPX_OPEN(c) ((void)(c), t_gate)
void *test_range(uint64_t a, uint64_t n);
#define VV_RANGE_FN test_range
#define VV_MARK(p, n) ((void)0)
'''

FIXTURE = r'''
#include <stdio.h>
#include <stdlib.h>
#include "vfx_velocity_test.h"
#include "vfx_velocity.h"
int t_gate = 1;
static uint8_t mem[1 << 16];
void *test_range(uint64_t a, uint64_t n) { return a >= 0x10000 && a + n <= 0x10000 + sizeof mem ? mem + (a - 0x10000) : NULL; }
int main(int argc, char **argv) {
    char op[16];
    unsigned long long a, b, c, d;
    while (scanf("%15s", op) == 1) {
        if (!strcmp(op, "rsqrte")) { scanf("%llx", &a); printf("%08x\n", vfx_velocity_frsqrte32((uint32_t)a)); }
        else if (!strcmp(op, "frinta")) { scanf("%llx", &a); printf("%08x\n", vfx_velocity_frinta32((uint32_t)a)); }
        else if (!strcmp(op, "tinymt")) {
            scanf("%llx %llx %llx %llx", &a, &b, &c, &d);
            uint32_t st[4] = {(uint32_t)a, (uint32_t)b, (uint32_t)c, (uint32_t)d};
            const uint32_t r = vfx_velocity_tinymt32(st);
            printf("%08x %08x %08x %08x %08x\n", r, st[0], st[1], st[2], st[3]);
        } else if (!strcmp(op, "decline")) {   /* gate closed, then the module out of range: nothing written */
            for (size_t i = 0; i < sizeof mem; i++) mem[i] = (uint8_t)(i * 37 + 11);
            static uint8_t before[sizeof mem];
            memcpy(before, mem, sizeof mem);
            Ctx k;
            memset(&k, 0, sizeof k);
            k.x[0] = 0x12000, k.x[1] = 0x13000, k.x[2] = 0x14000, k.x[31] = 0x1f000, k.fpsr = 0x10;
            const Ctx k0 = k;
            int why = -1, ok = 1;
            t_gate = 0;
#if defined(__FMA__) && defined(__SSE4_1__)
            ok &= vfx_velocity_8127a980(&k, &why, NULL) == 0 && why == VV_FPX;
#else
            ok &= vfx_velocity_8127a980(&k, &why, NULL) == 0 && why == VV_NO_FMA;
#endif
            t_gate = 1;
            k.x[0] = 0x900000;
            ok &= vfx_velocity_8127a980(&k, &why, NULL) == 0 && (why == VV_RANGE || why == VV_NO_FMA);
            k.x[0] = k0.x[0];
            ok &= !memcmp(before, mem, sizeof mem) && !memcmp(&k, &k0, sizeof k);
            printf("%d\n", ok);
        }
        fflush(stdout);
    }
    (void)argc, (void)argv;
    return 0;
}
'''


def recip_sqrt_estimate(a):
    """Arm ARM RecipSqrtEstimate (without FEAT_RPRES): 128 <= a < 512 -> 256 <= r < 512"""
    if a < 256:
        a = a * 2 + 1
    else:
        a = (a >> 1) << 1
        a = (a + 1) * 2
    b = 512
    while a * (b + 1) * (b + 1) < (1 << 28):
        b += 1
    return (b + 1) // 2


def frsqrte32(x):
    """Arm FPRSqrtEstimate, single precision, positive normal x"""
    e, f = x >> 23, x & 0x7fffff
    scaled = (256 | (f >> 15)) if e % 2 == 0 else (128 | (f >> 16))
    return (((380 - e) // 2) << 23) | ((recip_sqrt_estimate(scaled) & 0xff) << 15)


def frinta32(x):
    """nearest integer, ties away from zero, as a float32 (exact: every finite float32 is a fraction)"""
    s, e, f = x >> 31, (x >> 23) & 0xff, x & 0x7fffff
    if e == 0xff or e >= 150:
        return x                               # (inf / NaN untouched here; >= 2^23 already integral)
    v = Fraction(f if e == 0 else f | 0x800000, 1) * Fraction(2) ** ((1 if e == 0 else e) - 150)
    n = int(v)
    if v - n >= Fraction(1, 2):
        n += 1
    r = struct.unpack('<I', struct.pack('<f', float(n)))[0]
    return r | (s << 31)                       # (a zero keeps its sign)


M32 = 0xffffffff


def tinymt32(st):
    mat1, mat2, tmat = 0x8f7011ee, 0xfc78ff1f, 0x3793fdff
    y = st[3]
    x = (st[0] & 0x7fffffff) ^ st[1] ^ st[2]
    x ^= (x << 1) & M32
    y ^= (y >> 1) ^ x
    st = [st[1], st[2], x ^ ((y << 10) & M32), y]
    if y & 1:
        st[1] ^= mat1
        st[2] ^= mat2
    t0 = st[3]
    t1 = (st[0] + (st[2] >> 8)) & M32
    t0 ^= t1
    if t1 & 1:
        t0 ^= tmat
    return t0, st


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc")
    a = p.parse_args()
    cc = compiler(a.cc)
    if not cc:
        print("SKIP: no C compiler")
        return
    rng = random.Random(7)
    with tempfile.TemporaryDirectory(prefix="vfx-velocity-") as tmp:
        tmp = Path(tmp)
        (tmp / "vfx_velocity_test.h").write_text(HEADER, encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
        base = tmp / ("fixture_base.exe" if os.name == "nt" else "fixture_base")
        r = subprocess.run([cc, "-std=gnu11", "-O2", "-march=x86-64-v2", "-ffp-contract=off", "-DVFX_VELOCITY_TEST",
                            "-I", str(tmp), "-I", str(ROOT / "host"), str(tmp / "fixture.c"),
                            str(ROOT / "host" / "vfx_velocity.c"), "-o", str(base)], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL: baseline build:\n" + r.stderr)
        r = subprocess.run([str(base)], input="decline\n", capture_output=True, text=True)
        if r.returncode or r.stdout.strip() != "1":
            raise SystemExit("FAIL: baseline decline: " + r.stdout + r.stderr)
        if not supports_v3(cc, tmp):
            print("SKIP: v3 fixture (CPU or OS does not support it); baseline decline passed")
            return
        r = subprocess.run([cc, "-std=gnu11", "-O2", "-march=x86-64-v3", "-ffp-contract=off", "-Wall", "-Wextra",
                            "-DVFX_VELOCITY_TEST", "-I", str(tmp), "-I", str(ROOT / "host"), str(tmp / "fixture.c"),
                            str(ROOT / "host" / "vfx_velocity.c"), "-o", str(exe)], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL: the build:\n" + r.stderr)
        qs, want = [], []
        for e in range(1, 255):
            for top in range(256):
                x = (e << 23) | (top << 15) | rng.randrange(1 << 15)
                qs.append("rsqrte %x" % x), want.append("%08x" % frsqrte32(x))
        frs = [0, 0x80000000, 0x3f000000, 0xbf000000, 0x3fc00000, 0xbfc00000, 0x40200000, 0x4b000000, 0x4affffff, 0x7f7fffff,
               0x3effffff, 0x3f000001, 0x00000001, 0x80000001]
        frs += [rng.randrange(1 << 32) & 0x7f7fffff | (rng.randrange(2) << 31) for _ in range(20000)]
        frs += [struct.unpack('<I', struct.pack('<f', n + 0.5))[0] for n in range(-3000, 3000)]
        for x in frs:
            qs.append("frinta %x" % x), want.append("%08x" % frinta32(x))
        for _ in range(20000):
            st = [rng.randrange(1 << 32) for _ in range(4)]
            r0, st2 = tinymt32(st)
            qs.append("tinymt %x %x %x %x" % tuple(st)), want.append("%08x %08x %08x %08x %08x" % (r0, *st2))
        qs.append("decline"), want.append("1")
        r = subprocess.run([str(exe)], input="\n".join(qs) + "\n", capture_output=True, text=True)
        got = r.stdout.split("\n")
        bad = [(q, w, g) for q, w, g in zip(qs, want, got) if w != g.strip()]
        n = {k: sum(q.startswith(k) for q in qs) for k in ("rsqrte", "frinta", "tinymt")}
        print("velocity: FRSQRTE %d, FRINTA %d, TinyMT32 %d inputs against the models; the declines" % (n["rsqrte"], n["frinta"],
                                                                                                      n["tinymt"]))
        if r.returncode or len(got) < len(qs) or bad:
            raise SystemExit("FAIL: %d differ, e.g. %s" % (len(bad), bad[:5]))
        print("PASS")


if __name__ == "__main__":
    main()
