// SPDX-License-Identifier: GPL-3.0-or-later
//
// Co-op's down but not out, the room's side (host/coop_downed_room.h says what it is). Longshot's own; the rules it drives are the
// engine's (host/coop_downed.c, with its credits).
#include "coop_downed_room.h"

#include <string.h>

static int rule_value(const CoopRules *rules, int id) {
    int v = 0;
    return coop_feature_present(rules, id, &v) ? v : COOP_DOWNED_ABSENT;   // (absent, or a list that is not a valid one, is absent)
}

CoopDownedRules coop_downed_room_rules(const CoopRules *rules) {
    return coop_downed_rules(rule_value(rules, COOP_DOWNED_RULE_MODE), rule_value(rules, COOP_DOWNED_RULE_BLEED), rule_value(rules, COOP_DOWNED_RULE_HOLD),
                             rule_value(rules, COOP_DOWNED_RULE_HEARTS), rule_value(rules, COOP_DOWNED_RULE_SPECTATE));
}

// (every part of the room is plain zero when nothing has happened: the machine is up, the roster and the reviver are empty, the guard is off)
void coop_downed_room_reset(CoopDownedRoom *r) { memset(r, 0, sizeof *r); }

CoopDownedLifeGuard *coop_downed_room_guard(CoopDownedRoom *r) { return &r->guard; }

// The roster and the engine's own checks refuse a sender who is nobody (0 or past the room), ourselves, and what no machine says.
void coop_downed_room_receive(CoopDownedRoom *r, uint8_t from, const uint8_t *bytes, size_t n, uint64_t now_us) {
    CoopDownedMsg m;
    if (!coop_downed_parse(bytes, n, &m)) return;
    if (m.type == COOP_DOWNED_MSG_STATUS) {
        m.status.player_number = from;
        coop_downed_roster_set(&r->roster, &m.status, now_us);
    } else if (m.type == COOP_DOWNED_MSG_REVIVE) {
        m.revive.player_number = from;
        if (coop_downed_revive_valid(&m.revive, r->self) && m.revive.target == r->self) coop_downed_hold(&r->machine, from, m.revive.holding, now_us);
    } else if (m.type == COOP_DOWNED_MSG_THREAT) {
        m.threat.player_number = from;
        coop_downed_roster_threat_set(&r->roster, &m.threat, now_us);
    }
}

void coop_downed_room_left(CoopDownedRoom *r, uint8_t member) { coop_downed_roster_left(&r->roster, member); }
void coop_downed_room_joined(CoopDownedRoom *r) { coop_downed_tell_again(&r->machine); }

int coop_downed_room_view(const CoopDownedRoom *r, uint8_t number, uint64_t now_us, CoopDownedView *out) {
    memset(out, 0, sizeof *out);
    out->state = (uint8_t)coop_downed_roster_state_of(&r->roster, number);
    out->enemy_near = coop_downed_roster_enemy_near(&r->roster, number, now_us);
    CoopDownedEntry e;
    if (coop_downed_roster_downed(&r->roster, number, &e)) {
        out->left_us = coop_downed_roster_left_us(&e, now_us);
        out->reviver = e.status.reviver, out->progress = e.status.progress;
    }
    return out->state != COOP_DOWNED_STATE_UP;
}

// The engine's hooks, answered from the frame's input and recorded in its output.
typedef struct {
    const CoopDownedRoomIn *in;
    CoopDownedRoomOut *out;
} Hooks;

static int hook_beside(void *u, uint8_t number) {
    Hooks *h = u;
    h->out->move_beside = number;
    return h->in->move_beside_takes;
}
static int hook_entrance(void *u) {
    Hooks *h = u;
    h->out->move_entrance = 1;
    return h->in->move_entrance_takes;
}
static CoopDownedMoved hook_moved(void *u) { return ((Hooks *)u)->in->moved; }
static int hook_enemy(void *u) { return ((Hooks *)u)->in->enemy_near; }
static void hook_camera(void *u, uint8_t watching, int here, const float *offset) {
    CoopDownedRoomOut *o = ((Hooks *)u)->out;
    o->camera_calls++, o->camera_watching = watching, o->camera_here = here;
    if (offset) memcpy(o->camera_offset, offset, sizeof o->camera_offset);
}

// A frame sends at most one message of each kind (a status, a revive, a threat): COOP_DOWNED_SENDS holds them all, and each pack cannot fail on what the
// machine, the reviver and the teller give.
static void push(CoopDownedRoomOut *out, uint8_t to, const uint8_t *bytes, size_t n) {
    CoopDownedSend *s = &out->send[out->n_send++];
    s->to = to, s->n = n;
    memcpy(s->bytes, bytes, n);
}

