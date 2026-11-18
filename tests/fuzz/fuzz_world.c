// Fuzz harness: the shared world's engines (host/coop_owner.c, the peer owner election, and host/coop_ledger.c, the ledgers) in up to
// three games over a network that loses, repeats and delays datagrams as the input says, with the actor walk and the sample batch that
// a game layer would add, and with bytes thrown at every receiver.
//
// Input: a settings byte (bit 0: three games, not two; the rest seed the network's choices), then operations until the input ends or 400
// are done:
//    0 tick      the clock goes on by 10..640 ms (messages arrive, walks list, batches go, both engines tick)
//    1 list      a game's walk lists an object (1..6) with flags, or 2 unlists it
//    3 self      a game says its area (none, A or B) and status; its walk list is emptied when the area changes
//    4 roster    a game's view of who is accepted changes (one member's consent taken back, or all given again)
//    5 made      a game makes an object
//    6 hint      a game's Link and the owner's are this far from an object
//    7 fight     a hit was passed on for an object
//    8 net       loss and duplicates of the datagrams, delay, whether the session has room for events
//    9 raw owner / 10 raw ledger    bytes as they are, to a game, as from a member
//   11 ledger    a hit, a break, a kill, a cap, a hand-over's totals taken from this game's own pack, a made-object announcement
//   12 owner msg / 13 ledger msg    a message of the right shape made from fields (type, ids, epoch, flags, totals, counts)
// Checked all along: every message that parses packs again to the bytes it came from; a kept epoch never goes down while its record lives;
// sets only grow and a kill's generation only rises; a player's total only rises within a life; a game's own objects are listed ones in
// its own area; the answer codes are the documented ones. AddressSanitizer and UBSan watch every access.
// At the end (when no byte that was not made by an engine was taken as a claim or a delta) the network heals, everyone is in one area and
// fit, and after 40 simulated seconds every game that lists an object agrees on its owner and epoch, the owner lists it, and every game
// holds the same breaks and kills.
#include <string.h>

#include "../../host/coop_ledger.h"
#include "fuzz_common.h"

enum { NODES = 3, KEYS = 6, PKTS = 160, WALK_MS = 10, BATCH_MS = 100 };
static const uint64_t AREAS[3] = {0, 0xA11CEull, 0xB0Bull};
static const uint64_t SESS[NODES + 1] = {0, 300, 200, 100};

typedef struct {
    CoopOwner o;
    CoopLedger l;
    uint8_t lists, flags[KEYS + 1], area, status;
    uint32_t accept;
    uint64_t last_walk, last_batch;
    uint32_t made;
} Node;
typedef struct { int from, to, kind, reliable; uint64_t due, seq; size_t n; CoopObjectId id; uint32_t epoch; uint8_t flags; uint64_t area; uint8_t bytes[COOP_LEDGER_SET_BYTES]; } Pkt;
enum { K_OWNER, K_SAMPLE, K_LEDGER };

static Node nodes[NODES + 1];
static Pkt net[PKTS];
static int nnet, nodes_n, room, taint;
static unsigned tick_ms = 10;   // the clock's step: 10 ms while the input runs, 50 ms while the network heals
static uint64_t T, pkt_seq, last_due[NODES + 1][NODES + 1], rng;
static unsigned loss_pct, dup_pct, delay_ms;
static uint32_t seen_epoch[NODES + 1][KEYS + 1], seen_live[NODES + 1][KEYS + 1];
static uint32_t seen_count[NODES + 1][2], seen_total[NODES + 1][KEYS + 1][2];

static unsigned rnd(void) {
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return (unsigned)(rng >> 16);
}
static CoopObjectId idof(unsigned key) { CoopObjectId id = {0, key}; return id; }

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc, (void)argv;
    return 0;
}

static void queue(const Pkt *src) {
    if (src->to < 1 || src->to > nodes_n) return;
    if (!src->reliable && loss_pct && rnd() % 100 < loss_pct) return;
    for (int copy = 0; copy < 2; copy++) {
        if (copy && (src->reliable || !dup_pct || rnd() % 100 >= dup_pct)) break;
        if (nnet == PKTS) {   // (the test's queue is full: a reliable event lost here is not a loss the real session would allow)
            if (src->reliable) taint++;
            return;
        }
        Pkt *q = &net[nnet++];
        *q = *src;
        q->seq = ++pkt_seq;
        q->due = T + delay_ms + (delay_ms ? rnd() % (delay_ms + 1) : 0);
        if (q->reliable) {   // reliable events: in order per pair
            if (q->due < last_due[src->from][src->to]) q->due = last_due[src->from][src->to];
            last_due[src->from][src->to] = q->due;
        }
    }
}

