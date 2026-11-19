/* The shared world's layer (host/coop_world.c, compiled as it is with the two engines) between simulated games on a simulated network:
   the room's rule, consent, who may say what, breaks reaching the others once, a game that enters later, and every refusal. No game, no
   socket, no clock of its own. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_world.h"

enum { GAMES = 3, LAG_MS = 40 };
static const uint64_t AREA_X = 0xA0001ull, AREA_Y = 0xA0002ull;
static const uint64_t SESSION0[GAMES + 1] = {0, 101, 202, 303};
static uint64_t SESSION[GAMES + 1] = {0, 101, 202, 303};   /* each game's session: a test that gives a game another one changes it (reset() puts them back) */

typedef struct { int to, from, event; uint64_t due; size_t n; uint8_t bytes[COOP_LEDGER_SET_BYTES]; } Packet;
static Packet *net;
static unsigned net_n, net_cap = 256;
static unsigned events_to[GAMES + 2], datagrams_to[GAMES + 2];
static int net_full;                 /* the session has no room for another event */
static unsigned rng = 20261116;
static uint64_t clock_ms;

static CoopWorld *world[GAMES + 1];
static CoopWorldRoom room[GAMES + 1];
static int present[GAMES + 1];       /* the game is in the room at all */
static int frozen[GAMES + 1];        /* the game is stopped (a stall, a hold): its world is not called, so nothing is listed, sent or taken in; what is pushed to it waits in its ring */
static unsigned difficulty;          /* the rule 51 value every simulated game's room says */
static int drop_damage;              /* the session loses every damage total (a hand-over's state is then the only way a total travels) */
static int no_loss;                  /* the session loses no datagram (a test about what happens to one list, not about losing lists) */

/* what each game's actor walk lists, every 96 ms as the adapter's does: enemy k with its base life (0: not loaded in that game) */
enum { FOES = 70 };
static uint32_t walking[GAMES + 1][FOES];
static int hinted[GAMES + 1];                        /* the enemy whose hand-over this game's walk hints at, -1 for none */
static float hint_mine[GAMES + 1], hint_owner[GAMES + 1];
static uint64_t walk_ms[GAMES + 1];
static unsigned walk_flags[GAMES + 1][FOES];         /* COOP_OBJ_* the walk says of enemy k */
/* the owner's batches each game sent (counted before the session loses any), what they named, the last one's bytes, and how many were sent to each game */
static unsigned batches_sent[GAMES + 2], batch_entries[GAMES + 2], batches_to[GAMES + 2];
static uint8_t last_batch[GAMES + 2][COOP_WORLD_SLOT_BYTES];
static size_t last_batch_n[GAMES + 2];

static unsigned rnd(void) { return rng = rng * 1664525u + 1013904223u; }

static int enqueue(int to, int from, int event, const uint8_t *b, size_t n) {
    if (event && net_full) return 0;
    if (event && drop_damage && coop_ledger_type(b, n) == COOP_LEDGER_DAMAGE) return 1;   /* (queued, then lost) */
    if (!event && !no_loss && rnd() % 100 < 20) return 1;   /* a datagram is lost now and then */
    assert(net_n < net_cap && n <= COOP_LEDGER_SET_BYTES);
    Packet *p = &net[net_n++];
    p->to = to, p->from = from, p->event = event, p->due = clock_ms + 1 + rnd() % LAG_MS, p->n = n;
    memcpy(p->bytes, b, n);
    if (event) events_to[to]++;
    else datagrams_to[to]++;
    return 1;
}
static int sink_datagram(void *user, int member, const uint8_t *b, size_t n) {
    const int from = (int)(intptr_t)user;
    if (n >= 2 && b[0] == COOP_WORLD_VERSION && b[1] == COOP_WORLD_BATCH) {
        CoopWorldBatch m;
        assert(coop_world_batch_parse(b, n, &m));                  /* every batch a game sends is exact */
        batches_sent[from]++, batch_entries[from] += m.n, batches_to[member]++;
        memcpy(last_batch[from], b, n), last_batch_n[from] = n;
    }
    return enqueue(member, from, 0, b, n);
}
static int sink_event(void *user, int member, const uint8_t *b, size_t n) { return enqueue(member, (int)(intptr_t)user, 1, b, n); }

static CoopObjectId pot(uint64_t k) { CoopObjectId id = {0, k}; return id; }
static CoopObjectId foe(unsigned k) { CoopObjectId id = {0, 0x7000u + k}; return id; }   /* a placed enemy: session 0 and the placement hash */

static void set_room(int g, int in, unsigned bits, uint64_t area) {
    present[g] = in;
    CoopWorldRoom *r = &room[g];
    memset(r, 0, sizeof *r);
    r->bits = bits, r->self = g, r->area = area, r->difficulty = difficulty;
    for (int m = 1; m <= GAMES; m++) {
        r->session[m] = SESSION[m];
        if (m != g && present[m] && in) r->accepted |= 1u << m;
    }
}
static void refresh_rooms(void) {   /* who accepts whom follows who is in the room */
    for (int g = 1; g <= GAMES; g++) {
        const unsigned bits = room[g].bits;
        const uint64_t area = room[g].area;
        set_room(g, present[g], bits, area);
    }
}

static void reset(void) {
    if (!net) net = calloc(net_cap, sizeof *net);
    net_n = 0, net_full = 0, clock_ms = 1000, difficulty = 0, drop_damage = 0, no_loss = 0;
    memset(frozen, 0, sizeof frozen);
    memcpy(SESSION, SESSION0, sizeof SESSION);
    memset(events_to, 0, sizeof events_to), memset(datagrams_to, 0, sizeof datagrams_to);
    memset(batches_sent, 0, sizeof batches_sent), memset(batch_entries, 0, sizeof batch_entries), memset(batches_to, 0, sizeof batches_to);
    memset(last_batch_n, 0, sizeof last_batch_n);
    for (int g = 1; g <= GAMES; g++) {
        if (!world[g]) world[g] = calloc(1, sizeof **world);
        const CoopWorldSink s = {sink_datagram, sink_event, NULL, (void *)(intptr_t)g};
        coop_world_init(world[g], &s);
        memset(&room[g], 0, sizeof room[g]);
        present[g] = 0;
        memset(walking[g], 0, sizeof walking[g]), memset(walk_flags[g], 0, sizeof walk_flags[g]), hinted[g] = -1, hint_mine[g] = hint_owner[g] = -1.0f, walk_ms[g] = 0;
    }
}

static void step(unsigned ms) {
    for (unsigned t = 0; t < ms; t += 8) {
        clock_ms += 8;
        for (unsigned i = 0; i < net_n;) {                 /* deliver what is due (in an order the lag makes up) */
            Packet p = net[i];
            if (p.due > clock_ms) { i++; continue; }
            net[i] = net[--net_n];
            if (present[p.to] && present[p.from]) coop_world_push(world[p.to], p.event, p.from, SESSION[p.from], p.bytes, p.n, clock_ms);
        }
        for (int g = 1; g <= GAMES; g++)
            if (present[g] && !frozen[g]) {
                coop_world_room(world[g], &room[g], clock_ms);
                coop_world_frame(world[g], clock_ms);
                if (clock_ms - walk_ms[g] >= 96) {
                    walk_ms[g] = clock_ms;
                    for (unsigned k = 0; k < FOES; k++)
                        if (walking[g][k]) coop_world_enemy_list(world[g], foe(k), walking[g][k], walk_flags[g][k], clock_ms);
                    if (hinted[g] >= 0) coop_world_enemy_hint(world[g], foe((unsigned)hinted[g]), hint_mine[g], hint_owner[g], clock_ms);
                }
            }
    }
}

static void join_all(unsigned bits_a, unsigned bits_b, uint64_t area_a, uint64_t area_b) {
    reset();
    present[1] = present[2] = 1;
    set_room(1, 1, bits_a, area_a), set_room(2, 1, bits_b, area_b);
    refresh_rooms();
}

static void join_lossless(unsigned bits_a, unsigned bits_b, uint64_t area_a, uint64_t area_b) {   /* join_all, and the session loses no datagram: a test of what a list says, not of losing lists */
    join_all(bits_a, bits_b, area_a, area_b);
    no_loss = 1;
}

/* ---- the rule */

static void rule(void) {
    CoopRules r;
    memset(&r, 0, sizeof r);
    assert(coop_world_rule_bits(&r) == 0);                        /* no rules at all */
    r.epoch = 1;
    assert(coop_world_rule_bits(&r) == 0);                        /* the rule absent: off, not its default */
    r.features.count = 1, r.features.bytes[0] = COOP_RULE_WORLD, r.features.bytes[1] = 1, r.features.bytes[2] = 0;
    assert(coop_world_rule_bits(&r) == COOP_WORLD_BREAKABLES);
    r.features.bytes[1] = 63;
    assert(coop_world_rule_bits(&r) == COOP_WORLD_SUPPORTED);     /* bits this build does not act on change nothing */
    assert(COOP_WORLD_SUPPORTED == (COOP_WORLD_BREAKABLES | COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES));   /* round 3: bosses are bit 32 */
    r.features.bytes[1] = 2;
    assert(coop_world_rule_bits(&r) == COOP_WORLD_ENEMIES);       /* enemies alone are shared as well since round 2 */
    r.features.bytes[1] = 3;
    assert(coop_world_rule_bits(&r) == (COOP_WORLD_BREAKABLES | COOP_WORLD_ENEMIES));
    r.features.bytes[1] = 32;
    assert(coop_world_rule_bits(&r) == COOP_WORLD_BOSSES);        /* bosses alone: bit 32 is its own bit, so ordinary enemies can be shared before a boss is */
    r.features.bytes[1] = 34;
    assert(coop_world_rule_bits(&r) == (COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES));
    r.features.bytes[1] = 32 | 4 | 8 | 16;
    assert(coop_world_rule_bits(&r) == COOP_WORLD_BOSSES);        /* the bits of a later change beside it are not acted on */
    r.features.bytes[1] = 4;
    assert(coop_world_rule_bits(&r) == 0);                        /* a room that shares only what a later change shares (drops): nothing here */
    r.features.bytes[1] = 0xff, r.features.bytes[2] = 0xff;       /* -1 */
    assert(coop_world_rule_bits(&r) == 0);
    r.features.bytes[0] = COOP_RULE_WORLD + 1, r.features.bytes[1] = 1, r.features.bytes[2] = 0;
    assert(coop_world_rule_bits(&r) == 0);                        /* another rule's value is not this one's */
    r.features.bytes[0] = COOP_RULE_WORLD;
    r.epoch = 0;
    assert(coop_world_rule_bits(&r) == 0);                        /* rules with no epoch are no rules */
    assert(coop_world_rule_bits(NULL) == 0);
    puts("PASS world: the rule is the signed value of rule 48 masked by what this build acts on; absent, negative, another rule's and an epoch-less set are off");
}

/* ---- off, and what off means */

static void off(void) {
    join_all(0, 0, AREA_X, AREA_X);
    step(3000);
    assert(!coop_world_on(world[1], COOP_WORLD_BREAKABLES) && !coop_world_on(world[2], COOP_WORLD_BREAKABLES));
    assert(!coop_world_break(world[1], pot(5), clock_ms));
    assert(!coop_world_push(world[2], 1, 1, SESSION[1], (const uint8_t *)"\x01\x01", 2, clock_ms));
    assert(events_to[2] == 0 && datagrams_to[2] == 0 && datagrams_to[1] == 0);   /* nothing is sent when nothing is shared */
    assert(world[1]->stats.pushed == 0 && world[2]->stats.pushed == 0);
    /* a room that shares, in no area (loading, the title screen): the engines run and nothing is broken or kept */
    join_all(1, 1, 0, 0);
    step(1000);
    assert(!coop_world_on(world[1], COOP_WORLD_BREAKABLES) && !coop_world_break(world[1], pot(5), clock_ms));
    /* a game on its own bit of an unsupported kind only (drops: later changes): no engine */
    join_all(COOP_WORLD_DROPS, COOP_WORLD_DROPS, AREA_X, AREA_X);
    step(500);
    assert(!world[1]->running);
    puts("PASS world: with the rule off, no area or only a kind this build does not act on, nothing runs, nothing is sent and nothing is broken");
}

/* ---- breaks */

static void breaks_cross(void) {
    join_all(1, 1, AREA_X, AREA_X);
    step(3000);
    assert(coop_world_in_area(world[1]) == (1u << 2) && coop_world_in_area(world[2]) == (1u << 1));   /* PRESENT told each who is in its area */
    assert(coop_world_players(world[1]) == 2 && coop_world_players(world[2]) == 2);
    assert(coop_world_on(world[1], COOP_WORLD_BREAKABLES));
    assert(coop_world_break(world[1], pot(7), clock_ms) == 1);
    assert(coop_world_break(world[1], pot(7), clock_ms) == 0);                      /* once */
    assert(!coop_world_room_broke(world[1], pot(7)));                               /* this game's own: it keeps what it did itself */
    step(400);
    assert(coop_world_room_broke(world[2], pot(7)));                                /* the room broke it for B */
    assert(!coop_world_room_broke(world[2], pot(8)));                               /* and nothing else */
    assert(coop_world_break(world[2], pot(7), clock_ms) == 0 && coop_world_room_broke(world[2], pot(7)));   /* B seeing it break is not B's own break */
    assert(coop_world_break(world[2], pot(8), clock_ms) == 1);
    step(400);
    assert(coop_world_room_broke(world[1], pot(8)) && !coop_world_room_broke(world[2], pot(8)));
    for (uint64_t k = 100; k < 140; k++) assert(coop_world_break(world[1], pot(k), clock_ms));   /* 40 at once: DELTAs of 16, the session queues few events */
    step(2000);
    unsigned heard = 0;
    for (uint64_t k = 100; k < 140; k++) heard += coop_world_room_broke(world[2], pot(k)) != 0;
    assert(heard == 40);
    step(20000);                                                                    /* the periodic comparison finds nothing to repair and re-applies nothing of A's own */
    assert(!coop_world_room_broke(world[1], pot(7)) && !coop_world_room_broke(world[1], pot(100)));
    puts("PASS world: a break reaches the other game once, is never applied back to the game that made it, and 40 at once all arrive");
}

static void queue_full(void) {
    join_all(1, 1, AREA_X, AREA_X);
    step(1000);                                      /* (PRESENT known; well before the periodic comparison, which would repair a lost break after 5 s) */
    net_full = 1;
    for (uint64_t k = 200; k < 210; k++) assert(coop_world_break(world[1], pot(k), clock_ms));
    step(300);
    assert(!coop_world_room_broke(world[2], pot(205)));                             /* the session had no room: nothing arrived */
    net_full = 0;
    step(300);
    for (uint64_t k = 200; k < 210; k++) assert(coop_world_room_broke(world[2], pot(k)));   /* the break waits for room and goes out */
    puts("PASS world: a break the session had no room for goes out when it has");
}

static void loss_everywhere(void) {
    join_all(1, 1, AREA_X, AREA_X);
    step(3000);
    for (unsigned round = 0; round < 6; round++) {
        for (unsigned k = 0; k < 20; k++) coop_world_break(world[1 + round % 2], pot(1000 + round * 20 + k), clock_ms);
        step(300 + rnd() % 400);
    }
    step(30000);
    for (unsigned i = 0; i < 120; i++) {
        const int by = 1 + (i / 20) % 2, other = 3 - by;
        assert(coop_world_room_broke(world[other], pot(1000 + i)) && !coop_world_room_broke(world[by], pot(1000 + i)));
    }
    puts("PASS world: 120 breaks made by both games over a network that loses datagrams and lags every message agree once it drains");
}

/* ---- a game that enters later */

static void late_joiner(void) {
    join_all(1, 1, AREA_X, AREA_X);
    present[3] = 1;
    set_room(3, 1, 1, AREA_Y);                       /* C is in another area */
    refresh_rooms();
    step(3000);
    for (uint64_t k = 300; k < 330; k++) coop_world_break(world[1], pot(k), clock_ms);
    step(1000);
    assert(events_to[3] == 0);                       /* an area C is not in: C is told nothing of it */
    assert(!coop_world_room_broke(world[3], pot(300)));
    room[3].area = AREA_X;                           /* C walks in */
    step(4000);
    for (uint64_t k = 300; k < 330; k++) assert(coop_world_room_broke(world[3], pot(k)));
    assert(coop_world_in_area(world[3]) == ((1u << 1) | (1u << 2)));
    /* and C leaves and comes back: the areas it left are kept, so it holds the set at once */
    room[3].area = AREA_Y;
    step(300);
    room[3].area = AREA_X;
    step(100);
    assert(coop_world_room_broke(world[3], pot(300)) && coop_world_room_broke(world[3], pot(329)));
    puts("PASS world: a game in another area is told nothing; one that walks into the area is given the whole set, and keeps it when it leaves and comes back");
}

static void rule_comes_on_later(void) {
    join_all(1, 0, AREA_X, AREA_X);                  /* B has the room's rule off (or opted out) */
    step(3000);
    coop_world_break(world[1], pot(400), clock_ms);
    step(1000);
    assert(!coop_world_room_broke(world[2], pot(400)) && world[2]->stats.pushed == 0);
    room[2].bits = 1;                                /* B switches it on: it asks as a newcomer does */
    step(4000);
    assert(coop_world_room_broke(world[2], pot(400)));
    room[2].bits = 0;                                /* and off again: it forgets everything it kept */
    step(100);
    assert(!world[2]->running && !coop_world_room_broke(world[2], pot(400)));
    puts("PASS world: a game that switches the shared world on is caught up like a newcomer, and one that switches it off keeps nothing");
}

/* ---- consent and what a peer may say */

static void consent(void) {
    join_all(1, 1, AREA_X, AREA_X);
    step(3000);
    room[2].accepted = 0;                            /* B does not accept A (or has revoked it) */
    step(100);
    coop_world_break(world[1], pot(500), clock_ms);
    step(1500);
    assert(!coop_world_room_broke(world[2], pot(500)));
    assert(coop_world_players(world[2]) == 1);        /* and counts nobody in its area */
    room[2].accepted = 1u << 1;                      /* accepted again: it asks and catches up */
    step(4000);
    assert(coop_world_room_broke(world[2], pot(500)));
    puts("PASS world: a member the game does not accept is neither heard nor counted, and a member accepted later is caught up");
}

static void members_not_accepted_get_nothing(void) {
    join_all(1, 1, AREA_X, AREA_X);
    present[3] = 1;
    set_room(3, 1, 1, AREA_X);
    refresh_rooms();
    room[1].accepted = 1u << 2;                      /* A has accepted B, not C */
    room[2].accepted = 1u << 1;
    room[3].accepted = (1u << 1) | (1u << 2);
    step(4000);
    coop_world_break(world[1], pot(600), clock_ms);
    step(1500);
    assert(datagrams_to[3] == 0 && events_to[3] == 0);   /* A sends nothing, PRESENT included, to a member it did not accept */
    assert(!coop_world_room_broke(world[3], pot(600)) && coop_world_room_broke(world[2], pot(600)));
    puts("PASS world: a member this game has not accepted is sent nothing, PRESENT included, and takes nothing");
}

/* game 1 with member 3 accepted but never running here: only what the test pushes speaks for it */
static void with_silent_member_3(void) {
    join_all(1, 1, AREA_X, AREA_X);
    room[1].accepted = (1u << 2) | (1u << 3);
    step(3000);
}
static size_t delta_of(uint8_t *b, size_t cap, uint64_t area, int kind, uint64_t key, uint32_t value) {
    CoopLedgerDeltaMsg d;
    memset(&d, 0, sizeof d);
    d.area = area, d.kind = (uint8_t)kind, d.n = 1, d.e[0].id = pot(key), d.e[0].value = value;
    return coop_ledger_delta_pack(b, cap, &d);
}
static size_t present_of(uint8_t *b, size_t cap, uint32_t seq, uint64_t area) {
    CoopOwnerPresent p;
    memset(&p, 0, sizeof p);
    p.seq = seq, p.area = area;
    return coop_owner_present_pack(b, cap, &p);
}

static void refusals(void) {
    with_silent_member_3();
    uint8_t b[400];
    const size_t len = delta_of(b, sizeof b, AREA_X, COOP_LEDGER_BREAK, 700, 1);
    assert(len);
    const uint32_t refused0 = world[1]->stats.refused;
    assert(!coop_world_push(world[1], 1, 3, SESSION[3] + 1, b, len, clock_ms));        /* another session than the roster's */
    assert(!coop_world_push(world[1], 1, 4, 404, b, len, clock_ms));                   /* a member not on the roster */
    assert(!coop_world_push(world[1], 1, 1, SESSION[1], b, len, clock_ms));            /* this game's own id */
    assert(!coop_world_push(world[1], 1, 2, SESSION[2], (const uint8_t *)"\xff\xff\xff", 3, clock_ms));   /* not an engine's message */
    assert(!coop_world_push(world[1], 1, 2, SESSION[2], NULL, 0, clock_ms));
    assert(world[1]->stats.refused == refused0 + 5);
    step(200);
    assert(!coop_world_room_broke(world[1], pot(700)));
    room[1].accepted = 1u << 2;                                                        /* member 3 is not accepted (any more) */
    step(50);
    assert(!coop_world_push(world[1], 1, 3, SESSION[3], b, len, clock_ms));
    puts("PASS world: a made-up session, a stranger, this game's own id, noise, a member not accepted: refused and counted, nothing applied");
}

static void waits_for_present(void) {
    with_silent_member_3();
    uint8_t b[400], pb[64];
    size_t len = delta_of(b, sizeof b, AREA_X, COOP_LEDGER_BREAK, 710, 1);
    assert(coop_world_push(world[1], 1, 3, SESSION[3], b, len, clock_ms));     /* a DELTA from a member that has not said which area it is in */
    step(200);
    assert(!coop_world_room_broke(world[1], pot(710)) && world[1]->stats.waited == 1);
    const size_t pl = present_of(pb, sizeof pb, 1, AREA_X);
    assert(pl && coop_world_push(world[1], 0, 3, SESSION[3], pb, pl, clock_ms));
    step(200);
    assert(coop_world_room_broke(world[1], pot(710)));                        /* the PRESENT came: the waiting DELTA goes in */
    /* one that is never followed by its PRESENT expires, and the periodic comparison repairs it later */
    len = delta_of(b, sizeof b, AREA_X, COOP_LEDGER_BREAK, 711, 1);
    with_silent_member_3();
    assert(coop_world_push(world[1], 1, 3, SESSION[3], b, len, clock_ms));
    step(COOP_WORLD_WAIT_MS + 200);
    assert(!coop_world_room_broke(world[1], pot(711)) && world[1]->stats.expired == 1 && world[1]->stats.waited == 1);
    puts("PASS world: a DELTA from a member that has not said where it is waits for its PRESENT and is dropped after 3 s");
}

static void other_area_and_kinds(void) {
    with_silent_member_3();
    room[1].area = AREA_Y;                           /* this game passes through area Y, whose set it keeps, and comes back to X */
    step(50);
    room[1].area = AREA_X;
    step(50);
    uint8_t b[400], pb[64];
    const size_t pl = present_of(pb, sizeof pb, 1, AREA_X);
    assert(coop_world_push(world[1], 0, 3, SESSION[3], pb, pl, clock_ms));
    step(50);
    size_t len = delta_of(b, sizeof b, AREA_Y, COOP_LEDGER_BREAK, 720, 1);     /* a break in an area this game is not in now */
    assert(coop_world_push(world[1], 1, 3, SESSION[3], b, len, clock_ms));
    step(200);
    assert(!coop_world_room_broke(world[1], pot(720)));
    room[1].area = AREA_Y;                           /* and when it goes back to Y it was never told that pot broke */
    step(50);
    assert(!coop_world_room_broke(world[1], pot(720)) && !coop_ledger_broken(&world[1]->ledger, pot(720)));
    room[1].area = AREA_X;
    step(50);
    len = delta_of(b, sizeof b, AREA_X, COOP_LEDGER_KILL, 721, 1);             /* a kill when only breakables are shared */
    const uint32_t r1 = world[1]->stats.refused;
    assert(coop_world_push(world[1], 1, 3, SESSION[3], b, len, clock_ms));
    step(200);
    assert(world[1]->stats.refused == r1 + 1 && coop_ledger_killed(&world[1]->ledger, pot(721)) == 0);
    CoopLedgerDamageMsg dm;                                                    /* a damage total when no enemy is shared */
    memset(&dm, 0, sizeof dm);
    dm.area = AREA_X, dm.id = pot(722), dm.gen = 1, dm.n = 1, dm.e[0].session = SESSION[3], dm.e[0].total = 3;
    len = coop_ledger_damage_pack(b, sizeof b, &dm);
    assert(len && coop_world_push(world[1], 1, 3, SESSION[3], b, len, clock_ms));
    step(200);
    assert(world[1]->stats.refused == r1 + 2 && coop_ledger_total(&world[1]->ledger, pot(722)) == 0);
    puts("PASS world: a break for another area, a kill and a damage total in a breakables-only room change nothing");
}

static void flood(void) {
    join_all(1, 1, AREA_X, AREA_X);
    step(3000);
    CoopOwnerPresent p;
    uint8_t pb[64], b[400];
    memset(&p, 0, sizeof p);
    p.seq = 50, p.area = AREA_X;
    room[1].accepted |= 1u << 3, room[1].session[3] = SESSION[3];
    step(30);
    const size_t pl = coop_owner_present_pack(pb, sizeof pb, &p);
    assert(coop_world_push(world[1], 0, 3, SESSION[3], pb, pl, clock_ms));
    step(30);
    unsigned known = 0;
    for (unsigned m = 0; m < 6; m++) {                      /* 96 breaks in one burst from one session */
        CoopLedgerDeltaMsg d;
        memset(&d, 0, sizeof d);
        d.area = AREA_X, d.kind = COOP_LEDGER_BREAK, d.n = 16;
        for (unsigned i = 0; i < 16; i++) d.e[i].id = pot(5000 + m * 16 + i), d.e[i].value = 1;
        const size_t len = coop_ledger_delta_pack(b, sizeof b, &d);
        assert(len && coop_world_push(world[1], 1, 3, SESSION[3], b, len, clock_ms));
    }
    step(40);
    for (unsigned i = 0; i < 96; i++) known += coop_ledger_broken(&world[1]->ledger, pot(5000 + i));
    assert(known == 32 && world[1]->stats.limited == 4);    /* the burst allowance, not more; the rest is for the periodic comparison */
    puts("PASS world: one session cannot make more than 32 breaks at once, then 8 a second");
}

static void apply_count(void) {
    join_all(1, 1, AREA_X, AREA_X);
    step(1000);
    coop_world_applied(world[1]);
    assert(world[1]->stats.breaks_applied == 1);
    puts("PASS world: applied breaks are counted");
}

/* ---- the room waits for everyone's acceptance: what a game kept stays, and a member that arrives later is given it */

