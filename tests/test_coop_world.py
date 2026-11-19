"""The shared world's layer (host/coop_world.c, compiled as it is with the owner and ledger engines), without a game, a socket or a clock.

tests/coop_world_test.c runs up to three games over a fake network that lags every message and loses datagrams: the room's signed rule
(absent, negative, another rule's, an epoch-less set and bits this build does not act on are off); nothing runs, is sent or is kept
with the rule off, in no area or with only a later change's bits; a break reaches the other game once, is never applied back to the game that
made it, and a break the session had no room for goes out later; 120 breaks from both games over loss agree once the network drains;
a game in another area is told nothing and one that walks in (or switches the rule on) is given the whole set, keeping it when it leaves
and comes back; a member that is not accepted is neither heard, counted nor sent anything (PRESENT included); a made-up session, a stranger,
this game's own id, noise, a break for another area, a kill or a damage total in a breakables-only room change nothing; a break from a member
that has not said where it is waits for its PRESENT and is dropped after 3 s; one session cannot make more than 32 breaks at once.

Enemies (the room's bit 2, rule 51 for the difficulty): the life percentage table (1 to 9 players, capped at 400) and a hit scaled to at least 1 without
overflow; rule 51 is on only as 1 in a signed set; with the enemy bit off or in no area nothing is listed, hit, killed, told or applied; the lowest accepted
session in the area that lists an enemy owns it (two and three games, sticky for 20 s because the owner's batch says it is there, a leaving owner's enemy goes to
the next); hits are totals per player, counted once each and summed (2 and 2 make 4), a repeated or older total changes nothing; a life's percentage is fixed
when it starts (its own first hit or a first remote total) and a third game that joins, or one that leaves, changes nothing; a hit of 2 at 140% leaves 58 of 200;
a kill is told once, the room's kill is seen by the other games and not by the killer, a copy's kill is refused until the totals reach the life or it owns the
enemy; a hand-over (the owner leaves, or a nearer player asks through the hint) does not heal, with the totals in the state even when the session lost every
DAMAGE message; an ask for a dead or unlisted enemy is declined; a respawn after a kill is a new life with new totals; a forged total above the cap, a kill from
a non-owner without totals, of a made-up generation or for an enemy not listed, another area, another session or an unaccepted sender change nothing; a waiting
room keeps a life's percentage and its dead; a game that enters the area is told every player's total again; the owner's batch is exact, refused when made up.

The owner engine's list counter (PRESENT): a world that waits (the room's acceptance, a closed gate) or stops and runs again for the same member id and session goes on above the
last list it sent, so the peer takes its first list at once (its replays do not rise, it counts the game in the area, A's old status is gone, and a Baba life it starts is at the
count for two players), also after two waits, a wait across the 2 s list cadence or past the 6 s quiet window, and a stop; another session, another member id or no session at all
starts at 1 as before.

An owner whose game freezes, holds or waits for a few seconds keeps its enemies (d12, the Baba hold h-baba-3: a stall of 2.4 s, the gate closed and the world waited 0.6 s, and the peer, stalled
for 1.5 s itself, took all nine enemies at epoch 2): a frozen game for 2.65 s, 3.5 s or just under COOP_OWNER_SILENT_MS (5 s), a world that waits 0.6 s, 3 s or 3.5 s (its engine dropped and made
again, told where the members were: coop_owner_recall), and the pattern of the hold itself leave every enemy with its owner at epoch 1 and the peer without a claim, at every phase of the 250 ms batches
and the 2 s lists; a game gone for longer than COOP_OWNER_SILENT_MS is replaced at epoch 2 and follows when it runs again; an owner that leaves after a pause is replaced within 100 ms; another session or
a stop gives nothing back.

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
    "rule-absent-is-on": [("coop_world.c", "    }\n    return 0;\n}\n\n/* The owner engine's list counter", "    }\n    return COOP_WORLD_SUPPORTED;\n}\n\n/* The owner engine's list counter")],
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
    "noise-taken": [("coop_world.c", "if (!coop_owner_type(bytes, n) && !type_l && !batch_type(bytes, n)) return w->stats.refused++, 0;", "")],
    "own-applied-back": [("coop_world.c", " && !own_has(w, w->room.area, id, 0, 0);", ";")],
    "own-never-recorded": [("coop_world.c", "o->area = w->room.area, o->id = id, o->kill = (uint8_t)kill, o->gen = gen;", "(void)o;")],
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
    "running-session-change-ignored": [("coop_world.c", "w->room.session[r->self] == session;\n    if (!same)", "1;\n    if (!same)")],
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
    # ---- enemies: the numbers
    "enemy-bit-not-supported": [("coop_world.h", "COOP_WORLD_SUPPORTED = COOP_WORLD_BREAKABLES | COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES", "COOP_WORLD_SUPPORTED = COOP_WORLD_BREAKABLES | COOP_WORLD_BOSSES")],
    "bosses-bit-not-supported": [("coop_world.h", "COOP_WORLD_SUPPORTED = COOP_WORLD_BREAKABLES | COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES", "COOP_WORLD_SUPPORTED = COOP_WORLD_BREAKABLES | COOP_WORLD_ENEMIES")],
    "life-pct-uncapped": [("coop_world.c", "return pct > COOP_WORLD_LIFE_PCT_MAX ? COOP_WORLD_LIFE_PCT_MAX : (unsigned)pct;", "return (unsigned)pct;")],
    "life-pct-difficulty-ignored": [("coop_world.c", "if (difficulty != COOP_DIFFICULTY_AUTO || players <= 1) return 100;", "if (players <= 1) return 100;")],
    "life-pct-nobody-scaled": [("coop_world.c", "if (difficulty != COOP_DIFFICULTY_AUTO || players <= 1) return 100;", "if (difficulty != COOP_DIFFICULTY_AUTO) return 100;")],
    "life-pct-step-from-zero": [("coop_world.c", "(uint64_t)COOP_WORLD_LIFE_PER_PLAYER_PCT * (players - 1u);", "(uint64_t)COOP_WORLD_LIFE_PER_PLAYER_PCT * players;")],
    "damage-rounds-to-zero": [("coop_world.c", "return v < 1 ? 1 : v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;", "return v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;")],
    "damage-not-saturated": [("coop_world.c", "return v < 1 ? 1 : v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;", "return v < 1 ? 1 : (uint32_t)v;")],
    "damage-product-overflows": [("coop_world.c", "(uint64_t)damage * COOP_WORLD_LIFE_UNIT * 100u / (pct ? pct : 100u)", "(uint64_t)(damage * COOP_WORLD_LIFE_UNIT * 100u) / (pct ? pct : 100u)")],
    "damage-zero-counted": [("coop_world.c", "    if (!damage) return 0;\n    const uint64_t v", "    const uint64_t v")],
    "damage-percent-zero-divides": [("coop_world.c", "/ (pct ? pct : 100u)", "/ pct")],
    "difficulty-any-nonzero-on": [("coop_world.c", "return v == COOP_DIFFICULTY_AUTO ? COOP_DIFFICULTY_AUTO : COOP_DIFFICULTY_OFF;", "return v != 0 ? COOP_DIFFICULTY_AUTO : COOP_DIFFICULTY_OFF;")],
    "difficulty-absent-on": [("coop_world.c", "    }\n    return COOP_DIFFICULTY_OFF;\n}\n\nstatic unsigned popcount", "    }\n    return COOP_DIFFICULTY_AUTO;\n}\n\nstatic unsigned popcount")],
    "difficulty-another-rule-taken": [("coop_world.c", "if (p[0] != COOP_RULE_DIFFICULTY) continue;", "")],
    "difficulty-without-epoch-taken": [("coop_world.c", "if (!rules || !rules->epoch || rules->features.count > COOP_FEATURE_MAX) return COOP_DIFFICULTY_OFF;",
                                        "if (!rules || rules->features.count > COOP_FEATURE_MAX) return COOP_DIFFICULTY_OFF;")],
    "difficulty-count-unchecked": [("coop_world.c", "if (!rules || !rules->epoch || rules->features.count > COOP_FEATURE_MAX) return COOP_DIFFICULTY_OFF;",
                                    "if (!rules || !rules->epoch) return COOP_DIFFICULTY_OFF;")],
    # ---- the damage the local Link takes (rule 52)
    "damage-pct-uncapped": [("coop_world.c", "return pct > max ? max : (unsigned)pct;", "return (unsigned)pct;")],
    "damage-pct-rule-ignored": [("coop_world.c", "if (!rule_on || members <= 1) return 100;", "if (members <= 1) return 100;")],
    "damage-pct-nobody-scaled": [("coop_world.c", "if (!rule_on || members <= 1) return 100;", "if (!rule_on) return 100;")],
    "damage-pct-step-from-zero": [("coop_world.c", "(uint64_t)COOP_WORLD_DAMAGE_PER_PLAYER_PCT * (members - 1u);", "(uint64_t)COOP_WORLD_DAMAGE_PER_PLAYER_PCT * members;")],
    "damage-pct-boss-cap-ignored": [("coop_world.c", "const unsigned max = boss ? COOP_WORLD_BOSS_DAMAGE_PCT_MAX : COOP_WORLD_DAMAGE_PCT_MAX;", "const unsigned max = COOP_WORLD_DAMAGE_PCT_MAX;")],
    "damage-pct-boss-cap-for-all": [("coop_world.c", "const unsigned max = boss ? COOP_WORLD_BOSS_DAMAGE_PCT_MAX : COOP_WORLD_DAMAGE_PCT_MAX;", "const unsigned max = COOP_WORLD_BOSS_DAMAGE_PCT_MAX;")],
    "damage-scaled-pct-zero-lost": [("coop_world.c", "    if (!pct) pct = 100;\n    if (carry >= 100) carry = 0;\n    const uint64_t num", "    if (carry >= 100) carry = 0;\n    const uint64_t num")],
    "damage-scaled-carry-unchecked": [("coop_world.c", "    if (carry >= 100) carry = 0;\n    const uint64_t num", "    const uint64_t num")],
    "damage-scaled-no-carry": [("coop_world.c", "(uint64_t)damage * pct + carry, v = num / 100u;", "(uint64_t)damage * pct, v = num / 100u;")],
    "damage-scaled-rest-lost": [("coop_world.c", "if (carry_out) *carry_out = v > UINT32_MAX ? 0 : (uint32_t)(num % 100u);", "if (carry_out) *carry_out = 0;")],
    "damage-scaled-carry-out-ignored": [("coop_world.c", "    if (carry_out) *carry_out = v > UINT32_MAX ? 0 : (uint32_t)(num % 100u);\n    return v > UINT32_MAX", "    return v > UINT32_MAX")],
    "damage-scaled-not-saturated": [("coop_world.c", "return v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;\n}\n\nunsigned coop_world_damage_rule", "return (uint32_t)v;\n}\n\nunsigned coop_world_damage_rule")],
    "damage-rule-any-nonzero": [("coop_world.c", "return v == 1 ? 1 : 0;", "return v != 0 ? 1 : 0;")],
    "damage-rule-absent-on": [("coop_world.c", "        return v == 1 ? 1 : 0;\n    }\n    return 0;", "        return v == 1 ? 1 : 0;\n    }\n    return 1;")],
    "damage-rule-another-rule-taken": [("coop_world.c", "if (p[0] != COOP_RULE_DAMAGE) continue;", "")],
    "damage-rule-without-epoch-taken": [("coop_world.c", "if (!rules || !rules->epoch) return 0;   /* rules with no epoch are no rules */", "if (!rules) return 0;")],
    "damage-rule-count-unchecked": [("coop_world.c", "    if (rules->features.count > COOP_FEATURE_MAX) return 0;   /* (read as coop_world_difficulty reads rule 51) */\n", "")],
    # ---- K11: a ready member that is downed holds a boss's fight
    "downed-lister-not-counted": [("coop_world.c", " && !coop_owner_ready_listers(&w->owner, e->id) && !coop_owner_downed_listers(&w->owner, e->id);", " && !coop_owner_ready_listers(&w->owner, e->id);")],
    "downed-lister-dead-counted": [("coop_owner.c", "(x->status & COOP_OWNER_ST_DOWNED) && !(x->status & COOP_OWNER_ST_DEAD) &&", "(x->status & COOP_OWNER_ST_DOWNED) &&")],
    "downed-lister-unready-counted": [("coop_owner.c", "listed(o, b, m, o->now) &&\n                !(b->flags[m] & COOP_OBJ_UNREADY))\n                mask |= 1u << m;\n        }", "listed(o, b, m, o->now))\n                mask |= 1u << m;\n        }")],
    "downed-lister-unlisted-counted": [("coop_owner.c", "(x->status & COOP_OWNER_ST_DOWNED) && !(x->status & COOP_OWNER_ST_DEAD) && listed(o, b, m, o->now) &&", "(x->status & COOP_OWNER_ST_DOWNED) && !(x->status & COOP_OWNER_ST_DEAD) &&")],
    "downed-lister-any-status-counted": [("coop_owner.c", "(x->status & COOP_OWNER_ST_DOWNED) && !(x->status & COOP_OWNER_ST_DEAD) &&", "x->status && !(x->status & COOP_OWNER_ST_DEAD) &&")],
    "downed-lister-up-still-held": [("coop_owner.c", "(x->status & COOP_OWNER_ST_DOWNED) && !(x->status & COOP_OWNER_ST_DEAD) &&", "!(x->status & COOP_OWNER_ST_DEAD) &&")],
    # ---- enemies: listing, the first number, the cap
    # ---- K1: a game that waits says its status with one PRESENT (coop_world_status)
    "status-said-while-running": [("coop_world.c", "if (w->running || !status || status == w->status_said) return 0;", "if (!status || status == w->status_said) return 0;")],
    "status-none-said": [("coop_world.c", "if (w->running || !status || status == w->status_said) return 0;", "if (w->running || status == w->status_said) return 0;")],
    "status-repeated": [("coop_world.c", "if (w->running || !status || status == w->status_said) return 0;", "if (w->running || !status) return 0;")],
    "status-unlimited": [("coop_world.c", "    if (w->status_said && now - w->status_ms < COOP_WORLD_STATUS_MS) return 0;\n", "")],
    "status-limit-from-zero": [("coop_world.c", "if (w->status_said && now - w->status_ms < COOP_WORLD_STATUS_MS) return 0;", "if (now - w->status_ms < COOP_WORLD_STATUS_MS) return 0;")],
    "status-limit-too-short": [("coop_world.h", "COOP_WORLD_STATUS_MS = 1000 }", "COOP_WORLD_STATUS_MS = 500 }")],
    "status-seq-not-above": [("coop_world.c", ".seq = w->present_seq.last + 1, .area = w->kept_area,", ".seq = w->present_seq.last, .area = w->kept_area,")],
    "status-seq-not-kept": [("coop_world.c", "w->present_seq.last = p.seq, w->status_said = status, w->status_ms = now;", "w->status_said = status, w->status_ms = now;")],
    "status-not-remembered": [("coop_world.c", "w->present_seq.last = p.seq, w->status_said = status, w->status_ms = now;", "w->present_seq.last = p.seq, w->status_ms = now;")],
    "status-time-not-kept": [("coop_world.c", "w->present_seq.last = p.seq, w->status_said = status, w->status_ms = now;", "w->present_seq.last = p.seq, w->status_said = status;")],
    "status-pack-unchecked": [("coop_world.c", "if (!n || !w->sink.datagram) return 0;", "if (!w->sink.datagram) return 0;")],
    "status-told-to-nobody": [("coop_world.c", "if (w->kept_to >> m & 1) w->sink.datagram(", "if (0) w->sink.datagram(")],
    "wait-forgets-the-area": [("coop_world.c", "w->kept_area = w->room.area, w->kept_to = 0,", "w->kept_area = 0, w->kept_to = 0,")],
    "wait-forgets-who": [("coop_world.c", "w->room.session[m] && (w->room.accepted >> m & 1)) w->kept_to |= 1u << m;", "w->room.session[m] && (w->room.accepted >> m & 1)) (void)m;")],
    "wait-keeps-the-old-status": [("coop_world.c", "w->kept_to = 0, w->status_said = 0, w->status_ms = 0;", "w->kept_to = 0;")],
    "enemy-bit-ignored-when-listing": [("coop_world.c", "if (!coop_world_on(w, boss ? COOP_WORLD_BOSSES : COOP_WORLD_ENEMIES) || id.session || !id.key", "if (id.session || !id.key")],
    "made-object-listed": [("coop_world.c", "|| id.session || !id.key || !base_life ||", "|| !id.key || !base_life ||")],
    "life-above-4096-listed": [("coop_world.c", "|| !base_life || base_life > COOP_WORLD_BASE_LIFE_MAX ||", "|| !base_life ||")],
    "no-life-listed": [("coop_world.c", "|| !base_life || base_life > COOP_WORLD_BASE_LIFE_MAX ||", "|| base_life > COOP_WORLD_BASE_LIFE_MAX ||")],
    "boss-flag-listed": [("coop_world.c", "coop_world_on(w, boss ? COOP_WORLD_BOSSES : COOP_WORLD_ENEMIES)", "coop_world_on(w, COOP_WORLD_ENEMIES)")],
    "enemy-needs-the-boss-bit": [("coop_world.c", "coop_world_on(w, boss ? COOP_WORLD_BOSSES : COOP_WORLD_ENEMIES)", "coop_world_on(w, COOP_WORLD_BOSSES)")],
    "boss-needs-both-bits": [("coop_world.c", "coop_world_on(w, boss ? COOP_WORLD_BOSSES : COOP_WORLD_ENEMIES)",
                              "coop_world_on(w, boss ? COOP_WORLD_BOSSES | COOP_WORLD_ENEMIES : COOP_WORLD_ENEMIES)")],
    "enemy-needs-both-bits": [("coop_world.c", "coop_world_on(w, boss ? COOP_WORLD_BOSSES : COOP_WORLD_ENEMIES)",
                               "coop_world_on(w, boss ? COOP_WORLD_BOSSES : COOP_WORLD_BOSSES | COOP_WORLD_ENEMIES)")],
    "boss-class-not-kept": [("coop_world.c", "const int boss = e ? e->boss : (flags & COOP_OBJ_BOSS) != 0;", "const int boss = (flags & COOP_OBJ_BOSS) != 0;")],
    "boss-class-not-told-to-the-election": [("coop_world.c", "return (e->flags & ~COOP_OBJ_UNREADY) | COOP_OBJ_BOSS | (e->ready ? 0 : COOP_OBJ_UNREADY);",
                                             "return (e->flags & ~COOP_OBJ_UNREADY) | (e->ready ? 0 : COOP_OBJ_UNREADY);")],
    "ordinary-enemy-told-to-the-election-as-a-boss": [("coop_world.c", "if (!e->boss) return e->flags & ~COOP_OBJ_BOSS;", "if (!e->boss) return e->flags;")],
    # ---- bosses: readiness
    "boss-listed-ready": [("coop_world.c", "return (e->flags & ~COOP_OBJ_UNREADY) | COOP_OBJ_BOSS | (e->ready ? 0 : COOP_OBJ_UNREADY);",
                           "return (e->flags & ~COOP_OBJ_UNREADY) | COOP_OBJ_BOSS;")],
    "boss-readiness-is-the-walks": [("coop_world.c", "return (e->flags & ~COOP_OBJ_UNREADY) | COOP_OBJ_BOSS | (e->ready ? 0 : COOP_OBJ_UNREADY);",
                                     "return e->flags | COOP_OBJ_BOSS;")],
    "boss-readiness-from-an-owner": [("coop_world.c", "    e->flags = (uint8_t)flags;\n    if (!coop_owner_list(", "    e->flags = (uint8_t)flags;\n    if (coop_owner_owner(&w->owner, id, NULL)) e->ready = 1;\n    if (!coop_owner_list(")],
    "ready-not-latched": [("coop_world.c", "    if (ready && !e->ready) {\n        e->ready = 1;", "    if (ready != e->ready) {\n        e->ready = ready != 0;")],
    "ready-never-set": [("coop_world.c", "e->ready = 1;   /* latched: nothing below clears it until the actor, the area, the room or the life ends */", "")],
    "ready-not-told-to-the-election": [("coop_world.c", "        coop_owner_list(&w->owner, id, flags_of(e), now);   /* the election hears it with the next list, not with the next walk */\n", "")],
    "ready-forgets-the-walks-flags": [("coop_world.c", "    e->flags = (uint8_t)flags;\n", "")],
    "ready-for-an-ordinary-enemy": [("coop_world.c", "if (!e || !e->boss || e->gone || enemy_killed(w, e)) return 0;", "if (!e || e->gone || enemy_killed(w, e)) return 0;")],
    "ready-for-a-dead-life": [("coop_world.c", "if (!e || !e->boss || e->gone || enemy_killed(w, e)) return 0;", "if (!e || !e->boss || e->gone) return 0;")],
    "ready-for-an-unlisted-boss": [("coop_world.c", "if (!e || !e->boss || e->gone || enemy_killed(w, e)) return 0;", "if (!e || !e->boss || enemy_killed(w, e)) return 0;")],
    "ready-kept-after-the-actor-leaves": [("coop_world.c", "    e->ready = 0;   /* readiness belongs to the actor's body: a boss listed again is a new visit */\n", "")],
    "ready-view-says-nothing": [("coop_world.c", "out->ready = e->ready,", "out->ready = 0,")],
    "unready-may-own": [("coop_owner.c", "return m != b->excluded && fit(o, b, m, now) && !(b->flags[m] & COOP_OBJ_UNREADY);", "return m != b->excluded && fit(o, b, m, now);")],
    "boss-class-not-stored": [("coop_world.c", ", e->boss = (uint8_t)boss;", ";")],
    "boss-hint-asks": [("coop_world.c", "if (!e || e->gone || e->boss || enemy_killed(w, e)) return 0;", "if (!e || e->gone || enemy_killed(w, e)) return 0;")],
    "boss-view-says-nothing": [("coop_world.c", "out->boss = e->boss,", "out->boss = 0,")],
    "bosses-run-no-machinery": [("coop_world.c", "static int enemies_on(const CoopWorld *w) { return coop_world_on(w, COOP_WORLD_ENEMIES) || coop_world_on(w, COOP_WORLD_BOSSES); }",
                                 "static int enemies_on(const CoopWorld *w) { return coop_world_on(w, COOP_WORLD_ENEMIES); }")],
    "enemies-run-no-machinery-in-a-boss-room": [("coop_world.c", "static int enemies_on(const CoopWorld *w) { return coop_world_on(w, COOP_WORLD_ENEMIES) || coop_world_on(w, COOP_WORLD_BOSSES); }",
                                                 "static int enemies_on(const CoopWorld *w) { return coop_world_on(w, COOP_WORLD_BOSSES); }")],
    "first-number-not-kept": [("coop_world.c", "    int created = 0, fresh = 0;\n", "    if (e) e->base = base_life * COOP_WORLD_LIFE_UNIT;\n    int created = 0, fresh = 0;\n")],
    "no-plausibility-cap": [("coop_world.c", "        coop_ledger_cap(&w->ledger, id, 2 * e->base, now);   /* no player's total can be more than twice the life */\n", "")],
    "election-not-told": [("coop_world.c", "if (!coop_owner_list(&w->owner, id, flags_of(e), now)) {", "if (!(flags_of(e), 1)) {")],
    "unlist-not-told-to-election": [("coop_world.c", "    coop_owner_unlist(&w->owner, id, now);\n    e->ready = 0;",
                                     "    e->ready = 0;")],
    "unlist-forgets-a-started-life": [("coop_world.c", "if (e->started || enemy_killed(w, e)) e->gone = 1;", "if (0) e->gone = 1;")],
    "view-mine-is-any-owner": [("coop_world.c", "out->mine = owner == w->room.self,", "out->mine = owner != 0,")],
    "view-started-hidden": [("coop_world.c", "out->started = e->started,", "out->started = 0,")],
    "view-listed-after-unlist": [("coop_world.c", "if (!e || e->gone || !out) return 0;", "if (!e || !out) return 0;")],
    "view-dead-has-life": [("coop_world.c", "out->remaining = killed ? 0 : remaining_of(w, e);", "out->remaining = remaining_of(w, e);")],
    "remaining-underflows": [("coop_world.c", "return total >= e->base ? 0 : e->base - total;", "return e->base - total;")],
    # ---- enemies: hits, the life's percentage, the dead
    "hit-on-dead-counted": [("coop_world.c", "if (!e || e->gone || enemy_killed(w, e)) return 0;\n    if (!e->started) start_life(w, e, pct_now);",
                             "if (!e || e->gone) return 0;\n    if (!e->started) start_life(w, e, pct_now);")],
    "hit-not-a-fight": [("coop_world.c", "    coop_owner_fight(&w->owner, id, e->boss, now);\n    w->stats.enemy_hits++;", "    w->stats.enemy_hits++;")],
    "boss-hit-a-short-fight": [("coop_world.c", "    coop_owner_fight(&w->owner, id, e->boss, now);\n    w->stats.enemy_hits++;", "    coop_owner_fight(&w->owner, id, 0, now);\n    w->stats.enemy_hits++;")],
    "hit-unscaled": [("coop_world.c", "coop_ledger_hit(&w->ledger, id, units, now);", "coop_ledger_hit(&w->ledger, id, damage, now);")],
    "hit-uses-the-callers-percentage": [("coop_world.c", "coop_world_scaled_damage(damage, e->pct)", "coop_world_scaled_damage(damage, pct_now ? pct_now : e->pct)")],
    "percentage-taken-again-at-every-hit": [("coop_world.c", "    if (!e->started) start_life(w, e, pct_now);", "    start_life(w, e, pct_now);")],
    "percentage-below-100-taken": [("coop_world.c", "    if (pct < 100) pct = 100;\n", "")],
    "percentage-above-400-taken": [("coop_world.c", "    if (pct > max) pct = max;\n", "")],
    "enemy-percentage-capped-at-800": [("coop_world.c", "const unsigned max = e->boss ? COOP_WORLD_BOSS_PCT_MAX : COOP_WORLD_LIFE_PCT_MAX;", "const unsigned max = COOP_WORLD_BOSS_PCT_MAX;")],
    "boss-percentage-capped-at-400": [("coop_world.c", "const unsigned max = e->boss ? COOP_WORLD_BOSS_PCT_MAX : COOP_WORLD_LIFE_PCT_MAX;", "const unsigned max = COOP_WORLD_LIFE_PCT_MAX;")],
    "percentage-ignores-the-players": [("coop_world.c", "                   : coop_world_life_pct(w->room.difficulty, coop_world_players(w));",
                                        "                   : 100;")],
    "percentage-ignores-the-rule": [("coop_world.c", "                   : coop_world_life_pct(w->room.difficulty, coop_world_players(w));",
                                     "                   : coop_world_life_pct(COOP_DIFFICULTY_OFF, coop_world_players(w));")],
    "view-percentage-of-an-enemy-for-a-boss": [("coop_world.c", "out->pct = e->started ? e->pct : default_pct(w, e);", "out->pct = e->started ? e->pct : coop_world_life_pct(w->room.difficulty, coop_world_players(w));")],
    "view-listers-hidden": [("coop_world.c", "out->listers = popcount(coop_owner_listers(&w->owner, id)), ", "out->listers = 0, ")],
    "view-carry-hidden": [("coop_world.c", "out->carry = e->started ? e->carry : 0;", "out->carry = 0;")],
    # ---- bosses: the life percentage by the members that list the boss, and the carry
    "boss-pct-uncapped": [("coop_world.c", "return pct > COOP_WORLD_BOSS_PCT_MAX ? COOP_WORLD_BOSS_PCT_MAX : (unsigned)pct;", "return (unsigned)pct;")],
    "boss-pct-capped-at-400": [("coop_world.c", "return pct > COOP_WORLD_BOSS_PCT_MAX ? COOP_WORLD_BOSS_PCT_MAX : (unsigned)pct;", "return pct > COOP_WORLD_LIFE_PCT_MAX ? COOP_WORLD_LIFE_PCT_MAX : (unsigned)pct;")],
    "boss-pct-difficulty-ignored": [("coop_world.c", "if (difficulty != COOP_DIFFICULTY_AUTO || listers <= 1) return 100;", "if (listers <= 1) return 100;")],
    "boss-pct-nobody-scaled": [("coop_world.c", "if (difficulty != COOP_DIFFICULTY_AUTO || listers <= 1) return 100;", "if (difficulty != COOP_DIFFICULTY_AUTO) return 100;")],
    "boss-pct-step-from-zero": [("coop_world.c", "(uint64_t)COOP_WORLD_BOSS_PCT_PER_PLAYER * (listers - 1u);", "(uint64_t)COOP_WORLD_BOSS_PCT_PER_PLAYER * listers;")],
    "boss-pct-step-is-the-enemy-step": [("coop_world.c", "(uint64_t)COOP_WORLD_BOSS_PCT_PER_PLAYER * (listers - 1u);", "(uint64_t)COOP_WORLD_LIFE_PER_PLAYER_PCT * (listers - 1u);")],
    "boss-pct-by-the-players-in-the-area": [("coop_world.c", "coop_world_boss_pct(w->room.difficulty, popcount(coop_owner_counted(&w->owner, e->id, COOP_WORLD_COUNT_GRACE_MS)))", "coop_world_boss_pct(w->room.difficulty, coop_world_players(w))")],
    "boss-pct-without-this-game": [("coop_world.c", "popcount(coop_owner_counted(&w->owner, e->id, COOP_WORLD_COUNT_GRACE_MS))", "popcount(coop_owner_counted(&w->owner, e->id, COOP_WORLD_COUNT_GRACE_MS) & ~(1u << w->room.self))")],
    "boss-pct-ignores-the-rule": [("coop_world.c", "coop_world_boss_pct(w->room.difficulty, popcount(", "coop_world_boss_pct(COOP_DIFFICULTY_AUTO, popcount(")],
    "boss-hit-without-the-carry": [("coop_world.c", "    if (e->boss) units = coop_world_scaled_damage_carry(", "    if (0) units = coop_world_scaled_damage_carry(")],
    "enemy-hit-with-the-carry": [("coop_world.c", "    if (e->boss) units = coop_world_scaled_damage_carry(", "    if (1) units = coop_world_scaled_damage_carry(")],
    "carry-not-kept": [("coop_world.c", ", e->carry = (uint16_t)carry;", ";")],
    "carry-kept-into-the-next-life": [("coop_world.c", "e->started = 1, e->pct = pct, e->carry = 0, e->provisional", "e->started = 1, e->pct = pct, e->provisional")],
    "carry-dropped": [("coop_world.c", "rest = v > UINT32_MAX ? 0 : (uint32_t)(num % pct);", "rest = 0;")],
    "carry-not-added": [("coop_world.c", "const uint64_t num = (uint64_t)damage * COOP_WORLD_LIFE_UNIT * 100u + carry;", "const uint64_t num = (uint64_t)damage * COOP_WORLD_LIFE_UNIT * 100u;")],
    "carry-above-pct-taken": [("coop_world.c", "    if (carry >= pct) carry = 0;\n", "")],
    "carry-pct-zero-divides": [("coop_world.c", "    if (!pct) pct = 100;\n    if (carry >= pct) carry = 0;", "    if (carry >= pct) carry = 0;")],
    "carry-product-overflows": [("coop_world.c", "(uint64_t)damage * COOP_WORLD_LIFE_UNIT * 100u + carry;", "(uint64_t)(damage * COOP_WORLD_LIFE_UNIT * 100u) + carry;")],
    "carry-damage-not-saturated": [("coop_world.c", "units = v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;", "units = (uint32_t)v;")],
    "carry-kept-when-saturated": [("coop_world.c", "rest = v > UINT32_MAX ? 0 : (uint32_t)(num % pct);", "rest = (uint32_t)(num % pct);")],
    "carry-out-not-written": [("coop_world.c", "    if (carry_out) *carry_out = rest;\n", "")],
    "remote-total-never-starts-a-life": [("coop_world.c", "} else if (!e->started && coop_ledger_total(&w->ledger, e->id) > 0) {", "} else if (0) {")],
    "dead-life-offered-again": [("coop_world.c", "    if (enemy_killed(w, e)) return 1;   /* a dead life is not offered to the election again */\n", "")],
    "late-joiner-takes-the-dead-for-alive": [("coop_world.c", "e->gen = dead ? dead : 1, e->boss", "e->gen = dead + 1, e->boss")],
    "respawn-is-never-a-new-life": [("coop_world.c", "        if (enemy_killed(w, e)) {   /* listed again after its life ended", "        if (0) {   /* listed again after its life ended")],
    "listed-again-while-dead-is-a-respawn": [("coop_world.c", "    } else if (e->gone) {\n        e->gone = 0;", "    } else {\n        e->gone = 0;")],
    "respawn-keeps-the-old-start": [("coop_world.c", "e->started = 0, e->pct = 0, e->forgot = 0;\n            fresh = 1;",
                                     "e->pct = 0, e->forgot = 0;\n            fresh = 1;")],
    # ---- enemies: the kill
    "kill-needs-nothing": [("coop_world.c", "    if (coop_owner_owner(&w->owner, id, NULL) != w->room.self && coop_ledger_total(&w->ledger, id) < e->base) return w->stats.kills_refused++, 0;\n", "")],
    "kill-owner-only": [("coop_world.c", "coop_owner_owner(&w->owner, id, NULL) != w->room.self && coop_ledger_total(&w->ledger, id) < e->base) return",
                         "coop_owner_owner(&w->owner, id, NULL) != w->room.self) return")],
    "kill-totals-only": [("coop_world.c", "coop_owner_owner(&w->owner, id, NULL) != w->room.self && coop_ledger_total(&w->ledger, id) < e->base) return",
                          "coop_ledger_total(&w->ledger, id) < e->base) return")],
    "kill-refusal-not-counted": [("coop_world.c", "return w->stats.kills_refused++, 0;", "return 0;")],
    "kill-of-a-dead-life-counted": [("coop_world.c", "    if (!e || enemy_killed(w, e)) return 0;   /* (a life the room has ended already", "    if (!e) return 0;   /* (a life the room has ended already")],
    "kill-not-counted": [("coop_world.c", "    w->stats.kills_sent++;\n", "")],
    "own-kill-not-recorded": [("coop_world.c", "    own_put(w, id, 1, e->gen);\n", "")],
    "own-kill-applied-back": [("coop_world.c", " && enemy_killed(w, e) && !own_has(w, w->room.area, id, 1, e->gen);", " && enemy_killed(w, e);")],
    "own-kill-of-any-life": [("coop_world.c", "o->kill == kill && o->gen == gen) return 1;", "o->kill == kill) return 1;")],
    "kill-not-forgotten-by-the-election": [("coop_world.c", "    coop_owner_forget(&w->owner, id), e->forgot = 1;\n    w->stats.kills_sent++;", "    w->stats.kills_sent++;")],
    "room-kill-not-forgotten-by-the-election": [("coop_world.c", "if (!e->forgot) coop_owner_forget(&w->owner, e->id), e->forgot = 1;", "if (0) coop_owner_forget(&w->owner, e->id), e->forgot = 1;")],
    # ---- enemies: what a peer's kill must prove
    "kill-taken-without-proof": [("coop_world.c", "if (type_l == COOP_LEDGER_DELTA && kind == COOP_LEDGER_KILL) {   /* (a break needs no proof", "if (0) {   /* (a break needs no proof")],
    "kill-proof-without-the-owner": [("coop_world.c", "coop_owner_owner(&w->owner, e->id, NULL) == from || ", "")],
    "kill-proof-without-totals": [("coop_world.c", " || coop_ledger_total(&w->ledger, e->id) >= e->base);", ");")],
    "kill-proof-of-a-made-up-life": [("coop_world.c", "const int proven = e && m.e[i].value <= e->gen &&", "const int proven = e &&")],
    "kill-for-an-unlisted-enemy-taken": [("coop_world.c", "const int proven = e && m.e[i].value <= e->gen &&\n                           (enemy_killed(w, e) || coop_owner_owner(&w->owner, e->id, NULL) == from || coop_ledger_total(&w->ledger, e->id) >= e->base);",
                                          "const int proven = !e || (m.e[i].value <= e->gen &&\n                           (enemy_killed(w, e) || coop_owner_owner(&w->owner, e->id, NULL) == from || coop_ledger_total(&w->ledger, e->id) >= e->base));")],
    "known-kill-needs-proof-again": [("coop_world.c", "(enemy_killed(w, e) || coop_owner_owner(", "(coop_owner_owner(")],
    "unproven-kill-not-counted": [("coop_world.c", "        else w->stats.kills_unproven++;", "        else {}")],
    # ---- enemies: hand-over
    "ask-not-queued": [("coop_world.c", "if (e->type == COOP_OWNER_EV_ASKED) ask_queue(w, e->id, e->member);", "if (e->type == COOP_OWNER_EV_ASKED) {}")],
    "ask-queue-unbounded": [("coop_world.c", "    if (w->asks >= COOP_WORLD_ASKS) {", "    if (0) {")],
    "lost-ask-not-counted": [("coop_world.c", "        w->stats.asks_lost++;", "")],
    "ask-answered-for-a-dead-enemy": [("coop_world.c", "int give = e && !e->gone && !enemy_killed(w, e);", "int give = e && !e->gone;")],
    "ask-answered-for-an-unlisted-enemy": [("coop_world.c", "int give = e && !e->gone && !enemy_killed(w, e);", "int give = !e || (!e->gone && !enemy_killed(w, e));")],
    "ask-never-declined": [("coop_world.c", "} else if (coop_owner_decline(&w->owner, a.id, a.member, now)) {", "} else if (0) {")],
    "decline-not-counted": [("coop_world.c", "            w->stats.asks_declined++;", "")],
    "asks-never-cleared": [("coop_world.c", "    w->asks = 0;\n}\n\n/* A life this game lists", "}\n\n/* A life this game lists")],
    "handover-gives-no-totals": [("coop_world.c", "n = coop_ledger_seed_pack(&w->ledger, a.id, e->started ? e->pct : default_pct(w, e), state, sizeof state);", "n = 0;"),
                                 ("coop_world.c", "give = n || !coop_ledger_total(&w->ledger, a.id);", "give = 1;")],
    "handover-given-not-counted": [("coop_world.c", "if (coop_owner_answer(&w->owner, a.id, a.member, state, n, now)) w->stats.handovers_given++;",
                                    "coop_owner_answer(&w->owner, a.id, a.member, state, n, now);")],
    "handover-totals-not-taken": [("coop_world.c", "        coop_ledger_seed_take(&w->ledger, e->state, e->state_n, NULL, w->owner.now);\n", "")],
    "handover-state-of-another-enemy-taken": [("coop_world.c", "|| m.area != e->area || m.id.key != e->id.key || m.id.session != e->id.session", "|| 0")],
    "handover-percentage-not-taken": [("coop_world.c", "        if (x) adopt_pct(w, x, m.gen, m.pct);\n", "")],
    "handover-percentage-unchecked": [("coop_world.c", " || (x && !pct_ok(x, m.pct))) {", ") {")],
    "handover-answers-with-100": [("coop_world.c", "e->started ? e->pct : default_pct(w, e), state, sizeof state);", "100, state, sizeof state);")],
    # ---- the owner's seed to a game that lists an enemy
    # ---- a boss's life that nobody that is ready is in ends without a death (abandon, RESET)
    "orphan-before-the-life-starts": [("coop_world.c", "if (!e->started) return 0;", "if (0) return 0;")],
    "orphan-not-listed-by-this-game": [("coop_world.c", "return (coop_owner_listers(&w->owner, e->id) & 1u << w->room.self) && !coop_owner_ready_listers(&w->owner, e->id) && !coop_owner_downed_listers(&w->owner, e->id);", "return !coop_owner_ready_listers(&w->owner, e->id) && !coop_owner_downed_listers(&w->owner, e->id);")],
    "orphan-with-a-ready-member-there": [("coop_world.c", "return (coop_owner_listers(&w->owner, e->id) & 1u << w->room.self) && !coop_owner_ready_listers(&w->owner, e->id) && !coop_owner_downed_listers(&w->owner, e->id);", "return (coop_owner_listers(&w->owner, e->id) & 1u << w->room.self) != 0;")],
    "orphan-counts-the-unready-members": [("coop_world.c", "return (coop_owner_listers(&w->owner, e->id) & 1u << w->room.self) && !coop_owner_ready_listers(&w->owner, e->id) && !coop_owner_downed_listers(&w->owner, e->id);", "return (coop_owner_listers(&w->owner, e->id) & 1u << w->room.self) && !(coop_owner_listers(&w->owner, e->id) & ~(1u << w->room.self));")],
    "abandon-timer-never-restarts": [("coop_world.c", "        } else {\n            e->orphan_ms = 0;\n        }\n    }\n}", "        }\n    }\n}")],
    "abandon-timer-never-starts": [("coop_world.c", "e->orphan_ms = now ? now : 1;", "e->orphan_ms = 0;")],
    "abandon-after-10-s": [("coop_world.h", "COOP_WORLD_ABANDON_MS = 20000", "COOP_WORLD_ABANDON_MS = 10000")],
    "abandon-after-30-s": [("coop_world.h", "COOP_WORLD_ABANDON_MS = 20000", "COOP_WORLD_ABANDON_MS = 30000")],
    "abandon-not-recorded": [("coop_world.c", "if (coop_ledger_abandon(&w->ledger, e->id, now)) w->stats.resets_sent++;", "w->stats.resets_sent++;")],
    "abandon-not-counted": [("coop_world.c", "if (coop_ledger_abandon(&w->ledger, e->id, now)) w->stats.resets_sent++;", "coop_ledger_abandon(&w->ledger, e->id, now);")],
    "later-generation-not-followed": [("coop_world.c", "} else if (coop_ledger_gen(&w->ledger, e->id) > e->gen) {", "} else if (0) {")],
    "restart-keeps-the-life": [("coop_world.c", "e->gen = gen, e->started = 0;", "e->gen = gen;")],
    "restart-keeps-the-generation": [("coop_world.c", "e->gen = gen, e->started = 0;", "e->started = 0;")],
    "reset-for-an-unlisted-boss-believed": [("coop_world.c", "const int proven = e && !e->gone && m.e[i].value <= e->gen &&", "const int proven = e && m.e[i].value <= e->gen &&")],
    "reset-of-a-future-life-believed": [("coop_world.c", "const int proven = e && !e->gone && m.e[i].value <= e->gen &&", "const int proven = e && !e->gone &&")],
    "reset-with-a-ready-member-believed": [("coop_world.c", "                           !coop_owner_ready_listers(&w->owner, e->id);\n        if (proven) ok.e[ok.n++]", "                           1;\n        if (proven) ok.e[ok.n++]")],
    "reset-unproven-not-counted": [("coop_world.c", "else w->stats.resets_unproven++;", "")],
    "reset-never-proven": [("coop_world.c", "} else if (type_l == COOP_LEDGER_DELTA && kind == COOP_LEDGER_RESET) {\n            n = proven_resets(w, bytes, n, proven, sizeof proven), bytes = proven;\n            if (!n) return DROPPED;\n        }", "}")],
    "reset-proof-keeps-nothing": [("coop_world.c", "if (proven) ok.e[ok.n++] = m.e[i];\n        else w->stats.resets_unproven++;", "if (0) ok.e[ok.n++] = m.e[i];\n        else w->stats.resets_unproven++;")],
    "view-generation-wrong": [("coop_world.c", "out->killed = killed, out->gen = e->gen;", "out->killed = killed, out->gen = 1;")],
    "seed-never-sent": [("coop_world.c", "static void seeds_frame(CoopWorld *w) {\n    if (!enemies_on(w)) return;", "static void seeds_frame(CoopWorld *w) {\n    if (1) return;")],
    "seed-sent-by-a-copy": [("coop_world.c", "        if (!e->started || coop_owner_owner(&w->owner, e->id, NULL) != w->room.self) {   /* (a copy tells nobody, and a life that starts again tells again) */\n            e->seeded = 0;\n            continue;\n        }\n", "")],
    "seed-repeated-every-frame": [("coop_world.c", "            e->seeded |= (uint16_t)(1u << m);\n", "")],
    "seed-marked-sent-when-it-was-not": [("coop_world.c", "if (!n || !to_one(w, m, 1, buf, n)) break;", "if (!n) break;\n            to_one(w, m, 1, buf, n);")],
    "seed-to-the-whole-area": [("coop_world.c", "const uint32_t to = coop_owner_listers(&w->owner, e->id) & ~(1u << w->room.self);", "const uint32_t to = coop_owner_area_members(&w->owner, w->room.area);")],
    "seed-memory-never-cleared": [("coop_world.c", "        e->seeded &= (uint16_t)to;\n", "")],
    "seed-carries-100": [("coop_world.c", "coop_ledger_seed_pack(&w->ledger, e->id, e->pct, buf, sizeof buf);", "coop_ledger_seed_pack(&w->ledger, e->id, 100, buf, sizeof buf);")],
    "seed-not-counted": [("coop_world.c", "            w->stats.seeds_sent++;\n", "")],
    "seed-marks-kept-for-a-life-not-started": [("coop_world.c", "if (!e->started || coop_owner_owner(&w->owner, e->id, NULL) != w->room.self) {   /* (a copy tells nobody, and a life that starts again tells again) */",
                                                "if (coop_owner_owner(&w->owner, e->id, NULL) != w->room.self) {   /* (a copy tells nobody, and a life that starts again tells again) */")],
    "seed-of-another-area-taken": [("coop_world.c", "    if (m.area != w->room.area) return DROPPED;\n", "")],
    "seed-from-a-member-not-in-the-area-taken": [("coop_world.c", "if (m.area != w->room.area) return DROPPED;\n    if (!(coop_owner_area_members(&w->owner, w->room.area) >> from & 1)) {", "if (m.area != w->room.area) return DROPPED;\n    if (0) {")],
    "seed-for-an-unlisted-enemy-taken": [("coop_world.c", "if (!e || e->gone || enemy_killed(w, e)) return DROPPED;   /* nothing to apply: this game does not list it, or its life is over */",
                                          "if (e && (e->gone || enemy_killed(w, e))) return DROPPED;")],
    "seed-for-a-dead-life-taken": [("coop_world.c", "if (!e || e->gone || enemy_killed(w, e)) return DROPPED;   /* nothing to apply: this game does not list it, or its life is over */",
                                    "if (!e || e->gone) return DROPPED;")],
    "seed-from-a-copy-taken": [("coop_world.c", "    if (owner != from) {\n        if (!owner && may_hold) return HOLD;", "    if (0) {\n        if (!owner && may_hold) return HOLD;")],
    "seed-does-not-wait-for-the-owner": [("coop_world.c", "        if (!owner && may_hold) return HOLD;\n        return w->stats.seeds_unproven++, DROPPED;", "        return w->stats.seeds_unproven++, DROPPED;")],
    "seed-unproven-not-counted": [("coop_world.c", "return w->stats.seeds_unproven++, DROPPED;", "return DROPPED;")],
    "seed-percentage-unchecked": [("coop_world.c", "    if (!pct_ok(e, m.pct)) return w->stats.refused++, DROPPED;\n", "")],
    "seed-refusal-not-counted": [("coop_world.c", "if (!pct_ok(e, m.pct)) return w->stats.refused++, DROPPED;", "if (!pct_ok(e, m.pct)) return DROPPED;")],
    "seed-malformed-not-counted": [("coop_world.c", "!coop_ledger_seed_msg_parse(bytes, n, &m)) return w->stats.refused++, DROPPED;", "!coop_ledger_seed_msg_parse(bytes, n, &m)) return DROPPED;")],
    "seed-not-limited": [("coop_world.c", "    if (!allowance(w, from, m.n, now)) return w->stats.limited++, DROPPED;\n    w->stats.taken++;", "    w->stats.taken++;")],
    "seed-totals-not-taken": [("coop_world.c", "    coop_ledger_seed_take(&w->ledger, bytes, n, NULL, now);\n    adopt_pct(w, e, m.gen, m.pct);", "    adopt_pct(w, e, m.gen, m.pct);")],
    "seed-percentage-not-adopted": [("coop_world.c", "    adopt_pct(w, e, m.gen, m.pct);\n    w->stats.seeds_taken++;", "    w->stats.seeds_taken++;")],
    "seed-taken-not-counted": [("coop_world.c", "    w->stats.seeds_taken++;\n", "")],
    "seed-percentage-of-another-life-adopted": [("coop_world.c", "    if (gen != e->gen || !pct_ok(e, pct)) return;", "    if (!pct_ok(e, pct)) return;")],
    "seed-percentage-keeps-the-carry": [("coop_world.c", "    if (!e->started || e->pct != pct) e->carry = 0;\n", "")],
    "percentage-allowed-to-an-enemy-800": [("coop_world.c", "pct <= (unsigned)(e->boss ? COOP_WORLD_BOSS_PCT_MAX : COOP_WORLD_LIFE_PCT_MAX)", "pct <= (unsigned)COOP_WORLD_BOSS_PCT_MAX")],
    "percentage-allowed-to-a-boss-400": [("coop_world.c", "pct <= (unsigned)(e->boss ? COOP_WORLD_BOSS_PCT_MAX : COOP_WORLD_LIFE_PCT_MAX)", "pct <= (unsigned)COOP_WORLD_LIFE_PCT_MAX")],
    "handover-state-refusal-not-counted": [("coop_world.c", "            w->stats.refused++;\n            return;\n        }\n        coop_ledger_seed_take", "            return;\n        }\n        coop_ledger_seed_take")],
    "handover-taken-not-counted": [("coop_world.c", "    w->stats.handovers_taken++;\n}", "}")],
    "election-counts-as-handover": [("coop_world.c", "else if (e->type == COOP_OWNER_EV_GAINED && e->state) take_state(w, e);", "else if (e->type == COOP_OWNER_EV_GAINED) take_state(w, e);")],
    "hint-not-passed-on": [("coop_world.c", "return coop_owner_hint(&w->owner, id, mine_m, owner_m, now);", "return 0;")],
    # ---- enemies: waiting, the area, the rule
    "waiting-forgets-a-started-life": [("coop_world.c", "            if (e->started || e->ready) e->gone = 1;   /* (a boss that is ready is kept as well: a wait is not a new visit) */\n            else memset(e, 0, sizeof *e);",
                                        "            memset(e, 0, sizeof *e);")],
    "waiting-keeps-a-life-not-started": [("coop_world.c", "            if (e->started || e->ready) e->gone = 1;   /* (a boss that is ready is kept as well: a wait is not a new visit) */\n            else memset(e, 0, sizeof *e);",
                                          "            e->gone = 1;")],
    "wait-forgets-ready": [("coop_world.c", "if (e->started || e->ready) e->gone = 1;", "if (e->started) e->gone = 1;")],
    "waiting-forgets-the-dead": [("coop_world.c", "if (!e->used || enemy_killed(w, e)) continue;", "if (!e->used) continue;")],
    "waiting-keeps-the-questions": [("coop_world.c", "        memset(w->ask, 0, sizeof w->ask);\n        w->asks = 0;\n        memset(&w->owner, 0, sizeof w->owner);",
                                     "        memset(&w->owner, 0, sizeof w->owner);")],
    "area-left-keeps-the-enemies": [("coop_world.c", "if (w->ledger.area != r->area) enemies_drop(w, 0, COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES, now);",
                                     "if (0) enemies_drop(w, 0, COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES, now);")],
    "enemy-bit-dropped-keeps-the-enemies": [("coop_world.c", "else if (same && (w->room.bits & ~bits & (COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES))) enemies_drop(w, 1, w->room.bits & ~bits, now);",
                                             "else if (0) enemies_drop(w, 1, w->room.bits & ~bits, now);")],
    "boss-bit-dropped-keeps-the-boss": [("coop_world.c", "if (!e->used || !(lost & (e->boss ? COOP_WORLD_BOSSES : COOP_WORLD_ENEMIES))) continue;",
                                         "if (!e->used || !(lost & COOP_WORLD_ENEMIES)) continue;")],
    "boss-bit-dropped-drops-the-enemies-too": [("coop_world.c", "if (!e->used || !(lost & (e->boss ? COOP_WORLD_BOSSES : COOP_WORLD_ENEMIES))) continue;",
                                                "if (!e->used) continue;")],
    "boss-bit-lost-unseen": [("coop_world.c", "else if (same && (w->room.bits & ~bits & (COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES))) enemies_drop(",
                              "else if (same && (w->room.bits & ~bits & COOP_WORLD_ENEMIES)) enemies_drop(")],
    # ---- the owner engine's list counter (PRESENT) across a wait, a stop and a new session
    "wait-forgets-the-list-counter": [("coop_world.c", "        note_seq(w);\n        for (unsigned i", "        for (unsigned i")],
    "stop-forgets-the-list-counter": [("coop_world.c", "    note_seq(w);\n    const CoopWorldSink sink = w->sink;", "    const CoopWorldSink sink = w->sink;")],
    "stop-erases-the-list-counter": [("coop_world.c", "w->sink = sink, w->stats = stats, w->present_seq = seq;", "w->sink = sink, w->stats = stats, (void)seq;")],
    "run-does-not-resume-the-list-counter": [("coop_world.c", "    if (session && w->present_seq.session == session && w->present_seq.self == self) coop_owner_resume(&w->owner, w->present_seq.last);", "")],
    "list-counter-resumed-for-another-session": [("coop_world.c", "w->present_seq.session == session && ", "")],
    "list-counter-resumed-for-another-member-id": [("coop_world.c", " && w->present_seq.self == self) coop_owner_resume", ") coop_owner_resume")],
    "list-counter-resumed-without-a-session": [("coop_world.c", "    if (session && w->present_seq.session == session", "    if (w->present_seq.session == session")],
    "list-counter-resumed-one-too-low": [("coop_world.c", "coop_owner_resume(&w->owner, w->present_seq.last);", "coop_owner_resume(&w->owner, w->present_seq.last > 1 ? w->present_seq.last - 1 : 0);")],
    "list-counter-noted-while-not-running": [("coop_world.c", "static void note_seq(CoopWorld *w) {\n    if (!w->running) return;\n", "static void note_seq(CoopWorld *w) {\n")],
    "list-counter-of-the-first-drop-kept": [("coop_world.c", "    if (!w->running) return;\n    w->present_seq.self", "    if (!w->running || w->present_seq.last) return;\n    w->present_seq.self")],
    # ---- enemies: the owner's batch, and the totals a newcomer is told
    "batch-never-sent": [("coop_world.c", "if (!enemies_on(w) || (w->batch_ms && now - w->batch_ms < COOP_WORLD_BATCH_MS)) return;", "if (1) return;")],
    "boss-batch-not-sent": [("coop_world.c", "if (!enemies_on(w) || (w->batch_ms && now - w->batch_ms < COOP_WORLD_BATCH_MS)) return;",
                             "if (!coop_world_on(w, COOP_WORLD_ENEMIES) || (w->batch_ms && now - w->batch_ms < COOP_WORLD_BATCH_MS)) return;")],
    "batch-to-every-member": [("coop_world.c", "if (len && (who >> to & 1)) to_one(w, to, 0, buf, len);", "if (len && to != w->room.self) to_one(w, to, 0, buf, len);")],
    "batch-without-flags": [("coop_world.c", "m.e[m.n].flags = o->flags[w->room.self] & COOP_OBJ_FLAGS,", "m.e[m.n].flags = 0,")],
    "batch-not-split": [("coop_world.c", "if (m.n == COOP_WORLD_BATCH_MAX || (last && m.n)) {", "if (last && m.n) {")],
    "batch-not-sampled": [("coop_world.c", "            refused |= coop_owner_sample(&w->owner, from, m.area, m.e[i].id, m.e[i].epoch, m.e[i].flags, now) == COOP_OWNER_REFUSED;", "            (void)i;")],
    "batch-refusal-not-counted": [("coop_world.c", "        if (refused) w->stats.refused++;\n        return DELIVERED;", "        return DELIVERED;")],
    "batch-taken-when-enemies-are-not-shared": [("coop_world.c", "if (!(w->room.bits & (COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES)) || !coop_world_batch_parse(bytes, n, &m))",
                                                 "if (!coop_world_batch_parse(bytes, n, &m))")],
    "batch-with-trailing-bytes": [("coop_world.c", "if (r.bad || r.n || !batch_ok(&b)) return 0;", "if (r.bad || !batch_ok(&b)) return 0;")],
    "batch-without-an-area": [("coop_world.c", "if (!b->area || !b->n || b->n > COOP_WORLD_BATCH_MAX) return 0;", "if (!b->n || b->n > COOP_WORLD_BATCH_MAX) return 0;")],
    "batch-without-entries": [("coop_world.c", "if (!b->area || !b->n || b->n > COOP_WORLD_BATCH_MAX) return 0;", "if (!b->area || b->n > COOP_WORLD_BATCH_MAX) return 0;")],
    "batch-entry-without-a-name": [("coop_world.c", "if (!b->e[i].id.key || !b->e[i].epoch ||", "if (!b->e[i].epoch ||")],
    "batch-entry-without-an-epoch": [("coop_world.c", "if (!b->e[i].id.key || !b->e[i].epoch ||", "if (!b->e[i].id.key ||")],
    "batch-entry-with-unknown-flags": [("coop_world.c", " || (b->e[i].flags & ~COOP_OBJ_FLAGS)) return 0;", ") return 0;")],
    "totals-not-told-again-to-a-newcomer": [("coop_world.c", "if (enemies_on(w) && (in & ~w->in_seen))", "if (0)")],
    "boss-totals-not-told-to-a-newcomer": [("coop_world.c", "if (enemies_on(w) && (in & ~w->in_seen))", "if (coop_world_on(w, COOP_WORLD_ENEMIES) && (in & ~w->in_seen))")],
    "totals-told-again-every-frame": [("coop_world.c", "    w->in_seen = in;\n", "")],
    "silence-back-to-2500": [("coop_owner.h", "COOP_OWNER_SILENT_MS = 5000,", "COOP_OWNER_SILENT_MS = 2500,")],
    "silence-only-3000": [("coop_owner.h", "COOP_OWNER_SILENT_MS = 5000,", "COOP_OWNER_SILENT_MS = 3000,")],
    "own-listing-lapses-in-3-s": [("coop_owner.h", "COOP_OWNER_SELF_TTL_MS = 6000,", "COOP_OWNER_SELF_TTL_MS = 3000,")],
    "wait-forgets-where-members-were": [("coop_world.c", "        w->recalls = 1;\n", "")],
    "recall-not-given-back": [("coop_world.c", "    if (w->recalls) {   /* the engine made again after a wait:", "    if (0) {   /* the engine made again after a wait:")],
    "recall-for-another-occupant": [("coop_world.c", "coop_owner_recall(&w->owner, m, w->recall[m].session, w->recall[m].area,", "coop_owner_recall(&w->owner, m, r->session[m], w->recall[m].area,")],
    # ---- one percentage for a life, the owner's: a game that does not own the enemy counts its own count's until the owner's arrives, says so, and the owner's replaces it
    "provisional-never-marked": [("coop_world.c", "e->carry = 0, e->provisional = (uint8_t)owner_is_another(w, e);", "e->carry = 0, e->provisional = 0;")],
    "provisional-marked-for-the-owner": [("coop_world.c", "e->carry = 0, e->provisional = (uint8_t)owner_is_another(w, e);", "e->carry = 0, e->provisional = 1;")],
    "provisional-ignores-the-rule": [("coop_world.c", "return w->room.difficulty == COOP_DIFFICULTY_AUTO && owner && owner != w->room.self;", "return owner && owner != w->room.self;")],
    "provisional-with-no-owner": [("coop_world.c", "return w->room.difficulty == COOP_DIFFICULTY_AUTO && owner && owner != w->room.self;", "return w->room.difficulty == COOP_DIFFICULTY_AUTO && owner != w->room.self;")],
    "provisional-kept-by-the-seed": [("coop_world.c", "e->started = 1, e->pct = pct, e->provisional = 0;", "e->started = 1, e->pct = pct;")],
    "provisional-kept-by-the-ownership": [("coop_world.c", "coop_owner_owner(&w->owner, e->id, NULL) == w->room.self) e->provisional = 0;", "coop_owner_owner(&w->owner, e->id, NULL) == w->room.self) (void)0;")],
    "replacement-not-counted": [("coop_world.c", "    if (e->started && e->provisional && e->pct != pct) w->stats.pct_replaced++;\n", "")],
    "replacement-counted-when-equal": [("coop_world.c", "if (e->started && e->provisional && e->pct != pct) w->stats.pct_replaced++;", "if (e->started && e->provisional) w->stats.pct_replaced++;")],
    "replacement-counted-for-the-owners-own": [("coop_world.c", "if (e->started && e->provisional && e->pct != pct) w->stats.pct_replaced++;", "if (e->started && e->pct != pct) w->stats.pct_replaced++;")],
    "replacement-counted-for-a-life-that-ended": [("coop_world.c", "if (e->started && e->provisional && e->pct != pct) w->stats.pct_replaced++;", "if (e->provisional && e->pct != pct) w->stats.pct_replaced++;")],
    "provisional-hit-not-counted": [("coop_world.c", "    if (e->provisional) w->stats.hits_provisional++;\n", "")],
    "every-hit-counted-provisional": [("coop_world.c", "    if (e->provisional) w->stats.hits_provisional++;\n", "    w->stats.hits_provisional++;\n")],
    "view-hides-the-provisional-of-an-unstarted-life": [("coop_world.c", "out->provisional = e->started ? e->provisional : owner_is_another(w, e);", "out->provisional = e->provisional;")],
    "view-says-provisional-for-every-life-of-a-copy": [("coop_world.c", "out->provisional = e->started ? e->provisional : owner_is_another(w, e);", "out->provisional = owner_is_another(w, e);")],
    # ---- the count has a grace: a member that went quiet counts for COOP_WORLD_COUNT_GRACE_MS after its last list (a stalled game), unless it left, changed area or is not fit
    "players-grace-is-the-list-lifetime": [("coop_world.c", "w->owner.now - x->seq_at <= COOP_WORLD_COUNT_GRACE_MS) n++;", "w->owner.now - x->seq_at <= COOP_OWNER_LIST_TTL_MS) n++;")],
    "grace-only-10-s": [("coop_world.h", "COOP_WORLD_COUNT_GRACE_MS = 15000 };", "COOP_WORLD_COUNT_GRACE_MS = 10000 };")],
    "grace-30-s": [("coop_world.h", "COOP_WORLD_COUNT_GRACE_MS = 15000 };", "COOP_WORLD_COUNT_GRACE_MS = 30000 };")],
    "players-ignore-the-status": [("coop_world.c", "x->area == w->room.area && !x->status && w->owner.now - x->seq_at <=", "x->area == w->room.area && w->owner.now - x->seq_at <=")],
    "players-ignore-the-area": [("coop_world.c", "x->accepted && x->area == w->room.area && !x->status", "x->accepted && !x->status")],
    "boss-pct-counts-only-the-listers": [("coop_world.c", "popcount(coop_owner_counted(&w->owner, e->id, COOP_WORLD_COUNT_GRACE_MS))", "popcount(coop_owner_listers(&w->owner, e->id))")],
    "boss-pct-grace-is-the-list-lifetime": [("coop_world.c", "popcount(coop_owner_counted(&w->owner, e->id, COOP_WORLD_COUNT_GRACE_MS))", "popcount(coop_owner_counted(&w->owner, e->id, COOP_OWNER_LIST_TTL_MS))")],
    "counted-without-the-silence": [("coop_owner.c", "at && o->now - x->seq_at >= COOP_OWNER_LIST_TTL_MS && o->now - at < grace_ms) mask", "at && o->now - at < grace_ms) mask")],
    "counted-grace-ignored": [("coop_owner.c", "at && o->now - x->seq_at >= COOP_OWNER_LIST_TTL_MS && o->now - at < grace_ms) mask", "at && o->now - x->seq_at >= COOP_OWNER_LIST_TTL_MS) mask")],
    "counted-grace-is-the-list-lifetime": [("coop_owner.c", "o->now - at < grace_ms) mask", "o->now - at < COOP_OWNER_LIST_TTL_MS) mask")],
    "counted-forgets-the-fit-members": [("coop_owner.c", "uint32_t mask = listers_mask(o, id, 1);", "uint32_t mask = 0;")],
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


# The registry's rows for the world (host/coop_state.c, compiled as it is: only the registry and its lookups): rule 48 and rule 51 are there with the bounds
# and defaults the layer reads them with, no id is twice in the table, and 50 (coop_boss) stays free.
REGISTRY_FIXTURE = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "coop_proto.h"
#include "coop_state.h"
@@REGISTRY@@
int main(void) {
    const CoopFeatureRule *w = coop_feature_definition(COOP_RULE_WORLD), *d = coop_feature_definition(COOP_RULE_DIFFICULTY), *m = coop_feature_definition(COOP_RULE_DAMAGE);
    assert(COOP_RULE_WORLD == 48 && COOP_RULE_DIFFICULTY == 51 && COOP_RULE_DAMAGE == 52);
    assert(w && !strcmp(w->key, "coop_world") && w->lo == 0 && w->hi == 63 && w->def == 0 && w->name && w->help);
    assert(d && !strcmp(d->key, "coop_difficulty") && d->lo == 0 && d->hi == 1 && d->def == 0);
    assert(d->name && d->name[0] && d->help && d->help[0]);                       /* it shows on the Room rules page */
    assert(m && !strcmp(m->key, "coop_damage") && m->lo == 0 && m->hi == 1 && m->def == 0 && m->name && m->name[0] && m->help && m->help[0]);
    assert(!coop_feature_definition(50));                                         /* 50 is reserved for coop_boss: nothing took it */
    for (int i = 0; coop_feature_at(i); i++)
        for (int j = i + 1; coop_feature_at(j); j++) assert(coop_feature_at(i)->id != coop_feature_at(j)->id);
    puts("PASS registry: rule 48 coop_world (0..63, off), rule 51 coop_difficulty and rule 52 coop_damage (0..1, off, shown) are there, 50 is free, no id is twice");
    return 0;
}
'''


def check_registry(cc, root, folder):
    state = (root / "host" / "coop_state.c").read_text(encoding="utf-8")
    start = state.index("// Add each lane's definitions")
    end = state.index("static int feature_value(", start)
    source, exe = folder / "registry.c", folder / "registry.exe"
    source.write_text(REGISTRY_FIXTURE.replace("@@REGISTRY@@", state[start:end]), encoding="utf-8")
    r = subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I" + str(root / "host"), str(source), "-o", str(exe)], capture_output=True, text=True)
    if r.returncode:
        print(r.stdout + r.stderr)
        return False
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    sys.stdout.write(r.stdout + r.stderr)
    return r.returncode == 0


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
        if not a.mutation and not check_registry(a.cc, root, temp):
            print("FAIL: the registry rows of the shared world")
            return 1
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
