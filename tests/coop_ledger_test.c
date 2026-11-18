// Game-free tests of the shared world's ledgers (host/coop_ledger.c): up to three ledgers over a fake roster, clock and network (every
// ledger message is a reliable event: delayed and kept in order per pair, never lost or repeated by the network; the harness repeats and
// reorders what a test says). Nothing here reads a guest or opens a socket; tests/coop_world_loopback_test.c runs the same ledger over
// real sealed sessions, with loss, reordering, duplicates, forged senders and replays.
//
//   codecs      every message round-trips; every truncation, extension, bad count, bad value and repeated session is refused
//   damage      cumulative totals per player merged by the highest and summed; two hits at once make both; late, repeated, reordered and
//               replayed totals change nothing; a total comes only from its own player; the plausibility cap; the cap on life after a hand-over
//   generations a kill ends the totals of a life; the next life is the generation above; a total for a life not yet known to be next waits
//   sets        breaks and kills merged by union / highest, in any order any number of times; full sets; pending entries retried; batches
//   newcomer    the ask goes to the lead, then to everyone; the answer is one SET; unasked, repeated, forged and broken answers do nothing
//   made        counters 1, 2, 3...; gaps, late arrivals, repeats, too old, forged and unaccepted; the window; never wraps
//   random      peers that enter and leave an area, hit, break and kill over a delayed network with a full queue now and then
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "coop_ledger.h"

enum { MAXP = 4, PKTS = 512, APPLIED = 2048 };
static const uint64_t AREA = 0xA11CEull, AREA2 = 0xB0Bull;
static const uint64_t SESS[MAXP + 1] = {0, 300, 200, 100, 400};

static CoopObjectId oid(uint64_t key) { CoopObjectId id = {0, key}; return id; }
static CoopObjectId made(uint64_t session, uint64_t counter) { CoopObjectId id = {session, counter}; return id; }

typedef struct { int kind; CoopObjectId id; uint32_t value; } Ap;
typedef struct { uint64_t session; uint32_t total, gen; CoopObjectId id; } Dm;
typedef struct {
    CoopLedger l;                       // (about 110 KB: static)
    Ap ap[APPLIED];
    Dm dm[APPLIED];
    int nap, ndm;
} Peer;
static Peer P[MAXP + 1];
static int NP;
static uint64_t T;
static int room;                        // 0: the session has no room for an event: every send is refused

typedef struct { int from, to; uint64_t area, due, seq; size_t n; uint8_t bytes[COOP_LEDGER_SET_BYTES]; } Pkt;
static Pkt net[PKTS];
static int nnet;
static uint64_t pkt_seq, last_due[MAXP + 1][MAXP + 1];
static unsigned base_ms, jitter_ms;
static int sent_types[32], kept;       // kept: nothing is delivered, the test reads the queue
static int drop_type, drop_left;       // the next drop_left messages of this type are lost (an event given up)
static size_t last_set_n;
static uint64_t rng = 88172645463325252ull;
static unsigned rnd(void) { rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17; return (unsigned)(rng >> 16); }
// a DAMAGE message's totals as the SEED an owner tells (the same life, the percentage added)
static size_t seed_of(uint8_t *out, size_t cap, const CoopLedgerDamageMsg *d, unsigned pct) {
    CoopLedgerSeedMsg m;
    memset(&m, 0, sizeof m);
    m.area = d->area, m.id = d->id, m.gen = d->gen, m.pct = (uint16_t)pct, m.n = d->n;
    for (unsigned i = 0; i < d->n; i++) m.e[i].session = d->e[i].session, m.e[i].total = d->e[i].total;
    return coop_ledger_seed_msg_pack(out, cap, &m);
}

static int sink_send(void *user, int member, uint64_t area, int reliable, const uint8_t *bytes, size_t n) {
    const int from = (int)((Peer *)user - P);
    assert(reliable && n <= sizeof net[0].bytes && coop_ledger_type(bytes, n));   // every ledger message is a reliable event
    if (!room) return 0;
    const int type = coop_ledger_type(bytes, n);
    sent_types[type]++;
    if (type == COOP_LEDGER_SET) last_set_n = n;
    if (type == drop_type && drop_left > 0) {
        drop_left--;
        return 1;                                                                    // queued, then given up
    }
    for (int to = 1; to <= NP; to++) {
        if (to == from || (member && member != to)) continue;
        if (!member && P[to].l.area != area) continue;                               // "every accepted member in the area"
        assert(nnet < PKTS);
        Pkt *p = &net[nnet++];
        p->from = from, p->to = to, p->area = area, p->n = n, p->seq = ++pkt_seq;
        memcpy(p->bytes, bytes, n);
        p->due = T + base_ms + (jitter_ms ? rnd() % (jitter_ms + 1) : 0);
        if (p->due < last_due[from][to]) p->due = last_due[from][to];                // in order per pair
        last_due[from][to] = p->due;
    }
    return 1;
}
static void sink_set(void *user, uint64_t area, int kind, CoopObjectId id, uint32_t value) {
    Peer *p = user;
    assert(p->nap < APPLIED && area);
    p->ap[p->nap++] = (Ap){kind, id, value};
}
static void sink_damage(void *user, uint64_t area, CoopObjectId id, uint32_t gen, uint64_t session, uint32_t total) {
    Peer *p = user;
    assert(p->ndm < APPLIED && area);
    p->dm[p->ndm++] = (Dm){session, total, gen, id};
}

static void step(unsigned ms);
static void quiet(void);
static void world(int n) {
    memset(P, 0, sizeof P);
    nnet = 0, drop_type = drop_left = 0, last_set_n = 0;
    memset(last_due, 0, sizeof last_due);
    memset(sent_types, 0, sizeof sent_types);
    nnet = 0, NP = n, T = 10000, pkt_seq = 0, base_ms = jitter_ms = 0, room = 1, kept = 0;
    for (int i = 1; i <= n; i++) {
        CoopLedgerSink sink = {sink_send, sink_set, sink_damage, &P[i]};
        coop_ledger_init(&P[i].l, i, &sink);
        uint64_t sessions[COOP_LEDGER_MEMBERS + 1] = {0};
        uint32_t mask = 0;
        for (int m = 1; m <= n; m++) sessions[m] = SESS[m], mask |= 1u << m;
        coop_ledger_roster(&P[i].l, sessions, mask, T);
        coop_ledger_area(&P[i].l, AREA, T);
    }
    step(20);                 // the first asks of games that start together are answered
    step(COOP_LEDGER_ANSWER_MS);   // (and a member is answered once a second at most: a test that sends an ask starts after that)
    quiet();                  // and a test starts with nothing counted
}

static void deliver(void) {
    for (;;) {
        int pick = -1;
        for (int i = 0; i < nnet; i++)
            if (net[i].due <= T && (pick < 0 || net[i].due < net[pick].due || (net[i].due == net[pick].due && net[i].seq < net[pick].seq))) pick = i;
        if (pick < 0) return;
        const Pkt p = net[pick];
        memmove(&net[pick], &net[pick + 1], (size_t)(nnet - pick - 1) * sizeof net[0]);
        nnet--;
        coop_ledger_receive(&P[p.to].l, p.from, p.bytes, p.n, T);
    }
}

// who else is in this ledger's area, and who leads it (lowest session, then lowest member), as the owner engine would say
static uint32_t members_in(int i) {
    uint32_t mask = 0;
    for (int m = 1; m <= NP; m++)
        if (m != i && P[i].l.area && P[m].l.area == P[i].l.area) mask |= 1u << m;
    return mask;
}
static int lead_of(int i) {
    int lead = 0;
    for (int m = 1; m <= NP; m++)
        if ((members_in(i) >> m & 1) && (!lead || SESS[m] < SESS[lead])) lead = m;
    return lead;
}
static void step(unsigned ms) {
    for (unsigned done = 0; done < ms; done++) {
        T++;
        if (!kept) deliver();
        for (int i = 1; i <= NP; i++) coop_ledger_tick(&P[i].l, T, members_in(i), lead_of(i));
    }
}

static const CoopLedgerArea *area_of(int peer, uint64_t area) {
    for (unsigned i = 0; i < COOP_LEDGER_AREAS; i++)
        if (P[peer].l.a[i].used && P[peer].l.a[i].area == area) return &P[peer].l.a[i];
    return NULL;
}
static unsigned count_ap(int peer, int kind) {
    unsigned n = 0;
    for (int i = 0; i < P[peer].nap; i++) n += P[peer].ap[i].kind == kind;
    return n;
}

// ---- codecs

static void test_numbers(void) {
    assert(COOP_LEDGER_BREAKS == 512 && COOP_LEDGER_KILLS == 256 && COOP_LEDGER_OBJECTS == 64 && COOP_LEDGER_PLAYERS == 16 && COOP_LEDGER_AREAS == 4);
    assert(COOP_LEDGER_FLUSH_MS == 100 && COOP_LEDGER_RETRY_MS == 1000 && COOP_LEDGER_ANSWER_MS == 1000 && COOP_LEDGER_WAIT_MS == 3000);
    assert(COOP_LEDGER_ASK_TRIES == 4 && COOP_MADE_MAX == 0xFFFFFFF0u && COOP_LEDGER_TOTAL_MAX == 1 << 24);
    // a SET and every other message fits what the session carries: a SET in one reliable event (16 KiB), the rest in a message (1146 bytes)
    assert(COOP_LEDGER_SET_BYTES == 15374 && COOP_LEDGER_SET_BYTES <= 16384);
    assert(COOP_LEDGER_DAMAGE_HEAD + 12 * COOP_LEDGER_DAMAGE_MAX <= 1146 && COOP_LEDGER_DELTA_HEAD + 20 * COOP_LEDGER_DAMAGE_MAX <= 1146);
    assert(COOP_LEDGER_SET_ASK_BYTES <= 1146 && COOP_LEDGER_MADE_ASK_HEAD + 4 * COOP_LEDGER_ASK_MAX <= 1146);
    assert(COOP_LEDGER_SEED == 21 && COOP_LEDGER_SEED_HEAD + 12 * COOP_LEDGER_DAMAGE_MAX <= COOP_OWNER_STATE_MAX + 33 && COOP_LEDGER_SEED_HEAD + 12 * 13 <= COOP_OWNER_STATE_MAX);   // (a hand-over's state holds thirteen players)
    assert(COOP_LEDGER_PCT_MIN == 100 && COOP_LEDGER_PCT_MAX == 800);
    // the types do not meet the owner engine's
    assert((int)COOP_LEDGER_DAMAGE > (int)COOP_OWNER_OWNERS && coop_owner_type((const uint8_t *)"\1\x10", 2) == 0 && coop_ledger_type((const uint8_t *)"\1\x02", 2) == 0);
    assert(coop_ledger_type((const uint8_t *)"\1\x15", 2) == COOP_LEDGER_SEED && coop_ledger_type((const uint8_t *)"\1\x16", 2) == 0 && coop_ledger_type((const uint8_t *)"\1\x0f", 2) == 0);
    puts("PASS ledger: the numbers are the documented ones; a SET fits one reliable event and the rest one message; the types do not meet the owner's");
}

