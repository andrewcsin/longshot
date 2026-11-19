// Game-free tests of the peer owner election (host/coop_owner.c): a fake roster, a fake clock and a fake network between up to four
// engines, each fed by a fake actor walk. Nothing here reads a guest or opens a socket; tests/coop_world_loopback_test.c runs the same
// engine over real sealed sessions.
//
//   codecs      every message round-trips; every truncation, extension, version, type and reserved bit is refused
//   election    the first lister owns after the settle; the lowest session among listers; the next waits; sticky; every way it ends
//   claims      the highest (epoch, lowest member) is kept against reordered, repeated, replayed, stale, jumping, made-up and other-area claims
//   silence     epoch+1 after COOP_OWNER_SILENT_MS exactly; an owner that comes back first keeps the object; a deposed owner is told
//   hand-over   the distance rule, the hold, the cooldown, the fight locks, the chase, ask / state / ack, the timeout, refusals, forged answers
//   made        the maker owns at epoch 1 and only the maker can say so
//   counters    a list counter that does not rise, a forged counter far ahead and the quiet recovery, the counter an engine made again continues, the answer to a newcomer
//   bounds      the listing cap, the table, the epoch that never wraps
//   random      three engines over a network that loses, repeats and reorders, with churn: they agree on every object once it heals
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "coop_owner.h"

enum { MAXP = 4, PKTS = 2048, EVS = 512, KEYS = 40, MADE_FROM = 20 };
static const uint64_t AREA = 0xA11CEull, AREA2 = 0xB0Bull;
static const uint64_t SESS[MAXP + 1] = {0, 300, 200, 100, 400};   // member 3 has the lowest session, member 1 the lowest number

static CoopObjectId oid(uint64_t key) { CoopObjectId id = {0, key}; return id; }
static CoopObjectId made(uint64_t session, uint64_t counter) { CoopObjectId id = {session, counter}; return id; }
// keys from MADE_FROM up name objects member 1 made (its session, the key as the counter), below it placed ones
static CoopObjectId idk(uint64_t k) { return k >= MADE_FROM ? made(SESS[1], k) : oid(k); }

typedef struct { int type, member; uint64_t key; uint32_t epoch; size_t state_n; uint8_t state[16]; } Ev;
typedef struct {
    CoopOwner e;
    int up, mute, ask_auto, frozen, tick_first;   // ask_auto: answer COOP_OWNER_EV_ASKED at once with "ST" and the asker's number. frozen: the game is stopped: it lists, samples, ticks and takes in nothing, what is sent to it waits. tick_first: the timers run before the walk lists
    uint64_t lists;             // bit k: this game's walk lists object k
    uint8_t flags[KEYS];
    uint64_t last_layer, last_sample;
    int nev, answered;
    Ev ev[EVS];
} Peer;
static Peer P[MAXP + 1];
static int NP;
static uint64_t T;

typedef struct {
    int from, to, reliable, sample;
    uint64_t due, seq, area;
    size_t n;
    uint8_t bytes[1200];
    CoopObjectId id;
    uint32_t epoch;
    uint8_t flags;
} Pkt;
static Pkt net[PKTS];
static int nnet;
static uint64_t pkt_seq;
static unsigned loss_pct, dup_pct, jitter_ms, base_ms;
static int cut[MAXP + 1][MAXP + 1];   // cut[a][b]: nothing goes from a to b
static uint64_t rng = 88172645463325252ull;
static unsigned rnd(void) { rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17; return (unsigned)(rng >> 16); }
static uint64_t last_due[MAXP + 1][MAXP + 1];
static unsigned sent_present, sent_owners;
static int keep_net;   // a test that reads the queue itself: nothing is delivered

static void queue(const Pkt *src) {
    if (cut[src->from][src->to] || !P[src->to].up) return;
    if (!src->reliable && loss_pct && rnd() % 100 < loss_pct) return;
    for (int copy = 0; copy < 2; copy++) {
        if (copy && (src->reliable || !dup_pct || rnd() % 100 >= dup_pct)) break;
        assert(nnet < PKTS);
        Pkt *q = &net[nnet++];
        *q = *src;
        q->seq = ++pkt_seq;
        q->due = T + base_ms + (jitter_ms ? rnd() % (jitter_ms + 1) : 0);
        if (q->reliable) {   // reliable events: in order per pair, once
            if (q->due < last_due[src->from][src->to]) q->due = last_due[src->from][src->to];
            last_due[src->from][src->to] = q->due;
        }
    }
}

static void sink_send(void *user, int member, int reliable, const uint8_t *bytes, size_t n) {
    const int from = (int)((Peer *)user - P);
    const int type = coop_owner_type(bytes, n);
    assert(type && n <= sizeof net[0].bytes);
    assert(reliable == (type != COOP_OWNER_PRESENT && type != COOP_OWNER_OWNERS));   // PRESENT and OWNERS are datagrams, the rest reliable events
    if (type == COOP_OWNER_PRESENT) sent_present++;
    if (type == COOP_OWNER_OWNERS) sent_owners++;
    for (int to = 1; to <= NP; to++) {
        if (to == from || (member && member != to)) continue;
        Pkt p;
        memset(&p, 0, sizeof p);
        p.from = from, p.to = to, p.reliable = reliable, p.n = n;
        memcpy(p.bytes, bytes, n);
        queue(&p);
    }
}

static void sink_event(void *user, const CoopOwnerEvent *e) {
    Peer *p = user;
    assert(p->nev < EVS);
    Ev *v = &p->ev[p->nev++];
    memset(v, 0, sizeof *v);
    v->type = e->type, v->member = e->member, v->key = e->id.key, v->epoch = e->epoch;
    if (e->state) {
        assert(e->state_n <= sizeof v->state);
        v->state_n = e->state_n, memcpy(v->state, e->state, e->state_n);
    }
    assert(e->area == AREA || e->area == AREA2);
}

static unsigned count_ev(const Peer *p, int type) {
    unsigned n = 0;
    for (int i = 0; i < p->nev; i++) n += p->ev[i].type == type;
    return n;
}
static const Ev *last_ev(const Peer *p, int type) {
    for (int i = p->nev - 1; i >= 0; i--)
        if (p->ev[i].type == type) return &p->ev[i];
    return NULL;
}

static void roster_for(int i, uint32_t accepted) {
    uint64_t sessions[COOP_OWNER_MEMBERS + 1] = {0};
    for (int m = 1; m <= NP; m++) sessions[m] = SESS[m];
    coop_owner_roster(&P[i].e, sessions, accepted, T);
}
static void roster_all(void) {
    for (int i = 1; i <= NP; i++) {
        uint32_t mask = 0;
        for (int m = 1; m <= NP; m++) mask |= 1u << m;
        roster_for(i, mask);
    }
}

static void world(int n) {
    memset(P, 0, sizeof P);
    memset(net, 0, sizeof net);
    memset(cut, 0, sizeof cut);
    memset(last_due, 0, sizeof last_due);
    nnet = 0, NP = n, T = 10000, pkt_seq = 0, keep_net = 0;
    loss_pct = dup_pct = jitter_ms = base_ms = 0, sent_present = sent_owners = 0;
    for (int i = 1; i <= n; i++) {
        CoopOwnerSink sink = {sink_send, sink_event, &P[i]};
        coop_owner_init(&P[i].e, i, &sink);
        P[i].up = 1, P[i].last_layer = P[i].last_sample = T;
        coop_owner_self(&P[i].e, AREA, 0, T);
    }
    roster_all();
}

static void deliver(void) {
    for (;;) {
        int pick = -1;
        for (int i = 0; i < nnet; i++)
            if (net[i].due <= T && !P[net[i].to].frozen && (pick < 0 || net[i].due < net[pick].due || (net[i].due == net[pick].due && net[i].seq < net[pick].seq))) pick = i;
        if (pick < 0) return;
        const Pkt p = net[pick];
        memmove(&net[pick], &net[pick + 1], (size_t)(nnet - pick - 1) * sizeof net[0]);
        nnet--;
        Peer *to = &P[p.to];
        if (!to->up) continue;
        if (p.sample) coop_owner_sample(&to->e, p.from, p.area, p.id, p.epoch, p.flags, T);
        else coop_owner_receive(&to->e, p.from, p.bytes, p.n, T);
    }
}

// What the game layer does: its walk lists what it has loaded every 10 ms, its batch names what it owns every 100 ms, and an
// ask for a hand-over is answered outside the engine's callback.
static void layer(Peer *p) {
    const int self = (int)(p - P);
    if (T - p->last_layer >= 10) {
        p->last_layer = T;
        for (int k = 1; k < KEYS; k++)
            if (p->lists >> k & 1) coop_owner_list(&p->e, idk((uint64_t)k), p->flags[k], T);
    }
    if (T - p->last_sample >= 100) {
        p->last_sample = T;
        CoopObjectId ids[64];
        uint32_t ep[64];
        const unsigned n = coop_owner_owned(&p->e, ids, ep, 64);
        if (!p->mute)
            for (unsigned i = 0; i < n; i++)
                for (int to = 1; to <= NP; to++) {
                    if (to == self) continue;
                    Pkt q;
                    memset(&q, 0, sizeof q);
                    q.from = self, q.to = to, q.sample = 1, q.id = ids[i], q.epoch = ep[i], q.area = p->e.m[self].area, q.flags = p->flags[ids[i].key];
                    queue(&q);
                }
    }
    for (; p->answered < p->nev; p->answered++) {
        const Ev *v = &p->ev[p->answered];
        if (v->type == COOP_OWNER_EV_ASKED && p->ask_auto) {
            const uint8_t st[3] = {'S', 'T', (uint8_t)v->member};
            coop_owner_answer(&p->e, idk(v->key), v->member, st, sizeof st, T);
        }
    }
}

static void step(unsigned ms, unsigned gran) {
    for (unsigned done = 0; done < ms; done += gran) {
        T += gran;
        if (!keep_net) deliver();
        for (int i = 1; i <= NP; i++) {
            if (!P[i].up || P[i].frozen) continue;
            if (P[i].tick_first) {   // the adapter's order: the world's frame (the engine's timers) runs, then the actor walk lists
                coop_owner_tick(&P[i].e, T);
                layer(&P[i]);
            } else {
                layer(&P[i]);
                coop_owner_tick(&P[i].e, T);
            }
        }
    }
}
static void run(unsigned ms) { step(ms, 1); }
static void run_to(uint64_t t) { while (T < t) run(1); }

static void list(int peer, uint64_t key, unsigned flags) { P[peer].lists |= 1ull << key, P[peer].flags[key] = (uint8_t)flags; }
static void unlist(int peer, uint64_t key) { P[peer].lists &= ~(1ull << key); coop_owner_unlist(&P[peer].e, idk(key), T); }
static int owner_of(int peer, uint64_t key) { return coop_owner_owner(&P[peer].e, idk(key), NULL); }
static uint32_t epoch_of(int peer, uint64_t key) { uint32_t e = 0; coop_owner_owner(&P[peer].e, idk(key), &e); return e; }
static void agree(uint64_t key, int owner, uint32_t epoch) {
    for (int i = 1; i <= NP; i++) {
        if (!P[i].up) continue;
        assert(owner_of(i, key) == owner && epoch_of(i, key) == epoch);
    }
}
static const CoopOwnerObject *rec_id(int peer, CoopObjectId id) {
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++) {
        const CoopOwnerObject *b = &P[peer].e.o[i];
        if (b->used && b->area == P[peer].e.m[peer].area && b->id.key == id.key && b->id.session == id.session) return b;
    }
    return NULL;
}
static const CoopOwnerObject *rec(int peer, uint64_t key) { return rec_id(peer, idk(key)); }

static size_t ctl(uint8_t *b, int type, uint64_t area, CoopObjectId id, uint32_t epoch, int arg) {
    CoopOwnerCtl c = {(uint8_t)type, area, id, epoch, (uint8_t)arg};
    const size_t n = coop_owner_ctl_pack(b, COOP_OWNER_CTL_BYTES, &c);
    assert(n == COOP_OWNER_CTL_BYTES);
    return n;
}
static int send_ctl(int to, int from, int type, uint64_t area, CoopObjectId id, uint32_t epoch, int arg) {
    uint8_t b[COOP_OWNER_CTL_BYTES];
    const size_t n = ctl(b, type, area, id, epoch, arg);
    return coop_owner_receive(&P[to].e, from, b, n, T);
}
static int claim_msg(int to, int from, uint64_t area, CoopObjectId id, uint32_t epoch, int reason) {
    return send_ctl(to, from, COOP_OWNER_CLAIM, area, id, epoch, reason);
}
static int present_msg(int to, int from, uint32_t seq, uint64_t area, unsigned status, const uint64_t *keys, unsigned n) {
    CoopOwnerPresent p;
    uint8_t b[COOP_OWNER_PRESENT_HEAD + 17 * COOP_OWNER_PRESENT_MAX];
    memset(&p, 0, sizeof p);
    p.seq = seq, p.area = area, p.status = (uint8_t)status, p.n = (uint8_t)n;
    for (unsigned i = 0; i < n; i++) p.e[i].id = oid(keys[i]);
    const size_t len = coop_owner_present_pack(b, sizeof b, &p);
    assert(len);
    return coop_owner_receive(&P[to].e, from, b, len, T);
}

// ---- codecs

// The numbers of the rules as docs/coop.md and the plan state them: silence 5 s (a game that freezes, holds or waits for 3 s is not gone, and the owner needs up to 1.5 s more to speak
// again; less than the 6 s a listing lasts), the hand-over rule 30 m / 10 m / 40 m / 20 m held 3 s,
// 5 s between changes, fights 12 s and 60 s, a chase of 500 ms, an answer in 500 ms, a list repeated every 2 s and kept three repeats.
static void test_numbers(void) {
    assert(COOP_OWNER_SILENT_MS == 5000 && COOP_OWNER_ASK_MS == 500 && COOP_OWNER_HOLD_MS == 3000 && COOP_OWNER_COOLDOWN_MS == 5000);
    assert(COOP_OWNER_SILENT_MS < COOP_OWNER_LIST_TTL_MS && COOP_OWNER_SILENT_MS >= 3000 + 1500);   // a 3 s pause and the 1.5 s the owner needs to speak again fit in it
    assert(COOP_OWNER_SELF_TTL_MS >= COOP_OWNER_SILENT_MS);   // and a game that stopped that long still lists what it owns when its timers look at it again
    assert(COOP_OWNER_FIGHT_MS == 12000 && COOP_OWNER_BOSS_FIGHT_MS == 60000 && COOP_OWNER_CHASE_MS == 500);
    assert(COOP_OWNER_NEAR_M == 30.0f && COOP_OWNER_MARGIN_M == 10.0f && COOP_OWNER_OWNER_FAR_M == 40.0f && COOP_OWNER_CHASE_NEAR_M == 20.0f);
    assert(COOP_OWNER_PRESENT_MS == 2000 && COOP_OWNER_LIST_TTL_MS == 3 * COOP_OWNER_PRESENT_MS && COOP_OWNER_QUIET_MS == COOP_OWNER_LIST_TTL_MS);
    assert(COOP_OWNER_SETTLE_MS == 600 && COOP_OWNER_STAGGER_MS == 400 && COOP_OWNER_SETTLE_MS < COOP_OWNER_PRESENT_MS);
    assert(COOP_OWNER_MEMBERS == 8 && COOP_OWNER_OBJECTS == 256 && COOP_OWNER_LIST_CAP == 96 && COOP_OWNER_STATE_MAX == 192);
    // everything one message can carry fits a session message (COOP_MAX_MESSAGE is 1146 bytes)
    assert(COOP_OWNER_PRESENT_HEAD + 17 * COOP_OWNER_PRESENT_MAX <= 1146 && COOP_OWNER_OWNERS_HEAD + 20 * COOP_OWNER_OWNERS_MAX <= 1146);
    assert(COOP_OWNER_STATE_HEAD + COOP_OWNER_STATE_MAX <= 1146 && COOP_OWNER_CTL_BYTES <= 1146);
    puts("PASS owner: the numbers of the rules are the ones documented and every message fits a session message");
}

