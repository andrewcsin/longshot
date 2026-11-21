"""Compiler selection for the game-free VFX fixtures."""
import os
import shutil
import subprocess
from pathlib import Path


def compiler(explicit):
    configured = explicit or os.environ.get("CC")
    if configured:
        found = shutil.which(configured)
        if not found:
            raise SystemExit("FAIL: configured C compiler not found: %s" % configured)
        return found
    if os.name == "nt":
        mingw = os.environ.get("LONGSHOT_MINGW") or str(Path(__file__).resolve().parents[1] / "llvm-mingw")
        candidate = Path(mingw) / "bin" / "clang.exe"
        if candidate.is_file():
            return str(candidate)
        if os.environ.get("LONGSHOT_MINGW"):
            raise SystemExit("FAIL: configured llvm-mingw compiler not found: %s" % candidate)
        return shutil.which("x86_64-w64-mingw32-clang")
    return shutil.which("clang") or shutil.which("gcc")


def supports_v3(cc, tmp):
    """Check CPUID and OS-enabled AVX state from a baseline executable."""
    src = Path(tmp) / "v3_probe.c"
    exe = Path(tmp) / ("v3_probe.exe" if os.name == "nt" else "v3_probe")
    src.write_text(r'''
#include <cpuid.h>
int main(void) {
    unsigned a, b, c, d, lo, hi;
    const unsigned leaf1 = (1u<<0)|(1u<<9)|(1u<<12)|(1u<<13)|(1u<<19)|(1u<<20)|
                           (1u<<22)|(1u<<23)|(1u<<26)|(1u<<27)|(1u<<28)|(1u<<29);
    if (!__get_cpuid(1, &a, &b, &c, &d) || (c & leaf1) != leaf1) return 1;
    __asm__ volatile ("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    if ((lo & 6) != 6) return 1;
    if (!__get_cpuid_count(7, 0, &a, &b, &c, &d) || (b & 0x128) != 0x128) return 1;
    if (!__get_cpuid(0x80000001u, &a, &b, &c, &d) || !(c & (1u<<5))) return 1;
    return 0;
}
''', encoding="utf-8")
    result = subprocess.run([cc, "-std=gnu11", "-O2", "-march=x86-64", str(src), "-o", str(exe)], capture_output=True, text=True)
    if result.returncode:
        raise SystemExit("FAIL: CPU capability probe build:\n" + result.stderr)
    return subprocess.run([str(exe)]).returncode == 0
