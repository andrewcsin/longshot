"""The vendored maths' own results, frozen once: does this compiler build host/libm to the same bits?

host/libm (Arm optimized-routines 23.01, musl 1.2.5) is built with contraction on (nx2/build.py LIBM_CPU), so a
compiler that fuses a multiply-add another way gives other bits. tests/libm_pins.txt holds 4,160 results: the inputs
come from the generator below (splitmix64 from a fixed seed, plus special values: zeros, ones, powers of two, the
functions' range edges, and witnesses: draws that the same sources built without contraction answer differently),
the results from host/libm compiled with nx2/build.py's LIBM_* flags and run once (--regen; the file's header names
the compiler and the date). No game file is read to make or to check them.

What a mismatch shows: this compiler or these flags build the vendored sources to bits other than the build that wrote
the file. What a pass does not show: that the results equal the game's. That compare is not in the repository.

    python -I -B tests/test_libm_pins.py [--cc <compiler>]           check
    python -I -B tests/test_libm_pins.py --regen [--cc <compiler>]   write tests/libm_pins.txt again (review the diff)

The compiler: --cc, else $CC, else LONGSHOT_MINGW's clang, else clang / gcc / cc on PATH, else the build's own
(tests/test_fpx_sticky.py compiler). Skipped (exit 0) on a host that is not x86-64, without a C compiler (or with one
that cannot build a C program here), or on a CPU without x86-64-v3 (the objects are built for it).
"""
import argparse
import contextlib
import datetime
import io
import math
import os
import platform
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))   # (python -I leaves the check's own folder off the path)
sys.path.insert(0, os.path.join(ROOT, "nx2"))
from test_fpx_sticky import compiler, target_flags  # noqa: E402

LIBM = os.path.join(ROOT, "host", "libm")
PINS = os.path.join(ROOT, "tests", "libm_pins.txt")
SEED = 20261121
COUNT = {"rn": 256, "fz": 64}   # (pins a function and mode: 13 functions, 4,160 in all)
NAMES = ("powf", "expf", "exp2f", "sinf", "cosf", "sincosf", "logf", "log2f", "log10f", "fmodf", "atan2f", "acos",
         "acosf")
# The witnesses: contraction changes few results (in 16 M draws: musl's acos about 1 in 360, its acosf about 1 in
# 34,000; Arm's powf once, its other functions here never), so random draws alone may hold none. --regen also builds the sources with PROBE in
# place of the build's flag and puts into each function's nearest set the first draws of its own probe stream that the
# two builds answer differently (at most WITNESSES, of PROBE_MAX draws).
PROBE = {"-ffp-contract=on": "-ffp-contract=off"}
WITNESSES, PROBE_CHUNK, PROBE_MAX = 8, 1 << 14, 1 << 17

