// SPDX-License-Identifier: GPL-3.0-or-later
//
// Ported from daurosk/oot-remake-multiplayer dbb31c81, lichii/hook/coop_dbno.cpp (GPL-3.0-or-later), translated to C and fitted to Longshot co-op's consent rules
// The loading rule, the last-standing route, the spectate and respawn rules and the threat message are translated from the same file at
// 00ed8297 (v0.11.4; its SPDX line is the same there)
//
// Down but not out, the rules (coop_downed.h says what they are and what is not taken from their file).
#include "coop_downed.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

// A fixture may stop a thread between its look at the guard and its change of it, to run the interleavings that matter in order
// (it defines this to meet a second Life step there, or to let the frame set the guard); in the game it is nothing.
#ifndef COOP_DOWNED_RACE_POINT
#define COOP_DOWNED_RACE_POINT ((void)0)
#endif

static int valid_player(uint8_t n) { return n >= 1 && n <= COOP_DOWNED_MAX_PLAYERS; }
static int finite3(const float v[3]) { return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]); }
static float level(const float a[3], const float b[3]) {
    const float dx = a[0] - b[0], dz = a[2] - b[2];
    return sqrtf(dx * dx + dz * dz);
}
static int32_t clamp32(int64_t v) { return v < INT32_MIN ? INT32_MIN : v > INT32_MAX ? INT32_MAX : (int32_t)v; }
static uint64_t min64(uint64_t a, uint64_t b) { return a < b ? a : b; }

// A scene is a name that ends within its bytes; an empty one, or one that does not end, is none.
static int scene_some(const char *s) {
    if (!s || !s[0]) return 0;
    for (size_t i = 1; i < COOP_DOWNED_SCENE; i++)
        if (!s[i]) return 1;
    return 0;
}
static int same_scene(const char *a, const char *b) { return scene_some(a) && scene_some(b) && !strcmp(a, b); }

