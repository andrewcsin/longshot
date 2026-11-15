"""A short soak of co-op's session layer through both relays (tests/soak_coop.py drives tests/coop_soak_test.c, which runs the real
host/coop.c sessions in one process against scripts/coop_relay.py or host/coop_relay.c as another): joins, accepts, messages,
reliable events and leaves again and again, the relay killed and started again, a limit on rooms, and (libjuice over loopback)
a direct pair at each join. The long runs (500 cycles, 50 restarts, members that vanish, ThreadSanitizer) are for hand:
see tests/soak_coop.py. What this runs, with AddressSanitizer, UBSan and LeakSanitizer where the compiler has them:

  roomlimit    the relay allows one open room for a network: the second Make a room is refused and the Co-op tab says the limit is
               on rooms (not on joins), with and without a session that keeps its room
  cycle        40 joins and leaves of a second player (the same session and a new game by turns), accepting each time: the sessions'
               threads, files and sockets and the heap of the process end where they began and the relay's tables do not grow,
               through the script and through the hosted relay's code
  restart      the relay killed and started again three times, with a session that keeps its room (the test aid's) and without it
               (the Co-op tab's: the room is closed and the players make and join again)
  direct       20 of those cycles with coop_direct on: a pair over libjuice at every join, none left behind at every leave

    python -I -B tests/test_coop_soak.py [--cc gcc] [--only roomlimit|cycle|restart|direct]
"""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "Linux only: it counts threads, files and sockets in /proc and signals the relay"}

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("soak_coop", ROOT / "tests" / "soak_coop.py")
soak = importlib.util.module_from_spec(spec)
spec.loader.exec_module(soak)


def run(folder, name, exe, build, args):
    """One soak: its result dict (None when it did not write one) and the driver's exit code."""
    out = folder / name
    argv = ["soak_coop.py", "--build", build, "--exe", str(exe), "--out", str(out)] + args
    old, sys.argv = sys.argv, argv
    try:
        code = soak.main()
    finally:
        sys.argv = old
    try:
        return json.loads((out / "result.json").read_text()), code
    except (OSError, ValueError):
        return None, code


def steady(result, what):
    """Nothing the sessions or the relay hold grew: threads, files, sockets, heap, the relay's tables (a session list is bounded at 4096)."""
    problems = []
    for key in ("threads", "fds", "sockets", "heap"):
        g = result["client_growth"].get(key)
        if g and g["change"] != 0:
            problems.append("the sessions' %s changed by %s (%s -> %s)" % (key, g["change"], g["warm"], g["end"]))
    for key in ("threads", "fds", "sockets", "rooms", "locators", "by_addr", "prefix_rooms", "failed", "members_total", "banned"):
        g = result["relay_growth"].get(key)
        if g and g["change"] > 1:
            problems.append("the relay's %s grew by %s (%s -> %s)" % (key, g["change"], g["warm"], g["end"]))
    g = result["relay_growth"].get("rss_kb")
    if g and g["change"] > 2048:
        problems.append("the relay's resident memory grew by %s kB" % g["change"])
    return ["%s: %s" % (what, p) for p in problems]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--only", choices=("roomlimit", "cycle", "restart", "direct"))
    a = p.parse_args()
    if sys.platform != "linux":
        print("SKIP: Linux only")
        return 0
    failures = []
    with tempfile.TemporaryDirectory(prefix="longshot-coop-soak-") as temp:
        folder = Path(temp)
        build = "asan"
        try:
            exe = soak.compile_fixture(build, folder)
        except SystemExit:
            build = "plain"
            exe = soak.compile_fixture(build, folder)
        print("compiled the soak fixture (%s)" % build, flush=True)
        if a.only in (None, "roomlimit"):
            for retry in (0, 1):
                result, code = run(folder, "roomlimit%d" % retry, exe, build,
                                   ["--relay", "script", "--scenario", "roomlimit", "--cycles", "1", "--retry", str(retry), "--relay-args", "--rooms-per-network 1"])
                if code:
                    failures.append("roomlimit (retry %d): the player was not told the limit is on rooms (exit %s; see its output above)" % (retry, code))
        if a.only in (None, "cycle"):
            for relay in ("script", "c"):
                result, code = run(folder, "cycle-" + relay, exe, build,
                                   ["--relay", relay, "--scenario", "cycle", "--cycles", "40", "--every", "10", "--raise-joins"])
                if code or not result:
                    failures.append("cycle (%s relay): the soak failed (exit %s)" % (relay, code))
                else:
                    failures += steady(result, "cycle (%s relay)" % relay)
        if a.only in (None, "restart"):
            for relay, retry in (("script", 1), ("script", 0), ("c", 1)):
                result, code = run(folder, "restart-%s-%d" % (relay, retry), exe, build,
                                   ["--relay", relay, "--scenario", "restart", "--cycles", "3", "--every", "1", "--raise-joins", "--retry", str(retry),
                                    "--down", "0.05,0.5,2"])
                if code or not result:
                    failures.append("restart (%s relay, retry %d): the soak failed (exit %s)" % (relay, retry, code))
        if a.only in (None, "direct"):
            try:
                direct = soak.compile_fixture(build, folder, direct=True)
            except SystemExit as e:
                print("(no direct soak: %s)" % str(e).splitlines()[0])
                direct = None
            if direct:
                result, code = run(folder, "direct", direct, build,
                                   ["--relay", "script", "--scenario", "cycle", "--cycles", "20", "--every", "10", "--raise-joins", "--direct", "on"])
                if code or not result:
                    failures.append("direct (script relay): the soak failed (exit %s)" % code)
                else:
                    failures += steady(result, "direct")
                    if not result["direct_rows"]:
                        failures.append("direct: no pair was ever proved")
    if failures:
        print("FAIL:\n  " + "\n  ".join(failures))
        return 1
    print("PASS: the co-op session layer soaked through both relays")
    return 0


if __name__ == "__main__":
    sys.exit(main())
