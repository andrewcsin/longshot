"""What the checks of the hand-written x86-64 kernels share (gpu/asm/lsasm.h, gpu/vk/asm, host/asm).

A kernel check compiles its fixture (C++ with the reference: the C the kernel replaced) with the kernels it calls and runs it
in every build it can make here:
  - each CPU level the kernels have a body for: x86-64 (SSE2) and x86-64-v3 (AVX2, BMI2), the second where this CPU runs the
    whole level (a baseline probe reads CPUID and the OS's saved register state; a probe that crashes fails the check);
  - each calling convention: the host's, and on Windows also the System V body (what Linux runs), assembled for Windows
    with LSASM_TEST_SYSV and called through sysv_abi, so a Linux-only register mix-up fails here too.
Every kernel is also assembled by clang's own assembler (the one the build uses) for Linux (ELF, DWARF CFI) and for Windows
(COFF, SEH), at both levels: a directive or operand only gcc's assembler takes fails here. clang is the one given, else
the one beside the compiler, else the one on PATH; without one the check fails rather than leave this out.

    import asm_kit
    asm_kit.run_fixture(cxx, "name", fixture_cpp_text, [ROOT / "gpu/vk/asm/hash.S"], work_dir, clang=None)
"""
import platform
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WINDOWS = sys.platform == "win32"
LEVELS = (("x86-64", "sse2"), ("x86-64-v3", "avx2"))
# (x86-64-v3 as the compilers define it: v2's CMPXCHG16B, LAHF, POPCNT, SSE3, SSSE3, SSE4.1 and SSE4.2, and AVX, AVX2, BMI1,
# BMI2, F16C, FMA, LZCNT, MOVBE, with the OS saving the xmm and ymm registers (OSXSAVE, then XCR0's bits 1 and 2). Exit 0:
# this CPU runs it, 1: it does not; anything else is a probe that failed)
CPU_PROBE = r'''#include <cpuid.h>
int main() {
    unsigned a, b, c, d, lo, hi;
    const unsigned leaf1 = 1u << 0 | 1u << 9 | 1u << 12 | 1u << 13 | 1u << 19 | 1u << 20 | 1u << 22 | 1u << 23 | 1u << 27 |
                           1u << 28 | 1u << 29;   /* SSE3 SSSE3 FMA CX16 SSE4.1 SSE4.2 MOVBE POPCNT OSXSAVE AVX F16C */
    if (!__get_cpuid(1, &a, &b, &c, &d) || (c & leaf1) != leaf1) return 1;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    if ((lo & 6) != 6) return 1;   /* the OS saves xmm and ymm */
    const unsigned leaf7 = 1u << 3 | 1u << 5 | 1u << 8;   /* BMI1 AVX2 BMI2 */
    if (!__get_cpuid_count(7, 0, &a, &b, &c, &d) || (b & leaf7) != leaf7) return 1;
    const unsigned ext = 1u << 0 | 1u << 5;   /* LAHF LZCNT */
    if (!__get_cpuid(0x80000001, &a, &b, &c, &d) || (c & ext) != ext) return 1;
    return 0;
}
'''


def x86_64():
    return platform.machine().lower() in ("amd64", "x86_64", "x64")


def kernels(*folders):
    """Every .S in the folders (relative to the root), sorted"""
    return sorted(p for f in folders for p in (ROOT / f).glob("*.S"))


def runs_v3(cxx, work):
    """Whether this CPU runs x86-64-v3 code: the whole level, and the OS's ymm state (a probe built for the baseline)"""
    probe = Path(work) / "cpu_probe.cpp"
    exe = Path(work) / ("cpu_probe" + (".exe" if WINDOWS else ""))
    probe.write_text(CPU_PROBE, encoding="utf-8")
    subprocess.run([cxx, "-march=x86-64", str(probe), "-o", str(exe)], check=True)
    status = subprocess.run([str(exe)]).returncode
    if status not in (0, 1):
        raise SystemExit("FAIL: the CPU probe ended with %#x, which is no answer about x86-64-v3" % (status & 0xFFFFFFFF))
    return status == 0


