// Fuzz harness: co-op's path layer (host/coop_path.c), which finds a direct UDP path between two games: the PATH messages that
// arrive from a member (through the relay or over the pair), what the ICE library says (candidates, states, datagrams that came
// over the pair) and the timers, in any order, with a fake library (fuzz_ice.h) and a session that is a few callbacks.
//
// Input: a byte for the settings (mode, loopback, no_lan, timer scale), then operations until the input ends or 256 are done:
//   0 step     advance the clock and run the layer's timers and queues (coop_paths_step)
//   1 raw      member, route, bytes: coop_paths_message with the bytes as they are
//   2 message  member, route and the fields of a PATH message that is made right (the sessions it names are the ones that count
//              unless the fields say otherwise): coop_path_pack, then coop_paths_message
//   3 ice      member, then what the library says: a candidate (made realistic), gathering done, a state, or bytes that arrived
//   4 consent  member, accepted or not, its session: the session's answer to "is this member accepted"
//   5 start    coop_paths_start again (a join), or free the layer and make a new one
//   6 calls    coop_paths_route, _duplicate, _info and _send_direct for a member
// Checked: every message the layer asks the session to send parses as a PATH message of the right sessions, a PROBE or ECHO goes
// over the pair and the rest through the relay, no log line holds an address, the layer holds at most one agent a member and none
// once it is freed, and nothing reads out of bounds (AddressSanitizer, UBSan).
#include <string.h>

#include "../../host/coop_path.h"
#include "fuzz_common.h"
#include "fuzz_ice.h"

enum { MEMBERS = COOP_MAX_MEMBERS };

typedef struct {
    CoopPaths *P;
    CoopPathParams params;
    uint64_t now;
    int self, hosts_relay, send_ok, deliver_ok;
    uint64_t self_session;
    struct { int accepted; uint64_t session; } member[MEMBERS + 1];
    unsigned sent_relay, sent_direct, delivered;
} Fx;
static Fx fx;

static int host_consent(void *user, int member, uint64_t *session) {
    (void)user;
    FZ_REQUIRE(member >= 1 && member <= MEMBERS, "consent is asked about a member 1..8, not %d", member);
    if (!fx.member[member].accepted) return 0;
    *session = fx.member[member].session;
    return 1;
}

static int host_send(void *user, int member, int direct, const uint8_t *msg, size_t n) {
    (void)user;
    CoopPathMsg m;
    FZ_REQUIRE(member >= 1 && member <= MEMBERS && member != fx.self, "a PATH message goes to another member, not %d", member);
    FZ_REQUIRE(coop_path_parse(msg, n, &m), "everything the layer sends parses as a PATH message (%zu bytes)", n);
    FZ_REQUIRE(m.sender == fx.self_session, "it names this player's session");
    FZ_REQUIRE(m.receiver != 0 && m.attempt != 0, "it names a receiver and an attempt");
    int over_pair = m.op == COOP_PATH_PROBE || m.op == COOP_PATH_ECHO;
    FZ_REQUIRE(over_pair == (direct != 0), "a PROBE or ECHO goes over the pair and nothing else does (op %u, direct %d)", m.op, direct);
    if (direct) fx.sent_direct++;
    else fx.sent_relay++;
    return fx.send_ok;
}

static int host_deliver(void *user, int member, const uint8_t *d, size_t n) {
    (void)user, (void)d;
    FZ_REQUIRE(member >= 1 && member <= MEMBERS && n <= COOP_MAX_DGRAM, "a datagram of the pair is for a member 1..8 and fits one");
    fx.delivered++;
    return fx.deliver_ok;
}

// 1 when line holds something shaped like an IPv4 address (digits and three dots) or an IPv6 one (several colons with hex digits).
static int has_address(const char *line) {
    for (const char *p = line; *p; p++) {
        if (*p < '0' || *p > '9') continue;
        int dots = 0;
        const char *q = p;
        while ((*q >= '0' && *q <= '9') || *q == '.') {
            dots += *q == '.' && q[1] >= '0' && q[1] <= '9';
            q++;
        }
        if (dots >= 3) return 1;
        p = q;
    }
    int colons = 0;
    for (const char *p = line; *p; p++) colons += *p == ':';
    return colons >= 3;
}
static void host_log(void *user, const char *line) {
    (void)user;
    FZ_REQUIRE(!has_address(line), "a log line holds no address: %s", line);
}

