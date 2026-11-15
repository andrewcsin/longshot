// The fixture of the session harnesses (fuzz_session.c, fuzz_events.c): two real sessions (host/coop.c, which this file includes
// so that its static functions are in reach) in one process, in the same room, joined to a relay that is a few lines of this
// file, and a third member, 3, that nobody runs: the harness plays it, and holds the room's key as any member does.
//
// Nothing here uses a socket, a thread or the real clock: the sessions send through fuzz_net.c's fake UDP socket, which hands
// the datagrams to this file's relay; it forwards each DATA datagram by its destination (dropping, repeating and delaying as
// the input says) into the other session's receive queue; the direct paths (host/coop_path.c, with fuzz_ice.h's fake library)
// carry a datagram from one session's agent to the other's. coop_sess_step runs as the session's thread runs it.
//
// What a harness gets from the fixture besides the sessions: checks on everything a session sends (it is a datagram of the
// format, tagged for the relay, sealed so that its receiver opens it, counters that never repeat for different bytes, a PATH
// message that parses), on what its handlers are given (the sender is a member this player accepted, a reliable event has
// a rising id and is as long as it was sent) and on the state after each operation (roster, windows, event slots).
#pragma once
#include "../../host/coop.c"
#include "fuzz_common.h"
#include "fuzz_ice.h"

enum { NODES = 2, PHANTOM = 3, ROOM_ID = 0x5EED0001, RELAY_PORT = 24680, KINDS = 8, FLIGHTS = 64, GOT = 200 };
static const uint8_t RELAY_IP[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 10, 0, 0, 1};
// the kinds a harness sends and receives as reliable events: two for tests, one that only presence allows, two for the checkpoint
// transfer (its own consent), and one more of each class the session tells apart
static const uint8_t EVENT_KINDS[KINDS] = {0xF0, 0xF1, COOP_K_CHAT, COOP_K_HIT, COOP_K_SAVE_OFFER, COOP_K_SAVE_CONTROL, COOP_K_SAVE_CHUNK, 0xF2};

static uint8_t g_locator[COOP_KEY_LEN], g_msg_key[COOP_MSG_KEY_LEN];

typedef struct { int member; uint64_t session, id; uint8_t kind; size_t len; uint64_t hash; } Got;
typedef struct { struct Node *node; uint8_t kind; } Hook;
typedef struct Node {
    CoopSess *s;
    int id;
    uint64_t session;   // the session the relay knows this member by: the one of the last CONNECT the session sent (every join is a new session)
    Hook hook[KINDS];
    Got got[GOT];
    unsigned ngot, nmsg;
    uint64_t last_id[COOP_MAX_MEMBERS + 1], last_id_session[COOP_MAX_MEMBERS + 1], seen_session[COOP_MAX_MEMBERS + 1];
    uint32_t sent_counter;
    uint8_t sent_last[COOP_MAX_DGRAM];
    size_t sent_last_n;
    uint64_t n_event_given_up_seen;
} Node;
static Node nodes[NODES];
static int direct_mode;   // COOP_DIRECT_*: the sessions' coop_direct

typedef struct { uint8_t bytes[COOP_MAX_DGRAM]; size_t n; int to, direct; uint64_t due; } Flight;
static Flight flights[FLIGHTS];
static unsigned nflights;
static unsigned drop_pct, dup_pct, delay_ms;
static uint64_t net_rng;
static uint8_t recent[16][COOP_MAX_DGRAM];   // the last datagrams that went from one session to the other, for the replays
static size_t recent_n[16];
static unsigned nrecent;
static int ice_auto;      // the fake library finds a pair by itself (candidates, then UP) once both ends have the other's credentials
static int heartbeat;     // the relay lists the room every few seconds as it does
static uint64_t next_heartbeat;
static uint32_t roster_seq;
static unsigned model_taint;   // a perturbation or a made-up message happened: the strict model of the events is off

static uint32_t net_rnd(void) {
    net_rng ^= net_rng >> 12, net_rng ^= net_rng << 25, net_rng ^= net_rng >> 27;
    return (uint32_t)((net_rng * 0x2545F4914F6CDD1Dull) >> 32);
}

