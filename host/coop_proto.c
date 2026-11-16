// The co-op wire format (coop_proto.h): room secrets and their keys, datagram tags, the datagram header, the client and
// relay messages and the sealed player messages. Pure functions on bytes.
#include "coop_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../third_party/monocypher/monocypher.h"

static const char secret_alphabet[] = "23456789BCDFGHJKMNPRSTVWXYZ";

static int secret_char(char c) { return c && strchr(secret_alphabet, c) != NULL; }

// The length of the string at s, at most max.
static size_t bounded_len(const char *s, size_t max) {
    size_t n = 0;
    while (n < max && s[n]) n++;
    return n;
}

int coop_secret_normalize(const char *text, char out[COOP_SECRET_LEN + 1]) {
    size_t n = 0;
    for (const char *p = text; *p; p++) {
        char c = *p;
        if (c == '-' || c == ' ') continue;
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (n == COOP_SECRET_LEN || !secret_char(c)) return 0;
        out[n++] = c;
    }
    if (n != COOP_SECRET_LEN) return 0;
    out[n] = 0;
    return 1;
}

void coop_secret_format(const char secret[COOP_SECRET_LEN], char out[COOP_SECRET_TEXT + 1]) {
    for (int g = 0, at = 0; g < 3; g++) {
        if (g) out[at++] = '-';
        memcpy(out + at, secret + 6 * g, 6);
        at += 6;
    }
    out[COOP_SECRET_TEXT] = 0;
}

int coop_secret_from_random(const uint8_t random[32], char out[COOP_SECRET_LEN + 1]) {
    int n = 0;
    for (int i = 0; i < 32 && n < COOP_SECRET_LEN; i++)
        if (random[i] < 243) out[n++] = secret_alphabet[random[i] % 27];   // 243 = 9 x 27: every symbol as likely
    out[n] = 0;
    return n == COOP_SECRET_LEN;
}

void coop_secret_short(const char secret[COOP_SECRET_LEN], char out[8]) {
    memcpy(out, secret, 3);
    memcpy(out + 3, "\xe2\x80\xa6", 4);   // U+2026 and the NUL
}

// ---- keys and tags

void coop_room_keys(const char secret[COOP_SECRET_LEN], uint8_t locator[COOP_KEY_LEN], uint8_t msg_key[COOP_MSG_KEY_LEN]) {
    // wire-protocol constants: a later rename of the project must not change these
    static const char room[] = "longshot-coop/2 room", messages[] = "longshot-coop/2 messages";
    if (locator) crypto_blake2b_keyed(locator, COOP_KEY_LEN, (const uint8_t *)secret, COOP_SECRET_LEN, (const uint8_t *)room, sizeof room - 1);
    if (msg_key)
        crypto_blake2b_keyed(msg_key, COOP_MSG_KEY_LEN, (const uint8_t *)secret, COOP_SECRET_LEN, (const uint8_t *)messages,
                             sizeof messages - 1);
}

// BLAKE2b-64 keyed with the locator over the header's first 16 bytes and the payload.
static void make_tag(const uint8_t key[COOP_KEY_LEN], const uint8_t *hdr16, const uint8_t *payload, size_t n,
                     uint8_t tag[COOP_TAG_LEN]) {
    crypto_blake2b_ctx ctx;
    crypto_blake2b_keyed_init(&ctx, COOP_TAG_LEN, key, COOP_KEY_LEN);
    crypto_blake2b_update(&ctx, hdr16, 16);
    crypto_blake2b_update(&ctx, payload, n);
    crypto_blake2b_final(&ctx, tag);
}

// ---- little-endian fields

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v), put16(p + 2, v >> 16); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v), put32(p + 4, (uint32_t)(v >> 32)); }
static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }
static uint64_t get64(const uint8_t *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }

// ---- reliable event parts and acknowledgements

int coop_event_kind(uint8_t kind) {
    return kind && kind != COOP_K_BYE && kind != COOP_K_EVENT && kind != COOP_K_EVENT_ACK;
}

uint16_t coop_event_parts(size_t total) {
    if (total > COOP_EVENT_MAX) return 0;
    unsigned count = total ? (unsigned)((total + COOP_EVENT_PART - 1) / COOP_EVENT_PART) : 1;
    return (uint16_t)((1u << count) - 1);
}

static size_t event_part_size(const CoopEventPart *p) {
    size_t offset = (size_t)p->part * COOP_EVENT_PART;
    size_t left = p->total - offset;
    return left < COOP_EVENT_PART ? left : COOP_EVENT_PART;
}

size_t coop_event_part_pack(uint8_t *out, size_t cap, const CoopEventPart *p) {
    uint16_t mask = coop_event_parts(p->total);
    if (!p->recipient_session || !p->id || !coop_event_kind(p->kind) || p->part >= 16 || !(mask & (1u << p->part))) return 0;
    size_t n = event_part_size(p);
    if (cap < COOP_EVENT_HEAD + n || (n && !p->bytes)) return 0;
    out[0] = 1, out[1] = p->kind;
    put64(out + 2, p->recipient_session), put64(out + 10, p->id);
    put16(out + 18, p->total), out[20] = p->part;
    if (n) memcpy(out + COOP_EVENT_HEAD, p->bytes, n);
    return COOP_EVENT_HEAD + n;
}

int coop_event_part_parse(const uint8_t *bytes, size_t n, CoopEventPart *out) {
    if (n < COOP_EVENT_HEAD || bytes[0] != 1) return 0;
    CoopEventPart p = {.kind = bytes[1], .recipient_session = get64(bytes + 2), .id = get64(bytes + 10),
                       .total = (uint16_t)get16(bytes + 18), .part = bytes[20], .bytes = bytes + COOP_EVENT_HEAD};
    uint16_t mask = coop_event_parts(p.total);
    if (!p.recipient_session || !p.id || !coop_event_kind(p.kind) || p.part >= 16 || !(mask & (1u << p.part)) ||
        n != COOP_EVENT_HEAD + event_part_size(&p)) return 0;
    *out = p;
    return 1;
}