static void test_codecs(void) {
    CoopLedgerDamageMsg d, dq;
    uint8_t b[COOP_LEDGER_DAMAGE_HEAD + 12 * COOP_LEDGER_DAMAGE_MAX + 4];
    memset(&d, 0, sizeof d);
    d.area = AREA, d.id = made(7, 8), d.gen = 3, d.n = 3;
    for (unsigned i = 0; i < 3; i++) d.e[i].session = 100 + i, d.e[i].total = 10 * (i + 1);
    size_t n = coop_ledger_damage_pack(b, sizeof b, &d);
    assert(n == COOP_LEDGER_DAMAGE_HEAD + 36 && coop_ledger_type(b, n) == COOP_LEDGER_DAMAGE);
    assert(coop_ledger_damage_parse(b, n, &dq) && dq.gen == 3 && dq.n == 3 && dq.id.session == 7 && dq.e[2].total == 30 && dq.e[1].session == 101);
    for (size_t i = 0; i < n; i++) assert(!coop_ledger_damage_parse(b, i, &dq));
    b[n] = 0;
    assert(!coop_ledger_damage_parse(b, n + 1, &dq));
    for (size_t at = 0; at < n; at++)
        for (int bit = 0; bit < 8; bit++) {
            uint8_t c[sizeof b], e[sizeof b];
            memcpy(c, b, n), c[at] ^= (uint8_t)(1u << bit);
            if (coop_ledger_damage_parse(c, n, &dq)) assert(coop_ledger_damage_pack(e, sizeof e, &dq) == n && !memcmp(c, e, n));
        }
    CoopLedgerDamageMsg bad = d;
    bad.n = 0; assert(!coop_ledger_damage_pack(b, sizeof b, &bad));
    bad = d, bad.n = COOP_LEDGER_DAMAGE_MAX + 1; assert(!coop_ledger_damage_pack(b, sizeof b, &bad));
    bad = d, bad.gen = 0; assert(!coop_ledger_damage_pack(b, sizeof b, &bad));
    bad = d, bad.gen = COOP_LEDGER_GEN_MAX + 1; assert(!coop_ledger_damage_pack(b, sizeof b, &bad));
    bad = d, bad.e[1].session = bad.e[0].session; assert(!coop_ledger_damage_pack(b, sizeof b, &bad));   // a session twice
    bad = d, bad.e[1].session = 0; assert(!coop_ledger_damage_pack(b, sizeof b, &bad));
    bad = d, bad.e[1].total = COOP_LEDGER_TOTAL_MAX + 1; assert(!coop_ledger_damage_pack(b, sizeof b, &bad));
    bad = d, bad.area = 0; assert(!coop_ledger_damage_pack(b, sizeof b, &bad));
    bad = d, bad.id.key = 0; assert(!coop_ledger_damage_pack(b, sizeof b, &bad));
    assert(!coop_ledger_damage_pack(b, n - 1, &d));
    d.n = COOP_LEDGER_DAMAGE_MAX;
    for (unsigned i = 0; i < d.n; i++) d.e[i].session = 500 + i, d.e[i].total = i;
    assert(coop_ledger_damage_pack(b, sizeof b, &d) == COOP_LEDGER_DAMAGE_HEAD + 12 * 16);

    // a SEED: the totals of every player and the life's percentage
    CoopLedgerSeedMsg sm, sq;
    uint8_t sb[COOP_LEDGER_SEED_HEAD + 12 * COOP_LEDGER_DAMAGE_MAX + 4];
    memset(&sm, 0, sizeof sm);
    sm.area = AREA, sm.id = made(7, 8), sm.gen = 3, sm.pct = 300, sm.n = 3;
    for (unsigned i = 0; i < 3; i++) sm.e[i].session = 100 + i, sm.e[i].total = 10 * (i + 1);
    n = coop_ledger_seed_msg_pack(sb, sizeof sb, &sm);
    assert(n == COOP_LEDGER_SEED_HEAD + 36 && coop_ledger_type(sb, n) == COOP_LEDGER_SEED);
    assert(coop_ledger_seed_msg_parse(sb, n, &sq) && sq.gen == 3 && sq.pct == 300 && sq.n == 3 && sq.id.session == 7 && sq.e[2].total == 30 && sq.e[1].session == 101);
    assert(!coop_ledger_damage_parse(sb, n, &dq));                                                   // (not a DAMAGE: another type)
    for (size_t i = 0; i < n; i++) assert(!coop_ledger_seed_msg_parse(sb, i, &sq));
    sb[n] = 0;
    assert(!coop_ledger_seed_msg_parse(sb, n + 1, &sq));
    for (size_t at = 0; at < n; at++)
        for (int bit = 0; bit < 8; bit++) {
            uint8_t c[sizeof sb], e[sizeof sb];
            memcpy(c, sb, n), c[at] ^= (uint8_t)(1u << bit);
            if (coop_ledger_seed_msg_parse(c, n, &sq)) assert(coop_ledger_seed_msg_pack(e, sizeof e, &sq) == n && !memcmp(c, e, n));
        }
    CoopLedgerSeedMsg sbad = sm;
    sbad.n = 0; assert(!coop_ledger_seed_msg_pack(sb, sizeof sb, &sbad));
    sbad = sm, sbad.n = COOP_LEDGER_DAMAGE_MAX + 1; assert(!coop_ledger_seed_msg_pack(sb, sizeof sb, &sbad));
    sbad = sm, sbad.gen = 0; assert(!coop_ledger_seed_msg_pack(sb, sizeof sb, &sbad));
    sbad = sm, sbad.gen = COOP_LEDGER_GEN_MAX + 1; assert(!coop_ledger_seed_msg_pack(sb, sizeof sb, &sbad));
    sbad = sm, sbad.pct = 99; assert(!coop_ledger_seed_msg_pack(sb, sizeof sb, &sbad));
    sbad = sm, sbad.pct = 0; assert(!coop_ledger_seed_msg_pack(sb, sizeof sb, &sbad));
    sbad = sm, sbad.pct = 801; assert(!coop_ledger_seed_msg_pack(sb, sizeof sb, &sbad));
    sbad = sm, sbad.pct = 100; assert(coop_ledger_seed_msg_pack(sb, sizeof sb, &sbad));
    sbad = sm, sbad.pct = 800; assert(coop_ledger_seed_msg_pack(sb, sizeof sb, &sbad));
    sbad = sm, sbad.e[1].session = sbad.e[0].session; assert(!coop_ledger_seed_msg_pack(sb, sizeof sb, &sbad));   // a session twice
    sbad = sm, sbad.e[1].session = 0; assert(!coop_ledger_seed_msg_pack(sb, sizeof sb, &sbad));
    sbad = sm, sbad.e[1].total = COOP_LEDGER_TOTAL_MAX + 1; assert(!coop_ledger_seed_msg_pack(sb, sizeof sb, &sbad));
    sbad = sm, sbad.area = 0; assert(!coop_ledger_seed_msg_pack(sb, sizeof sb, &sbad));
    sbad = sm, sbad.id.key = 0; assert(!coop_ledger_seed_msg_pack(sb, sizeof sb, &sbad));
    assert(!coop_ledger_seed_msg_pack(sb, COOP_LEDGER_SEED_HEAD + 35, &sm));
    sm.n = COOP_LEDGER_DAMAGE_MAX;
    for (unsigned i = 0; i < sm.n; i++) sm.e[i].session = 500 + i, sm.e[i].total = i;
    assert(coop_ledger_seed_msg_pack(sb, sizeof sb, &sm) == COOP_LEDGER_SEED_HEAD + 12 * 16);

    CoopLedgerDeltaMsg m, mq;
    uint8_t db[COOP_LEDGER_DELTA_HEAD + 20 * COOP_LEDGER_DAMAGE_MAX + 4];
    memset(&m, 0, sizeof m);
    m.area = AREA, m.kind = COOP_LEDGER_KILL, m.n = 2, m.e[0].id = oid(5), m.e[0].value = 3, m.e[1].id = made(9, 1), m.e[1].value = 1;
    n = coop_ledger_delta_pack(db, sizeof db, &m);
    assert(n == COOP_LEDGER_DELTA_HEAD + 40 && coop_ledger_delta_parse(db, n, &mq) && mq.kind == COOP_LEDGER_KILL && mq.e[0].value == 3 && mq.e[1].id.session == 9);
    for (size_t i = 0; i < n; i++) assert(!coop_ledger_delta_parse(db, i, &mq));
    assert(!coop_ledger_delta_parse(db, n + 1, &mq));
    CoopLedgerDeltaMsg x = m;
    x.kind = 0; assert(!coop_ledger_delta_pack(db, sizeof db, &x));
    x = m, x.kind = 3; assert(!coop_ledger_delta_pack(db, sizeof db, &x));
    x = m, x.e[0].value = 0; assert(!coop_ledger_delta_pack(db, sizeof db, &x));
    x = m, x.e[0].value = COOP_LEDGER_GEN_MAX + 1; assert(!coop_ledger_delta_pack(db, sizeof db, &x));
    x = m, x.kind = COOP_LEDGER_BREAK; assert(!coop_ledger_delta_pack(db, sizeof db, &x));          // a break's value is 1
    x.e[0].value = x.e[1].value = 1; assert(coop_ledger_delta_pack(db, sizeof db, &x));
    x = m, x.n = 17; assert(!coop_ledger_delta_pack(db, sizeof db, &x));
    x = m, x.e[1].id.key = 0; assert(!coop_ledger_delta_pack(db, sizeof db, &x));
    // a RESET: a generation that ended without a death (kind 4); the flag the kill set keeps is never on the wire of a DELTA
    x = m, x.kind = COOP_LEDGER_RESET; assert(coop_ledger_delta_pack(db, sizeof db, &x) == COOP_LEDGER_DELTA_HEAD + 40);
    assert(coop_ledger_delta_parse(db, COOP_LEDGER_DELTA_HEAD + 40, &mq) && mq.kind == COOP_LEDGER_RESET && mq.e[0].value == 3);
    for (size_t i = 0; i < COOP_LEDGER_DELTA_HEAD + 40; i++) assert(!coop_ledger_delta_parse(db, i, &mq));
    x = m, x.kind = COOP_LEDGER_RESET, x.e[0].value = 0; assert(!coop_ledger_delta_pack(db, sizeof db, &x));
    x = m, x.kind = COOP_LEDGER_RESET, x.e[0].value = COOP_LEDGER_GEN_MAX + 1; assert(!coop_ledger_delta_pack(db, sizeof db, &x));
    x = m, x.kind = COOP_LEDGER_RESET, x.e[0].value = 3u | (1u << 30); assert(!coop_ledger_delta_pack(db, sizeof db, &x));
    x = m, x.e[0].value = 3u | (1u << 30); assert(!coop_ledger_delta_pack(db, sizeof db, &x));          // (nor a kill's)
    x = m, x.kind = 5; assert(!coop_ledger_delta_pack(db, sizeof db, &x));
    x = m, x.kind = 6; assert(!coop_ledger_delta_pack(db, sizeof db, &x));
    x = m, x.kind = 8; assert(!coop_ledger_delta_pack(db, sizeof db, &x));

    CoopLedgerSetAsk a, aq;
    uint8_t ab[COOP_LEDGER_SET_ASK_BYTES + 2];
    a = (CoopLedgerSetAsk){AREA, 0xDEADBEEFCAFEull, 3, 2, 512, 256};
    n = coop_ledger_set_ask_pack(ab, sizeof ab, &a);
    assert(n == COOP_LEDGER_SET_ASK_BYTES && coop_ledger_set_ask_parse(ab, n, &aq) && aq.digest == a.digest && aq.breaks == 512 && aq.kills == 256 && aq.attempt == 2);
    for (size_t i = 0; i < n; i++) assert(!coop_ledger_set_ask_parse(ab, i, &aq));
    assert(!coop_ledger_set_ask_parse(ab, n + 1, &aq));
    CoopLedgerSetAsk y = a;
    y.kinds = 0; assert(!coop_ledger_set_ask_pack(ab, sizeof ab, &y));
    y = a, y.kinds = 4; assert(!coop_ledger_set_ask_pack(ab, sizeof ab, &y));
    y = a, y.attempt = 4; assert(!coop_ledger_set_ask_pack(ab, sizeof ab, &y));
    y = a, y.breaks = 513; assert(!coop_ledger_set_ask_pack(ab, sizeof ab, &y));
    y = a, y.kills = 257; assert(!coop_ledger_set_ask_pack(ab, sizeof ab, &y));
    y = a, y.area = 0; assert(!coop_ledger_set_ask_pack(ab, sizeof ab, &y));

    CoopMadeAsk k, kq;
    uint8_t kb[COOP_LEDGER_MADE_ASK_HEAD + 4 * COOP_LEDGER_ASK_MAX + 2];
    memset(&k, 0, sizeof k);
    k.maker = 77, k.n = 3, k.counter[0] = 4, k.counter[1] = 9, k.counter[2] = COOP_MADE_MAX;
    n = coop_made_ask_pack(kb, sizeof kb, &k);
    assert(n == COOP_LEDGER_MADE_ASK_HEAD + 12 && coop_made_ask_parse(kb, n, &kq) && kq.maker == 77 && kq.counter[2] == COOP_MADE_MAX);
    for (size_t i = 0; i < n; i++) assert(!coop_made_ask_parse(kb, i, &kq));
    assert(!coop_made_ask_parse(kb, n + 1, &kq));
    CoopMadeAsk z = k;
    z.n = 0; assert(!coop_made_ask_pack(kb, sizeof kb, &z));
    z = k, z.maker = 0; assert(!coop_made_ask_pack(kb, sizeof kb, &z));
    z = k, z.counter[1] = 0; assert(!coop_made_ask_pack(kb, sizeof kb, &z));
    z = k, z.counter[1] = COOP_MADE_MAX + 1; assert(!coop_made_ask_pack(kb, sizeof kb, &z));
    z = k, z.n = 17; assert(!coop_made_ask_pack(kb, sizeof kb, &z));
    puts("PASS ledger: codecs are exact, bounded and refuse every truncation, extension, bad count, bad value and repeated session");
}

