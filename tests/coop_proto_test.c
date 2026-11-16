// host/coop_proto.c, the co-op wire format, without the game: compiled by tests/test_coop_proto.py with Monocypher.
//
//   coop_proto_test <tests/coop_vectors.txt>   every check below; exit 1 when one fails
//   coop_proto_test --sealed                   the "sealed" vectors' payloads, made by this codec (Python's standard
//                                              library has no XChaCha20-Poly1305: tests/test_coop_relay.py keeps them)
//
// 1. Known answers: XChaCha20-Poly1305 (Monocypher's own test vector); sealing and opening (the largest message round
//    trips; a changed byte, another sender, receiver or room key opens nothing); EdDSA signatures (a changed byte or
//    another key does not check); random secrets (every one valid, every symbol about as often), how one is shown.
// 2. The byte vectors of tests/coop_vectors.txt, which scripts/coop_relay.py is checked against too: every message
//    parses to its fields and packs to the same bytes, every datagram's tag verifies, and every malformed one is refused.
// 3. Random bytes and changed copies of valid datagrams into every parser: nothing crashes, a POS that parses packs to the
//    same bytes, and a changed datagram's tag does not verify.
// 4. The POS counter (coop_pos_fresh): a pose sent again or older is dropped, also 35000 poses back; another session in
//    the member id starts again; a pose forged far ahead holds the sender's own out for COOP_POS_QUIET_MS only.
// 5. The PATH message (COOP_K_PATH, the candidate exchange of co-op's optional direct connections): known answers for each
//    operation made by hand from coop_proto.h's description, every message that parses packs to the same bytes, and every
//    truncated, lengthened, changed or out-of-range one is refused.
// 6. The BUILD message (COOP_K_BUILD, the co-op version): a known answer, the fields a later build may append, every refused or
//    reduced input, the verdict of two numbers and the words a player gets (exact texts, and no line over 72 characters).
// 7. The mods digest BUILD carries after its label (docs/coop.md, "Mods"): a known answer made by hand, every malformed or reduced
//    block, the verdict of two digests, the words a player gets for each kind of difference (exact texts, and no line over 72
//    characters for any name) and random digests into every function.
// 8. The POS flags: EVENT (16), a game that is playing an event (a cutscene, a conversation) says where its Link stood when it began and
//    that the place holds. It needs a place (IN_WORLD, not SLOW), no other flag bit is read, and the co-op version moved with it.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_proto.h"
#include "monocypher.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL coop_proto: "); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)
#define FAIL_RET(...) do { CHECK(0, __VA_ARGS__); return; } while (0)

static const char ROOM_SECRET[] = "H7K3WMBCDFGH234567";   // tests/coop_vectors.txt's room

// ---- hex and a random source

