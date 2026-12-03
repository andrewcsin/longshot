"""Game-free: a crash with the guest window mapped is not held by its core dump (host/hos_core_filter.h). The window is a
memfd's, mapped shared (host/hos_main.c reserve_guest when udmabuf can be used, and always with the renderer's
process), and the default coredump_filter (0x33) dumps a memfd's shared mapping whole: an 8 GB window took 42 s here, the
game's 512 GB most of an hour. A program maps a sparse 2 GB memfd shared, applies hos_core_without_shared, checks that
its coredump_filter reads 0x31, and crashes: it must be gone within 3 s. --compare also times it without the filter
(slow: the dump reads every page). The source: host/hos_main.c applies it on both memfd paths, and the renderer's role
(build_core::render_proc) writes the same.

    python -I -B tests/test_core_filter.py [--cc CC] [--compare]
"""
import argparse
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "Linux's core dumps"}
RUN_ALL_ALONE = True

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = r"""
#define _GNU_SOURCE
#include "hos_core_filter.h"
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
int main(int argc, char **argv) {
    if (argc > 1 && !hos_core_without_shared()) return 3;
    char got[16] = "";
    FILE *f = fopen("/proc/self/coredump_filter", "r");
    if (!f || !fgets(got, sizeof got, f)) return 4;
    fclose(f);
    printf("filter %s", got);
    fflush(stdout);
    int fd = memfd_create("t", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, 2ll << 30)) return 5;
    char *p = mmap(0, 2ull << 30, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NORESERVE, fd, 0);
    if (p == MAP_FAILED) return 6;
    p[0] = 1;
    signal(SIGSEGV, SIG_DFL);
    raise(SIGSEGV);
    return 0;
}
"""


def check(cond, why):
    if not cond:
        raise SystemExit("FAIL: " + why)


def run(exe, *args):
    t = time.monotonic()
    r = subprocess.run([str(exe), *args], capture_output=True, text=True, timeout=600)
    return r, time.monotonic() - t


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--compare", action="store_true")
    args = parser.parse_args()
    if sys.platform != "linux" or not shutil.which(args.cc):
        print("SKIP: Linux and a C compiler")
        return
    main_c = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    check(main_c.count("hos_core_without_shared();") == 2, "host/hos_main.c applies the filter on both memfd paths")
    role = (ROOT / "builder/crates/build-core/src/render_proc.rs").read_text(encoding="utf-8")
    check('"/proc/self/coredump_filter", "0x31"' in role, "the renderer's role applies the same filter")
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = Path(tmp) / "p.c", Path(tmp) / "p"
        src.write_text(PROGRAM, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-O1", "-Wall", "-Werror", "-I", str(ROOT / "host"), str(src), "-o", str(exe)],
                       check=True, timeout=120)
        r, took = run(exe, "filter")
        check(r.stdout.strip() == "filter 00000031", "the filter reads %r" % r.stdout)
        check(r.returncode == -11, "the program crashed (%d)" % r.returncode)
        check(took < 3, "a crash with a 2 GB shared memfd took %.1f s with the filter" % took)
        line = "PASS: a crash with a shared memfd window ends in %.1f s (coredump_filter 0x31)" % took
        if args.compare:
            _, slow = run(exe)
            line += "; %.1f s without the filter" % slow
        print(line)


if __name__ == "__main__":
    main()
