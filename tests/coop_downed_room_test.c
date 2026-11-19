/* Co-op's down but not out, the room's side, game-free (host/coop_downed_room.c as it is, with the engine host/coop_downed.c and the rule
   table host/coop_state.c): the signed rules, what a member's message may do (and what it may not: be another member, be us, be bytes that
   a receiver would not take, revive someone else), what one frame of the game becomes (a life to write, the messages and who gets them, the
   pad, the revive we hold, the camera and the moves of a spectator), and two games run against each other through their own messages: a
   hit, a revive, a bleed-out into watching, a fight that ends, a move and a respawn. tests/test_coop_downed_room.py compiles this with the
   code under test, and again with each deliberately broken copy of it (--mutations): every one must fail here. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_downed_room.h"

static int failures;
static const char *current_case = "";
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL: %s:%d (%s): %s\n", __FILE__, __LINE__, current_case, #x); failures++; } } while (0)

#define S 1000000ull
#define FRAME 50000ull
#define ABSENT COOP_DOWNED_ABSENT

static CoopRules rules_of(int mode, int bleed, int hold, int spectate, int hearts) {
    CoopRules r;
    memset(&r, 0, sizeof r);
    r.epoch = 1;
    if (mode != ABSENT) CHECK(coop_feature_set(&r, COOP_RULE_DOWNED, mode));
    if (bleed != ABSENT) CHECK(coop_feature_set(&r, COOP_RULE_DOWNED_BLEED, bleed));
    if (hold != ABSENT) CHECK(coop_feature_set(&r, COOP_RULE_DOWNED_HOLD, hold));
    if (spectate != ABSENT) CHECK(coop_feature_set(&r, COOP_RULE_DOWNED_SPECTATE, spectate));
    if (hearts != ABSENT) CHECK(coop_feature_set(&r, COOP_RULE_DOWNED_HEARTS, hearts));
    return r;
}

/* ---- one game: its room, its clock and what the game gives the frame */
typedef struct {
    CoopDownedRoom room;
    uint64_t now;
    CoopDownedRoomIn in;
    CoopDownedMember mem[16];
    size_t n_mem;
    CoopDownedRoomOut out;
    int32_t life;   /* what the game's Life cell holds: the frame's write is applied to it */
} Game;

static void member(Game *g, uint8_t number, float x) {
    CoopDownedMember *m = &g->mem[g->n_mem++];
    memset(m, 0, sizeof *m);
    m->number = number, m->in_game = 1, m->has_position = 1, m->position[0] = x;
    snprintf(m->scene, sizeof m->scene, "spot00");
}

static void game_init(Game *g, uint8_t self, const CoopRules *rules) {
    memset(g, 0, sizeof *g);
    g->now = 10 * S;
    g->in.self = self, g->in.connected = 1, g->in.rules = coop_downed_room_rules(rules);
    g->in.guard_live = 1, g->in.has_life = 1, g->in.life = 12, g->in.has_max_life = 1, g->in.max_life = 40, g->in.able = 1;
    snprintf(g->in.scene, sizeof g->in.scene, "spot00");
    g->in.move_beside_takes = g->in.move_entrance_takes = 1;
    g->life = 12;
}

static CoopDownedRoomOut step(Game *g) {
    g->now += FRAME;
    g->in.now_us = g->now, g->in.life = g->life, g->in.members = g->mem, g->in.members_n = g->n_mem;
    coop_downed_room_frame(&g->room, &g->in, &g->out);
    if (g->out.has_write_life) g->life = g->out.write_life;
    g->in.moved = COOP_DOWNED_MOVED_NONE;   /* an answer is heard once */
    return g->out;
}

/* a hit as the game's Life step takes it, through the guard of the room (the life stops at 0) */
static void hit(Game *g, int32_t damage) {
    const int32_t take = coop_downed_life_guard_step(coop_downed_room_guard(&g->room), g->life, damage);
    g->life = take >= g->life ? 0 : g->life - take;
}

/* what a game sends reaches the others: `to` 0 is every other, else that member */
static void deliver(Game *g, size_t n, size_t from, const CoopDownedRoomOut *out) {
    for (size_t s = 0; s < out->n_send; s++)
        for (size_t i = 0; i < n; i++)
            if (i != from && (out->send[s].to == 0 || out->send[s].to == g[i].in.self))
                coop_downed_room_receive(&g[i].room, g[from].in.self, out->send[s].bytes, out->send[s].n, g[i].now);
}
static void frames(Game *g, size_t n, uint64_t us) {
    for (const uint64_t until = g[0].now + us; g[0].now < until;) {
        for (size_t i = 0; i < n; i++) {
            const CoopDownedRoomOut o = step(&g[i]);
            deliver(g, n, i, &o);
        }
    }
}

static int sent(const CoopDownedRoomOut *o, uint8_t type, uint8_t to) {
    for (size_t i = 0; i < o->n_send; i++)
        if (o->send[i].bytes[0] == type && o->send[i].to == to) return 1;
    return 0;
}

