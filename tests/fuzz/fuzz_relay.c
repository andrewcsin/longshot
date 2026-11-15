// Fuzz harness: the relay a game can host (host/coop_relay.c) as every UDP datagram that reaches its port: the STUN binding
// requests it answers (RFC 8489, a Binding request with its attributes checked to fit), the relay datagram header, CONNECT with
// and without a cookie or a rejoin token, a member's PING, LEAVE, KICK and DATA, and the limits and timers around them.
//
// The relay is run on the fixture's fake clock with its datagram sink replaced by a capture (the same state machine as the thread
// runs: relay_handle and relay_tick). Input: a settings byte (STUN on or off, tight or wide limits, whose address is the maker's) and
// operations until the input ends or 200 are done:
//    0 datagram   bytes from one of six addresses (IPv4 on two networks, IPv6)
//    1 stun       a Binding request made from fields: type, magic cookie, length, transaction id, attributes (some of them wrong)
//    2 connect    a CONNECT of an intent, locator, client id, session, nonce, name, with a cookie the relay made for the address (or not),
//                 a rejoin token of a member (or not), and a tag that is right (or not)
//    3 member     a datagram of a member's: PING, LEAVE, KICK, DATA, others, with its room and id, the right tag or not
//    4 tick       the clock goes on; the relay's timers run
// Checked: every datagram the relay sends is of the format and as small as the rules say (an answer to STUN is at most a tenth
// larger than the request; an answer to a sender that proved nothing is not larger than what it sent, and a CHALLENGE needs a
// CONNECT of the minimum size), a STUN answer names the address it came from, a DATA datagram is forwarded as it came to members
// other than its sender, and the relay's tables stay consistent. AddressSanitizer and UBSan watch every access.
#include <string.h>

#include "../../host/coop_relay.c"
#include "fuzz_common.h"

// (coop.c's, which this harness does not link: the relay needs it only to start the game's own relay)
int coop_server_parse(const char *text, char *host, size_t cap, uint16_t *port) {
    (void)text, (void)host, (void)cap, (void)port;
    return 0;
}

static CoopRelay *R;
static double now_s;
static uint8_t locator[COOP_KEY_LEN];
static CoopAddr addrs[6];
static uint8_t sent[16][COOP_MAX_DGRAM];
static size_t sent_n[16];
static unsigned nsent;
// the datagram being handled
static size_t cur_n;
static const CoopAddr *cur_from;
static int cur_unproven, cur_stun;
static unsigned total_out;
static int roster_valid_ids(const CoopRoster *ros);

static void capture(CoopRelay *r, const CoopAddr *to, const uint8_t *p, size_t n) {
    (void)r;
    FZ_REQUIRE(n >= 1 && n <= COOP_MAX_DGRAM, "the relay sent %zu bytes", n);
    total_out += (unsigned)n;
    if (p[0] & 0xC0) {   // a relay datagram
        CoopHdr h;
        const uint8_t *q;
        FZ_REQUIRE(coop_dgram_parse(p, n, &h, &q), "the relay sent a datagram of the format");
        if (h.type == COOP_T_CHALLENGE) FZ_REQUIRE(cur_n >= COOP_CONNECT_MIN && n <= cur_n, "a CHALLENGE (%zu) answers a CONNECT of at least %d bytes and is not larger than it (%zu)", n, COOP_CONNECT_MIN, cur_n);
        if (h.type == COOP_T_DATA) {
            FZ_REQUIRE(n == cur_n, "a DATA datagram is forwarded as it came");
            FZ_REQUIRE(!coop_addr_eq(to, cur_from), "DATA is not sent back to its sender");
        }
        if (h.type == COOP_T_JOINED || h.type == COOP_T_ROSTER) {
            CoopRoster ros;
            size_t used = 0;
            if (h.type == COOP_T_JOINED) {
                CoopJoined j;
                FZ_REQUIRE(coop_joined_parse(q, h.len, &j), "a JOINED parses");
            } else {
                FZ_REQUIRE(coop_roster_parse(q, h.len, &ros, &used) && roster_valid_ids(&ros), "a ROSTER parses and lists each member once");
            }
        }
    } else {   // STUN
        FZ_REQUIRE(cur_stun, "the relay sent STUN to a datagram that is not STUN");
        FZ_REQUIRE(n == 32 || n == 44, "a Binding response of %zu bytes", n);
        FZ_REQUIRE(p[0] == 0x01 && p[1] == 0x01 && p[4] == 0x21 && p[5] == 0x12 && p[6] == 0xA4 && p[7] == 0x42, "a Binding success response with the magic cookie");
        FZ_REQUIRE(p[2] == 0 && (size_t)p[3] == n - 20 && p[20] == 0 && p[21] == 0x20, "its length and its only attribute, XOR-MAPPED-ADDRESS");
        FZ_REQUIRE(n * 10 <= cur_n * 11, "a STUN answer of %zu bytes to a request of %zu is more than a tenth larger", n, cur_n);
        uint16_t port = (uint16_t)((p[26] << 8 | p[27]) ^ 0x2112);
        FZ_REQUIRE(port == cur_from->port, "the answer names the port the request came from");
        for (size_t i = 0; i < n - 28; i++) {
            uint8_t ip = p[28 + i] ^ p[4 + i];
            FZ_REQUIRE(ip == (n == 32 ? cur_from->ip + 12 : cur_from->ip)[i], "the answer names the address the request came from (byte %zu)", i);
        }
    }
    (void)to;
    memcpy(sent[nsent % 16], p, n), sent_n[nsent % 16] = n, nsent++;
}