// a SET built by hand: nb breaks then nk kills, ids 100.. and 200..
static size_t set_bytes(uint8_t *out, uint64_t area, unsigned nb, unsigned nk, unsigned break_value, unsigned kill_value) {
    uint8_t *w = out;
    *w++ = COOP_LEDGER_VERSION, *w++ = COOP_LEDGER_SET;
    for (int i = 0; i < 8; i++) *w++ = (uint8_t)(area >> (8 * i));
    *w++ = (uint8_t)nb, *w++ = (uint8_t)(nb >> 8), *w++ = (uint8_t)nk, *w++ = (uint8_t)(nk >> 8);
    for (unsigned i = 0; i < nb + nk; i++) {
        const uint64_t key = i < nb ? 100u + i : 200u + (i - nb);
        const uint32_t v = i < nb ? break_value : kill_value;
        memset(w, 0, 8), w += 8;
        for (int j = 0; j < 8; j++) *w++ = (uint8_t)(key >> (8 * j));
        for (int j = 0; j < 4; j++) *w++ = (uint8_t)(v >> (8 * j));
    }
    return (size_t)(w - out);
}

static void test_set_head(void) {
    static uint8_t b[COOP_LEDGER_SET_BYTES + 8];
    CoopLedgerSetHead h;
    size_t n = set_bytes(b, AREA, 3, 2, 1, 4);
    assert(n == COOP_LEDGER_SET_HEAD + 100 && coop_ledger_set_head(b, n, &h) && h.area == AREA && h.breaks == 3 && h.kills == 2);
    for (size_t i = 0; i < n; i++) assert(!coop_ledger_set_head(b, i, &h));
    assert(!coop_ledger_set_head(b, n + 1, &h));
    n = set_bytes(b, AREA, 0, 0, 1, 1);
    assert(n == COOP_LEDGER_SET_HEAD && coop_ledger_set_head(b, n, &h) && !h.breaks && !h.kills);   // an empty SET is valid: "you hold all of it"
    n = set_bytes(b, 0, 1, 0, 1, 1); assert(!coop_ledger_set_head(b, n, &h));                        // no area
    n = set_bytes(b, AREA, 1, 0, 2, 1); assert(!coop_ledger_set_head(b, n, &h));                     // a break's value is 1
    n = set_bytes(b, AREA, 0, 1, 1, 0); assert(!coop_ledger_set_head(b, n, &h));                     // a kill's generation is not 0
    n = set_bytes(b, AREA, 0, 1, 1, COOP_LEDGER_GEN_MAX + 1); assert(!coop_ledger_set_head(b, n, &h));
    n = set_bytes(b, AREA, 513, 0, 1, 1); assert(!coop_ledger_set_head(b, n, &h));                   // more than a set holds
    n = set_bytes(b, AREA, 0, 257, 1, 1); assert(!coop_ledger_set_head(b, n, &h));
    n = set_bytes(b, AREA, 512, 256, 1, 1);
    assert(n == COOP_LEDGER_SET_BYTES && coop_ledger_set_head(b, n, &h) && h.breaks == 512 && h.kills == 256);
    n = set_bytes(b, AREA, 2, 0, 1, 1);
    memset(b + COOP_LEDGER_SET_HEAD, 0, 16); assert(!coop_ledger_set_head(b, n, &h));                // an entry with no key
    n = set_bytes(b, AREA, 2, 0, 1, 1);
    b[COOP_LEDGER_SET_HEAD + 20 + 16] = 0; b[COOP_LEDGER_SET_HEAD + 20 + 17] = 0;                      // (the second entry's value is 0)
    assert(!coop_ledger_set_head(b, n, &h));
    // a kill entry may be the flagged one of an abandoned generation (the flag is bit 30 of the value), never a generation 0 or a stray bit
    CoopLedgerSetHead hh;
    n = set_bytes(b, AREA, 1, 2, 1, (1u << 30) | 2);
    assert(coop_ledger_set_head(b, n, &hh) && hh.kills == 2);
    n = set_bytes(b, AREA, 1, 2, 1, 1u << 30);
    assert(!coop_ledger_set_head(b, n, &hh));
    n = set_bytes(b, AREA, 1, 2, 1, (1u << 31) | 2);
    assert(!coop_ledger_set_head(b, n, &hh));
    n = set_bytes(b, AREA, 1, 2, 1, (1u << 30) | (COOP_LEDGER_GEN_MAX + 1));
    assert(!coop_ledger_set_head(b, n, &hh));
    n = set_bytes(b, AREA, 2, 0, (1u << 30) | 1, 1);                                                   // (a break's value is 1 and nothing else)
    assert(!coop_ledger_set_head(b, n, &hh));
    puts("PASS ledger: a SET is exact, its counts and every entry valid, or it is refused whole");
}

// ---- damage

static const CoopObjectId E1 = {0, 1};

static void test_damage_merge(void) {
    // two players strike at once: totals of 2 and 2 are 4, not 2 (one shared total merged by "highest wins" would lose a hit)
    world(2);
    assert(coop_ledger_hit(&P[1].l, E1, 1, T) == 1 && coop_ledger_hit(&P[1].l, E1, 1, T) == 2);
    assert(coop_ledger_hit(&P[2].l, E1, 2, T) == 2);
    step(150);
    for (int i = 1; i <= 2; i++) {
        assert(coop_ledger_total(&P[i].l, E1) == 4 && coop_ledger_player_total(&P[i].l, E1, SESS[1]) == 2 && coop_ledger_player_total(&P[i].l, E1, SESS[2]) == 2);
        assert(coop_ledger_life_cap(&P[i].l, E1, 10) == 6 && coop_ledger_life_cap(&P[i].l, E1, 3) == 0 && coop_ledger_life_cap(&P[i].l, E1, 4) == 0);
    }
    assert(P[1].ndm == 1 && P[2].ndm == 1 && P[1].dm[0].session == SESS[2] && P[1].dm[0].total == 2 && P[1].dm[0].gen == 1);
    // a total that is lower, repeated, late or recorded earlier changes nothing and tells nothing
    CoopLedgerDamageMsg m;
    uint8_t b[COOP_LEDGER_DAMAGE_HEAD + 12];
    memset(&m, 0, sizeof m);
    m.area = AREA, m.id = E1, m.gen = 1, m.n = 1, m.e[0].session = SESS[2];
    for (uint32_t total = 2; total >= 1; total--) {
        m.e[0].total = total;
        const size_t n = coop_ledger_damage_pack(b, sizeof b, &m);
        assert(coop_ledger_receive(&P[1].l, 2, b, n, T) == COOP_LEDGER_IGNORED && coop_ledger_total(&P[1].l, E1) == 4 && P[1].ndm == 1);
    }
    m.e[0].total = 5;
    size_t n = coop_ledger_damage_pack(b, sizeof b, &m);
    assert(coop_ledger_receive(&P[1].l, 2, b, n, T) == COOP_LEDGER_APPLIED && coop_ledger_total(&P[1].l, E1) == 7 && P[1].ndm == 2);   // higher: taken
    assert(coop_ledger_receive(&P[1].l, 2, b, n, T) == COOP_LEDGER_IGNORED && coop_ledger_total(&P[1].l, E1) == 7);                      // and again: not
    // the same player's totals in any order, any number of times, on fresh ledgers: the highest, not the last
    for (unsigned seed = 1; seed <= 50; seed++) {
        world(2);
        rng = seed * 7919u;
        uint32_t top = 0;
        m.gen = 1, m.n = 1, m.e[0].session = SESS[2];
        for (unsigned k = 0; k < 12; k++) {
            m.e[0].total = 1 + rnd() % 30;
            n = coop_ledger_damage_pack(b, sizeof b, &m);
            coop_ledger_receive(&P[1].l, 2, b, n, T);
            if (m.e[0].total > top) top = m.e[0].total;
            for (unsigned r = rnd() % 3; r; r--) coop_ledger_receive(&P[1].l, 2, b, n, T);
            assert(coop_ledger_player_total(&P[1].l, E1, SESS[2]) == top);
        }
    }
    puts("PASS ledger: totals per player merged by the highest and summed: two hits at once make both; late, repeated and reordered totals change nothing");
}

