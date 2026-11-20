"""The game-state and player services (host/game/state.c, player.c), without a game.

tests/game_state_test.c builds a GameDataMgr, EventMgr and Link's actor of its own in two bounded windows of guest
memory and reads them through state.c and player.c as they are (with flags.c), compiled with a hos.h of this check's (the
guest windows, a clock the test moves, the game's kind): the features (the time of day from the world's clock, Link's
velocity from his controller's body, the wallet from its flag), the mode from the flags, EventMgr, a movie player and when Link was last updated (title, play, loading,
movie, paused, title again), Link present only while updated and his actor still his, a position that is not finite or
past 1e6 m left out, the facing turned as the bridge's was, and every unreadable field left out, never a fault or a
guess. Then, in the source, that the services hold no guest address the host did not already use, that Link's update
hands them his actor, and that the bridge's sampler keeps no copy of what they read.

python -I -B tests/test_game_state.py [--cc gcc]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block   # noqa: E402

HOS_H = r'''#pragma once
#include <stdint.h>
#include <string.h>
#define SLOTS 0x84c00000ull
#define HEAP 0x10000000ull
extern unsigned char slots[0x100000], heap[0x100000];
extern int marks, mkw;
extern int64_t now;
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a >= SLOTS && n <= sizeof slots && a - SLOTS <= sizeof slots - n) return slots + (a - SLOTS);
    if (a >= HEAP && n <= sizeof heap && a - HEAP <= sizeof heap - n) return heap + (a - HEAP);
    return (void *)0;
}
#define HOS_WRITTEN(p, n) ((void)(p), (void)(n), marks++)
static inline int64_t hos_now_ns(void) { return now; }
static inline int hos_game_is_mkw(void) { return mkw; }
'''


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    host = ROOT / "host"
    main_c = (host / "hos_main.c").read_text(encoding="utf-8")
    tap = (host / "oot_state_tap.c").read_text(encoding="utf-8")
    services = {name: (host / "game" / name).read_text(encoding="utf-8") for name in ("state.h", "state.c", "player.h", "player.c")}
    # (no new guest address: each the services read, the host read before them)
    defs = dict(re.findall(r"#define (GAME_\w+) (0x[0-9a-fA-F]+|\d+)(?:ULL|u)?\b", services["state.h"] + services["player.h"]))
    check("OOT_EVENTMGR_SLOT %sULL" % defs["GAME_EVENTMGR_SLOT"] in main_c, "EventMgr's slot is not hos_main.c's")
    check("recomp_load64(c, actor) != %sULL" % defs["GAME_PLAYER_VTABLE"] in main_c, "Link's vtable is not hos_oot_lift_player's")
    check("actor + %d" % int(defs["GAME_PLAYER_POS_AT"], 0) in main_c, "Link's position is not the one hos_main.c reads")
    check("recomp_load64(c, %sULL)" % defs["GAME_WORLD_SLOT"] in block(main_c, "static void oot_set_time(Ctx *c, unsigned hour) {"),
          "the world's holder is not the one oot_set_time reads")
    check("0x806d2530ULL" in main_c and defs["GAME_PLAYER_CCT_METHOD"] == "0x806d2530",
          "Link's controller's method is not the one the flight checks")
    lift = block(main_c, "void hos_oot_lift_player(Ctx *c, uint64_t actor) {")
    check("recomp_load64(c, actor + %d)" % int(defs["GAME_PLAYER_COMPONENTS_AT"], 0) in lift and
          "recomp_load64(c, components + 800)" in lift and "recomp_load64(c, movement + 24) != actor" in lift,
          "Link's components and movement are not hos_oot_lift_player's")
    for c_name in ("state.c", "player.c"):
        body = services[c_name]
        check("hos_guest_range" not in body and "A64_PTR" not in body and "recomp_load" not in body,
              "host/game/%s reads guest memory without game_peek" % c_name)
        check(not re.search(r"0x8[0-9a-f]{7}", body, re.I), "host/game/%s keeps a guest address of its own" % c_name)
    # (Link's update hands the services his actor once it is checked as his; the old stamp is gone)
    check(0 <= lift.find("hos_oot_is_player(c, movement - 0x1d50)) return;") < lift.find("game_player_seen(actor);"),
          "hos_oot_lift_player does not hand Link's actor to the player service after its checks")
    check("flight_player_seen" not in main_c, "hos_main.c keeps its own stamp of Link's update")
    # (the bridge's sampler reads through the services: no copy of their flags, EventMgr's slot or Link's offset)
    for name in ("GAME_FLAG_CURRENT_BANC", "GAME_FLAG_LOADING_BANC", "GAME_FLAG_CHILDHOOD", "GAME_FLAG_PLAYER_ROT",
                 "GAME_FLAG_LIFE", "GAME_FLAG_MAX_LIFE", "GAME_FLAG_RUPEES", "GAME_EVENTMGR_SLOT"):
        value = defs[name].lower().rstrip("u")
        check(value not in tap.lower(), "host/oot_state_tap.c keeps a copy of %s" % name)
    check("static int state_peek(" not in tap and "isfinite(p[0])" not in tap, "host/oot_state_tap.c keeps a reader of its own")
    for call in ("game_state_map(", "game_state_loading(", "game_state_child(", "game_state_event(", "game_player_pos(",
                 "game_player_facing(", "game_player_number("):
        check(call in tap, "host/oot_state_tap.c does not read through " + call)
    # (the movie: one rule, nn_vi.c's)
    vi = (host / "nn_vi.c").read_text(encoding="utf-8")
    check("int hos_movie_playing(void) {" in vi and "hos_movie_playing()" in block(vi, "static void fps_refresh(void) {"),
          "the movie pacing does not use hos_movie_playing")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    print("PASS: the services read only addresses the host read before, Link's update hands them his actor, the sampler reads through them")
    with tempfile.TemporaryDirectory(prefix="game-state-") as tmp:
        tmp = Path(tmp)
        (tmp / "game").mkdir()
        (tmp / "hos.h").write_text(HOS_H, encoding="utf-8")
        for name in ("flags.c", "flags.h", "state.c", "state.h", "player.c", "player.h"):   # (their "../hos.h" is the one above)
            (tmp / "game" / name).write_text((ROOT / "host" / "game" / name).read_text(encoding="utf-8"), encoding="utf-8")
        exe = tmp / ("game_state_test.exe" if os.name == "nt" else "game_state_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "game_state_test.c")] + [str(tmp / "game" / n) for n in ("flags.c", "state.c", "player.c")] +
                       ["-lm", "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    print(r.stdout.strip())
    if r.returncode:
        raise SystemExit("FAIL: tests/game_state_test.c exited %d\n%s" % (r.returncode, r.stderr))


if __name__ == "__main__":
    main()
