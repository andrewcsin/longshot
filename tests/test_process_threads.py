"""process_threads(): the processors this process may run on, on Linux (host/hos_thread.c).

Windows counts the processors in the process affinity mask (with one processor group). Linux had no body there, so it
returned 0, which every caller reads as "not known": hos_spin_ns kept the 20 us spin on every thread of every machine, and
the 5 us spin for more than 6 processors never applied. Linux now counts the PROCESS's mask, captured at process start by
the posix shim (GetProcessAffinityMask, host/posix/win32_posix.c): sched_getaffinity(0) on Linux is the CALLING THREAD's
mask, and the host takes the reserved core off the game's threads, so a game thread would count too few. The online
processors are the fallback where that mask is not known. Callers: hos_spin_ns (the spin length: the one that changes on
Linux) and sleep_ns (its count goes to the log line and to the short-sleep choice, which on Linux is the timer whatever
the count, so the count changes nothing there).

The fixture is the real function cut from the source, with the shim's process mask captured by a constructor. Each case
starts it with the affinity mask narrowed to k processors (preexec) and checks the count is k. One case also narrows the
CALLING THREAD inside the fixture: the count must stay k (the process's), not drop to 1 (the thread's).

python -I -B tests/test_process_threads.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the Linux count: Windows' own count is unchanged and is measured on Windows"}

ROOT = Path(__file__).resolve().parents[1]
START = "static int process_threads(void) {"
MARK = "/* ACTUAL_PROCESS_THREADS */"


def block(source):
    if source.count(START) != 1:
        raise SystemExit("FAIL: host/hos_thread.c has no process_threads() (or more than one)")
    start = source.index(START)
    end = source.index("\n}\n", start) + len("\n}\n")
    text = source[start:end]
    # (the Linux branch is the one this checks: the shim's process-mask count, and the online count as fallback)
    if "GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys) && proc" not in text or "_SC_NPROCESSORS_ONLN" not in text:
        raise SystemExit("FAIL: process_threads() has no Linux branch (GetProcessAffinityMask of the process, else sysconf _SC_NPROCESSORS_ONLN)")
    return text


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source", type=Path, default=ROOT / "host/hos_thread.c")
    a = p.parse_args()
    if os.name == "nt":
        print("skipped: the Linux count")
        return 0
    template = (ROOT / "tests/process_threads_test.c").read_text(encoding="utf-8")
    fixture = template.replace(MARK, block(a.source.read_text(encoding="utf-8")))
    failed = []
    with tempfile.TemporaryDirectory(prefix="longshot-process-threads-") as temp:
        c_file, exe = Path(temp) / "fixture.c", Path(temp) / "fixture"
        c_file.write_text(fixture, encoding="utf-8")
        built = subprocess.run([a.cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE", str(c_file), "-o", str(exe)],
                               capture_output=True, text=True, timeout=120)
        if built.returncode:
            print(built.stdout + built.stderr)
            return 1
        cpus = sorted(os.sched_getaffinity(0))   # (this process's own mask, read here, not by the fixture)
        # the whole mask, then 1, 2 and one fewer than the mask (where they fit): each its own process
        cases = sorted({len(cpus), 1, 2, len(cpus) - 1} & set(range(1, len(cpus) + 1)), reverse=True)
        for k in cases:
            mask = set(cpus[:k])
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30,
                                 preexec_fn=lambda m=mask: os.sched_setaffinity(0, m))
            got = run.stdout.strip()
            if run.returncode == 0 and got == str(k):
                print("PASS: %d of %d processors in the affinity mask -> process_threads() = %d" % (k, len(cpus), k))
            else:
                print("FAIL: mask of %d processors: exit %s, printed %r, want %d" % (k, run.returncode, got, k))
                print(run.stderr)
                failed.append(k)
        # the calling thread's mask is not the process's: narrowed to one processor inside the fixture, the count must
        # still be the process's k (captured at start), not 1. Use the largest k the cases above use.
        biggest = max(cases) if cases else 0
        if biggest >= 2:
            mask = set(cpus[:biggest])
            run = subprocess.run([str(exe), "narrow"], capture_output=True, text=True, timeout=30,
                                 preexec_fn=lambda m=mask: os.sched_setaffinity(0, m))
            got = run.stdout.strip()
            if run.returncode == 0 and got == str(biggest):
                print("PASS: calling thread narrowed to 1 of %d processors: process_threads() = %d (the process's count)" % (biggest, biggest))
            else:
                print("FAIL: calling thread narrowed, mask of %d processors: exit %s, printed %r, want %d" % (biggest, run.returncode, got, biggest))
                print(run.stderr)
                failed.append(biggest)
        else:
            print("SKIP: calling-thread-narrow case (machine allows fewer than 2 processors)")
    if failed:
        print("FAIL: " + ", ".join(str(k) for k in failed))
        return 1
    print("all %d cases passed" % (len(cases) + (1 if biggest >= 2 else 0)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
