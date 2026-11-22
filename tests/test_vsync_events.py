"""The default display's vsync event table and ticker (host/nn_vi.c GetDisplayVsyncEvent) start once, and a full table is a
Result, not a silent 0.

host/nn_vi.c's GetDisplayVsyncEvent registers the caller's auto-cleared event in vsync_events, and a host thread (vsync_main)
signals every registered event once a period (60 Hz, the Frame rate cap). The ticker's start was outside the lock that guards
the table: two guest threads in GetDisplayVsyncEvent both saw no ticker and each started one, so every registered event was
signaled twice a period and a waiter paced on it ran at double rate. The table holds 8, and a 9th registration was dropped
with a Result of 0: the caller's event was never signaled, and its waiter blocked forever.

The check cuts vsync_events, nvsync and vsync_thread, and the HLE, out of host/nn_vi.c (tests/srccut.py) and compiles them
into tests/vsync_events_test.c, whose CreateThread counts the ticker starts and holds its caller inside itself: exactly where
the first caller is when the second looks at vsync_thread. Two callers at once must start one ticker and register both
events; the table filled must answer the 9th with os::ResultOutOfResource (0x2C01), the repo's code for a full table
(hos_thread.c's TLS slots), and leave the eight whole; a CreateThread that returns NULL must take the registration back,
answer 0x2C01, and leave no event registered with no ticker. The source is also read for the ticker's start between the
lock's acquire and its release: the race is the behaviour, this says where the start sits even on a PC where the two callers
never overlap. A ticker signaling twice a period is not timed here: that is the consequence of two starts, which is counted.

Needs a C compiler and pthreads (the fixture's two callers): checked on Linux.

python -I -B tests/test_vsync_events.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "tests/vsync_events_test.c waits on pthread rwlocks and condition variables: checked on Linux"}

ROOT = Path(__file__).resolve().parents[1]
SOURCE = "host/nn_vi.c"
TABLE = "static uint64_t vsync_events[8];"
EVENT = "HLE(_ZN2nn2vi20GetDisplayVsyncEvent"
START = "CreateThread(NULL, 0, vsync_main, NULL, 0, NULL)"


def cut_source():
    """the table's declarations and the HLE, with the guest's call and result around them"""
    text = (ROOT / SOURCE).read_text(encoding="utf-8")
    decls = between(text, TABLE, "static int fps_max(void);", where=SOURCE)
    fn = block(text, EVENT, where=SOURCE)
    sym = fn[fn.index("HLE(") + 4:fn.index(") {")]
    call = ("/* (the HLE as the guest calls it: x[0] in, the SystemEvent key; x[0] out, its Result) */\n"
            "static uint64_t get_vsync_event(uint64_t key) {\n"
            "    Ctx c;\n"
            "    memset(&c, 0, sizeof c);\n"
            "    c.x[0] = key;\n"
            "    hle_%s(&c);\n"
            "    return c.x[0];\n"
            "}\n" % sym)
    return decls + "\n" + fn + "\n" + call


def check_start_under_lock(fn):
    """the source-level half: CreateThread stands inside the section that holds the table's lock"""
    acquire = fn.find("AcquireSRWLockExclusive(&vsync_lock)")
    start = fn.find(START)
    release = fn.find("ReleaseSRWLockExclusive(&vsync_lock)", start if start >= 0 else 0)
    if not 0 <= acquire < start or release < 0:
        raise SystemExit("FAIL: %s starts the vsync ticker outside vsync_lock: two callers at once start two tickers, and "
                         "every vsync event is signaled twice a period" % SOURCE)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    fn = block((ROOT / SOURCE).read_text(encoding="utf-8"), EVENT, where=SOURCE)
    check_start_under_lock(fn)
    with tempfile.TemporaryDirectory(prefix="longshot-vsync-events-") as tmp:
        tmp = Path(tmp)
        (tmp / "cut.c").write_text(cut_source(), encoding="utf-8")
        exe = tmp / "vsync_events_test"
        build = subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE",
                                "-I", str(tmp), str(ROOT / "tests" / "vsync_events_test.c"), "-o", str(exe), "-lpthread"],
                               text=True, capture_output=True)
        if build.returncode:
            print(build.stdout, end="", file=sys.stderr)
            print(build.stderr, end="", file=sys.stderr)
            return 1
        try:
            run = subprocess.run([str(exe)], text=True, capture_output=True, timeout=60)
        except subprocess.TimeoutExpired:
            print("FAIL: the fixture did not finish in 60 s (a caller held the table's lock and never let go)", file=sys.stderr)
            return 1
        print(run.stdout, end="")
        print(run.stderr, end="", file=sys.stderr)
        return run.returncode


if __name__ == "__main__":
    sys.exit(main())
