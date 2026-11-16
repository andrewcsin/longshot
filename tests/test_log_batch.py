"""The host's log writer, extracted unmodified from host/hos_thread.c, with the CRT stream calls as spies.

stderr is unbuffered, so each line was a write of its own: 30-90 a second in play, each extending the log file, which kept a
slow game disk busy. The writer now waits a little after a line and writes the lines of that time in one write
(HOS_LOG_BATCH_MS, default 250). Checked: the lines of that time go in one write, in order; with no setting a line waits
about 250 ms; 0 keeps the old timing; a queue half full goes out without the wait; a way out (log_flush) writes what waits,
once. Threads: 8 threads log at once and every line comes out once, each thread's in its order. Slow sink: a write that
takes 50 ms holds no caller (the calling thread's 100 lines take far less than one write). HOS_LOG_SYNC=1: one write per
line by the calling thread, as before. Exit: lines still queued when main returns go out (atexit). Crash: in the game's order
(the crash report's filter, installed after the writer's, flushes the queue), lines still queued when the process aborts
go out before it dies, also when another thread holds the queue lock at that moment (the writer does, at each wake).

On Windows the writer is the Windows queue; on Linux the same code runs on host/posix's shims (windows.h, win32_posix.c).

python -I -B tests/test_log_batch.py [--cc gcc] [--source host/hos_thread.c]
"""
import argparse
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
# the environment each case runs with (each a fresh process: the writer reads its settings once). The batch case's 1 s wait
# holds its 120 ms of lines and checks well inside it on a busy runner.
CASES = {
    "batch": {"HOS_LOG_BATCH_MS": "1000"},
    "default": {},
    "off": {"HOS_LOG_BATCH_MS": "0"},
    "burst": {"HOS_LOG_BATCH_MS": "2000"},
    "flush": {"HOS_LOG_BATCH_MS": "2000"},
    "threads": {},
    "slow": {"HOS_LOG_BATCH_MS": "0"},
    "sync": {"HOS_LOG_SYNC": "1"},
    "exit": {"HOS_LOG_BATCH_MS": "2000"},
    "crash": {"HOS_LOG_BATCH_MS": "2000"},
    "crash_locked": {"HOS_LOG_BATCH_MS": "2000"},
    "inversion": {"HOS_LOG_BATCH_MS": "0"},
}
INVERSION_RUNS = 12   # (the race: this many fresh processes, each a chance for the deadlock)
CRASH_LINES = "".join("[hos test] line %d\n" % i for i in range(10))
EXIT_LINES = "".join("[hos test] line %d\n" % i for i in range(20))
START = "#if (defined(_WIN32) || defined(__linux__)) && !defined(__EMSCRIPTEN__)\nstatic SRWLOCK log_lock"
END = "\n#else\nstatic int log_queue("


def log_block(source):
    if source.count(START) != 1 or source.count(END) != 1:
        raise SystemExit("FAIL: the log queue block of host/hos_thread.c was not found")
    start = source.index(START) + len(START.split("\n")[0]) + 1
    return source[start:source.index(END)]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source", type=Path, default=ROOT / "host/hos_thread.c")
    a = p.parse_args()
    template = (ROOT / "tests/log_batch_test.c").read_text(encoding="utf-8")
    fixture = template.replace("/* ACTUAL_LOG */", log_block(a.source.read_text(encoding="utf-8")))
    linux = os.name != "nt"
    failed = []
    with tempfile.TemporaryDirectory(prefix="longshot-log-batch-") as temp:
        c_file, exe = Path(temp) / "fixture.c", Path(temp) / "fixture.exe"
        c_file.write_text(fixture, encoding="utf-8")
        cmd = [a.cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-include", str(ROOT / "gpu/vk/compat/longshot_env.h")]
        # (Linux: the host's own flags for the shims: host/posix/windows.h found first, and win32_posix.c linked in)
        if linux:
            cmd += ["-I" + str(ROOT / "host/posix"), "-I" + str(ROOT / "host"), "-D_GNU_SOURCE"]
        cmd += [str(c_file)]
        if linux:
            shim = Path(temp) / "win32_posix.o"
            built = subprocess.run([a.cc, "-c", "-O2", "-w", "-I" + str(ROOT / "host/posix"), "-I" + str(ROOT / "host"),
                                    "-D_GNU_SOURCE", str(ROOT / "host/posix/win32_posix.c"), "-o", str(shim)],
                                   capture_output=True, text=True, timeout=120)
            if built.returncode:
                print(built.stdout + built.stderr)
                return 1
            cmd += [str(shim), "-lpthread", "-ldl"]
        cmd += ["-o", str(exe)]
        result = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        if result.returncode:
            print(result.stdout + result.stderr)
            return 1
        for case, changes in CASES.items():
            env = {k: v for k, v in os.environ.items() if k not in ("HOS_LOG_BATCH_MS", "HOS_LOG_SYNC")}
            env.update(changes)
            # (a race: each run of "inversion" is a fresh process, and a deadlock shows in some of them)
            runs = [subprocess.run([str(exe), case], capture_output=True, text=True, timeout=60, env=env)
                    for _ in range(INVERSION_RUNS if case == "inversion" else 1)]
            run = runs[-1]
            if case == "inversion":
                ok = all(r.returncode == 0 and r.stdout == "PASS: inversion\n" for r in runs)
                if not ok:
                    print("deadlocked in %d of %d runs" % (sum(1 for r in runs if r.returncode == 3), len(runs)))
                    sys.stdout.write(run.stderr)
            elif case == "exit":   # (no PASS line: stdout is what went out at exit, and nothing else)
                ok = run.returncode == 0 and run.stdout == EXIT_LINES
            elif case in ("crash", "crash_locked"):
                if not linux:
                    print("skipped: crash (the Linux abort path)")
                    continue
                ok = run.returncode == -signal.SIGABRT and run.stderr.endswith(CRASH_LINES)
            else:
                ok = run.returncode == 0 and run.stdout == "PASS: %s\n" % case
            if ok:
                print("PASS: %s" % case)
            else:
                sys.stdout.write(run.stdout)
                sys.stdout.write(run.stderr)
                print("FAIL: %s (exit %s)" % (case, run.returncode))
                failed.append(case)
    if failed:
        print("FAIL: " + ", ".join(failed))
        return 1
    print("all %d cases passed" % len(CASES))
    return 0


if __name__ == "__main__":
    sys.exit(main())