static void test_codecs(void) {
    uint8_t b[COOP_OWNER_PRESENT_HEAD + 17 * COOP_OWNER_PRESENT_MAX + 4];
    CoopOwnerPresent p, q;
    memset(&p, 0, sizeof p);
    p.seq = 7, p.area = AREA, p.status = COOP_OWNER_ST_PAUSED | COOP_OWNER_ST_DOWNED, p.n = 3;
    for (int i = 0; i < 3; i++) p.e[i].id = i == 1 ? made(5, 9) : oid(100 + (uint64_t)i), p.e[i].flags = (uint8_t)(i * 5);
    size_t n = coop_owner_present_pack(b, sizeof b, &p);
    assert(n == COOP_OWNER_PRESENT_HEAD + 17 * 3 && coop_owner_type(b, n) == COOP_OWNER_PRESENT);
    assert(coop_owner_present_parse(b, n, &q) && q.seq == 7 && q.area == AREA && q.n == 3 && q.status == p.status);
    assert(q.e[1].id.session == 5 && q.e[1].id.key == 9 && q.e[2].flags == 10);
    uint8_t again[sizeof b];
    assert(coop_owner_present_pack(again, sizeof again, &q) == n && !memcmp(again, b, n));
    for (size_t i = 0; i < n; i++) assert(!coop_owner_present_parse(b, i, &q));   // every truncation
    b[n] = 0;
    assert(!coop_owner_present_parse(b, n + 1, &q));                               // and an extension
    for (size_t at = 0; at < n; at++)                                              // a flipped bit is refused or comes back byte for byte
        for (int bit = 0; bit < 8; bit++) {
            uint8_t c[sizeof b];
            memcpy(c, b, n), c[at] ^= (uint8_t)(1u << bit);
            if (coop_owner_present_parse(c, n, &q)) {
                uint8_t d[sizeof b];
                assert(coop_owner_present_pack(d, sizeof d, &q) == n && !memcmp(c, d, n));
            }
        }
    CoopOwnerPresent bad = p;
    bad.seq = 0; assert(!coop_owner_present_pack(b, sizeof b, &bad));
    bad = p, bad.area = 0; assert(!coop_owner_present_pack(b, sizeof b, &bad));
    bad = p, bad.status = 16; assert(!coop_owner_present_pack(b, sizeof b, &bad));
    bad = p, bad.n = COOP_OWNER_PRESENT_MAX + 1; assert(!coop_owner_present_pack(b, sizeof b, &bad));
    bad = p, bad.e[0].flags = 16; assert(!coop_owner_present_pack(b, sizeof b, &bad));
    bad = p, bad.e[2].id.key = 0; assert(!coop_owner_present_pack(b, sizeof b, &bad));
    assert(!coop_owner_present_pack(b, n - 1, &p));
    p.n = COOP_OWNER_PRESENT_MAX;
    for (unsigned i = 0; i < p.n; i++) p.e[i].id = oid(1 + i), p.e[i].flags = 0;
    n = coop_owner_present_pack(b, sizeof b, &p);
    assert(n == COOP_OWNER_PRESENT_HEAD + 17 * COOP_OWNER_PRESENT_MAX && n < 1146 && coop_owner_present_parse(b, n, &q) && q.n == 48);
    b[0] = 2; assert(!coop_owner_present_parse(b, n, &q) && !coop_owner_type(b, n));
    b[0] = 1, b[1] = 9; assert(!coop_owner_type(b, n));

    CoopOwnerCtl c = {COOP_OWNER_CLAIM, AREA, made(3, 4), 12, COOP_CLAIM_ASK_TIMEOUT}, cq;
    uint8_t cb[COOP_OWNER_CTL_BYTES + 2];
    n = coop_owner_ctl_pack(cb, sizeof cb, &c);
    assert(n == COOP_OWNER_CTL_BYTES && coop_owner_ctl_parse(cb, n, &cq) && cq.epoch == 12 && cq.arg == COOP_CLAIM_ASK_TIMEOUT && cq.id.session == 3);
    for (size_t i = 0; i < n; i++) assert(!coop_owner_ctl_parse(cb, i, &cq));
    assert(!coop_owner_ctl_parse(cb, n + 1, &cq));
    const int types[] = {COOP_OWNER_CLAIM, COOP_OWNER_RELEASE, COOP_OWNER_ASK, COOP_OWNER_ACK};
    for (int t = 0; t < 4; t++)
        for (unsigned arg = 0; arg < 9; arg++) {
            CoopOwnerCtl x = {(uint8_t)types[t], AREA, oid(1), 1, (uint8_t)arg};
            const int ok = types[t] == COOP_OWNER_CLAIM ? arg <= COOP_CLAIM_FLOOR : types[t] == COOP_OWNER_ACK ? arg <= 1 : arg == 0;
            assert((coop_owner_ctl_pack(cb, sizeof cb, &x) != 0) == ok);
        }
    CoopOwnerCtl z = c;
    z.type = COOP_OWNER_PRESENT; assert(!coop_owner_ctl_pack(cb, sizeof cb, &z));
    z = c, z.epoch = 0; assert(!coop_owner_ctl_pack(cb, sizeof cb, &z));
    z = c, z.epoch = (1u << 30) + 1; assert(!coop_owner_ctl_pack(cb, sizeof cb, &z));
    z = c, z.area = 0; assert(!coop_owner_ctl_pack(cb, sizeof cb, &z));
    z = c, z.id.key = 0; assert(!coop_owner_ctl_pack(cb, sizeof cb, &z));

    CoopOwnerState s, sq;
    uint8_t sb[COOP_OWNER_STATE_HEAD + COOP_OWNER_STATE_MAX + 2];
    memset(&s, 0, sizeof s);
    s.area = AREA, s.id = oid(77), s.epoch = 3, s.n = COOP_OWNER_STATE_MAX;
    for (unsigned i = 0; i < s.n; i++) s.state[i] = (uint8_t)(i * 3);
    n = coop_owner_state_pack(sb, sizeof sb, &s);
    assert(n == COOP_OWNER_STATE_HEAD + COOP_OWNER_STATE_MAX && coop_owner_state_parse(sb, n, &sq) && sq.n == s.n && !memcmp(sq.state, s.state, s.n));
    for (size_t i = 0; i < n; i++) assert(!coop_owner_state_parse(sb, i, &sq));
    assert(!coop_owner_state_parse(sb, n + 1, &sq));
    s.n = 0, s.refused = 1;
    n = coop_owner_state_pack(sb, sizeof sb, &s);
    assert(n == COOP_OWNER_STATE_HEAD && coop_owner_state_parse(sb, n, &sq) && sq.refused && !sq.n);
    s.n = 1; assert(!coop_owner_state_pack(sb, sizeof sb, &s));       // a refusal carries no state
    s.n = 0, s.refused = 2; assert(!coop_owner_state_pack(sb, sizeof sb, &s));
    s.refused = 0, s.n = COOP_OWNER_STATE_MAX; assert(coop_owner_state_pack(sb, sizeof sb, &s));
    s.epoch = 0; assert(!coop_owner_state_pack(sb, sizeof sb, &s));

    CoopOwnerOwners w, wq;
    uint8_t wb[COOP_OWNER_OWNERS_HEAD + 20 * COOP_OWNER_OWNERS_MAX + 2];
    memset(&w, 0, sizeof w);
    w.area = AREA, w.n = COOP_OWNER_OWNERS_MAX;
    for (unsigned i = 0; i < w.n; i++) w.e[i].id = i & 1 ? made(9, i + 1) : oid(i + 1), w.e[i].epoch = i + 1;
    n = coop_owner_owners_pack(wb, sizeof wb, &w);
    assert(n == COOP_OWNER_OWNERS_HEAD + 20 * COOP_OWNER_OWNERS_MAX && coop_owner_owners_parse(wb, n, &wq) && wq.n == 48 && wq.e[47].epoch == 48);
    for (size_t i = 0; i < n; i++) assert(!coop_owner_owners_parse(wb, i, &wq));
    assert(!coop_owner_owners_parse(wb, n + 1, &wq));
    w.n = 0; assert(!coop_owner_owners_pack(wb, sizeof wb, &w));      // an empty answer is not sent
    w.n = COOP_OWNER_OWNERS_MAX + 1; assert(!coop_owner_owners_pack(wb, sizeof wb, &w));
    w.n = 1, w.e[0].epoch = 0; assert(!coop_owner_owners_pack(wb, sizeof wb, &w));

    assert(coop_owner_area_token("") != 0 && coop_owner_area_token("a") != coop_owner_area_token("b"));
    assert(coop_owner_area_token("Kokiri Forest") == coop_owner_area_token("Kokiri Forest") && coop_owner_area_token(NULL) != 0);
    puts("PASS owner: codecs are exact, bounded and refuse every truncation, extension and bad field");
}

// ---- election

static void test_first_lister(void) {
    world(2);
    list(1, 1, 0);
    run(20);
    const uint64_t first = rec(1, 1)->first_ms;     // the walk's first sight of it
    run_to(first + COOP_OWNER_SETTLE_MS - 1);
    assert(owner_of(1, 1) == 0 && !count_ev(&P[1], COOP_OWNER_EV_GAINED));   // the settle: others' lists may still be on their way
    run(1);
    assert(owner_of(1, 1) == 1 && epoch_of(1, 1) == 1 && count_ev(&P[1], COOP_OWNER_EV_GAINED) == 1);
    assert(P[1].e.stats.claims[COOP_CLAIM_ELECTED] == 1);
    run(100);
    agree(1, 1, 1);                                                          // the other game was told by the claim and the samples
    // a later lister with the lower session does not take it: ownership is sticky
    list(2, 1, 0);
    run(8000);
    agree(1, 1, 1);
    assert(!P[2].e.stats.claims[COOP_CLAIM_ELECTED] && !count_ev(&P[2], COOP_OWNER_EV_GAINED) && P[1].e.stats.claims[COOP_CLAIM_ELECTED] == 1);
    puts("PASS owner: the first lister owns after the settle and keeps it against a lower session");
}

static void test_newcomer_learns_owner(void) {
    world(2);
    list(1, 1, 0), list(1, 2, 0);
    run(5000);
    agree(1, 1, 1);
    // game 2 starts to list later: the answer to its first list tells it the owners before its own settle ends
    const unsigned before = sent_owners;
    base_ms = 20;
    P[2].e.m[2].area = 0;       // (it has not been in this area: the first PRESENT after entering goes out at once)
    coop_owner_self(&P[2].e, AREA, 0, T);
    list(2, 1, 0), list(2, 2, 0);
    run(300);
    assert(sent_owners > before && owner_of(2, 1) == 1 && owner_of(2, 2) == 1 && epoch_of(2, 1) == 1);
    run(3000);
    assert(!P[2].e.stats.claims[COOP_CLAIM_ELECTED] && P[2].e.stats.stale == 0 && !count_ev(&P[2], COOP_OWNER_EV_GAINED));
    puts("PASS owner: a newcomer learns the owners from the answer to its list, without claiming");
}

static void test_lowest_session_and_stagger(void) {
    world(3);
    for (int i = 1; i <= 3; i++) list(i, 1, 0);
    run(900);
    agree(1, 3, 1);                                   // member 3 has the lowest session (100), though member 1 has the lowest number
    assert(P[3].e.stats.claims[COOP_CLAIM_ELECTED] == 1 && !P[1].e.stats.claims[COOP_CLAIM_ELECTED] && !P[2].e.stats.claims[COOP_CLAIM_ELECTED]);
    assert(count_ev(&P[1], COOP_OWNER_EV_CHANGED) == 1 && count_ev(&P[2], COOP_OWNER_EV_CHANGED) == 1);

    // The first in the order is a game that went away just after listing: the next waits one stagger longer and no one else claims.
    world(3);
    for (int i = 1; i <= 3; i++) list(i, 1, 0);
    run(300);                                         // (the lists with the object have gone round)
    P[3].up = 0;
    const uint64_t first = rec(1, 1)->first_ms;
    run_to(first + COOP_OWNER_SETTLE_MS - 1);         // member 3 would claim next, and is gone
    assert(owner_of(1, 1) == 0 && owner_of(2, 1) == 0);
    run_to(first + COOP_OWNER_SETTLE_MS + COOP_OWNER_STAGGER_MS - 1);   // the second in the order waits one stagger longer
    assert(owner_of(2, 1) == 0 && owner_of(1, 1) == 0);
    run(1);
    assert(owner_of(2, 1) == 2 && epoch_of(2, 1) == 1);
    run(500);
    assert(owner_of(1, 1) == 2 && !P[1].e.stats.claims[COOP_CLAIM_ELECTED] && P[2].e.stats.claims[COOP_CLAIM_ELECTED] == 1);
    puts("PASS owner: lowest session first, each next one waits a stagger longer, nobody claims twice");
}

static void test_simultaneous_claims(void) {
    // Both games claim during a cut (neither heard the other's list): the highest (epoch, lowest member) wins on both once it heals.
    world(2);
    cut[1][2] = cut[2][1] = 1;
    list(1, 1, 0), list(2, 1, 0);
    run(1000);
    assert(owner_of(1, 1) == 1 && owner_of(2, 1) == 2 && epoch_of(1, 1) == 1 && epoch_of(2, 1) == 1);
    cut[1][2] = cut[2][1] = 0;
    run(300);
    agree(1, 1, 1);
    assert(count_ev(&P[2], COOP_OWNER_EV_LOST) == 1 && last_ev(&P[2], COOP_OWNER_EV_LOST)->member == 1);
    assert(!count_ev(&P[1], COOP_OWNER_EV_LOST) && P[1].e.stats.reasserts >= 1 && P[1].e.stats.stale >= 1);
    puts("PASS owner: simultaneous claims settle on (epoch, lowest member) without anyone deciding");
}

