"""Crash and unclean-end records are published in a folder with no hard links (exFAT and FAT: a Steam Deck's SD card).

host/hos_crash_record.c stages a record as bug-reports/running/<pid>.record and publishes it into bug-reports/pending with
link() and unlink(), so that it never replaces another record. Linux's exFAT and vfat have no hard links: link() fails with
EPERM, the record was never published, and the staged files piled up in running/ (a pid used again then had no record).

This check compiles the whole of hos_crash_record.c with link() failing as exFAT's does, and runs it in separate processes,
as the game would, both with the kernel's no-replace rename (renameat2) and without it (an old kernel or a file system that
refuses the flag):

- crash: a crash's record lands in pending exactly once, whole, and nothing is left in running;
- unclean: a run that ended without its clean end is published by the next start as an unclean record, running emptied;
- collision: a record whose name another record has lands under the next name, and the other is not touched.

Linux only (link, renameat2); Windows publishes with MoveFileExW, which never replaces a file.

python -I -B tests/test_crash_record_no_link.py [--cxx g++]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
RUN_ALL_SKIP = {"windows": "Linux's link() on exFAT and FAT; Windows publishes with MoveFileExW"}

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r"""
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

/* (exFAT and vfat: no hard links, link() refused with EPERM) */
static int links_tried;
static int fixture_link(const char *from, const char *to) { (void)from, (void)to; links_tried++; errno = EPERM; return -1; }
/* (NO_RENAMEAT2: a kernel or a file system without the no-replace rename) */
static long fixture_syscall(long number, ...) {
    va_list ap;
    va_start(ap, number);
    long a[6];
    for (int i = 0; i < 6; i++) a[i] = va_arg(ap, long);
    va_end(ap);
#ifdef SYS_renameat2
    if (number == SYS_renameat2 && getenv("NO_RENAMEAT2")) { errno = atoi(getenv("NO_RENAMEAT2")); return -1; }
#endif
    return syscall(number, a[0], a[1], a[2], a[3], a[4], a[5]);
}
#define link fixture_link
#define syscall fixture_syscall
#include "hos_crash_record.c"
#include "hos_report_run.c"
#undef link
#undef syscall

void hos_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); fputc('\n', stderr); }

static void authored(HosCrashContext *c) {
    memset(c, 0, sizeof *c);
    c->reason = "fatal signal";
    c->thread = "GameThread";
    c->pc = (uintptr_t)authored;
    c->sp = (uintptr_t)c;
}

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    const char *mode = argv[1];
    hos_crash_record_start(argv[2], "fixture-v1", NULL);
    if (!ready) { fprintf(stderr, "FAIL: the record could not start\n"); return 1; }
    if (!strcmp(mode, "die")) _exit(3);   /* (no clean end: the marker stays, unlocked once the process is gone) */
    if (!strcmp(mode, "clean")) { hos_crash_clean_end(); return 0; }
    HosCrashContext c;
    authored(&c);
    if (!strcmp(mode, "crash")) {
        if (!hos_crash_record_write(&c)) { fprintf(stderr, "FAIL: the crash record was not published\n"); return 1; }
        return links_tried ? 0 : 4;
    }
    if (!strcmp(mode, "collision")) {
        format_record(&record, &session, &c, 0, NULL);
        if (!write_file(staging, record.bytes, record.n) || !durable(staging)) return 5;
        close_file(staging); staging = NO_FILE;
        if (!publish(staging_path, "crash", 0, session.pid)) { fprintf(stderr, "FAIL: not published past another record\n"); return 1; }
        hos_crash_clean_end();
        return 0;
    }
    return 2;
}
"""


def check(cond, why):
    if not cond:
        raise SystemExit("FAIL: " + why)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    if not sys.platform.startswith("linux"):
        print("SKIP: Linux only")
        return
    with tempfile.TemporaryDirectory(prefix="crash-record-no-link-") as tmp:
        temp = Path(tmp)
        src, exe = temp / "no_link_test.c", temp / "no-link-test"
        src.write_text(HARNESS, encoding="utf-8")
        subprocess.run([args.cxx, "-x", "c", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-I", str(ROOT / "host"), "-I", str(ROOT / "host" / "posix"), str(src), "-o", str(exe)], check=True)

        for index, (label, env) in enumerate((("renameat2", {}), ("no renameat2 (ENOSYS)", {"NO_RENAMEAT2": "38"}),
                           ("no renameat2 (EINVAL)", {"NO_RENAMEAT2": "22"}))):
            def run(mode, folder, expect=0):
                result = subprocess.run([str(exe), mode, str(folder)], env=os.environ | env, capture_output=True, text=True,
                                        timeout=30)
                check(result.returncode == expect, "%s, %s: exit %d (%s)" % (label, mode, result.returncode,
                                                                            result.stderr.strip()))

            def pending(folder, kind):
                return sorted((folder / "bug-reports" / "pending").glob(kind + "-*.txt"))

            def running(folder):
                return sorted(p.name for p in (folder / "bug-reports" / "running").iterdir())

            folder = temp / ("crash-%d" % index)
            folder.mkdir()
            run("crash", folder)
            records = pending(folder, "crash")
            check(len(records) == 1, "%s: a crash on a folder with no hard links published %d records, not 1 (running/: %s)"
                  % (label, len(records), running(folder)))
            check(records[0].read_text(encoding="utf-8").startswith("Longshot crash record 1\n"), label + ": the record is not whole")
            check(running(folder) == [], "%s: running/ keeps %s after the crash's record was published" % (label, running(folder)))

            folder = temp / ("unclean-%d" % index)
            folder.mkdir()
            run("die", folder, 3)
            run("clean", folder)
            check(len(pending(folder, "unclean")) == 1 and not pending(folder, "crash"),
                  "%s: an unclean end was not published by the next start (pending: %s, running/: %s)"
                  % (label, [p.name for p in (folder / "bug-reports" / "pending").iterdir()], running(folder)))
            check(running(folder) == [], "%s: running/ keeps %s after the next start" % (label, running(folder)))

            folder = temp / ("collision-%d" % index)
            (folder / "bug-reports" / "pending").mkdir(parents=True)
            other = folder / "bug-reports" / "pending" / "crash-19700101T000000Z.txt"
            other.write_text("another record\n", encoding="utf-8")
            run("collision", folder)
            check(other.read_text(encoding="utf-8") == "another record\n", label + ": another record was overwritten")
            added = [p for p in pending(folder, "crash") if p != other]
            check(len(added) == 1 and added[0].name.startswith("crash-19700101T000000Z-"),
                  "%s: the record did not land under the next name: %s" % (label, [p.name for p in added]))
            check(running(folder) == [], "%s: running/ keeps %s" % (label, running(folder)))
            print("PASS: %s: crash, unclean end and a taken name, all published once with no hard links" % label)


if __name__ == "__main__":
    main()