size_t coop_event_ack_pack(uint8_t *out, size_t cap, const CoopEventAck *a) {
    if (cap < COOP_EVENT_ACK_SIZE || !a->sender_session || !a->id || !a->parts) return 0;
    out[0] = 2;
    put64(out + 1, a->sender_session), put64(out + 9, a->id), put16(out + 17, a->parts), put64(out + 19, a->epoch);
    return COOP_EVENT_ACK_SIZE;
}

int coop_event_ack_parse(const uint8_t *bytes, size_t n, CoopEventAck *out) {
    if (n != COOP_EVENT_ACK_SIZE || bytes[0] != 2) return 0;
    CoopEventAck a = {.sender_session = get64(bytes + 1), .id = get64(bytes + 9),
                     .parts = (uint16_t)get16(bytes + 17), .epoch = get64(bytes + 19)};
    if (!a.sender_session || !a.id || !a.parts) return 0;
    *out = a;
    return 1;
}

// ---- datagrams

size_t coop_dgram_pack(uint8_t *out, size_t cap, const CoopHdr *h, const void *payload, size_t n,
                       const uint8_t key[COOP_KEY_LEN]) {
    if (n > COOP_MAX_PAYLOAD || cap < COOP_HDR_LEN + n) return 0;
    put16(out, COOP_MAGIC);
    out[2] = h->ver, out[3] = h->type;
    put32(out + 4, h->room);
    out[8] = h->src, out[9] = h->dst;
    put16(out + 10, (uint32_t)n);
    put32(out + 12, h->seq);
    if (n) memmove(out + COOP_HDR_LEN, payload, n);   // the payload may already sit where it goes
    if (key) make_tag(key, out, out + COOP_HDR_LEN, n, out + 16);
    else memset(out + 16, 0, COOP_TAG_LEN);
    return COOP_HDR_LEN + n;
}

int coop_dgram_parse(const uint8_t *d, size_t n, CoopHdr *h, const uint8_t **payload) {
    if (n < COOP_HDR_LEN || n > COOP_MAX_DGRAM || get16(d) != COOP_MAGIC) return 0;
    uint32_t len = get16(d + 10);
    if (len != n - COOP_HDR_LEN) return 0;
    h->ver = d[2], h->type = d[3];
    h->room = get32(d + 4);
    h->src = d[8], h->dst = d[9];
    h->len = (uint16_t)len;
    h->seq = get32(d + 12);
    *payload = d + COOP_HDR_LEN;
    return 1;
}

int coop_dgram_verify(const uint8_t *d, size_t n, const uint8_t key[COOP_KEY_LEN]) {
    uint8_t tag[COOP_TAG_LEN], diff = 0;
    if (n < COOP_HDR_LEN) return 0;
    make_tag(key, d, d + COOP_HDR_LEN, n - COOP_HDR_LEN, tag);
    for (int i = 0; i < COOP_TAG_LEN; i++) diff |= (uint8_t)(tag[i] ^ d[16 + i]);
    return diff == 0;
}

int coop_dgram_tag_zero(const uint8_t *d) {
    uint8_t any = 0;
    for (int i = 0; i < COOP_TAG_LEN; i++) any |= d[16 + i];
    return any == 0;
}

// ---- names

// The length of the valid UTF-8 character at p (n bytes left), 0 when the bytes there are not one: no overlong forms,
// no surrogates, nothing above U+10FFFF.
static size_t utf8_len(const uint8_t *p, size_t n) {
    uint8_t c = p[0];
    if (c < 0x80) return 1;
    size_t len = c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
    if (!len || len > n) return 0;
    for (size_t i = 1; i < len; i++)
        if ((p[i] & 0xC0) != 0x80) return 0;
    if (c == 0xE0 && p[1] < 0xA0) return 0;    // overlong
    if (c == 0xED && p[1] > 0x9F) return 0;    // a surrogate
    if (c == 0xF0 && p[1] < 0x90) return 0;    // overlong
    if (c == 0xF4 && p[1] > 0x8F) return 0;    // above U+10FFFF
    return len;
}

// A character a log or a console may act on: C0, DEL, C1 (U+0080-U+009F), and the bidi controls U+061C, U+200E,
// U+200F, U+202A-U+202E and U+2066-U+2069.
static int control_char(const uint8_t *p, size_t len) {
    if (len == 1) return p[0] < 0x20 || p[0] == 0x7F;
    if (len == 2) return (p[0] == 0xC2 && p[1] < 0xA0) || (p[0] == 0xD8 && p[1] == 0x9C);
    if (len == 3 && p[0] == 0xE2 && p[1] == 0x80) return p[2] == 0x8E || p[2] == 0x8F || (p[2] >= 0xAA && p[2] <= 0xAE);
    if (len == 3 && p[0] == 0xE2 && p[1] == 0x81) return p[2] >= 0xA6 && p[2] <= 0xA9;
    return 0;
}

// At most max bytes of raw as valid UTF-8 into out (cap bytes, NUL-terminated): a control character and each byte that is
// not valid UTF-8 become '?', and the text is cut before the character that would not fit.
static size_t text_clean(char *out, size_t cap, const uint8_t *raw, size_t n, size_t max) {
    size_t at = 0, i = 0;
    if (!cap) return 0;
    while (i < n) {
        size_t len = utf8_len(raw + i, n - i), take = len ? len : 1;
        int bad = !len || control_char(raw + i, len);
        if (at + (bad ? 1 : take) > max || at + (bad ? 1 : take) + 1 > cap) break;
        if (bad) out[at++] = '?';
        else memcpy(out + at, raw + i, len), at += len;
        i += take;
    }
    out[at] = 0;
    return at;
}

size_t coop_name_clean(char *out, size_t cap, const uint8_t *raw, size_t n) {
    return text_clean(out, cap, raw, n, COOP_NAME_MAX);
}

// ---- client and relay messages

enum { CONNECT_FIXED = 43 };   // the fields before the name