// --- The rules
static int rule_clamped(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int rule_number(int v, int lo, int hi, int def) { return v == COOP_DOWNED_ABSENT ? def : rule_clamped(v, lo, hi); }

CoopDownedRules coop_downed_rules(int on, int bleed_s, int revive_tenths, int revive_life, int spectate) {
    CoopDownedRules r;
    r.on = on == 1;
    r.bleed_s = (uint8_t)rule_number(bleed_s, COOP_DOWNED_MIN_BLEED_S, COOP_DOWNED_MAX_BLEED_S, COOP_DOWNED_DEFAULT_BLEED_S);
    r.revive_tenths = (uint8_t)rule_number(revive_tenths, COOP_DOWNED_MIN_REVIVE_TENTHS, COOP_DOWNED_MAX_REVIVE_TENTHS, COOP_DOWNED_DEFAULT_REVIVE_TENTHS);
    r.revive_life = (uint8_t)rule_number(revive_life, COOP_DOWNED_MIN_REVIVE_LIFE, COOP_DOWNED_MAX_REVIVE_LIFE, COOP_DOWNED_DEFAULT_REVIVE_LIFE);
    r.spectate = r.on && spectate == 1;
    return r;
}

uint64_t coop_downed_bleed_us(const CoopDownedRules *rules) { return (uint64_t)rules->bleed_s * 1000000; }
uint64_t coop_downed_revive_us(const CoopDownedRules *rules) { return (uint64_t)rules->revive_tenths * 100000; }

// --- The life guard

CoopDownedTaken coop_downed_guarded(CoopDownedGuard guard, int32_t life, int32_t sum) {
    switch (guard) {
    case COOP_DOWNED_GUARD_LAST_STAND:
        if (sum > 0 && life > 0 && sum >= life) return (CoopDownedTaken){life - COOP_DOWNED_LIFE, 1};
        break;
    case COOP_DOWNED_GUARD_SHIELDED:
        return (CoopDownedTaken){0, 0};
    case COOP_DOWNED_GUARD_OFF:
    default:
        break;
    }
    return (CoopDownedTaken){sum, 0};
}

int32_t coop_downed_lowered(int32_t life, int32_t sum, int32_t to) {
    return to >= 0 && (int64_t)life - sum > to ? (int32_t)((int64_t)life - to) : sum;
}

int coop_downed_lowering_ask(CoopDownedLowering *l, int32_t to, uint64_t now_us, int32_t *write) {
    if (to < 0) {
        coop_downed_lowering_drop(l);
        return 0;
    }
    const uint32_t old = __atomic_exchange_n(&l->want, (uint32_t)to + 1, __ATOMIC_ACQ_REL);
    if (old == 0 || l->since_us == 0) {
        l->since_us = now_us == 0 ? 1 : now_us;   // a new ask: the step had taken the last
        return 0;
    }
    if (now_us < l->since_us + COOP_DOWNED_TAKE_WAIT_US) return 0;
    __atomic_store_n(&l->want, 0, __ATOMIC_RELEASE);
    l->since_us = 0;
    *write = to;
    return 1;
}

void coop_downed_lowering_drop(CoopDownedLowering *l) {
    __atomic_store_n(&l->want, 0, __ATOMIC_RELEASE);
    l->since_us = 0;
}

int32_t coop_downed_lowering_take(CoopDownedLowering *l) {
    const uint32_t old = __atomic_exchange_n(&l->want, 0, __ATOMIC_ACQ_REL);
    return old ? (int32_t)(old - 1) : -1;
}

void coop_downed_life_guard_set(CoopDownedLifeGuard *g, CoopDownedGuard guard) { __atomic_store_n(&g->guard, (int)guard, __ATOMIC_RELEASE); }
CoopDownedGuard coop_downed_life_guard_get(const CoopDownedLifeGuard *g) { return (CoopDownedGuard)__atomic_load_n(&g->guard, __ATOMIC_ACQUIRE); }

int32_t coop_downed_life_guard_step(CoopDownedLifeGuard *g, int32_t life, int32_t sum) {
    int guard = __atomic_load_n(&g->guard, __ATOMIC_ACQUIRE);
    for (;;) {
        const CoopDownedTaken taken = coop_downed_guarded((CoopDownedGuard)guard, life, sum);
        if (!taken.lethal) return taken.sum;
        // A lethal hit shields at once. If the guard is no longer what was read (the frame set it, or another thread's hit was lethal
        // first), this hit is decided again against what it is now, so one hit is lethal and counted once.
        COOP_DOWNED_RACE_POINT;
        if (__atomic_compare_exchange_n(&g->guard, &guard, (int)COOP_DOWNED_GUARD_SHIELDED, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&g->lethal, 1, __ATOMIC_RELEASE);
            return taken.sum;
        }
    }
}

int coop_downed_life_guard_take_lethal(CoopDownedLifeGuard *g) { return __atomic_exchange_n(&g->lethal, 0, __ATOMIC_ACQ_REL); }
void coop_downed_life_guard_set_live(CoopDownedLifeGuard *g, int live) { __atomic_store_n(&g->live, live != 0, __ATOMIC_RELEASE); }
int coop_downed_life_guard_live(const CoopDownedLifeGuard *g) { return __atomic_load_n(&g->live, __ATOMIC_ACQUIRE); }

int32_t coop_downed_guarded_write(CoopDownedLifeGuard *g, int32_t life, int32_t to) {
    if (to >= life) return to;
    const int32_t sum = clamp32((int64_t)life - to);
    const int32_t taken = coop_downed_life_guard_step(g, life, sum);
    return taken == sum ? to : clamp32((int64_t)life - taken);   // nothing held back: exactly what was asked
}

// --- The messages

int coop_downed_status_valid(const CoopDownedStatus *s, uint8_t self) {
    if (!s || s->player_number > COOP_DOWNED_MAX_PLAYERS || (s->player_number != 0 && s->player_number == self)) return 0;
    if (s->state > COOP_DOWNED_STATE_SPECTATING || s->left_tenths > COOP_DOWNED_MAX_LEFT_TENTHS || s->reviver > COOP_DOWNED_MAX_PLAYERS) return 0;
    if (s->state != COOP_DOWNED_STATE_DOWNED && (s->left_tenths != 0 || s->reviver != 0)) return 0;
    if (s->reviver == 0 && s->progress != 0) return 0;
    if (s->reviver != 0 && s->reviver == (s->player_number ? s->player_number : self)) return 0;
    return 1;
}

int coop_downed_revive_valid(const CoopDownedRevive *r, uint8_t self) {
    if (!r || r->player_number > COOP_DOWNED_MAX_PLAYERS || (r->player_number != 0 && r->player_number == self)) return 0;
    const uint8_t from = r->player_number ? r->player_number : self;
    return valid_player(r->target) && r->target != from && (r->holding == 0 || r->holding == 1);
}

int coop_downed_threat_valid(const CoopDownedThreat *t, uint8_t self) {
    if (!t || t->player_number > COOP_DOWNED_MAX_PLAYERS || (t->player_number != 0 && t->player_number == self)) return 0;
    return t->enemy_near == 0 || t->enemy_near == 1;
}

// --- The downed player's side

int coop_downed_in_reach(const float self[3], const float at[3], float slack) {
    if (!finite3(self) || !finite3(at)) return 0;
    return fabsf(self[1] - at[1]) <= COOP_DOWNED_REVIVE_HIGH_M * slack && level(self, at) <= COOP_DOWNED_REVIVE_REACH_M * slack;
}

void coop_downed_machine_init(CoopDownedMachine *m) { memset(m, 0, sizeof *m); }
CoopDownedState coop_downed_now(const CoopDownedMachine *m) { return m->state; }
void coop_downed_tell_again(CoopDownedMachine *m) { m->tell_again = 1; }

void coop_downed_hold(CoopDownedMachine *m, uint8_t from, int holding, uint64_t now_us) {
    if (valid_player(from)) m->hold_us[from] = holding ? (now_us > 1 ? now_us : 1) : 0;
}

static void enter(CoopDownedMachine *m, CoopDownedState state, uint64_t now_us) {
    m->state = state;
    m->held_us = 0;
    m->reviver = 0;
    m->alone_us = 0;
    m->left_us = 0;
    m->out_seen_dead = 0;
    m->dying_since_us = 0;
    m->watch = 0;
    m->quiet_us = 0;
    m->move = COOP_DOWNED_MOVE_NONE;
    m->move_to = 0;
    m->move_since_us = 0;
    m->out_written_us = now_us;
    memset(m->hold_us, 0, sizeof m->hold_us);
}

static uint8_t pick_reviver(const CoopDownedMachine *m, const CoopDownedInput *in, size_t n) {
    uint8_t best = 0;
    for (size_t i = 0; i < n; i++) {
        const CoopDownedTeammate *t = &in->team[i];
        if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game ||
            !same_scene(t->scene, in->scene) || !t->has_position || !coop_downed_in_reach(in->position, t->position, COOP_DOWNED_REVIVE_SLACK))
            continue;
        const uint64_t at = m->hold_us[t->number];
        if (at == 0 || in->now_us > at + COOP_DOWNED_HOLD_LIVE_US) continue;
        if (t->number == m->reviver) return m->reviver;   // whoever began goes on
        if (best == 0 || t->number < best) best = t->number;
    }
    return best;
}