/* where our revive would go, from player 2's side (it stands at x = 100): member 1 lies dx metres on, in `scene`, with or without a place, our Link there or not */
static uint8_t revive_target_of(const CoopRules *rules, float dx, const char *scene, int has_position, int has_life) {
    Game w;
    game_init(&w, 2, rules);
    w.in.position[0] = 100;
    member(&w, 1, 100 + dx);
    snprintf(w.mem[0].scene, sizeof w.mem[0].scene, "%s", scene);
    w.mem[0].has_position = has_position, w.in.has_life = has_life, w.in.button = 1;
    uint8_t b[8];
    const CoopDownedStatus lying = {0, COOP_DOWNED_STATE_DOWNED, 400, 0, 0};
    coop_downed_room_receive(&w.room, 1, b, coop_downed_pack_status(b, sizeof b, &lying), w.now);
    return step(&w).revive_target;
}

/* what the guard of player 1 is while member 2 is as shown (and said: `status` is a state it told, 0 nothing) */
static int guard_with(const CoopRules *rules, int in_game, int loading, uint64_t loading_us, int status) {
    Game g;
    game_init(&g, 1, rules);
    member(&g, 2, 5);
    g.mem[0].in_game = in_game, g.mem[0].loading = loading, g.mem[0].loading_us = loading_us;
    if (status) {
        uint8_t b[8];
        const CoopDownedStatus s = {0, (uint8_t)status, status == COOP_DOWNED_STATE_DOWNED ? 300 : 0, 0, 0};
        coop_downed_room_receive(&g.room, 2, b, coop_downed_pack_status(b, sizeof b, &s), g.now);
    }
    return step(&g).frame.guard;
}

static void rules_case(void) {
    current_case = "rules";
    CoopDownedRules r = coop_downed_room_rules(NULL);
    CHECK(!r.on && !r.spectate && r.bleed_s == 45 && r.revive_tenths == 30 && r.revive_life == 12);   /* nothing signed: off, the defaults */
    CoopRules none = rules_of(ABSENT, ABSENT, ABSENT, ABSENT, ABSENT);
    r = coop_downed_room_rules(&none);
    CHECK(!r.on && !r.spectate);
    CoopRules on = rules_of(1, ABSENT, ABSENT, ABSENT, ABSENT);
    r = coop_downed_room_rules(&on);
    CHECK(r.on && !r.spectate && r.bleed_s == 45 && r.revive_tenths == 30 && r.revive_life == 12);   /* 61 absent: out when bled out */
    CoopRules all = rules_of(1, 60, 25, 1, 8);
    r = coop_downed_room_rules(&all);
    CHECK(r.on && r.spectate && r.bleed_s == 60 && r.revive_tenths == 25 && r.revive_life == 8);
    CoopRules spec_only = rules_of(ABSENT, ABSENT, ABSENT, 1, ABSENT);
    r = coop_downed_room_rules(&spec_only);
    CHECK(!r.on && !r.spectate);   /* watching is nothing without the mode */
    CoopRules off = rules_of(0, 60, 25, 1, 8);
    r = coop_downed_room_rules(&off);
    CHECK(!r.on && !r.spectate);
    CoopRules each[5];
    each[0] = rules_of(1, 10, ABSENT, ABSENT, ABSENT), each[1] = rules_of(1, ABSENT, 5, ABSENT, ABSENT), each[2] = rules_of(1, ABSENT, ABSENT, 1, ABSENT);
    each[3] = rules_of(1, ABSENT, ABSENT, ABSENT, 1), each[4] = rules_of(1, 240, 100, 0, 80);
    r = coop_downed_room_rules(&each[0]);
    CHECK(r.bleed_s == 10 && r.revive_tenths == 30 && r.revive_life == 12);
    r = coop_downed_room_rules(&each[1]);
    CHECK(r.bleed_s == 45 && r.revive_tenths == 5 && r.revive_life == 12);
    r = coop_downed_room_rules(&each[2]);
    CHECK(r.spectate && r.bleed_s == 45 && r.revive_tenths == 30);
    r = coop_downed_room_rules(&each[3]);
    CHECK(r.revive_life == 1 && r.bleed_s == 45 && r.revive_tenths == 30);
    r = coop_downed_room_rules(&each[4]);
    CHECK(r.bleed_s == 240 && r.revive_tenths == 100 && !r.spectate && r.revive_life == 80);
    CHECK(COOP_DOWNED_RULE_MODE == 56 && COOP_DOWNED_RULE_BLEED == 58 && COOP_DOWNED_RULE_HOLD == 59 && COOP_DOWNED_RULE_SPECTATE == 61 && COOP_DOWNED_RULE_HEARTS == 62);
    CHECK((int)COOP_DOWNED_KIND == (int)COOP_K_DOWNED && (int)COOP_K_DOWNED == 23);
    /* a list that is not a valid one (a repeated number) is no signing at all: nothing of it is read */
    CoopRules bad = rules_of(1, 60, 25, 1, 8);
    bad.features.bytes[3] = COOP_DOWNED_RULE_MODE;
    r = coop_downed_room_rules(&bad);
    CHECK(!r.on && !r.spectate && r.bleed_s == 45 && r.revive_tenths == 30 && r.revive_life == 12);
}