DRIVER = r'''
#include <cpuid.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>
float libm_or_sinf(float);
float libm_or_cosf(float);
void libm_or_sincosf(float, float *, float *);
float libm_or_powf(float, float);
float libm_or_expf(float);
float libm_or_exp2f(float);
float libm_or_logf(float);
float libm_or_log2f(float);
float libm_mu_fmodf(float, float);
float libm_mu_log10f(float);
float libm_mu_atan2f(float, float);
float libm_mu_acosf(float);
double libm_mu_acos(double);
static uint32_t u32f(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float f32u(const char *s) { uint32_t u = (uint32_t)strtoul(s, 0, 16); float f; memcpy(&f, &u, 4); return f; }
/* x86-64-v3, as host/oot_libm.c asks for it before it calls these objects */
static int v3(void) {
    unsigned a, b, c, d, c1 = 0, b7 = 0, cx = 0;
    const unsigned need1 = (1u << 9) | (1u << 12) | (1u << 13) | (1u << 19) | (1u << 20) | (1u << 22) | (1u << 23) |
                           (1u << 27) | (1u << 28) | (1u << 29);
    const unsigned need7 = (1u << 3) | (1u << 5) | (1u << 8), needx = (1u << 0) | (1u << 5);
    if (__get_cpuid(1, &a, &b, &c, &d)) c1 = c;
    if (__get_cpuid_count(7, 0, &a, &b, &c, &d)) b7 = b;
    if (__get_cpuid(0x80000001u, &a, &b, &c, &d)) cx = c;
    if ((c1 & need1) != need1 || (b7 & need7) != need7 || (cx & needx) != needx) return 0;
    unsigned lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return (lo & 6u) == 6u;
}
/* each input line "name mode a [b]" gives one output line: the result's bits (sincosf: sine, cosine) */
int main(int argc, char **argv) {
    if (!v3()) return 3;
    FILE *f = fopen(argv[1], "r");
    if (!f) return 2;
    char line[256], name[32], mode[8], a[32], b[32];
    while (fgets(line, sizeof line, f)) {
        int k = sscanf(line, "%31s %7s %31s %31s", name, mode, a, b);
        if (k < 3) return 2;
        _mm_setcsr(strcmp(mode, "fz") ? 0x1F80u : 0x9FC0u);   /* nearest; or flush-to-zero and denormals-are-zero */
        float r;
        if (!strcmp(name, "powf")) r = libm_or_powf(f32u(a), f32u(b));
        else if (!strcmp(name, "fmodf")) r = libm_mu_fmodf(f32u(a), f32u(b));
        else if (!strcmp(name, "atan2f")) r = libm_mu_atan2f(f32u(a), f32u(b));
        else if (!strcmp(name, "sincosf")) {
            float s, c;
            libm_or_sincosf(f32u(a), &s, &c);
            printf("%08x %08x\n", u32f(s), u32f(c));
            continue;
        } else if (!strcmp(name, "acos")) {
            uint64_t u = strtoull(a, 0, 16), o;
            double d, y;
            memcpy(&d, &u, 8);
            y = libm_mu_acos(d);
            memcpy(&o, &y, 8);
            printf("%016llx\n", (unsigned long long)o);
            continue;
        } else {
            float (*fn)(float) = 0;
            if (!strcmp(name, "sinf")) fn = libm_or_sinf;
            else if (!strcmp(name, "cosf")) fn = libm_or_cosf;
            else if (!strcmp(name, "expf")) fn = libm_or_expf;
            else if (!strcmp(name, "exp2f")) fn = libm_or_exp2f;
            else if (!strcmp(name, "logf")) fn = libm_or_logf;
            else if (!strcmp(name, "log2f")) fn = libm_or_log2f;
            else if (!strcmp(name, "log10f")) fn = libm_mu_log10f;
            else if (!strcmp(name, "acosf")) fn = libm_mu_acosf;
            else return 2;
            r = fn(f32u(a));
        }
        printf("%08x\n", u32f(r));
    }
    return 0;
}
'''


# ---- the inputs: splitmix64 and special values, nothing else ----

class Rng:
    M = (1 << 64) - 1

    def __init__(self, seed):
        self.s = seed & self.M

    def next(self):
        self.s = (self.s + 0x9E3779B97F4A7C15) & self.M
        z = self.s
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & self.M
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & self.M
        return z ^ (z >> 31)

    def u32(self):
        return self.next() >> 32

    def uniform(self, lo, hi):
        return lo + (hi - lo) * ((self.next() >> 11) * math.ldexp(1.0, -53))   # (53 bits, exact)

    def pick(self, seq):
        return seq[self.next() % len(seq)]


def b32(x):
    """float32 bits of x, rounded to nearest"""
    return struct.unpack("<I", struct.pack("<f", x))[0]


def f32(u):
    return struct.unpack("<f", struct.pack("<I", u))[0]


def b64(x):
    return struct.unpack("<Q", struct.pack("<d", x))[0]


def f64(u):
    return struct.unpack("<d", struct.pack("<Q", u))[0]


def finite32(u):
    return (u & 0x7FFFFFFF) < 0x7F800000


def signed(*values):
    return [v for x in values for v in (x, x ^ 0x80000000)]


def near(u, n=1):
    """u and its neighbours n units in the last place away (same sign)"""
    return [u + d for d in range(-n, n + 1) if 0 <= (u & 0x7FFFFFFF) + d < 0x7F800000]


INF, MAXF, ONE = 0x7F800000, 0x7F7FFFFF, 0x3F800000
SMALL = [0x00000001, 0x007FFFFF, 0x00800000, 0x01000000]   # (the smallest denormal, the largest, 2^-126, 2^-125)


def any_finite(r):
    while True:
        u = r.u32()
        if finite32(u):
            return u


def p2(e):
    """2^e, exactly"""
    return math.ldexp(1.0, e)


# (the generator uses only IEEE arithmetic and these constants, no libm call, so every platform draws the same inputs)
LN2 = 0.6931471805599453      # (ln 2, the nearest double)
LOG2E = 1.4426950408889634    # (1 / ln 2, the nearest double)


