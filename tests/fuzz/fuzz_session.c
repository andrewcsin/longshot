// Fuzz harness: co-op's session (host/coop.c) as the datagrams of a hostile relay, a hostile room member and a bad network
// reach it: the relay datagram parser, the receive checks (sender, destination, session, replay window, the sealed envelope with
// the room's message key), the reliable event assembly and acknowledgements, PATH messages through the relay and over a direct
// pair, rosters that change who is who, and the consent that decides which member's events a handler may see.
//
// Two real sessions A (member 1) and B (member 2) are in one room through a fake relay (tests/fuzz/fuzz_sess.h), with member 3
// played by the harness; the room's key is the fixed secret of tests/coop_vectors.txt, so a made-up message can be sealed
// right. Input: a settings byte (the sessions' coop_direct, whether the fake library finds pairs by itself) and a seed, then
// operations until the input ends or 160 are done:
//    0 run        the clock goes on by some milliseconds (sessions step, the relay and the pairs carry what was sent)
//    1 raw        bytes into a session as they are, from the relay's address or from another
//    2 sealed     a message sealed with the room's key in the name of a member (the roster's session or another, a counter near
//                 the last or far off, a kind), inside a datagram that is made right (or names another room)
//    3 typed      a relay datagram of a type with the bytes as its payload, tagged right: CHALLENGE, JOINED, ERROR, ROSTER, PONG...
//    4 roster     a ROSTER that lists whom it says, with sessions, flags and names, and a number ahead or behind
//    5 direct     bytes that arrived over a pair, the library's call
//    6 send       a session sends an ordinary message (coop_sess_send)
//    7 event      a session queues a reliable event (coop_sess_send_event)
//    8 consent    which members a session accepted, bound for presence and for downloads
//    9 net        the fake relay's loss, repeats and delay; the roster heartbeat on or off; the fake library's pairs on or off
//   10 replay     a datagram that went between the sessions before, again (a bit changed or not), through the relay or a pair
//   11 part       a reliable event's part, made right for its parameters (recipient, id, total, kind, part), in a member's name
//   12 ack        an acknowledgement of an event, the same way
//   13 library    a state or a candidate the fake library reports for a session's pair
// Checked: everything a session sends is a datagram of the format that opens for its receiver and names the right sender;
// a handler is given an event only from a member bound for its kind, whole, with a rising id; the roster, replay windows and
// event slots stay valid; and AddressSanitizer and UBSan watch every byte.
#include "fuzz_sess.h"

static uint32_t forge_counter[COOP_MAX_MEMBERS + 1];
static const uint8_t INTERESTING_KINDS[] = {COOP_K_EVENT, COOP_K_EVENT_ACK, COOP_K_PATH, COOP_K_POS, COOP_K_DIGEST, COOP_K_SECTION,
                                            COOP_K_HELLO, 0xF0, COOP_K_BYE, COOP_K_CHAT, 0, 0xFF};

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc, (void)argv;
    return 0;
}

static Node *node_of(FzIn *f) { return &nodes[fz_u8(f) & 1]; }

// The session the roster of `to` lists for member id (the base roster's when it lists none).
static uint64_t roster_session(Node *to, int id) {
    const CoopMemberInfo *m = to->s ? member_of(to->s, id) : NULL;
    return m ? m->session : 0xDEAD0000ull + (uint64_t)id;
}

static uint8_t kind_of(FzIn *f) {
    uint8_t k = fz_u8(f);
    return k & 0x80 ? INTERESTING_KINDS[(k & 0x7F) % sizeof INTERESTING_KINDS] : k;
}

static void op_raw(FzIn *f) {
    Node *to = node_of(f);
    int from_relay = fz_u8(f) & 1;
    uint8_t d[COOP_MAX_DGRAM + 100];
    size_t n = fz_blob(f, d, sizeof d);
    if (!to->s) return;
    uint8_t other[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 10, 0, 0, 2};
    if (from_relay) fz_udp_push(to->s->sock, RELAY_IP, RELAY_PORT, d, n);
    else fz_udp_push(to->s->sock, other, RELAY_PORT, d, n);
}