static void receive_case(void) {
    current_case = "receive";
    CoopRules rr = rules_of(1, ABSENT, ABSENT, 1, ABSENT);
    Game g;
    game_init(&g, 1, &rr);
    member(&g, 2, 1);
    step(&g);
    uint8_t b[8];
    const CoopDownedStatus down = {0, COOP_DOWNED_STATE_DOWNED, 300, 0, 0};
    const size_t n = coop_downed_pack_status(b, sizeof b, &down);
    coop_downed_room_receive(&g.room, 2, b, n, g.now);
    CHECK(coop_downed_roster_state_of(&g.room.roster, 2) == COOP_DOWNED_STATE_DOWNED);
    /* from ourselves, from no member, from a number past the room, or in bytes a receiver would not take: nothing */
    coop_downed_room_receive(&g.room, 1, b, n, g.now);
    CHECK(coop_downed_roster_state_of(&g.room.roster, 1) == COOP_DOWNED_STATE_UP);
    coop_downed_room_receive(&g.room, 0, b, n, g.now);
    coop_downed_room_receive(&g.room, 9, b, n, g.now);
    coop_downed_room_receive(&g.room, 255, b, n, g.now);
    for (int m = 3; m <= 8; m++) CHECK(coop_downed_roster_state_of(&g.room.roster, (uint8_t)m) == COOP_DOWNED_STATE_UP);
    uint8_t bad[6] = {1, 9, 0, 0, 0, 0};
    coop_downed_room_receive(&g.room, 3, bad, 6, g.now);
    coop_downed_room_receive(&g.room, 3, b, n - 1, g.now);
    coop_downed_room_receive(&g.room, 3, NULL, 0, g.now);
    CHECK(coop_downed_roster_state_of(&g.room.roster, 3) == COOP_DOWNED_STATE_UP);
    /* a status says what the sender says of itself, and a sender cannot name another: the bytes carry no number */
    const CoopDownedStatus out_s = {0, COOP_DOWNED_STATE_OUT, 0, 0, 0};
    coop_downed_room_receive(&g.room, 4, b, coop_downed_pack_status(b, sizeof b, &out_s), g.now);
    CHECK(coop_downed_roster_state_of(&g.room.roster, 4) == COOP_DOWNED_STATE_OUT && coop_downed_roster_state_of(&g.room.roster, 2) == COOP_DOWNED_STATE_DOWNED);
    /* a threat is kept for its sender; a message of the unknown is dropped */
    const CoopDownedThreat th = {0, 1};
    coop_downed_room_receive(&g.room, 2, b, coop_downed_pack_threat(b, sizeof b, &th), g.now);
    CHECK(coop_downed_roster_enemy_near(&g.room.roster, 2, g.now) && !coop_downed_roster_enemy_near(&g.room.roster, 3, g.now));
    uint8_t unknown[3] = {9, 1, 1};
    coop_downed_room_receive(&g.room, 5, unknown, 3, g.now);
    /* a revive: counted only when it is for us, from a member who is not us */
    const CoopDownedRevive for_us = {0, 1, 1}, for_other = {0, 3, 1};
    coop_downed_room_receive(&g.room, 5, b, coop_downed_pack_revive(b, sizeof b, &for_other), g.now);
    CHECK(g.room.machine.hold_us[5] == 0);
    coop_downed_room_receive(&g.room, 5, b, coop_downed_pack_revive(b, sizeof b, &for_us), g.now);
    CHECK(g.room.machine.hold_us[5] == g.now);
    coop_downed_room_receive(&g.room, 1, b, coop_downed_pack_revive(b, sizeof b, &for_us), g.now + 1);
    CHECK(g.room.machine.hold_us[1] == 0);
    const CoopDownedRevive let_go = {0, 1, 0};
    coop_downed_room_receive(&g.room, 5, b, coop_downed_pack_revive(b, sizeof b, &let_go), g.now + 2);
    CHECK(g.room.machine.hold_us[5] == 0);
    /* a member who left is forgotten, a reset forgets all */
    coop_downed_room_left(&g.room, 2);
    CHECK(coop_downed_roster_state_of(&g.room.roster, 2) == COOP_DOWNED_STATE_UP && !coop_downed_roster_enemy_near(&g.room.roster, 2, g.now));
    CHECK(coop_downed_roster_state_of(&g.room.roster, 4) == COOP_DOWNED_STATE_OUT);
    coop_downed_room_reset(&g.room);
    CHECK(coop_downed_roster_state_of(&g.room.roster, 4) == COOP_DOWNED_STATE_UP && coop_downed_now(&g.room.machine) == COOP_DOWNED_STATE_UP);
}