static void holding_keeps_the_set(void) {
    /* A makes the room and accepts it alone, and breaks pots */
    reset();
    present[1] = 1;
    set_room(1, 1, 1, AREA_X);
    step(3000);
    for (uint64_t k = 600; k < 605; k++) assert(coop_world_break(world[1], pot(k), clock_ms) == 1);
    assert(coop_ledger_count(&world[1]->ledger, COOP_LEDGER_BREAK) == 5);
    /* B arrives: the room must be accepted again, so A's consent is gone for now. A waits: nothing runs, is sent or is recorded */
    room[1].bits = 0, room[1].holding = 1;
    step(500);
    assert(!world[1]->running && !coop_world_on(world[1], COOP_WORLD_BREAKABLES));
    assert(coop_world_break(world[1], pot(699), clock_ms) == 0);
    assert(coop_world_push(world[1], 1, 2, SESSION[2], (const uint8_t *)"\1\x13", 2, clock_ms) == 0);
    /* both accept: B is a newcomer, A answers from what it kept */
    present[2] = 1;
    room[1].bits = 1, room[1].holding = 0;
    set_room(2, 1, 1, AREA_X);
    refresh_rooms();
    step(4000);
    for (uint64_t k = 600; k < 605; k++) assert(coop_world_room_broke(world[2], pot(k)));
    assert(!coop_world_room_broke(world[2], pot(699)));
    for (uint64_t k = 600; k < 605; k++) assert(!coop_world_room_broke(world[1], pot(k)));   /* A's own breaks are still not applied back to A */
    assert(coop_world_break(world[1], pot(600), clock_ms) == 0);                              /* and are still known */
    /* waiting before anything ran, with no identity, or again and again, is harmless */
    reset();
    present[1] = 1;
    set_room(1, 1, 0, AREA_X);
    room[1].holding = 1;
    step(100);
    assert(!world[1]->running);
    coop_world_room(world[1], &(CoopWorldRoom){.holding = 1}, clock_ms);
    assert(!world[1]->running);
    /* a running world told to wait without a session of its own forgets (there is nothing to say the kept breaks are this game's room's) */
    reset();
    present[1] = 1;
    set_room(1, 1, 1, AREA_X);
    step(1000);
    assert(world[1]->running);
    coop_world_room(world[1], &(CoopWorldRoom){.self = 1, .holding = 1}, clock_ms);
    assert(!world[1]->running && !world[1]->kept);
    puts("PASS world: while the room waits for its acceptance nothing runs, is sent or recorded, what the game knew stays, and a member that arrives is given it");
}

static void holding_forgets_when_it_should(void) {
    /* the rule goes off for good while A waits: forgotten */
    reset();
    present[1] = 1;
    set_room(1, 1, 1, AREA_X);
    step(3000);
    coop_world_break(world[1], pot(610), clock_ms);
    room[1].bits = 0, room[1].holding = 1;
    step(300);
    room[1].holding = 0;
    step(100);
    assert(!world[1]->running);
    present[2] = 1;
    room[1].bits = 1;
    set_room(2, 1, 1, AREA_X);
    refresh_rooms();
    step(4000);
    assert(!coop_world_room_broke(world[2], pot(610)) && coop_world_break(world[1], pot(610), clock_ms) == 1);   /* nothing was kept: it is new again */
    /* A's own session changes while it waits (it left the room and joined another): forgotten */
    reset();
    present[1] = 1;
    set_room(1, 1, 1, AREA_X);
    step(3000);
    coop_world_break(world[1], pot(620), clock_ms);
    room[1].bits = 0, room[1].holding = 1;
    step(300);
    room[1].bits = 1, room[1].holding = 0;
    present[2] = 1;
    set_room(2, 1, 1, AREA_X);
    refresh_rooms();
    room[1].session[1] = 909;
    step(4000);
    assert(world[1]->running && coop_world_break(world[1], pot(620), clock_ms) == 1);          /* a new world: the old break is not known */
    assert(!coop_world_room_broke(world[2], pot(620)));
    /* A waits under one session, is then told of another (still waiting), and comes back under the first: it forgot at the second */
    reset();
    present[1] = 1;
    set_room(1, 1, 1, AREA_X);
    step(3000);
    coop_world_break(world[1], pot(625), clock_ms);
    room[1].bits = 0, room[1].holding = 1;
    step(100);
    room[1].session[1] = 909;
    step(100);
    room[1].session[1] = SESSION[1], room[1].bits = 1, room[1].holding = 0;
    step(100);
    assert(coop_world_break(world[1], pot(625), clock_ms) == 1);
    /* A's own session changes while it runs, with no waiting between: a new world too */
    reset();
    present[1] = 1;
    set_room(1, 1, 1, AREA_X);
    step(3000);
    coop_world_break(world[1], pot(627), clock_ms);
    room[1].session[1] = 910;
    step(100);
    assert(coop_world_break(world[1], pot(627), clock_ms) == 1);
    /* another member id: forgotten, as before */
    reset();
    present[1] = 1;
    set_room(1, 1, 1, AREA_X);
    step(3000);
    coop_world_break(world[1], pot(630), clock_ms);
    room[1].bits = 0, room[1].holding = 1;
    step(100);
    coop_world_room(world[1], NULL, clock_ms);                                                  /* not played: the layer is told nothing at all */
    room[1].bits = 1, room[1].holding = 0;
    step(100);
    assert(coop_world_break(world[1], pot(630), clock_ms) == 1);
    puts("PASS world: what a waiting game kept is forgotten when the rule goes off, its own session changes or it is told it is not played");
}

/* ---- enemies: one life, one owner and one kill for everyone in the area */

enum { LIFE2 = 2, LIFE4 = 4, BOTH = COOP_WORLD_BREAKABLES | COOP_WORLD_ENEMIES };

static void load(int g, unsigned k, uint32_t base) {   /* this game's walk lists enemy k from now on */
    walking[g][k] = base;
    coop_world_enemy_list(world[g], foe(k), base, 0, clock_ms);
}
static void unload(int g, unsigned k) {                /* the actor is gone from this game's map: the walk says so */
    walking[g][k] = 0;
    coop_world_enemy_unlist(world[g], foe(k), clock_ms);
}
static void load_boss_unready(int g, unsigned k, uint32_t base) {   /* this game's walk lists boss k (the class COOP_OBJ_BOSS) from now on; its game side has not said it is ready */
    walking[g][k] = base, walk_flags[g][k] = COOP_OBJ_BOSS;
    coop_world_enemy_list(world[g], foe(k), base, COOP_OBJ_BOSS, clock_ms);
}
static void load_boss(int g, unsigned k, uint32_t base) {   /* ... and has said it is ready (the walk then lists it without UNREADY) */
    load_boss_unready(g, k, base);
    assert(coop_world_enemy_ready(world[g], foe(k), 1, clock_ms) == 1);
}
static uint32_t hit(int g, unsigned k, uint32_t damage) { return coop_world_enemy_hit(world[g], foe(k), damage, 0, clock_ms); }
static CoopWorldEnemyView view_of(int g, unsigned k) {
    CoopWorldEnemyView v;
    memset(&v, 0, sizeof v);
    assert(coop_world_enemy_view(world[g], foe(k), &v) == 1);
    return v;
}
static int has_view(int g, unsigned k) {
    CoopWorldEnemyView v;
    return coop_world_enemy_view(world[g], foe(k), &v);
}
static int owner_of(int g, unsigned k) { return coop_owner_owner(&world[g]->owner, foe(k), NULL); }
static CoopOwnerObject *object_of(int g, unsigned k) {   /* the owner engine's record of enemy k in game g */
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++)
        if (world[g]->owner.o[i].used && world[g]->owner.o[i].id.key == foe(k).key) return &world[g]->owner.o[i];
    return NULL;
}
static int says_unready(int g, unsigned k, int member) {   /* what game g's owner engine has of member's listing of enemy k */
    const CoopOwnerObject *o = object_of(g, k);
    return o && (o->flags[member] & COOP_OBJ_UNREADY);
}
static uint32_t total_of(int g, unsigned k) { return coop_ledger_total(&world[g]->ledger, foe(k)); }
static uint32_t own_total(int g, unsigned k) { return coop_ledger_player_total(&world[g]->ledger, foe(k), SESSION[g]); }
static int push_to(int g, int from, int event, const uint8_t *b, size_t n) { return coop_world_push(world[g], event, from, SESSION[from], b, n, clock_ms); }
static void leave(int g) {
    present[g] = 0;
    refresh_rooms();
}
static void restart(int g) {   /* a game that left and joined again starts a world of its own */
    const CoopWorldSink s = {sink_datagram, sink_event, NULL, (void *)(intptr_t)g};
    coop_world_init(world[g], &s);
    walk_ms[g] = 0;
}
/* A list (PRESENT) can be lost and is repeated every 2 s: what a scenario needs another game to have heard, it waits for (at most 20 s). */
static void until_players(int g, unsigned n) {
    for (unsigned i = 0; i < 80 && coop_world_players(world[g]) != n; i++) step(250);
    assert(coop_world_players(world[g]) == n);
}
static void until_listing(int g, int member, unsigned k) {   /* game g's election has heard `member` list enemy k, lately */
    for (unsigned i = 0; i < 80; i++) {
        for (unsigned j = 0; j < COOP_OWNER_OBJECTS; j++) {
            const CoopOwnerObject *o = &world[g]->owner.o[j];
            if (o->used && o->id.key == foe(k).key && o->listed_ms[member] && clock_ms - o->listed_ms[member] < 3000) return;
        }
        step(250);
    }
    assert(!"the listing was never heard");
}
static void hold_rooms(unsigned ms) {   /* a member arrives or leaves: every game in the room waits for the room's acceptance */
    for (int g = 1; g <= GAMES; g++)
        if (present[g]) room[g].bits = 0, room[g].holding = 1;
    step(ms);
}
static void accept_rooms(unsigned bits) {
    for (int g = 1; g <= GAMES; g++) room[g].bits = bits;
    refresh_rooms();
}
static size_t damage_of(uint8_t *b, size_t cap, uint64_t area, unsigned k, uint32_t gen, uint64_t session, uint32_t total) {
    CoopLedgerDamageMsg m;
    memset(&m, 0, sizeof m);
    m.area = area, m.id = foe(k), m.gen = gen, m.n = 1, m.e[0].session = session, m.e[0].total = total;
    return coop_ledger_damage_pack(b, cap, &m);
}
static size_t seed_msg_of(uint8_t *b, size_t cap, uint64_t area, unsigned k, uint32_t gen, unsigned pct, uint64_t session, uint32_t total) {   /* a SEED with one player's total */
    CoopLedgerSeedMsg m;
    memset(&m, 0, sizeof m);
    m.area = area, m.id = foe(k), m.gen = gen, m.pct = (uint16_t)pct, m.n = 1, m.e[0].session = session, m.e[0].total = total;
    return coop_ledger_seed_msg_pack(b, cap, &m);
}
static size_t kill_of(uint8_t *b, size_t cap, uint64_t area, unsigned k, uint32_t gen) { return delta_of(b, cap, area, COOP_LEDGER_KILL, 0x7000u + k, gen); }
static size_t ask_of(uint8_t *b, size_t cap, unsigned k, uint32_t epoch) {
    const CoopOwnerCtl c = {COOP_OWNER_ASK, AREA_X, foe(k), epoch, 0};
    return coop_owner_ctl_pack(b, cap, &c);
}

static void enemy_numbers(void) {
    static const unsigned on[10] = {100, 100, 140, 180, 220, 260, 300, 340, 380, 400};   /* for 0, 1, 2 ... 9 players */
    for (unsigned n = 0; n < 10; n++) {
        assert(coop_world_life_pct(COOP_DIFFICULTY_AUTO, n) == on[n]);
        assert(coop_world_life_pct(COOP_DIFFICULTY_OFF, n) == 100 && coop_world_life_pct(2, n) == 100);   /* no value but 1 is on */
    }
    assert(coop_world_life_pct(COOP_DIFFICULTY_AUTO, 64) == 400 && coop_world_life_pct(COOP_DIFFICULTY_AUTO, 0xFFFFFFFFu) == 400);
    assert(coop_world_scaled_damage(2, 140) == 142 && coop_world_scaled_damage(1, 400) == 25 && coop_world_scaled_damage(1, 100) == 100);
    assert(coop_world_scaled_damage(3, 180) == 166 && coop_world_scaled_damage(2, 100) == 200);
    assert(coop_world_scaled_damage(0, 140) == 0 && coop_world_scaled_damage(0, 100) == 0);
    for (unsigned pct = 100; pct <= 400; pct++) assert(coop_world_scaled_damage(1, pct) >= 25);
    assert(coop_world_scaled_damage(1, 1000000) == 1);                               /* a hit is never rounded away */
    assert(coop_world_scaled_damage(5, 0) == 500);                                   /* (a percentage of 0 is no percentage: 100) */
    assert(coop_world_scaled_damage(1u << 20, 100) == (1u << 20) * 100u);            /* no overflow */
    assert(coop_world_scaled_damage(1u << 20, 140) == (uint32_t)((uint64_t)(1u << 20) * 10000u / 140u));
    assert(coop_world_scaled_damage(0xFFFFFFFFu, 100) == 0xFFFFFFFFu);               /* saturates */
    CoopRules r;
    memset(&r, 0, sizeof r);
    assert(coop_world_difficulty(&r) == COOP_DIFFICULTY_OFF);                        /* no rules at all */
    r.epoch = 1;
    assert(coop_world_difficulty(&r) == COOP_DIFFICULTY_OFF);                        /* absent: off, not its default */
    r.features.count = 1, r.features.bytes[0] = COOP_RULE_DIFFICULTY, r.features.bytes[1] = 1, r.features.bytes[2] = 0;
    assert(coop_world_difficulty(&r) == COOP_DIFFICULTY_AUTO);
    r.features.bytes[1] = 0;
    assert(coop_world_difficulty(&r) == COOP_DIFFICULTY_OFF);
    r.features.bytes[1] = 2;
    assert(coop_world_difficulty(&r) == COOP_DIFFICULTY_OFF);                        /* no value but 1 is on */
    r.features.bytes[1] = 0xff, r.features.bytes[2] = 0xff;                          /* -1 */
    assert(coop_world_difficulty(&r) == COOP_DIFFICULTY_OFF);
    r.features.bytes[1] = 1, r.features.bytes[2] = 1;                                /* 257 */
    assert(coop_world_difficulty(&r) == COOP_DIFFICULTY_OFF);
    r.features.bytes[1] = 1, r.features.bytes[2] = 0;
    r.features.bytes[0] = COOP_RULE_DIFFICULTY - 1;
    assert(coop_world_difficulty(&r) == COOP_DIFFICULTY_OFF);                        /* another rule's value is not this one's */
    r.features.bytes[0] = COOP_RULE_WORLD;
    assert(coop_world_difficulty(&r) == COOP_DIFFICULTY_OFF);
    r.features.count = 2, r.features.bytes[0] = COOP_RULE_WORLD, r.features.bytes[1] = 3, r.features.bytes[2] = 0;
    r.features.bytes[3] = COOP_RULE_DIFFICULTY, r.features.bytes[4] = 1, r.features.bytes[5] = 0;
    assert(coop_world_difficulty(&r) == COOP_DIFFICULTY_AUTO && coop_world_rule_bits(&r) == BOTH);   /* both rules signed together */
    r.features.count = COOP_FEATURE_MAX + 1;
    assert(coop_world_difficulty(&r) == COOP_DIFFICULTY_OFF);
    r.features.count = 2, r.epoch = 0;
    assert(coop_world_difficulty(&r) == COOP_DIFFICULTY_OFF);                        /* rules with no epoch are no rules */
    assert(coop_world_difficulty(NULL) == COOP_DIFFICULTY_OFF);
    puts("PASS world enemies: the life percentage table (1 to 9 players, cap 400), a hit is scaled to at least 1 without overflow, and rule 51 is on only as 1 in a signed set");
}

/* The damage the local Link takes (rule 52): the percentage table, the carry and the rule's reading */
static void damage_numbers(void) {
    static const unsigned plain[9] = {100, 100, 120, 140, 160, 180, 200, 200, 200}, boss[9] = {100, 100, 120, 140, 160, 180, 200, 220, 240};   /* members 0 to 8 */
    for (unsigned n = 0; n <= 8; n++) {
        assert(coop_world_damage_pct(1, n, 0) == plain[n] && coop_world_damage_pct(1, n, 1) == boss[n]);
        assert(coop_world_damage_pct(0, n, 0) == 100 && coop_world_damage_pct(0, n, 1) == 100);          /* the rule off: nothing */
    }
    assert(coop_world_damage_pct(1, 64, 0) == COOP_WORLD_DAMAGE_PCT_MAX && coop_world_damage_pct(1, 0xFFFFFFFFu, 1) == COOP_WORLD_BOSS_DAMAGE_PCT_MAX);
    assert(COOP_WORLD_DAMAGE_PER_PLAYER_PCT == 20 && COOP_WORLD_DAMAGE_PCT_MAX == 200 && COOP_WORLD_BOSS_DAMAGE_PCT_MAX == 240);
    uint32_t carry = 0, total = 0, rest;
    for (unsigned i = 0; i < 5; i++) total += coop_world_damage_scaled(1, 120, carry, &carry);          /* 1, 1, 1, 1, 2 */
    assert(total == 6 && carry == 0);
    for (unsigned pct = 100; pct <= 240; pct += 20) {                                                  /* over a fight the points taken are exactly floor(points x pct / 100) */
        carry = 0, total = 0;
        for (unsigned k = 1; k <= 100; k++) {
            total += coop_world_damage_scaled(1, pct, carry, &carry);
            assert(total == k * pct / 100 && carry == (k * pct) % 100);
        }
    }
    carry = 0, total = 0;
    for (unsigned k = 1; k <= 60; k++) {                                                               /* hits of 3 at 140% */
        total += coop_world_damage_scaled(3, 140, carry, &carry);
        assert(total == k * 3 * 140 / 100 && carry == (k * 3 * 140) % 100);
    }
    assert(coop_world_damage_scaled(0, 120, 50, &rest) == 0 && rest == 50);                            /* no damage: the carry comes back */
    assert(coop_world_damage_scaled(5, 0, 0, &rest) == 5 && rest == 0);                                /* a percentage of 0 is no percentage: 100 */
    assert(coop_world_damage_scaled(1, 120, 100, &rest) == 1 && rest == 20 && coop_world_damage_scaled(1, 120, 250, &rest) == 1 && rest == 20);   /* a carry that is not below 100 is 0 */
    assert(coop_world_damage_scaled(0xFFFFFFFFu, 200, 0, &rest) == 0xFFFFFFFFu && rest == 0);          /* saturates */
    assert(coop_world_damage_scaled(3, 140, 0, NULL) == 4);
    for (unsigned pct = 100; pct <= 240; pct++)
        for (uint32_t d = 1; d <= 50; d++) assert(coop_world_damage_scaled(d, pct, 0, NULL) >= d);     /* never less than the hit at 100% or more */
    CoopRules r;
    memset(&r, 0, sizeof r);
    assert(coop_world_damage_rule(&r) == 0);                                                           /* no rules at all */
    r.epoch = 1;
    assert(coop_world_damage_rule(&r) == 0);                                                           /* absent: off */
    r.features.count = 1, r.features.bytes[0] = COOP_RULE_DAMAGE, r.features.bytes[1] = 1, r.features.bytes[2] = 0;
    assert(coop_world_damage_rule(&r) == 1);
    r.features.bytes[1] = 0;
    assert(coop_world_damage_rule(&r) == 0);
    r.features.bytes[1] = 2;
    assert(coop_world_damage_rule(&r) == 0);                                                           /* no value but 1 is on */
    r.features.bytes[1] = 0xff, r.features.bytes[2] = 0xff;                                            /* -1 */
    assert(coop_world_damage_rule(&r) == 0);
    r.features.bytes[1] = 1, r.features.bytes[2] = 1;                                                  /* 257 */
    assert(coop_world_damage_rule(&r) == 0);
    r.features.bytes[1] = 1, r.features.bytes[2] = 0;
    r.features.bytes[0] = COOP_RULE_DAMAGE - 1;
    assert(coop_world_damage_rule(&r) == 0);                                                           /* another rule's value is not this one's */
    r.features.bytes[0] = COOP_RULE_DIFFICULTY;
    assert(coop_world_damage_rule(&r) == 0 && coop_world_difficulty(&r) == COOP_DIFFICULTY_AUTO);      /* (rule 51 is the life's: the two are read apart) */
    r.features.count = 2, r.features.bytes[0] = COOP_RULE_DIFFICULTY, r.features.bytes[3] = COOP_RULE_DAMAGE, r.features.bytes[4] = 1, r.features.bytes[5] = 0;
    assert(coop_world_damage_rule(&r) == 1 && coop_world_difficulty(&r) == COOP_DIFFICULTY_AUTO);      /* both signed together */
    r.features.count = COOP_FEATURE_MAX + 1;
    assert(coop_world_damage_rule(&r) == 0);
    r.features.count = 2, r.epoch = 0;
    assert(coop_world_damage_rule(&r) == 0);                                                           /* rules with no epoch are no rules */
    assert(coop_world_damage_rule(NULL) == 0);
    puts("PASS world damage: the damage percentage table (1 to 9 members, 200 and a boss's 240 at most), the carry makes the points taken exactly floor(points x pct / 100), and rule 52 is on only as 1 in a signed set");
}

static void enemies_off(void) {
    CoopWorldEnemyView v;
    uint8_t b[400];
    /* a room that shares only breakables: no enemy is listed, hit, killed, viewed or told */
    join_all(COOP_WORLD_BREAKABLES, COOP_WORLD_BREAKABLES, AREA_X, AREA_X);
    step(3000);
    assert(world[1]->running && !coop_world_on(world[1], COOP_WORLD_ENEMIES));
    assert(coop_world_enemy_list(world[1], foe(0), LIFE2, 0, clock_ms) == 0);
    assert(coop_world_enemy_hit(world[1], foe(0), 1, 0, clock_ms) == 0 && coop_world_enemy_kill(world[1], foe(0), clock_ms) == 0);
    assert(coop_world_enemy_view(world[1], foe(0), &v) == 0 && coop_world_room_killed(world[1], foe(0)) == 0);
    assert(coop_world_enemy_hint(world[1], foe(0), 1.0f, 90.0f, clock_ms) == 0);
    coop_world_enemy_unlist(world[1], foe(0), clock_ms);
    assert(world[1]->stats.enemy_hits == 0 && world[1]->stats.kills_sent == 0 && total_of(1, 0) == 0);
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++) assert(!world[1]->owner.o[i].used);   /* the election was told of nothing */
    assert(batches_sent[1] == 0 && batches_sent[2] == 0);                                      /* and no batch is sent when enemies are not shared */
    /* what a peer says about an enemy is refused: the room does not share them */
    const uint32_t r0 = world[1]->stats.refused;
    size_t n = damage_of(b, sizeof b, AREA_X, 0, 1, SESSION[2], 100);
    assert(n && push_to(1, 2, 1, b, n));
    n = kill_of(b, sizeof b, AREA_X, 0, 1);
    assert(n && push_to(1, 2, 1, b, n));
    step(200);
    assert(world[1]->stats.refused == r0 + 2 && total_of(1, 0) == 0 && coop_ledger_killed(&world[1]->ledger, foe(0)) == 0);
    /* the rule off: nothing runs, and every call is harmless */
    join_all(0, 0, AREA_X, AREA_X);
    step(500);
    assert(!world[1]->running);
    assert(!coop_world_enemy_list(world[1], foe(0), LIFE2, 0, clock_ms) && !coop_world_enemy_hit(world[1], foe(0), 1, 0, clock_ms) &&
           !coop_world_enemy_kill(world[1], foe(0), clock_ms) && !coop_world_enemy_view(world[1], foe(0), &v) && !coop_world_room_killed(world[1], foe(0)) &&
           !coop_world_enemy_hint(world[1], foe(0), 1.0f, 90.0f, clock_ms));
    coop_world_enemy_unlist(world[1], foe(0), clock_ms);
    /* enemies shared but this game is in no area (loading, the title screen) */
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, 0, 0);
    step(500);
    assert(!coop_world_on(world[1], COOP_WORLD_ENEMIES) && !coop_world_enemy_list(world[1], foe(0), LIFE2, 0, clock_ms));
    /* a room that shares only enemies shares no breaks */
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    step(3000);
    assert(coop_world_on(world[1], COOP_WORLD_ENEMIES) && !coop_world_on(world[1], COOP_WORLD_BREAKABLES));
    assert(coop_world_enemy_list(world[1], foe(0), LIFE2, 0, clock_ms) == 1 && coop_world_break(world[1], pot(5), clock_ms) == 0);
    puts("PASS world enemies: with the enemy bit off, the rule off or no area nothing is listed, hit, killed, told or applied, and enemies alone share no breaks");
}

static void enemy_arguments(void) {
    uint8_t b[400];
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    step(4500);
    const CoopObjectId made = {909, 0x7000}, nokey = {0, 0};
    assert(coop_world_enemy_list(world[1], made, LIFE2, 0, clock_ms) == 0);          /* a made object is not a placed one */
    assert(coop_world_enemy_list(world[1], nokey, LIFE2, 0, clock_ms) == 0);
    assert(coop_world_enemy_list(world[1], foe(0), 0, 0, clock_ms) == 0);            /* no life */
    assert(coop_world_enemy_list(world[1], foe(0), COOP_WORLD_BASE_LIFE_MAX + 1, 0, clock_ms) == 0);
    assert(coop_world_enemy_list(world[1], foe(0), LIFE2, COOP_OBJ_FLAGS + 1, clock_ms) == 0);   /* flags the engine does not know */
    assert(coop_world_enemy_list(world[1], foe(0), LIFE2, COOP_OBJ_BOSS, clock_ms) == 0);        /* a boss is another bit of the rule */
    assert(!has_view(1, 0) && coop_world_enemy_hit(world[1], foe(0), 1, 0, clock_ms) == 0 && coop_world_enemy_kill(world[1], foe(0), clock_ms) == 0);
    assert(coop_world_enemy_list(world[1], foe(0), COOP_WORLD_BASE_LIFE_MAX, COOP_OBJ_FIGHTING | COOP_OBJ_TARGETING, clock_ms) == 1);
    CoopWorldEnemyView v = view_of(1, 0);
    assert(v.base == COOP_WORLD_BASE_LIFE_MAX * COOP_WORLD_LIFE_UNIT && v.remaining == v.base && !v.started && !v.killed && v.total == 0 && v.pct == 100);
    /* the first listing's number stands, and sets the plausibility cap (twice the life) */
    assert(coop_world_enemy_list(world[1], foe(1), LIFE4, 0, clock_ms) == 1 && coop_world_enemy_list(world[1], foe(1), 9, 0, clock_ms) == 1);
    assert(view_of(1, 1).base == 400);
    assert(hit(1, 1, 1) == 300 && total_of(1, 1) == 100);
    step(300);
    size_t n = damage_of(b, sizeof b, AREA_X, 1, 1, SESSION[2], 801);                  /* above 2 x 400 */
    const uint32_t refused = world[1]->stats.refused;
    assert(n && push_to(1, 2, 1, b, n));
    step(50);
    assert(world[1]->stats.refused == refused + 1 && total_of(1, 1) == 100);
    n = damage_of(b, sizeof b, AREA_X, 1, 1, SESSION[2], 800);                         /* at it */
    assert(n && push_to(1, 2, 1, b, n));
    step(50);
    assert(total_of(1, 1) == 900 && view_of(1, 1).remaining == 0);
    /* the table holds 64 enemies; one that is not started is forgotten at once when the game unlists it */
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    step(1000);
    for (unsigned k = 0; k < COOP_WORLD_ENEMIES_MAX; k++) assert(coop_world_enemy_list(world[1], foe(k), LIFE2, 0, clock_ms) == 1);
    assert(coop_world_enemy_list(world[1], foe(64), LIFE2, 0, clock_ms) == 0);
    assert(coop_world_enemy_list(world[1], foe(5), LIFE2, 0, clock_ms) == 1);          /* one it knows is listed again */
    coop_world_enemy_unlist(world[1], foe(10), clock_ms);
    assert(!has_view(1, 10) && coop_world_enemy_list(world[1], foe(64), LIFE2, 0, clock_ms) == 1);
    puts("PASS world enemies: only placed enemies with a life of 1 to 4096 and known flags are listed, the first number stands and caps a total at twice the life, 64 at most");
}

