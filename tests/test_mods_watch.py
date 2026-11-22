"""Game-free: hot reload's watch of the mods folder (host/mod_watch.c: inotify on Linux, ReadDirectoryChangesW on Windows;
Modding API spec 7.6), driven on a temp folder by a fixture kept running (commands on its stdin). Checks:

- a file of a mod made, written, deleted, a folder made and removed: each told, by its path under the mods folder;
- a mod staged by the launcher in mods/.adding-<n>/ (written there, folders and all) tells nothing until it is moved into
  place, which is one notice (its name), and a file written in it after the move is told (its folders are watched now);
- a folder moved away is no longer watched there (a write in it at its new place outside tells nothing);
- mods.json's folder: the list's own changes told, another file's there not;
- node_modules and '.' names under a mod tell nothing;
- more folders than max_dirs: the root is walked instead (root_notify 0) and that is told as lost notices (an overflow: the
  caller looks at everything once);
- force_poll: nothing is watched (root_notify and list_notify 0);
- no mods folder yet (a game started with none): its parent is watched for it, alone; made (folders and a file at once),
  it is watched whole and what is written in it told; deleted, waited for again;
- the game folder's layout, mods.json beside a mods folder not made yet (one folder, both the parent waited in and the
  list's; on Linux one inotify watch for both): mods.json's changes told before the mods folder is made, after, and after it
  is deleted again;
- nothing changing: a wait returns with no notice, and the thread woke once (its timeout), not more;
- host/mod_watch.c and host/modapi/watch.c compile for Windows (llvm-mingw, when it is on this PC: syntax only).

--measure prints the numbers docs/dev/reference/mods.md#hot-reload gives: the idle thread's CPU and wake-ups over 10 s with
1000 folders watched and in a game started with no mod (an empty mods folder, or none yet), the memory its tables hold for 100, 1000 and 5000 folders and the time to watch them, and the
RomFS readers' count (host/romfs_layers.c, always on with hot reload) as ns added to an open, on one thread and on four.

python -I -B tests/test_mods_watch.py [--cc gcc] [--measure]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
WINDOWS = os.name == "nt"


def check(cond, what):
    if not cond:
        raise SystemExit("test_mods_watch: FAIL: " + what)


FIXTURE = r'''#include "mod_watch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/resource.h>
#endif
static ModWatch *w;
static void told(void *user, int what, const char *rel) {
    (void)user;
    printf("n %s %s\n", what == MOD_WATCH_ROOT ? "root" : what == MOD_WATCH_LIST ? "list" : "overflow", rel);
}
static long long cpu_us(void) {
#ifdef _WIN32
    return 0;
#else
    struct rusage r;
    getrusage(RUSAGE_SELF, &r);
    return (long long)(r.ru_utime.tv_sec + r.ru_stime.tv_sec) * 1000000 + r.ru_utime.tv_usec + r.ru_stime.tv_usec;
#endif
}
int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    char line[4096];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        char a[1024] = "", b[1024] = "";
        int n = 0, poll = 0;
        if (sscanf(line, "open %1023s %1023s %d %d", a, b, &n, &poll) == 4) {
            mod_watch_close(w);
            w = mod_watch_open(a, strcmp(b, "-") ? b : NULL, n, poll);
            printf("open %d\n", w != NULL);
        } else if (sscanf(line, "wait %d", &n) == 1) {
            /* (every notice until the time runs out: a wait for one batch, then the next, as the thread's loop) */
            long long total = 0;
            for (int left = n, k; left > 0;) {
                const long long t0 = cpu_us();
                (void)t0;
                k = mod_watch_wait(w, left > 200 ? 200 : left, told, NULL);
                total += k;
                left -= left > 200 ? 200 : left;
            }
            printf("waited %lld\n", total);
        } else if (sscanf(line, "idle %d", &n) == 1) {   /* one wait of n ms with nothing changing: its cost */
            ModWatchStats s0, s1;
            mod_watch_stats(w, &s0);
            const long long c0 = cpu_us();
            const int k = mod_watch_wait(w, n, told, NULL);
            const long long c1 = cpu_us();
            mod_watch_stats(w, &s1);
            printf("idle notices %d wakeups %lld cpu_us %lld\n", k, (long long)(s1.wakeups - s0.wakeups), c1 - c0);
        } else if (!strcmp(line, "stats")) {
            ModWatchStats s;
            mod_watch_stats(w, &s);
            printf("stats %d %d %d %d %zu\n", s.root_notify, s.list_notify, s.dirs, s.overflows, s.bytes);
        }
        printf(".\n");
    }
    mod_watch_close(w);
    return 0;
}
'''

READERS = r'''#include "romfs_layers.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
void hos_log(const char *f, ...) { (void)f; }
int64_t hos_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec; }
int hos_regions(uint64_t (*out)[2], int cap) { (void)out; (void)cap; return 0; }
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
#define PATHS 20000
#define OPENS 2000000
static char rel[PATHS][64];
static void *opens(void *arg) {
    char out[512];
    long hits = 0;
    for (int i = 0; i < OPENS; i++) hits += hos_romfs_resolve(rel[i % PATHS], out, sizeof out);
    *(long *)arg = hits;
    return NULL;
}
static double run(int threads) {
    pthread_t t[4];
    long hits[4];
    const int64_t t0 = hos_now_ns();
    for (int i = 0; i < threads; i++) pthread_create(&t[i], NULL, opens, &hits[i]);
    for (int i = 0; i < threads; i++) pthread_join(t[i], NULL);
    return (double)(hos_now_ns() - t0) / OPENS;   /* (ns an open, each thread's: they run side by side) */
}
int main(void) {
    for (int i = 0; i < PATHS; i++) {
        snprintf(rel[i], sizeof rel[i], "Model/Made_Up_%05d.bfres.zs", i);
        char key[64], host[128];
        romfs_key(rel[i], key, sizeof key);
        snprintf(host, sizeof host, "/mods/a/romfs/%s", rel[i]);
        if (i % 2) romfs_add(key, host, rel[i], 100, 1, 0, 1);   /* (half a mod's, half the game's own) */
    }
    double best[2][2] = {{1e9, 1e9}, {1e9, 1e9}};
    for (int counted = 0; counted < 2; counted++) {
        if (counted) romfs_counted();
        for (int round = 0; round < 5; round++)
            for (int k = 0; k < 2; k++) {
                const double ns = run(k ? 4 : 1);
                if (ns < best[counted][k]) best[counted][k] = ns;
            }
    }
    printf("readers one-thread %.1f %.1f four-threads %.1f %.1f\n", best[0][0], best[1][0], best[0][1], best[1][1]);
    return 0;
}
'''


class Fix:
    def __init__(self, exe):
        self.p = subprocess.Popen([str(exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def cmd(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        got = []
        while True:
            ln = self.p.stdout.readline()
            check(ln != "", "the fixture stopped at %r" % line)
            ln = ln.rstrip("\n")
            if ln == ".":
                return got
            got.append(ln)

    def notices(self, ms=400):
        return [ln[2:] for ln in self.cmd("wait %d" % ms) if ln.startswith("n ")]

    def stats(self):
        return [int(x) for x in self.cmd("stats")[0].split()[1:]]

    def close(self):
        self.p.stdin.close()
        self.p.wait(timeout=30)


def build(cc, tmp, name, text, extra=()):
    src = tmp / (name + ".c")
    src.write_text(text, encoding="utf-8")
    exe = tmp / (name + (".exe" if WINDOWS else ""))
    subprocess.run([cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(src),
                    str(ROOT / "host/mod_watch.c"), *extra, "-o", str(exe)] + ([] if WINDOWS else ["-pthread"]), check=True)
    return exe


def put(path, data=b"x"):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def watch_checks(exe, tmp):
    mods, user = tmp / "mods", tmp / "user"
    put(mods / "owner" / "a" / "mod.json", b"{}")
    put(mods / "owner" / "a" / "romfs" / "UI" / "x.bin")
    put(user / "mods.json", b"{}")
    f = Fix(exe)
    check(f.cmd("open %s %s 8192 0" % (mods, user / "mods.json")) == ["open 1"], "the watch did not open")
    st = f.stats()
    check(st[0] == 1 and st[1] == 1 and st[2] == 5, "the watch's stats at the open: %s (mods, owner, a, romfs, UI)" % st)
    put(mods / "owner" / "a" / "main.js", b"one")
    put(mods / "owner" / "a" / "romfs" / "UI" / "x.bin", b"two")
    (mods / "owner" / "a" / "romfs" / "UI" / "x.bin").unlink()
    got = f.notices()
    check("root owner/a/main.js" in got and "root owner/a/romfs/UI/x.bin" in got and not any("list" in n for n in got),
          "a mod's files written and deleted: %s" % got)
    (mods / "owner" / "a" / "src").mkdir()
    got = f.notices()
    put(mods / "owner" / "a" / "src" / "b.ts")
    got += f.notices()
    check("root owner/a/src" in got and "root owner/a/src/b.ts" in got, "a folder made and a file in it: %s" % got)
    print("ok: a mod's file made, written, deleted, a folder made and a file in it: each told by its path")

    put(mods / "owner" / "a" / "node_modules" / "p" / "i.js")
    put(mods / "owner" / "a" / ".git" / "HEAD")
    got = f.notices()
    check(not got, "node_modules or '.' names told: %s" % got)
    print("ok: node_modules and '.' names under a mod tell nothing")

    staged = mods / ".adding-7"
    put(staged / "mod.json", b"{}")
    put(staged / "romfs" / "A" / "b.bin")
    got = f.notices()
    check(not got, "the launcher's staging told: %s" % got)
    os.rename(staged, mods / "owner" / "b")
    got = f.notices()
    check(set(got) == {"root owner/b"}, "the staged mod moved in: %s" % got)
    put(mods / "owner" / "b" / "romfs" / "A" / "c.bin")
    got = f.notices()
    check(set(got) == {"root owner/b/romfs/A/c.bin"}, "a file written in the moved-in mod: %s" % got)
    print("ok: a mod staged in mods/.adding-<n>/ tells nothing; moved into place it is one notice, and watched from then on")

    away = tmp / "away"
    os.rename(mods / "owner" / "b", away)
    got = f.notices()
    put(away / "romfs" / "A" / "d.bin")
    got2 = f.notices()
    check(set(got) == {"root owner/b"} and not got2, "a folder moved away: %s, then %s" % (got, got2))
    print("ok: a folder moved away is told once and no longer watched")

    put(user / "mods.json", b'{"mods": []}')
    put(user / "other.ini", b"x")
    got = f.notices()
    check(got and all(n.startswith("list mods.json") for n in got), "the list's folder: %s" % got)
    print("ok: mods.json's own changes are told, another file's in its folder not")

    idle = f.cmd("idle 1500")[0].split()
    check(idle[2] == "0" and idle[4] == "1", "nothing changing: %s" % idle)
    print("ok: nothing changing, a 1.5 s wait tells nothing and wakes once (its timeout), %s us of CPU" % idle[6])

    for i in range(6):
        (mods / "many" / str(i)).mkdir(parents=True)
    check(f.cmd("open %s - 6 0" % mods) == ["open 1"], "the watch did not open again")
    st = f.stats()
    check(st[0] == 0 and st[2] == 0, "past max_dirs at the open, the root is walked: %s" % st)
    shutil.rmtree(mods / "many")
    f.cmd("open %s - 8 0" % mods)
    check(f.stats()[0] == 1, "under max_dirs, the root is watched")
    for i in range(4):
        (mods / "many" / str(i)).mkdir(parents=True)
    got = f.notices()
    st = f.stats()
    check("overflow " in got and st[0] == 0, "past max_dirs while watching: %s, %s" % (got, st))
    print("ok: more folders than max_dirs: walked instead, told as lost notices (a look at everything once)")

    # no mods folder yet (a game started with none): its parent watched for it, one watch; made, it is watched whole
    fresh = tmp / "fresh" / "mods"
    fresh.parent.mkdir()
    f.cmd("open %s %s 8192 0" % (fresh, user / "mods.json"))
    st = f.stats()
    check(st[0] == 1 and st[2] == 0, "no mods folder: not waited for from its parent: %s" % st)
    idle = f.cmd("idle 1500")[0].split()
    check(idle[2] == "0" and idle[4] == "1", "no mods folder, nothing changing: %s" % idle)
    put(fresh.parent / "other.txt")
    check(not f.notices(), "another file beside the mods folder told")
    put(fresh / "first" / "romfs" / "a.bin")
    got = f.notices()
    put(fresh / "first" / "romfs" / "b.bin")
    got2 = f.notices()
    st = f.stats()
    check("root " in got and "root first/romfs/b.bin" in got2 and st[0] == 1 and st[2] == 3,
          "the mods folder made: %s, then %s, %s" % (got, got2, st))
    shutil.rmtree(fresh)
    got = f.notices()
    st = f.stats()
    check("overflow " in got and st[0] == 1 and st[2] == 0, "the mods folder deleted: %s, %s" % (got, st))
    print("ok: no mods folder: its parent is watched for it (one watch, no wake-up while nothing changes); made, it is "
          "watched whole; deleted, waited for again")

    # the game folder's own layout: mods.json beside the mods folder, which is not made yet. The folder they share is the
    # parent waited in and the list's folder at once (on Linux one inotify watch, the same for both): mods.json's changes
    # are told before the mods folder is made, after it is made, and after it is deleted again
    game = tmp / "game"
    put(game / "mods.json", b"{}")
    f.cmd("open %s %s 8192 0" % (game / "mods", game / "mods.json"))
    st = f.stats()
    check(st[0] == 1 and st[1] == 1, "mods.json beside a mods folder not made yet: not both watched: %s" % st)
    put(game / "mods.json", b'{"mods": []}')
    got = f.notices()
    check("list mods.json" in got, "mods.json written while there is no mods folder beside it: %s" % got)
    put(game / "mods" / "first" / "romfs" / "a.bin")
    got = f.notices()
    put(game / "mods.json", b'{"mods": [{}]}')
    got2 = f.notices()
    st = f.stats()
    check("root " in got and "list mods.json" in got2 and st[0] == 1 and st[1] == 1,
          "the mods folder made beside mods.json: %s, then mods.json written: %s, %s" % (got, got2, st))
    shutil.rmtree(game / "mods")
    f.notices()
    put(game / "mods.json", b'{"mods": [{}, {}]}')
    got = f.notices()
    st = f.stats()
    check("list mods.json" in got and st[0] == 1 and st[1] == 1,
          "the mods folder deleted beside mods.json, then mods.json written: %s, %s" % (got, st))
    print("ok: mods.json beside a mods folder not made yet: its changes are told before the folder is made, after, and "
          "after it is deleted again")

    f.cmd("open %s %s 8192 1" % (mods, user / "mods.json"))
    st = f.stats()
    check(st[0] == 0 and st[1] == 0, "force_poll watched something: %s" % st)
    print("ok: force_poll watches nothing")
    f.close()


def windows_syntax():
    roots = [os.environ.get("LLVM_MINGW", ""), str(Path.home() / ".cache" / "llvm-mingw")]
    cc = None
    for r in roots:
        if not r or not Path(r).is_dir():
            continue
        for c in sorted(Path(r).glob("**/bin/x86_64-w64-mingw32-clang")):
            cc = c
    if not cc:
        print("SKIP: no llvm-mingw here: the Windows side is not compiled")
        return
    for src in ("host/mod_watch.c", "host/modapi/watch.c"):
        subprocess.run([str(cc), "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror", "-fsyntax-only",
                        "-I", str(ROOT / "host"), "-I", str(ROOT / "host/modapi"), "-I", str(ROOT / "third_party/quickjs-ng"),
                        str(ROOT / src)], check=True)
    print("ok: host/mod_watch.c and host/modapi/watch.c compile for Windows (llvm-mingw, syntax)")


def measure(cc, exe, tmp):
    import test_mods_archives as arch
    mods = tmp / "mmods"
    f = Fix(exe)
    for n in (100, 1000, 5000):
        if mods.exists():
            shutil.rmtree(mods)
        for i in range(n):
            (mods / ("m%03d" % (i // 50)) / ("d%05d" % i)).mkdir(parents=True)
        t0 = time.perf_counter()
        f.cmd("open %s - 16384 0" % mods)
        ms = (time.perf_counter() - t0) * 1000
        st = f.stats()
        print("measure: %d folders: %d watched, %d bytes of tables (%.0f a folder), %.1f ms to watch them; the kernel's "
              "~1 KiB a watch (inotify(7)) besides" % (n, st[2], st[4], st[4] / max(st[2], 1), ms))
        if n == 1000:
            idle = f.cmd("idle 10000")[0].split()
            print("measure: idle 10 s, 1000 folders: %s notices, %s wake-ups (the wait's own timeout), %s us of CPU"
                  % (idle[2], idle[4], idle[6]))
    # a game started with no mod: its mods folder (one folder, or none yet: its parent's watch) and mods.json's folder
    for what, root in (("an empty mods folder", tmp / "empty" / "mods"), ("no mods folder", tmp / "none" / "mods")):
        root.parent.mkdir(parents=True, exist_ok=True)
        if what.startswith("an"):
            root.mkdir(exist_ok=True)
        (tmp / "elist").mkdir(exist_ok=True)
        f.cmd("open %s %s 16384 0" % (root, tmp / "elist" / "mods.json"))
        st = f.stats()
        idle = f.cmd("idle 10000")[0].split()
        print("measure: %s, nothing changing for 10 s: %d watches besides the list's, %d bytes of tables, %s notices, %s "
              "wake-ups (the wait's own timeout), %s us of CPU" % (what, st[2], st[4], idle[2], idle[4], idle[6]))
    f.close()
    if WINDOWS:
        print("measure: the readers' count is measured on Linux only (this check's pthreads)")
        return
    src = tmp / "readers"
    src.mkdir()
    (src / "hos.h").write_text(arch.HOS_H, encoding="utf-8")
    (src / "romfs_layers.c").write_bytes((ROOT / "host/romfs_layers.c").read_bytes())
    (src / "main.c").write_text(READERS, encoding="utf-8")
    exe2 = src / "readers"
    subprocess.run([cc, "-std=gnu11", "-O2", "-D_GNU_SOURCE", "-I", str(src), "-I", str(ROOT / "host/posix"), "-I",
                    str(ROOT / "host"), str(src / "romfs_layers.c"), str(src / "main.c"), str(ROOT / "host/posix/win32_posix.c"),
                    "-o", str(exe2), "-pthread", "-ldl", "-lm"], check=True)
    out = subprocess.run([str(exe2)], capture_output=True, text=True, timeout=300).stdout.split()
    one0, one1, four0, four1 = (float(x) for x in (out[2], out[3], out[5], out[6]))
    print("measure: a RomFS open (hos_romfs_resolve, 20000 paths): one thread %.1f ns uncounted, %.1f counted (+%.1f); "
          "four threads at once %.1f, %.1f (+%.1f)" % (one0, one1, one1 - one0, four0, four1, four1 - four0))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--measure", action="store_true")
    a = p.parse_args()
    if sys.platform == "darwin":
        print("SKIP: host/mod_watch.c has no notices on macOS (the walk only)")
        return
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    with tempfile.TemporaryDirectory(prefix="mods-watch-") as tmp:
        tmp = Path(tmp)
        exe = build(a.cc, tmp, "watchfix", FIXTURE)
        watch_checks(exe, tmp)
        windows_syntax()
        if a.measure:
            measure(a.cc, exe, tmp)
    print("PASS: the watch of the mods folder and mods.json")


if __name__ == "__main__":
    main()