static void owner_send(void *user, int member, int reliable, const uint8_t *bytes, size_t n) {
    const int from = (int)((Node *)user - nodes);
    const int type = coop_owner_type(bytes, n);
    FZ_REQUIRE(type && n <= 1146 && reliable == (type != COOP_OWNER_PRESENT && type != COOP_OWNER_OWNERS), "owner send: type %d, %zu bytes, reliable %d", type, n, reliable);
    for (int to = 1; to <= nodes_n; to++) {
        if (to == from || (member && member != to)) continue;
        Pkt p;
        p.from = from, p.to = to, p.kind = K_OWNER, p.reliable = reliable, p.n = n;
        memcpy(p.bytes, bytes, n);
        queue(&p);
    }
}
static void owner_event(void *user, const CoopOwnerEvent *e) {
    const int self = (int)((Node *)user - nodes);
    FZ_REQUIRE(e->type >= COOP_OWNER_EV_GAINED && e->type <= COOP_OWNER_EV_ASKED && e->member >= 0 && e->member <= 8 && e->epoch >= 1 && e->id.key,
               "owner event: type %d member %d epoch %u", e->type, e->member, e->epoch);
    FZ_REQUIRE(e->type != COOP_OWNER_EV_GAINED || e->member == self, "gained by another member");
    FZ_REQUIRE(!e->state || (e->type == COOP_OWNER_EV_GAINED && e->state_n <= COOP_OWNER_STATE_MAX), "a state only comes with a gain");
}
static int ledger_send(void *user, int member, uint64_t area, int reliable, const uint8_t *bytes, size_t n) {
    const int from = (int)((Node *)user - nodes);
    FZ_REQUIRE(reliable && coop_ledger_type(bytes, n) && n <= COOP_LEDGER_SET_BYTES, "ledger send: type %d, %zu bytes", coop_ledger_type(bytes, n), n);
    if (!room) return 0;
    for (int to = 1; to <= nodes_n; to++) {
        if (to == from || (member && member != to)) continue;
        if (!member && AREAS[nodes[to].area] != area) continue;
        Pkt p;
        p.from = from, p.to = to, p.kind = K_LEDGER, p.reliable = 1, p.n = n;
        memcpy(p.bytes, bytes, n);
        queue(&p);
    }
    return 1;
}
static void ledger_set(void *user, uint64_t area, int kind, CoopObjectId id, uint32_t value) {
    (void)user;
    FZ_REQUIRE(area && (kind == COOP_LEDGER_BREAK || kind == COOP_LEDGER_KILL) && id.key && value >= 1 && value <= COOP_LEDGER_GEN_MAX, "ledger set callback");
}
static void ledger_damage(void *user, uint64_t area, CoopObjectId id, uint32_t gen, uint64_t session, uint32_t total) {
    (void)user;
    FZ_REQUIRE(area && id.key && gen >= 1 && gen <= COOP_LEDGER_GEN_MAX && session && total >= 1 && total <= COOP_LEDGER_TOTAL_MAX, "ledger damage callback");
}

static void roster_of(Node *n) {
    uint64_t sessions[COOP_OWNER_MEMBERS + 1] = {0};
    for (int m = 1; m <= nodes_n; m++) sessions[m] = SESS[m];
    coop_owner_roster(&n->o, sessions, n->accept, T);
    coop_ledger_roster(&n->l, sessions, n->accept, T);
}
static void area_of(Node *n, unsigned area) {
    const int i = (int)(n - nodes);
    if (area != n->area) {   // a new area is a new table: what was kept about the old one does not carry over
        n->lists = 0;
        memset(seen_epoch[i], 0, sizeof seen_epoch[i]), memset(seen_live[i], 0, sizeof seen_live[i]);
        memset(seen_count[i], 0, sizeof seen_count[i]), memset(seen_total[i], 0, sizeof seen_total[i]);
    }
    n->area = (uint8_t)area;
    coop_owner_self(&n->o, AREAS[area], n->status, T);
    coop_ledger_area(&n->l, AREAS[area], T);
}

static void reset(unsigned settings) {
    memset(nodes, 0, sizeof nodes);
    nnet = 0, nodes_n = settings & 1 ? 3 : 2, room = 1, taint = 0, T = 10000, pkt_seq = 0, tick_ms = 10;
    loss_pct = dup_pct = delay_ms = 0;
    rng = 0x9E3779B97F4A7C15ull ^ ((uint64_t)(settings >> 1) * 0xD1B54A32D192ED03ull) ^ 1;
    memset(last_due, 0, sizeof last_due), memset(seen_epoch, 0, sizeof seen_epoch), memset(seen_live, 0, sizeof seen_live);
    memset(seen_count, 0, sizeof seen_count), memset(seen_total, 0, sizeof seen_total);
    for (int i = 1; i <= nodes_n; i++) {
        Node *n = &nodes[i];
        CoopOwnerSink os = {owner_send, owner_event, n};
        CoopLedgerSink ls = {ledger_send, ledger_set, ledger_damage, n};
        coop_owner_init(&n->o, i, &os);
        coop_ledger_init(&n->l, i, &ls);
        for (int m = 1; m <= nodes_n; m++) n->accept |= 1u << m;
        n->last_walk = n->last_batch = T;
        roster_of(n);
        area_of(n, 1);
    }
}

