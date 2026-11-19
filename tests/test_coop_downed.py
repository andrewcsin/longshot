"""Co-op's down but not out, the game-free engine (host/coop_downed.c, compiled as it is, with no other host file).

tests/coop_downed_test.c runs the rules of host/coop_downed.h one by one (the signed rules and what absent means, the life guard and the
threads that share it, the machine: down, bleed out, revive, wipe, mercy, the connection, a load, the title screen, a hitch, telling again;
the roster, the reviver, the pad, the clock text, the messages a receiver would take), the cases of daurosk's own fixture
(tests/lichii/dbno_test.cpp at dbb31c81) with their numbers, the hostile numbers a member can send, and then two and three games and a
reviver over a delayed lossy link with 48 random worlds checked against invariants that are worked out in the fixture from the inputs. A
second build under ThreadSanitizer runs the thread cases. --mutations compiles deliberately broken copies of the production files, each
breaking one rule, and every one must make the fixture fail.

    python -I -B tests/test_coop_downed.py [--cc gcc|clang] [--mutations | --mutation NAME]
"""
import argparse
import concurrent.futures
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc", "--mutations"]

ROOT = Path(__file__).resolve().parents[1]

SPDX = "// SPDX-License-Identifier: GPL-3.0-or-later"
CREDIT = ("// Ported from daurosk/oot-remake-multiplayer dbb31c81, lichii/hook/coop_dbno.%s (GPL-3.0-or-later), translated to C and fitted to "
          "Longshot co-op's consent rules")
CREDIT2 = ["// The loading rule, the last-standing route, the spectate and respawn rules and the threat message are translated from the same file at",
           "// 00ed8297 (v0.11.4; its SPDX line is the same there)"]

# The fixture meets the engine's second thread here (host/coop_downed.c, COOP_DOWNED_RACE_POINT); the game's build leaves it empty.
RACE_POINT = "COOP_DOWNED_RACE_POINT=do { extern void coop_downed_test_race_point(void); coop_downed_test_race_point(); } while (0)"

MUTATIONS = {}


def mutation(name, *edits):
    """Each edit: (file under host/, text, replacement). Each text occurs once in its file. A mutated production file must make the
    compiled fixture fail."""
    assert name not in MUTATIONS, name
    MUTATIONS[name] = list(edits)


C, H = "coop_downed.c", "coop_downed.h"

# ---- the signed rules
mutation("rule-absent-is-on", (C, "r.on = on == 1;", "r.on = on == 1 || on == COOP_DOWNED_ABSENT;"))
mutation("rule-any-nonzero-is-on", (C, "r.on = on == 1;", "r.on = on != 0 && on != COOP_DOWNED_ABSENT;"))
mutation("rule-two-is-on", (C, "r.on = on == 1;", "r.on = on >= 1;"))
mutation("rule-number-not-clamped-low", (C, "return v < lo ? lo : v > hi ? hi : v;", "return v > hi ? hi : v;"))
mutation("rule-number-not-clamped-high", (C, "return v < lo ? lo : v > hi ? hi : v;", "return v < lo ? lo : v;"))
mutation("rule-absent-number-is-zero", (C, "v == COOP_DOWNED_ABSENT ? def :", "v == COOP_DOWNED_ABSENT ? 0 :"))
mutation("rule-default-bleed", (H, "COOP_DOWNED_DEFAULT_BLEED_S = 45,", "COOP_DOWNED_DEFAULT_BLEED_S = 50,"))
mutation("rule-default-hold", (H, "COOP_DOWNED_DEFAULT_REVIVE_TENTHS = 30,", "COOP_DOWNED_DEFAULT_REVIVE_TENTHS = 25,"))
mutation("rule-default-hearts", (H, "COOP_DOWNED_DEFAULT_REVIVE_LIFE = 12,", "COOP_DOWNED_DEFAULT_REVIVE_LIFE = 8,"))
mutation("limit-bleed-max", (H, "COOP_DOWNED_MAX_BLEED_S = 240,", "COOP_DOWNED_MAX_BLEED_S = 255,"))
mutation("limit-bleed-min", (H, "COOP_DOWNED_MIN_BLEED_S = 10,", "COOP_DOWNED_MIN_BLEED_S = 5,"))
mutation("limit-hold-max", (H, "COOP_DOWNED_MAX_REVIVE_TENTHS = 100,", "COOP_DOWNED_MAX_REVIVE_TENTHS = 120,"))
mutation("limit-hold-min", (H, "COOP_DOWNED_MIN_REVIVE_TENTHS = 5,", "COOP_DOWNED_MIN_REVIVE_TENTHS = 1,"))
mutation("limit-hearts-max", (H, "COOP_DOWNED_MAX_REVIVE_LIFE = 80,", "COOP_DOWNED_MAX_REVIVE_LIFE = 100,"))
mutation("limit-hearts-min", (H, "COOP_DOWNED_MIN_REVIVE_LIFE = 1,", "COOP_DOWNED_MIN_REVIVE_LIFE = 0,"))
mutation("bleed-time-not-seconds", (C, "(uint64_t)rules->bleed_s * 1000000", "(uint64_t)rules->bleed_s * 100000"))
mutation("hold-time-not-tenths", (C, "(uint64_t)rules->revive_tenths * 100000", "(uint64_t)rules->revive_tenths * 1000000"))
mutation("frame-trusts-a-hand-made-bleed", (C, "rule_clamped(in->rules.bleed_s, COOP_DOWNED_MIN_BLEED_S, COOP_DOWNED_MAX_BLEED_S),", "in->rules.bleed_s,"))
mutation("frame-trusts-a-hand-made-hold", (C, "rule_clamped(in->rules.revive_tenths, COOP_DOWNED_MIN_REVIVE_TENTHS, COOP_DOWNED_MAX_REVIVE_TENTHS),", "in->rules.revive_tenths,"))
mutation("frame-trusts-a-hand-made-hearts", (C, "rule_clamped(in->rules.revive_life, COOP_DOWNED_MIN_REVIVE_LIFE, COOP_DOWNED_MAX_REVIVE_LIFE),\n", "in->rules.revive_life,\n"))
mutation("frame-on-is-exactly-one", (C, "in->rules.on != 0,", "in->rules.on == 1,"))

# ---- the life guard
mutation("guard-off-by-one", (C, "sum >= life) return (CoopDownedTaken)", "sum > life) return (CoopDownedTaken)"))
mutation("guard-downed-life-two", (H, "#define COOP_DOWNED_LIFE 1\n", "#define COOP_DOWNED_LIFE 2\n"))
mutation("guard-lethal-not-flagged", (C, "return (CoopDownedTaken){life - COOP_DOWNED_LIFE, 1};", "return (CoopDownedTaken){life - COOP_DOWNED_LIFE, 0};"))
mutation("guard-lethal-takes-all", (C, "return (CoopDownedTaken){life - COOP_DOWNED_LIFE, 1};", "return (CoopDownedTaken){sum, 1};"))
mutation("guard-holds-a-dead-link", (C, "if (sum > 0 && life > 0 && sum >= life)", "if (sum > 0 && sum >= life)"))
mutation("guard-shield-takes", (C, "return (CoopDownedTaken){0, 0};", "return (CoopDownedTaken){sum, 0};"))
mutation("guard-shield-keeps-healing-out", (C, "return (CoopDownedTaken){0, 0};", "return (CoopDownedTaken){sum < 0 ? sum : 0, 0};"))
mutation("guard-off-holds", (C, "    case COOP_DOWNED_GUARD_OFF:\n    default:\n        break;",
                              "    case COOP_DOWNED_GUARD_OFF:\n        if (sum >= life && life > 0) return (CoopDownedTaken){life - 1, 1};\n        break;\n    default:\n        break;"))
mutation("guard-unknown-shields", (C, "    case COOP_DOWNED_GUARD_OFF:\n    default:\n        break;", "    case COOP_DOWNED_GUARD_OFF:\n        break;\n    default:\n        return (CoopDownedTaken){0, 0};"))
mutation("lowered-never-to-zero", (C, "return to >= 0 && (int64_t)life - sum > to", "return to > 0 && (int64_t)life - sum > to"))
mutation("lowered-takes-nothing-else", (C, "? (int32_t)((int64_t)life - to) : sum;", "? (int32_t)((int64_t)life - to) : 0;"))
mutation("lowered-less-than-the-game", (C, "? (int32_t)((int64_t)life - to) : sum;", "? (int32_t)((int64_t)life - to) : sum / 2;"))
mutation("lowering-never-written", (C, "if (now_us < l->since_us + COOP_DOWNED_TAKE_WAIT_US) return 0;", "if (1) return 0;"))
mutation("lowering-written-at-once", (C, "if (now_us < l->since_us + COOP_DOWNED_TAKE_WAIT_US) return 0;", "if (0) return 0;"))
mutation("lowering-wait-short", (H, "enum { COOP_DOWNED_TAKE_WAIT_US = 250000 };", "enum { COOP_DOWNED_TAKE_WAIT_US = 100000 };"))
mutation("lowering-wait-from-the-first-ask", (C, "if (old == 0 || l->since_us == 0) {", "if (l->since_us == 0) {"))
mutation("lowering-drop-keeps", (C, "void coop_downed_lowering_drop(CoopDownedLowering *l) {\n    __atomic_store_n(&l->want, 0, __ATOMIC_RELEASE);\n",
                                  "void coop_downed_lowering_drop(CoopDownedLowering *l) {\n"))
mutation("lowering-take-keeps", (C, "const uint32_t old = __atomic_exchange_n(&l->want, 0, __ATOMIC_ACQ_REL);\n    return old ?",
                                 "const uint32_t old = __atomic_load_n(&l->want, __ATOMIC_ACQUIRE);\n    return old ?"))
mutation("lowering-written-and-kept", (C, "    __atomic_store_n(&l->want, 0, __ATOMIC_RELEASE);\n    l->since_us = 0;\n    *write = to;", "    l->since_us = 0;\n    *write = to;"))
mutation("life-guard-no-compare", (C, "if (__atomic_compare_exchange_n(&g->guard, &guard, (int)COOP_DOWNED_GUARD_SHIELDED, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {",
                                     "__atomic_store_n(&g->guard, (int)COOP_DOWNED_GUARD_SHIELDED, __ATOMIC_RELEASE);\n        if (1) {"))
mutation("life-guard-lethal-uncounted", (C, "__atomic_store_n(&g->lethal, 1, __ATOMIC_RELEASE);", "(void)0;"))
mutation("life-guard-not-shielded-after-lethal", (C, "&guard, (int)COOP_DOWNED_GUARD_SHIELDED, 0,", "&guard, (int)guard, 0,"))
mutation("life-guard-lethal-stays", (C, "return __atomic_exchange_n(&g->lethal, 0, __ATOMIC_ACQ_REL);", "return __atomic_load_n(&g->lethal, __ATOMIC_ACQUIRE);"))
mutation("life-guard-live-not-flag", (C, "__atomic_store_n(&g->live, live != 0, __ATOMIC_RELEASE);", "__atomic_store_n(&g->live, live, __ATOMIC_RELEASE);"))
mutation("guarded-write-unguarded", (C, "const int32_t taken = coop_downed_life_guard_step(g, life, sum);", "const int32_t taken = sum;"))
mutation("guarded-write-always-asked", (C, "return taken == sum ? to : clamp32((int64_t)life - taken);", "return to;"))
mutation("guarded-write-saturates", (C, "return taken == sum ? to : clamp32((int64_t)life - taken);", "return clamp32((int64_t)life - taken);"))

# ---- the messages a receiver would take
mutation("status-from-oneself", (C, "if (!s || s->player_number > COOP_DOWNED_MAX_PLAYERS || (s->player_number != 0 && s->player_number == self)) return 0;",
                                  "if (!s || s->player_number > COOP_DOWNED_MAX_PLAYERS) return 0;"))