static void op_sealed(FzIn *f) {
    Node *to = node_of(f);
    uint8_t sel = fz_u8(f), flags = fz_u8(f);
    uint8_t src = sel & 1 ? PHANTOM : (uint8_t)(to == &nodes[0] ? 2 : 1);
    if (sel & 2) src = fz_u8(f);
    uint8_t dst = sel & 4 ? COOP_DST_ALL : sel & 8 ? fz_u8(f) : (uint8_t)to->id;
    uint64_t session = sel & 16 ? fz_u64(f) : roster_session(to, src);
    uint32_t counter = sel & 32 ? fz_u32(f) : (forge_counter[src & 7 ? src & 7 : 1] += 1 + (fz_u8(f) & 3));
    if (sel & 64) counter = forge_counter[src & 7 ? src & 7 : 1] - (fz_u8(f) & 0x7F);   // behind: inside the window or below it
    uint8_t kind = kind_of(f), msg[COOP_MAX_MESSAGE + 8];
    size_t n = fz_blob(f, msg, sizeof msg);
    push_sealed(to, src, dst, session, counter, kind, msg, n, flags & 1, flags & 2);
}

static const uint8_t RELAY_TYPES[] = {COOP_T_CONNECT, COOP_T_CHALLENGE, COOP_T_JOINED, COOP_T_ERROR, COOP_T_ROSTER, COOP_T_PING, COOP_T_PONG,
                                      COOP_T_LEAVE, COOP_T_KICK, COOP_T_DATA, COOP_T_DATA, COOP_T_DATA};

static void op_typed(FzIn *f) {
    Node *to = node_of(f);
    uint8_t sel = fz_u8(f), flags = fz_u8(f), payload[COOP_MAX_PAYLOAD + 8];
    uint8_t type = sel & 0x80 ? fz_u8(f) : RELAY_TYPES[(sel & 0x7F) % sizeof RELAY_TYPES];
    uint8_t src = flags & 4 ? fz_u8(f) : (uint8_t)(1 + fz_u8(f) % 3), dst = flags & 8 ? fz_u8(f) : fz_u8(f) & 1 ? (uint8_t)COOP_DST_ALL : (uint8_t)to->id;
    uint32_t seq = flags & 1 ? roster_seq + fz_u8(f) : fz_u32(f);
    size_t n = fz_blob(f, payload, sizeof payload);
    push_typed(to, type, flags & 2, src, dst, seq, payload, n);
}

// An answer of the relay to a session that is reaching it (CONNECTING or RECONNECTING: a CHALLENGE, JOINED or ERROR), with the nonce
// the session sent, or in a room an ERROR that removes it, with the tag the room's locator makes: what a relay does, and what
// someone who saw the CONNECT can make.
static void op_answer(FzIn *f) {
    Node *to = node_of(f);
    if (!to->s) return;
    uint8_t sel = fz_u8(f), payload[COOP_MAX_PAYLOAD], cookie[COOP_COOKIE_LEN];
    uint64_t nonce = sel & 1 ? fz_u64(f) : to->s->nonce;
    for (int i = 0; i < COOP_COOKIE_LEN; i++) cookie[i] = (uint8_t)(sel + i);
    size_t n = 0;
    uint8_t type;
    switch (sel >> 1 & 3) {
    case 0:
        type = COOP_T_CHALLENGE;
        n = coop_challenge_pack(payload, sizeof payload, nonce, cookie);
        break;
    case 1: {
        type = COOP_T_JOINED;
        CoopJoined j;
        memset(&j, 0, sizeof j);
        j.member = sel & 8 ? fz_u8(f) : (uint8_t)to->id;
        j.nonce = nonce;
        memcpy(j.token, cookie, sizeof j.token);
        j.roster = base_roster();
        if (!(sel & 0x10)) j.roster.m[to->id - 1].session = to->s->session;   // (the session this one joined with)
        else j.roster.m[to->id - 1].session ^= fz_u8(f);                      // another: someone took its place
        j.roster.m[(to->id) % 3].flags = (uint8_t)(sel >> 5 & 3);
        n = coop_joined_pack(payload, sizeof payload, &j);
        break;
    }
    default: {
        type = COOP_T_ERROR;
        CoopError e;
        memset(&e, 0, sizeof e);
        e.reason = sel & 0x80 ? fz_u8(f) : (uint8_t)(1 + (sel >> 3) % COOP_E_SESSION_USED);
        e.nonce = (sel & 4) ? 0 : nonce;
        snprintf(e.text, sizeof e.text, "%s", "gone");
        n = coop_error_pack(payload, sizeof payload, &e);
        break;
    }
    }
    if (n) push_typed(to, type, 0, 0, (uint8_t)to->id, fz_u8(f) & 7 ? roster_seq : 1, payload, n);
}

