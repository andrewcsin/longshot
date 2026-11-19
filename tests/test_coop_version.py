"""The co-op version gate (docs/coop.md, "Co-op version"): two players on builds that do not match are refused, in words, and told
who has to update; no message crosses between them either way.

tests/coop_version_test.c is the real host/coop.c with a relay that only copies datagrams between its sessions and a clock the test
moves: same versions talk, a newer and an older game refuse each other (maker newer, joiner newer), a game that sends no number
(every build before the gate) is told after a wait and never before, a BUILD that is junk decides nothing, a member who comes back in
another session is judged again, and in a room of three the two that match go on. The compile follows the other session fixtures (with
AddressSanitizer and UBSan on Linux when the compiler has them). This driver also pins the docs: the table of versions ends with the
number and label this build sends, and the words the game says are the words the docs quote; and that the relay does not read the number
(it is a message between players, sealed).

    python -I -B tests/test_coop_version.py [--cc gcc] [--mutations]

--mutations compiles copies of host/coop.c with the gate broken in one place each and requires every copy to fail the fixture.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
MONOCYPHER = ROOT / "third_party" / "monocypher"

# A copy of host/coop.c with the gate broken in one place each: (name, text that occurs once in host/coop.c, what replaces it). The fixture
# must fail every one.
MUTATIONS = [
    ("verdict-refuses-nobody", "s->peer_build[id].compat == COOP_COMPAT_SAME;", "1;"),
    ("receive-not-gated", "if (gate_kind(kind) && !gate_open(s, h->src)) {", "if (0) {"),
    ("send-to-one-not-gated", "if (dst != COOP_DST_ALL && gate_kind(kind) && !gate_open(s, dst)) return 1;", ""),
    ("broadcast-not-split", "split |= (s->paths && route_of(s, id, held) != COOP_ROUTE_RELAY) || (gate_kind(kind) && !gate_open(s, id));",
     "split |= (s->paths && route_of(s, id, held) != COOP_ROUTE_RELAY);"),
    ("no-number-never-told", "else if (b->first_heard && now - b->first_heard >= BUILD_WAIT_MS) verdict = COOP_COMPAT_NONE;",
     "else if (now == 0) verdict = COOP_COMPAT_NONE;"),
    ("no-number-told-at-once", "now - b->first_heard >= BUILD_WAIT_MS", "now - b->first_heard >= 1"),
    ("numbers-swapped", "coop_build_judge(s->build_version, b->version)", "coop_build_judge(b->version, s->build_version)"),
    ("record-not-restarted-by-a-new-session", "if (pb->session != m->session) build_forget(s, h->src), pb->session = m->session;", "if (!pb->session) pb->session = m->session;"),
    ("verdict-not-of-the-roster-session", "if (m && b->session == m->session) {", "if (m) {"),
    ("number-never-sent", "if (n) send_sealed(s, COOP_DST_ALL, COOP_K_BUILD, bytes, n);", "(void)n;"),
    ("status-without-words", "copy_str(v->status, sizeof v->status, w.line1);", ""),
    ("a-layer-may-take-build", "kind == COOP_K_PATH || kind == COOP_K_BUILD) return 0;", "kind == COOP_K_PATH) return 0;"),
    ("mods-not-judged", "if (verdict == COOP_COMPAT_SAME) verdict = coop_mods_judge(&s->mods, &b->mods);", ""),
    ("mods-judged-before-version", "if (verdict == COOP_COMPAT_SAME) verdict = coop_mods_judge(&s->mods, &b->mods);",
     "{ const int m = coop_mods_judge(&s->mods, &b->mods); if (m == COOP_COMPAT_MODS) verdict = m; }"),
    ("a-digest-not-known-is-the-same", "verdict = coop_mods_judge(&s->mods, &b->mods);", "verdict = b->mods.known ? coop_mods_judge(&s->mods, &b->mods) : COOP_COMPAT_SAME;"),
    ("digest-not-sent", "b.mods = s->mods;", ""),
    ("own-digest-never-taken", "    s->mods = digest;\n", "    (void)digest;\n"),
    ("digest-change-not-said-at-once", "s->build_at = 0, s->build_sent = 0, s->dirty = 1;\n}", "s->dirty = 1;\n}"),
    ("mods-words-not-in-the-view", "copy_str(v->member[i].mods_line1, sizeof v->member[i].mods_line1, mw.line1);", ""),
    ("mods-refusal-not-in-the-log", 'say(s, "member %d (%s) has other mods than this game: the pair is refused, nothing crosses it. %s", id, name, w.full);', "(void)w;"),
    ("mods-match-not-in-the-log", 'say(s, "member %d (%s) has the same mods as this game now: the pair is no longer refused", id, name);', "(void)name;"),
    ("direct-path-ignores-gate", "(m->flags & COOP_FLAG_AWAY) || !gate_open(s, member)) return 0;", "(m->flags & COOP_FLAG_AWAY)) return 0;"),
]


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=600, **kw)


def compile_fixture(cc, folder, mutated=False):
    """The fixture's path; with sanitizers on Linux when this compiler links them. mutated: folder holds another copy of host/coop.c (a
    mutation), which the fixture's #include "coop.c" finds before host/."""
    exe = folder / ("coop_version_test" + (".exe" if os.name == "nt" else ""))
    if os.name == "nt":   # (mingw's printf takes %zu with its own stdio; Winsock and BCryptGenRandom)
        tries, libs = [["-D__USE_MINGW_ANSI_STDIO=1", "-D_CRT_SECURE_NO_WARNINGS"]], ["-lws2_32", "-lbcrypt", "-liphlpapi"]
    else:
        tries, libs = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []], ["-pthread"]
    include = ["-I" + str(ROOT / "host")]
    if mutated:
        include = ["-I" + str(folder), "-I" + str(ROOT / "host")]
    for i, extra in enumerate(tries):
        mono = folder / "monocypher.o"
        r = run([cc, "-std=c99", "-O2", "-w", "-c", str(MONOCYPHER / "monocypher.c"), "-o", str(mono)] + extra)
        if r.returncode == 0:
            r = run([cc, "-std=c11", "-D_GNU_SOURCE", "-O1", "-g", "-Wall", "-Wextra", "-Werror"] + include +
                    [str(ROOT / "tests" / "coop_version_test.c"), str(ROOT / "host" / "coop_net.c"), str(ROOT / "host" / "coop_relay.c"),
                     str(ROOT / "host" / "coop_portmap.c"), str(ROOT / "host" / "coop_upnp.c"), str(ROOT / "host" / "coop_proto.c"), str(mono), "-o", str(exe)] + extra + libs)
        if r.returncode == 0:
            print("compiled%s" % (" with " + " ".join(extra) if extra else ""))
            return exe
        if i + 1 == len(tries):
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the fixture does not compile")
        print("(not with %s: %s)" % (" ".join(extra), ((r.stdout + r.stderr).strip().splitlines() or [""])[-1]))


