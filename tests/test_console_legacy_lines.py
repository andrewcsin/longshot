"""Every "!" line of the live input file (HOS_INPUT_LIVE) and what it does: the golden table.

The live file's reader (host/nn_hid.c live_input) is cut out of the source and run against a file of lines with every effect
spied (tests/console_legacy_lines_test.c): the renderer's calls (!dump !shots !rdoc !flasharm), the Controls page's (!bind), the
prompts row (!prompts), the NVN sync log (!synclog), and what Link's update would take from the request the reader left for it
(!cheat <n>, !pos X Y Z). The effects are written in words (mark, return, time 22, teleport 3, pouch 1 -10, inventory 30 200,
pos 1 2 3...): the Debug tab's action table is written out once, in the fixture, so the same table of lines checks every reader
that is ever put behind this file. Each line's log line, "hid: live command at N.0 s: <line>", and the refusal line of a
"!pos" with the wrong numbers are compared too.

The table is the behaviour of the reader as it was before the command registry: this check passed there first. With the registry
behind the file (host/console.c) the same table runs against it, and every line does what it did, except the lines of
DIFFERENCES below, which change on purpose and say why: a command's name is the whole word (no prefix), case does not matter, a
number that is not a whole number or is followed by more is refused instead of read as far as it goes (atoi), and the lines of one
poll all run in order instead of the last winning.

python -I -B tests/test_console_legacy_lines.py [--cc gcc] [--show] [--source-root OTHER_CHECKOUT] [--reader FILE]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
REFUSAL = "LOG hid: !pos takes exactly X Y Z (three finite numbers, metres): line ignored"


def hid_log(k, text):
    return "LOG hid: live command at %d.0 s: %s" % (k, text)


def effects(*words):
    return ["EFFECT " + w for w in words]


class Case:
    """One poll: raw is what was appended to the file (one or more complete lines); the expected lines follow the case's marker.
    imm: effects the reader has itself; drained: what Link's update does after it; refusal: the "!pos" refusal line comes first.
    A poll of several lines is built with multi(): each line's own effects and log lines in order, then what Link's update does"""
    def __init__(self, raw, imm=(), drained=(), refusal=False, parts=None):
        self.raw, self.imm, self.drained, self.refusal, self.parts = raw, tuple(imm), tuple(drained), refusal, parts

    def expected(self, k, registry=False):
        change = DIFFERENCES.get(self.raw, {}) if registry else {}
        out = []
        for part in self.parts or [self]:
            change_part = DIFFERENCES.get(part.raw, {}) if registry and self.parts else {}
            if change_part.get("refusal", part.refusal):
                out.append(REFUSAL)
            if not self.parts:
                out += effects(*change.get("imm", part.imm))
            else:
                out += effects(*part.imm)
            out.append(hid_log(k, part.raw[:-1]))
        if not self.parts and change.get("refusal", False) and not self.refusal:
            out.insert(0, REFUSAL)
        return out + effects(*change.get("drained", self.drained))


def multi(*parts, drained=()):
    return Case("".join(part.raw for part in parts), drained=drained, parts=list(parts))


def one(line, imm=(), drained=(), refusal=False):
    return Case(line, imm, drained, refusal)


def table():
    c = []
    # the renderer's, the host's own and the diagnostics (a name that only starts the same still did the command: a prefix)
    c += [one("!dump\n", ["dump"]), one("!dump 1\n", ["dump"]), one("!dump\r\n", ["dump"]), one("!dumpfoo\n", ["dump"])]
    c += [one("!synclog\n", drained=["synclog"]), one("!synclogging\n", drained=["synclog"])]
    c += [one("!shots 500\n", ["shots 500"]), one("!shots 0\n", ["shots 0"]), one("!shots 100000\n", ["shots 100000"]),
          one("!shots -5\n", ["shots -5"]), one("!shots 12abc\n", ["shots 12"]), one("!shots abc\n", ["shots 0"]),
          one("!shots\n"), one("!shots500\n")]
    c += [one("!rdoc\n", ["rdoc 0"]), one("!rdoc 3\n", ["rdoc 3"]), one("!rdoc 12\n", ["rdoc 12"]), one("!rdoc3\n", ["rdoc 3"]),
          one("!rdoc x\n", ["rdoc 0"])]
    c += [one("!flasharm\n", ["flasharm"]), one("!flasharmed\n", ["flasharm"])]
    # the Controls page's binding of a Switch button (0..15) to a pad input, and the prompts row
    c += [one("!bind 3 7\n", ["bind 0 3 0 7"]), one("!bind 0 0\n", ["bind 0 0 0 0"]), one("!bind 15 -1\n", ["bind 0 15 0 -1"]),
          one("!bind 16 7\n"), one("!bind -1 5\n"), one("!bind 3\n"), one("!bind\n"), one("!bind a b\n"), one("!bind 3 7 9\n", ["bind 0 3 0 7"])]
    c += [one("!prompts 2\n", drained=["prompts 2"]), one("!prompts 0\n", drained=["prompts 0"]),
          one("!prompts -1\n", drained=["prompts -1"]), one("!prompts 1 2\n", drained=["prompts 1"]), one("!prompts\n"),
          one("!prompts x\n", drained=["prompts 0"])]
    # the Debug tab's actions: one number a line (a line stores the number; Link's update takes it)
    c += [one("!cheat 2\n", drained=["mark"]), one("!cheat 3\n", drained=["return"]), one("!cheat 3\r\n", drained=["return"]),
          one("!cheat 3 \n", drained=["return"]), one("!cheat  122\n", drained=["time 22"])]
    c += [one("!cheat %d\n" % n, drained=["time %d" % (n - 100)]) for n in (100, 101, 112, 122, 123)]
    c += [one("!cheat %d\n" % n) for n in (0, 1, 4, 99, 124, 150, 199, 210, 221, 231, 360, 500, 998, -5, -122)]
    # the pouch's five items and their deltas -10..10 (200 + item * 32 + delta + 10); delta 0 and 11..21 are no row
    c += [one("!cheat %d\n" % (200 + i * 32 + d + 10), drained=["pouch %d %d" % (i, d)]) for i in (0, 4) for d in (-10, -1, 1, 10)]
    c += [one("!cheat %d\n" % (200 + i * 32 + 10)) for i in (0, 4)] + [one("!cheat %d\n" % (200 + 21))]
    c += [one("!cheat 999\n", drained=["age toggle"])]
    c += [one("!cheat %d\n" % (1000 + i), drained=["teleport %d" % i]) for i in (0, 1, 19, 50, 999, 1999)]
    # the Inventory page: 3000 + item * 256 + op (op 0..127 adds op - 64, 200 unlocks or relocks)
    c += [one("!cheat %d\n" % (3000 + i * 256 + op), drained=["inventory %d %d" % (i, op)])
          for i, op in ((0, 0), (0, 64), (0, 65), (3, 127), (3, 200), (30, 200), (30, 63))]
    c += [one("!cheat 10880\n", drained=["inventory 30 200"])]
    c += [one("!cheat\n"), one("!cheat5\n"), one("!cheat abc\n"), one("!cheat 3x\n", drained=["return"]), one("!cheat 122x\n", drained=["time 22"]),
          one("!cheat\t3\n"), one("!cheat 3 4\n", drained=["return"])]
    # "!pos X Y Z": exactly three finite numbers, metres
    c += [one("!pos 1.5 2 -3.25\n", drained=["pos 1.5 2 -3.25"]), one("!pos   7\t8   9  \r\n", drained=["pos 7 8 9"]),
          one("!pos\t-12.5 0.25 4096\n", drained=["pos -12.5 0.25 4096"]), one("!pos 1e2 -2.5E1 0\n", drained=["pos 100 -25 0"]),
          one("!pos .5 5. +1\n", drained=["pos 0.5 5 1"]), one("!pos 0 0 0\n", drained=["pos 0 0 0"])]
    for line in ("!pos\n", "!pos 1\n", "!pos 1 2\n", "!pos 1 2 3 4\n", "!pos 1 2 3 4 5\n", "!pos 1 2 3 4 5 6\n", "!pos 1 2 3 4 5 6 7\n",
                 "!pos nan 1 2\n", "!pos 1 inf 2\n", "!pos 1 2 -inf\n", "!pos 1e999 0 0\n", "!pos a b c\n", "!pos 1 2 x\n",
                 "!pos 1 2 3 x\n", "!pos 1 2 3x\n", "!pos 1 2 3,4\n", "!pos 1;2 3 4\n", "!pos 1-2 3\n", "!pos 4 5.5.5\n", "!pos 1e 2 3\n"):
        c.append(one(line, refusal=True))
    c += [one("!posx 1 2 3\n"), one("!position 1 2 3\n"), one("!pos1 2 3\n"), one("!place 1 2 3\n")]
    c += [one("!pos 0x10 0 0\n", drained=["pos 16 0 0"])]
    # names no row has, empty and shouted ones
    c += [one("!foo\n"), one("!\n"), one("!!\n"), one("!help\n"), one("!DUMP\n"), one("!Cheat 3\n"), one("!status\n"), one("!teleport 3\n")]
    # several lines in one poll
    c += [multi(one("!cheat 122\n"), one("!cheat 3\n"), drained=["return"]),
          multi(one("!pos 1 2 3\n"), one("!pos 4 5 6\n"), drained=["pos 4 5 6"]),
          multi(one("!pos 1 2 3\n"), one("!cheat 2\n"), drained=["mark", "pos 1 2 3"]),
          multi(one("!cheat 2\n"), one("!pos 1 2 3\n"), drained=["mark", "pos 1 2 3"]),
          multi(one("!dump\n", ["dump"]), one("!shots 7\n", ["shots 7"]), one("!rdoc 2\n", ["rdoc 2"]))]
    return c


# What the registry does differently on purpose, by the raw bytes of the poll: the keys it changes (imm, drained, refusal) and why.
# A line not here does exactly what the table says.
WORD = "a command's name is the whole word: the old reader took anything that started with it"
NUMBER = "a number that is not a whole number, or is followed by more, is refused: the old reader read as far as it could (atoi)"
POLL = "the lines of one poll all run, in the order they were written: the old reader kept only the last"
DIFFERENCES = {
    "!dumpfoo\n": dict(imm=[], why=WORD),
    "!synclogging\n": dict(drained=[], why=WORD),
    "!rdoc3\n": dict(imm=[], why=WORD),
    "!flasharmed\n": dict(imm=[], why=WORD),
    "!shots 12abc\n": dict(imm=[], why=NUMBER),
    "!shots abc\n": dict(imm=[], why=NUMBER),
    "!rdoc x\n": dict(imm=[], why=NUMBER),
    "!bind 3 7 9\n": dict(imm=[], why="a line with more arguments than the command takes is refused: the old reader ignored the rest"),
    "!prompts 1 2\n": dict(drained=[], why="a line with more arguments than the command takes is refused: the old reader ignored the rest"),
    "!prompts x\n": dict(drained=[], why=NUMBER),
    "!cheat 3x\n": dict(drained=[], why=NUMBER),
    "!cheat 122x\n": dict(drained=[], why=NUMBER),
    "!cheat\t3\n": dict(drained=["return"], why="a tab separates words as a blank does: the old reader wanted a blank after !cheat"),
    "!cheat 3 4\n": dict(drained=[], why="a line with more arguments than the command takes is refused: the old reader ignored the rest"),
    "!pos 0x10 0 0\n": dict(drained=[], refusal=True, why="a number is decimal: the old reader took hexadecimal too (strtof)"),
    "!DUMP\n": dict(imm=["dump"], why="case does not matter in a command's name"),
    "!Cheat 3\n": dict(drained=["return"], why="case does not matter in a command's name"),
    "!teleport 3\n": dict(drained=["teleport 3"], why="teleport is a command of the registry now (the fixture's table has five destinations)"),
    "!cheat 122\n!cheat 3\n": dict(drained=["time 22", "return"], why=POLL),
    "!pos 1 2 3\n!pos 4 5 6\n": dict(drained=["pos 1 2 3", "pos 4 5 6"], why=POLL),
    "!pos 1 2 3\n!cheat 2\n": dict(drained=["pos 1 2 3", "mark"], why=POLL),
}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--show", action="store_true", help="print the fixture's whole output")
    p.add_argument("--source-root", type=Path, default=ROOT, help="read the reader and build the registry from this checkout (the mutation runs use a copy)")
    p.add_argument("--reader", type=Path, default=None, help="cut the live reader out of this file instead of the source root's host/nn_hid.c (a mutant)")
    a = p.parse_args()
    root = a.source_root.resolve()
    hid = (a.reader or root / "host" / "nn_hid.c").read_text(encoding="utf-8")
    registry = "hos_console_live(" in hid   # (the reader hands its "!" lines to the command registry: host/console.c)
    if registry:
        reader = "\n".join((block(hid, "static int64_t script_elapsed_ms("), block(hid, "static void live_input(")))
        needs = ("hos_console_live(line)", "hos_console_poll()")
        for old in ("is_pos_command", '"!cheat "', '"!dump"', '"!bind "'):
            if old in reader:
                raise SystemExit("FAIL: the reader still compares command names itself (%s): the registry parses them" % old)
    else:
        reader = "\n".join((block(hid, "static int64_t script_elapsed_ms("), block(hid, "static int is_pos_command("),
                            block(hid, "static int parse_pos("), block(hid, "static void live_input(")))
        needs = ('"!cheat "', '"!dump"', '"!synclog"', '"!shots "', '"!rdoc"', '"!flasharm"', '"!bind "', '"!prompts "', "is_pos_command(line)")
    for need in needs:
        if need not in reader:
            raise SystemExit("FAIL: the cut reader has no %s: the check does not cut the live input's chain" % need)
    cases = table()
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    with tempfile.TemporaryDirectory(prefix="console-legacy-") as tmp:
        tmp = Path(tmp)
        (tmp / "live_reader.inc").write_text(reader, encoding="utf-8")
        (tmp / "cases.bin").write_bytes(b"\0".join(case.raw.encode() for case in cases) + b"\0")
        live = tmp / "live.txt"
        live.write_bytes(b"")
        exe = tmp / "legacy.exe"
        sources = [str(ROOT / "tests" / "console_legacy_lines_test.c")]
        if registry:   # (the registry itself, as the host builds it: only the host calls it makes are the fixture's)
            sources += [str(root / "host" / "console.c"), str(root / "host" / "oot_console.c")]
        subprocess.run([a.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers", "-D_CRT_SECURE_NO_WARNINGS"]
                       + (["-DLIVE_NEW"] if registry else []) + ["-I" + str(tmp), "-I" + str(root)] + sources + ["-o", str(exe)],
                       check=True, creationflags=flags)
        run = subprocess.run([str(exe), str(tmp / "cases.bin"), str(live)], capture_output=True, timeout=120, creationflags=flags)
        out = run.stdout.decode("utf-8", "replace")   # (bytes: the log keeps the carriage return of a CRLF line)
        if a.show:
            sys.stdout.write(out)
        if run.returncode:
            sys.stderr.write(out + run.stderr.decode("utf-8", "replace"))
            raise SystemExit("FAIL: the fixture exited %d" % run.returncode)
    got, current, console_lines = {}, None, 0
    for line in out.split("\n"):
        if line.startswith("CASE "):
            current = int(line.split()[1])
            got[current] = []
        elif line.startswith("LOG console: "):   # (the registry's own answer line: its text is the registry's tests')
            console_lines += 1
        elif line and line != "END":
            got[current].append(line)
    failed = 0
    for k, case in enumerate(cases, 1):
        want = case.expected(k, registry)
        if got.get(k) != want:
            failed += 1
            print("FAIL: %r\n  expected: %s\n  got:      %s" % (case.raw, want, got.get(k)))
    if failed or len(got) != len(cases):
        raise SystemExit("FAIL: %d of %d polls differ (%d read)" % (failed, len(cases), len(got)))
    changed = sum(1 for case in cases if case.raw in DIFFERENCES)
    print("PASS: %d polls of the live file: every \"!\" line does what the table says, with the log lines it had%s" % (
        len(cases), " (the registry: %d lines differ on purpose, %d console: lines written)" % (changed, console_lines) if registry else ""))


if __name__ == "__main__":
    main()