static void frame_case(void) {
    current_case = "frame";
    CoopRules rr = rules_of(1, 10, 30, 1, 12);
    Game g;
    game_init(&g, 1, &rr);
    member(&g, 2, 1);
    CoopDownedRoomOut o = step(&g);
    CHECK(o.n_send == 1 && sent(&o, COOP_DOWNED_MSG_THREAT, 0) && o.pad == COOP_DOWNED_PADMODE_GAME);   /* up in a room: it says whether an enemy is near */
    CHECK(o.frame.guard == COOP_DOWNED_GUARD_LAST_STAND && coop_downed_life_guard_get(coop_downed_room_guard(&g.room)) == COOP_DOWNED_GUARD_LAST_STAND);
    o = step(&g);
    CHECK(o.n_send == 0 && !o.has_write_life);
    /* a lethal hit: the guard leaves a quarter heart, the next frame downs us, tells everyone, and the pad is the crawl's */
    hit(&g, 20);
    CHECK(g.life == COOP_DOWNED_LIFE);
    o = step(&g);
    CHECK(o.frame.state == COOP_DOWNED_STATE_DOWNED && o.pad == COOP_DOWNED_PADMODE_DOWNED && sent(&o, COOP_DOWNED_MSG_STATUS, 0));
    CHECK(coop_downed_life_guard_get(coop_downed_room_guard(&g.room)) == COOP_DOWNED_GUARD_SHIELDED);
    hit(&g, 5);
    CHECK(g.life == COOP_DOWNED_LIFE);   /* nothing takes more */
    CoopDownedMsg m;
    CHECK(coop_downed_parse(o.send[0].bytes, o.send[0].n, &m) && m.type == 1 && m.status.state == COOP_DOWNED_STATE_DOWNED && m.status.left_tenths > 0);
    /* a threat is not told while down: not in the seven seconds in which it would be told again */
    int told = 0;
    for (const uint64_t until = g.now + 7 * S; g.now < until;) {
        o = step(&g);
        told |= sent(&o, COOP_DOWNED_MSG_THREAT, 0);
    }
    CHECK(!told);
    /* the hold of a revive: for us, by one beside us: the ring */
    const CoopDownedRevive hold = {0, 1, 1};
    uint8_t b[8];
    const CoopDownedStatus lying = {0, COOP_DOWNED_STATE_DOWNED, 400, 0, 0};
    coop_downed_room_receive(&g.room, 2, b, coop_downed_pack_revive(b, sizeof b, &hold), g.now);
    o = step(&g);
    CHECK(o.frame.reviver == 2 && o.frame.progress > 0.0f);
    /* the guard is live only while the game's Life step asks it */
    Game h;
    game_init(&h, 1, &rr);
    h.in.guard_live = 0;
    member(&h, 2, 1);
    step(&h);
    CHECK(coop_downed_life_guard_get(coop_downed_room_guard(&h.room)) == COOP_DOWNED_GUARD_OFF);
    /* not in a room, or the rule off: no state, no guard, nothing said */
    Game k;
    game_init(&k, 1, NULL);
    member(&k, 2, 1);
    o = step(&k);
    CHECK(o.n_send == 0 && o.frame.guard == COOP_DOWNED_GUARD_OFF);
    Game d;
    game_init(&d, 1, &rr);
    d.in.connected = 0;
    member(&d, 2, 1);
    coop_downed_room_receive(&d.room, 2, b, coop_downed_pack_status(b, sizeof b, &lying), d.now);
    d.in.button = 1;
    o = step(&d);
    CHECK(o.n_send == 0 && o.frame.guard == COOP_DOWNED_GUARD_OFF && o.revive_target == 0);   /* not in a room: no guard, nothing said, nobody to help */
    hit(&d, 20);
    CHECK(d.life == 0);   /* the game's own death */
    Game d2;   /* (a friend who stands, in a room this game is not connected to: the guard stays off and the hit is the game's) */
    game_init(&d2, 1, &rr);
    d2.in.connected = 0;
    member(&d2, 2, 1);
    o = step(&d2);
    CHECK(o.frame.guard == COOP_DOWNED_GUARD_OFF);
    hit(&d2, 20);
    CHECK(d2.life == 0);
    /* no Link to read (a load): nothing is told, however long it takes */
    Game z;
    game_init(&z, 1, &rr);
    z.in.has_life = 0;
    member(&z, 2, 1);
    told = 0;
    for (const uint64_t until = z.now + 8 * S; z.now < until;) {
        o = step(&z);
        told |= o.n_send != 0;
    }
    CHECK(!told);
    /* the revive we hold: the member lying beside us is ours, A is the game's no longer, and a let-go says so */
    Game w;
    game_init(&w, 2, &rr);
    member(&w, 1, 1);
    coop_downed_room_receive(&w.room, 1, b, coop_downed_pack_status(b, sizeof b, &lying), w.now);
    w.in.button = 1;
    o = step(&w);
    CHECK(o.revive_target == 1 && o.revive_holding && o.pad == COOP_DOWNED_PADMODE_REVIVER && sent(&o, COOP_DOWNED_MSG_REVIVE, 1));
    CHECK(!sent(&o, COOP_DOWNED_MSG_REVIVE, 0));
    w.in.able = 0;   /* an event has control: nothing is held */
    o = step(&w);
    CHECK(!o.revive_holding && o.revive_target == 0 && o.pad == COOP_DOWNED_PADMODE_GAME);
    CHECK(o.n_send >= 1 && sent(&o, COOP_DOWNED_MSG_REVIVE, 1));   /* the let-go */
    CoopDownedMsg lg;
    for (size_t i = 0; i < o.n_send; i++)
        if (o.send[i].bytes[0] == COOP_DOWNED_MSG_REVIVE) CHECK(coop_downed_parse(o.send[i].bytes, o.send[i].n, &lg) && lg.revive.holding == 0);
    /* nobody to help: another map, no place to compare, no Link of ours to read; far; or the rule off */
    CHECK(revive_target_of(&rr, 1, "spot00", 1, 1) == 1);
    CHECK(revive_target_of(&rr, 60, "spot00", 1, 1) == 0);
    CHECK(revive_target_of(&rr, 1, "other0", 1, 1) == 0);
    CHECK(revive_target_of(&rr, 1, "spot00", 0, 1) == 0);
    CHECK(revive_target_of(&rr, 1, "spot00", 1, 0) == 0);
    CHECK(revive_target_of(NULL, 1, "spot00", 1, 1) == 0);
    /* and not while we lie down ourselves */
    Game y;
    game_init(&y, 2, &rr);
    member(&y, 1, 1), member(&y, 3, 30);
    coop_downed_room_receive(&y.room, 1, b, coop_downed_pack_status(b, sizeof b, &lying), y.now);
    step(&y);
    hit(&y, 20);
    y.in.button = 1;
    o = step(&y);
    CHECK(o.frame.state == COOP_DOWNED_STATE_DOWNED && o.revive_target == 0 && !o.revive_holding && o.pad == COOP_DOWNED_PADMODE_DOWNED);
    /* the pad of each mode */
    CoopDownedPad pad = {COOP_DOWNED_PAD_A | COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_STICK_L_DIRS | COOP_DOWNED_PAD_STICK_R_DIRS, {30000, 30000, 100, 200}};
    CHECK(coop_downed_room_pad(COOP_DOWNED_PADMODE_GAME, &pad).buttons == pad.buttons);
    CHECK(coop_downed_room_pad(COOP_DOWNED_PADMODE_DOWNED, &pad).stick[0] == 9000);
    CHECK((coop_downed_room_pad(COOP_DOWNED_PADMODE_REVIVER, &pad).buttons & COOP_DOWNED_PAD_A) == 0);
    CHECK(coop_downed_room_pad(COOP_DOWNED_PADMODE_REVIVER, &pad).stick[0] == 30000 && (coop_downed_room_pad(COOP_DOWNED_PADMODE_REVIVER, &pad).buttons & COOP_DOWNED_PAD_PLUS));
    CHECK(coop_downed_room_pad(COOP_DOWNED_PADMODE_SPECTATOR, &pad).stick[0] == 0 && coop_downed_room_pad(COOP_DOWNED_PADMODE_SPECTATOR, &pad).stick[2] == 100);
}