mutation("status-player-out-of-range", (C, "if (!s || s->player_number > COOP_DOWNED_MAX_PLAYERS || (", "if (!s || ("))
mutation("status-state-unchecked", (C, "if (s->state > COOP_DOWNED_STATE_SPECTATING || s->left_tenths", "if (s->left_tenths"))
mutation("status-spectating-refused", (C, "if (s->state > COOP_DOWNED_STATE_SPECTATING || s->left_tenths", "if (s->state > COOP_DOWNED_STATE_OUT || s->left_tenths"))
mutation("status-state-past-spectating", (C, "if (s->state > COOP_DOWNED_STATE_SPECTATING || s->left_tenths", "if (s->state > COOP_DOWNED_STATE_SPECTATING + 1 || s->left_tenths"))
mutation("status-time-unbounded", (C, "s->left_tenths > COOP_DOWNED_MAX_LEFT_TENTHS || s->reviver > COOP_DOWNED_MAX_PLAYERS) return 0;", "s->reviver > COOP_DOWNED_MAX_PLAYERS) return 0;"))
mutation("status-reviver-out-of-range", (C, " || s->reviver > COOP_DOWNED_MAX_PLAYERS) return 0;", ") return 0;"))
mutation("status-time-while-up", (C, "(s->left_tenths != 0 || s->reviver != 0)) return 0;", "s->reviver != 0) return 0;"))
mutation("status-reviver-while-up", (C, "(s->left_tenths != 0 || s->reviver != 0)) return 0;", "s->left_tenths != 0) return 0;"))
mutation("status-progress-without-reviver", (C, "if (s->reviver == 0 && s->progress != 0) return 0;", "(void)0;"))
mutation("status-reviver-is-the-sender", (C, "s->reviver == (s->player_number ? s->player_number : self)) return 0;", "s->reviver == s->player_number) return 0;"))
mutation("revive-from-oneself", (C, "if (!r || r->player_number > COOP_DOWNED_MAX_PLAYERS || (r->player_number != 0 && r->player_number == self)) return 0;",
                                  "if (!r || r->player_number > COOP_DOWNED_MAX_PLAYERS) return 0;"))
mutation("revive-of-oneself", (C, "r->target != from &&", ""))
mutation("revive-holding-any", (C, "(r->holding == 0 || r->holding == 1)", "1"))
mutation("revive-target-any", (C, "valid_player(r->target) &&", "1 &&"))

# ---- who is in reach
mutation("reach-ignores-height", (C, "fabsf(self[1] - at[1]) <= COOP_DOWNED_REVIVE_HIGH_M * slack && level(self, at) <= COOP_DOWNED_REVIVE_REACH_M * slack;",
                                  "level(self, at) <= COOP_DOWNED_REVIVE_REACH_M * slack;"))
mutation("reach-ignores-distance", (C, "fabsf(self[1] - at[1]) <= COOP_DOWNED_REVIVE_HIGH_M * slack && level(self, at) <= COOP_DOWNED_REVIVE_REACH_M * slack;",
                                    "fabsf(self[1] - at[1]) <= COOP_DOWNED_REVIVE_HIGH_M * slack;"))
mutation("reach-without-slack", (C, "COOP_DOWNED_REVIVE_HIGH_M * slack", "COOP_DOWNED_REVIVE_HIGH_M"), (C, "COOP_DOWNED_REVIVE_REACH_M * slack", "COOP_DOWNED_REVIVE_REACH_M"))
mutation("reach-height-too-much", (H, "#define COOP_DOWNED_REVIVE_HIGH_M 2.0f", "#define COOP_DOWNED_REVIVE_HIGH_M 3.0f"))
mutation("reach-distance-too-much", (H, "#define COOP_DOWNED_REVIVE_REACH_M 2.5f", "#define COOP_DOWNED_REVIVE_REACH_M 3.5f"))
mutation("reach-distance-too-little", (H, "#define COOP_DOWNED_REVIVE_REACH_M 2.5f", "#define COOP_DOWNED_REVIVE_REACH_M 2.0f"))
mutation("reach-slack-too-much", (H, "#define COOP_DOWNED_REVIVE_SLACK 1.3f", "#define COOP_DOWNED_REVIVE_SLACK 2.0f"))
mutation("reach-keep-too-little", (H, "#define COOP_DOWNED_KEEP_SLACK 1.2f", "#define COOP_DOWNED_KEEP_SLACK 1.0f"))
mutation("reach-keep-too-much", (H, "#define COOP_DOWNED_KEEP_SLACK 1.2f", "#define COOP_DOWNED_KEEP_SLACK 2.0f"))

# ---- the machine: who revives
mutation("hold-lives-too-long", (H, "COOP_DOWNED_HOLD_LIVE_US = 700000,", "COOP_DOWNED_HOLD_LIVE_US = 1500000,"))
mutation("hold-lives-too-short", (H, "COOP_DOWNED_HOLD_LIVE_US = 700000,", "COOP_DOWNED_HOLD_LIVE_US = 300000,"))
mutation("hold-live-boundary", (C, "in->now_us > at + COOP_DOWNED_HOLD_LIVE_US", "in->now_us >= at + COOP_DOWNED_HOLD_LIVE_US"))
mutation("hold-let-go-kept", (C, "m->hold_us[from] = holding ? (now_us > 1 ? now_us : 1) : 0;", "m->hold_us[from] = (now_us > 1 ? now_us : 1);"))
mutation("hold-from-no-member", (C, "if (valid_player(from)) m->hold_us[from]", "if (1) m->hold_us[from]"))
mutation("pick-a-downed-teammate", (C, "t->state != COOP_DOWNED_STATE_UP || !t->in_game ||\n            !same_scene", "!t->in_game ||\n            !same_scene"))
mutation("pick-one-not-in-the-game", (C, "t->state != COOP_DOWNED_STATE_UP || !t->in_game ||\n            !same_scene", "t->state != COOP_DOWNED_STATE_UP ||\n            !same_scene"))
mutation("pick-from-another-scene", (C, "            !same_scene(t->scene, in->scene) || !t->has_position", "            !t->has_position"))
mutation("pick-with-no-place", (C, "!t->has_position || !coop_downed_in_reach(in->position, t->position, COOP_DOWNED_REVIVE_SLACK))\n            continue;",
                                 "!coop_downed_in_reach(in->position, t->position, COOP_DOWNED_REVIVE_SLACK))\n            continue;"))
mutation("pick-out-of-reach", (C, "!t->has_position || !coop_downed_in_reach(in->position, t->position, COOP_DOWNED_REVIVE_SLACK))\n            continue;",
                              "!t->has_position)\n            continue;"))
mutation("pick-ourselves", (C, "if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game ||\n            !same_scene", "if (!valid_player(t->number) || t->state != COOP_DOWNED_STATE_UP || !t->in_game ||\n            !same_scene"))
mutation("pick-no-member", (C, "if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game ||\n            !same_scene", "if (t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game ||\n            !same_scene"))
mutation("pick-an-old-hold", (C, "if (at == 0 || in->now_us > at + COOP_DOWNED_HOLD_LIVE_US) continue;", "if (at == 0) continue;"))
mutation("pick-with-no-hold", (C, "if (at == 0 || in->now_us > at + COOP_DOWNED_HOLD_LIVE_US) continue;", "if (in->now_us > at + COOP_DOWNED_HOLD_LIVE_US) continue;"))
mutation("pick-not-sticky", (C, "if (t->number == m->reviver) return m->reviver;", "(void)0;"))
mutation("pick-the-higher-number", (C, "t->number < best) best = t->number;", "t->number > best) best = t->number;"))
mutation("pick-the-first-in-the-list", (C, "if (best == 0 || t->number < best) best = t->number;", "if (best == 0) best = t->number;"))

# ---- the machine: time
mutation("step-uncapped", (C, "min64(in->now_us - m->last_us, COOP_DOWNED_MAX_STEP_US)", "(in->now_us - m->last_us)"))
mutation("step-cap-too-big", (H, "COOP_DOWNED_MAX_STEP_US = 250000,", "COOP_DOWNED_MAX_STEP_US = 500000,"))
mutation("load-counts-as-time", (C, "in->now_us <= m->last_us || !in->has_life ? 0", "in->now_us <= m->last_us ? 0"))
mutation("clock-back-counts", (C, "m->last_us == 0 || in->now_us <= m->last_us || !in->has_life ? 0", "m->last_us == 0 || !in->has_life ? 0"))
mutation("alone-counts-offline", (C, "m->alone_us = someone_up || !in->connected ? 0 : m->alone_us + step;", "m->alone_us = someone_up ? 0 : m->alone_us + step;"))
mutation("wipe-never", (C, "} else if (m->alone_us >= COOP_DOWNED_WIPE_GRACE_US) {", "} else if (0) {"))
mutation("wipe-grace-short", (H, "COOP_DOWNED_WIPE_GRACE_US = 3000000,", "COOP_DOWNED_WIPE_GRACE_US = 1000000,"))
mutation("wipe-grace-long", (H, "COOP_DOWNED_WIPE_GRACE_US = 3000000,", "COOP_DOWNED_WIPE_GRACE_US = 5000000,"))
mutation("wipe-count-not-restarted", (C, "m->alone_us = someone_up || !in->connected ? 0 : m->alone_us + step;", "m->alone_us = someone_up || !in->connected ? m->alone_us : m->alone_us + step;"))
mutation("standing-is-any-state", (C, "t->state == COOP_DOWNED_STATE_UP && (t->in_game || t->loading)) someone_up = 1;", "(t->in_game || t->loading)) someone_up = 1;"))
mutation("standing-is-on-the-title-screen", (C, "t->state == COOP_DOWNED_STATE_UP && (t->in_game || t->loading)) someone_up = 1;", "t->state == COOP_DOWNED_STATE_UP) someone_up = 1;"))
mutation("standing-is-ourselves", (C, "valid_player(t->number) && t->number != in->self && t->state == COOP_DOWNED_STATE_UP && (t->in_game || t->loading)) someone_up = 1;",
                                  "valid_player(t->number) && t->state == COOP_DOWNED_STATE_UP && (t->in_game || t->loading)) someone_up = 1;"))
mutation("standing-is-no-member", (C, "valid_player(t->number) && t->number != in->self && t->state == COOP_DOWNED_STATE_UP && (t->in_game || t->loading)) someone_up = 1;",
                                  "t->number != in->self && t->state == COOP_DOWNED_STATE_UP && (t->in_game || t->loading)) someone_up = 1;"))
mutation("loading-cap-never", (C, "if (t->loading && !t->in_game && t->loading_us > COOP_DOWNED_LOADING_CAP_US) continue;", "if (0) continue;"))
mutation("loading-cap-at-once", (C, "if (t->loading && !t->in_game && t->loading_us > COOP_DOWNED_LOADING_CAP_US) continue;", "if (t->loading && !t->in_game) continue;"))
mutation("loading-cap-boundary", (C, "t->loading_us > COOP_DOWNED_LOADING_CAP_US) continue;", "t->loading_us >= COOP_DOWNED_LOADING_CAP_US) continue;"))
mutation("loading-cap-too-short", (H, "COOP_DOWNED_LOADING_CAP_US = 120000000,", "COOP_DOWNED_LOADING_CAP_US = 60000000,"))
mutation("loading-cap-too-long", (H, "COOP_DOWNED_LOADING_CAP_US = 120000000,", "COOP_DOWNED_LOADING_CAP_US = 180000000,"))
mutation("loading-cap-drops-one-in-a-map", (C, "if (t->loading && !t->in_game && t->loading_us > COOP_DOWNED_LOADING_CAP_US) continue;", "if (t->loading && t->loading_us > COOP_DOWNED_LOADING_CAP_US) continue;"))
mutation("loading-is-not-standing", (C, "&& (t->in_game || t->loading)) someone_up = 1;", "&& t->in_game) someone_up = 1;"))
mutation("only-loading-is-standing", (C, "&& (t->in_game || t->loading)) someone_up = 1;", "&& t->loading) someone_up = 1;"))
mutation("standing-needs-both", (C, "&& (t->in_game || t->loading)) someone_up = 1;", "&& (t->in_game && t->loading)) someone_up = 1;"))
mutation("loading-revives", (C, "t->state != COOP_DOWNED_STATE_UP || !t->in_game ||\n            !same_scene", "t->state != COOP_DOWNED_STATE_UP || (!t->in_game && !t->loading) ||\n            !same_scene"))
mutation("bleed-runs-while-revived", (C, "m->held_us += step;   // the bleed-out stands still meanwhile", "m->held_us += step, m->left_us -= min64(m->left_us, step);"))
mutation("hold-ring-kept-when-let-go", (C, "            m->held_us = 0;\n            m->left_us -= min64(m->left_us, step);", "            m->left_us -= min64(m->left_us, step);"))
mutation("revive-one-frame-late", (C, "m->held_us >= coop_downed_revive_us(&rules)", "m->held_us > coop_downed_revive_us(&rules)"))
mutation("revive-twice-as-fast", (C, "m->held_us >= coop_downed_revive_us(&rules)", "m->held_us * 2 >= coop_downed_revive_us(&rules)"))
mutation("revive-by-nobody", (C, "out->by = m->reviver;", "out->by = 0;"))
mutation("revive-without-mercy", (C, "            enter(m, COOP_DOWNED_STATE_UP, in->now_us);\n            m->mercy_until_us = in->now_us + COOP_DOWNED_MERCY_US;", "            enter(m, COOP_DOWNED_STATE_UP, in->now_us);\n            m->mercy_until_us = 0;"))
mutation("mercy-short", (H, "COOP_DOWNED_MERCY_US = 2000000,", "COOP_DOWNED_MERCY_US = 1000000,"))
mutation("mercy-long", (H, "COOP_DOWNED_MERCY_US = 2000000,", "COOP_DOWNED_MERCY_US = 4000000,"))
mutation("revive-hearts-not-limited-by-max", (C, "in->has_max_life && in->max_life > 0 && in->max_life < rules.revive_life ? in->max_life : rules.revive_life;", "rules.revive_life;"))
mutation("revive-hearts-of-a-max-of-nothing", (C, "in->has_max_life && in->max_life > 0 && in->max_life < rules.revive_life", "in->has_max_life && in->max_life < rules.revive_life"))
mutation("revive-hearts-of-an-unknown-max", (C, "in->has_max_life && in->max_life > 0 && in->max_life < rules.revive_life", "in->max_life > 0 && in->max_life < rules.revive_life"))