static void test_damage_sources_and_caps(void) {
    world(3);
    CoopLedgerDamageMsg m;
    uint8_t b[COOP_LEDGER_DAMAGE_HEAD + 24];
    memset(&m, 0, sizeof m);
    m.area = AREA, m.id = E1, m.gen = 1, m.n = 1, m.e[0].session = SESS[3], m.e[0].total = 9;
    size_t n = coop_ledger_damage_pack(b, sizeof b, &m);
    // member 2 names member 3's session: made up in another player's name. Refused, nothing taken.
    assert(coop_ledger_receive(&P[1].l, 2, b, n, T) == COOP_LEDGER_REFUSED && coop_ledger_total(&P[1].l, E1) == 0);
    assert(coop_ledger_receive(&P[1].l, 3, b, n, T) == COOP_LEDGER_APPLIED && coop_ledger_total(&P[1].l, E1) == 9);
    m.e[0].session = SESS[2], m.n = 2, m.e[1].session = SESS[3], m.e[1].total = 5;                   // two sessions in one message from a player
    n = coop_ledger_damage_pack(b, sizeof b, &m);
    assert(coop_ledger_receive(&P[1].l, 2, b, n, T) == COOP_LEDGER_REFUSED);
    // the other way in: a hand-over state from the owner carries every player's total, merged by the highest, not by the sender's session
    uint8_t sd[COOP_LEDGER_SEED_HEAD + 24];
    const size_t sn2 = seed_of(sd, sizeof sd, &m, 140);
    assert(coop_ledger_receive(&P[1].l, 2, sd, sn2, T) == COOP_LEDGER_REFUSED);                         // a SEED is not a message of a player: only the layer takes it, from an owner
    unsigned pct_out = 7;
    assert(coop_ledger_seed_take(&P[1].l, sd, sn2, &pct_out, T) == 1 && pct_out == 140 && coop_ledger_player_total(&P[1].l, E1, SESS[2]) == 9);   // member 3 had 9: 5 does not lower it; member 2's 9 is new
    assert(coop_ledger_total(&P[1].l, E1) == 18);
    assert(coop_ledger_seed_take(&P[1].l, sd, 5, &pct_out, T) == -1 && pct_out == 0 && coop_ledger_seed_take(&P[1].l, sd, sn2, NULL, T) == 0);   // (not exact: nothing, no percentage; again: nothing rose)
    assert(coop_ledger_seed_take(&P[1].l, b, n, &pct_out, T) == -1);                                      // a DAMAGE message is no seed
    // senders that are not members, not accepted, or this game itself
    assert(coop_ledger_receive(&P[1].l, 1, b, n, T) == COOP_LEDGER_REFUSED && coop_ledger_receive(&P[1].l, 0, b, n, T) == COOP_LEDGER_REFUSED);
    assert(coop_ledger_receive(&P[1].l, 9, b, n, T) == COOP_LEDGER_REFUSED);
    uint64_t sessions[COOP_LEDGER_MEMBERS + 1] = {0, SESS[1], SESS[2], SESS[3]};
    coop_ledger_roster(&P[1].l, sessions, 1u << 3, T);                                               // consent for member 2 taken back
    m.n = 1, m.e[0].session = SESS[2], m.e[0].total = 20;
    n = coop_ledger_damage_pack(b, sizeof b, &m);
    assert(coop_ledger_receive(&P[1].l, 2, b, n, T) == COOP_LEDGER_REFUSED && coop_ledger_player_total(&P[1].l, E1, SESS[2]) == 9);
    // an area other than this game's, or a game that is nowhere
    world(2);
    m.area = AREA2, m.e[0].session = SESS[2], m.e[0].total = 3;
    n = coop_ledger_damage_pack(b, sizeof b, &m);
    assert(coop_ledger_receive(&P[1].l, 2, b, n, T) == COOP_LEDGER_IGNORED && coop_ledger_total(&P[1].l, E1) == 0);
    coop_ledger_area(&P[1].l, 0, T);
    m.area = AREA;
    n = coop_ledger_damage_pack(b, sizeof b, &m);
    assert(coop_ledger_receive(&P[1].l, 2, b, n, T) == COOP_LEDGER_IGNORED && !coop_ledger_hit(&P[1].l, E1, 1, T));

    // the plausibility cap: no player could have taken more than the whole enemy
    world(2);
    coop_ledger_cap(&P[1].l, E1, 10, T);
    assert(coop_ledger_hit(&P[1].l, E1, 4, T) == 4 && coop_ledger_hit(&P[1].l, E1, 100, T) == 10 && coop_ledger_hit(&P[1].l, E1, 1, T) == 10);   // saturates, never wraps
    m.area = AREA, m.n = 1, m.e[0].session = SESS[2], m.e[0].total = 11;
    n = coop_ledger_damage_pack(b, sizeof b, &m);
    assert(coop_ledger_receive(&P[1].l, 2, b, n, T) == COOP_LEDGER_REFUSED && coop_ledger_player_total(&P[1].l, E1, SESS[2]) == 0);
    m.e[0].total = 10;
    n = coop_ledger_damage_pack(b, sizeof b, &m);
    assert(coop_ledger_receive(&P[1].l, 2, b, n, T) == COOP_LEDGER_APPLIED && coop_ledger_total(&P[1].l, E1) == 20);
    coop_ledger_cap(&P[1].l, E1, 6, T);                                                               // a lower cap clamps what is kept
    assert(coop_ledger_player_total(&P[1].l, E1, SESS[1]) == 6 && coop_ledger_player_total(&P[1].l, E1, SESS[2]) == 6);
    assert(!coop_ledger_hit(&P[1].l, oid(0), 1, T));
    world(2);
    assert(coop_ledger_hit(&P[1].l, E1, UINT32_MAX, T) == COOP_LEDGER_TOTAL_MAX && coop_ledger_hit(&P[1].l, E1, UINT32_MAX, T) == COOP_LEDGER_TOTAL_MAX);
    puts("PASS ledger: a total comes only from its own player (or an owner's state); a total above the cap is refused; totals saturate");
}

static void test_damage_send(void) {
    world(2);
    assert(coop_ledger_hit(&P[1].l, E1, 1, T) == 1);
    assert(!sent_types[COOP_LEDGER_DAMAGE]);                       // the hit itself sends nothing: the tick does, at most every 100 ms
    step(1);
    assert(sent_types[COOP_LEDGER_DAMAGE] == 1);
    for (int i = 0; i < 10; i++) coop_ledger_hit(&P[1].l, E1, 1, T), step(5);   // 50 ms of hits: one message when 100 ms are up, the newest total
    assert(sent_types[COOP_LEDGER_DAMAGE] == 1);
    step(60);
    assert(sent_types[COOP_LEDGER_DAMAGE] == 2 && coop_ledger_player_total(&P[2].l, E1, SESS[1]) == 11);
    step(1000);
    assert(sent_types[COOP_LEDGER_DAMAGE] == 2);                  // nothing changed: nothing sent
    // a session without room: the total is kept and sent when there is room, once
    coop_ledger_hit(&P[1].l, E1, 3, T);
    room = 0;
    step(500);
    assert(sent_types[COOP_LEDGER_DAMAGE] == 2 && coop_ledger_player_total(&P[2].l, E1, SESS[1]) == 11);
    room = 1;
    step(5);
    assert(sent_types[COOP_LEDGER_DAMAGE] == 3 && coop_ledger_player_total(&P[2].l, E1, SESS[1]) == 14);
    puts("PASS ledger: a changed total is sent at most every 100 ms with its newest value; a full queue is retried, not lost");
}

static unsigned dmg_used(int peer) {
    unsigned n = 0;
    for (unsigned i = 0; i < COOP_LEDGER_OBJECTS; i++) n += P[peer].l.d[i].used;
    return n;
}

static void test_generations(void) {
    world(2);
    assert(coop_ledger_gen(&P[1].l, E1) == 1 && coop_ledger_killed(&P[1].l, E1) == 0);
    coop_ledger_hit(&P[1].l, E1, 4, T), coop_ledger_hit(&P[2].l, E1, 3, T);
    step(150);
    assert(coop_ledger_total(&P[1].l, E1) == 7);
    // a kill of generation 1 ends its totals; the next life is generation 2 with nothing taken yet
    assert(dmg_used(1) == 1 && dmg_used(2) == 1);
    assert(coop_ledger_kill(&P[1].l, E1, 1, T) == 1);
    assert(dmg_used(1) == 0);                                                                       // the slots of the life that ended are free
    assert(coop_ledger_gen(&P[1].l, E1) == 2 && coop_ledger_total(&P[1].l, E1) == 0 && coop_ledger_player_total(&P[1].l, E1, SESS[1]) == 0);
    step(10);
    assert(dmg_used(2) == 0 && coop_ledger_gen(&P[2].l, E1) == 2 && coop_ledger_total(&P[2].l, E1) == 0 && coop_ledger_killed(&P[2].l, E1) == 1);
    // totals belong to the area they were taken in: leaving it and coming back to enemies made new, they do not return
    world(2);
    assert(coop_ledger_hit(&P[1].l, E1, 3, T) == 3 && coop_ledger_total(&P[1].l, E1) == 3);
    coop_ledger_area(&P[1].l, AREA2, T);
    coop_ledger_area(&P[1].l, AREA, T);
    assert(coop_ledger_total(&P[1].l, E1) == 0 && dmg_used(1) == 0 && coop_ledger_life_cap(&P[1].l, E1, 10) == 10);
    world(2);
    coop_ledger_hit(&P[1].l, E1, 4, T), coop_ledger_hit(&P[2].l, E1, 3, T);
    step(150);
    assert(coop_ledger_kill(&P[1].l, E1, 1, T) == 1);
    step(10);
    assert(coop_ledger_life_cap(&P[2].l, E1, 10) == 10);
    // a late total of the life that ended is over; one of a life not yet known to be next waits for the kill that explains it
    CoopLedgerDamageMsg m;
    uint8_t b[COOP_LEDGER_DAMAGE_HEAD + 12];
    memset(&m, 0, sizeof m);
    m.area = AREA, m.id = E1, m.gen = 1, m.n = 1, m.e[0].session = SESS[2], m.e[0].total = 9;
    size_t n = coop_ledger_damage_pack(b, sizeof b, &m);
    const unsigned obsolete = P[1].l.stats.obsolete, ahead = P[1].l.stats.ahead;
    assert(coop_ledger_receive(&P[1].l, 2, b, n, T) == COOP_LEDGER_IGNORED && P[1].l.stats.obsolete == obsolete + 1 && coop_ledger_total(&P[1].l, E1) == 0);
    m.gen = 3, n = coop_ledger_damage_pack(b, sizeof b, &m);
    assert(coop_ledger_receive(&P[1].l, 2, b, n, T) == COOP_LEDGER_IGNORED && P[1].l.stats.ahead == ahead + 1 && coop_ledger_total(&P[1].l, E1) == 0);
    // the kill that makes it the next life comes after: the held total is merged then, with no new message
    const int dm = P[1].ndm;
    assert(coop_ledger_kill(&P[1].l, E1, 2, T) == 1 && coop_ledger_gen(&P[1].l, E1) == 3);
    assert(coop_ledger_total(&P[1].l, E1) == 9 && P[1].ndm == dm + 1 && P[1].dm[dm].gen == 3 && P[1].dm[dm].session == SESS[2] && P[1].dm[dm].total == 9);
    assert(coop_ledger_kill(&P[1].l, E1, 1, T) == 0 && coop_ledger_killed(&P[1].l, E1) == 2);       // an older kill later: the highest stays
    // a game that hits before the kill reaches it: its total of the dead life is dropped where it is told, and counted nowhere else
    world(2);
    base_ms = 50;
    assert(coop_ledger_kill(&P[1].l, E1, 1, T) == 1);
    assert(coop_ledger_hit(&P[2].l, E1, 3, T) == 3);
    step(30);
    step(200);
    assert(coop_ledger_gen(&P[2].l, E1) == 2 && coop_ledger_total(&P[2].l, E1) == 0 && P[1].l.stats.obsolete >= 1);
    uint8_t seed[COOP_LEDGER_SEED_HEAD + 12 * 16];
    assert(coop_ledger_seed_pack(&P[2].l, E1, 100, seed, sizeof seed) == 0);                               // nothing to hand over for a life with no hits
    assert(coop_ledger_hit(&P[2].l, E1, 2, T) == 2);
    step(200);
    assert(coop_ledger_total(&P[1].l, E1) == 2 && coop_ledger_gen(&P[1].l, E1) == 2);
    // held totals are bounded: more than the buffer holds replace the oldest, nothing grows
    world(2);
    for (uint64_t k = 1; k <= 40; k++) {
        m.area = AREA, m.id = oid(k), m.gen = 2, m.n = 1, m.e[0].session = SESS[2], m.e[0].total = 1;
        n = coop_ledger_damage_pack(b, sizeof b, &m);
        assert(coop_ledger_receive(&P[1].l, 2, b, n, T) == COOP_LEDGER_IGNORED);
    }
    unsigned held = 0;
    for (unsigned i = 0; i < COOP_LEDGER_AHEAD; i++) held += P[1].l.ahead[i].used;
    assert(held == COOP_LEDGER_AHEAD);
    puts("PASS ledger: a kill ends the totals of a life; the next life is the generation above; a total of a life not yet known to be next is held until its kill");
}

