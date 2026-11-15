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
  restart      the relay killed and started again, with a session that keeps its room (the test aid's) and without it (the Co-op
               tab's): both come back to the room by themselves within a few seconds, the joiner asking for the room before the maker
               made it again and after, and nothing they accepted before carries over
  gone         the maker's game ends and the relay is started again, so the room is really gone: the other player's asking is not a
               storm (a few datagrams, a few of the network's joins), a tab session gives up and says the room is closed
  nomaker      the relay has no maker for the room (the maker's game ended, a new one made the room again): a removal is refused
               where it is asked, and says why, instead of being reported as taken
  direct       20 of those cycles with coop_direct on: a pair over libjuice at every join, none left behind at every leave

    python -I -B tests/test_coop_soak.py [--cc gcc] [--only roomlimit|cycle|restart|gone|nomaker|direct]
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
    p.add_argument("--only", choices=("roomlimit", "cycle", "restart", "gone", "nomaker", "direct"))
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
            # 400 ms between the maker's and the joiner's noticing that the relay is gone puts them in the two orders (two cycles, the relay
            # down 0.05 s and 0.5 s: both shorter than the silence, so the order holds); before, the joiner who asked first waited 10 s, and
            # a tab's room was closed
            for relay, retry, skew in (("script", 0, 400), ("script", 0, -400), ("script", 1, 400), ("c", 0, 400), ("c", 1, -400)):
                name = "restart-%s-%d-%s" % (relay, retry, "joiner-first" if skew > 0 else "maker-first")
                result, code = run(folder, name, exe, build,
                                   ["--relay", relay, "--scenario", "restart", "--cycles", "2", "--every", "1", "--raise-joins", "--retry", str(retry),
                                    "--down", "0.05,0.5", "--skew", str(skew), "--max-back", "8000"])
                if code or not result:
                    failures.append("restart (%s relay, retry %d, %s): the soak failed (exit %s; see its output above)" % (relay, retry, "joiner first" if skew > 0 else "maker first", code))
        if a.only in (None, "gone"):
            for relay, retry, window in (("script", 0, 0), ("script", 1, 15), ("c", 0, 0)):
                result, code = run(folder, "gone-%s-%d" % (relay, retry), exe, build,
                                   ["--relay", relay, "--scenario", "gone", "--cycles", "1", "--raise-joins", "--retry", str(retry), "--down", "0.5",
                                    "--window", str(window)])
                if code or not result:
                    failures.append("gone (%s relay, retry %d): the asking for a room that is really gone is not bounded (exit %s; see its output above)" % (relay, retry, code))
        if a.only in (None, "nomaker"):
            for relay, retry, window in (("script", 0, 0), ("script", 1, 18), ("c", 0, 0), ("c", 1, 0)):
                result, code = run(folder, "nomaker-%s-%d" % (relay, retry), exe, build,
                                   ["--relay", relay, "--scenario", "nomaker", "--cycles", "1", "--raise-joins", "--retry", str(retry), "--window", str(window)])
                if code or not result:
                    failures.append("nomaker (%s relay, retry %d): a removal the relay would ignore was reported as taken (exit %s; see its output above)" % (relay, retry, code))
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
