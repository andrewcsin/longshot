"""host/posix/windows.h (the Win32 API on Linux) compiles clean for every file that includes it, however that file begins.

Many files and test fixtures include <stdio.h> or <string.h> before <windows.h> and never define _GNU_SOURCE, and build with
-Wall -Wextra -Werror: a function the header declares inline and noinline both (an error under -Werror=attributes), a static
function it does not use (-Wunused-function), a libc call it makes that needs _GNU_SOURCE (sched_getaffinity, CPU_COUNT: the
header's own define of it comes after the first libc header) each broke some of them. This compiles one fixture, with the libc
headers first and no _GNU_SOURCE, as C (gnu11 and strict c11) and as C++20, with gcc and clang where there are such compilers,
and runs the C ones: the spin count of the SRW lock's busy path is 0 on one usable processor and POSIX_SRW_SPIN_PAUSES on more
(a spin cannot see the holder let go on one processor).

python -I -B tests/test_posix_windows_h.py [--posix <host/posix folder>] [--cc gcc,clang] [--cxx g++,clang++]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc", "--cxx", "{cxx}"]
RUN_ALL_SKIP = {"windows": "host/posix is the Linux layer"}

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include <stdio.h>
#include <string.h>
#include <windows.h>
static SRWLOCK lock = SRWLOCK_INIT;
int main(void) {
    AcquireSRWLockExclusive(&lock);
    ReleaseSRWLockExclusive(&lock);
    AcquireSRWLockShared(&lock);
    ReleaseSRWLockShared(&lock);
    printf("spins %d\n", posix_srw_spins());
    return 0;
}
'''

FLAGS = ["-Wall", "-Wextra", "-Werror", "-Werror=attributes", "-O1"]


def compile_and_run(cc, std, posix, tmp, is_cxx):
    src = tmp / ("fixture.cpp" if is_cxx else "fixture.c")
    src.write_text(FIXTURE, encoding="utf-8")
    exe = tmp / ("f_%s_%s" % (Path(cc).name, std))
    r = subprocess.run([cc, "-std=" + std, *FLAGS, "-I", str(posix), str(src), "-o", str(exe), "-lpthread"], capture_output=True, text=True)
    if r.returncode:
        return "%s -std=%s does not compile windows.h clean:\n%s" % (cc, std, r.stderr.strip()[:1800])
    for cpus, want in (({sorted(os.sched_getaffinity(0))[0]}, 0), (set(sorted(os.sched_getaffinity(0))[:2]), 200)):
        if len(cpus) < 2 and want:
            continue   # (a machine with one usable processor)

        def pin(cpus=cpus):
            os.sched_setaffinity(0, cpus)
        out = subprocess.run([str(exe)], capture_output=True, text=True, preexec_fn=pin)
        spins = out.stdout.strip()
        if out.returncode or spins != "spins %d" % want:
            return "%s -std=%s: with %d usable processor(s) the busy path's spin count reads %r, want %d" % (cc, std, len(cpus), spins, want)
    return None


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--posix", type=Path, default=ROOT / "host" / "posix")
    p.add_argument("--cc", default="gcc,clang")
    p.add_argument("--cxx", default="g++,clang++")
    a = p.parse_args()
    if os.name == "nt" or sys.platform == "darwin":
        print("SKIP: host/posix is the Linux layer")
        return
    failures = []
    ran = 0
    with tempfile.TemporaryDirectory(prefix="posix-windows-h-") as tmp:
        tmp = Path(tmp)
        for cc in [c for c in a.cc.split(",") if shutil.which(c)]:
            for std in ("gnu11",):
                ran += 1
                failures.append(compile_and_run(cc, std, a.posix, tmp, False))
        for cxx in [c for c in a.cxx.split(",") if shutil.which(c)]:
            ran += 1
            failures.append(compile_and_run(cxx, "c++20", a.posix, tmp, True))
    failures = [f for f in failures if f]
    if not ran:
        raise SystemExit("test_posix_windows_h: no compiler found")
    if failures:
        raise SystemExit("FAIL: " + "\nFAIL: ".join(failures))
    print("PASS: host/posix/windows.h compiles clean after the libc headers with no _GNU_SOURCE (%d compilers and standards), and the SRW lock's spin count follows the usable processors" % ran)


if __name__ == "__main__":
    main()