// ---- a life that ends without a death

static int delta_into(int to, int from, uint64_t area, int kind, CoopObjectId id, uint32_t value);

static void test_abandon(void) {
    world(3);
    CoopLedgerDamageMsg d;
    uint8_t b[COOP_LEDGER_DAMAGE_HEAD + 12];
    // the life ends: the next generation starts for everyone, its totals are gone, nothing was killed
    assert(coop_ledger_hit(&P[1].l, E1, 4, T) == 4 && coop_ledger_hit(&P[2].l, E1, 3, T) == 3);
    step(200);
    assert(coop_ledger_total(&P[3].l, E1) == 7 && coop_ledger_gen(&P[3].l, E1) == 1 && coop_ledger_abandoned(&P[3].l, E1) == 0);
    assert(coop_ledger_kill(&P[2].l, E1, 1u | (1u << 30), T) == 0 && coop_ledger_abandoned(&P[2].l, E1) == 0 && coop_ledger_killed(&P[2].l, E1) == 0);   // (a kill's generation never carries the flag)
    assert(coop_ledger_abandon(&P[2].l, E1, T) == 1);
    assert(coop_ledger_gen(&P[2].l, E1) == 2 && coop_ledger_abandoned(&P[2].l, E1) == 1 && coop_ledger_killed(&P[2].l, E1) == 0 && coop_ledger_total(&P[2].l, E1) == 0);
    quiet();
    step(200);
    for (int i = 1; i <= 3; i++)
        assert(coop_ledger_gen(&P[i].l, E1) == 2 && coop_ledger_abandoned(&P[i].l, E1) == 1 && coop_ledger_killed(&P[i].l, E1) == 0 && coop_ledger_total(&P[i].l, E1) == 0);
    assert(count_ap(1, COOP_LEDGER_RESET) == 1 && count_ap(3, COOP_LEDGER_RESET) == 1 && count_ap(3, COOP_LEDGER_KILL) == 0);   // (the sink is told a RESET, not a kill)
    assert(sent_types[COOP_LEDGER_DELTA] == 1 && count_ap(1, COOP_LEDGER_KILL) == 0);                    // one DELTA (sent as a RESET), and it is no kill to anyone
    assert(coop_ledger_abandon(&P[2].l, E1, T) == 1 && coop_ledger_gen(&P[2].l, E1) == 3);            // (a second life can end the same way)
    world(3);
    assert(coop_ledger_hit(&P[1].l, E1, 4, T) == 4);
    step(200);
    assert(coop_ledger_abandon(&P[1].l, E1, T) == 1);
    step(200);
    // a total of the old life that arrives late moves nothing; the new life counts from zero
    memset(&d, 0, sizeof d);
    d.area = AREA, d.id = E1, d.gen = 1, d.n = 1, d.e[0].session = SESS[1], d.e[0].total = 9;
    size_t n = coop_ledger_damage_pack(b, sizeof b, &d);
    const uint32_t obsolete = P[2].l.stats.obsolete;
    assert(coop_ledger_receive(&P[2].l, 1, b, n, T) == COOP_LEDGER_IGNORED && coop_ledger_total(&P[2].l, E1) == 0 && P[2].l.stats.obsolete == obsolete + 1);
    assert(coop_ledger_hit(&P[1].l, E1, 2, T) == 2);
    step(200);
    assert(coop_ledger_total(&P[2].l, E1) == 2 && coop_ledger_gen(&P[2].l, E1) == 2);
    // a kill beside it: the generation is one more than the higher of the two, each is an entry of its own, and a kill of an older life changes nothing
    assert(coop_ledger_kill(&P[1].l, E1, 2, T) == 1 && coop_ledger_killed(&P[1].l, E1) == 2 && coop_ledger_abandoned(&P[1].l, E1) == 1 && coop_ledger_gen(&P[1].l, E1) == 3);
    assert(coop_ledger_abandon(&P[1].l, E1, T) == 1 && coop_ledger_killed(&P[1].l, E1) == 2 && coop_ledger_abandoned(&P[1].l, E1) == 3 && coop_ledger_gen(&P[1].l, E1) == 4);
    assert(coop_ledger_count(&P[1].l, COOP_LEDGER_KILL) == 2);
    step(200);
    for (int i = 2; i <= 3; i++)
        assert(coop_ledger_killed(&P[i].l, E1) == 2 && coop_ledger_abandoned(&P[i].l, E1) == 3 && coop_ledger_gen(&P[i].l, E1) == 4 && coop_ledger_count(&P[i].l, COOP_LEDGER_KILL) == 2);
    assert(delta_into(2, 1, AREA, COOP_LEDGER_RESET, E1, 2) == COOP_LEDGER_IGNORED && delta_into(2, 1, AREA, COOP_LEDGER_RESET, E1, 3) == COOP_LEDGER_IGNORED);   // (repeated or older: nothing new)
    assert(delta_into(2, 1, AREA, COOP_LEDGER_RESET, E1, 4) == COOP_LEDGER_APPLIED && coop_ledger_gen(&P[2].l, E1) == 5);
    // a total of the next life that comes before the RESET that makes it next is held, and counts when it arrives
    world(3);
    d.gen = 2, d.e[0].total = 5;
    n = coop_ledger_damage_pack(b, sizeof b, &d);
    assert(coop_ledger_receive(&P[3].l, 1, b, n, T) == COOP_LEDGER_IGNORED && coop_ledger_total(&P[3].l, E1) == 0 && P[3].l.stats.ahead == 1);
    assert(delta_into(3, 1, AREA, COOP_LEDGER_RESET, E1, 1) == COOP_LEDGER_APPLIED);
    assert(coop_ledger_gen(&P[3].l, E1) == 2 && coop_ledger_total(&P[3].l, E1) == 5);
    d.gen = 3, d.e[0].total = 7;                                                                       // (and the same for a second RESET that raises the entry the first made)
    n = coop_ledger_damage_pack(b, sizeof b, &d);
    assert(coop_ledger_receive(&P[3].l, 1, b, n, T) == COOP_LEDGER_IGNORED && coop_ledger_total(&P[3].l, E1) == 5);
    assert(delta_into(3, 1, AREA, COOP_LEDGER_RESET, E1, 2) == COOP_LEDGER_APPLIED);
    assert(coop_ledger_gen(&P[3].l, E1) == 3 && coop_ledger_total(&P[3].l, E1) == 7);
    // a game in another area while it happens is told by its newcomer's SET, and the generation is kept across an area left and come back to (the totals are not)
    world(3);
    coop_ledger_area(&P[3].l, AREA2, T);
    assert(coop_ledger_hit(&P[1].l, E1, 4, T) == 4);
    step(200);
    assert(coop_ledger_abandon(&P[1].l, E1, T) == 1);
    step(200);
    coop_ledger_area(&P[3].l, AREA, T);
    step(1500);
    assert(coop_ledger_gen(&P[3].l, E1) == 2 && coop_ledger_abandoned(&P[3].l, E1) == 1 && coop_ledger_killed(&P[3].l, E1) == 0);
    assert(count_ap(3, COOP_LEDGER_RESET) == 1 && count_ap(3, COOP_LEDGER_KILL) == 0);
    assert(coop_ledger_hit(&P[3].l, E1, 6, T) == 6);
    coop_ledger_area(&P[3].l, AREA2, T);
    coop_ledger_area(&P[3].l, AREA, T);
    step(1500);
    assert(coop_ledger_gen(&P[3].l, E1) == 2);
    // a RESET the session lost is found by the comparison of the sets
    world(3);
    assert(coop_ledger_hit(&P[1].l, E1, 4, T) == 4);
    step(200);
    drop_type = COOP_LEDGER_DELTA, drop_left = 2;
    assert(coop_ledger_abandon(&P[1].l, E1, T) == 1);
    step(200);
    assert(coop_ledger_gen(&P[2].l, E1) == 1 && coop_ledger_gen(&P[3].l, E1) == 1 && coop_ledger_gen(&P[1].l, E1) == 2);
    step(4 * COOP_LEDGER_SYNC_MS);
    assert(coop_ledger_gen(&P[2].l, E1) == 2 && coop_ledger_gen(&P[3].l, E1) == 2 && coop_ledger_abandoned(&P[2].l, E1) == 1 && coop_ledger_killed(&P[2].l, E1) == 0);
    puts("PASS ledger: a life ends without a death: the next generation, no totals, a late total of the old life moves nothing, one early for the next waits for it, kill and abandon are entries of their own, a newcomer and the comparison repair a lost RESET");
}

// ---- sets

static int delta_into(int to, int from, uint64_t area, int kind, CoopObjectId id, uint32_t value) {
    CoopLedgerDeltaMsg m;
    uint8_t b[COOP_LEDGER_DELTA_HEAD + 20];
    memset(&m, 0, sizeof m);
    m.area = area, m.kind = (uint8_t)kind, m.n = 1, m.e[0].id = id, m.e[0].value = value;
    const size_t n = coop_ledger_delta_pack(b, sizeof b, &m);
    assert(n);
    return coop_ledger_receive(&P[to].l, from, b, n, T);
}