static void election(void) {
    /* two games: the lowest accepted session in the area that lists an enemy owns it */
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    for (unsigned k = 0; k < 3; k++) load(1, k, LIFE2), load(2, k, LIFE2);
    step(3000);
    for (unsigned k = 0; k < 3; k++) {
        assert(owner_of(1, k) == 1 && owner_of(2, k) == 1);
        CoopWorldEnemyView a = view_of(1, k), c = view_of(2, k);
        assert(a.owner == 1 && a.mine && c.owner == 1 && !c.mine);
    }
    uint32_t epoch = 0;
    assert(coop_owner_owner(&world[1]->owner, foe(0), &epoch) == 1 && epoch == 1);
    /* and it stays so: the owner's batches say it is there (without them the engine takes it for silent after COOP_OWNER_SILENT_MS, 5 s, and the two games swap the enemy) */
    step(20000);
    for (unsigned k = 0; k < 3; k++) assert(owner_of(1, k) == 1 && owner_of(2, k) == 1);
    assert(coop_owner_owner(&world[2]->owner, foe(0), &epoch) == 1 && epoch == 1 && world[1]->owner.stats.claims[COOP_CLAIM_SILENT] == 0 &&
           world[2]->owner.stats.claims[COOP_CLAIM_SILENT] == 0);
    /* the owner's game no longer has an enemy loaded (the area unloaded it): it says so, and the next lister takes it */
    unload(1, 2);
    step(1500);
    assert(owner_of(2, 2) == 2 && owner_of(1, 2) == 2);
    load(1, 2, LIFE2);
    step(1500);
    assert(owner_of(1, 2) == 2 && owner_of(2, 2) == 2);                                 /* and the one that listed it again has not taken it back */
    /* a third game joins, and lists an enemy that B and C have and A has not: the lowest session that lists it, B, owns it; A listing it later changes nothing */
    present[3] = 1;
    set_room(3, 1, COOP_WORLD_ENEMIES, AREA_X);
    refresh_rooms();
    load(2, 3, LIFE2), load(3, 3, LIFE2);
    step(3000);
    assert(owner_of(1, 3) == 2 && owner_of(2, 3) == 2 && owner_of(3, 3) == 2);
    load(1, 3, LIFE2);
    step(3000);
    assert(owner_of(1, 3) == 2 && owner_of(2, 3) == 2 && owner_of(3, 3) == 2);          /* it is sticky though A has the lowest session */
    assert(owner_of(1, 0) == 1 && owner_of(2, 0) == 1);                                 /* and the others are still A's */
    /* the owner leaves: the next lowest session that lists it takes it, one epoch up */
    leave(2);
    step(4000);
    assert(owner_of(1, 3) == 1 && owner_of(3, 3) == 1);
    assert(coop_owner_owner(&world[3]->owner, foe(3), &epoch) == 1 && epoch >= 2);
    /* and when it comes back it takes nothing from the new owner */
    present[2] = 1;
    restart(2);
    refresh_rooms();
    step(4000);
    assert(owner_of(1, 3) == 1 && owner_of(2, 3) == 1 && owner_of(3, 3) == 1);
    puts("PASS world enemies: the lowest accepted session in the area that lists an enemy owns it, with two and with three games; the owner is sticky and a leaving owner's enemy goes to the next");
}

static void damage_once(void) {
    uint8_t b[400];
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    for (unsigned k = 0; k < 3; k++) load(1, k, LIFE4), load(2, k, LIFE4);
    step(3000);
    /* a hit is counted against the life, and keeps the enemy with its owner for a fight */
    assert(hit(1, 0, 1) == 300 && total_of(1, 0) == 100);
    CoopOwnerObject *fight = NULL;
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++)
        if (world[1]->owner.o[i].used && world[1]->owner.o[i].id.key == foe(0).key) fight = &world[1]->owner.o[i];
    assert(fight && fight->fight_until_ms >= clock_ms + COOP_OWNER_FIGHT_MS);
    assert(hit(1, 0, 1) == 200 && world[1]->stats.enemy_hits == 2);
    assert(hit(1, 0, 0) == 0 && world[1]->stats.enemy_hits == 2);                      /* no damage is no hit */
    step(600);
    assert(total_of(2, 0) == 200 && view_of(2, 0).remaining == 200);                    /* B counted A's two hits */
    /* two players strike at once: each total counts, and they are summed (2 and 2 make 4, not 2) */
    assert(hit(1, 1, 2) == 200);
    assert(hit(2, 1, 2) == 200);                                                        /* B does not know A's yet */
    step(600);
    assert(own_total(1, 1) == 200 && own_total(2, 1) == 200);
    assert(coop_ledger_player_total(&world[1]->ledger, foe(1), SESSION[2]) == 200 && coop_ledger_player_total(&world[2]->ledger, foe(1), SESSION[1]) == 200);
    assert(total_of(1, 1) == 400 && total_of(2, 1) == 400 && view_of(1, 1).remaining == 0 && view_of(2, 1).remaining == 0);
    /* the same total again, or an older one that arrived late, changes nothing; a higher one counts once */
    size_t n = damage_of(b, sizeof b, AREA_X, 0, 1, SESSION[2], 100);
    assert(n && push_to(1, 2, 1, b, n) && push_to(1, 2, 1, b, n));
    step(50);
    assert(total_of(1, 0) == 300 && coop_ledger_player_total(&world[1]->ledger, foe(0), SESSION[2]) == 100);   /* B's 100 raised it once */
    const uint32_t raised = world[1]->ledger.stats.damage_raised;
    n = damage_of(b, sizeof b, AREA_X, 0, 1, SESSION[2], 100);
    assert(n && push_to(1, 2, 1, b, n));
    n = damage_of(b, sizeof b, AREA_X, 0, 1, SESSION[2], 50);
    assert(n && push_to(1, 2, 1, b, n));
    step(50);
    assert(world[1]->ledger.stats.damage_raised == raised && total_of(1, 0) == 300);
    n = damage_of(b, sizeof b, AREA_X, 0, 1, SESSION[2], 150);
    assert(n && push_to(1, 2, 1, b, n));
    step(50);
    assert(world[1]->ledger.stats.damage_raised == raised + 1 && total_of(1, 0) == 350 && view_of(1, 0).remaining == 50);
    /* a hit on an enemy this game does not list counts for nothing */
    assert(hit(1, 60, 1) == 0 && !has_view(1, 60) && world[1]->stats.enemy_hits == 3);
    puts("PASS world enemies: hits are totals per player, counted once each and summed (2 and 2 make 4); a repeated, older or reordered total changes nothing");
}

static void life_snapshot(void) {
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    for (unsigned k = 0; k < 6; k++) load(1, k, LIFE2), load(2, k, LIFE2);
    step(3000);
    assert(coop_world_players(world[1]) == 2 && coop_world_players(world[2]) == 2);
    CoopWorldEnemyView v = view_of(1, 0);
    assert(!v.started && v.pct == 140 && v.remaining == 200 && v.base == 200);          /* what a hit now would start it with */
    /* a hit of 2 at 140% counts 142 of the 200, and leaves 58; the second kills */
    assert(hit(1, 0, 2) == 58);
    v = view_of(1, 0);
    assert(v.started && v.pct == 140 && v.total == 142 && v.remaining == 58);
    step(600);
    v = view_of(2, 0);                                                                  /* the other game saw the first total: its life started at its count */
    assert(v.started && v.pct == 140 && v.total == 142 && v.remaining == 58);
    assert(hit(1, 0, 2) == 0);                                                          /* 284 of 200: it is dead */
    step(600);
    /* a third game arrives (every game waits for the room's acceptance, then all accept): the lives already started keep their percentage */
    hold_rooms(300);
    present[3] = 1;
    set_room(3, 1, COOP_WORLD_ENEMIES, AREA_X);
    for (unsigned k = 0; k < 6; k++) load(3, k, LIFE2);
    accept_rooms(COOP_WORLD_ENEMIES);
    step(1000);
    until_players(1, 3), until_players(2, 3), until_players(3, 3);
    assert(coop_world_players(world[1]) == 3 && coop_world_players(world[2]) == 3 && coop_world_players(world[3]) == 3);
    v = view_of(1, 0);
    assert(v.started && v.pct == 140 && v.total == 284);                                /* the hits already counted keep their units */
    assert(view_of(2, 0).pct == 140 && view_of(2, 0).total == 284);
    assert(view_of(3, 0).total == 284 && view_of(3, 0).started);                       /* and the game that arrived was told them (they were sent once, before it came) */
    v = view_of(1, 1);
    assert(!v.started && v.pct == 180);                                                 /* a life that starts now starts at 3 players */
    assert(hit(1, 1, 1) == 145);                                                        /* 55 of 200 at 180% */
    assert(own_total(1, 1) == 55 && view_of(1, 1).pct == 180);
    step(600);
    assert(view_of(2, 1).started && view_of(2, 1).pct == 180 && view_of(2, 1).total == 55);   /* the other game's life starts at what it counts then */
    assert(coop_world_enemy_hit(world[2], foe(0), 1, 400, clock_ms) == 0 && own_total(2, 0) == 71);   /* a started life ignores the caller's percentage: 71, not 25 */
    /* a player leaves: nothing changes in a life that started with three */
    leave(3);
    step(1000);
    assert(coop_world_players(world[1]) == 2 && coop_world_players(world[2]) == 2);
    assert(view_of(1, 1).pct == 180 && view_of(2, 1).pct == 180);
    assert(hit(1, 1, 1) == 90 && own_total(1, 1) == 110);                                /* 55 more, not 71 */
    /* a fresh life takes the count it finds now, or the one the caller used (kept within 100 and 400) */
    assert(view_of(1, 2).pct == 140 && hit(1, 2, 1) == 129 && own_total(1, 2) == 71);
    assert(coop_world_enemy_hit(world[1], foe(3), 1, 220, clock_ms) == 155 && own_total(1, 3) == 45 && view_of(1, 3).pct == 220);
    assert(coop_world_enemy_hit(world[1], foe(4), 1, 7, clock_ms) == 100 && own_total(1, 4) == 100 && view_of(1, 4).pct == 100);
    assert(coop_world_enemy_hit(world[1], foe(5), 1, 999, clock_ms) == 175 && own_total(1, 5) == 25 && view_of(1, 5).pct == 400);
    assert(coop_world_enemy_hit(world[1], foe(5), 1, 100, clock_ms) == 150 && own_total(1, 5) == 50);   /* the started life's own percentage, not the caller's */
    puts("PASS world enemies: a life's percentage is fixed when it starts (own hit or a first remote total), a third game or a leaving one never changes it, and a hit of 2 at 140% leaves 58 of 200");
}

static void kill_once(void) {
    uint8_t b[400];
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    for (unsigned k = 0; k < 3; k++) load(1, k, LIFE2), load(2, k, LIFE2);
    step(3000);
    assert(hit(1, 0, 2) == 0 && coop_world_enemy_kill(world[1], foe(0), clock_ms) == 1);   /* the owner's own death flow ran: told once */
    assert(coop_world_enemy_kill(world[1], foe(0), clock_ms) == 0);
    assert(world[1]->stats.kills_sent == 1 && world[1]->stats.kills_refused == 0);
    assert(!coop_world_room_killed(world[1], foe(0)));                                   /* the room did not kill it for A: A did */
    CoopWorldEnemyView v = view_of(1, 0);
    assert(v.killed && v.remaining == 0 && owner_of(1, 0) == 0);                         /* and nobody owns a dead enemy */
    assert(hit(1, 0, 1) == 0 && world[1]->stats.enemy_hits == 1);                        /* a hit on a dead one counts for nothing */
    step(600);
    assert(coop_world_room_killed(world[2], foe(0)));                                    /* it did for B */
    v = view_of(2, 0);
    assert(v.killed && v.remaining == 0 && owner_of(2, 0) == 0);
    assert(hit(2, 0, 1) == 0 && coop_world_enemy_kill(world[2], foe(0), clock_ms) == 0);   /* B's copy dying by the owner's word is no new kill */
    assert(world[2]->stats.kills_sent == 0 && world[2]->stats.kills_refused == 0 && world[2]->stats.enemy_hits == 0);
    assert(coop_ledger_killed(&world[1]->ledger, foe(0)) == 1 && coop_ledger_killed(&world[2]->ledger, foe(0)) == 1);
    assert(!coop_world_enemy_hint(world[2], foe(0), 1.0f, 99.0f, clock_ms));
    step(4000);                                                                          /* the walks go on listing it: a dead life is not offered again */
    assert(owner_of(1, 0) == 0 && owner_of(2, 0) == 0 && coop_world_room_killed(world[2], foe(0)) && !coop_world_room_killed(world[1], foe(0)));
    /* an owner's kill needs no total: its death flow decided (an instant kill) */
    assert(coop_world_enemy_kill(world[1], foe(1), clock_ms) == 1 && total_of(1, 1) == 0);
    step(600);
    assert(coop_world_room_killed(world[2], foe(1)) && !coop_world_room_killed(world[1], foe(1)));
    /* the kill is told to a game that joins later */
    present[3] = 1;
    set_room(3, 1, COOP_WORLD_ENEMIES, AREA_X);
    refresh_rooms();
    for (unsigned k = 0; k < 3; k++) load(3, k, LIFE2);
    step(5000);
    assert(coop_world_room_killed(world[3], foe(0)) && coop_world_room_killed(world[3], foe(1)) && !coop_world_room_killed(world[3], foe(2)));
    v = view_of(3, 0);
    assert(v.killed && v.remaining == 0 && hit(3, 0, 1) == 0 && coop_world_enemy_kill(world[3], foe(0), clock_ms) == 0);
    assert(world[3]->stats.kills_refused == 0 && world[3]->stats.kills_sent == 0);
    /* a kill message again, or from another member, adds nothing */
    size_t n = kill_of(b, sizeof b, AREA_X, 0, 1);
    assert(n && push_to(2, 1, 1, b, n) && push_to(2, 3, 1, b, n));
    step(50);
    assert(world[2]->stats.kills_sent == 0 && coop_ledger_killed(&world[2]->ledger, foe(0)) == 1 && coop_ledger_count(&world[2]->ledger, COOP_LEDGER_KILL) == 2);
    assert(world[2]->stats.kills_unproven == 0);                                         /* (a kill the room already has is not a kill to prove) */
    puts("PASS world enemies: a kill is told once, the room's kill is seen by the other games only (not the killer), nobody owns the dead, and a game that joins later is told");
}

static void copy_kill(void) {
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    for (unsigned k = 0; k < 3; k++) load(1, k, LIFE2), load(2, k, LIFE2);
    step(3000);
    assert(owner_of(2, 0) == 1);
    /* a copy's kill with no totals is refused: it never ends a life the owner has not */
    assert(coop_world_enemy_kill(world[2], foe(0), clock_ms) == 0 && world[2]->stats.kills_refused == 1 && world[2]->stats.kills_sent == 0);
    assert(coop_ledger_killed(&world[2]->ledger, foe(0)) == 0 && !view_of(2, 0).killed);
    step(600);
    assert(!view_of(1, 0).killed && !coop_world_room_killed(world[1], foe(0)));
    /* with half of the life counted it is still refused */
    assert(hit(1, 0, 1) == 100);
    step(600);
    assert(coop_world_enemy_kill(world[2], foe(0), clock_ms) == 0 && world[2]->stats.kills_refused == 2);
    /* once the totals reach the life it is the room's (A's and B's hits sum to 200), though B is not the owner */
    assert(hit(2, 0, 1) == 0);
    step(150);                                                                           /* (B's total goes out) */
    assert(coop_world_enemy_kill(world[2], foe(0), clock_ms) == 1 && world[2]->stats.kills_sent == 1 && world[2]->stats.kills_refused == 2);
    assert(!coop_world_room_killed(world[2], foe(0)));
    step(600);
    assert(coop_world_room_killed(world[1], foe(0)) && view_of(1, 0).killed && owner_of(1, 0) == 0);
    assert(coop_world_enemy_kill(world[1], foe(0), clock_ms) == 0 && world[1]->stats.kills_sent == 0 && world[1]->stats.kills_refused == 0);   /* A's own death flow: nothing new */
    puts("PASS world enemies: a copy's kill is refused until the totals reach the life, then it is the room's; the owner's own flow after it is no new kill");
}

static void handover_when_owner_leaves(void) {
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    load(1, 0, LIFE4), load(2, 0, LIFE4);
    step(3000);
    assert(hit(1, 0, 1) == 300 && hit(2, 0, 1) == 300);
    step(600);
    assert(view_of(2, 0).remaining == 200 && owner_of(2, 0) == 1);
    leave(1);                                                                            /* the owner goes: B is the next lister */
    step(4000);
    CoopWorldEnemyView v = view_of(2, 0);
    assert(v.owner == 2 && v.mine && v.total == 200 && v.remaining == 200);             /* capacity minus both totals: it did not heal */
    assert(hit(2, 0, 1) == 100);
    puts("PASS world enemies: when the owner leaves the next lister owns it with the life that was left (no heal)");
}

static void handover_by_hint(void) {
    /* the session loses every damage total: A's total reaches B only in the state A hands over */
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    drop_damage = 1;
    load(1, 0, LIFE4), load(2, 0, LIFE4);
    load(1, 1, LIFE4), load(2, 1, LIFE4);
    step(6000);
    assert(hit(2, 0, 1) == 300);                                                         /* B's hit keeps the enemy with its owner for 12 s: B waits that out */
    step(13000);
    assert(hit(1, 0, 1) == 300);
    assert(total_of(1, 0) == 100 && total_of(2, 0) == 100 && owner_of(1, 0) == 1);       /* each knows only its own */
    hinted[2] = 0, hint_mine[2] = 5.0f, hint_owner[2] = 60.0f;                           /* B's Link is near, the owner's far */
    step(2000);
    assert(owner_of(2, 0) == 1 && world[2]->stats.handovers_taken == 0);                 /* not yet: it must stay nearer for 3 s */
    step(3000);
    assert(owner_of(1, 0) == 2 && owner_of(2, 0) == 2);
    assert(world[1]->stats.handovers_given == 1 && world[2]->stats.handovers_taken == 1 && world[1]->stats.asks_declined == 0);
    uint32_t epoch = 0;
    assert(coop_owner_owner(&world[2]->owner, foe(0), &epoch) == 2 && epoch == 2);
    CoopWorldEnemyView v = view_of(2, 0);
    assert(v.mine && v.total == 200 && v.remaining == 200);                              /* A's 100 came in the state, B's own 100: no heal */
    assert(coop_ledger_player_total(&world[2]->ledger, foe(0), SESSION[1]) == 100 && v.started && v.pct == 100);
    assert(owner_of(1, 1) == 1 && owner_of(2, 1) == 1);                                  /* the other enemy was not asked for */
    /* the new owner's kill needs no totals (200 of 400) */
    hinted[2] = -1;
    assert(coop_world_enemy_kill(world[2], foe(0), clock_ms) == 1 && world[2]->stats.kills_refused == 0 && world[2]->stats.kills_sent == 1);
    drop_damage = 0;
    step(600);
    assert(coop_world_room_killed(world[1], foe(0)));
    puts("PASS world enemies: a nearer player asks, the owner gives the totals in the state (the session lost the DAMAGE messages), the new owner has capacity minus both totals and may kill alone");
}

static void asks_and_states(void) {
    uint8_t b[400];
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    load(1, 0, LIFE4), load(2, 0, LIFE4), load(1, 2, LIFE4), load(2, 2, LIFE4);
    step(3000);
    until_listing(1, 2, 0), until_listing(1, 2, 2);
    uint32_t epoch = 0;
    assert(coop_owner_owner(&world[1]->owner, foe(0), &epoch) == 1);
    /* the owner's engine tells the layer of an ask inside its own call; the answer waits for the end of the frame; the same ask twice is one */
    size_t n = ask_of(b, sizeof b, 0, epoch);
    assert(n && push_to(1, 2, 1, b, n) && push_to(1, 2, 1, b, n));
    clock_ms += 8;
    coop_world_frame(world[1], clock_ms);
    assert(world[1]->stats.handovers_given == 1 && world[1]->asks == 0 && world[1]->stats.asks_declined == 0);
    /* an ask for an enemy that is dead is declined (the owner learns of the kill in the same frame: a copy's kill that the totals prove) */
    assert(hit(1, 2, 2) == 200 && hit(2, 2, 2) == 200);
    step(600);
    assert(owner_of(1, 2) == 1 && total_of(1, 2) == 400);
    assert(coop_owner_owner(&world[1]->owner, foe(2), &epoch) == 1);
    n = kill_of(b, sizeof b, AREA_X, 2, 1);
    assert(n && push_to(1, 2, 1, b, n));
    n = ask_of(b, sizeof b, 2, epoch);
    assert(n && push_to(1, 2, 1, b, n));
    step(8);
    assert(coop_ledger_killed(&world[1]->ledger, foe(2)) == 1 && world[1]->stats.asks_declined == 1 && world[1]->stats.handovers_given == 1);
    /* an ask for an enemy this game's walk does not list (the engine has it, the layer has not) is declined too */
    coop_owner_list(&world[1]->owner, foe(5), 0, clock_ms);
    load(2, 5, LIFE4);
    step(2000);
    coop_owner_list(&world[1]->owner, foe(5), 0, clock_ms);
    until_listing(1, 2, 5);
    step(1500);
    coop_owner_list(&world[1]->owner, foe(5), 0, clock_ms);
    assert(coop_owner_owner(&world[1]->owner, foe(5), &epoch) == 1);
    n = ask_of(b, sizeof b, 5, epoch);
    assert(n && push_to(1, 2, 1, b, n));
    step(8);
    assert(world[1]->stats.asks_declined == 2 && world[1]->stats.handovers_given == 1);
    /* more asks than fit are lost and counted, never answered wrongly */
    CoopOwnerEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = COOP_OWNER_EV_ASKED, ev.area = AREA_X, ev.member = 2;
    for (unsigned k = 0; k < COOP_WORLD_ASKS + 3; k++) {
        ev.id = foe(20 + k);
        world[1]->owner.sink.event(world[1]->owner.sink.user, &ev);
    }
    assert(world[1]->asks == COOP_WORLD_ASKS && world[1]->stats.asks_lost == 3);
    step(8);
    assert(world[1]->asks == 0 && world[1]->stats.handovers_given == 1);
    /* a state that names another enemy, another area or is not a seed is refused; the right one is taken, however it came */
    memset(&ev, 0, sizeof ev);
    ev.type = COOP_OWNER_EV_GAINED, ev.id = foe(0), ev.area = AREA_X, ev.member = 2, ev.epoch = 9;
    uint8_t state[COOP_OWNER_STATE_MAX];
    size_t sn = seed_msg_of(state, sizeof state, AREA_X, 1, 1, 100, SESSION[2], 150);     /* for foe(1) */
    ev.state = state, ev.state_n = sn;
    const uint32_t refused = world[2]->stats.refused, taken = world[2]->stats.handovers_taken;
    world[2]->owner.sink.event(world[2]->owner.sink.user, &ev);
    assert(world[2]->stats.refused == refused + 1 && world[2]->stats.handovers_taken == taken && coop_ledger_total(&world[2]->ledger, foe(1)) == 0);
    sn = seed_msg_of(state, sizeof state, AREA_Y, 0, 1, 100, SESSION[1], 150);           /* another area */
    ev.state = state, ev.state_n = sn;
    world[2]->owner.sink.event(world[2]->owner.sink.user, &ev);
    assert(world[2]->stats.refused == refused + 2);
    ev.state = (const uint8_t *)"\x01\x02\x03", ev.state_n = 3;
    world[2]->owner.sink.event(world[2]->owner.sink.user, &ev);
    assert(world[2]->stats.refused == refused + 3 && world[2]->stats.handovers_taken == taken);
    sn = seed_msg_of(state, sizeof state, AREA_X, 0, 1, 180, SESSION[1], 150);           /* the right one (in a game that lists it) */
    ev.state = state, ev.state_n = sn;
    world[2]->owner.sink.event(world[2]->owner.sink.user, &ev);
    assert(world[2]->stats.handovers_taken == taken + 1 && coop_ledger_player_total(&world[2]->ledger, foe(0), SESSION[1]) == 150);
    assert(view_of(2, 0).started && view_of(2, 0).pct == 180);                           /* the old owner's percentage is the new owner's */
    ev.id = foe(5);                                                                      /* a percentage the class does not allow (an enemy's is 100 to 400): nothing is taken */
    sn = seed_msg_of(state, sizeof state, AREA_X, 5, 1, 500, SESSION[1], 150);
    ev.state = state, ev.state_n = sn;
    world[2]->owner.sink.event(world[2]->owner.sink.user, &ev);
    sn = seed_msg_of(state, sizeof state, AREA_X, 5, 1, 400, SESSION[1], 150);
    assert(world[2]->stats.refused == refused + 4 && world[2]->stats.handovers_taken == taken + 1 && total_of(2, 5) == 0);
    ev.state = state, ev.state_n = sn;                                                   /* 400 is the cap: taken */
    world[2]->owner.sink.event(world[2]->owner.sink.user, &ev);
    assert(world[2]->stats.handovers_taken == taken + 2 && total_of(2, 5) == 150 && view_of(2, 5).pct == 400);
    ev.id = foe(0);
    ev.state = state, ev.state_n = 0;                                                    /* a state with no totals (nobody had hit it) is still a hand-over */
    world[2]->owner.sink.event(world[2]->owner.sink.user, &ev);
    assert(world[2]->stats.handovers_taken == taken + 3);
    ev.state = NULL, ev.state_n = 0;                                                     /* an election: no state, no hand-over */
    world[2]->owner.sink.event(world[2]->owner.sink.user, &ev);
    assert(world[2]->stats.handovers_taken == taken + 3);
    puts("PASS world enemies: asks are answered once at the end of the frame, declined for a dead or unlisted enemy, never queued past 8; a hand-over state is taken only for its enemy");
}

