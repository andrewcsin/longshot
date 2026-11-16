"""(longshot) nx2/insn.py's CRC32B/H/W/X and CRC32CB/CH/CW/CX lowering, game-free: bit-exact with suyu's bit-at-a-time loop
it replaces and with Arm's pseudocode.

suyu's translator (third_party/a64-kit/lift/suyu/arm64_to_c.h) computes a CRC32X as 64 dependent shift-and-xor steps; the
lift now calls the a64_crc32* helpers insn.install adds to a64_suyu.h (insn.CRC_RUNTIME_H), with their tables in
a64_suyu.c: slice-by-N tables, and SSE4.2's crc32 for CRC32C where the build's -march has it. This builds what the real
build builds (suyu's translator, a64emit.cpp, at -O0 into a temporary folder; a64_suyu.h / a64_suyu.c from a64_rtgen.py
with nx2/insn.py and nx2/suyu_rt_fixes.py installed, as nx2/lift.py has them), translates each of the eight
instructions on six register choices (Rd, Rn and Rm apart; Rd = Rn, the chained form the game's key hash uses; Rd = Rm;
Rn = WZR; Rm = ZR; all three the same) twice, through insn.emit and the lifter's per-instruction pipeline
(a64_lift.op_text) and through suyu's translator alone, and compiles tests/lift_crc32_test.c against the real rt/a64.h three times: -march=x86-64 -O1 (no SSE4.2: CRC32C from the tables),
x86-64-v2 -O1 (SSE4.2) and x86-64-v3 -O2 (the release's level, and the hot code's -O2). In each build:
  - kat: CRC-32 and CRC-32C of "123456789" (0xCBF43926, 0xE3069283) through the reference and every width;
  - check: 48 cases x 40000 register files (random words, zeros, all ones, single bits, high bits above the 32-bit
    operands): the whole context after the new C equal to it after suyu's, and Xd the reference's value zero-extended;
  - bench (x86-64-v3, printed, not checked): ns per chained CRC32X / CRC32CX, now and with suyu's loop.
And in Python: the encodings suyu refuses too (64-bit data with sf clear, narrower data with sf set, Rd = WZR) still go to
suyu (insn.emit gives None); each lowered line is a plain one to the write marks' grouping (a64_lift.mg_ends_run, as
suyu's loop was: insn.install extends MG_PLAIN) and to the fast float regions (nx2/fastfp.py ff_eligible).

It has teeth (each by hand, then restored, 2026-11-16):
  - CRC32C's table polynomial made CRC32's (CRC_POLY[1] = 0xEDB88320): the x86-64 build fails kat and check (722k
    mismatches); v2 and v3 use SSE4.2 and pass, which is what the x86-64 build is for;
  - slice-by-8's first lookup from the wrong table (t[0] for t[7] in a64_crc_t64): every build fails kat and check;
  - Rn = WZR read as SP (xr(rn) made "c->x[%d]" % rn): the WZR cases fail in every build (260k mismatches);
  - insn.install's MG_PLAIN extension removed, or the helpers taken out of fastfp.FF_PURE: the Python checks fail;
  - the sf/size test dropped from insn.crc32: the unallocated encodings are lowered, and the Python check fails.

    python -I -B tests/test_lift_crc32.py [--cc clang] [--cxx clang++]

Skipped (exit 0) on a host that is not x86-64 or has no C/C++ compiler (as tests/test_fpx_sticky.py finds them); the
x86-64-v2 and v3 builds alone are skipped on a CPU without SSE4.2.
"""
import argparse
import os
import platform
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KIT = os.path.join(ROOT, "third_party", "a64-kit")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_fpx_sticky as S  # noqa: E402  (its compiler search, flags and a64emit build; it puts kit/lift and nx2 on the path)

N, SEED, BENCH_N = 40000, 20261116, 20000000
BUILDS = (("x86-64", "-O1", 0), ("x86-64-v2", "-O1", 1), ("x86-64-v3", "-O2", 1))   # (-march, opt, EXPECT_SSE42)
NAMES = ("CRC32B", "CRC32H", "CRC32W", "CRC32X", "CRC32CB", "CRC32CH", "CRC32CW", "CRC32CX")
REGS = ((0, 1, 2), (8, 8, 9), (5, 6, 5), (7, 31, 3), (10, 11, 31), (4, 4, 4))   # (Rd, Rn, Rm)