def header_value(pattern, what):
    found = re.findall(pattern, (ROOT / "host" / "coop_proto.h").read_text(encoding="utf-8"))
    if len(found) != 1:
        raise SystemExit("FAIL: host/coop_proto.h: %s must be defined once (%r)" % (what, found))
    return found[0]


def check_docs():
    """The table of versions in docs/coop.md and the words the game says."""
    number = int(header_value(r"\bCOOP_VERSION\s*=\s*(\d+)", "COOP_VERSION"))
    label = header_value(r'#define COOP_BUILD_LABEL "([^"]+)"', "COOP_BUILD_LABEL")
    last = header_value(r'#define COOP_BUILD_LAST_UNVERSIONED "([^"]+)"', "COOP_BUILD_LAST_UNVERSIONED")
    docs = (ROOT / "docs" / "coop.md").read_text(encoding="utf-8")
    m = re.search(r"^## Co-op version\n(.*?)(?=^## )", docs, re.S | re.M)
    if not m:
        raise SystemExit("FAIL: docs/coop.md has no section '## Co-op version'")
    section = m.group(1)
    rows = re.findall(r"^\|\s*(\d+)\s*\|\s*([^|]+?)\s*\|", section, re.M)
    if not rows or [int(r[0]) for r in rows] != list(range(len(rows))):
        raise SystemExit("FAIL: docs/coop.md: the table of co-op versions must list 0, 1, 2 ... in order (got %r)" % [r[0] for r in rows])
    if len(rows) - 1 != number or rows[-1][1] != label:
        raise SystemExit("FAIL: docs/coop.md: the table ends with version %s (%s); host/coop_proto.h sends %d (%s)" % (rows[-1][0], rows[-1][1], number, label))
    if rows[0][1] != last + " and earlier":
        raise SystemExit("FAIL: docs/coop.md: version 0 is %r; the builds that send no number are %r" % (rows[0][1], last + " and earlier"))
    labels = [r[1] for r in rows]
    if len(set(labels)) != len(labels):
        raise SystemExit("FAIL: docs/coop.md: two versions have the same label %r" % labels)
    # the shared clock (message kind 13, room rule 57) is version 3, r20: a build that cannot read it refuses the pair instead of misreading it
    clock = re.search(r"^\|\s*3\s*\|\s*r20\s*\|(.*)\|\s*$", section, re.M)
    if number < 3 or len(rows) < 4 or rows[3][1] != "r20" or not clock:
        raise SystemExit("FAIL: docs/coop.md: version 3 must be r20, the shared clock's row (got %r)" % rows)
    for text in ("kind 13", "rule 57", "coop_clock", "version 2 (r19)", "refuse each other"):
        if text not in clock.group(1):
            raise SystemExit("FAIL: docs/coop.md: the row of version 3 (r20) does not say %r" % text)
    # the table of flags the room shares changed after version 3 (the games' own flags kept apart, the bosses' end sets): two builds with another table drop each other's digests
    # without a word, so the pair is refused in words: version 4, r21
    flags = re.search(r"^\|\s*4\s*\|\s*r21\s*\|(.*)\|\s*$", section, re.M)
    if number < 4 or len(rows) < 5 or rows[4][1] != "r21" or not flags:
        raise SystemExit("FAIL: docs/coop.md: version 4 must be r21, the shared flag table's row (got %r)" % rows)
    for text in ("unshared_flags", "boss", "Try Again", "version 3 (r20)", "refuse each other"):
        if text not in flags.group(1):
            raise SystemExit("FAIL: docs/coop.md: the row of version 4 (r21) does not say %r" % text)
    # the cutscene label (POS flag COOP_POS_EVENT) is version 5, r22: an r21 game reads no EVENT in a POS message, so the two refuse each other
    # (a version's row is history, and stays)
    row5 = re.search(r"^\|\s*5\s*\|\s*r22\s*\|(.*)\|\s*$", section, re.M)
    if number < 5 or len(rows) < 6 or rows[5][1] != "r22" or not row5:
        raise SystemExit("FAIL: docs/coop.md: version 5 must be r22, the cutscene label's row (got %r)" % rows)
    for text in ("COOP_POS_EVENT", "r21", "refuse each other"):
        if text not in row5.group(1):
            raise SystemExit("FAIL: docs/coop.md: the row of version 5 (r22) does not say %r" % text)
    # the story scenes' progress schema (each flag's story-scene bit, room rule 66) is version 6, r23: an r22 game makes another table and merges nothing with
    # this one, so the two refuse each other in words instead of staying silent
    row6 = re.search(r"^\|\s*6\s*\|\s*r23\s*\|(.*)\|\s*$", section, re.M)
    if number < 6 or len(rows) < 7 or rows[6][1] != "r23" or not row6:
        raise SystemExit("FAIL: docs/coop.md: version 6 must be r23, the story scenes' schema row (got %r)" % rows)
    for text in ("story-scene", "rule 66", "coop_story_scenes", "r22", "refuse each other"):
        if text not in row6.group(1):
            raise SystemExit("FAIL: docs/coop.md: the row of version 6 (r23) does not say %r" % text)
    # version 7, r24, is this build's one number for two changes of what a game says to the room: a pool record's chest field (the gift of one chest counts once in a
    # pool: the record is four bytes longer and its signed bytes change) and the shared world's kinds 11 and 12 (the owner election, the batch, the ledgers). An r23
    # game can read neither, so the two refuse each other in words; the world's numbers (kinds, the batch, rules 48 and 51) must not have a row of their own
    row7 = re.search(r"^\|\s*7\s*\|\s*r24\s*\|(.*)\|\s*$", section, re.M)
    if number < 7 or len(rows) < 8 or rows[7][1] != "r24" or not row7:
        raise SystemExit("FAIL: docs/coop.md: version 7 must be r24, the pool record's chest field and the shared world's kinds in one row (got %r)" % rows)
    for text in ("`chest`", "pool record", "`WORLD`", "`WORLD_EVENT`", "batch", "rule 48", "rule 51", "Deku Baba", "r23", "refuse each other"):
        if text not in row7.group(1):
            raise SystemExit("FAIL: docs/coop.md: the row of version 7 (r24) does not say %r" % text)
    # version 8, r25, is the shared world's SEED (ledger message type 21): the owner of an enemy tells a game that lists it every player's total of the life and the
    # life's percentage, which no message carried (a DAMAGE message takes a total from its own player alone); a hand-over's state is the same bytes. An r24 game reads
    # neither, so the two refuse each other in words. One number, one row, for the whole of the boss round's layer changes (a later message of the round, the abandoned
    # life's RESET, is in the same row), and the table's third change: the eight Great Fairy flags a game keeps to itself (`unshared_flags` grows, so the schema
    # moves), folded into this number because no build of it has been released
    row8 = re.search(r"^\|\s*8\s*\|\s*r25\s*\|(.*)\|\s*$", section, re.M)
    if number < 8 or len(rows) < 9 or rows[8][1] != "r25" or not row8:
        raise SystemExit("FAIL: docs/coop.md: version 8 must be r25, the shared world's SEED in one row (got %r)" % rows)
    for text in ("SEED", "percentage", "type 21", "DAMAGE", "hand-over", "r24", "refuse each other", "RESET", "kind 4", "Great Fairy", "`unshared_flags`", "schema"):
        if text not in row8.group(1):
            raise SystemExit("FAIL: docs/coop.md: the row of version 8 (r25) does not say %r" % text)
    # version 9, r26, is down but not out: message kind 23 (the player's state, a revive hold, a threat) and the signed rules 56, 58, 59, 61 and 62. An r25 game does not
    # know the kind, so the two refuse each other in words
    row9 = re.search(r"^\|\s*9\s*\|\s*r26\s*\|(.*)\|\s*$", section, re.M)
    if number < 9 or len(rows) != 10 or rows[9][1] != "r26" or not row9:
        raise SystemExit("FAIL: docs/coop.md: version 9 must be r26, down but not out's kind 23 in one row (got %r)" % rows)
    for text in ("kind 23", "DOWNED", "rules 56", "`coop_downed`", "`coop_downed_spectate`", "r25", "refuse each other"):
        if text not in row9.group(1):
            raise SystemExit("FAIL: docs/coop.md: the row of version 9 (r26) does not say %r" % text)
    # the words, as the game says them (tests/coop_proto_test.c pins the game's side of the same strings)
    for text in ("PlayerX uses an older co-op version (r17 or earlier). Both players need the same Longshot test build: ask PlayerX to update to the newest one.",
                 "PlayerX uses a newer co-op version (r19). Both players need the same Longshot test build: update your game to the newest one."):
        if text not in docs:
            raise SystemExit("FAIL: docs/coop.md does not quote the game's words: %s" % text)
    # the mods digest BUILD carries (the section "Mods"): the words the game says for two games with other mods, and what is hashed and said
    mods = re.search(r"^### Mods\n(.*?)(?=^## )", section + "\n## end\n", re.S | re.M)
    if not mods:
        raise SystemExit("FAIL: docs/coop.md has no section '### Mods' under 'Co-op version'")
    for text in ('Bob has "Clawshot-seed-17"; you have "Clawshot-seed-16". Both players need exactly the same mods, files included.',
                 'Bob has other files in "Clawshot-seed-16".', 'Bob has "A", which you do not have.', 'Bob does not have your mod "A".',
                 "Bob's mods are not the same as yours.", "member <n> (<name>) has other mods than this game: the pair is refused, nothing crosses it.",
                 "has the same mods as this game now: the pair is no longer refused",
                 "mods: co-op digest: <n> mods, <f> files, <b> bytes hashed in <s> s, whole <16 hex digits>", "longshot co-op mods 1", "daurosk"):
        if text not in mods.group(1):
            raise SystemExit("FAIL: docs/coop.md, 'Mods', does not say: %s" % text)
    # the relay never reads the number: BUILD is a sealed message between the players, and a relay that does not know it keeps working
    for path in ("scripts/coop_relay.py", "host/coop_relay.c"):
        source = (ROOT / path).read_text(encoding="utf-8")
        if re.search(r"K_BUILD|COOP_VERSION|BUILD\b", source):
            raise SystemExit("FAIL: %s mentions the co-op version: the relay must not read it (docs/coop.md, 'Co-op version')" % path)
    print("coop_version: docs pinned: version %d (%s), %d rows, the game's words quoted, the relay unaware" % (number, label, len(rows)))