static void respawn(void) {
    uint8_t b[400];
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    load(1, 0, LIFE2), load(2, 0, LIFE2);
    step(3000);
    assert(hit(1, 0, 2) == 0 && coop_world_enemy_kill(world[1], foe(0), clock_ms) == 1);
    step(600);
    assert(coop_world_room_killed(world[2], foe(0)));
    /* both games' actors are gone, and a new one is placed (a respawn): the next life, with new totals */
    unload(1, 0), unload(2, 0);
    step(100);
    assert(!has_view(1, 0) && !has_view(2, 0));                                          /* (unlisted: not listed) */
    load(1, 0, LIFE2), load(2, 0, LIFE2);
    step(4000);
    CoopWorldEnemyView v = view_of(1, 0);
    assert(!v.killed && !v.started && v.total == 0 && v.remaining == 200 && v.owner == 1 && v.mine);
    assert(!view_of(2, 0).killed && view_of(2, 0).owner == 1 && !coop_world_room_killed(world[2], foe(0)) && !coop_world_room_killed(world[1], foe(0)));
    assert(coop_ledger_gen(&world[1]->ledger, foe(0)) == 2 && coop_ledger_killed(&world[2]->ledger, foe(0)) == 1);
    assert(hit(1, 0, 1) == 100 && own_total(1, 0) == 100);
    step(600);
    assert(total_of(2, 0) == 100 && view_of(2, 0).started);
    /* a late total of the first life changes nothing in the second */
    size_t n = damage_of(b, sizeof b, AREA_X, 0, 1, SESSION[2], 190);
    assert(n && push_to(1, 2, 1, b, n));
    step(50);
    assert(total_of(1, 0) == 100);
    /* the second life is killed by B, with both totals (A's 100 and B's 100) though A killed the first: A's memory of its own kill is of the first life only */
    assert(hit(2, 0, 1) == 0);
    step(150);
    assert(coop_world_enemy_kill(world[2], foe(0), clock_ms) == 1);
    step(600);
    assert(coop_ledger_killed(&world[1]->ledger, foe(0)) == 2 && coop_world_room_killed(world[1], foe(0)) && !coop_world_room_killed(world[2], foe(0)));
    assert(coop_ledger_gen(&world[1]->ledger, foe(0)) == 3 && hit(1, 0, 1) == 0);
    puts("PASS world enemies: a respawn after a kill is a new life with new totals, a late total of the old one changes nothing, and the room's second kill is seen by the game that made the first");
}

static void forged_enemy_messages(void) {
    uint8_t b[400], pb[64];
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    room[1].accepted = (1u << 2) | (1u << 3);                                             /* A also accepts member 3, who is not running: only what the test pushes speaks for it */
    for (unsigned k = 0; k < 3; k++) load(1, k, LIFE2), load(2, k, LIFE2);
    step(3000);
    size_t pl = present_of(pb, sizeof pb, 1, AREA_X);
    assert(pl && push_to(1, 3, 0, pb, pl));
    step(100);
    assert(owner_of(1, 0) == 1);
    size_t n;
    uint32_t refused = world[1]->stats.refused;
    /* a sender that is not accepted (any more), another session, a member that is not on the roster */
    room[1].accepted = 1u << 2;
    step(50);
    n = damage_of(b, sizeof b, AREA_X, 0, 1, SESSION[3], 150);
    assert(n && !push_to(1, 3, 1, b, n));
    n = kill_of(b, sizeof b, AREA_X, 0, 1);
    assert(n && !push_to(1, 3, 1, b, n));
    room[1].accepted = (1u << 2) | (1u << 3);
    step(50);
    pl = present_of(pb, sizeof pb, 2, AREA_X);
    assert(coop_world_push(world[1], 0, 3, SESSION[3], pb, pl, clock_ms));
    n = damage_of(b, sizeof b, AREA_X, 0, 1, SESSION[3], 150);
    assert(n && !coop_world_push(world[1], 1, 3, SESSION[3] + 1, b, n, clock_ms) && !coop_world_push(world[1], 1, 4, 404, b, n, clock_ms));
    step(100);
    assert(total_of(1, 0) == 0 && coop_ledger_killed(&world[1]->ledger, foe(0)) == 0 && world[1]->stats.refused == refused + 4);
    /* another area */
    n = damage_of(b, sizeof b, AREA_Y, 0, 1, SESSION[3], 150);
    assert(n && push_to(1, 3, 1, b, n));
    n = kill_of(b, sizeof b, AREA_Y, 0, 1);
    assert(n && push_to(1, 3, 1, b, n));
    step(100);
    assert(total_of(1, 0) == 0 && coop_ledger_killed(&world[1]->ledger, foe(0)) == 0 && !coop_world_room_killed(world[1], foe(0)));
    /* a total above the plausibility cap (twice the life, 400) is refused */
    refused = world[1]->stats.refused;
    n = damage_of(b, sizeof b, AREA_X, 0, 1, SESSION[3], 401);
    assert(n && push_to(1, 3, 1, b, n));
    step(50);
    assert(world[1]->stats.refused == refused + 1 && total_of(1, 0) == 0);
    /* a kill from a member that does not own the enemy and has no totals behind it moves nothing */
    n = kill_of(b, sizeof b, AREA_X, 0, 1);
    assert(n && push_to(1, 3, 1, b, n));
    step(50);
    assert(coop_ledger_killed(&world[1]->ledger, foe(0)) == 0 && !coop_world_room_killed(world[1], foe(0)) && !view_of(1, 0).killed && world[1]->stats.kills_unproven == 1);
    assert(owner_of(1, 0) == 1 && coop_ledger_gen(&world[1]->ledger, foe(0)) == 1);      /* the life was not ended: hits still count */
    assert(hit(1, 0, 1) == 100);
    /* B (a copy) sends a kill without totals: the same; and one of a made-up generation from the owner is no better */
    n = kill_of(b, sizeof b, AREA_X, 1, 1);
    assert(n && push_to(1, 2, 1, b, n));
    n = kill_of(b, sizeof b, AREA_X, 1, 5);
    assert(n && push_to(2, 1, 1, b, n));                                                 /* (A is the owner at B) */
    step(50);
    assert(coop_ledger_killed(&world[1]->ledger, foe(1)) == 0 && coop_ledger_killed(&world[2]->ledger, foe(1)) == 0);
    assert(world[1]->stats.kills_unproven == 2 && world[2]->stats.kills_unproven == 1);
    /* a kill for an enemy this game does not list is not kept */
    n = kill_of(b, sizeof b, AREA_X, 9, 1);
    assert(n && push_to(2, 1, 1, b, n) && push_to(1, 3, 1, b, n));
    step(50);
    assert(coop_ledger_killed(&world[2]->ledger, foe(9)) == 0 && coop_ledger_killed(&world[1]->ledger, foe(9)) == 0);
    assert(world[2]->stats.kills_unproven == 2 && world[1]->stats.kills_unproven == 3);
    /* the owner's kill without totals (its own death flow) and a copy's kill with the totals behind it are the room's */
    n = kill_of(b, sizeof b, AREA_X, 1, 1);
    assert(n && push_to(2, 1, 1, b, n));                                                 /* A owns foe(1) at B */
    n = damage_of(b, sizeof b, AREA_X, 2, 1, SESSION[3], 200);
    assert(n && push_to(1, 3, 1, b, n));
    step(50);
    assert(coop_ledger_killed(&world[2]->ledger, foe(1)) == 1 && coop_world_room_killed(world[2], foe(1)));
    n = kill_of(b, sizeof b, AREA_X, 2, 1);
    assert(n && push_to(1, 3, 1, b, n));
    step(50);
    assert(coop_ledger_killed(&world[1]->ledger, foe(2)) == 1 && coop_world_room_killed(world[1], foe(2)) && world[1]->stats.kills_unproven == 3);
    puts("PASS world enemies: an unaccepted sender, another session, another area, a total above the cap, and a kill from a non-owner without totals, of a made-up generation or for an enemy not listed change nothing");
}

static void enemy_bit_and_area_changes(void) {
    join_all(BOTH, BOTH, AREA_X, AREA_X);
    for (unsigned k = 0; k < 3; k++) load(1, k, LIFE4), load(2, k, LIFE4);
    step(3000);
    assert(hit(1, 0, 1) == 300 && hit(1, 1, 1) == 300 && coop_world_enemy_kill(world[1], foe(2), clock_ms) == 1);
    step(600);
    /* the room stops sharing enemies (the rule changes) but keeps breakables: the enemies are dropped from the election, the totals stay */
    room[1].bits = COOP_WORLD_BREAKABLES;
    step(100);
    assert(!coop_world_on(world[1], COOP_WORLD_ENEMIES) && coop_world_on(world[1], COOP_WORLD_BREAKABLES) && !has_view(1, 0));
    assert(hit(1, 0, 1) == 0 && coop_world_enemy_list(world[1], foe(0), LIFE4, 0, clock_ms) == 0 && world[1]->stats.enemy_hits == 2);
    for (unsigned i = 0; i < COOP_WORLD_ENEMIES_MAX; i++) assert(!world[1]->enemy[i].used);
    assert(total_of(1, 0) == 100);
    room[1].bits = BOTH;
    step(400);
    CoopWorldEnemyView v = view_of(1, 0);                                                /* listed again: the life is known to have started */
    assert(v.started && v.total == 100 && v.remaining == 300);
    /* the game goes to another area and comes back: what it listed there is forgotten, the area's kills are not */
    for (unsigned k = 0; k < 3; k++) walking[1][k] = 0;
    room[1].area = AREA_Y;
    step(300);
    for (unsigned i = 0; i < COOP_WORLD_ENEMIES_MAX; i++) assert(!world[1]->enemy[i].used);
    assert(!has_view(1, 0));
    room[1].area = AREA_X;
    for (unsigned k = 0; k < 3; k++) load(1, k, LIFE4);
    step(600);
    assert(view_of(1, 2).killed && coop_world_room_killed(world[1], foe(2)) == 0);       /* A's own kill, still dead for the room */
    puts("PASS world enemies: enemies dropped from the room's rule leave the election and come back; an area left forgets what was listed and keeps its kills");
}

/* ---- bosses (round 3): the class COOP_OBJ_BOSS and bit 32 of the rule */

enum { LIFE21 = 21, BOSSES = COOP_WORLD_BOSSES, ENEMIES_AND_BOSSES = COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES };

static void boss_class_and_bit(void) {
    CoopWorldEnemyView v;
    /* an ordinary enemy that a later walk lists as a boss in a room that shares only enemies is still the ordinary enemy (listed, not refused as a boss) */
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    step(16);
    assert(coop_world_enemy_list(world[1], foe(3), LIFE4, 0, clock_ms) == 1 && coop_world_enemy_list(world[1], foe(3), LIFE4, COOP_OBJ_BOSS, clock_ms) == 1);
    assert(has_view(1, 3) && !view_of(1, 3).boss);
    /* a room that signs bit 32 only shares bosses and nothing else: no ordinary enemy, no pot */
    join_all(BOSSES, BOSSES, AREA_X, AREA_X);
    step(16);
    assert(world[1]->running && coop_world_on(world[1], COOP_WORLD_BOSSES) && !coop_world_on(world[1], COOP_WORLD_ENEMIES) && !coop_world_on(world[1], COOP_WORLD_BREAKABLES));
    assert(coop_world_enemy_list(world[1], foe(0), LIFE2, 0, clock_ms) == 0 && coop_world_enemy_list(world[1], foe(0), LIFE2, COOP_OBJ_FIGHTING, clock_ms) == 0 && !has_view(1, 0));
    assert(coop_world_break(world[1], pot(5), clock_ms) == 0);
    /* the first hit of a copy that has not heard its owner yet is a boss fight all the same: 60 s, not 12 */
    load_boss(2, 1, LIFE21);
    assert(object_of(2, 1) && object_of(2, 1)->owner == 0);
    assert(hit(2, 1, 1) == 2000 && object_of(2, 1)->fight_until_ms >= clock_ms + COOP_OWNER_BOSS_FIGHT_MS);
    load_boss(1, 1, LIFE21);
    /* a boss that a later walk lists without the flag is the same boss: its class is the first listing's, not this walk's */
    assert(coop_world_enemy_list(world[1], foe(1), LIFE21, 0, clock_ms) == 1 && view_of(1, 1).boss);
    load_boss(1, 2, LIFE21), load_boss(2, 2, LIFE21);
    step(4000);
    v = view_of(1, 1);
    assert(v.boss && v.base == LIFE21 * COOP_WORLD_LIFE_UNIT && v.started && v.total == 100 && v.remaining == 2000 && v.owner == 1 && v.mine);
    assert(view_of(2, 1).boss && view_of(2, 1).owner == 1 && !view_of(2, 1).mine);
    v = view_of(1, 2);
    assert(v.boss && !v.started && v.remaining == v.base && v.owner == 1);
    /* the engine hears the class from the lister's list and from the owner's batch */
    assert(object_of(1, 1) && (object_of(1, 1)->flags[1] & COOP_OBJ_BOSS) && object_of(2, 1) && (object_of(2, 1)->flags[1] & COOP_OBJ_BOSS) && (object_of(2, 1)->flags[2] & COOP_OBJ_BOSS));
    CoopWorldBatch m;
    assert(batches_sent[1] > 0 && coop_world_batch_parse(last_batch[1], last_batch_n[1], &m) && m.n == 2 && (m.e[0].flags & COOP_OBJ_BOSS) && (m.e[1].flags & COOP_OBJ_BOSS));
    assert(batches_sent[2] == 0);                                                          /* (B owns nothing: it names nothing) */
    /* a hit of the owner's keeps the boss with it for a boss fight; the others' totals count and are told in a room that shares only bosses */
    assert(hit(1, 1, 1) == 1900 && object_of(1, 1)->fight_until_ms >= clock_ms + COOP_OWNER_BOSS_FIGHT_MS);
    step(600);
    assert(total_of(2, 1) == 200 && coop_ledger_player_total(&world[2]->ledger, foe(1), SESSION[1]) == 100);
    assert(hit(2, 1, 1) == 1800);
    step(600);
    assert(total_of(1, 1) == 300 && view_of(1, 1).remaining == 1800);
    /* the kill is the room's: told once, seen by the other game only */
    assert(hit(1, 1, 18) == 0);
    assert(coop_world_enemy_kill(world[1], foe(1), clock_ms) == 1);
    step(600);
    assert(coop_world_room_killed(world[2], foe(1)) && !coop_world_room_killed(world[1], foe(1)) && view_of(2, 1).killed && owner_of(2, 1) == 0);
    /* the boss never asks for a hand-over by distance: the same near and far that hand an ordinary enemy to the nearer game (below) leave a boss where it is */
    step(61000);
    hinted[2] = 2, hint_mine[2] = 5.0f, hint_owner[2] = 60.0f;
    step(10000);
    assert(coop_world_enemy_hint(world[2], foe(2), 5.0f, 60.0f, clock_ms) == 0);
    assert(world[2]->owner.stats.asks == 0 && world[1]->stats.handovers_given == 0 && owner_of(1, 2) == 1 && owner_of(2, 2) == 1);
    hinted[2] = -1;

    /* both bits: the two classes are in one room, each with its own bit; the class is the first listing's and a walk that says otherwise later cannot change it */
    join_all(ENEMIES_AND_BOSSES, ENEMIES_AND_BOSSES, AREA_X, AREA_X);
    step(16);
    assert(coop_world_enemy_list(world[1], foe(3), LIFE4, 0, clock_ms) == 1 && coop_world_enemy_list(world[1], foe(3), LIFE4, COOP_OBJ_BOSS, clock_ms) == 1);
    assert(!view_of(1, 3).boss && !(object_of(1, 3)->flags[1] & COOP_OBJ_BOSS));
    assert(coop_world_enemy_list(world[1], foe(4), LIFE21, COOP_OBJ_BOSS, clock_ms) == 1 && coop_world_enemy_list(world[1], foe(4), LIFE21, 0, clock_ms) == 1);
    assert(view_of(1, 4).boss && (object_of(1, 4)->flags[1] & COOP_OBJ_BOSS));
    load(1, 3, LIFE4), load(2, 3, LIFE4), load_boss(1, 4, LIFE21), load_boss(2, 4, LIFE21);
    step(6000);
    assert(owner_of(1, 3) == 1 && owner_of(2, 3) == 1 && owner_of(1, 4) == 1 && owner_of(2, 4) == 1);
    /* the same near and far: an ordinary enemy goes to the nearer game, the boss stays */
    hinted[2] = 3, hint_mine[2] = 5.0f, hint_owner[2] = 60.0f;
    step(6000);
    assert(owner_of(1, 3) == 2 && owner_of(2, 3) == 2 && owner_of(1, 4) == 1 && owner_of(2, 4) == 1);
    hinted[2] = 4;
    step(12000);
    assert(owner_of(1, 4) == 1 && owner_of(2, 4) == 1 && world[2]->owner.stats.asks == 1);
    hinted[2] = -1;

    /* the room stops sharing one of the two bits: that class leaves the election at once (looked at before the walk lists anything again) and the other stays;
       the class comes back with its totals when the bit does */
    assert(hit(1, 4, 1) == 2000);
    assert(hit(1, 3, 1) == 300);
    room[1].bits = COOP_WORLD_ENEMIES;
    coop_world_room(world[1], &room[1], clock_ms);
    assert(has_view(1, 3) && !has_view(1, 4) && object_of(1, 3)->listed_ms[1] && object_of(1, 4)->listed_ms[1] == 0);
    step(100);
    assert(has_view(1, 3) && !has_view(1, 4) && hit(1, 4, 1) == 0 && coop_world_enemy_list(world[1], foe(4), LIFE21, COOP_OBJ_BOSS, clock_ms) == 0);
    room[1].bits = ENEMIES_AND_BOSSES;
    step(400);
    v = view_of(1, 4);
    assert(v.boss && v.started && v.total == 100 && v.remaining == 2000);
    room[1].bits = COOP_WORLD_BOSSES;
    coop_world_room(world[1], &room[1], clock_ms);
    assert(!has_view(1, 3) && has_view(1, 4) && object_of(1, 3)->listed_ms[1] == 0 && object_of(1, 4)->listed_ms[1]);
    step(100);
    assert(!has_view(1, 3) && has_view(1, 4) && hit(1, 3, 1) == 0 && coop_world_enemy_list(world[1], foe(3), LIFE4, 0, clock_ms) == 0);
    room[1].bits = ENEMIES_AND_BOSSES;
    step(400);
    v = view_of(1, 3);
    assert(!v.boss && v.started && v.total == 100 && v.remaining == 300);
    /* no bit for either class: both are gone */
    room[1].bits = COOP_WORLD_BREAKABLES;
    coop_world_room(world[1], &room[1], clock_ms);
    assert(!has_view(1, 3) && !has_view(1, 4) && object_of(1, 3)->listed_ms[1] == 0 && object_of(1, 4)->listed_ms[1] == 0);
    puts("PASS world bosses: bit 32 shares bosses alone or beside enemies, a boss is listed only by its own bit, its class is the first listing's, it keeps its owner for 60 s, never asks for a hand-over by distance, and leaves the election when the bit goes");
}

/* ---- bosses (round 3): a game lists its boss UNREADY until its game side says its copy is in the fight; the election never takes an unready game */

static void boss_readiness(void) {
    CoopWorldEnemyView v;
    /* A has the lowest session and lists unready, B lists ready: B owns the boss and A never claims it */
    join_all(BOSSES, BOSSES, AREA_X, AREA_X);
    step(16);
    load_boss_unready(1, 1, LIFE21);
    load_boss(2, 1, LIFE21);
    assert((object_of(1, 1)->flags[1] & COOP_OBJ_UNREADY) && (object_of(1, 1)->flags[1] & COOP_OBJ_BOSS));
    assert(!(object_of(2, 1)->flags[2] & COOP_OBJ_UNREADY) && (object_of(2, 1)->flags[2] & COOP_OBJ_BOSS));   /* the election is told at once, not at the next walk */
    step(4000);
    v = view_of(1, 1);
    assert(v.boss && !v.ready && view_of(2, 1).ready);
    assert(says_unready(1, 1, 1) && !says_unready(1, 1, 2) && says_unready(2, 1, 1) && !says_unready(2, 1, 2));   /* each engine hears both lists */
    assert(owner_of(1, 1) == 2 && owner_of(2, 1) == 2 && world[1]->owner.stats.claims[COOP_CLAIM_ELECTED] == 0);
    /* the game that becomes ready later does not take the boss from its owner: the owner changes only on loss */
    assert(coop_world_enemy_ready(world[1], foe(1), 1, clock_ms) == 1 && view_of(1, 1).ready);
    step(8000);
    assert(!says_unready(2, 1, 1) && owner_of(1, 1) == 2 && owner_of(2, 1) == 2 && world[1]->owner.stats.claims[COOP_CLAIM_ELECTED] == 0);
    leave(2);                                                                    /* and when the owner leaves, the ready game owns it */
    step(4000);
    assert(owner_of(1, 1) == 1);

    /* nobody ready: nobody owns the boss; the first game that says it is ready is elected at once, though it has the higher session */
    join_all(BOSSES, BOSSES, AREA_X, AREA_X);
    step(16);
    load_boss_unready(1, 2, LIFE21), load_boss_unready(2, 2, LIFE21);
    step(10000);
    assert(owner_of(1, 2) == 0 && owner_of(2, 2) == 0 && world[1]->owner.stats.claims[COOP_CLAIM_ELECTED] == 0 && world[2]->owner.stats.claims[COOP_CLAIM_ELECTED] == 0);
    assert(coop_world_enemy_ready(world[2], foe(2), 1, clock_ms) == 1);
    step(1500);
    assert(owner_of(1, 2) == 2 && owner_of(2, 2) == 2);

    /* ready is latched: a later "not ready" and a walk that still says UNREADY clear nothing; a ready word from the other game (its list, its owner's batch) makes
       no game ready, and a game that sees an owner is not ready by that */
    walk_flags[2][2] = COOP_OBJ_BOSS | COOP_OBJ_UNREADY;
    assert(coop_world_enemy_ready(world[2], foe(2), 0, clock_ms) == 1);
    step(1000);
    assert(view_of(2, 2).ready && !says_unready(2, 2, 2) && !says_unready(1, 2, 2) && owner_of(1, 2) == 2);
    step(5000);
    assert(!view_of(1, 2).ready && says_unready(1, 2, 1) && !says_unready(1, 2, 2) && says_unready(2, 2, 1));

    /* the visit: a wait (a member arrives or leaves) keeps it; the actor leaving, the game leaving the area, the world stopping and a new life each start it again */
    hold_rooms(300);
    accept_rooms(BOSSES);
    step(600);
    assert(view_of(2, 2).ready && !says_unready(2, 2, 2));
    assert(hit(2, 2, 1) == 2000);                          /* (a life that started: its entry is kept when the actor leaves) */
    unload(2, 2);
    load_boss_unready(2, 2, LIFE21);
    step(300);
    assert(has_view(2, 2) && !view_of(2, 2).ready && view_of(2, 2).started && says_unready(2, 2, 2));
    assert(coop_world_enemy_ready(world[2], foe(2), 1, clock_ms) == 1 && view_of(2, 2).ready);
    room[2].area = AREA_Y;
    step(300);
    room[2].area = AREA_X;
    step(500);
    assert(has_view(2, 2) && !view_of(2, 2).ready);
    assert(coop_world_enemy_ready(world[2], foe(2), 1, clock_ms) == 1 && view_of(2, 2).ready);
    room[2].bits = 0, room[2].holding = 0;
    step(100);
    assert(!world[2]->running);
    room[2].bits = BOSSES;
    step(500);
    assert(world[2]->running && has_view(2, 2) && !view_of(2, 2).ready);
    join_all(BOSSES, BOSSES, AREA_X, AREA_X);
    step(16);
    load_boss(2, 3, LIFE21);
    step(1000);
    assert(hit(2, 3, 21) == 0 && coop_world_enemy_kill(world[2], foe(3), clock_ms) == 1);
    unload(2, 3);
    load_boss_unready(2, 3, LIFE21);                       /* the next life of the boss: a new actor */
    step(300);
    v = view_of(2, 3);
    assert(!v.killed && !v.started && !v.ready);

    /* an ordinary enemy has no readiness (its walk's UNREADY goes to the election as it always did); an unlisted, gone or dead boss has none to latch */
    join_all(ENEMIES_AND_BOSSES, ENEMIES_AND_BOSSES, AREA_X, AREA_X);
    step(16);
    /* saying ready tells the election the walk's own flags again (a fight stays a fight), now without UNREADY */
    assert(coop_world_enemy_list(world[1], foe(9), LIFE21, COOP_OBJ_BOSS | COOP_OBJ_FIGHTING, clock_ms) == 1);
    assert(object_of(1, 9)->flags[1] == (COOP_OBJ_BOSS | COOP_OBJ_FIGHTING | COOP_OBJ_UNREADY));
    assert(coop_world_enemy_ready(world[1], foe(9), 1, clock_ms) == 1 && object_of(1, 9)->flags[1] == (COOP_OBJ_BOSS | COOP_OBJ_FIGHTING));
    assert(coop_world_enemy_list(world[1], foe(4), LIFE4, COOP_OBJ_UNREADY, clock_ms) == 1);
    assert(coop_world_enemy_ready(world[1], foe(4), 1, clock_ms) == 0 && !view_of(1, 4).ready && says_unready(1, 4, 1));
    assert(coop_world_enemy_ready(world[1], foe(5), 1, clock_ms) == 0);
    load_boss(1, 6, LIFE21);
    unload(1, 6);                                          /* (not started: the entry is forgotten) */
    assert(coop_world_enemy_ready(world[1], foe(6), 1, clock_ms) == 0);
    load_boss(1, 8, LIFE21);
    assert(hit(1, 8, 1) == 2000);
    unload(1, 8);                                          /* (started: remembered, not listed) */
    assert(coop_world_enemy_ready(world[1], foe(8), 1, clock_ms) == 0);
    load_boss_unready(1, 7, LIFE21);
    assert(hit(1, 7, 21) == 0 && coop_world_enemy_kill(world[1], foe(7), clock_ms) == 1);
    assert(coop_world_enemy_ready(world[1], foe(7), 1, clock_ms) == 0 && !view_of(1, 7).ready);
    join_all(0, 0, AREA_X, AREA_X);
    step(500);
    assert(!world[1]->running && coop_world_enemy_ready(world[1], foe(1), 1, clock_ms) == 0);
    puts("PASS world bosses: a boss is listed UNREADY until the game side says ready, an unready game is never elected, ready is latched for the visit (a later not-ready, a walk's UNREADY and another game's word change nothing) and starts again with a new actor, area or world, not with a wait");
}

/* ---- bosses (round 3): a boss's life is 100 + 100 (n - 1) percent for the n members that list it when its life starts (at most 800), and a hit counts with a carry */