def sincos_inputs():
    pis = [b32(k * math.pi / 4) for k in range(1, 9)]   # (the range reduction's boundaries)
    sp = signed(0, *SMALL, b32(p2(-26)), b32(p2(-12)), ONE, b32(p2(23)), b32(p2(30)), b32(p2(120)), MAXF)
    sp += signed(*[v for p in pis for v in near(p)])

    def draw(r):
        return (any_finite(r),) if r.next() & 1 else (b32(r.uniform(-8.0, 8.0)),)
    return [(u,) for u in sp], draw, lambda t: finite32(t[0])


def exp_inputs(base):
    k = LN2 if base == "e" else 1.0   # (exp(k·n) is 2^n)
    sp = signed(0, *SMALL, ONE, b32(0.5), b32(2.0), INF, MAXF)
    for n in (128, -126, -149, -150):   # (overflow, the bottom of the normal range, of the denormals, zero)
        sp += near(b32(k * n))

    def draw(r):
        if r.next() & 1:
            return (any_finite(r),)
        return (b32(r.uniform(k * -152, k * 129)),)
    return [(u,) for u in sp], draw, lambda t: True


def log_inputs():
    sp = [0, *SMALL, ONE - 1, ONE, ONE + 1, b32(0.5), b32(2.0), b32(math.e), b32(10.0), MAXF, INF]

    def draw(r):
        if r.next() & 1:
            return (any_finite(r) & 0x7FFFFFFF,)
        return (b32(r.uniform(0.01, 100.0)),)
    return [(u,) for u in sp], draw, lambda t: t[0] <= INF


def acosf_inputs():
    sp = signed(0, 0x00000001, 0x00800000, b32(p2(-26)) - 1, b32(p2(-26)), b32(p2(-12)), b32(0.5), ONE - 1, ONE)

    def draw(r):
        if r.next() & 1:   # (any bit pattern of magnitude at most 1)
            return ((r.u32() % (ONE + 1)) | (r.next() & 1) << 31,)
        return (b32(r.uniform(-1.0, 1.0)),)
    return [(u,) for u in sp], draw, lambda t: (t[0] & 0x7FFFFFFF) <= ONE


def acos_inputs():
    one = b64(1.0)
    sp = [v for x in (0, 1, 0x0010000000000000, b64(p2(-57)), b64(p2(-27)), b64(0.5), one - 1, one)
          for v in (x, x | 1 << 63)]

    def draw(r):
        if r.next() & 1:
            return (b64(r.uniform(-1.0, 1.0)),)
        return ((r.next() % (one + 1)) | (r.next() & 1) << 63,)
    return [(u,) for u in sp], draw, lambda t: (t[0] & ~(1 << 63)) <= one


def pow_nan(t):
    x, y = f32(t[0]), f32(t[1])
    return x < 0 and math.isfinite(x) and math.isfinite(y) and not y.is_integer()


def powf_inputs():
    xs = signed(0, 0x00000001, ONE, b32(2.0), b32(0.5), b32(10.0), MAXF, INF)
    ys = signed(0, ONE, b32(2.0), b32(0.5), b32(3.0), b32(128.0), INF)
    sp = [(x, y) for x in xs for y in ys]

    def draw(r):
        kind = r.next() % 4
        if kind == 0:   # (any finite pair)
            return (any_finite(r), any_finite(r))
        if kind == 1:   # (ordinary magnitudes)
            return (b32(r.uniform(0.01, 4.0)), b32(r.uniform(-8.0, 8.0)))
        if kind == 2:   # (y·log2(x) near overflow, the bottom of the normal range, and of the denormals)
            n = r.pick((-7, -5, -3, -2, -1, 1, 2, 3, 5, 7))
            e = r.uniform(-1e-3, 1e-3)   # (x = 2^n (1 + e), log2(x) about n + e / ln 2)
            t = r.pick((128.0, 127.99, -125.99, -126.0, -149.0, -150.0, -150.5)) + r.uniform(-1e-3, 1e-3)
            return (b32(p2(n) * (1.0 + e)), b32(t / (n + e * LOG2E)))
        return (b32(r.uniform(-20.0, 20.0)), b32(float(r.next() % 41 - 20)))   # (negative x, whole y)
    return sp, draw, lambda t: not pow_nan(t)