def find_clang(cxx, clang=None):
    """The clang the cross assembly runs: the one given, else the one beside cxx (an llvm-mingw or LLVM folder), else the one
    on PATH. None when there is none"""
    if clang:
        return str(clang)
    beside = shutil.which(cxx)
    if beside:
        candidate = Path(beside).parent / ("clang.exe" if WINDOWS else "clang")
        if candidate.is_file():
            return str(candidate)
    return shutil.which("clang")


def conventions():
    """(name, defines): the host's convention, and on Windows the System V body as well"""
    return [("native", [])] + ([("sysv", ["-DLSASM_TEST_SYSV"])] if WINDOWS else [])


def cross_assemble(clang, sources, work):
    """Every kernel through clang's assembler for both object formats and both levels (assembly only, nothing run)"""
    for target in ("x86_64-linux-gnu", "x86_64-w64-windows-gnu"):
        for march, _ in LEVELS:
            for i, s in enumerate(sources):   # (the index: gpu/asm/hash.S and gpu/vk/asm/hash.S are two objects)
                obj = Path(work) / ("cross_%s_%s_%d_%s.o" % (target.split("-")[1], march, i, s.stem))
                subprocess.run([clang, "--target=" + target, "-march=" + march, "-x", "assembler-with-cpp", "-c", str(s),
                                "-o", str(obj)], check=True)
    return len(sources) * 4


def build(cxx, fixture, sources, out, march, defines, extra=()):
    """The fixture linked with the kernels, for one level and convention: the executable's path"""
    out = Path(out)
    objs = []
    for i, s in enumerate(sources):
        obj = out.with_name("%s_%d_%s.o" % (out.stem, i, s.stem))
        subprocess.run([cxx, "-march=" + march, *defines, "-x", "assembler-with-cpp", "-c", str(s), "-o", str(obj)], check=True)
        objs.append(str(obj))
    exe = out.with_suffix(".exe" if WINDOWS else "")
    subprocess.run([cxx, "-std=c++20", "-O2", "-march=" + march, *defines, "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-function", "-I" + str(ROOT), str(fixture), *objs, *extra, "-o", str(exe)], check=True)
    return exe


def run_fixture(cxx, name, fixture_text, sources, work, extra=(), clang=None):
    """The fixture built and run at every level and convention this PC can run; clang's assembler over the kernels. Prints a
    PASS line a build; raises on a failure, and when no clang is found. Returns the number of builds run"""
    work = Path(work)
    work.mkdir(parents=True, exist_ok=True)
    fixture = work / (name + ".cpp")
    fixture.write_text(fixture_text, encoding="utf-8")
    clang = find_clang(cxx, clang)
    if not clang:
        raise SystemExit("FAIL %s: no clang for the kernels' cross assembly (the build's assembler): give --clang" % name)
    n = cross_assemble(clang, sources, work)
    print("PASS %s: %d clang assemblies (ELF and COFF, both levels), %s" % (name, n, clang))
    levels = [lv for lv in LEVELS if lv[0] == "x86-64" or runs_v3(cxx, work)]
    runs = 0
    for march, level in levels:
        for conv, defines in conventions():
            exe = build(cxx, fixture, sources, work / ("%s_%s_%s" % (name, level, conv)), march, defines, extra)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            sys.stdout.write(r.stdout)
            if r.returncode:
                sys.stderr.write(r.stderr)
                raise SystemExit("FAIL %s (%s, %s): exit %d" % (name, level, conv, r.returncode))
            print("PASS %s (%s, %s)" % (name, level, conv))
            runs += 1
    if len(levels) == 1:
        print("note: this CPU does not run x86-64-v3: the AVX2 bodies were assembled by clang above, not run")
    return runs