static void op_roster(FzIn *f) {
    Node *to = node_of(f);
    CoopRoster r = base_roster();
    uint8_t sel = fz_u8(f);
    r.n = (uint8_t)(1 + sel % COOP_MAX_MEMBERS);
    for (int i = 0; i < r.n; i++) {
        uint8_t m = fz_u8(f);
        r.m[i].id = (uint8_t)(m & 8 ? i + 1 : 1 + (m >> 4) % COOP_MAX_MEMBERS);
        r.m[i].flags = (uint8_t)(m & 3);
        r.m[i].session = m & 4 ? fz_u64(f) : i < 3 ? base_roster().m[i].session : 0x9000 + (uint64_t)i;
        size_t k = fz_blob(f, r.m[i].name, COOP_NAME_MAX);
        r.m[i].name[k] = 0;
        for (size_t c = 0; c < k; c++)
            if (!r.m[i].name[c]) r.m[i].name[c] = 'x';
    }
    uint8_t d[COOP_MAX_DGRAM];
    roster_seq += 1 + (sel >> 4 & 7);
    size_t k = roster_datagram(d, sizeof d, to->id, sel & 0x80 ? roster_seq - 3 : roster_seq, &r);
    if (k && to->s) fz_udp_push(to->s->sock, RELAY_IP, RELAY_PORT, d, k);
}

static void op_direct(FzIn *f) {
    Node *to = node_of(f);
    uint8_t d[COOP_MAX_DGRAM + 100];
    size_t n = fz_blob(f, d, sizeof d);
    struct CoopIce *a = to->s ? agent_of(to) : NULL;
    if (a) a->sink.data(a->sink.user, a->tag, d, n);
}

static void op_send(FzIn *f) {
    Node *from = node_of(f);
    int member = (int)(fz_u8(f) % 11);   // 0 and 255 mean everyone; 9 and 10 are no member
    if (member == 10) member = COOP_DST_ALL;
    if (member == from->id) member = 0;   // (a layer sends to the others, never to itself)
    uint8_t kind = kind_of(f), msg[COOP_MAX_MESSAGE + 8];
    size_t n = fz_blob(f, msg, sizeof msg);
    if (from->s) coop_sess_send(from->s, member, kind, msg, n);
}

static void op_event_send(FzIn *f) {
    Node *from = node_of(f);
    int member = (int)(fz_u8(f) % 11);
    if (member == 10) member = COOP_DST_ALL;
    uint8_t kind = EVENT_KINDS[fz_u8(f) % KINDS], sel = fz_u8(f);
    size_t n = sel & 0x80 ? (size_t)fz_u16(f) % (COOP_EVENT_MAX + 64) : (size_t)(sel % 5) * 700;
    static uint8_t buf[COOP_EVENT_MAX + 64];
    uint8_t pattern = fz_u8(f);
    for (size_t i = 0; i < n; i++) buf[i] = (uint8_t)(pattern + i * 7);
    if (from->s) coop_sess_send_event(from->s, member, kind, buf, n);
}

static void op_consent(FzIn *f) {
    Node *n = node_of(f);
    uint16_t a = fz_u16(f);
    if (n->s) set_consent(n, a & 0x1FF, (uint32_t)(a >> 4 & 0x1FF) | fz_u8(f), fz_u8(f) | (uint32_t)(fz_u8(f) & 1) << 8);
}

static void op_net(FzIn *f) {
    uint8_t a = fz_u8(f), b = fz_u8(f), c = fz_u8(f);
    drop_pct = a % 60, dup_pct = b % 60, delay_ms = (unsigned)(c & 0x7F) * (c & 0x80 ? 10u : 1u);
    heartbeat = fz_u8(f) & 1, ice_auto = fz_u8(f) & 1;
}