# ---- the machine: going down, out and back
mutation("down-without-a-hit", (C, "if (active && in->lethal) {", "if (active) {"))
mutation("down-in-no-room", (C, "const int active = rules.on && in->connected && in->guard_live;", "const int active = rules.on && in->guard_live;"))
mutation("down-without-the-guard", (C, "const int active = rules.on && in->connected && in->guard_live;", "const int active = rules.on && in->connected;"))
mutation("down-with-the-rule-off", (C, "const int active = rules.on && in->connected && in->guard_live;", "const int active = in->connected && in->guard_live;"))
mutation("down-with-half-the-bleed", (C, "m->left_us = coop_downed_bleed_us(&rules);", "m->left_us = coop_downed_bleed_us(&rules) / 2;"))
mutation("game-death-not-seen", (C, "if (in->has_life && in->life <= 0) {", "if (0) {"))
mutation("game-death-then-stuck-out", (C, "    m->out_seen_dead = 1;\n    push(out, COOP_DOWNED_EVENT_DIED);\n}", "    push(out, COOP_DOWNED_EVENT_DIED);\n}"))
mutation("game-death-is-not-told", (C, "    m->out_seen_dead = 1;\n    push(out, COOP_DOWNED_EVENT_DIED);\n}", "    m->out_seen_dead = 1;\n}"))
mutation("game-death-is-a-bleed-out", (C, "    m->out_seen_dead = 1;\n    push(out, COOP_DOWNED_EVENT_DIED);\n}", "    m->out_seen_dead = 1;\n    push(out, COOP_DOWNED_EVENT_BLED_OUT);\n}"))
mutation("game-death-enters-up", (C, "static void died(CoopDownedMachine *m, uint64_t now_us, CoopDownedOutput *out) {\n    enter(m, COOP_DOWNED_STATE_OUT, now_us);", "static void died(CoopDownedMachine *m, uint64_t now_us, CoopDownedOutput *out) {\n    enter(m, COOP_DOWNED_STATE_UP, now_us);"))
mutation("dying-never-out", (C, "} else if (active && m->dying_since_us != 0 && (", "} else if (0 && m->dying_since_us != 0 && ("))
mutation("dying-out-without-the-rules", (C, "} else if (active && m->dying_since_us != 0 && (", "} else if (m->dying_since_us != 0 && ("))
mutation("dying-out-before-it-began", (C, "} else if (active && m->dying_since_us != 0 && (", "} else if (active && ("))
mutation("dying-link-gone-ignored", (C, "(!in->has_life || (in->life <= 0 && in->now_us >= m->dying_since_us + COOP_DOWNED_DYING_US))", "(in->has_life && in->life <= 0 && in->now_us >= m->dying_since_us + COOP_DOWNED_DYING_US)"))
mutation("dying-never-times-out", (C, "(!in->has_life || (in->life <= 0 && in->now_us >= m->dying_since_us + COOP_DOWNED_DYING_US))", "(!in->has_life)"))
mutation("dying-out-at-once", (C, "(!in->has_life || (in->life <= 0 && in->now_us >= m->dying_since_us + COOP_DOWNED_DYING_US))", "(!in->has_life || in->life <= 0)"))
mutation("dying-life-back-is-out", (C, "(!in->has_life || (in->life <= 0 && in->now_us >= m->dying_since_us + COOP_DOWNED_DYING_US))", "(!in->has_life || in->now_us >= m->dying_since_us + COOP_DOWNED_DYING_US)"))
mutation("dying-boundary", (C, "in->now_us >= m->dying_since_us + COOP_DOWNED_DYING_US", "in->now_us > m->dying_since_us + COOP_DOWNED_DYING_US"))
mutation("dying-timeout-short", (H, "COOP_DOWNED_DYING_US = 8000000,", "COOP_DOWNED_DYING_US = 4000000,"))
mutation("dying-timeout-long", (H, "COOP_DOWNED_DYING_US = 8000000,", "COOP_DOWNED_DYING_US = 12000000,"))
mutation("dying-never-begins", (C, "} else if (active && in->has_life && in->life <= 0) {", "} else if (0) {"))
mutation("dying-begins-without-the-rules", (C, "} else if (active && in->has_life && in->life <= 0) {", "} else if (in->has_life && in->life <= 0) {"))
mutation("dying-begins-without-a-link", (C, "} else if (active && in->has_life && in->life <= 0) {", "} else if (active && in->life <= 0) {"))
mutation("dying-begins-at-a-negative-life", (C, "} else if (active && in->has_life && in->life <= 0) {", "} else if (active && in->has_life && in->life < 0) {"))
mutation("dying-count-restarts-every-frame", (C, "if (m->dying_since_us == 0) m->dying_since_us = in->now_us > 1 ? in->now_us : 1;", "m->dying_since_us = in->now_us > 1 ? in->now_us : 1;"))
mutation("dying-clock-of-nothing", (C, "if (m->dying_since_us == 0) m->dying_since_us = in->now_us > 1 ? in->now_us : 1;", "if (m->dying_since_us == 0) m->dying_since_us = in->now_us;"))
mutation("dying-kept-when-life-comes-back", (C, "} else if (!active || in->has_life) {\n            m->dying_since_us = 0;", "} else if (!active) {\n            m->dying_since_us = 0;"))
mutation("dying-kept-when-out-of-force", (C, "} else if (!active || in->has_life) {\n            m->dying_since_us = 0;", "} else if (in->has_life) {\n            m->dying_since_us = 0;"))
mutation("dying-kept-by-a-state-change", (C, "    m->out_seen_dead = 0;\n    m->dying_since_us = 0;\n", "    m->out_seen_dead = 0;\n"))
mutation("rules-off-in-no-room", (C, "if (in->connected && !rules.on) {", "if (!rules.on) {"))
mutation("rules-off-leaves-the-quarter-heart", (C, "            out->has_write_life = 1, out->write_life = revive_life;\n            push(out, COOP_DOWNED_EVENT_GOT_UP);", "            push(out, COOP_DOWNED_EVENT_GOT_UP);"))
mutation("title-screen-never", (C, "if (m->gone_since_us != 0 && in->now_us >= m->gone_since_us + COOP_DOWNED_GONE_US) {", "if (0) {"))
mutation("title-screen-too-soon", (H, "COOP_DOWNED_GONE_US = 20000000,", "COOP_DOWNED_GONE_US = 5000000,"))
mutation("title-screen-clock-not-reset", (C, "if (in->has_life) m->gone_since_us = 0;", "if (0) m->gone_since_us = 0;"))
mutation("out-writes-nothing", (C, "    enter(m, COOP_DOWNED_STATE_OUT, now_us);\n    out->has_write_life = 1, out->write_life = 0;", "    enter(m, COOP_DOWNED_STATE_OUT, now_us);"))
mutation("out-writes-never-again", (C, "} else if (in->now_us >= m->out_written_us + COOP_DOWNED_OUT_AGAIN_US) {", "} else if (0) {"))
mutation("out-writes-again-too-soon", (H, "COOP_DOWNED_OUT_AGAIN_US = 500000,", "COOP_DOWNED_OUT_AGAIN_US = 100000,"))
mutation("out-writes-again-from-the-start", (C, "m->out_written_us = now_us;", "(void)now_us;"))
mutation("back-without-a-death", (C, "} else if (m->out_seen_dead) {", "} else if (1) {"))
mutation("back-silently", (C, "            push(out, COOP_DOWNED_EVENT_BACK);\n", ""))
mutation("downed-life-not-put-back", (C, "} else if (in->has_life && in->life != COOP_DOWNED_LIFE) {", "} else if (0) {"))
mutation("downed-life-written-every-frame", (C, "} else if (in->has_life && in->life != COOP_DOWNED_LIFE) {", "} else if (1) {"))
mutation("holds-survive-a-change-of-state", (C, "    memset(m->hold_us, 0, sizeof m->hold_us);\n}", "}"))
mutation("ring-survives-a-revive", (C, "    m->state = state;\n    m->held_us = 0;\n", "    m->state = state;\n"))
mutation("guard-alone-is-last-stand", (C, ": active && someone_up         ? COOP_DOWNED_GUARD_LAST_STAND", ": active                       ? COOP_DOWNED_GUARD_LAST_STAND"))
mutation("guard-last-stand-with-the-rule-off", (C, ": active && someone_up         ? COOP_DOWNED_GUARD_LAST_STAND", ": someone_up                   ? COOP_DOWNED_GUARD_LAST_STAND"))
mutation("guard-downed-is-last-stand", (C, "out->guard = COOP_DOWNED_GUARD_SHIELDED;\n        out->left_us", "out->guard = COOP_DOWNED_GUARD_LAST_STAND;\n        out->left_us"))
mutation("guard-out-is-shielded", (C, "case COOP_DOWNED_STATE_OUT:\n        out->guard = COOP_DOWNED_GUARD_OFF;", "case COOP_DOWNED_STATE_OUT:\n        out->guard = COOP_DOWNED_GUARD_SHIELDED;"))
mutation("guard-mercy-ignored", (C, "out->guard = in->now_us < m->mercy_until_us ?", "out->guard = 0 ?"))
mutation("progress-too-slow", (C, "(float)m->held_us / (float)coop_downed_revive_us(&rules))", "(float)m->held_us / ((float)coop_downed_revive_us(&rules) * 2))"))
mutation("time-left-off-by-one", (C, "out->left_us = m->left_us;", "out->left_us = m->left_us + 1;"))

# ---- what is told
mutation("status-time-rounded-down", (C, "(m->left_us + 99999) / 100000", "m->left_us / 100000"))
mutation("status-without-reviver", (C, "        status.reviver = m->reviver;\n", ""))
mutation("status-progress-short", (C, "(uint8_t)(out->progress * 255.0f)", "(uint8_t)(out->progress * 254.0f)"))
mutation("status-of-up-first", (C, "due = m->state != COOP_DOWNED_STATE_UP;", "due = 1;"))
mutation("status-every-frame", (C, "due = in->now_us >= m->sent_us + (m->reviver != 0 ? COOP_DOWNED_STATE_SEND_REVIVING_US : COOP_DOWNED_STATE_SEND_US);", "due = 1;"))
mutation("status-change-not-told-at-once", (C, "m->sent.reviver != status.reviver) {\n        due = 1;", "m->sent.reviver != status.reviver) {\n        due = 0;"))
mutation("status-new-reviver-not-told-at-once", (C, "} else if (m->sent.state != status.state || m->sent.reviver != status.reviver) {", "} else if (m->sent.state != status.state) {"))
mutation("status-period-short", (H, "COOP_DOWNED_STATE_SEND_US = 500000,", "COOP_DOWNED_STATE_SEND_US = 100000,"))
mutation("status-period-reviving-long", (H, "COOP_DOWNED_STATE_SEND_REVIVING_US = 100000,", "COOP_DOWNED_STATE_SEND_REVIVING_US = 500000,"))
mutation("status-time-not-kept", (C, "        m->sent_us = in->now_us;\n", ""))
mutation("tell-again-ignored", (C, "if (m->tell_again && m->state != COOP_DOWNED_STATE_UP) due = 1;", "(void)0;"))
mutation("tell-again-says-up", (C, "if (m->tell_again && m->state != COOP_DOWNED_STATE_UP) due = 1;", "if (m->tell_again) due = 1;"))
mutation("tell-again-kept", (C, "    m->tell_again = 0;\n    if (due) {", "    if (due) {"))
mutation("offline-says-something", (C, "if (!in->connected) {\n        m->has_sent = 0;", "if (0) {\n        m->has_sent = 0;"))
mutation("offline-remembers-what-was-told", (C, "m->has_sent = 0;   // a new connection knows nothing of us", "(void)0;"))