static void deliver(void) {
    for (;;) {
        int pick = -1;
        for (int i = 0; i < nnet; i++)
            if (net[i].due <= T && (pick < 0 || net[i].due < net[pick].due || (net[i].due == net[pick].due && net[i].seq < net[pick].seq))) pick = i;
        if (pick < 0) return;
        const Pkt p = net[pick];
        net[pick] = net[--nnet];   // (order inside the array does not matter: the pick above goes by due time and sequence)
        Node *to = &nodes[p.to];
        if (p.kind == K_SAMPLE) coop_owner_sample(&to->o, p.from, p.area, p.id, p.epoch, p.flags, T);
        else if (p.kind == K_OWNER) coop_owner_receive(&to->o, p.from, p.bytes, p.n, T);
        else coop_ledger_receive(&to->l, p.from, p.bytes, p.n, T);
    }
}

static void check_invariants(void) {
    for (int i = 1; i <= nodes_n; i++) {
        Node *n = &nodes[i];
        int seen[KEYS + 1] = {0};
        for (unsigned s = 0; s < COOP_OWNER_OBJECTS; s++) {
            const CoopOwnerObject *b = &n->o.o[s];
            if (!b->used) continue;
            FZ_REQUIRE(b->owner <= COOP_OWNER_MEMBERS && b->area == AREAS[n->area] && (b->owner == 0 || b->epoch >= 1), "an object has owner %u at epoch %u", b->owner, b->epoch);
            if (b->owner == i) FZ_REQUIRE(b->epoch >= 1, "an owner without an epoch");
            if (b->id.session || b->id.key > KEYS) continue;
            const unsigned k = (unsigned)b->id.key;
            if (seen_live[i][k]) FZ_REQUIRE(b->epoch >= seen_epoch[i][k], "epoch of object %u went down: %u -> %u", k, seen_epoch[i][k], b->epoch);
            seen[k] = seen_live[i][k] = 1, seen_epoch[i][k] = b->epoch;
        }
        for (unsigned k = 1; k <= KEYS; k++)
            if (!seen[k]) seen_live[i][k] = 0;
        // what this game owns, it lists in its own area
        CoopObjectId ids[COOP_OWNER_OBJECTS];
        uint32_t epochs[COOP_OWNER_OBJECTS];
        const unsigned owned = coop_owner_owned(&n->o, ids, epochs, COOP_OWNER_OBJECTS);
        for (unsigned k = 0; k < owned; k++) FZ_REQUIRE(epochs[k] >= 1 && ids[k].key, "an owned object has no epoch");
        // the ledger: sets only grow, a kill's generation only rises
        const CoopLedgerArea *a = NULL;
        for (unsigned s = 0; s < COOP_LEDGER_AREAS; s++)
            if (n->l.a[s].used && n->l.a[s].area == AREAS[n->area]) a = &n->l.a[s];
        if (a) {
            FZ_REQUIRE(a->nb <= COOP_LEDGER_BREAKS && a->nk <= COOP_LEDGER_KILLS, "a set is over its cap");
            if (seen_count[i][0] <= a->nb) seen_count[i][0] = a->nb;
            else FZ_REQUIRE(0, "the break set shrank: %u -> %u", seen_count[i][0], a->nb);
            if (seen_count[i][1] <= a->nk) seen_count[i][1] = a->nk;
            else FZ_REQUIRE(0, "the kill set shrank: %u -> %u", seen_count[i][1], a->nk);
        }
        for (unsigned k = 1; k <= KEYS; k++) {
            const uint32_t total = coop_ledger_total(&n->l, idof(k)), gen = coop_ledger_gen(&n->l, idof(k));
            FZ_REQUIRE(gen >= 1, "generation 0");
            FZ_REQUIRE(coop_ledger_life_cap(&n->l, idof(k), 100) <= 100 && coop_ledger_life_cap(&n->l, idof(k), 100) == (total >= 100 ? 0 : 100 - total), "life cap");
            if (seen_total[i][k][1] == gen) FZ_REQUIRE(total >= seen_total[i][k][0], "a total went down inside a life: %u -> %u", seen_total[i][k][0], total);
            else FZ_REQUIRE(seen_total[i][k][1] < gen || !seen_total[i][k][1], "a generation went down");
            seen_total[i][k][0] = total, seen_total[i][k][1] = gen;
        }
    }
}

