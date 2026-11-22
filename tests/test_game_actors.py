"""The actor service, without a game (host/game/actors.c; what the game gives and how sure it is: docs/dev/reference/actors.md).

Source checks: the site actors.update (host/game/sites/<build>/sites.toml) is GameActor's method's entry with the actor in x0, an
event the host gives a flag and a slot (host/game/sites.def's HOS_SITE line), which only game_actors_watch turns on; and
the script API's actors are polled after the items' events at the acquire phase, with the last mod gone turning it off.

tests/game_actors_test.c then compiles host/game/actors.c (with host/game/rules.c, for an actor's type) and checks, over
made-up actors (the layout host/game/actors.h names, nothing of the game): the site's record (an actor updated twice in
a frame is one), the list and each actor's type, position, life and maximum, a frame with no actor updated changing
nothing, died once when a life goes to 0, removed after GAME_ACTORS_GONE_FRAMES frames without it or at once when its
memory is no longer a GameActor, a new actor at an old one's address getting a new handle, and watching off and on.

The mods' writes to actors (actors.write of longshot/actors): the site actors.write is the same entry, an inline rule
over the table "actors.writes" (one relaxed load while nothing is pending, the host's C called only with a table), and
the frame's writes go to the service after the frame's update listeners and writes, before the rules (the idle path
too, so pending writes age out). tests/game_actor_writes_test.c compiles host/game/actors.c with the site's C as
nx2/hooks.py emits it and checks: what each actor can take (Link's life and a defeated actor's are not; a position needs
a character controller whose class has the game's method), nothing published with nothing queued, a write made only by
the actor's own update and once (a life held to the maximum then; a position through the controller's method, its
point below the caller's stack), merged per actor (the later value wins), a stale handle left out, a write not taken
kept for GAME_ACTOR_WRITE_FRAMES frames and dropped, a site holding an older table unable to take a write handed on or
dropped, and another actor in the memory or a controller gone before the update leaving it unwritten; a write by
address (player.setPosition's, Link's actor: a GameActor there, else left out); rotation,
velocity and shown made through the controller's methods, a physics object's position, rotation and velocity through its
rigid body's setters (its transform whole, with its frame's rotation or position), shown as the game's action sets it;
and the lights (actors.light): an actor with a Shootable component only, answered lit at the query's store by the site's
C as nx2/hooks.py emits it for GAME_ACTOR_LIGHT_FRAMES frames (its node's actor read through the node's chain), every
other query answered as the game had it, the table taken back after.

tests/game_actor_fields_test.c checks the other fields (rotation and its angles both ways, scale, velocity, ground,
shown, the liftable's state) and the poll's lifted, thrown and dropped, a pooled bomb (hidden, then not updated), and
torn or half-built actors: pointers of 0xffffffffffffffff and names that are not names, read and written safely.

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
    check(s is not None, "host/game/sites/<build>/sites.toml has no actors.update")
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
    # the writes: their site, its rule and table, and when the frame's writes reach the service
    w = table.get("actors.write")
    check(w is not None and w.function == "f_82c3d740" and w.at == "entry" and list(w.args) == ["x0:ptr:actor"]
          and w.signature == s.signature and w.signature_offset == s.signature_offset,
          "actors.write: GameActor's method's entry, as actors.update's")
    check(w.shape == "data" and w.thread == "worker" and w.rule == "actor_writes" and w.value == "actors.writes",
          "actors.write: an inline rule over the table actors.writes, on the game's job threads")
    names = [x.name for x in hooks.load(BUILD)]
    check(names.index("actors.update") < names.index("actors.write"), "the record before the write, at the entry")
    values = hooks.host_values()
    check(values.get("actors.writes") == ("actors_writes", "table", "hos_actor_writes_table"),
          "host/game/sites.def has no HOS_TABLE line for actors.writes")
    text = hooks.line(w, values)
    check("hos_site_" not in text and text.index("__atomic_load_n(&hos_actor_writes_table, __ATOMIC_RELAXED)")
          < text.index("__atomic_add_fetch(&hos_table_readers_actors_writes") < text.index("hos_actor_writes(c, _t, c->x[0]);")
          < text.index("__atomic_sub_fetch(&hos_table_readers_actors_writes"),
          "the writes' C is not load, enter, apply, leave")
    check("void hos_actor_writes(Ctx *c, const void *table, uint64_t actor) {" in actors and
          "const void *volatile hos_actor_writes_table;" in actors, "host/game/actors.c: the site's function and table")
    check(update.index("modrt_writes_apply();   /*") < update.index("modrt_actor_writes_flush();   /* (the frame's")
          < update.index("modrt_rules_frame();    /*"), "the writes to actors go to the game after the frame's writes")
    check("modrt_actor_writes_flush();" in idle, "with no mod running, the writes still pending age out")
    flush = block(mod, "void modrt_actor_writes_flush(void) {")
    check("holds(queued[i].mod, queued[i].perm)" in flush and "game_actors_writes(w, n);" in flush,
          "only a running mod's writes that holds the write's permission reach the game")
    check("queue_write_as(ctx, LSAPI_PERM_STATE_WRITE, &w)" in block(mod, "lsapi_status lsapi_impl_player_set_position(")
          and "return queue_write_as(ctx, LSAPI_PERM_ACTORS_WRITE, w);" in mod,
          "player.setPosition's write needs state.write when it is made, the actors' actors.write")
    check("holds(lights[i].mod, LSAPI_PERM_ACTORS_WRITE)" in flush and "game_actors_lights_frame();" in flush,
          "only a running mod's lights that holds actors.write reach the game, and the lights age every frame")
    # the lights: their site at QueryShootableGetState's store, its rule and table
    g = table.get("actors.lights")
    check(g is not None and g.function == "f_82b03400" and g.at == "before" and g.offset == 0xa4 and
          list(g.args) == ["x0:ptr:slot", "w19:u32:state"] and len(g.guards) == 3,
          "actors.lights: before QueryShootableGetState's store of w19, x0 its node's +0x20, the chain guarded")
    check(g.shape == "data" and g.thread == "worker" and g.rule == "actor_lights" and g.value == "actors.lights",
          "actors.lights: an inline rule over the table actors.lights (the worker-outcome rule)")
    check(values.get("actors.lights") == ("actors_lights", "table", "hos_actor_lights_table"),
          "host/game/sites.def has no HOS_TABLE line for actors.lights")
    light = hooks.line(g, values)
    check("hos_site_" not in light and light.index("__atomic_load_n(&hos_actor_lights_table, __ATOMIC_RELAXED)")
          < light.index("c->x[19] = (uint64_t)hos_actor_lights(c, _t, c->x[0], (uint32_t)c->x[19]);"),
          "the lights' C is not load, then the answer from the host's C")
    return text, light


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    write_line, light_line = source_checks()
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
        exe = tmp / ("game_actor_fields_test.exe" if os.name == "nt" else "game_actor_fields_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "game_actor_fields_test.c")] +
                       [str(tmp / "game" / n) for n in ("actors.c", "flags.c", "rules.c")] + ["-o", str(exe), "-lm"],
                       check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "game_actor_fields_test: %s%s" % (r.stdout, r.stderr))
        (tmp / "hooks_lines.h").write_text("static void hook_write(Ctx *c) {\n%s\n}\nstatic void hook_light(Ctx *c) {\n%s\n}\n"
                                           % (write_line, light_line), encoding="utf-8")
        exe = tmp / ("game_actor_writes_test.exe" if os.name == "nt" else "game_actor_writes_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "game_actor_writes_test.c")] +
                       [str(tmp / "game" / n) for n in ("actors.c", "flags.c", "rules.c")] + ["-o", str(exe), "-lm"],
                       check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "game_actor_writes_test: %s%s" % (r.stdout, r.stderr))
    print("PASS: the actor service's site, list, handles and events, its other fields and torn actors, and the writes to actors")


if __name__ == "__main__":
    main()
