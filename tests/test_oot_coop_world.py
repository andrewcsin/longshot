"""The shared world's game side without the game (host/oot_coop_world.c from its first constant to its end, with host/coop_world.c and the two engines).

tests/oot_coop_world_test.c runs the adapter on a fake guest memory (an actor system, placed pots and crates with life and death components, a Link) with a
made-up session, consent and a second game (the real layer as member 2): it starts only on the known build with every routine and a free writer slot and
reads the opt-out; not playing, a temporary copy, an unaccepted room, the rule off or absent, a kind not acted on or the opt-out mean no walk and no write; it
lists placed pots and crates in the map and nothing else; a pot that breaks (its life runs out, a thrown one lands, one that leaves the map beside Link) is told
to the room once and never applied back; a break the room made is written into the pot's life and the game breaks it by itself, one that does not start to break
is removed 1.5 s later; a break waits for consent; a break for an actor this game does not list, another placement or another area does nothing; 40 breaks are
carried out 8 a walk; every guest register is as it was after every call.

    python -I -B tests/test_oot_coop_world.py [--cc gcc] [--mutation NAME]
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
# Two guards have no mutation because a second one repeats them: a break this game made is not the room's (the layer's own set), and a temporary copy
# has no durable writer ticket. They stay as the explicit rules.
MUTATIONS = {
    "no-death-signal": ("out->dying = (flags & DEATH_REQUESTED) != 0;", "out->dying = 0;"),
    "respawn-listed": ('return strstr(name, "Respawn") == NULL && strstr(name, "Dream") == NULL;', "return 1;"),
    "made-actor-listed": ("if (hash == ~0ULL || !hash) {", "if (!hash) {"),
    "written-while-dying": ("if (s.life <= 0 || s.dying || !s.armed) return 0;", "if (s.life <= 0) return 0;"),
    "stale-actor-written": ("if (!seen_of(c, w->actor, &s, NULL) || s.hash != w->hash || s.number != w->number) return 0;", "if (!seen_of(c, w->actor, &s, NULL)) return 0;"),
    "no-delete-fallback": ("if (now - it->tried_ms >= APPLY_DELETE_MS) {", "if (0) {"),
    "unloaded-is-a-break": ("if (dist(it->pos, link) <= near && W.area[0]) {", "if (1) {"),
    "no-consent-check": ("!hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_WORLD, 0, &ticket)) {", "0) {"),
    "opt-out-ignored": ("if (!playing || !W.share ||", "if (!playing ||"),
    "census-not-counted": ("if (census) census->named++;", ""),
    "death-never-said": ("if (W.trace && it->applied && s->dying && !it->death_said) {", "if (0) {"),
    "left-never-said": ("if (W.trace && it->applied && !it->left_said) {", "if (0) {"),
    "unaccepted-room-forgets": ("room->self = v.self, room->session[v.self] = v.session, room->holding = 1;", "room->self = 0;"),
    "reconnecting-forgets": ("if ((v.state != COOP_JOINED && v.state != COOP_RECONNECTING) ||", "if (v.state != COOP_JOINED ||"),
    "temporary-copy-waits": ("if (!playing || !W.share || coop_profile_active() || !hos_oot_coop_offer(&offer)) return;", "if (!playing || !W.share || !hos_oot_coop_offer(&offer)) return;"),
}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    p.add_argument("--mutation", choices=sorted(MUTATIONS), help="deliberately break one production guard; the compiled fixture must fail")
    p.add_argument("--mutations", action="store_true", help="every mutation in turn; every one must fail the fixture")
    a = p.parse_args()
    host = a.source_root.resolve() / "host"
    text = (host / "oot_coop_world.c").read_text(encoding="utf-8")
    marker = '#define WORLD_BUILD "'
    if text.count(marker) != 1:
        print("FAIL: %r is not once in host/oot_coop_world.c" % marker)
        return 1

    def run(mutation):
        body = text
        if mutation:
            old, new = MUTATIONS[mutation]
            if body.count(old) != 1:
                raise SystemExit("mutation anchor missing or ambiguous: " + mutation)
            body = body.replace(old, new, 1)
        with tempfile.TemporaryDirectory(prefix="longshot-coop-world-game-") as temp:
            temp = Path(temp)
            (temp / "body.c").write_text(body[body.index(marker):], encoding="utf-8")
            exe = temp / "oot_coop_world_test.exe"
            base = [a.cc, "-std=gnu11", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-variable",
                    "-I" + str(host), '-DOOT_COOP_WORLD_BODY="%s"' % (temp / "body.c").as_posix(), str(ROOT / "tests" / "oot_coop_world_test.c"),
                    str(host / "coop_world.c"), str(host / "coop_owner.c"), str(host / "coop_ledger.c"), str(host / "coop_state.c"),
                    str(host / "coop_proto.c"), str(ROOT / "third_party" / "monocypher" / "monocypher.c"), "-lm", "-o", str(exe)]
            if not mutation:
                base.insert(1, "-Werror")
            tries = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []] if os.name != "nt" and not mutation else [[]]
            for i, extra in enumerate(tries):
                r = subprocess.run(base + extra, capture_output=True, text=True, timeout=300)
                if r.returncode == 0:
                    break
                if i + 1 == len(tries):
                    print(r.stdout + r.stderr)
                    raise SystemExit("FAIL: the fixture does not compile" + (" (mutation %s)" % mutation if mutation else ""))
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
            return r

    if a.mutations:
        alive = []
        for name in sorted(MUTATIONS):
            r = run(name)
            print("mutation %-26s %s" % (name, "killed" if r.returncode else "SURVIVED"))
            if not r.returncode:
                alive.append(name)
        if alive:
            print("FAIL: the fixture passed with these guards broken: " + ", ".join(alive))
            return 1
        print("PASS: the fixture fails with each of %d guards broken" % len(MUTATIONS))
        return 0
    r = run(a.mutation)
    sys.stdout.write(r.stdout + r.stderr)
    if r.returncode:
        print("FAIL: tests/oot_coop_world_test.c exited %d%s" % (r.returncode, " (mutation %s: expected)" % a.mutation if a.mutation else ""))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