static void boss_numbers(void) {
    static const unsigned on[13] = {100, 100, 200, 300, 400, 500, 600, 700, 800, 800, 800, 800, 800};   /* for 0, 1, 2 ... 12 listers */
    for (unsigned n = 0; n < 13; n++) {
        assert(coop_world_boss_pct(COOP_DIFFICULTY_AUTO, n) == on[n]);
        assert(coop_world_boss_pct(COOP_DIFFICULTY_OFF, n) == 100 && coop_world_boss_pct(2, n) == 100);   /* no value but 1 is on */
    }
    assert(coop_world_boss_pct(COOP_DIFFICULTY_AUTO, 64) == 800 && coop_world_boss_pct(COOP_DIFFICULTY_AUTO, 0xFFFFFFFFu) == 800);   /* (a ninth member cannot be: the cap says so anyway) */
    assert(COOP_OWNER_MEMBERS == 8 && coop_world_boss_pct(COOP_DIFFICULTY_AUTO, COOP_OWNER_MEMBERS) == COOP_WORLD_BOSS_PCT_MAX);
    /* the carry: (points * 10,000 + carry) / pct units and the remainder goes back */
    uint32_t c = 0;
    assert(coop_world_scaled_damage_carry(1, 300, 0, &c) == 33 && c == 100);                      /* 10,000 / 300 = 33 rest 100 */
    assert(coop_world_scaled_damage_carry(1, 300, c, &c) == 33 && c == 200);                      /* 10,100 / 300 = 33 rest 200 */
    assert(coop_world_scaled_damage_carry(1, 300, c, &c) == 34 && c == 0);                        /* 10,200 / 300 = 34: three hits count 100 */
    assert(coop_world_scaled_damage_carry(1, 800, 0, &c) == 12 && c == 400 && coop_world_scaled_damage_carry(1, 800, c, &c) == 13 && c == 0);
    assert(coop_world_scaled_damage_carry(0, 300, 123, &c) == 0 && c == 123);                      /* no damage: nothing counted, the carry stays */
    assert(coop_world_scaled_damage_carry(0, 300, 301, &c) == 0 && c == 0);                        /* a carry that is not below pct is no carry */
    assert(coop_world_scaled_damage_carry(1, 300, 300, &c) == 33 && c == 100);
    assert(coop_world_scaled_damage_carry(2, 140, 0, NULL) == 142);                                /* (carry_out may be NULL) */
    assert(coop_world_scaled_damage_carry(5, 0, 0, &c) == 500 && c == 0);                          /* a pct of 0 is taken as 100 */
    assert(coop_world_scaled_damage_carry(1u << 20, 100, 0, &c) == (1u << 20) * 100u && c == 0);   /* no overflow */
    assert(coop_world_scaled_damage_carry(0xFFFFFFFFu, 100, 0, &c) == 0xFFFFFFFFu && c == 0);      /* saturates, and keeps no carry of a number that is not true */
    assert(coop_world_scaled_damage_carry(0xFFFFFFFFu, 3, 2, &c) == 0xFFFFFFFFu && c == 0);
    /* over a fight, 1-point hits count exactly floor(points * 10,000 / pct): 21, 42, 63 ... 168 points take 2,100 units, where the plain floor of each hit needs
       21, 42, 64, 84, 105, 132, 150 and 175 (up to 4.8% more, at six to eight members) */
    static const unsigned plain[9] = {0, 21, 42, 64, 84, 105, 132, 150, 175};
    static const uint32_t mix[6] = {1, 3, 2, 1, 5, 2};
    for (unsigned n = 1; n <= 8; n++) {
        const unsigned pct = 100 * n;
        uint32_t carry = 0, sum = 0;
        unsigned hits = 0;
        while (sum < 2100) {
            sum += coop_world_scaled_damage_carry(1, pct, carry, &carry), hits++;
            assert(carry < pct && sum == (uint32_t)((uint64_t)hits * 10000 / pct));
        }
        assert(hits == 21 * n && sum == 2100);
        assert((2100 + coop_world_scaled_damage(1, pct) - 1) / coop_world_scaled_damage(1, pct) == plain[n]);
        carry = 0, sum = 0, hits = 0;                                                               /* mixed hits: the same exactness, and the kill is the first hit that reaches 21 n points */
        uint32_t points = 0, last = 0;
        while (sum < 2100) {
            last = mix[hits % 6];
            sum += coop_world_scaled_damage_carry(last, pct, carry, &carry), points += last, hits++;
            assert(carry < pct && sum == (uint32_t)((uint64_t)points * 10000 / pct));
        }
        assert(points >= 21 * n && points - last < 21 * n);
    }
    puts("PASS world bosses: a boss's life percentage is 100 + 100 per extra lister, at most 800, and the carry makes 21 n points of 1-point or mixed hits take it exactly (n = 1 to 8)");
}

/* One layer (game 1) and members that only list: a PRESENT pushed from member m says it lists the boss, so a fight at eight members needs eight lists and not eight
   games. Nothing is sent to anyone. */
enum { BOSS66 = 66, SOLO_SILENT = 0, SOLO_LISTS = 1, SOLO_IN_AREA = 2, SOLO_OTHER = 3 };
static struct { unsigned mode, status, flags; uint64_t area; } solo_peer[COOP_OWNER_MEMBERS + 1];
static uint32_t solo_seq[COOP_OWNER_MEMBERS + 1];

static void solo_send(unsigned m) {
    CoopOwnerPresent p;
    uint8_t b[64];
    memset(&p, 0, sizeof p);
    p.seq = ++solo_seq[m], p.area = solo_peer[m].area, p.status = (uint8_t)solo_peer[m].status;
    if (solo_peer[m].mode == SOLO_LISTS || solo_peer[m].mode == SOLO_OTHER) {
        p.n = 1, p.e[0].id = foe(solo_peer[m].mode == SOLO_LISTS ? BOSS66 : BOSS66 + 1), p.e[0].flags = (uint8_t)solo_peer[m].flags;
    }
    const size_t n = coop_owner_present_pack(b, sizeof b, &p);
    assert(n && coop_world_push(world[1], 0, (int)m, room[1].session[m], b, n, clock_ms));
}
static void solo_run(unsigned ms) {   /* game 1 runs; every member that has something to say says it every 250 ms */
    coop_world_room(world[1], &room[1], clock_ms);   /* (the room as the test changed it: who is accepted, this game's status) */
    for (unsigned t = 0; t < ms; t += 250) {
        for (unsigned m = 2; m <= COOP_OWNER_MEMBERS; m++)
            if (solo_peer[m].mode != SOLO_SILENT) solo_send(m);
        step(250);
    }
}
static void solo_start(unsigned members, unsigned diff, unsigned bits) {   /* game 1 and members 2..members (accepted, silent until they list) */
    reset();
    difficulty = diff;
    present[1] = 1;
    set_room(1, 1, bits, AREA_X);
    CoopWorldRoom *r = &room[1];
    r->accepted = 0;
    for (unsigned m = 2; m <= COOP_OWNER_MEMBERS; m++) {
        r->session[m] = 5000 + m;
        if (m <= members) r->accepted |= 1u << m;
        memset(&solo_peer[m], 0, sizeof solo_peer[m]);
        solo_peer[m].area = AREA_X, solo_seq[m] = 0;
    }
    coop_world_init(world[1], NULL);
    walk_ms[1] = 0;
    step(16);
    assert(world[1]->running);
}
static void solo_list(unsigned m, unsigned flags) { solo_peer[m].mode = SOLO_LISTS, solo_peer[m].flags = flags; }

static void boss_fight_table(void) {
    static const unsigned pct_of[9] = {0, 100, 200, 300, 400, 500, 600, 700, 800};
    static const uint32_t mix[6] = {1, 3, 2, 1, 5, 2};
    /* the whole fight at n = 1 to 8 members, with 1-point hits and with mixed ones, through the layer (the ledger, the percentage fixed at the first hit) */
    for (unsigned n = 1; n <= 8; n++)
        for (unsigned mixed = 0; mixed < 2; mixed++) {
            solo_start(n, COOP_DIFFICULTY_AUTO, BOSSES);
            load_boss(1, BOSS66, LIFE21);
            for (unsigned m = 2; m <= n; m++) solo_list(m, COOP_OBJ_BOSS | (m % 2 ? COOP_OBJ_UNREADY : 0));   /* (the odd ones are not ready: they count) */
            solo_run(500);
            CoopWorldEnemyView v = view_of(1, BOSS66);
            assert(!v.started && v.listers == n && v.pct == pct_of[n] && v.carry == 0 && v.boss && v.ready);
            uint32_t points = 0, d = 0;
            unsigned hits = 0;
            for (;;) {
                d = mixed ? mix[hits % 6] : 1;
                const uint32_t left = hit(1, BOSS66, d);
                points += d, hits++;
                v = view_of(1, BOSS66);
                assert(v.started && v.pct == pct_of[n] && v.carry < pct_of[n]);
                assert(own_total(1, BOSS66) == (uint32_t)((uint64_t)points * 10000 / pct_of[n]));
                if (!left) break;
                assert(points < 21 * n && v.remaining == 2100 - own_total(1, BOSS66));
            }
            assert(points >= 21 * n && points - d < 21 * n);
            if (!mixed) assert(hits == 21 * n);
            assert(v.remaining == 0);
        }
    /* rule 51 off: one shared life of 21 points whoever is there */
    solo_start(8, COOP_DIFFICULTY_OFF, BOSSES);
    load_boss(1, BOSS66, LIFE21);
    for (unsigned m = 2; m <= 8; m++) solo_list(m, COOP_OBJ_BOSS);
    solo_run(500);
    assert(view_of(1, BOSS66).listers == 8 && view_of(1, BOSS66).pct == 100);
    for (unsigned k = 1; k < 21; k++) assert(hit(1, BOSS66, 1) == 2100 - 100 * k);
    assert(hit(1, BOSS66, 1) == 0 && view_of(1, BOSS66).pct == 100);
    /* a ninth member cannot be: a list from member 9 is refused, a mask of accepted members above 8 adds nobody, and eight listers are 800% */
    solo_start(8, COOP_DIFFICULTY_AUTO, BOSSES);
    room[1].accepted |= 1u << 9 | 1u << 10 | 1u << 31;
    load_boss(1, BOSS66, LIFE21);
    for (unsigned m = 2; m <= 8; m++) solo_list(m, COOP_OBJ_BOSS);
    solo_run(500);
    CoopOwnerPresent p;
    uint8_t b[64];
    memset(&p, 0, sizeof p);
    p.seq = 1, p.area = AREA_X, p.n = 1, p.e[0].id = foe(BOSS66), p.e[0].flags = COOP_OBJ_BOSS;
    const size_t pn = coop_owner_present_pack(b, sizeof b, &p);
    const uint32_t refused = world[1]->stats.refused;
    assert(pn && coop_world_push(world[1], 0, 9, 5009, b, pn, clock_ms) == 0 && world[1]->stats.refused == refused + 1);
    solo_run(250);
    assert(view_of(1, BOSS66).listers == 8 && view_of(1, BOSS66).pct == 800);
    /* the caller's percentage at a life's start is kept within 100 and the class's cap; a life that started ignores it */
    solo_start(2, COOP_DIFFICULTY_AUTO, BOSSES);
    load_boss(1, BOSS66, LIFE21), load_boss(1, BOSS66 + 1, LIFE21), load_boss(1, BOSS66 + 2, LIFE21), load_boss(1, BOSS66 + 3, LIFE21);
    solo_run(250);
    assert(coop_world_enemy_hit(world[1], foe(BOSS66), 1, 1000, clock_ms) == 2100 - 12 && view_of(1, BOSS66).pct == 800 && own_total(1, BOSS66) == 12);
    assert(coop_world_enemy_hit(world[1], foe(BOSS66 + 1), 1, 50, clock_ms) == 2000 && view_of(1, BOSS66 + 1).pct == 100);
    assert(coop_world_enemy_hit(world[1], foe(BOSS66 + 2), 1, 400, clock_ms) == 2075 && view_of(1, BOSS66 + 2).pct == 400 && own_total(1, BOSS66 + 2) == 25);
    assert(coop_world_enemy_hit(world[1], foe(BOSS66), 1, 100, clock_ms) == 2100 - 25 && view_of(1, BOSS66).pct == 800 && view_of(1, BOSS66).carry == 0);   /* the started life's own percentage: 12, then 13 */
    assert(coop_world_enemy_hit(world[1], foe(BOSS66 + 3), 1, 0, clock_ms) == 2000 && view_of(1, BOSS66 + 3).pct == 100);   /* (0: the members that list it: this game alone) */
    puts("PASS world bosses: the whole fight at 1 to 8 members, 1-point and mixed hits, takes exactly 21 n points through the layer; rule 51 off is 100%; a ninth member is refused; the caller's percentage is kept within 100 and 800");
}

static void boss_who_is_counted(void) {
    CoopWorldEnemyView v;
    /* the members that list the boss and are fit, this game included, ready or not: not the players that are only in the area, those that list another thing, those in another
       area, those that are paused, those whose listing lapsed */
    solo_start(8, COOP_DIFFICULTY_AUTO, BOSSES);
    load_boss(1, BOSS66, LIFE21);
    solo_list(2, COOP_OBJ_BOSS | COOP_OBJ_UNREADY);
    solo_peer[3].mode = SOLO_IN_AREA;
    solo_peer[4].mode = SOLO_OTHER;
    solo_list(5, COOP_OBJ_BOSS), solo_peer[5].area = AREA_Y;
    solo_list(6, COOP_OBJ_BOSS), solo_peer[6].status = COOP_OWNER_ST_PAUSED;
    solo_list(7, COOP_OBJ_BOSS);
    solo_send(7);
    solo_peer[7].mode = SOLO_SILENT;                                                               /* (it said it once) */
    solo_run(1000);
    v = view_of(1, BOSS66);
    assert(!v.started && v.listers == 3 && v.pct == 300);                                          /* this game, member 2 and member 7 */
    assert(coop_world_players(world[1]) == 5);                                                     /* (the area counts this game and members 2, 3, 4 and 7: not what a boss counts) */
    solo_run(6000);                                                                                /* member 7's listing lapses with its last list (6 s): it is no lister (the election's question) ... */
    v = view_of(1, BOSS66);
    assert(v.listers == 2 && v.pct == 300 && coop_world_players(world[1]) == 5);                   /* ... but it went silent, not away: it still counts for the percentage, boss and area */
    solo_run(6500);
    v = view_of(1, BOSS66);
    assert(v.listers == 2 && v.pct == 300 && coop_world_players(world[1]) == 5);                   /* 13.5 s after its last list */
    solo_run(2000);                                                                                /* 15.5 s: the grace is over */
    v = view_of(1, BOSS66);
    assert(v.listers == 2 && v.pct == 200 && coop_world_players(world[1]) == 4);
    room[1].status = COOP_OWNER_ST_PAUSED;                                                         /* this game paused: it is no lister itself */
    solo_run(500);
    assert(view_of(1, BOSS66).listers == 1 && view_of(1, BOSS66).pct == 100);
    room[1].status = 0;
    solo_list(3, COOP_OBJ_BOSS), solo_peer[6].status = 0;
    solo_run(1000);
    assert(view_of(1, BOSS66).listers == 4 && view_of(1, BOSS66).pct == 400);                      /* a member that lists it counts before the first hit */
    /* the first hit takes the count it finds, and nobody who comes or goes after it changes that */
    solo_peer[3].mode = SOLO_SILENT, solo_peer[6].mode = SOLO_SILENT, solo_peer[5].mode = SOLO_SILENT;
    room[1].accepted &= ~(1u << 3 | 1u << 6);
    solo_run(500);
    assert(view_of(1, BOSS66).listers == 2 && view_of(1, BOSS66).pct == 200);
    assert(hit(1, BOSS66, 1) == 2050 && view_of(1, BOSS66).pct == 200 && view_of(1, BOSS66).started);
    for (unsigned m = 3; m <= 8; m++) solo_list(m, COOP_OBJ_BOSS), solo_peer[m].area = AREA_X, solo_peer[m].status = 0;
    room[1].accepted |= 1u << 3 | 1u << 5 | 1u << 6;
    solo_run(1000);
    v = view_of(1, BOSS66);
    assert(v.listers == 8 && v.pct == 200);                                                        /* six joined: the life stays at 200% */
    assert(hit(1, BOSS66, 1) == 2000 && own_total(1, BOSS66) == 100);
    for (unsigned m = 2; m <= 8; m++) solo_peer[m].mode = SOLO_SILENT;
    room[1].accepted = 0;
    solo_run(500);
    v = view_of(1, BOSS66);
    assert(v.listers == 1 && v.pct == 200);                                                        /* all of them left: still 200% */
    for (unsigned k = 3; k <= 42; k++) assert(hit(1, BOSS66, 1) == 2100 - 50 * k);
    assert(own_total(1, BOSS66) == 2100 && view_of(1, BOSS66).remaining == 0);                     /* 42 points in all: 2,100 units at 50 each */
    /* a life another game began starts here at the count this game sees now (the first remote total) */
    solo_start(8, COOP_DIFFICULTY_AUTO, BOSSES);
    load_boss(1, BOSS66, LIFE21);
    solo_list(2, COOP_OBJ_BOSS), solo_list(3, COOP_OBJ_BOSS | COOP_OBJ_UNREADY);
    solo_run(500);
    uint8_t m[400];
    const size_t mn = damage_of(m, sizeof m, AREA_X, BOSS66, 1, room[1].session[2], 100);
    assert(mn && coop_world_push(world[1], 1, 2, room[1].session[2], m, mn, clock_ms));
    solo_run(250);
    v = view_of(1, BOSS66);
    assert(v.started && v.total == 100 && v.pct == 300 && v.listers == 3);
    assert(hit(1, BOSS66, 1) == 2100 - 100 - 33 && view_of(1, BOSS66).pct == 300 && view_of(1, BOSS66).carry == 100);
    /* the boss dies (its owner's own death flow), the actor goes and a new one is listed: a new life, with no carry of the old one's 200 */
    assert(owner_of(1, BOSS66) == 1 && coop_world_enemy_kill(world[1], foe(BOSS66), clock_ms) == 1);
    unload(1, BOSS66);
    load_boss(1, BOSS66, LIFE21);
    solo_run(500);
    v = view_of(1, BOSS66);
    assert(!v.started && !v.killed && v.carry == 0);
    assert(hit(1, BOSS66, 1) == 2100 - 33 && view_of(1, BOSS66).carry == 100 && own_total(1, BOSS66) == 33);   /* 33, not 34 */
    puts("PASS world bosses: the count is the fit members that list the boss, this game and the unready included, fixed at the life's first total (own or remote) whoever joins or leaves; a new life starts with no carry");
}

static void boss_fight_in_two_and_three_games(void) {
    /* two games: each hit counts 50 units at 200%, 42 points take the boss, whoever strikes */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21), load_boss(2, 5, LIFE21);
    step(4000);
    assert(view_of(1, 5).listers == 2 && view_of(2, 5).listers == 2 && view_of(1, 5).pct == 200 && view_of(2, 5).pct == 200);
    assert(!view_of(1, 5).provisional && view_of(2, 5).provisional);                                  /* (the copy's own count stands in until the owner's life has a percentage to tell) */
    unsigned hits = 0;
    while (view_of(1, 5).remaining) {
        hit(1 + hits % 2, 5, 1), hits++;
        step(250);
        assert(hits <= 100);
    }
    assert(hits == 42 && view_of(2, 5).remaining == 0 && view_of(1, 5).pct == 200 && view_of(2, 5).pct == 200);
    /* three games, a third that only lists: each striker's carry is its own, so A's 32 points count 1,066 and B's 31 count 1,033 (2,099 of 2,100): the boss needs the
       64th point, where one player alone would need 63 (and the plain floor of each hit leaves 21 units after 63) */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    present[3] = 1;
    set_room(3, 1, BOSSES, AREA_X);
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21), load_boss(2, 5, LIFE21), load_boss(3, 5, LIFE21);
    step(4000);
    assert(view_of(1, 5).listers == 3 && view_of(2, 5).listers == 3 && view_of(3, 5).listers == 3 && view_of(1, 5).pct == 300 && view_of(3, 5).pct == 300);
    hits = 0;
    while (view_of(1, 5).remaining) {
        hit(1 + hits % 2, 5, 1), hits++;
        step(250);
        assert(hits <= 100);
        if (hits == 63) assert(view_of(1, 5).remaining == 1 && view_of(2, 5).remaining == 1 && own_total(1, 5) == 1066 && own_total(2, 5) == 1033);
    }
    assert(hits == 64 && view_of(3, 5).remaining == 0);
    /* the three of them strike in turn: 21 points each count 700 units each (a multiple of 3 points needs no carry), and the 63rd point kills */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    present[3] = 1;
    set_room(3, 1, BOSSES, AREA_X);
    refresh_rooms();
    step(16);
    load_boss(1, 6, LIFE21), load_boss(2, 6, LIFE21), load_boss(3, 6, LIFE21);
    step(4000);
    hits = 0;
    while (view_of(1, 6).remaining) {
        hit(1 + hits % 3, 6, 1), hits++;
        step(250);
        assert(hits <= 100);
    }
    assert(hits == 63 && own_total(1, 6) == 700 && own_total(2, 6) == 700 && own_total(3, 6) == 700);
    puts("PASS world bosses: two and three games share one life of 2,100 units at 200% and 300%: 42 points, and 63 or 64 with the carry each player keeps of its own");
}

/* ---- the owner tells a game that lists an enemy what it may not know of the life: every player's total (also of players that are gone) and the life's percentage.
   (Round 2 had the hole for the Deku Baba: a game that listed an enemy mid-life learned another player's total only at that player's next hit, and started the
   life at its own count of the players.) */

static uint32_t seeds_sent(int g) { return world[g]->stats.seeds_sent; }

static void seed_baba_late_lister(void) {
    CoopWorldEnemyView v;
    /* A hits a Baba three times alone (100%); B, in another area, enters A's area later and lists it: B has the totals (A tells its own total to whoever enters)
       but would start the life at its own count of two players (140%): it takes A's percentage from the owner's seed, once, and its own hit counts what A's do */
    join_lossless(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_Y);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    load(1, 0, LIFE4);
    step(3000);
    assert(hit(1, 0, 1) == 300 && hit(1, 0, 1) == 200 && hit(1, 0, 1) == 100 && view_of(1, 0).pct == 100);
    step(600);
    room[2].area = AREA_X;                                   /* B enters the area, and has not listed the enemy */
    step(3000);
    until_players(1, 2), until_players(2, 2);
    assert(total_of(2, 0) == 300 && seeds_sent(1) == 0);     /* (a member that is only in the area is not told) */
    load(2, 0, LIFE4);
    step(2000);
    v = view_of(2, 0);
    assert(v.started && v.pct == 100 && v.total == 300 && v.remaining == 100 && v.owner == 1);
    assert(seeds_sent(1) == 1 && world[2]->stats.seeds_taken == 1 && seeds_sent(2) == 0);
    assert(!v.provisional && world[2]->stats.pct_replaced == 1);   /* (its own count was 140%: the owner's 100% replaced it, and that is counted) */
    step(20000);
    assert(seeds_sent(1) == 1);                              /* once */
    assert(hit(2, 0, 1) == 0);                               /* B's hit counts 100 units, not 71: the Baba is dead */
    puts("PASS world seed: a game that lists an enemy mid-life is told the totals and the life's percentage by the owner, once, and its own hit counts as the owner's do");
}

static void seed_percentage_of_the_owner(void) {
    /* A and C are in the area (two players, 140%), A starts the life; B enters later (three players: its own count is 180%) and lists it: it takes 140% */
    join_lossless(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_Y);
    difficulty = COOP_DIFFICULTY_AUTO;
    present[3] = 1;
    set_room(3, 1, COOP_WORLD_ENEMIES, AREA_X);
    refresh_rooms();
    load(1, 0, LIFE4), load(3, 0, LIFE4);
    step(3000);
    assert(view_of(1, 0).pct == 140 && hit(1, 0, 1) == 329);
    step(600);
    room[2].area = AREA_X;
    step(3000);
    until_players(1, 3), until_players(2, 3);
    load(2, 0, LIFE4);
    step(2000);
    CoopWorldEnemyView v = view_of(2, 0);
    assert(v.started && v.pct == 140 && v.total == 71 && v.remaining == 329 && own_total(1, 0) == 71);
    assert(hit(2, 0, 1) == 258);                              /* 71 more, not 55 */
    puts("PASS world seed: a late lister takes the owner's percentage for the life, not its own count of the players");
}

static void seed_departed_players_total(void) {
    /* A and C hit a Baba, C's game closes; B enters the area later and lists it: only A's ledger still holds C's total, and a total is told once by its own player */
    join_lossless(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_Y);
    present[3] = 1;
    set_room(3, 1, COOP_WORLD_ENEMIES, AREA_X);
    refresh_rooms();
    load(1, 0, LIFE4), load(3, 0, LIFE4);
    step(3000);
    assert(hit(1, 0, 1) == 300 && hit(3, 0, 1) >= 200);
    step(600);
    assert(total_of(1, 0) == 200 && total_of(3, 0) == 200);
    leave(3);
    step(3000);
    room[2].area = AREA_X;
    step(3000);
    until_players(1, 2), until_players(2, 2);
    load(2, 0, LIFE4);
    step(3000);
    CoopWorldEnemyView v = view_of(2, 0);
    assert(v.started && v.total == 200 && v.remaining == 200 && coop_ledger_player_total(&world[2]->ledger, foe(0), SESSION[3]) == 100);
    puts("PASS world seed: the totals of a player that is gone reach a game that lists the enemy later, from the owner's ledger");
}

static void seed_boss_late_lister(void) {
    /* a boss: A fights alone (100%), B enters later with its copy asleep (unready, its own count would be 200%): it is seeded all the same, takes 100%, and once ready its hit counts 100 */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_Y);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21);
    step(3000);
    assert(hit(1, 5, 1) == 2000 && hit(1, 5, 1) == 1900 && hit(1, 5, 1) == 1800 && view_of(1, 5).pct == 100);
    step(600);
    room[2].area = AREA_X;
    step(3000);
    assert(seeds_sent(1) == 0);
    load_boss_unready(2, 5, LIFE21);
    step(2000);
    CoopWorldEnemyView v = view_of(2, 5);
    assert(v.started && v.pct == 100 && v.total == 300 && v.remaining == 1800 && !v.ready && v.owner == 1 && v.listers == 2);
    assert(seeds_sent(1) == 1 && world[2]->stats.seeds_taken == 1);
    assert(coop_world_enemy_ready(world[2], foe(5), 1, clock_ms) == 1);
    assert(hit(2, 5, 1) == 1700 && own_total(2, 5) == 100);
    /* a later seed from the owner changes the percentage (the owner's is the life's) and restarts this game's carry */
    uint8_t sb[400];
    size_t sn = seed_msg_of(sb, sizeof sb, AREA_X, 5, 1, 300, 9990, 10);
    assert(sn && push_to(2, 1, 1, sb, sn));
    step(50);
    assert(view_of(2, 5).pct == 300 && hit(2, 5, 1) == 2100 - 410 - 33 && view_of(2, 5).carry == 100);
    sn = seed_msg_of(sb, sizeof sb, AREA_X, 5, 1, 800, 9991, 1);
    assert(sn && push_to(2, 1, 1, sb, sn));
    step(50);
    assert(view_of(2, 5).pct == 800 && view_of(2, 5).carry == 0);
    assert(world[2]->stats.pct_replaced == 0);                     /* (a percentage that was the owner's already is not a provisional one: nothing is counted) */
    puts("PASS world seed: a boss's late lister, unready, takes the owner's totals and 100%; its hit once ready counts 100 units, not the 50 of its own count");
}