def fmodf_inputs():
    xs = signed(0, 0x00000001, ONE, b32(5.5), b32(1e6), MAXF)
    ys = signed(0x00000001, 0x00800000, ONE, b32(2.0), b32(0.5), b32(3.0), MAXF, INF)
    sp = [(x, y) for x in xs for y in ys]

    def draw(r):
        kind = r.next() % 4
        if kind == 0:
            return (any_finite(r), any_finite(r))
        if kind == 1:
            return (b32(r.uniform(-1000.0, 1000.0)), b32(r.uniform(0.1, 10.0)))
        if kind == 2:   # (close exponents)
            y = r.uniform(-100.0, 100.0)
            return (b32(y * r.uniform(1.0, 8.0)), b32(y))
        return (any_finite(r), r.u32() & 0x807FFFFF)   # (a denormal divisor)
    return sp, draw, lambda t: finite32(t[0]) and (t[1] & 0x7FFFFFFF) != 0 and (t[1] & 0x7FFFFFFF) <= INF


def atan2f_inputs():
    vs = signed(0, 0x00000001, ONE, b32(2.0), MAXF, INF)
    sp = [(y, x) for y in vs for x in vs]

    def draw(r):
        kind = r.next() % 3
        if kind == 0:
            return (any_finite(r), any_finite(r))
        if kind == 1:
            return (b32(r.uniform(-100.0, 100.0)), b32(r.uniform(-100.0, 100.0)))
        return (b32(r.uniform(-1.0, 1.0) * p2(-120)), b32(r.uniform(-1e6, 1e6)))   # (y/x near the bottom)
    return sp, draw, lambda t: finite32(t[0]) or (t[0] & 0x7FFFFFFF) == INF


def sources(name):
    return {"sinf": sincos_inputs, "cosf": sincos_inputs, "sincosf": sincos_inputs,
            "expf": lambda: exp_inputs("e"), "exp2f": lambda: exp_inputs("2"), "logf": log_inputs,
            "log2f": log_inputs, "log10f": log_inputs, "acosf": acosf_inputs, "acos": acos_inputs,
            "powf": powf_inputs, "fmodf": fmodf_inputs, "atan2f": atan2f_inputs}[name]()




def probe_stream(name):
    """(draw number, input) for the witness search: the function's own draws from a stream of their own"""
    _, draw, ok = sources(name)
    r = Rng(SEED ^ zlib.crc32(("%s probe" % name).encode()))
    i = 0
    while True:
        t = draw(r)
        if ok(t):
            yield i, t
        i += 1


def inputs(witness):
    """[(name, mode, (bits, ...))] for every pin, in file order. Each function and mode: the special values (each once,
    those the function's domain allows; flush-to-zero takes every fourth), in the nearest set the witnesses (the probe
    stream's draws numbered in witness[name]), then the generator's draws up to COUNT"""
    out = []
    for name in NAMES:
        sp, draw, ok = sources(name)
        found = []
        if witness.get(name):
            want, last = set(witness[name]), max(witness[name])
            for i, t in probe_stream(name):
                if i in want:
                    found.append(t)
                if i >= last:
                    break
        for mode, n in COUNT.items():
            r = Rng(SEED ^ zlib.crc32(("%s %s" % (name, mode)).encode()))
            seen, got = set(), []
            for t in (sp + found if mode == "rn" else sp[::4]):
                if ok(t) and t not in seen and len(got) < n:
                    seen.add(t)
                    got.append(t)
            while len(got) < n:
                t = draw(r)
                if ok(t) and t not in seen:
                    seen.add(t)
                    got.append(t)
            out += [(name, mode, t) for t in got]
    return out


def line(name, mode, t):
    return "%s %s %s" % (name, mode, " ".join(("%016x" if name == "acos" else "%08x") % v for v in t))


# ---- the build: nx2/build.py's libm flags ----

def libm_flags():
    with contextlib.redirect_stdout(io.StringIO()):   # (its import says which CPU the game would be built for)
        import build   # (nx2/build.py: the flags it compiles host/libm with)
    return build.LIBM_CPU, build.LIBM_OR_FLAGS, build.LIBM_MU_FLAGS, build.LIBM_OR_SRC, build.LIBM_MU_SRC


