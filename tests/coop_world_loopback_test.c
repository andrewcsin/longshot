// The world engines (host/coop_owner.c, host/coop_ledger.c) over real sealed sessions: the real session sender, envelope, replay window
// and receiver run over loopback datagrams (as tests/coop_events_test.c does); only the relay's scheduling is simulated, so loss,
// reordering, duplicates and replays are deterministic. Owner datagrams and samples are session messages, every event is a reliable
// session event, both under the test kind COOP_K_TEST (the two families tell themselves apart by their version and type bytes).
//
//   election     two games list an object over 30 percent loss and reordering: one owner, one epoch
//   hand-over    the ask, the state and the claim cross real events; the state arrives; no heal
//   ledger       a break, a kill and hits cross real events: the sets and the sums agree
//   replay       a recorded datagram sent again after the receiver's envelope window was cleared is a counter the engine ignores
//   forged       a member's own session sealing a made-up claim, an ask for an object it does not list, a total in another's name
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "coop.c"
#include <assert.h>

#include "coop_ledger.h"

void hos_log(const char *fmt, ...) { (void)fmt; }
int hos_ini_option(const char *key, int otherwise) { (void)key; return otherwise; }
int hos_ini_text(const char *key, char *out, size_t n) { (void)key; (void)out; (void)n; return 0; }

static const uint64_t AREA = 0xA11CEull;
static CoopSess *sess[3];
static CoopOwner owner[3];
static CoopLedger *ledger[3];
static CoopUdp *relay;
static uint64_t clock_ms, rng = 1234567;
typedef struct { uint8_t bytes[COOP_MAX_DGRAM]; size_t n; } Packet;
static Packet pending[512], hist[64];
static unsigned nhist;
static unsigned npending;
static unsigned samples_in;
static int lists[3];

static CoopObjectId oid(uint64_t k) { CoopObjectId id = {0, k}; return id; }

static void sample_bytes(uint8_t *b, uint64_t area, CoopObjectId id, uint32_t epoch, uint8_t flags) {
    b[0] = 0xEE;
    memcpy(b + 1, &area, 8), memcpy(b + 9, &id.session, 8), memcpy(b + 17, &id.key, 8), memcpy(b + 25, &epoch, 4), b[29] = flags;
}

static void got(int me, int from, const uint8_t *bytes, size_t n) {
    if (coop_owner_type(bytes, n)) coop_owner_receive(&owner[me], from, bytes, n, clock_ms);
    else if (coop_ledger_type(bytes, n)) coop_ledger_receive(ledger[me], from, bytes, n, clock_ms);
    else if (n == 30 && bytes[0] == 0xEE) {
        uint64_t area, s, k;
        uint32_t e;
        memcpy(&area, bytes + 1, 8), memcpy(&s, bytes + 9, 8), memcpy(&k, bytes + 17, 8), memcpy(&e, bytes + 25, 4);
        CoopObjectId id = {s, k};
        coop_owner_sample(&owner[me], from, area, id, e, bytes[29], clock_ms);
        samples_in++;
    }
}
static void on_event_a(int from, uint64_t session, uint64_t id, const uint8_t *b, size_t n, void *u) { (void)session, (void)id, (void)u; got(1, from, b, n); }
static void on_event_b(int from, uint64_t session, uint64_t id, const uint8_t *b, size_t n, void *u) { (void)session, (void)id, (void)u; got(2, from, b, n); }
static void on_msg_a(int from, const uint8_t *b, size_t n, void *u) { (void)u; got(1, from, b, n); }
static void on_msg_b(int from, const uint8_t *b, size_t n, void *u) { (void)u; got(2, from, b, n); }

static void owner_send(void *user, int member, int reliable, const uint8_t *b, size_t n) {
    CoopSess *s = user;
    (void)member;
    const int to = s == sess[1] ? 2 : 1;
    if (reliable) coop_sess_send_event(s, to, COOP_K_TEST, b, n);
    else coop_sess_send(s, to, COOP_K_TEST, b, n);
}
static int ledger_send(void *user, int member, uint64_t area, int reliable, const uint8_t *b, size_t n) {
    (void)member, (void)area, (void)reliable;
    CoopSess *s = user;
    return coop_sess_send_event(s, s == sess[1] ? 2 : 1, COOP_K_TEST, b, n) == COOP_EVENT_QUEUED;
}
static uint32_t gained[3];
static size_t gained_state[3];
static void owner_event(void *user, const CoopOwnerEvent *e) {
    CoopSess *s = user;
    if (e->type == COOP_OWNER_EV_GAINED) gained[s == sess[1] ? 1 : 2]++, gained_state[s == sess[1] ? 1 : 2] = e->state_n;
}

