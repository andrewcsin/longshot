"""The line between the generic Switch emulation (host/, gpu/) and the game (game/), in the source, without a game.

- host/ and gpu/ include nothing of game/ but game/game.h (what the game gives them) and game/options.h (its option ids);
- game/ includes nothing of host/ or gpu/ but host/game_host.h (what the host gives the game) and the lift's runtime
  (a64.h, gen/rt: Ctx, the guest's registers and memory);
- no file of host/ or gpu/ names an Ocarina of Time symbol (an identifier oot_* or hos_oot_*) outside its comments and
  strings: the game's hooks have generic names in game/game.h.

An include is followed as the build finds it (builder/crates/build-compile's plan): the file's own folder, then the host's
-I host, then the lift's runtime; a renderer file's from its own folder. Then the check is run over the tree with an
`#include "../game/oot_sprint.h"` planted in host/nn_hid.c, and over one with an oot_ symbol planted in it, and must fail
on each: a check that passes everything is no check. Standard library only.

python -I -B tests/test_game_boundary.py
"""
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCES = (".c", ".cc", ".cpp", ".h", ".hh", ".hpp", ".inc", ".inl", ".def")
# (third-party code the renderer compiles: not Longshot's, and none of it is the game's)
NOT_OURS = ("gpu/vk/eden/", "gpu/vk/sirit/", "third_party/")
GAME_FOR_THE_HOST = {"game/game.h", "game/options.h"}
HOST_FOR_THE_GAME = {"host/game_host.h"}
RUNTIME = {"a64.h", "a64_config.h"}   # (gen/rt: the lift's runtime headers, builder/rt in the repository)
INCLUDE = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.M)
OOT = re.compile(r"\b(?:hos_)?oot_\w+")


def strip(text):
    """The C or C++ text without its comments and its string and character literals (lines kept)"""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("\n" * text.count("\n", i, j))
            i = j
        elif text.startswith("//", i):
            j = text.find("\n", i)
            i = n if j < 0 else j
        elif c in "\"'":
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            out.append(c + c)
            i = j + 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def files(tree, top):
    for dirpath, _, names in os.walk(tree / top):
        for name in sorted(names):
            p = Path(dirpath, name)
            rel = p.relative_to(tree).as_posix()
            if name.endswith(SOURCES) and not rel.startswith(NOT_OURS) and "/third_party/" not in rel:
                yield rel


def resolve(tree, rel, inc):
    """Where #include "inc" of the file rel is found, as a path from the tree's root, or None (a system or generated header)"""
    here = Path(rel).parent
    for base in (here, Path("host")) if rel.startswith(("host/", "game/")) else (here,):
        cand = os.path.normpath((base / inc).as_posix()).replace(os.sep, "/")
        if (tree / cand).is_file():
            return cand
    # (a path spelled into another top folder, there or not: where it points)
    spelled = os.path.normpath((here / inc).as_posix()).replace(os.sep, "/")
    return spelled if spelled.split("/")[0] in ("host", "game", "gpu") and spelled.split("/")[0] != rel.split("/")[0] else None


SEEN = {"files": 0, "includes": 0}


def problems(tree, read):
    """Every crossing of the line in the tree (read(rel) gives a file's text)"""
    out = []
    SEEN.update(files=0, includes=0)
    for top in ("host", "gpu"):
        for rel in files(tree, top):
            text = read(rel)
            SEEN["files"] += 1
            for inc in INCLUDE.findall(text):
                SEEN["includes"] += 1
                to = resolve(tree, rel, inc)
                if to and to.startswith("game/") and to not in GAME_FOR_THE_HOST:
                    out.append('%s includes %s: the host and the renderer reach the game through game/game.h' % (rel, to))
            for name in sorted(set(OOT.findall(strip(text)))):
                out.append("%s names %s: a generic file names the game's hooks by game/game.h's names" % (rel, name))
    for rel in files(tree, "game"):
        SEEN["files"] += 1
        for inc in INCLUDE.findall(read(rel)):
            SEEN["includes"] += 1
            to = resolve(tree, rel, inc)
            if to is None:
                if inc not in RUNTIME:
                    out.append('%s includes "%s", which is neither the game\'s nor host/game_host.h' % (rel, inc))
            elif not to.startswith("game/") and to not in HOST_FOR_THE_GAME:
                out.append("%s includes %s: the game reaches the host through host/game_host.h" % (rel, to))
    return out


def main():
    def read(rel):
        return (ROOT / rel).read_text(encoding="utf-8", errors="replace")

    found = problems(ROOT, read)
    if SEEN["files"] < 100 or SEEN["includes"] < 500:
        raise SystemExit("FAIL: only %(files)d files and %(includes)d includes read: the check reads the wrong tree" % SEEN)
    if found:
        raise SystemExit("FAIL: the game's line is crossed:\n  " + "\n  ".join(found))
    print("PASS: host/ and gpu/ reach game/ through game.h and options.h, game/ the host through game_host.h, "
          "and no generic file names an oot_ symbol (%(files)d files, %(includes)d includes)" % SEEN)

    # (the check must see a crossing: one planted include and one planted name, in memory, each alone)
    planted = {
        "an include of a game header": '#include "../game/oot_sprint.h"\n',
        "an oot_ name": "int oot_planted(void);\n",
    }
    for what, line in planted.items():
        def read_planted(rel, line=line):
            return line + read(rel) if rel == "host/nn_hid.c" else read(rel)
        if not [p for p in problems(ROOT, read_planted) if p.startswith("host/nn_hid.c")]:
            raise SystemExit("FAIL: %s planted in host/nn_hid.c is not seen" % what)
    print("PASS: a game header's include and an oot_ name planted in host/nn_hid.c are each seen")


if __name__ == "__main__":
    main()