def run_fixture(exe):
    env = dict(os.environ)
    env["ASAN_OPTIONS"] = "detect_leaks=0"
    r = run([str(exe)], env=env)
    sys.stdout.write(r.stdout)
    sys.stdout.write(r.stderr)
    return r.returncode


def mutate(source, old, new):
    if source.count(old) != 1:
        raise SystemExit("FAIL: mutation target must occur once in host/coop.c: %r (%d)" % (old, source.count(old)))
    return source.replace(old, new)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--mutations", action="store_true")
    a = p.parse_args()
    check_docs()
    with tempfile.TemporaryDirectory(prefix="longshot-coop-version-") as temp:
        folder = Path(temp)
        exe = compile_fixture(a.cc, folder)
        if run_fixture(exe):
            print("FAIL: tests/coop_version_test.c failed")
            return 1
        if a.mutations:
            source = (ROOT / "host" / "coop.c").read_text(encoding="utf-8")
            if not MUTATIONS:
                raise SystemExit("FAIL: no mutations are defined")
            survived = []
            for name, old, new in MUTATIONS:
                work = folder / ("mutation-" + name)
                work.mkdir()
                (work / "coop.c").write_text(mutate(source, old, new), encoding="utf-8")
                mexe = compile_fixture(a.cc, work, mutated=True)
                if run_fixture(mexe) == 0:
                    survived.append(name)
                    print("FAIL: mutation %r passed the fixture" % name)
                else:
                    print("coop_version: mutation %r is caught" % name)
            if survived:
                return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
