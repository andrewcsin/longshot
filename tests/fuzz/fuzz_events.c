// Fuzz harness: co-op's reliable events (host/coop.c: coop_sess_send_event, the EVENT and EVENT_ACK messages, the sender's slots
// and retries, the receiver's assembly) between two sessions, A and B, joined through a network that loses, repeats, delays and
// replays datagrams as the input says, with and without a direct pair (the fake library of fuzz_ice.h finds one).
//
// The model is what docs/coop.md promises: an event that was queued is delivered to the other session's handler whole, once, in
// the order it was queued, once the network lets datagrams through; a datagram sent again, delayed, replayed or changed does not
// deliver anything twice or anything that was not sent. After the operations the harness lets the network work without loss for
// 20 seconds and then compares what each handler was given with what the other queued, and requires that no event is still
// waiting at its sender. An operation that changes who is who (consent taken back, a member's session changed, a message made
// up in a member's name) switches the exact comparison off; the safety checks of the fixture stay on (a handler is given only
// events from members bound for the kind, whole, with rising ids).
//
// Input: a settings byte (the sessions' coop_direct, the fake library's pairs), a seed, then operations until the input ends or
// 128 are done:
//   0 send     a session queues an event (kind, size, content that carries a counter) for the other session or for everyone
//   1 run      the clock goes on by some milliseconds
//   2 net      loss, repeats and delay of the fake relay and the pairs (the roster heartbeat stays)
//   3 replay   a datagram that went between the sessions, again, through the relay or a pair, a bit changed or not
//   4 perturb  consent taken back and given again, or a roster that lists a member with another session (the exact model is off)
//   5 forge    an event part made right and sealed in the other session's name (the exact model is off)
#include "fuzz_sess.h"

enum { MAX_SENT = 200 };
typedef struct { uint8_t kind; size_t len; uint64_t hash; } Expect;
static Expect expect[NODES][MAX_SENT];   // what session i queued for the other one, in order
static unsigned nexpect[NODES], checked[NODES];
static uint32_t event_counter;
static const uint8_t HONEST_KINDS[] = {0xF0, 0xF1, COOP_K_CHAT, COOP_K_HIT, 0xF2};
static uint32_t forge_counter = 1000;

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc, (void)argv;
    return 0;
}

static Node *other_of(Node *n) { return n == &nodes[0] ? &nodes[1] : &nodes[0]; }

static void op_send(FzIn *f) {
    Node *from = &nodes[fz_u8(f) & 1];
    uint8_t sel = fz_u8(f);
    uint8_t kind = HONEST_KINDS[(sel >> 1) % sizeof HONEST_KINDS];
    size_t n = sel & 0x80 ? (size_t)fz_u16(f) % (COOP_EVENT_MAX + 1) : (size_t)(fz_u8(f) % 6) * 500;   // empty, whole parts, odd sizes
    if (n == 3 * 1024 && fz_u8(f) & 1) n = 3 * 1024 + 1;
    static uint8_t buf[COOP_EVENT_MAX + 8];
    uint32_t id = ++event_counter;
    uint8_t pattern = fz_u8(f);
    for (size_t i = 0; i < n; i++) buf[i] = (uint8_t)(pattern ^ (uint8_t)(i * 31) ^ (uint8_t)(i >> 8));
    if (n >= 4) memcpy(buf, &id, 4);   // (every event is different)
    int member = sel & 1 ? COOP_DST_ALL : 0;
    int r = coop_sess_send_event(from->s, member, kind, buf, n);
    FZ_NOTE("session %d queues an event of kind %u, %zu bytes, for %d: %d", from->id, kind, n, member, r);
    if (r != COOP_EVENT_QUEUED) return;
    int dir = (int)(from - nodes);
    FZ_REQUIRE(nexpect[dir] < MAX_SENT, "the model holds %d events", MAX_SENT);
    expect[dir][nexpect[dir]++] = (Expect){kind, n, hash_bytes(buf, n)};
}

static void op_net(FzIn *f) {
    uint8_t a = fz_u8(f), b = fz_u8(f), c = fz_u8(f);
    drop_pct = a % 70, dup_pct = b % 60, delay_ms = (unsigned)(c & 0x7F) * (c & 0x80 ? 10u : 1u);
    ice_auto = fz_u8(f) & 1;
}

static void op_replay(FzIn *f) {
    Node *to = &nodes[fz_u8(f) & 1];
    uint8_t sel = fz_u8(f);
    unsigned k = fz_u8(f) % 16;
    if (!recent_n[k]) return;
    uint8_t d[COOP_MAX_DGRAM];
    size_t n = recent_n[k];
    memcpy(d, recent[k], n);
    if (sel & 1) d[fz_u16(f) % n] ^= (uint8_t)(1u << (sel >> 1 & 7));
    if (sel & 0x80) {
        struct CoopIce *a = agent_of(to);
        if (a) a->sink.data(a->sink.user, a->tag, d, n);
    } else {
        fz_udp_push(to->s->sock, RELAY_IP, RELAY_PORT, d, n);
    }
}

static void op_perturb(FzIn *f) {
    model_taint++;
    Node *n = &nodes[fz_u8(f) & 1];
    uint8_t sel = fz_u8(f);
    if (sel & 1) {   // the other member taken back and given again
        set_consent(n, 0, 0, 0);
        fixture_run_ms(sel >> 1 & 15);
        set_consent(n, 1u << other_of(n)->id, 1u << other_of(n)->id, 1u << other_of(n)->id);
    } else {         // a roster that lists the other member under another session, then the right one again
        CoopRoster r = base_roster();
        r.m[other_of(n)->id - 1].session ^= 0x5555;
        uint8_t d[COOP_MAX_DGRAM];
        size_t k = roster_datagram(d, sizeof d, n->id, ++roster_seq, &r);
        if (k) fz_udp_push(n->s->sock, RELAY_IP, RELAY_PORT, d, k);
        fixture_run_ms(sel >> 1 & 15);
        if (sel & 0x80) {
            r = base_roster();
            k = roster_datagram(d, sizeof d, n->id, ++roster_seq, &r);
            if (k) fz_udp_push(n->s->sock, RELAY_IP, RELAY_PORT, d, k);
        }
    }
}

