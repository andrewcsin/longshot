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
no save loaded and a temporary copy (a hard stop: end) forget at once; the summary line and the line for a game that is given the set say "breaks held N". The room's
offer decides in a table (decide): not playing, an opt-out, a temporary copy or no place in a room stop the world and it forgets; an offer that is absent or not accepted
makes it wait and keep its breaks whatever the rules of that offer say (a new offer may carry none, and an unaccepted offer's rules are not consent); an accepted offer
without the rule stops it; a silent relay or no durable ticket make it wait; else it runs. Each change of that state and its reason is one trace line, and each change of the
number of breaks the layer holds is one ("breaks held N -> M"). A gameplay lock that is busy when a ticket is asked (the ticket call says -1, not 0: the room's own ticket or a
member's) is no answer and no revoked capability (the seventh hold, h7): the refresh has none, so the layer is not told again and keeps running (no waits or runs line, the Baba's
owner and epoch, the Life policy, the ledger, the breaks, the roster and the ticket as they were); a real 0 still waits and drops only the engines; 3,000 ms of refreshes in a row
that find it busy are a ticket that is not there (the world waits, with the reason said), a real answer or a closed gate ends the count.

The same fixture covers the Deku Baba (Enemy_Dekubaba, bit 2 of the rule): listed with its maximum life, the Life policy that holds a lethal hit at 1 and queues
the losses, the walk that counts them, lowers the life cell, writes the death (a death word of 0x0 at rest, as a pot's: no bit 13 is asked) or deletes the Baba
when no death starts, tells the kill once, hints the owner election and logs the owner's changes; a closed gate, or a room whose offer is absent or not accepted (the pots' table),
empties the Baba list and the policy's table and turns the policy off while the world waits (it stays bound), a rule that is off on an accepted offer does the same and forgets the
count; the summary's second line says what the Babas and the policy did.

It also covers Queen Gohma (Enemy_DungeonBoss_Gohma in the Deku Tree, bit 32 of the rule): listed with her maximum life only when her Life, Death and placement read; ready only
after her brain says "asleep" and then "in the fight" (latched for the visit, kept across a closed gate and a pause, ended by a hard stop, a new actor or a map change); her
hits scaled by the percentage the layer fixed (a lethal one held at 1, an asleep copy's not counted, nothing lowered before ready); a death the room made routed to the game's
own Death_Request (never a delete, never a life of 0) once no event plays, retried each second and given up after ten, with a forged death, a gone boss, a copy that is not
in the fight, a leaving owner and two wakings in one frame; a late joiner seeded, an abandoned fight started over. The Link damage (rule 52) is a percentage from the members of
the fight, with a carry, applied by hos_oot_damage through a lock-free hook, ended by a closed gate or a rule that is off.

Before the fixture, host/oot_coop_world.c is compiled whole (syntax only, with a stand-in for the generated guest header and an implicit declaration an error): the fixture
cuts the file at its first constant, so what comes before it (the includes) was never compiled, and the game's build (-Wno-everything) takes a call that no header declares
as a function returning int, without a word. --mutation file-... breaks the file in one place and that compile must fail.

The observation of round 3 (Queen Gohma, Enemy_DungeonBoss_Gohma) is in the same fixture and changes nothing in the game: with HOS_COOP_TRACE a walk that meets an actor of exactly her
file name reads its state, place, placement hash, Life cell and maximum, death word and brain verb (BSA component, parts + 0x188, verb at +0x28) and says them in one line at the first sight
and in one when any of state, Life, death word or brain verb differs from the last line, at most one a second (a change that comes sooner waits and is not lost); her egg, larva, display
actors and names that only start like hers are not her; a missing or odd component is said as such; a closed gate does not make her new, another area (so a stopped world too) does; without
the trace the walk reads nothing of her; she is not listed, nothing is told to the layer and nothing is written.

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
# Three guards have no mutation because a second one repeats them: a break this game made is not the room's (the layer's own set), a temporary copy has no
# durable writer ticket, and `room ||` of "the room killed it or its shared life is all counted" (the layer's view says remaining 0 for a life the room killed,
# so the second half alone does the same; the first half stays as the statement of what is meant and decides `by_room`, which a mutation does kill).
MUTATIONS = {
    "no-death-signal": ("out->dying = (flags & DEATH_REQUESTED) != 0;", "out->dying = 0;"),
    "respawn-listed": ('return strstr(name, "Respawn") == NULL && strstr(name, "Dream") == NULL;', "return 1;"),
    "made-actor-listed": ("if (hash == ~0ULL || !hash) {", "if (!hash) {"),
    "written-while-dying": ("if (s.life <= 0 || s.dying) return 0;", "if (s.life <= 0) return 0;"),
    "stale-actor-written": ("if (!kind || s.hash != w->hash || s.number != w->number) return 0;", "if (!kind) return 0;"),
    "no-delete-fallback": ("if (now - it->tried_ms >= APPLY_DELETE_MS) {", "if (0) {"),
    "unloaded-is-a-break": ("if (dist(it->pos, link) <= reach && W.area[0]) {", "if (1) {"),
    "no-consent-check": ("const int ticketed = hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, 0, ticket);", "const int ticketed = 1;"),
    "opt-out-ignored": ('if (!W.share) VERDICT(WORLD_STOPS, "this game opted out");', 'if (0) VERDICT(WORLD_STOPS, "this game opted out");'),
    "census-not-counted": ("kc->named++;", ""),
    "death-never-said": ("if (W.trace && it->applied && s->dying && !it->death_said) {", "if (0) {"),
    "left-never-said": ("if (W.trace && it->applied && !it->left_said) {", "if (0) {"),
    "unaccepted-room-forgets": ("        room->holding = 1;\n        return 1;\n", "        room->self = 0;\n        return 1;\n"),
    "reconnecting-forgets": ("if ((v->state != COOP_JOINED && v->state != COOP_RECONNECTING) ||", "if (v->state != COOP_JOINED ||"),
    "temporary-copy-waits": ('if (coop_profile_active()) VERDICT(WORLD_STOPS, "a temporary copy");', 'if (0) VERDICT(WORLD_STOPS, "a temporary copy");'),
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
    "census-stops-at-cap": ("(reg || walk_room(want, nb, ne))) {   /* (a census walk goes on", "walk_room(want, nb, ne)) {   /* (a census walk goes on"),
    "census-lock-unsaid": ("if (reg) reg->locked = locked != 0;", "if (reg) reg->locked = 0;"),
    "census-nodes-uncounted": ("if (reg) reg->nodes++, reg->depth_max", "if (reg) reg->depth_max"),
    "census-depth-uncounted": ("if (reg) reg->nodes++, reg->depth_max = depth > reg->depth_max ? depth : reg->depth_max;", "if (reg) reg->nodes++;"),
    "census-visited-uncounted": ("    census->visited = visited;\n", ""),
    "walk-entry-chain-cut": ("static uint64_t entry_next(Ctx *c, uint64_t entry) { return rd64(c, entry + ENTRY_NEXT); }", "static uint64_t entry_next(Ctx *c, uint64_t entry) { return 0; }"),
    "walk-right-branch-lost": ("const uint64_t left = node_left(c, node), right = node_right(c, node);", "const uint64_t left = node_left(c, node), right = 0;"),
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
    "wait-removed": ("    else world_waits(now, why);", "    else if (0) world_waits(now, why);"),
    "grace-too-short": ("CLOSED_FORGET_MS = 60000,", "CLOSED_FORGET_MS = 30000,"),
    "grace-too-long": ("CLOSED_FORGET_MS = 60000,", "CLOSED_FORGET_MS = 120000,"),
    "grace-boundary": ("if (now - W.closed_ms >= CLOSED_FORGET_MS)", "if (now - W.closed_ms > CLOSED_FORGET_MS)"),
    "timer-never-cancelled": ("    if (open) {\n        W.closed_ms = W.dead_ms = 0;\n        return;\n    }\n", "    if (open) return;\n"),
    "open-tick-closes": ("    if (open) {\n        W.closed_ms = W.dead_ms = 0;\n        return;\n    }\n", "    if (open) W.closed_ms = W.dead_ms = 0;\n"),
    "timer-restarted-every-tick": ("if (!W.closed_ms) W.closed_ms = now;", "W.closed_ms = now;"),
    "end-waits": ("    world_forgets(coop_now_ms(), 0);\n", "    world_waits(coop_now_ms(), 0);\n"),
    "wait-without-holding": ("room.session[W.self] = W.session, room.holding = 1;", "room.session[W.self] = W.session;"),
    "wait-without-session": ("room.session[W.self] = W.session, room.holding = 1;", "room.holding = 1;"),
    "wait-wrong-session": ("room.session[W.self] = W.session, room.holding = 1;", "room.session[W.self] = W.session + 1, room.holding = 1;"),
    "self-not-remembered": ("    W.self = v.self, W.session = v.session;\n", ""),
    "session-not-remembered": ("W.self = v.self, W.session = v.session;", "W.self = v.self;"),
    "items-kept-while-closed": ("    memset(W.item, 0, sizeof W.item);\n    if (W.enemies_live) enemies_clear();", "    if (W.enemies_live) enemies_clear();"),
    "ticket-kept-while-closed": ("W.ticketed = 0, W.refresh_ms = W.walk_ms = 0;", "W.refresh_ms = W.walk_ms = 0;"),
    "refresh-not-at-once": ("W.ticketed = 0, W.refresh_ms = W.walk_ms = 0;", "W.ticketed = 0, W.walk_ms = 0;"),
    "walk-not-at-once": ("W.ticketed = 0, W.refresh_ms = W.walk_ms = 0;", "W.ticketed = 0, W.refresh_ms = 0;"),
    "closed-forgets-the-area": ("    policy_follow(0);\n    W.ticketed = 0,", "    policy_follow(0);\n    W.area[0] = 0;\n    W.ticketed = 0,"),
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
    "summary-breaks-held-lost": ("W.world.stats.breaks_known, coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK), b->named,", "W.world.stats.breaks_known, 0, b->named,"),
    "summary-breaks-held-is-the-rooms": ("W.world.stats.breaks_known, coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK), b->named,", "W.world.stats.breaks_known, W.world.stats.breaks_known, b->named,"),
    "set-line-silent": ("if (queued && W.trace && coop_ledger_set_head", "if (0 && queued && W.trace && coop_ledger_set_head"),
    "set-line-without-trace": ("if (queued && W.trace && coop_ledger_set_head", "if (queued && coop_ledger_set_head"),
    "set-line-before-queued": ("if (queued && W.trace && coop_ledger_set_head", "if (W.trace && coop_ledger_set_head"),
    "set-line-for-empty-sets": (" && set.breaks + set.kills > 0)", ")"),
    "set-line-kills-for-breaks": ("(unsigned)set.breaks, (unsigned)set.kills,", "(unsigned)set.kills, (unsigned)set.breaks,"),
    "set-line-held-lost": ("                coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK));\n    return queued;", "                0);\n    return queued;"),
    "set-line-wrong-member": ("breaks held %u\", member, (unsigned)set.breaks", "breaks held %u\", 1, (unsigned)set.breaks"),
    "walk-state-gate": ("if (!actor_readable(actor) || actor_state(c, actor) != STATE_IN_MAP) return K_NONE;", "if (!actor_readable(actor)) return K_NONE;"),
    # the shared Deku Baba: the Life policy
    "hold-removed": ("if ((int32_t)ch->before < 1 || !pol_get(ch->owner, &s) || !s.hold) return ch->requested;", "return ch->requested;"),
    "hold-on-a-dead-life": ("if ((int32_t)ch->before < 1 || !pol_get(ch->owner, &s) || !s.hold) return ch->requested;",
                            "if (!pol_get(ch->owner, &s) || !s.hold) return ch->requested;"),
    "hold-on-a-hit-that-is-not-lethal": ("    if ((int32_t)ch->requested > 0) return ch->requested;\n", ""),
    "hold-on-any-component": ("if ((int32_t)ch->before < 1 || !pol_get(ch->owner, &s) || !s.hold) return ch->requested;",
                              "if ((int32_t)ch->before < 1) return ch->requested;\n    if (!pol_get(ch->owner, &s)) s.kind = POL_BABA, s.hold = 1;\n    if (!s.hold) return ch->requested;"),
    "hold-request-unsigned": ("(int32_t)ch->requested > 0)", "ch->requested > 0)"),
    "heal-counted": ("if (ch->delta >= 0 || !pol_get(ch->owner, &s)", "if (ch->delta == 0 || !pol_get(ch->owner, &s)"),
    "loss-of-any-component-queued": ("if (ch->delta >= 0 || !pol_get(ch->owner, &s) || s.kind == POL_BOSS_ASLEEP) return;",
                                     "if (ch->delta >= 0) return;\n    if (!pol_get(ch->owner, &s)) s.kind = POL_BABA, s.pct = 0;\n    if (s.kind == POL_BOSS_ASLEEP) return;"),
    "loss-not-queued": ("ring_put_pct(ch->owner, points > 0xffff ? 0xffff : (uint32_t)points, s.kind == POL_BOSS_READY ? s.pct : 0);", "(void)points;"),
    "points-not-negated": ("const int64_t points = -ch->delta;", "const int64_t points = ch->delta;"),
    "second-path-uncounted": ("    if (ch->path) __atomic_fetch_add(&LP.path1, 1, __ATOMIC_RELAXED);\n", ""),
    "ring-never-full": ("if (w - r >= RING) { __atomic_fetch_add(&LP.lost, 1, __ATOMIC_RELAXED); return; }", "if (0) { return; }"),
    "ring-lost-uncounted": ("if (w - r >= RING) { __atomic_fetch_add(&LP.lost, 1, __ATOMIC_RELAXED); return; }", "if (w - r >= RING) { return; }"),
    "hits-lost-forgotten": ("W.n.hits_lost += __atomic_exchange_n(&LP.lost, 0, __ATOMIC_RELAXED);", ""),
    "hold-never-updated": ("            __atomic_store_n(&s->hold, hold, __ATOMIC_RELEASE);\n            return;", "            return;"),
    "hold-after-the-write": ("pol_set(e->actor, have && !e->dying && !e->written && !e->removed);", "pol_set(e->actor, have && !e->dying && !e->removed);"),
    "hold-never-published": ("pol_set(e->actor, have && !e->dying && !e->written && !e->removed);", "pol_set(e->actor, 0);"),
    "table-kept-when-sharing-stops": ("    W.enemies_live = 0;\n    pol_reset();\n", "    W.enemies_live = 0;\n"),
    "policy-bit-ignored": ("const int shared_e = W.enemies_ok && coop_world_on(&W.world, COOP_WORLD_ENEMIES);",
                           "const int shared_e = W.enemies_ok && coop_world_on(&W.world, COOP_WORLD_BREAKABLES);"),
    "policy-always-on": ("policy_follow(shared_e || (shared_boss && W.enemies_live));", "policy_follow(1);"),
    # the Babas follow the room's decision table: a world that waits (a gap in the offer) or stops has no Baba listed, no Life policy table and the policy off (it stays bound)
    "waiting-leaves-the-policy-on": ("policy_follow(shared_e || (shared_boss && W.enemies_live));", "policy_follow(shared_e || (shared_boss && W.enemies_live) || W.world.kept);"),
    "waiting-keeps-the-baba-list": ("    if (!shared_e && !shared_boss && W.enemies_live) enemies_clear();", "    if (!shared_e && !shared_boss && W.enemies_live && !W.world.kept) enemies_clear();"),
    "waiting-keeps-the-policy-table": ("    if (!shared_e && !shared_boss && W.enemies_live) enemies_clear();", "    if (!shared_e && !shared_boss && W.enemies_live) { memset(W.enemy, 0, sizeof W.enemy); W.enemies_live = 0; }"),
    "policy-never-off": ("    hos_oot_hits_policy_on(want);", "    hos_oot_hits_policy_on(1);"),
    "downed-guard-not-asked": ("    if (hos_oot_coop_downed_life(ch, &answer)) return answer;\n", ""),
    "downed-guard-answer-ignored": ("    if (hos_oot_coop_downed_life(ch, &answer)) return answer;", "    if (hos_oot_coop_downed_life(ch, &answer)) return ch->requested;"),
    "downed-guard-asked-last": ("    if (hos_oot_coop_downed_life(ch, &answer)) return answer;\n    if ((int32_t)ch->before < 1 || !pol_get(ch->owner, &s) || !s.hold) return ch->requested;",
                                "    if ((int32_t)ch->before < 1 || !pol_get(ch->owner, &s) || !s.hold) return hos_oot_coop_downed_life(ch, &answer) ? answer : ch->requested;"),
    "bind-result-ignored": ("W.enemies_ok = hos_oot_hits_bind(&life_policy);", "W.enemies_ok = (hos_oot_hits_bind(&life_policy), 1);"),
    "bind-skipped": ("W.enemies_ok = hos_oot_hits_bind(&life_policy);", "W.enemies_ok = 1;"),
    # listing
    "name-stick-drop-listed": ('&& strstr(name, "DekuStickDrop") == NULL', ""),
    "name-dictionary-listed": ('&& strstr(name, "Dictionary") == NULL', ""),
    "name-prefix-too-wide": ('!strncmp(name, "Enemy_Dekubaba", 14)', '!strncmp(name, "Enemy_", 6)'),
    "kind-not-wanted-listed": ("if (kind == K_NONE || !(want & (1u << kind))) return K_NONE;", "if (kind == K_NONE) return K_NONE;"),
    "enemy-life-component-unchecked": ("if (!rd_ok(life, LIFE_MAX_CELL + 8) || rd64(c, life) != LIFE_VTABLE || rd64(c, life + LIFE_OWNER) != actor) {", "if (!rd_ok(life, LIFE_MAX_CELL + 8)) {"),
    "base-from-current-life": ("if (max >= 1 && max <= COOP_WORLD_BASE_LIFE_MAX) out->base = max;", "if (0) out->base = max;"),
    "base-range-unchecked": ("if (max >= 1 && max <= COOP_WORLD_BASE_LIFE_MAX) out->base = max;", "if (max >= 1) out->base = max;"),
    "base-fallback-lost": ("else if (kind == K_ENEMY && current >= 1 && current <= COOP_WORLD_BASE_LIFE_MAX) out->base = current, out->base_from_life = 1;", ""),
    "base-fallback-unsaid": ("if (s->base_from_life)", "if (0)"),
    "list-base-ignored": ("        coop_world_enemy_list(&W.world, eid(e), (uint32_t)e->base, flags, now);\n        ReleaseSRWLockExclusive(&W.lock);",
                          "        coop_world_enemy_list(&W.world, eid(e), 1, flags, now);\n        ReleaseSRWLockExclusive(&W.lock);"),
    "fighting-always": ("(e->hit_ms && now - e->hit_ms < FIGHT_MS ? COOP_OBJ_FIGHTING : 0)", "COOP_OBJ_FIGHTING"),
    "difficulty-not-filled": ("room->difficulty = coop_world_difficulty(&offer.rules);", "room->difficulty = 0;"),
    "hit-points-wrong": ("eid(e), h.points, e->boss", "eid(e), h.points + 1, e->boss"),
    "enemy-never-unlisted": ("if (now - e->gone_ms >= UNLIST_MS) enemy_unlist(e, now);", ""),
    "respawn-not-a-new-life": ("if (e && e->number != s->number) {", "if (0) {"),
    # writes
    "lower-raises": ("if (s.dying || w->value < 1 || (int32_t)w->value >= s.life) return 0;", "if (s.dying || w->value < 1) return 0;"),
    "lower-to-zero": ("if (s.dying || w->value < 1 ||", "if (s.dying || w->value < 0 ||"),
    "lower-on-dying": ("if (s.dying || w->value < 1 ||", "if (w->value < 1 ||"),
    # a Baba is written at a death word of 0x0 as a pot is (no bit 13 is asked of an enemy either): the same gate for both kinds
    "die-needs-the-armed-bit": ("if (s.life <= 0 || s.dying) return 0;", "if (s.life <= 0 || s.dying || (kind == K_ENEMY && !(s.flags & 0x2000))) return 0;"),
    "die-on-a-dead-life": ("if (s.life <= 0 || s.dying) return 0;", "if (s.dying) return 0;"),
    "write-kind-unchecked": ("if (w->mode == WRITE_LOWER ? kind != K_ENEMY && kind != K_BOSS : kind != (w->mode == WRITE_LIFE ? K_BREAKABLE : K_ENEMY)) return 0;", ""),
    "write-mode-unchecked": ("if (!w->actor || !w->hash || (unsigned)w->mode > WRITE_TEST_LAST) return 0;", "if (!w->actor || !w->hash) return 0;"),
    "testhit-writer-mode-refused": ("(unsigned)w->mode > WRITE_TEST_LAST", "(unsigned)w->mode > WRITE_DEATH"),
    "lower-target-floor": ("const int32_t target = (int32_t)((v.remaining + COOP_WORLD_LIFE_UNIT - 1) / COOP_WORLD_LIFE_UNIT);",
                           "const int32_t target = (int32_t)(v.remaining / COOP_WORLD_LIFE_UNIT);"),
    "lower-never-written": ("if (target >= 1 && e->life > target && done < APPLY_PER_WALK) {", "if (0) {"),
    "lower-tried-when-not-lower": ("if (target >= 1 && e->life > target && done < APPLY_PER_WALK) {", "if (target >= 1 && e->life != target && done < APPLY_PER_WALK) {"),
    "totals-never-kill": ("if (room || v.remaining == 0) {", "if (room) {"),
    "death-fallback-removed": ("if (now - e->tried_ms >= APPLY_DELETE_MS) {   /* no death started: it does not die by itself */", "if (0) {"),
    "fallback-kill-untold": ("if (!e->by_room && !room && !e->told) tell_kill(e, now);", ""),
    # kill once, not for the room's death
    "kill-told-for-the-rooms-death": ("e->by_room = room != 0,", "e->by_room = 0,"),
    "kill-never-told-after-own-write": ("e->by_room = room != 0,", "e->by_room = 1,"),
    "kill-told-every-walk": ("if (!e->by_room && !e->told) tell_kill(e, now);", "if (!e->by_room) tell_kill(e, now);"),
    "kill-not-asked": ("if (!e->by_room && !e->told) tell_kill(e, now);", "if (0) tell_kill(e, now);"),
    "refusal-uncounted": ("W.n.kill_calls++, W.n.kills += sent != 0, W.n.kills_refused += refused;", "W.n.kill_calls++, W.n.kills += sent != 0;"),
    "refusal-unsaid": ("else if (W.trace && refused)", "else if (0)"),
    "kill-unsaid": ("if (W.trace && sent) hos_log(", "if (0) hos_log("),
    # the owner election's hints and the owner's change
    "hint-not-sent": ("coop_world_enemy_hint(&W.world, eid(e), mine, theirs, now);", "(void)mine, (void)theirs;"),
    "hint-distances-swapped": ("coop_world_enemy_hint(&W.world, eid(e), mine, theirs, now);", "coop_world_enemy_hint(&W.world, eid(e), theirs, mine, now);"),
    "body-stale-accepted": ("age < COOP_PLAYERS_FRESH_MS && (pose.flags & COOP_POS_IN_WORLD) &&", "(pose.flags & COOP_POS_IN_WORLD) &&"),
    "body-in-another-map-accepted": ("pose.area[0] && !strcmp(pose.area, W.area)", "1"),
    "body-slow-accepted": ("!(pose.flags & COOP_POS_SLOW) &&", ""),
    "body-not-in-world-accepted": ("(pose.flags & COOP_POS_IN_WORLD) &&", ""),
    "body-read-per-enemy": ("if (!(b->tried & (1u << member))) {", "if (1) {"),
    "owned-unsaid": ("if (!W.trace || e->type == COOP_OWNER_EV_ASKED) return;", "return;"),
    "ask-said-as-a-change": ("if (!W.trace || e->type == COOP_OWNER_EV_ASKED) return;", "if (!W.trace) return;"),
    "enemy-death-start-unsaid": ("if (W.trace && e->written && !e->death_said) {", "if (0) {"),
    "enemy-left-unsaid": ("if (W.trace && e->written && !e->left_said) {", "if (0) {"),
    # a closed gate drops the Babas, empties the Life policy's table and turns the policy off (it stays bound); a forget does the same
    "closed-keeps-the-baba-list": ("    if (W.enemies_live) enemies_clear();\n    policy_follow(0);\n    W.ticketed", "    policy_follow(0);\n    W.ticketed"),
    "closed-keeps-the-policy-table": ("    if (W.enemies_live) enemies_clear();\n    policy_follow(0);", "    if (W.enemies_live) { memset(W.enemy, 0, sizeof W.enemy); W.enemies_live = 0; }\n    policy_follow(0);"),
    "closed-leaves-the-policy-on": ("    policy_follow(0);\n    W.ticketed = 0, W.refresh_ms", "    W.ticketed = 0, W.refresh_ms"),
    "closed-keeps-the-list-flag": ("    if (W.enemies_live) enemies_clear();\n    policy_follow(0);", "    if (W.enemies_live) { memset(W.enemy, 0, sizeof W.enemy); pol_reset(); ring_drop(); }\n    policy_follow(0);"),
    # the summary's second line: what the Babas and the Life policy did
    "summary-enemies-silent": ('hos_log("coop: world: enemies listed %u,', 'if (0) hos_log("coop: world: enemies listed %u,'),
    "summary-enemies-listed-lost": ("W.n.e_listed, W.n.hits, W.n.hits_lost,", "0, W.n.hits, W.n.hits_lost,"),
    "summary-hits-lost": ("W.n.e_listed, W.n.hits, W.n.hits_lost,", "W.n.e_listed, W.n.hits, 0,"),
    "summary-written-lost": ("W.n.lowered, W.n.died, W.n.e_deleted, W.n.e_refused,", "W.n.lowered, 0, W.n.e_deleted, W.n.e_refused,"),
    "summary-kills-lost": ("W.n.kill_calls, W.n.kills, W.n.kills_refused, __atomic_load_n(&LP.asked", "W.n.kill_calls, 0, W.n.kills_refused, __atomic_load_n(&LP.asked"),
    "summary-asked-lost": ("__atomic_load_n(&LP.asked, __ATOMIC_RELAXED), __atomic_load_n(&LP.held, __ATOMIC_RELAXED),", "0, __atomic_load_n(&LP.held, __ATOMIC_RELAXED),"),
    "summary-held-lost": ("__atomic_load_n(&LP.asked, __ATOMIC_RELAXED), __atomic_load_n(&LP.held, __ATOMIC_RELAXED),", "__atomic_load_n(&LP.asked, __ATOMIC_RELAXED), 0,"),
    "summary-losses-lost": ("__atomic_load_n(&LP.losses, __ATOMIC_RELAXED), __atomic_load_n(&LP.path1, __ATOMIC_RELAXED),", "0, __atomic_load_n(&LP.path1, __ATOMIC_RELAXED),"),
    "summary-baba-census-lost": ("e->named, e->listed, e->no_placement, e->no_life, e->no_death);", "0, e->listed, e->no_placement, e->no_life, e->no_death);"),
    "summary-handovers-lost": ("W.world.stats.handovers_given, W.world.stats.handovers_taken, e->named", "0, 0, e->named"),
    "summary-handovers-swapped": ("W.world.stats.handovers_given, W.world.stats.handovers_taken, e->named", "W.world.stats.handovers_taken, W.world.stats.handovers_given, e->named"),
    "summary-second-path-lost": ("__atomic_load_n(&LP.losses, __ATOMIC_RELAXED), __atomic_load_n(&LP.path1, __ATOMIC_RELAXED),", "__atomic_load_n(&LP.losses, __ATOMIC_RELAXED), 0,"),
    "summary-lowered-lost": ("W.n.hits, W.n.hits_lost, W.n.lowered, W.n.died,", "W.n.hits, W.n.hits_lost, 0, W.n.died,"),
    # the room's decision table (decide): every row, the order of the rows, and what the layer is told
    "not-playing-runs": ('if (!playing) VERDICT(WORLD_STOPS, "the game is not being played");', 'if (0) VERDICT(WORLD_STOPS, "the game is not being played");'),
    "left-room-not-stopped": ("if ((v->state != COOP_JOINED && v->state != COOP_RECONNECTING) || v->self < 1", "if (0 || v->self < 1"),
    "member-zero-in-a-room": ("|| v->self < 1 ||", "|| v->self < 0 ||"),
    "member-id-unbounded": ("|| v->self > COOP_OWNER_MEMBERS) VERDICT(", "|| v->self > COOP_OWNER_MEMBERS + 1) VERDICT("),
    "offer-missing-forgets": ('if (!hos_oot_coop_offer(offer)) VERDICT(WORLD_WAITS, "the room\'s offer is not there");', 'if (!hos_oot_coop_offer(offer)) VERDICT(WORLD_STOPS, "the room\'s offer is not there");'),
    "offer-missing-not-checked": ("if (!hos_oot_coop_offer(offer)) VERDICT(", "if (0 && !hos_oot_coop_offer(offer)) VERDICT("),
    "unaccepted-offer-forgets": ('if (!offer->accepted) VERDICT(WORLD_WAITS, "the room\'s offer is not accepted");', 'if (!offer->accepted) VERDICT(WORLD_STOPS, "the room\'s offer is not accepted");'),
    "unaccepted-offer-not-checked": ('if (!offer->accepted) VERDICT(WORLD_WAITS, "the room\'s offer is not accepted");', 'if (0) VERDICT(WORLD_WAITS, "the room\'s offer is not accepted");'),
    "rules-read-before-the-acceptance": ('    if (!offer->accepted) VERDICT(WORLD_WAITS, "the room\'s offer is not accepted");\n',
                                         '    if (!coop_world_rule_bits(&offer->rules)) VERDICT(WORLD_STOPS, "the room\'s rule is off");\n    if (!offer->accepted) VERDICT(WORLD_WAITS, "the room\'s offer is not accepted");\n'),
    "accepted-rule-off-waits": ('if (!coop_world_rule_bits(&offer->rules)) VERDICT(WORLD_STOPS, "the room\'s rule is off");', 'if (!coop_world_rule_bits(&offer->rules)) VERDICT(WORLD_WAITS, "the room\'s rule is off");'),
    "accepted-rule-off-runs": ('if (!coop_world_rule_bits(&offer->rules)) VERDICT(WORLD_STOPS, "the room\'s rule is off");', 'if (0) VERDICT(WORLD_STOPS, "the room\'s rule is off");'),
    "rule-read-after-the-relay": ('    if (!coop_world_rule_bits(&offer->rules)) VERDICT(WORLD_STOPS, "the room\'s rule is off");\n    if (v->state == COOP_RECONNECTING) VERDICT(WORLD_WAITS, "the relay is silent");\n',
                                  '    if (v->state == COOP_RECONNECTING) VERDICT(WORLD_WAITS, "the relay is silent");\n    if (!coop_world_rule_bits(&offer->rules)) VERDICT(WORLD_STOPS, "the room\'s rule is off");\n'),
    "rule-read-after-the-ticket": ('    if (!coop_world_rule_bits(&offer->rules)) VERDICT(WORLD_STOPS, "the room\'s rule is off");\n    if (v->state == COOP_RECONNECTING) VERDICT(WORLD_WAITS, "the relay is silent");\n'
                                   '    const int ticketed = hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, 0, ticket);\n    if (ticketed < 0) VERDICT(WORLD_DEFERS, "");\n'
                                   '    if (!ticketed) VERDICT(WORLD_WAITS, "no durable ticket");\n',
                                   '    if (v->state == COOP_RECONNECTING) VERDICT(WORLD_WAITS, "the relay is silent");\n'
                                   '    const int ticketed = hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, 0, ticket);\n    if (ticketed < 0) VERDICT(WORLD_DEFERS, "");\n'
                                   '    if (!ticketed) VERDICT(WORLD_WAITS, "no durable ticket");\n'
                                   '    if (!coop_world_rule_bits(&offer->rules)) VERDICT(WORLD_STOPS, "the room\'s rule is off");\n'),
    "relay-silent-runs": ('if (v->state == COOP_RECONNECTING) VERDICT(WORLD_WAITS, "the relay is silent");', 'if (0) VERDICT(WORLD_WAITS, "the relay is silent");'),
    "relay-silent-forgets": ('if (v->state == COOP_RECONNECTING) VERDICT(WORLD_WAITS, "the relay is silent");', 'if (v->state == COOP_RECONNECTING) VERDICT(WORLD_STOPS, "the relay is silent");'),
    "no-ticket-forgets": ('VERDICT(WORLD_WAITS, "no durable ticket");', 'VERDICT(WORLD_STOPS, "no durable ticket");'),
    "stop-is-told-as-a-wait": ("    if (state == WORLD_STOPS) return 1;\n", "    if (0) return 1;\n"),
    "wait-is-told-as-a-run": ("    if (state == WORLD_WAITS) {\n        room->holding = 1;", "    if (0) {\n        room->holding = 1;"),
    "hold-without-holding-flag": ("        room->holding = 1;\n        return 1;\n", "        return 1;\n"),
    "hold-without-session": ("    room->self = v.self, room->session[v.self] = v.session;\n    if (state == WORLD_WAITS) {", "    room->self = v.self;\n    if (state == WORLD_WAITS) {"),
    "ticket-flag-not-cleared": ("    W.ticketed = 0;\n    if (state == WORLD_STOPS) return 1;\n", "    if (state == WORLD_STOPS) return 1;\n"),
    # what the trace says about the state: once for each change of the state or of its reason, with the reason spelled
    "state-said-every-refresh": ("if (state == W.said_state && !strcmp(why, W.said_why)) return;", "if (0) return;"),
    "state-reason-change-unsaid": ("if (state == W.said_state && !strcmp(why, W.said_why)) return;", "if (state == W.said_state) return;"),
    "state-not-kept": ("W.said_state = state, W.said_why = why;", "W.said_why = why;"),
    "reason-not-kept": ("W.said_state = state, W.said_why = why;", 'W.said_state = state, W.said_why = "";'),
    "state-run-unsaid": ('    if (state == WORLD_RUNS) hos_log("coop: world: the shared world runs");\n', "    if (state == WORLD_RUNS) (void)0;\n"),
    "state-said-without-trace": ("    if (!W.trace) return;\n    if (state == WORLD_RUNS)", "    if (state == WORLD_RUNS)"),
    "wait-said-as-stop": ('state == WORLD_WAITS ? "waits" : "stops"', 'state == WORLD_WAITS ? "stops" : "waits"'),
    "reason-unsaid": ('state == WORLD_WAITS ? "waits" : "stops", why);', 'state == WORLD_WAITS ? "waits" : "stops", "");'),
    "gate-wait-keeps-the-said-state": ("    if (was) W.said_state = WORLD_UNSAID;", ""),
    "gate-wait-forgets-the-said-state-always": ("    if (was) W.said_state = WORLD_UNSAID;", "    W.said_state = WORLD_UNSAID;"),
    "gate-forget-keeps-the-said-state": ("    if (had) W.said_state = WORLD_UNSAID;", ""),
    "gate-forget-forgets-the-said-state-always": ("    if (had) W.said_state = WORLD_UNSAID;", "    W.said_state = WORLD_UNSAID;"),
    # what the trace says about the breaks the layer holds: each change, N -> M
    "held-never-said": ("if (held != W.held_said) hos_log(", "if (0) hos_log("),
    "held-said-every-time": ("if (held != W.held_said) hos_log(", "if (1) hos_log("),
    "held-not-kept": ("    W.held_said = held;\n", ""),
    "held-said-without-trace": ("    if (!W.trace) return;\n    AcquireSRWLockExclusive(&W.lock);\n    const unsigned held", "    AcquireSRWLockExclusive(&W.lock);\n    const unsigned held"),
    "held-old-number-lost": ('"coop: world: breaks held %u -> %u", W.held_said, held);', '"coop: world: breaks held %u -> %u", held, held);'),
    "held-numbers-swapped": ('"coop: world: breaks held %u -> %u", W.held_said, held);', '"coop: world: breaks held %u -> %u", held, W.held_said);'),
    "held-not-said-after-a-walk": ("    say_held();\n    ReleaseSRWLockExclusive(&W.game_lock);\n}\n\nvoid hos_oot_coop_world_start", "    ReleaseSRWLockExclusive(&W.game_lock);\n}\n\nvoid hos_oot_coop_world_start"),
    "held-not-said-after-a-stop": ('(breaks held %u)", held);\n    say_held();\n}', '(breaks held %u)", held);\n}'),
    "held-not-said-after-a-wait": ("PAUSED_SAY_MS / 1000u);\n    }\n    say_held();\n}", "PAUSED_SAY_MS / 1000u);\n    }\n}"),
    # a gameplay lock that is busy when a ticket is asked is no answer (the seventh hold, h7): the room's own ticket and the members', the refresh that has none, the bound and the count
    "busy-own-ticket-waits": ('VERDICT(WORLD_DEFERS, "");', 'VERDICT(WORLD_WAITS, "no durable ticket");'),
    "busy-own-ticket-forgets": ('VERDICT(WORLD_DEFERS, "");', 'VERDICT(WORLD_STOPS, "no durable ticket");'),
    "busy-own-ticket-runs": ('VERDICT(WORLD_DEFERS, "");', 'VERDICT(WORLD_RUNS, "");'),
    "own-ticket-plain-call": ("hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, 0, ticket)", "hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_WORLD, 0, ticket)"),
    "member-tickets-plain-call": ("hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, (unsigned)m, &t)", "hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_WORLD, (unsigned)m, &t)"),
    "busy-member-ticket-drops-the-member": ("        if (given < 0) state = WORLD_DEFERS;\n        else if (given)", "        if (given < 0) (void)0;\n        else if (given)"),
    "busy-member-ticket-accepts-the-member": ("        if (given < 0) state = WORLD_DEFERS;\n        else if (given)", "        if (given < 0) room->accepted |= 1u << m;\n        else if (given)"),
    "busy-member-ticket-forgets": ("if (given < 0) state = WORLD_DEFERS;", "if (given < 0) state = WORLD_STOPS;"),
    "busy-member-ticket-waits": ("if (given < 0) state = WORLD_DEFERS;", "if (given < 0) state = WORLD_WAITS;"),
    "busy-clears-the-ticket-flag": ("TICKET_BUSY_MS) return 0;", "TICKET_BUSY_MS) { W.ticketed = 0; return 0; }"),
    "busy-says-waits": ("TICKET_BUSY_MS) return 0;", 'TICKET_BUSY_MS) { say_state(WORLD_WAITS, "no durable ticket"); return 0; }'),
    "busy-updates-the-layer": ("TICKET_BUSY_MS) return 0;", "TICKET_BUSY_MS) return 1;"),
    "refresh-answer-ignored": ("if (refresh(now, 1, &room)) {", "if (refresh(now, 1, &room) || 1) {"),
    "busy-bound-never": ("if (now - W.busy_ms < TICKET_BUSY_MS) return 0;", "if (1) return 0;"),
    "busy-bound-at-once": ("if (now - W.busy_ms < TICKET_BUSY_MS) return 0;", "if (0) return 0;"),
    "busy-bound-one-ms-late": ("if (now - W.busy_ms < TICKET_BUSY_MS) return 0;", "if (now - W.busy_ms <= TICKET_BUSY_MS) return 0;"),
    "busy-bound-two-seconds": ("TICKET_BUSY_MS = 3000", "TICKET_BUSY_MS = 2000"),
    "busy-bound-four-seconds": ("TICKET_BUSY_MS = 3000", "TICKET_BUSY_MS = 4000"),
    "busy-count-never-starts": ("        if (!W.busy_ms) W.busy_ms = now;\n", ""),
    "busy-count-restarts-at-each-refresh": ("if (!W.busy_ms) W.busy_ms = now;", "W.busy_ms = now;"),
    "busy-count-not-ended-by-an-answer": ("    } else W.busy_ms = 0;\n", "    }\n"),
    "busy-count-not-ended-by-a-gate": ("    W.busy_ms = 0;   /* (the count of refreshes that found the gameplay lock busy ends with the gate: the lock was not asked meanwhile) */\n", ""),
    "busy-wait-keeps-the-members-it-found": ("        memset(room, 0, sizeof *room);\n        state = WORLD_WAITS,", "        state = WORLD_WAITS,"),
    "busy-reason-spelled": ('stayed busy for 3 s";', 'stayed busy for 4 s";'),
    # Queen Gohma, looked at (round 3's observation): the exact name, what her actor shows, the first line, the changes, the second between two lines, the resets, and that nothing is listed
    "boss-name-spelled": ('#define BOSS_NAME "Enemy_DungeonBoss_Gohma"', '#define BOSS_NAME "Enemy_DungeonBoss_Gohm"'),
    "boss-name-prefix": ("strcmp(actor_name(c, actor, name, sizeof name), BOSS_NAME)) return;", "strncmp(actor_name(c, actor, name, sizeof name), BOSS_NAME, strlen(BOSS_NAME))) return;"),
    "boss-only-in-the-map": ("if (k->found || strcmp(actor_name(c, actor, name, sizeof name), BOSS_NAME)) return;",
                             "if (k->found || actor_state(c, actor) != STATE_IN_MAP || strcmp(actor_name(c, actor, name, sizeof name), BOSS_NAME)) return;"),
    "boss-last-of-the-name-stands": ("if (k->found || strcmp(actor_name(c, actor, name, sizeof name), BOSS_NAME)) return;", "if (strcmp(actor_name(c, actor, name, sizeof name), BOSS_NAME)) return;"),
    "boss-entry-without-trace": ("if (W.trace) boss_entry(c, &census->boss, actor);", "if (1) boss_entry(c, &census->boss, actor);"),
    "boss-entry-census-only": ("if (W.trace) boss_entry(c, &census->boss, actor);", "if (reg) boss_entry(c, &census->boss, actor);"),
    "boss-entry-never": ("            if (W.trace) boss_entry(c, &census->boss, actor);\n", ""),
    "boss-note-never": ("        boss_note(&census.boss, link, now);   /* (without the trace the walk read nothing of her: boss_entry is not called) */\n", ""),
    "boss-hash-unread": ("k->hash = rd_ok(record + RECORD_HASH, 8) ? rd64(c, record + RECORD_HASH) : ~0ULL;", "k->hash = ~0ULL;"),
    "boss-state-unread": ("k->state = actor_state(c, actor);", "k->state = 4;"),
    "boss-place-unread": ("k->pos[i] = rdf(c, actor + A_POS + 4u * (unsigned)i);", "k->pos[i] = 0;"),
    "boss-number-unread": ("k->found = 1, k->number = rd32(c, actor + A_ID),", "k->found = 1, k->number = 0,"),
    "boss-life-from-the-maximum": ("k->life = (int32_t)rd32(c, cell + CELL_VALUE);", "k->life = (int32_t)rd32(c, top + CELL_VALUE);"),
    "boss-maximum-unread": ("k->max = (int32_t)rd32(c, top + CELL_VALUE);", "k->max = 0;"),
    "boss-death-word-unread": ("k->flags = rd32(c, death + DEATH_FLAGS);", "k->flags = 0;"),
    "boss-verb-unread": ("k->verb = rd32(c, bsa + BSA_VERB);", "k->verb = 0;"),
    "boss-verb-offset": ("BSA_VERB = 0x28", "BSA_VERB = 0x2c"),
    "boss-bsa-offset": ("PARTS_BSA = 0x188", "PARTS_BSA = 0x190"),
    "boss-life-class-unchecked": ("k->known = k->vtable == LIFE_VTABLE && k->owner == actor;", "k->known = 1;"),
    "boss-life-owner-unchecked": ("k->known = k->vtable == LIFE_VTABLE && k->owner == actor;", "k->known = k->vtable == LIFE_VTABLE;"),
    "boss-life-vtable-unchecked": ("k->known = k->vtable == LIFE_VTABLE && k->owner == actor;", "k->known = k->owner == actor;"),
    "boss-life-note-always": ("if (k->life_seen && !k->known)", "if (k->life_seen)"),
    "boss-life-never-none": ("if (rd_ok(life, LIFE_MAX_CELL + 8)) {\n        const uint64_t cell = rd64(c, life + LIFE_CELL), top", "if (1) {\n        const uint64_t cell = rd64(c, life + LIFE_CELL), top"),
    "boss-cell-unchecked": ("if (rd_ok(cell, CELL_VALUE + 4)) k->cell_ok = 1,", "if (1) k->cell_ok = 1,"),
    "boss-maximum-unchecked": ("if (rd_ok(top, CELL_VALUE + 4)) k->max_ok = 1,", "if (1) k->max_ok = 1,"),
    "boss-death-unchecked": ("if (rd_ok(death, DEATH_FLAGS + 4)) k->death_ok = 1,", "if (1) k->death_ok = 1,"),
    "boss-brain-unchecked": ("if (rd_ok(bsa, BSA_VERB + 4)) k->verb_ok = 1,", "if (1) k->verb_ok = 1,"),
    "boss-placement-none-printed": ("if (k->hash != ~0ULL && k->hash) snprintf(placement", "if (1) snprintf(placement"),
    "boss-placement-zero-printed": ("if (k->hash != ~0ULL && k->hash) snprintf(placement", "if (k->hash != ~0ULL) snprintf(placement"),
    "boss-placement-ones-printed": ("if (k->hash != ~0ULL && k->hash) snprintf(placement", "if (k->hash) snprintf(placement"),
    "boss-placement-width": ('"placement %016llx", (unsigned long long)k->hash', '"placement %llx", (unsigned long long)k->hash'),
    "boss-note-found-unchecked": ("static void boss_note(const BossLook *k, const float link[3], uint64_t now) {\n    if (!k->found) return;",
                                  "static void boss_note(const BossLook *k, const float link[3], uint64_t now) {\n    if (0) return;"),
    "boss-first-silent": ("if (!then->found || k->number != then->number) {", "if (0) {"),
    "boss-first-every-walk": ("if (!then->found || k->number != then->number) {", "if (1) {"),
    "boss-new-actor-not-first": ("if (!then->found || k->number != then->number) {", "if (!then->found) {"),
    "boss-first-line-silent": ('hos_log("coop: world: boss %s: first seen:', 'if (0) hos_log("coop: world: boss %s: first seen:'),
    "boss-first-spelled": ('"coop: world: boss %s: first seen: state %u, at', '"coop: world: boss %s: seen: state %u, at'),
    "boss-first-look-not-kept": ("*then = *k, W.boss.said_ms = now;\n        return;", "W.boss.said_ms = now;\n        return;"),
    "boss-first-time-not-kept": ("*then = *k, W.boss.said_ms = now;\n        return;", "*then = *k;\n        return;"),
    "boss-change-look-not-kept": ("    *then = *k, W.boss.said_ms = now;\n}", "    W.boss.said_ms = now;\n}"),
    "boss-change-time-not-kept": ("    *then = *k, W.boss.said_ms = now;\n}", "    *then = *k;\n}"),
    "boss-change-silent": ('    hos_log("coop: world: boss %s: state %u -> %u,', '    if (0) hos_log("coop: world: boss %s: state %u -> %u,'),
    "boss-change-ignores-state": ("(k->state == then->state && ", "(1 && "),
    "boss-change-ignores-life": ("!strcmp(life, then_life)", "1"),
    "boss-change-ignores-death-word": ("!strcmp(death, then_death)", "1"),
    "boss-change-ignores-verb": ("!strcmp(verb, then_verb)", "1"),
    "boss-change-every-walk": ("|| (k->state == then->state && !strcmp(life, then_life) && !strcmp(death, then_death) && !strcmp(verb, then_verb))) return;", ") return;"),
    "boss-change-states-swapped": ("(unsigned)then->state, (unsigned)k->state,", "(unsigned)k->state, (unsigned)k->state,"),
    "boss-change-death-swapped": ("then_death, death, then_life, life, then_verb, verb,", "death, death, then_life, life, then_verb, verb,"),
    "boss-change-life-swapped": ("then_death, death, then_life, life, then_verb, verb,", "then_death, death, life, life, then_verb, verb,"),
    "boss-change-verb-swapped": ("then_death, death, then_life, life, then_verb, verb,", "then_death, death, then_life, life, verb, verb,"),
    "boss-first-distance-wrong": ("k->pos[0], k->pos[1], k->pos[2], dist(k->pos, link), placement,", "k->pos[0], k->pos[1], k->pos[2], dist(k->pos, k->pos), placement,"),
    "boss-change-distance-wrong": ("then_verb, verb, dist(k->pos, link));", "then_verb, verb, dist(k->pos, k->pos));"),
    "boss-say-without-limit": ("if (now - W.boss.said_ms < BOSS_SAY_MS || (", "if (("),
    "boss-say-half-second": ("BOSS_SAY_MS = 1000", "BOSS_SAY_MS = 500"),
    "boss-say-two-seconds": ("BOSS_SAY_MS = 1000", "BOSS_SAY_MS = 2000"),
    "boss-deferred-change-lost": ("    if (now - W.boss.said_ms < BOSS_SAY_MS || (k->state == then->state && ",
                                  "    if (now - W.boss.said_ms < BOSS_SAY_MS) { *then = *k; return; }\n    if ((k->state == then->state && "),
    "boss-life-text-none": ('if (!k->life_seen) { snprintf(out, cap, "none"); return; }', 'if (0) { snprintf(out, cap, "none"); return; }'),
    "boss-life-text-cell": ('if (k->cell_ok) snprintf(now, sizeof now, "%d", (int)k->life);', 'snprintf(now, sizeof now, "%d", (int)k->life);'),
    "boss-life-text-maximum": ('if (k->max_ok) snprintf(top, sizeof top, "%d", (int)k->max);', 'snprintf(top, sizeof top, "%d", (int)k->max);'),
    "boss-word-text-none": ('if (ok) snprintf(out, cap, "0x%x", (unsigned)word);', 'if (1) snprintf(out, cap, "0x%x", (unsigned)word);'),
    "boss-word-text-bare": ('"0x%x", (unsigned)word', '"%x", (unsigned)word'),
    "boss-forgotten-at-an-area-change": ("        memset(&W.boss, 0, sizeof W.boss);   /* (another area is another registry: Queen Gohma, if she is in it, is met again) */\n", ""),
    "boss-listed-as-an-enemy": ('return !strncmp(name, "Enemy_Dekubaba", 14) && strstr(name, "DekuStickDrop") == NULL && strstr(name, "Dictionary") == NULL;',
                                'return (!strncmp(name, "Enemy_Dekubaba", 14) && strstr(name, "DekuStickDrop") == NULL && strstr(name, "Dictionary") == NULL) || !strcmp(name, "Enemy_DungeonBoss_Gohma");'),
    # Queen Gohma shared (round 3's adapter): listing, readiness, the policy's boss branch, the writer's death, the walk's carrying out
    "gohma-name-by-prefix": ("return !strcmp(name, BOSS_NAME) && W.boss_ok", "return !strncmp(name, BOSS_NAME, strlen(BOSS_NAME)) && W.boss_ok"),
    "gohma-in-any-map": (" && W.boss_ok && !strcmp(W.area, BOSS_AREA); }", " && W.boss_ok; }"),
    "gohma-map-by-prefix": ("!strcmp(W.area, BOSS_AREA); }", "!strncmp(W.area, BOSS_AREA, 12); }"),
    "gohma-listed-without-the-death-routine": ("&& W.boss_ok && !strcmp(W.area, BOSS_AREA); }", "&& !strcmp(W.area, BOSS_AREA); }"),
    "gohma-base-from-her-life": ("else if (kind == K_ENEMY && current >= 1", "else if (current >= 1"),
    "gohma-verb-not-read": ("if (rd_ok(bsa, BSA_VERB + 4)) out->verb", "if (0 && rd_ok(bsa, BSA_VERB + 4)) out->verb"),
    "gohma-listed-as-an-ordinary-enemy": ("| (boss ? COOP_OBJ_BOSS : 0);", "| 0;"),
    "gohma-class-not-kept": ("e->boss = (uint8_t)boss;", "e->boss = 0;"),
    "gohma-not-noted": ("if (s->kind != K_ENEMY && s->kind != K_BOSS) continue;", "if (s->kind != K_ENEMY) continue;"),
    "gohma-readiness-not-observed": ("        if (boss) boss_ready(e, s, flags, now);\n", ""),
    "gohma-ready-without-a-sighting-asleep": ("if (o->pre_seen && !o->ready) {", "if (!o->ready) {"),
    "gohma-ready-only-in-the-hang": ("s->verb == VERB_HANG || s->verb == VERB_LAND", "s->verb == VERB_HANG"),
    "gohma-ready-only-on-the-next-verb": ("s->verb == VERB_HANG || s->verb == VERB_LAND", "s->verb == VERB_LAND"),
    "gohma-asleep-again-keeps-ready": ("o->pre_seen = 1, o->ready = 0, o->said = 0;", "o->pre_seen = 1, o->said = 0;"),
    "gohma-never-asleep-said-every-walk": ("} else if (!o->pre_seen && !o->said) {", "} else if (!o->pre_seen) {"),
    "gohma-new-actor-keeps-the-sighting": ("if (!o->seen || o->number != s->number) {", "if (!o->seen) {"),
    "gohma-ready-not-told": ("ready = coop_world_enemy_ready(&W.world, eid(e), 1, now);", "ready = 0;"),
    "gohma-layer-latch-never-let-go": ("if (ready && !W.bobs.ready) {", "if (0 && ready && !W.bobs.ready) {"),
    "gohma-ready-not-counted": ("        W.n.b_ready += ready != 0;\n", ""),
    "gohma-map-change-keeps-the-sighting": ("if (strcmp(W.bobs.area, area)) memset(&W.bobs, 0, sizeof W.bobs);", ""),
    "gohma-pause-forgets-the-sighting": ("if (strcmp(W.bobs.area, area)) memset(&W.bobs, 0, sizeof W.bobs);", "if (1) memset(&W.bobs, 0, sizeof W.bobs);"),
    "gohma-hard-stop-keeps-the-sighting": ("    if (!timed) memset(&W.bobs, 0, sizeof W.bobs);", ""),
    "gohma-timed-forget-forgets-the-sighting": ("if (!timed) memset(&W.bobs, 0, sizeof W.bobs);", "memset(&W.bobs, 0, sizeof W.bobs);"),
    "gohma-policy-never-scales": ("if (s.kind == POL_BOSS_READY && (int32_t)ch->requested < (int32_t)ch->before) return boss_cell(ch, &s);", ""),
    "gohma-policy-scales-a-sleeping-copy": ("if (s.kind == POL_BOSS_READY && (int32_t)ch->requested", "if (s.kind != POL_BABA && (int32_t)ch->requested"),
    "gohma-policy-scales-a-heal": ("s.kind == POL_BOSS_READY && (int32_t)ch->requested < (int32_t)ch->before)", "s.kind == POL_BOSS_READY && (int32_t)ch->requested != (int32_t)ch->before)"),
    "gohma-cell-rounds-down": ("(int64_t)(left + COOP_WORLD_LIFE_UNIT - 1) / COOP_WORLD_LIFE_UNIT", "(int64_t)left / COOP_WORLD_LIFE_UNIT"),
    "gohma-cell-may-be-0": ("    if (cell < 1) cell = 1;\n", ""),
    "gohma-cell-loses-more-than-the-game": ("    if (cell < wanted) cell = wanted;\n", ""),
    "gohma-cell-above-her-life": ("    if (cell > before) cell = before;\n", ""),
    "gohma-scaled-at-100": ("(uint32_t)lost, s->pct, 0, NULL)", "(uint32_t)lost, 100, 0, NULL)"),
    "gohma-scaled-by-one-point": ("const int64_t lost = (int64_t)before - (int64_t)wanted;", "const int64_t lost = 1;"),
    "gohma-scaled-not-counted": ("    __atomic_fetch_add(&LP.scaled, 1, __ATOMIC_RELAXED);\n", ""),
    "gohma-lethal-not-counted-held": ("if (wanted < 1) __atomic_fetch_add(&LP.held, 1, __ATOMIC_RELAXED);", ""),
    "gohma-sleeping-copy-losses-counted": ("|| s.kind == POL_BOSS_ASLEEP) return;", ") return;"),
    "gohma-queue-loses-the-percentage": ("s.kind == POL_BOSS_READY ? s.pct : 0);", "0);"),
    "gohma-baba-queue-gets-a-percentage": ("s.kind == POL_BOSS_READY ? s.pct : 0);", "s.kind == POL_BOSS_READY ? s.pct : 7);"),
    "gohma-slot-keeps-its-remainder": ("__atomic_store_n(&s->kind, kind, __ATOMIC_RELAXED), __atomic_store_n(&s->rem, rem, __ATOMIC_RELAXED), __atomic_store_n(&s->pct, pct, __ATOMIC_RELAXED);\n            __atomic_store_n(&s->hold, hold, __ATOMIC_RELEASE);",
                                       "__atomic_store_n(&s->kind, kind, __ATOMIC_RELAXED), __atomic_store_n(&s->pct, pct, __ATOMIC_RELAXED);\n            __atomic_store_n(&s->hold, hold, __ATOMIC_RELEASE);"),
    "gohma-slot-keeps-its-kind": ("__atomic_store_n(&s->kind, kind, __ATOMIC_RELAXED), __atomic_store_n(&s->rem, rem, __ATOMIC_RELAXED), __atomic_store_n(&s->pct, pct, __ATOMIC_RELAXED);\n            __atomic_store_n(&s->hold, hold, __ATOMIC_RELEASE);",
                                  "__atomic_store_n(&s->rem, rem, __ATOMIC_RELAXED), __atomic_store_n(&s->pct, pct, __ATOMIC_RELAXED);\n            __atomic_store_n(&s->hold, hold, __ATOMIC_RELEASE);"),
    "gohma-slot-keeps-its-percentage": ("__atomic_store_n(&s->kind, kind, __ATOMIC_RELAXED), __atomic_store_n(&s->rem, rem, __ATOMIC_RELAXED), __atomic_store_n(&s->pct, pct, __ATOMIC_RELAXED);\n            __atomic_store_n(&s->hold, hold, __ATOMIC_RELEASE);",
                                        "__atomic_store_n(&s->kind, kind, __ATOMIC_RELAXED), __atomic_store_n(&s->rem, rem, __ATOMIC_RELAXED);\n            __atomic_store_n(&s->hold, hold, __ATOMIC_RELEASE);"),
    "gohma-new-slot-has-no-kind": ("    PolSlot *s = &LP.slot[free_slot];\n    __atomic_store_n(&s->kind, kind, __ATOMIC_RELAXED), __atomic_store_n(&s->rem, rem, __ATOMIC_RELAXED)",
                                   "    PolSlot *s = &LP.slot[free_slot];\n    (void)kind, __atomic_store_n(&s->rem, rem, __ATOMIC_RELAXED)"),
    "gohma-not-walked-as-an-enemy": ("else if ((kind == K_ENEMY || kind == K_BOSS) && ne < ENEMIES) ne++, n++;", "else if (kind == K_ENEMY && ne < ENEMIES) ne++, n++;"),
    "gohma-no-room-in-a-bosses-only-walk": ("((want & (WANT_E | WANT_BOSS)) && ne < ENEMIES)", "((want & WANT_E) && ne < ENEMIES)"),
    "gohma-not-wanted": ("| (shared_boss ? WANT_BOSS : 0)", ""),
    "gohma-walk-needs-enemies": ("if ((shared_b || shared_e || shared_boss) && W.ticketed", "if ((shared_b || shared_e) && W.ticketed"),
    "gohma-noted-only-with-enemies": ("        if (shared_e || shared_boss) {\n            Bodies", "        if (shared_e) {\n            Bodies"),
    "gohma-cleared-in-a-bosses-only-room": ("if (!shared_e && !shared_boss && W.enemies_live) enemies_clear();", "if (!shared_e && W.enemies_live) enemies_clear();"),
    "gohma-policy-off-in-a-bosses-only-room": ("policy_follow(shared_e || (shared_boss && W.enemies_live));", "policy_follow(shared_e);"),
    "gohma-bit-32-not-read": ("const int shared_boss = W.enemies_ok && coop_world_on(&W.world, COOP_WORLD_BOSSES);", "const int shared_boss = W.enemies_ok && coop_world_on(&W.world, COOP_WORLD_ENEMIES);"),
    "gohma-carried-out-as-a-baba": ("        if (e->boss) {\n            carry_boss(c, e, have, &v, room, &done, now);\n            continue;\n        }\n", ""),
    "gohma-asked-when-dying": ("const int alive = have && !e->dying && !e->removed;", "const int alive = have && !e->removed;"),
    "gohma-new-life-not-seen": ("if (have && v->gen != e->gen) {", "if (0) {"),
    "gohma-lowered-asleep": ("if (alive && v->ready && !room) {", "if (alive && !room) {"),
    "gohma-lowered-when-killed": ("if (alive && v->ready && !room) {", "if (alive && v->ready) {"),
    "gohma-lowered-to-0": ("target >= 1 && e->life > target && *done <", "e->life > target && *done <"),
    "gohma-not-asked-when-killed": ("if (alive && (room || v->remaining == 0)) boss_ask_death", "if (alive && (v->remaining == 0)) boss_ask_death"),
    "gohma-not-asked-when-all-counted": ("if (alive && (room || v->remaining == 0)) boss_ask_death", "if (alive && (room)) boss_ask_death"),
    "gohma-held-when-dying": ("pol_publish(e->actor, alive, v->ready ?", "pol_publish(e->actor, 1, v->ready ?"),
    "gohma-readiness-swapped-in-the-policy": ("v->ready ? POL_BOSS_READY : POL_BOSS_ASLEEP, v->remaining, v->pct);", "v->ready ? POL_BOSS_ASLEEP : POL_BOSS_READY, v->remaining, v->pct);"),
    "gohma-policy-told-no-remainder": ("POL_BOSS_ASLEEP, v->remaining, v->pct);", "POL_BOSS_ASLEEP, 0, v->pct);"),
    "gohma-policy-told-no-percentage": ("POL_BOSS_ASLEEP, v->remaining, v->pct);", "POL_BOSS_ASLEEP, v->remaining, 100);"),
    "gohma-death-given-up-never": ("    if (e->gave_up) return;\n", ""),
    "gohma-death-ignores-events": ("if (!events_idle(c)) {", "if (0) {"),
    "gohma-death-waits-said-every-walk": ("if (!e->wait_said && W.trace) hos_log", "if (W.trace) hos_log"),
    "gohma-death-age-from-the-start": ("    if (!e->tried_ms) e->tried_ms = now;\n    if (now - e->tried_ms >= DEATH_AGE_MS) {", "    if (now - e->tried_ms >= DEATH_AGE_MS) {"),
    "gohma-death-never-given-up": ("now - e->tried_ms >= DEATH_AGE_MS", "now - e->tried_ms >= 100 * DEATH_AGE_MS"),
    "gohma-death-asked-every-walk": ("(e->asked_ms && now - e->asked_ms < DEATH_RETRY_MS) || *done >= APPLY_PER_WALK", "*done >= APPLY_PER_WALK"),
    "gohma-death-asked-once": ("e->asked_ms && now - e->asked_ms < DEATH_RETRY_MS", "e->asked_ms"),
    "gohma-death-ask-not-remembered": ("e->asked_ms = now, e->asks++, (*done)++, W.n.b_asked++, W.n.died", "e->asks++, (*done)++, W.n.b_asked++, W.n.died"),
    "gohma-death-by-room-forgotten": ("e->by_room = room != 0;\n        e->asked_ms", "e->by_room = 0;\n        e->asked_ms"),
    "gohma-death-by-room-always": ("e->by_room = room != 0;\n        e->asked_ms", "e->by_room = 1;\n        e->asked_ms"),
    "gohma-death-every-answer-counted": ("W.n.died += W.death_answer != 0;", "W.n.died += 1;"),
    "gohma-death-reasons-swapped": ('room ? "the room killed her" : "all her life is counted", (unsigned)W.death_answer', 'room ? "all her life is counted" : "the room killed her", (unsigned)W.death_answer'),
    "gohma-events-always-idle": ("return rd_ok(events, 112) && !rd64(c, events + 104);", "return 1;"),
    "gohma-events-unreadable-idle": ("return rd_ok(events, 112) && !rd64(c, events + 104);", "return !rd64(c, events + 104);"),
    "gohma-writer-mode-refused": ("(unsigned)w->mode > WRITE_TEST_LAST", "(unsigned)w->mode > WRITE_DIE"),
    "gohma-writer-does-not-see-her": ("seen_of(c, w->actor, WANT_B | WANT_E | WANT_BOSS, &s, NULL)", "seen_of(c, w->actor, WANT_B | WANT_E, &s, NULL)"),
    "gohma-writer-deletes-her": ("        if (kind == K_BOSS) return 0;   /* she is never deleted", "        if (0) return 0;   /* she is never deleted"),
    "gohma-writer-death-for-any-kind": ("if (kind != K_BOSS || s.dying || !a64_lookup(DEATH_REQUEST_FN)) return 0;", "if (s.dying || !a64_lookup(DEATH_REQUEST_FN)) return 0;"),
    "gohma-writer-death-when-dying": ("if (kind != K_BOSS || s.dying || !a64_lookup(DEATH_REQUEST_FN)) return 0;", "if (kind != K_BOSS || !a64_lookup(DEATH_REQUEST_FN)) return 0;"),
    "gohma-writer-death-without-the-routine": ("if (kind != K_BOSS || s.dying || !a64_lookup(DEATH_REQUEST_FN)) return 0;", "if (kind != K_BOSS || s.dying) return 0;"),
    "gohma-death-reason": ("{.x = {death, DEATH_REASON, 0, W.test_death == TEST_DEATH_FORCE}}", "{.x = {death, DEATH_REASON + 1, 0, W.test_death == TEST_DEATH_FORCE}}"),
    "gohma-death-arg": ("{.x = {death, DEATH_REASON, 0, W.test_death == TEST_DEATH_FORCE}}", "{.x = {death, DEATH_REASON, 1, W.test_death == TEST_DEATH_FORCE}}"),
    "gohma-death-force": ("{.x = {death, DEATH_REASON, 0, W.test_death == TEST_DEATH_FORCE}}", "{.x = {death, DEATH_REASON, 0, 1}}"),
    "gohma-death-on-the-actor": ("{.x = {death, DEATH_REASON, 0, W.test_death == TEST_DEATH_FORCE}}", "{.x = {w->actor, DEATH_REASON, 0, W.test_death == TEST_DEATH_FORCE}}"),
    "gohma-writer-lowers-no-boss": ("w->mode == WRITE_LOWER ? kind != K_ENEMY && kind != K_BOSS :", "w->mode == WRITE_LOWER ? kind != K_ENEMY :"),
    "gohma-writer-writes-her-cell-0": ("(w->mode == WRITE_LIFE ? K_BREAKABLE : K_ENEMY))", "(w->mode == WRITE_LIFE ? K_BREAKABLE : w->mode == WRITE_DIE ? kind : K_ENEMY))"),
    "gohma-started-without-the-routine": ("W.boss_ok = W.known && a64_lookup(DEATH_REQUEST_FN) != NULL;", "W.boss_ok = W.known;"),
    "gohma-hit-counted-at-the-rooms-percentage": ("e->boss ? h.pct : 0", "0"),
    "gohma-line-listing": ("lists a boss at", "lists a bos at"),
    "gohma-line-ready": ("this game's copy is in the fight (ready)", "this game's copy is in the fight"),
    "gohma-line-asleep-again": ("asleep again: not ready (a new visit)", "asleep again"),
    "gohma-line-restarted": ("her life restarted (generation %u)", "her life restarts (generation %u)"),
    "gohma-line-waits": ("her death waits: an event plays", "her death waits"),
    "gohma-line-given-up": ("given up (she is never deleted)", "given up"),
    "gohma-line-hit": ("a hit of %u points counts %u units at %u%% (%u listers)", "a hit of %u points counts %u units at %u%% (%u players)"),
    # a hit counted before the owner's percentage reached this game says so
    "provisional-hit-not-said": ("const char *const prov = have && v.provisional ?", "const char *const prov = have && 0 ?"),
    "provisional-said-for-every-hit": ("const char *const prov = have && v.provisional ?", "const char *const prov = have ?"),
    "provisional-words": ("(provisional: this game does not own it and the owner's percentage has not reached it)", "(provisional)"),
    "provisional-not-said-of-a-boss": ("had && v0.remaining >= left ? v0.remaining - left : 0, v.pct, v.listers, left, v.base, prov);", "had && v0.remaining >= left ? v0.remaining - left : 0, v.pct, v.listers, left, v.base, \"\");"),
    "provisional-not-said-of-a-baba": ("h.points, coop_world_scaled_damage(h.points, v.pct), v.pct, players, left, v.base, prov);", "h.points, coop_world_scaled_damage(h.points, v.pct), v.pct, players, left, v.base, \"\");"),
    # the damage the local Link takes (rule 52)
    "damage-rule-not-read": ("W.damage_rule = (int)coop_world_damage_rule(&offer.rules);", "W.damage_rule = 0;"),
    "damage-rule-always-on": ("W.damage_rule = (int)coop_world_damage_rule(&offer.rules);", "W.damage_rule = 1;"),
    "damage-not-published": ("            if (W.damage_rule) damage_publish();\n", ""),
    "damage-not-ended-with-the-rule": ("if (!(W.damage_rule && (shared_e || shared_boss))) __atomic_store_n(&DM.pct, 100, __ATOMIC_RELAXED), __atomic_store_n(&DM.carry, 0, __ATOMIC_RELAXED);", ""),
    "damage-world-not-required": ("if (!(W.damage_rule && (shared_e || shared_boss)))", "if (!W.damage_rule)"),
    "damage-carry-kept-when-off": ("__atomic_store_n(&DM.pct, 100, __ATOMIC_RELAXED), __atomic_store_n(&DM.carry, 0, __ATOMIC_RELAXED);   /* (no rule", "__atomic_store_n(&DM.pct, 100, __ATOMIC_RELAXED);   /* (no rule"),
    "damage-gate-keeps-the-percentage": ("static void drop_listing(void) {\n    __atomic_store_n(&DM.pct, 100, __ATOMIC_RELAXED), __atomic_store_n(&DM.carry, 0, __ATOMIC_RELAXED);", "static void drop_listing(void) {\n    (void)0;"),
    "damage-gate-keeps-the-carry": ("static void drop_listing(void) {\n    __atomic_store_n(&DM.pct, 100, __ATOMIC_RELAXED), __atomic_store_n(&DM.carry, 0, __ATOMIC_RELAXED);", "static void drop_listing(void) {\n    __atomic_store_n(&DM.pct, 100, __ATOMIC_RELAXED);"),
    "damage-boss-count-is-the-players": ("boss = 1, members = v.pct / 100u;", "boss = 1, members = coop_world_players(&W.world);"),
    "damage-boss-cap-lost": ("boss = 1, members = v.pct / 100u;", "boss = 0, members = v.pct / 100u;"),
    "damage-boss-asleep-counts": ("|| !v.ready || !v.started) continue;", "|| !v.started) continue;"),
    "damage-boss-unstarted-counts": ("|| !v.ready || !v.started) continue;", "|| !v.ready) continue;"),
    "damage-no-players-count": ("if (!boss) members = coop_world_players(&W.world);", "if (!boss) members = 1;"),
    "damage-hook-no-carry": ("coop_world_damage_scaled(hit, pct, carry, &rest)", "coop_world_damage_scaled(hit, pct, 0, &rest)"),
    "damage-hook-carry-not-kept": ("    while (!__atomic_compare_exchange_n(&DM.carry, &carry, rest, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED));", "    while (0);"),
    "damage-hook-ignores-the-percentage": ("coop_world_damage_scaled(hit, pct, carry, &rest)", "coop_world_damage_scaled(hit, 100, carry, &rest)"),
    # K1: a gate closed for 6 s says paused to the room (the layer waits and its owner engine cannot)
    "status-not-said-by-the-gate": ("const int said = status ? coop_world_status(&W.world, status, now) : 0;", "const int said = 0;"),
    "status-said-at-once": ("now - W.closed_ms >= PAUSED_SAY_MS ? COOP_OWNER_ST_PAUSED : 0;", "now - W.closed_ms >= 0 ? COOP_OWNER_ST_PAUSED : 0;"),
    "status-said-after-5-s": ("PAUSED_SAY_MS = 6000,", "PAUSED_SAY_MS = 5000,"),
    "status-said-after-8-s": ("PAUSED_SAY_MS = 6000,", "PAUSED_SAY_MS = 8000,"),
    "status-is-loading-not-paused": ("now - W.closed_ms >= PAUSED_SAY_MS ? COOP_OWNER_ST_PAUSED : 0;", "now - W.closed_ms >= PAUSED_SAY_MS ? COOP_OWNER_ST_LOADING : 0;"),
    "status-line-not-said": ("if (said && W.trace) {", "if (0 && said && W.trace) {"),
    "status-line-said-every-frame": ("if (said && W.trace) {", "if (W.trace) {"),
    "status-line-spelled": ("its status, paused, is told to the room", "its status is told"),
    "status-timer-kept-through-an-open-tick": ("    if (open) {\n        W.closed_ms = W.dead_ms = 0;\n        return;\n    }", "    if (open) {\n        W.dead_ms = 0;\n        return;\n    }"),
    "status-dead-count-kept-through-an-open-tick": ("    if (open) {\n        W.closed_ms = W.dead_ms = 0;\n        return;\n    }", "    if (open) {\n        W.closed_ms = 0;\n        return;\n    }"),
    "status-loading-not-said": ("const unsigned status = why & COOP_OWNER_ST_LOADING ? COOP_OWNER_ST_LOADING : W.dead_ms", "const unsigned status = 0 ? COOP_OWNER_ST_LOADING : W.dead_ms"),
    "status-dead-before-loading": ("const unsigned status = why & COOP_OWNER_ST_LOADING ? COOP_OWNER_ST_LOADING : W.dead_ms && now - W.dead_ms >= DEAD_SAY_MS ? COOP_OWNER_ST_DEAD :\n                            now - W.closed_ms",
                                   "const unsigned status = W.dead_ms && now - W.dead_ms >= DEAD_SAY_MS ? COOP_OWNER_ST_DEAD : why & COOP_OWNER_ST_LOADING ? COOP_OWNER_ST_LOADING :\n                            now - W.closed_ms"),
    "status-dead-without-a-count": ("COOP_OWNER_ST_LOADING : W.dead_ms && now - W.dead_ms >= DEAD_SAY_MS ?", "COOP_OWNER_ST_LOADING : now - W.dead_ms >= DEAD_SAY_MS ?"),
    "status-dead-after-9-s": ("DEAD_SAY_MS = 10000 }", "DEAD_SAY_MS = 9000 }"),
    "status-dead-after-11-s": ("DEAD_SAY_MS = 10000 }", "DEAD_SAY_MS = 11000 }"),
    "status-dead-not-said": ("COOP_OWNER_ST_LOADING : W.dead_ms && now - W.dead_ms >= DEAD_SAY_MS ? COOP_OWNER_ST_DEAD :", "COOP_OWNER_ST_LOADING : W.dead_ms && now - W.dead_ms >= DEAD_SAY_MS ? COOP_OWNER_ST_PAUSED :"),
    "status-dead-count-kept-by-another-reason": ("    if (!(why & COOP_OWNER_ST_DEAD)) W.dead_ms = 0;\n    else if", "    if (0) W.dead_ms = 0;\n    else if"),
    "status-dead-count-restarts-every-tick": ("    else if (!W.dead_ms) W.dead_ms = now;", "    else W.dead_ms = now;"),
    "status-dead-count-by-any-reason": ("    if (!(why & COOP_OWNER_ST_DEAD)) W.dead_ms = 0;", "    if (!why) W.dead_ms = 0;"),
    "status-reason-not-passed": ("    else world_waits(now, why);", "    else world_waits(now, 0);"),
    "status-always-said-when-none": ("const int said = status ? coop_world_status(&W.world, status, now) : 0;", "const int said = status ? coop_world_status(&W.world, status, now) : 1;"),
    "status-loading-line-spelled": ("its status, loading, is told to the room", "its status is told"),
    "status-dead-line-spelled": ("its status, dead, is told to the room", "its status is told"),
    "status-loading-line-as-dead": ("if (status == COOP_OWNER_ST_LOADING) hos_log(", "if (status == COOP_OWNER_ST_DEAD) hos_log("),
    # HOS_COOP_TEST_BOSS_HIT (a test switch): the hits on her through the game's own Life step
    "testhit-not-parsed": ('test_hits_parse(getenv("HOS_COOP_TEST_BOSS_HIT"));', "(void)0;"),
    "testhit-zero-points-taken": ("points < 1 || points > 21", "points > 21"),
    "testhit-22-points-taken": ("points < 1 || points > 21", "points < 1 || points > 22"),
    "testhit-seconds-unbounded": ("at > 3600 || (*end && *end != ',')) { n = 0; break; }\n        t[n].points = (uint32_t)points", "at > 360000 || (*end && *end != ',')) { n = 0; break; }\n        t[n].points = (uint32_t)points"),
    "testhit-17-hits-taken": ("TEST_HITS = 16,", "TEST_HITS = 17,"),
    "testhit-trailing-garbage-taken": ("(*end && *end != ',')) { n = 0; break; }\n        t[n].points = (uint32_t)points", "0) { n = 0; break; }\n        t[n].points = (uint32_t)points"),
    "testhit-asleep-hit": ("if (alive && v->ready && W.test_n) boss_test_hit(c, e, done, now);", "if (alive && W.test_n) boss_test_hit(c, e, done, now);"),
    "testhit-too-early": ("now - e->ready_ms < (uint64_t)h->at_s * 1000u", "now - e->ready_ms < (uint64_t)h->at_s * 100u"),
    "testhit-clock-from-the-start": ("if (!e->ready_ms) e->ready_ms = now ? now : 1;", "e->ready_ms = 1;"),
    "testhit-amount-not-put-back": ("        __atomic_store_n(&step_trace, 0, __ATOMIC_RELAXED);\n        recomp_store32(c, life + LIFE_HIT_AMOUNT, was);", "        __atomic_store_n(&step_trace, 0, __ATOMIC_RELAXED);\n        (void)was;"),
    "testhit-amount-not-put": ("recomp_store32(c, life + LIFE_HIT_AMOUNT, w->value);", "(void)0;"),
    "testhit-step-not-called": ("if (w->mode == WRITE_TEST_LAST) __atomic_store_n(&step_trace, 1, __ATOMIC_RELAXED);\n        game_call(c, LIFE_STEP_FN, &k);", "if (w->mode == WRITE_TEST_LAST) __atomic_store_n(&step_trace, 1, __ATOMIC_RELAXED);\n        (void)k;"),
    "testhit-no-gap": ("(e->test_ms && now - e->test_ms < TEST_GAP_MS)", "0"),
    "testhit-tries-six": ("TEST_TRIES = 5,", "TEST_TRIES = 6,"),
    "testhit-never-given-up": ("if (taken || e->test_tries >= TEST_TRIES) {", "if (taken) {"),
    "testhit-given-up-silent": ("        if (!taken) hos_log(\"coop: test: HOS_COOP_TEST_BOSS_HIT: hit %u of %u: given up", "        if (0) hos_log(\"coop: test: HOS_COOP_TEST_BOSS_HIT: hit %u of %u: given up"),
    "testhit-always-taken": ("const int taken = __atomic_load_n(&LP.losses, __ATOMIC_RELAXED) != losses;", "const int taken = 1;"),
    "testhit-line-spelled": ("through the game's Life step: her cell", "through the Life step: her cell"),
    "testhit-same-hit-again": ("e->test_i++, e->test_tries = 0;", "e->test_tries = 0;"),
    # HOS_COOP_TEST_BOSS_DEATH (a test switch): the death as asked, with force 1, or her last life taken by the game's own Life step
    "testdeath-not-parsed": ('test_death_parse(getenv("HOS_COOP_TEST_BOSS_DEATH"));', "(void)0;"),
    "testdeath-force-ignored": ("{death, DEATH_REASON, 0, W.test_death == TEST_DEATH_FORCE}", "{death, DEATH_REASON, 0, 0}"),
    "testdeath-force-always": ("{death, DEATH_REASON, 0, W.test_death == TEST_DEATH_FORCE}", "{death, DEATH_REASON, 0, 1}"),
    "testdeath-force-parsed-as-step": ("if (!strcmp(s, \"force\")) W.test_death = TEST_DEATH_FORCE;", "if (!strcmp(s, \"force\")) W.test_death = TEST_DEATH_STEP;"),
    "testdeath-step-parsed-as-force": ("else if (!strcmp(s, \"step\")) W.test_death = TEST_DEATH_STEP;", "else if (!strcmp(s, \"step\")) W.test_death = TEST_DEATH_FORCE;"),
    "testdeath-bad-value-said-on": ("stopped at \\\"%s\\\"\", s);\n        return;\n", "stopped at \\\"%s\\\"\", s);\n"),
    "testdeath-step-held": ("pol_publish(e->actor, 0, POL_BOSS_ASLEEP, 0, 0);", "pol_publish(e->actor, 1, POL_BOSS_ASLEEP, 0, 0);"),
    "testdeath-step-counted": ("pol_publish(e->actor, 0, POL_BOSS_ASLEEP, 0, 0);", "pol_publish(e->actor, 0, POL_BOSS_READY, 100, 100);"),
    "testdeath-step-asks-too": ("        return;\n    }\n    WorldWrite w = {e->actor, e->hash, e->number, WRITE_DEATH, 0};", "    }\n    WorldWrite w = {e->actor, e->hash, e->number, WRITE_DEATH, 0};"),
    "testdeath-step-every-walk": ("            e->asked_ms = now, e->asks++, (*done)++, W.n.b_asked++;\n            hos_log(\"coop: test: HOS_COOP_TEST_BOSS_DEATH", "            e->asks++, (*done)++, W.n.b_asked++;\n            hos_log(\"coop: test: HOS_COOP_TEST_BOSS_DEATH"),
    "testdeath-step-line-spelled": ("is taken by the game's own Life step: her cell %d -> %d", "is taken by the Life step: her cell %d -> %d"),
    "testdeath-step-small-hit": ("WRITE_TEST_LAST, TEST_STEP_POINTS};", "WRITE_TEST_LAST, 1u};"),
    "testdeath-step-cell-as-hit": ("WRITE_TEST_LAST, TEST_STEP_POINTS};", "WRITE_TEST_LAST, (uint32_t)last};"),
    "testdeath-step-line-last-life": ("(int)last, (int)W.test_before", "(int)W.test_after, (int)W.test_before"),
    "teststep-last-as-hit": ("WRITE_TEST_LAST, TEST_STEP_POINTS};", "WRITE_TEST_HIT, TEST_STEP_POINTS};"),
    "teststep-last-refused": ("(unsigned)w->mode > WRITE_TEST_LAST", "(unsigned)w->mode > WRITE_TEST_HIT"),
    "teststep-trace-never-set": ("if (w->mode == WRITE_TEST_LAST) __atomic_store_n(&step_trace, 1, __ATOMIC_RELAXED);", "if (0) __atomic_store_n(&step_trace, 1, __ATOMIC_RELAXED);"),
    "teststep-trace-never-cleared": ("        __atomic_store_n(&step_trace, 0, __ATOMIC_RELAXED);\n", ""),
    "teststep-trace-on-for-every-hit": ("if (w->mode == WRITE_TEST_LAST) __atomic_store_n(&step_trace, 1, __ATOMIC_RELAXED);", "__atomic_store_n(&step_trace, 1, __ATOMIC_RELAXED);"),
    "teststep-trace-spelled": ("her slot %s (hold %u, kind %u)", "the slot %s (hold %u, kind %u)"),
    "teststep-trace-requested-as-before": ("(int)ch->before, (int)ch->requested, found", "(int)ch->before, (int)ch->before, found"),
    "teststep-trace-slot-always-found": ("found ? \"found\" : \"not found\"", "\"found\""),
    # HOS_COOP_TEST_LINK_HIT (a test switch, H5): hits on Link's own life through the game's Life step once rule 52's percentage reads above 100
    "linkhit-not-parsed": ('link_hits_parse(getenv("HOS_COOP_TEST_LINK_HIT"));', "(void)0;"),
    "linkhit-parse-quarters-over": ("quarters < 1 || quarters > 40 ||", "quarters < 1 || quarters > 41 ||"),
    "linkhit-parse-quarters-zero": ("quarters < 1 || quarters > 40", "quarters < 0 || quarters > 40"),
    "linkhit-parse-seconds-over": ("at > 3600 || (*end && *end != ',')) { n = 0; break; }\n        t[n].points = (uint32_t)quarters", "at > 3601 || (*end && *end != ',')) { n = 0; break; }\n        t[n].points = (uint32_t)quarters"),
    "linkhit-parse-sixteen-cut": ("quarters > 40 || n >= TEST_HITS", "quarters > 40 || n >= TEST_HITS - 1"),
    "linkhit-runs-without-the-percentage": ("    if (pct <= 100) {   /* (the damage is the game's own", "    if (0) {   /* (the damage is the game's own"),
    "linkhit-start-not-reset": ("        W.ltest_start_ms = 0;\n        return;\n    }\n    if (!W.ltest_start_ms)", "        return;\n    }\n    if (!W.ltest_start_ms)"),
    "linkhit-too-early": ("(uint64_t)h->at_s * 1000u) return;\n    const uint64_t parts = actor", "(uint64_t)h->at_s * 100u) return;\n    const uint64_t parts = actor"),
    "linkhit-amount-not-restored": ("    recomp_store32(c, life + LIFE_HIT_AMOUNT, was);\n    const uint32_t after = rd32(c, cell + CELL_VALUE);\n    hos_log(\"coop: test: HOS_COOP_TEST_LINK_HIT", "    const uint32_t after = rd32(c, cell + CELL_VALUE);\n    hos_log(\"coop: test: HOS_COOP_TEST_LINK_HIT"),
    "linkhit-amount-off-by-one": ("recomp_store32(c, life + LIFE_HIT_AMOUNT, h->points);", "recomp_store32(c, life + LIFE_HIT_AMOUNT, h->points + 1u);"),
    "linkhit-hit-not-advanced": ("    W.ltest_i++;\n}", "}"),
    "linkhit-missing-life-retried": ("        W.ltest_i = W.ltest_n;\n        return;\n    }\n    const uint32_t was = rd32", "        return;\n    }\n    const uint32_t was = rd32"),
    "linkhit-missing-life-silent": ("hos_log(\"coop: test: HOS_COOP_TEST_LINK_HIT: Link's Life component was not found (his actor %#llx): no hit is made\", (unsigned long long)actor);", "(void)actor;"),
    "linkhit-missing-life-unchecked": ("    if (!cell || !a64_lookup(LIFE_STEP_FN)) {\n        hos_log(\"coop: test: HOS_COOP_TEST_LINK_HIT", "    if (!a64_lookup(LIFE_STEP_FN)) {\n        hos_log(\"coop: test: HOS_COOP_TEST_LINK_HIT"),
    "linkhit-line-spelled": ("at %u%%: Link's life %u -> %u (lost %u)", "at %u%%: Link's life %u => %u (lost %u)"),
    "linkhit-line-before-after-swapped": ("h->points, pct, before, after, before > after", "h->points, pct, after, before, before > after"),
    "linkhit-line-lost-wrong": ("before > after ? before - after : 0u);", "before > after ? after : 0u);"),
    "linkhit-never-called": ("    link_test_hit(c, actor, now);\n    say_held();", "    say_held();"),
}

# each reason is spelled as the trace says it: a changed word is a changed line
for _reason in ("the game is not being played", "this game opted out", "a temporary copy", "not in a room", "the room's offer is not there", "the room's offer is not accepted",
                "the relay is silent", "no durable ticket", "the room's rule is off"):
    MUTATIONS["reason-spelled-" + _reason.replace("'", "").replace(" ", "-")] = ('"%s");' % _reason, '"%s?");' % _reason)


# A stand-in for the generated guest header (a64.h: Ctx, the guest's memory and the function table), enough for host/hos.h and this file to compile; the real one comes from the lift.
A64_STAND_IN = """#pragma once
#include <stdint.h>
typedef struct { uint64_t x[32]; } Ctx;
typedef void (*A64Fn)(Ctx *);
A64Fn a64_lookup(uint64_t);
#define A64_PTR(a) ((void *)(uintptr_t)(a))
uint64_t recomp_load64(Ctx *, uint64_t);
uint32_t recomp_load32(Ctx *, uint64_t);
uint16_t recomp_load16(Ctx *, uint64_t);
uint8_t recomp_load8(Ctx *, uint64_t);
void recomp_store64(Ctx *, uint64_t, uint64_t);
void recomp_store32(Ctx *, uint64_t, uint32_t);
void recomp_store16(Ctx *, uint64_t, uint16_t);
void recomp_store8(Ctx *, uint64_t, uint8_t);
"""
# Breaks of the whole file (the fixture is not compiled): the compile of compile_whole_file must fail.
FILE_MUTATIONS = {
    "file-no-profile-include": ('#include "coop_profile.h"\n', ""),
    "file-near-identifier": ("const float reach = dist(", "const float near = dist("),
}
ALL_MUTATIONS = {**MUTATIONS, **FILE_MUTATIONS}


def compile_whole_file(cc, host, text, mutation=None):
    """A syntax-only compile of the whole of host/oot_coop_world.c as the game's build reads it, from a copy in a temporary folder: the exit code and the output."""
    if mutation:
        old, new = FILE_MUTATIONS[mutation]
        if text.count(old) != 1:
            raise SystemExit("mutation anchor missing or ambiguous: " + mutation)
        text = text.replace(old, new, 1)
    with tempfile.TemporaryDirectory(prefix="longshot-coop-world-file-") as temp:
        temp = Path(temp)
        (temp / "a64.h").write_text(A64_STAND_IN, encoding="utf-8")
        (temp / "oot_coop_world.c").write_text(text, encoding="utf-8")
        command = [cc, "-std=gnu11", "-fsyntax-only", "-D_CRT_SECURE_NO_WARNINGS", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function",
                   "-Werror=implicit-function-declaration", "-I" + str(temp), "-I" + str(host), "-I" + str(host.parent / "gpu" / "vk" / "compat")]
        if os.name != "nt":
            # (on Windows the real windows.h is there; here host/posix's stands in for it, and minwindef.h's two empty macros, `near` and `far`, are given by hand: a name
            # of that kind in this file is a syntax error on Windows that no Linux compile sees)
            command += ["-Dnear=", "-Dfar=", "-I" + str(host / "posix")]
        r = subprocess.run(command + [str(temp / "oot_coop_world.c")], capture_output=True, text=True, timeout=120)
        return r.returncode, r.stdout + r.stderr


def life_types(host):
    """The two types the Life hook's policy is made of, cut from host/oot_coop_hits.h (the real header needs the guest runtime's Ctx, which the fixture
    stands in for), so the fixture and the header cannot drift apart."""
    text = (host / "oot_coop_hits.h").read_text(encoding="utf-8")
    start = text.index("typedef struct {\n    uint64_t invocation, component, owner, cell;")
    end_marker = "} OotCoopLifePolicy;"
    return "#include <stdint.h>\n" + text[start:text.index(end_marker) + len(end_marker)] + "\n"


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    p.add_argument("--mutation", choices=sorted(ALL_MUTATIONS), help="deliberately break one production guard; the compiled fixture (or, for file-..., the compile of the whole file) must fail")
    p.add_argument("--mutations", action="store_true", help="every mutation in turn; every one must fail the fixture")
    a = p.parse_args()
    host = a.source_root.resolve() / "host"
    text = (host / "oot_coop_world.c").read_text(encoding="utf-8")
    marker = '#define WORLD_BUILD "'
    if text.count(marker) != 1:
        print("FAIL: %r is not once in host/oot_coop_world.c" % marker)
        return 1

    def run(mutation):
        if mutation in FILE_MUTATIONS:
            code, out = compile_whole_file(a.cc, host, text, mutation)
            return subprocess.CompletedProcess([], code, out, "")
        body = text
        if mutation:
            old, new = MUTATIONS[mutation]
            if body.count(old) != 1:
                raise SystemExit("mutation anchor missing or ambiguous: " + mutation)
            body = body.replace(old, new, 1)
        with tempfile.TemporaryDirectory(prefix="longshot-coop-world-game-") as temp:
            temp = Path(temp)
            (temp / "body.c").write_text(body[body.index(marker):], encoding="utf-8")
            (temp / "life_types.h").write_text(life_types(host), encoding="utf-8")
            exe = temp / "oot_coop_world_test.exe"
            base = [a.cc, "-std=gnu11", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-variable",
                    "-I" + str(host), '-DOOT_COOP_WORLD_BODY="%s"' % (temp / "body.c").as_posix(), '-DOOT_LIFE_TYPES="%s"' % (temp / "life_types.h").as_posix(),
                    str(ROOT / "tests" / "oot_coop_world_test.c"),
                    str(host / "coop_world.c"), str(host / "coop_owner.c"), str(host / "coop_ledger.c"), str(host / "coop_state.c"),
                    str(host / "coop_proto.c"), str(ROOT / "third_party" / "monocypher" / "monocypher.c")] + ([] if os.name == "nt" else ["-pthread"]) + ["-lm", "-o", str(exe)]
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
        for name in sorted(ALL_MUTATIONS):
            r = run(name)
            print("mutation %-26s %s" % (name, "killed" if r.returncode else "SURVIVED"))
            if not r.returncode:
                alive.append(name)
        if alive:
            print("FAIL: the fixture passed with these guards broken: " + ", ".join(alive))
            return 1
        print("PASS: the fixture fails with each of %d guards broken" % len(ALL_MUTATIONS))
        return 0
    if not a.mutation:
        code, out = compile_whole_file(a.cc, host, text)
        if code:
            print(out)
            print("FAIL: host/oot_coop_world.c does not compile whole, as the game's build reads it")
            return 1
        print("PASS: host/oot_coop_world.c compiles whole: every call is declared by a header it includes")
    r = run(a.mutation)
    sys.stdout.write(r.stdout + r.stderr)
    if r.returncode:
        print("FAIL: %s%s" % ("host/oot_coop_world.c does not compile whole" if a.mutation in FILE_MUTATIONS else "tests/oot_coop_world_test.c exited %d" % r.returncode,
                              " (mutation %s: expected)" % a.mutation if a.mutation else ""))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