static uint64_t hash_bytes(const uint8_t *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

static Node *node_of_sock(const CoopUdp *u) {
    for (int i = 0; i < NODES; i++)
        if (nodes[i].s && nodes[i].s->sock == u) return &nodes[i];
    return NULL;
}
static Node *node_of_paths(const CoopPaths *p) {
    for (int i = 0; i < NODES; i++)
        if (nodes[i].s && nodes[i].s->paths && nodes[i].s->paths == p) return &nodes[i];
    return NULL;
}

// The live agent of session n for its peer (the other session), NULL when it has none.
static struct CoopIce *agent_of(Node *n) {
    int peer = n == &nodes[0] ? nodes[1].id : nodes[0].id;
    for (int k = 0; k < FZ_AGENTS; k++)
        if (fz_agents[k].used && (int)(fz_agents[k].tag & 15) == peer && node_of_paths(fz_agents[k].sink.user) == n) return &fz_agents[k];
    return NULL;
}

// ---- what the sessions send

static void check_sent(Node *from, const uint8_t *d, size_t n, int direct) {
    CoopHdr h;
    const uint8_t *p;
    FZ_REQUIRE(coop_dgram_parse(d, n, &h, &p), "a session sends a datagram of the format (%zu bytes)", n);
    FZ_REQUIRE(h.ver == COOP_PROTO && coop_dgram_verify(d, n, g_locator), "tagged with the room's locator");
    if (h.type != COOP_T_DATA) {
        FZ_REQUIRE(!direct, "only DATA goes over a pair");
        return;
    }
    FZ_REQUIRE(h.room == ROOM_ID && h.src == from->id, "DATA names the room and its sender (room %x, src %u)", h.room, h.src);
    FZ_REQUIRE(h.dst == COOP_DST_ALL || (h.dst >= 1 && h.dst <= COOP_MAX_MEMBERS && h.dst != from->id), "DATA goes to everyone or to another member (%u)", h.dst);
    uint8_t kind, bytes[COOP_MAX_PAYLOAD];
    size_t nb;
    FZ_REQUIRE(coop_open(p, h.len, g_msg_key, h.src, h.dst, &kind, bytes, sizeof bytes, &nb), "a message of a session opens for its receiver with the room's key");
    uint64_t session;
    uint32_t counter;
    FZ_REQUIRE(coop_envelope_peek(p, h.len, &session, &counter) && session == from->session, "and names the sender's session");
    // a counter is used for one message of a session, and rises within it: the same counter twice is the same datagram (one message,
    // sent on both routes)
    if (counter == from->sent_counter && from->sent_last_n)
        FZ_REQUIRE(from->sent_last_n == n && !memcmp(from->sent_last, d, n), "a counter (%u) used for two different messages", counter);
    FZ_REQUIRE(counter >= from->sent_counter, "counters rise (%u after %u)", counter, from->sent_counter);
    from->sent_counter = counter, from->sent_last_n = n;
    memcpy(from->sent_last, d, n);
    if (kind == COOP_K_PATH) {
        CoopPathMsg m;
        FZ_REQUIRE(coop_path_parse(bytes, nb, &m) && m.sender == from->session, "a PATH message of a session parses and names the sender");
        FZ_REQUIRE(direct == (m.op == COOP_PATH_PROBE || m.op == COOP_PATH_ECHO), "and goes by the route its operation uses");
    }
    if (kind == COOP_K_EVENT) {
        CoopEventPart part;
        CoopEventAck ack;
        FZ_REQUIRE(coop_event_part_parse(bytes, nb, &part) || coop_event_ack_parse(bytes, nb, &ack), "an EVENT message of a session parses");
    }
}

static void queue_flight(const uint8_t *d, size_t n, int to, int direct) {
    // loss, a second copy, and a delay, as the input says
    for (int copy = 0; copy < 2; copy++) {
        if (copy == 1 && !(dup_pct && net_rnd() % 100 < dup_pct)) break;
        if (drop_pct && net_rnd() % 100 < drop_pct) continue;
        if (nflights == FLIGHTS) return;
        Flight *f = &flights[nflights++];
        memcpy(f->bytes, d, n), f->n = n, f->to = to, f->direct = direct;
        f->due = coop_now_ms() + (delay_ms ? net_rnd() % (delay_ms + 1) : 0);
    }
}

static void keep_recent(const uint8_t *d, size_t n) {
    recent_n[nrecent % 16] = n;
    memcpy(recent[nrecent % 16], d, n);
    nrecent++;
}

static void udp_hook(void *user, const CoopUdp *from_sock, const uint8_t to_ip[16], uint16_t to_port, const uint8_t *d, size_t n) {
    (void)user;
    Node *from = node_of_sock(from_sock);
    FZ_REQUIRE(from != NULL, "a datagram came from a socket of the fixture");
    FZ_REQUIRE(!memcmp(to_ip, RELAY_IP, 16) && to_port == RELAY_PORT, "a session sends only to its relay");
    check_sent(from, d, n, 0);
    CoopHdr h;
    const uint8_t *p;
    coop_dgram_parse(d, n, &h, &p);
    if (h.type == COOP_T_CONNECT) {
        // A session is drawn for every join (docs/coop.md, "The room's secret and the wire"): a session that joins the room again, as
        // it does when the relay lists another session for it, is another one from its CONNECT on, and what it seals names that one.
        CoopConnect c;
        FZ_REQUIRE(coop_connect_parse(p, h.len, &c) && c.session, "a CONNECT of a session parses and names a session");
        if (c.session != from->session) from->sent_counter = 0, from->sent_last_n = 0;   // (its counter starts again with it)
        from->session = c.session;
    } else if (h.type == COOP_T_PING && h.len >= 4) {   // the relay answers a PING with the token
        uint8_t out[COOP_MAX_DGRAM];
        CoopHdr r = {.ver = COOP_PROTO, .type = COOP_T_PONG, .room = ROOM_ID, .dst = (uint8_t)from->id, .seq = 1};
        size_t k = coop_dgram_pack(out, sizeof out, &r, p, 4, g_locator);
        queue_flight(out, k, (int)(from - nodes), 0);
    } else if (h.type == COOP_T_DATA) {
        keep_recent(d, n);
        for (int i = 0; i < NODES; i++)
            if (&nodes[i] != from && (h.dst == COOP_DST_ALL || h.dst == nodes[i].id)) queue_flight(d, n, i, 0);
    }
}

static void ice_send_hook(void *user, struct CoopIce *ice, const uint8_t *bytes, size_t n) {
    (void)user;
    Node *from = node_of_paths(ice->sink.user);
    FZ_REQUIRE(from != NULL, "an agent belongs to a session of the fixture");
    FZ_REQUIRE((int)(ice->tag & 15) == (from == &nodes[0] ? nodes[1].id : nodes[0].id), "an agent's tag names its peer");
    check_sent(from, bytes, n, 1);
    keep_recent(bytes, n);
    queue_flight(bytes, n, (int)(from == &nodes[0]), 1);
}

// ---- the library's side of the pair: candidates and states by themselves (ice_auto)

static void ice_pump(void) {
    if (!ice_auto) return;
    for (int i = 0; i < FZ_AGENTS; i++) {   // each agent gathers one host candidate, then is done
        struct CoopIce *a = &fz_agents[i];
        if (!a->used || !a->gathers || a->cand_sent) continue;
        CoopCand c = {.type = COOP_CAND_HOST, .family = 4, .port = (uint16_t)(24690 + (a->tag & 15)), .priority = 100};
        c.ip[0] = 10, c.ip[1] = 1, c.ip[2] = 0, c.ip[3] = (uint8_t)(a->tag & 15);
        a->cand_sent = 1;
        a->sink.candidate(a->sink.user, a->tag, &c);
        a->sink.gathering_done(a->sink.user, a->tag);
    }
    for (int i = 0; i < FZ_AGENTS; i++) {   // the pair works once each end was given a candidate of the other: tell each once
        struct CoopIce *a = &fz_agents[i];
        if (!a->used || a->up_sent || !a->candidates_added) continue;
        Node *mine = node_of_paths(a->sink.user);
        struct CoopIce *peer = mine ? agent_of(&nodes[mine == &nodes[0]]) : NULL;
        if (!peer || !peer->candidates_added) continue;
        a->up_sent = 1;
        a->sink.state(a->sink.user, a->tag, COOP_ICE_UP);
    }
}

// ---- the relay's side: roster, pongs, flights

static size_t roster_datagram(uint8_t *out, size_t cap, int to, uint32_t seq, const CoopRoster *r) {
    uint8_t payload[COOP_MAX_PAYLOAD];
    size_t k = coop_roster_pack(payload, sizeof payload, r);
    CoopHdr h = {.ver = COOP_PROTO, .type = COOP_T_ROSTER, .room = ROOM_ID, .dst = (uint8_t)to, .seq = seq};
    return k ? coop_dgram_pack(out, cap, &h, payload, k, g_locator) : 0;
}

static CoopRoster base_roster(void) {
    CoopRoster r;
    memset(&r, 0, sizeof r);
    r.n = 3;
    r.m[0] = (CoopMemberInfo){.id = 1, .flags = COOP_FLAG_MAKER, .session = 0xA11CE001ull};
    r.m[1] = (CoopMemberInfo){.id = 2, .flags = 0, .session = 0xB0B00002ull};
    r.m[2] = (CoopMemberInfo){.id = 3, .flags = 0, .session = 0xC1E00003ull};
    snprintf(r.m[0].name, sizeof r.m[0].name, "Alice"), snprintf(r.m[1].name, sizeof r.m[1].name, "Bob"), snprintf(r.m[2].name, sizeof r.m[2].name, "Cleo");
    return r;
}

static void deliver_flights(uint64_t now) {
    for (unsigned i = 0; i < nflights;) {
        Flight f = flights[i];
        if (f.due > now) { i++; continue; }
        flights[i] = flights[--nflights];
        Node *to = &nodes[f.to];
        if (!to->s) continue;
        if (f.direct) {
            struct CoopIce *a = agent_of(to);
            if (a) a->sink.data(a->sink.user, a->tag, f.bytes, f.n);
        } else {
            fz_udp_push(to->s->sock, RELAY_IP, RELAY_PORT, f.bytes, f.n);
        }
    }
}

// ---- what the handlers are given

static void on_event(int from, uint64_t sender_session, uint64_t event_id, const uint8_t *bytes, size_t n, void *user) {
    Hook *hk = user;
    Node *node = hk->node;
    CoopSess *s = node->s;
    FZ_REQUIRE(from >= 1 && from <= COOP_MAX_MEMBERS && from != s->self, "an event comes from another member (%d)", from);
    const CoopMemberInfo *m = member_of(s, from);
    FZ_REQUIRE(m && m->session == sender_session, "an event's session is the one the roster lists for its sender");
    FZ_REQUIRE(n <= COOP_EVENT_MAX, "an event of %zu bytes", n);
    FZ_REQUIRE(bound_locked(s, from, hk->kind), "an event comes only from a member this player bound for its kind (%d, kind %u)", from, hk->kind);
    if (node->last_id_session[from] == sender_session) FZ_REQUIRE(event_id > node->last_id[from], "event ids rise: %llu after %llu", (unsigned long long)event_id, (unsigned long long)node->last_id[from]);
    node->last_id[from] = event_id, node->last_id_session[from] = sender_session;
    // (the bytes are borrowed: read them all, as a handler may)
    uint64_t h = hash_bytes(bytes, n);
    FZ_NOTE("session %d: event of kind %u, id %llu, %zu bytes from member %d", node->id, hk->kind, (unsigned long long)event_id, n, from);
    if (node->ngot < GOT) node->got[node->ngot++] = (Got){from, sender_session, event_id, hk->kind, n, h};
}

static void on_message(int from, const uint8_t *bytes, size_t n, void *user) {
    Node *node = user;
    FZ_REQUIRE(from >= 1 && from <= COOP_MAX_MEMBERS && n <= COOP_MAX_MESSAGE, "a message comes from a member, within the size");
    volatile uint8_t sink = 0;
    for (size_t i = 0; i < n; i++) sink ^= bytes[i];
    (void)sink;
    node->nmsg++;
}

// ---- the sessions

static void set_consent(Node *n, uint32_t accept, uint32_t present, uint32_t download) {
    CoopView v;
    publish(n->s);
    coop_sess_view(n->s, &v);
    coop_sess_accept_members(n->s, &v, accept);
    coop_sess_presence_members(n->s, &v, present);
    coop_sess_download_members(n->s, &v, download);
}

static void node_free(Node *n) {
    if (!n->s) return;
    coop_sess_free(n->s);
    n->s = NULL;
}

static void node_make(Node *n, int id) {
    memset(n, 0, sizeof *n);
    CoopRoster r = base_roster();
    CoopParams p;
    memset(&p, 0, sizeof p);
    p.tag = id == 1 ? "A" : "B";
    p.server = "10.0.0.1:24680";
    p.name = id == 1 ? "Alice" : "Bob";
    p.client_id = 0x100 + (uint64_t)id;
    p.on = 1, p.retry = 1;
    p.path.mode = direct_mode, p.path.ice = direct_mode ? &fz_ice_ops : NULL, p.path.loopback = 1;
    p.path.hello_ms = 20, p.path.cand_ms = 100, p.path.give_up_ms = 3000, p.path.suspect_ms = 200, p.path.silence_ms = 800, p.path.probe_ms = 64, p.path.wait_ms = 300;
    p.path_ops = direct_mode ? &coop_path_ops : NULL;
    CoopSess *s = coop_sess_new(&p);
    FZ_REQUIRE(s != NULL, "a session is made");
    n->s = s, n->id = id, n->session = r.m[id - 1].session;
    char secret[COOP_SECRET_LEN + 1];
    FZ_REQUIRE(coop_secret_normalize(FZ_ROOM_SECRET, secret), "the fixed secret");
    memcpy(s->want, secret, sizeof secret), memcpy(s->secret, secret, sizeof secret);
    coop_room_keys(secret, s->locator, s->msg_key);
    s->session = s->room_session = n->session, s->nonce = 77, s->intent = id == 1 ? COOP_INTENT_CREATE : COOP_INTENT_JOIN, s->made_room = id == 1;
    s->room = ROOM_ID, s->self = id, s->connect_seq = 0, s->out_seq = 1;
    s->roster = r, s->roster_seq = 1;
    FZ_REQUIRE(coop_net_resolve("10.0.0.1", RELAY_PORT, &s->relay), "the relay's address");
    s->relay_known = 1;
    s->sock = coop_udp_open(0);
    uint64_t now = coop_now_ms();
    s->last_rx = s->roster_at = now, s->next_ping = now + s->ping_ms, s->next_stats = now + s->stats_ms;
    set_state(s, COOP_JOINED);
    s->dirty = 1;
    publish(s);
    for (int i = 0; i < KINDS; i++) {
        n->hook[i] = (Hook){n, EVENT_KINDS[i]};
        if (i >= 4 && i <= 5) coop_sess_on_save_event(s, EVENT_KINDS[i], on_event, &n->hook[i]);
        else coop_sess_on_event(s, EVENT_KINDS[i], on_event, &n->hook[i]);
    }
    coop_sess_on_save_event(s, COOP_K_SAVE_CONTROL, on_event, &n->hook[4]);
    static const uint8_t datagram_kinds[] = {COOP_K_HELLO, COOP_K_POS, COOP_K_DIGEST, COOP_K_SECTION, COOP_K_SYNC_NEED, COOP_K_NOTICE, 0xF0, 0xFF};
    for (size_t i = 0; i < sizeof datagram_kinds; i++) coop_sess_on_message(s, datagram_kinds[i], on_message, n);
}

// Both sessions in the room, a fresh relay, the library reset.
static void fixture_reset(int mode, uint64_t seed) {
    for (int i = 0; i < NODES; i++) node_free(&nodes[i]);
    fz_ice_reset();
    fz_ice_send_hook = ice_send_hook;
    fz_random_seed(seed | 1);
    net_rng = seed * 0x9E3779B97F4A7C15ull | 1;
    nflights = nrecent = 0, drop_pct = dup_pct = delay_ms = 0, ice_auto = 0, heartbeat = 1, model_taint = 0;
    memset(recent_n, 0, sizeof recent_n);
    fz_now_ns = 1000ull * 1000000u;   // (a run depends on its input alone)
    roster_seq = 1;
    direct_mode = mode;
    fz_udp_hook(udp_hook, NULL);
    char secret[COOP_SECRET_LEN + 1];
    FZ_REQUIRE(coop_secret_normalize(FZ_ROOM_SECRET, secret), "the fixed secret");
    coop_room_keys(secret, g_locator, g_msg_key);
    for (int i = 0; i < NODES; i++) node_make(&nodes[i], i + 1);
    next_heartbeat = coop_now_ms() + 2000;
    for (int i = 0; i < NODES; i++) set_consent(&nodes[i], 0xE, 0xE, 0xE);   // the others accepted, bound for presence and download
}

__attribute__((unused)) static int fixture_joined(void) {
    for (int i = 0; i < NODES; i++)
        if (!nodes[i].s || nodes[i].s->state != COOP_JOINED) return 0;
    return 1;
}

// 1 while both sessions are in a room or reaching the relay again (a session that left, or was switched off, has nothing more to do).
static int fixture_alive(void) {
    for (int i = 0; i < NODES; i++)
        if (!nodes[i].s || nodes[i].s->state == COOP_LEFT || nodes[i].s->state == COOP_OFF) return 0;
    return 1;
}

// One millisecond-scale tick of the fixture: the relay's heartbeat, the library, the flights, then each session's step.
static void fixture_tick(void) {
    uint64_t now = coop_now_ms();
    if (heartbeat && now >= next_heartbeat) {
        next_heartbeat = now + 2000;
        CoopRoster r = base_roster();
        for (int i = 0; i < NODES; i++)
            if (nodes[i].s) r.m[nodes[i].id - 1].session = nodes[i].session;   // (the relay lists each session as its member joined with it)
        ++roster_seq;
        for (int i = 0; i < NODES; i++) {
            uint8_t d[COOP_MAX_DGRAM];
            size_t k = roster_datagram(d, sizeof d, nodes[i].id, roster_seq, &r);
            if (k && nodes[i].s) fz_udp_push(nodes[i].s->sock, RELAY_IP, RELAY_PORT, d, k);
        }
    }
    ice_pump();
    deliver_flights(now);
    for (int i = 0; i < NODES; i++)
        if (nodes[i].s) coop_sess_step(nodes[i].s);
}

static void fixture_run_ms(uint64_t ms) {
    for (uint64_t done = 0; done < ms;) {
        uint64_t slice = ms - done < 8 ? ms - done : 8;
        fz_advance_ms(slice), done += slice;
        fixture_tick();
        if (!fixture_alive()) return;
    }
}

// ---- the state after an operation

static void check_state(void) {
    for (int i = 0; i < NODES; i++) {
        Node *n = &nodes[i];
        CoopSess *s = n->s;
        if (!s) continue;
        FZ_REQUIRE(s->state >= COOP_OFF && s->state <= COOP_RECONNECTING, "a state");
        FZ_REQUIRE(s->roster.n <= COOP_MAX_MEMBERS && roster_valid(&s->roster), "the roster is valid");
        for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {   // (a member that has another session now starts its event ids again)
            const CoopMemberInfo *m = member_of(s, id);
            uint64_t session = m ? m->session : 0;
            if (session != n->seen_session[id]) n->last_id_session[id] = 0, n->seen_session[id] = session;
        }
        for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
            const Window *w = &s->rw[id];
            FZ_REQUIRE(!w->valid || (w->bits & 1), "a replay window holds its highest counter");
            const EventIn *e = &s->event_in[id];
            FZ_REQUIRE((e->parts & ~coop_event_parts(e->len)) == 0 || !e->parts, "assembled parts are parts of the event (%x of %x)", e->parts, coop_event_parts(e->len));
            FZ_REQUIRE(e->len <= COOP_EVENT_MAX, "an incoming event is at most 16 KiB");
        }
        int live = 0;
        for (int k = 0; k < COOP_EVENT_SLOTS; k++) {
            const EventOut *e = &s->event_out[k];
            if (!e->id) continue;
            live++;
            int any = 0;
            for (int id = 1; id <= COOP_MAX_MEMBERS; id++) any |= e->target[id].session != 0;
            FZ_REQUIRE(any, "a queued event has a recipient");
            FZ_REQUIRE(e->len <= COOP_EVENT_MAX && e->id <= s->event_id, "a queued event is within the limits");
            for (int id = 1; id <= COOP_MAX_MEMBERS; id++) {
                const EventTarget *t = &e->target[id];
                if (!t->session) continue;
                uint16_t full = coop_event_parts(e->len);
                FZ_REQUIRE(!(t->acked & ~full) && !(t->sent & ~full), "event parts are within the event's mask");
            }
        }
        FZ_REQUIRE(live <= COOP_EVENT_SLOTS, "at most 8 queued events");
        FZ_REQUIRE(s->n_event_given_up >= n->n_event_given_up_seen, "the count of events given up never goes down");
        n->n_event_given_up_seen = s->n_event_given_up;
    }
    unsigned live = fz_ice_live();
    FZ_REQUIRE(live <= 2 * COOP_MAX_MEMBERS, "agents %u", live);
}

