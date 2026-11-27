"""Linux's Win32 memory calls (host/posix/win32_posix.c) find the guest window where the lift put it, not at a fixed
address. The window's base is the lift's choice (builder/crates/llvm `memory_base_for`: 0x70000000 on Linux, 16 TB on
Windows or with LONGSHOT_MEMORY_BASE=high), and win32_posix.c is built into longshot_vk.so too, without the lift's
headers, so both copies ask the executable (host/hos_main.c `hos_posix_guest_window`). Inside the window VirtualQuery
says committed without asking the kernel, a commit is nothing to do, and a decommit or MEM_RESET gives the pages back
through `hos_posix_guest_discard` (MADV_REMOVE on the memfd's shared window: MADV_DONTNEED would leave a shared
mapping's pages as they were, and the game would read old data where it expects zeros).

The real win32_posix.c is compiled whole with tests/posix_guest_window_test.c, a program that exports
`hos_posix_guest_window` and `hos_posix_guest_discard` as the executable does, each case in its own process:

- low: the window at 0x70000000: an address in it is committed (its allocation base the window's), a decommit and a
  MEM_RESET there go through the discard hook, an address at 16 TB is the kernel's (free) and its decommit is not the
  hook's;
- high: the window at 16 TB (LONGSHOT_MEMORY_BASE=high): the same with the two addresses' parts swapped;
- none: the program exports no window (win32_posix.c linked alone, as into a test): no address is the window's.

The broken variant must fail: the file with the window at main's fixed 16 TB (`GUEST_LO`), its low case.

    python -I -B tests/test_posix_guest_window.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "host/posix is Linux's Win32 layer: checked on Linux"}

ROOT = Path(__file__).resolve().parents[1]
CASES = ("low", "high", "none")
# (the broken variant: the window at a fixed address again, as before the base was the lift's choice)
FIXED = """#define GUEST_LO 0x100000000000ULL
#define GUEST_HI (GUEST_LO + (1ULL << 39))
static int in_guest_window(uintptr_t p, size_t n) { return p >= GUEST_LO && p + n <= GUEST_HI; }
static _Atomic uintptr_t guest_lo = GUEST_LO, guest_hi = GUEST_HI;
"""


def build(cc, source, exe, define):
    cmd = [cc, "-std=gnu11", "-O1", "-w", "-D_GNU_SOURCE", "-I", str(ROOT / "host/posix"), str(source),
           str(ROOT / "tests/posix_guest_window_test.c"), "-o", str(exe), "-rdynamic", "-ldl", "-lpthread", "-lm"]
    if define:
        cmd.insert(1, define)
    subprocess.run(cmd, check=True)


def run(exe, case):
    r = subprocess.run([str(exe), case], capture_output=True, text=True, timeout=60)
    return r.returncode, (r.stdout + r.stderr).strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--cc", default="gcc")
    a = ap.parse_args()
    if sys.platform == "win32":
        print("test_posix_guest_window: skipped (Linux's layer)")
        return 0
    posix = (ROOT / "host/posix/win32_posix.c").read_text(encoding="utf-8")
    start = posix.find("#include <stdatomic.h>\nstatic _Atomic uintptr_t guest_lo, guest_hi;")
    end = posix.find("/* ---- errors ---- */")
    if start < 0 or end < start:
        raise SystemExit("FAIL: win32_posix.c has no guest window lookup (guest_lo, guest_hi, in_guest_window) before "
                         "its errors section")
    failed = 0
    with tempfile.TemporaryDirectory(prefix="posix-guest-window-") as tmp:
        tmp = Path(tmp)
        exes = {}
        for case in CASES:
            # (none: the program defines no hos_posix_guest_window, as a test linking win32_posix.c alone)
            exes[case] = tmp / ("t-" + case)
            build(a.cc, ROOT / "host/posix/win32_posix.c", exes[case], "-DWINDOW_" + case.upper())
        for case in CASES:
            code, out = run(exes[case], case)
            print("%-5s %s%s" % (case, "ok" if code == 0 else "FAIL", ("\n      " + out) if code else ""))
            failed += code != 0
        broken = tmp / "broken.c"
        broken.write_text(posix[:start] + "#include <stdatomic.h>\n" + FIXED + posix[end:], encoding="utf-8")
        exe = tmp / "t-broken"
        build(a.cc, broken, exe, "-DWINDOW_LOW")
        code, out = run(exe, "low")
        if code == 0:
            print("FAIL: the broken variant (the window at a fixed 16 TB) passed the low case")
            failed += 1
        else:
            print("broken variant fails as it must: %s" % out.splitlines()[0] if out else "broken variant fails")
    print("test_posix_guest_window: %s" % ("ok" if not failed else "%d failed" % failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