static void own_by_1(void) {   // game 1 owns object 1 at epoch 1, games 2.. list it as copies
    list(1, 1, 0);
    run(700);
    for (int i = 2; i <= NP; i++) list(i, 1, 0);
    run(200);
    agree(1, 1, 1);
}

static void test_ends_of_ownership(void) {
    // owner 1, copies at 2 and 3; every way the owner can stop being one. Game 3 has the lowest session of the two: it claims, game 2 never has to.
    static const char *names[] = {"roster", "consent", "area", "loading", "paused", "dead", "downed", "unlist"};
    for (int cause = 0; cause < 8; cause++) {
        world(3);
        own_by_1();
        const uint64_t at = T;
        switch (cause) {
        case 0:   // the roster no longer lists game 1, on the games that stay
            for (int m = 2; m <= 3; m++) {
                uint64_t s[COOP_OWNER_MEMBERS + 1] = {0, 0, SESS[2], SESS[3]};
                coop_owner_roster(&P[m].e, s, 1u << 2 | 1u << 3, T);
            }
            break;
        case 1:   // game 1's consent taken back
            for (int m = 2; m <= 3; m++) roster_for(m, 1u << 2 | 1u << 3);
            break;
        case 2: coop_owner_self(&P[1].e, AREA2, 0, T); break;
        case 3: coop_owner_self(&P[1].e, AREA, COOP_OWNER_ST_LOADING, T); break;
        case 4: coop_owner_self(&P[1].e, AREA, COOP_OWNER_ST_PAUSED, T); break;
        case 5: coop_owner_self(&P[1].e, AREA, COOP_OWNER_ST_DEAD, T); break;
        case 6: coop_owner_self(&P[1].e, AREA, COOP_OWNER_ST_DOWNED, T); break;
        default: unlist(1, 1); break;
        }
        run(60);
        if (cause >= 2 && cause <= 6) assert(count_ev(&P[1], COOP_OWNER_EV_LOST) >= 1 && owner_of(1, 1) != 1);   // it let go, and said so
        if (cause >= 2 && cause <= 6) assert(sent_present >= 1);
        assert(owner_of(3, 1) == 3 && epoch_of(3, 1) == 2 && owner_of(2, 1) == 3 && epoch_of(2, 1) == 2);
        assert(P[3].e.stats.claims[COOP_CLAIM_ELECTED] == 1 && !P[2].e.stats.claims[COOP_CLAIM_ELECTED] && T - at <= 100);
        (void)names[cause];
    }
    puts("PASS owner: leaving, consent taken back, another area, loading, paused, dead, downed and unloading each give the object to the next lister at epoch+1 at once");
}

static void test_release_is_heard(void) {
    world(2);
    own_by_1();
    unlist(1, 1);
    assert(owner_of(1, 1) == 0 && count_ev(&P[1], COOP_OWNER_EV_LOST) == 1 && last_ev(&P[1], COOP_OWNER_EV_LOST)->member == 0);
    run(50);
    assert(owner_of(2, 1) == 2 && epoch_of(2, 1) == 2);
    // a RELEASE for an epoch that is not the kept one, or from a member that is not the owner, does nothing
    assert(send_ctl(2, 1, COOP_OWNER_RELEASE, AREA, oid(1), 1, 0) == COOP_OWNER_IGNORED && owner_of(2, 1) == 2);
    assert(send_ctl(2, 1, COOP_OWNER_RELEASE, AREA, oid(1), 2, 0) == COOP_OWNER_IGNORED && owner_of(2, 1) == 2);
    puts("PASS owner: an owner that unloads says so and the next lister takes over at once; a stale release is ignored");
}

static void test_session_change(void) {
    world(3);
    own_by_1();
    // game 1 is gone and another game took its number: the claim of the old session is void at once, with nothing sent by anyone
    uint64_t s[COOP_OWNER_MEMBERS + 1] = {0, 111, SESS[2], SESS[3]};
    coop_owner_roster(&P[3].e, s, 1u << 2 | 1u << 3, T);
    coop_owner_roster(&P[2].e, s, 1u << 2 | 1u << 3, T);
    run(20);
    assert(owner_of(3, 1) == 3 && epoch_of(3, 1) == 2 && P[3].e.m[1].session == 111 && !P[3].e.m[1].accepted);
    puts("PASS owner: a member number's new session loses the old session's objects at once");
}

// ---- claims: the highest (epoch, lowest member) is kept

static void test_claim_precedence(void) {
    world(4);
    const int me = 2;   // a single game, fed claims by hand; members 1, 3 and 4 are accepted
    uint32_t seen = 0;
    #define OWNER_IS(m, e) do { assert(owner_of(me, 7) == (m) && epoch_of(me, 7) == (uint32_t)(e)); assert(epoch_of(me, 7) >= seen); seen = epoch_of(me, 7); } while (0)
    assert(claim_msg(me, 3, AREA, oid(7), 5, COOP_CLAIM_ELECTED) == COOP_OWNER_APPLIED);       // a first claim, at any epoch
    OWNER_IS(3, 5);
    assert(claim_msg(me, 4, AREA, oid(7), 5, COOP_CLAIM_ELECTED) == COOP_OWNER_IGNORED);       // same epoch, higher member: loses
    OWNER_IS(3, 5);
    assert(claim_msg(me, 1, AREA, oid(7), 5, COOP_CLAIM_ELECTED) == COOP_OWNER_APPLIED);       // same epoch, lower member: wins
    OWNER_IS(1, 5);
    assert(claim_msg(me, 3, AREA, oid(7), 5, COOP_CLAIM_ELECTED) == COOP_OWNER_IGNORED);       // the same claim again later: still loses
    OWNER_IS(1, 5);
    const unsigned changes = count_ev(&P[me], COOP_OWNER_EV_CHANGED);
    assert(claim_msg(me, 1, AREA, oid(7), 5, COOP_CLAIM_ELECTED) == COOP_OWNER_APPLIED && count_ev(&P[me], COOP_OWNER_EV_CHANGED) == changes);   // a repeat is no event
    assert(claim_msg(me, 4, AREA, oid(7), 6, COOP_CLAIM_SILENT) == COOP_OWNER_APPLIED);        // a higher epoch wins whoever sends it
    OWNER_IS(4, 6);
    assert(claim_msg(me, 1, AREA, oid(7), 5, COOP_CLAIM_ELECTED) == COOP_OWNER_IGNORED);       // an older claim, replayed
    assert(claim_msg(me, 3, AREA, oid(7), 4, COOP_CLAIM_ELECTED) == COOP_OWNER_IGNORED);
    OWNER_IS(4, 6);
    assert(claim_msg(me, 3, AREA, oid(7), 6 + 1025, COOP_CLAIM_ELECTED) == COOP_OWNER_REFUSED); // a jump no hand-over history explains
    OWNER_IS(4, 6);
    assert(claim_msg(me, 3, AREA, oid(7), 7, COOP_CLAIM_HANDOVER) == COOP_OWNER_APPLIED);
    OWNER_IS(3, 7);
    #undef OWNER_IS
    // senders that cannot claim: this game itself, a member that is not accepted, a number that is no member, a malformed message
    uint8_t b[COOP_OWNER_CTL_BYTES];
    size_t n = ctl(b, COOP_OWNER_CLAIM, AREA, oid(9), 2, 0);
    assert(coop_owner_receive(&P[me].e, me, b, n, T) == COOP_OWNER_REFUSED);
    assert(coop_owner_receive(&P[me].e, 0, b, n, T) == COOP_OWNER_REFUSED && coop_owner_receive(&P[me].e, 9, b, n, T) == COOP_OWNER_REFUSED);
    uint64_t s[COOP_OWNER_MEMBERS + 1] = {0, SESS[1], SESS[2], SESS[3], SESS[4]};
    coop_owner_roster(&P[me].e, s, 1u << 1 | 1u << 3, T);                         // consent for 4 taken back
    assert(coop_owner_receive(&P[me].e, 4, b, n, T) == COOP_OWNER_REFUSED && owner_of(me, 9) == 0);
    b[0] = 9; assert(coop_owner_receive(&P[me].e, 1, b, n, T) == COOP_OWNER_REFUSED);
    b[0] = 1;
    assert(coop_owner_receive(&P[me].e, 1, b, n - 1, T) == COOP_OWNER_REFUSED && coop_owner_receive(&P[me].e, 1, NULL, 0, T) == COOP_OWNER_REFUSED);
    assert(owner_of(me, 9) == 0);
    puts("PASS owner: the highest (epoch, lowest member) is kept against repeats, replays, stale, jumping and unaccepted senders");
}

static void test_other_areas(void) {
    world(3);
    const int me = 2;
    // an area other than this game's is not tracked and leaves no trace, from a member whose area is not known
    assert(claim_msg(me, 1, AREA2, oid(8), 2, COOP_CLAIM_ELECTED) == COOP_OWNER_IGNORED && owner_of(me, 8) == 0 && !rec(me, 8));
    assert(coop_owner_sample(&P[me].e, 1, AREA2, oid(8), 2, 0, T) == COOP_OWNER_IGNORED && !rec(me, 8));
    // a member that told us it is in this area and then claims for another is made up (or very late): refused
    const uint64_t k[] = {1};
    assert(present_msg(me, 3, 1, AREA, 0, k, 1) == COOP_OWNER_APPLIED);
    assert(claim_msg(me, 3, AREA2, oid(9), 2, COOP_CLAIM_ELECTED) == COOP_OWNER_REFUSED);
    assert(coop_owner_sample(&P[me].e, 3, AREA2, oid(9), 2, 0, T) == COOP_OWNER_REFUSED && owner_of(me, 9) == 0);
    // the same member, after its list says it is in another area: its listings here are dropped and a claim for this one is refused
    assert(present_msg(me, 3, 2, AREA2, 0, k, 1) == COOP_OWNER_APPLIED);
    assert(rec(me, 1) && rec(me, 1)->listed_ms[3] == 0 && P[me].e.m[3].area == AREA2);
    assert(claim_msg(me, 3, AREA, oid(9), 2, COOP_CLAIM_ELECTED) == COOP_OWNER_REFUSED);
    puts("PASS owner: another area is not tracked; a claim that contradicts the member's own list is refused");
}

static void test_made_objects(void) {
    world(2);
    run(300);                                                                   // (the lists with each game's area have gone round)
    assert(coop_owner_made(&P[1].e, made(SESS[1], 20), 0, T) == 1);
    assert(owner_of(1, 20) == 1 && epoch_of(1, 20) == 1 && count_ev(&P[1], COOP_OWNER_EV_GAINED) == 1 && P[1].e.stats.claims[COOP_CLAIM_MADE] == 1);
    assert(!coop_owner_made(&P[1].e, made(SESS[1], 20), 0, T));                 // twice
    assert(!coop_owner_made(&P[1].e, made(SESS[2], 21), 0, T));                 // not this session's
    assert(!coop_owner_made(&P[1].e, made(0, 21), 0, T) && !coop_owner_made(&P[1].e, made(SESS[1], 0), 0, T));
    assert(!coop_owner_made(&P[1].e, made(SESS[1], 22), 16, T));
    run(10);
    assert(owner_of(2, 20) == 1 && epoch_of(2, 20) == 1);                       // told at once, no settle
    // the copy's game lists it; the maker goes away: the copy's game carries on after the silence ("a made enemy goes on with a player who has its copy")
    list(2, 20, 0);
    list(1, 20, 0);
    run(300);
    P[1].up = 0;
    run(COOP_OWNER_SILENT_MS + 300);
    assert(owner_of(2, 20) == 2 && epoch_of(2, 20) == 2 && P[2].e.stats.claims[COOP_CLAIM_SILENT] == 1);
    // only the maker says "made", at epoch 1, with its own session in the name
    world(3);
    assert(claim_msg(2, 1, AREA, made(SESS[3], 1), 1, COOP_CLAIM_MADE) == COOP_OWNER_REFUSED);   // member 1 is not session 100's
    assert(claim_msg(2, 3, AREA, made(SESS[3], 1), 2, COOP_CLAIM_MADE) == COOP_OWNER_REFUSED);   // not at epoch 2
    assert(claim_msg(2, 3, AREA, oid(55), 1, COOP_CLAIM_MADE) == COOP_OWNER_REFUSED);            // a placed object is not made
    assert(owner_of(2, 55) == 0 && !coop_owner_owner(&P[2].e, made(SESS[3], 1), NULL));
    assert(claim_msg(2, 3, AREA, made(SESS[3], 1), 1, COOP_CLAIM_MADE) == COOP_OWNER_APPLIED && coop_owner_owner(&P[2].e, made(SESS[3], 1), NULL) == 3);
    // at epoch 1 the maker holds it against a member that elected itself first, though that member has the lower number
    assert(claim_msg(2, 1, AREA, made(SESS[3], 2), 1, COOP_CLAIM_ELECTED) == COOP_OWNER_APPLIED);
    assert(claim_msg(2, 3, AREA, made(SESS[3], 2), 1, COOP_CLAIM_MADE) == COOP_OWNER_APPLIED && coop_owner_owner(&P[2].e, made(SESS[3], 2), NULL) == 3);
    assert(claim_msg(2, 1, AREA, made(SESS[3], 2), 1, COOP_CLAIM_ELECTED) == COOP_OWNER_IGNORED && coop_owner_owner(&P[2].e, made(SESS[3], 2), NULL) == 3);
    puts("PASS owner: the maker owns a made object at epoch 1 and only the maker can say so; a copy's game carries on when it goes");
}