size_t coop_connect_pack(uint8_t *out, size_t cap, const CoopConnect *c) {
    size_t nlen = bounded_len(c->name, COOP_NAME_MAX);
    size_t len = CONNECT_FIXED + nlen + 2 * COOP_COOKIE_LEN;
    size_t padded = len < COOP_CONNECT_MIN - COOP_HDR_LEN ? COOP_CONNECT_MIN - COOP_HDR_LEN : len;
    if (cap < padded) return 0;
    memset(out, 0, padded);
    out[0] = c->intent, out[1] = c->flags;
    memcpy(out + 2, c->locator, COOP_KEY_LEN);
    put64(out + 18, c->client_id);
    put64(out + 26, c->session);
    put64(out + 34, c->nonce);
    out[42] = (uint8_t)nlen;
    memcpy(out + CONNECT_FIXED, c->name, nlen);
    memcpy(out + CONNECT_FIXED + nlen, c->cookie, COOP_COOKIE_LEN);
    memcpy(out + CONNECT_FIXED + nlen + COOP_COOKIE_LEN, c->token, COOP_COOKIE_LEN);
    return padded;
}

int coop_connect_parse(const uint8_t *p, size_t n, CoopConnect *c) {
    if (n < CONNECT_FIXED) return 0;
    size_t nlen = p[42];
    if (nlen > COOP_NAME_MAX || CONNECT_FIXED + nlen + 2 * COOP_COOKIE_LEN > n) return 0;
    memset(c, 0, sizeof *c);
    c->intent = p[0], c->flags = p[1];
    memcpy(c->locator, p + 2, COOP_KEY_LEN);
    c->client_id = get64(p + 18);
    c->session = get64(p + 26);
    c->nonce = get64(p + 34);
    coop_name_clean(c->name, sizeof c->name, p + CONNECT_FIXED, nlen);
    memcpy(c->cookie, p + CONNECT_FIXED + nlen, COOP_COOKIE_LEN);
    memcpy(c->token, p + CONNECT_FIXED + nlen + COOP_COOKIE_LEN, COOP_COOKIE_LEN);
    return 1;
}

size_t coop_challenge_pack(uint8_t *out, size_t cap, uint64_t nonce, const uint8_t cookie[COOP_COOKIE_LEN]) {
    if (cap < 8 + COOP_COOKIE_LEN) return 0;
    put64(out, nonce);
    memcpy(out + 8, cookie, COOP_COOKIE_LEN);
    return 8 + COOP_COOKIE_LEN;
}

int coop_challenge_parse(const uint8_t *p, size_t n, uint64_t *nonce, uint8_t cookie[COOP_COOKIE_LEN]) {
    if (n != 8 + COOP_COOKIE_LEN) return 0;
    *nonce = get64(p);
    memcpy(cookie, p + 8, COOP_COOKIE_LEN);
    return 1;
}

size_t coop_roster_pack(uint8_t *out, size_t cap, const CoopRoster *r) {
    size_t at = 1;
    if (!cap || r->n > COOP_MAX_MEMBERS) return 0;
    out[0] = r->n;
    for (int i = 0; i < r->n; i++) {
        size_t nlen = bounded_len(r->m[i].name, COOP_NAME_MAX);
        if (at + 11 + nlen > cap) return 0;
        out[at] = r->m[i].id, out[at + 1] = r->m[i].flags;
        put64(out + at + 2, r->m[i].session);
        out[at + 10] = (uint8_t)nlen;
        memcpy(out + at + 11, r->m[i].name, nlen);
        at += 11 + nlen;
    }
    return at;
}

int coop_roster_parse(const uint8_t *p, size_t n, CoopRoster *r, size_t *used) {
    if (n < 1 || p[0] > COOP_MAX_MEMBERS) return 0;
    size_t at = 1;
    memset(r, 0, sizeof *r);
    r->n = p[0];
    for (int i = 0; i < r->n; i++) {
        if (at + 11 > n) return 0;
        size_t nlen = p[at + 10];
        if (nlen > COOP_NAME_MAX || at + 11 + nlen > n) return 0;
        r->m[i].id = p[at], r->m[i].flags = p[at + 1];
        r->m[i].session = get64(p + at + 2);
        coop_name_clean(r->m[i].name, sizeof r->m[i].name, p + at + 11, nlen);
        at += 11 + nlen;
    }
    if (used) *used = at;
    return 1;
}

size_t coop_joined_pack(uint8_t *out, size_t cap, const CoopJoined *j) {
    if (cap < 9 + COOP_COOKIE_LEN) return 0;
    out[0] = j->member;
    put64(out + 1, j->nonce);
    memcpy(out + 9, j->token, COOP_COOKIE_LEN);
    size_t k = coop_roster_pack(out + 9 + COOP_COOKIE_LEN, cap - 9 - COOP_COOKIE_LEN, &j->roster);
    return k ? 9 + COOP_COOKIE_LEN + k : 0;
}

int coop_joined_parse(const uint8_t *p, size_t n, CoopJoined *j) {
    if (n < 9 + COOP_COOKIE_LEN) return 0;
    memset(j, 0, sizeof *j);
    j->member = p[0];
    j->nonce = get64(p + 1);
    memcpy(j->token, p + 9, COOP_COOKIE_LEN);
    return coop_roster_parse(p + 9 + COOP_COOKIE_LEN, n - 9 - COOP_COOKIE_LEN, &j->roster, NULL);
}

size_t coop_error_pack(uint8_t *out, size_t cap, const CoopError *e) {
    size_t tlen = bounded_len(e->text, sizeof e->text - 1);
    if (cap < 10 + tlen) return 0;
    out[0] = e->reason;
    put64(out + 1, e->nonce);
    out[9] = (uint8_t)tlen;
    memcpy(out + 10, e->text, tlen);
    return 10 + tlen;
}

int coop_error_parse(const uint8_t *p, size_t n, CoopError *e) {
    if (n < 10 || 10u + p[9] > n) return 0;
    memset(e, 0, sizeof *e);
    e->reason = p[0];
    e->nonce = get64(p + 1);
    text_clean(e->text, sizeof e->text, p + 10, p[9], sizeof e->text - 1);   // for the log: printable UTF-8 only
    return 1;
}

size_t coop_kick_pack(uint8_t *out, size_t cap, uint8_t member, uint64_t session) {
    if (cap < 9) return 0;
    out[0] = member;
    put64(out + 1, session);
    return 9;
}

int coop_kick_parse(const uint8_t *p, size_t n, uint8_t *member, uint64_t *session) {
    if (n != 9) return 0;
    *member = p[0];
    *session = get64(p + 1);
    return 1;
}

