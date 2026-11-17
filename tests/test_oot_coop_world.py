"""The shared world's game side without the game (host/oot_coop_world.c from its first constant to its end, with host/coop_world.c and the two engines).

tests/oot_coop_world_test.c runs the adapter on a fake guest memory (an actor system, placed pots and crates with life and death components, a Link) with a
made-up session, consent and a second game (the real layer as member 2): it starts only on the known build with every routine and a free writer slot and
reads the opt-out; not playing, a temporary copy, an unaccepted room, the rule off or absent, a kind not acted on or the opt-out mean no walk and no write; it
lists placed pots and crates in the map and nothing else; a pot that breaks (its life runs out, a thrown one lands, one that leaves the map beside Link) is told
to the room once and never applied back; a break the room made is written into the pot's life and the game breaks it by itself, one that does not start to break
is removed 1.5 s later; the write of a life is gated by a death already requested (bit 14) and by nothing else of the death word (a placed pot's idle word reads
0x0 in the real game: no "armed" bit); a break waits for consent; a break for an actor this game does not list, another placement or another area does
nothing; 40 breaks are carried out 8 a walk; every guest register is as it was after every call. With HOS_COOP_TRACE: a census of the whole registry
(entries and nodes, unreadable actors, the states, printable names, Link's own actor, the other players' bodies, family-named actors by state, the
breakable's shape, the nearest to Link) is counted step by step, once for each area and then every 10 s, with every line under 400 characters, the periodic
summary carries its counters, a listed breakable's death word and life are logged once each time either changes, one that leaves the registry says its last
word, life and time since it was seen, and the walk is every 100 ms, every 33 ms while a word or a life changes or a room break is carried out. A closed gate
(a menu, a pause, a cutscene, a loading screen, an area change) makes the world wait and keep the breaks it knew, for a minute at a stretch (nothing runs, is sent
or written meanwhile; a game that joins after it is given the breaks; an open tick cancels the count; a flicker costs one refresh); a minute closed, a game with
no save loaded and a temporary copy (a hard stop: end) forget at once; the summary line and the line for a game that is given the set say "breaks held N".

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
    "written-while-dying": ("if (s.life <= 0 || s.dying) return 0;", "if (s.life <= 0) return 0;"),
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
    # the write is gated by a death already requested (bit 14) and nothing else of the word (the real game's idle word reads 0x0, not "armed")
    "armed-bit-required": ("if (s.life <= 0 || s.dying) return 0;", "if (s.life <= 0 || s.dying || !(s.flags & 0x2000)) return 0;"),
    "stage-bits-gate": ("if (s.life <= 0 || s.dying) return 0;", "if (s.life <= 0 || s.dying || (s.flags & 0xe)) return 0;"),
    "any-other-bit-gates": ("if (s.life <= 0 || s.dying) return 0;", "if (s.life <= 0 || s.dying || (s.flags & ~0x4000u)) return 0;"),
    "death-bit-wrong": ("DEATH_FLAGS = 0x20, DEATH_REQUESTED = 0x4000,", "DEATH_FLAGS = 0x20, DEATH_REQUESTED = 0x2000,"),
    # refused counts only what the capability or the writer said no to, once for each breakable
    "refused-counted-every-try": ("} else if (r == 0 && !it->refused) {", "} else if (r == 0) {"),
    "refused-not-counted": ("it->refused = 1, W.n.refused++;", "it->refused = 1;"),
    "deferred-is-a-refusal": ("} else if (r == 0 && !it->refused) {", "} else if (r <= 0 && !it->refused) {"),
    # what the next run learns: a changed death word or life, a breakable's last sight, the walk's period, the summary's census
    "change-not-logged": ("if (changed && W.trace)", "if (0)"),
    "change-at-first-sight": ("const int changed = known && (", "const int changed = ("),
    "change-every-walk": ("const int changed = known && (s->flags != it->flags || s->life != it->life);", "const int changed = known;"),
    "change-ignores-the-word": ("(s->flags != it->flags || s->life != it->life)", "(s->life != it->life)"),
    "change-ignores-the-life": ("(s->flags != it->flags || s->life != it->life)", "(s->flags != it->flags)"),
    "change-old-word-lost": ("(unsigned long long)s->hash, (unsigned)it->flags, (unsigned)s->flags,", "(unsigned long long)s->hash, (unsigned)s->flags, (unsigned)s->flags,"),
    "change-old-life-lost": ("(int)it->life, (int)s->life);", "(int)s->life, (int)s->life);"),
    "change-word-not-kept": ("it->life = s->life, it->flags = s->flags, ", "it->life = s->life, "),
    "change-not-quick": ("if (changed) quicken(now);", ""),
    "carry-out-not-quick": ("quicken(now);   /* (a room break", "/* (a room break"),
    "quick-hold-none": ("static void quicken(uint64_t now) { W.fast_until = now + FAST_HOLD_MS; }", "static void quicken(uint64_t now) { W.fast_until = now; }"),
    "quick-for-ever": ("static void quicken(uint64_t now) { W.fast_until = now + FAST_HOLD_MS; }", "static void quicken(uint64_t now) { W.fast_until = now + 100000000; }"),
    "walk-never-quicker": ("WALK_FAST_MS = 33,", "WALK_FAST_MS = 100,"),
    "walk-always-quick": ("(now < W.fast_until ? WALK_FAST_MS : WALK_MS)", "WALK_FAST_MS"),
    "walk-never-quick": ("(now < W.fast_until ? WALK_FAST_MS : WALK_MS)", "WALK_MS"),
    "left-not-said": ("if (W.trace && !it->left_told) {", "if (0) {"),
    "left-said-only-after-a-write": ("if (W.trace && !it->left_told) {", "if (W.trace && it->applied && !it->left_told) {"),
    "left-said-every-walk": ("            it->left_told = 1;\n", ""),
    "left-time-from-leaving": ("(unsigned long long)(now - it->seen_ms));", "(unsigned long long)(now - it->gone_ms));"),
    "left-word-lost": ("(unsigned)it->flags, (int)it->life, (unsigned long long)(now - it->seen_ms)", "0, (int)it->life, (unsigned long long)(now - it->seen_ms)"),
    "left-life-lost": ("(unsigned)it->flags, (int)it->life, (unsigned long long)(now - it->seen_ms)", "(unsigned)it->flags, 0, (unsigned long long)(now - it->seen_ms)"),
    "replaced-actor-left-unsaid": ("if (W.trace && !it->left_told) say_left(it, now);", ""),
    "summary-census-entries": ("W.reg.entries, W.reg.state_bin[3],", "0, W.reg.state_bin[3],"),
    "summary-census-state-4": ("W.reg.state_bin[3], W.reg.family,", "W.reg.state_bin[2], W.reg.family,"),
    "summary-census-family": ("W.reg.family, W.reg.family_bin[1],", "W.reg.family_bin[1], W.reg.family_bin[1],"),
    "summary-census-family-in-map": ("W.reg.family_bin[1], W.reg.shaped,", "W.reg.family_bin[0], W.reg.shaped,"),
    "summary-census-shaped": ("W.reg.shaped, W.reg.link_seen);", "0, W.reg.link_seen);"),
    "summary-census-link": ("W.reg.shaped, W.reg.link_seen);", "W.reg.shaped, 0);"),
    "summary-census-area": ('W.reg_area[0] ? W.reg_area : "no map", W.reg.entries', '"no map", W.reg.entries'),
    "summary-census-always": ("    if (W.reg_ms)\n", "    if (1)\n"),
    "summary-census-never": ("    if (W.reg_ms)\n", "    if (0)\n"),
    # a closed gate (a menu, a pause, a cutscene, a loading screen, an area change) makes the world wait and forget nothing; a minute of it, or a hard stop, forgets
    "soft-close-removed": ("if (now - W.closed_ms >= CLOSED_FORGET_MS) world_forgets(now, 1);", "if (1) world_forgets(now, 1);"),
    "wait-removed": ("    else world_waits(now);", "    else if (0) world_waits(now);"),
    "grace-too-short": ("CLOSED_FORGET_MS = 60000 };", "CLOSED_FORGET_MS = 30000 };"),
    "grace-too-long": ("CLOSED_FORGET_MS = 60000 };", "CLOSED_FORGET_MS = 120000 };"),
    "grace-boundary": ("if (now - W.closed_ms >= CLOSED_FORGET_MS)", "if (now - W.closed_ms > CLOSED_FORGET_MS)"),
    "timer-never-cancelled": ("    if (open) {\n        W.closed_ms = 0;\n        return;\n    }\n", "    if (open) return;\n"),
    "open-tick-closes": ("    if (open) {\n        W.closed_ms = 0;\n        return;\n    }\n", "    if (open) W.closed_ms = 0;\n"),
    "timer-restarted-every-tick": ("if (!W.closed_ms) W.closed_ms = now;", "W.closed_ms = now;"),
    "end-waits": ("    world_forgets(coop_now_ms(), 0);\n", "    world_waits(coop_now_ms());\n"),
    "wait-without-holding": ("room.session[W.self] = W.session, room.holding = 1;", "room.session[W.self] = W.session;"),
    "wait-without-session": ("room.session[W.self] = W.session, room.holding = 1;", "room.holding = 1;"),
    "wait-wrong-session": ("room.session[W.self] = W.session, room.holding = 1;", "room.session[W.self] = W.session + 1, room.holding = 1;"),
    "self-not-remembered": ("    W.self = v.self, W.session = v.session;\n", ""),
    "session-not-remembered": ("W.self = v.self, W.session = v.session;", "W.self = v.self;"),
    "items-kept-while-closed": ("    memset(W.item, 0, sizeof W.item);\n    W.ticketed = 0, W.refresh_ms", "    W.ticketed = 0, W.refresh_ms"),
    "ticket-kept-while-closed": ("W.ticketed = 0, W.refresh_ms = W.walk_ms = 0;", "W.refresh_ms = W.walk_ms = 0;"),
    "refresh-not-at-once": ("W.ticketed = 0, W.refresh_ms = W.walk_ms = 0;", "W.ticketed = 0, W.walk_ms = 0;"),
    "walk-not-at-once": ("W.ticketed = 0, W.refresh_ms = W.walk_ms = 0;", "W.ticketed = 0, W.refresh_ms = 0;"),
    "closed-forgets-the-area": ("    memset(W.item, 0, sizeof W.item);\n    W.ticketed = 0,", "    memset(W.item, 0, sizeof W.item);\n    W.area[0] = 0;\n    W.ticketed = 0,"),
    "forgotten-keeps-the-area": ("    W.reg_ms = 0, W.area[0] = 0;", "    W.reg_ms = 0;"),
    "forgotten-keeps-the-census": ("    W.reg_ms = 0, W.area[0] = 0;", "    W.area[0] = 0;"),
    "forget-keeps-the-layer": ("    coop_world_room(&W.world, NULL, now);\n    ReleaseSRWLockExclusive(&W.lock);\n    drop_listing();\n    W.reg_ms", "    (void)now;\n    ReleaseSRWLockExclusive(&W.lock);\n    drop_listing();\n    W.reg_ms"),
    # what the log says about it
    "waits-silent": ("    if (was && W.trace) hos_log(", "    if (0) hos_log("),
    "waits-said-every-tick": ("    if (was && W.trace) hos_log(", "    if (W.trace) hos_log("),
    "waits-held-lost": ("    const unsigned held = coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK);\n    ReleaseSRWLockExclusive(&W.lock);\n    drop_listing();",
                        "    const unsigned held = 0;\n    ReleaseSRWLockExclusive(&W.lock);\n    drop_listing();"),
    "forget-silent": ("    if (had && W.trace && timed)", "    if (0 && W.trace && timed)"),
    "forget-said-every-tick": ("    if (had && W.trace && timed)", "    if (W.trace && timed)"),
    "forget-line-for-the-hard-stop": ("    if (had && W.trace && timed)", "    if (had && W.trace && !timed)"),
    "hard-stop-silent": ("    else if (had && W.trace)\n", "    else if (0)\n"),
    "forget-held-after-the-stop": ("    const unsigned held = coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK);\n    coop_world_room(&W.world, NULL, now);",
                                   "    coop_world_room(&W.world, NULL, now);\n    const unsigned held = coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK);"),
    # what a log says about what this game knows (the summary line, a newcomer given the set)
    "summary-breaks-held-lost": ("W.world.stats.breaks_known, coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK), W.census.named,", "W.world.stats.breaks_known, 0, W.census.named,"),
    "summary-breaks-held-is-the-rooms": ("W.world.stats.breaks_known, coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK), W.census.named,", "W.world.stats.breaks_known, W.world.stats.breaks_known, W.census.named,"),
    "set-line-silent": ("if (queued && W.trace && coop_ledger_set_head", "if (0 && queued && W.trace && coop_ledger_set_head"),
    "set-line-without-trace": ("if (queued && W.trace && coop_ledger_set_head", "if (queued && coop_ledger_set_head"),
    "set-line-before-queued": ("if (queued && W.trace && coop_ledger_set_head", "if (W.trace && coop_ledger_set_head"),
    "set-line-for-empty-sets": (" && set.breaks + set.kills > 0)", ")"),
    "set-line-kills-for-breaks": ("(unsigned)set.breaks, (unsigned)set.kills,", "(unsigned)set.kills, (unsigned)set.breaks,"),
    "set-line-held-lost": ("                coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK));\n    return queued;", "                0);\n    return queued;"),
    "set-line-wrong-member": ("breaks held %u\", member, (unsigned)set.breaks", "breaks held %u\", 1, (unsigned)set.breaks"),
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