static void test_stale_claimer_is_told(void) {
    world(3);
    for (int i = 1; i <= 3; i++) cut[3][i] = cut[i][3] = 1;   // game 3 is alone for a while and elects itself at epoch 1 too
    list(2, 1, 0), list(3, 1, 0);
    run(700);
    assert(owner_of(2, 1) == 2 && epoch_of(2, 1) == 1 && owner_of(3, 1) == 3 && epoch_of(3, 1) == 1);
    memset(cut, 0, sizeof cut);
    keep_net = 1;
    nnet = 0;
    // member 3 insists on the same epoch with a higher number: it loses, and the owner tells it once per COOP_OWNER_REASSERT_MS
    assert(coop_owner_sample(&P[2].e, 3, AREA, oid(1), 1, 0, T) == COOP_OWNER_IGNORED && P[2].e.stats.reasserts == 1 && P[2].e.stats.stale == 1);
    assert(nnet == 1 && net[0].to == 3 && !net[0].sample && coop_owner_type(net[0].bytes, net[0].n) == COOP_OWNER_CLAIM);
    CoopOwnerCtl c;
    assert(coop_owner_ctl_parse(net[0].bytes, net[0].n, &c) && c.arg == COOP_CLAIM_REASSERT && c.epoch == 1 && c.id.key == 1 && c.area == AREA);
    assert(claim_msg(2, 3, AREA, oid(1), 1, COOP_CLAIM_ELECTED) == COOP_OWNER_IGNORED && nnet == 1 && P[2].e.stats.reasserts == 1);   // within the limit: not again
    T += COOP_OWNER_REASSERT_MS - 1;
    assert(coop_owner_sample(&P[2].e, 3, AREA, oid(1), 1, 0, T) == COOP_OWNER_IGNORED && nnet == 1);
    T += 1;
    assert(coop_owner_sample(&P[2].e, 3, AREA, oid(1), 1, 0, T) == COOP_OWNER_IGNORED && P[2].e.stats.reasserts == 2 && nnet == 2);
    // the reassertion makes the stale claimer a copy
    keep_net = 0;
    deliver();
    assert(owner_of(3, 1) == 2 && epoch_of(3, 1) == 1 && count_ev(&P[3], COOP_OWNER_EV_LOST) == 1 && last_ev(&P[3], COOP_OWNER_EV_LOST)->member == 2);
    // a game that is not the owner never reasserts
    nnet = 0;
    assert(owner_of(1, 1) == 2);
    assert(coop_owner_sample(&P[1].e, 3, AREA, oid(1), 1, 0, T) == COOP_OWNER_IGNORED && !nnet && !P[1].e.stats.reasserts && P[1].e.stats.stale >= 1);
    puts("PASS owner: only the owner tells a stale claimer the winning claim, at most once per limit");
}

// ---- silence

static void test_silence(void) {
    world(2);
    own_by_1();
    P[1].mute = 1;
    run(5);                                          // (a batch already sent lands)
    const uint64_t heard = rec(2, 1)->heard_ms;
    assert(heard <= T && T - heard <= 100);
    while (T < heard + COOP_OWNER_SILENT_MS - 1) run(1);
    assert(owner_of(2, 1) == 1 && epoch_of(2, 1) == 1 && !P[2].e.stats.claims[COOP_CLAIM_SILENT]);   // 1 ms short: not yet
    run(1);
    assert(owner_of(2, 1) == 2 && epoch_of(2, 1) == 2 && P[2].e.stats.claims[COOP_CLAIM_SILENT] == 1);   // COOP_OWNER_SILENT_MS: epoch + 1
    run(10);
    assert(owner_of(1, 1) == 2 && count_ev(&P[1], COOP_OWNER_EV_LOST) == 1 && last_ev(&P[1], COOP_OWNER_EV_LOST)->member == 2);
    // the deposed owner's batch, late, names the old epoch: not shown, and it is told
    P[1].mute = 0;
    const unsigned stale = P[2].e.stats.stale;
    assert(coop_owner_sample(&P[2].e, 1, AREA, oid(1), 1, 0, T) == COOP_OWNER_IGNORED && P[2].e.stats.stale == stale + 1 && P[2].e.stats.reasserts >= 1);
    assert(owner_of(2, 1) == 2 && epoch_of(2, 1) == 2);

    // an owner that comes back before the limit keeps the object
    world(2);
    own_by_1();
    P[1].mute = 1;
    run(COOP_OWNER_SILENT_MS - 400);
    P[1].mute = 0;
    run(5000);
    agree(1, 1, 1);
    assert(!P[2].e.stats.claims[COOP_CLAIM_SILENT] && !count_ev(&P[2], COOP_OWNER_EV_GAINED));

    // nobody could take over (game 2 does not list it): the owner that comes back is its owner again at the same epoch, no claim between
    world(2);
    list(1, 1, 0);
    run(700);
    run(200);
    agree(1, 1, 1);
    P[1].mute = 1;
    run(COOP_OWNER_SILENT_MS + 100);
    assert(owner_of(2, 1) == 0 && epoch_of(2, 1) == 1 && rec(2, 1)->excluded == 1);
    P[1].mute = 0;
    run(300);
    agree(1, 1, 1);
    assert(!P[2].e.stats.claims[COOP_CLAIM_SILENT] && !P[2].e.stats.claims[COOP_CLAIM_ELECTED]);
    puts("PASS owner: epoch+1 after exactly COOP_OWNER_SILENT_MS (5 s) of silence; an owner back in time or alone keeps the object; a deposed owner is told");
}

// ---- the grace

// d12, the Baba hold h-baba-3: the owner's game froze for 2.4 s, B's engine took its nine enemies at epoch 2 and the two games swapped them. A frozen game sends no batch and no list
// and takes nothing in; to its peer that is silence, whether the game thread stalled, a hint held the game or it was paused. So the owner counts as gone only after
// COOP_OWNER_SILENT_MS of silence, a pause of a few seconds is not leaving, and what really ends an ownership (the owner leaves, releases, changes area, loses consent) is not delayed by it.

static unsigned claims_of(int peer) {
    unsigned n = 0;
    for (unsigned r = 0; r < sizeof P[peer].e.stats.claims / sizeof P[peer].e.stats.claims[0]; r++) n += P[peer].e.stats.claims[r];
    return n;
}

// 1. the pauses of the evidence (2.65 s: the stall of h-baba-3 and the batch before it), a long one, and one just under the limit: the owner speaks again and keeps the object at its epoch
static void test_grace_pauses(void) {
    static const unsigned pauses[] = {2650, 3500, COOP_OWNER_SILENT_MS - 150};
    for (unsigned i = 0; i < sizeof pauses / sizeof pauses[0]; i++) {
        world(2);
        own_by_1();
        const unsigned claims1 = claims_of(1), claims2 = claims_of(2), changed = count_ev(&P[2], COOP_OWNER_EV_CHANGED);
        P[1].tick_first = P[2].tick_first = 1;                                                  // (as the adapter calls them: the frame, then the walk: a listing that lapsed in the pause is not renewed before the timers look at it)
        P[1].frozen = 1;
        run(pauses[i]);
        assert(owner_of(2, 1) == 1 && epoch_of(2, 1) == 1 && !P[2].e.stats.claims[COOP_CLAIM_SILENT]);   // the peer still shows game 1 as the owner
        P[1].frozen = 0;
        run(300);
        agree(1, 1, 1);
        assert(claims_of(1) == claims1 && claims_of(2) == claims2 && count_ev(&P[2], COOP_OWNER_EV_CHANGED) == changed && !count_ev(&P[1], COOP_OWNER_EV_LOST));
        run(COOP_OWNER_SILENT_MS + 1000);                                                       // and it goes on: nothing was left in the peer that takes it later
        agree(1, 1, 1);
        assert(claims_of(2) == claims2 && !P[2].e.stats.claims[COOP_CLAIM_SILENT]);
    }
    puts("PASS owner: an owner that is silent for 2.65 s, 3.5 s or just under COOP_OWNER_SILENT_MS and speaks again keeps the object at its epoch, with no claim and no change of owner on either side");
}

// 2. the silence counts from the last time the owner was heard, not from the first batch missed: a pause, a word, a pause (10 s from the first miss to the last) loses nothing
static void test_grace_counts_from_the_last_word(void) {
    world(2);
    own_by_1();
    for (int k = 0; k < 3; k++) {
        P[1].frozen = 1;
        run(2650);
        P[1].frozen = 0;
        run(700);
        agree(1, 1, 1);
    }
    run(COOP_OWNER_SILENT_MS);
    agree(1, 1, 1);
    assert(!P[2].e.stats.claims[COOP_CLAIM_SILENT] && !count_ev(&P[2], COOP_OWNER_EV_GAINED));
    puts("PASS owner: the silence is counted from the last word of the owner: three pauses of 2.65 s, each followed by a word, lose nothing");
}

// 3. a pause that passes the limit is a loss, as before: the next lister takes the object at epoch+1, once, and the owner that runs again is told and follows
static void test_grace_ends(void) {
    world(2);
    own_by_1();
    P[1].frozen = 1;
    run(COOP_OWNER_SILENT_MS + 100);
    assert(owner_of(2, 1) == 2 && epoch_of(2, 1) == 2 && P[2].e.stats.claims[COOP_CLAIM_SILENT] == 1);
    P[1].frozen = 0;
    run(300);
    agree(1, 2, 2);
    assert(count_ev(&P[1], COOP_OWNER_EV_LOST) == 1 && last_ev(&P[1], COOP_OWNER_EV_LOST)->member == 2 && P[2].e.stats.claims[COOP_CLAIM_SILENT] == 1);
    puts("PASS owner: a silence of COOP_OWNER_SILENT_MS and a little more is a loss: epoch+1 once, and the owner that runs again follows");
}

// 4. what ends an ownership at once is not delayed by the grace: after 1.5 s of silence (the object is still game 1's, game 3 would take it as the lowest session) the roster no
// longer lists game 1, its consent is taken back, it releases the object, changes area, or says it is loading or paused: the next lister has the object within 100 ms
static void test_grace_does_not_delay_a_leave(void) {
    for (int cause = 0; cause < 6; cause++) {   // leaves, consent, release, area, loading, paused
        world(3);
        own_by_1();
        P[1].frozen = 1;
        run(1500);
        assert(owner_of(3, 1) == 1 && owner_of(2, 1) == 1 && epoch_of(3, 1) == 1);               // not gone yet: only 1.5 s
        const uint64_t at = T;
        if (cause == 0) {
            for (int m = 2; m <= 3; m++) {
                uint64_t s[COOP_OWNER_MEMBERS + 1] = {0, 0, SESS[2], SESS[3]};
                coop_owner_roster(&P[m].e, s, 1u << 2 | 1u << 3, T);
            }
        } else if (cause == 1) {
            for (int m = 2; m <= 3; m++) roster_for(m, 1u << 2 | 1u << 3);
        } else {
            P[1].frozen = 0;                                                                     // the game runs again and says what happened
            if (cause == 2) unlist(1, 1);
            else if (cause == 3) coop_owner_self(&P[1].e, AREA2, 0, T);
            else coop_owner_self(&P[1].e, AREA, cause == 4 ? COOP_OWNER_ST_LOADING : COOP_OWNER_ST_PAUSED, T);
        }
        run(60);
        assert(owner_of(3, 1) == 3 && epoch_of(3, 1) == 2 && owner_of(2, 1) == 3 && epoch_of(2, 1) == 2 && T - at <= 100);
        assert(P[3].e.stats.claims[COOP_CLAIM_ELECTED] == 1 && !P[3].e.stats.claims[COOP_CLAIM_SILENT] && !P[2].e.stats.claims[COOP_CLAIM_SILENT]);
    }
    puts("PASS owner: a leave, a taken consent, a release, an area change, loading and pause hand the object over at once, also from an owner that was silent for 1.5 s");
}

// A game that waits (the layer drops its engine) and runs again knows no member's area until each member's next list: its claim and its owner's batch reach nobody, which is
// silence to the peer on top of the wait. coop_owner_recall gives back what the dropped engine knew: where a member was and when its list was last taken.
static void remake_1(uint32_t accepted) {   // game 1's engine dropped and made again, as a wait does it: the roster and its own area are given, nothing else is known
    CoopOwnerSink sink = {sink_send, sink_event, &P[1]};
    memset(&P[1].e, 0, sizeof P[1].e);
    coop_owner_init(&P[1].e, 1, &sink);
    roster_for(1, accepted);
    coop_owner_self(&P[1].e, AREA, 0, T);
}

static void test_recall(void) {
    const uint32_t both = 1u << 1 | 1u << 2;
    world(2);
    own_by_1();
    run(100);
    const uint64_t seen = P[1].e.m[2].seq_at;
    const uint32_t seq = P[1].e.seq;
    assert(seen && P[1].e.m[2].area == AREA && P[1].e.m[2].seq);
    remake_1(both);
    coop_owner_resume(&P[1].e, seq);
    assert(P[1].e.m[2].accepted && !P[1].e.m[2].area && coop_owner_area_members(&P[1].e, AREA) == 0);   // blind: nobody is known to be in the area
    coop_owner_recall(&P[1].e, 2, SESS[2], AREA, seen, T);
    assert(P[1].e.m[2].area == AREA && P[1].e.m[2].seq_at == seen && !P[1].e.m[2].status && !P[1].e.m[2].seq);
    assert(coop_owner_area_members(&P[1].e, AREA) == 1u << 2);
    // its first claim, when the settle is over, goes to game 2 at once: game 2 hears the owner and its silence starts again (without the recall it would wait for game 2's next list, up to 2 s).
    // (the batch is muted: only the claim can say it)
    P[1].mute = 1;
    const uint64_t heard_before = rec(2, 1)->heard_ms;
    run(COOP_OWNER_SETTLE_MS + 150);
    assert(owner_of(1, 1) == 1 && epoch_of(1, 1) == 1);
    assert(rec(2, 1)->heard_ms > heard_before && T - rec(2, 1)->heard_ms <= 200 && owner_of(2, 1) == 1 && epoch_of(2, 1) == 1);
    P[1].mute = 0;

    // what is not given back
    remake_1(both);                                                                                // another occupant of the number
    coop_owner_recall(&P[1].e, 2, SESS[2] + 1, AREA, T - 100, T);
    assert(!P[1].e.m[2].area);
    coop_owner_recall(&P[1].e, 2, 0, AREA, T - 100, T);                                            // no session
    assert(!P[1].e.m[2].area);
    coop_owner_recall(&P[1].e, 1, SESS[1], AREA, T - 100, T);                                      // this game itself
    assert(!P[1].e.m[1].seq_at);
    coop_owner_recall(&P[1].e, 0, SESS[2], AREA, T - 100, T);                                      // a number out of range
    coop_owner_recall(&P[1].e, COOP_OWNER_MEMBERS + 1, SESS[2], AREA, T - 100, T);
    coop_owner_recall(&P[1].e, 2, SESS[2], 0, T - 100, T);                                         // no area known
    coop_owner_recall(&P[1].e, 2, SESS[2], AREA, 0, T);                                            // no time known
    coop_owner_recall(&P[1].e, 2, SESS[2], AREA, T + 5, T);                                        // a time that has not come
    coop_owner_recall(&P[1].e, 2, SESS[2], AREA, T - COOP_OWNER_LIST_TTL_MS, T);                   // as old as a listing lasts
    assert(!P[1].e.m[2].area && !P[1].e.m[2].seq_at);
    remake_1(1u << 1);                                                                             // a member that is not accepted
    coop_owner_recall(&P[1].e, 2, SESS[2], AREA, T - 100, T);
    assert(!P[1].e.m[2].area && !P[1].e.m[2].accepted);
    remake_1(both);                                                                                // one younger than that, then one that has been heard from since
    coop_owner_recall(&P[1].e, 2, SESS[2], AREA, T - COOP_OWNER_LIST_TTL_MS + 1, T);
    assert(P[1].e.m[2].area == AREA && P[1].e.m[2].seq_at == T - COOP_OWNER_LIST_TTL_MS + 1);
    remake_1(both);
    assert(present_msg(1, 2, 1, AREA2, COOP_OWNER_ST_PAUSED, NULL, 0) == COOP_OWNER_APPLIED);      // the member's own list: its area and status are what it says
    coop_owner_recall(&P[1].e, 2, SESS[2], AREA, T - 100, T);
    assert(P[1].e.m[2].area == AREA2 && P[1].e.m[2].seq_at == T && P[1].e.m[2].status == COOP_OWNER_ST_PAUSED);
    puts("PASS owner: an engine made again is given back where a member was and when its list was taken, for an accepted member of the same session not heard from since, not older than a listing lasts");
}