size_t coop_u32_pack(uint8_t *out, size_t cap, uint32_t v) {
    if (cap < 4) return 0;
    put32(out, v);
    return 4;
}

int coop_u32_parse(const uint8_t *p, size_t n, uint32_t *v) {
    if (n < 4) return 0;
    *v = get32(p);
    return 1;
}

// ---- sealed player messages

static void env_nonce(uint8_t nonce[24], uint64_t session, uint32_t counter, uint8_t src) {
    memset(nonce, 0, 24);
    put64(nonce, session);
    put32(nonce + 8, counter);
    nonce[12] = src;
}

size_t coop_seal(uint8_t *out, size_t cap, const uint8_t key[COOP_MSG_KEY_LEN], uint8_t src, uint8_t dst, uint64_t session,
                 uint32_t counter, uint8_t kind, const void *bytes, size_t n) {
    size_t total = COOP_ENV_OVERHEAD + 1 + n;
    if (n > COOP_MAX_MESSAGE || cap < total) return 0;
    uint8_t nonce[24], ad[2] = {dst, COOP_ENV_V1};
    out[0] = COOP_ENV_V1;
    put64(out + 1, session);
    put32(out + 9, counter);
    uint8_t *plain = out + COOP_ENV_HDR;
    if (n) memmove(plain + 1, bytes, n);
    plain[0] = kind;
    env_nonce(nonce, session, counter, src);
    crypto_aead_lock(plain, out + COOP_ENV_HDR + 1 + n, key, nonce, ad, sizeof ad, plain, 1 + n);
    return total;
}

int coop_envelope_peek(const uint8_t *p, size_t n, uint64_t *session, uint32_t *counter) {
    if (n < COOP_ENV_OVERHEAD + 1 || p[0] != COOP_ENV_V1) return 0;
    *session = get64(p + 1);
    *counter = get32(p + 9);
    return 1;
}

int coop_open(const uint8_t *p, size_t n, const uint8_t key[COOP_MSG_KEY_LEN], uint8_t src, uint8_t dst, uint8_t *kind,
              uint8_t *out, size_t cap, size_t *nout) {
    uint64_t session;
    uint32_t counter;
    if (!coop_envelope_peek(p, n, &session, &counter)) return 0;
    size_t len = n - COOP_ENV_OVERHEAD;   // kind and bytes
    uint8_t plain[COOP_MAX_PAYLOAD], nonce[24], ad[2] = {dst, COOP_ENV_V1};
    if (len > sizeof plain || cap < len - 1) return 0;
    env_nonce(nonce, session, counter, src);
    if (crypto_aead_unlock(plain, p + n - COOP_ENV_MAC, key, nonce, ad, sizeof ad, p + COOP_ENV_HDR, len)) return 0;
    *kind = plain[0];
    if (len > 1) memcpy(out, plain + 1, len - 1);
    *nout = len - 1;
    crypto_wipe(plain, len);
    return 1;
}

// ---- signatures

void coop_sign_keypair(const uint8_t seed[32], uint8_t sk[COOP_SK_LEN], uint8_t pk[COOP_PK_LEN]) {
    uint8_t s[32];
    memcpy(s, seed, sizeof s);   // the library wipes the seed it is given
    crypto_eddsa_key_pair(sk, pk, s);
}

void coop_sign(uint8_t sig[COOP_SIG_LEN], const uint8_t sk[COOP_SK_LEN], const void *msg, size_t n) {
    crypto_eddsa_sign(sig, sk, msg, n);
}

int coop_sign_check(const uint8_t sig[COOP_SIG_LEN], const uint8_t pk[COOP_PK_LEN], const void *msg, size_t n) {
    return crypto_eddsa_check(sig, pk, msg, n) == 0;
}

void coop_blake2b(uint8_t *out, size_t outlen, const void *key, size_t klen, const void *msg, size_t n) {
    crypto_blake2b_keyed(out, outlen, key, klen, msg, n);
}

// ---- POS

static void putf(uint8_t *p, float f) {
    uint32_t v;
    memcpy(&v, &f, 4);
    put32(p, v);
}

// The f32 at p into *f; 0 when it is an infinity or a NaN (all exponent bits set), which a pose never holds.
static int getf(const uint8_t *p, float *f) {
    uint32_t v = get32(p);
    memcpy(f, &v, 4);
    return (v & 0x7f800000u) != 0x7f800000u;
}

// 1 when p[0..n) is printable ASCII: a POS's names reach the log and the game's animation lookup.
static int printable(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (p[i] < 0x20 || p[i] > 0x7e) return 0;
    return 1;
}

enum { POS_HEAD = 11 };   // version, pseq, t_ms, flags, area length

// 1 when flags are ones a POS carries: the five bits coop_proto.h defines, and EVENT only with a place (IN_WORLD, not SLOW). No other bit is read.
static int pos_flags_ok(unsigned flags) {
    if (flags & ~(unsigned)(COOP_POS_ADULT | COOP_POS_IN_WORLD | COOP_POS_LOADED | COOP_POS_SLOW | COOP_POS_EVENT)) return 0;
    return !(flags & COOP_POS_EVENT) || ((flags & COOP_POS_IN_WORLD) && !(flags & COOP_POS_SLOW));
}

size_t coop_pos_pack(uint8_t *out, size_t cap, const CoopPos *p) {
    if (p->nslots > COOP_POS_SLOTS || (p->hands & ~COOP_HAND_MASK) || !pos_flags_ok(p->flags)) return 0;
    if (p->health_q > p->max_health_q || p->max_health_q > COOP_POS_HEALTH_MAX) return 0;
    size_t alen = bounded_len(p->area, COOP_POS_TEXT), n = POS_HEAD + alen + 17 + 10;
    int slots = p->nslots;
    for (int i = 0; i < slots; i++) n += 1 + bounded_len(p->slot[i].node, COOP_POS_TEXT) + 4;
    if (cap < n) return 0;
    out[0] = COOP_POS_VERSION;
    put32(out + 1, p->pseq);
    put32(out + 5, p->t_ms);
    out[9] = p->flags, out[10] = (uint8_t)alen;
    memcpy(out + POS_HEAD, p->area, alen);
    uint8_t *q = out + POS_HEAD + alen;
    for (int k = 0; k < 3; k++) putf(q + 4 * k, p->pos[k]);
    putf(q + 12, p->yaw);
    q[16] = (uint8_t)slots, q += 17;
    for (int i = 0; i < slots; i++) {
        size_t len = bounded_len(p->slot[i].node, COOP_POS_TEXT);
        q[0] = (uint8_t)len;
        memcpy(q + 1, p->slot[i].node, len);
        putf(q + 1 + len, p->slot[i].frame);
        q += 1 + len + 4;
    }
    q[0] = p->sword, q[1] = p->shield, q[2] = p->hands;
    put16(q + 3, p->health_q), put16(q + 5, p->max_health_q);
    q[7] = p->tunic, q[8] = p->boots, q[9] = p->mask;
    return n;
}

