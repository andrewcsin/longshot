"""third_party/libjuice, the ICE library co-op's optional direct connections will use (nothing in the runtime links it yet),
compiled as it is and driven by tests/libjuice_ice_test.c: two agents in one process connect over the loopback addresses
(no network is needed) and pass datagrams of 1,200 bytes, co-op's largest, both ways. Seven checks in one process: the
credentials the library takes and refuses; the standard descriptions with candidates trickled across, on 127.0.0.1 and with
every address the PC has; credentials of our own with every candidate and description sent twice; one player with two peers
on one multiplexed socket; the same over ::1 (skipped, and said so, where the PC lists no ::1); and a control in which no
candidate crosses and nothing may connect. Each connected case checks the pair ICE chose, that no role conflict had to be
resolved, and the bytes of 40 distinct frames each way.

The library is compiled without warnings turned into errors (it is upstream's, unmodified) but the driver with -Wall -Wextra
-Werror, in plain C11 with GNU extensions (strict -std=c11 hides getaddrinfo), without the server (-DNO_SERVER) and with
JUICE_ENABLE_LOCALHOST_ADDRESS, which this test alone needs. On Linux the driver also runs under AddressSanitizer and under
ThreadSanitizer when the compiler has them: libjuice calls back on its own thread, which is how co-op will meet it. Not
UndefinedBehaviorSanitizer: clang's function-type check flags upstream's src/picohash.h (a SHA-1 update called through a
cast pointer), which this repository may not change.

    python -I -B tests/test_libjuice_ice.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
JUICE = ROOT / "third_party" / "libjuice"
DRIVER = ROOT / "tests" / "libjuice_ice_test.c"
DEFINES = ["-DUSE_NETTLE=0", "-DJUICE_STATIC", "-DRELEASE=1", "-DNO_SERVER", "-DJUICE_ENABLE_LOCALHOST_ADDRESS=1"]
INCLUDES = ["-I" + str(JUICE / "include"), "-I" + str(JUICE / "include" / "juice"), "-I" + str(JUICE / "src")]


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=600, **kw)


def first_line(r):
    return ((r.stdout + r.stderr).strip().splitlines() or [""])[-1]


def build(cc, folder, label, extra):
    """The driver's path when the library and the driver compile and link with extra (sanitizer flags); None when they do not."""
    exe = folder / ("libjuice_ice_test" + (".exe" if os.name == "nt" else ""))
    if os.name == "nt":   # (mingw's printf takes its own stdio; Winsock and BCryptGenRandom are the library's)
        flags, libs = ["-DWIN32_LEAN_AND_MEAN", "-D_CRT_SECURE_NO_WARNINGS", "-D__USE_MINGW_ANSI_STDIO=1"], ["-lws2_32", "-lbcrypt"]
    else:
        flags, libs = ["-pthread"], []
    sources = sorted(str(p) for p in (JUICE / "src").glob("*.c"))
    # (the objects land in the working folder, named by their sources)
    r = run([cc, "-std=gnu11", "-O1", "-g", "-w", *DEFINES, *flags, *extra, *INCLUDES, "-c", *sources], cwd=str(folder))
    if r.returncode == 0:
        r = run([cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-DJUICE_STATIC", *flags, *extra,
                 "-I" + str(JUICE / "include"), "-c", str(DRIVER), "-o", str(folder / "driver.o")])
    if r.returncode == 0:
        objects = sorted(str(p) for p in folder.glob("*.o"))
        r = run([cc, *objects, "-o", str(exe), *flags, *extra, *libs])
    if r.returncode:
        if not extra:
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: libjuice and its driver do not compile")
        print("(not with %s: %s)" % (label, first_line(r)))
        return None
    print("compiled%s" % (" with " + label if label else ""))
    return exe


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    a = p.parse_args()
    if not shutil.which(a.cc):
        print("SKIP: no C compiler (%s)" % a.cc)
        return 0
    variants = [("", [])]
    if os.name != "nt":
        variants += [("AddressSanitizer", ["-fsanitize=address"]), ("ThreadSanitizer", ["-fsanitize=thread"])]
    failed = []
    with tempfile.TemporaryDirectory(prefix="longshot-libjuice-") as temp:
        for i, (label, extra) in enumerate(variants):
            folder = Path(temp) / str(i)
            folder.mkdir()
            exe = build(a.cc, folder, label, extra)
            if not exe:
                continue
            r = run([str(exe)])
            sys.stdout.write(("--- %s ---\n" % label if label else "") + r.stdout)
            sys.stdout.write(r.stderr)
            if r.returncode or "libjuice-ice-test: passed" not in r.stdout:
                failed.append(label or "plain")
                print("FAIL: tests/libjuice_ice_test.c%s exited %d" % (" under " + label if label else "", r.returncode))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