static int hex_digit(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

// "-" is empty. The bytes into out (cap), their count, -1 when text is not hex or does not fit.
static int unhex(const char *text, uint8_t *out, size_t cap) {
    if (!text) return -1;
    if (!strcmp(text, "-")) return 0;
    size_t n = strlen(text);
    if (n % 2 || n / 2 > cap) return -1;
    for (size_t i = 0; i < n / 2; i++) {
        int a = hex_digit(text[2 * i]), b = hex_digit(text[2 * i + 1]);
        if (a < 0 || b < 0) return -1;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return (int)(n / 2);
}

static void print_hex(const uint8_t *p, size_t n) {
    if (!n) fputs("-", stdout);
    for (size_t i = 0; i < n; i++) printf("%02x", p[i]);
}

static uint64_t rng_state = 0x9E3779B97F4A7C15ull;
static uint32_t rnd32(void) {
    rng_state ^= rng_state >> 12, rng_state ^= rng_state << 25, rng_state ^= rng_state >> 27;
    return (uint32_t)((rng_state * 0x2545F4914F6CDD1Dull) >> 32);
}

// ---- 1. known answers, sealing, signatures, secrets

static void check_crypto(void) {
    // XChaCha20-Poly1305 (the library's lock) against a known answer from the library's own test vectors
    uint8_t key[32], nonce[24], out[17], ct[1];
    unhex("8019e8999c815c5723dbfbde05e6c71f118afc0dedb5b9f8dea398b2d764bca6", key, 32);
    unhex("8dfc023a9821939d389e38a072cf1b413bb1517c3fe83abe", nonce, 24);
    unhex("374190382975907a68e8a341faa0772aa0", out, 17);
    uint8_t plain = 0x86, tag[16];
    crypto_aead_lock(ct, tag, key, nonce, NULL, 0, &plain, 1);
    CHECK(!memcmp(tag, out, 16) && ct[0] == out[16], "XChaCha20-Poly1305 known answer");

    // seal and open: the largest message round trips; a changed byte, another sender, receiver or key opens nothing
    uint8_t lk[COOP_KEY_LEN], mk[COOP_MSG_KEY_LEN], other[COOP_MSG_KEY_LEN];
    coop_room_keys(ROOM_SECRET, lk, mk);
    coop_room_keys("23BCDF23BCDF23BCDF", NULL, other);
    static uint8_t msg[COOP_MAX_MESSAGE], box[COOP_MAX_PAYLOAD], got[COOP_MAX_PAYLOAD];
    for (size_t i = 0; i < sizeof msg; i++) msg[i] = (uint8_t)(i * 13);
    size_t n = coop_seal(box, sizeof box, mk, 3, COOP_DST_ALL, 0x1234, 77, 0x42, msg, sizeof msg), ng = 0;
    uint8_t kind = 0;
    CHECK(n == COOP_MAX_PAYLOAD, "the largest message fills a datagram (%u)", (unsigned)n);
    CHECK(!coop_seal(box, sizeof box, mk, 3, COOP_DST_ALL, 1, 1, 0x42, msg, sizeof msg + 1), "a larger one is refused");
    CHECK(coop_open(box, n, mk, 3, COOP_DST_ALL, &kind, got, sizeof got, &ng) && kind == 0x42 && ng == sizeof msg && !memcmp(got, msg, ng),
          "sealed and opened");
    int opened = 0;
    for (size_t i = 0; i < n; i += 37) {
        box[i] ^= 0x10;
        opened += coop_open(box, n, mk, 3, COOP_DST_ALL, &kind, got, sizeof got, &ng);
        box[i] ^= 0x10;
    }
    CHECK(!opened, "a changed byte anywhere opens nothing (%d did)", opened);
    CHECK(!coop_open(box, n, mk, 4, COOP_DST_ALL, &kind, got, sizeof got, &ng) && !coop_open(box, n, mk, 3, 2, &kind, got, sizeof got, &ng) &&
              !coop_open(box, n, other, 3, COOP_DST_ALL, &kind, got, sizeof got, &ng),
          "another sender, receiver or room key opens nothing");

    // signatures: a signature checks with its key, not with another, and not over a changed message
    uint8_t seed[32], sk[COOP_SK_LEN], pk[COOP_PK_LEN], sk2[COOP_SK_LEN], pk2[COOP_PK_LEN], sig[COOP_SIG_LEN];
    for (int i = 0; i < 32; i++) seed[i] = (uint8_t)(i * 7 + 1);
    coop_sign_keypair(seed, sk, pk);
    seed[0] ^= 1;
    coop_sign_keypair(seed, sk2, pk2);
    coop_sign(sig, sk, msg, 200);
    int good = coop_sign_check(sig, pk, msg, 200), other_key = coop_sign_check(sig, pk2, msg, 200);
    msg[100] ^= 1;
    int changed = coop_sign_check(sig, pk, msg, 200);
    msg[100] ^= 1;
    sig[5] ^= 1;
    int bad_sig = coop_sign_check(sig, pk, msg, 200);
    CHECK(good && !other_key && !changed && !bad_sig, "EdDSA: a signature checks (%d), with another key (%d), over a changed message (%d), "
          "changed itself (%d)", good, other_key, changed, bad_sig);

    // secrets: from random bytes, every one valid, every symbol about as often
    unsigned counts[27] = {0}, made = 0;
    for (int i = 0; i < 2000; i++) {
        uint8_t r[32];
        char s[COOP_SECRET_LEN + 1], again[COOP_SECRET_LEN + 1];
        for (int k = 0; k < 32; k++) r[k] = (uint8_t)rnd32();
        if (!coop_secret_from_random(r, s)) continue;
        made++;
        CHECK(coop_secret_normalize(s, again) && !strcmp(s, again), "a new secret is one");
        for (int k = 0; k < COOP_SECRET_LEN; k++) counts[strchr("23456789BCDFGHJKMNPRSTVWXYZ", s[k]) - "23456789BCDFGHJKMNPRSTVWXYZ"]++;
    }
    unsigned lo = ~0u, hi = 0;
    for (int k = 0; k < 27; k++) lo = counts[k] < lo ? counts[k] : lo, hi = counts[k] > hi ? counts[k] : hi;
    CHECK(made > 1990 && lo > hi * 3 / 4, "random secrets: %u made, symbols %u..%u times", made, lo, hi);
    char text[COOP_SECRET_TEXT + 1], shortened[8];
    coop_secret_format(ROOM_SECRET, text);
    coop_secret_short(ROOM_SECRET, shortened);
    CHECK(!strcmp(text, "H7K3WM-BCDFGH-234567") && !strcmp(shortened, "H7K\xe2\x80\xa6"), "a secret is shown %s, logged %s", text, shortened);
}

// ---- 2. the byte vectors

static char *next_token(char **at) {
    char *p = *at;
    while (*p == ' ') p++;
    if (!*p) return NULL;
    char *start = p;
    while (*p && *p != ' ') p++;
    if (*p) *p++ = 0;
    *at = p;
    return start;
}

// "id:flags:session:namehex" entries into r; their count, -1 when malformed.
static int entries_parse(char **at, CoopRoster *r) {
    memset(r, 0, sizeof *r);
    char *t;
    while ((t = next_token(at))) {
        unsigned id, flags;
        unsigned long long session;
        char name_hex[80];
        if (r->n >= COOP_MAX_MEMBERS || sscanf(t, "%u:%u:%llx:%79s", &id, &flags, &session, name_hex) != 4) return -1;
        uint8_t raw[40];
        int k = unhex(name_hex, raw, sizeof raw);
        if (k < 0 || k > COOP_NAME_MAX) return -1;
        r->m[r->n].id = (uint8_t)id, r->m[r->n].flags = (uint8_t)flags, r->m[r->n].session = session;
        memcpy(r->m[r->n].name, raw, (size_t)k);
        r->n++;
    }
    return r->n;
}

static int roster_equal(const CoopRoster *a, const CoopRoster *b) {
    if (a->n != b->n) return 0;
    for (int i = 0; i < a->n; i++)
        if (a->m[i].id != b->m[i].id || a->m[i].flags != b->m[i].flags || a->m[i].session != b->m[i].session || strcmp(a->m[i].name, b->m[i].name))
            return 0;
    return 1;
}

static uint64_t hex64(const char *t) { return t ? strtoull(t, NULL, 16) : 0; }

static void check_vector(const char *kind, char *rest, int line) {
    static uint8_t a[1300], b[1300], c[1300];
    char *name = next_token(&rest);
    if (!name) FAIL_RET("vector line %d: no name", line);
    if (!strcmp(kind, "tag")) {   // tag <name> <key> <message> <BLAKE2b-64>: the datagram tag's primitive, keyed BLAKE2b with 8 bytes out
        int kn = unhex(next_token(&rest), a, 64), mn = unhex(next_token(&rest), b, sizeof b), tn = unhex(next_token(&rest), c, 8);
        uint8_t tag[8];
        if (kn < 0 || mn < 0 || tn != 8) FAIL_RET("vector line %d: bad tag line", line);
        crypto_blake2b_keyed(tag, 8, a, (size_t)kn, b, (size_t)mn);
        CHECK(!memcmp(tag, c, 8), "vector tag %s (line %d)", name, line);
    } else if (!strcmp(kind, "secret")) {   // secret <canonical|-> <text, the rest of the line>
        char out[COOP_SECRET_LEN + 1] = "";
        int ok = coop_secret_normalize(rest, out);
        CHECK(!strcmp(name, "-") ? !ok : ok && !strcmp(out, name), "vector secret \"%s\" is %s (line %d)", rest, name, line);
    } else if (!strcmp(kind, "keys")) {
        uint8_t lk[COOP_KEY_LEN], mk[COOP_MSG_KEY_LEN];
        coop_room_keys(name, lk, mk);
        CHECK(unhex(next_token(&rest), a, 16) == 16 && !memcmp(lk, a, 16) && unhex(next_token(&rest), b, 32) == 32 && !memcmp(mk, b, 32),
              "vector keys %s (line %d)", name, line);
    } else if (!strcmp(kind, "dgram") || !strcmp(kind, "badtag")) {
        int bad = !strcmp(kind, "badtag");
        char *secret = next_token(&rest), *tok[7] = {0}, *dg;
        if (!bad)
            for (int i = 0; i < 7; i++) tok[i] = next_token(&rest);
        dg = next_token(&rest);
        int n = unhex(dg, a, sizeof a);
        CoopHdr h;
        const uint8_t *payload;
        if (!secret || (!bad && !tok[6]) || n < 0 || !coop_dgram_parse(a, (size_t)n, &h, &payload))
            FAIL_RET("vector %s %s does not parse (line %d)", kind, name, line);
        uint8_t key[COOP_KEY_LEN];
        int keyed = strcmp(secret, "-") != 0;
        if (keyed) coop_room_keys(secret, key, NULL);
        if (bad) {
            CHECK(!coop_dgram_verify(a, (size_t)n, key), "vector badtag %s verifies (line %d)", name, line);
            return;
        }
        int pn = unhex(tok[6], b, sizeof b);
        CHECK(h.ver == atoi(tok[0]) && h.type == atoi(tok[1]) && h.room == (uint32_t)strtoull(tok[2], NULL, 10) && h.src == atoi(tok[3]) &&
                  h.dst == atoi(tok[4]) && h.seq == (uint32_t)strtoull(tok[5], NULL, 10) && pn == (int)h.len && (!pn || !memcmp(payload, b, (size_t)pn)),
              "vector dgram %s: header fields (line %d)", name, line);
        CHECK(keyed ? coop_dgram_verify(a, (size_t)n, key) : coop_dgram_tag_zero(a), "vector dgram %s: tag (line %d)", name, line);
        size_t k = coop_dgram_pack(c, sizeof c, &h, b, (size_t)(pn < 0 ? 0 : pn), keyed ? key : NULL);
        CHECK(k == (size_t)n && !memcmp(c, a, k), "vector dgram %s: packs to the same bytes (line %d)", name, line);
    } else if (!strcmp(kind, "connect")) {
        // connect <name> <intent> <flags> <locator> <cid> <session> <nonce> <namehex|-> <cookie> <token> <payload>
        char *t[10];
        for (int i = 0; i < 10; i++) t[i] = next_token(&rest);
        if (!t[9]) FAIL_RET("vector connect %s is cut (line %d)", name, line);
        uint8_t loc[16], cookie[16], token[16];
        int pn = unhex(t[9], a, sizeof a), nn = unhex(t[6], b, 32);
        CoopConnect cn;
        if (pn < 0 || nn < 0 || unhex(t[2], loc, 16) != 16 || unhex(t[7], cookie, 16) != 16 || unhex(t[8], token, 16) != 16 ||
            !coop_connect_parse(a, (size_t)pn, &cn))
            FAIL_RET("vector connect %s does not parse (line %d)", name, line);
        CHECK(cn.intent == atoi(t[0]) && cn.flags == atoi(t[1]) && !memcmp(cn.locator, loc, 16) && cn.client_id == hex64(t[3]) &&
                  cn.session == hex64(t[4]) && cn.nonce == hex64(t[5]) && strlen(cn.name) == (size_t)nn && !memcmp(cn.name, b, (size_t)nn) &&
                  !memcmp(cn.cookie, cookie, 16) && !memcmp(cn.token, token, 16),
              "vector connect %s: fields (line %d)", name, line);
        size_t k = coop_connect_pack(c, sizeof c, &cn);
        CHECK(k == (size_t)pn && !memcmp(c, a, k), "vector connect %s: packs to the same bytes (line %d)", name, line);
    } else if (!strcmp(kind, "challenge")) {
        char *payload = next_token(&rest), *nonce = next_token(&rest), *cookie = next_token(&rest);
        int pn = unhex(payload, a, sizeof a);
        uint64_t got;
        uint8_t ck[16], want[16];
        CHECK(pn > 0 && unhex(cookie, want, 16) == 16 && coop_challenge_parse(a, (size_t)pn, &got, ck) && got == hex64(nonce) && !memcmp(ck, want, 16) &&
                  coop_challenge_pack(c, sizeof c, got, ck) == (size_t)pn && !memcmp(c, a, (size_t)pn),
              "vector challenge %s (line %d)", name, line);
    } else if (!strcmp(kind, "roster") || !strcmp(kind, "joined")) {
        int joined = !strcmp(kind, "joined");
        char *payload = next_token(&rest);
        int pn = unhex(payload, a, sizeof a);
        char *member = joined ? next_token(&rest) : NULL, *nonce = joined ? next_token(&rest) : NULL, *token = joined ? next_token(&rest) : NULL;
        CoopRoster want;
        if (pn < 0 || entries_parse(&rest, &want) < 0 || (joined && !token)) FAIL_RET("vector %s %s is malformed (line %d)", kind, name, line);
        if (joined) {
            CoopJoined j;
            uint8_t tk[16];
            CHECK(unhex(token, tk, 16) == 16 && coop_joined_parse(a, (size_t)pn, &j) && j.member == atoi(member) && j.nonce == hex64(nonce) &&
                      !memcmp(j.token, tk, 16) && roster_equal(&j.roster, &want),
                  "vector joined %s: fields (line %d)", name, line);
            size_t k = coop_joined_pack(c, sizeof c, &j);
            CHECK(k == (size_t)pn && !memcmp(c, a, k), "vector joined %s: packs to the same bytes (line %d)", name, line);
        } else {
            CoopRoster r;
            size_t used = 0;
            CHECK(coop_roster_parse(a, (size_t)pn, &r, &used) && used == (size_t)pn && roster_equal(&r, &want), "vector roster %s: fields (line %d)", name, line);
            size_t k = coop_roster_pack(c, sizeof c, &r);
            CHECK(k == (size_t)pn && !memcmp(c, a, k), "vector roster %s: packs to the same bytes (line %d)", name, line);
        }
    } else if (!strcmp(kind, "error")) {
        char *payload = next_token(&rest), *reason = next_token(&rest), *nonce = next_token(&rest), *text = next_token(&rest);
        int pn = unhex(payload, a, sizeof a), tn = unhex(text, b, 64);
        CoopError e;
        if (!reason || pn < 0 || tn < 0 || !coop_error_parse(a, (size_t)pn, &e)) FAIL_RET("vector error %s does not parse (line %d)", name, line);
        CHECK(e.reason == atoi(reason) && e.nonce == hex64(nonce) && strlen(e.text) == (size_t)tn && !memcmp(e.text, b, (size_t)tn),
              "vector error %s: fields (line %d)", name, line);
        size_t k = coop_error_pack(c, sizeof c, &e);
        CHECK(k == (size_t)pn && !memcmp(c, a, k), "vector error %s: packs to the same bytes (line %d)", name, line);
    } else if (!strcmp(kind, "kick")) {
        char *payload = next_token(&rest), *member = next_token(&rest), *session = next_token(&rest);
        int pn = unhex(payload, a, sizeof a);
        uint8_t m;
        uint64_t s;
        CHECK(member && pn > 0 && coop_kick_parse(a, (size_t)pn, &m, &s) && m == atoi(member) && s == hex64(session) &&
                  coop_kick_pack(c, sizeof c, m, s) == (size_t)pn && !memcmp(c, a, (size_t)pn),
              "vector kick %s (line %d)", name, line);
    } else if (!strcmp(kind, "sealed")) {
        // sealed <name> <secret> <src> <dst> <session> <counter> <kind> <message> <payload>
        char *t[8];
        for (int i = 0; i < 8; i++) t[i] = next_token(&rest);
        if (!t[7]) FAIL_RET("vector sealed %s is cut (line %d)", name, line);
        uint8_t mk[COOP_MSG_KEY_LEN], got_kind = 0;
        coop_room_keys(t[0], NULL, mk);
        int mn = unhex(t[6], b, sizeof b), pn = unhex(t[7], a, sizeof a);
        size_t ng = 0;
        uint8_t src = (uint8_t)atoi(t[1]), dst = (uint8_t)atoi(t[2]), kd = (uint8_t)strtoul(t[5], NULL, 0);
        if (mn < 0 || pn < 0) FAIL_RET("vector sealed %s is malformed (line %d)", name, line);
        CHECK(coop_open(a, (size_t)pn, mk, src, dst, &got_kind, c, sizeof c, &ng) && got_kind == kd && ng == (size_t)mn && !memcmp(c, b, ng),
              "vector sealed %s opens (line %d)", name, line);
        size_t k = coop_seal(c, sizeof c, mk, src, dst, hex64(t[3]), (uint32_t)strtoul(t[4], NULL, 0), kd, b, (size_t)mn);
        CHECK(k == (size_t)pn && !memcmp(c, a, k), "vector sealed %s: seals to the same bytes (line %d)", name, line);
    } else if (!strcmp(kind, "pos")) {
        // pos ... <yaw> <sword> <shield> <hands> <tunic> <boots> <mask> <health> <maximum> <node hex:frame>...
        char *payload = next_token(&rest), *pseq = next_token(&rest), *t_ms = next_token(&rest), *flags = next_token(&rest);
        char *area = next_token(&rest), *f[4];
        for (int i = 0; i < 4; i++) f[i] = next_token(&rest);
        char *gear[3], *outfit[3];
        for (int i = 0; i < 3; i++) gear[i] = next_token(&rest);
        for (int i = 0; i < 3; i++) outfit[i] = next_token(&rest);
        char *health = next_token(&rest), *maximum = next_token(&rest);
        int pn = unhex(payload, a, sizeof a), an = area ? unhex(area, b, COOP_POS_TEXT) : -1;
        CoopPos p;
        if (pn < 0 || an < 0 || !f[3] || !gear[2] || !outfit[2] || !health || !maximum) FAIL_RET("vector pos %s does not parse (line %d)", name, line);
        if (!coop_pos_parse(a, (size_t)pn, &p)) FAIL_RET("vector pos %s: does not parse (line %d)", name, line);
        int ok = p.pseq == (uint32_t)strtoul(pseq, NULL, 10) && p.t_ms == (uint32_t)strtoul(t_ms, NULL, 10) && p.flags == atoi(flags) &&
                 strlen(p.area) == (size_t)an && !memcmp(p.area, b, (size_t)an) && p.pos[0] == strtof(f[0], NULL) &&
                 p.pos[1] == strtof(f[1], NULL) && p.pos[2] == strtof(f[2], NULL) && p.yaw == strtof(f[3], NULL);
        ok &= p.sword == atoi(gear[0]) && p.shield == atoi(gear[1]) && p.hands == atoi(gear[2]);
        ok &= p.tunic == atoi(outfit[0]) && p.boots == atoi(outfit[1]) && p.mask == atoi(outfit[2]);
        ok &= p.health_q == atoi(health) && p.max_health_q == atoi(maximum);
        int ns = 0;
        for (char *s; (s = next_token(&rest)); ns++) {
            char *colon = strchr(s, ':');
            if (!colon || ns >= COOP_POS_SLOTS) FAIL_RET("vector pos %s: bad slot %s (line %d)", name, s, line);
            *colon = 0;
            int nn = unhex(s, c, COOP_POS_TEXT);
            ok &= nn >= 0 && strlen(p.slot[ns].node) == (size_t)nn && !memcmp(p.slot[ns].node, c, (size_t)nn) &&
                  p.slot[ns].frame == strtof(colon + 1, NULL);
        }
        CHECK(ok && p.nslots == ns, "vector pos %s: fields (line %d)", name, line);
        size_t k = coop_pos_pack(c, sizeof c, &p);
        CHECK(k == (size_t)pn && !memcmp(c, a, k), "vector pos %s: packs to the same bytes (line %d)", name, line);
    } else if (!strcmp(kind, "reject")) {
        char *what = name, *nm = next_token(&rest), *bytes = next_token(&rest);
        int n = unhex(bytes, a, sizeof a);
        if (!nm || n < 0) FAIL_RET("vector reject %s: bad line (line %d)", what, line);
        CoopHdr h;
        const uint8_t *p;
        CoopConnect cn;
        CoopRoster r;
        CoopJoined j;
        CoopError e;
        CoopPos pos;
        uint64_t u64;
        uint32_t u32;
        uint8_t u8, ck[16];
        int parsed;
        if (!strcmp(what, "dgram")) parsed = coop_dgram_parse(a, (size_t)n, &h, &p);
        else if (!strcmp(what, "connect")) parsed = coop_connect_parse(a, (size_t)n, &cn);
        else if (!strcmp(what, "challenge")) parsed = coop_challenge_parse(a, (size_t)n, &u64, ck);
        else if (!strcmp(what, "roster")) parsed = coop_roster_parse(a, (size_t)n, &r, NULL);
        else if (!strcmp(what, "joined")) parsed = coop_joined_parse(a, (size_t)n, &j);
        else if (!strcmp(what, "error")) parsed = coop_error_parse(a, (size_t)n, &e);
        else if (!strcmp(what, "kick")) parsed = coop_kick_parse(a, (size_t)n, &u8, &u64);
        else if (!strcmp(what, "pos")) parsed = coop_pos_parse(a, (size_t)n, &pos);
        else if (!strcmp(what, "sealed")) parsed = coop_envelope_peek(a, (size_t)n, &u64, &u32);
        else FAIL_RET("vector reject: unknown parser %s (line %d)", what, line);
        CHECK(!parsed, "vector reject %s %s parses (line %d)", what, nm, line);
    } else {
        CHECK(0, "vector line %d: unknown kind %s", line, kind);
    }
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 1 << 16, n = 0;
    char *text = malloc(cap);
    for (size_t got; text && (got = fread(text + n, 1, cap - n - 1, f)) > 0;) {
        n += got;
        if (n + 1 == cap) text = realloc(text, cap *= 2);
    }
    fclose(f);
    if (text) text[n] = 0;
    return text;
}

static int check_vectors(const char *path) {
    char *text = read_file(path);
    if (!text) {
        CHECK(0, "cannot read the vectors file %s", path);
        return 0;
    }
    int lines = 0, line = 0;
    for (char *p = text, *next; *p; p = next, line++) {
        next = strchr(p, '\n');
        if (next) *next++ = 0;
        else next = p + strlen(p);
        size_t len = strlen(p);
        if (len && p[len - 1] == '\r') p[len - 1] = 0;   // (a checkout with CRLF line endings)
        if (!*p || *p == '#') continue;
        char *rest = p;
        char *kind = next_token(&rest);
        if (!kind) continue;
        check_vector(kind, rest, line + 1);
        lines++;
    }
    free(text);
    CHECK(lines > 60, "the vectors file has %d lines of vectors", lines);
    printf("coop_proto: %d byte vectors checked\n", lines);
    return lines;
}

// ---- 3. random bytes into every parser

static void check_fuzz(void) {
    static uint8_t buf[1400], out[1400], opened[1400];
    uint8_t key[COOP_KEY_LEN], mk[COOP_MSG_KEY_LEN];
    coop_room_keys(ROOM_SECRET, key, mk);
    uint8_t seeds[8][400];
    size_t seed_len[8];
    CoopRoster r = {.n = 2};
    r.m[0] = (CoopMemberInfo){1, COOP_FLAG_MAKER, 5, "Alice"}, r.m[1] = (CoopMemberInfo){2, 1, 6, "Bob"};
    uint8_t payload[400];
    CoopHdr h = {.ver = COOP_PROTO, .room = 7, .src = 1, .dst = 2, .seq = 5};
    size_t n = coop_roster_pack(payload, sizeof payload, &r);
    h.type = COOP_T_ROSTER, seed_len[0] = coop_dgram_pack(seeds[0], sizeof seeds[0], &h, payload, n, key);
    CoopJoined j = {.member = 2, .nonce = 9, .roster = r};
    n = coop_joined_pack(payload, sizeof payload, &j);
    h.type = COOP_T_JOINED, seed_len[1] = coop_dgram_pack(seeds[1], sizeof seeds[1], &h, payload, n, key);
    CoopConnect c = {.intent = 2, .client_id = 99, .session = 3, .nonce = 4};
    memcpy(c.locator, key, sizeof key);
    strcpy(c.name, "Bob");
    n = coop_connect_pack(payload, sizeof payload, &c);
    h.type = COOP_T_CONNECT, seed_len[2] = coop_dgram_pack(seeds[2], sizeof seeds[2], &h, payload, n, key);
    CoopError e = {.reason = 1, .nonce = 4};
    strcpy(e.text, "no such room");
    n = coop_error_pack(payload, sizeof payload, &e);
    h.type = COOP_T_ERROR, seed_len[3] = coop_dgram_pack(seeds[3], sizeof seeds[3], &h, payload, n, key);
    n = coop_seal(payload, sizeof payload, mk, 1, 2, 5, 1, COOP_K_TEST, "hello", 5);
    h.type = COOP_T_DATA, seed_len[4] = coop_dgram_pack(seeds[4], sizeof seeds[4], &h, payload, n, key);
    h.type = COOP_T_PONG, seed_len[5] = coop_dgram_pack(seeds[5], sizeof seeds[5], &h, "abcd", 4, key);
    n = coop_kick_pack(payload, sizeof payload, 2, 6);
    h.type = COOP_T_KICK, seed_len[6] = coop_dgram_pack(seeds[6], sizeof seeds[6], &h, payload, n, key);
    CoopPos pos = {.pseq = 7, .t_ms = 1000, .flags = COOP_POS_IN_WORLD, .area = "HyruleField", .pos = {1, 2, 3}, .nslots = 2,
                   .slot = {{"Walk", 12}, {"Lower_Walk", 3.5f}}};
    n = coop_pos_pack(payload, sizeof payload, &pos);   // a POS as the payload, so that changed copies reach its parser
    h.type = COOP_T_DATA, seed_len[7] = coop_dgram_pack(seeds[7], sizeof seeds[7], &h, payload, n, key);
    long parsed = 0, tag_ok = 0, open_ok = 0, changed = 0, changed_ok = 0;
    for (int it = 0; it < 400000; it++) {
        size_t len;
        int mode = it % 4, s = -1;
        if (mode == 0) {   // random bytes
            len = rnd32() % 1300;
            for (size_t i = 0; i < len; i++) buf[i] = (uint8_t)(rnd32() % 5 ? rnd32() : 0);
        } else {           // a valid datagram with bytes changed, or cut short
            s = (int)(rnd32() % 8);
            len = seed_len[s];
            memcpy(buf, seeds[s], len);
            for (unsigned k = rnd32() % 4; k && len; k--) buf[rnd32() % len] = (uint8_t)rnd32();
            if (mode == 3) len = rnd32() % (len + 1);
        }
        CoopHdr hh;
        const uint8_t *p;
        if (!coop_dgram_parse(buf, len, &hh, &p)) {
            p = buf, hh.len = (uint16_t)len;   // the payload parsers on whatever bytes there are
        } else {
            parsed++;
            int ok = coop_dgram_verify(buf, len, key);
            tag_ok += ok;
            if (s >= 0 && (len != seed_len[s] || memcmp(buf, seeds[s], len))) changed++, changed_ok += ok;
        }
        CoopConnect cn;
        CoopRoster rr;
        CoopJoined jj;
        CoopError ee;
        uint32_t v;
        uint64_t s64;
        uint8_t kind, ck[16];
        size_t no;
        char nameb[COOP_NAME_MAX + 1], secretb[COOP_SECRET_LEN + 1];
        if (coop_connect_parse(p, hh.len, &cn)) coop_connect_pack(out, sizeof out, &cn);
        if (coop_roster_parse(p, hh.len, &rr, NULL)) coop_roster_pack(out, sizeof out, &rr);
        if (coop_joined_parse(p, hh.len, &jj)) coop_joined_pack(out, sizeof out, &jj);
        if (coop_error_parse(p, hh.len, &ee)) coop_error_pack(out, sizeof out, &ee);
        if (coop_challenge_parse(p, hh.len, &s64, ck)) coop_challenge_pack(out, sizeof out, s64, ck);
        coop_kick_parse(p, hh.len, &kind, &s64);
        coop_u32_parse(p, hh.len, &v);
        coop_envelope_peek(p, hh.len, &s64, &v);
        CoopPos pp;   // a POS that parses packs to the same bytes: nothing in it is dropped or changed on the way in
        if (coop_pos_parse(p, hh.len, &pp))
            CHECK(coop_pos_pack(out, sizeof out, &pp) == hh.len && !memcmp(out, p, hh.len), "a POS that parses packs to other bytes");
        open_ok += coop_open(p, hh.len, mk, hh.src, hh.dst, &kind, opened, sizeof opened, &no);
        coop_name_clean(nameb, sizeof nameb, p, hh.len);
        char text[40];
        size_t tl = len < sizeof text - 1 ? len : sizeof text - 1;
        memcpy(text, buf, tl);
        text[tl] = 0;
        coop_secret_normalize(text, secretb);
    }
    CHECK(parsed > 1000, "the fuzz reached the payload parsers (%ld datagrams parsed)", parsed);
    CHECK(changed > 1000 && !changed_ok, "a changed datagram's tag no longer verifies (%ld of %ld did)", changed_ok, changed);
    printf("coop_proto: parser fuzz: 400000 inputs, %ld parsed as datagrams (%ld tags verified, %ld changed copies, none verified), "
           "%ld sealed messages opened (unchanged copies)\n", parsed, tag_ok, changed, open_ok);
}

// ---- 4. the POS counter

// The session can deliver a message again, so a pose sent again or recorded earlier in the session must not move a puppet
// back, also in a session long enough for a 16-bit counter to wrap; the first poses of another session in the member id
// are taken whatever their counter; and a pose forged far ahead keeps the sender's own out only until nothing was taken
// for COOP_POS_QUIET_MS.
static void check_pos_counter(void) {
    CoopPosSeen s;
    memset(&s, 0, sizeof s);
    const uint64_t s1 = 0x5e55000000000001ull, s2 = 0x5e55000000000002ull;
    uint64_t t = 1000;
    int took = 0;
    for (uint32_t c = 1; c <= 200; c++, t += 67) took += coop_pos_fresh(&s, s1, c, t) != 0;
    CHECK(took == 200, "POS counter: of 200 poses of one session in order, %d are taken", took);
    int again = coop_pos_fresh(&s, s1, 200, t), older = coop_pos_fresh(&s, s1, 150, t + 10);
    CHECK(!again && !older, "POS counter: a pose sent again (%d) or an older one (%d) of the same session is taken", again, older);
    // another session in member id 1 (another player given it, or the member back in a new session) starts lower
    t += 67;
    int first = coop_pos_fresh(&s, s2, 1, t), second = coop_pos_fresh(&s, s2, 2, t + 67);
    CHECK(first && second, "POS counter: the first poses of another session in the same member id are not taken (%d %d)", first, second);
    // 40000 poses are 44 minutes at 15 a second: one recorded 35000 poses earlier stays older
    t += 134;
    int late = coop_pos_fresh(&s, s2, 40000, t), recorded = coop_pos_fresh(&s, s2, 5000, t + 67);
    CHECK(late && !recorded, "POS counter: after pose 40000 of a session, its pose 5000 sent again is taken (%d %d)", late, recorded);
    // a pose forged 30000 ahead (someone with the room's secret), then the sender's own every 67 ms
    t += 134;
    const uint64_t forged_at = t;
    int forged = coop_pos_fresh(&s, s2, 70000, t), held = 0, back = 0;
    uint64_t back_at = 0;
    uint32_t c = 40001;
    for (; c < 40001 + 15 * 6 && !back; c++) {
        t += 67;
        int f = coop_pos_fresh(&s, s2, c, t);
        if (f) back = f, back_at = t;
        else held++;
    }
    const long long waited = back ? (long long)(back_at - forged_at) : -1;   // -1: never taken again within 6 s
    CHECK(forged && back == 2 && waited >= COOP_POS_QUIET_MS && waited < COOP_POS_QUIET_MS + 67,
          "POS counter: after a pose forged 30000 ahead the sender's own are taken again %lld ms later (%d held out, start again %d), "
          "not %d to %d ms later", waited, held, back, COOP_POS_QUIET_MS, COOP_POS_QUIET_MS + 66);
    int next = coop_pos_fresh(&s, s2, c, t + 67);
    CHECK(next == 1, "POS counter: the sender's next pose after that is not taken (%d)", next);
    printf("coop_proto: POS counter: a pose sent again or older is dropped, also 35000 back; another session starts again; "
           "a pose forged 30000 ahead held the sender's own out %lld ms (%d poses)\n", waited, held);
}

// ---- the sealed vectors, for tests/test_coop_relay.py's SEALED table

// ---- 5. the PATH message

static const struct { const char *name, *hex; } path_known[] = {
    {"hello", "0101887766554433221100ffeeddccbbaa990302"},
    {"candidates", "0102887766554433221100ffeeddccbbaa9901416131377077417870774178707741787077417870774178707701020104c0a8010a0000000000000000000000007260ffff0f7e020620010db8000000000000000000000001409cfffe0f64"},
    {"probe", "0103887766554433221100ffeeddccbbaa99efbeadde03"},
    {"echo", "0104887766554433221100ffeeddccbbaa99efbeadde03"},
    {"close", "0105887766554433221100ffeeddccbbaa9904"},
};

static void check_path(void) {
    uint8_t want[512], got[512];
    CoopPathMsg m;
    // known answers: each parses to its fields and packs to the same bytes
    for (size_t i = 0; i < sizeof path_known / sizeof *path_known; i++) {
        const int wn = unhex(path_known[i].hex, want, sizeof want);
        CHECK(wn > 0 && coop_path_parse(want, (size_t)wn, &m), "PATH %s parses", path_known[i].name);
        CHECK(m.op == i + 1 && m.sender == 0x1122334455667788ull && m.receiver == 0x99aabbccddeeff00ull, "PATH %s: op and sessions", path_known[i].name);
        const size_t k = coop_path_pack(got, sizeof got, &m);
        CHECK(k == (size_t)wn && !memcmp(got, want, k), "PATH %s packs to the same bytes (%u of %d)", path_known[i].name, (unsigned)k, wn);
    }
    unhex(path_known[0].hex, want, sizeof want);
    coop_path_parse(want, 20, &m);
    CHECK(m.flags == COOP_PATH_F_DIRECT + COOP_PATH_F_HOSTS_RELAY && m.attempt == 2, "PATH hello: flags 3, attempt 2");
    unhex(path_known[1].hex, want, sizeof want);
    coop_path_parse(want, 95, &m);
    CHECK(m.attempt == 1 && !strcmp(m.ufrag, "Aa17") && !strcmp(m.pwd, "pwAxpwAxpwAxpwAxpwAxpw") && m.done == 1 && m.n == 2,
          "PATH candidates: attempt, credentials, done, count");
    CHECK(m.cand[0].type == COOP_CAND_HOST && m.cand[0].family == 4 && m.cand[0].ip[0] == 192 && m.cand[0].ip[3] == 10 && m.cand[0].port == 24690 &&
          m.cand[0].priority == 2114977791u, "PATH candidates: a host candidate on IPv4");
    CHECK(m.cand[1].type == COOP_CAND_SRFLX && m.cand[1].family == 6 && m.cand[1].ip[0] == 0x20 && m.cand[1].ip[15] == 1 && m.cand[1].port == 40000 &&
          m.cand[1].priority == 1678769919u, "PATH candidates: a server-reflexive candidate on IPv6");
    unhex(path_known[2].hex, want, sizeof want);
    coop_path_parse(want, 23, &m);
    CHECK(m.token == 0xdeadbeefu && m.attempt == 3, "PATH probe: token and attempt");

    // the largest message: eight candidates
    memset(&m, 0, sizeof m);
    m.op = COOP_PATH_CANDIDATES, m.sender = 1, m.receiver = 2, m.attempt = 7, m.n = COOP_PATH_MAX_CANDS;
    memcpy(m.ufrag, "abcd", 5), memcpy(m.pwd, "0123456789012345678901", 23);
    for (int i = 0; i < COOP_PATH_MAX_CANDS; i++) m.cand[i] = (CoopCand){.type = COOP_CAND_HOST, .family = 4, .ip = {10, 0, 0, (uint8_t)(i + 1)}, .port = (uint16_t)(2000 + i), .priority = 100u + (unsigned)i};
    const size_t big = coop_path_pack(got, sizeof got, &m);
    CHECK(big == 47 + 24 * COOP_PATH_MAX_CANDS && big <= COOP_MAX_MESSAGE, "PATH candidates with eight candidates is %u bytes, within a message (%d)", (unsigned)big, COOP_MAX_MESSAGE);
    CHECK(coop_path_parse(got, big, &m) && m.n == COOP_PATH_MAX_CANDS && m.cand[7].port == 2007, "and parses");
    m.n = COOP_PATH_MAX_CANDS + 1;
    CHECK(!coop_path_pack(got, sizeof got, &m), "nine candidates are not packed");
    CHECK(!coop_path_pack(got, 10, &m), "a buffer too small takes nothing");

    // refused: every length but the right one, and every changed field that makes it meaningless
    int refused = 0, tried = 0;
    for (size_t i = 0; i < sizeof path_known / sizeof *path_known; i++) {
        const int wn = unhex(path_known[i].hex, want, sizeof want);
        for (int cut = 0; cut < wn; cut++) tried++, refused += !coop_path_parse(want, (size_t)cut, &m);
        want[wn] = 0;
        tried++, refused += !coop_path_parse(want, (size_t)wn + 1, &m);
        for (int at = 0; at < wn; at++) {
            uint8_t bad[512];
            memcpy(bad, want, (size_t)wn);
            const char *field = NULL;
            if (at == 0) bad[0] = 2, field = "version";
            if (at == 1) bad[1] = 0, field = "operation 0";
            if (at == 1 && i == 0) bad[1] = 6, field = "operation 6";
            if (!field) continue;
            tried++, refused += !coop_path_parse(bad, (size_t)wn, &m);
        }
    }
    CHECK(refused == tried, "PATH: every truncated, lengthened or wrongly versioned message is refused (%d of %d)", refused, tried);
    struct { const char *what; size_t at; uint8_t value; } edits[] = {
        {"flags with a bit this version does not know", 18, 0x07}, {"attempt 0 in a hello", 19, 0},
    };
    unhex(path_known[0].hex, want, sizeof want);
    for (size_t i = 0; i < sizeof edits / sizeof *edits; i++) {
        uint8_t bad[64];
        memcpy(bad, want, 20);
        bad[edits[i].at] = edits[i].value;
        CHECK(!coop_path_parse(bad, 20, &m), "PATH hello with %s is refused", edits[i].what);
    }
    unhex(path_known[1].hex, want, sizeof want);
    struct { const char *what; size_t at; uint8_t value; } cedits[] = {
        {"attempt 0", 18, 0}, {"a space in the credentials' user fragment", 19, ' '}, {"a dash in the password", 25, '-'}, {"done 2", 47 - 2, 2},
        {"nine candidates", 47 - 1, 9}, {"candidate type 3", 47, 3}, {"candidate type 0", 47, 0}, {"candidate family 5", 48, 5},
        {"port 0 (low byte)", 47 + 18, 0}, {"an IPv4 address with bytes past its fourth", 47 + 2 + 4, 1},
    };
    for (size_t i = 0; i < sizeof cedits / sizeof *cedits; i++) {
        uint8_t bad[512];
        memcpy(bad, want, 95);
        bad[cedits[i].at] = cedits[i].value;
        if (!strcmp(cedits[i].what, "port 0 (low byte)")) bad[47 + 19] = 0;
        CHECK(!coop_path_parse(bad, 95, &m), "PATH candidates with %s is refused", cedits[i].what);
    }
    // random bytes and changed copies: nothing crashes, and what parses packs to the same bytes
    int parsed = 0;
    for (int it = 0; it < 200000; it++) {
        uint8_t buf[300];
        const size_t n = (size_t)(rnd32() % 280);
        if (it % 2) {
            const int wn = unhex(path_known[(size_t)it / 2 % (sizeof path_known / sizeof *path_known)].hex, buf, sizeof buf);
            for (int k = 0; k < 1 + (int)(rnd32() % 3); k++) buf[rnd32() % (uint32_t)wn] = (uint8_t)rnd32();
            if (coop_path_parse(buf, (size_t)wn, &m)) {
                parsed++;
                uint8_t back[512];
                size_t bk = coop_path_pack(back, sizeof back, &m);
                CHECK(bk == (size_t)wn && !memcmp(back, buf, bk), "a PATH message that parses packs to other bytes");
            }
        } else {
            for (size_t k = 0; k < n; k++) buf[k] = (uint8_t)rnd32();
            if (n > 1) buf[0] = 1, buf[1] = (uint8_t)(1 + rnd32() % 5);
            coop_path_parse(buf, n, &m);
        }
    }
    CHECK(parsed > 1000, "the PATH fuzz reached the parser's accepting side (%d parsed)", parsed);
    printf("coop_proto: PATH message: 5 known answers, 10 hostile edits, 200000 random and changed inputs (%d parsed)\n", parsed);
}

// ---- BUILD (COOP_K_BUILD): the co-op version a game says it speaks, and the words a player gets when two do not match

static void check_build(void) {
    // a known answer, made by hand from coop_proto.h's description: u8 format 1, u16 version 1 little endian, u8 label
    // length 3, "r18"
    static const uint8_t known[] = {0x01, 0x01, 0x00, 0x03, 'r', '1', '8'};
    CoopBuild b = {.version = 1};
    snprintf(b.label, sizeof b.label, "r18");
    uint8_t out[64];
    size_t n = coop_build_pack(out, sizeof out, &b);
    CHECK(n == sizeof known && !memcmp(out, known, n), "BUILD: the known answer packs to other bytes (%zu)", n);
    CoopBuild got;
    CHECK(coop_build_parse(known, sizeof known, &got) && got.version == 1 && !strcmp(got.label, "r18"), "BUILD: the known answer does not parse");
    CHECK(COOP_K_BUILD == 22 && COOP_VERSION >= 1 && sizeof COOP_BUILD_LABEL - 1 <= COOP_BUILD_LABEL_MAX && COOP_BUILD_LABEL[0],
          "BUILD: this build's number and label are not ones it can send");
    // an empty label, and the largest version
    b.version = 0xFFFF, b.label[0] = 0;
    n = coop_build_pack(out, sizeof out, &b);
    CHECK(n == 4 && out[1] == 0xFF && out[2] == 0xFF && out[3] == 0 && coop_build_parse(out, n, &got) && got.version == 0xFFFF && !got.label[0],
          "BUILD: an empty label or the largest version does not round trip");
    // a later build may add fields after the label (a format only appends): the prefix is still read; a later format byte too
    uint8_t longer[64];
    memcpy(longer, known, sizeof known);
    memset(longer + sizeof known, 0xAB, 9);
    CHECK(coop_build_parse(longer, sizeof known + 9, &got) && got.version == 1 && !strcmp(got.label, "r18"), "BUILD: fields appended after the label are not ignored");
    longer[0] = 2;
    CHECK(coop_build_parse(longer, sizeof known + 9, &got) && got.version == 1 && !strcmp(got.label, "r18"), "BUILD: a later format byte with the same prefix is not read");
    // refused: cut short, format 0, version 0, a label longer than the bytes or than the limit
    static const uint8_t cut[] = {0x01, 0x01, 0x00};
    static const uint8_t format0[] = {0x00, 0x01, 0x00, 0x00};
    static const uint8_t version0[] = {0x01, 0x00, 0x00, 0x00};
    static const uint8_t label_cut[] = {0x01, 0x01, 0x00, 0x04, 'r', '1', '8'};
    static const uint8_t label_long[] = {0x01, 0x01, 0x00, 0x10, 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n', 'o', 'p'};
    CHECK(!coop_build_parse(NULL, 0, &got) && !coop_build_parse(cut, sizeof cut, &got) && !coop_build_parse(format0, sizeof format0, &got) &&
          !coop_build_parse(version0, sizeof version0, &got) && !coop_build_parse(label_cut, sizeof label_cut, &got) &&
          !coop_build_parse(label_long, sizeof label_long, &got),
          "BUILD: a malformed message parses");
    // a label that holds anything but letters, digits and . - _ + is dropped, the number is kept: nothing but those reaches a screen
    static const uint8_t odd[] = {0x01, 0x07, 0x00, 0x05, 'r', '1', '%', 's', '\n'};
    memset(&got, 0x55, sizeof got);
    CHECK(coop_build_parse(odd, sizeof odd, &got) && got.version == 7 && !got.label[0], "BUILD: a label with other characters is shown");
    static const uint8_t high[] = {0x01, 0x07, 0x00, 0x02, 0xC3, 0xA9};
    CHECK(coop_build_parse(high, sizeof high, &got) && got.version == 7 && !got.label[0], "BUILD: a label of UTF-8 is shown");
    static const uint8_t fine[] = {0x01, 0x09, 0x00, 0x0F, 'r', '1', '8', '-', 'r', 'c', '.', '2', '_', 'a', '+', 'Z', '9', '9', '9'};
    CHECK(coop_build_parse(fine, sizeof fine, &got) && got.version == 9 && !strcmp(got.label, "r18-rc.2_a+Z999"), "BUILD: a label of the allowed characters is changed");
    // not sendable: no number, a label too long or with a character the receiver would drop, no room
    CoopBuild bad = {.version = 0};
    CHECK(!coop_build_pack(out, sizeof out, &bad), "BUILD: version 0 packs");
    bad.version = 1;
    memcpy(bad.label, "abcdefghijklmnop", sizeof bad.label);   // (16 characters and no end: one too many)
    CHECK(!coop_build_pack(out, sizeof out, &bad), "BUILD: a label of 16 characters packs");
    snprintf(bad.label, sizeof bad.label, "r 18");
    CHECK(!coop_build_pack(out, sizeof out, &bad), "BUILD: a label with a space packs");
    snprintf(bad.label, sizeof bad.label, "r18");
    CHECK(!coop_build_pack(out, 6, &bad) && coop_build_pack(out, 7, &bad) == 7, "BUILD: the room it needs is not checked");
    // the verdicts
    CHECK(coop_build_judge(2, 2) == COOP_COMPAT_SAME && coop_build_judge(2, 1) == COOP_COMPAT_OLDER &&
          coop_build_judge(2, 3) == COOP_COMPAT_NEWER && coop_build_judge(2, 0) == COOP_COMPAT_NONE &&
          coop_build_judge(1, 0xFFFF) == COOP_COMPAT_NEWER && coop_build_judge(0xFFFF, 1) == COOP_COMPAT_OLDER,
          "BUILD: the verdict of two numbers");
    // the words: exact texts, each tab line within the tab's note width whatever the name and label
    CoopVersionWords w;
    CHECK(coop_version_words(COOP_COMPAT_OLDER, "PlayerX", "r18", &w) &&
          !strcmp(w.line1, "PlayerX uses an older co-op version (r18).") &&
          !strcmp(w.line2, "Both players need the same Longshot test build; ask them to update.") &&
          !strcmp(w.full, "PlayerX uses an older co-op version (r18). Both players need the same Longshot test build: ask PlayerX to update to the newest one."),
          "words, older: %s | %s | %s", w.line1, w.line2, w.full);
    CHECK(coop_version_words(COOP_COMPAT_NEWER, "PlayerX", "r19", &w) &&
          !strcmp(w.line1, "PlayerX uses a newer co-op version (r19).") &&
          !strcmp(w.line2, "Both players need the same Longshot test build; update your game.") &&
          !strcmp(w.full, "PlayerX uses a newer co-op version (r19). Both players need the same Longshot test build: update your game to the newest one."),
          "words, newer: %s | %s | %s", w.line1, w.line2, w.full);
    // a build that sends no number is older than any that does; its label is "r17 or earlier" (the last build before the gate), whatever is passed
    CHECK(!strcmp(COOP_BUILD_LAST_UNVERSIONED, "r17") &&
          coop_version_words(COOP_COMPAT_NONE, "PlayerX", "ignored", &w) && !strcmp(w.line1, "PlayerX uses an older co-op version (r17 or earlier).") &&
          !strcmp(w.line2, "Both players need the same Longshot test build; ask them to update.") &&
          !strcmp(w.full, "PlayerX uses an older co-op version (r17 or earlier). Both players need the same Longshot test build: ask PlayerX to update to the newest one."),
          "words, none: %s | %s | %s", w.line1, w.line2, w.full);
    CHECK(coop_version_words(COOP_COMPAT_NEWER, "PlayerX", "", &w) && !strcmp(w.line1, "PlayerX uses a newer co-op version.") &&
          coop_version_words(COOP_COMPAT_OLDER, "PlayerX", NULL, &w) && !strcmp(w.line1, "PlayerX uses an older co-op version."),
          "words with no label: %s", w.line1);
    // no words for a pair that matches, or has no verdict yet
    CHECK(!coop_version_words(COOP_COMPAT_SAME, "PlayerX", "r18", &w) && !coop_version_words(COOP_COMPAT_PENDING, "PlayerX", "r18", &w) &&
          !coop_version_words(99, "PlayerX", "r18", &w), "words for a pair that has none");
    // the widest name and label: every line within 72 characters, whatever the compat, and every string ended
    char name[COOP_NAME_MAX + 1], label[COOP_BUILD_LABEL_MAX + 1];
    memset(name, 'W', COOP_NAME_MAX), name[COOP_NAME_MAX] = 0;
    memset(label, 'W', COOP_BUILD_LABEL_MAX), label[COOP_BUILD_LABEL_MAX] = 0;
    static const int compats[] = {COOP_COMPAT_OLDER, COOP_COMPAT_NEWER, COOP_COMPAT_NONE};
    size_t widest = 0;
    for (size_t i = 0; i < 3; i++) {
        CHECK(coop_version_words(compats[i], name, label, &w), "words for the widest name");
        const size_t a = strlen(w.line1), c = strlen(w.line2);
        widest = widest > a ? widest : a;
        widest = widest > c ? widest : c;
        CHECK(a <= COOP_VERSION_LINE && c <= COOP_VERSION_LINE && strlen(w.full) < sizeof w.full && a < sizeof w.line1 && c < sizeof w.line2,
              "words for compat %d are %zu and %zu characters, over the tab's %d", compats[i], a, c, COOP_VERSION_LINE);
        CHECK(!strncmp(w.line1, name, COOP_NAME_MAX), "words: the name is not first");
    }
    CHECK(COOP_VERSION_LINE == 72, "the tab's note width is 72 characters");
    // a name longer than a name can be, or with a '%' in it, is shown as it is, cut: the words never read past a buffer
    char long_name[200];
    memset(long_name, 'n', sizeof long_name - 1), long_name[sizeof long_name - 1] = 0;
    CHECK(coop_version_words(COOP_COMPAT_OLDER, long_name, "r18", &w) && strlen(w.line1) <= COOP_VERSION_LINE, "words for a long name");
    CHECK(coop_version_words(COOP_COMPAT_OLDER, "50%s%n", "r18", &w) && !strncmp(w.line1, "50%s%n uses", 11), "words with a format in the name");
    // BUILD into every parser's mouth: nothing crashes, and what parses with a label packs to its own prefix
    int parsed = 0;
    for (int i = 0; i < 100000; i++) {
        uint8_t buf[40];
        size_t len = rnd32() % sizeof buf;
        for (size_t k = 0; k < len; k++) buf[k] = (uint8_t)rnd32();
        if (len > 3 && (rnd32() & 1)) buf[0] = 1, buf[3] = (uint8_t)(rnd32() % 17);
        CoopBuild f;
        if (coop_build_parse(buf, len, &f)) {
            parsed++;
            CHECK(f.version && strlen(f.label) <= COOP_BUILD_LABEL_MAX, "a BUILD that parses has no number or a label too long");
            uint8_t back[32];
            const size_t bk = coop_build_pack(back, sizeof back, &f);
            CHECK(bk && bk <= len && coop_build_parse(back, bk, &got) && got.version == f.version && !strcmp(got.label, f.label), "a BUILD that parses packs to other fields");
        }
    }
    CHECK(parsed > 500, "the BUILD fuzz reached the parser's accepting side (%d parsed)", parsed);
    printf("coop_proto: BUILD message: a known answer, 12 refused or reduced inputs, the verdicts, the words (%zu characters at the widest) and 100000 random inputs (%d parsed)\n", widest, parsed);
}

// ---- the mods digest after BUILD's label: what a game says of the RomFS mods it plays with, and the words a player gets when two do not match

// a digest with the given entries (name, hash); whole as given
typedef struct { const char *name; uint32_t hash; } ModSpec;
static CoopMods digest(uint64_t whole, unsigned count, const ModSpec *mods, unsigned n) {
    CoopMods m;
    memset(&m, 0, sizeof m);
    m.known = 1, m.whole = whole, m.count = (uint8_t)count, m.shown = (uint8_t)n;
    for (unsigned i = 0; i < n; i++) snprintf(m.mod[i].name, sizeof m.mod[i].name, "%s", mods[i].name), m.mod[i].hash = mods[i].hash;
    return m;
}

// 1 when a mod of each digest has the name of one of the other (case apart): then the pair is not the shape a test built
static int mods_clash(const CoopMods *a, const CoopMods *b) {
    for (unsigned i = 0; i < a->shown; i++)
        for (unsigned k = 0; k < b->shown; k++)
            if (!strcmp(a->mod[i].name, b->mod[k].name)) return 1;
    return 0;
}

static void check_mods(void) {
    // a known answer made by hand from coop_proto.h's description: BUILD (format 1, version 2 little endian, label "r19"), then u8 mods format 1, u8 count 2,
    // u8 shown 2, u64 whole 0x1122334455667788 little endian, and per entry u8 name length, the name, u32 hash little endian
    static const uint8_t known[] = {0x01, 0x02, 0x00, 0x03, 'r', '1', '9',
                                    0x01, 0x02, 0x02, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11,
                                    0x02, 'a', 'b', 0xD4, 0xC3, 0xB2, 0xA1,
                                    0x10, 'C', 'l', 'a', 'w', 's', 'h', 'o', 't', '-', 's', 'e', 'e', 'd', '-', '1', '6', 0x01, 0x00, 0x00, 0x00};
    const ModSpec spec[] = {{"ab", 0xA1B2C3D4u}, {"Clawshot-seed-16", 1}};
    CoopBuild b;
    memset(&b, 0, sizeof b);
    b.version = 2;
    snprintf(b.label, sizeof b.label, "r19");
    b.mods = digest(0x1122334455667788ull, 2, spec, 2);
    uint8_t out[COOP_BUILD_BYTES];
    size_t n = coop_build_pack(out, sizeof out, &b);
    CHECK(n == sizeof known && !memcmp(out, known, n), "mods: the known answer packs to other bytes (%zu of %zu)", n, sizeof known);
    CoopBuild got;
    memset(&got, 0x55, sizeof got);
    CHECK(coop_build_parse(known, sizeof known, &got) && got.version == 2 && !strcmp(got.label, "r19") && got.mods.known == 1 && got.mods.count == 2 &&
          got.mods.shown == 2 && got.mods.whole == 0x1122334455667788ull && !strcmp(got.mods.mod[0].name, "ab") && got.mods.mod[0].hash == 0xA1B2C3D4u &&
          !strcmp(got.mods.mod[1].name, "Clawshot-seed-16") && got.mods.mod[1].hash == 1, "mods: the known answer does not parse to its fields");
    CHECK(COOP_MODS_MAX == 12 && COOP_MODS_NAME_MAX == 23 && (int)COOP_BUILD_BYTES >= 4 + COOP_BUILD_LABEL_MAX + 11 + COOP_MODS_MAX * (1 + COOP_MODS_NAME_MAX + 4) &&
          (int)COOP_BUILD_BYTES <= (int)COOP_SEND_MESSAGE, "mods: the sizes are not the ones the message was designed for");
    // with no digest the message is the BUILD of the gate, byte for byte (a build before the digest reads it as it did)
    b.mods.known = 0;
    n = coop_build_pack(out, sizeof out, &b);
    CHECK(n == 7 && !memcmp(out, known, 7), "mods: BUILD with no digest is not the old message (%zu)", n);
    CHECK(coop_build_parse(out, n, &got) && got.version == 2 && !got.mods.known, "mods: BUILD with no digest parses with one");
    // a game with no mods: known, nothing counted, nothing shown; its whole is BLAKE2b-128 of the domain and nothing else, taken as a little endian u64
    CoopMods none;
    memset(&none, 0x55, sizeof none);
    coop_mods_empty(&none);
    uint8_t h[16];
    crypto_blake2b(h, 16, (const uint8_t *)COOP_MODS_DOMAIN, strlen(COOP_MODS_DOMAIN));
    uint64_t want = 0;
    for (int i = 7; i >= 0; i--) want = want << 8 | h[i];
    CHECK(none.known == 1 && !none.count && !none.shown && none.whole == want && !strcmp(COOP_MODS_DOMAIN, "longshot co-op mods 1"), "mods: the digest of no mods");
    b.mods = none;
    n = coop_build_pack(out, sizeof out, &b);
    CHECK(n == 7 + 11 && out[7] == 1 && out[8] == 0 && out[9] == 0 && coop_build_parse(out, n, &got) && got.mods.known && !got.mods.count && got.mods.whole == want,
          "mods: the empty digest does not round trip (%zu)", n);
    // what a later build may append after the block is ignored; the BUILD of the gate with bytes after its label that are not a block still parses without one
    uint8_t longer[COOP_BUILD_BYTES + 8];
    memcpy(longer, known, sizeof known);
    memset(longer + sizeof known, 0xAB, 8);
    CHECK(coop_build_parse(longer, sizeof known + 8, &got) && got.mods.known && got.mods.shown == 2 && got.mods.whole == 0x1122334455667788ull, "mods: bytes after the block are not ignored");
    longer[7] = 2;   // a later digest format with the same prefix
    CHECK(coop_build_parse(longer, sizeof known + 8, &got) && got.mods.known && got.mods.whole == 0x1122334455667788ull, "mods: a later format byte with the same prefix is not read");
    longer[7] = 0;   // format 0: no digest
    CHECK(coop_build_parse(longer, sizeof known + 8, &got) && got.version == 2 && !strcmp(got.label, "r19") && !got.mods.known, "mods: format 0 is a digest");
    // malformed blocks: the number and the label stand, the digest is none
    uint8_t bad[sizeof known];
    for (size_t cut = 8; cut < sizeof known; cut++) {   // cut short anywhere in the block
        CHECK(coop_build_parse(known, cut, &got) && got.version == 2 && !strcmp(got.label, "r19") && !got.mods.known, "mods: a block cut at %zu byte(s) is a digest", cut);
    }
    memcpy(bad, known, sizeof known);
    bad[9] = 3;   // shown 3 of count 2
    CHECK(coop_build_parse(bad, sizeof bad, &got) && !got.mods.known, "mods: more shown than counted is a digest");
    memcpy(bad, known, sizeof known);
    bad[9] = 13, bad[8] = 13;   // shown above COOP_MODS_MAX
    CHECK(coop_build_parse(bad, sizeof bad, &got) && !got.mods.known, "mods: more shown than the limit is a digest");
    memcpy(bad, known, sizeof known);
    bad[18] = 0;   // an entry with no name
    CHECK(coop_build_parse(bad, sizeof bad, &got) && !got.mods.known, "mods: an entry with an empty name is a digest");
    memcpy(bad, known, sizeof known);
    bad[18] = 24;   // a name longer than the limit
    CHECK(coop_build_parse(bad, sizeof bad, &got) && !got.mods.known, "mods: a name over the limit is a digest");
    // a name with a character a screen must not be given is shown with it changed: a control character, a byte above 0x7E, a double quote
    static const uint8_t odd[] = {0x01, 0x02, 0x00, 0x00, 0x01, 0x01, 0x01, 1, 2, 3, 4, 5, 6, 7, 8, 0x06, 'a', '\n', '"', 0xC3, 0xA9, 'z', 9, 9, 9, 9};
    memset(&got, 0x55, sizeof got);
    CHECK(coop_build_parse(odd, sizeof odd, &got) && got.mods.known && !strcmp(got.mods.mod[0].name, "a?'?z") && got.mods.mod[0].hash == 0x09090909u, "mods: a name with other characters is shown as it came (%s)", got.mods.mod[0].name);
    // the producer's digest, against numbers made by hand with another BLAKE2b (Python's hashlib, over the domain and, for each mod by its lower case name, one
    // byte of name length, the name and the 16 bytes of its hash): no mods, one mod, and two given in the wrong order and in capitals
    {
        CoopMods d;
        coop_mods_empty(&d);
        CHECK(d.whole == 0x2108cfecf94ed8e6ull, "mods: the digest of no mods is %016llx", (unsigned long long)d.whole);
        CoopModSum one[1];
        memset(one, 0, sizeof one);
        snprintf(one[0].name, sizeof one[0].name, "a"), memset(one[0].hash, 0x11, 16);
        coop_mods_finish(&d, one, 1);
        CHECK(d.known && d.count == 1 && d.shown == 1 && !strcmp(d.mod[0].name, "a") && d.mod[0].hash == 0x11111111u && d.whole == 0xdc3fdedccd272645ull, "mods: the digest of one mod is %016llx", (unsigned long long)d.whole);
        CoopModSum two[2];
        memset(two, 0, sizeof two);
        snprintf(two[0].name, sizeof two[0].name, "B/Seed-1"), memset(two[0].hash, 0x22, 16);
        snprintf(two[1].name, sizeof two[1].name, "a"), memset(two[1].hash, 0x11, 16);
        coop_mods_finish(&d, two, 2);
        CHECK(d.count == 2 && d.shown == 2 && !strcmp(d.mod[0].name, "a") && !strcmp(d.mod[1].name, "Seed-1") && d.mod[1].hash == 0x22222222u && d.whole == 0x69bb68485753dd52ull,
              "mods: the digest of two mods is %016llx (%s, %s)", (unsigned long long)d.whole, d.mod[0].name, d.mod[1].name);
        // the name's case is not a difference, another hash or another name is, and what is said of a mod beyond the twelfth is its count
        CoopModSum upper[2];
        memset(upper, 0, sizeof upper);
        snprintf(upper[0].name, sizeof upper[0].name, "b/SEED-1"), memset(upper[0].hash, 0x22, 16);
        snprintf(upper[1].name, sizeof upper[1].name, "A"), memset(upper[1].hash, 0x11, 16);
        CoopMods e;
        {   // (one folder named in UTF-8 on one PC and in a code page on another: the same digest, and the same name)
            CoopModSum utf[1], page[1];
            memset(utf, 0, sizeof utf), memset(page, 0, sizeof page);
            snprintf(utf[0].name, sizeof utf[0].name, "caf\xC3\xA9/Mod\xC3\xA9"), snprintf(page[0].name, sizeof page[0].name, "caf\xE9/Mod\xE9");
            memset(utf[0].hash, 0x33, 16), memset(page[0].hash, 0x33, 16);
            CoopMods x, y;
            coop_mods_finish(&x, utf, 1), coop_mods_finish(&y, page, 1);
            CHECK(x.whole == y.whole && !strcmp(x.mod[0].name, "Mod?") && !strcmp(y.mod[0].name, "Mod?"), "mods: one folder in two encodings is two digests (%s, %s)", x.mod[0].name, y.mod[0].name);
        }
        coop_mods_finish(&e, upper, 2);
        CHECK(e.whole == 0x69bb68485753dd52ull && !strcmp(e.mod[0].name, "A") && !strcmp(e.mod[1].name, "SEED-1"), "mods: the case of a name changes the digest (%016llx)", (unsigned long long)e.whole);
        coop_mods_finish(&d, two, 2);
        upper[1].hash[15] ^= 1;
        coop_mods_finish(&e, upper, 2);
        CHECK(e.whole != d.whole, "mods: another hash does not change the digest");
        upper[1].hash[15] ^= 1;
        snprintf(upper[1].name, sizeof upper[1].name, "c");
        coop_mods_finish(&e, upper, 2);
        CHECK(e.whole != d.whole, "mods: another name does not change the digest");
        CoopModSum many[300];
        memset(many, 0, sizeof many);
        for (int i = 0; i < 300; i++) snprintf(many[i].name, sizeof many[i].name, "mod%03d", i), many[i].hash[0] = (uint8_t)i;
        coop_mods_finish(&d, many, 300);
        CHECK(d.count == 255 && d.shown == COOP_MODS_MAX && !strcmp(d.mod[0].name, "mod000") && !strcmp(d.mod[11].name, "mod011"), "mods: 300 mods are %u counted, %u listed", d.count, d.shown);
        // a name as the wire says it: the last folder, cut, changed
        char nm[COOP_MODS_NAME_MAX + 1];
        CHECK(coop_mods_name(nm, sizeof nm, "contents/0100/Clawshot-seed-16") == 16 && !strcmp(nm, "Clawshot-seed-16"), "mods: the last folder is not the name: %s", nm);
        CHECK(coop_mods_name(nm, sizeof nm, "a\n\"\xC3\xA9z") == 5 && !strcmp(nm, "a?'?z"), "mods: a name with other characters is shown as %s", nm);
        // a run of bytes a screen is not given is one ?, so that a folder named in UTF-8 on one PC and in a code page on another has one name on both
        CHECK(coop_mods_name(nm, sizeof nm, "caf\xC3\xA9") == 4 && !strcmp(nm, "caf?") && coop_mods_name(nm, sizeof nm, "caf\xE9") == 4 && !strcmp(nm, "caf?"), "mods: one letter in two encodings is not one ?: %s", nm);
        CHECK(coop_mods_name(nm, sizeof nm, "") == 1 && !strcmp(nm, "?") && coop_mods_name(nm, sizeof nm, "a/") == 1 && !strcmp(nm, "a"), "mods: an empty name is %s", nm);
        CHECK(coop_mods_name(nm, sizeof nm, "0123456789012345678901234567890123") == COOP_MODS_NAME_MAX && strlen(nm) == COOP_MODS_NAME_MAX, "mods: a long name is not cut to %d", COOP_MODS_NAME_MAX);
    }
    // pack refuses what it cannot say: more entries than the limit or than the count, a name that is empty, too long or has a character the receiver would change
    {
        CoopBuild p;
        memset(&p, 0, sizeof p);
        p.version = 2, snprintf(p.label, sizeof p.label, "r19");
        p.mods = digest(5, 20, spec, 2);
        p.mods.shown = 13;
        CHECK(!coop_build_pack(out, sizeof out, &p), "mods: 13 entries pack");
        p.mods = digest(5, 1, spec, 2);
        CHECK(!coop_build_pack(out, sizeof out, &p), "mods: more shown than counted packs");
        p.mods = digest(5, 2, spec, 2);
        p.mods.mod[0].name[0] = 0;
        CHECK(!coop_build_pack(out, sizeof out, &p), "mods: an empty name packs");
        p.mods = digest(5, 2, spec, 2);
        memset(p.mods.mod[1].name, 'n', COOP_MODS_NAME_MAX), p.mods.mod[1].name[COOP_MODS_NAME_MAX] = 0;
        CHECK(coop_build_pack(out, sizeof out, &p), "mods: a name of 23 characters does not pack");
        p.mods = digest(5, 2, spec, 2);
        p.mods.mod[0].name[1] = '"';
        CHECK(!coop_build_pack(out, sizeof out, &p), "mods: a name with a double quote packs");
        p.mods.mod[0].name[1] = '\t';
        CHECK(!coop_build_pack(out, sizeof out, &p), "mods: a name with a tab packs");
        p.mods = digest(5, 2, spec, 2);
        CHECK(!coop_build_pack(out, sizeof known - 1, &p) && coop_build_pack(out, sizeof known, &p) == sizeof known, "mods: the room the digest needs is not checked");
        // 12 entries of the longest name: the widest message
        CoopMods w;
        memset(&w, 0, sizeof w);
        w.known = 1, w.count = 255, w.shown = COOP_MODS_MAX, w.whole = ~0ull;
        for (int i = 0; i < COOP_MODS_MAX; i++) memset(w.mod[i].name, 'a' + i, COOP_MODS_NAME_MAX), w.mod[i].hash = 0xFFFFFFFFu;
        p.mods = w;
        n = coop_build_pack(out, sizeof out, &p);
        CHECK(n == COOP_BUILD_BYTES - (COOP_BUILD_LABEL_MAX - 3) && n <= COOP_SEND_MESSAGE && coop_build_parse(out, n, &got) && got.mods.shown == COOP_MODS_MAX && got.mods.count == 255 &&
              got.mods.whole == ~0ull && !memcmp(got.mods.mod, w.mod, sizeof w.mod), "mods: the widest digest does not round trip (%zu)", n);
    }
    // the verdict of two digests: the whole decides; names and counts do not; an unknown one is pending
    {
        const ModSpec a[] = {{"Clawshot-seed-16", 1}}, c[] = {{"seed16", 1}};
        const CoopMods x = digest(77, 1, a, 1), same = digest(77, 1, c, 1), other = digest(78, 1, a, 1), unknown = {0};
        CHECK(coop_mods_judge(&x, &x) == COOP_COMPAT_SAME && coop_mods_judge(&x, &same) == COOP_COMPAT_SAME && coop_mods_judge(&same, &x) == COOP_COMPAT_SAME,
              "mods: the verdict is the whole's alone, whatever the lists say");
        CHECK(coop_mods_judge(&x, &other) == COOP_COMPAT_MODS && coop_mods_judge(&other, &x) == COOP_COMPAT_MODS, "mods: other files are the same");
        CHECK(coop_mods_judge(&x, &unknown) == COOP_COMPAT_PENDING && coop_mods_judge(&unknown, &x) == COOP_COMPAT_PENDING && coop_mods_judge(&unknown, &unknown) == COOP_COMPAT_PENDING,
              "mods: an unknown digest is judged");
        CoopMods e1, e2;
        coop_mods_empty(&e1), coop_mods_empty(&e2);
        CHECK(coop_mods_judge(&e1, &e2) == COOP_COMPAT_SAME && coop_mods_judge(&e1, &x) == COOP_COMPAT_MODS, "mods: two games with no mods differ, or one with and one without match");
        CHECK(coop_compat_refused(COOP_COMPAT_MODS) && COOP_COMPAT_MODS != COOP_COMPAT_SAME && COOP_COMPAT_MODS != COOP_COMPAT_NONE, "mods: the verdict is not a refusal");
    }
    // the words, one for each kind of difference (exact), then their widths
    {
        CoopVersionWords w;
        const char *const line2 = "Both players need exactly the same mods, files included.";
        const ModSpec s16[] = {{"Clawshot-seed-16", 1}}, s17[] = {{"Clawshot-seed-17", 2}}, mixed[] = {{"A", 1}, {"B", 2}}, mixed2[] = {{"A", 3}, {"B", 4}},
                      lower[] = {{"clawshot-seed-16", 9}}, one[] = {{"A", 1}};
        const CoopMods m16 = digest(1, 1, s16, 1), m17 = digest(2, 1, s17, 1), none = {.known = 1, .whole = 3}, two = digest(4, 2, mixed, 2), two2 = digest(5, 2, mixed2, 2),
                       low = digest(6, 1, lower, 1), has_a = digest(7, 1, one, 1), unknown = {0};
        CHECK(coop_mods_words(&m16, &m17, "Bob", &w) && !strcmp(w.line1, "Bob has \"Clawshot-seed-17\"; you have \"Clawshot-seed-16\".") && !strcmp(w.line2, line2) &&
              !strcmp(w.full, "Bob has \"Clawshot-seed-17\"; you have \"Clawshot-seed-16\". Both players need exactly the same mods, files included."),
              "mods: words for two seeds: %s | %s", w.line1, w.line2);
        CHECK(coop_mods_words(&m17, &m16, "Alice", &w) && !strcmp(w.line1, "Alice has \"Clawshot-seed-16\"; you have \"Clawshot-seed-17\"."), "mods: the words of the other side: %s", w.line1);
        CHECK(coop_mods_words(&m16, &low, "Bob", &w) && !strcmp(w.line1, "Bob has other files in \"clawshot-seed-16\"."), "mods: words for the same name (any case) and other files: %s", w.line1);
        CHECK(coop_mods_words(&none, &has_a, "Bob", &w) && !strcmp(w.line1, "Bob has \"A\", which you do not have."), "mods: words for a mod they have: %s", w.line1);
        CHECK(coop_mods_words(&has_a, &none, "Bob", &w) && !strcmp(w.line1, "Bob does not have your mod \"A\"."), "mods: words for a mod you have: %s", w.line1);
        CHECK(coop_mods_words(&none, &two, "Bob", &w) && !strcmp(w.line1, "Bob has 2 mods you do not have, such as \"A\"."), "mods: words for two mods they have: %s", w.line1);
        CHECK(coop_mods_words(&two, &none, "Bob", &w) && !strcmp(w.line1, "Bob does not have 2 of your mods, such as \"A\"."), "mods: words for two mods you have: %s", w.line1);
        CHECK(coop_mods_words(&two, &two2, "Bob", &w) && !strcmp(w.line1, "Bob has other files in 2 mods, such as \"A\"."), "mods: words for two mods with other files: %s", w.line1);
        // the same entries, taken by their files, and another whole (their order, or what no entry says): nothing to point at
        const CoopMods reorder = digest(8, 2, mixed, 2);
        CHECK(coop_mods_words(&two, &reorder, "Bob", &w) && !strcmp(w.line1, "Bob's mods are not the same as yours.") && !strcmp(w.line2, line2), "mods: words with nothing to point at: %s", w.line1);
        // the same files in another order: nothing to name either
        const ModSpec renamed[] = {{"B", 2}, {"A", 1}};
        const CoopMods other_names = digest(9, 2, renamed, 2);
        CHECK(coop_mods_words(&two, &other_names, "Bob", &w) && !strcmp(w.line1, "Bob's mods are not the same as yours."), "mods: another order is a difference to name: %s", w.line1);
        // nothing to say for a pair that matches or is not judged
        const CoopMods twin = digest(1, 1, s17, 1);
        CHECK(!coop_mods_words(&m16, &twin, "Bob", &w) && !coop_mods_words(&unknown, &m16, "Bob", &w) && !coop_mods_words(&m16, &unknown, "Bob", &w), "mods: words for a pair that has none");
        // a name with a format in it is data
        CHECK(coop_mods_words(&m16, &none, "50%s%n", &w) == 1 && !strncmp(w.line1, "50%s%n does not have your mod", 29), "mods: words with a format in the name: %s", w.line1);
        // an entry beyond what is shown (13 mods on one side) is counted, not named: with nothing shown to point at, nothing is pointed at
        CoopMods many = digest(10, 13, mixed, 0);
        CHECK(coop_mods_words(&many, &none, "Bob", &w) && !strcmp(w.line1, "Bob's mods are not the same as yours."), "mods: hidden mods are named: %s", w.line1);
    }
    // the widest names: every line within 72 characters, for any player name and mod name, and the player's name stays first
    {
        char who[COOP_NAME_MAX + 1], longest[COOP_MODS_NAME_MAX + 1], mid[COOP_MODS_NAME_MAX + 1], other[COOP_MODS_NAME_MAX + 1];
        memset(who, 'W', COOP_NAME_MAX), who[COOP_NAME_MAX] = 0;
        memset(longest, 'M', COOP_MODS_NAME_MAX), longest[COOP_MODS_NAME_MAX] = 0;
        memset(other, 'N', COOP_MODS_NAME_MAX), other[COOP_MODS_NAME_MAX] = 0;
        memset(mid, 'x', 9), mid[9] = 0;
        const char *const names[] = {longest, mid, "A", other};
        const char *const whos[] = {who, "Bob", "A"};
        size_t widest = 0;
        int sentences = 0;
        for (int wi = 0; wi < 3; wi++)
            for (int ti = 0; ti < 4; ti++)
                for (int mi = 0; mi < 4; mi++)
                    for (int shape = 0; shape < 7; shape++) {
                        // shapes: 0 each has one the other has not; 1 the same mod, other files; 2 they have one you have not; 3 they lack one of yours;
                        // 4 they have two you have not; 5 they lack two of yours; 6 they have twelve you have not
                        const ModSpec theirs[] = {{names[ti], 1}, {names[(ti + 1) % 4], 2}}, mine[] = {{names[mi], 3}, {names[(mi + 2) % 4], 4}};
                        unsigned tn = shape == 0 || shape == 1 || shape == 2 ? 1 : shape == 3 || shape == 5 ? 0 : 2, mn = shape == 0 || shape == 1 || shape == 3 ? 1 : shape == 2 || shape == 4 || shape == 6 ? 0 : 2;
                        CoopMods t = digest(100, tn, theirs, tn), m = digest(200, mn, mine, mn);
                        if (shape != 1 && mods_clash(&t, &m)) continue;   // (names that coincide make another shape)
                        if (shape == 1) snprintf(m.mod[0].name, sizeof m.mod[0].name, "%s", t.mod[0].name);
                        if (shape == 6) {
                            t.count = t.shown = COOP_MODS_MAX;
                            for (int i = 0; i < COOP_MODS_MAX; i++) snprintf(t.mod[i].name, sizeof t.mod[i].name, "%c%s", 'a' + i, names[ti]), t.mod[i].name[COOP_MODS_NAME_MAX] = 0;
                        }
                        CoopVersionWords w;
                        CHECK(coop_mods_words(&m, &t, whos[wi], &w), "mods: no words for shape %d", shape);
                        sentences++;
                        const size_t a = strlen(w.line1), c = strlen(w.line2);
                        widest = widest > a ? widest : a;
                        widest = widest > c ? widest : c;
                        CHECK(a <= COOP_VERSION_LINE && c <= COOP_VERSION_LINE && strlen(w.full) < sizeof w.full && a < sizeof w.line1 && c < sizeof w.line2,
                              "mods: shape %d, who %zu: %zu and %zu characters, over the tab's %d: %s", shape, strlen(whos[wi]), a, c, COOP_VERSION_LINE, w.line1);
                        CHECK(!strncmp(w.line1, whos[wi], strlen(whos[wi])), "mods: the name is not first: %s", w.line1);
                        CHECK(strchr(w.line1, '"') != NULL, "mods: no mod is named (shape %d): %s", shape, w.line1);
                    }
        CHECK(sentences > 100, "mods: the widths were checked for %d sentences only", sentences);
        // a name that needs clipping keeps its beginning and says so with two dots
        CoopMods m = digest(1, 1, (const ModSpec[]){{longest, 1}}, 1), t = digest(2, 1, (const ModSpec[]){{other, 2}}, 1);
        CoopVersionWords w;
        CHECK(coop_mods_words(&m, &t, who, &w) && strstr(w.line1, "..") && strstr(w.line1, "\"NNNN") && strstr(w.line1, "\"MMMM") && strlen(w.line1) <= COOP_VERSION_LINE,
              "mods: a long name is not clipped with two dots: %s", w.line1);
        printf("coop_proto: mods digest: known answers, refused and reduced blocks, verdicts, the words (%zu characters at the widest, %d sentences)\n", widest, sentences);
    }
    // random bytes behind BUILD's label, and random digests into every function: nothing crashes, what parses packs to its own prefix, no words over the line
    int parsed = 0, with_words = 0;
    for (int i = 0; i < 100000; i++) {
        uint8_t buf[COOP_BUILD_BYTES];
        size_t len = 8 + rnd32() % (sizeof buf - 8);
        for (size_t k = 0; k < len; k++) buf[k] = (uint8_t)rnd32();
        buf[0] = 1, buf[1] = 2, buf[2] = 0, buf[3] = 3, memcpy(buf + 4, "r19", 3), buf[7] = (rnd32() % 8) ? 1 : (uint8_t)rnd32();
        if (rnd32() & 1) buf[8] = (uint8_t)(rnd32() % 14), buf[9] = (uint8_t)(rnd32() % 14);
        if (rnd32() & 1) {   // plausible names
            size_t at = 18;
            for (unsigned e = 0; e < buf[9] && e < COOP_MODS_MAX && at + 28 <= len; e++) {
                const unsigned nl = 1 + rnd32() % 23;
                buf[at] = (uint8_t)nl;
                for (unsigned c = 0; c < nl; c++) buf[at + 1 + c] = (uint8_t)(' ' + rnd32() % 95);
                at += 1 + nl + 4;
            }
        }
        CoopBuild f;
        if (coop_build_parse(buf, len, &f) && f.mods.known) {
            parsed++;
            CHECK(f.mods.shown <= COOP_MODS_MAX && f.mods.shown <= f.mods.count, "a digest that parses shows more than it counts");
            for (unsigned e = 0; e < f.mods.shown; e++) {
                const size_t nl = strlen(f.mods.mod[e].name);
                CHECK(nl >= 1 && nl <= COOP_MODS_NAME_MAX, "a digest that parses has a name of %zu characters", nl);
                for (size_t c = 0; c < nl; c++) CHECK((uint8_t)f.mods.mod[e].name[c] >= 0x20 && (uint8_t)f.mods.mod[e].name[c] < 0x7F && f.mods.mod[e].name[c] != '"', "a digest that parses has a character a screen is given");
            }
            uint8_t back[COOP_BUILD_BYTES];
            CoopBuild g;
            const size_t bk = coop_build_pack(back, sizeof back, &f);
            CHECK(bk && bk <= len && coop_build_parse(back, bk, &g) && g.mods.known && g.mods.whole == f.mods.whole && g.mods.shown == f.mods.shown && !memcmp(g.mods.mod, f.mods.mod, sizeof f.mods.mod),
                  "a digest that parses packs to other fields");
            CoopMods other = digest(rnd32(), rnd32() % 14, (const ModSpec[]){{"seed", rnd32() % 3}, {"b", 1}}, rnd32() % 3);
            if (other.shown > other.count) other.shown = other.count;
            CoopVersionWords w;
            if (coop_mods_words(&other, &f.mods, "Player", &w)) {
                with_words++;
                CHECK(strlen(w.line1) <= COOP_VERSION_LINE && strlen(w.line2) <= COOP_VERSION_LINE, "words over the line for a random digest");
            }
        }
    }
    CHECK(parsed > 500 && with_words > 100, "the digest fuzz reached the parser's and the words' accepting side (%d parsed, %d with words)", parsed, with_words);
    printf("coop_proto: mods digest fuzz: 100000 random blocks (%d parsed, %d with words)\n", parsed, with_words);
}

// ---- 8. the POS flags

#ifndef COOP_POS_EVENT
#define COOP_POS_EVENT 16   // (the fixture also compiles against the head before the flag, and fails there check by check)
#endif

static void check_pos_flags(void) {
    uint8_t b[COOP_MAX_MESSAGE], c[COOP_MAX_MESSAGE];
    CoopPos pose = {.pseq = 3, .t_ms = 400, .flags = COOP_POS_IN_WORLD | COOP_POS_LOADED, .area = "Fixture", .pos = {1, 2, 3}, .yaw = 0.5f,
                    .nslots = 1, .slot = {{"Wait", 12.5f}}}, got;
    CHECK(COOP_POS_EVENT == 16 && !(COOP_POS_EVENT & (COOP_POS_ADULT | COOP_POS_IN_WORLD | COOP_POS_LOADED | COOP_POS_SLOW)),
          "POS flags: EVENT is not the fifth bit, 16 (%d)", (int)COOP_POS_EVENT);
    CHECK(COOP_POS_VERSION == 4, "POS flags: EVENT is a flag of POS version 4, not a new version (%d)", COOP_POS_VERSION);
    // a game on this build says it by its number and label: an r21 game (the flag table, the last before EVENT) reads no EVENT, so the two refuse each other (docs/coop.md, "Co-op version")
    CHECK(COOP_VERSION >= 5 && strcmp(COOP_BUILD_LABEL, "r21") != 0, "POS flags: the co-op version (%d, %s) did not move past r21's when EVENT came", (int)COOP_VERSION, COOP_BUILD_LABEL);
    // a pose with EVENT, with the place and the animation it carries, round trips and packs to the same bytes
    const uint8_t bases[] = {COOP_POS_IN_WORLD, COOP_POS_IN_WORLD | COOP_POS_LOADED, COOP_POS_IN_WORLD | COOP_POS_ADULT | COOP_POS_LOADED};
    for (size_t i = 0; i < sizeof bases; i++) {
        pose.flags = (uint8_t)(bases[i] | COOP_POS_EVENT);
        const size_t n = coop_pos_pack(b, sizeof b, &pose);
        CHECK(n && coop_pos_parse(b, n, &got) && got.flags == pose.flags && !strcmp(got.area, "Fixture") && got.pos[0] == 1 && got.pos[1] == 2 &&
              got.pos[2] == 3 && got.yaw == 0.5f && got.nslots == 1 && !strcmp(got.slot[0].node, "Wait") && got.slot[0].frame == 12.5f &&
              got.pseq == 3 && got.t_ms == 400, "POS flags: a pose with EVENT (flags %d) does not round trip", pose.flags);
        CHECK(n && coop_pos_pack(c, sizeof c, &got) == n && !memcmp(b, c, n), "POS flags: a pose with EVENT (flags %d) packs to other bytes", pose.flags);
    }
    // every combination of the four older flags is read as before: SLOW and a game in no map say no place, and are no refusal
    for (int f = 0; f < 16; f++) {
        pose.flags = (uint8_t)f;
        const size_t n = coop_pos_pack(b, sizeof b, &pose);
        CHECK(n && coop_pos_parse(b, n, &got) && got.flags == f, "POS flags: the older flags %d are not read as before", f);
    }
    // EVENT needs a place: no pose with EVENT and without IN_WORLD, or with SLOW (which carries no place), is sent or taken; and no bit above EVENT is read
    const uint8_t bad[] = {COOP_POS_EVENT, COOP_POS_EVENT | COOP_POS_LOADED, COOP_POS_EVENT | COOP_POS_ADULT, COOP_POS_EVENT | COOP_POS_SLOW,
                           COOP_POS_EVENT | COOP_POS_IN_WORLD | COOP_POS_SLOW, COOP_POS_EVENT | COOP_POS_IN_WORLD | COOP_POS_LOADED | COOP_POS_SLOW,
                           32 | COOP_POS_IN_WORLD, 64 | COOP_POS_IN_WORLD, 128 | COOP_POS_IN_WORLD, 0xff, 32, 32 | COOP_POS_EVENT | COOP_POS_IN_WORLD};
    pose.flags = COOP_POS_IN_WORLD | COOP_POS_LOADED;
    const size_t good = coop_pos_pack(b, sizeof b, &pose);
    CHECK(good && coop_pos_parse(b, good, &got), "POS flags: the plain pose does not parse");
    for (size_t i = 0; i < sizeof bad; i++) {
        memcpy(c, b, good), c[9] = bad[i];
        CHECK(!coop_pos_parse(c, good, &got), "POS flags: a pose with the flags %d is taken", bad[i]);
        pose.flags = bad[i];
        CHECK(!coop_pos_pack(c, sizeof c, &pose), "POS flags: a pose with the flags %d is sent", bad[i]);
    }
    printf("coop_proto: POS flags: EVENT is bit 16 of version 4, needs IN_WORLD and not SLOW, no higher bit is read, the older flags read as before, and the co-op version moved\n");
}

static void print_sealed(void) {
    static const struct { const char *name; uint8_t src, dst; uint64_t session; uint32_t counter; uint8_t kind; const char *message; } v[] = {
        {"test", 3, 255, 0x0123456789abcdefull, 1, 0xf0, "hello"},
        {"empty", 1, 2, 0xfedcba9876543210ull, 0xffffffffu, 0x03, ""},
    };
    uint8_t mk[COOP_MSG_KEY_LEN], box[COOP_MAX_PAYLOAD];
    coop_room_keys(ROOM_SECRET, NULL, mk);
    for (size_t i = 0; i < sizeof v / sizeof *v; i++) {
        size_t m = strlen(v[i].message);
        size_t n = coop_seal(box, sizeof box, mk, v[i].src, v[i].dst, v[i].session, v[i].counter, v[i].kind, v[i].message, m);
        printf("%s %u %u %016llx %u %u ", v[i].name, v[i].src, v[i].dst, (unsigned long long)v[i].session, v[i].counter, v[i].kind);
        print_hex((const uint8_t *)v[i].message, m);
        putchar(' ');
        print_hex(box, n);
        putchar('\n');
    }
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--sealed")) {
        print_sealed();
        return 0;
    }
    if (argc != 2) {
        fprintf(stderr, "usage: coop_proto_test <tests/coop_vectors.txt> | --sealed\n");
        return 2;
    }
    check_crypto();
    check_vectors(argv[1]);
    check_fuzz();
    check_pos_counter();
    check_path();
    check_build();
    check_mods();
    check_pos_flags();
    if (fails) {
        fprintf(stderr, "coop_proto: %d checks failed\n", fails);
        return 1;
    }
    printf("coop_proto: passed\n");
    return 0;
}