int coop_pos_parse(const uint8_t *p, size_t n, CoopPos *out) {
    if (n < POS_HEAD || p[0] != COOP_POS_VERSION || p[10] > COOP_POS_TEXT || n < POS_HEAD + p[10] + 17u || !pos_flags_ok(p[9]) ||
        !printable(p + POS_HEAD, p[10]))
        return 0;
    CoopPos r;
    memset(&r, 0, sizeof r);
    r.pseq = get32(p + 1), r.t_ms = get32(p + 5), r.flags = p[9];
    memcpy(r.area, p + POS_HEAD, p[10]);
    size_t at = POS_HEAD + (size_t)p[10];
    int finite = 1;
    for (int k = 0; k < 3; k++) finite &= getf(p + at + 4 * k, &r.pos[k]);
    finite &= getf(p + at + 12, &r.yaw);
    r.nslots = p[at + 16], at += 17;
    if (!finite || r.nslots > COOP_POS_SLOTS) return 0;
    for (int i = 0; i < r.nslots; i++) {
        if (at >= n || p[at] > COOP_POS_TEXT || at + 1 + p[at] + 4 > n || !printable(p + at + 1, p[at]) ||
            !getf(p + at + 1 + p[at], &r.slot[i].frame))
            return 0;
        memcpy(r.slot[i].node, p + at + 1, p[at]);
        at += 1u + p[at] + 4;
    }
    if (at + 10 != n || (p[at + 2] & ~COOP_HAND_MASK)) return 0;
    r.sword = p[at], r.shield = p[at + 1], r.hands = p[at + 2];
    r.health_q = get16(p + at + 3), r.max_health_q = get16(p + at + 5);
    r.tunic = p[at + 7], r.boots = p[at + 8], r.mask = p[at + 9];
    if (r.health_q > r.max_health_q || r.max_health_q > COOP_POS_HEALTH_MAX) return 0;
    *out = r;
    return 1;
}

int coop_pos_fresh(CoopPosSeen *s, uint64_t session, uint32_t pseq, uint64_t now_ms) {
    int again = !s->any || s->session != session || now_ms - s->at_ms >= COOP_POS_QUIET_MS;
    if (!again && pseq <= s->last) return 0;
    s->any = 1, s->session = session, s->last = pseq, s->at_ms = now_ms;
    return again ? 2 : 1;
}

// ---- PATH