# ---- the roster
mutation("roster-takes-an-invalid-status", (C, "if (!valid_player(status->player_number) || !coop_downed_status_valid(status, r->self)) return 0;", "if (!valid_player(status->player_number)) return 0;"))
mutation("roster-takes-no-member", (C, "if (!valid_player(status->player_number) || !coop_downed_status_valid(status, r->self)) return 0;", "if (!coop_downed_status_valid(status, r->self)) return 0;"))
mutation("roster-takes-its-own-status", (C, "!coop_downed_status_valid(status, r->self)) return 0;", "!coop_downed_status_valid(status, 0)) return 0;"))
mutation("roster-forgets-nobody", (C, "    r->entries[number].present = 0;\n    r->threats[number].present = 0;", "    r->threats[number].present = 0;"))
mutation("roster-clear-ignored", (C, "    memset(r->entries, 0, sizeof r->entries);\n    memset(r->threats, 0, sizeof r->threats);", "    (void)r;"))
mutation("roster-forgets-no-threat", (C, "    r->entries[number].present = 0;\n    r->threats[number].present = 0;", "    r->entries[number].present = 0;"))
mutation("roster-clear-keeps-threats", (C, "    memset(r->entries, 0, sizeof r->entries);\n    memset(r->threats, 0, sizeof r->threats);", "    memset(r->entries, 0, sizeof r->entries);"))
mutation("roster-clear-keeps-states", (C, "    memset(r->entries, 0, sizeof r->entries);\n    memset(r->threats, 0, sizeof r->threats);", "    memset(r->threats, 0, sizeof r->threats);"))
mutation("roster-remembers-who-left", (C, "if (!valid_player(number) || !r->entries[number].present) return COOP_DOWNED_STATE_UP;", "if (!valid_player(number)) return COOP_DOWNED_STATE_UP;"))
mutation("roster-out-is-downed", (C, "if (coop_downed_roster_state_of(r, number) != COOP_DOWNED_STATE_DOWNED) return 0;", "if (coop_downed_roster_state_of(r, number) == COOP_DOWNED_STATE_UP) return 0;"))
mutation("roster-time-runs-while-revived", (C, "if (entry->status.reviver != 0 || now_us <= entry->at_us) return said;", "if (now_us <= entry->at_us) return said;"))
mutation("roster-time-below-nothing", (C, "return said - min64(said, now_us - entry->at_us);", "return said - (now_us - entry->at_us);"))
mutation("roster-time-before-the-status", (C, "if (entry->status.reviver != 0 || now_us <= entry->at_us) return said;", "if (entry->status.reviver != 0) return said;"))
mutation("roster-time-units", (C, "(uint64_t)entry->status.left_tenths * 100000", "(uint64_t)entry->status.left_tenths * 10000"))

# ---- the reviver
mutation("reviver-another-scene", (C, "|| !same_scene(f->scene, scene)) continue;", ") continue;"))
mutation("reviver-unable", (C, "if (able && fallen) {", "if (fallen) {"))
mutation("scene-empty-is-a-scene", (C, "if (!s || !s[0]) return 0;", "if (!s) return 0;"))
mutation("scene-unterminated-is-a-scene", (C, "        if (!s[i]) return 1;\n    return 0;", "        if (!s[i]) return 1;\n    return 1;"))
mutation("reviver-revives-itself", (C, "if (!valid_player(f->number) || f->number == self ||", "if (!valid_player(f->number) ||"))
mutation("reviver-no-member", (C, "if (!valid_player(f->number) || f->number == self ||", "if (f->number == self ||"))
mutation("reviver-not-sticky", (C, "if (f->number == r->target && coop_downed_in_reach(self_position, f->position, COOP_DOWNED_KEEP_SLACK)) {", "if (0) {"))
mutation("reviver-the-farthest", (C, "m < pick_m ||", "m > pick_m ||"))
mutation("reviver-a-tie-goes-high", (C, "(m == pick_m && f->number < pick)", "(m == pick_m && f->number > pick)"))
mutation("reviver-the-first-in-reach", (C, "if (pick == 0 || m < pick_m || (m == pick_m && f->number < pick)) {", "if (pick == 0) {"))
mutation("reviver-no-reach", (C, "if (!coop_downed_in_reach(self_position, f->position, 1.0f)) continue;", "(void)0;"))
mutation("reviver-reach-with-slack", (C, "if (!coop_downed_in_reach(self_position, f->position, 1.0f)) continue;", "if (!coop_downed_in_reach(self_position, f->position, COOP_DOWNED_REVIVE_SLACK)) continue;"))
mutation("reviver-never-lets-go", (C, "if (r->holding && (pick != r->target || !button)) {", "if (0) {"))
mutation("reviver-lets-go-only-of-the-button", (C, "(pick != r->target || !button)", "!button"))
mutation("reviver-lets-go-only-of-the-target", (C, "(pick != r->target || !button)", "pick != r->target"))
mutation("reviver-lets-go-of-the-wrong-one", (C, "(CoopDownedRevive){0, r->target, 0}", "(CoopDownedRevive){0, pick, 0}"))
mutation("reviver-says-it-every-frame", (C, "if (!r->holding || now_us >= r->sent_us + COOP_DOWNED_HOLD_SEND_US) {", "if (1) {"))
mutation("reviver-says-it-once", (C, "if (!r->holding || now_us >= r->sent_us + COOP_DOWNED_HOLD_SEND_US) {", "if (!r->holding) {"))
mutation("reviver-says-it-seldom", (H, "COOP_DOWNED_HOLD_SEND_US = 200000,", "COOP_DOWNED_HOLD_SEND_US = 400000,"))
mutation("reviver-holds-without-the-button", (C, "if (r->target != 0 && button) {", "if (r->target != 0) {"))
mutation("reviver-never-holds", (C, "        r->holding = 1;\n    }\n    out->holding = r->holding;", "        r->holding = 0;\n    }\n    out->holding = r->holding;"))
mutation("reviver-forgets-when-it-said-it", (C, "            r->sent_us = now_us;\n", ""))
mutation("reviver-takes-the-button-when-holding", (C, "return r->target != 0; }", "return r->holding; }"))

# ---- the pad
mutation("pad-downed-keeps-a", (C, "out.buttons &= COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS |", "out.buttons &= COOP_DOWNED_PAD_A | COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS |"))
mutation("pad-downed-no-plus", (C, "out.buttons &= COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS |", "out.buttons &= COOP_DOWNED_PAD_MINUS |"))
mutation("pad-downed-no-minus", (C, "out.buttons &= COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS |", "out.buttons &= COOP_DOWNED_PAD_PLUS |"))
mutation("pad-downed-no-camera", (C, "COOP_DOWNED_PAD_STICK_L_DIRS | COOP_DOWNED_PAD_STICK_R_DIRS;", "COOP_DOWNED_PAD_STICK_L_DIRS;"))
mutation("pad-downed-no-left-stick", (C, "COOP_DOWNED_PAD_STICK_L_DIRS | COOP_DOWNED_PAD_STICK_R_DIRS;", "COOP_DOWNED_PAD_STICK_R_DIRS;"))
mutation("pad-crawl-too-fast", (H, "#define COOP_DOWNED_CRAWL_STICK_PERCENT 30", "#define COOP_DOWNED_CRAWL_STICK_PERCENT 50"))
mutation("pad-crawl-only-sideways", (C, "out.stick[1] = (int32_t)((int64_t)in->stick[1] * COOP_DOWNED_CRAWL_STICK_PERCENT / 100);", "out.stick[1] = in->stick[1];"))
mutation("pad-crawl-the-camera-too", (C, "    return out;\n}\n\nCoopDownedPad coop_downed_reviver_pad", "    out.stick[2] = out.stick[2] * 30 / 100;\n    return out;\n}\n\nCoopDownedPad coop_downed_reviver_pad"))
mutation("pad-reviver-keeps-a", (C, "out.buttons &= ~COOP_DOWNED_PAD_A;", "(void)out;"))
mutation("pad-reviver-loses-more", (C, "out.buttons &= ~COOP_DOWNED_PAD_A;", "out.buttons &= ~(COOP_DOWNED_PAD_A | COOP_DOWNED_PAD_PLUS);"))
mutation("pad-a-is-another-bit", (H, "#define COOP_DOWNED_PAD_A (1ull << 0)", "#define COOP_DOWNED_PAD_A (1ull << 1)"))
mutation("pad-plus-is-another-bit", (H, "#define COOP_DOWNED_PAD_PLUS (1ull << 10)", "#define COOP_DOWNED_PAD_PLUS (1ull << 9)"))
mutation("pad-minus-is-another-bit", (H, "#define COOP_DOWNED_PAD_MINUS (1ull << 11)", "#define COOP_DOWNED_PAD_MINUS (1ull << 12)"))
mutation("pad-left-stick-is-three-directions", (H, "#define COOP_DOWNED_PAD_STICK_L_DIRS (0xFull << 16)", "#define COOP_DOWNED_PAD_STICK_L_DIRS (0x7ull << 16)"))

# ---- spectating, the respawn and the threat (second take)
mutation("spectate-absent-is-on", (C, "r.spectate = r.on && spectate == 1;", "r.spectate = r.on && (spectate == 1 || spectate == COOP_DOWNED_ABSENT);"))
mutation("spectate-two-is-on", (C, "r.spectate = r.on && spectate == 1;", "r.spectate = r.on && spectate >= 1;"))
mutation("spectate-without-the-mode", (C, "r.spectate = r.on && spectate == 1;", "r.spectate = spectate == 1;"))
mutation("spectate-never", (C, "r.spectate = r.on && spectate == 1;", "r.spectate = 0;"))
mutation("frame-spectate-without-the-mode", (C, "in->rules.on != 0 && in->rules.spectate != 0};", "in->rules.spectate != 0};"))
mutation("frame-spectate-exactly-one", (C, "in->rules.on != 0 && in->rules.spectate != 0};", "in->rules.on != 0 && in->rules.spectate == 1};"))
mutation("bleed-out-never-spectates", (C, "} else if (m->left_us == 0 && !rules.spectate) {", "} else if (m->left_us == 0) {"))
mutation("bleed-out-always-spectates", (C, "} else if (m->left_us == 0 && !rules.spectate) {", "} else if (0) {"))
mutation("bleed-out-spectates-on-no-clock", (C, "            if (m->left_us == 0) {\n                // Not revived in time", "            if (1) {\n                // Not revived in time"))
mutation("bleed-out-watches-nobody", (C, "                m->watch = pick_watch(m, in, team_n, 0);\n                out->by = m->watch;", "                m->watch = 0;\n                out->by = m->watch;"))
mutation("bleed-out-says-nothing-of-whom", (C, "                out->by = m->watch;\n                push(out, COOP_DOWNED_EVENT_BLED_OUT);", "                push(out, COOP_DOWNED_EVENT_BLED_OUT);"))
mutation("bleed-out-spectator-not-told", (C, "                push(out, COOP_DOWNED_EVENT_BLED_OUT);\n            }\n            if (in->has_life && in->life != COOP_DOWNED_LIFE) {", "            }\n            if (in->has_life && in->life != COOP_DOWNED_LIFE) {"))
mutation("downed-life-not-put-back-after-spectate-rule", (C, "            if (in->has_life && in->life != COOP_DOWNED_LIFE) {\n                out->has_write_life = 1, out->write_life = COOP_DOWNED_LIFE;\n            }\n        }\n        break;\n    case COOP_DOWNED_STATE_OUT:",
                                                       "            if (0) {\n                out->has_write_life = 1, out->write_life = COOP_DOWNED_LIFE;\n            }\n        }\n        break;\n    case COOP_DOWNED_STATE_OUT:"))
