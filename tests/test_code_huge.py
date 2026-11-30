"""Game-free check of the code's move to anonymous huge pages (host/code_huge.c, HOS_CODE_HUGE), Linux.

Compiles host/code_huge.c and its marker's file (code_huge_end.c) as they are, linked in the order the game's link uses
(the code that runs from the start of the text, then the marker's object: build-compile's game_link_order) with 4 MB of
code before the marker, into a small program that moves it and then runs it: the code runs the
same from the copy, the range is an anonymous mapping afterwards, the crash record's lookup (hos_code_huge_at) names it
by its offset in the executable, a thread running that code all through the move runs it right (the game's threads run
while the move is made), and HOS_CODE_HUGE=0 moves nothing. hos_code_huge_span's bounds are checked on their own. No
dump, lifted code or game run is needed.

    python -I -B tests/test_code_huge.py [--cc clang]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{clang}"]
RUN_ALL_SKIP = {"windows": "Linux's mremap and transparent huge pages: Windows builds the stub"}

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)

# (4 MB of one-byte no-ops in a function of its own, between the markers: two whole 2 MB pages at least, wherever it
# lands)
MIDDLE = r'''
__attribute__((used, noinline)) int hot_middle(int x) {
    __asm__ volatile(".fill 4194304, 1, 0x90");
    return x + 1;
}
'''

MAIN = r'''
#include "code_huge.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
void longshot_code_ran_end(void);
int hot_middle(int x);
extern const char __ehdr_start[];
static char said[1024];
void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(said, sizeof said, fmt, ap);
    va_end(ap);
    printf("log: %s\n", said);
}
static int anonymous_rx(uintptr_t p) {
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    int r = -1;
    while (f && fgets(line, sizeof line, f)) {
        unsigned long long a, b, off, inode;
        char perms[8], dev[16];
        if (sscanf(line, "%llx-%llx %7s %llx %15s %llu", &a, &b, perms, &off, dev, &inode) == 6 && p >= a && p < b)
            r = inode == 0 && !strcmp(perms, "r-xp");
    }
    if (f) fclose(f);
    return r;
}
/* (a thread that runs the code being moved, all through the move, as the game's threads do) */
static volatile int stop, bad;
static volatile long calls;
static void *runner(void *arg) {
    (void)arg;
    while (!stop) {
        if (hot_middle((int)calls) != (int)calls + 1) bad = 1;
        calls++;
    }
    return NULL;
}
int main(void) {
    uint64_t lo, hi;
    const uint64_t M = 1ull << 20;
    /* the span: the whole 2 MB pages inside the code that ran, a sensible part of the text only */
    if (!hos_code_huge_span(100 * M + 5, 107 * M, 50 * M, 800 * M, &lo, &hi) || lo != 102 * M || hi != 106 * M)
        return 10;
    if (hos_code_huge_span(100 * M, 101 * M, 50 * M, 800 * M, &lo, &hi)) return 11;    /* (no whole 2 MB page) */
    if (hos_code_huge_span(100 * M, 90 * M, 50 * M, 800 * M, &lo, &hi)) return 12;     /* (markers the wrong way) */
    if (hos_code_huge_span(40 * M, 90 * M, 50 * M, 800 * M, &lo, &hi)) return 13;      /* (outside the text) */
    if (hos_code_huge_span(60 * M, 1200 * M, 50 * M, 2000 * M, &lo, &hi)) return 14;   /* (over 1 GB) */
    if (!hos_code_huge_span(64 * M, 68 * M, 50 * M, 800 * M, &lo, &hi) || lo != 64 * M || hi != 68 * M) return 15;
    const uintptr_t m = (uintptr_t)&hot_middle, b = m;
    const uintptr_t e = (uintptr_t)&longshot_code_ran_end;
    if (!(m < e && e - m >= 4u * M)) { printf("order %lx %lx %lx\n", (long)b, (long)m, (long)e); return 20; }
    /* (inside the first whole 2 MB page) */
    const uintptr_t probe = ((b + 2 * M - 1) & ~(uintptr_t)(2 * M - 1)) + 4096;
    if (anonymous_rx(probe) != 0) return 21;
    pthread_t th;
    if (pthread_create(&th, NULL, runner, NULL)) return 26;
    while (calls < 3) {}   /* (running in the range before the move starts) */
    const long before = calls;
    hos_code_huge_move();
    const long during = calls - before;
    while (calls < before + during + 3) {}   /* (and after it) */
    stop = 1;
    pthread_join(th, NULL);
    if (bad) return 27;
    printf("calls beside the move: %ld\n", during);
    const int moved = strstr(said, "moved to anonymous memory") != NULL;
    if (hot_middle(41) != 42) return 22;   /* (the same code, run from the copy) */
    uint64_t off = 0;
    const int at = hos_code_huge_at(probe, &off);
    if (at != moved || (at && off != probe - (uintptr_t)__ehdr_start)) return 23;
    if (anonymous_rx(probe) != moved) return 24;
    if (hos_code_huge_at((uintptr_t)&main, &off)) return 25;   /* (code outside the span is not the moved code's) */
    printf("moved=%d\n", moved);
    return 0;
}
'''


def thp_never():
    try:
        return "[never]" in Path("/sys/kernel/mm/transparent_hugepage/enabled").read_text()
    except OSError:
        return True


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cc", default=os.environ.get("CC") or shutil.which("clang") or "cc")
    a = ap.parse_args()
    if not sys.platform.startswith("linux"):
        print("SKIP: Linux only")
        return 0
    with tempfile.TemporaryDirectory(prefix="longshot-code-huge-") as tmp:
        middle, main_c, exe = Path(tmp) / "middle.c", Path(tmp) / "main.c", Path(tmp) / "code_huge_check"
        middle.write_text(MIDDLE, encoding="utf-8")
        main_c.write_text(MAIN, encoding="utf-8")
        host = ROOT / "host"
        # (the objects in the game link's order: the code that runs, the marker's, the rest)
        sources = [middle, host / "code_huge_end.c", host / "code_huge.c", main_c]
        flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-fPIE", "-pie", "-pthread", "-I", str(host)]
        subprocess.run([a.cc] + flags
                       + [str(f) for f in sources] + ["-o", str(exe)], check=True, timeout=120)
        env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_")}
        runs = {}
        for value in ("1", "0"):
            r = subprocess.run([str(exe)], env=dict(env, HOS_CODE_HUGE=value), capture_output=True, text=True,
                               timeout=60)
            print(r.stdout, end="")
            if r.returncode:
                print(f"FAIL: HOS_CODE_HUGE={value}: exit {r.returncode}\n{r.stderr}")
                return 1
            runs[value] = r.stdout
    want_moved = not thp_never()
    if ("moved=1" in runs["1"]) != want_moved:
        print(f"FAIL: HOS_CODE_HUGE=1 moved={'moved=1' in runs['1']}, transparent huge pages "
              f"{'off' if not want_moved else 'on'}")
        return 1
    if "moved=0" not in runs["0"] or "HOS_CODE_HUGE=0" not in runs["0"]:
        print("FAIL: HOS_CODE_HUGE=0 moved the code, or said nothing")
        return 1
    print("PASS: the span is the whole 2 MB pages inside the code that ran, a sensible part of the text only")
    print("PASS: HOS_CODE_HUGE=1 moves the code before the marker to anonymous memory"
          + ("" if want_moved else " (transparent huge pages are off here: it stays, and says why)")
          + ", which runs the same, and the crash record's lookup names it by its offset in the executable")
    print("PASS: HOS_CODE_HUGE=0 moves nothing")
    return 0


if __name__ == "__main__":
    sys.exit(main())
