// Fuzz harness: co-op's wire codec (host/coop_proto.c), which every datagram of the game and the relay passes through.
//
// Input: one selector byte, then
//   0  a datagram: coop_dgram_parse and verify, then the payload parser of its type (CONNECT, CHALLENGE, JOINED, ERROR, ROSTER,
//      KICK, PING/PONG), each checked to pack again to what it parsed (or to the same fields)
//   1  u8 src, u8 dst, u64 session, u32 counter, u8 kind, message bytes: sealed and opened again, then changed so it must not open
//   2  u8 src, u8 dst and envelope bytes made up: coop_envelope_peek and coop_open (which must refuse them without harm)
//   3  a POS message: it parses, and then it packs to the very bytes it was parsed from
//   4  a reliable event part or an acknowledgement, the same way
//   5  a PATH message (kind 21), the same way
//   6  a player's name and a room secret as text: the cleaned name is valid UTF-8 without control characters
//   7  header fields and a payload: coop_dgram_pack, then parse and verify what it made
//   8  a BUILD message (kind 22) with the mods digest after its label, as a blob (u16 length, bytes): it parses within the limits, packs
//      again to a prefix of what it came in; then a second BUILD to the end of the input, whose digest the words for a pair are made from
#include <string.h>

#include "../../host/coop_proto.h"
#include "fuzz_common.h"

static uint8_t locator[COOP_KEY_LEN], msg_key[COOP_MSG_KEY_LEN];

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc, (void)argv;
    char secret[COOP_SECRET_LEN + 1];
    FZ_REQUIRE(coop_secret_normalize(FZ_ROOM_SECRET, secret), "the fixed secret is a secret");
    coop_room_keys(secret, locator, msg_key);
    return 0;
}

// ---- text

// 1 when s (n bytes) is UTF-8 by the strict rules (no overlong form, no surrogate, nothing above U+10FFFF) and holds no control
// character: C0, DEL, C1 and the bidi controls. Written here again, apart from coop_proto.c's.
static int clean_utf8(const uint8_t *s, size_t n) {
    for (size_t i = 0; i < n;) {
        uint32_t c = s[i], len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        if (!len || i + len > n) return 0;
        uint32_t v = len == 1 ? c : c & (0xFFu >> (len + 1));
        for (uint32_t k = 1; k < len; k++) {
            if ((s[i + k] & 0xC0) != 0x80) return 0;
            v = v << 6 | (s[i + k] & 0x3F);
        }
        static const uint32_t least[5] = {0, 0, 0x80, 0x800, 0x10000};
        if (len > 1 && v < least[len]) return 0;
        if ((v >= 0xD800 && v <= 0xDFFF) || v > 0x10FFFF) return 0;
        if (v < 0x20 || (v >= 0x7F && v <= 0x9F) || v == 0x61C || v == 0x200E || v == 0x200F || (v >= 0x202A && v <= 0x202E) ||
            (v >= 0x2066 && v <= 0x2069))
            return 0;
        i += len;
    }
    return 1;
}

static void check_name(const uint8_t *raw, size_t n) {
    char out[COOP_NAME_MAX + 1], again[COOP_NAME_MAX + 1];
    size_t k = coop_name_clean(out, sizeof out, raw, n);
    FZ_REQUIRE(k <= COOP_NAME_MAX && out[k] == 0 && strlen(out) == k, "a cleaned name is %zu bytes, NUL ended", k);
    FZ_REQUIRE(clean_utf8((const uint8_t *)out, k), "a cleaned name is clean UTF-8");
    FZ_REQUIRE(coop_name_clean(again, sizeof again, (const uint8_t *)out, k) == k && !memcmp(out, again, k + 1), "cleaning is idempotent");
    char small[4];
    k = coop_name_clean(small, sizeof small, raw, n);
    FZ_REQUIRE(k < sizeof small && small[k] == 0, "a name cleaned into 4 bytes fits");
}

static void check_secret(const uint8_t *text, size_t n) {
    char s[160], canon[COOP_SECRET_LEN + 1], shown[COOP_SECRET_TEXT + 1], again[COOP_SECRET_LEN + 1], tag[8];
    if (n >= sizeof s) n = sizeof s - 1;
    memcpy(s, text, n), s[n] = 0;
    if (!coop_secret_normalize(s, canon)) return;
    FZ_REQUIRE(strlen(canon) == COOP_SECRET_LEN, "a secret has %d characters", COOP_SECRET_LEN);
    coop_secret_format(canon, shown);
    FZ_REQUIRE(strlen(shown) == COOP_SECRET_TEXT && coop_secret_normalize(shown, again) && !strcmp(canon, again), "a shown secret reads back");
    coop_secret_short(canon, tag);
    uint8_t a[COOP_KEY_LEN], b[COOP_MSG_KEY_LEN];
    coop_room_keys(canon, a, b);
}