static void test_sets(void) {
    world(2);
    assert(coop_ledger_break(&P[1].l, oid(100), T) == 1 && coop_ledger_break(&P[1].l, oid(100), T) == 0);
    assert(coop_ledger_kill(&P[1].l, oid(200), 2, T) == 1 && coop_ledger_kill(&P[1].l, oid(200), 2, T) == 0 && coop_ledger_kill(&P[1].l, oid(200), 1, T) == 0);
    assert(coop_ledger_kill(&P[1].l, oid(200), 3, T) == 1);
    assert(!coop_ledger_break(&P[1].l, oid(0), T) && !coop_ledger_kill(&P[1].l, oid(7), 0, T) && !coop_ledger_kill(&P[1].l, oid(7), COOP_LEDGER_GEN_MAX + 1, T));
    assert(!sent_types[COOP_LEDGER_DELTA]);                          // nothing goes out in the middle of a frame
    step(5);
    assert(sent_types[COOP_LEDGER_DELTA] == 2);                      // one for the break, one for the kill: its 3 is what is sent, not the 2 before it
    assert(coop_ledger_broken(&P[2].l, oid(100)) && coop_ledger_killed(&P[2].l, oid(200)) == 3 && !coop_ledger_broken(&P[2].l, oid(101)));
    assert(count_ap(2, COOP_LEDGER_BREAK) == 1 && count_ap(2, COOP_LEDGER_KILL) == 1);
    assert(coop_ledger_count(&P[2].l, COOP_LEDGER_BREAK) == 1 && coop_ledger_count(&P[2].l, COOP_LEDGER_KILL) == 1 && count_ap(1, COOP_LEDGER_BREAK) == 0);
    // a delta again, or lower, changes nothing and tells nothing
    assert(delta_into(2, 1, AREA, COOP_LEDGER_KILL, oid(200), 3) == COOP_LEDGER_IGNORED && delta_into(2, 1, AREA, COOP_LEDGER_KILL, oid(200), 1) == COOP_LEDGER_IGNORED);
    assert(delta_into(2, 1, AREA, COOP_LEDGER_BREAK, oid(100), 1) == COOP_LEDGER_IGNORED && count_ap(2, COOP_LEDGER_BREAK) == 1 && coop_ledger_killed(&P[2].l, oid(200)) == 3);
    assert(delta_into(2, 1, AREA, COOP_LEDGER_BREAK, oid(101), 1) == COOP_LEDGER_APPLIED && count_ap(2, COOP_LEDGER_BREAK) == 2);
    // not from a member that is not accepted, not from this game itself
    assert(delta_into(2, 2, AREA, COOP_LEDGER_BREAK, oid(102), 1) == COOP_LEDGER_REFUSED && delta_into(2, 0, AREA, COOP_LEDGER_BREAK, oid(102), 1) == COOP_LEDGER_REFUSED);
    assert(delta_into(2, 9, AREA, COOP_LEDGER_BREAK, oid(102), 1) == COOP_LEDGER_REFUSED && !coop_ledger_broken(&P[2].l, oid(102)));

    // twenty breaks with no room: recorded, pending, then sent once, sixteen and four
    world(2);
    room = 0;
    for (unsigned i = 0; i < 20; i++) assert(coop_ledger_break(&P[1].l, oid(300 + i), T) == 1);
    step(100);
    assert(!sent_types[COOP_LEDGER_DELTA] && coop_ledger_count(&P[2].l, COOP_LEDGER_BREAK) == 0 && coop_ledger_count(&P[1].l, COOP_LEDGER_BREAK) == 20);
    room = 1;
    step(2);
    assert(sent_types[COOP_LEDGER_DELTA] == 2 && coop_ledger_count(&P[2].l, COOP_LEDGER_BREAK) == 20);
    step(1000);
    assert(sent_types[COOP_LEDGER_DELTA] == 2 && count_ap(2, COOP_LEDGER_BREAK) == 20);

    // the same entries in any order, with repeats, make the same sets (a union, and the highest generation of a kill)
    for (unsigned seed = 1; seed <= 40; seed++) {
        rng = seed * 104729u;
        struct { int kind; uint64_t key; uint32_t value; } ops[60];
        uint32_t bv[16] = {0}, kv[16] = {0};
        for (unsigned i = 0; i < 60; i++) {
            ops[i].kind = rnd() % 2 ? COOP_LEDGER_BREAK : COOP_LEDGER_KILL, ops[i].key = 1 + rnd() % 15;
            ops[i].value = ops[i].kind == COOP_LEDGER_BREAK ? 1 : 1 + rnd() % 5;
            if (ops[i].kind == COOP_LEDGER_BREAK) bv[ops[i].key] = 1;
            else if (ops[i].value > kv[ops[i].key]) kv[ops[i].key] = ops[i].value;
        }
        for (unsigned round = 0; round < 4; round++) {
            world(2);
            unsigned order[60];
            for (unsigned i = 0; i < 60; i++) order[i] = i;
            for (unsigned i = 59; i > 0; i--) { const unsigned j = rnd() % (i + 1), t = order[i]; order[i] = order[j], order[j] = t; }
            for (unsigned i = 0; i < 60; i++)
                for (unsigned again = 1 + (round ? rnd() % 3 : 0); again; again--) delta_into(1, 2, AREA, ops[order[i]].kind, oid(ops[order[i]].key), ops[order[i]].value);
            for (uint64_t k = 1; k <= 15; k++) assert(coop_ledger_broken(&P[1].l, oid(k)) == (int)bv[k] && coop_ledger_killed(&P[1].l, oid(k)) == kv[k]);
        }
    }

    // full sets: no entry past the caps, a known entry still raised, nothing evicted
    world(2);
    for (unsigned i = 0; i < COOP_LEDGER_BREAKS; i++) assert(coop_ledger_break(&P[1].l, oid(1000 + i), T) == 1);
    assert(coop_ledger_break(&P[1].l, oid(5000), T) == 0 && P[1].l.stats.full == 1 && !coop_ledger_broken(&P[1].l, oid(5000)));
    for (unsigned i = 0; i < COOP_LEDGER_KILLS; i++) assert(coop_ledger_kill(&P[1].l, oid(2000 + i), 1, T) == 1);
    assert(coop_ledger_kill(&P[1].l, oid(5001), 1, T) == 0 && P[1].l.stats.full == 2);
    assert(coop_ledger_kill(&P[1].l, oid(2000), 2, T) == 1 && coop_ledger_killed(&P[1].l, oid(2000)) == 2);
    step(50);
    assert(coop_ledger_count(&P[2].l, COOP_LEDGER_BREAK) == 512 && coop_ledger_count(&P[2].l, COOP_LEDGER_KILL) == 256 && coop_ledger_killed(&P[2].l, oid(2000)) == 2);
    assert(delta_into(2, 1, AREA, COOP_LEDGER_BREAK, oid(5000), 1) == COOP_LEDGER_IGNORED && coop_ledger_count(&P[2].l, COOP_LEDGER_BREAK) == 512);
    puts("PASS ledger: breaks and kills are sets merged by union and by the highest, in any order and any number of times; full sets refuse and never evict; entries wait for room");
}

static void test_areas(void) {
    world(2);
    // an area this game does not keep: ignored. One it left: kept and merged. The fifth: the one left longest goes.
    assert(delta_into(1, 2, AREA2, COOP_LEDGER_BREAK, oid(1), 1) == COOP_LEDGER_IGNORED && P[1].l.stats.ignored == 1);
    assert(coop_ledger_break(&P[1].l, oid(5), T) == 1);
    T += 10;
    coop_ledger_area(&P[1].l, AREA2, T);
    assert(delta_into(1, 2, AREA, COOP_LEDGER_BREAK, oid(6), 1) == COOP_LEDGER_APPLIED && area_of(1, AREA) && area_of(1, AREA)->nb == 2);
    assert(!coop_ledger_broken(&P[1].l, oid(5)) && coop_ledger_count(&P[1].l, COOP_LEDGER_BREAK) == 0);   // (the questions are about the area this game is in)
    for (uint64_t a = 3; a <= 5; a++) T += 10, coop_ledger_area(&P[1].l, 0x1000 + a, T);
    assert(area_of(1, AREA) == NULL && area_of(1, AREA2) && area_of(1, 0x1003) && area_of(1, 0x1004) && area_of(1, 0x1005));
    assert(delta_into(1, 2, AREA, COOP_LEDGER_BREAK, oid(7), 1) == COOP_LEDGER_IGNORED);
    coop_ledger_area(&P[1].l, 0, T);                                                    // nowhere: nothing is asked or answered, nothing is recorded
    assert(!coop_ledger_break(&P[1].l, oid(8), T) && coop_ledger_receive(&P[1].l, 2, (const uint8_t *)"\1\x11", 2, T) == COOP_LEDGER_IGNORED);
    puts("PASS ledger: an area not kept is ignored, one left is kept up to four, the one left longest goes first");
}

// ---- the newcomer's ask

static void quiet(void) {
    memset(sent_types, 0, sizeof sent_types);
    for (int i = 1; i <= NP; i++) memset(&P[i].l.stats, 0, sizeof P[i].l.stats), P[i].nap = P[i].ndm = 0;
}

static void sets_in_p1(void) {
    for (unsigned i = 0; i < 5; i++) coop_ledger_break(&P[1].l, oid(100 + i), T);
    for (unsigned i = 0; i < 3; i++) coop_ledger_kill(&P[1].l, oid(200 + i), i + 1, T);
}

static int ask_into(int to, int from, uint64_t area, unsigned kinds, unsigned attempt, unsigned nb, unsigned nk, uint64_t digest) {
    CoopLedgerSetAsk a = {area, digest, (uint8_t)kinds, (uint8_t)attempt, (uint16_t)nb, (uint16_t)nk};
    uint8_t b[COOP_LEDGER_SET_ASK_BYTES];
    const size_t n = coop_ledger_set_ask_pack(b, sizeof b, &a);
    assert(n);
    return coop_ledger_receive(&P[to].l, from, b, n, T);
}