/* two games through their own messages: A is hit and B helps it up */
static void revive_pair(void) {
    current_case = "revive-pair";
    CoopRules rr = rules_of(1, 45, 30, 1, 12);
    Game g[2];
    game_init(&g[0], 1, &rr), game_init(&g[1], 2, &rr);
    member(&g[0], 2, 1), member(&g[1], 1, 0);
    g[0].in.max_life = 8;   /* two hearts: the revive's 12 quarter hearts are more than he holds */
    frames(g, 2, S);
    hit(&g[0], 20);
    frames(g, 2, 300000);
    CHECK(coop_downed_now(&g[0].room.machine) == COOP_DOWNED_STATE_DOWNED);
    CHECK(coop_downed_roster_state_of(&g[1].room.roster, 1) == COOP_DOWNED_STATE_DOWNED);   /* B was told */
    CHECK(g[1].out.pad == COOP_DOWNED_PADMODE_REVIVER && g[1].out.revive_target == 1);       /* A lies within reach: the button would be B's, before it is pressed */
    g[1].in.button = 1;
    const uint64_t pressed = g[0].now;
    frames(g, 2, 2 * S);
    CHECK(coop_downed_now(&g[0].room.machine) == COOP_DOWNED_STATE_DOWNED && g[0].out.frame.reviver == 2 && g[0].out.frame.progress > 0.4f);
    CHECK(g[1].out.pad == COOP_DOWNED_PADMODE_REVIVER);
    for (const uint64_t until = pressed + 6 * S; coop_downed_now(&g[0].room.machine) != COOP_DOWNED_STATE_UP && g[0].now < until;) frames(g, 2, FRAME);
    CHECK(coop_downed_now(&g[0].room.machine) == COOP_DOWNED_STATE_UP && g[0].life == 8);   /* the rule's 12, and no more than the heart containers hold */
    CHECK(g[0].now >= pressed + 3 * S && g[0].now <= pressed + 3 * S + 500000);              /* three seconds of hold, and the link's turn */
    hit(&g[0], 20);
    CHECK(g[0].life == 8);   /* the mercy: nothing is taken for two seconds */
    frames(g, 2, 500000);
    CHECK(coop_downed_roster_state_of(&g[1].room.roster, 1) == COOP_DOWNED_STATE_UP);
    CHECK(g[0].out.pad == COOP_DOWNED_PADMODE_GAME && g[1].out.pad == COOP_DOWNED_PADMODE_GAME);   /* nobody lies near: A is the game's again */
    g[1].in.button = 0;
    frames(g, 2, 3 * S);   /* past the mercy */
    hit(&g[0], 20);
    CHECK(g[0].life == COOP_DOWNED_LIFE);   /* down again */
}

