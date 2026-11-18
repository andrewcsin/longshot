"""The developer console's registry: its core (gpu/vk/console_core.h, console_schema.h), its host side (host/console.c) and the game
side's request mapping (host/oot_console.c), with no game, no GPU and no window.

Two C programs are built and run: tests/console_registry_test.c (the tokenizer, the number and argument checks, usage, help,
completion, the hint, status names; compiled as C and as C++, the renderer includes the header as C++) and tests/console_host_test.c
(host/console.c and host/oot_console.c as the host builds them, with the host calls replaced: every command and the request it
queues, tickets and their answers, the queue's order, bound, withdrawal after 10 s and 30 s of kept answers, one log line per line a
door sent, the old "!pos" refusal line, the room gate and its environment override, and every Debug tab action number from -50 past
the Inventory page's last as the request it decodes to and the action number the game's update runs).

The gate's table is checked here, from the other side: both programs print every combination of door, Debug tools, room state,
override and command class (the host's one per command of the table, and per number a "!cheat" can stand for), and this file holds the rules
in its own words (who may run what, docs/dev/reference/console.md) and compares each line: the refusal, and the reason it gives, and which
reason wins when two apply (Debug tools, then the room, then a Go to friend journey).

The command table is also printed as JSON (help --json), parsed, and compared with the source text of console_schema.h: every
row's name, class and arguments, the room reasons, and that the table's names never repeat but through forms of one command.

Source text checks: the live file's reader holds no command names (the registry parses them), nothing but the registry feeds Link's
update from the live file (the old integer and the "!pos" handoff are gone), HOS_CONSOLE_ROOM is read from the environment only,
and every new host file is in a place the build picks up.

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
# the commands whose handler hands Link's update a request (the rest answer at once)
QUEUES = {"pos.set", "mark", "return", "teleport.go", "age.set", "time.set", "give", "take", "cheat"}
# what a "!cheat" number stands for: (class, journey, which reason), by the numbers the old reader took
CHEAT_CLASSES = {2: (LOCAL, 0, None), 3: (LOCAL, 1, None), 100: (WORLD, 0, "TIME"), 123: (WORLD, 0, "TIME"), 200: (WORLD, 0, "SAVE"),
                 220: (WORLD, 0, "SAVE"), 999: (LOCAL, 0, None), 1000: (LOCAL, 1, None), 1004: (LOCAL, 1, None), 3000: (WORLD, 0, "SAVE"),
                 3064: (WORLD, 0, "SAVE")}


# The table as the design gives it (reports/DevConsole.md, section 4 and 6.1): id -> (name, alias, class, needs, journey, hidden, live line).
# Kept here in its own words, so a row's class, needs or journey bit cannot change without this list saying so.
ROWS = {
    "help": ("help", None, "read", [], False, False, None),
    "status": ("status", None, "read", [], False, False, None),
    "pos.get": ("pos", None, "read", [], False, False, None),
    "pos.set": ("pos", None, "local", ["play"], True, False, "!pos X Y Z"),
    "mark": ("mark", None, "local", ["play"], False, False, "!cheat 2"),
    "return": ("return", None, "local", ["play"], True, False, "!cheat 3"),
    "teleport.list": ("teleport", "tp", "read", [], False, False, None),
    "teleport.go": ("teleport", "tp", "local", ["play"], True, False, "!cheat 1000+INDEX"),
    "age.get": ("age", None, "read", [], False, False, None),
    "age.set": ("age", None, "local", ["play"], False, False, "!cheat 999"),
    "time.get": ("time", None, "read", [], False, False, None),
    "time.set": ("time", None, "world", ["play"], False, False, "!cheat 100+HOUR"),
    "give": ("give", None, "world", ["play", "save"], False, False, "!cheat 3000+ITEM*256+64+N"),
    "take": ("take", None, "world", ["play", "save"], False, False, "!cheat 3000+ITEM*256+64-N"),
    "items": ("items", None, "read", [], False, False, None),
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
    """Who may run what, as docs/dev/reference/console.md says it: ('ok', '-') or ('refused', why). The console needs Debug tools; a world command is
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


def check_host_gate(lines, rows, why):
    by_id = {r["id"]: r for r in rows}
    seen, kinds = 0, set()
    for line in lines:
        if not line.startswith("host-gate "):
            continue
        row_id, text, combo, status, reason = [x.strip() for x in line[len("host-gate "):].split(" | ")]
        door, debug, room, over = map(int, combo.split())
        words = text.split()
        row = by_id[row_id]
        if row_id == "cheat":
            cls, journey, which = CHEAT_CLASSES[int(words[1])]
            room_why = why[which] if which else None
        else:
            cls, journey, room_why = {"read": READ, "local": LOCAL, "world": WORLD}[row["class"]], int(row["journey"]), row["room_why"]
        verdict, reason_want = rule(door, debug, room, over, cls, journey, room_why)
        want = ("pending" if row_id in QUEUES else "ok", "-") if verdict == "ok" else ("refused", reason_want)
        if (status, reason) != want:
            raise SystemExit("FAIL: %r (%s) through door %d, Debug tools %d, room %d, override %d is %r, the rules say %r" % (
                text, row_id, door, debug, room, over, (status, reason), want))
        seen += 1
        kinds.add(text)
    if len(kinds) != len(by_id) - 1 + len(CHEAT_CLASSES):
        raise SystemExit("FAIL: the gate's table covers %d lines of commands, not every row and every number" % len(kinds))
    return seen, len(kinds)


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