static void seed_reliable_once_and_again(void) {
    /* the session has no room for an event when B lists: the seed is not marked as sent and goes when there is room; a game that leaves and comes back is told again */
    join_lossless(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    load(1, 0, LIFE4);
    step(3000);
    assert(hit(1, 0, 1) == 329);
    step(600);
    net_full = 1;
    load(2, 0, LIFE4);
    step(1000);
    assert(seeds_sent(1) == 0 && world[2]->stats.seeds_taken == 0);
    net_full = 0;
    step(1000);
    assert(seeds_sent(1) == 1 && world[2]->stats.seeds_taken == 1);
    leave(2);
    step(8000);
    present[2] = 1;
    restart(2);
    refresh_rooms();
    step(4000);
    assert(seeds_sent(1) == 2 && view_of(2, 0).started && view_of(2, 0).total == 71);
    /* a new life of the same enemy is told again: the Baba dies (its owner's death flow), both actors go and are listed again, and A's first hit of the next life starts it */
    assert(hit(1, 0, 3) == 115 && hit(1, 0, 3) == 0 && coop_world_enemy_kill(world[1], foe(0), clock_ms) == 1);
    step(1000);
    unload(1, 0), unload(2, 0);
    step(100);
    load(1, 0, LIFE4), load(2, 0, LIFE4);
    step(3000);
    assert(hit(1, 0, 1) == 329);
    step(1500);
    assert(seeds_sent(1) == 3 && view_of(2, 0).total == 71);
    /* a copy tells nobody, an owner that comes tells each lister once: C and B list a started life that A owns; A leaves and B, the owner now, tells C */
    join_lossless(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    present[3] = 1;
    set_room(3, 1, COOP_WORLD_ENEMIES, AREA_X);
    refresh_rooms();
    for (int g = 1; g <= 3; g++) load(g, 0, LIFE4);
    step(4000);
    assert(owner_of(1, 0) == 1 && owner_of(2, 0) == 1 && owner_of(3, 0) == 1);
    assert(hit(1, 0, 1) == 300);
    step(1500);
    assert(seeds_sent(1) == 2 && seeds_sent(2) == 0 && seeds_sent(3) == 0 && world[2]->stats.seeds_taken == 1 && world[3]->stats.seeds_taken == 1);
    leave(1);
    step(6000);
    assert(owner_of(2, 0) == 2 && owner_of(3, 0) == 2 && seeds_sent(2) == 1 && seeds_sent(3) == 0 && world[3]->stats.seeds_taken == 2);
    step(10000);
    assert(seeds_sent(2) == 1);
    puts("PASS world seed: a seed the session had no room for is sent when it has, a game that comes back is told again, a copy tells nobody and a new owner tells each lister once");
}

static void seed_forged_and_held(void) {
    uint8_t b[400];
    join_lossless(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    load(1, 0, LIFE4), load(2, 0, LIFE4);
    step(3000);
    assert(hit(1, 0, 1) == 329);
    step(1000);
    assert(owner_of(1, 0) == 1 && view_of(2, 0).pct == 140 && total_of(2, 0) == 71);
    const uint32_t taken = world[2]->stats.seeds_taken, refused = world[2]->stats.refused;
    /* from the owner: a total of any session merges, and the percentage becomes this game's */
    size_t n = seed_msg_of(b, sizeof b, AREA_X, 0, 1, 180, 9999, 50);
    assert(n && push_to(2, 1, 1, b, n));
    step(50);
    assert(world[2]->stats.seeds_taken == taken + 1 && coop_ledger_player_total(&world[2]->ledger, foe(0), 9999) == 50 && view_of(2, 0).pct == 180);
    /* a percentage the class does not allow, a truncated message, another area, an enemy this game does not list, another life: nothing is taken */
    n = seed_msg_of(b, sizeof b, AREA_X, 0, 1, 500, 9998, 50);
    assert(n && push_to(2, 1, 1, b, n));
    step(50);
    assert(world[2]->stats.refused == refused + 1 && coop_ledger_player_total(&world[2]->ledger, foe(0), 9998) == 0 && view_of(2, 0).pct == 180);
    n = seed_msg_of(b, sizeof b, AREA_X, 0, 1, 200, 9998, 50);
    assert(n && push_to(2, 1, 1, b, n - 1));
    step(50);
    assert(world[2]->stats.refused == refused + 2 && coop_ledger_player_total(&world[2]->ledger, foe(0), 9998) == 0 && view_of(2, 0).pct == 180);
    n = seed_msg_of(b, sizeof b, AREA_Y, 0, 1, 200, 9998, 50);
    assert(n && push_to(2, 1, 1, b, n));
    n = seed_msg_of(b, sizeof b, AREA_X, 9, 1, 200, 9998, 50);
    assert(n && push_to(2, 1, 1, b, n));
    step(50);
    assert(world[2]->stats.refused == refused + 2 && world[2]->stats.seeds_taken == taken + 1 && total_of(2, 9) == 0 && view_of(2, 0).pct == 180);
    n = seed_msg_of(b, sizeof b, AREA_X, 0, 5, 300, 9998, 50);
    assert(n && push_to(2, 1, 1, b, n));
    step(50);
    assert(view_of(2, 0).pct == 180 && coop_ledger_player_total(&world[2]->ledger, foe(0), 9998) == 0);   /* (the totals of a life that is not this one wait for its kill) */
    /* from a member that is not the owner: counted, nothing taken; B tells A (the owner) a total and a percentage of its own */
    n = seed_msg_of(b, sizeof b, AREA_X, 0, 1, 300, 9997, 999);
    assert(n && push_to(1, 2, 1, b, n));
    step(50);
    assert(world[1]->stats.seeds_unproven == 1 && coop_ledger_player_total(&world[1]->ledger, foe(0), 9997) == 0 && view_of(1, 0).pct == 140);
    /* more than the sender's allowance: the rest is dropped */
    const uint32_t limited = world[2]->stats.limited;
    n = seed_msg_of(b, sizeof b, AREA_X, 0, 1, 180, 9999, 50);
    for (unsigned i = 0; i < 24; i++) assert(push_to(2, 1, 1, b, n));
    step(8);
    for (unsigned i = 0; i < 24; i++) assert(push_to(2, 1, 1, b, n));
    step(8);
    assert(world[2]->stats.limited > limited);
    /* an owner this game has not heard yet: the seed waits for its claim, then is taken */
    step(3000);
    load(1, 3, LIFE4), load(2, 3, LIFE4);
    n = seed_msg_of(b, sizeof b, AREA_X, 3, 1, 220, 9996, 40);
    const uint32_t waited = world[2]->stats.waited;
    assert(owner_of(2, 3) == 0 && n && push_to(2, 1, 1, b, n));
    step(8);
    assert(world[2]->stats.waited == waited + 1 && coop_ledger_player_total(&world[2]->ledger, foe(3), 9996) == 0);
    step(3000);
    assert(owner_of(2, 3) == 1 && coop_ledger_player_total(&world[2]->ledger, foe(3), 9996) == 40 && view_of(2, 3).pct == 220);
    /* a life that is over takes nothing: enemy 4 is killed by its owner's death flow, and a seed for it arrives */
    load(1, 4, LIFE4), load(2, 4, LIFE4);
    step(3000);
    assert(hit(1, 4, 3) == 186 && hit(1, 4, 3) == 0 && coop_world_enemy_kill(world[1], foe(4), clock_ms) == 1);
    step(1000);
    assert(view_of(2, 4).killed);
    const uint32_t taken_dead = world[2]->stats.seeds_taken, waited_dead = world[2]->stats.waited, unproven_dead = world[2]->stats.seeds_unproven;
    n = seed_msg_of(b, sizeof b, AREA_X, 4, 1, 260, 9990, 50);
    assert(n && push_to(2, 1, 1, b, n));
    step(50);
    assert(world[2]->stats.seeds_taken == taken_dead && total_of(2, 4) == 0);
    assert(world[2]->stats.waited == waited_dead && world[2]->stats.seeds_unproven == unproven_dead);   /* (nothing to wait for, nothing to doubt: it is simply over) */
    /* a seed from a member this game has not heard say it is in this area waits for that, then is dropped: A is in X, B in Y; a seed for Y's enemy from A */
    join_lossless(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_Y);
    refresh_rooms();
    load(2, 0, LIFE4);
    step(3000);
    const uint32_t waited_away = world[2]->stats.waited, expired_away = world[2]->stats.expired, unproven_away = world[2]->stats.seeds_unproven;
    n = seed_msg_of(b, sizeof b, AREA_Y, 0, 1, 200, 9995, 50);
    assert(n && push_to(2, 1, 1, b, n));
    step(8);
    assert(world[2]->stats.waited == waited_away + 1 && world[2]->stats.seeds_unproven == unproven_away && total_of(2, 0) == 0);
    step(3500);
    assert(world[2]->stats.expired == expired_away + 1 && world[2]->stats.seeds_unproven == unproven_away && total_of(2, 0) == 0);
    puts("PASS world seed: a seed is taken only from the member this game knows as the owner, for the life and the enemy it lists, with a percentage its class allows, within the sender's allowance; one that comes before the owner's claim waits for it");
}

static void handover_state_carries_the_percentage(void) {
    uint8_t b[400];
    join_lossless(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    load(1, 0, LIFE4), load(2, 0, LIFE4);
    step(3000);
    assert(hit(1, 0, 1) == 329);
    step(600);
    uint32_t epoch = 0;
    assert(coop_owner_owner(&world[1]->owner, foe(0), &epoch) == 1);
    const size_t n = ask_of(b, sizeof b, 0, epoch);
    assert(n && push_to(1, 2, 1, b, n));
    clock_ms += 8;
    coop_world_frame(world[1], clock_ms);
    assert(world[1]->stats.handovers_given == 1);
    unsigned found = 0;
    for (unsigned i = 0; i < net_n; i++) {   /* the state A answers with, before the network delivers it */
        CoopOwnerState s;
        CoopLedgerSeedMsg m;
        if (net[i].to != 2 || net[i].from != 1 || !coop_owner_state_parse(net[i].bytes, net[i].n, &s) || s.refused) continue;
        assert(s.n && coop_ledger_seed_msg_parse(s.state, s.n, &m));
        assert(m.pct == 140 && m.gen == 1 && m.n == 1 && m.e[0].session == SESSION[1] && m.e[0].total == 71);
        found++;
    }
    assert(found == 1);
    puts("PASS world seed: a hand-over's state is the same seed: every player's total and the life's percentage");
}

/* ---- a boss's life that nobody that is ready is in any more ends without a death (RESET) */

static uint32_t resets_sent(int g) { return world[g]->stats.resets_sent; }
static uint32_t abandoned_of(int g, unsigned k) { return coop_ledger_abandoned(&world[g]->ledger, foe(k)); }
static uint32_t killed_of(int g, unsigned k) { return coop_ledger_killed(&world[g]->ledger, foe(k)); }

static void abandon_an_orphaned_boss(void) {
    /* A is ready and fights; B passed the door but its Gohma has not woken (unready, its copy keeps full life). A leaves: nobody that is ready is in the fight */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21), load_boss_unready(2, 5, LIFE21);
    step(4000);
    assert(view_of(1, 5).listers == 2 && view_of(1, 5).gen == 1 && hit(1, 5, 1) == 2050 && hit(1, 5, 1) == 2000);
    step(1000);
    CoopWorldEnemyView v = view_of(2, 5);
    assert(v.started && !v.ready && v.total == 100 && v.gen == 1 && v.pct == 200 && v.owner == 1);
    leave(1);
    step(19000);
    assert(resets_sent(2) == 0 && view_of(2, 5).started && view_of(2, 5).gen == 1 && total_of(2, 5) == 100 && abandoned_of(2, 5) == 0);
    step(1500);
    assert(resets_sent(2) == 1);
    v = view_of(2, 5);
    assert(v.gen == 2 && !v.started && v.total == 0 && v.remaining == 2100 && v.pct == 100 && v.carry == 0 && !v.killed && !v.ready);
    assert(abandoned_of(2, 5) == 1 && killed_of(2, 5) == 0);
    step(30000);                                                                                 /* a life with no totals is not abandoned again */
    assert(resets_sent(2) == 1 && view_of(2, 5).gen == 2);
    /* the area is left and entered again: the generation is kept (the totals are not) */
    room[2].area = AREA_Y;
    step(500);
    room[2].area = AREA_X;
    step(500);
    assert(view_of(2, 5).gen == 2 && !view_of(2, 5).started && total_of(2, 5) == 0);
    /* A comes back as a new game of its own: the comparison of the sets tells it the life ended, and its hit starts a new life of full capacity */
    present[1] = 1;
    refresh_rooms();
    restart(1);
    step(16);
    load_boss(1, 5, LIFE21);
    step(4000);
    v = view_of(1, 5);
    assert(v.gen == 2 && !v.started && v.total == 0 && v.remaining == 2100 && abandoned_of(1, 5) == 1 && killed_of(1, 5) == 0);
    assert(hit(1, 5, 1) == 2050);
    step(1000);
    v = view_of(2, 5);
    assert(v.started && v.total == 50 && v.gen == 2 && v.pct == 200 && resets_sent(2) == 1 && resets_sent(1) == 0);
    puts("PASS world bosses: a boss that only an unready game still lists ends its life without a death after 20 s (a RESET), nothing is killed, the generation is kept across an area and a game that comes back is told");
}

static void abandon_waits_while_a_ready_member_is_there(void) {
    /* the 20 s start again whenever a ready member lists it, and a game that is ready, a life that has not started and an ordinary enemy are never abandoned */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21), load_boss_unready(2, 5, LIFE21);
    step(4000);
    assert(hit(1, 5, 1) == 2050);
    step(1000);
    assert(view_of(2, 5).started && !view_of(2, 5).ready);
    leave(1);
    step(15000);
    set_room(3, 1, BOSSES, AREA_X);
    refresh_rooms();
    step(16);
    load_boss(3, 5, LIFE21);
    step(10000);                                                                                 /* 25 s since A left, a ready game has been there for 10 */
    assert(resets_sent(2) == 0 && view_of(2, 5).gen == 1 && view_of(2, 5).started);
    leave(3);
    step(19000);
    assert(resets_sent(2) == 0 && view_of(2, 5).gen == 1 && view_of(2, 5).started);
    step(2000);
    assert(resets_sent(2) == 1 && view_of(2, 5).gen == 2 && !view_of(2, 5).started);
    /* a ready game that is alone with its fight keeps it: the other game left */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21), load_boss(2, 5, LIFE21);
    step(4000);
    assert(hit(1, 5, 1) == 2050);
    step(1000);
    leave(2);
    step(40000);
    assert(resets_sent(1) == 0 && view_of(1, 5).gen == 1 && view_of(1, 5).started && view_of(1, 5).total == 50);
    /* nobody has hit: no life has started, nothing to end */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    refresh_rooms();
    step(16);
    load_boss_unready(1, 5, LIFE21), load_boss_unready(2, 5, LIFE21);
    step(40000);
    assert(resets_sent(1) == 0 && resets_sent(2) == 0 && view_of(1, 5).gen == 1 && view_of(2, 5).gen == 1 && !view_of(1, 5).started);
    /* an ordinary enemy is never abandoned: its owner leaves and the next lister owns the life */
    join_lossless(ENEMIES_AND_BOSSES, ENEMIES_AND_BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    load(1, 0, LIFE4), load(2, 0, LIFE4);
    step(4000);
    assert(hit(1, 0, 1) == 329);
    step(1000);
    leave(1);
    step(40000);
    assert(resets_sent(2) == 0 && view_of(2, 0).gen == 1 && view_of(2, 0).started && owner_of(2, 0) == 2 && total_of(2, 0) == 71);
    /* a game whose walk no longer lists the boss does not end its life */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21), load_boss_unready(2, 5, LIFE21);
    step(4000);
    assert(hit(1, 5, 1) == 2050);
    step(1000);
    assert(view_of(2, 5).started);
    unload(2, 5);
    leave(1);
    step(40000);
    assert(resets_sent(2) == 0 && abandoned_of(2, 5) == 0 && killed_of(2, 5) == 0);
    /* two games that are both unready and alone with it end it each (the same generation: nothing is ended twice) */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    set_room(3, 1, BOSSES, AREA_X);
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21), load_boss_unready(2, 5, LIFE21), load_boss_unready(3, 5, LIFE21);
    step(4000);
    assert(hit(1, 5, 1) == 2067);                                                                /* 300%: 33 units */
    step(1000);
    assert(view_of(2, 5).started && view_of(3, 5).started && view_of(2, 5).pct == 300);
    leave(1);
    step(19000);
    assert(resets_sent(2) == 0 && resets_sent(3) == 0 && view_of(2, 5).gen == 1 && view_of(3, 5).gen == 1);
    step(2500);
    for (int g = 2; g <= 3; g++)
        assert(view_of(g, 5).gen == 2 && !view_of(g, 5).started && total_of(g, 5) == 0 && abandoned_of(g, 5) == 1 && killed_of(g, 5) == 0);
    assert(resets_sent(2) + resets_sent(3) >= 1);
    puts("PASS world bosses: the 20 s start again with a ready member, and a ready game, a game that does not list it, a life that has not started and an ordinary enemy are never abandoned; two unready games end it once");
}

static void abandon_waits_while_a_ready_member_is_downed(void) {
    /* K11: a ready member that is downed owns nothing (it is unfit) but is not gone: it may be got up, so the 20 s do not start while it bleeds out. A dead one, one that
       left and a downed one that lists it unready do not hold the fight: the old rule, where nobody is downed, is the one the tests above pin */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21), load_boss_unready(2, 5, LIFE21);
    step(4000);
    assert(hit(1, 5, 1) == 2050);
    step(1000);
    assert(view_of(2, 5).started && !view_of(2, 5).ready);
    room[1].status = COOP_OWNER_ST_DOWNED;
    step(60000);                                                                                 /* a bleed-out of 45 s and more: A is there, ready, and may get up */
    assert(resets_sent(2) == 0 && view_of(2, 5).gen == 1 && view_of(2, 5).started && total_of(2, 5) == 50);
    room[1].status = 0;                                                                          /* A is up: fit again, the fight goes on */
    step(30000);
    assert(resets_sent(2) == 0 && view_of(2, 5).gen == 1 && view_of(2, 5).started && view_of(2, 5).total == 50);
    room[1].status = COOP_OWNER_ST_DOWNED;
    step(1000);
    leave(1);                                                                                    /* A leaves while it is downed: nobody is there, the 20 s run out */
    step(19000);
    assert(resets_sent(2) == 0 && view_of(2, 5).gen == 1 && view_of(2, 5).started);
    step(2000);
    assert(resets_sent(2) == 1 && view_of(2, 5).gen == 2 && !view_of(2, 5).started);
    /* a dead member does not hold it */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21), load_boss_unready(2, 5, LIFE21);
    step(4000);
    assert(hit(1, 5, 1) == 2050);
    step(1000);
    room[1].status = COOP_OWNER_ST_DEAD | COOP_OWNER_ST_DOWNED;                                  /* (a downed player that died says both) */
    step(19000);
    assert(resets_sent(2) == 0 && view_of(2, 5).gen == 1);
    step(3000);
    assert(resets_sent(2) == 1 && view_of(2, 5).gen == 2 && !view_of(2, 5).started);
    /* a paused one (unfit, as before) does not hold it either: only a downed one is a player that may be got up */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21), load_boss_unready(2, 5, LIFE21);
    step(4000);
    assert(hit(1, 5, 1) == 2050);
    step(1000);
    room[1].status = COOP_OWNER_ST_PAUSED;
    step(19000);
    assert(resets_sent(2) == 0 && view_of(2, 5).gen == 1);
    step(3000);
    assert(resets_sent(2) == 1 && view_of(2, 5).gen == 2 && !view_of(2, 5).started);
    /* a downed member whose copy is unready does not hold it either (it is no more in the fight than the game that waits) */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21), load_boss_unready(2, 5, LIFE21);
    step(4000);
    assert(hit(1, 5, 1) == 2050);
    step(1000);
    unload(1, 5), load_boss_unready(1, 5, LIFE21);
    step(2000);
    room[1].status = COOP_OWNER_ST_DOWNED;
    step(30000);
    assert(resets_sent(2) + resets_sent(1) >= 1 && view_of(2, 5).gen == 2);
    /* a downed member that stops listing it (the copy is gone) does not hold it */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21), load_boss_unready(2, 5, LIFE21);
    step(4000);
    assert(hit(1, 5, 1) == 2050);
    step(1000);
    room[1].status = COOP_OWNER_ST_DOWNED;
    unload(1, 5);
    step(8000);
    assert(resets_sent(2) == 0 && view_of(2, 5).gen == 1);
    step(30000);
    assert(resets_sent(2) == 1 && view_of(2, 5).gen == 2 && !view_of(2, 5).started);
    puts("PASS world bosses: a ready member that is downed holds the fight (no abandon while it bleeds out, nor after it is up); one that left, one that is dead and one whose copy is unready do not");
}

static void a_restarted_life_is_told_again(void) {
    /* a ready owner whose ledger learns that its life ended (the abandoned generation reached it) starts over, and tells a lister that never left the new life as it
       told it the first: its marks are not kept for a life that has not started (white box: the abandon is put into the owner's own ledger) */
    join_lossless(BOSSES, BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21), load_boss(2, 5, LIFE21);
    step(4000);
    assert(hit(1, 5, 1) == 2050);
    step(1500);
    const uint32_t before = seeds_sent(1);
    assert(before >= 1 && view_of(1, 5).owner == 1 && view_of(2, 5).total == 50);
    assert(coop_ledger_abandon(&world[1]->ledger, foe(5), clock_ms) == 1);
    step(200);
    assert(view_of(1, 5).gen == 2 && !view_of(1, 5).started && view_of(1, 5).total == 0 && seeds_sent(1) == before);
    assert(world[2]->stats.resets_unproven == 1 && view_of(2, 5).gen == 1);                      /* (B is ready: it is in a fight, and does not take it) */
    assert(hit(1, 5, 1) == 2050);
    step(1500);
    assert(seeds_sent(1) == before + 1);
    puts("PASS world bosses: a life that starts over is told to its listers again");
}