mutation("spectator-life-not-put-back", (C, "            } else if (in->has_life && in->life != COOP_DOWNED_LIFE) {\n                out->has_write_life = 1, out->write_life = COOP_DOWNED_LIFE;", "            } else if (0) {\n                out->has_write_life = 1, out->write_life = COOP_DOWNED_LIFE;"))
mutation("spectator-life-written-always", (C, "            } else if (in->has_life && in->life != COOP_DOWNED_LIFE) {\n                out->has_write_life = 1, out->write_life = COOP_DOWNED_LIFE;", "            } else if (1) {\n                out->has_write_life = 1, out->write_life = COOP_DOWNED_LIFE;"))
mutation("spectator-wipe-never", (C, "            if (m->alone_us >= COOP_DOWNED_WIPE_GRACE_US) {\n                out_now(", "            if (0) {\n                out_now("))
mutation("spectator-wipe-is-a-bleed-out", (C, "            if (m->alone_us >= COOP_DOWNED_WIPE_GRACE_US) {\n                out_now(m, in->now_us, out, COOP_DOWNED_EVENT_WIPED);", "            if (m->alone_us >= COOP_DOWNED_WIPE_GRACE_US) {\n                out_now(m, in->now_us, out, COOP_DOWNED_EVENT_BLED_OUT);"))
mutation("spectator-is-revived", (C, "        m->reviver = pick_reviver(m, in, team_n);\n        if (m->reviver != 0) {", "        m->reviver = pick_reviver(m, in, team_n);\n        if (m->reviver != 0 && 0) {"))
mutation("watch-not-sticky", (C, "    if (have) return next ? (after != 0 ? after : lowest) : m->watch;", "    if (have && next) return after != 0 ? after : lowest;"))
mutation("watch-press-stays", (C, "    if (have) return next ? (after != 0 ? after : lowest) : m->watch;", "    if (have) return m->watch;"))
mutation("watch-press-always", (C, "    if (have) return next ? (after != 0 ? after : lowest) : m->watch;", "    if (have) return after != 0 ? after : lowest;"))
mutation("watch-press-does-not-wrap", (C, "    if (have) return next ? (after != 0 ? after : lowest) : m->watch;", "    if (have) return next ? (after != 0 ? after : m->watch) : m->watch;"))
mutation("watch-press-goes-down", (C, "if (t->number > m->watch && (after == 0 || t->number < after)) after = t->number;", "if (t->number < m->watch && (after == 0 || t->number > after)) after = t->number;"))
mutation("watch-press-takes-the-last", (C, "if (t->number > m->watch && (after == 0 || t->number < after)) after = t->number;", "if (t->number > m->watch && (after == 0 || t->number > after)) after = t->number;"))
mutation("watch-wraps-to-the-highest", (C, "if (lowest == 0 || t->number < lowest) lowest = t->number;", "if (lowest == 0 || t->number > lowest) lowest = t->number;"))
mutation("watch-ourselves", (C, "if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game) continue;\n        if (t->number == m->watch) have = 1;", "if (!valid_player(t->number) || t->state != COOP_DOWNED_STATE_UP || !t->in_game) continue;\n        if (t->number == m->watch) have = 1;"))
mutation("watch-a-non-member", (C, "if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game) continue;\n        if (t->number == m->watch) have = 1;", "if (t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game) continue;\n        if (t->number == m->watch) have = 1;"))
mutation("watch-a-downed-one", (C, "if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game) continue;\n        if (t->number == m->watch) have = 1;", "if (!valid_player(t->number) || t->number == in->self || !t->in_game) continue;\n        if (t->number == m->watch) have = 1;"))
mutation("watch-one-not-in-a-map", (C, "if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game) continue;\n        if (t->number == m->watch) have = 1;", "if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP) continue;\n        if (t->number == m->watch) have = 1;"))
mutation("watch-first-is-the-lowest", (C, "    return nearest != 0 ? nearest : lowest;", "    return lowest;"))
mutation("watch-first-is-the-farthest", (C, "if (nearest == 0 || d < nearest_m) nearest = t->number, nearest_m = d;", "if (nearest == 0 || d > nearest_m) nearest = t->number, nearest_m = d;"))
mutation("watch-tie-goes-last", (C, "if (nearest == 0 || d < nearest_m) nearest = t->number, nearest_m = d;", "if (nearest == 0 || d <= nearest_m) nearest = t->number, nearest_m = d;"))
mutation("watch-nearest-of-another-map", (C, "if (!same_scene(t->scene, in->scene) || !t->has_position || !finite3(t->position) || !finite3(in->position)) continue;\n        const float d", "if (!t->has_position || !finite3(t->position) || !finite3(in->position)) continue;\n        const float d"))
mutation("watch-nearest-with-no-place", (C, "if (!same_scene(t->scene, in->scene) || !t->has_position || !finite3(t->position) || !finite3(in->position)) continue;\n        const float d", "if (!same_scene(t->scene, in->scene) || !finite3(t->position) || !finite3(in->position)) continue;\n        const float d"))
mutation("watch-nearest-of-a-bad-place", (C, "if (!same_scene(t->scene, in->scene) || !t->has_position || !finite3(t->position) || !finite3(in->position)) continue;\n        const float d", "if (!same_scene(t->scene, in->scene) || !t->has_position || !finite3(in->position)) continue;\n        const float d"))
mutation("watch-nearest-from-a-bad-place", (C, "if (!same_scene(t->scene, in->scene) || !t->has_position || !finite3(t->position) || !finite3(in->position)) continue;\n        const float d", "if (!same_scene(t->scene, in->scene) || !t->has_position || !finite3(t->position)) continue;\n        const float d"))
mutation("watched-not-up", (C, "if (t->number == m->watch && t->state == COOP_DOWNED_STATE_UP && t->in_game) return t;", "if (t->number == m->watch && t->in_game) return t;"))
mutation("watched-not-in-a-map", (C, "if (t->number == m->watch && t->state == COOP_DOWNED_STATE_UP && t->in_game) return t;", "if (t->number == m->watch && t->state == COOP_DOWNED_STATE_UP) return t;"))
mutation("watched-nobody-is-a-member", (C, "for (size_t i = 0; m->watch != 0 && i < n; i++) {", "for (size_t i = 0; i < n; i++) {"))
mutation("quiet-ignores-the-watched", (C, "if ((t == watched || same_scene(t->scene, watched->scene)) && t->enemy_near) return 0;", "if (t != watched && same_scene(t->scene, watched->scene) && t->enemy_near) return 0;"))
mutation("quiet-ignores-the-others", (C, "if ((t == watched || same_scene(t->scene, watched->scene)) && t->enemy_near) return 0;", "if (t == watched && t->enemy_near) return 0;"))
mutation("quiet-ignores-the-map", (C, "if ((t == watched || same_scene(t->scene, watched->scene)) && t->enemy_near) return 0;", "if (t->enemy_near) return 0;"))
mutation("quiet-counts-ourselves", (C, "if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game) continue;\n        if ((t == watched", "if (!valid_player(t->number) || t->state != COOP_DOWNED_STATE_UP || !t->in_game) continue;\n        if ((t == watched"))
mutation("quiet-counts-a-non-member", (C, "if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game) continue;\n        if ((t == watched", "if (t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game) continue;\n        if ((t == watched"))
mutation("quiet-counts-the-down", (C, "if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game) continue;\n        if ((t == watched", "if (!valid_player(t->number) || t->number == in->self || !t->in_game) continue;\n        if ((t == watched"))
mutation("quiet-counts-the-loading", (C, "if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game) continue;\n        if ((t == watched", "if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP) continue;\n        if ((t == watched"))
mutation("quiet-without-a-watched", (C, "    const CoopDownedTeammate *watched = watched_of(m, in, n);\n    if (!watched) return 0;", "    const CoopDownedTeammate *watched = watched_of(m, in, n);\n    if (!watched) return 1;"))
mutation("quiet-only-while-connected-forgotten", (C, "m->quiet_us = in->connected && quiet_around(m, in, team_n) ? m->quiet_us + step : 0;", "m->quiet_us = quiet_around(m, in, team_n) ? m->quiet_us + step : 0;"))
mutation("quiet-not-restarted", (C, "m->quiet_us = in->connected && quiet_around(m, in, team_n) ? m->quiet_us + step : 0;", "m->quiet_us = in->connected && quiet_around(m, in, team_n) ? m->quiet_us + step : m->quiet_us;"))
mutation("quiet-time-uncapped", (C, "m->quiet_us = in->connected && quiet_around(m, in, team_n) ? m->quiet_us + step : 0;", "m->quiet_us = in->connected && quiet_around(m, in, team_n) ? m->quiet_us + (in->now_us > m->last_us ? 0 : 0) + step * 2 : 0;"))
mutation("quiet-short", (H, "COOP_DOWNED_QUIET_US = 3000000,", "COOP_DOWNED_QUIET_US = 2000000,"))
mutation("quiet-long", (H, "COOP_DOWNED_QUIET_US = 3000000,", "COOP_DOWNED_QUIET_US = 4000000,"))
mutation("respawn-boundary", (C, "if (m->quiet_us >= COOP_DOWNED_QUIET_US) {", "if (m->quiet_us > COOP_DOWNED_QUIET_US) {"))
mutation("respawn-never-asks", (C, "if (m->quiet_us >= COOP_DOWNED_QUIET_US) {", "if (0) {"))
mutation("respawn-asks-at-once", (C, "if (m->quiet_us >= COOP_DOWNED_QUIET_US) {", "if (1) {"))
mutation("respawn-asks-for-nobody", (C, "            out->move_beside = m->watch;", "            out->move_beside = 0;"))
mutation("respawn-asks-for-the-wrong-one", (C, "m->move = COOP_DOWNED_MOVE_BESIDE, m->move_to = m->watch, m->move_since_us = in->now_us;", "m->move = COOP_DOWNED_MOVE_BESIDE, m->move_to = 0, m->move_since_us = in->now_us;"))
mutation("respawn-no-clock-for-the-move", (C, "m->move = COOP_DOWNED_MOVE_BESIDE, m->move_to = m->watch, m->move_since_us = in->now_us;", "m->move = COOP_DOWNED_MOVE_BESIDE, m->move_to = m->watch, m->move_since_us = 0;"))
mutation("respawn-done-ignored", (C, "    if (in->moved == COOP_DOWNED_MOVED_DONE) return 1;", "    if (0) return 1;"))
mutation("respawn-any-answer-is-done", (C, "    if (in->moved == COOP_DOWNED_MOVED_DONE) return 1;", "    if (in->moved != COOP_DOWNED_MOVED_NONE) return 1;"))
mutation("respawn-waits-for-no-failure", (C, "    if (in->moved != COOP_DOWNED_MOVED_FAILED && in->now_us < m->move_since_us + COOP_DOWNED_RESPAWN_WAIT_US) return 0;", "    if (in->now_us < m->move_since_us + COOP_DOWNED_RESPAWN_WAIT_US) return 0;"))
mutation("respawn-never-gives-up", (C, "    if (in->moved != COOP_DOWNED_MOVED_FAILED && in->now_us < m->move_since_us + COOP_DOWNED_RESPAWN_WAIT_US) return 0;", "    if (in->moved != COOP_DOWNED_MOVED_FAILED) return 0;"))
mutation("respawn-gives-up-at-once", (C, "    if (in->moved != COOP_DOWNED_MOVED_FAILED && in->now_us < m->move_since_us + COOP_DOWNED_RESPAWN_WAIT_US) return 0;", "    if (in->moved != COOP_DOWNED_MOVED_FAILED && 0) return 0;"))
mutation("respawn-give-up-boundary", (C, "in->now_us < m->move_since_us + COOP_DOWNED_RESPAWN_WAIT_US) return 0;", "in->now_us <= m->move_since_us + COOP_DOWNED_RESPAWN_WAIT_US) return 0;"))
mutation("respawn-wait-short", (H, "COOP_DOWNED_RESPAWN_WAIT_US = 20000000,", "COOP_DOWNED_RESPAWN_WAIT_US = 10000000,"))
mutation("respawn-wait-long", (H, "COOP_DOWNED_RESPAWN_WAIT_US = 20000000,", "COOP_DOWNED_RESPAWN_WAIT_US = 30000000,"))
mutation("respawn-no-entrance", (C, "        m->move = COOP_DOWNED_MOVE_ENTRANCE, m->move_since_us = in->now_us;\n        out->move_entrance = 1;\n        return 0;", "        m->move = COOP_DOWNED_MOVE_ENTRANCE, m->move_since_us = in->now_us;\n        return 0;"))
mutation("respawn-entrance-no-clock", (C, "        m->move = COOP_DOWNED_MOVE_ENTRANCE, m->move_since_us = in->now_us;", "        m->move = COOP_DOWNED_MOVE_ENTRANCE;"))
mutation("respawn-entrance-forgotten", (C, "        m->move = COOP_DOWNED_MOVE_ENTRANCE, m->move_since_us = in->now_us;", "        m->move_since_us = in->now_us;"))
mutation("respawn-lying-down-in-a-fight", (C, "    if (in->enemy_near_us) {\n        m->move = COOP_DOWNED_MOVE_NONE, m->quiet_us = 0;", "    if (0) {\n        m->move = COOP_DOWNED_MOVE_NONE, m->quiet_us = 0;"))
mutation("respawn-never-lying-down", (C, "    if (in->enemy_near_us) {\n        m->move = COOP_DOWNED_MOVE_NONE, m->quiet_us = 0;", "    if (1) {\n        m->move = COOP_DOWNED_MOVE_NONE, m->quiet_us = 0;"))
mutation("respawn-retry-at-once", (C, "        m->move = COOP_DOWNED_MOVE_NONE, m->quiet_us = 0;", "        m->move = COOP_DOWNED_MOVE_NONE;"))
mutation("respawn-never-retries", (C, "        m->move = COOP_DOWNED_MOVE_NONE, m->quiet_us = 0;", "        m->quiet_us = 0;"))
mutation("respawn-beside-the-wrong-one", (C, "                const uint8_t beside = m->move_to;", "                const uint8_t beside = m->watch;"))
mutation("respawn-not-told", (C, "                out->by = beside;\n                push(out, COOP_DOWNED_EVENT_RESPAWNED);", "                out->by = beside;"))
mutation("respawn-without-mercy", (C, "                enter(m, COOP_DOWNED_STATE_UP, in->now_us);\n                m->mercy_until_us = in->now_us + COOP_DOWNED_MERCY_US;", "                enter(m, COOP_DOWNED_STATE_UP, in->now_us);\n                m->mercy_until_us = 0;"))
mutation("respawn-without-hearts", (C, "                out->has_write_life = 1, out->write_life = respawn_life;\n                out->by = beside;", "                out->by = beside;"))
mutation("respawn-with-the-revive-hearts", (C, "                out->has_write_life = 1, out->write_life = respawn_life;", "                out->has_write_life = 1, out->write_life = revive_life;"))
mutation("respawn-hearts-uncapped", (C, "in->has_max_life && in->max_life > 0 && in->max_life < COOP_DOWNED_RESPAWN_LIFE ? in->max_life : COOP_DOWNED_RESPAWN_LIFE;", "COOP_DOWNED_RESPAWN_LIFE;"))
mutation("respawn-hearts-of-an-unknown-max", (C, "in->has_max_life && in->max_life > 0 && in->max_life < COOP_DOWNED_RESPAWN_LIFE ?", "in->max_life > 0 && in->max_life < COOP_DOWNED_RESPAWN_LIFE ?"))
mutation("respawn-hearts-of-a-max-of-nothing", (C, "in->has_max_life && in->max_life > 0 && in->max_life < COOP_DOWNED_RESPAWN_LIFE ?", "in->has_max_life && in->max_life < COOP_DOWNED_RESPAWN_LIFE ?"))
mutation("respawn-hearts-short", (H, "#define COOP_DOWNED_RESPAWN_LIFE 12", "#define COOP_DOWNED_RESPAWN_LIFE 8"))
mutation("spectate-press-after-the-wipe-forgotten", (C, "    m->was_button = in->button != 0;", "    (void)0;"))
mutation("spectate-press-every-frame-held", (C, "    const int next = in->button && !m->was_button;", "    const int next = in->button != 0;"))
mutation("spectate-no-press", (C, "    const int next = in->button && !m->was_button;", "    const int next = 0;"))
mutation("spectate-press-on-release", (C, "    const int next = in->button && !m->was_button;", "    const int next = !in->button && m->was_button;"))
mutation("spectate-view-forgets-the-one-watched", (C, "        out->watching = m->watch;", "        out->watching = 0;"))
mutation("spectate-view-always-here", (C, "        if (w && same_scene(w->scene, in->scene) && w->has_position && finite3(w->position) && finite3(in->position)) {", "        if (w) {"))
mutation("spectate-view-other-map", (C, "        if (w && same_scene(w->scene, in->scene) && w->has_position", "        if (w && w->has_position"))
mutation("spectate-view-no-place", (C, "same_scene(w->scene, in->scene) && w->has_position && finite3(w->position)", "same_scene(w->scene, in->scene) && finite3(w->position)"))
mutation("spectate-view-bad-place", (C, "w->has_position && finite3(w->position) && finite3(in->position)) {", "w->has_position && finite3(in->position)) {"))
mutation("spectate-view-from-a-bad-place", (C, "w->has_position && finite3(w->position) && finite3(in->position)) {", "w->has_position && finite3(w->position)) {"))
mutation("spectate-view-offset-backwards", (C, "out->watch_offset[k] = w->position[k] - in->position[k];", "out->watch_offset[k] = in->position[k] - w->position[k];"))
mutation("spectate-view-offset-level-only", (C, "for (int k = 0; k < 3; k++) out->watch_offset[k]", "for (int k = 0; k < 3; k += 2) out->watch_offset[k]"))
mutation("spectate-guard-not-shielded", (C, "    case COOP_DOWNED_STATE_SPECTATING: {\n        out->guard = COOP_DOWNED_GUARD_SHIELDED;", "    case COOP_DOWNED_STATE_SPECTATING: {\n        out->guard = COOP_DOWNED_GUARD_OFF;"))
mutation("spectate-keeps-a-watch-after-it", (C, "    m->dying_since_us = 0;\n    m->watch = 0;", "    m->dying_since_us = 0;"))
mutation("spectate-keeps-the-quiet-after-it", (C, "    m->watch = 0;\n    m->quiet_us = 0;", "    m->watch = 0;"))
mutation("spectate-keeps-the-move-after-it", (C, "    m->move = COOP_DOWNED_MOVE_NONE;\n    m->move_to = 0;\n    m->move_since_us = 0;\n    m->out_written_us", "    m->out_written_us"))
mutation("spectate-keeps-the-alone-count", (C, "    m->alone_us = 0;\n    m->left_us = 0;", "    m->left_us = 0;"))
# ---- the threat message, the roster's threats, the teller, the pad, the reach
mutation("threat-from-oneself", (C, "if (!t || t->player_number > COOP_DOWNED_MAX_PLAYERS || (t->player_number != 0 && t->player_number == self)) return 0;", "if (!t || t->player_number > COOP_DOWNED_MAX_PLAYERS) return 0;"))
mutation("threat-player-out-of-range", (C, "if (!t || t->player_number > COOP_DOWNED_MAX_PLAYERS || (t->player_number != 0 && t->player_number == self)) return 0;", "if (!t || (t->player_number != 0 && t->player_number == self)) return 0;"))
mutation("threat-value-any", (C, "    return t->enemy_near == 0 || t->enemy_near == 1;", "    return 1;"))
mutation("threat-value-only-one", (C, "    return t->enemy_near == 0 || t->enemy_near == 1;", "    return t->enemy_near == 1;"))
mutation("roster-threat-takes-an-invalid-one", (C, "if (!valid_player(threat->player_number) || !coop_downed_threat_valid(threat, r->self)) return 0;", "if (!valid_player(threat->player_number)) return 0;"))
mutation("roster-threat-takes-no-member", (C, "if (!valid_player(threat->player_number) || !coop_downed_threat_valid(threat, r->self)) return 0;", "if (!coop_downed_threat_valid(threat, r->self)) return 0;"))
mutation("roster-threat-takes-its-own", (C, "!coop_downed_threat_valid(threat, r->self)) return 0;", "!coop_downed_threat_valid(threat, 0)) return 0;"))
mutation("roster-threat-never-stale", (C, "return r->threats[number].enemy_near && now_us < r->threats[number].at_us + COOP_DOWNED_THREAT_STALE_US;", "return r->threats[number].enemy_near;"))
mutation("roster-threat-stale-boundary", (C, "now_us < r->threats[number].at_us + COOP_DOWNED_THREAT_STALE_US;", "now_us <= r->threats[number].at_us + COOP_DOWNED_THREAT_STALE_US;"))
mutation("roster-threat-always-stale", (C, "return r->threats[number].enemy_near && now_us < r->threats[number].at_us + COOP_DOWNED_THREAT_STALE_US;", "return 0;"))
mutation("roster-threat-clear-is-near", (C, "return r->threats[number].enemy_near && now_us < r->threats[number].at_us + COOP_DOWNED_THREAT_STALE_US;", "return now_us < r->threats[number].at_us + COOP_DOWNED_THREAT_STALE_US;"))
mutation("roster-threat-none-heard-is-near", (C, "    if (!valid_player(number) || !r->threats[number].present) return 0;", "    if (!valid_player(number)) return 0;"))
mutation("roster-threat-no-member", (C, "    if (!valid_player(number) || !r->threats[number].present) return 0;", "    if (!r->threats[number].present) return 0;"))
mutation("roster-threat-stale-short", (H, "COOP_DOWNED_THREAT_STALE_US = 6000000,", "COOP_DOWNED_THREAT_STALE_US = 3000000,"))
mutation("roster-threat-stale-long", (H, "COOP_DOWNED_THREAT_STALE_US = 6000000,", "COOP_DOWNED_THREAT_STALE_US = 9000000,"))
mutation("roster-threat-time-not-kept", (C, "(CoopDownedThreatEntry){1, threat->enemy_near, now_us};", "(CoopDownedThreatEntry){1, threat->enemy_near, 0};"))
mutation("roster-threat-value-not-kept", (C, "(CoopDownedThreatEntry){1, threat->enemy_near, now_us};", "(CoopDownedThreatEntry){1, 1, now_us};"))
mutation("spectator-pad-keeps-a", (C, "out.buttons = in->buttons & (COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS | COOP_DOWNED_PAD_STICK_R_DIRS);", "out.buttons = in->buttons & (COOP_DOWNED_PAD_A | COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS | COOP_DOWNED_PAD_STICK_R_DIRS);"))
mutation("spectator-pad-no-plus", (C, "out.buttons = in->buttons & (COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS | COOP_DOWNED_PAD_STICK_R_DIRS);", "out.buttons = in->buttons & (COOP_DOWNED_PAD_MINUS | COOP_DOWNED_PAD_STICK_R_DIRS);"))
mutation("spectator-pad-no-minus", (C, "out.buttons = in->buttons & (COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS | COOP_DOWNED_PAD_STICK_R_DIRS);", "out.buttons = in->buttons & (COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_STICK_R_DIRS);"))
mutation("spectator-pad-no-camera", (C, "out.buttons = in->buttons & (COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS | COOP_DOWNED_PAD_STICK_R_DIRS);", "out.buttons = in->buttons & (COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS);"))
mutation("spectator-pad-walks", (C, "out.buttons = in->buttons & (COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS | COOP_DOWNED_PAD_STICK_R_DIRS);", "out.buttons = in->buttons & (COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS | COOP_DOWNED_PAD_STICK_R_DIRS | COOP_DOWNED_PAD_STICK_L_DIRS);"))
mutation("spectator-pad-left-stick", (C, "    out.stick[2] = in->stick[2];\n    out.stick[3] = in->stick[3];\n    return out;\n}\n\n// --- What", "    out.stick[0] = in->stick[0];\n    out.stick[2] = in->stick[2];\n    out.stick[3] = in->stick[3];\n    return out;\n}\n\n// --- What"))
mutation("spectator-pad-no-camera-x", (C, "    out.stick[2] = in->stick[2];\n    out.stick[3] = in->stick[3];\n    return out;\n}\n\n// --- What", "    out.stick[3] = in->stick[3];\n    return out;\n}\n\n// --- What"))
mutation("spectator-pad-no-camera-y", (C, "    out.stick[2] = in->stick[2];\n    out.stick[3] = in->stick[3];\n    return out;\n}\n\n// --- What", "    out.stick[2] = in->stick[2];\n    return out;\n}\n\n// --- What"))
mutation("threat-reach-short", (H, "#define COOP_DOWNED_THREAT_REACH_M 15.0f", "#define COOP_DOWNED_THREAT_REACH_M 10.0f"))
mutation("threat-reach-long", (H, "#define COOP_DOWNED_THREAT_REACH_M 15.0f", "#define COOP_DOWNED_THREAT_REACH_M 20.0f"))
mutation("threat-high-short", (H, "(COOP_DOWNED_REVIVE_HIGH_M * 4.0f)", "(COOP_DOWNED_REVIVE_HIGH_M * 3.0f)"))
mutation("threat-high-long", (H, "(COOP_DOWNED_REVIVE_HIGH_M * 4.0f)", "(COOP_DOWNED_REVIVE_HIGH_M * 5.0f)"))
mutation("near-ignores-height", (C, "if (fabsf(at[1] - self[1]) <= COOP_DOWNED_THREAT_HIGH_M && level(self, at) <= COOP_DOWNED_THREAT_REACH_M) return 1;", "if (level(self, at) <= COOP_DOWNED_THREAT_REACH_M) return 1;"))
mutation("near-ignores-distance", (C, "if (fabsf(at[1] - self[1]) <= COOP_DOWNED_THREAT_HIGH_M && level(self, at) <= COOP_DOWNED_THREAT_REACH_M) return 1;", "if (fabsf(at[1] - self[1]) <= COOP_DOWNED_THREAT_HIGH_M) return 1;"))
mutation("near-height-from-the-ground", (C, "fabsf(at[1] - self[1]) <= COOP_DOWNED_THREAT_HIGH_M", "fabsf(at[1]) <= COOP_DOWNED_THREAT_HIGH_M"))
mutation("near-no-foes", (C, "    if (!foes) return 0;", "    (void)0;"))
mutation("near-only-the-first", (C, "    for (size_t i = 0; i < n; i++) {\n        const float *at = foes[i].position;", "    for (size_t i = 0; i < (n > 1 ? 1 : n); i++) {\n        const float *at = foes[i].position;"))
mutation("near-the-last-not-looked-at", (C, "    for (size_t i = 0; i < n; i++) {\n        const float *at = foes[i].position;", "    for (size_t i = 0; i + 1 < n; i++) {\n        const float *at = foes[i].position;"))
mutation("teller-tells-unable", (C, "    if (!able) {\n        t->has_sent = 0;\n        return;\n    }", "    if (0) {\n        t->has_sent = 0;\n        return;\n    }"))
mutation("teller-unable-is-not-forgotten", (C, "    if (!able) {\n        t->has_sent = 0;\n        return;\n    }", "    if (!able) {\n        return;\n    }"))
mutation("teller-value-not-a-flag", (C, "    enemy_near = enemy_near != 0;\n", ""))
mutation("teller-change-not-told", (C, "if (t->has_sent && t->sent_enemy_near == enemy_near && now_us < t->sent_us + COOP_DOWNED_THREAT_SEND_US) return;", "if (t->has_sent && now_us < t->sent_us + COOP_DOWNED_THREAT_SEND_US) return;"))
mutation("teller-never-again", (C, "if (t->has_sent && t->sent_enemy_near == enemy_near && now_us < t->sent_us + COOP_DOWNED_THREAT_SEND_US) return;", "if (t->has_sent && t->sent_enemy_near == enemy_near) return;"))
mutation("teller-every-frame", (C, "if (t->has_sent && t->sent_enemy_near == enemy_near && now_us < t->sent_us + COOP_DOWNED_THREAT_SEND_US) return;", "if (0) return;"))
mutation("teller-boundary", (C, "now_us < t->sent_us + COOP_DOWNED_THREAT_SEND_US) return;", "now_us <= t->sent_us + COOP_DOWNED_THREAT_SEND_US) return;"))
mutation("teller-often", (H, "COOP_DOWNED_THREAT_SEND_US = 2000000,", "COOP_DOWNED_THREAT_SEND_US = 1000000,"))
mutation("teller-seldom", (H, "COOP_DOWNED_THREAT_SEND_US = 2000000,", "COOP_DOWNED_THREAT_SEND_US = 3000000,"))
mutation("teller-forgets-the-time", (C, "t->has_sent = 1, t->sent_enemy_near = enemy_near, t->sent_us = now_us;", "t->has_sent = 1, t->sent_enemy_near = enemy_near;"))
mutation("teller-forgets-the-value", (C, "t->has_sent = 1, t->sent_enemy_near = enemy_near, t->sent_us = now_us;", "t->has_sent = 1, t->sent_us = now_us;"))
mutation("teller-says-the-wrong-value", (C, "out->has_send = 1, out->send = (CoopDownedThreat){0, enemy_near};", "out->has_send = 1, out->send = (CoopDownedThreat){0, !enemy_near};"))
# ---- the game's hooks
mutation("hooks-answer-not-heard", (C, "    in->moved = m->move_refused ? COOP_DOWNED_MOVED_FAILED : answer;", "    in->moved = m->move_refused ? COOP_DOWNED_MOVED_FAILED : COOP_DOWNED_MOVED_NONE;"))
mutation("hooks-answer-kept-for-later", (C, "    const CoopDownedMoved answer = game->moved(game->user);\n    in->moved = m->move_refused ? COOP_DOWNED_MOVED_FAILED : answer;", "    in->moved = m->move_refused ? COOP_DOWNED_MOVED_FAILED : (m->move != COOP_DOWNED_MOVE_NONE ? game->moved(game->user) : COOP_DOWNED_MOVED_NONE);"))
mutation("hooks-refusal-not-a-failure", (C, "    in->moved = m->move_refused ? COOP_DOWNED_MOVED_FAILED : answer;", "    in->moved = answer;"))
mutation("hooks-refusal-kept", (C, "    m->move_refused = 0;\n    in->enemy_near_us", "    in->enemy_near_us"))
mutation("hooks-refusal-overrules-nothing", (C, "    in->moved = m->move_refused ? COOP_DOWNED_MOVED_FAILED : answer;", "    in->moved = answer != COOP_DOWNED_MOVED_NONE ? answer : (m->move_refused ? COOP_DOWNED_MOVED_FAILED : answer);"))
mutation("hooks-enemy-not-asked", (C, "    in->enemy_near_us = game->enemy_near(game->user) != 0;", "    in->enemy_near_us = 0;"))
mutation("hooks-enemy-answer-raw", (C, "    in->enemy_near_us = game->enemy_near(game->user) != 0;", "    in->enemy_near_us = game->enemy_near(game->user) == 1;"))
mutation("hooks-move-beside-not-asked", (C, "    if (out->move_beside != 0 && !game->move_beside(game->user, out->move_beside)) m->move_refused = 1;", "    if (out->move_beside != 0) m->move_refused = 0;"))
mutation("hooks-move-beside-refusal-lost", (C, "    if (out->move_beside != 0 && !game->move_beside(game->user, out->move_beside)) m->move_refused = 1;", "    if (out->move_beside != 0) (void)game->move_beside(game->user, out->move_beside);"))
mutation("hooks-move-beside-asked-for-another", (C, "!game->move_beside(game->user, out->move_beside)) m->move_refused = 1;", "!game->move_beside(game->user, in->self)) m->move_refused = 1;"))
mutation("hooks-move-entrance-not-asked", (C, "    if (out->move_entrance && !game->move_entrance(game->user)) m->move_refused = 1;", "    if (out->move_entrance) m->move_refused = 0;"))
mutation("hooks-move-entrance-refusal-lost", (C, "    if (out->move_entrance && !game->move_entrance(game->user)) m->move_refused = 1;", "    if (out->move_entrance) (void)game->move_entrance(game->user);"))
mutation("hooks-camera-silent", (C, "        game->camera(game->user, out->watching, out->watch_here, out->watch_here ? out->watch_offset : NULL);\n        m->camera_on = 1;", "        m->camera_on = 1;"))
mutation("hooks-camera-gets-no-one", (C, "        game->camera(game->user, out->watching, out->watch_here, out->watch_here ? out->watch_offset : NULL);", "        game->camera(game->user, 0, out->watch_here, out->watch_here ? out->watch_offset : NULL);"))
mutation("hooks-camera-gets-an-offset-out-of-sight", (C, "out->watch_here ? out->watch_offset : NULL);", "out->watch_offset);"))
mutation("hooks-camera-not-here", (C, "game->camera(game->user, out->watching, out->watch_here, out->watch_here ?", "game->camera(game->user, out->watching, 1, out->watch_here ?"))
mutation("hooks-camera-never-released", (C, "    } else if (m->camera_on) {\n        game->camera(game->user, 0, 0, NULL);\n        m->camera_on = 0;", "    } else if (m->camera_on) {\n        m->camera_on = 0;"))
mutation("hooks-camera-released-every-frame", (C, "    } else if (m->camera_on) {", "    } else if (1) {"))
mutation("hooks-camera-released-and-kept", (C, "        game->camera(game->user, 0, 0, NULL);\n        m->camera_on = 0;", "        game->camera(game->user, 0, 0, NULL);"))
mutation("hooks-camera-not-marked-on", (C, "        m->camera_on = 1;", "        m->camera_on = 0;"))