static void make_paths(void) {
    CoopPathHost host = {.user = &fx, .consent = host_consent, .send = host_send, .deliver = host_deliver, .log = host_log};
    fx.P = coop_paths_new(&fx.params, &host);
    FZ_REQUIRE(fx.P != NULL, "the layer is made");
    coop_paths_start(fx.P, fx.self, fx.self_session, fx.hosts_relay);
}

static void free_paths(void) {
    coop_paths_free(fx.P);
    fx.P = NULL;
    FZ_REQUIRE(fz_ice_live() == 0, "no agent is left open when the layer is freed (%u)", fz_ice_live());
}

static void check_agents(void) {
    unsigned live = fz_ice_live();
    FZ_REQUIRE(live <= MEMBERS, "at most one agent a member (%u open)", live);
    FZ_REQUIRE(fz_ice_opened - fz_ice_closed == live, "opened %u, closed %u, live %u", fz_ice_opened, fz_ice_closed, live);
    for (int m = 1; m <= MEMBERS; m++) {
        unsigned n = 0;
        for (int i = 0; i < FZ_AGENTS; i++) n += fz_agents[i].used && (int)(fz_agents[i].tag & 15) == m;
        FZ_REQUIRE(n <= 1, "member %d has %u agents", m, n);
    }
}

static int member_of(FzIn *f) { return 1 + (int)(fz_u8(f) % MEMBERS); }

static void op_message(FzIn *f) {
    int m = member_of(f);
    CoopPathMsg msg;
    memset(&msg, 0, sizeof msg);
    uint8_t sel = fz_u8(f);
    msg.op = (uint8_t)(1 + sel % 5);
    msg.sender = sel & 0x10 ? fz_u64(f) : fx.member[m].session;
    msg.receiver = sel & 0x20 ? fz_u64(f) : fx.self_session;
    msg.attempt = fz_u8(f);
    msg.flags = fz_u8(f) & 3;
    msg.token = fz_u32(f);
    msg.done = fz_u8(f) & 1;
    // the credentials a controlling side picked for this pair, or others
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+/";
    uint8_t cred = fz_u8(f);
    for (int k = 0; k < 4; k++) msg.ufrag[k] = alphabet[(cred + k) % 64];
    for (int k = 0; k < 22; k++) msg.pwd[k] = alphabet[(cred + k * 3) % 64];
    msg.n = (uint8_t)(fz_u8(f) % (COOP_PATH_MAX_CANDS + 1));
    for (int i = 0; i < msg.n; i++) {
        uint8_t a = fz_u8(f), b = fz_u8(f);
        msg.cand[i].type = a & 1 ? COOP_CAND_HOST : COOP_CAND_SRFLX;
        msg.cand[i].family = a & 2 ? 4 : 6;
        for (int k = 0; k < (msg.cand[i].family == 4 ? 4 : 16); k++) msg.cand[i].ip[k] = fz_u8(f);
        if (b & 1) msg.cand[i].ip[0] = (uint8_t)(a & 4 ? 10 : 127);   // an address that is taken, or only in a test
        msg.cand[i].port = (uint16_t)(fz_u16(f) | 1);
        msg.cand[i].priority = fz_u32(f);
    }
    uint8_t out[COOP_MAX_MESSAGE];
    size_t n = coop_path_pack(out, sizeof out, &msg);
    if (!n) return;
    coop_paths_message(fx.P, m, fz_u8(f) & 1, out, n, fx.now);
}