static void push(CoopDownedOutput *out, CoopDownedEvent e) { out->has_event = 1, out->event = e; }

// The game's own death ran (a pit, a script, the last one standing): out, and told, with nothing of ours written; a Link seen alive
// again after it is back.
static void died(CoopDownedMachine *m, uint64_t now_us, CoopDownedOutput *out) {
    enter(m, COOP_DOWNED_STATE_OUT, now_us);
    m->out_seen_dead = 1;
    push(out, COOP_DOWNED_EVENT_DIED);
}

// Out, with nobody to save him: the game's own death is asked for with a life of 0 (a fairy in a bottle may still save him).
static void out_now(CoopDownedMachine *m, uint64_t now_us, CoopDownedOutput *out, CoopDownedEvent why) {
    push(out, why);
    enter(m, COOP_DOWNED_STATE_OUT, now_us);
    out->has_write_life = 1, out->write_life = 0;
}

// Whom a spectating player watches: a member who is not us, up and standing in a map. The one watched stays, until a press of A (`next`)
// moves to the next by number, round again; a first pick, or the one watched not standing any more, is the nearest in our map, else the
// lowest number; nobody standing in a map: 0.
static uint8_t pick_watch(const CoopDownedMachine *m, const CoopDownedInput *in, size_t n, int next) {
    int have = 0;
    uint8_t after = 0, lowest = 0, nearest = 0;
    float nearest_m = 0.0f;
    for (size_t i = 0; i < n; i++) {
        const CoopDownedTeammate *t = &in->team[i];
        if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game) continue;
        if (t->number == m->watch) have = 1;
        if (lowest == 0 || t->number < lowest) lowest = t->number;
        if (t->number > m->watch && (after == 0 || t->number < after)) after = t->number;
        if (!same_scene(t->scene, in->scene) || !t->has_position || !finite3(t->position) || !finite3(in->position)) continue;
        const float d = level(in->position, t->position);
        if (nearest == 0 || d < nearest_m) nearest = t->number, nearest_m = d;
    }
    if (have) return next ? (after != 0 ? after : lowest) : m->watch;
    return nearest != 0 ? nearest : lowest;
}

// The teammate who is watched, if he is still up and standing in a map.
static const CoopDownedTeammate *watched_of(const CoopDownedMachine *m, const CoopDownedInput *in, size_t n) {
    for (size_t i = 0; m->watch != 0 && i < n; i++) {
        const CoopDownedTeammate *t = &in->team[i];
        if (t->number == m->watch && t->state == COOP_DOWNED_STATE_UP && t->in_game) return t;
    }
    return NULL;
}

// Whether no enemy is near the players standing around the one watched: him, and everyone up in a map who is in his map.
static int quiet_around(const CoopDownedMachine *m, const CoopDownedInput *in, size_t n) {
    const CoopDownedTeammate *watched = watched_of(m, in, n);
    if (!watched) return 0;
    for (size_t i = 0; i < n; i++) {
        const CoopDownedTeammate *t = &in->team[i];
        if (!valid_player(t->number) || t->number == in->self || t->state != COOP_DOWNED_STATE_UP || !t->in_game) continue;
        if ((t == watched || same_scene(t->scene, watched->scene)) && t->enemy_near) return 0;
    }
    return 1;
}

