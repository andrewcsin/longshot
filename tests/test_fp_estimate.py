"""FRECPE / FRSQRTE S and D (recomp_fp_estimate, one call a lane): nx2/suyu_rt_fixes.py's constant-table fast path
bit-exact with suyu's body, game-free.

The fast path answers a normal input whose estimate is normal (FRECPE with a biased exponent up to 252 / 2044, FRSQRTE
of a positive one) from tables Python computes by the exact body's formulas; everything else goes to that body, kept
in a64_suyu.c as recomp_fp_estimate_exact. This generates a64_suyu.c the way the lift does (a64_rtgen.py with
suyu_rt_fixes, through test_fpx_sticky.py's generator) and compiles tests/fp_estimate_test.c, which includes it, at the
lifted code's FP flags for x86-64-v3 and x86-64-v2. In each build, value (the low 32 bits for S) and FPSR must equal
the exact body's for:
  - a sweep (~100M checks): every sign, biased exponent and top 9 fraction bits of binary32 and binary64 inputs (the
    tables read 8 or 7 of them), the rest of the fraction clear, set and random, both ops, under FPCR 0, FZ, DN,
    FZ|DN and each rounding mode, FPSR clear or every flag set;
  - 4M random inputs of each width and op under random FPCR and FPSR.
About 12 s here.

Before them, A64_NO_EST_TABLE through that generator (a64_rtgen with suyu_rt_fixes installed, the a64emit built here),
each case in a Python process of its own with its environment set explicitly (no other A64_ variable): unset and 0 give
the table, 1 suyu's body alone, a value it does not know stops the lift naming the switch, 1 again the body again, and
1 then 0 in one process the body, then the table (the switch is read each time a64_suyu.c is written).

It has teeth (each by hand, then restored; sweep mismatches per build): FRSQRTE32's exponent (380u - e) made
(382u - e): 2.7M (every FRSQRTE32 in the domain); FRECPE's table built from 2*scaled+3: 41M; the FRECPE32 domain
widened to e < 253 (its top binade's estimates are subnormal, or flushed under FZ): 21k.

    python -I -B tests/test_fp_estimate.py [--cc clang] [--cxx clang++]

Skipped (exit 0) where test_fpx_sticky.py is: not x86-64, or no C/C++ compiler.
"""
import argparse
import os
import platform
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))
import test_fpx_sticky as sticky  # noqa: E402

os.environ.pop("A64_NO_EST_TABLE", None)   # (the C checks are the table's)
RANDOM, SEED = 4000000, 20261117
SWITCH_CHILD = r"""
import os
import sys
sys.path[:0] = %r
import build_emit
build_emit.build = lambda force=False: %r   # (the a64emit the parent built)
import a64_rtgen
import suyu_rt_fixes
suyu_rt_fixes.install()


def kind():
    try:
        c = a64_rtgen.runtime_c()
    except SystemExit as e:
        return "stop: %%s" %% e
    if "static RECOMP_NOINLINE uint64_t recomp_fp_estimate_exact(" in c and "recomp_est_recip8[" in c:
        return "table"
    return "body" if "recomp_fp_estimate_exact" not in c and "recomp_est_recip8" not in c else "neither"


print(kind())
if len(sys.argv) > 1:   # (flipped in this process, then a64_suyu.c written again)
    os.environ["A64_NO_EST_TABLE"] = sys.argv[1]
    print(kind())
"""


def check_switch(dll):
    code = SWITCH_CHILD % ([os.path.join(sticky.KIT, "lift"), os.path.join(sticky.KIT, "tools"),
                            os.path.join(ROOT, "nx2")], dll)
    base = {k: v for k, v in os.environ.items() if not k.startswith("A64_")}
    bad = []
    for value, flip, want in ((None, None, "table"), ("0", None, "table"), ("1", None, "body"),
                              ("yes", None, "stop: A64_NO_EST_TABLE=yes:"), ("1", None, "body"), ("1", "0", "body table")):
        env = dict(base) if value is None else dict(base, A64_NO_EST_TABLE=value)
        r = subprocess.run([sys.executable, "-I", "-B", "-c", code] + ([flip] if flip else []), env=env,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", timeout=300)
        got = " ".join(r.stdout.split()) if r.returncode == 0 else "exit %d: %s" % (r.returncode, r.stdout.strip())
        case = "unset" if value is None else "=" + value + (" then =" + flip if flip else "")
        print("A64_NO_EST_TABLE %s: %s" % (case, got))
        if not got.startswith(want):
            bad.append("A64_NO_EST_TABLE %s gives %r, expected %r" % (case, got, want))
    if bad:
        raise SystemExit("fp estimate: FAIL (%s)" % "; ".join(bad))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc")
    p.add_argument("--cxx")
    a = p.parse_args()
    if platform.machine().lower() not in ("x86_64", "amd64"):
        sticky.skip("not an x86-64 host: %s" % platform.machine())
    cc = sticky.compiler(a.cc, "CC", ("clang", "gcc", "cc"), "clang")
    cxx = sticky.compiler(a.cxx, "CXX", ("clang++", "g++", "c++"), "clang++")
    if not cc or not cxx:
        print("fp estimate: skipped (no C/C++ compiler)")
        return
    t0 = time.time()
    failed = []
    with tempfile.TemporaryDirectory(prefix="longshot-fp-estimate-") as tmp:
        sticky.generate(cxx, tmp, sticky.target_flags(cxx, tmp))
        import build_emit   # (generate pointed its build at the a64emit built in tmp)
        check_switch(build_emit.build())
        for march, _ in sticky.BUILDS:
            exe = os.path.join(tmp, "fp_estimate_test_%s.exe" % march)
            sticky.build([cc] + sticky.target_flags(cc, tmp) + ["-march=" + march] + sticky.FLAGS +
                         ["-D_CRT_SECURE_NO_WARNINGS", "-I" + os.path.join(sticky.KIT, "rt"), "-I" + tmp,
                          os.path.join(ROOT, "tests", "fp_estimate_test.c"), "-o", exe], "the driver at " + march)
            for args in (["sweep"], ["random", str(RANDOM), str(SEED)]):
                r = sticky.run([exe] + args)
                if r.returncode == 3:
                    print("fp estimate: %s skipped (this CPU is not %s)" % (march, march))
                    break
                print("%s %s" % (march, r.stdout.rstrip()))
                if r.returncode:
                    failed.append("%s %s" % (march, args[0]))
    if failed:
        raise SystemExit("fp estimate: FAIL (%s) in %.1f s" % (", ".join(failed), time.time() - t0))
    print("fp estimate: pass in %.1f s" % (time.time() - t0))


if __name__ == "__main__":
    main()