static void op_forge(FzIn *f) {
    model_taint++;
    Node *to = &nodes[fz_u8(f) & 1];
    uint8_t sel = fz_u8(f);
    static uint8_t bytes[COOP_EVENT_PART + 8];
    size_t have = fz_bytes(f, bytes, sizeof bytes);
    memset(bytes + have, 0xAB, sizeof bytes - have);
    CoopEventPart p = {.recipient_session = to->session, .id = 1u + (fz_u8(f) & 7), .total = (uint16_t)((fz_u8(f) & 7) * 600),
                       .kind = HONEST_KINDS[sel % sizeof HONEST_KINDS], .part = (uint8_t)(fz_u8(f) % 8), .bytes = bytes};
    uint8_t out[COOP_EVENT_HEAD + COOP_EVENT_PART + 32];
    size_t n = coop_event_part_pack(out, sizeof out, &p);
    Node *from = other_of(to);
    if (n) push_sealed(to, (uint8_t)from->id, (uint8_t)to->id, from->session, forge_counter += 1 + (fz_u8(f) & 3), COOP_K_EVENT, out, n, sel >> 4 & 1, 0);
}

// 1 when nothing is on its way: no event waits at a sender, no acknowledgement is due, no datagram is in flight.
static int idle(void) {
    if (nflights) return 0;
    for (int i = 0; i < NODES; i++) {
        const CoopSess *s = nodes[i].s;
        for (int k = 0; k < COOP_EVENT_SLOTS; k++)
            if (s->event_out[k].id) return 0;
        for (int id = 1; id <= COOP_MAX_MEMBERS; id++)
            if (s->event_in[id].dirty) return 0;
    }
    return 1;
}

// What each handler was given since the last look against what the other session queued, in order.
static void compare(void) {
    for (int dir = 0; dir < NODES; dir++) {
        Node *to = other_of(&nodes[dir]);
        if (model_taint) {
            checked[dir] = to->ngot;
            continue;
        }
        for (; checked[dir] < to->ngot; checked[dir]++) {
            const Got *g = &to->got[checked[dir]];
            FZ_REQUIRE(checked[dir] < nexpect[dir], "session %d's handler was given event %u of kind %u that the other session never queued", to->id, checked[dir], g->kind);
            const Expect *e = &expect[dir][checked[dir]];
            FZ_REQUIRE(g->kind == e->kind && g->len == e->len && g->hash == e->hash,
                       "event %u to session %d: kind %u/%u, %zu/%zu bytes, hash %s", checked[dir], to->id, g->kind, e->kind, g->len, e->len, g->hash == e->hash ? "same" : "different");
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FzIn f = fz_in(data, size);
    uint8_t cfg = fz_u8(&f);
    uint32_t seed = fz_u32(&f);
    memset(nexpect, 0, sizeof nexpect), memset(checked, 0, sizeof checked);
    event_counter = 0, forge_counter = 1000;
    fixture_reset(cfg % 3, seed);
    ice_auto = cfg >> 2 & 1;
    for (int i = 0; i < NODES; i++) set_consent(&nodes[i], 1u << nodes[1 - i].id, 1u << nodes[1 - i].id, 1u << nodes[1 - i].id);
    for (int ops = 0; ops < 128 && fz_left(&f); ops++) {
        switch (fz_u8(&f) % 6) {
        case 0: op_send(&f); break;
        case 1: {
            uint8_t a = fz_u8(&f);
            fixture_run_ms((uint64_t)a * (fz_u8(&f) & 1 ? 1u : 12u));
            break;
        }
        case 2: op_net(&f); break;
        case 3: op_replay(&f); break;
        case 4: op_perturb(&f); break;
        default: op_forge(&f); break;
        }
        if (!fixture_joined()) {   // a session left (the network was silent for too long): the model ends with it
            model_taint++;
            break;
        }
        check_state();
        compare();
    }
    if (fixture_joined()) {
        // the network works: everything queued arrives
        drop_pct = dup_pct = delay_ms = 0;
        int quiet = 0;
        for (int step = 0; step < 800 && fixture_joined() && quiet < 3; step++) {
            fixture_run_ms(25);
            if (step % 8 == 7) {   // (nothing a harness dropped may keep a session from being joined)
                check_state();
                compare();
                quiet = idle() ? quiet + 1 : 0;
            }
        }
        check_state();
        compare();
        if (!model_taint && fixture_joined()) {
            for (int dir = 0; dir < NODES; dir++) {
                Node *to = other_of(&nodes[dir]);
                FZ_REQUIRE(to->ngot >= nexpect[dir] || to->ngot == GOT, "session %d was given %u of the %u events the other session queued (after 20 s without loss)",
                           to->id, to->ngot, nexpect[dir]);
                FZ_REQUIRE(to->ngot <= nexpect[dir], "session %d was given %u events, the other queued %u", to->id, to->ngot, nexpect[dir]);
                int waiting = 0;
                for (int k = 0; k < COOP_EVENT_SLOTS; k++) waiting += nodes[dir].s->event_out[k].id != 0;
                FZ_REQUIRE(waiting == 0, "session %d still holds %d events nobody is owed after 20 s without loss", nodes[dir].id, waiting);
            }
        }
    }
    for (int i = 0; i < NODES; i++) node_free(&nodes[i]);
    return 0;
}