// A spectating player coming back: his Link is moved first (beside the one watched; that failing or not answering, to the entrance of
// his own map), then he is up. 1 when he is up now; the move asked for is left in the output.
static int respawn_step(CoopDownedMachine *m, const CoopDownedInput *in, CoopDownedOutput *out) {
    if (m->move == COOP_DOWNED_MOVE_NONE) {
        if (m->quiet_us >= COOP_DOWNED_QUIET_US) {
            m->move = COOP_DOWNED_MOVE_BESIDE, m->move_to = m->watch, m->move_since_us = in->now_us;
            out->move_beside = m->watch;
        }
        return 0;
    }
    if (in->moved == COOP_DOWNED_MOVED_DONE) return 1;
    if (in->moved != COOP_DOWNED_MOVED_FAILED && in->now_us < m->move_since_us + COOP_DOWNED_RESPAWN_WAIT_US) return 0;
    if (m->move == COOP_DOWNED_MOVE_BESIDE) {
        m->move = COOP_DOWNED_MOVE_ENTRANCE, m->move_since_us = in->now_us;
        out->move_entrance = 1;
        return 0;
    }
    // Neither could take him: up where he lies, but only with nothing near him; else he keeps watching and it is tried again.
    if (in->enemy_near_us) {
        m->move = COOP_DOWNED_MOVE_NONE, m->quiet_us = 0;
        return 0;
    }
    return 1;
}

static int status_same(const CoopDownedStatus *a, const CoopDownedStatus *b) {
    return a->player_number == b->player_number && a->state == b->state && a->left_tenths == b->left_tenths &&
           a->reviver == b->reviver && a->progress == b->progress;
}