// ---- datagrams and their payloads

static void check_payload(uint8_t type, const uint8_t *p, size_t n) {
    uint8_t out[COOP_MAX_DGRAM];
    switch (type) {
    case COOP_T_CONNECT: {
        CoopConnect c, d;
        if (!coop_connect_parse(p, n, &c)) return;
        FZ_REQUIRE(strlen(c.name) <= COOP_NAME_MAX && clean_utf8((const uint8_t *)c.name, strlen(c.name)), "CONNECT's name is clean");
        size_t k = coop_connect_pack(out, sizeof out, &c);
        FZ_REQUIRE(k >= COOP_CONNECT_MIN - COOP_HDR_LEN, "CONNECT packs to its minimum size, not %zu", k);
        FZ_REQUIRE(coop_connect_parse(out, k, &d) && !memcmp(&c, &d, sizeof c), "CONNECT: parse, pack, parse gives the fields again");
        break;
    }
    case COOP_T_CHALLENGE: {
        uint64_t nonce;
        uint8_t cookie[COOP_COOKIE_LEN];
        if (!coop_challenge_parse(p, n, &nonce, cookie)) return;
        FZ_REQUIRE(coop_challenge_pack(out, sizeof out, nonce, cookie) == n && !memcmp(out, p, n), "CHALLENGE packs to its bytes");
        break;
    }
    case COOP_T_JOINED: {
        CoopJoined j, k;
        if (!coop_joined_parse(p, n, &j)) return;
        size_t m = coop_joined_pack(out, sizeof out, &j);
        FZ_REQUIRE(m && coop_joined_parse(out, m, &k) && !memcmp(&j, &k, sizeof j), "JOINED: parse, pack, parse gives the fields again");
        break;
    }
    case COOP_T_ERROR: {
        CoopError e, f;
        if (!coop_error_parse(p, n, &e)) return;
        FZ_REQUIRE(strlen(e.text) <= 60, "ERROR's text is at most 60 bytes");
        size_t m = coop_error_pack(out, sizeof out, &e);
        FZ_REQUIRE(m && coop_error_parse(out, m, &f) && !memcmp(&e, &f, sizeof e), "ERROR: parse, pack, parse gives the fields again");
        break;
    }
    case COOP_T_ROSTER: {
        CoopRoster r, s;
        size_t used = 0;
        if (!coop_roster_parse(p, n, &r, &used)) return;
        FZ_REQUIRE(used >= 1 && used <= n && r.n <= COOP_MAX_MEMBERS, "ROSTER used %zu of %zu bytes", used, n);
        size_t m = coop_roster_pack(out, sizeof out, &r);
        FZ_REQUIRE(m && coop_roster_parse(out, m, &s, NULL) && !memcmp(&r, &s, sizeof r), "ROSTER: parse, pack, parse gives the fields again");
        break;
    }
    case COOP_T_KICK: {
        uint8_t member;
        uint64_t session;
        if (!coop_kick_parse(p, n, &member, &session)) return;
        FZ_REQUIRE(coop_kick_pack(out, sizeof out, member, session) == n && !memcmp(out, p, n), "KICK packs to its bytes");
        break;
    }
    case COOP_T_PING:
    case COOP_T_PONG: {
        uint32_t v;
        if (!coop_u32_parse(p, n, &v)) return;
        FZ_REQUIRE(coop_u32_pack(out, sizeof out, v) == 4 && !memcmp(out, p, 4), "a token packs to its bytes");
        break;
    }
    default: break;
    }
}