static void test_newcomer(void) {
    // the ask goes to the lead of the area alone, and the lead's answer is one SET
    world(3);
    coop_ledger_area(&P[3].l, AREA2, T);
    sets_in_p1();
    step(20);
    assert(coop_ledger_count(&P[2].l, COOP_LEDGER_BREAK) == 5 && coop_ledger_count(&P[2].l, COOP_LEDGER_KILL) == 3 && area_of(3, AREA)->nb == 0);
    quiet();
    coop_ledger_area(&P[3].l, AREA, T);
    step(2);
    assert(sent_types[COOP_LEDGER_SET_ASK] == 1 && P[2].l.stats.asks_in == 1 && P[1].l.stats.asks_in == 0);   // member 2 has the lower session of 1 and 2
    step(20);
    assert(coop_ledger_count(&P[3].l, COOP_LEDGER_BREAK) == 5 && coop_ledger_count(&P[3].l, COOP_LEDGER_KILL) == 3);
    assert(count_ap(3, COOP_LEDGER_BREAK) == 5 && count_ap(3, COOP_LEDGER_KILL) == 3 && P[2].l.stats.answers == 1 && sent_types[COOP_LEDGER_SET] == 1 && P[3].l.stats.set_new == 8);
    step(3000);
    assert(sent_types[COOP_LEDGER_SET_ASK] == 1 && sent_types[COOP_LEDGER_SET] == 1);                           // answered: no more asks

    // the answer is lost: after a second everyone in the area is asked, the first SET is taken and the second is not
    world(3);
    coop_ledger_area(&P[3].l, AREA2, T);
    sets_in_p1();
    step(20);
    quiet();
    drop_type = COOP_LEDGER_SET, drop_left = 1;
    coop_ledger_area(&P[3].l, AREA, T);
    step(999);
    assert(sent_types[COOP_LEDGER_SET_ASK] == 1 && P[3].l.stats.set_in == 0 && coop_ledger_count(&P[3].l, COOP_LEDGER_BREAK) == 0);
    step(1100);
    assert(sent_types[COOP_LEDGER_SET_ASK] == 2 && P[3].l.stats.set_in == 1 && P[3].l.stats.ignored >= 1);
    assert(coop_ledger_count(&P[3].l, COOP_LEDGER_BREAK) == 5 && coop_ledger_count(&P[3].l, COOP_LEDGER_KILL) == 3 && P[3].l.stats.ask_failed == 0);

    // the lead is not accepted by the asker: it asks everyone, takes the answer of the one it accepts, and not the other's
    world(3);
    coop_ledger_area(&P[3].l, AREA2, T);
    sets_in_p1();
    step(20);
    quiet();
    {
        const uint64_t s[COOP_LEDGER_MEMBERS + 1] = {0, SESS[1], SESS[2], SESS[3]};
        coop_ledger_roster(&P[3].l, s, 1u << 1, T);
    }
    coop_ledger_area(&P[3].l, AREA, T);
    step(40);
    assert(P[1].l.stats.answers == 1 && P[2].l.stats.answers == 1 && P[3].l.stats.set_in == 1 && P[3].l.stats.refused >= 1);
    assert(coop_ledger_count(&P[3].l, COOP_LEDGER_BREAK) == 5 && coop_ledger_count(&P[3].l, COOP_LEDGER_KILL) == 3);

    // nobody within three seconds: nothing is asked; a member that comes later asks, and this game answers
    world(2);
    coop_ledger_area(&P[1].l, 0x77, T);
    coop_ledger_break(&P[1].l, oid(100), T);
    quiet();
    step(3200);
    assert(sent_types[COOP_LEDGER_SET_ASK] == 0);
    coop_ledger_area(&P[2].l, 0x77, T);
    step(40);
    assert(sent_types[COOP_LEDGER_SET_ASK] == 1 && P[1].l.stats.answers == 1 && coop_ledger_broken(&P[2].l, oid(100)));

    // no answer at all: four asks (the first to the lead, then three to everyone), then it stops and says so
    world(3);
    coop_ledger_area(&P[3].l, AREA2, T);
    sets_in_p1();
    step(20);
    quiet();
    drop_type = COOP_LEDGER_SET, drop_left = 100;
    coop_ledger_area(&P[3].l, AREA, T);
    step(4500);
    assert(P[3].l.stats.asked == 4 && P[3].l.stats.ask_failed == 1 && coop_ledger_count(&P[3].l, COOP_LEDGER_BREAK) == 0);

    // an answer nobody asked for, from a member that was not asked, for another area, cut short or with a bad entry: nothing is merged
    static uint8_t sb[COOP_LEDGER_SET_BYTES + 8];
    world(2);
    size_t sn = set_bytes(sb, AREA, 3, 0, 1, 1);
    assert(coop_ledger_receive(&P[1].l, 2, sb, sn, T) == COOP_LEDGER_IGNORED && coop_ledger_count(&P[1].l, COOP_LEDGER_BREAK) == 0);
    world(3);
    coop_ledger_area(&P[3].l, AREA2, T);
    step(5);
    kept = 1;                                                                                           // (the ask goes out and nothing is delivered: the test answers by hand)
    coop_ledger_area(&P[3].l, AREA, T);
    step(2);
    assert(sent_types[COOP_LEDGER_SET_ASK] == 1);
    sn = set_bytes(sb, AREA, 3, 2, 1, 4);
    assert(coop_ledger_receive(&P[3].l, 2, sb, sn - 1, T) == COOP_LEDGER_REFUSED && coop_ledger_count(&P[3].l, COOP_LEDGER_BREAK) == 0);
    memset(sb + COOP_LEDGER_SET_HEAD + 20, 0, 16);                                                         // the second entry has no key
    assert(coop_ledger_receive(&P[3].l, 2, sb, sn, T) == COOP_LEDGER_REFUSED && coop_ledger_count(&P[3].l, COOP_LEDGER_BREAK) == 0 && !P[3].nap);
    sn = set_bytes(sb, AREA, 3, 2, 1, 4);
    assert(coop_ledger_receive(&P[3].l, 1, sb, sn, T) == COOP_LEDGER_IGNORED && coop_ledger_count(&P[3].l, COOP_LEDGER_BREAK) == 0);   // member 1 was not asked
    sn = set_bytes(sb, AREA2, 3, 2, 1, 4);
    assert(coop_ledger_receive(&P[3].l, 2, sb, sn, T) == COOP_LEDGER_IGNORED && coop_ledger_count(&P[3].l, COOP_LEDGER_BREAK) == 0);   // another area
    sn = set_bytes(sb, AREA, 3, 2, 1, 4);
    assert(coop_ledger_receive(&P[3].l, 2, sb, sn, T) == COOP_LEDGER_APPLIED && coop_ledger_count(&P[3].l, COOP_LEDGER_BREAK) == 3 && coop_ledger_killed(&P[3].l, oid(201)) == 4);
    assert(coop_ledger_receive(&P[3].l, 2, sb, sn, T) == COOP_LEDGER_IGNORED);                           // asked once, answered once
    kept = 0;

    // sets the asker already holds: an empty SET says so and ends the ask
    world(3);
    sets_in_p1();
    step(20);
    coop_ledger_area(&P[3].l, AREA2, T);
    step(5);
    quiet();
    coop_ledger_area(&P[3].l, AREA, T);
    step(40);
    assert(sent_types[COOP_LEDGER_SET_ASK] == 1 && sent_types[COOP_LEDGER_SET] == 1 && last_set_n == COOP_LEDGER_SET_HEAD);
    assert(P[3].l.stats.set_in == 1 && P[3].l.stats.set_new == 0);

    // an ask is answered once a second at most; not for another area; not from a member that is not accepted; not when it is malformed
    world(2);
    sets_in_p1();
    step(20);
    quiet();
    assert(ask_into(1, 2, AREA, 3, 0, 0, 0, 0) == COOP_LEDGER_APPLIED && P[1].l.stats.answers == 1 && last_set_n == COOP_LEDGER_SET_HEAD + 20 * 8);
    assert(ask_into(1, 2, AREA, 3, 0, 0, 0, 0) == COOP_LEDGER_IGNORED && P[1].l.stats.answers == 1);
    T += COOP_LEDGER_ANSWER_MS;
    assert(ask_into(1, 2, AREA, 1, 1, 0, 0, 0) == COOP_LEDGER_APPLIED && P[1].l.stats.answers == 2 && last_set_n == COOP_LEDGER_SET_HEAD + 20 * 5);   // breaks only
    T += COOP_LEDGER_ANSWER_MS;
    assert(ask_into(1, 2, AREA2, 3, 0, 0, 0, 0) == COOP_LEDGER_IGNORED && P[1].l.stats.answers == 2);
    assert(ask_into(1, 1, AREA, 3, 0, 0, 0, 0) == COOP_LEDGER_REFUSED && ask_into(1, 0, AREA, 3, 0, 0, 0, 0) == COOP_LEDGER_REFUSED);
    assert(coop_ledger_receive(&P[1].l, 2, (const uint8_t *)"\1\x12", 2, T) == COOP_LEDGER_REFUSED);

    // once settled, one member in turn is asked whether the sets are the same, every five seconds: a delta that missed a member is found
    world(3);
    sets_in_p1();
    step(20);
    coop_ledger_area(&P[3].l, AREA2, T);                     // game 3 is away while game 1 breaks one more thing, then it comes back to a lead that has not got it yet
    coop_ledger_break(&P[1].l, oid(999), T);
    step(20);
    base_ms = 0;
    delta_into(3, 1, AREA, COOP_LEDGER_BREAK, oid(998), 1);  // (tracked area: merged on game 3 only: the sets of 1 and 2 differ from 3's both ways)
    coop_ledger_area(&P[3].l, AREA, T);
    quiet();
    step(3 * COOP_LEDGER_SYNC_MS);
    assert(P[3].l.stats.synced >= 1 && coop_ledger_broken(&P[3].l, oid(999)) && coop_ledger_broken(&P[1].l, oid(998)) && coop_ledger_broken(&P[2].l, oid(998)));
    puts("PASS ledger: the newcomer asks the lead, then everyone; one SET answers; unasked, repeated, forged, other-area and broken answers do nothing; sets are compared in turn");
}

// ---- made objects

static void test_made(void) {
    CoopMadeMaker mk = {SESS[1], 0};
    CoopObjectId id;
    for (uint32_t i = 1; i <= 3; i++) assert(coop_made_next(&mk, &id) && id.session == SESS[1] && id.key == i);
    mk.last = COOP_MADE_MAX - 1;
    assert(coop_made_next(&mk, &id) && id.key == COOP_MADE_MAX && !coop_made_next(&mk, &id) && mk.last == COOP_MADE_MAX);   // never wraps
    CoopMadeMaker none = {0, 0};
    assert(!coop_made_next(&none, &id) && !coop_made_next(NULL, &id) && !coop_made_next(&mk, NULL));

    world(2);
    CoopMadeGap g;
    uint32_t miss[16];
    #define SEEN(c) coop_ledger_made(&P[2].l, made(SESS[1], (c)), 1, T, &g)
    assert(SEEN(10) == COOP_MADE_NEW && !g.from);                                  // the first counter seen is the base: 1..9 are not gaps
    assert(SEEN(11) == COOP_MADE_NEW && SEEN(14) == COOP_MADE_GAP && g.from == 12 && g.to == 13);
    assert(coop_ledger_made_missing(&P[2].l, SESS[1], miss, 16) == 2 && miss[0] == 12 && miss[1] == 13);
    assert(SEEN(13) == COOP_MADE_LATE && coop_ledger_made_missing(&P[2].l, SESS[1], miss, 16) == 1 && miss[0] == 12 && !g.from);
    assert(SEEN(12) == COOP_MADE_LATE && coop_ledger_made_missing(&P[2].l, SESS[1], miss, 16) == 0);
    assert(SEEN(12) == COOP_MADE_DUP && SEEN(14) == COOP_MADE_DUP && SEEN(11) == COOP_MADE_DUP && SEEN(10) == COOP_MADE_DUP);
    assert(SEEN(5) == COOP_MADE_LATE && coop_ledger_made_missing(&P[2].l, SESS[1], miss, 16) == 4 && miss[0] == 6 && miss[3] == 9);   // earlier than the base but near: the holes show
    assert(SEEN(100) == COOP_MADE_GAP && g.from == 15 && g.to == 99);
    // the window holds 64: counters that slid out while missing, and skipped ones that never fit, are lost for good
    assert(P[2].l.stats.made_lost == 4 + (85 - 63));
    assert(coop_ledger_made_missing(&P[2].l, SESS[1], miss, 8) == 8 && miss[0] == 37 && miss[7] == 44);
    assert(coop_ledger_made_missing(&P[2].l, SESS[1], NULL, 100) == 63);
    assert(SEEN(99) == COOP_MADE_LATE && SEEN(30) == COOP_MADE_OLD && SEEN(37) == COOP_MADE_LATE);
    // a made object's id names the member that announces it: another's session, this game's, an unknown member, a counter that is none
    assert(coop_ledger_made(&P[2].l, made(SESS[2], 5), 1, T, &g) == COOP_MADE_BAD && coop_ledger_made(&P[2].l, made(SESS[1], 5), 2, T, &g) == COOP_MADE_BAD);
    assert(coop_ledger_made(&P[2].l, made(SESS[1], 5), 9, T, &g) == COOP_MADE_BAD && coop_ledger_made(&P[2].l, made(SESS[1], 0), 1, T, &g) == COOP_MADE_BAD);
    assert(coop_ledger_made(&P[2].l, made(SESS[1], (uint64_t)COOP_MADE_MAX + 1), 1, T, &g) == COOP_MADE_BAD && coop_ledger_made(&P[2].l, made(0, 5), 1, T, &g) == COOP_MADE_BAD);
    assert(SEEN(101) == COOP_MADE_NEW && SEEN(COOP_MADE_MAX) == COOP_MADE_GAP);
    #undef SEEN

    // a second maker has its own base; a maker out of the table's 16 replaces the one heard from longest ago
    world(3);
    assert(coop_ledger_made(&P[1].l, made(SESS[3], 50), 3, T, &g) == COOP_MADE_NEW && coop_ledger_made(&P[1].l, made(SESS[3], 51), 3, T, &g) == COOP_MADE_NEW);
    assert(coop_ledger_made(&P[1].l, made(SESS[3], 53), 3, T, &g) == COOP_MADE_GAP && coop_ledger_made_missing(&P[1].l, SESS[3], miss, 16) == 1 && miss[0] == 52);
    for (uint64_t k = 1; k <= 20; k++) {
        uint64_t s[COOP_LEDGER_MEMBERS + 1] = {0, 5000 + k, SESS[2], SESS[3]};
        coop_ledger_roster(&P[2].l, s, 1u << 1, T);
        T++;
        assert(coop_ledger_made(&P[2].l, made(5000 + k, 1), 1, T, &g) == COOP_MADE_NEW);
    }
    assert(P[2].l.stats.made_new == 20);
    {
        uint64_t s[COOP_LEDGER_MEMBERS + 1] = {0, 5020, SESS[2], SESS[3]};
        coop_ledger_roster(&P[2].l, s, 1u << 1, T);
        assert(coop_ledger_made(&P[2].l, made(5020, 1), 1, T, &g) == COOP_MADE_DUP);      // the latest is kept
        s[1] = 5001;
        coop_ledger_roster(&P[2].l, s, 1u << 1, T);
        assert(coop_ledger_made(&P[2].l, made(5001, 1), 1, T, &g) == COOP_MADE_NEW);      // the one heard from longest ago was replaced
    }
    puts("PASS ledger: made-object counters: next, gap, late, repeated, too old, forged and unaccepted; a window of 64; never wraps; 16 makers");
}

