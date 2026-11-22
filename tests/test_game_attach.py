"""Attaching an actor to another's bone and the mods' answers to behaviour-tree queries, without a game
(host/game/attach.c, host/game/queries.c; docs/dev/reference/actors.md, "Attaching" and "Answers").

Source checks: the sites (actors.bind at GameActor's entry after actors.write; actors.answers.isDead, isThrown and
isPutAway at each query's store of its answer) are inline table rules with their HOS_TABLE lines, on the worker thread,
never a mod's callback; the attacher names no routine of its own; the frame is one load while nothing is asked; the
script API's frame runs after the writes to actors, and a mod that goes takes its binds and hooks with it.

tests/game_attach_test.c then compiles host/game/attach.c and queries.c (with host/game/flags.c's bounded reads) over
made-up guest memory (GameActors, ModelBind components, the engine's handle objects, query nodes) with the game's
routines recorded instead of run, and checks: the build and routines needed; nothing read while nothing is asked; the
request the game's bind reads, field by field, as the action OneShotModelBindSetModelBind fills it; the parent's link
made with the engine's setter; a bind made once, at the child's own update; a child held by the game (BUSY) or a torn
down parent refused with no call; a detach cleared only while the component names the parent; a bind the game replaced
seen at the frame and never cleared; attaching again cleared then bound in one update; cancelled, timed out, refused,
forgotten; another actor in the child's memory never touched; an update holding an old table while its slot is
cancelled, released and asked again for another child takes nothing of the new ask (each ask its own generation); the
slots' limit; and, run apart (ATTACH_MEMORY_CASE),
nothing asked without its cells. The queries: answered for the actors in the table (the first answer for one standing),
the game's own for every other or for an actor whose components moved, the same answers not published twice, each
query its own table, and taken back with no answer.

The same API in the fake game is assets/modding/packages/mod-tools/test/attach.test.mjs (tests/test_mod_tools.py runs it).

    python -I tests/test_game_attach.py [--cc gcc]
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
sys.path.insert(0, str(ROOT / "nx2"))
from srccut import block   # noqa: E402
import test_game_spawn   # noqa: E402
import hooks   # noqa: E402

BUILD = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"
SITES_H = r'''#pragma once
#include "../hos.h"
int hos_table_publish(const char *name, const void *table);
'''
# (the game's routines the notes name: the attacher must name these, and no others. The ModelBind's class is the vtable
# its constructor f_83b3d8a0 stores, 0x84c81350 (the image's one pointer to it is [0x84ca7960] + 0x10); the notes'
# 0x84c81388 is 0x38 into that table, which no object holds: a game run found 0x84c81350 at a pot's components +0x18)
NOTES = {"MODELBIND_SET_FN": "0x808b01e0", "MODELBIND_CLEAR_FN": "0x80980340", "LINK_SET_FN": "0x802dc440",
         "MODELBIND_VTABLE": "0x84c81350"}
QUERIES = {"actors.answers.isDead": ("f_808541b0", 0x74, ["x0:ptr:node", "w21:u32:answer"], "hos_query_dead_table"),
           "actors.answers.isThrown": ("f_82a6b220", 0x8c, ["x0:ptr:node", "w19:u32:answer"], "hos_query_thrown_table"),
           "actors.answers.isPutAway": ("f_82a6aeb0", 0x40, ["x19:ptr:node", "w1:u32:answer"], "hos_query_put_table")}


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    table = {s.name: s for s in hooks.load(BUILD)}
    values = hooks.host_values()
    b = table.get("actors.bind")
    w = table.get("actors.write")
    check(b is not None and b.function == "f_82c3d740" and b.at == "entry" and list(b.args) == ["x0:ptr:actor"]
          and b.signature == w.signature and b.signature_offset == w.signature_offset,
          "actors.bind: GameActor's method's entry, as actors.write's")
    check(b.shape == "data" and b.thread == "worker" and b.rule == "actor_binds" and b.value == "actors.binds",
          "actors.bind: an inline rule over the table actors.binds, on the game's job threads")
    names = [x.name for x in hooks.load(BUILD)]
    check(names.index("actors.write") < names.index("actors.bind"), "the writes before the binds, at the entry")
    check(values.get("actors.binds") == ("actors_binds", "table", "hos_actor_binds_table"),
          "host/game/sites.def has no HOS_TABLE line for actors.binds")
    text = hooks.line(b, values)
    check("hos_site_" not in text and text.index("__atomic_load_n(&hos_actor_binds_table, __ATOMIC_RELAXED)")
          < text.index("hos_actor_binds(c, _t, c->x[0]);"), "the binds' C is a load, then the host's C")
    for name, (fn, off, args, sym) in QUERIES.items():
        q = table.get(name)
        check(q is not None and q.function == fn and q.at == "before" and q.offset == off and list(q.args) == args,
              "%s: before %s+%#x, %s" % (name, fn, off, args))
        check(q.shape == "data" and q.thread == "worker" and q.rule == "query_answer" and q.value == name and q.guards,
              "%s: an inline rule over its own table, guarded" % name)
        check(values.get(name) == (name.replace(".", "_"), "table", sym), "host/game/sites.def: %s's table" % name)
        line = hooks.line(q, values)
        reg_node, reg_out = args[0].split(":")[0][1:], args[1].split(":")[0][1:]
        check("hos_site_" not in line and line.index("__atomic_load_n(&%s, __ATOMIC_RELAXED)" % sym)
              < line.index("c->x[%s] = (uint64_t)hos_query_answer(c, _t, c->x[%s], (uint32_t)c->x[%s]);"
                           % (reg_out, reg_node, reg_out)), "%s: a load, then the answer from the host's C" % name)
    h = (ROOT / "host/game/attach.h").read_text(encoding="utf-8")
    for name, addr in NOTES.items():
        m = re.search(r"#define GAME_%s (0x[0-9a-f]+)" % name, h)
        check(m and m.group(1) == addr, "host/game/attach.h: GAME_%s is %s" % (name, addr))
    src = (ROOT / "host/game/attach.c").read_text(encoding="utf-8")
    check(not re.search(r"0x8[0-9a-f]{7}ULL", src), "host/game/attach.c names no routine of its own (attach.h's only)")
    frame = block(src, "void game_attach_frame(void) {")
    check(frame.split("\n")[1].strip().startswith("if (!busy && !published) return;"),
          "the attacher's frame: one load and back while nothing is attached or asked")
    q = (ROOT / "host/game/queries.c").read_text(encoding="utf-8")
    check(not re.search(r"0x8[0-9a-f]{7}ULL", q), "host/game/queries.c names no function of its own (queries.h's only)")
    loader = (ROOT / "host/modapi/loader.c").read_text(encoding="utf-8")
    update = block(loader, "static void on_update(")
    body = update[update.index("lsapi_fire_game_update"):]
    check(body.index("modrt_actor_writes_flush();") < body.index("modrt_attach_frame();"),
          "the answers and attachments go to the game after the frame's writes to actors")
    check("modrt_attach_frame();" in update[:update.index("lsapi_fire_game_update")],
          "with no mod running, the last mod's binds are still undone and its answers taken back")
    runtime = block((ROOT / "host/modapi/runtime.c").read_text(encoding="utf-8"), "void modrt_destroy(ModRt *m) {")
    check("modrt_attach_mod_gone(m);" in runtime and "modrt_answers_mod_gone(m);" in runtime,
          "a runtime that goes undoes its binds and ends its hooks")
    api = (ROOT / "host/modapi/attach.c").read_text(encoding="utf-8")
    att = block(api, "lsapi_status lsapi_impl_actors_attach(")
    check(att.index("is_link(c)") < att.index("game_attach_bind(") and att.index("modrt_coop_room()") < att.index("game_attach_bind("),
          "Link is refused as a child, and a co-op room asked, before the attacher")
    check("if (!nhooks && !answering) return;" in block(api, "static void answers_frame(void) {"),
          "the answers' frame: one load with no hook")
    check("ANSWER_CALL_NS" in block(api, "static int ask(") and "#define ANSWER_CALL_NS 1000000LL" in api,
          "each hook's call has its own 1 ms budget")


def run(cc, tmp, env=None):
    exe = tmp / ("game_attach_test.exe" if os.name == "nt" else "game_attach_test")
    if not exe.exists():
        subprocess.run([cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "game_attach_test.c"), str(tmp / "game" / "attach.c"),
                        str(tmp / "game" / "queries.c"), str(tmp / "game" / "flags.c"), "-lm", "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60, env={**os.environ, **(env or {})})
    check(r.returncode == 0, "game_attach_test: %s%s" % (r.stdout, r.stderr))
    return r.stdout


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    with tempfile.TemporaryDirectory(prefix="game-attach-") as tmp:
        tmp = Path(tmp)
        (tmp / "game").mkdir()
        (tmp / "hos.h").write_text(test_game_spawn.HOS_H, encoding="utf-8")
        (tmp / "game" / "sites.h").write_text(SITES_H, encoding="utf-8")
        for name in ("attach.c", "attach.h", "queries.c", "queries.h", "actors.h", "flags.c", "flags.h", "game.h", "state.h"):
            (tmp / "game" / name).write_text((ROOT / "host" / "game" / name).read_text(encoding="utf-8"), encoding="utf-8")
        out = run(a.cc, tmp) + run(a.cc, tmp, {"ATTACH_MEMORY_CASE": "1"})
    sys.stdout.write(out)
    print("PASS: attaching and the query answers: the game's own calls at the child's update, the answers read where the "
          "queries store theirs, nothing while nothing is asked")


if __name__ == "__main__":
    main()
