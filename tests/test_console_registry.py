"""The developer console's core (gpu/vk/console_core.h) and its command table (gpu/vk/console_schema.h), with no game, no GPU and no window.

tests/console_registry_test.c is built and run twice: as C and as C++ (the renderer includes the header as C++). It checks the
tokenizer, the number and argument checks, usage, help, completion, the hint and the status names. The gate's table is checked here, from
the other side: the program prints every combination of door, Debug tools, room state, override and command class, and this file holds
the rules in its own words (who may run what, docs/console.md) and compares each line: the refusal, the reason it gives, and which
reason wins when two apply (Debug tools, then the room, then a Go to friend journey). The command table is also printed as JSON
(help --json), parsed, and compared with the design's table (each row's name, class, needs, journey bit and the live line it replaces).

python -I -B tests/test_console_registry.py [--cc gcc] [--cxx c++] [--source-root OTHER_CHECKOUT]
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
DEBUG_WHY = "the console needs Debug tools: turn it on in the Insert menu's Debug tab"
JOURNEY_WHY = "a Go to friend journey is running and would fight it: wait until it ends"
UI, LIVE, BRIDGE = 0, 1, 2
READ, LOCAL, WORLD = 0, 1, 2
# The table as the design gives it (reports/DevConsole.md, section 4 and 6.1): id -> (name, alias, class, needs, journey, hidden, live line).
# Kept here in its own words, so a row's class, needs or journey bit cannot change without this list saying so.
ROWS = {
    "help": ("help", None, "read", [], False, False, None),
    "pos.set": ("pos", None, "local", ["play"], True, False, "!pos X Y Z"),
    "mark": ("mark", None, "local", ["play"], False, False, "!cheat 2"),
    "return": ("return", None, "local", ["play"], True, False, "!cheat 3"),
    "teleport.go": ("teleport", "tp", "local", ["play"], True, False, "!cheat 1000+INDEX"),
    "age.set": ("age", None, "local", ["play"], False, False, "!cheat 999"),
    "cheat": ("cheat", None, "local", ["play"], False, True, "!cheat N"),
    "bind": ("bind", None, "local", [], False, True, "!bind BUTTON PAD"),
    "prompts": ("prompts", None, "local", [], False, True, "!prompts ROW"),
    "shots": ("shots", None, "local", [], False, True, "!shots MS"),
    "rdoc": ("rdoc", None, "local", [], False, True, "!rdoc [FRAMES]"),
    "dump": ("dump", None, "local", [], False, True, "!dump"),
    "synclog": ("synclog", None, "local", [], False, True, "!synclog"),
    "flasharm": ("flasharm", None, "local", [], False, True, "!flasharm"),
}


def rule(door, debug, room, override, cls, journey, room_why):
    """Who may run what, as docs/console.md says it: ('ok', '-') or ('refused', why). The console needs Debug tools; a world command is
    refused in a room unless the live file or the bridge (never the console) was told HOS_CONSOLE_ROOM=allow; a position writer is
    refused while a Go to friend journey runs, override or not. When two apply the first of these is the reason shown."""
    in_room, on_journey = bool(room & 1), bool(room & 2)
    if door == UI and not debug:
        return "refused", DEBUG_WHY
    if cls == WORLD and in_room and not (override and door != UI):
        return "refused", room_why
    if journey and on_journey:
        return "refused", JOURNEY_WHY
    return "ok", "-"


def compile_run(cc, sources, exe, extra, root, cwd):
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    cmd = [cc, "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-I" + str(root)] + extra + sources + ["-o", str(exe)]
    subprocess.run(cmd, check=True, cwd=cwd, creationflags=flags)


def run(exe, *args, check=True):
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    r = subprocess.run([str(exe)] + list(args), capture_output=True, text=True, timeout=600, creationflags=flags)
    if check and r.returncode:
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr)
        raise SystemExit("FAIL: %s %s exited %d" % (Path(exe).name, " ".join(args), r.returncode))
    return r


def schema_strings(root):
    text = (root / "gpu/vk/console_schema.h").read_text(encoding="utf-8")
    return {name: re.search(r'#define CON_WHY_%s "([^"]+)"' % name, text).group(1) for name in ("TIME", "SAVE", "LOAD", "ACTORS")}, text


def check_core_gate(lines, why):
    seen = 0
    for line in lines:
        if not line.startswith("gate "):
            continue
        _, door, debug, room, over, cls, journey, status, *reason = line.split(" ")
        door, debug, room, over, cls, journey = int(door), int(debug), int(room), int(over), int(cls), int(journey)
        want = rule(door, debug, room, over, cls, journey, "THE-ROOM-WHY")
        got = (status, " ".join(reason))
        if got != want:
            raise SystemExit("FAIL: the gate for door %d, Debug tools %d, room %d, override %d, class %d, journey %d is %r, the rules say %r" % (
                door, debug, room, over, cls, journey, got, want))
        seen += 1
    if seen != 3 * 2 * 4 * 2 * 3 * 2:
        raise SystemExit("FAIL: the gate's table has %d lines, not every combination" % seen)
    return seen


def check_json(rows, schema_text):
    ids = [r["id"] for r in rows]
    if len(set(ids)) != len(ids):
        raise SystemExit("FAIL: a row id repeats")
    if sorted(ids) != sorted(ROWS):
        raise SystemExit("FAIL: the table's rows %s are not the rows this check knows %s" % (sorted(set(ids) ^ set(ROWS)), "(add each new row to ROWS)"))
    for r in rows:
        want = ROWS[r["id"]]
        got = (r["name"], r["alias"], r["class"], r["needs"], r["journey"], r["hidden"], r["legacy"])
        if got != want:
            raise SystemExit("FAIL: row %s is %r, the design says %r" % (r["id"], got, want))
    # a name repeats only through forms: rows of one name stay together and differ in their arguments
    for i, r in enumerate(rows):
        for other in rows[i + 1:]:
            if r["name"] == other["name"] and r["args"] == other["args"]:
                raise SystemExit("FAIL: %s and %s are one form twice" % (r["id"], other["id"]))
            if other["alias"] and other["alias"] == r["name"] and other["name"] != r["name"]:
                raise SystemExit("FAIL: the alias %s is another command's name" % other["alias"])
    for r in rows:
        if r["class"] == "world" and not r["room_why"]:
            raise SystemExit("FAIL: the world command %s has no room reason" % r["id"])
        if r["class"] != "world" and r["room_why"]:
            raise SystemExit("FAIL: %s is not a world command and names a room reason" % r["id"])
        if r["usage"].split()[0] != r["name"]:
            raise SystemExit("FAIL: the usage of %s does not start with its name" % r["id"])
        for a in r["args"]:
            if a["kind"] == "choice" and not a["choices"]:
                raise SystemExit("FAIL: a choice of %s has no choices" % r["id"])
        # (the source's own text names every row: the JSON is the table, not something else)
        if '"%s"' % r["id"] not in schema_text:
            raise SystemExit("FAIL: row %s is not in console_schema.h" % r["id"])
    print("PASS: help --json: %d rows, one table" % len(rows))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--cxx", default="c++")
    p.add_argument("--source-root", type=Path, default=ROOT, help="build and read this checkout's registry (the mutation runs use a copy)")
    a = p.parse_args()
    root = a.source_root.resolve()
    why, schema_text = schema_strings(root)
    with tempfile.TemporaryDirectory(prefix="console-registry-") as tmp:
        tmp = Path(tmp)
        core_c, core_cxx = tmp / "core_c", tmp / "core_cxx"
        compile_run(a.cc, [str(ROOT / "tests/console_registry_test.c")], core_c, ["-std=c11"], root, tmp)
        r = run(core_c)
        sys.stdout.write(r.stdout)
        compile_run(a.cxx, [str(ROOT / "tests/console_registry_test.c")], core_cxx, ["-std=c++17", "-x", "c++"], root, tmp)   # (the renderer's: C++)
        r = run(core_cxx)
        print("PASS: the core as C++ (%d cases)" % r.stdout.count("PASS:"))
        print("PASS: the gate, core: %d combinations match the rules" % check_core_gate(run(core_c, "gate").stdout.splitlines(), why))
        rows = json.loads(run(core_c, "json").stdout)["commands"]
        check_json(rows, schema_text)


if __name__ == "__main__":
    main()