void coop_downed_frame(CoopDownedMachine *m, const CoopDownedInput *in, CoopDownedOutput *out) {
    memset(out, 0, sizeof *out);
    // A rules struct a caller filled in by hand is brought within the limits too (no bleed-out of nothing, no revive in no time).
    const CoopDownedRules rules = {in->rules.on != 0, rule_clamped(in->rules.bleed_s, COOP_DOWNED_MIN_BLEED_S, COOP_DOWNED_MAX_BLEED_S),
                                   rule_clamped(in->rules.revive_tenths, COOP_DOWNED_MIN_REVIVE_TENTHS, COOP_DOWNED_MAX_REVIVE_TENTHS),
                                   rule_clamped(in->rules.revive_life, COOP_DOWNED_MIN_REVIVE_LIFE, COOP_DOWNED_MAX_REVIVE_LIFE),
                                   in->rules.on != 0 && in->rules.spectate != 0};
    const size_t team_n = in->team ? in->team_n : 0;
    // A frame with no Link (a load) takes no time off anything.
    const uint64_t step = m->last_us == 0 || in->now_us <= m->last_us || !in->has_life ? 0 : min64(in->now_us - m->last_us, COOP_DOWNED_MAX_STEP_US);
    m->last_us = in->now_us;
    const int active = rules.on && in->connected && in->guard_live;
    int someone_up = 0;
    for (size_t i = 0; in->connected && i < team_n; i++) {
        const CoopDownedTeammate *t = &in->team[i];
        if (t->loading && !t->in_game && t->loading_us > COOP_DOWNED_LOADING_CAP_US) continue;   // stuck, not passing a door: not standing
        if (valid_player(t->number) && t->number != in->self && t->state == COOP_DOWNED_STATE_UP && (t->in_game || t->loading)) someone_up = 1;
    }
    int32_t revive_life = in->has_max_life && in->max_life > 0 && in->max_life < rules.revive_life ? in->max_life : rules.revive_life;
    // A respawn is the game's own continue: three hearts, and no more than his own maximum.
    const int32_t respawn_life = in->has_max_life && in->max_life > 0 && in->max_life < COOP_DOWNED_RESPAWN_LIFE ? in->max_life : COOP_DOWNED_RESPAWN_LIFE;

    if (in->has_life) m->gone_since_us = 0;
    else if (m->gone_since_us == 0) m->gone_since_us = in->now_us > 1 ? in->now_us : 1;

    const int next = in->button && !m->was_button;   // a press: it went down since the last frame
    m->was_button = in->button != 0;
    switch (m->state) {
    case COOP_DOWNED_STATE_UP:
        if (active && in->lethal) {
            enter(m, COOP_DOWNED_STATE_DOWNED, in->now_us);
            m->left_us = coop_downed_bleed_us(&rules);
            push(out, COOP_DOWNED_EVENT_WENT_DOWN);
        } else if (active && m->dying_since_us != 0 && (!in->has_life || (in->life <= 0 && in->now_us >= m->dying_since_us + COOP_DOWNED_DYING_US))) {
            // The last one standing (the guard was off) or a pit: the game's own death ran and no fairy saved him (the Link is gone, or
            // the life stayed 0). Out, so the others know that nobody is up.
            died(m, in->now_us, out);
        } else if (active && in->has_life && in->life <= 0) {
            if (m->dying_since_us == 0) m->dying_since_us = in->now_us > 1 ? in->now_us : 1;   // still up: a fairy may save him
        } else if (!active || in->has_life) {
            m->dying_since_us = 0;
        }
        break;
    case COOP_DOWNED_STATE_DOWNED:
    case COOP_DOWNED_STATE_SPECTATING:
        if (in->has_life && in->life <= 0) {
            // The game took the life anyway: its death runs.
            died(m, in->now_us, out);
            break;
        }
        if (in->connected && !rules.on) {
            enter(m, COOP_DOWNED_STATE_UP, in->now_us);
            out->has_write_life = 1, out->write_life = revive_life;
            push(out, COOP_DOWNED_EVENT_GOT_UP);
            break;
        }
        if (m->gone_since_us != 0 && in->now_us >= m->gone_since_us + COOP_DOWNED_GONE_US) {
            enter(m, COOP_DOWNED_STATE_UP, in->now_us);   // left the game: the next save's life stands
            break;
        }
        // Offline (a blip, or the rules not yet heard) nobody is counted: the wipe waits, the bleed-out runs on.
        m->alone_us = someone_up || !in->connected ? 0 : m->alone_us + step;
        if (m->state == COOP_DOWNED_STATE_SPECTATING) {
            if (m->alone_us >= COOP_DOWNED_WIPE_GRACE_US) {
                out_now(m, in->now_us, out, COOP_DOWNED_EVENT_WIPED);
                break;
            }
            m->watch = pick_watch(m, in, team_n, next);
            m->quiet_us = in->connected && quiet_around(m, in, team_n) ? m->quiet_us + step : 0;
            if (respawn_step(m, in, out)) {
                const uint8_t beside = m->move_to;
                enter(m, COOP_DOWNED_STATE_UP, in->now_us);
                m->mercy_until_us = in->now_us + COOP_DOWNED_MERCY_US;
                out->has_write_life = 1, out->write_life = respawn_life;
                out->by = beside;
                push(out, COOP_DOWNED_EVENT_RESPAWNED);
            } else if (in->has_life && in->life != COOP_DOWNED_LIFE) {
                out->has_write_life = 1, out->write_life = COOP_DOWNED_LIFE;
            }
            break;
        }
        m->reviver = pick_reviver(m, in, team_n);
        if (m->reviver != 0) {
            m->held_us += step;   // the bleed-out stands still meanwhile
        } else {
            m->held_us = 0;
            m->left_us -= min64(m->left_us, step);
        }
        if (m->reviver != 0 && m->held_us >= coop_downed_revive_us(&rules)) {
            out->by = m->reviver;
            enter(m, COOP_DOWNED_STATE_UP, in->now_us);
            m->mercy_until_us = in->now_us + COOP_DOWNED_MERCY_US;
            out->has_write_life = 1, out->write_life = revive_life;
            push(out, COOP_DOWNED_EVENT_REVIVED);
        } else if (m->alone_us >= COOP_DOWNED_WIPE_GRACE_US) {
            out_now(m, in->now_us, out, COOP_DOWNED_EVENT_WIPED);
        } else if (m->left_us == 0 && !rules.spectate) {
            out_now(m, in->now_us, out, COOP_DOWNED_EVENT_BLED_OUT);
        } else {
            if (m->left_us == 0) {
                // Not revived in time, and the room lets him watch: he stops crawling and watches a teammate who is standing.
                enter(m, COOP_DOWNED_STATE_SPECTATING, in->now_us);
                m->watch = pick_watch(m, in, team_n, 0);
                out->by = m->watch;
                push(out, COOP_DOWNED_EVENT_BLED_OUT);
            }
            if (in->has_life && in->life != COOP_DOWNED_LIFE) {
                out->has_write_life = 1, out->write_life = COOP_DOWNED_LIFE;
            }
        }
        break;
    case COOP_DOWNED_STATE_OUT:
        if (!in->has_life || in->life <= 0) {
            m->out_seen_dead = 1;   // dead, or no Link (the game over screen, a reload)
        } else if (m->out_seen_dead) {
            enter(m, COOP_DOWNED_STATE_UP, in->now_us);
            push(out, COOP_DOWNED_EVENT_BACK);
        } else if (in->now_us >= m->out_written_us + COOP_DOWNED_OUT_AGAIN_US) {
            out->has_write_life = 1, out->write_life = 0;   // the first write did not hold
            m->out_written_us = in->now_us;
        }
        break;
    }

    out->state = m->state;
    switch (m->state) {
    case COOP_DOWNED_STATE_UP:
        out->guard = in->now_us < m->mercy_until_us ? COOP_DOWNED_GUARD_SHIELDED
                     : active && someone_up         ? COOP_DOWNED_GUARD_LAST_STAND
                                                    : COOP_DOWNED_GUARD_OFF;
        break;
    case COOP_DOWNED_STATE_DOWNED:
        out->guard = COOP_DOWNED_GUARD_SHIELDED;
        out->left_us = m->left_us;
        out->reviver = m->reviver;
        out->progress = fminf(1.0f, (float)m->held_us / (float)coop_downed_revive_us(&rules));
        break;
    case COOP_DOWNED_STATE_OUT:
        out->guard = COOP_DOWNED_GUARD_OFF;
        break;
    case COOP_DOWNED_STATE_SPECTATING: {
        out->guard = COOP_DOWNED_GUARD_SHIELDED;
        out->watching = m->watch;
        const CoopDownedTeammate *w = watched_of(m, in, team_n);
        if (w && same_scene(w->scene, in->scene) && w->has_position && finite3(w->position) && finite3(in->position)) {
            out->watch_here = 1;
            for (int k = 0; k < 3; k++) out->watch_offset[k] = w->position[k] - in->position[k];
        }
        break;
    }
    }

    // What the others are told.
    if (!in->connected) {
        m->has_sent = 0;   // a new connection knows nothing of us
        m->tell_again = 0;
        return;
    }
    CoopDownedStatus status = {0, (uint8_t)m->state, 0, 0, 0};
    if (m->state == COOP_DOWNED_STATE_DOWNED) {
        status.left_tenths = (uint16_t)min64((m->left_us + 99999) / 100000, COOP_DOWNED_MAX_LEFT_TENTHS);
        status.reviver = m->reviver;
        status.progress = m->reviver == 0 ? 0 : (uint8_t)(out->progress * 255.0f);
    }
    int due = 0;
    if (!m->has_sent) {
        due = m->state != COOP_DOWNED_STATE_UP;
    } else if (m->sent.state != status.state || m->sent.reviver != status.reviver) {
        due = 1;
    } else if (!status_same(&m->sent, &status)) {
        due = in->now_us >= m->sent_us + (m->reviver != 0 ? COOP_DOWNED_STATE_SEND_REVIVING_US : COOP_DOWNED_STATE_SEND_US);
    }
    if (m->tell_again && m->state != COOP_DOWNED_STATE_UP) due = 1;
    m->tell_again = 0;
    if (due) {
        m->sent = status, m->has_sent = 1;
        m->sent_us = in->now_us;
        out->has_send = 1, out->send = status;
    }
}