def check_sources(root):
    hid = (root / "host/nn_hid.c").read_text(encoding="utf-8")
    main = (root / "host/hos_main.c").read_text(encoding="utf-8")
    console = (root / "host/console.c").read_text(encoding="utf-8")
    start = hid.index("static void live_input(void) {")
    live = hid[start:hid.index("\n}\n", start)]
    for name in ('"!cheat', '"!pos', '"!dump', '"!synclog', '"!shots', '"!rdoc', '"!flasharm', '"!bind', '"!prompts', "atoi(", "sscanf("):
        if name in live:
            raise SystemExit("FAIL: the live reader still compares or parses %s itself: the registry does" % name)
    if "hos_console_live(line)" not in live:
        raise SystemExit("FAIL: the live reader does not hand its \"!\" lines to the registry")
    for gone in ("hos_oot_live_action", "hos_oot_pos_ask", "oot_pos_take", "is_pos_command", "parse_pos"):
        if gone in hid or gone in main:
            raise SystemExit("FAIL: %s is still in host/nn_hid.c or host/hos_main.c: the registry's queue is the one way" % gone)
    if "hos_console_take(&request)" not in main or "hos_oot_console_action(&request, &typed)" not in main:
        raise SystemExit("FAIL: Link's update does not take its requests from the registry")
    if main.count("hos_console_take(") != 1:
        raise SystemExit("FAIL: more than one place takes from the registry's queue")
    # (give and take look at the registry's own copy of what Link has: the Vulkan back end's rx_option answers 0 for the Inventory page's ids, so the menu's copy cannot be read back)
    refresh = main[main.index("static void oot_inventory_refresh("):]
    refresh = refresh[:refresh.index("\n}\n")]
    if "rx_option_set(OOT_CHEAT_ITEM_BASE + (int)i, count);\n        hos_oot_console_item_note((int)i, count);" not in refresh:
        raise SystemExit("FAIL: oot_inventory_refresh does not publish each item's count to the registry (hos_oot_console_item_note) beside the menu's: give and take read it there")
    if "rx_option(" in console or "hos_oot_console_item(item)" not in console:
        raise SystemExit("FAIL: host/console.c's give and take do not read hos_oot_console_item (rx_option cannot give the Inventory page's counts back)")
    # (every request is answered where it ends: an answer for each return of the update after the take)
    update = main[main.index("static void oot_update_player_cheats("):]
    update = update[:update.index("\n}\n")]
    for needed in ("con_answer(&con_ticket, edited,", "marked %.2f", "returned to %.2f", "no mark for this player controller",
                   "Link has no player controller yet", "the clock is set to", "teleport sent to", "age switch sent", "oot_console_sample(c, actor, now);"):
        if needed not in update:
            raise SystemExit("FAIL: Link's update does not answer a request with %r" % needed)
    # the environment only
    allowed = main[main.index("static int env_line_allowed("):main.index("static void load_longshot_env(")]
    if '"HOS_CONSOLE_ROOM"' not in allowed:
        raise SystemExit("FAIL: longshot_env.txt can set HOS_CONSOLE_ROOM (a file players pass around must not lift the room gate)")
    if console.count('getenv("HOS_CONSOLE_ROOM")') != 1:
        raise SystemExit("FAIL: host/console.c does not read HOS_CONSOLE_ROOM in exactly one place")
    for folder in ("host", "gpu/vk"):   # (no other source reads it: one function decides, and it asks the environment)
        for path in sorted((root / folder).rglob("*")):
            if path.suffix in (".c", ".cpp", ".h") and "eden" not in path.parts and path.name not in ("console.c", "hos_main.c", "console.h", "console_core.h"):
                if "HOS_CONSOLE_ROOM" in path.read_text(encoding="utf-8", errors="replace"):
                    raise SystemExit("FAIL: %s mentions HOS_CONSOLE_ROOM: only host/console.c reads it" % path.relative_to(root))
    dev = (root / "docs/development.md").read_text(encoding="utf-8")
    if "HOS_CONSOLE_ROOM" not in dev or "`HOS_CONSOLE_ROOM=allow`" not in dev:
        raise SystemExit("FAIL: docs/development.md does not list HOS_CONSOLE_ROOM=allow")
    # (host files are all compiled by nx2/build.py's listing of host/*.c)
    build = (root / "nx2/build.py").read_text(encoding="utf-8")
    if 'f.endswith(".c")' not in build:
        raise SystemExit("FAIL: nx2/build.py no longer compiles every host/*.c: host/console.c and host/oot_console.c would not be built")
    print("PASS: sources: the live reader holds no command names, one queue feeds Link's update, the room override is environment only")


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
        # the host side: console.c and oot_console.c as the host builds them (oot_console.c's room stub renamed: the fixture's is the room)
        oot = tmp / "oot_console.o"
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-I" + str(root), "-c",
                        str(root / "host/oot_console.c"), "-Dhos_console_room=oot_room_stub", "-o", str(oot)], check=True)
        host = tmp / "host"
        compile_run(a.cc, [str(ROOT / "tests/console_host_test.c"), str(root / "host/console.c"), str(oot)], host, ["-std=gnu11", "-pthread"], root, tmp)
        r = run(host)
        sys.stdout.write(r.stdout)
        seen, kinds = check_host_gate(run(host, "gate").stdout.splitlines(), rows, why)
        print("PASS: the gate, host: %d lines (%d commands and numbers x 3 doors x Debug tools x 4 room states x override) match the rules" % (seen, kinds))
    check_sources(root)


if __name__ == "__main__":
    main()
