"""host/coop_path.c, co-op's path layer (the per-member exchange that finds a direct UDP path between two games, and its
timers), without the session, the relay or any socket: tests/coop_path_test.c, compiled with host/coop_proto.c, host/coop_net.c
(its lock) and Monocypher, runs the layer against a scripted ICE backend and a host that records every PATH message, on a clock
it moves. HELLO and its schedule, the controlling and the controlled side, the credentials and candidates both ways, the PROBE
and ECHO that make a pair direct, everything that is refused, every way a pair ends and the waits before the next attempt, the
relay that runs on a PC, late calls of a closed agent, and the budget of a member's datagrams. On Linux with AddressSanitizer
and UBSan when the compiler has them.

    python -I -B tests/test_coop_path.py [--cc gcc]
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
MONOCYPHER = ROOT / "third_party" / "monocypher"


def compile_fixture(cc, folder):
    """The fixture's path; with sanitizers on Linux when this compiler links them."""
    run = lambda cmd: subprocess.run(cmd, capture_output=True, text=True, timeout=300)
    exe = folder / "coop_path_test.exe"
    # (mingw's printf takes its own stdio; Winsock and BCryptGenRandom are coop_net.c's)
    if os.name == "nt":
        tries, libs = [["-D__USE_MINGW_ANSI_STDIO=1", "-D_CRT_SECURE_NO_WARNINGS"]], ["-lws2_32", "-lbcrypt", "-liphlpapi"]
    else:
        tries, libs = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []], ["-pthread"]
    for i, extra in enumerate(tries):
        mono = folder / "monocypher.o"
        r = run([cc, "-std=c99", "-O2", "-w", "-c", str(MONOCYPHER / "monocypher.c"), "-o", str(mono)] + extra)
        if r.returncode == 0:
            r = run([cc, "-std=gnu11", "-D_GNU_SOURCE", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT / "host"),
                     str(ROOT / "tests" / "coop_path_test.c"), str(ROOT / "host" / "coop_path.c"), str(ROOT / "host" / "coop_net.c"),
                     str(ROOT / "host" / "coop_proto.c"), str(mono), "-o", str(exe)] + extra + libs)
        if r.returncode == 0:
            print("compiled%s" % (" with " + " ".join(extra) if extra else ""))
            return exe
        if i + 1 == len(tries):
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the fixture does not compile")
        print("(not with %s: %s)" % (" ".join(extra), ((r.stdout + r.stderr).strip().splitlines() or [""])[-1]))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="longshot-coop-path-") as temp:
        exe = compile_fixture(a.cc, Path(temp))
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
        sys.stdout.write(r.stdout)
        sys.stdout.write(r.stderr)
        if r.returncode or "coop_path: passed" not in r.stdout:
            print("FAIL: tests/coop_path_test.c exited %d" % r.returncode)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