// ---- the floor of a record without an owner

// A game that has no owner for an object keeps the epoch of the last one as a floor: a claim at or below it is stale, so that a late
// message of an owner that is gone cannot bring it back. But a game that dropped an owner on its own judgment (a list of it that said
// "loading", consent taken back and given again), or that heard the object released and then another claim at the same epoch (two
// games that claimed at once and one of them only reached one of the others), or that was asked by a member that forgot the record
// (it left the area and came back, and claims epoch 1 again) refuses the real owner's claim, samples and answers for good when its
// own copy is not ready and so cannot be elected: the others show the owner, that game never has one (found by the fuzz harness).
// The game that holds the floor tells the stale claimer (a CLAIM with COOP_CLAIM_FLOOR), and an owner that gets it claims above.

static void test_floor_told_to_the_owner(void) {
    // the owner's side: only the owner, only a floor that reaches its epoch, once per limit, never a jump no history explains
    world(3);
    own_by_1();
    assert(send_ctl(1, 2, COOP_OWNER_CLAIM, AREA, oid(1), 1, COOP_CLAIM_FLOOR) == COOP_OWNER_APPLIED && epoch_of(1, 1) == 2 && owner_of(1, 1) == 1);
    assert(P[1].e.stats.reasserts == 1 && count_ev(&P[1], COOP_OWNER_EV_GAINED) == 1 && !count_ev(&P[1], COOP_OWNER_EV_LOST));   // (an epoch, not a new owner)
    run(50);
    agree(1, 1, 2);                                                                                              // everybody holds it
    assert(send_ctl(1, 2, COOP_OWNER_CLAIM, AREA, oid(1), 1, COOP_CLAIM_FLOOR) == COOP_OWNER_IGNORED && epoch_of(1, 1) == 2);   // a floor below its epoch: late
    assert(send_ctl(1, 2, COOP_OWNER_CLAIM, AREA, oid(1), 2, COOP_CLAIM_FLOOR) == COOP_OWNER_IGNORED && epoch_of(1, 1) == 2);   // within the limit of the last one
    T += COOP_OWNER_REASSERT_MS;
    assert(send_ctl(1, 2, COOP_OWNER_CLAIM, AREA, oid(1), 2 + 1025, COOP_CLAIM_FLOOR) == COOP_OWNER_REFUSED && epoch_of(1, 1) == 2);   // no history explains it
    assert(send_ctl(1, 2, COOP_OWNER_CLAIM, AREA, oid(1), 2, COOP_CLAIM_FLOOR) == COOP_OWNER_APPLIED && epoch_of(1, 1) == 3);
    assert(send_ctl(2, 1, COOP_OWNER_CLAIM, AREA, oid(1), 3, COOP_CLAIM_FLOOR) == COOP_OWNER_IGNORED && owner_of(2, 1) == 1);   // a copy has nothing to claim above
    // a game with no record of the object has nothing to claim above and makes none
    assert(send_ctl(1, 3, COOP_OWNER_CLAIM, AREA, oid(9), 1, COOP_CLAIM_FLOOR) == COOP_OWNER_IGNORED && !rec(1, 9));
    // an exhausted epoch never wraps (the epoch is set directly: nothing else reaches the limit in a test)
    ((CoopOwnerObject *)rec(1, 1))->epoch = 1u << 30;
    T += COOP_OWNER_REASSERT_MS;
    assert(send_ctl(1, 2, COOP_OWNER_CLAIM, AREA, oid(1), 1u << 30, COOP_CLAIM_FLOOR) == COOP_OWNER_IGNORED && epoch_of(1, 1) == 1u << 30);
    puts("PASS owner: a floor notice makes the owner claim one above it, once per limit, never from a copy, a late one or a jump");
}

static void test_floor_dropped_owner(void) {
    for (int cause = 0; cause < 3; cause++) {
        world(2);
        list(1, 1, 0);
        list(2, 1, COOP_OBJ_UNREADY);   // game 2's copy is not ready: it can never be elected
        run(900);
        agree(1, 1, 1);
        const uint64_t keys[1] = {1};
        if (cause == 0) {   // a list of game 1 that says "loading" (not what game 1 says of itself), with a counter far ahead
            assert(present_msg(2, 1, 1000, AREA, COOP_OWNER_ST_LOADING, keys, 1) == COOP_OWNER_APPLIED);
            run(20);
            assert(owner_of(2, 1) == 0 && epoch_of(2, 1) == 1);   // dropped: a loading game owns nothing
            const unsigned changes = count_ev(&P[2], COOP_OWNER_EV_CHANGED);
            run(1000);
            assert(owner_of(2, 1) == 0 && count_ev(&P[2], COOP_OWNER_EV_CHANGED) == changes && !P[1].e.stats.reasserts);   // while the list says so it is not told, and does not flap
            run(7000);   // (the real lists are replays for six seconds, then taken again)
        } else if (cause == 1) {   // consent taken back and given again, while game 1's state does not arrive
            P[1].mute = 1;
            run(5);   // (a batch already sent lands)
            roster_for(2, 0);
            roster_for(2, 1u << 1);
            run(20);
            assert(owner_of(2, 1) == 0 && epoch_of(2, 1) == 1);
            CoopOwnerOwners w;   // an answer to a list is not a claim of the owner that is sending: it is told nothing and takes nothing
            uint8_t answer[COOP_OWNER_OWNERS_HEAD + 20];
            memset(&w, 0, sizeof w);
            w.area = AREA, w.n = 1, w.e[0].id = oid(1), w.e[0].epoch = 1;
            const size_t len = coop_owner_owners_pack(answer, sizeof answer, &w);
            assert(len && coop_owner_receive(&P[2].e, 1, answer, len, T) == COOP_OWNER_IGNORED && owner_of(2, 1) == 0);
            P[1].mute = 0;
            run(300);
        } else {   // an owner that said RELEASE: a late sample of it is told the floor, and it, no owner any more, claims nothing
            unlist(1, 1);
            run(20);
            assert(owner_of(2, 1) == 0 && epoch_of(2, 1) == 1);
            assert(coop_owner_sample(&P[2].e, 1, AREA, oid(1), 1, 0, T) == COOP_OWNER_IGNORED);
            run(300);
            assert(owner_of(2, 1) == 0 && owner_of(1, 1) == 0 && epoch_of(1, 1) == 1 && !count_ev(&P[2], COOP_OWNER_EV_GAINED));
            continue;
        }
        agree(1, 1, 2);   // game 1 is the owner everywhere, one epoch higher, and game 2 claimed nothing (it could not)
        assert(!P[2].e.stats.claims[COOP_CLAIM_ELECTED] && !P[2].e.stats.claims[COOP_CLAIM_SILENT] && !count_ev(&P[2], COOP_OWNER_EV_GAINED));
        assert(P[1].e.stats.claims[COOP_CLAIM_ELECTED] == 1 && !count_ev(&P[1], COOP_OWNER_EV_LOST) && P[1].e.stats.reasserts >= 1);
    }
    puts("PASS owner: a game that dropped its owner (a loading list, consent taken back and given again) and cannot claim is told the floor, and the owner claims above it");
}

static void test_floor_two_claims_one_release(void) {
    // games 1 and 2 claimed at epoch 1 at once and game 2 never heard game 1 (a link that was cut): game 3, a copy that is not ready,
    // follows the lower member 1; when game 1 gives the object up, game 3 has no owner at epoch 1, and game 2 is the one owner there is
    world(3);
    list(1, 1, 0), list(2, 1, 0), list(3, 1, COOP_OBJ_UNREADY);
    cut[1][2] = cut[2][1] = 1;
    run(1500);
    assert(owner_of(1, 1) == 1 && owner_of(2, 1) == 2 && owner_of(3, 1) == 1 && epoch_of(3, 1) == 1);
    unlist(1, 1);
    run(100);
    assert(owner_of(3, 1) == 0 && epoch_of(3, 1) == 1 && owner_of(2, 1) == 2);
    cut[1][2] = cut[2][1] = 0;
    run(3000);
    agree(1, 2, 2);   // game 3 holds the owner there is: game 2, and the epoch above the floor it has
    assert(!P[3].e.stats.claims[COOP_CLAIM_ELECTED] && !count_ev(&P[3], COOP_OWNER_EV_GAINED));
    puts("PASS owner: two claims at one epoch and one release leave the other owner known to a copy that cannot claim");
}

static void test_floor_forgotten_record(void) {
    // an owner that leaves the area and comes back has forgotten the object: it claims epoch 1 again, below the floor its release left
    world(2);
    list(1, 1, 0);
    list(2, 1, COOP_OBJ_UNREADY);
    run(900);
    agree(1, 1, 1);
    coop_owner_self(&P[1].e, AREA2, 0, T);
    run(100);
    assert(owner_of(2, 1) == 0 && epoch_of(2, 1) == 1);
    coop_owner_self(&P[1].e, AREA, 0, T);
    run(3000);
    agree(1, 1, 2);
    assert(!P[2].e.stats.claims[COOP_CLAIM_ELECTED] && !count_ev(&P[2], COOP_OWNER_EV_GAINED));
    puts("PASS owner: an owner that left the area and came back and claimed epoch 1 again is told the floor and claims above it");
}

// ---- hand-over

// The layer's walk of game `peer` calls the hint every 10 ms for `ms`; the time into the call of the first ASK, -1 when none went out.
static int hint_for(int peer, float mine, float theirs, unsigned ms, uint64_t key) {
    const uint64_t start = T;
    for (unsigned done = 0; done < ms; done += 10) {
        step(10, 10);
        if (coop_owner_hint(&P[peer].e, idk(key), mine, theirs, T)) return (int)(T - start);
    }
    return -1;
}

static void settled(int n) {   // game 1 owns object 1 and has for more than the cooldown; the others list it
    world(n);
    own_by_1();
    run(COOP_OWNER_COOLDOWN_MS + 100);
    agree(1, 1, 1);
}

static void test_distance_rule(void) {
    struct { float mine, theirs; int ask; } cases[] = {
        {25, 50, 1},     // near, 25 m nearer, the owner far (> 40 m)
        {25, 34, 0},     // margin 9 m: not enough
        {25, 35, 0},     // margin 10 m but the owner is not far and the asker is not within 20 m
        {25, 36, 0},
        {15, 26, 1},     // within 20 m and 11 m nearer
        {15, 25, 1},     // exactly the margin
        {30, 41, 1},     // exactly near; the owner is far
        {30, 40, 0},     // owner exactly 40 m is not "farther than 40"
        {31, 80, 0},     // too far from it
        {-1, 50, 0}, {25, -1, 0}, {-1, -1, 0},
        {(float)INFINITY, 50, 0}, {25, (float)NAN, 0},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        settled(2);
        const int at = hint_for(2, cases[i].mine, cases[i].theirs, 6000, 1);
        if (cases[i].ask) assert(at >= COOP_OWNER_HOLD_MS && at <= COOP_OWNER_HOLD_MS + 30);   // asked once it had held for 3 s, not before
        else assert(at < 0 && !P[2].e.stats.asks);
    }
    // the hold starts again when the asker stops being the near one
    settled(2);
    assert(hint_for(2, 25, 50, 2000, 1) < 0);
    assert(hint_for(2, 25, 30, 100, 1) < 0);
    const int again = hint_for(2, 25, 50, 6000, 1);
    assert(again >= COOP_OWNER_HOLD_MS && again <= COOP_OWNER_HOLD_MS + 30);
    // the owner never asks itself, a game that does not list the object never asks
    settled(2);
    assert(hint_for(1, 25, 50, 4000, 1) < 0);
    unlist(2, 1);
    assert(hint_for(2, 25, 50, 4000, 1) < 0 && !P[2].e.stats.asks);
    // an owner that is not itself or a loading game is not asked: the election takes it
    puts("PASS owner: the distance rule (30 m, 10 m, owner beyond 40 m or asker within 20 m) held for 3 s");
}

static void test_cooldown_and_fights(void) {
    // after a change the object keeps its owner for COOP_OWNER_COOLDOWN_MS, and the hold of a nearer player starts after that
    world(2);
    own_by_1();
    const uint64_t changed = rec(2, 1)->changed_ms;
    const int at = hint_for(2, 25, 50, 12000, 1);
    assert(at >= 0 && T - changed >= COOP_OWNER_COOLDOWN_MS + COOP_OWNER_HOLD_MS && T - changed <= COOP_OWNER_COOLDOWN_MS + COOP_OWNER_HOLD_MS + 30);

    // a fight keeps the owner for 12 s after the owner last said so; the hold starts after the lock
    settled(2);
    list(1, 1, COOP_OBJ_FIGHTING);
    run(300);
    list(1, 1, 0);
    run(300);
    const uint64_t lock = rec(2, 1)->fight_until_ms;
    assert(lock > T + 11000 && lock <= T + 12000);
    const int fight = hint_for(2, 25, 50, 20000, 1);
    assert(fight >= 0 && T >= lock + COOP_OWNER_HOLD_MS && T <= lock + COOP_OWNER_HOLD_MS + 30);
    // a boss: 60 s
    settled(2);
    list(1, 1, COOP_OBJ_FIGHTING | COOP_OBJ_BOSS);
    run(300);
    list(1, 1, 0);
    run(300);
    assert(rec(2, 1)->fight_until_ms > T + 59000);
    assert(hint_for(2, 25, 50, 30000, 1) < 0);
    // a hit this game passed on also locks it
    settled(2);
    coop_owner_fight(&P[2].e, idk(1), 0, T);
    assert(rec(2, 1)->fight_until_ms == T + COOP_OWNER_FIGHT_MS);
    assert(hint_for(2, 25, 50, 11000, 1) < 0);
    coop_owner_fight(&P[2].e, idk(1), 1, T);
    assert(rec(2, 1)->fight_until_ms == T + COOP_OWNER_BOSS_FIGHT_MS);
    // the owner targeting counts as a fight; a copy that targets does not
    settled(2);
    list(1, 1, COOP_OBJ_TARGETING);
    run(300);
    assert(rec(2, 1)->fight_until_ms > T);
    settled(2);
    list(2, 1, COOP_OBJ_FIGHTING);                       // another lister that fights it: a fight
    run(100);
    assert(rec(2, 1)->fight_until_ms > T);
    settled(2);
    list(2, 1, COOP_OBJ_TARGETING);
    run(100);
    assert(rec(2, 1)->fight_until_ms == 0 || rec(2, 1)->fight_until_ms <= T);
    puts("PASS owner: five seconds after a change, twelve after a fight and sixty after a boss fight no one asks");
}