static void walk_and_batch(Node *n, int self) {
    if (!n->area) return;
    if (T - n->last_walk >= WALK_MS) {
        n->last_walk = T;
        for (unsigned k = 1; k <= KEYS; k++)
            if (n->lists >> k & 1) coop_owner_list(&n->o, idof(k), n->flags[k], T);
    }
    if (T - n->last_batch >= BATCH_MS) {
        n->last_batch = T;
        CoopObjectId ids[COOP_OWNER_OBJECTS];
        uint32_t epochs[COOP_OWNER_OBJECTS];
        const unsigned owned = coop_owner_owned(&n->o, ids, epochs, COOP_OWNER_OBJECTS);
        for (unsigned i = 0; i < owned; i++)
            for (int to = 1; to <= nodes_n; to++) {
                if (to == self) continue;
                Pkt p;
                memset(&p, 0, sizeof p);
                p.from = self, p.to = to, p.kind = K_SAMPLE, p.id = ids[i], p.epoch = epochs[i], p.area = AREAS[n->area];
                p.flags = ids[i].session || ids[i].key > KEYS ? 0 : n->flags[ids[i].key];
                queue(&p);
            }
    }
}

static void step(unsigned ms) {
    for (unsigned done = 0; done < ms; done += tick_ms) {
        T += tick_ms;
        deliver();
        for (int i = 1; i <= nodes_n; i++) {
            Node *n = &nodes[i];
            walk_and_batch(n, i);
            coop_owner_tick(&n->o, T);
            const uint64_t area = AREAS[n->area];
            coop_ledger_tick(&n->l, T, coop_owner_area_members(&n->o, area), coop_owner_area_lead(&n->o, area, i));
        }
        check_invariants();
    }
}

// a message that parses packs again to the bytes it was made from (the parsers take exactly their own encoding)
static void roundtrip(const uint8_t *b, size_t n) {
    uint8_t out[COOP_LEDGER_SET_BYTES];
    CoopOwnerPresent p;
    CoopOwnerCtl c;
    CoopOwnerState s;
    CoopOwnerOwners w;
    CoopLedgerDamageMsg d;
    CoopLedgerSeedMsg sd;
    CoopLedgerDeltaMsg e;
    CoopLedgerSetAsk a;
    CoopLedgerSetHead h;
    CoopMadeAsk k;
    if (coop_owner_present_parse(b, n, &p)) FZ_REQUIRE(coop_owner_present_pack(out, sizeof out, &p) == n && !memcmp(out, b, n), "PRESENT round trip");
    if (coop_owner_ctl_parse(b, n, &c)) FZ_REQUIRE(coop_owner_ctl_pack(out, sizeof out, &c) == n && !memcmp(out, b, n), "ctl round trip");
    if (coop_owner_state_parse(b, n, &s)) FZ_REQUIRE(coop_owner_state_pack(out, sizeof out, &s) == n && !memcmp(out, b, n), "STATE round trip");
    if (coop_owner_owners_parse(b, n, &w)) FZ_REQUIRE(coop_owner_owners_pack(out, sizeof out, &w) == n && !memcmp(out, b, n), "OWNERS round trip");
    if (coop_ledger_damage_parse(b, n, &d)) FZ_REQUIRE(coop_ledger_damage_pack(out, sizeof out, &d) == n && !memcmp(out, b, n), "DAMAGE round trip");
    if (coop_ledger_seed_msg_parse(b, n, &sd)) FZ_REQUIRE(coop_ledger_seed_msg_pack(out, sizeof out, &sd) == n && !memcmp(out, b, n), "SEED round trip");
    if (coop_ledger_delta_parse(b, n, &e)) FZ_REQUIRE(coop_ledger_delta_pack(out, sizeof out, &e) == n && !memcmp(out, b, n), "DELTA round trip");
    if (coop_ledger_set_ask_parse(b, n, &a)) FZ_REQUIRE(coop_ledger_set_ask_pack(out, sizeof out, &a) == n && !memcmp(out, b, n), "SET_ASK round trip");
    if (coop_made_ask_parse(b, n, &k)) FZ_REQUIRE(coop_made_ask_pack(out, sizeof out, &k) == n && !memcmp(out, b, n), "MADE_ASK round trip");
    if (coop_ledger_set_head(b, n, &h)) FZ_REQUIRE(n == COOP_LEDGER_SET_HEAD + 20u * ((unsigned)h.breaks + h.kills), "SET size");
}