# ---- the clock text
mutation("clock-rounds-down", (C, "left_us / 1000000 + (left_us % 1000000 != 0)", "left_us / 1000000"))
mutation("clock-seconds-not-padded", (C, '"%llu:%02llu"', '"%llu:%llu"'))
mutation("clock-minutes-of-a-hundred", (C, "(unsigned long long)(s / 60)", "(unsigned long long)(s / 100)"))

# ---- the wire (kind 23): the bytes the room sends and the ones a receiver takes
S_SENDER = "    sent.player_number = 0;   // the sender is the session's word, never a byte\n"
mutation("wire-status-sender-kept", (C, S_SENDER, ""))
mutation("wire-revive-sender-kept", (C, "    CoopDownedRevive sent = *revive;\n    sent.player_number = 0;\n", "    CoopDownedRevive sent = *revive;\n"))
mutation("wire-threat-sender-kept", (C, "    CoopDownedThreat sent = *threat;\n    sent.player_number = 0;\n", "    CoopDownedThreat sent = *threat;\n"))
mutation("wire-status-no-room-check", (C, "if (cap < COOP_DOWNED_STATUS_BYTES || !coop_downed_status_valid(&sent, 0)) return 0;", "if (!coop_downed_status_valid(&sent, 0)) return 0;"))
mutation("wire-revive-no-room-check", (C, "if (cap < COOP_DOWNED_REVIVE_BYTES || !coop_downed_revive_valid(&sent, 0)) return 0;", "if (!coop_downed_revive_valid(&sent, 0)) return 0;"))
mutation("wire-threat-no-room-check", (C, "if (cap < COOP_DOWNED_THREAT_BYTES || !coop_downed_threat_valid(&sent, 0)) return 0;", "if (!coop_downed_threat_valid(&sent, 0)) return 0;"))
mutation("wire-status-packs-anything", (C, "if (cap < COOP_DOWNED_STATUS_BYTES || !coop_downed_status_valid(&sent, 0)) return 0;", "if (cap < COOP_DOWNED_STATUS_BYTES) return 0;"))
mutation("wire-revive-packs-anything", (C, "if (cap < COOP_DOWNED_REVIVE_BYTES || !coop_downed_revive_valid(&sent, 0)) return 0;", "if (cap < COOP_DOWNED_REVIVE_BYTES) return 0;"))
mutation("wire-threat-packs-anything", (C, "if (cap < COOP_DOWNED_THREAT_BYTES || !coop_downed_threat_valid(&sent, 0)) return 0;", "if (cap < COOP_DOWNED_THREAT_BYTES) return 0;"))
mutation("wire-status-type", (C, "out[0] = COOP_DOWNED_MSG_STATUS, out[1] = sent.state;", "out[0] = COOP_DOWNED_MSG_REVIVE, out[1] = sent.state;"))
mutation("wire-status-state-lost", (C, "out[0] = COOP_DOWNED_MSG_STATUS, out[1] = sent.state;", "out[0] = COOP_DOWNED_MSG_STATUS, out[1] = 0;"))
mutation("wire-status-left-low-lost", (C, "out[2] = (uint8_t)(sent.left_tenths & 0xFF),", "out[2] = 0,"))
mutation("wire-status-left-high-lost", (C, "out[3] = (uint8_t)(sent.left_tenths >> 8);", "out[3] = 0;"))
mutation("wire-status-left-big-endian", (C, "out[2] = (uint8_t)(sent.left_tenths & 0xFF), out[3] = (uint8_t)(sent.left_tenths >> 8);",
                                         "out[3] = (uint8_t)(sent.left_tenths & 0xFF), out[2] = (uint8_t)(sent.left_tenths >> 8);"))