/* A bleeds out far from B and watches B; B fights; the fight ends and A is moved beside B and is up */
static void spectate_pair(void) {
    current_case = "spectate-pair";
    CoopRules rr = rules_of(1, 10, 30, 1, 12);
    Game g[2];
    game_init(&g[0], 1, &rr), game_init(&g[1], 2, &rr);
    member(&g[0], 2, 20), member(&g[1], 1, 0);
    g[1].in.enemy_near = 1;
    frames(g, 2, S);
    hit(&g[0], 20);
    frames(g, 2, 300000);
    const uint64_t down_at = g[0].now;
    while (coop_downed_now(&g[0].room.machine) == COOP_DOWNED_STATE_DOWNED && g[0].now < down_at + 15 * S) frames(g, 2, FRAME);
    CHECK(coop_downed_now(&g[0].room.machine) == COOP_DOWNED_STATE_SPECTATING && g[0].out.pad == COOP_DOWNED_PADMODE_SPECTATOR);
    CHECK(g[0].out.frame.watching == 2 && g[0].out.camera_calls == 1 && g[0].out.camera_watching == 2 && g[0].out.camera_here && g[0].out.camera_offset[0] == 20.0f);
    CHECK(g[0].life == COOP_DOWNED_LIFE);
    frames(g, 2, 200000);
    CHECK(coop_downed_roster_state_of(&g[1].room.roster, 1) == COOP_DOWNED_STATE_SPECTATING);
    frames(g, 2, 10 * S);
    CHECK(coop_downed_now(&g[0].room.machine) == COOP_DOWNED_STATE_SPECTATING);   /* B's fight goes on: told every two seconds */
    g[1].in.enemy_near = 0;
    uint8_t asked = 0;
    const uint64_t quiet_at = g[0].now;
    while (!asked && g[0].now < quiet_at + 10 * S) {
        frames(g, 2, FRAME);
        asked = g[0].out.move_beside;
    }
    CHECK(asked == 2 && g[0].now >= quiet_at + 3 * S && g[0].now <= quiet_at + 3 * S + 400000);
    CHECK(coop_downed_now(&g[0].room.machine) == COOP_DOWNED_STATE_SPECTATING);
    g[0].in.moved = COOP_DOWNED_MOVED_DONE;   /* the game moved the Link */
    frames(g, 2, FRAME);
    CHECK(coop_downed_now(&g[0].room.machine) == COOP_DOWNED_STATE_UP && g[0].life == 12 && g[0].out.camera_calls == 1 && g[0].out.camera_watching == 0);
    frames(g, 2, 300000);
    CHECK(coop_downed_roster_state_of(&g[1].room.roster, 1) == COOP_DOWNED_STATE_UP);
    /* an enemy near his own Link: the moves are asked and refused, and he keeps watching */
    frames(g, 2, 3 * S);   /* past the mercy of a respawn */
    hit(&g[0], 20);
    g[0].in.enemy_near = 1;
    g[0].in.move_beside_takes = 0, g[0].in.move_entrance_takes = 0;
    int beside = 0, entrance = 0;
    for (const uint64_t until = g[0].now + 25 * S; g[0].now < until;) {
        frames(g, 2, FRAME);
        beside |= g[0].out.move_beside == 2, entrance |= g[0].out.move_entrance;
    }
    CHECK(beside && entrance && coop_downed_now(&g[0].room.machine) == COOP_DOWNED_STATE_SPECTATING);
    /* the quiet comes: the game refuses the move beside at once and the entrance too: he is up where he lies, with nothing near him */
    g[0].in.enemy_near = 0;
    for (const uint64_t until = g[0].now + 5 * S; coop_downed_now(&g[0].room.machine) == COOP_DOWNED_STATE_SPECTATING && g[0].now < until;) frames(g, 2, FRAME);
    CHECK(coop_downed_now(&g[0].room.machine) == COOP_DOWNED_STATE_UP && g[0].life == COOP_DOWNED_RESPAWN_LIFE);
}

/* joined: a state that is not up is told again; up is no news */
static void joined_case(void) {
    current_case = "joined";
    CoopRules rr = rules_of(1, 45, 30, 0, 12);
    Game g;
    game_init(&g, 1, &rr);
    member(&g, 2, 20);
    step(&g);
    coop_downed_room_joined(&g.room);
    CoopDownedRoomOut o = step(&g);
    CHECK(!sent(&o, COOP_DOWNED_MSG_STATUS, 0));
    hit(&g, 20);
    step(&g);
    coop_downed_room_joined(&g.room);
    o = step(&g);
    CHECK(sent(&o, COOP_DOWNED_MSG_STATUS, 0));
    o = step(&g);
    CHECK(!sent(&o, COOP_DOWNED_MSG_STATUS, 0));
}

/* who stands for the guard: what the game shows of the others and what they said */
static void team_case(void) {
    current_case = "team";
    CoopRules rr = rules_of(1, 45, 30, 1, 12);
    CHECK(guard_with(&rr, 1, 0, 0, 0) == COOP_DOWNED_GUARD_LAST_STAND);
    CHECK(guard_with(&rr, 0, 0, 0, 0) == COOP_DOWNED_GUARD_OFF);                  /* on the title screen or gone: nobody stands */
    CHECK(guard_with(&rr, 0, 1, 0, 0) == COOP_DOWNED_GUARD_LAST_STAND);           /* passing a door stands */
    CHECK(guard_with(&rr, 0, 1, 119 * S, 0) == COOP_DOWNED_GUARD_LAST_STAND);
    CHECK(guard_with(&rr, 0, 1, 130 * S, 0) == COOP_DOWNED_GUARD_OFF);            /* a load that does not end does not */
    CHECK(guard_with(&rr, 1, 1, 130 * S, 0) == COOP_DOWNED_GUARD_LAST_STAND);     /* in a map, the load is nothing */
    CHECK(guard_with(&rr, 1, 0, 0, COOP_DOWNED_STATE_DOWNED) == COOP_DOWNED_GUARD_OFF);
    CHECK(guard_with(&rr, 1, 0, 0, COOP_DOWNED_STATE_SPECTATING) == COOP_DOWNED_GUARD_OFF);
    CHECK(guard_with(&rr, 1, 0, 0, COOP_DOWNED_STATE_OUT) == COOP_DOWNED_GUARD_OFF);
    {   /* a member numbered as we are is nobody who stands */
        Game g;
        game_init(&g, 1, &rr);
        member(&g, 1, 5);
        CHECK(step(&g).frame.guard == COOP_DOWNED_GUARD_OFF);
    }
}