// ---- a hand-over cannot heal

static void test_handover_does_not_heal(void) {
    world(3);
    coop_ledger_area(&P[3].l, AREA2, T);          // game 3 is elsewhere while the others hit; it takes the enemy over later
    assert(coop_ledger_hit(&P[1].l, E1, 2, T) == 2 && coop_ledger_hit(&P[2].l, E1, 3, T) == 3);
    step(150);
    assert(coop_ledger_total(&P[1].l, E1) == 5 && coop_ledger_life_cap(&P[1].l, E1, 10) == 5);
    coop_ledger_area(&P[3].l, AREA, T);
    step(5);
    // the new owner's last sample of the enemy shows 8 of 10 life, from before both hits: with no totals it would be healed from 5 to 8
    const uint32_t sample = 8;
    assert(coop_ledger_total(&P[3].l, E1) == 0 && coop_ledger_life_cap(&P[3].l, E1, 10) == 10);
    uint8_t seed[COOP_LEDGER_SEED_HEAD + 12 * 16];
    assert(coop_ledger_seed_pack(&P[1].l, E1, 99, seed, sizeof seed) == 0 && coop_ledger_seed_pack(&P[1].l, E1, 801, seed, sizeof seed) == 0);   // a percentage out of range is no seed
    const size_t sn = coop_ledger_seed_pack(&P[1].l, E1, 260, seed, sizeof seed);
    assert(sn == COOP_LEDGER_SEED_HEAD + 24);
    unsigned pct_out = 0;
    assert(coop_ledger_seed_take(&P[3].l, seed, sn, &pct_out, T) == 2 && pct_out == 260);
    const uint32_t cap = coop_ledger_life_cap(&P[3].l, E1, 10), life = sample < cap ? sample : cap;
    assert(cap == 5 && life == 5 && coop_ledger_player_total(&P[3].l, E1, SESS[1]) == 2 && coop_ledger_player_total(&P[3].l, E1, SESS[2]) == 3);
    // an older state (the totals of an earlier moment), taken after, lowers nothing
    CoopLedgerDamageMsg old;
    uint8_t ob[COOP_LEDGER_SEED_HEAD + 24];
    memset(&old, 0, sizeof old);
    old.area = AREA, old.id = E1, old.gen = 1, old.n = 2, old.e[0].session = SESS[1], old.e[0].total = 1, old.e[1].session = SESS[2], old.e[1].total = 1;
    assert(coop_ledger_seed_take(&P[3].l, ob, seed_of(ob, sizeof ob, &old, 100), NULL, T) == 0 && coop_ledger_total(&P[3].l, E1) == 5);
    // the new owner is hit again: the cap goes down with it
    assert(coop_ledger_hit(&P[3].l, E1, 2, T) == 2 && coop_ledger_life_cap(&P[3].l, E1, 10) == 3);
    // and a state for a life that already ended is no state at all
    assert(coop_ledger_kill(&P[3].l, E1, 1, T) == 1 && coop_ledger_seed_pack(&P[3].l, E1, 100, seed, sizeof seed) == 0);
    assert(coop_ledger_seed_take(&P[3].l, seed, 5, NULL, T) == -1 && coop_ledger_seed_take(&P[3].l, ob, seed_of(ob, sizeof ob, &old, 100), NULL, T) == 0);
    puts("PASS ledger: a hand-over cannot heal: the old owner's totals travel in the state and cap the new owner's life at max_life - sum");
}

// ---- random worlds

static struct { unsigned obsolete, ahead, synced, asked, raised, set_new, delta_new; } cover;

static void random_ledger(unsigned seed) {
    rng = 0x9E3779B97F4A7C15ull ^ ((uint64_t)seed * 0xD1B54A32D192ED03ull);
    world(3);
    base_ms = rnd() % 60, jitter_ms = rnd() % 200;
    uint32_t mb[41] = {0}, mk[41] = {0};
    int in_area3 = 1;
    for (unsigned t = 0; t < 6000; t += 5) {
        step(5);
        if (rnd() % 40 == 0) room = rnd() % 3 != 0;
        if (rnd() % 400 == 0) {
            in_area3 ^= 1;
            coop_ledger_area(&P[3].l, in_area3 ? AREA : AREA2, T);
        }
        if (rnd() % 3) continue;
        const int p = 1 + (int)(rnd() % 3);
        if (p == 3 && !in_area3) continue;
        const unsigned op = rnd() % 6;
        const uint64_t k = 1 + rnd() % 40, e = 1 + rnd() % 6;
        if (op == 0) {
            coop_ledger_break(&P[p].l, oid(k), T);
            mb[k] = 1;
        } else if (op == 1) {
            const uint32_t gen = coop_ledger_gen(&P[p].l, oid(e));
            coop_ledger_kill(&P[p].l, oid(e), gen, T);
            if (gen > mk[e]) mk[e] = gen;
        } else if (p != 3) {
            coop_ledger_hit(&P[p].l, oid(e), 1 + rnd() % 3, T);
        }
    }
    room = 1, jitter_ms = 0, base_ms = 10;
    if (!in_area3) coop_ledger_area(&P[3].l, AREA, T);
    step(20000);
    unsigned nb = 0;
    for (unsigned k = 1; k <= 40; k++) nb += mb[k];
    for (int p = 1; p <= 3; p++) {
        assert(coop_ledger_count(&P[p].l, COOP_LEDGER_BREAK) == nb);
        for (uint64_t k = 1; k <= 40; k++) assert(coop_ledger_broken(&P[p].l, oid(k)) == (int)mb[k]);
        for (uint64_t e = 1; e <= 6; e++) assert(coop_ledger_killed(&P[p].l, oid(e)) == mk[e]);
        const CoopLedgerStats *s = &P[p].l.stats;
        cover.obsolete += s->obsolete, cover.ahead += s->ahead, cover.synced += s->synced, cover.asked += s->asked;
        cover.raised += s->damage_raised, cover.set_new += s->set_new, cover.delta_new += s->delta_new;
    }
    for (uint64_t e = 1; e <= 6; e++) {   // the two games that stayed agree on every life and every player's total
        assert(coop_ledger_gen(&P[1].l, oid(e)) == coop_ledger_gen(&P[2].l, oid(e)) && coop_ledger_total(&P[1].l, oid(e)) == coop_ledger_total(&P[2].l, oid(e)));
        assert(coop_ledger_player_total(&P[1].l, oid(e), SESS[1]) == coop_ledger_player_total(&P[2].l, oid(e), SESS[1]));
        assert(coop_ledger_player_total(&P[1].l, oid(e), SESS[2]) == coop_ledger_player_total(&P[2].l, oid(e), SESS[2]));
    }
}

static void test_random(void) {
    memset(&cover, 0, sizeof cover);
    for (unsigned seed = 1; seed <= 40; seed++) random_ledger(seed);
    // the worlds must have used what they are there to test: lives that ended with hits in flight, totals held for a kill, newcomers
    // asking and sets compared, entries that only an ask or a comparison could bring
    assert(cover.obsolete >= 500 && cover.ahead >= 50 && cover.synced >= 200 && cover.asked >= 40 && cover.set_new >= 200 && cover.raised >= 2000 && cover.delta_new >= 2000);
    printf("PASS ledger: 40 random worlds of three games that enter and leave an area, hit, break and kill over a delayed network with a full queue now and then agree once it drains "
           "(obsolete %u, held %u, compared %u, asked %u, totals raised %u, entries by answer %u, by delta %u)\n",
           cover.obsolete, cover.ahead, cover.synced, cover.asked, cover.raised, cover.set_new, cover.delta_new);
}

// a SEED is the layer's message, never a player's: the ledger refuses it whatever it is told and wherever it is, even in no area (where a player's message is only ignored)
static void test_seed_refused(void) {
    world(2);
    CoopLedgerDamageMsg m;
    uint8_t sd[COOP_LEDGER_SEED_HEAD + 12];
    memset(&m, 0, sizeof m);
    m.area = AREA, m.id = E1, m.gen = 1, m.n = 1, m.e[0].session = SESS[2], m.e[0].total = 9;
    const size_t n = seed_of(sd, sizeof sd, &m, 140);
    const uint32_t refused = P[1].l.stats.refused;
    assert(n && coop_ledger_receive(&P[1].l, 2, sd, n, T) == COOP_LEDGER_REFUSED && P[1].l.stats.refused == refused + 1);
    coop_ledger_area(&P[1].l, 0, T);
    assert(coop_ledger_receive(&P[1].l, 2, sd, n, T) == COOP_LEDGER_REFUSED && P[1].l.stats.refused == refused + 2 && coop_ledger_total(&P[1].l, E1) == 0);
    puts("PASS ledger: a SEED is refused by the ledger's receive, in an area or in none");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_numbers();
    test_codecs();
    test_set_head();
    test_seed_refused();
    test_damage_merge();
    test_damage_sources_and_caps();
    test_damage_send();
    test_generations();
    test_abandon();
    test_sets();
    test_areas();
    test_newcomer();
    test_made();
    test_handover_does_not_heal();
    test_random();
    return 0;
}
