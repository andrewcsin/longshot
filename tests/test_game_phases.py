"""The frame phases (host/game/phases.c) and where they are run, without a game.

tests/game_phases_test.c is built with host/game/phases.c alone and runs: the order callbacks run in (by order, ties by
add order) and the frame they are given; removes and adds from inside a callback; a remove from another thread while
the callback runs, which returns only after it did; an add during a run, which counts from the next run; a full table
and a stale handle; and three threads adding and removing while a fourth runs the phase, with no callback run after its
remove returned. Then, in the source:

- with nothing added a run is one relaxed atomic load and a return, before anything else (the parity gates' rule: an
  empty registry is a provable no-op);
- the acquire phase is run first in host/nn_vi.c's hos_vi_native_acquire, before the pacing's returns and its sleep;
- the control bridge's guest memory is served in the acquire phase at order 10 (host/control.c hos_control_start), and
  no longer in the controller's read (hos_control_input), which the game also makes from its job workers mid-frame.

And host/control.c's hos_control_start, cut from it and built with stand-ins (START_TEST): the phase is added at order 10
before the bridge serves, only when HOS_CONTROL_MEM is ro or rw, removed again when the bridge cannot serve, and a full
table leaves the bridge without guest memory.

python -I -B tests/test_game_phases.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    phases = (ROOT / "host" / "game" / "phases.c").read_text(encoding="utf-8")
    run = block(phases, "void game_phase_run(GamePhase phase, uint64_t frame) {")
    body = run[run.index("{") + 1:].lstrip()
    first = body[:body.index(";") + 1]
    check(first == "if ((unsigned)phase >= GAME_PHASE_COUNT || !__atomic_load_n(&live[phase], __ATOMIC_RELAXED)) return;",
          "host/game/phases.c: game_phase_run does not begin with its one relaxed load and return (%r)" % first)

    vi = (ROOT / "host" / "nn_vi.c").read_text(encoding="utf-8")
    acquire = block(vi, "void hos_vi_native_acquire(int active) {")
    at = acquire.find("game_phase_run(GAME_PHASE_ACQUIRE, acquired++);")
    check(at >= 0, "host/nn_vi.c: hos_vi_native_acquire does not run GAME_PHASE_ACQUIRE")
    for later in ("if (no_pacing || !next_frame_at) return;", "hos_sleep_ns(until - now);"):
        check(0 <= at < acquire.index(later), "host/nn_vi.c: the acquire phase runs after %r" % later)
    check('#include "game/phases.h"' in vi, "host/nn_vi.c does not include host/game/phases.h")
    native = (ROOT / "host" / "nvn_native.c").read_text(encoding="utf-8")
    texture = block(native, "NV(nvnWindowAcquireTexture) {")
    check(texture.index("hos_vcore_away()") < texture.index("hos_vi_native_acquire(") < texture.index("hos_vcore_back()"),
          "host/nvn_native.c: the acquire (and its phase) no longer runs with the virtual core given up")

    control = (ROOT / "host" / "control.c").read_text(encoding="utf-8")
    check("hos_control_mem_phase" not in block(control, "int hos_control_input(uint64_t *buttons, int32_t stick[4]) {"),
          "host/control.c: the controller's read serves guest memory again")
    start = block(control, "void hos_control_start(const char *version) {")
    check("game_phase_add(GAME_PHASE_ACQUIRE, 10, hos_control_mem_phase, NULL)" in start,
          "host/control.c: hos_control_start does not add the memory service to the acquire phase at order 10")
    check(0 <= start.find("game_phase_add(GAME_PHASE_ACQUIRE") < start.find("hos_control_serve(path, &game)"),
          "host/control.c: the memory service is added after the bridge's thread starts taking requests")
    build = (ROOT / "nx2" / "build.py").read_text(encoding="utf-8")
    check('os.listdir(os.path.join(HOST, "game"))' in build, "nx2/build.py does not compile host/game/")


START_TEST = r'''
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
typedef enum { GAME_PHASE_ACQUIRE = 0 } GamePhase;
typedef void (*GamePhaseFn)(void *user, uint64_t frame);
static struct { int mem_level; } G;
static struct { const char *version; int (*mem_region)(uint64_t, uint64_t); } game;
static int region(uint64_t a, uint64_t n) { (void)a, (void)n; return 1; }
static char order[16];
static int added, removed, table_full, serves, last_order;
static GamePhaseFn added_fn;
static void step(char c) { size_t n = strlen(order); order[n] = c, order[n + 1] = 0; }
void hos_control_mem_phase(void *user, uint64_t frame) { (void)user, (void)frame; }
int hos_control_mem_level(const char *v);
static int game_phase_add(GamePhase phase, int at, GamePhaseFn fn, void *user) {
    (void)user;
    CHECK(phase == GAME_PHASE_ACQUIRE);
    step('P'), last_order = at, added_fn = fn;
    return table_full ? 0 : ++added + 100;
}
static void game_phase_remove(int handle) { CHECK(handle == added + 100); removed++; }
static int hos_control_serve(const char *path, const void *g) {
    (void)path;
    CHECK(g == &game);
    step('S');
    G.mem_level = hos_control_mem_level(getenv("HOS_CONTROL_MEM"));
    if (G.mem_level < 0) G.mem_level = 0;
    return serves;
}
static void hos_log(const char *fmt, ...) { (void)fmt; }
MEM_LEVEL
START
static void run(const char *mem, int serve, int full) {
    order[0] = 0, added = removed = 0, serves = serve, table_full = full, game.mem_region = region;
    if (mem) setenv("HOS_CONTROL_MEM", mem, 1);
    else unsetenv("HOS_CONTROL_MEM");
    hos_control_start("test");
}
int main(void) {
    unsetenv("HOS_CONTROL");
    run("ro", 1, 0);
    CHECK(!order[0]);   /* (no bridge: nothing) */
    setenv("HOS_CONTROL", "/nowhere/control.sock", 1);
    run("ro", 1, 0);
    CHECK(!strcmp(order, "PS") && added == 1 && last_order == 10 && added_fn == hos_control_mem_phase && !removed);
    run("rw", 1, 0);
    CHECK(!strcmp(order, "PS") && game.mem_region == region);
    run(NULL, 1, 0);
    CHECK(!strcmp(order, "S") && !added);   /* (guest memory off: nothing added) */
    run("bogus", 1, 0);
    CHECK(!strcmp(order, "S") && !added);
    run("ro", 0, 0);
    CHECK(!strcmp(order, "PS") && removed == 1);   /* (the bridge not served: the phase removed again) */
    run("ro", 1, 1);
    CHECK(!strcmp(order, "PS") && !game.mem_region);   /* (a full table: the bridge has no guest memory) */
    puts("PASS: hos_control_start adds the memory phase at order 10 before the bridge serves, only with HOS_CONTROL_MEM on, "
         "removes it when the bridge is not served, and serves no memory when the table is full");
    return 0;
}
'''


def start_test(cc, tmp):
    control = (ROOT / "host" / "control.c").read_text(encoding="utf-8")
    src = START_TEST.replace("MEM_LEVEL", block(control, "int hos_control_mem_level(const char *v) {")).replace(
        "START", block(control, "void hos_control_start(const char *version) {"))
    c, exe = Path(tmp, "control_start_test.c"), Path(tmp, "control_start_test.exe" if os.name == "nt" else "control_start_test")
    c.write_text(src, encoding="utf-8")
    subprocess.run([cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE", str(c), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    print(r.stdout.strip())
    if r.returncode:
        raise SystemExit("FAIL: hos_control_start's test exited %d\n%s" % (r.returncode, r.stderr))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    print("PASS: the empty run is one relaxed load; the acquire phase runs first at the window acquire; the bridge's memory "
          "is served there at order 10, not in the controller's read")
    windows = os.name == "nt"
    with tempfile.TemporaryDirectory(prefix="game-phases-") as tmp:
        exe = Path(tmp, "game_phases_test.exe" if windows else "game_phases_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE", "-I", str(ROOT / "host"),
                        str(ROOT / "tests" / "game_phases_test.c"), str(ROOT / "host" / "game" / "phases.c"), "-o", str(exe)] +
                       ([] if windows else ["-lpthread"]), check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        print(r.stdout.strip())
        if r.returncode:
            raise SystemExit("FAIL: tests/game_phases_test.c exited %d\n%s" % (r.returncode, r.stderr))
        if not windows:   # (setenv: POSIX)
            start_test(a.cc, tmp)


if __name__ == "__main__":
    main()