/* watching: the nearest in our map first, a press of A for the next by number, the camera told where he stands from us, and no place to follow */
static void watch_case(void) {
    current_case = "watch";
    CoopRules rr = rules_of(1, 10, 30, 1, 12);
    Game g;
    game_init(&g, 1, &rr);
    g.in.position[0] = 8;
    member(&g, 2, 5), member(&g, 3, 9);
    for (int i = 0; i < 20; i++) step(&g);
    hit(&g, 20);
    for (const uint64_t until = g.now + 15 * S; g.now < until && coop_downed_now(&g.room.machine) != COOP_DOWNED_STATE_SPECTATING;) step(&g);
    CoopDownedRoomOut o = step(&g);
    CHECK(o.frame.state == COOP_DOWNED_STATE_SPECTATING && o.frame.watching == 3);   /* 1 m against 3 m */
    CHECK(o.camera_here && o.camera_watching == 3 && o.camera_offset[0] == 1.0f);
    g.in.button = 1;
    o = step(&g);
    CHECK(o.frame.watching == 2 && o.camera_offset[0] == -3.0f);                      /* the next by number, round again */
    o = step(&g);
    CHECK(o.frame.watching == 2);                                                       /* held: once */
    g.in.button = 0;
    step(&g);
    g.in.button = 1;
    o = step(&g);
    CHECK(o.frame.watching == 3);
    g.in.button = 0;
    g.mem[1].has_position = 0;                                                          /* member 3 is the one watched; its place is not known */
    o = step(&g);
    CHECK(o.frame.watching == 3 && !o.camera_here);
}

/* a life the game took: out; a Link that is gone for twenty seconds (the game over screen, a reload): up again, with the next save's life */
static void gone_case(void) {
    current_case = "gone";
    CoopRules rr = rules_of(1, 45, 30, 0, 12);
    Game g;
    game_init(&g, 1, &rr);
    member(&g, 2, 5);
    for (int i = 0; i < 20; i++) step(&g);
    hit(&g, 20);
    step(&g);
    CHECK(coop_downed_now(&g.room.machine) == COOP_DOWNED_STATE_DOWNED);
    g.life = 0;                                                                         /* the game took the life anyway: its death runs */
    CoopDownedRoomOut o = step(&g);
    CHECK(o.frame.state == COOP_DOWNED_STATE_OUT);
    Game h;
    game_init(&h, 1, &rr);
    member(&h, 2, 5);
    for (int i = 0; i < 20; i++) step(&h);
    hit(&h, 20);
    step(&h);
    h.in.has_life = 0;                                                                  /* a load, the game over screen */
    for (const uint64_t until = h.now + 15 * S; h.now < until;) step(&h);
    CHECK(coop_downed_now(&h.room.machine) == COOP_DOWNED_STATE_DOWNED);
    for (const uint64_t until = h.now + 10 * S; h.now < until;) step(&h);
    CHECK(coop_downed_now(&h.room.machine) == COOP_DOWNED_STATE_UP);
}

/* a reset forgets all: what the roster, the machine, the reviver, the teller and the guard held */
static void reset_case(void) {
    current_case = "reset";
    CoopRules rr = rules_of(1, 45, 30, 1, 12);
    Game g;
    game_init(&g, 2, &rr);
    member(&g, 1, 1), member(&g, 3, 30);
    uint8_t b[8];
    const CoopDownedStatus lying = {0, COOP_DOWNED_STATE_DOWNED, 400, 0, 0};
    const CoopDownedThreat th = {0, 1};
    coop_downed_room_receive(&g.room, 1, b, coop_downed_pack_status(b, sizeof b, &lying), g.now);
    coop_downed_room_receive(&g.room, 3, b, coop_downed_pack_threat(b, sizeof b, &th), g.now);
    g.in.button = 1;
    CoopDownedRoomOut o = step(&g);
    CHECK(o.revive_holding && g.room.reviver.holding && g.room.teller.has_sent && coop_downed_life_guard_get(coop_downed_room_guard(&g.room)) == COOP_DOWNED_GUARD_LAST_STAND);
    CHECK(g.room.self == 2 && g.room.roster.self == 2 && coop_downed_roster_state_of(&g.room.roster, 1) == COOP_DOWNED_STATE_DOWNED);
    coop_downed_room_reset(&g.room);
    CHECK(!g.room.reviver.holding && g.room.reviver.target == 0 && !g.room.teller.has_sent);
    CHECK(coop_downed_life_guard_get(coop_downed_room_guard(&g.room)) == COOP_DOWNED_GUARD_OFF);
    CHECK(g.room.self == 0 && g.room.roster.self == 0 && coop_downed_roster_state_of(&g.room.roster, 1) == COOP_DOWNED_STATE_UP && !coop_downed_roster_enemy_near(&g.room.roster, 3, g.now));
    Game y;
    game_init(&y, 1, &rr);
    member(&y, 2, 5);
    for (int i = 0; i < 20; i++) step(&y);
    hit(&y, 20);
    step(&y);
    CHECK(coop_downed_now(&y.room.machine) == COOP_DOWNED_STATE_DOWNED);
    coop_downed_room_reset(&y.room);
    CHECK(coop_downed_now(&y.room.machine) == COOP_DOWNED_STATE_UP);
}

