"""The shared world's layer (host/coop_world.c, compiled as it is with the owner and ledger engines), without a game, a socket or a clock.

tests/coop_world_test.c runs up to three games over a fake network that lags every message and loses datagrams: the room's signed rule
(absent, negative, another rule's, an epoch-less set and bits this build does not act on are off); nothing runs, is sent or is kept
with the rule off, in no area or with only a later change's bits; a break reaches the other game once, is never applied back to the game that
made it, and a break the session had no room for goes out later; 120 breaks from both games over loss agree once the network drains;
a game in another area is told nothing and one that walks in (or switches the rule on) is given the whole set, keeping it when it leaves
and comes back; a member that is not accepted is neither heard, counted nor sent anything (PRESENT included); a made-up session, a stranger,
this game's own id, noise, a break for another area, a kill or a damage total in a breakables-only room change nothing; a break from a member
that has not said where it is waits for its PRESENT and is dropped after 3 s; one session cannot make more than 32 breaks at once.

    python -I -B tests/test_coop_world.py [--cc gcc] [--mutation NAME | --mutations]

--mutation breaks one production rule on purpose: the compiled fixture must fail. --mutations does that for every rule below, one
after the other, and fails when the fixture passes any of them.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]

# name: [(file under host/, text, replacement), ...]. Every text must occur exactly once. Two checks have no mutation because the engines
# repeat them (a push from this game's own id is refused by the roster's accepted bit, and a break with the world off finds no area in the ledger):
# they stay in the layer as the explicit rule and a later change that shares more than breaks makes the second one matter.
MUTATIONS = {
    "rule-absent-is-on": [("coop_world.c", "    }\n    return 0;\n}\n\n/* Everything forgotten", "    }\n    return COOP_WORLD_SUPPORTED;\n}\n\n/* Everything forgotten")],
    "rule-bits-unmasked": [("coop_world.c", "return v < 0 ? 0 : (unsigned)v & COOP_WORLD_SUPPORTED;", "return v < 0 ? 0 : (unsigned)v;")],
    "negative-rule-taken": [("coop_world.c", "return v < 0 ? 0 : (unsigned)v & COOP_WORLD_SUPPORTED;", "return (unsigned)v & COOP_WORLD_SUPPORTED;")],
    "rules-without-epoch-taken": [("coop_world.c", "if (!rules || !rules->epoch || rules->features.count > COOP_FEATURE_MAX) return 0;",
                                   "if (!rules || rules->features.count > COOP_FEATURE_MAX) return 0;")],
    "another-rule-taken": [("coop_world.c", "if (p[0] != COOP_RULE_WORLD) continue;", "")],
    "stranger-session-taken": [("coop_world.c", "|| !session || session != w->room.session[from] ||", "|| !session ||"),
                               ("coop_world.c", "if (session != w->room.session[from] || !(w->room.accepted >> from & 1)) return w->stats.refused++, DROPPED;",
                                "if (!(w->room.accepted >> from & 1)) return w->stats.refused++, DROPPED;")],
    "unaccepted-member-taken": [("coop_world.c", "|| !session || session != w->room.session[from] ||\n        !(w->room.accepted >> from & 1) || !bytes || !n)",
                                 "|| !session || session != w->room.session[from] ||\n        !bytes || !n)"),
                                ("coop_world.c", "if (session != w->room.session[from] || !(w->room.accepted >> from & 1)) return w->stats.refused++, DROPPED;",
                                 "if (session != w->room.session[from]) return w->stats.refused++, DROPPED;")],
    "noise-taken": [("coop_world.c", "if (!coop_owner_type(bytes, n) && !type_l) return w->stats.refused++, 0;", "")],
    "own-applied-back": [("coop_world.c", " && !own_has(w, w->room.area, id);", ";")],
    "own-never-recorded": [("coop_world.c", "w->own[w->own_next].area = w->room.area, w->own[w->own_next].id = id;", "")],
    "other-area-delta-applied": [("coop_world.c", "        if (area != w->room.area) return DROPPED;", "")],
    "no-wait-for-present": [("coop_world.c", "            if (may_hold) return HOLD;", "            (void)may_hold;")],
    "wait-never-expires": [("coop_world.c", "if (now - h->at_ms > COOP_WORLD_WAIT_MS) {", "if (0) {")],
    "delta-before-present-taken": [("coop_world.c", "        if (!(coop_owner_area_members(&w->owner, w->room.area) >> from & 1)) {   /* the sender has not said it is in this area */",
                                    "        if (0) {")],
    "no-allowance": [("coop_world.c", "if (!allowance(w, from, entries, now)) return w->stats.limited++, DROPPED;", "(void)allowance;")],
    "kill-with-breaks-bit": [("coop_world.c", "(kind == COOP_LEDGER_BREAK ? COOP_WORLD_BREAKABLES : COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES)",
                              "COOP_WORLD_BREAKABLES")],
    "damage-with-breaks-bit": [("coop_world.c", "                                                           : COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES;",
                                "                                                           : COOP_WORLD_BREAKABLES;")],
    "break-twice": [("coop_world.c", "if (!coop_world_on(w, COOP_WORLD_BREAKABLES) || !coop_ledger_break(&w->ledger, id, now)) return 0;",
                    "if (!coop_world_on(w, COOP_WORLD_BREAKABLES) || (coop_ledger_break(&w->ledger, id, now), 0)) return 0;")],
    "rule-off-keeps-state": [("coop_world.c", "else if (w->running || w->kept) stop(w);", "else {}")],
    "waiting-forgets": [("coop_world.c", "w->running = 0, w->kept = 1, w->kept_self = self, w->kept_session = session;", "stop(w);")],
    "waiting-keeps-another-session": [("coop_world.c", "} else if (w->kept && (w->kept_self != self || w->kept_session != session)) {", "} else if (0) {")],
    "start-keeps-another-session": [("coop_world.c", "const int keep = w->kept && w->kept_self == self && session && w->kept_session == session;",
                                     "const int keep = w->kept && w->kept_self == self;")],
    "waiting-without-a-session": [("coop_world.c", "if (r->holding && session) wait(w, r->self, session);", "if (r->holding) wait(w, r->self, session);")],
    "running-session-change-ignored": [("coop_world.c", " || w->room.session[r->self] != session) start(w, r->self, session);", ") start(w, r->self, session);")],
    "present-to-members-not-accepted": [("coop_world.c", "uint32_t who = reliable ? coop_owner_area_members(&w->owner, area) : w->room.accepted;",
                                         "uint32_t who = reliable ? coop_owner_area_members(&w->owner, area) : 0xFFFFFFFEu;"),
                                        ("coop_world.c", "if (!(who >> m & 1) || m == w->room.self || !w->room.session[m] || !(w->room.accepted >> m & 1)) continue;",
                                         "if (!(who >> m & 1) || m == w->room.self || !w->room.session[m]) continue;")],
    "events-to-the-whole-room": [("coop_world.c", "uint32_t who = reliable ? coop_owner_area_members(&w->owner, area) : w->room.accepted;",
                                  "uint32_t who = w->room.accepted;")],
    "no-room-counts-as-sent": [("coop_world.c", "    return sent || !any;", "    return 1;")],
    "nobody-counted-in-area": [("coop_world.c", "if (m != w->room.self && x->accepted && x->area == w->room.area && !x->status &&",
                                "if (0 && x->accepted && x->area == w->room.area && !x->status &&")],
    "applied-not-counted": [("coop_world.c", "void coop_world_applied(CoopWorld *w) { w->stats.breaks_applied++; }", "void coop_world_applied(CoopWorld *w) { (void)w; }")],
}


def compile_fixture(cc, root, folder, mutation=None):
    host = root / "host"
    names = ["coop_world.c", "coop_owner.c", "coop_ledger.c"]
    sources = [host / n for n in names]
    includes = ["-I" + str(host)]
    if mutation:
        edits = {}
        for name, old, new in MUTATIONS[mutation]:
            text = edits.get(name) or (host / name).read_text(encoding="utf-8")
            if text.count(old) != 1:
                raise SystemExit("mutation anchor missing or ambiguous: %s (%r)" % (mutation, old[:60]))
            edits[name] = text.replace(old, new, 1)
        for n in names + ["coop_world.h", "coop_owner.h", "coop_ledger.h", "coop_state.h", "coop_proto.h"]:
            shutil.copy(host / n, folder / n)
        for name, text in edits.items():
            (folder / name).write_text(text, encoding="utf-8")
        includes = ["-I" + str(folder), "-I" + str(host)]
        sources = [folder / n for n in names]
    exe = folder / "coop_world_test.exe"
    base = [cc, "-std=c11", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-g", "-Wall", "-Wextra"] + ([] if mutation else ["-Werror"]) + includes + [
        str(root / "tests" / "coop_world_test.c")] + [str(s) for s in sources] + ["-lm", "-o", str(exe)]
    tries = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []] if os.name != "nt" and not mutation else [[]]
    for i, extra in enumerate(tries):
        r = subprocess.run(base[:1] + extra + base[1:], capture_output=True, text=True, timeout=300)
        if r.returncode == 0:
            return exe, " ".join(extra)
        if i + 1 == len(tries):
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the fixture does not compile" + (" (mutation %s)" % mutation if mutation else ""))
    raise AssertionError


def run_fixture(exe, timeout=600):
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=timeout)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    p.add_argument("--mutation", choices=sorted(MUTATIONS), help="deliberately break one production rule; the compiled fixture must fail")
    p.add_argument("--mutations", action="store_true", help="every mutation in turn; every one must fail the fixture")
    a = p.parse_args()
    root = a.source_root.resolve()
    with tempfile.TemporaryDirectory(prefix="longshot-coop-world-") as temp:
        temp = Path(temp)
        if a.mutations:
            alive = []
            for name in sorted(MUTATIONS):
                folder = temp / name
                folder.mkdir()
                exe, _ = compile_fixture(a.cc, root, folder, name)
                r = run_fixture(exe)
                print("mutation %-34s %s" % (name, "killed" if r.returncode else "SURVIVED"))
                if not r.returncode:
                    alive.append(name)
            if alive:
                print("FAIL: the fixture passed with these rules broken: " + ", ".join(alive))
                return 1
            print("PASS: the fixture fails with each of %d rules broken" % len(MUTATIONS))
            return 0
        exe, flags = compile_fixture(a.cc, root, temp, a.mutation)
        print("compiled" + (" with " + flags if flags else ""))
        r = run_fixture(exe)
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode:
            print("FAIL: tests/coop_world_test.c exited %d%s" % (r.returncode, " (mutation %s: expected)" % a.mutation if a.mutation else ""))
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