static void op_replay(FzIn *f) {
    Node *to = node_of(f);
    uint8_t sel = fz_u8(f);
    unsigned k = fz_u8(f) % 16;
    if (!recent_n[k] || !to->s) return;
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

// A reliable event part or acknowledgement made right and sealed in a member's name.
static void op_event_message(FzIn *f, int ack) {
    Node *to = node_of(f);
    uint8_t sel = fz_u8(f), flags = fz_u8(f);
    uint8_t src = sel & 1 ? PHANTOM : (uint8_t)(to == &nodes[0] ? 2 : 1);
    uint8_t dst = sel & 2 ? COOP_DST_ALL : (uint8_t)to->id;
    uint64_t session = sel & 4 ? fz_u64(f) : roster_session(to, src);
    uint32_t counter = forge_counter[src & 7 ? src & 7 : 1] += 1 + (fz_u8(f) & 3);
    uint8_t out[COOP_EVENT_HEAD + COOP_EVENT_PART + 32];
    size_t n;
    if (!ack) {
        static uint8_t bytes[COOP_EVENT_PART + 8];
        size_t have = fz_bytes(f, bytes, sizeof bytes);
        memset(bytes + have, 0xAB, sizeof bytes - have);
        CoopEventPart p = {.recipient_session = sel & 8 ? fz_u64(f) : to->session, .id = sel & 16 ? fz_u64(f) : 1u + (fz_u8(f) & 3),
                           .total = sel & 32 ? fz_u16(f) : (uint16_t)((fz_u8(f) & 7) * 600), .kind = EVENT_KINDS[fz_u8(f) % KINDS],
                           .part = (uint8_t)(fz_u8(f) % 18), .bytes = bytes};
        n = coop_event_part_pack(out, sizeof out, &p);
    } else {
        CoopEventAck a = {.sender_session = sel & 8 ? fz_u64(f) : to->session, .id = sel & 16 ? fz_u64(f) : 1u + (fz_u8(f) & 3),
                          .parts = fz_u16(f), .epoch = sel & 32 ? fz_u64(f) : fz_u8(f) & 3};
        n = coop_event_ack_pack(out, sizeof out, &a);
    }
    if (n) push_sealed(to, src, dst, session, counter, ack ? COOP_K_EVENT_ACK : COOP_K_EVENT, out, n, flags & 1, 0);
}

static void op_library(FzIn *f) {
    Node *n = node_of(f);
    struct CoopIce *a = n->s ? agent_of(n) : NULL;
    uint8_t what = fz_u8(f) % 3;
    if (!a) return;
    if (what == 0) {
        CoopCand c = {.type = fz_u8(f) & 1 ? COOP_CAND_HOST : COOP_CAND_SRFLX, .family = 4, .port = (uint16_t)(fz_u16(f) | 1), .priority = fz_u32(f)};
        for (int k = 0; k < 4; k++) c.ip[k] = fz_u8(f);
        a->sink.candidate(a->sink.user, a->tag, &c);
    } else if (what == 1) {
        a->sink.state(a->sink.user, a->tag, 1 + fz_u8(f) % 3);
    } else {
        a->sink.gathering_done(a->sink.user, a->tag);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FzIn f = fz_in(data, size);
    uint8_t cfg = fz_u8(&f);
    uint32_t seed = fz_u32(&f);
    memset(forge_counter, 0, sizeof forge_counter);
    for (int i = 0; i < COOP_MAX_MEMBERS + 1; i++) forge_counter[i] = 1000;
    fixture_reset(cfg % 3, seed);
    ice_auto = cfg >> 2 & 1;
    for (int ops = 0; ops < 160 && fz_left(&f); ops++) {
        switch (fz_u8(&f) % 15) {
        case 0: {
            uint8_t a = fz_u8(&f);
            fixture_run_ms((uint64_t)a * (fz_u8(&f) & 1 ? 1u : 16u));
            break;
        }
        case 1: op_raw(&f); break;
        case 2: op_sealed(&f); break;
        case 3: op_typed(&f); break;
        case 4: op_roster(&f); break;
        case 5: op_direct(&f); break;
        case 6: op_send(&f); break;
        case 7: op_event_send(&f); break;
        case 8: op_consent(&f); break;
        case 9: op_net(&f); break;
        case 10: op_replay(&f); break;
        case 11: op_event_message(&f, 0); break;
        case 12: op_event_message(&f, 1); break;
        case 13: op_library(&f); break;
        default: op_answer(&f); break;
        }
        for (int i = 0; i < NODES; i++)   // (a session that left for good: go on in a new room; one that reconnects stays, to be answered)
            if (nodes[i].s->state == COOP_LEFT || nodes[i].s->state == COOP_OFF) {
                fixture_reset((cfg + 1) % 3, seed + 1);
                break;
            }
        check_state();
    }
    fixture_run_ms(50);
    check_state();
    for (int i = 0; i < NODES; i++) node_free(&nodes[i]);
    return 0;
}