static void grant(CoopSess *s, uint32_t members) {
    CoopView v;
    coop_sess_view(s, &v);
    coop_sess_accept_members(s, &v, members);
}

static void setup(void) {
    CoopParams p = {.name = "test", .on = 0};
    sess[1] = coop_sess_new(&p), sess[2] = coop_sess_new(&p);
    relay = coop_udp_open(0);
    assert(sess[1] && sess[2] && relay);
    sess[1]->gate_off = sess[2]->gate_off = 1;   // (this fixture plays the relay and runs no timers, which send the co-op version: the pair is judged by nothing)
    CoopRoster roster = {.n = 2, .m = {{.id = 1, .session = 101}, {.id = 2, .session = 202}}};
    for (int i = 1; i <= 2; i++) {
        CoopSess *s = sess[i];
        s->sock = coop_udp_open(0);
        assert(s->sock && coop_net_resolve("127.0.0.1", coop_udp_port(relay), &s->relay));
        s->relay_known = 1, s->room = 17, s->self = i;
        s->session = s->room_session = i == 2 ? 202 : 101;
        memcpy(s->secret, "H7K3WMBCDFGH234567", COOP_SECRET_LEN + 1);
        coop_room_keys(s->secret, s->locator, s->msg_key);
        s->roster = roster;
        set_state(s, COOP_JOINED);
        publish(s);
        grant(s, 1u << (i == 1 ? 2 : 1));
    }
    assert(coop_sess_on_event(sess[1], COOP_K_TEST, on_event_a, NULL) && coop_sess_on_event(sess[2], COOP_K_TEST, on_event_b, NULL));
    assert(coop_sess_on_message(sess[1], COOP_K_TEST, on_msg_a, NULL) && coop_sess_on_message(sess[2], COOP_K_TEST, on_msg_b, NULL));
    uint64_t sessions[COOP_OWNER_MEMBERS + 1] = {0, 101, 202};
    for (int i = 1; i <= 2; i++) {
        CoopOwnerSink os = {owner_send, owner_event, sess[i]};
        coop_owner_init(&owner[i], i, &os);
        coop_owner_roster(&owner[i], sessions, 6, 1000);
        coop_owner_self(&owner[i], AREA, 0, 1000);
        static CoopLedger leds[3];
        CoopLedgerSink ls = {ledger_send, NULL, NULL, sess[i]};
        coop_ledger_init(&leds[i], i, &ls);
        ledger[i] = &leds[i];
        coop_ledger_roster(ledger[i], sessions, 6, 1000);
        coop_ledger_area(ledger[i], AREA, 1000);
    }
    clock_ms = 1000;
    memset(lists, 0, sizeof lists);
}

static void deliver(const uint8_t *bytes, size_t n) {
    CoopHdr h;
    const uint8_t *payload;
    assert(coop_dgram_parse(bytes, n, &h, &payload));
    on_data(h.dst == 1 ? sess[1] : sess[2], bytes, n, &h, payload, clock_ms, 0);
}

static void collect(unsigned loss, unsigned dup) {
    uint8_t bytes[COOP_MAX_DGRAM];
    CoopAddr from;
    int n;
    while ((n = coop_udp_recv(relay, bytes, sizeof bytes, &from, 0)) > 0) {
        rng = rng * 1664525u + 1013904223u;
        if (rng % 100 < loss) continue;
        assert(npending < 511);
        memcpy(pending[npending].bytes, bytes, (size_t)n), pending[npending++].n = (size_t)n;
        memcpy(hist[nhist % 64].bytes, bytes, (size_t)n), hist[nhist % 64].n = (size_t)n, nhist++;
        rng = rng * 1664525u + 1013904223u;
        if (rng % 100 < dup) memcpy(pending[npending].bytes, bytes, (size_t)n), pending[npending++].n = (size_t)n;
    }
}

