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
static const uint64_t SESSION[GAMES + 1] = {0, 101, 202, 303};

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

static unsigned rnd(void) { return rng = rng * 1664525u + 1013904223u; }

static int enqueue(int to, int from, int event, const uint8_t *b, size_t n) {
    if (event && net_full) return 0;
    if (!event && rnd() % 100 < 20) return 1;            /* a datagram is lost now and then */
    assert(net_n < net_cap && n <= COOP_LEDGER_SET_BYTES);
    Packet *p = &net[net_n++];
    p->to = to, p->from = from, p->event = event, p->due = clock_ms + 1 + rnd() % LAG_MS, p->n = n;
    memcpy(p->bytes, b, n);
    if (event) events_to[to]++;
    else datagrams_to[to]++;
    return 1;
}
static int sink_datagram(void *user, int member, const uint8_t *b, size_t n) { return enqueue(member, (int)(intptr_t)user, 0, b, n); }
static int sink_event(void *user, int member, const uint8_t *b, size_t n) { return enqueue(member, (int)(intptr_t)user, 1, b, n); }

static CoopObjectId pot(uint64_t k) { CoopObjectId id = {0, k}; return id; }

static void set_room(int g, int in, unsigned bits, uint64_t area) {
    present[g] = in;
    CoopWorldRoom *r = &room[g];
    memset(r, 0, sizeof *r);
    r->bits = bits, r->self = g, r->area = area;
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
    net_n = 0, net_full = 0, clock_ms = 1000;
    memset(events_to, 0, sizeof events_to), memset(datagrams_to, 0, sizeof datagrams_to);
    for (int g = 1; g <= GAMES; g++) {
        if (!world[g]) world[g] = calloc(1, sizeof **world);
        const CoopWorldSink s = {sink_datagram, sink_event, NULL, (void *)(intptr_t)g};
        coop_world_init(world[g], &s);
        memset(&room[g], 0, sizeof room[g]);
        present[g] = 0;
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
            if (present[g]) {
                coop_world_room(world[g], &room[g], clock_ms);
                coop_world_frame(world[g], clock_ms);
            }
    }
}

static void join_all(unsigned bits_a, unsigned bits_b, uint64_t area_a, uint64_t area_b) {
    reset();
    present[1] = present[2] = 1;
    set_room(1, 1, bits_a, area_a), set_room(2, 1, bits_b, area_b);
    refresh_rooms();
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
    r.features.bytes[1] = 2;
    assert(coop_world_rule_bits(&r) == 0);                        /* a room that shares only what a later change shares: nothing here */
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
    /* a game on its own bit of an unsupported kind only: no engine */
    join_all(COOP_WORLD_ENEMIES, COOP_WORLD_ENEMIES, AREA_X, AREA_X);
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

int main(void) {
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
    puts("PASS: the shared world's layer");
    return 0;
}