static void check_datagram(FzIn *f) {
    uint8_t d[COOP_MAX_DGRAM + 64];
    size_t n = fz_bytes(f, d, sizeof d);
    CoopHdr h;
    const uint8_t *p;
    int parsed = coop_dgram_parse(d, n, &h, &p);
    if (!parsed) {
        FZ_REQUIRE(n < COOP_HDR_LEN || n > COOP_MAX_DGRAM || d[0] != 0x4E || d[1] != 0x43 || (d[10] | d[11] << 8) != (int)(n - COOP_HDR_LEN),
                   "a datagram of %zu bytes with the magic and its length was refused", n);
        coop_dgram_verify(d, n, locator);   // (any bytes: never a read past n)
        return;
    }
    FZ_REQUIRE(p == d + COOP_HDR_LEN && h.len == n - COOP_HDR_LEN, "the payload is where the header says");
    uint8_t out[COOP_MAX_DGRAM];
    size_t k = coop_dgram_pack(out, sizeof out, &h, p, h.len, locator);
    FZ_REQUIRE(k == n && !memcmp(out, d, 16) && !memcmp(out + COOP_HDR_LEN, p, h.len), "a parsed datagram packs to its header and payload");
    FZ_REQUIRE(coop_dgram_verify(out, k, locator), "a datagram made here verifies");
    FZ_REQUIRE(coop_dgram_verify(d, n, locator) == !memcmp(out + 16, d + 16, COOP_TAG_LEN), "verify says whether the tag is the one the key makes");
    out[fz_u16(f) % k] ^= (uint8_t)(1u << (fz_u8(f) % 8));
    FZ_REQUIRE(!coop_dgram_verify(out, k, locator), "a changed bit breaks the tag");
    coop_dgram_pack(out, sizeof out, &h, p, h.len, NULL);
    FZ_REQUIRE(coop_dgram_tag_zero(out) && !coop_dgram_verify(out, k, locator), "a zero tag is no tag");
    check_payload(h.type, p, h.len);
}

static void check_pack(FzIn *f) {
    CoopHdr h = {.ver = fz_u8(f), .type = fz_u8(f), .src = fz_u8(f), .dst = fz_u8(f), .room = fz_u32(f), .seq = fz_u32(f)};
    uint8_t payload[COOP_MAX_PAYLOAD + 8], d[COOP_MAX_DGRAM + 8];
    size_t n = fz_blob(f, payload, sizeof payload);
    size_t cap = fz_u8(f) & 1 ? sizeof d : (size_t)fz_u16(f) % sizeof d;
    size_t k = coop_dgram_pack(d, cap, &h, payload, n, locator);
    if (n > COOP_MAX_PAYLOAD || cap < COOP_HDR_LEN + n) {
        FZ_REQUIRE(k == 0, "a datagram that does not fit is not made");
        return;
    }
    FZ_REQUIRE(k == COOP_HDR_LEN + n, "packed %zu bytes for %zu of payload", k, n);
    CoopHdr g;
    const uint8_t *q;
    FZ_REQUIRE(coop_dgram_parse(d, k, &g, &q) && g.ver == h.ver && g.type == h.type && g.src == h.src && g.dst == h.dst && g.room == h.room &&
               g.seq == h.seq && g.len == n && !memcmp(q, payload, n), "a datagram parses to the fields it was made from");
    FZ_REQUIRE(coop_dgram_verify(d, k, locator), "and verifies");
    // the payload already where it goes (what the relay and the session do)
    memcpy(d + COOP_HDR_LEN, payload, n);
    size_t k2 = coop_dgram_pack(d, sizeof d, &h, d + COOP_HDR_LEN, n, locator);
    FZ_REQUIRE(k2 == k && coop_dgram_verify(d, k2, locator), "packing over the payload's own place");
}

// ---- sealed messages

