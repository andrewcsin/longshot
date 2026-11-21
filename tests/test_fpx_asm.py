"""host/asm/fpx.S, the FPX1 wrappers that lifted code calls with A64_FPX_ASM (nx2/build.py, RX_FPX_ASM): binary32
the FMLA family (a64_fpx_fma32_fma32), FADD, FSUB and FSQRT, and binary64 FADD and FSUB (a64_fpx_add64_add64,
_sub64_sub64), bit-exact, game-free; and the four wrappers that stay C leaves beside them (FMUL / FNMUL and FDIV S,
FMUL / FNMUL and the FMLA family D), built as lifted code builds them with A64_FPX_ASM.

This generates a64_fpx.h, a64_suyu.h and a64_suyu.c the way the lift does with A64_FPX_LEAF=1, which the test sets for
its own generation (test_fpx_sticky.py's generator: suyu's translator built into a temporary folder,
nx2/suyu_rt_fixes.py, nx2/fpxkeep.py and nx2/fpx_helpers.py installed in nx2/lift.py's order, so A64_FPXKEEP's rescues
are in the rests; a64_fpx.h again for the ten shapes, the assembly's six
among them) and builds, through tests/asm_kit.py, at each level the kernels
have a body for (x86-64: SSE2, the binary32 FMA in binary64, no binary64 FMA; x86-64-v3: AVX2 and FMA, where this CPU
runs the whole level, asm_kit.runs_v3) and in each calling convention (the host's, and on Windows the System V body
called through sysv_abi): the kernels; a64_suyu.c built with A64_FPX_ASM, where the wrappers' C rests are defined
(counting their calls); tests/fpx_asm_test.c, which calls the kernels as lifted code does; and tests/fpx_asm_ref.c, the
C wrappers built
without A64_FPX_ASM. For 2M random binary32 and 2M binary64 operand sets (every class, products at the underflow and
overflow edges, exact and near cancellations, sums of a value and its near negation, random FPCR / FPSR states with
the gate open or closed: FZ, DN, RMode, FIZ / AH / NEP, the kill switch, IXC clear) and sweeps of the edge exponents
against 12-13 multipliers and 4 addend kinds under FZ on and off with the flags set or IXC alone, each set run through
every wrapper of its width, each wrapper's value and FPSR must equal the exact body's (recomp_fpe_<op>) and the C
wrapper's, and the kernel must leave its fast path exactly where the C's (RECOMP_FPX_OPEN and recomp_fpx_<op> at that
level) declines. The kernels are also assembled by clang (asm_kit.find_clang: --clang, else beside the C++ compiler,
else on PATH; without one the check fails) for ELF and COFF at both levels. The C
side checks fpx.h's offsets and gate against GuestContext and RECOMP_FPX_FPCR_MASK.

It has teeth (each by hand, then restored): FPX_KEEP's bound 0xfdfffffe made 0xfe000000 (the smallest normal kept):
1.76M mismatches at sse2 (the check stops at the first failing build); the FMA body's FZ test of the addend dropped:
1.4k at avx2 (subnormal addends not flushed); the SSE2 body's midpoint test dropped: mismatches at sse2 only;
FPX_SUM's FZ test of a big-or-zero sum dropped: 1.5M; FSQRT's FZ test dropped: 762k; FPX_BIG64's bound
0xffbffffffffffffe made 0xffc0000000000000, FPX_SUBN64's bound 0x001fffffffffffff made 0x000fffffffffffff: mismatches
(both counted when fpx.S also had double FMUL and FMLA: 275k, 300k).
About 25 s a build here.

    python -I -B tests/test_fpx_asm.py [--cc clang] [--cxx clang++] [--clang clang]

Skipped (exit 0) on a host that is not x86-64 or has no C/C++ compiler.
"""
import argparse
import os
import platform
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
import asm_kit  # noqa: E402
import test_fpx_sticky as sticky  # noqa: E402

