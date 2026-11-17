"""The shared world's game side without the game (host/oot_coop_world.c from its first constant to its end, with host/coop_world.c and the two engines).

tests/oot_coop_world_test.c runs the adapter on a fake guest memory (an actor system, placed pots and crates with life and death components, a Link) with a
made-up session, consent and a second game (the real layer as member 2): it starts only on the known build with every routine and a free writer slot and
reads the opt-out; not playing, a temporary copy, an unaccepted room, the rule off or absent, a kind not acted on or the opt-out mean no walk and no write; it
lists placed pots and crates in the map and nothing else; a pot that breaks (its life runs out, a thrown one lands, one that leaves the map beside Link) is told
to the room once and never applied back; a break the room made is written into the pot's life and the game breaks it by itself, one that does not start to break
is removed 1.5 s later; a break waits for consent; a break for an actor this game does not list, another placement or another area does nothing; 40 breaks are
carried out 8 a walk; every guest register is as it was after every call. A census of the whole registry (HOS_COOP_TRACE: entries and nodes, unreadable actors,
the states, printable names, Link's own actor, the other players' bodies, family-named actors by state, the breakable's shape, the nearest to Link) is counted
step by step, once for each area and then every 10 s, with every line under 400 characters.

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
    # the registry census (what a first run in the real game that lists nothing reads)
    "census-entries-uncounted": ("    k->entries++;\n", ""),
    "census-unreadable-uncounted": ("if (!actor_readable(actor)) { k->unreadable++; return; }", "if (!actor_readable(actor)) { return; }"),
    "census-state-bins": ("return state <= 1 ? 0 : state >= 7 ? STATE_BINS - 1 : state - 1; }", "return state >= STATE_BINS ? STATE_BINS - 1 : state; }"),
    "census-link-not-seen": ("if (actor == self) k->link_seen = 1, k->link_state = state;", "if (0) k->link_seen = 1, k->link_state = state;"),
    "census-link-any-actor": ("if (actor == self) k->link_seen = 1, k->link_state = state;", "if (actor) k->link_seen = 1, k->link_state = state;"),
    "census-link-not-passed": ("count ? &W.reg : NULL, actor, link);", "count ? &W.reg : NULL, 0, link);"),
    "census-printable-only-in-map": ("        k->printable++;\n", "        k->printable += state == STATE_IN_MAP;\n"),
    "census-puppets-uncounted": ('if (!strncmp(name, "CoopPuppet_", 11)) k->puppets++;', "if (0) k->puppets++;"),
    "census-family-only-in-map": ("        k->family++;\n", "        k->family += state == STATE_IN_MAP;\n"),
    "census-family-kind-filtered": ("const int family = has_family_prefix(name);", "const int family = is_breakable_name(name);"),
    "census-family-bins": ("if (state >= 3 && state <= 6) k->family_bin[state - 3]++;", "if (state == 4) k->family_bin[1]++;"),
    "census-shape-target": ("rd64(c, parts + PARTS_LIFE) && !rd64(c, parts + PARTS_TARGET);", "rd64(c, parts + PARTS_LIFE);"),
    "census-shape-any-state": ("if (state >= 3 && state <= 6 && actor_shaped(c, actor) && ++k->shaped && !family) {", "if (actor_shaped(c, actor) && ++k->shaped && !family) {"),
    "census-shaped-name-lost": ('if (k->shaped_other < SHAPED_KEPT) name_copy(k->shaped_name[k->shaped_other], name[0] ? name : "(no text)");', ""),
    "census-nearest-states": ("    if (state >= 2) {\n        float at[3];", "    if (state >= 1) {\n        float at[3];"),
    "census-nearest-keeps-far": ("if (metres >= k->nearest[NEAR_KEPT - 1].metres) return;", "if (0) return;"),
    "census-nearest-from-nowhere": ("census_near(k, name, state, dist(link, at));", "census_near(k, name, state, dist(at, at));"),
    "census-name-not-merged": ("{ k->name[i].count++; return; }", "{ return; }"),
    "census-names-uncapped": ("if (k->names == NAMES_KEPT) return;", "if (0) return;"),
    "census-name-state": ("k->name[k->names].count = 1, k->name[k->names].state = state;", "k->name[k->names].count = 1, k->name[k->names].state = 0;"),
    "census-not-per-area": ("strcmp(W.area, W.reg_area) || ", ""),
    "census-every-walk": ("const int count = W.trace && (!W.reg_ms || strcmp(W.area, W.reg_area) || now - W.reg_ms >= CENSUS_MS);", "const int count = W.trace;"),
    "census-without-trace": ("const int count = W.trace && (", "const int count = ("),
    "census-never-repeated": ("|| now - W.reg_ms >= CENSUS_MS);", ");"),
    "census-silent": ("            census_trace(&W.reg, W.area);\n", ""),
    "census-names-line-too-long": ("NAMES_PER_LINE = 8,", "NAMES_PER_LINE = 12,"),
    "census-nearest-line-too-long": ("NEAR_PER_LINE = 6,", "NEAR_PER_LINE = 12,"),
    "census-stops-at-cap": ("while ((node || depth) && !stop && visited < WALK_MAX && (n < cap || reg)) {", "while ((node || depth) && !stop && visited < WALK_MAX && n < cap) {"),
    "census-lock-unsaid": ("if (reg) reg->locked = locked != 0;", "if (reg) reg->locked = 0;"),
    "census-nodes-uncounted": ("if (reg) reg->nodes++, reg->depth_max", "if (reg) reg->depth_max"),
    "census-depth-uncounted": ("if (reg) reg->nodes++, reg->depth_max = depth > reg->depth_max ? depth : reg->depth_max;", "if (reg) reg->nodes++;"),
    "census-visited-uncounted": ("    census->visited = visited;\n", ""),
    "walk-entry-chain-cut": ("static uint64_t entry_next(Ctx *c, uint64_t entry) { return rd64(c, entry + ENTRY_NEXT); }", "static uint64_t entry_next(Ctx *c, uint64_t entry) { return 0; }"),
    "walk-right-branch-lost": ("const uint64_t left = node_left(c, node), right = node_right(c, node);", "const uint64_t left = node_left(c, node), right = 0;"),
    "walk-state-gate": ("if (!actor_readable(actor) || actor_state(c, actor) != STATE_IN_MAP) return 0;", "if (!actor_readable(actor)) return 0;"),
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