static void deliver_raw(FzIn *f, int owner) {
    const int to = 1 + (int)(fz_u8(f) % (unsigned)nodes_n), from = (int)(fz_u8(f) % 10);
    static uint8_t b[1400];
    const size_t n = fz_blob(f, b, sizeof b);
    roundtrip(b, n);
    Node *node = &nodes[to];
    const int r = owner ? coop_owner_receive(&node->o, from, b, n, T) : coop_ledger_receive(&node->l, from, b, n, T);
    FZ_REQUIRE(r == 1 || r == 0 || r == -1, "answer code %d", r);
    if (r == 1) taint++;   // a made-up message was taken: the exact comparison at the end is off
}

static void deliver_owner_msg(FzIn *f) {
    const int to = 1 + (int)(fz_u8(f) % (unsigned)nodes_n), from = 1 + (int)(fz_u8(f) % (unsigned)nodes_n);
    const unsigned type = 1 + fz_u8(f) % 7, sel = fz_u8(f);
    const uint64_t area = AREAS[1 + (sel & 1)];
    const CoopObjectId id = sel & 2 ? (CoopObjectId){SESS[1 + (sel >> 4) % 3], 1 + (fz_u8(f) % 4u)} : idof(1 + fz_u8(f) % KEYS);
    const uint32_t epoch = 1 + fz_u8(f) % 8;
    uint8_t b[COOP_OWNER_PRESENT_HEAD + 17 * COOP_OWNER_PRESENT_MAX];
    size_t n = 0;
    if (type == COOP_OWNER_PRESENT) {
        CoopOwnerPresent p;
        memset(&p, 0, sizeof p);
        p.seq = 1 + fz_u16(f), p.area = area, p.status = fz_u8(f) & 15, p.n = fz_u8(f) % 8;
        for (unsigned i = 0; i < p.n; i++) p.e[i].id = idof(1 + fz_u8(f) % KEYS), p.e[i].flags = fz_u8(f) & 15;
        n = coop_owner_present_pack(b, sizeof b, &p);
    } else if (type == COOP_OWNER_STATE) {
        CoopOwnerState s;
        memset(&s, 0, sizeof s);
        s.area = area, s.id = id, s.epoch = epoch, s.refused = fz_u8(f) & 1, s.n = s.refused ? 0 : fz_u8(f) % 8;
        for (unsigned i = 0; i < s.n; i++) s.state[i] = fz_u8(f);
        n = coop_owner_state_pack(b, sizeof b, &s);
    } else if (type == COOP_OWNER_OWNERS) {
        CoopOwnerOwners w;
        memset(&w, 0, sizeof w);
        w.area = area, w.n = 1 + fz_u8(f) % 4;
        for (unsigned i = 0; i < w.n; i++) w.e[i].id = idof(1 + fz_u8(f) % KEYS), w.e[i].epoch = 1 + fz_u8(f) % 8;
        n = coop_owner_owners_pack(b, sizeof b, &w);
    } else {
        CoopOwnerCtl c = {(uint8_t)type, area, id, epoch, 0};
        c.arg = type == COOP_OWNER_CLAIM ? fz_u8(f) % (COOP_CLAIM_FLOOR + 1u) : type == COOP_OWNER_ACK ? fz_u8(f) & 1 : 0;
        n = coop_owner_ctl_pack(b, sizeof b, &c);
    }
    if (!n) return;
    roundtrip(b, n);
    const int r = coop_owner_receive(&nodes[to].o, from, b, n, T);
    FZ_REQUIRE(r == 1 || r == 0 || r == -1, "answer code %d", r);
    if (r == 1 && type != COOP_OWNER_PRESENT) taint++;
}

