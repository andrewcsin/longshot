"""The developer console's request queue (host/console.c) under threads: ThreadSanitizer, AddressSanitizer with UBSan, and the
queue without its lock.

tests/console_host_test.c is built as the host builds the registry (host/console.c and host/oot_console.c, the host calls replaced
by stand-ins) and run three ways:
- with -fsanitize=thread: every case, and the threads case (a producer putting `pos k k k` as fast as it can while another thread
  takes and answers, 200,000 requests) report no race;
- with -fsanitize=address,undefined: every case, no report;
- a copy of host/console.c with every lock of the queue taken out, built with -fsanitize=thread: the threads case must report a data
  race. That is the check that the sanitizer would catch what the lock is for; a queue whose slots are written by one thread while
  another reads them need not tear a number on x86, so the race itself, not a torn tuple, is what it looks for.

A sanitizer that this compiler cannot build is a skip, not a pass; --strict makes it a failure.

python -I -B tests/test_console_queue.py [--cc gcc] [--strict]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "ThreadSanitizer and AddressSanitizer are Linux compiler runtimes: checked on Linux"}


def run(cmd, **kw):
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    return subprocess.run(cmd, creationflags=flags, **kw)


def build(cc, tmp, name, sanitize, console_c, extra=()):
    oot = tmp / (name + "_oot.o")
    run([cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-I" + str(ROOT), "-c", str(ROOT / "host/oot_console.c"),
         "-Dhos_console_room=oot_room_stub", "-o", str(oot)], check=True)
    exe = tmp / name
    r = run([cc, "-std=gnu11", "-O1", "-g", "-fno-omit-frame-pointer", "-fsanitize=" + sanitize, "-Wall", "-Wextra", "-Werror", "-pthread"] + list(extra) + [
             "-I" + str(ROOT), str(ROOT / "tests/console_host_test.c"), str(console_c), str(oot), "-o", str(exe)], capture_output=True, text=True)
    return exe if r.returncode == 0 else None, r.stderr


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--strict", action="store_true")
    a = p.parse_args()
    if os.name == "nt":
        print("SKIP: the sanitizers are Linux compiler runtimes")
        return
    source = (ROOT / "host/console.c").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="console-queue-") as tmp:
        tmp = Path(tmp)
        env = dict(os.environ, TSAN_OPTIONS="halt_on_error=1 exitcode=66", ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
        skipped = []
        # ThreadSanitizer: every case, then the threads case on its own
        exe, err = build(a.cc, tmp, "tsan", "thread", ROOT / "host/console.c")
        if exe is None:
            skipped.append("thread (%s)" % err.strip().splitlines()[-1][:120] if err.strip() else "thread")
        else:
            for case in ("all", "threads"):
                r = run([str(exe), case], capture_output=True, text=True, timeout=1200, env=env)
                sys.stdout.write(r.stdout)
                if r.returncode:
                    sys.stderr.write(r.stderr[-3000:])
                    raise SystemExit("FAIL: ThreadSanitizer, case %s: exit %d" % (case, r.returncode))
            print("PASS: ThreadSanitizer: no race in the registry's cases or its producer and consumer")
            # the queue without its locks: the same sanitizer must see the race
            mutant = source.replace("q_enter();", "").replace("q_leave();", "")
            if mutant.count("while (__atomic_exchange_n(&q_lock") != 1 or mutant == source:
                raise SystemExit("FAIL: the mutant (the queue without its lock) was not made")
            # (the copy lives in a temporary folder: its includes, relative to host/, are made absolute)
            mutant = re.sub(r'#include "(\.\./[^"]+|console\.h)"', lambda m: '#include "%s"' % (ROOT / "host" / m.group(1)).resolve(), mutant)
            (tmp / "console_nolock.c").write_text(mutant, encoding="utf-8")
            exe2, err2 = build(a.cc, tmp, "tsan_nolock", "thread", tmp / "console_nolock.c", ["-Wno-unused-function"])
            if exe2 is None:
                raise SystemExit("FAIL: the lock-free mutant does not build: " + err2[-500:])
            r = run([str(exe2), "threads"], capture_output=True, text=True, timeout=1200, env=env)
            if r.returncode == 0 or "ThreadSanitizer: data race" not in r.stderr:
                raise SystemExit("FAIL: the queue without its lock was not reported as a data race (exit %d)" % r.returncode)
            print("PASS: the queue without its lock is reported by ThreadSanitizer as a data race (the check can see what the lock is for)")
        exe, err = build(a.cc, tmp, "asan", "address,undefined", ROOT / "host/console.c")
        if exe is None:
            skipped.append("address,undefined")
        else:
            r = run([str(exe), "all"], capture_output=True, text=True, timeout=1200, env=env)
            sys.stdout.write(r.stdout)
            if r.returncode:
                sys.stderr.write(r.stderr[-3000:])
                raise SystemExit("FAIL: AddressSanitizer/UBSan: exit %d" % r.returncode)
            print("PASS: AddressSanitizer and UBSan: no report in the registry's cases")
        if skipped:
            msg = "sanitizers this compiler cannot build: " + ", ".join(skipped)
            if a.strict:
                raise SystemExit("FAIL: " + msg)
            print("SKIP: " + msg)


if __name__ == "__main__":
    main()
