"""host/posix's FindFirstFileA and FindNextFileA give a file's times, as Windows' do (no game required).

Hot reload's walks hash each file's path, size and time of writing (host/mod_watch.c's, through lstat on Linux; host/mods.c's
shape of the mods folder, through these): on Linux a rebuild that writes a file of the same size was missed while the posix
layer left the times zero. The fixture writes a file, reads
its find data, sets its time of writing ten seconds on at the same size, and reads it again: the time must have moved
by ten seconds (in FILETIME's 100 ns ticks from 1601) and the size stayed. And by text: host/mod_watch.c mixes the time in.

    python -I -B tests/test_posix_find_times.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "gcc"]

FIXTURE = r"""
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <time.h>

static int find(const char *dir, const char *name, WIN32_FIND_DATAA *out) {
    char pattern[1100];
    snprintf(pattern, sizeof pattern, "%s/*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int found = 0;
    do {
        if (!strcmp(fd.cFileName, name)) *out = fd, found = 1;
    } while (!found && FindNextFileA(h, &fd));
    FindClose(h);
    return found;
}
static uint64_t ticks(FILETIME t) { return (uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime; }

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    char path[1100];
    snprintf(path, sizeof path, "%s/a.js", argv[1]);
    FILE *f = fopen(path, "wb");
    if (!f) return 3;
    fputs("let a = 1;\n", f);
    fclose(f);
    struct timespec ts[2] = {{1700000000, 0}, {1700000000, 0}};
    if (utimensat(AT_FDCWD, path, ts, 0)) return 4;
    WIN32_FIND_DATAA a, b;
    if (!find(argv[1], "a.js", &a)) return 5;
    f = fopen(path, "wb");
    fputs("let a = 2;\n", f);   /* (the same size) */
    fclose(f);
    ts[0].tv_sec = ts[1].tv_sec = 1700000010;
    if (utimensat(AT_FDCWD, path, ts, 0)) return 6;
    if (!find(argv[1], "a.js", &b)) return 7;
    const uint64_t want = (1700000000ULL + 11644473600ULL) * 10000000ULL;
    printf("%llu %llu %u %u\n", (unsigned long long)(ticks(a.ftLastWriteTime) == want),
           (unsigned long long)(ticks(b.ftLastWriteTime) - ticks(a.ftLastWriteTime)), a.nFileSizeLow, b.nFileSizeLow);
    return 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    failures = []
    walk = (ROOT / "host/mod_watch.c").read_text(encoding="utf-8")
    if "fd.ftLastWriteTime.dwHighDateTime << 32 | fd.ftLastWriteTime.dwLowDateTime" not in walk or "st.st_mtim.tv_nsec" not in walk:
        failures.append("host/mod_watch.c: the walk does not hash the time of writing (Windows' and the system's own)")
    if os.name == "nt":
        print("Windows: its own FindFirstFile gives the times; the posix layer's check is not run")
    else:
        with tempfile.TemporaryDirectory(prefix="posix-find-") as tmp:
            tmp = Path(tmp)
            (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
            exe = tmp / "fixture"
            subprocess.run([a.cc, "-std=gnu11", "-D_GNU_SOURCE", "-I", str(ROOT / "host/posix"), str(tmp / "fixture.c"),
                            str(ROOT / "host/posix/win32_posix.c"), "-o", str(exe), "-lpthread", "-ldl", "-lm"], check=True)
            files = tmp / "files"
            files.mkdir()
            r = subprocess.run([str(exe), str(files)], capture_output=True, text=True, timeout=60)
            if r.returncode:
                failures.append("the fixture exited %d: %s" % (r.returncode, r.stderr))
            elif r.stdout.split() != ["1", "100000000", "11", "11"]:
                failures.append("find data: want the time as FILETIME and ten seconds between the two (100000000 ticks) "
                                "at the same size, got %r" % r.stdout)
    for f in failures:
        print("FAIL:", f)
    if failures:
        sys.exit(1)
    print("PASS: the posix layer's find data has the times dev mode's watcher reads")


if __name__ == "__main__":
    main()