mutation("wire-status-reviver-lost", (C, "out[4] = sent.reviver,", "out[4] = 0,"))
mutation("wire-status-progress-lost", (C, "out[5] = sent.progress;", "out[5] = 0;"))
mutation("wire-status-length", (C, "return COOP_DOWNED_STATUS_BYTES;", "return COOP_DOWNED_STATUS_BYTES - 1;"))
mutation("wire-revive-type", (C, "out[0] = COOP_DOWNED_MSG_REVIVE, out[1] = sent.target,", "out[0] = COOP_DOWNED_MSG_THREAT, out[1] = sent.target,"))
mutation("wire-revive-target-lost", (C, "out[1] = sent.target,", "out[1] = 0,"))
mutation("wire-revive-holding-lost", (C, "out[2] = (uint8_t)sent.holding;", "out[2] = 1;"))
mutation("wire-revive-length", (C, "return COOP_DOWNED_REVIVE_BYTES;", "return COOP_DOWNED_REVIVE_BYTES - 1;"))
mutation("wire-threat-type", (C, "out[0] = COOP_DOWNED_MSG_THREAT, out[1] = (uint8_t)sent.enemy_near;", "out[0] = COOP_DOWNED_MSG_REVIVE, out[1] = (uint8_t)sent.enemy_near;"))
mutation("wire-threat-flag-lost", (C, "out[1] = (uint8_t)sent.enemy_near;", "out[1] = 1;"))
mutation("wire-threat-length", (C, "return COOP_DOWNED_THREAT_BYTES;", "return COOP_DOWNED_THREAT_BYTES - 1;"))
mutation("parse-empty-unchecked", (C, "    if (n < 1) return 0;\n    if (bytes[0] == COOP_DOWNED_MSG_STATUS", "    if (bytes[0] == COOP_DOWNED_MSG_STATUS"))
mutation("parse-status-longer-ok", (C, "bytes[0] == COOP_DOWNED_MSG_STATUS && n == COOP_DOWNED_STATUS_BYTES", "bytes[0] == COOP_DOWNED_MSG_STATUS && n >= COOP_DOWNED_STATUS_BYTES"))
mutation("parse-revive-longer-ok", (C, "bytes[0] == COOP_DOWNED_MSG_REVIVE && n == COOP_DOWNED_REVIVE_BYTES", "bytes[0] == COOP_DOWNED_MSG_REVIVE && n >= COOP_DOWNED_REVIVE_BYTES"))
mutation("parse-threat-longer-ok", (C, "bytes[0] == COOP_DOWNED_MSG_THREAT && n == COOP_DOWNED_THREAT_BYTES", "bytes[0] == COOP_DOWNED_MSG_THREAT && n >= COOP_DOWNED_THREAT_BYTES"))
mutation("parse-status-shorter-ok", (C, "bytes[0] == COOP_DOWNED_MSG_STATUS && n == COOP_DOWNED_STATUS_BYTES", "bytes[0] == COOP_DOWNED_MSG_STATUS && n <= COOP_DOWNED_STATUS_BYTES"))
mutation("parse-revive-shorter-ok", (C, "bytes[0] == COOP_DOWNED_MSG_REVIVE && n == COOP_DOWNED_REVIVE_BYTES", "bytes[0] == COOP_DOWNED_MSG_REVIVE && n <= COOP_DOWNED_REVIVE_BYTES"))
mutation("parse-threat-shorter-ok", (C, "bytes[0] == COOP_DOWNED_MSG_THREAT && n == COOP_DOWNED_THREAT_BYTES", "bytes[0] == COOP_DOWNED_MSG_THREAT && n <= COOP_DOWNED_THREAT_BYTES"))
mutation("parse-status-big-endian", (C, "(uint16_t)(bytes[2] | bytes[3] << 8)", "(uint16_t)(bytes[3] | bytes[2] << 8)"))
mutation("parse-status-high-lost", (C, "(uint16_t)(bytes[2] | bytes[3] << 8)", "(uint16_t)(bytes[2])"))
mutation("parse-status-state-lost", (C, "m.status = (CoopDownedStatus){0, bytes[1],", "m.status = (CoopDownedStatus){0, 0,"))
mutation("parse-status-reviver-lost", (C, "(uint16_t)(bytes[2] | bytes[3] << 8), bytes[4], bytes[5]};", "(uint16_t)(bytes[2] | bytes[3] << 8), 0, bytes[5]};"))
mutation("parse-status-progress-lost", (C, "(uint16_t)(bytes[2] | bytes[3] << 8), bytes[4], bytes[5]};", "(uint16_t)(bytes[2] | bytes[3] << 8), bytes[4], 0};"))
mutation("parse-status-unchecked", (C, "        if (!coop_downed_status_valid(&m.status, 0)) return 0;\n", ""))
mutation("parse-revive-unchecked", (C, "        if (!coop_downed_revive_valid(&m.revive, 0)) return 0;\n", ""))
mutation("parse-threat-unchecked", (C, "        if (!coop_downed_threat_valid(&m.threat, 0)) return 0;\n", ""))
mutation("parse-revive-target-lost", (C, "m.revive = (CoopDownedRevive){0, bytes[1], bytes[2]};", "m.revive = (CoopDownedRevive){0, 1, bytes[2]};"))
mutation("parse-revive-holding-lost", (C, "m.revive = (CoopDownedRevive){0, bytes[1], bytes[2]};", "m.revive = (CoopDownedRevive){0, bytes[1], 1};"))
mutation("parse-threat-flag-lost", (C, "m.threat = (CoopDownedThreat){0, bytes[1]};", "m.threat = (CoopDownedThreat){0, 1};"))
mutation("parse-unknown-type-taken", (C, "    } else {\n        return 0;\n    }\n    m.type = bytes[0];", "    } else {\n        return 1;\n    }\n    m.type = bytes[0];"))
mutation("parse-type-lost", (C, "    m.type = bytes[0];\n", "    m.type = COOP_DOWNED_MSG_STATUS;\n"))
mutation("parse-failure-keeps-the-last", (C, "    memset(out, 0, sizeof *out);\n    if (n < 1) return 0;", "    if (n < 1) return 0;"))
mutation("parse-nothing-given", (C, "    *out = m;\n    return 1;", "    return 1;"))


