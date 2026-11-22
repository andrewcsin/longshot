"""The ocarina's songs, on the game's side, without a game (host/game/ocarina.c; assets/modding/docs/game-events.md#songs).

Source checks: the site ocarina.melody is in the build's table, an engine site of host/game/sites.def with the bound flags'
HOS_TABLE line beside it; host/oot_sites.c tells host/game/ocarina.c the query's answer (w1) and counts each attempt at the
note-wait's start; host/nn_hid.c marks a note button going down during the wait once a read (oc_track, from the word the
game reads); host/modapi/content.c publishes the flags the mods bind after each content stage; host/modapi/game_events.c
keeps the songs only while a running mod listens to songPlayed, and fires them last (order 24).

tests/game_ocarina_test.c then compiles host/game/ocarina.c with the attempt counter, the note buttons' mark, the
microphone and the flags service stood in for: no song told for -1 or 13, each attempt told once however often the flows
ask, a song heard only with no note button and the microphone on, the bound flags written before anything else, the songs
kept only while watched and at most GAME_OCARINA_SEEN of them, and no flag written with none bound or no GameDataMgr.

    python -I tests/test_game_ocarina.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
BUILD = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"
sys.path.insert(0, str(ROOT / "tests"))
sys.path.insert(0, str(ROOT / "nx2"))
import hooks   # noqa: E402
from srccut import block   # noqa: E402
import test_game_rules   # noqa: E402  (the same stand-in for hos.h)

SITES_H = r'''#pragma once
#include "../hos.h"
int hos_table_publish(const char *name, const void *table);
extern volatile uint32_t hos_table_readers_ocarina_sung;
static inline const void *hos_table_enter(volatile uint32_t *readers, const void *const volatile *symbol) {
    __atomic_add_fetch(readers, 1, __ATOMIC_SEQ_CST);
    return __atomic_load_n(symbol, __ATOMIC_SEQ_CST);
}
static inline void hos_table_leave(volatile uint32_t *readers) { __atomic_sub_fetch(readers, 1, __ATOMIC_RELEASE); }
'''


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    table = {s.name: s for s in hooks.load(BUILD)}
    check("ocarina.melody" in table, "host/game/sites/<build>/sites.toml has no ocarina.melody")
    defs = (ROOT / "host/game/sites.def").read_text(encoding="utf-8")
    check('HOS_SITE_ENGINE(ocarina_melody, "ocarina.melody", hos_site_oc_melody)' in defs,
          "host/game/sites.def: ocarina.melody is an engine site calling hos_site_oc_melody")
    check(hooks.host_values().get("ocarina.sung") == ("ocarina_sung", "table", "hos_ocarina_sung_table"),
          "host/game/sites.def has no HOS_TABLE line for ocarina.sung")
    sites = (ROOT / "host/oot_sites.c").read_text(encoding="utf-8")
    check("game_ocarina_melody((int)(int32_t)(uint32_t)c->x[1]);" in block(sites, "int hos_site_oc_melody(Ctx *A64_NOESC c) {"),
          "oot_sites.c: ocarina.melody tells the query's answer (w1, signed)")
    check("hos_oc_starts++;" in block(sites, "int hos_site_oc_wait_start(Ctx *A64_NOESC c) {"),
          "oot_sites.c: each note-wait's start is a new attempt")
    hid = (ROOT / "host/nn_hid.c").read_text(encoding="utf-8")
    check("if (connected) oc_track(word);" in hid and "G64(e + 8) = word;" in hid,
          "nn_hid.c: the word the game reads is the one tracked, once a read")
    check("hos_oc_mic_seen = 1;" in block(hid, "static void oc_track(uint64_t word) {"),
          "nn_hid.c: whether the game listened is kept for the whole try (it stops its streams before the song is told)")
    content = (ROOT / "host/modapi/content.c").read_text(encoding="utf-8")
    check(content.count("publish_binds();") == 2, "content.c: the bound flags published after each content stage")
    events = (ROOT / "host/modapi/game_events.c").read_text(encoding="utf-8")
    frame = block(events, "void modrt_game_events_frame(void) {")
    check("if (songs != game_ocarina_watch_on()) game_ocarina_watch(songs);" in frame,
          "game_events.c: the songs watched only while a running mod listens")
    check(frame.index("pause_poll();") < frame.index("lsapi_fire_game_song_played(&e);"),
          "game_events.c: songPlayed fires last (order 24, after paused)")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    with tempfile.TemporaryDirectory(prefix="game-ocarina-") as tmp:
        tmp = Path(tmp)
        (tmp / "game").mkdir()
        (tmp / "hos.h").write_text(test_game_rules.HOS_H, encoding="utf-8")
        (tmp / "game" / "sites.h").write_text(SITES_H, encoding="utf-8")
        for name in ("flags.h", "game.h", "ocarina.c", "ocarina.h"):
            (tmp / "game" / name).write_text((ROOT / "host" / "game" / name).read_text(encoding="utf-8"), encoding="utf-8")
        exe = tmp / ("game_ocarina_test.exe" if os.name == "nt" else "game_ocarina_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "game_ocarina_test.c"), str(tmp / "game" / "ocarina.c"), "-o", str(exe)],
                       check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "game_ocarina_test: %s%s" % (r.stdout, r.stderr))
    print("PASS: the ocarina's songs, each attempt's how, and the flags mods bind to it")


if __name__ == "__main__":
    main()