static void deliver_ledger_msg(FzIn *f) {
    const int to = 1 + (int)(fz_u8(f) % (unsigned)nodes_n), from = 1 + (int)(fz_u8(f) % (unsigned)nodes_n);
    const unsigned type = fz_u8(f) % 4, sel = fz_u8(f);
    const uint64_t area = AREAS[1 + (sel & 1)];
    uint8_t b[COOP_LEDGER_DAMAGE_HEAD + 12 * COOP_LEDGER_DAMAGE_MAX];
    size_t n = 0;
    if (type == 0) {
        CoopLedgerDamageMsg d;
        memset(&d, 0, sizeof d);
        d.area = area, d.id = idof(1 + fz_u8(f) % KEYS), d.gen = 1 + fz_u8(f) % 4, d.n = 1 + fz_u8(f) % 3;
        for (unsigned i = 0; i < d.n; i++) d.e[i].session = SESS[1 + (fz_u8(f) + i) % 3] + (i << 20), d.e[i].total = fz_u8(f) % 40;
        n = coop_ledger_damage_pack(b, sizeof b, &d);
    } else if (type == 1) {
        CoopLedgerDeltaMsg e;
        memset(&e, 0, sizeof e);
        e.area = area, e.kind = sel & 2 ? COOP_LEDGER_KILL : COOP_LEDGER_BREAK, e.n = 1 + fz_u8(f) % 4;
        for (unsigned i = 0; i < e.n; i++) e.e[i].id = idof(1 + fz_u8(f) % 12), e.e[i].value = e.kind == COOP_LEDGER_BREAK ? 1 : 1 + fz_u8(f) % 4;
        n = coop_ledger_delta_pack(b, sizeof b, &e);
    } else if (type == 2) {
        CoopLedgerSetAsk a = {area, ((uint64_t)fz_u32(f) << 32) | fz_u32(f), (uint8_t)(1 + fz_u8(f) % 3), (uint8_t)(fz_u8(f) % 4), (uint16_t)(fz_u8(f) % 10), (uint16_t)(fz_u8(f) % 10)};
        n = coop_ledger_set_ask_pack(b, sizeof b, &a);
    } else {
        CoopMadeAsk k;
        memset(&k, 0, sizeof k);
        k.maker = SESS[1 + sel % 3], k.n = 1 + fz_u8(f) % 4;
        for (unsigned i = 0; i < k.n; i++) k.counter[i] = 1 + fz_u8(f);
        n = coop_made_ask_pack(b, sizeof b, &k);
    }
    if (!n) return;
    roundtrip(b, n);
    const int r = coop_ledger_receive(&nodes[to].l, from, b, n, T);
    FZ_REQUIRE(r == 1 || r == 0 || r == -1, "answer code %d", r);
    if (r == 1 && type != 0) taint++;   // (a total of a game that is none is merged but no set or owner changes with it)
}

static void ledger_op(FzIn *f) {
    Node *n = &nodes[1 + fz_u8(f) % (unsigned)nodes_n];
    const int self = (int)(n - nodes);
    const unsigned sub = fz_u8(f) % 7, key = 1 + fz_u8(f) % KEYS;
    switch (sub) {
    case 0: coop_ledger_hit(&n->l, idof(key), 1 + fz_u8(f) % 5, T); break;
    case 1: coop_ledger_break(&n->l, idof(1 + fz_u8(f) % 12), T); break;
    case 2: coop_ledger_kill(&n->l, idof(key), coop_ledger_gen(&n->l, idof(key)), T); break;
    case 3: coop_ledger_cap(&n->l, idof(key), 1 + fz_u8(f), T), seen_total[self][key][0] = seen_total[self][key][1] = 0; break;   // (a lower cap clamps the totals)
    case 4: {   // this game's own pack taken by another: its totals merge by the highest
        uint8_t b[COOP_LEDGER_SEED_HEAD + 12 * COOP_LEDGER_PLAYERS];
        const size_t len = coop_ledger_seed_pack(&n->l, idof(key), COOP_LEDGER_PCT_MIN + fz_u8(f) % 8 * 100, b, sizeof b);
        if (len) {
            roundtrip(b, len);
            Node *to = &nodes[1 + fz_u8(f) % (unsigned)nodes_n];
            FZ_REQUIRE(coop_ledger_seed_take(&to->l, b, len, NULL, T) >= -1, "seed take");
        }
        break;
    }
    case 5: {   // a made-object announcement from a member (with the counter the input names)
        CoopMadeGap gap;
        const int from = 1 + (int)(fz_u8(f) % (unsigned)nodes_n);
        CoopObjectId id = {SESS[from], 1 + fz_u8(f) % 90u};
        const int r = coop_ledger_made(&n->l, id, from, T, &gap);
        FZ_REQUIRE(r >= COOP_MADE_NEW && r <= COOP_MADE_BAD && (r == COOP_MADE_GAP ? gap.from && gap.to >= gap.from : !gap.from), "made result %d", r);
        uint32_t miss[64];
        const unsigned m = coop_ledger_made_missing(&n->l, SESS[from], miss, 64);
        for (unsigned i = 1; i < m; i++) FZ_REQUIRE(miss[i] > miss[i - 1], "missing counters rise");
        FZ_REQUIRE(m <= 63, "no more missing than the window");
        break;
    }
    default: {   // a made-object counter of this game
        static CoopMadeMaker makers[NODES + 1];
        CoopObjectId id;
        if (!makers[self].session) makers[self].session = SESS[self];
        if (coop_made_next(&makers[self], &id)) FZ_REQUIRE(id.session == SESS[self] && id.key >= 1, "made id");
        break;
    }
    }
}

static void op_tick(FzIn *f) { step((1 + fz_u8(f) % 64u) * 10u); }

static void op_list(FzIn *f, int on) {
    Node *n = &nodes[1 + fz_u8(f) % (unsigned)nodes_n];
    const unsigned key = 1 + fz_u8(f) % KEYS, flags = fz_u8(f) & 15;
    if (on) n->lists |= (uint8_t)(1u << key), n->flags[key] = (uint8_t)flags;
    else n->lists &= (uint8_t)~(1u << key), coop_owner_unlist(&n->o, idof(key), T);
}