static void test_chase(void) {
    // a copy that chases its own Link for half a second asks at once, wherever the owner's enemy stands
    settled(2);
    list(2, 1, COOP_OBJ_TARGETING);
    run(10);
    const int at = hint_for(2, -1, -1, 2000, 1);
    assert(at >= 0 && at >= COOP_OWNER_CHASE_MS - 40 && at <= COOP_OWNER_CHASE_MS + 40);
    // but not while the owner itself targets (that is a fight)
    settled(2);
    list(1, 1, COOP_OBJ_TARGETING);
    list(2, 1, COOP_OBJ_TARGETING);
    run(300);
    assert(hint_for(2, -1, -1, 4000, 1) < 0);
    // not for a chase that stops: the half second starts again
    settled(2);
    list(2, 1, COOP_OBJ_TARGETING);
    run(300);
    list(2, 1, 0);
    run(100);
    list(2, 1, COOP_OBJ_TARGETING);
    run(10);
    assert(hint_for(2, -1, -1, 400, 1) < 0);
    puts("PASS owner: a copy that chases its own Link for 500 ms asks at once; the owner targeting is a fight");
}

static void test_handover_flow(void) {
    settled(2);
    P[1].ask_auto = 1;
    base_ms = 100;
    assert(hint_for(2, 25, 50, 6000, 1) >= 0);
    run(150);
    assert(owner_of(2, 1) == 1);                         // the ask and the state are still on their way: nothing is taken before the state
    run(150);
    assert(owner_of(2, 1) == 2 && epoch_of(2, 1) == 2);
    const Ev *g = last_ev(&P[2], COOP_OWNER_EV_GAINED);
    assert(g && g->epoch == 2 && g->state_n == 3 && g->state[0] == 'S' && g->state[1] == 'T' && g->state[2] == 2);   // the old owner's state came with it
    assert(P[2].e.stats.claims[COOP_CLAIM_HANDOVER] == 1 && P[1].e.stats.answers == 1 && count_ev(&P[1], COOP_OWNER_EV_ASKED) == 1);
    run(500);
    agree(1, 2, 2);
    assert(count_ev(&P[1], COOP_OWNER_EV_LOST) == 1 && last_ev(&P[1], COOP_OWNER_EV_LOST)->member == 2);
    assert(rec(1, 1)->give_to == 0 && rec(2, 1)->ask_to == 0);
    // the cooldown now runs for the new owner: game 1 near it does not take it back at once
    assert(hint_for(1, 25, 50, 4500, 1) < 0);
    puts("PASS owner: ask, state, claim, ack: the new owner starts from the old owner's state at epoch+1");
}

static void test_ask_timeout_and_refusals(void) {
    // the owner does not answer: after 500 ms the asker takes it from the last sample it has
    settled(2);
    assert(hint_for(2, 25, 50, 6000, 1) >= 0);
    const uint64_t asked = T;
    assert(count_ev(&P[1], COOP_OWNER_EV_ASKED) == 0);
    run(2);
    assert(count_ev(&P[1], COOP_OWNER_EV_ASKED) == 1 && rec(1, 1)->give_to == 2);
    while (T < asked + COOP_OWNER_ASK_MS - 1) run(1);
    assert(owner_of(2, 1) == 1);
    run(1);
    assert(owner_of(2, 1) == 2 && epoch_of(2, 1) == 2 && P[2].e.stats.claims[COOP_CLAIM_ASK_TIMEOUT] == 1 && P[2].e.stats.timeouts == 1);
    const Ev *g = last_ev(&P[2], COOP_OWNER_EV_GAINED);
    assert(g && g->state_n == 0);
    run(50);
    agree(1, 2, 2);
    // the answer that comes late (epoch 1, from the old owner) is not a hand-over: nothing moves, nothing is claimed twice
    CoopOwnerState s;
    uint8_t b[COOP_OWNER_STATE_HEAD + 4];
    memset(&s, 0, sizeof s);
    s.area = AREA, s.id = oid(1), s.epoch = 1, s.n = 2, s.state[0] = 'L';
    assert(coop_owner_state_pack(b, sizeof b, &s));
    assert(coop_owner_receive(&P[2].e, 1, b, COOP_OWNER_STATE_HEAD + 2, T) == COOP_OWNER_IGNORED && epoch_of(2, 1) == 2 && P[2].e.stats.claims[COOP_CLAIM_HANDOVER] == 0);

    // the owner declines: the asker stays a copy and does not ask again for the cooldown
    settled(2);
    assert(hint_for(2, 25, 50, 6000, 1) >= 0);
    run(5);
    assert(coop_owner_decline(&P[1].e, oid(1), 2, T) == 1 && !coop_owner_decline(&P[1].e, oid(1), 2, T));
    run(20);
    assert(rec(2, 1)->ask_to == 0 && rec(2, 1)->block_ms > T + 4000);
    const uint64_t refused = T;
    assert(hint_for(2, 25, 50, 4800, 1) < 0);
    const int again = hint_for(2, 25, 50, 6000, 1);
    assert(again >= 0 && T - refused >= COOP_OWNER_COOLDOWN_MS);
    run(10);
    assert(owner_of(1, 1) == 1 && P[2].e.stats.claims[COOP_CLAIM_ASK_TIMEOUT] == 0);

    // two games ask at once: the owner answers one and refuses the other; only one takes it, and the refused one never steals
    settled(3);
    P[1].ask_auto = 1;
    for (int i = 0; i < 400; i++) {
        step(10, 10);
        coop_owner_hint(&P[2].e, idk(1), 25, 50, T);
        coop_owner_hint(&P[3].e, idk(1), 20, 50, T);
    }
    run(1500);
    const int winner = owner_of(1, 1);
    assert(winner == 2 || winner == 3);
    agree(1, winner, 2);
    assert(count_ev(&P[2], COOP_OWNER_EV_GAINED) + count_ev(&P[3], COOP_OWNER_EV_GAINED) == 1);
    assert(P[1].e.stats.declines >= 1 && P[2].e.stats.claims[COOP_CLAIM_ASK_TIMEOUT] + P[3].e.stats.claims[COOP_CLAIM_ASK_TIMEOUT] == 0);
    puts("PASS owner: an unanswered ask is taken after 500 ms from the last sample; a refusal blocks for the cooldown; two asks give one owner");
}

static void test_forged_handover_messages(void) {
    // an ASK: from a game that does not list the object, at another epoch, twice, or for an object that is not this game's
    settled(3);
    assert(send_ctl(1, 2, COOP_OWNER_ASK, AREA, oid(1), 1, 0) == COOP_OWNER_APPLIED);              // game 2 lists it: a real ask
    assert(count_ev(&P[1], COOP_OWNER_EV_ASKED) == 1 && rec(1, 1)->give_to == 2);
    assert(send_ctl(1, 2, COOP_OWNER_ASK, AREA, oid(1), 1, 0) == COOP_OWNER_IGNORED && count_ev(&P[1], COOP_OWNER_EV_ASKED) == 1);   // again: nothing new
    const unsigned declines = P[1].e.stats.declines;
    assert(send_ctl(1, 3, COOP_OWNER_ASK, AREA, oid(1), 1, 0) == COOP_OWNER_IGNORED && P[1].e.stats.declines == declines + 1);   // promised to 2: 3 is refused
    assert(count_ev(&P[1], COOP_OWNER_EV_ASKED) == 1);
    settled(3);
    unlist(3, 1);
    run(COOP_OWNER_LIST_TTL_MS + 100);                                                         // game 3 no longer lists it, as far as game 1 can tell
    assert(send_ctl(1, 3, COOP_OWNER_ASK, AREA, oid(1), 1, 0) == COOP_OWNER_IGNORED && count_ev(&P[1], COOP_OWNER_EV_ASKED) == 0);
    assert(send_ctl(1, 2, COOP_OWNER_ASK, AREA, oid(1), 5, 0) == COOP_OWNER_IGNORED && count_ev(&P[1], COOP_OWNER_EV_ASKED) == 0);   // wrong epoch
    assert(send_ctl(2, 3, COOP_OWNER_ASK, AREA, oid(1), 1, 0) == COOP_OWNER_IGNORED && count_ev(&P[2], COOP_OWNER_EV_ASKED) == 0);   // game 2 is not the owner
    assert(owner_of(1, 1) == 1);

    // a STATE: only the owner this game asked, at the epoch it asked about
    settled(3);
    P[1].ask_auto = 0;
    assert(hint_for(2, 25, 50, 6000, 1) >= 0);
    CoopOwnerState s;
    uint8_t b[COOP_OWNER_STATE_HEAD + 8];
    memset(&s, 0, sizeof s);
    s.area = AREA, s.id = oid(1), s.epoch = 1, s.n = 2, s.state[0] = 'X';
    size_t n = coop_owner_state_pack(b, sizeof b, &s);
    assert(coop_owner_receive(&P[2].e, 3, b, n, T) == COOP_OWNER_IGNORED && owner_of(2, 1) == 1);   // from a game that is not the one asked
    s.epoch = 7;
    n = coop_owner_state_pack(b, sizeof b, &s);
    assert(coop_owner_receive(&P[2].e, 1, b, n, T) == COOP_OWNER_IGNORED && owner_of(2, 1) == 1);   // for another epoch
    s.id = oid(2), s.epoch = 1;
    n = coop_owner_state_pack(b, sizeof b, &s);
    assert(coop_owner_receive(&P[2].e, 1, b, n, T) == COOP_OWNER_IGNORED && owner_of(2, 1) == 1);   // for another object
    s.id = oid(1);
    n = coop_owner_state_pack(b, sizeof b, &s);
    assert(coop_owner_receive(&P[2].e, 1, b, 0, T) == COOP_OWNER_REFUSED);
    assert(!count_ev(&P[2], COOP_OWNER_EV_GAINED));
    assert(coop_owner_receive(&P[2].e, 1, b, n - 1, T) == COOP_OWNER_REFUSED);                       // a message cut short
    assert(coop_owner_receive(&P[2].e, 1, b, n, T) == COOP_OWNER_APPLIED && owner_of(2, 1) == 2 && epoch_of(2, 1) == 2);
    assert(coop_owner_receive(&P[2].e, 1, b, n, T) == COOP_OWNER_IGNORED && P[2].e.stats.claims[COOP_CLAIM_HANDOVER] == 1);   // a repeat: no second claim
    const Ev *g = last_ev(&P[2], COOP_OWNER_EV_GAINED);
    assert(g && g->state_n == 2 && g->state[0] == 'X');
    // with no ask pending a STATE does nothing at all
    settled(2);
    s.epoch = 1;
    n = coop_owner_state_pack(b, sizeof b, &s);
    assert(coop_owner_receive(&P[2].e, 1, b, n, T) == COOP_OWNER_IGNORED && owner_of(2, 1) == 1 && !count_ev(&P[2], COOP_OWNER_EV_GAINED));
    // an ACK from a game that was not given the object changes nothing
    assert(send_ctl(1, 2, COOP_OWNER_ACK, AREA, oid(1), 2, 1) == COOP_OWNER_IGNORED && owner_of(1, 1) == 1);
    puts("PASS owner: an ask from a non-lister, at another epoch or twice, and a state from anyone but the asked owner, change nothing");
}

// ---- list counters and the answer to a newcomer

static void test_present_counters(void) {
    world(2);
    const int me = 2;
    const uint64_t k1[] = {1};
    assert(present_msg(me, 1, 5, AREA, 0, k1, 1) == COOP_OWNER_APPLIED && rec(me, 1) && rec(me, 1)->listed_ms[1] == T);
    assert(present_msg(me, 1, 5, AREA, 0, k1, 1) == COOP_OWNER_IGNORED && P[me].e.stats.replays == 1);     // the same list again
    assert(present_msg(me, 1, 4, AREA, 0, k1, 1) == COOP_OWNER_IGNORED && P[me].e.stats.replays == 2);     // an older one, recorded
    assert(present_msg(me, 1, 6, AREA, 0, k1, 1) == COOP_OWNER_APPLIED);
    // a forged counter far ahead locks the member's own lists out, but only until nothing was taken for COOP_OWNER_QUIET_MS
    assert(present_msg(me, 1, 0xFFFFFFF0u, AREA, 0, k1, 1) == COOP_OWNER_APPLIED);
    T += 1000;
    assert(present_msg(me, 1, 7, AREA, 0, k1, 1) == COOP_OWNER_IGNORED);
    T += COOP_OWNER_QUIET_MS - 1000;
    assert(present_msg(me, 1, 8, AREA, 0, k1, 1) == COOP_OWNER_APPLIED);
    assert(present_msg(me, 1, 9, AREA, 0, k1, 1) == COOP_OWNER_APPLIED && present_msg(me, 1, 9, AREA, 0, k1, 1) == COOP_OWNER_IGNORED);
    // a new session of that member number starts the counter again
    uint64_t s[COOP_OWNER_MEMBERS + 1] = {0, 999, SESS[2]};
    coop_owner_roster(&P[me].e, s, 1u << 1 | 1u << 2, T);
    assert(rec(me, 1)->listed_ms[1] == 0);
    assert(present_msg(me, 1, 1, AREA, 0, k1, 1) == COOP_OWNER_APPLIED);
    // a member that is not accepted, an entry with no key, more than 48 entries, a message with its version changed
    assert(present_msg(me, 1, 2, AREA, 0, k1, 1) == COOP_OWNER_APPLIED);
    uint64_t t0[1] = {1};
    CoopOwnerPresent p;
    uint8_t b[COOP_OWNER_PRESENT_HEAD + 17 * COOP_OWNER_PRESENT_MAX];
    memset(&p, 0, sizeof p);
    p.seq = 50, p.area = AREA, p.n = 1, p.e[0].id = oid(t0[0]);
    size_t n = coop_owner_present_pack(b, sizeof b, &p);
    memset(b + COOP_OWNER_PRESENT_HEAD, 0, 16);                                                          // key 0
    assert(coop_owner_receive(&P[me].e, 1, b, n, T) == COOP_OWNER_REFUSED);
    n = coop_owner_present_pack(b, sizeof b, &p);
    b[COOP_OWNER_PRESENT_HEAD - 1] = 49;                                                                 // 49 entries claimed
    assert(coop_owner_receive(&P[me].e, 1, b, n, T) == COOP_OWNER_REFUSED);
    n = coop_owner_present_pack(b, sizeof b, &p);
    assert(coop_owner_receive(&P[me].e, 3, b, n, T) == COOP_OWNER_REFUSED);                              // (no such member)
    puts("PASS owner: a list counter that does not rise is ignored; a forged one locks out for 6 s at most; a new session starts again");
}