static int roster_valid_ids(const CoopRoster *ros) {
    unsigned seen = 0;
    for (int i = 0; i < ros->n; i++) {
        unsigned id = ros->m[i].id;
        if (id < 1 || id > COOP_MAX_MEMBERS || (seen >> id & 1)) return 0;
        seen |= 1u << id;
    }
    return 1;
}

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc, (void)argv;
    char secret[COOP_SECRET_LEN + 1];
    uint8_t key[COOP_MSG_KEY_LEN];
    FZ_REQUIRE(coop_secret_normalize(FZ_ROOM_SECRET, secret), "the fixed secret");
    coop_room_keys(secret, locator, key);
    for (int i = 0; i < 4; i++) {
        char text[32];
        snprintf(text, sizeof text, "10.0.%d.%d", i / 2, 1 + i);
        FZ_REQUIRE(coop_net_resolve(text, (uint16_t)(5000 + i), &addrs[i]), "address");
    }
    FZ_REQUIRE(coop_net_resolve("2001:db8::7", 5004, &addrs[4]), "address");
    FZ_REQUIRE(coop_net_resolve("2001:db8:1::9", 5005, &addrs[5]), "address");
    return 0;
}

static void check_tables(void) {
    unsigned live = 0, networks = 0;
    for (unsigned i = 1; i <= COOP_MAX_MEMBERS; i++) live += R->members[i].used && R->members[i].live;
    FZ_REQUIRE(live == relay_live(R) && live <= COOP_MAX_MEMBERS, "live members %u", live);
    for (unsigned i = 0; i < RELAY_NET_SLOTS; i++) networks += R->networks[i].state == 1;
    FZ_REQUIRE(networks == R->network_count, "the relay counts %u networks and holds %u", R->network_count, networks);
    FZ_REQUIRE(R->network_count <= RELAY_NETWORKS && R->session_count <= RELAY_HISTORY && R->banned_count <= RELAY_HISTORY, "the tables are bounded");
    for (unsigned i = 1; i <= COOP_MAX_MEMBERS; i++)
        if (R->members[i].used) FZ_REQUIRE(strlen(R->members[i].name) <= COOP_NAME_MAX, "a member's name fits");
    if (!R->room) FZ_REQUIRE(live == 0, "no room, no live member");
    for (int b = 0; b < R_STATS; b++) (void)R->stats[b];
}

