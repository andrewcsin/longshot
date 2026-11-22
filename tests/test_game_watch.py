"""The game's moments for the script runtime (host/game/watch.c: map loads, save requests, watched flags), without a game.

tests/game_watch_test.c makes a GameDataMgr with the map, the load flag and four number flags in two bounded windows of
guest memory and polls them through watch.c as it is (with flags.c, state.c and player.c, which it reads through),
compiled with a hos.h of this check's (the guest windows, a clock the test moves): off, nothing is read or counted; a load
is told at its start with the map left and at its end with the map then; from the title screen no map is left; a change
with no load seen is both; on again mid-load, the load's end only; save requests counted while on; watched flags read
once a poll, a change told with its value before, a new set keeping what stays.

Then, in the source: that watch.c reads the game only through the flags and state services (no guest address of its
own), that the save request tells it past the Transition autosave's suppression, and that the script runtime watches
only while a listener asks and fires the moments after dev.reloading, as the schema's orders say.

python -I -B tests/test_game_watch.py [--cc gcc]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
import tomllib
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
    watch = (host / "game" / "watch.c").read_text(encoding="utf-8")
    check("hos_guest_range" not in watch and "recomp_load" not in watch and not re.search(r"0x8[0-9a-f]{7}", watch, re.I),
          "host/game/watch.c reads guest memory itself, or keeps a guest address of its own")
    check("game_state_loading(" in watch and "game_state_map(" in watch and "game_flag_bool(" in watch,
          "host/game/watch.c does not read through the state and flags services")
    # (the save request: told past the Transition autosave's suppression, beside the storage's and the items' notes)
    main_c = (host / "hos_main.c").read_text(encoding="utf-8")
    trace = block(main_c, "int hos_oot_trace_save(Ctx *c) {")
    check(0 <= trace.find("transition autosave suppressed") < trace.find("game_watch_note_save();"),
          "hos_oot_trace_save does not tell the watch service after the suppression")
    # (the runtime: on only while a granted running mod listens; the moments after dev.reloading; off with no mod running)
    events = (host / "modapi" / "game_events.c").read_text(encoding="utf-8")
    frame = block(events, "void modrt_game_events_frame(void) {")
    check("listens(m)" in frame and "game_watch_maps(maps)" in frame and "game_watch_saves(saves)" in frame,
          "modrt_game_events_frame does not switch the watches by who listens")
    check(frame.find("game_watch_maps(maps)") < frame.find("game_watch_maps_poll(") and
          "if (nhashes) game_watch_flags_poll(" in frame, "modrt_game_events_frame polls what it did not watch")
    check("LSAPI_PERM_STATE_READ" in block(events, "static int listens(const ModRt *m) {"),
          "a mod without state.read makes the game watched")
    loader = (host / "modapi" / "loader.c").read_text(encoding="utf-8")
    update = block(loader, "static void on_update(void *user, uint64_t frame) {")
    start = update.find("if (!modrt_nrunning) {")
    alone = update[start:update.find("return;", start)]
    check(start >= 0 and "modrt_game_events_frame();" in alone,
          "with no mod running, on_update does not turn the watches off")
    rest = update[update.find("return;", start):]
    check(0 <= rest.find("modrt_dev_frame();") < rest.find("switch_frame();") < rest.find("modrt_game_events_frame();")
          < rest.find("modrt_frame_end();"),
          "the game's moments are not fired after dev.reloading and lifecycle.stopping, before the frame's end")
    # (the schema's orders: the six moments after every other event of the phase, in the order watch.c reports them, the
    # pause after them and the songs last, as modrt_game_events_frame fires them)
    game = tomllib.loads((ROOT / "modapi/schema/game.toml").read_text(encoding="utf-8"))
    orders = {e["name"]: e["order"] for e in game["event"]}
    check([orders[n] for n in ("mapLoading", "mapLoaded", "saveWriting", "flagChanged", "paused", "songPlayed")]
          == [19, 20, 21, 22, 23, 24], "game.toml's moments are not orders 19 to 24")
    check(frame.find("pause_poll()") < frame.find("lsapi_fire_game_song_played("),
          "modrt_game_events_frame fires the songs before the pause, against their orders")
    moments = {"mapLoading", "mapLoaded", "saveWriting", "flagChanged", "paused", "songPlayed"}
    others = [e["order"] for f in (ROOT / "modapi/schema").glob("*.toml")
              for e in tomllib.loads(f.read_text(encoding="utf-8")).get("event", [])
              if e.get("phase") == "acquire" and not (f.name == "game.toml" and e["name"] in moments)]
    check(max(others) < 19, "an event is ordered after the game's moments but fired before them")
    check(next(e for e in game["event"] if e["name"] == "flagChanged").get("filter_required") is True,
          "flagChanged watches flags nobody named: its filter is not required")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    print("PASS: watch.c reads through the services, the save request tells it, the runtime watches only for a listener")
    with tempfile.TemporaryDirectory(prefix="game-watch-") as tmp:
        tmp = Path(tmp)
        (tmp / "game").mkdir()
        (tmp / "hos.h").write_text(HOS_H, encoding="utf-8")
        names = ("flags.c", "flags.h", "state.c", "state.h", "player.c", "player.h", "watch.c", "watch.h")
        for name in names:   # (their "../hos.h" is the one above)
            (tmp / "game" / name).write_text((ROOT / "host" / "game" / name).read_text(encoding="utf-8"), encoding="utf-8")
        exe = tmp / ("game_watch_test.exe" if os.name == "nt" else "game_watch_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "game_watch_test.c")] +
                       [str(tmp / "game" / n) for n in ("flags.c", "state.c", "player.c", "watch.c")] +
                       ["-lm", "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    print(r.stdout.strip())
    if r.returncode:
        raise SystemExit("FAIL: tests/game_watch_test.c exited %d\n%s" % (r.returncode, r.stderr))


if __name__ == "__main__":
    main()