static void reset_proof_at_the_receiver(void) {
    uint8_t b[400];
    /* A (ready) fights, B (unready) has the life: a RESET from anyone is refused while a ready member lists the boss, for a life this game does not have, for an
       ordinary enemy, a boss it does not list and a boss it has said is ready */
    join_lossless(ENEMIES_AND_BOSSES, ENEMIES_AND_BOSSES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    load_boss(1, 5, LIFE21), load_boss_unready(2, 5, LIFE21);
    load(1, 0, LIFE4), load(2, 0, LIFE4);
    step(4000);
    assert(hit(1, 5, 1) == 2050 && hit(1, 0, 1) == 329);
    step(1000);
    assert(view_of(2, 5).started && view_of(2, 5).gen == 1 && view_of(2, 0).started);
    size_t n = delta_of(b, sizeof b, AREA_X, COOP_LEDGER_RESET, 0x7005, 1);
    assert(n && push_to(2, 1, 1, b, n));
    step(50);
    assert(world[2]->stats.resets_unproven == 1 && view_of(2, 5).gen == 1 && view_of(2, 5).started && abandoned_of(2, 5) == 0);   /* (A is ready and lists it) */
    n = delta_of(b, sizeof b, AREA_X, COOP_LEDGER_RESET, 0x7000, 1);                            /* an ordinary enemy */
    assert(n && push_to(2, 1, 1, b, n));
    step(50);
    assert(world[2]->stats.resets_unproven == 2 && view_of(2, 0).gen == 1 && view_of(2, 0).started && abandoned_of(2, 0) == 0);
    n = delta_of(b, sizeof b, AREA_X, COOP_LEDGER_RESET, 0x7007, 1);                            /* a boss this game does not list */
    assert(n && push_to(2, 1, 1, b, n));
    step(50);
    assert(world[2]->stats.resets_unproven == 3 && abandoned_of(2, 7) == 0);
    /* A stops listing it (the engine forgets its listing after a few seconds): a RESET of a life this game does not have is still refused, then the life's own is taken */
    unload(1, 5);
    step(8000);
    assert(resets_sent(2) == 0 && view_of(2, 5).started && view_of(2, 5).gen == 1);
    n = delta_of(b, sizeof b, AREA_X, COOP_LEDGER_RESET, 0x7005, 2);
    assert(n && push_to(2, 1, 1, b, n));
    step(50);
    assert(world[2]->stats.resets_unproven == 4 && view_of(2, 5).gen == 1 && abandoned_of(2, 5) == 0);
    n = delta_of(b, sizeof b, AREA_X, COOP_LEDGER_RESET, 0x7005, 1);
    assert(n && push_to(2, 1, 1, b, n));
    step(50);
    assert(world[2]->stats.resets_unproven == 4 && view_of(2, 5).gen == 2 && !view_of(2, 5).started && total_of(2, 5) == 0 && abandoned_of(2, 5) == 1 && killed_of(2, 5) == 0);
    assert(resets_sent(2) == 0 && view_of(2, 0).gen == 1);                                      /* (this game told nobody: it was told) */
    n = damage_of(b, sizeof b, AREA_X, 5, 1, SESSION[1], 900);                                  /* a total of the old life that arrives late changes nothing */
    assert(n && push_to(2, 1, 1, b, n));
    step(50);
    assert(total_of(2, 5) == 0 && view_of(2, 5).gen == 2 && !view_of(2, 5).started);
    /* a game that has said it is ready does not believe a RESET: a boss it fights is not a life nobody is in */
    load_boss(2, 6, LIFE21);
    step(4000);
    assert(hit(2, 6, 1) == 2100 - 100 && view_of(2, 6).started);
    n = delta_of(b, sizeof b, AREA_X, COOP_LEDGER_RESET, 0x7006, 1);
    assert(n && push_to(2, 1, 1, b, n));
    step(50);
    assert(world[2]->stats.resets_unproven == 5 && view_of(2, 6).gen == 1 && view_of(2, 6).started && abandoned_of(2, 6) == 0);
    /* a boss this game's walk no longer lists (its life is remembered) is not one it lists: a RESET for it is refused */
    load_boss(1, 8, LIFE21), load_boss_unready(2, 8, LIFE21);
    step(4000);
    assert(hit(1, 8, 1) == 2050);
    step(1000);
    assert(view_of(2, 8).started);
    unload(1, 8), unload(2, 8);
    step(8000);
    n = delta_of(b, sizeof b, AREA_X, COOP_LEDGER_RESET, 0x7008, 1);
    assert(n && push_to(2, 1, 1, b, n));
    step(50);
    assert(world[2]->stats.resets_unproven == 6 && abandoned_of(2, 8) == 0);
    puts("PASS world bosses: a RESET is believed only for a boss this game lists unready, of its life or an earlier one, when no other member lists it ready");
}

static void waiting_keeps_lives(void) {
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    for (unsigned k = 0; k < 3; k++) load(1, k, LIFE4), load(2, k, LIFE4);
    step(3000);
    assert(hit(1, 0, 1) == 329);
    assert(coop_world_enemy_kill(world[1], foe(1), clock_ms) == 1);
    step(600);
    assert(view_of(2, 0).started && view_of(2, 0).pct == 140 && coop_world_room_killed(world[2], foe(1)));
    /* an ask waiting to be answered when the room starts to wait is dropped, and so are the enemies that were only listed */
    CoopOwnerEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = COOP_OWNER_EV_ASKED, ev.id = foe(0), ev.area = AREA_X, ev.member = 2;
    world[1]->owner.sink.event(world[1]->owner.sink.user, &ev);
    assert(world[1]->asks == 1);
    hold_rooms(300);
    assert(!world[1]->running && !world[2]->running && world[1]->asks == 0);
    unsigned used = 0;
    for (unsigned i = 0; i < COOP_WORLD_ENEMIES_MAX; i++) used += world[1]->enemy[i].used;
    assert(used == 2);                                                                   /* the started enemy and the dead one: a life's facts are kept, a listing is not */
    /* a third game arrives and all accept again: what a life needs is what it was */
    present[3] = 1;
    set_room(3, 1, COOP_WORLD_ENEMIES, AREA_X);
    for (unsigned k = 0; k < 3; k++) load(3, k, LIFE4);
    accept_rooms(COOP_WORLD_ENEMIES);
    step(1000);
    until_players(1, 3), until_players(2, 3), until_players(3, 3);
    step(1000);
    assert(coop_world_players(world[1]) == 3);
    CoopWorldEnemyView v = view_of(1, 0);
    assert(v.started && v.pct == 140 && v.total == 71 && v.remaining == 329);            /* not 180: the count at the join does not restart a life */
    assert(view_of(2, 0).started && view_of(2, 0).pct == 140);
    assert(view_of(1, 1).killed && !coop_world_room_killed(world[1], foe(1)));           /* A's own kill is still its own */
    assert(view_of(2, 1).killed && coop_world_room_killed(world[2], foe(1)) && coop_world_room_killed(world[3], foe(1)));
    assert(!view_of(1, 2).started && view_of(1, 2).pct == 180);
    puts("PASS world enemies: a waiting room drops the questions and the listings and keeps what a life needs (the totals, the percentage, the dead), so a join never restarts a life");
}

static void reset_batch_counters(void) {
    memset(batches_sent, 0, sizeof batches_sent), memset(batch_entries, 0, sizeof batch_entries), memset(batches_to, 0, sizeof batches_to);
}

static void owner_batch(void) {
    uint8_t b[COOP_WORLD_SLOT_BYTES + 8], c[COOP_WORLD_SLOT_BYTES + 8];
    CoopWorldBatch m, back, x;
    /* the bytes */
    memset(&m, 0, sizeof m);
    m.area = AREA_X, m.n = 2;
    m.e[0].id = foe(0), m.e[0].epoch = 3, m.e[0].flags = COOP_OBJ_FIGHTING;
    m.e[1].id = foe(1), m.e[1].epoch = 1;
    size_t n = coop_world_batch_pack(b, sizeof b, &m);
    assert(n == COOP_WORLD_BATCH_HEAD + 2 * COOP_WORLD_BATCH_ENTRY && b[0] == COOP_WORLD_VERSION && b[1] == COOP_WORLD_BATCH);
    assert(coop_world_batch_parse(b, n, &back) && back.area == AREA_X && back.n == 2 && back.e[0].id.key == foe(0).key && back.e[0].id.session == 0 &&
           back.e[0].epoch == 3 && back.e[0].flags == COOP_OBJ_FIGHTING && back.e[1].id.key == foe(1).key && back.e[1].epoch == 1 && back.e[1].flags == 0);
    assert(!coop_world_batch_pack(b, n - 1, &m) && !coop_world_batch_pack(NULL, 99, &m) && !coop_world_batch_pack(b, sizeof b, NULL));
    assert(!coop_world_batch_parse(b, n - 1, &back) && !coop_world_batch_parse(b, n + 1, &back) && !coop_world_batch_parse(b, 1, &back) &&
           !coop_world_batch_parse(NULL, 0, &back));
    memcpy(c, b, n), c[0] ^= 1;
    assert(!coop_world_batch_parse(c, n, &back));                                       /* another version */
    memcpy(c, b, n), c[1] = COOP_WORLD_BATCH + 1;
    assert(!coop_world_batch_parse(c, n, &back));                                       /* another type */
    memcpy(c, b, n), c[10] = COOP_WORLD_BATCH_MAX + 1;
    assert(!coop_world_batch_parse(c, n, &back));                                       /* too many entries */
    memcpy(c, b, n), c[10] = 0;
    assert(!coop_world_batch_parse(c, n, &back));                                       /* none */
    x = m, x.area = 0;
    assert(!coop_world_batch_pack(b, sizeof b, &x));
    x = m, x.n = 0;
    assert(!coop_world_batch_pack(b, sizeof b, &x));
    x = m, x.n = COOP_WORLD_BATCH_MAX + 1;
    assert(!coop_world_batch_pack(b, sizeof b, &x));
    x = m, x.e[1].id.key = 0;
    assert(!coop_world_batch_pack(b, sizeof b, &x));
    x = m, x.e[0].epoch = 0;
    assert(!coop_world_batch_pack(b, sizeof b, &x));
    x = m, x.e[1].flags = COOP_OBJ_FLAGS + 1;
    assert(!coop_world_batch_pack(b, sizeof b, &x));
    for (unsigned i = 0; i < COOP_WORLD_BATCH_MAX; i++) m.e[i].id = foe(i), m.e[i].epoch = 1 + i, m.e[i].flags = (uint8_t)(i & COOP_OBJ_FLAGS);
    m.n = COOP_WORLD_BATCH_MAX;
    n = coop_world_batch_pack(b, sizeof b, &m);                                         /* the full one fits a slot */
    assert(n == COOP_WORLD_BATCH_HEAD + COOP_WORLD_BATCH_ENTRY * COOP_WORLD_BATCH_MAX && n <= COOP_WORLD_SLOT_BYTES);
    assert(coop_world_batch_parse(b, n, &back) && back.n == COOP_WORLD_BATCH_MAX && back.e[47].epoch == 48 && back.e[47].flags == (47 & COOP_OBJ_FLAGS));

    /* what a game owns is named to the members in its area, about every 250 ms, and to nobody else */
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    present[3] = 1;
    set_room(3, 1, COOP_WORLD_ENEMIES, AREA_Y);
    refresh_rooms();
    for (unsigned k = 0; k < 3; k++) load(1, k, LIFE2), load(2, k, LIFE2);
    load(2, 3, LIFE2), load(3, 0, LIFE2);
    walk_flags[1][1] = COOP_OBJ_FIGHTING;
    step(4000);
    until_players(1, 2), until_players(2, 2);
    reset_batch_counters();
    step(2100);
    assert(batches_sent[1] >= 8 && batches_sent[1] <= 9 && batch_entries[1] == 3 * batches_sent[1]);   /* A owns three */
    assert(batches_sent[2] >= 8 && batches_sent[2] <= 9 && batch_entries[2] == batches_sent[2]);       /* B owns one */
    assert(batches_sent[3] == 0 && batches_to[3] == 0);                                                 /* C is in another area: it owns one there, told to nobody, and is told nothing */
    assert(batches_to[2] == batches_sent[1] && batches_to[1] == batches_sent[2]);
    assert(coop_world_batch_parse(last_batch[1], last_batch_n[1], &back) && back.area == AREA_X && back.n == 3);
    for (unsigned i = 0; i < back.n; i++) {
        const unsigned k = (unsigned)(back.e[i].id.key - foe(0).key);
        assert(k < 3 && back.e[i].id.session == 0 && back.e[i].epoch == 1 && back.e[i].flags == (k == 1 ? COOP_OBJ_FIGHTING : 0u));
    }
    assert(coop_world_batch_parse(last_batch[2], last_batch_n[2], &back) && back.n == 1 && back.e[0].id.key == foe(3).key && back.e[0].epoch == 1);
    room[3].area = AREA_X;                                                              /* C walks in: now it is told */
    step(3000);
    assert(batches_to[3] > 0);
    /* a game that owns more than a batch holds names them in several, all of them each time */
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    for (unsigned k = 0; k < 60; k++) load(1, k, LIFE2);
    step(3000);
    until_players(1, 2);
    assert(owner_of(1, 0) == 1 && owner_of(1, 59) == 1);
    reset_batch_counters();
    step(1100);
    assert(batches_sent[1] >= 4 && batches_sent[1] % 2 == 0 && batch_entries[1] == 30 * batches_sent[1]);

    /* what a batch may say */
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    load(1, 0, LIFE2), load(2, 0, LIFE2);
    step(4500);
    until_players(1, 2);
    memset(&m, 0, sizeof m);
    m.area = AREA_Y, m.n = 1, m.e[0].id = foe(0), m.e[0].epoch = 1;                      /* B said it is in X: a batch for Y is made up */
    n = coop_world_batch_pack(b, sizeof b, &m);
    uint32_t refused = world[1]->stats.refused;
    assert(n && push_to(1, 2, 0, b, n));
    step(50);
    assert(world[1]->stats.refused == refused + 1 && owner_of(1, 0) == 1);
    m.area = AREA_X;
    n = coop_world_batch_pack(b, sizeof b, &m);
    refused = world[1]->stats.refused;
    assert(n && push_to(1, 2, 0, b, n - 1));                                            /* cut short */
    step(50);
    assert(world[1]->stats.refused == refused + 1);
    m.e[0].epoch = 5000;                                                                /* a jump no hand-over explains */
    n = coop_world_batch_pack(b, sizeof b, &m);
    refused = world[1]->stats.refused;
    assert(n && push_to(1, 2, 0, b, n));
    step(50);
    assert(world[1]->stats.refused == refused + 1 && owner_of(1, 0) == 1);
    m.e[0].epoch = 1;                                                                   /* B names it at A's own epoch: the lower member keeps it */
    n = coop_world_batch_pack(b, sizeof b, &m);
    refused = world[1]->stats.refused;
    assert(n && push_to(1, 2, 0, b, n));
    step(50);
    assert(world[1]->stats.refused == refused && owner_of(1, 0) == 1);
    join_all(COOP_WORLD_BREAKABLES, COOP_WORLD_BREAKABLES, AREA_X, AREA_X);             /* a room that shares no enemies takes no batch */
    step(3000);
    refused = world[1]->stats.refused;
    assert(n && push_to(1, 2, 0, b, n));
    step(50);
    assert(world[1]->stats.refused == refused + 1);
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++) assert(!world[1]->owner.o[i].used);
    puts("PASS world enemies: the owner's batch names what it owns every 250 ms to the members in its area, in several datagrams when needed; a made-up, cut, jumping or unshared one is refused; owners stay owners");
}

static void late_totals(void) {
    /* a total is sent when it changes and the ledger does not repeat it: a game that enters the area mid-life is told the totals again (and one that
       enters through the room's waiting too) */
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    for (unsigned k = 0; k < 2; k++) load(1, k, LIFE4), load(2, k, LIFE4);
    step(3000);
    assert(hit(1, 0, 1) == 300 && hit(2, 0, 1) == 300 && hit(1, 1, 2) == 200);
    step(600);
    assert(total_of(1, 0) == 200 && total_of(2, 0) == 200);
    present[3] = 1;
    set_room(3, 1, COOP_WORLD_ENEMIES, AREA_X);
    refresh_rooms();
    for (unsigned k = 0; k < 2; k++) load(3, k, LIFE4);
    step(1000);
    until_players(1, 3), until_players(2, 3), until_players(3, 3);
    step(2500);
    CoopWorldEnemyView v = view_of(3, 0);
    assert(v.started && v.total == 200 && v.remaining == 200 && coop_ledger_player_total(&world[3]->ledger, foe(0), SESSION[1]) == 100 &&
           coop_ledger_player_total(&world[3]->ledger, foe(0), SESSION[2]) == 100);
    assert(view_of(3, 1).total == 200 && view_of(3, 1).started);
    /* the others' totals did not change by being told again */
    assert(total_of(1, 0) == 200 && total_of(2, 0) == 200 && total_of(1, 1) == 200);
    puts("PASS world enemies: a game that enters the area mid-life is told every player's total again, not only at that player's next hit");
}

/* ---- the owner engine's list counter across a wait, a stop and a new session
   (d12, the Baba hold 2: A's world waited and ran again; B, whose world had run for 17 s, took none of A's lists for the next 6 s because the counter of A's
   lists had started at 1 again and a list is taken only above the last one taken from the session. B kept A's last area, status and listings, counted one
   player in the area and started the Baba's life at 100% where A's was at 140%.) */

static uint32_t seq_of(int g) { return world[g]->owner.seq; }                  /* the counter of the last list game g sent */
static uint32_t taken_of(int g, int m) { return world[g]->owner.m[m].seq; }    /* ... of the last list game g took from member m */
static uint32_t replays_of(int g) { return world[g]->owner.stats.replays; }

/* A and B share a Baba (4 life points) in area X and nothing is lost: A has run for 20 s, B has taken its lists and counts two players */
static void seq_pair(void) {
    join_all(BOTH, BOTH, AREA_X, AREA_X);
    no_loss = 1, difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    load(1, 0, LIFE4), load(2, 0, LIFE4);
    step(20000);
    assert(coop_world_players(world[1]) == 2 && coop_world_players(world[2]) == 2);
    assert(seq_of(1) >= 8 && taken_of(2, 1) + 1 >= seq_of(1) && replays_of(2) == 0);
}
static void a_says_paused(void) {   /* B takes the status: it counts A out of the area */
    room[1].status = COOP_OWNER_ST_PAUSED;
    step(600);
    assert(world[2]->owner.m[1].status == COOP_OWNER_ST_PAUSED && coop_world_players(world[2]) == 1);
}
static void a_waits(unsigned ms) {
    room[1].bits = 0, room[1].holding = 1;
    step(ms);
    assert(!world[1]->running && world[1]->kept);
}
static void a_runs(void) { room[1].bits = BOTH, room[1].holding = 0, room[1].status = 0; }
/* K1: a game that waits (a closed gate) cannot run its owner engine, so its status (paused, dead) is told by one PRESENT that the layer sends when the game side asks: only while it waits,
   once a second at most, only when the status changed, and the counter of its lists goes on from it */
static void a_status_is_told_while_it_waits(void) {
    seq_pair();
    assert(coop_world_status(world[1], COOP_OWNER_ST_PAUSED, clock_ms) == 0);                    /* it runs: its engine says it itself */
    a_waits(300);
    assert(world[2]->owner.m[1].status == 0 && world[1]->kept && !world[1]->running);
    const uint32_t seq0 = world[1]->present_seq.last;
    assert(coop_world_status(world[1], COOP_OWNER_ST_PAUSED | 16, clock_ms) == 0 && coop_world_status(world[1], 0, clock_ms) == 0);   /* bits it has none of; no status to say */
    assert(coop_world_status(world[1], COOP_OWNER_ST_PAUSED, clock_ms) == 1);
    step(100);
    assert(world[2]->owner.m[1].status == COOP_OWNER_ST_PAUSED && coop_world_players(world[2]) == 1 && world[1]->present_seq.last == seq0 + 1);
    assert(coop_world_status(world[1], COOP_OWNER_ST_PAUSED, clock_ms) == 0);                    /* the same: said once */
    assert(coop_world_status(world[1], COOP_OWNER_ST_DEAD, clock_ms) == 0);                      /* a change, but not within a second of the last */
    assert(world[2]->owner.m[1].status == COOP_OWNER_ST_PAUSED && world[1]->present_seq.last == seq0 + 1);
    step(600);
    assert(coop_world_status(world[1], COOP_OWNER_ST_DEAD, clock_ms) == 0);                      /* (still within the second) */
    step(1000);
    assert(coop_world_status(world[1], COOP_OWNER_ST_PAUSED, clock_ms) == 0);                    /* a second on, the same status is still not said again */
    assert(coop_world_status(world[1], COOP_OWNER_ST_DEAD, clock_ms) == 1);
    step(100);
    assert(world[2]->owner.m[1].status == COOP_OWNER_ST_DEAD && world[1]->present_seq.last == seq0 + 2);
    assert(coop_world_status(world[1], COOP_OWNER_ST_DEAD, clock_ms) == 0);
    step(1100);
    assert(coop_world_status(world[1], 0, clock_ms) == 0 && world[2]->owner.m[1].status == COOP_OWNER_ST_DEAD);   /* no status is not said: the engine made again says it is fit */
    a_runs();                                                                                    /* it runs again: its first list says it is fit, and its counter went on */
    step(300);
    assert(world[1]->running && world[2]->owner.m[1].status == 0 && coop_world_players(world[2]) == 2 && seq_of(1) > seq0 + 2);
    assert(coop_world_status(world[1], COOP_OWNER_ST_PAUSED, clock_ms) == 0);                    /* running again: nothing said by the layer */
    /* a world that was stopped (no room) has nobody to tell */
    a_waits(300);                                                                                /* a second wait says the status the first one said last again: nothing is remembered from it */
    assert(coop_world_status(world[1], COOP_OWNER_ST_DEAD, clock_ms) == 1);
    room[1].holding = 0, room[1].bits = 0, room[1].self = 0;
    step(100);
    assert(!world[1]->running && !world[1]->kept && coop_world_status(world[1], COOP_OWNER_ST_PAUSED, clock_ms) == 0);
    /* the first one is not held back by the clock (a game that has just started has a small clock), and a game with no area says nothing */
    seq_pair();
    a_waits(300);
    assert(coop_world_status(world[1], COOP_OWNER_ST_PAUSED, 500) == 1);
    seq_pair();
    room[1].area = 0;
    refresh_rooms();
    step(300);
    a_waits(300);
    const uint32_t seq1 = world[1]->present_seq.last;
    assert(world[1]->kept && world[1]->kept_area == 0 && coop_world_status(world[1], COOP_OWNER_ST_PAUSED, clock_ms) == 0 && world[1]->present_seq.last == seq1);
    puts("PASS world: a waiting game says its status with one PRESENT (a second apart at most, only a changed one), its counter goes on, and a running or stopped game says nothing this way");
}
/* A's first list after it runs again: B takes it at once (no replay), so what B knew of A is what A says now */
static void b_takes_the_first_list(uint32_t before, uint32_t replays) {
    step(64);   /* A's world starts at the next step and sends its list at once; it lags 40 ms at most */
    assert(world[1]->running);
    assert(replays_of(2) == replays);               /* B did not ignore it as a replay */
    assert(taken_of(2, 1) > before);                /* B took it: above the last list it took from A */
    assert(seq_of(1) > before);                     /* (A's counter went on from where it was) */
    assert(world[2]->owner.m[1].status == 0 && coop_world_players(world[2]) == 2);
}

static void present_counter_survives_a_wait(void) {
    seq_pair();
    a_says_paused();
    const uint32_t before = seq_of(1), replays = replays_of(2);
    a_waits(1700);
    assert(world[2]->owner.m[1].status == COOP_OWNER_ST_PAUSED && coop_world_players(world[2]) == 1);   /* B heard nothing meanwhile: A's last word stays */
    a_runs();
    b_takes_the_first_list(before, replays);
    assert(hit(2, 0, 1) == 329 && view_of(2, 0).started && view_of(2, 0).pct == 140);   /* B's Baba life starts at the count for two players (300 at 100% in the log) */
    step(2200);                                                                         /* A hears B's next list: both count two */
    assert(coop_world_players(world[1]) == 2 && coop_world_players(world[2]) == 2 && replays_of(2) == replays);
    puts("PASS world: a world that waits and runs again keeps its list counter: the peer takes its first list at once, counts it in the area and starts a life at the right count");
}

static void present_counter_survives_two_waits(void) {
    seq_pair();
    a_says_paused();
    uint32_t before = seq_of(1), replays = replays_of(2);
    a_waits(1700), a_runs();
    b_takes_the_first_list(before, replays);
    step(900);                                     /* A runs for a while: more lists (its walk lists the Baba, which changes the list) */
    const uint32_t between = seq_of(1);
    assert(between >= before + 2);
    a_says_paused();
    before = seq_of(1), replays = replays_of(2);
    assert(before > between);
    a_waits(1700), a_runs();                       /* the second wait starts from the counter the world reached after the first */
    b_takes_the_first_list(before, replays);
    assert(hit(2, 0, 1) == 329 && view_of(2, 0).pct == 140);
    puts("PASS world: two waits with a run between keep the counter: the second resumes from where the world got to after the first, not from the first resume");
}

static void present_counter_survives_a_wait_across_the_cadence(void) {
    static const unsigned waits[] = {2400, 5900, 7000};   /* past the 2 s the lists repeat at, just under the quiet window (6 s), and past it */
    for (unsigned i = 0; i < sizeof waits / sizeof waits[0]; i++) {
        seq_pair();
        a_says_paused();
        const uint32_t before = seq_of(1), replays = replays_of(2);
        a_waits(waits[i]);
        a_runs();
        b_takes_the_first_list(before, replays);
        assert(hit(2, 0, 1) == 329 && view_of(2, 0).pct == 140);
    }
    puts("PASS world: a wait that crosses the 2 s list cadence, ends just under the 6 s quiet window or passes it ends with the peer taking the first list at once");
}

static void a_new_session_starts_its_counter_again(void) {
    seq_pair();
    a_says_paused();
    const uint32_t before = seq_of(1), replays = replays_of(2);
    a_waits(500);
    SESSION[1] = 909;                              /* A joined another room under another session while it waited: B's roster says so too */
    refresh_rooms();
    room[1].bits = 0, room[1].holding = 1;
    step(100);
    a_runs();
    step(64);
    assert(world[1]->running && seq_of(1) >= 1 && seq_of(1) <= 3 && seq_of(1) < before);   /* the counter of another session starts at 1: peers start it again too */
    assert(taken_of(2, 1) >= 1 && taken_of(2, 1) <= seq_of(1) && replays_of(2) == replays);
    assert(world[2]->owner.m[1].status == 0 && coop_world_players(world[2]) == 2);
    puts("PASS world: another session starts its counter at 1 again, and the peer, whose roster says so, takes its lists");
}

static void a_new_member_id_or_no_session_starts_its_counter_again(void) {
    reset();
    no_loss = 1;
    present[1] = 1;
    set_room(1, 1, BOTH, AREA_X);
    step(5000);
    uint32_t before = seq_of(1);
    assert(before >= 2);
    a_waits(100);
    room[1].self = 2, room[1].session[2] = SESSION[1], room[1].bits = BOTH, room[1].holding = 0;   /* the same session under another member id */
    step(100);
    assert(world[1]->running && world[1]->room.self == 2 && seq_of(1) == 1);
    /* a game with no session of its own has no counter to continue (a peer cannot tell it from another) */
    reset();
    no_loss = 1;
    present[1] = 1;
    set_room(1, 1, BOTH, AREA_X);
    room[1].session[1] = 0;
    step(5000);
    before = seq_of(1);
    assert(world[1]->running && before >= 2);
    room[1].bits = 0;
    step(100);
    assert(!world[1]->running);
    room[1].bits = BOTH;
    step(100);
    assert(world[1]->running && seq_of(1) == 1);
    puts("PASS world: another member id, or no session at all, starts the counter at 1 again");
}

static void present_counter_survives_a_stop(void) {
    /* the rule goes off for A (a stop: everything is forgotten, the ledger too) and comes back: the same member in the same session */
    seq_pair();
    a_says_paused();
    uint32_t before = seq_of(1), replays = replays_of(2);
    room[1].bits = 0;
    step(1700);
    assert(!world[1]->running && !world[1]->kept);
    a_runs();
    b_takes_the_first_list(before, replays);
    /* a wait that ends in a stop (the rule goes off for good while it waits), then the rule is back */
    a_says_paused();
    before = seq_of(1), replays = replays_of(2);
    a_waits(500);
    room[1].holding = 0;
    step(1200);
    assert(!world[1]->running && !world[1]->kept);
    a_runs();
    b_takes_the_first_list(before, replays);
    /* the game is told it is not played at all (the adapter's hard stop) and plays again at once */
    reset();
    no_loss = 1;
    present[1] = 1;
    set_room(1, 1, BOTH, AREA_X);
    step(5000);
    before = seq_of(1);
    assert(before >= 2);
    coop_world_room(world[1], NULL, clock_ms);
    assert(!world[1]->running && !world[1]->kept);
    step(100);
    assert(world[1]->running && seq_of(1) == before + 1);
    puts("PASS world: a stop (the rule off, a wait that ends in a stop, a game not played) keeps the counter of the member's session too");
}

/* ---- an owner whose game freezes, holds or waits for a few seconds keeps its enemies
   (d12, the Baba hold h-baba-3: A's game froze for 2.4 s, its gate closed and its world waited 0.6 s, and 0.6 s after it ran A claimed its enemies again; B's game stalled for 1.5 s in the
   same seconds and, at its first frame, took all nine at epoch 2 because A's last batch was about 3.8 s old: the two games swapped the enemies. The life is the ledger's and nothing is lost by a swap,
   but a game that is only slow is not gone. A stopped game sends no batch and no list; its peer cannot tell a stall from a leave, so only a silence of COOP_OWNER_SILENT_MS counts.) */

enum { GRACE_FOES = 3 };

static unsigned claims_total(int g) {
    unsigned n = 0;
    for (unsigned r = 0; r < sizeof world[g]->owner.stats.claims / sizeof world[g]->owner.stats.claims[0]; r++) n += world[g]->owner.stats.claims[r];
    return n;
}

/* A owns three enemies (epoch 1) and B shows them; nothing is lost on the way. `phase` moves the pause against the batches (every 250 ms) and the lists (every 2 s). */
static void grace_pair(unsigned phase) {
    join_all(BOTH, BOTH, AREA_X, AREA_X);
    no_loss = 1;
    for (unsigned k = 0; k < GRACE_FOES; k++) load(1, k, LIFE4), load(2, k, LIFE4);
    step(5000 + phase);
    assert(coop_world_players(world[1]) == 2 && coop_world_players(world[2]) == 2);
    for (unsigned k = 0; k < GRACE_FOES; k++) assert(owner_of(1, k) == 1 && owner_of(2, k) == 1);
}

/* still A's, at epoch 1, in both games, and B never claimed anything */
static void a_still_owns(void) {
    for (unsigned k = 0; k < GRACE_FOES; k++) {
        uint32_t e1 = 0, e2 = 0;
        assert(coop_owner_owner(&world[1]->owner, foe(k), &e1) == 1 && coop_owner_owner(&world[2]->owner, foe(k), &e2) == 1 && e1 == 1 && e2 == 1);
    }
    assert(claims_total(2) == 0 && !world[1]->owner.stats.claims[COOP_CLAIM_SILENT]);
}

static void owner_that_freezes_keeps_its_enemies(void) {
    static const unsigned pauses[] = {2650, 3500, COOP_OWNER_SILENT_MS - 500};   /* the stall of the hold, a long one, and one just under the limit (less a batch's 250 ms and the lag) */
    for (unsigned i = 0; i < sizeof pauses / sizeof pauses[0]; i++)
        for (unsigned phase = 0; phase < 2000; phase += 250) {
            grace_pair(phase);
            frozen[1] = 1;
            step(pauses[i]);
            for (unsigned k = 0; k < GRACE_FOES; k++) assert(owner_of(2, k) == 1);   /* B has not taken them */
            frozen[1] = 0;
            step(6000);
            a_still_owns();
        }
    puts("PASS world enemies: an owner whose game freezes for 2.65 s, 3.5 s or just under COOP_OWNER_SILENT_MS keeps its enemies at their epoch; the peer takes none");
}