static void op_ice(FzIn *f) {
    int m = member_of(f);
    struct CoopIce *a = fz_ice_of(m);
    uint8_t what = fz_u8(f) % 5;
    uint32_t tag = a ? a->tag : (fz_u32(f) & ~15u) | (uint32_t)m;   // (an agent that is gone, or never was)
    const CoopIceSink *sink = a ? &a->sink : NULL;
    // (a sink call for an agent that is not there is the library's late call: the layer must drop it; the sink is the layer's)
    if (!sink) {
        if (fz_ice_last_sink.user != fx.P) return;   // (no agent was opened since the layer was made: there is no sink to call)
        sink = &fz_ice_last_sink;
    }
    switch (what) {
    case 0: {
        CoopCand c;
        memset(&c, 0, sizeof c);
        uint8_t a1 = fz_u8(f);
        c.type = a1 & 1 ? COOP_CAND_HOST : COOP_CAND_SRFLX;
        c.family = a1 & 2 ? 4 : 6;
        for (int k = 0; k < (c.family == 4 ? 4 : 16); k++) c.ip[k] = fz_u8(f);
        c.port = (uint16_t)(fz_u16(f) | 1);
        c.priority = fz_u32(f);
        sink->candidate(sink->user, tag, &c);
        break;
    }
    case 1: sink->gathering_done(sink->user, tag); break;
    case 2: sink->state(sink->user, tag, fz_u8(f) % 5); break;
    default: {
        uint8_t d[COOP_MAX_DGRAM + 40];
        size_t n = fz_blob(f, d, sizeof d);
        sink->data(sink->user, tag, d, n);
        break;
    }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FzIn f = fz_in(data, size);
    fz_ice_reset();
    memset(&fx, 0, sizeof fx);
    uint8_t cfg = fz_u8(&f);
    fx.params.mode = cfg & 1 ? COOP_DIRECT_ON : COOP_DIRECT_PROBE;
    fx.params.ice = &fz_ice_ops;
    fx.params.loopback = cfg >> 1 & 1;
    fx.params.no_lan = cfg >> 2 & 1;
    fx.params.drop_pct = cfg >> 3 & 1 ? 30 : 0;
    fx.params.cfg.port_first = 24690, fx.params.cfg.port_count = 10;
    if (cfg >> 4 & 1) fx.params.hello_ms = 20, fx.params.cand_ms = 40, fx.params.give_up_ms = 500, fx.params.suspect_ms = 30, fx.params.silence_ms = 100,
                      fx.params.probe_ms = 16, fx.params.wait_ms = 50;
    fx.self = 1 + (int)(cfg >> 5 & 3), fx.self_session = 0xABCD0000ull + (uint64_t)fx.self;
    fx.hosts_relay = cfg >> 7 & 1;
    fx.send_ok = fx.deliver_ok = 1;
    fx.now = 100000;
    for (int m = 1; m <= MEMBERS; m++) fx.member[m].accepted = m <= 4, fx.member[m].session = 0x1000 + (uint64_t)m;
    make_paths();
    for (int ops = 0; ops < 256 && fz_left(&f); ops++) {
        switch (fz_u8(&f) % 7) {
        case 0: {
            uint8_t a = fz_u8(&f);
            fx.now += (uint64_t)(a & 0x7F) * (a & 0x80 ? 100u : 1u);
            coop_paths_step(fx.P, fx.now);
            break;
        }
        case 1: {
            uint8_t b[COOP_MAX_MESSAGE + 8];
            int m = (int)(fz_u8(&f) % 10);   // (0 and 9 are no members)
            int direct = fz_u8(&f) & 1;
            size_t n = fz_blob(&f, b, sizeof b);
            coop_paths_message(fx.P, m, direct, b, n, fx.now);
            break;
        }
        case 2: op_message(&f); break;
        case 3: op_ice(&f); break;
        case 4: {
            int m = member_of(&f);
            uint8_t a = fz_u8(&f);
            fx.member[m].accepted = a & 1;
            if (a & 2) fx.member[m].session = fz_u64(&f);   // (0 is no session: the layer treats it as no consent)
            fx.send_ok = !(a & 4), fx.deliver_ok = !(a & 8);
            fz_ice_refuse_send = a >> 4 & 1, fz_ice_fail_open = a >> 5 & 1;
            break;
        }
        case 5: {
            uint8_t a = fz_u8(&f);
            if (a & 1) {
                free_paths();
                make_paths();
            } else {
                fx.hosts_relay = a >> 1 & 1;
                coop_paths_start(fx.P, fx.self, fx.self_session + (a >> 2 & 1), fx.hosts_relay);
                fx.self_session += a >> 2 & 1;
            }
            break;
        }
        default: {
            int m = (int)(fz_u8(&f) % 10);
            CoopPathInfo info;
            int route = coop_paths_route(fx.P, m);
            FZ_REQUIRE(route == COOP_ROUTE_RELAY || route == COOP_ROUTE_DIRECT || route == COOP_ROUTE_BOTH, "a route is one of three");
            coop_paths_duplicate(fx.P, m);
            if (coop_paths_info(fx.P, m, &info)) FZ_REQUIRE(info.state >= COOP_PATH_RELAY && info.state <= COOP_PATH_SUSPECT, "a pair's state is one of six");
            uint8_t d[64];
            size_t n = fz_blob(&f, d, sizeof d);
            coop_paths_send_direct(fx.P, m, d, n);
            break;
        }
        }
        check_agents();
    }
    free_paths();
    return 0;
}
