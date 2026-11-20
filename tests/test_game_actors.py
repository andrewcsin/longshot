"""The actor service, without a game (host/game/actors.c; what the game gives and how sure it is: docs/dev/reference/actors.md).

Source checks: the site actors.update (game/<build>/sites.toml) is GameActor's method's entry with the actor in x0, an
event the host gives a flag and a slot (host/game/sites.def's HOS_SITE line), which only game_actors_watch turns on; and
the script API's actors are polled after the items' events at the acquire phase, with the last mod gone turning it off.

tests/game_actors_test.c then compiles host/game/actors.c (with host/game/rules.c, for an actor's type) and checks, over
made-up actors (the layout host/game/actors.h names, nothing of the game): the site's record (an actor updated twice in
a frame is one), the list and each actor's type, position, life and maximum, a frame with no actor updated changing
nothing, died once when a life goes to 0, removed after GAME_ACTORS_GONE_FRAMES frames without it or at once when its
memory is no longer a GameActor, a new actor at an old one's address getting a new handle, and watching off and on.

    python -I tests/test_game_actors.py [--cc gcc]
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
import test_game_rules   # noqa: E402  (the same stand-ins for hos.h and sites.h)


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    table = {s.name: s for s in hooks.load(BUILD)}
    s = table.get("actors.update")
    check(s is not None, "game/<build>/sites.toml has no actors.update")
    check(s.function == "f_82c3d740" and s.at == "entry" and list(s.args) == ["x0:ptr:actor"],
          "actors.update: GameActor's method's entry, the actor in x0")
    check(s.shape == "event" and s.thread == "worker" and not s.rule, "actors.update: an event, on the game's job threads")
    sdef = (ROOT / "host/game/sites.def").read_text(encoding="utf-8")
    check('HOS_SITE(actors_update, "actors.update")' in sdef, "host/game/sites.def: actors.update is off until watched")
    actors = (ROOT / "host/game/actors.c").read_text(encoding="utf-8")
    watch = block(actors, "void game_actors_watch(int on) {")
    check('hos_site_set("actors.update", game_actors_site_update);' in watch and
          'hos_site_set("actors.update", NULL);' in watch, "the site is set and unset by game_actors_watch only")
    check(actors.count('hos_site_set("actors.update"') == 2, "nothing else turns the site on")
    loader = (ROOT / "host/modapi/loader.c").read_text(encoding="utf-8")
    update = block(loader, "static void on_update(")
    check(update.index("modrt_items_frame();") < update.index("modrt_actors_frame();   /* (actors.removed")
          < update.index("modrt_frame_end();"), "the actors' events are after the items', inside the frame's budget")
    check(update.index("modrt_writes_apply();   /*") < update.index("modrt_rules_frame();    /*"),
          "the rules go to the game after the frame's writes")
    idle = update[:update.index("lsapi_fire_game_update")]
    check("modrt_actors_frame();" in idle and "modrt_rules_frame();" in idle,
          "with no mod running, the actors' site is turned off and the rules taken back")
    mod = (ROOT / "host/modapi/actors.c").read_text(encoding="utf-8")
    frame = block(mod, "void modrt_actors_frame(void) {")
    check("LSAPI_PERM_ACTORS_READ" in frame and "game_actors_watch(watch)" in frame,
          "the service is watched only while a running mod holds actors.read")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    with tempfile.TemporaryDirectory(prefix="game-actors-") as tmp:
        tmp = Path(tmp)
        (tmp / "game").mkdir()
        (tmp / "hos.h").write_text(test_game_rules.HOS_H, encoding="utf-8")
        (tmp / "game" / "sites.h").write_text(test_game_rules.SITES_H, encoding="utf-8")
        for name in ("actors.c", "actors.h", "flags.c", "flags.h", "game.h", "rules.c", "rules.h"):
            (tmp / "game" / name).write_text((ROOT / "host" / "game" / name).read_text(encoding="utf-8"), encoding="utf-8")
        exe = tmp / ("game_actors_test.exe" if os.name == "nt" else "game_actors_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "game_actors_test.c")] +
                       [str(tmp / "game" / n) for n in ("actors.c", "flags.c", "rules.c")] + ["-o", str(exe), "-lm"],
                       check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "game_actors_test: %s%s" % (r.stdout, r.stderr))
    print("PASS: the actor service's site, list, handles and events")


if __name__ == "__main__":
    main()