class Driver:
    """host/libm built into the driver; cpu: flags in place of LIBM_CPU (the probe build's)"""

    def __init__(self, cc, tmp, tag, cpu=None):
        lcpu, or_fl, mu_fl, or_src, mu_src = libm_flags()
        self.cpu = cpu or lcpu
        tf = target_flags(cc, tmp)
        ctf = [f for f in tf if not f.startswith(("-fuse-ld", "-Wl,", "-B")) and f != "-static"]   # (not the link's)
        self.flags, self.or_fl, self.mu_fl = " ".join(ctf + self.cpu), " ".join(or_fl), " ".join(mu_fl)
        self.tmp, self.tag = tmp, tag
        objs = []
        for sub, prefix, extra, names in (("or", "prefix_or.h", or_fl, or_src), ("musl", "prefix_musl.h", mu_fl, mu_src)):
            for name in names:
                o = os.path.join(tmp, "%s_%s_%s.o" % (tag, sub, name))
                cmd = [cc, "-c"] + ctf + self.cpu + extra + ["-I" + os.path.join(LIBM, sub), "-include",
                                                             os.path.join(LIBM, prefix),
                                                             os.path.join(LIBM, sub, name + ".c"), "-o", o]
                r = subprocess.run(cmd, capture_output=True, text=True)
                if r.returncode:
                    raise SystemExit("FAIL: compile %s/%s\n%s" % (sub, name, r.stderr[-2000:]))
                objs.append(o)
        src, self.exe = os.path.join(tmp, "pins.c"), os.path.join(tmp, "pins_%s.exe" % tag)
        with open(src, "w", encoding="utf-8", newline="\n") as f:
            f.write(DRIVER)
        r = subprocess.run([cc] + tf + ["-O2", src] + objs + ["-o", self.exe], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL: link\n" + r.stderr[-2000:])

    def run(self, lines):
        """the result words of each input line; None when this CPU is not x86-64-v3"""
        inp = os.path.join(self.tmp, "inputs_%s.txt" % self.tag)
        with open(inp, "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(lines) + "\n")
        r = subprocess.run([self.exe, inp], capture_output=True, text=True)
        if r.returncode == 3:
            return None
        if r.returncode:
            raise SystemExit("FAIL: the driver exited %d\n%s" % (r.returncode, r.stderr[-2000:]))
        out = [o.split() for o in r.stdout.splitlines()]
        if len(out) != len(lines):
            raise SystemExit("FAIL: %d results for %d inputs" % (len(out), len(lines)))
        return out


def is_nan(name, word):
    u = int(word, 16)
    return (u & ~(1 << 63)) > 0x7FF0000000000000 if name == "acos" else (u & 0x7FFFFFFF) > INF


def find_witnesses(build, probe):
    """the first WITNESSES draws of each function's probe stream (of PROBE_MAX) whose results differ between the two
    builds, NaNs left out"""
    witness = {}
    for name in NAMES:
        stream, found, seen = probe_stream(name), [], 0
        while len(found) < WITNESSES and seen < PROBE_MAX:
            chunk = [next(stream) for _ in range(PROBE_CHUNK)]
            seen = chunk[-1][0] + 1
            lines = [line(name, "rn", t) for _, t in chunk]
            a, b = build.run(lines), probe.run(lines)
            found += [i for (i, _), x, y in zip(chunk, a, b)
                      if x != y and not any(is_nan(name, w) for w in x + y)][:WITNESSES - len(found)]
        witness[name] = found
        print("libm pins: %s: %d witnesses in %d draws" % (name, len(found), seen))
    return witness


def skip(why):
    print("libm pins: skipped (%s)" % why)
    sys.exit(0)


def read_pins():
    """(pins as word lists, {name: [witness draw numbers]})"""
    pins, witness = [], {}
    for ln in open(PINS, encoding="utf-8").read().splitlines():
        if ln.startswith("#@ witness "):
            w = ln.split()[2:]
            witness[w[0]] = [int(x) for x in w[1:]]
        elif ln and not ln.startswith("#"):
            pins.append(ln.split())
    return pins, witness


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc")
    p.add_argument("--regen", action="store_true", help="write tests/libm_pins.txt from this compiler's build")
    a = p.parse_args()
    if platform.machine().lower() not in ("x86_64", "amd64"):
        skip("not an x86-64 host: %s" % platform.machine())
    if not a.regen:   # (the file's inputs are the generator's, checked before any compiler is looked for)
        pinned, witness = read_pins()
        want = inputs(witness)
        if len(pinned) != len(want):
            raise SystemExit("FAIL: %d pins, the generator gives %d (run --regen)" % (len(pinned), len(want)))
        for i, (pin, w) in enumerate(zip(pinned, want)):
            if pin[:len(w[2]) + 2] != line(*w).split():
                raise SystemExit("FAIL: pin %d is %s, the generator gives %s (run --regen)"
                                 % (i + 1, " ".join(pin), line(*w)))
    cc = compiler(a.cc, "CC", ("clang", "gcc", "cc"), "clang")
    if not cc:
        skip("no C compiler: --cc, CC, LONGSHOT_MINGW or one on PATH")
    with tempfile.TemporaryDirectory(prefix="longshot-libm-pins-") as tmp:
        hello = os.path.join(tmp, "hello.c")   # (a compiler without its C library, clang for the MSVC target
        with open(hello, "w", encoding="utf-8") as f:   # without Visual Studio's headers, say, is not one to test)
            f.write("#include <math.h>\n#include <stdio.h>\nint main(void) { printf(\"%g\", sqrt(2.0)); return 0; }\n")
        r = subprocess.run([cc] + target_flags(cc, tmp) + [hello, "-o", os.path.join(tmp, "hello.exe")],
                           capture_output=True, text=True)
        if r.returncode:
            skip("%s cannot build a C program here: %s" % (os.path.basename(cc), (r.stderr.strip().splitlines()
                                                                                   or ["?"])[0][-200:]))
        build = Driver(cc, tmp, "build")
        if build.run([line("sinf", "rn", (0,))]) is None:
            skip("this CPU is not x86-64-v3")
        if a.regen:
            probe = Driver(cc, tmp, "probe", [PROBE.get(f, f) for f in build.cpu])
            witness = find_witnesses(build, probe)
            want = inputs(witness)
        lines = [line(*w) for w in want]
        out = build.run(lines)
        nans = [lines[i] for i, o in enumerate(out) if any(is_nan(want[i][0], w) for w in o)]
        if nans:
            raise SystemExit("FAIL: a NaN result (the generator keeps to each function's domain): " + nans[0])
        if a.regen:
            ver = subprocess.run([cc, "--version"], capture_output=True, text=True).stdout.splitlines()[0].strip()
            head = [
                "# Results of the vendored maths in host/libm (Arm optimized-routines 23.01, musl 1.2.5), as nx2/build.py",
                "# builds them, frozen once by: python -I -B tests/test_libm_pins.py --regen",
                "# Inputs: that file's generator, splitmix64 from seed %d plus special values (zeros, ones, powers" % SEED,
                "#   of two, each function's range edges), %d a function: %d nearest (rn), %d flush-to-zero (fz)."
                % (sum(COUNT.values()), COUNT["rn"], COUNT["fz"]),
                "#   In the nearest set, after the special values: the witnesses, the first draws of each function's",
                "#   probe stream (of %d) whose results the same sources built with %s change (#@ lines:"
                % (PROBE_MAX, " ".join(PROBE.values())),
                "#   the draw numbers). None for a function whose results that flag did not change in those draws.",
                "# Results: written %s, compiled by" % datetime.date.today().isoformat(),
                "#   %s" % ver,
                "#   with %s" % build.flags,
                "#   Arm: %s -I host/libm/or -include host/libm/prefix_or.h" % build.or_fl,
                "#   musl: %s -I host/libm/musl -include host/libm/prefix_musl.h" % build.mu_fl,
                "#   run with MXCSR 0x1F80 (rn) or 0x9FC0 (fz). No game file was read to make this file.",
                "# A mismatch means the compiler or flags under test build these sources to other bits. A pass does not",
                "# show the results equal the game's; that compare is not in the repository.",
                "# Format: name mode input(s) result(s), hex bits (sincosf: sine, cosine; acos: binary64).",
            ] + ["#@ witness %s %s" % (n, " ".join(map(str, witness[n]))) for n in NAMES if witness[n]]
            with open(PINS, "w", encoding="utf-8", newline="\n") as f:
                f.write("\n".join(head + ["%s %s" % (ln, " ".join(o)) for ln, o in zip(lines, out)]) + "\n")
            print("libm pins: wrote %d to %s" % (len(lines), os.path.relpath(PINS, ROOT)))
            return
        bad = [(pin, o) for pin, o in zip(pinned, out) if pin[len(pin) - len(o):] != o]
        for pin, o in bad[:5]:
            print("pin %s -> %s" % (" ".join(pin), " ".join(o)))
        print("libm pins: %d, %d differ (%s)" % (len(lines), len(bad), os.path.basename(cc)))
        if bad:
            raise SystemExit("FAIL: the vendored maths built by this compiler differ from the pinned build")
    print("PASS")


if __name__ == "__main__":
    main()