static void check_sealed(FzIn *f) {
    uint8_t src = fz_u8(f), dst = fz_u8(f), kind;
    uint64_t session = fz_u64(f);
    uint32_t counter = fz_u32(f);
    uint8_t kind_in = fz_u8(f), msg[COOP_MAX_MESSAGE + 16], env[COOP_MAX_PAYLOAD + 64], back[COOP_MAX_PAYLOAD];
    size_t n = fz_blob(f, msg, sizeof msg), len = 0;
    size_t k = coop_seal(env, sizeof env, msg_key, src, dst, session, counter, kind_in, msg, n);
    if (n > COOP_MAX_MESSAGE) {
        FZ_REQUIRE(k == 0, "a message of %zu bytes is too long to seal", n);
        return;
    }
    FZ_REQUIRE(k == COOP_ENV_OVERHEAD + 1 + n, "sealed %zu bytes for %zu", k, n);
    uint64_t s2;
    uint32_t c2;
    FZ_REQUIRE(coop_envelope_peek(env, k, &s2, &c2) && s2 == session && c2 == counter, "the envelope names its session and counter");
    FZ_REQUIRE(coop_open(env, k, msg_key, src, dst, &kind, back, sizeof back, &len) && kind == kind_in && len == n && !memcmp(back, msg, n),
               "a sealed message opens to what was sealed");
    if (n) FZ_REQUIRE(!coop_open(env, k, msg_key, src, dst, &kind, back, n - 1, &len), "an output too small for the message is refused");
    FZ_REQUIRE(!coop_open(env, k, msg_key, (uint8_t)(src + 1), dst, &kind, back, sizeof back, &len), "another sender does not open it");
    FZ_REQUIRE(!coop_open(env, k, msg_key, src, (uint8_t)(dst + 1), &kind, back, sizeof back, &len), "another receiver does not open it");
    uint8_t other[COOP_MSG_KEY_LEN];
    memcpy(other, msg_key, sizeof other), other[fz_u8(f) % sizeof other] ^= 1;
    FZ_REQUIRE(!coop_open(env, k, other, src, dst, &kind, back, sizeof back, &len), "another room key does not open it");
    // a changed byte anywhere (the version byte makes it no envelope; the rest breaks the tag)
    env[fz_u16(f) % k] ^= (uint8_t)(1u << (fz_u8(f) % 8));
    FZ_REQUIRE(!coop_open(env, k, msg_key, src, dst, &kind, back, sizeof back, &len), "a changed bit does not open");
    FZ_REQUIRE(!coop_open(env, k - 1, msg_key, src, dst, &kind, back, sizeof back, &len), "a cut envelope does not open");
}

static void check_envelope(FzIn *f) {
    uint8_t src = fz_u8(f), dst = fz_u8(f), kind, env[COOP_MAX_PAYLOAD + 64], out[COOP_MAX_PAYLOAD + 64];
    size_t n = fz_bytes(f, env, sizeof env), len = 0;
    uint64_t session;
    uint32_t counter;
    int peeked = coop_envelope_peek(env, n, &session, &counter);
    FZ_REQUIRE(peeked == (n >= COOP_ENV_OVERHEAD + 1 && env[0] == COOP_ENV_V1), "peek takes an envelope of this version and size");
    // (made-up bytes: not one opens, and none may read or write out of bounds)
    coop_open(env, n, msg_key, src, dst, &kind, out, sizeof out, &len);
}

// ---- messages above the session

static void check_pos(FzIn *f) {
    uint8_t b[COOP_MAX_MESSAGE + 8], out[COOP_MAX_MESSAGE + 64];
    size_t n = fz_bytes(f, b, sizeof b);
    CoopPos pos;
    if (!coop_pos_parse(b, n, &pos)) return;
    size_t k = coop_pos_pack(out, sizeof out, &pos);
    FZ_REQUIRE(k == n && !memcmp(out, b, n), "a POS that parses packs to its bytes (%zu, %zu)", k, n);
    CoopPosSeen seen = {0};
    uint64_t at = fz_u64(f);
    FZ_REQUIRE(coop_pos_fresh(&seen, 1, pos.pseq, at) == 2, "the first pose of a session is taken");
    FZ_REQUIRE(coop_pos_fresh(&seen, 1, pos.pseq, at + 1) == 0, "the same pose again is not");
}

static void check_event(FzIn *f) {
    uint8_t b[COOP_EVENT_HEAD + COOP_EVENT_PART + 64], out[COOP_EVENT_HEAD + COOP_EVENT_PART + 64];
    size_t n = fz_bytes(f, b, sizeof b);
    CoopEventPart part;
    if (coop_event_part_parse(b, n, &part)) {
        FZ_REQUIRE(part.part < 16 && part.total <= COOP_EVENT_MAX && n - COOP_EVENT_HEAD <= COOP_EVENT_PART, "a part parses within the limits");
        FZ_REQUIRE((coop_event_parts(part.total) >> part.part & 1) && part.bytes == b + COOP_EVENT_HEAD, "and is one of its event's parts");
        size_t k = coop_event_part_pack(out, sizeof out, &part);
        FZ_REQUIRE(k == n && !memcmp(out, b, n), "a part that parses packs to its bytes");
    }
    CoopEventAck ack;
    if (coop_event_ack_parse(b, n, &ack)) {
        size_t k = coop_event_ack_pack(out, sizeof out, &ack);
        FZ_REQUIRE(k == COOP_EVENT_ACK_SIZE && !memcmp(out, b, k), "an acknowledgement that parses packs to its bytes");
    }
    unsigned total = fz_u16(f);
    uint16_t mask = coop_event_parts(total);
    FZ_REQUIRE((total > COOP_EVENT_MAX) == (mask == 0) && (mask & (mask + 1u)) == 0, "the full mask of %u bytes is 2^k - 1 or 0", total);
}