static void handle(const uint8_t *d, size_t n, int from) {
    cur_n = n, cur_from = &addrs[from];
    cur_stun = R->stun && n && (d[0] & 0xC0) == 0;
    // a sender that proved nothing: no member's address, no cookie the relay made for it
    cur_unproven = 1;
    for (unsigned i = 1; i <= COOP_MAX_MEMBERS; i++)
        if (R->members[i].used && coop_addr_eq(&R->members[i].addr, cur_from)) cur_unproven = 0;
    CoopHdr h;
    const uint8_t *p;
    CoopConnect c;
    if (!cur_stun && coop_dgram_parse(d, n, &h, &p) && h.ver == COOP_PROTO && h.type == COOP_T_CONNECT && coop_connect_parse(p, h.len, &c) && relay_cookie_ok(R, cur_from, c.cookie, now_s))
        cur_unproven = 0;
    unsigned before = total_out;
    relay_handle(R, d, n, cur_from, now_s);
    if (cur_unproven && !cur_stun) FZ_REQUIRE(total_out - before <= n, "%u bytes sent to a sender that proved nothing and sent %zu", total_out - before, n);
    if (cur_stun) FZ_REQUIRE((total_out - before) * 10 <= n * 11, "a STUN request of %zu got %u bytes back", n, total_out - before);
    check_tables();
}

static void op_stun(FzIn *f) {
    uint8_t d[COOP_MAX_DGRAM], sel = fz_u8(f);
    size_t n = 20;
    memset(d, 0, sizeof d);
    d[0] = sel & 1 ? 0x00 : (uint8_t)(fz_u8(f) & 0x3F), d[1] = sel & 2 ? 0x01 : fz_u8(f);
    uint32_t cookie = sel & 4 ? 0x2112A442u : fz_u32(f);
    d[4] = (uint8_t)(cookie >> 24), d[5] = (uint8_t)(cookie >> 16), d[6] = (uint8_t)(cookie >> 8), d[7] = (uint8_t)cookie;
    for (int i = 8; i < 20; i++) d[i] = fz_u8(f);
    int attrs = fz_u8(f) % 8;
    for (int a = 0; a < attrs && n + 4 < sizeof d; a++) {   // type, length (padded to 4), value
        size_t len = fz_u8(f) % 40;
        d[n] = fz_u8(f), d[n + 1] = fz_u8(f), d[n + 2] = (uint8_t)(len >> 8), d[n + 3] = (uint8_t)len;
        size_t padded = (len + 3) & ~(size_t)3;
        if (n + 4 + padded > sizeof d) break;
        for (size_t k = 0; k < padded; k++) d[n + 4 + k] = (uint8_t)(fz_u8(f) | (k >= len ? 0 : 0));
        n += 4 + padded;
    }
    size_t len = n - 20;
    if (sel & 8) len = fz_u16(f) % (n + 8);
    if (sel & 16) {
        size_t cut = fz_u8(f) % 8;
        if (cut < n) n -= cut;
    }
    d[2] = (uint8_t)(len >> 8), d[3] = (uint8_t)len;
    handle(d, n, fz_u8(f) % 6);
}

static void op_connect(FzIn *f) {
    uint8_t sel = fz_u8(f);
    int from = fz_u8(f) % 6;
    CoopConnect c;
    memset(&c, 0, sizeof c);
    c.intent = sel & 1 ? COOP_INTENT_CREATE : sel & 2 ? COOP_INTENT_JOIN : fz_u8(f);
    c.flags = fz_u8(f);
    if (sel & 4) memcpy(c.locator, locator, COOP_KEY_LEN);
    else for (int i = 0; i < COOP_KEY_LEN; i++) c.locator[i] = fz_u8(f);
    c.client_id = sel & 8 ? R->maker : fz_u8(f);
    c.session = fz_u8(f), c.nonce = fz_u64(f);
    size_t nl = fz_u8(f) % (COOP_NAME_MAX + 1);
    uint8_t nm[COOP_NAME_MAX + 1];
    size_t got = fz_bytes(f, nm, nl);
    memcpy(c.name, nm, got), c.name[got] = 0;
    for (size_t i = 0; i < got; i++) if (!c.name[i]) c.name[i] = 'n';
    if (sel & 16) relay_cookie(R, &addrs[from], (int64_t)(now_s / 60) - (fz_u8(f) & 1), c.cookie);
    else memset(c.cookie, 0, sizeof c.cookie);
    if (sel & 32) {   // a member's rejoin token
        unsigned id = 1 + fz_u8(f) % COOP_MAX_MEMBERS;
        memcpy(c.token, R->members[id].token, COOP_COOKIE_LEN);
    }
    uint8_t payload[COOP_MAX_PAYLOAD], d[COOP_MAX_DGRAM];
    size_t n = coop_connect_pack(payload, sizeof payload, &c);
    if (sel & 64) n = fz_u8(f) % (n + 1);   // cut short
    CoopHdr h = {.ver = sel & 128 ? (uint8_t)fz_u8(f) : (uint8_t)COOP_PROTO, .type = COOP_T_CONNECT, .seq = fz_u8(f) & 7};
    size_t k = coop_dgram_pack(d, sizeof d, &h, payload, n, sel & 4 && fz_u8(f) & 1 ? locator : c.locator);
    if (k) handle(d, k, from);
}