/* what a member last said of itself, for the room list: its state, the bleed-out time that goes on until a reviver stops it, the ring, the threat */
static void view_case(void) {
    current_case = "view";
    CoopRules rr = rules_of(1, 45, 30, 1, 12);
    Game g;
    game_init(&g, 1, &rr);
    member(&g, 2, 5);
    step(&g);
    CoopDownedView v;
    CHECK(!coop_downed_room_view(&g.room, 2, g.now, &v) && v.state == COOP_DOWNED_STATE_UP && v.left_us == 0 && !v.enemy_near);
    uint8_t b[8];
    const CoopDownedStatus down = {0, COOP_DOWNED_STATE_DOWNED, 450, 0, 0}, working = {0, COOP_DOWNED_STATE_DOWNED, 450, 3, 128};
    const CoopDownedStatus out_s = {0, COOP_DOWNED_STATE_OUT, 0, 0, 0}, spec = {0, COOP_DOWNED_STATE_SPECTATING, 0, 0, 0};
    const uint64_t t = g.now;
    coop_downed_room_receive(&g.room, 2, b, coop_downed_pack_status(b, sizeof b, &down), t);
    CHECK(coop_downed_room_view(&g.room, 2, t, &v) && v.state == COOP_DOWNED_STATE_DOWNED && v.left_us == 45 * S && v.reviver == 0 && v.progress == 0);
    CHECK(coop_downed_room_view(&g.room, 2, t + 10 * S, &v) && v.left_us == 35 * S);   /* the count goes on */
    CHECK(coop_downed_room_view(&g.room, 2, t + 60 * S, &v) && v.left_us == 0);        /* and ends */
    coop_downed_room_receive(&g.room, 2, b, coop_downed_pack_status(b, sizeof b, &working), t);
    CHECK(coop_downed_room_view(&g.room, 2, t + 10 * S, &v) && v.left_us == 45 * S && v.reviver == 3 && v.progress == 128);   /* a reviver stops it */
    coop_downed_room_receive(&g.room, 2, b, coop_downed_pack_status(b, sizeof b, &out_s), t);
    CHECK(coop_downed_room_view(&g.room, 2, t, &v) && v.state == COOP_DOWNED_STATE_OUT && v.left_us == 0 && v.reviver == 0);
    coop_downed_room_receive(&g.room, 2, b, coop_downed_pack_status(b, sizeof b, &spec), t);
    CHECK(coop_downed_room_view(&g.room, 2, t, &v) && v.state == COOP_DOWNED_STATE_SPECTATING);
    const CoopDownedThreat th = {0, 1};
    coop_downed_room_receive(&g.room, 2, b, coop_downed_pack_threat(b, sizeof b, &th), t);
    CHECK(coop_downed_room_view(&g.room, 2, t + S, &v) && v.enemy_near);
    CHECK(coop_downed_room_view(&g.room, 2, t + 7 * S, &v) && !v.enemy_near);          /* not told for six seconds: unknown */
    CHECK(!coop_downed_room_view(&g.room, 3, t, &v) && v.state == COOP_DOWNED_STATE_UP);
}

/* more members than the room holds, and none at all: nothing runs past an array */
static void many_case(void) {
    current_case = "many";
    CoopRules rr = rules_of(1, 45, 30, 1, 12);
    Game g;
    game_init(&g, 1, &rr);
    uint8_t b[8];
    const CoopDownedStatus lying = {0, COOP_DOWNED_STATE_DOWNED, 400, 0, 0};
    for (int i = 0; i < 12; i++) member(&g, 2, 1);
    coop_downed_room_receive(&g.room, 2, b, coop_downed_pack_status(b, sizeof b, &lying), g.now);
    CoopDownedRoomOut o = step(&g);
    CHECK(o.revive_target == 2 && o.frame.state == COOP_DOWNED_STATE_UP);   /* he lies beside us; a dozen of him fit the arrays */
    CoopDownedRoomIn in = g.in;
    in.members = NULL, in.members_n = 3, in.now_us = g.now + FRAME;
    coop_downed_room_frame(&g.room, &in, &o);
    CHECK(o.revive_target == 0 && o.n_send <= COOP_DOWNED_SENDS);
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*fn)(void); } cases[] = {
        {"rules", rules_case}, {"receive", receive_case}, {"frame", frame_case}, {"revive-pair", revive_pair}, {"spectate-pair", spectate_pair}, {"joined", joined_case},
        {"team", team_case}, {"many", many_case}, {"watch", watch_case}, {"gone", gone_case}, {"reset", reset_case}, {"view", view_case},
    };
    int ran = 0;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++)
        if (argc < 2 || !strcmp(argv[1], cases[i].name)) cases[i].fn(), ran++;
    if (!ran) {
        fprintf(stderr, "no case named %s\n", argv[1]);
        return 2;
    }
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("PASS: down but not out, the room's side: rules, messages, frames, two games");
    return 0;
}
