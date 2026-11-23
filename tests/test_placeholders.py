"""The display-model placeholders (host/placeholders.h), no game: tests/placeholders_test.c is built with the header and run (the
spot text, the pack name, the plan: range, hysteresis, cap, moved and skipped spots). Also checks the host's source still wires them: the bridge
command, the worker's verbs, the spawn check that finds an actor with no life component in the game's list, actorkill's guard, and phsync.

python -I -B tests/test_placeholders.py [--cc gcc] [--source-root OTHER_CHECKOUT]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]


def need(cond, what):
    if not cond:
        print("FAIL: " + what, file=sys.stderr)
        sys.exit(1)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    a = p.parse_args()
    src = a.source_root
    ctl = (src / "host/control.c").read_text(encoding="utf-8")
    inc = (src / "host/control_placeholders.inc").read_text(encoding="utf-8")
    game = (src / "host/hos_main.c").read_text(encoding="utf-8")
    need('#include "control_placeholders.inc"' in ctl and 'cmd, "placeholders")) cmd_placeholders(' in ctl, "control.c includes and dispatches placeholders")
    for word in ('"linkpose"', '"spawnat"', '"spawncheck"', '"phsync"', "ph_plan(", "ph_parse(", "ph_pack(", "ph_apply(", "ph_probe("):
        need(word in inc, "control_placeholders.inc uses " + word)
    need("oot_spawn_walk_find(c, link_actor, &wid, how, sizeof how)" in game and game.count("oot_spawn_walk_find(c, link_actor") >= 2,
         "spawncheck falls back to the actor list in both of its 'not seen yet' places")
    need("oot_spawned.nwseen = oot_walk_near(" in game, "the spawn records the actors near its place")
    need("oot_ph_request_kill(c, addr)" in game and "no longer the same actor" in game, "actorkill guards the actor and asks the game to delete one with no life component")
    need('!strcmp(v, "phsync")' in game and "static void oot_ph_run(" in game and "__atomic_fetch_or(flags, 0x10000u" in game, "the host has the phsync verb and the game's own destroy mark")
    need("hos_oot_ph_text" in inc and "hos_oot_ph_text" in game, "the answer's side buffer is wired")
    need("drawn" in game, "actors rows say drawn")
    # (25 Nov) a model is never made in another map than its marker's: the host refuses in the spawning call, the worker re-reads before each spawn,
    # drops the round on a change and deletes a model or display actor that shows up in the wrong map at once
    need("ph_spawn_guard(want_map, cur" in game and "ph_arg_map(name_buf" in game, "spawnat refuses a spawn when the game's map is not the request's map=")
    need("ph_spawn_text(arg" in inc and "ph_make(s, map, &id" in inc and "map changed to" in inc and "stray:" in inc and "ph_is_display_name(oth[k].name)" in inc,
         "the worker re-reads the map before each spawn, sends it, drops the round on a change and deletes strays at once")
    need("strays" in inc and "refused_map" in inc, "status counts strays and refused_map")
    # (24 Nov) the delete request is the game's whole one: the bit AND the actor system's request list (the bit alone was never seen);
    # the fallback takes the request back; a new actor in a banished slot drops the ban; actors rows carry the raw flags word
    need("a64_lookup(OOT_ACTOR_QUEUE_FN)" in game and "#define OOT_ACTOR_QUEUE_FN 0x800d3db0ULL" in game and "#define OOT_ACTOR_SYS_SLOT 0x84c9dc40ULL" in game,
         "oot_ph_request_kill queues the actor on the actor system's request list (f_800d3db0)")
    need("oot_ph_unask(c, a);" in game and "__atomic_fetch_and(flags, ~0x10000u" in game, "phsync h takes the delete request back before the banish")
    need(game.count("oot_ban_forget(cand[i])") == 2, "a new actor found in a banished slot drops the ban (both spawncheck walk finds)")
    need('\\"flags\\":\\"%#x\\",\\"delete_asked\\"' in game, "actors rows carry flags and delete_asked")
    need("did not go" in inc and "did not go" in game, "a removal that times out is logged as 'did not go'")
    need('\\"loading_s\\"' in ctl, "status has loading_s")
    with tempfile.TemporaryDirectory(prefix="ph-") as tmp:
        exe = os.path.join(tmp, "placeholders_test.exe" if os.name == "nt" else "placeholders_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(src / "host"),
                        str(ROOT / "tests" / "placeholders_test.c"), "-o", exe, "-lm"], check=True)
        r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        print(r.stderr, end="", file=sys.stderr)
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