def word(castagnoli, sz, rd, rn, rm, sf=None):
    sf = (sz == 3) if sf is None else sf
    return (sf << 31) | 0x1AC04000 | (rm << 16) | (castagnoli << 12) | (sz << 10) | (rn << 5) | rd


def fail(why):
    raise SystemExit("crc32: FAIL: " + why)


def generate(cxx, tmp, flags):
    """a64_suyu.h, a64_suyu.c, a64_fpx.h and crc_cases.h (the new and the old C of each case)"""
    dll = os.path.join(tmp, "a64emit.dll" if os.name == "nt" else "liba64emit.so")
    S.build([cxx, "-std=c++20", "-O0", "-shared", "-Wno-everything", "-o", dll, os.path.join(KIT, "lift", "a64emit.cpp")]
            + flags + ([] if os.name == "nt" else ["-fPIC"]), "a64emit")
    import build_emit
    build_emit.build = lambda force=False: dll   # (not a64emit.dll beside the source)
    import a64_lift
    import a64_rtgen
    import a64emit
    suyu = a64emit.translate   # (suyu's translator alone: the bit loop, before insn wraps it)
    import insn
    import suyu_rt_fixes
    import fastfp
    insn.install()
    suyu_rt_fixes.install()   # (as nx2/lift.py does)
    cases = [(c, sz, r) for c in (0, 1) for sz in range(4) for r in REGS]
    words = [(0x1000 + 4 * i, word(c, sz, *r)) for i, (c, sz, r) in enumerate(cases)]
    used = set()
    try:
        a64_rtgen.write(tmp)
        old, fl = suyu(words)
        if any(fl):
            fail("suyu's translator did not translate the words: %s" % fl)
        new, fl = a64emit.translate(words)
        if any(fl):
            fail("the lift did not translate the words: %s" % fl)
        new = [a64_lift.op_text(t, used) for t in new]
    finally:
        if a64emit._lib is not None:   # (unloaded, so the folder can go)
            import _ctypes
            (_ctypes.FreeLibrary if os.name == "nt" else _ctypes.dlclose)(a64emit._lib._handle)
            a64emit._lib = None
    for (_, w), n, o in zip(words, new, old):
        if insn.emit(w) is None or "a64_crc32" not in n:
            fail("%08x is not lowered by insn.emit: %r" % (w, n))
        if "_crc" not in o:
            fail("%08x: suyu's text is not its bit loop (the old lowering this compares with): %r" % (w, o))
        for line in n.strip().split("\n"):
            if a64_lift.mg_ends_run(line):
                fail("%08x: the lowered line ends a mark group (a64_lift.MG_PLAIN without the CRC helpers?): %r" % (w, line))
        if a64_lift.mg_ends_run(o.strip()):
            fail("%08x: suyu's loop ends a mark group: this check's premise is gone" % w)
        if not fastfp.ff_eligible(n):
            fail("%08x: the lowered line may not sit in a fast float region (fastfp.FF_PURE): %r" % (w, n))
    if not a64_lift.mg_ends_run("c->x[0] = (uint64_t)some_call(c->x[1]);"):
        fail("a64_lift.mg_ends_run no longer ends a run at an unknown call: the check above proves nothing")
    for c in (0, 1):   # (the forms suyu refuses: they stay its)
        for w in [word(c, 3, 0, 1, 2, sf=0)] + [word(c, sz, 0, 1, 2, sf=1) for sz in range(3)] + \
                 [word(c, sz, 31, 1, 2) for sz in range(4)]:
            if insn.emit(w) is not None:
                fail("%08x (unallocated, or Rd = WZR) is lowered: %r" % (w, insn.emit(w)))
    out = ["/* Generated by tests/test_lift_crc32.py: each guest word as the lift emits it (g_new) and as suyu's"
           " translator did (g_old). */",
           "struct crc_case { const char *name; int castagnoli, sz, rd, rn, rm; void (*new_fn)(Ctx *), (*old_fn)(Ctx *); };",
           "struct crc_bench { const char *name; uint64_t (*new_fn)(Ctx *, long), (*old_fn)(Ctx *, long); };"]
    table, bench = [], []
    for i, ((c, sz, (rd, rn, rm)), n, o) in enumerate(zip(cases, new, old)):
        name = "%s w%d, w%d, %s%d" % (NAMES[4 * c + sz], rd, rn, "x" if sz == 3 else "w", rm)
        out.append("static void g_new%d(Ctx *__restrict c) { %s }" % (i, n.strip()))
        out.append("static void g_old%d(Ctx *__restrict c) { %s }" % (i, o.strip()))
        table.append('{"%s", %d, %d, %d, %d, %d, g_new%d, g_old%d}' % (name, c, sz, rd, rn, rm, i, i))
        if sz == 3 and rd == rn and rd != rm:   # (the chain: Xd = crc(Xd, Xm), Xm new each step)
            for kind, t in (("new", n), ("old", o)):
                out.append("static uint64_t b_%s%d(Ctx *__restrict c, long n) { for (long i = 0; i < n; i++) { "
                           "c->x[%d] = (uint64_t)i * 0x9E3779B97F4A7C15ULL; %s } return c->x[%d]; }"
                           % (kind, i, rm, t.strip(), rd))
            bench.append('{"%s", b_new%d, b_old%d}' % (name, i, i))
    out.append("static const struct crc_case CASES[] = {\n  %s\n};" % ",\n  ".join(table))
    out.append("static const struct crc_bench BENCH[] = {\n  %s\n};" % ",\n  ".join(bench))
    with open(os.path.join(tmp, "crc_cases.h"), "w", newline="\n") as f:
        f.write("\n".join(out) + "\n")
    with open(os.path.join(tmp, "a64_fpx.h"), "w", newline="\n") as f:
        f.write(a64_lift.fpx_header(used))
    return len(cases)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc")
    p.add_argument("--cxx")
    a = p.parse_args()
    if platform.machine().lower() not in ("x86_64", "amd64"):
        print("crc32: skipped (not an x86-64 host: %s)" % platform.machine())
        return
    cc = S.compiler(a.cc, "CC", ("clang", "gcc", "cc"), "clang")
    cxx = S.compiler(a.cxx, "CXX", ("clang++", "g++", "c++"), "clang++")
    if not cc or not cxx:
        print("crc32: skipped (no C/C++ compiler)")
        return
    t0 = time.time()
    failed, ran = [], []
    with tempfile.TemporaryDirectory(prefix="longshot-crc32-") as tmp:
        n_cases = generate(cxx, tmp, S.target_flags(cxx, tmp))
        print("crc32: %d cases, translated by the lift and by suyu's translator" % n_cases)
        for march, opt, sse42 in BUILDS:
            exe = os.path.join(tmp, "lift_crc32_test_%s.exe" % march)
            S.build([cc] + S.target_flags(cc, tmp) + ["-march=" + march, "-ffp-contract=off", "-fno-strict-aliasing", opt,
                     "-DEXPECT_SSE42=%d" % sse42, "-D_CRT_SECURE_NO_WARNINGS", "-I" + os.path.join(KIT, "rt"), "-I" + tmp,
                     os.path.join(ROOT, "tests", "lift_crc32_test.c"), os.path.join(tmp, "a64_suyu.c"), "-o", exe],
                    "the driver at " + march)
            runs = [["kat"], ["check", str(N), str(SEED)]] + ([["bench", str(BENCH_N)]] if march == "x86-64-v3" else [])
            for args in runs:
                r = S.run([exe] + args)
                print("%s %s: %s" % (march, opt, r.stdout.rstrip().replace("\n", "\n%s %s: " % (march, opt))))
                if r.returncode == 3:
                    print("crc32: %s skipped (this CPU has no SSE4.2)" % march)
                    break
                ran.append(march)
                if r.returncode:
                    failed.append("%s %s (exit %d)" % (march, args[0], r.returncode))
    if not ran:
        print("crc32: skipped (no build ran)")
        return
    if failed:
        raise SystemExit("crc32: FAIL (%s) in %.1f s" % (", ".join(failed), time.time() - t0))
    print("crc32: pass in %.1f s" % (time.time() - t0))


if __name__ == "__main__":
    main()