// --- The other players' states

void coop_downed_roster_init(CoopDownedRoster *r, uint8_t self) {
    memset(r, 0, sizeof *r);
    r->self = self;
}

int coop_downed_roster_set(CoopDownedRoster *r, const CoopDownedStatus *status, uint64_t now_us) {
    if (!valid_player(status->player_number) || !coop_downed_status_valid(status, r->self)) return 0;
    r->entries[status->player_number] = (CoopDownedEntry){1, *status, now_us};
    return 1;
}

void coop_downed_roster_left(CoopDownedRoster *r, uint8_t number) {
    if (!valid_player(number)) return;
    r->entries[number].present = 0;
    r->threats[number].present = 0;
}

void coop_downed_roster_clear(CoopDownedRoster *r) {
    memset(r->entries, 0, sizeof r->entries);
    memset(r->threats, 0, sizeof r->threats);
}

CoopDownedState coop_downed_roster_state_of(const CoopDownedRoster *r, uint8_t number) {
    if (!valid_player(number) || !r->entries[number].present) return COOP_DOWNED_STATE_UP;
    return (CoopDownedState)r->entries[number].status.state;
}

int coop_downed_roster_downed(const CoopDownedRoster *r, uint8_t number, CoopDownedEntry *out) {
    if (coop_downed_roster_state_of(r, number) != COOP_DOWNED_STATE_DOWNED) return 0;
    *out = r->entries[number];
    return 1;
}

uint64_t coop_downed_roster_left_us(const CoopDownedEntry *entry, uint64_t now_us) {
    const uint64_t said = (uint64_t)entry->status.left_tenths * 100000;
    if (entry->status.reviver != 0 || now_us <= entry->at_us) return said;
    return said - min64(said, now_us - entry->at_us);
}

int coop_downed_roster_threat_set(CoopDownedRoster *r, const CoopDownedThreat *threat, uint64_t now_us) {
    if (!valid_player(threat->player_number) || !coop_downed_threat_valid(threat, r->self)) return 0;
    r->threats[threat->player_number] = (CoopDownedThreatEntry){1, threat->enemy_near, now_us};
    return 1;
}