static void owner_whose_world_waits_keeps_its_enemies(void) {
    static const unsigned waits[] = {600, 3000, 3500};   /* a hint's hold, the user's example of a pause, and a long one (the wait, then 0.6 s to claim again and the batch before it) */
    for (unsigned i = 0; i < sizeof waits / sizeof waits[0]; i++)
        for (unsigned phase = 0; phase < 2000; phase += 250) {
            grace_pair(phase);
            a_waits(waits[i]);                                                      /* the gate is closed: A's engine is dropped */
            a_runs();
            step(64);
            assert(coop_world_players(world[1]) == 2 && coop_world_in_area(world[1]) == 1u << 2);   /* A knows where B is at once, not after B's next list */
            step(6000);
            a_still_owns();
        }
    puts("PASS world enemies: an owner whose world waits for 0.6 s, 3 s or 3.5 s (its engine dropped and made again) keeps its enemies: the peer hears its first claim at once");
}

static void owner_that_freezes_and_waits_while_the_peer_stalls_keeps_its_enemies(void) {   /* the evidence of h-baba-3, in that order */
    for (unsigned phase = 0; phase < 2000; phase += 250) {
        grace_pair(phase);
        frozen[1] = 1;
        step(2400);                                                                 /* A's game froze for 2.4 s */
        frozen[1] = 0;
        frozen[2] = 1;                                                              /* ... B's game for 1.5 s from the moment A's gate closed */
        a_waits(600);
        a_runs();
        step(900);                                                                  /* (A's claim, 0.6 s after it ran, waits in B's ring) */
        frozen[2] = 0;
        step(6000);
        a_still_owns();
    }
    puts("PASS world enemies: the pattern of the Baba hold (A froze 2.4 s, waited 0.6 s, claimed again 0.6 s after; B stalled 1.5 s meanwhile) leaves every enemy with A at epoch 1");
}

static void owner_gone_for_good_is_replaced(void) {
    /* a game that is stopped for longer than COOP_OWNER_SILENT_MS is gone: the other takes its enemies at epoch 2, and the game that runs again follows */
    grace_pair(0);
    frozen[1] = 1;
    step(COOP_OWNER_SILENT_MS + 1000);
    for (unsigned k = 0; k < GRACE_FOES; k++) {
        uint32_t e = 0;
        assert(coop_owner_owner(&world[2]->owner, foe(k), &e) == 2 && e == 2);
    }
    assert(world[2]->owner.stats.claims[COOP_CLAIM_SILENT] == GRACE_FOES);
    frozen[1] = 0;
    step(3000);
    for (unsigned k = 0; k < GRACE_FOES; k++) assert(owner_of(1, k) == 2 && owner_of(2, k) == 2);
    /* the same when its world waits for that long */
    grace_pair(0);
    a_waits(COOP_OWNER_SILENT_MS + 2000);
    a_runs();
    step(6000);
    for (unsigned k = 0; k < GRACE_FOES; k++) {
        uint32_t e1 = 0, e2 = 0;
        assert(coop_owner_owner(&world[1]->owner, foe(k), &e1) == 2 && coop_owner_owner(&world[2]->owner, foe(k), &e2) == 2 && e1 == 2 && e2 == 2);
    }
    puts("PASS world enemies: a game stopped or waiting for longer than COOP_OWNER_SILENT_MS is gone: the other takes its enemies at epoch 2 and it follows");
}

static void leaving_owner_is_replaced_at_once_after_a_pause(void) {
    grace_pair(0);
    frozen[1] = 1;
    step(1500);                                                                     /* silent for 1.5 s: still the owner */
    for (unsigned k = 0; k < GRACE_FOES; k++) assert(owner_of(2, k) == 1);
    leave(1);                                                                       /* ... and it leaves: nothing waits for the grace */
    step(100);
    for (unsigned k = 0; k < GRACE_FOES; k++) {
        uint32_t e = 0;
        assert(coop_owner_owner(&world[2]->owner, foe(k), &e) == 2 && e == 2);
    }
    puts("PASS world enemies: an owner that leaves after a pause of 1.5 s is replaced within 100 ms, not after the grace");
}

static void a_world_that_runs_again_knows_nothing_it_should_not(void) {
    /* what a wait gives back is where the members were: another occupant of a member's number, a new session of this game, or a stop starts knowing nobody, and the member's own list is what says its status */
    grace_pair(0);
    a_waits(500);
    SESSION[2] = 808;                                                               /* another game took B's number while A waited */
    refresh_rooms();
    room[1].bits = 0, room[1].holding = 1;
    step(100);
    a_runs();
    step(8);
    assert(world[1]->running && coop_world_in_area(world[1]) == 0 && coop_world_players(world[1]) == 1);
    grace_pair(0);
    a_waits(500);
    SESSION[1] = 909;                                                               /* A joined another room under another session while it waited */
    refresh_rooms();
    room[1].bits = 0, room[1].holding = 1;
    step(100);
    a_runs();
    step(8);
    assert(world[1]->running && coop_world_in_area(world[1]) == 0 && coop_world_players(world[1]) == 1);
    reset();                                                                        /* a stop (not a wait) forgets it too */
    no_loss = 1;
    present[1] = present[2] = 1;
    set_room(1, 1, BOTH, AREA_X), set_room(2, 1, BOTH, AREA_X);
    refresh_rooms();
    step(6000);
    assert(coop_world_in_area(world[1]) == 1u << 2);
    room[1].bits = 0;
    step(100);
    assert(!world[1]->running && !world[1]->kept);
    a_runs();
    step(8);
    assert(world[1]->running && coop_world_in_area(world[1]) == 0);
    puts("PASS world enemies: only a wait gives back where the members were: another session or a stop starts knowing nobody");
}

/* ---- one percentage for a life, the owner's. The four-player rehearsal h-baba-r2: after a stall each game counted the others by its own sight of them (1 player, 4, 3), fixed its own
   percentage for the life (100%, 220%, 180%) and counted its hits with it, so three hits killed a Baba of 200 units that 220% would have needed five for. */

static void delay_datagrams(int from, int to, unsigned ms) {   /* what `from` has sent `to` that is still on the way arrives `ms` later (a list that is slow or lost: nothing orders two messages) */
    for (unsigned i = 0; i < net_n; i++)
        if (net[i].from == from && net[i].to == to && !net[i].event) net[i].due += ms;
}

/* Two games share a life (a Baba of 4 points, or a boss of 21), rule 51 on, and game `who` stalls for 6.5 s: longer than a list lasts (6 s), so the other game last heard it that long ago.
   It runs again and strikes first, and its list reaches the other 0.4 s after its first total. Game 1 is the owner; a stall of more than 5 s costs it the enemy (the other takes it at epoch 2). */
static void stalled_game_hits_first(unsigned who, int boss) {
    const unsigned bits = boss ? BOSSES : COOP_WORLD_ENEMIES, counted = boss ? 200 : 140;   /* (what the owner counts: both players, the one that stalled included) */
    const uint32_t base = boss ? LIFE21 : LIFE4, cap = base * COOP_WORLD_LIFE_UNIT;
    const int g = (int)who, other = 3 - g, owner = who == 1 ? 2 : 1;   /* (the owner after the stall) */
    join_lossless(bits, bits, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    refresh_rooms();
    step(16);
    for (unsigned k = 0; k < 2; k++) {
        if (boss) load_boss(1, k, base), load_boss(2, k, base);
        else load(1, k, base), load(2, k, base);
    }
    step(4000);
    assert(owner_of(1, 0) == 1 && owner_of(2, 0) == 1 && coop_world_players(world[1]) == 2 && coop_world_players(world[2]) == 2);
    frozen[g] = 1;
    step(6500);
    frozen[g] = 0;
    coop_world_room(world[g], &room[g], clock_ms), coop_world_frame(world[g], clock_ms);   /* its first frame: what was said while it stalled is taken, its own list goes out (nothing is delivered yet) ... */
    for (unsigned k = 0; k < 2; k++) coop_world_enemy_list(world[g], foe(k), base, boss ? COOP_OBJ_BOSS : 0, clock_ms);   /* ... and its walk lists what it has */
    delay_datagrams(g, other, 400);
    assert(owner_of(1, 0) == owner && owner_of(2, 0) == owner);
    hit(g, 0, 1);                                                                           /* it strikes first */
    step(3000);
    assert(owner_of(1, 0) == owner && owner_of(2, 0) == owner);
    const CoopWorldEnemyView a = view_of(1, 0), b = view_of(2, 0);
    const unsigned pct = a.pct;
    const uint32_t units = 10000 / pct;                                                      /* a hit of 1 point at that percentage (the layer rounds down; a boss's carry is 0 at 100 and 200) */
    assert(a.started && b.started && b.pct == pct);                                           /* one percentage for the life: the owner's */
    assert(pct == counted);                                                                  /* ... which counts the stalled game: it went quiet 6.5 s ago, it did not go away (within 15 s) */
    assert(!a.provisional && !b.provisional);                                                /* (the owner's percentage has reached the game that struck before it did) */
    assert(own_total(g, 0) == units && total_of(1, 0) == units && total_of(2, 0) == units);   /* every hit of the life, the first one included, counted at that percentage */
    assert(world[g]->stats.hits_provisional == 1 && world[owner]->stats.hits_provisional == 0 && world[g]->stats.pct_replaced == 0);
    hit(g, 0, 1), hit(owner, 0, 1);                                                          /* from then on a hit counts the same whoever strikes */
    step(600);
    assert(own_total(g, 0) == 2 * units && own_total(owner, 0) == units);
    assert(total_of(1, 0) == 3 * units && total_of(2, 0) == 3 * units && view_of(1, 0).remaining == cap - 3 * units && view_of(2, 0).remaining == view_of(1, 0).remaining);
    hit(owner, 1, 1);                                                                       /* another life: the owner starts it, the stalled game, told, counts the same from its first hit */
    step(600);
    assert(view_of(1, 1).pct == pct && view_of(2, 1).pct == pct && !view_of(1, 1).provisional && !view_of(2, 1).provisional);
    hit(g, 1, 1);
    step(600);
    assert(own_total(g, 1) == units && own_total(owner, 1) == units && world[g]->stats.hits_provisional == 1);
}

static void one_percentage_for_a_life_after_a_stall(void) {
    for (unsigned who = 1; who <= 2; who++)
        for (int boss = 0; boss < 2; boss++) stalled_game_hits_first(who, boss);
    puts("PASS world enemies: a game that stalls for 6.5 s and strikes first (the owner, or not) does not make the games disagree: one percentage per life, the owner's count (140%, a boss's 200%) counting the stalled game, every hit of the life at it");
}

/* A game that does not own an enemy has not been told the owner's percentage when it hits first: its own count stands in (provisional), and when the owner's reaches it the two agree
   (the same members, counted for as long as the grace) or the difference is counted. */
static void a_provisional_percentage_that_the_owner_replaces_is_counted(void) {
    join_lossless(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    present[3] = 1;
    set_room(3, 1, COOP_WORLD_ENEMIES, AREA_X);
    refresh_rooms();
    frozen[3] = 1;                                                                           /* a third member that says nothing to A ... */
    step(16);
    load(1, 0, LIFE4), load(2, 0, LIFE4);
    assert(owner_of(2, 0) == 0 && !view_of(2, 0).provisional && !view_of(1, 0).provisional);   /* (nobody owns it yet: there is no owner's percentage to wait for) */
    step(4000);
    CoopOwnerPresent p;
    uint8_t pb[64];
    memset(&p, 0, sizeof p);
    p.seq = 1, p.area = AREA_X;
    const size_t pn = coop_owner_present_pack(pb, sizeof pb, &p);
    assert(pn && push_to(2, 3, 0, pb, pn));                                                  /* ... and one list to B, which has heard it */
    step(250);
    assert(coop_world_players(world[1]) == 2 && coop_world_players(world[2]) == 3 && owner_of(2, 0) == 1);
    assert(hit(2, 0, 1) == 400 - 55 && view_of(2, 0).pct == 180 && view_of(2, 0).provisional);   /* B counts three players: 180% for now */
    step(3000);
    assert(view_of(1, 0).pct == 140 && view_of(2, 0).pct == 140 && !view_of(2, 0).provisional);   /* the owner counts two: the life is at 140% */
    assert(world[2]->stats.hits_provisional == 1 && world[2]->stats.pct_replaced == 1 && world[1]->stats.pct_replaced == 0 && own_total(2, 0) == 55);   /* the hit before keeps its units */
    assert(hit(2, 0, 1) == 345 - 71 && own_total(2, 0) == 55 + 71 && world[2]->stats.hits_provisional == 1);   /* from the owner's percentage on, B counts what the owner does */
    puts("PASS world enemies: a game that is not the owner counts its first hit at its own count, provisionally; the owner's percentage replaces it, a different one is counted and the hit keeps its units");
}

static void a_provisional_life_stops_being_provisional_when_its_game_becomes_the_owner(void) {
    join_lossless(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    present[3] = 1;
    set_room(3, 1, COOP_WORLD_ENEMIES, AREA_X);
    refresh_rooms();
    step(16);
    load(1, 0, LIFE4), load(2, 0, LIFE4), load(3, 0, LIFE4);
    step(4000);
    assert(owner_of(2, 0) == 1 && owner_of(3, 0) == 1 && coop_world_players(world[2]) == 3);
    assert(hit(2, 0, 1) == 400 - 55 && view_of(2, 0).started && view_of(2, 0).pct == 180);   /* B does not own it: the percentage is its own count's (A, B and C) ... */
    assert(view_of(2, 0).provisional && world[2]->stats.hits_provisional == 1);              /* ... until the owner's reaches it */
    leave(1);                                                                                /* the owner leaves before it has heard of the hit: nobody told B its percentage */
    step(3000);
    assert(owner_of(2, 0) == 2 && owner_of(3, 0) == 2 && coop_world_players(world[2]) == 2);
    CoopWorldEnemyView v = view_of(2, 0);
    assert(v.started && v.mine && v.pct == 180 && !v.provisional);                           /* it owns the enemy now: the percentage is the life's, and the hit counted keeps its units */
    assert(hit(2, 0, 1) == 345 - 55 && own_total(2, 0) == 110 && world[2]->stats.hits_provisional == 1 && world[2]->stats.pct_replaced == 0);
    step(600);
    v = view_of(3, 0);
    assert(v.started && v.pct == 180 && !v.provisional && v.total == 110);                  /* C, told by the owner, counts what it counts */
    puts("PASS world enemies: a provisional life is the life's percentage once its game becomes the owner (the owner left), and the game that is told it by the new owner takes it");
}

/* B's life is provisional (it counts three players, A two) when its ledger learns that the life ended without a death (white box: the abandon is put into it). The first percentage of the next life
   is A's seed, and the provisional percentage of the life that ended is not the one it replaces. */
static void the_provisional_percentage_of_a_life_that_ended_is_not_replaced(void) {
    join_lossless(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
    difficulty = COOP_DIFFICULTY_AUTO;
    present[3] = 1;
    set_room(3, 1, COOP_WORLD_ENEMIES, AREA_X);
    refresh_rooms();
    frozen[3] = 1;
    step(16);
    load(1, 0, LIFE4), load(2, 0, LIFE4);
    step(4000);
    CoopOwnerPresent p;
    uint8_t pb[64], sb[400];
    memset(&p, 0, sizeof p);
    p.seq = 1, p.area = AREA_X;
    const size_t pn = coop_owner_present_pack(pb, sizeof pb, &p);
    assert(pn && push_to(2, 3, 0, pb, pn));
    step(250);
    assert(hit(2, 0, 1) == 400 - 55 && view_of(2, 0).provisional && view_of(2, 0).pct == 180);
    assert(coop_ledger_abandon(&world[2]->ledger, foe(0), clock_ms) == 1);                  /* (before A's seed reaches it) */
    step(8);
    assert(view_of(2, 0).gen == 2 && !view_of(2, 0).started);
    const size_t sn = seed_msg_of(sb, sizeof sb, AREA_X, 0, 2, 140, SESSION[1], 71);        /* the owner's seed for the next life */
    assert(sn && push_to(2, 1, 1, sb, sn));
    step(50);
    assert(view_of(2, 0).started && view_of(2, 0).pct == 140 && !view_of(2, 0).provisional && view_of(2, 0).total == 71);
    assert(world[2]->stats.pct_replaced == 0 && world[2]->stats.hits_provisional == 1);
    puts("PASS world enemies: the provisional percentage of a life that ended without a death is not counted as replaced by the seed of the next life");
}

static void nothing_is_provisional_without_rule_51(void) {
    join_lossless(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);                   /* every percentage is 100: there is nothing to wait for */
    step(16);
    load(1, 0, LIFE4), load(2, 0, LIFE4);
    step(4000);
    assert(owner_of(2, 0) == 1 && !view_of(2, 0).provisional && view_of(2, 0).pct == 100);
    assert(hit(2, 0, 1) == 300 && !view_of(2, 0).provisional && view_of(2, 0).pct == 100 && world[2]->stats.hits_provisional == 0);
    puts("PASS world enemies: with rule 51 off nothing is provisional: every percentage is 100");
}

/* ---- the count has a grace: a member that goes quiet (a game that stalls, lists that do not come) counts for COOP_WORLD_COUNT_GRACE_MS (15 s) after its last list, unless it left the room, changed
   area or says it is loading, paused, dead or downed. A list lasts 6 s for the election (who may own): the grace is for the count of a life's percentage only. */

static void the_count_has_a_grace(void) {
    enum { QUIET_MS = 8000 };
    CoopWorldEnemyView v;
    assert(COOP_WORLD_COUNT_GRACE_MS == 15000 && COOP_OWNER_LIST_TTL_MS == 6000);
    /* a member that goes quiet: the players of the area (a Baba's percentage) and the members that list a boss hold it for 15 s after its last list, not for 6 */
    solo_start(4, COOP_DIFFICULTY_AUTO, COOP_WORLD_ENEMIES);
    load(1, 0, LIFE4);
    for (unsigned m = 2; m <= 4; m++) solo_peer[m].mode = SOLO_IN_AREA;
    solo_run(1000);
    assert(coop_world_players(world[1]) == 4 && view_of(1, 0).pct == 220 && !view_of(1, 0).started);
    solo_peer[2].mode = SOLO_SILENT;
    solo_run(COOP_OWNER_LIST_TTL_MS + 500);
    assert(coop_world_players(world[1]) == 4 && view_of(1, 0).pct == 220);
    solo_run(7500);                                                                          /* 14 s or more since its last list */
    assert(coop_world_players(world[1]) == 4 && view_of(1, 0).pct == 220);
    assert(hit(1, 0, 1) == 400 - 45 && view_of(1, 0).pct == 220);                            /* a life that starts now takes the count with the grace */
    solo_run(1500);                                                                          /* over 15 s: it is out of the count (a life that started keeps its percentage) */
    assert(coop_world_players(world[1]) == 3 && view_of(1, 0).pct == 220);
    solo_start(4, COOP_DIFFICULTY_AUTO, COOP_WORLD_ENEMIES);
    load(1, 0, LIFE4);
    for (unsigned m = 2; m <= 4; m++) solo_peer[m].mode = SOLO_IN_AREA;
    solo_run(1000);
    solo_peer[2].mode = SOLO_SILENT;
    solo_run(COOP_OWNER_LIST_TTL_MS + 500 + 7500 + 1500);
    assert(coop_world_players(world[1]) == 3 && view_of(1, 0).pct == 180);
    /* ... not a member that left the room (consent taken back) */
    solo_start(4, COOP_DIFFICULTY_AUTO, COOP_WORLD_ENEMIES);
    load(1, 0, LIFE4);
    for (unsigned m = 2; m <= 4; m++) solo_peer[m].mode = SOLO_IN_AREA;
    solo_run(1000);
    solo_peer[3].mode = SOLO_SILENT;
    solo_run(QUIET_MS);
    assert(coop_world_players(world[1]) == 4 && view_of(1, 0).pct == 220);
    room[1].accepted &= ~(1u << 3);
    solo_run(250);
    assert(coop_world_players(world[1]) == 3 && view_of(1, 0).pct == 180);
    /* ... not one whose next list names another area */
    solo_start(4, COOP_DIFFICULTY_AUTO, COOP_WORLD_ENEMIES);
    load(1, 0, LIFE4);
    for (unsigned m = 2; m <= 4; m++) solo_peer[m].mode = SOLO_IN_AREA;
    solo_run(1000);
    solo_peer[3].mode = SOLO_SILENT;
    solo_run(QUIET_MS);
    assert(coop_world_players(world[1]) == 4);
    solo_peer[3].mode = SOLO_IN_AREA, solo_peer[3].area = AREA_Y;
    solo_run(250);
    assert(coop_world_players(world[1]) == 3 && view_of(1, 0).pct == 180);
    /* ... not one that says it is not fit */
    solo_start(4, COOP_DIFFICULTY_AUTO, COOP_WORLD_ENEMIES);
    load(1, 0, LIFE4);
    for (unsigned m = 2; m <= 4; m++) solo_peer[m].mode = SOLO_IN_AREA;
    solo_run(1000);
    solo_peer[3].mode = SOLO_SILENT;
    solo_run(QUIET_MS);
    solo_peer[3].mode = SOLO_IN_AREA, solo_peer[3].status = COOP_OWNER_ST_PAUSED;
    solo_run(250);
    assert(coop_world_players(world[1]) == 3 && view_of(1, 0).pct == 180);
    solo_peer[3].status = 0;
    solo_run(250);
    assert(coop_world_players(world[1]) == 4);                                               /* and counts again when it says it is fit */
    /* a boss: the quiet lister is no lister (the election's question, 6 s) and counts for the percentage (15 s) */
    solo_start(3, COOP_DIFFICULTY_AUTO, BOSSES);
    load_boss(1, BOSS66, LIFE21);
    solo_list(2, COOP_OBJ_BOSS), solo_list(3, COOP_OBJ_BOSS | COOP_OBJ_UNREADY);
    solo_run(1000);
    v = view_of(1, BOSS66);
    assert(v.listers == 3 && v.pct == 300);
    solo_peer[3].mode = SOLO_SILENT;
    solo_run(QUIET_MS);
    v = view_of(1, BOSS66);
    assert(v.listers == 2 && v.pct == 300);
    assert(hit(1, BOSS66, 1) == 2100 - 33 && view_of(1, BOSS66).pct == 300);                 /* the life takes the count with the grace */
    solo_run(QUIET_MS);
    assert(view_of(1, BOSS66).listers == 2 && view_of(1, BOSS66).pct == 300);                /* (a life that started keeps it) */
    solo_start(3, COOP_DIFFICULTY_AUTO, BOSSES);
    load_boss(1, BOSS66, LIFE21);
    solo_list(2, COOP_OBJ_BOSS), solo_list(3, COOP_OBJ_BOSS | COOP_OBJ_UNREADY);
    solo_run(1000);
    solo_peer[3].mode = SOLO_SILENT;
    solo_run(QUIET_MS + QUIET_MS);
    assert(view_of(1, BOSS66).listers == 2 && view_of(1, BOSS66).pct == 200);                /* 16 s: out of the count */
    /* a boss's lister that left the room, or changed area, or says it is not fit, stops counting at once */
    for (unsigned how = 0; how < 3; how++) {
        solo_start(3, COOP_DIFFICULTY_AUTO, BOSSES);
        load_boss(1, BOSS66, LIFE21);
        solo_list(2, COOP_OBJ_BOSS), solo_list(3, COOP_OBJ_BOSS);
        solo_run(1000);
        solo_peer[3].mode = SOLO_SILENT;
        solo_run(QUIET_MS);
        assert(view_of(1, BOSS66).pct == 300);
        if (how == 0) room[1].accepted &= ~(1u << 3);
        else if (how == 1) solo_list(3, COOP_OBJ_BOSS), solo_peer[3].area = AREA_Y;
        else solo_list(3, COOP_OBJ_BOSS), solo_peer[3].status = COOP_OWNER_ST_DEAD;
        solo_run(250);
        assert(view_of(1, BOSS66).pct == 200);
    }
    /* a member whose lists go on without the boss is not quiet: it counts for the 6 s of a list, no longer */
    solo_start(3, COOP_DIFFICULTY_AUTO, BOSSES);
    load_boss(1, BOSS66, LIFE21);
    solo_list(2, COOP_OBJ_BOSS), solo_list(3, COOP_OBJ_BOSS);
    solo_run(1000);
    assert(view_of(1, BOSS66).pct == 300);
    solo_peer[3].mode = SOLO_IN_AREA;
    solo_run(COOP_OWNER_LIST_TTL_MS - 500);
    assert(view_of(1, BOSS66).pct == 300);
    solo_run(1000);
    assert(view_of(1, BOSS66).pct == 200 && view_of(1, BOSS66).listers == 2);
    puts("PASS world enemies: a member that goes quiet still counts in a life's percentage for 15 s (a Baba's players, a boss's listers); one that left, changed area or says it is not fit does not, nor one whose lists go on without the boss");
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);   /* (the lines that passed survive an assertion that aborts) */
    rule();
    off();
    breaks_cross();
    queue_full();
    loss_everywhere();
    late_joiner();
    rule_comes_on_later();
    consent();
    members_not_accepted_get_nothing();
    refusals();
    waits_for_present();
    other_area_and_kinds();
    flood();
    holding_keeps_the_set();
    holding_forgets_when_it_should();
    apply_count();
    enemy_numbers();
    damage_numbers();
    enemies_off();
    enemy_arguments();
    election();
    damage_once();
    life_snapshot();
    kill_once();
    copy_kill();
    handover_when_owner_leaves();
    handover_by_hint();
    asks_and_states();
    respawn();
    forged_enemy_messages();
    enemy_bit_and_area_changes();
    boss_class_and_bit();
    boss_readiness();
    boss_numbers();
    boss_fight_table();
    boss_who_is_counted();
    boss_fight_in_two_and_three_games();
    seed_baba_late_lister();
    seed_percentage_of_the_owner();
    seed_departed_players_total();
    seed_boss_late_lister();
    seed_reliable_once_and_again();
    seed_forged_and_held();
    handover_state_carries_the_percentage();
    abandon_an_orphaned_boss();
    abandon_waits_while_a_ready_member_is_there();
    abandon_waits_while_a_ready_member_is_downed();
    reset_proof_at_the_receiver();
    a_restarted_life_is_told_again();
    waiting_keeps_lives();
    owner_batch();
    late_totals();
    present_counter_survives_a_wait();
    present_counter_survives_two_waits();
    present_counter_survives_a_wait_across_the_cadence();
    a_new_session_starts_its_counter_again();
    a_status_is_told_while_it_waits();
    a_new_member_id_or_no_session_starts_its_counter_again();
    present_counter_survives_a_stop();
    owner_that_freezes_keeps_its_enemies();
    owner_whose_world_waits_keeps_its_enemies();
    owner_that_freezes_and_waits_while_the_peer_stalls_keeps_its_enemies();
    owner_gone_for_good_is_replaced();
    leaving_owner_is_replaced_at_once_after_a_pause();
    a_world_that_runs_again_knows_nothing_it_should_not();
    one_percentage_for_a_life_after_a_stall();
    a_provisional_percentage_that_the_owner_replaces_is_counted();
    a_provisional_life_stops_being_provisional_when_its_game_becomes_the_owner();
    the_provisional_percentage_of_a_life_that_ended_is_not_replaced();
    nothing_is_provisional_without_rule_51();
    the_count_has_a_grace();
    puts("PASS: the shared world's layer");
    return 0;
}
