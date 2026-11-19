#!/usr/bin/env python3
"""The generated co-op players' resource size table through the loader's merge of size tables (host/mods.c: fit_sizes, the game's table, the
prompts', every enabled mod's and, while the set can be used, the generated one), on made-up tables and files, no game data.

The generated ActorInfo and GameActorInfo are larger than the game's, and the game drops a file larger than its entry in the table, so the
generated table's entries must reach the table that is served whatever the mods are: with no mod (the merge runs for the generated table
alone), beside a mod's table (a randomizer seed's, each entry the largest), and not at all, together with the generated files, when a mod
replaces another of them (the set is used whole or not at all) or co-op is off. It builds the fixture of tests/test_mods_size_table.py
(host/mods.c, prompts.c, texts.c over the POSIX file calls) and reads what it serves."""
import argparse
import importlib.util
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
_spec = importlib.util.spec_from_file_location("mods_size_table", ROOT / "tests/test_mods_size_table.py")
T = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(T)
check, frame, unframe, table_entries = T.check, T.frame, T.unframe, T.table_entries
TABLE, FONT = T.TABLE, T.FONT


def make_case(exe, tmp):
    def case(name, mods, generated=True, coop=True, opens=None):
        """a game folder with the prompts' table (T.OURS) and font, the game's table (T.GAME), mods {folder: {path: bytes}} and, when
        generated, the generated co-op players' files beside it (coop-players/romfs; their names are in the RomFS too, the loader's
        sources); coop: HOS_COOP=1. The fixture opens each path: {path: what was served}, the served size table's entries, the log"""
        top = tmp / name
        game = top / "game"
        (game / "prompts/xbox").mkdir(parents=True)
        (game / "longshot_options.ini").write_text("button_prompts=2\n")
        (game / "romfs" / TABLE).parent.mkdir(parents=True)
        (game / "romfs" / TABLE).write_bytes(frame(T.restbl(*T.GAME)))
        (game / "prompts/External.bfotf").write_bytes(struct.pack("<I", 0x18029A7F) + bytes(28))
        (game / "prompts/rsizetable.zs").write_bytes(frame(T.OURS))
        if generated:
            for rel in T.generated_names():
                if rel != TABLE:
                    (game / "romfs" / rel).parent.mkdir(parents=True, exist_ok=True)
                    (game / "romfs" / rel).write_bytes(b"the game's " + rel.encode())
                (game / "coop-players/romfs" / rel).parent.mkdir(parents=True, exist_ok=True)
                (game / "coop-players/romfs" / rel).write_bytes(frame(T.GENERATED) if rel == TABLE else b"generated " + rel.encode())
        (top / "mods").mkdir()
        for folder, files in mods.items():
            for rel, data in files.items():
                (top / "mods" / folder / "romfs" / rel).parent.mkdir(parents=True, exist_ok=True)
                (top / "mods" / folder / "romfs" / rel).write_bytes(data)
        env = dict(os.environ, TEST_GAME_EXE=str(game / "longshot"), HOS_MODS=str(top / "mods"), TEST_ROMFS=str(game / "romfs"))
        for key in ("HOS_COOP", "HOS_COOP_PLAYERS", "HOS_COOP_PLAYERS_ANIM"):
            env.pop(key, None)
        if coop:
            env["HOS_COOP"] = "1"
        out = subprocess.run([str(exe), *(opens or (TABLE, FONT))], env=env, check=True, capture_output=True, text=True, timeout=60).stdout
        served = {}
        for line in out.splitlines():
            if line.startswith("open "):
                rel, _, what = line[5:].partition(": ")
                what = what.replace("\\", "/")
                served[rel] = what if what == "(the game's)" else os.path.relpath(what, top).replace("\\", "/")
        entries = None
        if served.get(TABLE, "").endswith("rsizetable.zs") and served[TABLE] != "game/prompts/rsizetable.zs":
            entries = table_entries(unframe((top / served[TABLE]).read_bytes()))[1:]
        return served, entries, out
    return case


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    if os.name == "nt" or sys.platform == "darwin":
        print("SKIP: the loader's files over folders run on Linux (host/posix's file calls)")
        return
    with tempfile.TemporaryDirectory(prefix="coop-sizes-merge-") as tmp:
        tmp = Path(tmp)
        exe = T.build_fixture(a.cc, tmp / "fixture", ROOT / "host")
        case = make_case(exe, tmp)
        gen = [g for g in T.generated_names() if g != TABLE]
        whole = lambda served: all(served.get(g) == "game/coop-players/romfs/" + g for g in gen)
        left_out = lambda served, kept=(): all(served.get(g) == "(the game's)" for g in gen if g not in kept)
        # the keys: 0x10 the game's 100 (the generated 1000), 0x20 200 (generated 2000, the seed's 3000), 0x30 300 (the prompts' 900),
        # 0x40 400 (the seed's 450), 0x50 only the seed's 500, 0x60 only the generated one's 777, Collide/B 60 (generated 600)
        hashed_gen = {0x10: 1000, 0x20: 2000, 0x30: 900, 0x40: 400, 0x60: 777}
        # co-op on, no mod: the merge runs for the generated table alone, and the served table has its entries (and the prompts')
        served, entries, log = case("none", {}, opens=(TABLE, FONT, *gen))
        check(entries is not None, "co-op, no mod: the size table is not the merged one: %s\n%s" % (served, log))
        hashed, named = entries
        check(all(hashed.get(k) == v for k, v in hashed_gen.items()) and named.get("Collide/B") == 600,
              "co-op, no mod: the generated entries are not in the served table: %s %s" % (hashed, named))
        check(whole(served), "co-op, no mod: the generated files are not served whole: %s" % served)
        check("locally built animation assets loaded" in log, "co-op, no mod: its log:\n" + log)
        # co-op on, a seed with a table: each entry the largest of the game's, the prompts', the seed's and the generated one's
        for i, opens in enumerate(((TABLE, FONT, *gen), (FONT, *gen, TABLE))):
            served, entries, log = case("seed-%d" % i, {"seed": {TABLE: frame(T.SEED)}}, opens=opens)
            check(entries is not None, "co-op, a seed: the size table is not the merged one: %s\n%s" % (served, log))
            hashed, named = entries
            check((hashed.get(0x10), hashed.get(0x20), hashed.get(0x30), hashed.get(0x40), hashed.get(0x50), hashed.get(0x60), named.get("Collide/B"))
                  == (1000, 3000, 900, 450, 500, 777, 600),
                  "co-op, a seed: not each entry's largest: %s %s\n%s" % (hashed, named, log))
            check(whole(served), "co-op, a seed: the generated files are not served whole: %s" % served)
        # a mod's table that is not a size table is left out of the merge: the generated one still goes in, the set stays whole
        served, entries, log = case("bad", {"bad": {TABLE: frame(b"NOT A TABLE" * 4)}}, opens=(TABLE, FONT, *gen))
        check(entries is not None and entries[0].get(0x10) == 1000 and whole(served),
              "co-op, a mod table that cannot be read: %s\n%s" % (served, log))
        check("is not a resource size table: left out" in log, "co-op, a mod table that cannot be read: its log:\n" + log)
        # a mod that replaces another of the generated files: the set is left out whole, its table is not merged, the mod's file is served
        actor = next(g for g in gen if g.startswith("RSDB/ActorInfo"))
        served, entries, log = case("actor-info", {"seed": {TABLE: frame(T.SEED), actor: b"a mod's own ActorInfo"}}, opens=(TABLE, FONT, *gen))
        check(served[actor] == "mods/seed/romfs/" + actor and left_out(served, (actor,)),
              "co-op, a mod with its own ActorInfo: the rest of the set is served: %s" % served)
        check(entries is not None and entries[0].get(0x10) == 100 and 0x60 not in entries[0] and entries[1].get("Collide/B") == 70
              and "animation assets disabled: a mod replaces" in log,
              "co-op, a mod with its own ActorInfo: the generated entries went into the table: %s\n%s" % (entries, log))
        # co-op off at start: nothing indexed, no generated file, no generated entry
        served, entries, log = case("off", {"seed": {TABLE: frame(T.SEED)}}, coop=False, opens=(TABLE, FONT, *gen))
        check(left_out(served) and "coop: players" not in log and entries is not None and 0x60 not in entries[0] and entries[0].get(0x10) == 100,
              "co-op off: %s %s\n%s" % (served, entries, log))
    print("ok: the generated co-op players' size table through the loader's merge: no mod, a seed in both orders of opening, a table that "
          "cannot be read, a mod with its own ActorInfo, co-op off")


if __name__ == "__main__":
    main()