static void test_present_counter_resume(void) {
    // The layer's wait drops the engine and its run makes it again, for the same member in the same session. A peer takes a list only above the last it took
    // from the session (or after COOP_OWNER_QUIET_MS with none taken), so an engine whose counter starts at 1 again is a game whose lists the peer ignores as
    // replays for 6 s, keeping its last area, status and listings. coop_owner_resume continues the counter: the replay rule and the quiet window stay as they are.
    CoopOwner e;
    coop_owner_init(&e, 1, NULL);
    coop_owner_resume(&e, 7);
    assert(e.seq == 7);
    coop_owner_resume(&e, 3);   // the counter never goes back
    coop_owner_resume(&e, 0);
    assert(e.seq == 7);
    coop_owner_resume(&e, 9);
    assert(e.seq == 9);
    for (int resume = 0; resume < 2; resume++) {
        world(2);
        list(1, 1, 0), list(2, 1, 0);
        run(5000);
        coop_owner_self(&P[1].e, AREA, COOP_OWNER_ST_PAUSED, T);   // game 1 says it is paused ...
        run(400);
        assert(P[2].e.m[1].status == COOP_OWNER_ST_PAUSED);
        const uint32_t last = P[1].e.seq;
        assert(last >= 3 && P[2].e.m[1].seq == last);
        const CoopOwnerSink sink = {sink_send, sink_event, &P[1]};   // ... and its engine is made again for the same session (a wait, a run)
        coop_owner_init(&P[1].e, 1, &sink);
        if (resume) coop_owner_resume(&P[1].e, last);
        roster_for(1, 1u << 1 | 1u << 2);
        coop_owner_self(&P[1].e, AREA, 0, T);
        const uint32_t replays = P[2].e.stats.replays;
        const uint64_t quiet_from = P[2].e.m[1].seq_at;   // when the peer took the last list of the session: the quiet window counts from there
        run(20);
        if (resume) {   // the first list after it is above the last one taken: taken at once, what the peer knew of the game is what it says now
            assert(P[2].e.stats.replays == replays && P[2].e.m[1].seq == last + 1 && P[2].e.m[1].status == 0);
        } else {        // the counter starts at 1: every list is a replay until the quiet window has passed since the last one taken, then one is taken again
            assert(P[2].e.stats.replays == replays + 1 && P[2].e.m[1].seq == last && P[2].e.m[1].status == COOP_OWNER_ST_PAUSED);
            while (T + 10 < quiet_from + COOP_OWNER_QUIET_MS) {
                run(10);
                assert(P[2].e.m[1].seq == last && P[2].e.m[1].status == COOP_OWNER_ST_PAUSED);
            }
            assert(P[2].e.stats.replays >= replays + 3);
            run(2600);   // past the window, and one list cadence more
            assert(P[2].e.m[1].status == 0);
        }
    }
    puts("PASS owner: a resumed list counter goes on above the last list taken (never back), so the peer takes the first list at once; without it the lists are replays for the quiet window");
}

static void test_owners_answer(void) {
    // the answer to a list: what this game owns of what the member listed, at most once a second, and again after the member changes area
    world(2);
    list(1, 1, 0), list(1, 2, 0), list(1, 3, 0);
    run(900);
    keep_net = 1;
    nnet = 0;
    const uint64_t k[] = {1, 2, 4};
    sent_owners = 0;
    assert(present_msg(1, 2, 101, AREA, 0, k, 3) == COOP_OWNER_APPLIED);
    assert(sent_owners == 1);                                                                           // objects 1 and 2 are owned here; 4 is unknown to this game
    CoopOwnerOwners w;
    int found = 0;
    for (int i = 0; i < nnet; i++) {
        if (coop_owner_type(net[i].bytes, net[i].n) != COOP_OWNER_OWNERS) continue;
        assert(coop_owner_owners_parse(net[i].bytes, net[i].n, &w) && w.n == 2 && w.e[0].epoch == 1);
        found++;
    }
    assert(found == 1);
    assert(present_msg(1, 2, 102, AREA, 0, k, 3) == COOP_OWNER_APPLIED && sent_owners == 1);            // within the second: not again
    T += COOP_OWNER_OWNERS_MS;
    assert(present_msg(1, 2, 103, AREA, 0, k, 3) == COOP_OWNER_APPLIED && sent_owners == 2);
    assert(present_msg(1, 2, 104, AREA2, 0, k, 3) == COOP_OWNER_APPLIED);                               // it moved away and comes back
    assert(present_msg(1, 2, 105, AREA, 0, k, 3) == COOP_OWNER_APPLIED && sent_owners == 3);
    // OWNERS from the member is a claim for each entry, with the same precedence: a lower epoch from a higher number loses
    world(3);
    CoopOwnerOwners ow;
    uint8_t b[COOP_OWNER_OWNERS_HEAD + 40];
    memset(&ow, 0, sizeof ow);
    ow.area = AREA, ow.n = 2, ow.e[0].id = oid(1), ow.e[0].epoch = 3, ow.e[1].id = oid(2), ow.e[1].epoch = 1;
    size_t n = coop_owner_owners_pack(b, sizeof b, &ow);
    assert(coop_owner_receive(&P[2].e, 3, b, n, T) == COOP_OWNER_APPLIED && owner_of(2, 1) == 3 && epoch_of(2, 1) == 3 && owner_of(2, 2) == 3);
    assert(coop_owner_receive(&P[2].e, 1, b, n, T) == COOP_OWNER_APPLIED && owner_of(2, 1) == 1 && owner_of(2, 2) == 1);   // the same epochs: the lower member wins both
    assert(coop_owner_receive(&P[2].e, 3, b, n, T) == COOP_OWNER_IGNORED && owner_of(2, 1) == 1 && owner_of(2, 2) == 1);   // and the loser's list again changes nothing
    puts("PASS owner: the owners are told to a newcomer once a second at most; OWNERS is a claim per entry");
}

// ---- bounds

static void test_bounds(void) {
    world(4);
    const int me = 4;
    // a member can have 96 objects listed; no more, however it lists them
    uint64_t keys[COOP_OWNER_PRESENT_MAX];
    uint32_t seq = 1;
    for (unsigned msg = 0; msg < 4; msg++) {
        for (unsigned i = 0; i < 48; i++) keys[i] = 1000 + msg * 48 + i;
        assert(present_msg(me, 1, seq++, AREA, 0, keys, 48) == COOP_OWNER_APPLIED);
    }
    unsigned listed = 0;
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++) listed += P[me].e.o[i].used && P[me].e.o[i].listed_ms[1];
    assert(listed == COOP_OWNER_LIST_CAP && P[me].e.stats.full >= 96);
    // refreshing what is already listed is always possible
    for (unsigned i = 0; i < 48; i++) keys[i] = 1000 + i;
    assert(present_msg(me, 1, seq++, AREA, 0, keys, 48) == COOP_OWNER_APPLIED && rec_id(me, oid(1000))->listed_ms[1] == T);
    // three members fill the table (96 + 96 + 64); one more is refused, the table does not grow, and a forgotten slot is reusable
    for (unsigned msg = 0; msg < 2; msg++) {
        for (unsigned i = 0; i < 48; i++) keys[i] = 20000u + msg * 48 + i;
        assert(present_msg(me, 2, 1 + msg, AREA, 0, keys, 48) == COOP_OWNER_APPLIED);
    }
    for (unsigned i = 0; i < 48; i++) keys[i] = 30000u + i;
    assert(present_msg(me, 3, 1, AREA, 0, keys, 48) == COOP_OWNER_APPLIED);
    assert(present_msg(me, 3, 2, AREA, 0, keys, 16) == COOP_OWNER_APPLIED);                          // (the same 16 again: refreshed)
    for (unsigned i = 0; i < 16; i++) keys[i] = 31000u + i;
    assert(present_msg(me, 3, 3, AREA, 0, keys, 16) == COOP_OWNER_APPLIED);
    unsigned used = 0;
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++) used += P[me].e.o[i].used;
    assert(used == COOP_OWNER_OBJECTS);
    const unsigned full = P[me].e.stats.full;
    for (unsigned i = 0; i < 20; i++) keys[i] = 32000u + i;
    assert(present_msg(me, 3, 4, AREA, 0, keys, 20) == COOP_OWNER_APPLIED && P[me].e.stats.full >= full + 20);
    CoopObjectId extra = oid(50000);
    assert(!coop_owner_list(&P[me].e, extra, 0, T));                                                   // this game's own walk: the table is full
    used = 0;
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++) used += P[me].e.o[i].used;
    assert(used == COOP_OWNER_OBJECTS);
    coop_owner_forget(&P[me].e, oid(31000));
    assert(coop_owner_list(&P[me].e, extra, 0, T) == 1 && !coop_owner_list(&P[me].e, oid(50001), 0, T));
    assert(!coop_owner_list(&P[me].e, oid(0), 0, T) && !coop_owner_list(&P[me].e, oid(5), 16, T));       // no key, a flag that does not exist
    // objects that nobody lists any more are garbage: the table empties as the listings run out
    T += COOP_OWNER_LIST_TTL_MS + 1;
    coop_owner_tick(&P[me].e, T);
    used = 0;
    for (unsigned i = 0; i < COOP_OWNER_OBJECTS; i++) used += P[me].e.o[i].used;
    assert(used == 0);
    puts("PASS owner: 96 listings per member, 256 objects, no growth; garbage makes room");
}

static void test_epoch_never_wraps(void) {
    world(2);
    list(1, 1, 0);
    assert(claim_msg(1, 2, AREA, oid(1), 1u << 30, COOP_CLAIM_ELECTED) == COOP_OWNER_APPLIED && epoch_of(1, 1) == 1u << 30);
    run(COOP_OWNER_SILENT_MS + 3000);                                                             // the owner is silent, but there is no epoch above
    assert(owner_of(1, 1) == 0 && epoch_of(1, 1) == 1u << 30 && !P[1].e.stats.claims[COOP_CLAIM_SILENT] && !P[1].e.stats.claims[COOP_CLAIM_ELECTED]);
    uint8_t b[COOP_OWNER_CTL_BYTES];                                                              // an epoch one above the limit, patched into a valid claim
    ctl(b, COOP_OWNER_CLAIM, AREA, oid(1), 1u << 30, COOP_CLAIM_ELECTED);
    b[26] = 1, b[27] = b[28] = 0, b[29] = 0x40;                                                    // little endian: (1 << 30) + 1
    assert(coop_owner_receive(&P[1].e, 2, b, sizeof b, T) == COOP_OWNER_REFUSED && epoch_of(1, 1) == 1u << 30);
    puts("PASS owner: an exhausted epoch never wraps");
}

static void test_area_lead(void) {
    world(3);
    run(300);                                                                                     // the lists with the areas have gone round
    assert(coop_owner_area_lead(&P[1].e, AREA, 0) == 3 && coop_owner_area_lead(&P[1].e, AREA, 3) == 2 && coop_owner_area_lead(&P[2].e, AREA, 0) == 3);
    assert(coop_owner_area_lead(&P[1].e, AREA, 2) == 3 && coop_owner_area_lead(&P[1].e, AREA2, 0) == 0 && !coop_owner_area_lead(&P[1].e, 0, 0));
    assert(coop_owner_area_members(&P[1].e, AREA) == (1u << 2 | 1u << 3) && coop_owner_area_members(&P[1].e, AREA2) == 0);
    coop_owner_self(&P[3].e, AREA, COOP_OWNER_ST_DOWNED, T);                                       // a downed lead leads no more
    run(300);
    assert(coop_owner_area_lead(&P[1].e, AREA, 0) == 2);
    coop_owner_self(&P[3].e, AREA2, 0, T);
    run(300);
    assert(coop_owner_area_members(&P[1].e, AREA) == 1u << 2 && coop_owner_area_members(&P[1].e, AREA2) == 1u << 3);
    puts("PASS owner: the area's lead is the lowest session among accepted, fit members in it");
}

// ---- the members that list an object (round 3: a boss's life counts them, whoever is in the area)

static uint32_t listers_of(int peer, uint64_t key) { return coop_owner_listers(&P[peer].e, idk(key)); }

static void test_listers(void) {
    world(4);
    assert(listers_of(1, 1) == 0 && coop_owner_listers(&P[1].e, oid(0)) == 0);                      // an object nobody lists, an id that is no id
    list(1, 1, COOP_OBJ_BOSS), list(2, 1, COOP_OBJ_BOSS | COOP_OBJ_UNREADY);
    run(400);                                                                                     // the lists have gone round
    for (int i = 1; i <= 4; i++) assert(listers_of(i, 1) == (1u << 1 | 1u << 2));                   // this game's own listing counts, and a copy that is not ready counts too
    for (int i = 1; i <= 4; i++) assert(coop_owner_ready_listers(&P[i].e, idk(1)) == 1u << 1);       // the ones that are ready: not the copy that lists it UNREADY
    list(2, 1, COOP_OBJ_BOSS);                                                                    // it says ready
    run(400);
    for (int i = 1; i <= 4; i++) assert(coop_owner_ready_listers(&P[i].e, idk(1)) == (1u << 1 | 1u << 2) && coop_owner_ready_listers(&P[i].e, idk(2)) == 0);
    list(2, 1, COOP_OBJ_BOSS | COOP_OBJ_UNREADY);
    run(400);
    list(3, 1, 0), list(4, 2, 0);
    run(400);
    for (int i = 1; i <= 4; i++) assert(listers_of(i, 1) == (1u << 1 | 1u << 2 | 1u << 3) && listers_of(i, 2) == 1u << 4);   // each object has its own
    list(2, 5, 0);                                                                                // the key 5 placed is not the key 5 a member made
    run(300);
    assert(listers_of(1, 5) == 1u << 2 && coop_owner_listers(&P[1].e, made(SESS[1], 5)) == 0);
    // a member that is not fit does not count (loading, paused, dead, downed) and counts again when it is
    const unsigned states[4] = {COOP_OWNER_ST_LOADING, COOP_OWNER_ST_PAUSED, COOP_OWNER_ST_DEAD, COOP_OWNER_ST_DOWNED};
    for (int s = 0; s < 4; s++) {
        coop_owner_self(&P[3].e, AREA, states[s], T);
        run(400);
        for (int i = 1; i <= 4; i++) assert(listers_of(i, 1) == (1u << 1 | 1u << 2));
        coop_owner_self(&P[3].e, AREA, 0, T);
        run(400);
        for (int i = 1; i <= 4; i++) assert(listers_of(i, 1) == (1u << 1 | 1u << 2 | 1u << 3));
    }
    // a member that leaves for another area takes its listings with it
    coop_owner_self(&P[4].e, AREA2, 0, T);
    run(400);
    assert(listers_of(1, 2) == 0 && listers_of(1, 1) == (1u << 1 | 1u << 2 | 1u << 3));
    // a member whose lists stop naming the object is a lister for as long as its last list lasts (6 s), then no more
    unlist(3, 1);
    run(3000);
    assert(listers_of(1, 1) == (1u << 1 | 1u << 2 | 1u << 3) && listers_of(3, 1) == (1u << 1 | 1u << 2));
    run(4000);
    assert(listers_of(1, 1) == (1u << 1 | 1u << 2) && listers_of(2, 1) == (1u << 1 | 1u << 2));
    // this game's own listing lasts COOP_OWNER_SELF_TTL_MS after its walk's last list
    P[1].lists &= ~(1ull << 1);
    run(COOP_OWNER_SELF_TTL_MS - 300);
    assert(listers_of(1, 1) == (1u << 1 | 1u << 2));
    run(600);
    assert(listers_of(1, 1) == 1u << 2);
    // consent taken back: the member's listings are gone, and with no area of its own this game knows no object
    roster_for(1, 1u << 3 | 1u << 4);
    assert(listers_of(1, 1) == 0 && listers_of(1, 5) == 0);
    list(1, 1, 0);
    run(300);
    coop_owner_self(&P[1].e, 0, 0, T);
    assert(listers_of(1, 1) == 0);
    puts("PASS owner: the members that list an object are the fit ones that are heard within a listing's lifetime, this game and an unready copy included, each object its own");
}