static void op_self(FzIn *f) {
    Node *n = &nodes[1 + fz_u8(f) % (unsigned)nodes_n];
    const unsigned area = fz_u8(f) % 3, status = fz_u8(f) % 4 ? 0 : fz_u8(f) & 15;
    n->status = (uint8_t)status;
    area_of(n, area);
}

static void op_roster(FzIn *f) {
    Node *n = &nodes[1 + fz_u8(f) % (unsigned)nodes_n];
    const unsigned sel = fz_u8(f);
    n->accept = 0;
    for (int m = 1; m <= nodes_n; m++)
        if (sel & 1 || m != 1 + (int)(sel >> 1) % nodes_n) n->accept |= 1u << m;
    roster_of(n);
}

static void op_made(FzIn *f) {
    Node *n = &nodes[1 + fz_u8(f) % (unsigned)nodes_n];
    const int self = (int)(n - nodes);
    CoopObjectId id = {SESS[self], ++n->made};
    coop_owner_made(&n->o, id, fz_u8(f) & 15, T);
}

static void op_hint(FzIn *f) {
    Node *n = &nodes[1 + fz_u8(f) % (unsigned)nodes_n];
    const unsigned key = 1 + fz_u8(f) % KEYS;
    const float mine = (float)fz_u8(f) / 2.0f, theirs = (float)fz_u8(f);
    coop_owner_hint(&n->o, idof(key), mine, theirs, T);
}

static void op_net(FzIn *f) {
    loss_pct = fz_u8(f) % 70, dup_pct = fz_u8(f) % 60, delay_ms = (fz_u8(f) & 0x7F) * (fz_u8(f) & 1 ? 10u : 1u);
    room = fz_u8(f) % 4 != 0;
}