FIXTURE = 'extern "C" int fpx_asm_run(void);\nint main() { return fpx_asm_run(); }\n'
# (the rests' calls counted: the kernels' way past their fast path)
SUYU = 'unsigned long long g_rest;\n#define A64_FPX_REST_PROBE() ((void)g_rest++)\n#include "a64_suyu.c"\n'
SHAPES = {("mul32", "fma32", 2, 3), ("fma32", "fma32", 3, 3), ("add32", "add32", 2, 2), ("sub32", "sub32", 2, 2),
          ("div32", "div32", 2, 2), ("sqrt32", "sqrt32", 1, 1), ("add64", "add64", 2, 2), ("sub64", "sub64", 2, 2),
          ("mul64", "fma64", 2, 3), ("fma64", "fma64", 3, 3)}   # (the ten; fpx_helpers.ASM_SHAPES's six among them)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc")
    p.add_argument("--cxx")
    p.add_argument("--clang", help="the clang of the cross assembly (default: beside the C++ compiler, else on PATH)")
    a = p.parse_args()
    if not asm_kit.x86_64():
        sticky.skip("not an x86-64 host: %s" % platform.machine())
    cc = sticky.compiler(a.cc, "CC", ("clang", "gcc", "cc"), "clang")
    cxx = sticky.compiler(a.cxx, "CXX", ("clang++", "g++", "c++"), "clang++")
    if not cc or not cxx:
        print("fpx asm: skipped (no C/C++ compiler)")
        return
    t0 = time.time()
    kernel = ROOT / "host" / "asm" / "fpx.S"
    with tempfile.TemporaryDirectory(prefix="longshot-fpx-asm-") as tmp:
        work = Path(tmp)
        sticky.generate(cxx, tmp, sticky.target_flags(cxx, tmp), True)   # (the leaves: A64_FPX_LEAF=1)
        (work / "a64_fpx.h").write_text(sticky.fpx_header(SHAPES, True), encoding="utf-8", newline="\n")
        (work / "fpx_asm_suyu.c").write_text(SUYU, encoding="utf-8")
        (work / "fpx_asm.cpp").write_text(FIXTURE, encoding="utf-8")
        clang = asm_kit.find_clang(cxx, a.clang)
        if not clang:
            raise SystemExit("fpx asm: FAIL: no clang for the kernel's cross assembly (the build's assembler): give --clang")
        print("fpx asm: %d clang assemblies (ELF and COFF, both levels), %s"
              % (asm_kit.cross_assemble(clang, [kernel], work), clang))
        levels = [lv for lv in asm_kit.LEVELS if lv[0] == "x86-64" or asm_kit.runs_v3(cxx, work)]
        for march, level in levels:
            for conv, defines in asm_kit.conventions():
                name = "%s_%s" % (level, conv)
                c_flags = [cc] + sticky.target_flags(cc, tmp) + ["-march=" + march] + sticky.FLAGS + defines + \
                    ["-D_CRT_SECURE_NO_WARNINGS", "-I" + str(ROOT), "-I" + os.path.join(sticky.KIT, "rt"), "-I" + tmp]
                objs = []
                for src, asm in ((work / "fpx_asm_suyu.c", True), (ROOT / "tests" / "fpx_asm_test.c", True),
                                 (ROOT / "tests" / "fpx_asm_ref.c", False)):
                    obj = work / ("%s_%s.o" % (src.stem, name))
                    sticky.build(c_flags + (["-DA64_FPX_ASM"] if asm else []) + ["-c", str(src), "-o", str(obj)],
                                 "%s (%s)" % (src.name, name))
                    objs.append(str(obj))
                exe = asm_kit.build(cxx, work / "fpx_asm.cpp", [kernel], work / ("fpx_asm_" + name), march, defines, objs)
                r = sticky.run([str(exe)])
                print("%s: %s" % (name, r.stdout.rstrip()))
                if r.returncode:
                    raise SystemExit("fpx asm: FAIL (%s, exit %d) in %.1f s" % (name, r.returncode, time.time() - t0))
        if len(levels) == 1:
            print("note: this CPU does not run x86-64-v3: the AVX2 body was assembled by clang above, not run")
    print("fpx asm: pass in %.1f s" % (time.time() - t0))


if __name__ == "__main__":
    main()