def build(cc, root, temp, edits, sanitize, name):
    folder = temp / name
    folder.mkdir()
    host = root / "host"
    for f in (C, H):
        shutil.copy(host / f, folder / f)
    for file, old, new in edits:
        text = (folder / file).read_text(encoding="utf-8")
        if text.count(old) != 1:
            raise SystemExit("mutation anchor missing or ambiguous: %s (%d): %s" % (name, text.count(old), old[:70]))
        (folder / file).write_text(text.replace(old, new, 1), encoding="utf-8")
    exe = folder / "coop_downed_test.exe"
    # (a broken copy may leave a variable or a parameter unused: only the code under test is held to -Werror.) No other host file is on
    # the include path: the engine depends on none.
    command = [cc, "-std=gnu11", "-D_CRT_SECURE_NO_WARNINGS", "-D" + RACE_POINT, "-O1", "-g", "-Wall", "-Wextra"] + ([] if edits else ["-Werror"]) + sanitize + [
        "-I" + str(folder), str(root / "tests" / "coop_downed_test.c"), str(folder / "coop_downed.c"), "-lm"] + (["-pthread"] if os.name != "nt" else []) + ["-o", str(exe)]
    r = subprocess.run(command, capture_output=True, text=True, timeout=300)
    if r.returncode:
        return None, r.stdout + r.stderr
    return exe, ""


def no_cores():
    # a broken copy may end in a signal: no core dump (one desktop notification each); the soft limit only
    import resource
    resource.setrlimit(resource.RLIMIT_CORE, (0, resource.getrlimit(resource.RLIMIT_CORE)[1]))


NO_CORES = no_cores if os.name != "nt" else None


def run_plain(cc, root, temp):
    tries = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []] if os.name != "nt" else [[]]
    for i, extra in enumerate(tries):
        exe, why = build(cc, root, temp, [], extra, "plain%d" % i)
        if exe:
            print("compiled%s" % (" with " + " ".join(extra) if extra else ""))
            break
        if i + 1 == len(tries):
            print(why)
            print("FAIL: the fixture does not compile")
            return 1, []
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=900, preexec_fn=NO_CORES)
    sys.stdout.write(r.stdout + r.stderr)
    if r.returncode:
        print("FAIL: tests/coop_downed_test.c exited %d" % r.returncode)
        return 1, extra
    return 0, extra


def run_threads(cc, root, temp):
    """The thread cases once more under ThreadSanitizer, where this compiler has it."""
    if os.name == "nt":
        return 0
    exe, why = build(cc, root, temp, [], ["-fsanitize=thread"], "tsan")
    if not exe:
        print("(no ThreadSanitizer here: %s)" % ((why.strip().splitlines() or [""])[-1]))
        return 0
    r = subprocess.run([str(exe), "threads"], capture_output=True, text=True, timeout=900, preexec_fn=NO_CORES)
    if r.returncode:
        sys.stdout.write(r.stdout + r.stderr)
        print("FAIL: the thread cases under ThreadSanitizer exited %d" % r.returncode)
        return 1
    print("thread cases clean under ThreadSanitizer")
    return 0


def run_credits(root):
    """Their notice kept verbatim, our credit line under it, and the ledger row and the section in docs/coop.md."""
    for name, ext in ((C, "cpp"), (H, "h")):
        lines = (root / "host" / name).read_text(encoding="utf-8").splitlines()
        if lines[0] != SPDX or lines[1] != "//" or lines[2] != CREDIT % ext or lines[3:5] != CREDIT2:
            print("FAIL: host/%s does not start with their SPDX line, then the credit lines for coop_dbno.%s (dbb31c81 and 00ed8297)" % (name, ext))
            return 1
    docs = (root / "docs" / "coop.md").read_text(encoding="utf-8")
    row = "| `host/coop_downed.h`, `host/coop_downed.c` | `lichii/hook/coop_dbno.h`, `lichii/hook/coop_dbno.cpp` (dbb31c81) | `SPDX-License-Identifier: GPL-3.0-or-later` (kept in both of ours) |"
    row2 = "| `host/coop_downed.h`, `host/coop_downed.c` (second take) | `lichii/hook/coop_dbno.h`, `lichii/hook/coop_dbno.cpp` (00ed8297, v0.11.4) | `SPDX-License-Identifier: GPL-3.0-or-later` (the same two files, the same line) |"
    if "\n## Credits and ports\n" not in docs or row not in docs or row2 not in docs or "\n## Down but not out (engine only)\n" not in docs:
        print("FAIL: docs/coop.md has no credits ledger rows for host/coop_downed.[ch] (both takes) or no 'Down but not out (engine only)' section")
        return 1
    return 0


def run_mutation(cc, root, temp, name, sanitize):
    exe, why = build(cc, root, temp, MUTATIONS[name], sanitize, "m-" + name)
    if not exe:
        return name, False, "the mutated copy does not compile: " + why[:400]
    try:
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=600, preexec_fn=NO_CORES)
    except subprocess.TimeoutExpired:
        return name, True, "the broken copy does not finish"
    return name, r.returncode != 0, (r.stderr.strip().splitlines() or ["no output"])[0]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    p.add_argument("--mutation", choices=sorted(MUTATIONS), help="one deliberately broken copy; the fixture must fail")
    p.add_argument("--mutations", action="store_true", help="every deliberately broken copy; each must make the fixture fail")
    a = p.parse_args()
    root = a.source_root.resolve()
    with tempfile.TemporaryDirectory(prefix="hookshot-coop-downed-") as temp:
        temp = Path(temp)
        if a.mutation:
            name, caught, line = run_mutation(a.cc, root, temp, a.mutation, [])
            print("%s: %s (%s)" % ("CAUGHT" if caught else "SURVIVED", name, line))
            return 0 if caught else 1
        failed, sanitize = run_plain(a.cc, root, temp)
        if failed or run_threads(a.cc, root, temp) or run_credits(root):
            return 1
        if a.mutations:
            with concurrent.futures.ThreadPoolExecutor(max_workers=min(6, os.cpu_count() or 2)) as pool:
                results = list(pool.map(lambda n: run_mutation(a.cc, root, temp, n, sanitize), sorted(MUTATIONS)))
            survived = [n for n, caught, _ in results if not caught]
            for n, caught, line in results:
                print("%s: %s (%s)" % ("CAUGHT" if caught else "SURVIVED", n, line))
            if survived:
                print("FAIL: %d of %d mutations survived: %s" % (len(survived), len(results), ", ".join(survived)))
                return 1
            print("PASS: all %d compiled mutations caught (%d of %d)" % (len(results), len(results), len(results)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
