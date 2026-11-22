"""Game-free: hot reload's start (host/modapi/watch.c modrt_watch_start) when one of its two parts cannot be had, the
watching thread (mod_watch_thread) or the acquire phase that applies what it finds (game_phase_add). The function is cut out
of the source as it is (tests/srccut.py) and compiled with stand-ins that make either part fail. Checks:

- the thread cannot be made: the start says no, the watch it opened is closed, no phase is left behind, and a later start
  can try again (the start is not counted as made);
- the phase cannot be had: the start says no, no thread is made, the watch is closed, and a later start can try again;
- both had: the start says yes, the watch is kept, one thread and one phase.

python -I -B tests/test_mod_watch_start.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

HEAD = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define FOLDERS 8
#define MAX_DIRS 8192
enum { MODRT_LOG_ERROR, MODRT_LOG_WARN, MODRT_LOG_INFO, MODRT_LOG_DEBUG };
enum { GAME_PHASE_ACQUIRE = 0 };
typedef void (*GamePhaseFn)(void *user, uint64_t frame);
typedef struct ModWatch { int id; } ModWatch;
typedef struct ModWatchStats { int root_notify, list_notify, dirs, overflows; int64_t notices, wakeups; size_t bytes; } ModWatchStats;
typedef void ModRtWatchChanged(int list, int root, const char *const *roots, int n);
typedef unsigned long long ModRtWatchShape(const char *root);

/* (the stand-ins: what the start calls, each counted; fail_thread and fail_phase make that part fail) */
static int fail_thread, fail_phase, opened, closed, threads, phases, removed, last_phase;
static ModWatch the_watch;
static void hos_log_at(int level, const char *fmt, ...) { (void)level; printf("log: %s\n", fmt); }
static int modrt_watch_on(void) { return 1; }
static int modrt_watch_mode(void) { return 1; }
static ModWatch *mod_watch_open(const char *root, const char *list, int max_dirs, int poll) {
    (void)root, (void)list, (void)max_dirs, (void)poll;
    opened++;
    return &the_watch;
}
static void mod_watch_stats(const ModWatch *w, ModWatchStats *out) {
    memset(out, 0, sizeof *out);
    if (w) out->root_notify = out->list_notify = 1;
}
static void mod_watch_close(ModWatch *w) { if (w == &the_watch) closed++; }
static int mod_watch_thread(void (*fn)(void *), void *arg, const char *name) {
    (void)fn, (void)arg, (void)name;
    if (fail_thread) return 0;
    threads++;
    return 1;
}
static int game_phase_add(int phase, int order, GamePhaseFn fn, void *user) {
    (void)phase, (void)order, (void)fn, (void)user;
    if (fail_phase) return 0;
    phases++;
    return last_phase = 40 + phases;
}
static void game_phase_remove(int handle) { if (handle == last_phase) removed++, phases--; }
static void watch_main(void *arg) { (void)arg; }
static void files_frame(void *user, uint64_t frame) { (void)user, (void)frame; }
static void changed(int list, int root, const char *const *roots, int n) { (void)list, (void)root, (void)roots, (void)n; }
static unsigned long long shape(const char *root) { (void)root; return 0; }
'''

STATE = r'''
static Folder folders[FOLDERS];
static int nfolders;
static char wlock;
static char mods_root[1024], list_path[1024];
static ModWatch *watch;
static int started;
static ModRtWatchChanged *changed_fn;
static ModRtWatchShape *shape_fn;
'''

MAIN = r'''
int main(void) {
    nfolders = 1;
    snprintf(folders[0].root, sizeof folders[0].root, "/game/mods/a");
    int ok;
    /* the thread cannot be made */
    fail_thread = 1;
    ok = modrt_watch_start("/game/mods", "/game/mods.json", changed, shape);
    printf("thread-fails ok %d opened %d closed %d watch %d started %d threads %d phases %d\n", ok, opened, closed,
           watch != NULL, started, threads, phases);
    fail_thread = 0;
    ok = modrt_watch_start("/game/mods", "/game/mods.json", changed, shape);
    printf("again ok %d opened %d closed %d watch %d started %d threads %d phases %d\n", ok, opened, closed, watch != NULL,
           started, threads, phases);
    /* the phase cannot be had (a fresh start: the state as a game's before its start) */
    watch = NULL, started = 0, changed_fn = NULL, shape_fn = NULL, opened = closed = threads = phases = removed = 0;
    fail_phase = 1;
    ok = modrt_watch_start("/game/mods", "/game/mods.json", changed, shape);
    printf("phase-fails ok %d opened %d closed %d watch %d started %d threads %d phases %d\n", ok, opened, closed,
           watch != NULL, started, threads, phases);
    fail_phase = 0;
    ok = modrt_watch_start("/game/mods", "/game/mods.json", changed, shape);
    printf("again ok %d opened %d closed %d watch %d started %d threads %d phases %d\n", ok, opened, closed, watch != NULL,
           started, threads, phases);
    return 0;
}
'''


def check(cond, what):
    if not cond:
        raise SystemExit("test_mod_watch_start: FAIL: " + what)


def source():
    src = (ROOT / "host/modapi/watch.c").read_text(encoding="utf-8")
    cut = [block(src, "typedef struct {\n    char root[1024];      /* as given") + " Folder;",
           STATE,
           block(src, "static void wtake(void) {"),
           block(src, "static void wgive(void) {"),
           block(src, "static void slashes(char *s) {"),
           block(src, "static int same_char(char a, char b) {"),
           block(src, "static const char *under(const char *rel, const char *prefix) {"),
           block(src, "int modrt_watch_start(const char *root, const char *list_file, ModRtWatchChanged *changed, "
                      "ModRtWatchShape *shape) {")]
    return HEAD + "\n".join(cut) + MAIN


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="mod-watch-start-") as tmp:
        tmp = Path(tmp)
        (tmp / "start.c").write_text(source(), encoding="utf-8")
        exe = tmp / ("start.exe" if sys.platform == "win32" else "start")
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-Wall", "-Wno-unused-function", "-o", str(exe), str(tmp / "start.c")],
                       check=True)
        out = subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout
    runs = {}
    order = []
    for line in out.splitlines():
        if line.startswith("log: "):
            continue
        name, rest = line.split(" ", 1)
        vals = rest.split()
        key = name if name not in runs else name + "2"
        runs[key] = dict(zip(vals[0::2], (int(v) for v in vals[1::2])))
        order.append(key)
    check(order == ["thread-fails", "again", "phase-fails", "again2"], "the fixture's lines:\n" + out)
    r = runs["thread-fails"]
    check(r["ok"] == 0, "the thread could not be made, and the start said yes:\n" + out)
    check(r["closed"] == r["opened"] == 1 and not r["watch"], "the thread could not be made, and the watch was kept "
          "(its notices' handles left open):\n" + out)
    check(r["phases"] == 0, "the thread could not be made, and the phase was left behind:\n" + out)
    check(not r["started"], "the thread could not be made, and the start counts as made (no later start can try):\n" + out)
    r = runs["again"]
    check(r["ok"] == 1 and r["watch"] and r["started"] and r["threads"] == 1 and r["phases"] == 1 and r["closed"] == 1,
          "a start after the thread could not be made:\n" + out)
    print("ok: the thread cannot be made: no, the watch closed, no phase left, and a later start makes it")
    r = runs["phase-fails"]
    check(r["ok"] == 0, "the phase could not be had, and the start said yes (nothing it finds would apply):\n" + out)
    check(r["threads"] == 0, "the phase could not be had, and the thread runs for nothing:\n" + out)
    check(r["closed"] == r["opened"] == 1 and not r["watch"] and not r["started"],
          "the phase could not be had, and the watch was kept:\n" + out)
    r = runs["again2"]
    check(r["ok"] == 1 and r["watch"] and r["started"] and r["threads"] == 1 and r["phases"] == 1,
          "a start after the phase could not be had:\n" + out)
    print("ok: the phase cannot be had: no, no thread, the watch closed, and a later start makes both")
    print("PASS: hot reload's start rolls back what it made when the thread or the phase cannot be had")


if __name__ == "__main__":
    main()