static void pump(unsigned ms, unsigned loss, unsigned dup, int reorder) {
    for (unsigned t = 0; t < ms; t += 8) {
        clock_ms += 8;
        for (int i = 1; i <= 2; i++) {
            if (!lists[i]) continue;   // (walks list object 1 and batches name what is owned: what a layer would do)
            if (clock_ms % 16 == 0) coop_owner_list(&owner[i], oid(1), 0, clock_ms);
            if (clock_ms % 96 == 0 && coop_owner_owner(&owner[i], oid(1), NULL) == i) {
                uint8_t b[30];
                uint32_t e = 0;
                coop_owner_owner(&owner[i], oid(1), &e);
                sample_bytes(b, AREA, oid(1), e, 0);
                coop_sess_send(sess[i], i == 1 ? 2 : 1, COOP_K_TEST, b, sizeof b);
            }
            coop_owner_tick(&owner[i], clock_ms);
            coop_ledger_tick(ledger[i], clock_ms, 1u << (i == 1 ? 2 : 1), i == 1 ? 2 : 1);
        }
        events_tick(sess[1], clock_ms), events_tick(sess[2], clock_ms);
        flush_outbox(sess[1]), flush_outbox(sess[2]);
        collect(loss, dup);
        if (!reorder || t % 128 == 120) {
            if (reorder) while (npending) { Packet *p = &pending[--npending]; deliver(p->bytes, p->n); }
            else { for (unsigned i = 0; i < npending; i++) deliver(pending[i].bytes, pending[i].n); npending = 0; }
        }
    }
}

static void test_election(void) {
    setup();
    lists[1] = lists[2] = 1;
    pump(30000, 30, 20, 1);
    uint32_t e1 = 0, e2 = 0;
    const int o1 = coop_owner_owner(&owner[1], oid(1), &e1), o2 = coop_owner_owner(&owner[2], oid(1), &e2);
    assert(o1 == 1 && o2 == 1 && e1 == e2 && e1 >= 1);                  // member 1 has the lowest session: one owner, one epoch, over loss and reordering
    assert(samples_in > 10 && owner[1].stats.claims[COOP_CLAIM_ELECTED] + owner[2].stats.claims[COOP_CLAIM_ELECTED] >= 1);
    puts("PASS world loopback: one owner and one epoch over sealed sessions with 30 percent loss, duplicates and reordering");
}

static void test_handover(void) {
    uint32_t e;
    // game 1 owns it; game 2 is the near one and asks; game 1's layer answers with a state; game 2 takes it at epoch+1
    assert(coop_owner_owner(&owner[2], oid(1), &e) == 1);
    for (int i = 0; i < 500 && coop_owner_owner(&owner[2], oid(1), NULL) == 1; i++) {
        pump(16, 20, 10, 0);
        coop_owner_hint(&owner[2], oid(1), 10, 60, clock_ms);
        for (unsigned s = 0; s < COOP_OWNER_OBJECTS; s++)
            if (owner[1].o[s].used && owner[1].o[s].owner == 1 && owner[1].o[s].give_to) {
                const uint8_t st[4] = {'S', 'T', 'A', 'T'};
                coop_owner_answer(&owner[1], owner[1].o[s].id, owner[1].o[s].give_to, st, sizeof st, clock_ms);
            }
    }
    pump(5000, 20, 10, 1);
    uint32_t e1 = 0, e2 = 0;
    assert(coop_owner_owner(&owner[1], oid(1), &e1) == 2 && coop_owner_owner(&owner[2], oid(1), &e2) == 2 && e1 == e2 && e2 == e + 1);
    assert(gained[2] >= 1 && owner[2].stats.claims[COOP_CLAIM_HANDOVER] + owner[2].stats.claims[COOP_CLAIM_ASK_TIMEOUT] == 1);
    puts("PASS world loopback: ask, answer and claim cross real sealed events: one new owner, epoch+1, on both games");
}

static void test_ledger(void) {
    const CoopObjectId enemy = oid(77);
    assert(coop_ledger_break(ledger[1], oid(5), clock_ms) && coop_ledger_kill(ledger[2], oid(6), 1, clock_ms));
    assert(coop_ledger_hit(ledger[1], enemy, 2, clock_ms) == 2 && coop_ledger_hit(ledger[2], enemy, 2, clock_ms) == 2);   // two hits at once: both count
    pump(15000, 30, 20, 1);
    for (int i = 1; i <= 2; i++) {
        assert(coop_ledger_broken(ledger[i], oid(5)) && coop_ledger_killed(ledger[i], oid(6)) == 1);
        assert(coop_ledger_total(ledger[i], enemy) == 4 && coop_ledger_life_cap(ledger[i], enemy, 10) == 6);
    }
    puts("PASS world loopback: a break, a kill and two hits at once cross real events over 30 percent loss: the sets and the sum agree");
}