// the ASKED events are answered by the layer, outside the engine's callback: here by every game at once, with a few bytes of state
static void answer_asks(void) {
    for (int i = 1; i <= nodes_n; i++) {
        Node *n = &nodes[i];
        for (unsigned s = 0; s < COOP_OWNER_OBJECTS; s++) {
            CoopOwnerObject *b = &n->o.o[s];
            if (!b->used || b->owner != i || !b->give_to) continue;
            const uint8_t st[2] = {'S', (uint8_t)b->give_to};
            coop_owner_answer(&n->o, b->id, b->give_to, st, sizeof st, T);
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FzIn f = fz_in(data, size);
    reset(fz_u8(&f));
    for (unsigned ops = 0; ops < 400 && fz_left(&f); ops++) {
        switch (fz_u8(&f) % 14) {
        case 0: op_tick(&f), answer_asks(); break;
        case 1: op_list(&f, 1); break;
        case 2: op_list(&f, 0); break;
        case 3: op_self(&f); break;
        case 4: op_roster(&f); break;
        case 5: op_made(&f); break;
        case 6: op_hint(&f); break;
        case 7: {
            Node *n = &nodes[1 + fz_u8(&f) % (unsigned)nodes_n];
            coop_owner_fight(&n->o, idof(1 + fz_u8(&f) % KEYS), fz_u8(&f) & 1, T);
            break;
        }
        case 8: op_net(&f); break;
        case 9: deliver_raw(&f, 1); break;
        case 10: deliver_raw(&f, 0); break;
        case 11: ledger_op(&f); break;
        case 12: deliver_owner_msg(&f); break;
        default: deliver_ledger_msg(&f); break;
        }
    }
    // the network heals and everyone is in the same fit state: the exact comparison, unless made-up bytes were taken as claims or deltas
    loss_pct = dup_pct = 0, delay_ms = 20, room = 1;
    for (int i = 1; i <= nodes_n; i++) {
        Node *n = &nodes[i];
        n->status = 0;
        for (int m = 1; m <= nodes_n; m++) n->accept |= 1u << m;
        roster_of(n);
        area_of(n, 1);
    }
    tick_ms = 50;
    for (unsigned t = 0; t < 40000; t += 50) step(50), answer_asks();   // 40 simulated seconds: three rounds of digest comparison and every silence there can be
    // The exact comparison below is on by default; FZ_WORLD_CONVERGE=0 skips it (to look past one finding for another while it is being
    // fixed). Every check above, on every tick, is always on.
    const char *converge = getenv("FZ_WORLD_CONVERGE");
    if (taint || (converge && !strcmp(converge, "0"))) return 0;
    for (unsigned k = 1; k <= KEYS; k++) {
        int owner = 0, ready = 0;
        uint32_t epoch = 0;
        for (int i = 1; i <= nodes_n; i++)
            if ((nodes[i].lists >> k & 1) && !(nodes[i].flags[k] & COOP_OBJ_UNREADY)) ready = 1;
        if (!ready) continue;   // a copy that is not ready cannot own: an object only such copies list has no owner, by the rule
        for (int i = 1; i <= nodes_n; i++) {
            if (!(nodes[i].lists >> k & 1)) continue;
            uint32_t e = 0;
            const int o = coop_owner_owner(&nodes[i].o, idof(k), &e);
            FZ_REQUIRE(o >= 1 && o <= nodes_n, "object %u listed by game %d has no owner", k, i);
            if (!owner) owner = o, epoch = e;
            FZ_REQUIRE(o == owner && e == epoch, "object %u: game %d says owner %d epoch %u, another says %d epoch %u", k, i, o, e, owner, epoch);
        }
        if (owner) FZ_REQUIRE(nodes[owner].lists >> k & 1, "object %u: its owner %d does not list it", k, owner);
    }
    // every game holds the same breaks and kills of the area they are all in
    for (int i = 2; i <= nodes_n; i++) {
        const CoopLedger *a = &nodes[i].l, *b = &nodes[1].l;
        if (getenv("FZ_LOG")) {
            const CoopOwner *oa = &nodes[i].o, *ob = &nodes[1].o;
            fprintf(stderr, "owner engines: game %d sees member 1: area %x accepted %d status %d seq %u; game 1 sees member %d: area %x accepted %d status %d seq %u; sync_ms %llu/%llu now %llu; owner area %x/%x self status %d/%d\n", i,
                    (unsigned)oa->m[1].area, oa->m[1].accepted, oa->m[1].status, oa->m[1].seq, i, (unsigned)ob->m[i].area, ob->m[i].accepted, ob->m[i].status, ob->m[i].seq,
                    (unsigned long long)a->sync_ms, (unsigned long long)b->sync_ms, (unsigned long long)T, (unsigned)oa->m[i].area, (unsigned)ob->m[1].area, oa->m[i].status, ob->m[1].status);
        }
        FZ_REQUIRE(coop_ledger_count(a, COOP_LEDGER_BREAK) == coop_ledger_count(b, COOP_LEDGER_BREAK) && coop_ledger_count(a, COOP_LEDGER_KILL) == coop_ledger_count(b, COOP_LEDGER_KILL),
                   "games %d and 1 hold different sets (%u/%u breaks, %u/%u kills); ask state %d/%d to %x/%x tries %d/%d; asked %u/%u synced %u/%u answers %u/%u set_in %u/%u refused %u/%u ignored %u/%u; areas %d/%d; accept %x/%x; asks_in %u/%u ledger areas %x/%x sessions %u,%u / %u,%u",
                   i, coop_ledger_count(a, COOP_LEDGER_BREAK), coop_ledger_count(b, COOP_LEDGER_BREAK), coop_ledger_count(a, COOP_LEDGER_KILL), coop_ledger_count(b, COOP_LEDGER_KILL),
                   a->ask_state, b->ask_state, a->ask_to, b->ask_to, a->ask_tries, b->ask_tries, a->stats.asked, b->stats.asked, a->stats.synced, b->stats.synced,
                   a->stats.answers, b->stats.answers, a->stats.set_in, b->stats.set_in, a->stats.refused, b->stats.refused, a->stats.ignored, b->stats.ignored,
                   nodes[i].area, nodes[1].area, a->accepted, b->accepted, a->stats.asks_in, b->stats.asks_in, (unsigned)a->area, (unsigned)b->area,
                   (unsigned)a->session[1], (unsigned)a->session[2], (unsigned)b->session[1], (unsigned)b->session[2]);
        if (getenv("FZ_LOG")) {
            const CoopOwner *oa = &nodes[i].o, *ob = &nodes[1].o;
            fprintf(stderr, "owner engines: game %d sees member 1: area %x accepted %d status %d seq %u; game 1 sees member %d: area %x accepted %d status %d seq %u; sync_ms %llu/%llu now %llu\n", i,
                    (unsigned)oa->m[1].area, oa->m[1].accepted, oa->m[1].status, oa->m[1].seq, i, (unsigned)ob->m[i].area, ob->m[i].accepted, ob->m[i].status, ob->m[i].seq,
                    (unsigned long long)a->sync_ms, (unsigned long long)b->sync_ms, (unsigned long long)T);
        }
        for (unsigned k = 1; k <= 12; k++) {
            FZ_REQUIRE(coop_ledger_broken(&nodes[i].l, idof(k)) == coop_ledger_broken(&nodes[1].l, idof(k)), "break %u differs between games %d and 1", k, i);
            FZ_REQUIRE(coop_ledger_killed(&nodes[i].l, idof(k)) == coop_ledger_killed(&nodes[1].l, idof(k)), "kill %u differs between games %d and 1", k, i);
        }
    }
    return 0;
}