static int ice_char(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' || c == '/'; }

static int ice_text_ok(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (!ice_char(s[i])) return 0;
    return 1;
}

enum { PATH_HEAD = 18, PATH_CAND = 24, PATH_CANDIDATES_FIXED = PATH_HEAD + 1 + COOP_PATH_UFRAG + COOP_PATH_PWD + 2 };

static int cand_ok(const CoopCand *c) {
    if (c->type != COOP_CAND_HOST && c->type != COOP_CAND_SRFLX) return 0;
    if (c->family != 4 && c->family != 6) return 0;
    if (c->family == 4)
        for (int i = 4; i < 16; i++)
            if (c->ip[i]) return 0;
    return c->port != 0;
}

size_t coop_path_pack(uint8_t *out, size_t cap, const CoopPathMsg *m) {
    size_t n;
    switch (m->op) {
    case COOP_PATH_HELLO: n = PATH_HEAD + 2; break;
    case COOP_PATH_CANDIDATES: n = PATH_CANDIDATES_FIXED + PATH_CAND * (size_t)m->n; break;
    case COOP_PATH_PROBE:
    case COOP_PATH_ECHO: n = PATH_HEAD + 5; break;
    case COOP_PATH_CLOSE: n = PATH_HEAD + 1; break;
    default: return 0;
    }
    if (!m->sender || !m->receiver || !m->attempt || cap < n) return 0;
    if (m->op == COOP_PATH_HELLO && (m->flags & ~(COOP_PATH_F_DIRECT | COOP_PATH_F_HOSTS_RELAY))) return 0;
    if (m->op == COOP_PATH_CANDIDATES) {
        if (m->n > COOP_PATH_MAX_CANDS || m->done > 1 || bounded_len(m->ufrag, COOP_PATH_UFRAG + 1) != COOP_PATH_UFRAG ||
            bounded_len(m->pwd, COOP_PATH_PWD + 1) != COOP_PATH_PWD || !ice_text_ok(m->ufrag, COOP_PATH_UFRAG) || !ice_text_ok(m->pwd, COOP_PATH_PWD))
            return 0;
        for (int i = 0; i < m->n; i++)
            if (!cand_ok(&m->cand[i])) return 0;
    }
    out[0] = COOP_PATH_V1, out[1] = m->op;
    put64(out + 2, m->sender), put64(out + 10, m->receiver);
    uint8_t *q = out + PATH_HEAD;
    switch (m->op) {
    case COOP_PATH_HELLO: q[0] = m->flags, q[1] = m->attempt; break;
    case COOP_PATH_CANDIDATES:
        q[0] = m->attempt;
        memcpy(q + 1, m->ufrag, COOP_PATH_UFRAG);
        memcpy(q + 1 + COOP_PATH_UFRAG, m->pwd, COOP_PATH_PWD);
        q[1 + COOP_PATH_UFRAG + COOP_PATH_PWD] = m->done, q[2 + COOP_PATH_UFRAG + COOP_PATH_PWD] = m->n;
        q += 3 + COOP_PATH_UFRAG + COOP_PATH_PWD;
        for (int i = 0; i < m->n; i++, q += PATH_CAND) {
            q[0] = m->cand[i].type, q[1] = m->cand[i].family;
            memcpy(q + 2, m->cand[i].ip, 16);
            put16(q + 18, m->cand[i].port), put32(q + 20, m->cand[i].priority);
        }
        break;
    case COOP_PATH_PROBE:
    case COOP_PATH_ECHO: put32(q, m->token), q[4] = m->attempt; break;
    case COOP_PATH_CLOSE: q[0] = m->attempt; break;
    }
    return n;
}

int coop_path_parse(const uint8_t *p, size_t n, CoopPathMsg *m) {
    if (n < PATH_HEAD + 1 || p[0] != COOP_PATH_V1) return 0;
    CoopPathMsg r;
    memset(&r, 0, sizeof r);
    r.op = p[1], r.sender = get64(p + 2), r.receiver = get64(p + 10);
    if (!r.sender || !r.receiver) return 0;
    const uint8_t *q = p + PATH_HEAD;
    switch (r.op) {
    case COOP_PATH_HELLO:
        if (n != PATH_HEAD + 2 || (q[0] & ~(COOP_PATH_F_DIRECT | COOP_PATH_F_HOSTS_RELAY))) return 0;
        r.flags = q[0], r.attempt = q[1];
        break;
    case COOP_PATH_CANDIDATES: {
        if (n < PATH_CANDIDATES_FIXED) return 0;
        r.attempt = q[0];
        memcpy(r.ufrag, q + 1, COOP_PATH_UFRAG);
        memcpy(r.pwd, q + 1 + COOP_PATH_UFRAG, COOP_PATH_PWD);
        r.done = q[1 + COOP_PATH_UFRAG + COOP_PATH_PWD], r.n = q[2 + COOP_PATH_UFRAG + COOP_PATH_PWD];
        if (r.done > 1 || r.n > COOP_PATH_MAX_CANDS || n != PATH_CANDIDATES_FIXED + PATH_CAND * (size_t)r.n ||
            !ice_text_ok(r.ufrag, COOP_PATH_UFRAG) || !ice_text_ok(r.pwd, COOP_PATH_PWD))
            return 0;
        q += 3 + COOP_PATH_UFRAG + COOP_PATH_PWD;
        for (int i = 0; i < r.n; i++, q += PATH_CAND) {
            r.cand[i].type = q[0], r.cand[i].family = q[1];
            memcpy(r.cand[i].ip, q + 2, 16);
            r.cand[i].port = (uint16_t)get16(q + 18), r.cand[i].priority = get32(q + 20);
            if (!cand_ok(&r.cand[i])) return 0;
        }
        break;
    }
    case COOP_PATH_PROBE:
    case COOP_PATH_ECHO:
        if (n != PATH_HEAD + 5) return 0;
        r.token = get32(q), r.attempt = q[4];
        break;
    case COOP_PATH_CLOSE:
        if (n != PATH_HEAD + 1) return 0;
        r.attempt = q[0];
        break;
    default: return 0;
    }
    if (!r.attempt) return 0;
    *m = r;
    return 1;
}

// ---- BUILD

static int build_label_char(uint8_t c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '.' || c == '-' || c == '_' || c == '+';
}

// A name a screen may be given: printable ASCII (0x20 to 0x7E) and no double quote (words put a mod's name between two).
static int mods_name_char(uint8_t c) { return c >= 0x20 && c < 0x7F && c != '"'; }

// len bytes as a name a screen may be given, at most cap - 1 characters: a double quote is ', and a run of bytes that is not printable ASCII (a control
// character, a letter of UTF-8 or of a code page) is one ?, so that a folder named in UTF-8 on one PC and in a code page on another has one name on both.
static size_t mods_clean(char *out, size_t cap, const uint8_t *in, size_t len) {
    size_t n = 0;
    int run = 0;
    for (size_t i = 0; i < len && n + 1 < cap; i++) {
        if (in[i] == '"') out[n++] = '\'', run = 0;
        else if (mods_name_char(in[i])) out[n++] = (char)in[i], run = 0;
        else if (!run) out[n++] = '?', run = 1;
    }
    out[n] = 0;
    return n;
}

size_t coop_mods_name(char *out, size_t cap, const char *name) {
    if (!cap) return 0;
    const char *last = name;
    for (const char *q = name; *q; q++)
        if ((*q == '/' || *q == '\\') && q[1]) last = q + 1;
    size_t len = 0;
    while (last[len] && last[len] != '/' && last[len] != '\\') len++;
    size_t n = mods_clean(out, cap < COOP_MODS_NAME_MAX + 1 ? cap : COOP_MODS_NAME_MAX + 1, (const uint8_t *)last, len);
    if (!n && cap > 1) out[n++] = '?', out[n] = 0;
    return n;
}

void coop_mods_empty(CoopMods *out) { coop_mods_finish(out, NULL, 0); }

static char lower_ascii(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }
// What a mod is by in the digest: its full name as the wire says it (mods_clean), in lower case, at most 255 characters. A folder's case, and the encoding
// of a letter that is not ASCII, are not differences; the order of the mods is the order of these.
static size_t mods_key(char out[256], const char *name) {
    const size_t n = mods_clean(out, 256, (const uint8_t *)name, bounded_len(name, 1024));
    for (size_t i = 0; i < n; i++) out[i] = lower_ascii(out[i]);
    return n;
}
// By key; two mods with one key by their hashes, then by the bytes of their names, so that the order is the same on every PC.
static int sum_cmp(const void *a, const void *b) {
    const CoopModSum *x = (const CoopModSum *)a, *y = (const CoopModSum *)b;
    char kx[256], ky[256];
    mods_key(kx, x->name), mods_key(ky, y->name);
    int c = strcmp(kx, ky);
    if (!c) c = memcmp(x->hash, y->hash, sizeof x->hash);
    return c ? c : strcmp(x->name, y->name);
}

void coop_mods_finish(CoopMods *out, CoopModSum *sums, size_t n) {
    memset(out, 0, sizeof *out);
    if (n > 1) qsort(sums, n, sizeof *sums, sum_cmp);
    crypto_blake2b_ctx ctx;
    crypto_blake2b_init(&ctx, 16);
    crypto_blake2b_update(&ctx, (const uint8_t *)COOP_MODS_DOMAIN, strlen(COOP_MODS_DOMAIN));
    for (size_t i = 0; i < n; i++) {
        char key[256];
        const size_t len = mods_key(key, sums[i].name);
        const uint8_t l = (uint8_t)len;
        crypto_blake2b_update(&ctx, &l, 1);
        crypto_blake2b_update(&ctx, (const uint8_t *)key, len);
        crypto_blake2b_update(&ctx, sums[i].hash, 16);
    }
    uint8_t h[16];
    crypto_blake2b_final(&ctx, h);
    out->known = 1;
    out->whole = 0;
    for (int i = 7; i >= 0; i--) out->whole = out->whole << 8 | h[i];
    out->count = (uint8_t)(n > 255 ? 255 : n);
    out->shown = (uint8_t)(n > COOP_MODS_MAX ? COOP_MODS_MAX : n);
    for (unsigned i = 0; i < out->shown; i++) {
        coop_mods_name(out->mod[i].name, sizeof out->mod[i].name, sums[i].name);
        out->mod[i].hash = (uint32_t)sums[i].hash[0] | (uint32_t)sums[i].hash[1] << 8 | (uint32_t)sums[i].hash[2] << 16 | (uint32_t)sums[i].hash[3] << 24;
    }
}

int coop_mods_judge(const CoopMods *mine, const CoopMods *theirs) {
    if (!mine->known || !theirs->known) return COOP_COMPAT_PENDING;
    return mine->whole == theirs->whole ? COOP_COMPAT_SAME : COOP_COMPAT_MODS;
}

// A digest that can be said as it is: no more listed than counted or than the limit, names that need no change.
static int mods_sendable(const CoopMods *m) {
    if (m->shown > m->count || m->shown > COOP_MODS_MAX) return 0;
    for (unsigned i = 0; i < m->shown; i++) {
        const size_t n = bounded_len(m->mod[i].name, COOP_MODS_NAME_MAX + 1);
        if (!n || n > COOP_MODS_NAME_MAX) return 0;
        for (size_t k = 0; k < n; k++)
            if (!mods_name_char((uint8_t)m->mod[i].name[k])) return 0;
    }
    return 1;
}

size_t coop_build_pack(uint8_t *out, size_t cap, const CoopBuild *b) {
    const size_t n = bounded_len(b->label, COOP_BUILD_LABEL_MAX + 1);
    if (!b->version || n > COOP_BUILD_LABEL_MAX || cap < 4 + n) return 0;
    for (size_t i = 0; i < n; i++)
        if (!build_label_char((uint8_t)b->label[i])) return 0;
    out[0] = COOP_BUILD_V1;
    put16(out + 1, b->version);
    out[3] = (uint8_t)n;
    memcpy(out + 4, b->label, n);
    size_t at = 4 + n;
    if (!b->mods.known) return at;
    if (!mods_sendable(&b->mods)) return 0;
    size_t need = 11;
    for (unsigned i = 0; i < b->mods.shown; i++) need += 1 + bounded_len(b->mods.mod[i].name, COOP_MODS_NAME_MAX) + 4;
    if (cap < at + need) return 0;
    out[at++] = COOP_MODS_V1, out[at++] = b->mods.count, out[at++] = b->mods.shown;
    put64(out + at, b->mods.whole), at += 8;
    for (unsigned i = 0; i < b->mods.shown; i++) {
        const size_t len = bounded_len(b->mods.mod[i].name, COOP_MODS_NAME_MAX);
        out[at++] = (uint8_t)len;
        memcpy(out + at, b->mods.mod[i].name, len), at += len;
        put32(out + at, b->mods.mod[i].hash), at += 4;
    }
    return at;
}

// The digest after a BUILD's label, at p (n bytes left): 1 and *m when it is one, 0 when it is none, malformed or cut short.
static int mods_parse(const uint8_t *p, size_t n, CoopMods *m) {
    if (n < 11 || p[0] < COOP_MODS_V1) return 0;
    const unsigned count = p[1], shown = p[2];
    if (shown > count || shown > COOP_MODS_MAX) return 0;
    CoopMods r;
    memset(&r, 0, sizeof r);
    r.known = 1, r.count = (uint8_t)count, r.shown = (uint8_t)shown, r.whole = get64(p + 3);
    size_t at = 11;
    for (unsigned i = 0; i < shown; i++) {
        if (at >= n) return 0;
        const size_t len = p[at++];
        if (!len || len > COOP_MODS_NAME_MAX || at + len + 4 > n) return 0;
        mods_clean(r.mod[i].name, sizeof r.mod[i].name, p + at, len);
        at += len;
        r.mod[i].hash = get32(p + at), at += 4;
    }
    *m = r;
    return 1;
}

int coop_build_parse(const uint8_t *p, size_t n, CoopBuild *b) {
    if (!p || n < 4 || p[0] < COOP_BUILD_V1) return 0;
    const size_t len = p[3];
    if (len > COOP_BUILD_LABEL_MAX || 4 + len > n) return 0;
    const uint32_t version = get16(p + 1);
    if (!version) return 0;
    memset(b, 0, sizeof *b);
    b->version = (uint16_t)version;
    int label_ok = 1;
    for (size_t i = 0; i < len; i++)
        label_ok &= build_label_char(p[4 + i]);   // (the number stands; the text does not)
    if (label_ok) memcpy(b->label, p + 4, len);
    if (!mods_parse(p + 4 + len, n - 4 - len, &b->mods)) memset(&b->mods, 0, sizeof b->mods);
    return 1;
}

int coop_build_judge(unsigned mine, unsigned theirs) {
    if (!theirs) return COOP_COMPAT_NONE;
    return theirs == mine ? COOP_COMPAT_SAME : theirs < mine ? COOP_COMPAT_OLDER : COOP_COMPAT_NEWER;
}

int coop_version_words(int compat, const char *name, const char *label, CoopVersionWords *out) {
    if (compat != COOP_COMPAT_OLDER && compat != COOP_COMPAT_NEWER && compat != COOP_COMPAT_NONE) return 0;
    char who[COOP_NAME_MAX + 1], build[COOP_BUILD_LABEL_MAX + 1];   // ("r17 or earlier" is 14 characters)
    const size_t wn = name ? bounded_len(name, COOP_NAME_MAX) : 0;
    if (wn) memcpy(who, name, wn);
    who[wn] = 0;
    if (compat == COOP_COMPAT_NONE) {
        snprintf(build, sizeof build, "%s or earlier", COOP_BUILD_LAST_UNVERSIONED);
    } else {
        const size_t ln = label ? bounded_len(label, COOP_BUILD_LABEL_MAX) : 0;
        if (ln) memcpy(build, label, ln);
        build[ln] = 0;
    }
    const int older = compat != COOP_COMPAT_NEWER;
    snprintf(out->line1, sizeof out->line1, "%s uses %s co-op version%s%s%s.", who, older ? "an older" : "a newer", build[0] ? " (" : "", build, build[0] ? ")" : "");
    snprintf(out->line2, sizeof out->line2, "%s", older ? "Both players need the same Longshot test build; ask them to update." :
                                                          "Both players need the same Longshot test build; update your game.");
    if (older) snprintf(out->full, sizeof out->full, "%s Both players need the same Longshot test build: ask %s to update to the newest one.", out->line1, who);
    else snprintf(out->full, sizeof out->full, "%s Both players need the same Longshot test build: update your game to the newest one.", out->line1);
    return 1;
}

// ---- the words for two games with other mods

static int mods_same_name(const char *a, const char *b) {
    for (;; a++, b++) {
        const char x = *a >= 'A' && *a <= 'Z' ? (char)(*a - 'A' + 'a') : *a, y = *b >= 'A' && *b <= 'Z' ? (char)(*b - 'A' + 'a') : *b;
        if (x != y) return 0;
        if (!x) return 1;
    }
}
// The index of the entry of m that has this name, -1 when none of those listed has.
static int mods_find(const CoopMods *m, const char *name) {
    for (unsigned i = 0; i < m->shown; i++)
        if (mods_same_name(m->mod[i].name, name)) return (int)i;
    return -1;
}
// A name at most `max` characters: cut with two dots after what fits.
static void mods_clip(char *out, size_t cap, const char *name, size_t max) {
    const size_t n = bounded_len(name, COOP_MODS_NAME_MAX);
    if (n <= max || max < 3) {
        memcpy(out, name, n < cap - 1 ? n : cap - 1), out[n < cap - 1 ? n : cap - 1] = 0;
        return;
    }
    memcpy(out, name, max - 2), out[max - 2] = out[max - 1] = '.', out[max] = 0;
}

// The sentence by what the listed mods say: each side has one the other has not; the same mod with other files; they have what you have not; they lack
// what you have; or nothing to point at (the lists agree and the digests do not: a mod beyond the listed ones, or a mod's order).
int coop_mods_words(const CoopMods *mine, const CoopMods *theirs, const char *name, CoopVersionWords *out) {
    if (coop_mods_judge(mine, theirs) != COOP_COMPAT_MODS) return 0;
    char who[COOP_NAME_MAX + 1];
    const size_t wn = name ? bounded_len(name, COOP_NAME_MAX) : 0;
    if (wn) memcpy(who, name, wn);
    who[wn] = 0;
    unsigned only_theirs = 0, only_mine = 0, changed = 0;
    int first_theirs = -1, first_mine = -1, first_changed = -1;
    for (unsigned i = 0; i < theirs->shown; i++) {
        const int j = mods_find(mine, theirs->mod[i].name);
        if (j < 0) {
            if (!only_theirs++) first_theirs = (int)i;
        } else if (mine->mod[j].hash != theirs->mod[i].hash) {
            if (!changed++) first_changed = (int)i;
        }
    }
    for (unsigned i = 0; i < mine->shown; i++)
        if (mods_find(theirs, mine->mod[i].name) < 0 && !only_mine++) first_mine = (int)i;
    // a mod is missing from a game only when the game's whole list is here: a mod beyond the listed ones may be the one
    if (mine->shown != mine->count) only_theirs = 0;
    if (theirs->shown != theirs->count) only_mine = 0;
    const char *t = first_theirs >= 0 ? theirs->mod[first_theirs].name : "", *m = first_mine >= 0 ? mine->mod[first_mine].name : "";
    const char *c = first_changed >= 0 ? theirs->mod[first_changed].name : "";
    char a[COOP_MODS_NAME_MAX + 1], b[COOP_MODS_NAME_MAX + 1], line[256];
    for (size_t k = COOP_MODS_NAME_MAX;; k--) {
        mods_clip(a, sizeof a, only_theirs ? t : only_mine ? m : c, k);
        mods_clip(b, sizeof b, m, k);
        if (only_theirs && only_mine) snprintf(line, sizeof line, "%s has \"%s\"; you have \"%s\".", who, a, b);
        else if (only_theirs) {
            if (only_theirs == 1) snprintf(line, sizeof line, "%s has \"%s\", which you do not have.", who, a);
            else snprintf(line, sizeof line, "%s has %u mods you do not have, such as \"%s\".", who, only_theirs, a);
        } else if (only_mine) {
            if (only_mine == 1) snprintf(line, sizeof line, "%s does not have your mod \"%s\".", who, a);
            else snprintf(line, sizeof line, "%s does not have %u of your mods, such as \"%s\".", who, only_mine, a);
        } else if (changed) {
            if (changed == 1) snprintf(line, sizeof line, "%s has other files in \"%s\".", who, a);
            else snprintf(line, sizeof line, "%s has other files in %u mods, such as \"%s\".", who, changed, a);
        } else {
            snprintf(line, sizeof line, "%s's mods are not the same as yours.", who);
        }
        if (strlen(line) <= COOP_VERSION_LINE || k <= 3) break;
    }
    const size_t ln = bounded_len(line, sizeof out->line1 - 1);   // (at most COOP_VERSION_LINE: the loop above cuts the names until it is)
    memcpy(out->line1, line, ln), out->line1[ln] = 0;
    snprintf(out->line2, sizeof out->line2, "Both players need exactly the same mods, files included.");
    snprintf(out->full, sizeof out->full, "%s %s", out->line1, out->line2);
    return 1;
}