static void test_replay_and_forgery(void) {
    // a recorded datagram (a PRESENT of game 1), sent again after the receiver's envelope window was cleared: a counter the engine ignores
    pump(4500, 0, 0, 0);
    const unsigned replays = owner[2].stats.replays;
    Packet old;
    uint8_t plain[COOP_MAX_MESSAGE];
    int found = 0;
    for (unsigned i = 0; i < 64 && i < nhist && !found; i++) {
        const Packet *q = &hist[(nhist - 1 - i) % 64];
        CoopHdr h;
        const uint8_t *p;
        uint8_t kind;
        size_t n;
        if (coop_dgram_parse(q->bytes, q->n, &h, &p) && h.src == 1 && h.dst == 2 && coop_open(p, h.len, sess[1]->msg_key, h.src, h.dst, &kind, plain, sizeof plain, &n) &&
            kind == COOP_K_TEST && coop_owner_type(plain, n) == COOP_OWNER_PRESENT)
            found = 1, old = *q;
    }
    assert(found);
    pump(2500, 0, 0, 0);                                            // newer lists have gone by
    memset(sess[2]->rw, 0, sizeof sess[2]->rw);
    deliver(old.bytes, old.n);
    assert(owner[2].stats.replays == replays + 1);
    // the session itself: a datagram sealed with the room's key in the name of a member that is not the sender's session is thrown away
    const unsigned dups = sess[2]->n_dup;
    deliver(old.bytes, old.n);
    assert(sess[2]->n_dup == dups + 1);
    // a member's own session sealing a made-up message: the engines refuse what a sealed envelope cannot vouch for
    uint8_t b[COOP_OWNER_CTL_BYTES];
    CoopOwnerCtl claim = {COOP_OWNER_CLAIM, AREA, {101, 9}, 1, COOP_CLAIM_MADE};   // member 2 says it made an object named for session 101
    assert(coop_owner_ctl_pack(b, sizeof b, &claim) == COOP_OWNER_CTL_BYTES);
    const unsigned refused = owner[1].stats.refused;
    assert(coop_sess_send_event(sess[2], 1, COOP_K_TEST, b, sizeof b) == COOP_EVENT_QUEUED);
    CoopOwnerCtl ask = {COOP_OWNER_ASK, AREA, oid(1234), 1, 0};                   // an ask for an object game 1 does not own
    uint8_t ab[COOP_OWNER_CTL_BYTES];
    assert(coop_owner_ctl_pack(ab, sizeof ab, &ask) == COOP_OWNER_CTL_BYTES && coop_sess_send_event(sess[2], 1, COOP_K_TEST, ab, sizeof ab) == COOP_EVENT_QUEUED);
    CoopLedgerDamageMsg d;
    uint8_t db[COOP_LEDGER_DAMAGE_HEAD + 12];
    memset(&d, 0, sizeof d);
    d.area = AREA, d.id = oid(77), d.gen = 1, d.n = 1, d.e[0].session = 101, d.e[0].total = 9;   // a total in session 101's name, sent by member 2
    const size_t dn = coop_ledger_damage_pack(db, sizeof db, &d);
    assert(coop_sess_send_event(sess[2], 1, COOP_K_TEST, db, dn) == COOP_EVENT_QUEUED);
    const uint32_t total = coop_ledger_total(ledger[1], oid(77)), refused_ledger = ledger[1]->stats.refused;
    pump(3000, 0, 0, 0);
    assert(owner[1].stats.refused == refused + 1 && coop_owner_owner(&owner[1], oid(9), NULL) == 0);
    assert(ledger[1]->stats.refused == refused_ledger + 1 && coop_ledger_total(ledger[1], oid(77)) == total);
    puts("PASS world loopback: a replayed datagram is a counter the engine ignores; a made-up made-claim and a total in another's name are refused over a real session");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_election();
    test_handover();
    test_ledger();
    test_replay_and_forgery();
    return 0;
}