// ---- the members that COUNT in a fight (a boss's life percentage): a member that went silent keeps counting for a grace; one that is away, or says it is not fit, does not

enum { COUNT_GRACE_MS = 15000 };
static uint32_t counted_of(int peer, uint64_t key) { return coop_owner_counted(&P[peer].e, idk(key), COUNT_GRACE_MS); }

static void test_counted(void) {
    const uint32_t all = 1u << 1 | 1u << 2 | 1u << 3, without2 = 1u << 1 | 1u << 3;
    world(4);
    assert(counted_of(1, 1) == 0 && coop_owner_counted(&P[1].e, oid(0), COUNT_GRACE_MS) == 0);      // an object nobody lists, an id that is no id
    list(1, 1, COOP_OBJ_BOSS), list(2, 1, COOP_OBJ_BOSS | COOP_OBJ_UNREADY), list(3, 1, COOP_OBJ_BOSS);
    run(400);
    for (int i = 1; i <= 4; i++) assert(counted_of(i, 1) == all && listers_of(i, 1) == all);          // everyone heard: the same set (an unready copy counts)
    // game 2 stalls: after a list's lifetime it is no lister (the election's question), but it went silent and has not gone: it counts until the grace is over
    const uint64_t last = rec(1, 1)->listed_ms[2];
    P[2].frozen = 1;
    run_to(last + COOP_OWNER_LIST_TTL_MS + 500);
    assert(listers_of(1, 1) == without2 && counted_of(1, 1) == all);
    assert(coop_owner_counted(&P[1].e, idk(1), 1000) == without2);                                     // a grace shorter than a list's lifetime adds nobody
    run_to(last + COUNT_GRACE_MS - 100);
    assert(listers_of(1, 1) == without2 && counted_of(1, 1) == all);
    run_to(last + COUNT_GRACE_MS + 100);
    assert(counted_of(1, 1) == without2 && counted_of(3, 1) == without2);
    P[2].frozen = 0;                                                                                  // it runs again: heard again, counted and a lister
    run(400);
    assert(counted_of(1, 1) == all && listers_of(1, 1) == all);
    // a silent member that comes back saying it is not fit stops counting at once, and counts again when it says it is fit
    P[2].frozen = 1;
    run(8000);
    assert(counted_of(1, 1) == all);
    coop_owner_self(&P[2].e, AREA, COOP_OWNER_ST_PAUSED, T);
    P[2].frozen = 0;
    run(300);
    assert(counted_of(1, 1) == without2);
    coop_owner_self(&P[2].e, AREA, 0, T);
    run(300);
    assert(counted_of(1, 1) == all);
    // ... and one that said it is not fit and then went silent does not count: its last word stands
    coop_owner_self(&P[2].e, AREA, COOP_OWNER_ST_PAUSED, T);
    run(400);
    P[2].frozen = 1;
    run(8000);
    assert(counted_of(1, 1) == without2);
    coop_owner_self(&P[2].e, AREA, 0, T);
    P[2].frozen = 0;
    run(400);
    assert(counted_of(1, 1) == all);
    // ... or in another area (its list names it: the listings of the area it left are gone), or that left the room
    P[2].frozen = 1;
    run(8000);
    assert(counted_of(1, 1) == all);
    coop_owner_self(&P[2].e, AREA2, 0, T);
    P[2].frozen = 0;
    run(300);
    assert(counted_of(1, 1) == without2);
    coop_owner_self(&P[2].e, AREA, 0, T);
    run(400);
    assert(counted_of(1, 1) == all);
    P[2].frozen = 1;
    run(8000);
    assert(counted_of(1, 1) == all);
    roster_for(1, 1u << 3 | 1u << 4);                                                                 // consent taken back: nothing of it is kept
    assert(counted_of(1, 1) == without2 && listers_of(1, 1) == without2);
    roster_for(1, 1u << 2 | 1u << 3 | 1u << 4);
    assert(counted_of(1, 1) == without2);                                                             // (and it is no one again until it is heard)
    P[2].frozen = 0;
    run(400);
    assert(counted_of(1, 1) == all);
    // a member whose lists go on without the object is not silent: its listing lapses with a list's lifetime after its last list that named it, no later (member 3 owns
    // the object and would say so by a release, so it is the unready copy of member 2 that stops naming it)
    const uint64_t named = rec(1, 1)->listed_ms[2];
    unlist(2, 1);
    run_to(named + COOP_OWNER_LIST_TTL_MS - 500);
    assert(counted_of(1, 1) == all);
    run_to(named + COOP_OWNER_LIST_TTL_MS + 500);
    assert(counted_of(1, 1) == without2 && listers_of(1, 1) == without2);
    // this game's own listing is its own: no grace, it lasts as long as its walk lists it and COOP_OWNER_SELF_TTL_MS after
    P[1].lists &= ~(1ull << 1);
    run(COOP_OWNER_SELF_TTL_MS + 500);
    assert(counted_of(1, 1) == 1u << 3);                                                              // (the others still hear its lists name the object for a while: the list says what its engine still holds)
    puts("PASS owner: the members that count in a fight are the listers and the members that went silent, until the grace is over; one that left, changed area or says it is not fit, and one whose lists go on without the object, does not");
}

// ---- random worlds

static unsigned shadow_epoch[MAXP + 1][KEYS];
static int shadow_live[MAXP + 1][KEYS];

static void check_monotone(void) {
    for (int i = 1; i <= NP; i++) {
        int seen[KEYS] = {0};
        for (unsigned s = 0; s < COOP_OWNER_OBJECTS; s++) {
            const CoopOwnerObject *b = &P[i].e.o[s];
            if (!b->used || b->area != P[i].e.m[i].area || b->id.key >= KEYS) continue;
            const unsigned k = (unsigned)b->id.key;
            if (shadow_live[i][k]) assert(b->epoch >= shadow_epoch[i][k]);   // a kept epoch never goes down while the record lives
            shadow_live[i][k] = seen[k] = 1, shadow_epoch[i][k] = b->epoch;
            assert(!(b->owner == i && b->epoch == 0));
        }
        for (int k = 1; k < KEYS; k++)
            if (!seen[k]) shadow_live[i][k] = 0;
    }
}

static struct { unsigned elected, silent, handover, timeout, made, reasserts, stale, replays, asks, declines, lost; } cover;

static void random_world(unsigned seed) {
    rng = 0x9E3779B97F4A7C15ull ^ ((uint64_t)seed * 0xD1B54A32D192ED03ull);
    world(3);
    memset(shadow_live, 0, sizeof shadow_live);
    for (int i = 1; i <= 3; i++) P[i].ask_auto = seed % 6 != 0;   // (in every sixth world nobody answers: the asks time out)
    float mine[4][7], theirs[4][7];   // how far each game's Link and the owner's are from object k: steady for a while, then another place
    for (int p = 1; p <= 3; p++)
        for (int k = 1; k < 7; k++) mine[p][k] = (float)(rnd() % 40), theirs[p][k] = (float)(rnd() % 100);
    const unsigned chaos_ms = 24000;
    const int calm = seed % 3 == 0;   // every third world has steady lists, fits and links but a lossy network: the hand-overs happen there
    loss_pct = rnd() % 40, dup_pct = rnd() % 30, jitter_ms = rnd() % 300;
    for (unsigned t = 0; t < chaos_ms; t += 10) {
        step(10, 10);
        check_monotone();
        if (rnd() % (calm ? 50 : 4) == 0) {   // the actor walks change what they list
            const int p = 1 + (int)(rnd() % 3);
            const unsigned k = 1 + rnd() % 6;
            const unsigned r = rnd() % 8;
            if (r < 3) list(p, k, !calm && r == 0 ? COOP_OBJ_FIGHTING : !calm && r == 1 ? COOP_OBJ_TARGETING : 0);
            else if (r < 6) unlist(p, k);
            else if (r == 6) list(p, MADE_FROM + rnd() % 3, 0);
            else if (p == 1 && coop_owner_made(&P[1].e, idk(MADE_FROM + 3 + rnd() % 3), 0, T)) list(1, MADE_FROM + 3, 0);
        }
        if (!calm && rnd() % 60 == 0) {   // loading, paused, dead, downed, or fit again
            const int p = 1 + (int)(rnd() % 3);
            const unsigned status = rnd() % 5 ? 0 : 1u << (rnd() % 4);
            coop_owner_self(&P[p].e, AREA, status, T);
        }
        if (!calm && rnd() % 400 == 0) {   // an area change drops the walk, then lists again
            const int p = 1 + (int)(rnd() % 3);
            coop_owner_self(&P[p].e, AREA2, 0, T);
            P[p].lists = 0;
            coop_owner_self(&P[p].e, AREA, 0, T);
            memset(shadow_live[p], 0, sizeof shadow_live[p]);   // (a new area is a new table: epochs start again)
        }
        if (!calm && rnd() % 200 == 0) P[1 + rnd() % 3].up ^= 1;
        if (!calm && rnd() % 150 == 0) P[1 + rnd() % 3].mute ^= 1;
        if (!calm && rnd() % 120 == 0) {
            const int a = 1 + (int)(rnd() % 3), b = 1 + (int)(rnd() % 3);
            if (a != b) cut[a][b] ^= 1;
        }
        if (!calm && rnd() % 300 == 0) {   // consent taken back and given again
            const int p = 1 + (int)(rnd() % 3);
            roster_for(p, 0);
            roster_for(p, 14);
        }
        for (int p = 1; p <= 3; p++)
            for (int k = 1; k < 7; k++) {
                if (rnd() % 400 == 0) mine[p][k] = (float)(rnd() % 40), theirs[p][k] = (float)(rnd() % 100);
                if (P[p].up && t % 50 == 0) coop_owner_hint(&P[p].e, idk((uint64_t)k), mine[p][k], theirs[p][k], T);
            }
    }
    // it heals: no loss, every game up and fit and in the area, every list steady
    loss_pct = dup_pct = 0, jitter_ms = 20;
    memset(cut, 0, sizeof cut);
    for (int p = 1; p <= 3; p++) {
        P[p].up = 1, P[p].mute = 0;
        roster_for(p, 14);
        coop_owner_self(&P[p].e, AREA, 0, T);
    }
    for (unsigned t = 0; t < 30000; t += 10) {
        step(10, 10);
        check_monotone();
    }
    for (int k = 1; k < KEYS; k++) {
        int listers = 0, owner = 0;
        uint32_t epoch = 0;
        for (int p = 1; p <= 3; p++) {
            const int lists = (int)(P[p].lists >> k & 1);
            if (!lists) {
                assert(owner_of(p, (uint64_t)k) != p);   // a game that does not list it does not own it
                continue;
            }
            listers++;
            const int o = owner_of(p, (uint64_t)k);
            assert(o >= 1 && o <= 3);                      // an object somebody lists has an owner
            if (!owner) owner = o, epoch = epoch_of(p, (uint64_t)k);
            assert(o == owner && epoch_of(p, (uint64_t)k) == epoch);   // and every lister agrees on who and at which epoch
        }
        if (listers) assert(P[owner].lists >> k & 1);      // who lists it
    }
    for (int p = 1; p <= 3; p++) {
        const CoopOwnerStats *s = &P[p].e.stats;
        cover.elected += s->claims[COOP_CLAIM_ELECTED], cover.silent += s->claims[COOP_CLAIM_SILENT], cover.handover += s->claims[COOP_CLAIM_HANDOVER];
        cover.timeout += s->claims[COOP_CLAIM_ASK_TIMEOUT], cover.made += s->claims[COOP_CLAIM_MADE], cover.reasserts += s->reasserts;
        cover.stale += s->stale, cover.replays += s->replays, cover.asks += s->asks, cover.declines += s->declines;
        cover.lost += count_ev(&P[p], COOP_OWNER_EV_LOST);
    }
}

static void test_random(void) {
    memset(&cover, 0, sizeof cover);
    for (unsigned seed = 1; seed <= 100; seed++) random_world(seed);
    // the random worlds must have used what they are there to test, or they prove nothing
    assert(cover.elected >= 200 && cover.silent >= 20 && cover.handover >= 20 && cover.timeout >= 5 && cover.made >= 20);
    assert(cover.reasserts >= 20 && cover.stale >= 100 && cover.replays >= 20 && cover.asks >= 50 && cover.lost >= 50);
    printf("PASS owner: 100 random three-game worlds with loss, repeats, reordering, cuts, pauses, area changes and consent flicker agree once they heal "
           "(elected %u, silent %u, hand-overs %u, ask timeouts %u, made %u, reasserted %u, stale %u, replayed %u, asked %u, declined %u, lost %u)\n",
           cover.elected, cover.silent, cover.handover, cover.timeout, cover.made, cover.reasserts, cover.stale, cover.replays, cover.asks, cover.declines, cover.lost);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_numbers();
    test_codecs();
    test_first_lister();
    test_newcomer_learns_owner();
    test_lowest_session_and_stagger();
    test_simultaneous_claims();
    test_ends_of_ownership();
    test_release_is_heard();
    test_session_change();
    test_claim_precedence();
    test_other_areas();
    test_made_objects();
    test_stale_claimer_is_told();
    test_silence();
    test_grace_pauses();
    test_grace_counts_from_the_last_word();
    test_grace_ends();
    test_grace_does_not_delay_a_leave();
    test_recall();
    test_floor_told_to_the_owner();
    test_floor_dropped_owner();
    test_floor_two_claims_one_release();
    test_floor_forgotten_record();
    test_distance_rule();
    test_cooldown_and_fights();
    test_chase();
    test_handover_flow();
    test_ask_timeout_and_refusals();
    test_forged_handover_messages();
    test_present_counters();
    test_present_counter_resume();
    test_owners_answer();
    test_bounds();
    test_epoch_never_wraps();
    test_area_lead();
    test_listers();
    test_counted();
    test_random();
    return 0;
}