static void check_path(FzIn *f) {
    uint8_t b[COOP_MAX_MESSAGE + 8], out[COOP_MAX_MESSAGE + 64];
    size_t n = fz_bytes(f, b, sizeof b);
    CoopPathMsg m;
    if (!coop_path_parse(b, n, &m)) return;
    FZ_REQUIRE(m.n <= COOP_PATH_MAX_CANDS && m.attempt && m.sender && m.receiver, "a PATH message parses within the limits");
    size_t k = coop_path_pack(out, sizeof out, &m);
    FZ_REQUIRE(k == n && !memcmp(out, b, n), "a PATH message that parses packs to its bytes");
    FZ_REQUIRE(coop_path_pack(out, k - 1, &m) == 0, "and does not pack into less");
}

static void check_build(FzIn *f) {
    uint8_t b[COOP_BUILD_BYTES + 8], out[COOP_BUILD_BYTES + 8];
    size_t n = fz_blob(f, b, sizeof b);
    CoopBuild m, g;
    if (!coop_build_parse(b, n, &m)) return;
    FZ_REQUIRE(m.version && strlen(m.label) <= COOP_BUILD_LABEL_MAX, "a BUILD that parses has a number and a label within the limit");
    FZ_REQUIRE(!m.mods.known || (m.mods.shown <= m.mods.count && m.mods.shown <= COOP_MODS_MAX), "a digest that parses lists no more than it counts and than the limit");
    for (unsigned i = 0; m.mods.known && i < m.mods.shown; i++) {
        const size_t len = strlen(m.mods.mod[i].name);
        FZ_REQUIRE(len >= 1 && len <= COOP_MODS_NAME_MAX, "a listed mod has a name of 1 to 23 characters");
        for (size_t k = 0; k < len; k++) FZ_REQUIRE((uint8_t)m.mods.mod[i].name[k] >= 0x20 && (uint8_t)m.mods.mod[i].name[k] < 0x7F && m.mods.mod[i].name[k] != '"', "a listed name is plain");
    }
    size_t k = coop_build_pack(out, sizeof out, &m);
    FZ_REQUIRE(k && k <= n, "a BUILD that parses packs again into no more than it came in");
    FZ_REQUIRE(coop_build_parse(out, k, &g) && g.version == m.version && !strcmp(g.label, m.label) && g.mods.known == m.mods.known &&
                   (!m.mods.known || (g.mods.whole == m.mods.whole && g.mods.count == m.mods.count && g.mods.shown == m.mods.shown && !memcmp(g.mods.mod, m.mods.mod, sizeof m.mods.mod))),
               "and it parses again to the same number, label and digest");
    if (m.mods.known) {   // the words for a pair that plays with these mods and with those of the next input
        uint8_t again[COOP_BUILD_BYTES + 8];
        CoopBuild other;
        size_t an = fz_bytes(f, again, sizeof again);
        CoopVersionWords w;
        if (coop_build_parse(again, an, &other) && other.mods.known && coop_mods_words(&other.mods, &m.mods, "WWWWWWWWWWWWWWWWWWWWWWWW", &w))
            FZ_REQUIRE(strlen(w.line1) <= COOP_VERSION_LINE && strlen(w.line2) <= COOP_VERSION_LINE && w.line1[0], "the words for two digests fit the tab");
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FzIn f = fz_in(data, size);
    switch (fz_u8(&f) % 9) {
    case 0: check_datagram(&f); break;
    case 1: check_sealed(&f); break;
    case 2: check_envelope(&f); break;
    case 3: check_pos(&f); break;
    case 4: check_event(&f); break;
    case 5: check_path(&f); break;
    case 8: check_build(&f); break;
    case 6: {
        uint8_t raw[160];
        size_t n = fz_bytes(&f, raw, sizeof raw);
        check_name(raw, n);
        check_secret(raw, n);
        break;
    }
    default: check_pack(&f); break;
    }
    return 0;
}