// ---- making datagrams as the relay or a member would

// A datagram of the relay's format for session `to`: type, the room (ROOM_ID unless wrong_room), src, dst, seq and payload, tagged
// with the room's locator, in a flight that arrives now.
__attribute__((unused)) static void push_typed(Node *to, uint8_t type, int wrong_room, uint8_t src, uint8_t dst, uint32_t seq, const uint8_t *payload, size_t n) {
    if (!to->s) return;
    CoopHdr h = {.ver = COOP_PROTO, .type = type, .src = src, .dst = dst, .room = wrong_room ? ROOM_ID ^ 1u : ROOM_ID, .seq = seq};
    uint8_t d[COOP_MAX_DGRAM];
    size_t k = coop_dgram_pack(d, sizeof d, &h, payload, n, g_locator);
    if (k) fz_udp_push(to->s->sock, RELAY_IP, RELAY_PORT, d, k);
}

// A sealed message of member src to dst under the room's key and the session and counter given: as the relay forwards it.
static void push_sealed(Node *to, uint8_t src, uint8_t dst, uint64_t session, uint32_t counter, uint8_t kind, const uint8_t *msg, size_t n, int via_direct, int wrong_room) {
    uint8_t env[COOP_MAX_PAYLOAD + 32];
    size_t k = coop_seal(env, sizeof env, g_msg_key, src, dst, session, counter, kind, msg, n);
    if (!k || !to->s) return;
    CoopHdr h = {.ver = COOP_PROTO, .type = COOP_T_DATA, .src = src, .dst = dst, .room = wrong_room ? ROOM_ID ^ 1u : ROOM_ID, .seq = 1};
    uint8_t d[COOP_MAX_DGRAM];
    size_t dn = coop_dgram_pack(d, sizeof d, &h, env, k, g_locator);
    if (!dn) return;
    if (via_direct) {
        struct CoopIce *a = agent_of(to);
        if (a) a->sink.data(a->sink.user, a->tag, d, dn);
    } else {
        fz_udp_push(to->s->sock, RELAY_IP, RELAY_PORT, d, dn);
    }
}
