"""The actor spawner, without a game (host/game/spawn.c: the game's create, take, cancel and delete of an actor from Link's
update, taken from co-op's pull request #68 by mooki; docs/dev/reference/actors.md#spawning).

Source checks: Link's update (host/hos_main.c hos_oot_lift_player) calls the spawner after it knows the actor is Link;
the spawner's first statement is its one load while nothing is asked (parity gate 5); its routines and cells are #68's;
the script API's spawns are read after the actors' poll, and a mod that goes takes its spawns with it.

tests/game_spawn_test.c then compiles host/game/spawn.c (with host/game/flags.c, for the gate's flags) over made-up guest
memory (a GameDataMgr with the play clock, the save's loading and the scene changes, an event manager, the actor
manager and system) with the game's routines recorded instead of run, and checks: the build and routines it needs; the
gate's table; nothing read or called while nothing is asked; the create's arguments (the manager, the name cell, the
placement, the request cell, 1, 0, 0, 0, and 0, the outcome, 0 on the stack), the take once made, the placement once,
the delete when removed; a pending request cancelled (the queue's find, then the free or the request's delete), given up
dropped, failed or not made in 20 s cancelled, refused ended; held asking, taking and removing nothing; closed removing
what exists at once; an actor the game removed, or another in its memory, never deleted; the slots' limit; and, run apart
(SPAWN_MEMORY_CASE), nothing asked without its cells.

With Node 22 or later, tests/mod_spawn_fake.mjs runs the same API in the fake game (assets/modding/packages/mod-tools).

    python -I tests/test_game_spawn.py [--cc gcc]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block   # noqa: E402

# (test_game_rules.py's stand-in for hos.h, with what the spawner also takes from it: its clock, the system region's
#  allocation, the build's id; every guest read counted)
HOS_H = r'''#pragma once
#include <stdint.h>
#include <string.h>
typedef struct GuestContext { uint64_t x[32]; } Ctx;
#define A64_NOESC
#define SLOTS 0x84c00000ull
#define HEAP 0x10000000ull
extern unsigned char slots[0x400000], heap[0x200000];
extern unsigned long guest_reads;
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    guest_reads++;
    if (a >= SLOTS && n <= sizeof slots && a - SLOTS <= sizeof slots - n) return slots + (a - SLOTS);
    if (a >= HEAP && n <= sizeof heap && a - HEAP <= sizeof heap - n) return heap + (a - HEAP);
    return (void *)0;
}
#define HOS_WRITTEN(p, n) ((void)(p), (void)(n))
static inline int hos_game_is_mkw(void) { return 0; }
void hos_log(const char *fmt, ...);
int64_t hos_now_ns(void);
uint64_t hos_sys_alloc(uint64_t size, uint64_t align);
extern char hos_main_build_id[];
'''

# #68's addresses (host/oot_coop_players.c, host/oot_coop_world.c): the spawner must name these, no others
PR68 = {"ACTOR_MGR": "0x84eb1888", "ACTOR_SYS": "0x84eb0d90", "MATCH_VTBL": "0x84c795e0", "EMPTY_TEXT": "0x83f04f8c",
        "CREATE_FN": "0x80392a70", "TAKE_FN": "0x8038fbd0", "DROP_FN": "0x8038fde0", "QUEUE_FIND_FN": "0x80b4e020",
        "REQUEST_FREE_FN": "0x80b4e6e0", "REQUEST_DELETE_FN": "0x80b4e2e0", "ACTOR_DELETE_FN": "0x800c6490",
        "SET_MTX_FN": "0x80c8fd60", "F_PLAY_CLOCK": "0xe573f564", "F_LOADING": "0xf5deef0a"}


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    h = (ROOT / "host/game/spawn.h").read_text(encoding="utf-8")
    for name, addr in PR68.items():
        m = re.search(r"#define GAME_SPAWN_%s (0x[0-9a-f]+)" % name, h)
        check(m and m.group(1) == addr, "host/game/spawn.h: GAME_SPAWN_%s is #68's %s" % (name, addr))
    check("e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348" in h, "the build #68 knows these for")
    src = (ROOT / "host/game/spawn.c").read_text(encoding="utf-8")
    check("0x9a9506e7u, 0xf8633c7fu, 0xf96989b6u, 0xe19dfdd6u" in src, "the scene changes are #68's transition flags")
    check(not re.search(r"0x8[0-9a-f]{7}ULL", src), "host/game/spawn.c names no routine or slot of its own (spawn.h's only)")
    upd = block(src, "void game_spawn_link_update(Ctx *c) {")
    first = upd.split("\n")[1].strip()
    check(first.startswith("if (!__atomic_load_n(&busy, __ATOMIC_RELAXED)) return;"),
          "Link's update: one load and back while nothing is asked")
    check("hos_sys_alloc(" in upd and "gate_now(now)" in upd, "the cells allocated, the gate read, in Link's update")
    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    lift = block(main, "void hos_oot_lift_player(Ctx *c, uint64_t actor) {")
    check(lift.index("game_player_seen(actor);") < lift.index("game_spawn_link_update(c);"),
          "hos_oot_lift_player calls the spawner once the actor is known to be Link")
    loader = (ROOT / "host/modapi/loader.c").read_text(encoding="utf-8")
    update = block(loader, "static void on_update(")
    body = update[update.index("lsapi_fire_game_update"):]
    check(body.index("modrt_actors_frame();") < body.index("modrt_spawn_frame();"),
          "the spawns' Promises are settled after the actors' poll, whose list has the keys")
    idle = update[:update.index("lsapi_fire_game_update")]
    check("modrt_spawn_frame();" in idle, "with no mod running, the last mod's spawns still go and their slots are freed")
    runtime = (ROOT / "host/modapi/runtime.c").read_text(encoding="utf-8")
    check("modrt_spawn_mod_gone(m);" in block(runtime, "void modrt_destroy(ModRt *m) {"),
          "a runtime that goes removes what it spawned")
    sp = (ROOT / "host/modapi/spawn.c").read_text(encoding="utf-8")
    check("if (!nspawned) return;" in block(sp, "void modrt_spawn_frame(void) {"), "the API's frame: one load with nothing spawned")
    route = block(sp, "static lsapi_status spawn_route(")
    check(route.index("modrt_coop_room()") < route.index("game_spawn_ask("),
          "a co-op room is asked before this game's spawner (the one place co-op's world hooks in)")


def run(cc, tmp, env=None):
    exe = tmp / ("game_spawn_test.exe" if os.name == "nt" else "game_spawn_test")
    if not exe.exists():
        subprocess.run([cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "game_spawn_test.c"), str(tmp / "game" / "spawn.c"), str(tmp / "game" / "flags.c"),
                        "-o", str(exe), "-lm"], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60, env={**os.environ, **(env or {})})
    check(r.returncode == 0, "game_spawn_test: %s%s" % (r.stdout, r.stderr))
    return r.stdout


def fake_checks():
    node = shutil.which("node")
    if not node:
        print("SKIP: no node on the PATH: the fake game's cases are not run")
        return
    v = subprocess.run([node, "--version"], capture_output=True, text=True).stdout.strip().lstrip("v")
    if int(v.split(".")[0]) < 22:
        print("SKIP: node %s: the fake game needs Node 22 or later" % v)
        return
    with tempfile.TemporaryDirectory(prefix="mod-spawn-") as tmp:
        r = subprocess.run([node, "--experimental-vm-modules", "--disable-warning=ExperimentalWarning",
                            str(ROOT / "tests/mod_spawn_fake.mjs"), str(ROOT), tmp], capture_output=True,
                           text=True, encoding="utf-8", timeout=300)
    sys.stdout.write(r.stdout)
    bad = [l for l in r.stdout.splitlines() if l.startswith("FAIL ")]
    check(not bad and not r.returncode, "tests/mod_spawn_fake.mjs: %s%s" % ("\n".join(bad), r.stderr[-2000:]))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    with tempfile.TemporaryDirectory(prefix="game-spawn-") as tmp:
        tmp = Path(tmp)
        (tmp / "game").mkdir()
        (tmp / "hos.h").write_text(HOS_H, encoding="utf-8")
        for name in ("spawn.c", "spawn.h", "flags.c", "flags.h", "game.h", "state.h"):
            (tmp / "game" / name).write_text((ROOT / "host" / "game" / name).read_text(encoding="utf-8"), encoding="utf-8")
        out = run(a.cc, tmp) + run(a.cc, tmp, {"SPAWN_MEMORY_CASE": "1"})
    sys.stdout.write(out)
    fake_checks()
    print("PASS: the actor spawner: #68's calls in #68's order, its gate, nothing while nothing is asked")


if __name__ == "__main__":
    main()