int coop_downed_roster_enemy_near(const CoopDownedRoster *r, uint8_t number, uint64_t now_us) {
    if (!valid_player(number) || !r->threats[number].present) return 0;
    return r->threats[number].enemy_near && now_us < r->threats[number].at_us + COOP_DOWNED_THREAT_STALE_US;
}

// --- The reviver's side

void coop_downed_reviver_reset(CoopDownedReviver *r) { memset(r, 0, sizeof *r); }
int coop_downed_reviver_takes_button(const CoopDownedReviver *r) { return r->target != 0; }

void coop_downed_reviver_frame(CoopDownedReviver *r, uint64_t now_us, int able, int button, const float self_position[3],
                               const char *scene, uint8_t self, const CoopDownedFallen *fallen, size_t fallen_n,
                               CoopDownedReviverOut *out) {
    memset(out, 0, sizeof *out);
    // The one we are at stays ours a little past the reach, so standing on its edge does not flicker; else the nearest (the lower
    // number on a tie).
    uint8_t pick = 0;
    float pick_m = 0.0f;
    if (able && fallen) {
        for (size_t i = 0; i < fallen_n; i++) {
            const CoopDownedFallen *f = &fallen[i];
            if (!valid_player(f->number) || f->number == self || !same_scene(f->scene, scene)) continue;
            if (f->number == r->target && coop_downed_in_reach(self_position, f->position, COOP_DOWNED_KEEP_SLACK)) {
                pick = f->number;
                break;
            }
            if (!coop_downed_in_reach(self_position, f->position, 1.0f)) continue;
            const float m = level(self_position, f->position);
            if (pick == 0 || m < pick_m || (m == pick_m && f->number < pick)) {
                pick = f->number;
                pick_m = m;
            }
        }
    }

    if (r->holding && (pick != r->target || !button)) {
        // Let go of the one we held, before anything else.
        out->has_send = 1, out->send = (CoopDownedRevive){0, r->target, 0};
        r->holding = 0;
        r->target = pick;
        out->target = r->target;
        return;
    }
    r->target = pick;
    out->target = r->target;
    if (r->target != 0 && button) {
        if (!r->holding || now_us >= r->sent_us + COOP_DOWNED_HOLD_SEND_US) {
            out->has_send = 1, out->send = (CoopDownedRevive){0, r->target, 1};
            r->sent_us = now_us;
        }
        r->holding = 1;
    }
    out->holding = r->holding;
}

// --- The pad

CoopDownedPad coop_downed_downed_pad(const CoopDownedPad *in) {
    CoopDownedPad out = *in;
    out.buttons &= COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS | COOP_DOWNED_PAD_STICK_L_DIRS | COOP_DOWNED_PAD_STICK_R_DIRS;
    out.stick[0] = (int32_t)((int64_t)in->stick[0] * COOP_DOWNED_CRAWL_STICK_PERCENT / 100);
    out.stick[1] = (int32_t)((int64_t)in->stick[1] * COOP_DOWNED_CRAWL_STICK_PERCENT / 100);
    return out;
}

CoopDownedPad coop_downed_reviver_pad(const CoopDownedPad *in) {
    CoopDownedPad out = *in;
    out.buttons &= ~COOP_DOWNED_PAD_A;
    return out;
}

CoopDownedPad coop_downed_spectator_pad(const CoopDownedPad *in) {
    CoopDownedPad out;
    memset(&out, 0, sizeof out);
    out.buttons = in->buttons & (COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS | COOP_DOWNED_PAD_STICK_R_DIRS);
    out.stick[2] = in->stick[2];
    out.stick[3] = in->stick[3];
    return out;
}

// --- What the screen shows

int coop_downed_clock(uint64_t left_us, char *out, size_t cap) {
    const uint64_t s = left_us / 1000000 + (left_us % 1000000 != 0);
    return snprintf(out, cap, "%llu:%02llu", (unsigned long long)(s / 60), (unsigned long long)(s % 60));
}

// --- Enemies near our Link

int coop_downed_any_near(const float self[3], const CoopDownedFoe *foes, size_t n) {
    if (!foes) return 0;
    // A place that is not a number (NaN) or not finite fails both comparisons: it counts for nothing, on either side.
    for (size_t i = 0; i < n; i++) {
        const float *at = foes[i].position;
        if (fabsf(at[1] - self[1]) <= COOP_DOWNED_THREAT_HIGH_M && level(self, at) <= COOP_DOWNED_THREAT_REACH_M) return 1;
    }
    return 0;
}

