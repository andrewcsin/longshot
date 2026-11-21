"""Compiler selection and baseline CPU detection for the animation fixtures."""
import os
import platform
import shlex
import shutil
import subprocess
import sys


def compiler(option):
    selected = option if option is not None else os.environ.get("CC")
    if selected is not None:
        command = [selected] if shutil.which(selected) else shlex.split(selected, posix=os.name != "nt")
        if os.name == "nt":
            command = [part.strip('"') for part in command]
        if not command or not shutil.which(command[0]):
            sys.exit("FAIL: selected C compiler is unavailable: %s" % selected)
        return command
    for name in ("gcc", "clang"):
        if shutil.which(name):
            return [name]
    print("SKIP: no C compiler")
    return None


def cpu_features(cc, tmp, level):
    # This probe is compiled for the baseline CPU, never with the flags being tested.
    source = r'''
#if defined(__i386__) || defined(__x86_64__)
#include <cpuid.h>
int main(int argc, char **argv) {
    unsigned a, b, c, d, xlo, xhi;
    (void)argv;
    if (!__get_cpuid(1, &a, &b, &c, &d)) return 1;
    const unsigned fma = (1u << 12) | (1u << 19) | (1u << 27) | (1u << 28);
    if ((c & fma) != fma) return 1;
    __asm__ volatile ("xgetbv" : "=a"(xlo), "=d"(xhi) : "c"(0));
    if ((xlo & 6) != 6) return 1;
    if (argc == 1) return 0;
    const unsigned v2 = (1u << 0) | (1u << 9) | (1u << 13) | (1u << 20) | (1u << 23);
    const unsigned v3 = (1u << 22) | (1u << 29);
    if ((c & (v2 | v3)) != (v2 | v3)) return 1;
    if (!__get_cpuid_count(7, 0, &a, &b, &c, &d) || (b & 0x128u) != 0x128u) return 1;
    if (!__get_cpuid(0x80000001u, &a, &b, &c, &d) || (c & 0x21u) != 0x21u) return 1;
    return 0;
}
#else
int main(void) { return 1; }
#endif
'''
    src = tmp / "cpu_probe.c"
    exe = tmp / ("cpu_probe.exe" if os.name == "nt" else "cpu_probe")
    src.write_text(source, encoding="utf-8")
    machine = platform.machine().lower()
    baseline = (["-march=x86-64", "-mno-avx", "-mno-fma"] if machine in ("x86_64", "amd64") else
                ["-march=i686", "-mno-avx", "-mno-fma"] if machine in ("i386", "i486", "i586", "i686", "x86") else [])
    built = subprocess.run(cc + baseline + [str(src), "-o", str(exe)], capture_output=True)
    if built.returncode:
        print("SKIP: could not build the baseline CPU feature probe")
        return False
    return subprocess.run([str(exe)] + (["v3"] if level == "v3" else []), capture_output=True).returncode == 0