static void op_member(FzIn *f) {
    uint8_t sel = fz_u8(f), type = (uint8_t)(sel & 1 ? COOP_T_DATA : (uint8_t)(1 + fz_u8(f) % 12));
    unsigned id = 1 + fz_u8(f) % COOP_MAX_MEMBERS;
    int from = R->members[id].used && !(sel & 2) ? -1 : fz_u8(f) % 6;
    CoopHdr h = {.ver = COOP_PROTO, .type = type, .room = sel & 4 ? fz_u32(f) : R->room, .src = (uint8_t)(sel & 8 ? fz_u8(f) : id),
                 .dst = sel & 16 ? (uint8_t)fz_u8(f) : (uint8_t)COOP_DST_ALL, .seq = fz_u32(f)};
    uint8_t payload[COOP_MAX_PAYLOAD], d[COOP_MAX_DGRAM];
    size_t n = fz_blob(f, payload, sizeof payload);
    if (type == COOP_T_KICK && sel & 32) {
        uint8_t k = (uint8_t)(1 + fz_u8(f) % COOP_MAX_MEMBERS);
        n = coop_kick_pack(payload, sizeof payload, k, R->members[k].session);
    }
    size_t k = coop_dgram_pack(d, sizeof d, &h, payload, n, sel & 64 ? locator : R->locator);
    if (!k) return;
    if (sel & 128) d[16 + fz_u8(f) % 8] ^= 1;
    if (from < 0) {   // from the member's own address
        for (int i = 0; i < 6; i++)
            if (coop_addr_eq(&addrs[i], &R->members[id].addr)) from = i;
        if (from < 0) from = 0;
    }
    handle(d, k, from);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FzIn f = fz_in(data, size);
    uint8_t cfg = fz_u8(&f);
    static CoopRelay *storage;
    if (!storage) storage = calloc(1, sizeof *storage);
    R = storage;
    memset(R, 0, sizeof *R);
    now_s = 1000.0;
    relay_init(R, now_s);
    R->stun = cfg & 1;
    if (cfg & 2) {   // wide limits: the fuzzer reaches what tight ones keep it from
        R->limits.pkt_rate = R->limits.pkt_burst = R->limits.byte_rate = R->limits.byte_burst = 1e12;
        R->limits.join_rate = 1e6, R->limits.join_burst = 1e6, R->limits.challenge_rate = 1e6, R->limits.prefix_rate = 1e6, R->limits.prefix_burst = 1e6;
        R->limits.egress_rate = 1e12, R->limits.rejoin_rate = 1e6, R->limits.reply_rate = 1e6, R->limits.reply_burst = 1e6;
        relay_bucket_init(&R->challenges, 1e6, 1e6, now_s), relay_bucket_init(&R->rejoins, 1e6, 1e6, now_s), relay_bucket_init(&R->egress, 1e12, 1e12, now_s);
    }
    memcpy(R->locator, locator, COOP_KEY_LEN);
    for (int i = 0; i < 32; i++) R->cookie_key[i] = (uint8_t)(i * 7 + 1);
    R->maker = 0x100, R->maker_addr = addrs[cfg >> 2 & 3];
    R->emit = capture;
    nsent = total_out = 0;
    for (int ops = 0; ops < 200 && fz_left(&f); ops++) {
        switch (fz_u8(&f) % 5) {
        case 0: {
            uint8_t d[COOP_MAX_DGRAM + 100];
            int from = fz_u8(&f) % 6;
            size_t n = fz_blob(&f, d, sizeof d);
            handle(d, n, from);
            break;
        }
        case 1: op_stun(&f); break;
        case 2: op_connect(&f); break;
        case 3: op_member(&f); break;
        default: {
            uint8_t a = fz_u8(&f);
            now_s += (double)(a & 0x7F) * (a & 0x80 ? 1.0 : 0.05);
            relay_tick(R, now_s);
            check_tables();
            break;
        }
        }
    }
    return 0;
}