void coop_downed_threat_frame(CoopDownedThreatTeller *t, uint64_t now_us, int able, int enemy_near, CoopDownedThreatOut *out) {
    memset(out, 0, sizeof *out);
    if (!able) {
        t->has_sent = 0;
        return;
    }
    enemy_near = enemy_near != 0;
    if (t->has_sent && t->sent_enemy_near == enemy_near && now_us < t->sent_us + COOP_DOWNED_THREAT_SEND_US) return;
    t->has_sent = 1, t->sent_enemy_near = enemy_near, t->sent_us = now_us;
    out->has_send = 1, out->send = (CoopDownedThreat){0, enemy_near};
}

// --- The game's side of spectating and the respawn

void coop_downed_game_frame(CoopDownedMachine *m, const CoopDownedGame *game, CoopDownedInput *in, CoopDownedOutput *out) {
    // The respawn's move asked in an earlier frame: how it went. The game's answer is taken every frame (one that comes late for a
    // move given up on is dropped, not kept for the next move), and a move the game refused at once is a failed one.
    const CoopDownedMoved answer = game->moved(game->user);
    in->moved = m->move_refused ? COOP_DOWNED_MOVED_FAILED : answer;
    m->move_refused = 0;
    in->enemy_near_us = game->enemy_near(game->user) != 0;
    coop_downed_frame(m, in, out);
    if (out->move_beside != 0 && !game->move_beside(game->user, out->move_beside)) m->move_refused = 1;
    if (out->move_entrance && !game->move_entrance(game->user)) m->move_refused = 1;
    if (out->state == COOP_DOWNED_STATE_SPECTATING) {
        game->camera(game->user, out->watching, out->watch_here, out->watch_here ? out->watch_offset : NULL);
        m->camera_on = 1;
    } else if (m->camera_on) {
        game->camera(game->user, 0, 0, NULL);
        m->camera_on = 0;
    }
}

// --- The wire

size_t coop_downed_pack_status(uint8_t *out, size_t cap, const CoopDownedStatus *status) {
    CoopDownedStatus sent = *status;
    sent.player_number = 0;   // the sender is the session's word, never a byte
    if (cap < COOP_DOWNED_STATUS_BYTES || !coop_downed_status_valid(&sent, 0)) return 0;
    out[0] = COOP_DOWNED_MSG_STATUS, out[1] = sent.state;
    out[2] = (uint8_t)(sent.left_tenths & 0xFF), out[3] = (uint8_t)(sent.left_tenths >> 8);
    out[4] = sent.reviver, out[5] = sent.progress;
    return COOP_DOWNED_STATUS_BYTES;
}

size_t coop_downed_pack_revive(uint8_t *out, size_t cap, const CoopDownedRevive *revive) {
    CoopDownedRevive sent = *revive;
    sent.player_number = 0;
    if (cap < COOP_DOWNED_REVIVE_BYTES || !coop_downed_revive_valid(&sent, 0)) return 0;
    out[0] = COOP_DOWNED_MSG_REVIVE, out[1] = sent.target, out[2] = (uint8_t)sent.holding;
    return COOP_DOWNED_REVIVE_BYTES;
}

size_t coop_downed_pack_threat(uint8_t *out, size_t cap, const CoopDownedThreat *threat) {
    CoopDownedThreat sent = *threat;
    sent.player_number = 0;
    if (cap < COOP_DOWNED_THREAT_BYTES || !coop_downed_threat_valid(&sent, 0)) return 0;
    out[0] = COOP_DOWNED_MSG_THREAT, out[1] = (uint8_t)sent.enemy_near;
    return COOP_DOWNED_THREAT_BYTES;
}

int coop_downed_parse(const uint8_t *bytes, size_t n, CoopDownedMsg *out) {
    CoopDownedMsg m;
    memset(&m, 0, sizeof m);
    memset(out, 0, sizeof *out);
    if (n < 1) return 0;
    if (bytes[0] == COOP_DOWNED_MSG_STATUS && n == COOP_DOWNED_STATUS_BYTES) {
        m.status = (CoopDownedStatus){0, bytes[1], (uint16_t)(bytes[2] | bytes[3] << 8), bytes[4], bytes[5]};
        if (!coop_downed_status_valid(&m.status, 0)) return 0;
    } else if (bytes[0] == COOP_DOWNED_MSG_REVIVE && n == COOP_DOWNED_REVIVE_BYTES) {
        m.revive = (CoopDownedRevive){0, bytes[1], bytes[2]};
        if (!coop_downed_revive_valid(&m.revive, 0)) return 0;
    } else if (bytes[0] == COOP_DOWNED_MSG_THREAT && n == COOP_DOWNED_THREAT_BYTES) {
        m.threat = (CoopDownedThreat){0, bytes[1]};
        if (!coop_downed_threat_valid(&m.threat, 0)) return 0;
    } else {
        return 0;
    }
    m.type = bytes[0];
    *out = m;
    return 1;
}
