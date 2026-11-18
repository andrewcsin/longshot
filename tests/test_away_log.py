"""HOS_AWAY_LOG_MS: away_log_ms, away_cpu_ns and away_log (host/hos_thread.c).

The three functions are cut out of the source by their text and compiled into a C fixture with stubs: HosThread with
aw_t0/aw_cpu0/aw_site, a CLOCK_MONOTONIC hos_now_ns, a hos_thread_name that says "sead::MainThread", and a hos_log that
prints to stdout. Each case is its own process so away_log_ms's cached load sees the case's environment. The cases check
the switch unset (-1), a busy and a sleeping released-core stretch against their wall and CPU times, a stretch below the
threshold, and that aw_t0 is cleared every time. Game-free: nothing here needs a dump or the game.

python -I -B tests/test_away_log.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the Linux CLOCK_THREAD_CPUTIME_ID path"}

ROOT = Path(__file__).resolve().parents[1]
START = [
    "static int away_log_ms(void) {",
    "static int64_t away_cpu_ns(void) {",
    "static void away_log(HosThread *t) {",
]
MARK = "/* ACTUAL_AWAY_LOG */"
LINE = re.compile(r"away: (\S+) ([0-9.]+) ms \(on a CPU ([0-9.]+) ms\) from ")


def block(source, start):
    if source.count(start) != 1:
        raise SystemExit("FAIL: host/hos_thread.c has no %s (or more than one)" % start)
    i = source.index(start)
    j = source.index("\n}\n", i) + len("\n}\n")
    return source[i:j]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source", type=Path, default=ROOT / "host/hos_thread.c")
    a = p.parse_args()
    if os.name != "posix" or sys.platform == "darwin":
        print("skipped: the Linux host path")
        return 0
    source = a.source.read_text(encoding="utf-8")
    cut = "\n".join(block(source, s) for s in START)
    template = (ROOT / "tests/away_log_test.c").read_text(encoding="utf-8")
    fixture = template.replace(MARK, cut)
    failed = []
    with tempfile.TemporaryDirectory(prefix="longshot-away-log-") as temp:
        c_file, exe = Path(temp) / "fixture.c", Path(temp) / "fixture"
        c_file.write_text(fixture, encoding="utf-8")
        built = subprocess.run([a.cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-D_GNU_SOURCE",
                                str(c_file), "-o", str(exe), "-ldl"], capture_output=True, text=True, timeout=120)
        if built.returncode:
            print(built.stdout + built.stderr)
            return 1
        base = dict(os.environ)
        base.pop("HOS_AWAY_LOG_MS", None)

        def run(mode, ms=None):
            env = dict(base)
            if ms is not None:
                env["HOS_AWAY_LOG_MS"] = str(ms)
            r = subprocess.run([str(exe), mode], capture_output=True, text=True, timeout=30, env=env)
            if r.returncode:
                print("FAIL: %s: exit %d, stderr %r" % (mode, r.returncode, r.stderr.strip()))
                failed.append(mode)
            return r.stdout

        # (a) unset: one cached load, -1 (off).
        out = run("ms").strip()
        if out == "-1":
            print("PASS: (a) HOS_AWAY_LOG_MS unset -> away_log_ms() = -1")
        else:
            print("FAIL: (a) unset: printed %r, want -1" % out)
            failed.append("a")

        def check_stretch(mode, ms, want_line, min_wall=None, min_cpu=None, max_cpu=None):
            out = run(mode, ms)
            m = LINE.search(out)
            t0 = "t0=0" in out
            if want_line:
                ok = bool(m) and m.group(1) == "sead::MainThread"
                if m:
                    wall, cpu = float(m.group(2)), float(m.group(3))
                    ok = ok and (min_wall is None or wall >= min_wall) and (min_cpu is None or cpu >= min_cpu) \
                              and (max_cpu is None or cpu < max_cpu)
                else:
                    wall = cpu = -1.0
                detail = "wall %.1f ms, CPU %.1f ms" % (wall, cpu)
            else:
                ok = not m
                detail = "no away: line"
            if not t0:
                ok = False
                detail += ", aw_t0 not cleared (%s)" % out.strip().replace("\n", " / ")
            if ok:
                print("PASS: %s HOS_AWAY_LOG_MS=%d -> %s, aw_t0 cleared" % (mode, ms, detail))
            else:
                print("FAIL: %s HOS_AWAY_LOG_MS=%d -> %s, want %s and aw_t0 cleared" %
                      (mode, ms, out.strip().replace("\n", " / "), detail))
                failed.append(mode)

        # (b) 20 ms busy: one line with wall >= 20 and CPU >= 15; (e) aw_t0 cleared after it.
        check_stretch("busy", 5, True, min_wall=20, min_cpu=15)
        # (c) 20 ms nanosleep: one line, but the thread spent < 5 ms on a CPU.
        check_stretch("nap", 5, True, min_wall=20, max_cpu=5)
        # (d) 10 ms at a 50 ms threshold: no line, still aw_t0 cleared.
        check_stretch("short", 50, False)

    if failed:
        print("FAIL: " + ", ".join(failed))
        return 1
    print("all 4 cases passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
