"""What the checks of the hand-written x86-64 kernels share (gpu/asm/lsasm.h, gpu/vk/asm, host/asm).

A kernel check compiles its fixture (C++ with the reference: the C the kernel replaced) with the kernels it calls and runs it
in every build it can make here:
  - each CPU level the kernels have a body for: x86-64 (SSE2) and x86-64-v3 (AVX2, BMI2), the second where this CPU has it;
  - each calling convention: the host's, and on Windows also the System V body (what Linux runs), assembled for Windows
    with LSASM_TEST_SYSV and called through sysv_abi, so a Linux-only register mix-up fails here too.
Where clang is found, every kernel is also assembled by clang's own assembler (the one the build uses) for Linux (ELF, DWARF
CFI) and for Windows (COFF, SEH), at both levels: a directive or operand only gcc's assembler takes fails here.

    import asm_kit
    asm_kit.run_fixture(cxx, "name", fixture_cpp_text, [ROOT / "gpu/vk/asm/hash.S"], work_dir)
"""
import os
import platform
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WINDOWS = sys.platform == "win32"
LEVELS = (("x86-64", "sse2"), ("x86-64-v3", "avx2"))


def x86_64():
    return platform.machine().lower() in ("amd64", "x86_64", "x64")


def kernels(*folders):
    """Every .S in the folders (relative to the root), sorted"""
    return sorted(p for f in folders for p in (ROOT / f).glob("*.S"))


def has_avx2(cxx, work):
    """Whether this CPU runs x86-64-v3 code (AVX2, BMI2, FMA)"""
    probe = Path(work) / "cpu_probe.cpp"
    exe = Path(work) / ("cpu_probe" + (".exe" if WINDOWS else ""))
    probe.write_text('int main() { __builtin_cpu_init(); return __builtin_cpu_supports("avx2") && '
                     '__builtin_cpu_supports("bmi2") && __builtin_cpu_supports("fma") ? 0 : 1; }\n', encoding="utf-8")
    subprocess.run([cxx, str(probe), "-o", str(exe)], check=True)
    return subprocess.run([str(exe)]).returncode == 0


def conventions():
    """(name, defines): the host's convention, and on Windows the System V body as well"""
    return [("native", [])] + ([("sysv", ["-DLSASM_TEST_SYSV"])] if WINDOWS else [])


def cross_assemble(clang, sources, work):
    """Every kernel through clang's assembler for both object formats and both levels (assembly only, nothing run)"""
    for target in ("x86_64-linux-gnu", "x86_64-w64-windows-gnu"):
        for march, _ in LEVELS:
            for s in sources:
                obj = Path(work) / ("cross_%s_%s_%s.o" % (target.split("-")[1], march, s.stem))
                subprocess.run([clang, "--target=" + target, "-march=" + march, "-x", "assembler-with-cpp", "-c", str(s),
                                "-o", str(obj)], check=True)
    return len(sources) * 4


def build(cxx, fixture, sources, out, march, defines, extra=()):
    """The fixture linked with the kernels, for one level and convention: the executable's path"""
    out = Path(out)
    objs = []
    for s in sources:
        obj = out.with_name(out.stem + "_" + s.stem + ".o")
        subprocess.run([cxx, "-march=" + march, *defines, "-x", "assembler-with-cpp", "-c", str(s), "-o", str(obj)], check=True)
        objs.append(str(obj))
    exe = out.with_suffix(".exe" if WINDOWS else "")
    subprocess.run([cxx, "-std=c++20", "-O2", "-march=" + march, *defines, "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-function", "-I" + str(ROOT), str(fixture), *objs, *extra, "-o", str(exe)], check=True)
    return exe


def run_fixture(cxx, name, fixture_text, sources, work, extra=(), clang=None):
    """The fixture built and run at every level and convention this PC can run; clang's assembler over the kernels. Prints a
    PASS line a build; raises on a failure. Returns the number of builds run"""
    work = Path(work)
    work.mkdir(parents=True, exist_ok=True)
    fixture = work / (name + ".cpp")
    fixture.write_text(fixture_text, encoding="utf-8")
    clang = clang if clang is not None else shutil.which("clang")
    if clang:
        n = cross_assemble(clang, sources, work)
        print("PASS %s: %d clang assemblies (ELF and COFF, both levels)" % (name, n))
    levels = [lv for lv in LEVELS if lv[0] == "x86-64" or has_avx2(cxx, work)]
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
        print("note: this CPU has no AVX2: the AVX2 bodies were assembled, not run")
    return runs