void coop_downed_room_frame(CoopDownedRoom *r, const CoopDownedRoomIn *in, CoopDownedRoomOut *out) {
    memset(out, 0, sizeof *out);
    r->self = in->self;
    r->roster.self = in->self;
    coop_downed_life_guard_set_live(&r->guard, in->guard_live);

    // The others: what the game shows of them and what they said.
    CoopDownedTeammate team[COOP_DOWNED_MAX_PLAYERS];
    size_t team_n = 0;
    for (size_t i = 0; in->members && i < in->members_n && team_n < COOP_DOWNED_MAX_PLAYERS; i++) {
        const CoopDownedMember *m = &in->members[i];
        CoopDownedTeammate *t = &team[team_n++];
        memset(t, 0, sizeof *t);
        t->number = m->number;
        t->state = (uint8_t)coop_downed_roster_state_of(&r->roster, m->number);
        t->in_game = m->in_game, t->loading = m->loading, t->loading_us = m->loading_us;
        memcpy(t->scene, m->scene, sizeof t->scene);
        t->has_position = m->has_position;
        memcpy(t->position, m->position, sizeof t->position);
        t->enemy_near = coop_downed_roster_enemy_near(&r->roster, m->number, in->now_us);
    }

    CoopDownedInput fin;
    memset(&fin, 0, sizeof fin);
    fin.now_us = in->now_us, fin.rules = in->rules, fin.self = in->self, fin.connected = in->connected;
    fin.guard_live = coop_downed_life_guard_live(&r->guard);
    fin.lethal = coop_downed_life_guard_take_lethal(&r->guard);
    fin.has_life = in->has_life, fin.life = in->life, fin.has_max_life = in->has_max_life, fin.max_life = in->max_life;
    memcpy(fin.scene, in->scene, sizeof fin.scene);
    memcpy(fin.position, in->position, sizeof fin.position);
    fin.team = team, fin.team_n = team_n, fin.button = in->button;

    Hooks hooks = {in, out};
    const CoopDownedGame game = {&hooks, hook_beside, hook_entrance, hook_moved, hook_enemy, hook_camera};
    coop_downed_game_frame(&r->machine, &game, &fin, &out->frame);
    coop_downed_life_guard_set(&r->guard, out->frame.guard);
    if (out->frame.has_write_life) out->has_write_life = 1, out->write_life = out->frame.write_life;

    uint8_t bytes[COOP_DOWNED_WIRE_MAX];
    if (out->frame.has_send) push(out, 0, bytes, coop_downed_pack_status(bytes, sizeof bytes, &out->frame.send));

    // The ones lying near enough that our hold would count, and the revive we send.
    CoopDownedFallen fallen[COOP_DOWNED_MAX_PLAYERS];
    size_t fallen_n = 0;
    for (size_t i = 0; in->members && i < in->members_n && fallen_n < COOP_DOWNED_MAX_PLAYERS; i++) {
        const CoopDownedMember *m = &in->members[i];
        CoopDownedEntry e;
        if (!m->has_position || !coop_downed_roster_downed(&r->roster, m->number, &e)) continue;
        CoopDownedFallen *f = &fallen[fallen_n++];
        memset(f, 0, sizeof *f);
        f->number = m->number;
        memcpy(f->scene, m->scene, sizeof f->scene);
        memcpy(f->position, m->position, sizeof f->position);
    }
    const int up = out->frame.state == COOP_DOWNED_STATE_UP;
    CoopDownedReviverOut ro;
    coop_downed_reviver_frame(&r->reviver, in->now_us, in->connected && in->rules.on && up && in->has_life && in->able, in->button, in->position,
                              in->scene, in->self, fallen, fallen_n, &ro);
    if (ro.has_send) push(out, ro.send.target, bytes, coop_downed_pack_revive(bytes, sizeof bytes, &ro.send));
    out->revive_target = ro.target, out->revive_holding = ro.holding;

    // What our game says of the enemies near it, while it is up in a room.
    CoopDownedThreatOut to;
    coop_downed_threat_frame(&r->teller, in->now_us, in->connected && in->rules.on && up && in->has_life, in->enemy_near, &to);
    if (to.has_send) push(out, 0, bytes, coop_downed_pack_threat(bytes, sizeof bytes, &to.send));

    out->pad = out->frame.state == COOP_DOWNED_STATE_DOWNED       ? COOP_DOWNED_PADMODE_DOWNED
               : out->frame.state == COOP_DOWNED_STATE_SPECTATING ? COOP_DOWNED_PADMODE_SPECTATOR
               : coop_downed_reviver_takes_button(&r->reviver)    ? COOP_DOWNED_PADMODE_REVIVER
                                                                  : COOP_DOWNED_PADMODE_GAME;
}

CoopDownedPad coop_downed_room_pad(CoopDownedPadMode mode, const CoopDownedPad *in) {
    switch (mode) {
    case COOP_DOWNED_PADMODE_DOWNED: return coop_downed_downed_pad(in);
    case COOP_DOWNED_PADMODE_REVIVER: return coop_downed_reviver_pad(in);
    case COOP_DOWNED_PADMODE_SPECTATOR: return coop_downed_spectator_pad(in);
    case COOP_DOWNED_PADMODE_GAME:
    default: return *in;
    }
}
