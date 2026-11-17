// Fuzz harness: co-op's progress sync engine (host/coop_state.c): the DIGEST and SECTION messages a room member sends (identities,
// the maker's signed rules, the sums of the sections, signed flag values and pool records), the signature checks and budgets,
// acceptance of a room, the merge, the sections that go out, and what the game is handed.
//
// The engine under test (L, member 1) is in a room with members 2 to 4. A second engine R (member 2, the room's maker) makes valid
// signed messages: the harness hands L what R sent, changed or not. EdDSA cannot be passed by mutating bytes, so the engine is
// compiled with -Dcoop_sign_check=fz_sign_check (fuzz_common.h) and the first input byte says how signatures are judged: really
// (R's messages pass, nothing else does), all good, or by the first byte of the signature.
//
// Input: a settings byte (signature mode, whether L made the room) and then operations until the input ends or 200 are done:
//    0 digest     a DIGEST message of bytes as they are, from a member
//    1 section    a SECTION message of bytes as they are
//    2 identity   a DIGEST built from fields: an identity (key from a small set, the session before, a name), a charter (epoch, modes,
//                 pools' epoch, admitted and removed keys, the maker's key, signed rules) or none, and the sums of the 64 sections
//    3 values     a SECTION built from fields: flags (category, hash, value) and pool records (key, epoch, counts), counter, signature
//    4 tick       the clock goes on; both engines send what they send (digests, pushes, sections)
//    5 pass       a message R sent earlier goes to L: whole, with a byte changed, cut short, or twice
//    6 accept     L's player accepts the offer (the copy of the save is made), or takes the acceptance back
//    7 local      the game of L reports a flag or a counter; the game of R does
//    8 room       the room's roster changes (members, sessions, who the relay names the maker), or the room is left and made again
//    9 take       the game of L takes what the room has: values handed over, counters written, one handed back
//   10 admin      remove a member or a key, reset the pools, another save, temporary save on or off, consent for presence or downloads
// Checked: nothing that is sent is longer than a message; what the game is handed is within the limits it gave; the registers stay
// bounded; a flag's merged value never goes down while the room's code stays (another code forgets everything merged: nothing of one
// room reaches the next, host/coop_state.h); the offer's lists are in bounds; and AddressSanitizer and
// UBSan watch every access.
#include <string.h>

#include "../../host/coop_proto.h"
#include "../../host/coop_state.h"
#include "fuzz_common.h"

enum { CATS = COOP_CAT_N, HASHES = 24, SCHEMA = 0xC0FFEE, OUTBOX = 64 };
static const char *ROOMS[] = {"FUZZ01", "FUZZ02"};

typedef struct { uint8_t bytes[COOP_MAX_MESSAGE]; size_t n; uint8_t kind; } Out;
typedef struct { Out q[OUTBOX]; unsigned head, tail; int refuse; } Box;
static Box box_l, box_r;

static uint8_t seed_l[32], seed_r[32];
static uint8_t pk_l[COOP_PK_LEN], pk_r[COOP_PK_LEN], sk_tmp[COOP_SK_LEN];

static uint32_t hash_of(int cat, int k) { return ((uint32_t)cat << 12) | (uint32_t)k; }

// The game's table: a flag is shared when its hash says its own category and its number is below HASHES.
static uint32_t limit_fn(int cat, uint32_t hash, void *user) {
    (void)user;
    if ((int)(hash >> 12) != cat || (hash & 0xFFF) >= HASHES) return 0;
    return cat == COOP_CAT_ITEMS ? 4 : cat == COOP_CAT_KEYS ? 15 : coop_cat_is_pool(cat) ? 999 : 1;
}

static int send_fn(int member, uint8_t kind, const uint8_t *bytes, size_t n, void *user) {
    Box *b = user;
    FZ_REQUIRE(n <= COOP_MAX_MESSAGE && n >= 1, "the engine sent a message of %zu bytes", n);
    FZ_REQUIRE((kind == COOP_K_DIGEST || kind == COOP_K_SECTION) && bytes[0] == COOP_K_DIGEST_VER, "the engine sent kind %u version %u", kind, bytes[0]);
    FZ_REQUIRE(member >= 0 && member <= COOP_MAX_MEMBERS, "to member %d", member);
    if (b->refuse) return 0;
    Out *o = &b->q[b->head++ % OUTBOX];
    if (b->head - b->tail > OUTBOX) b->tail = b->head - OUTBOX;
    memcpy(o->bytes, bytes, n), o->n = n, o->kind = kind;
    return 1;
}

static CoopSync *L, *R;
static uint64_t now_ms;
static int made_by_l;
static int in_room;
static int room_code = -1;                 // the code (an index into ROOMS) both engines are in, -1 when L is in none
static uint32_t last_flag[CATS][HASHES];   // the merged values seen: they never go down while the room's code stays

static void forget(void) { memset(last_flag, 0, sizeof last_flag); }

static void make_engine(CoopSync **e, int id, const uint8_t seed[32], const char *name) {
    *e = coop_sync_new((uint64_t)id * 0x1111, SCHEMA);
    static const uint8_t index_key[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    coop_sync_limits(*e, limit_fn, NULL);
    coop_sync_index_key(*e, index_key);
    coop_sync_seed(*e, seed);
    coop_sync_name(*e, name);
    coop_sync_rebind(*e);
}

static void put_room(int code, int maker, int n, const uint64_t *sessions) {
    if (code != room_code) forget();   // (coop_sync_room drops what was merged whenever the code is another, whichever way)
    room_code = code;
    int ids[COOP_MAX_MEMBERS];
    for (int i = 0; i < n; i++) ids[i] = i + 1;
    coop_sync_room(L, ROOMS[code], 1, ids, sessions, n, maker, now_ms);
    coop_sync_room(R, ROOMS[code], 2, ids, sessions, n, maker, now_ms);
}

static const uint64_t BASE_SESSIONS[4] = {0x1001, 0x1002, 0x1003, 0x1004};

static void setup(uint8_t cfg) {
    fz_sig_mode = cfg & 3;
    made_by_l = cfg >> 2 & 1;
    for (int i = 0; i < 32; i++) seed_l[i] = (uint8_t)(i + 1), seed_r[i] = (uint8_t)(0x80 + i);
    coop_sign_keypair(seed_l, sk_tmp, pk_l);
    coop_sign_keypair(seed_r, sk_tmp, pk_r);
    make_engine(&L, 1, seed_l, "Link");
    make_engine(&R, 2, seed_r, "Zelda");
    CoopRules rules;
    coop_rules_default(&rules);
    FZ_REQUIRE(coop_feature_set(&rules, COOP_RULE_ROOM_MODE, COOP_ROOM_COOP), "the room's mode is a rule");
    coop_sync_settings(L, &rules, made_by_l);
    coop_sync_settings(R, &rules, !made_by_l);
    now_ms = 1000;
    memset(&box_l, 0, sizeof box_l), memset(&box_r, 0, sizeof box_r);
    forget();
    room_code = -1;   // (new engines: in no room yet)
    put_room(0, made_by_l ? 1 : 2, 4, BASE_SESSIONS);
    in_room = 1;
}

static void teardown(void) {
    coop_sync_free(L);
    coop_sync_free(R);
    L = R = NULL;
}

// ---- builders

static void put8(uint8_t **p, uint8_t v) { *(*p)++ = v; }
static void put32(uint8_t **p, uint32_t v) { for (int i = 0; i < 4; i++) *(*p)++ = (uint8_t)(v >> 8 * i); }
static void put64(uint8_t **p, uint64_t v) { for (int i = 0; i < 8; i++) *(*p)++ = (uint8_t)(v >> 8 * i); }

// The key of identity k of a small set: 0 is L's own, 1 is R's, the others made up.
static void key_of(uint8_t k, uint8_t pk[COOP_PK_LEN]) {
    k &= 7;
    if (k == 0) memcpy(pk, pk_l, COOP_PK_LEN);
    else if (k == 1) memcpy(pk, pk_r, COOP_PK_LEN);
    else {
        uint8_t seed[32];
        memset(seed, k, sizeof seed);
        coop_sign_keypair(seed, sk_tmp, pk);
    }
}
static uint64_t kid_of_key(const uint8_t pk[COOP_PK_LEN]) {
    uint8_t h[32];
    coop_blake2b(h, 32, NULL, 0, pk, COOP_PK_LEN);
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | h[i];
    return v;
}

static size_t build_digest(FzIn *f, uint8_t *out) {
    uint8_t *p = out, sel = fz_u8(f), pk[COOP_PK_LEN], key = fz_u8(f);
    put8(&p, sel & 1 ? 4 : COOP_K_DIGEST_VER);
    put32(&p, sel & 2 ? fz_u32(f) : SCHEMA);
    key_of(key, pk);
    memcpy(p, pk, COOP_PK_LEN), p += COOP_PK_LEN;
    put64(&p, sel & 4 ? fz_u64(f) : 0);
    size_t nl = fz_u8(f) % (COOP_NAME_MAX + 4);
    uint8_t name[COOP_NAME_MAX + 8];
    size_t have = fz_bytes(f, name, nl);
    memset(name + have, 'n', nl - have);
    if (sel & 8) name[fz_u8(f) % (nl ? nl : 1)] = (uint8_t)fz_u8(f);   // a byte that is not a name's
    put8(&p, (uint8_t)nl), memcpy(p, name, nl), p += nl;
    memset(p, fz_u8(f), COOP_SIG_LEN), p += COOP_SIG_LEN;
    put8(&p, sel >> 4 & 1);   // a charter
    if (sel >> 4 & 1) {
        uint8_t c = fz_u8(f);
        put32(&p, (uint32_t)(fz_u8(f) & 15));            // epoch
        put8(&p, c & 1 ? COOP_CAT_N : (uint8_t)(COOP_CAT_N - 1));
        for (int i = 0; i < COOP_CAT_N; i++) put8(&p, (uint8_t)(c & 2 ? fz_u8(f) % 4 : (i == COOP_CAT_KEYS ? COOP_MODE_POOL : COOP_MODE_SHARED)));
        put32(&p, (uint32_t)(fz_u8(f) & 3));              // the pools' epoch
        uint8_t nadmit = fz_u8(f) % 4;
        put8(&p, nadmit);
        for (int i = 0; i < nadmit; i++) {
            uint8_t k[COOP_PK_LEN];
            key_of(fz_u8(f), k);
            put64(&p, kid_of_key(k));
        }
        uint8_t nrem = fz_u8(f) % 3;
        put8(&p, nrem);
        for (int i = 0; i < nrem; i++) {
            uint8_t k[COOP_PK_LEN];
            key_of(fz_u8(f), k);
            put64(&p, kid_of_key(k));
        }
        uint8_t mk[COOP_PK_LEN];
        key_of(c & 4 ? key : fz_u8(f), mk);                 // the maker's key: the sender's own, or another
        memcpy(p, mk, COOP_PK_LEN), p += COOP_PK_LEN;
        uint8_t nf = fz_u8(f) % 5;
        put8(&p, nf);
        uint8_t id = 0;
        for (int i = 0; i < nf; i++) {                      // ascending, unique ids; room mode and the others
            id = (uint8_t)(c & 8 ? fz_u8(f) : (i == 0 ? COOP_RULE_ROOM_MODE : id + 1 + (fz_u8(f) & 7)));
            put8(&p, id);
            int16_t value = (int16_t)(i == 0 && !(c & 8) ? COOP_ROOM_COOP : (int16_t)(fz_u8(f) % 5) - 1);
            put8(&p, (uint8_t)value), put8(&p, (uint8_t)(value >> 8));
        }
        memset(p, fz_u8(f), COOP_SIG_LEN), p += COOP_SIG_LEN;
    }
    uint8_t ns = fz_u8(f);
    put8(&p, ns & 1 ? (uint8_t)(COOP_SYNC_SECTIONS - (ns >> 1 & 1)) : COOP_SYNC_SECTIONS);
    uint32_t sums[COOP_SYNC_SECTIONS];
    if (ns & 2) coop_sync_sums(L, sums);            // the sums L has: nothing to answer
    else for (int i = 0; i < COOP_SYNC_SECTIONS; i++) sums[i] = (uint32_t)i * 2654435761u + ns;
    if (ns & 4) sums[fz_u8(f) % COOP_SYNC_SECTIONS] ^= 1;
    for (int i = 0; i < COOP_SYNC_SECTIONS; i++) put32(&p, sums[i]);
    return (size_t)(p - out);
}

// What a section's parts take, in bytes: a pool record, a flag, and the counter and signature after the records.
enum { POOL_BYTES = 1 + 1 + 4 + COOP_PK_LEN + 6 * 4 + COOP_SIG_LEN, FLAG_BYTES = 1 + 1 + 4 + 4, SEC_TAIL_BYTES = 8 + COOP_SIG_LEN };

// A SECTION of up to 11 records. It stops adding at what fits a message (COOP_MAX_MESSAGE, as the engine's own sections do, and what
// its receiver refuses beyond): eleven pool records are 1,420 bytes. The count it says is the number it made, or one more.
static size_t build_section(FzIn *f, uint8_t *out) {
    uint8_t *p = out, sel = fz_u8(f);
    put8(&p, sel & 1 ? 4 : COOP_K_DIGEST_VER);
    put32(&p, sel & 2 ? fz_u32(f) : SCHEMA);
    uint8_t n = fz_u8(f) % 12, made = 0, *count = p;
    put8(&p, 0);
    for (int i = 0; i < n; i++) {
        uint8_t e = fz_u8(f), cat = (uint8_t)(e & 7);
        if ((size_t)(p - out) + (e & 16 ? POOL_BYTES : FLAG_BYTES) + SEC_TAIL_BYTES > COOP_MAX_MESSAGE) break;
        made++;
        uint32_t hash = hash_of(e & 8 ? cat : fz_u8(f) % CATS, fz_u8(f) % (HASHES + 4));
        if (e & 16) {   // a pool record
            put8(&p, COOP_R_POOL), put8(&p, cat), put32(&p, hash);
            uint8_t pk[COOP_PK_LEN];
            key_of(fz_u8(f), pk);
            memcpy(p, pk, COOP_PK_LEN), p += COOP_PK_LEN;
            put32(&p, fz_u8(f) & 3);                       // epoch
            put32(&p, fz_u8(f) & 15);                      // seq
            put32(&p, 0x80000000u + (uint32_t)(int32_t)((int)(fz_u8(f) % 40) - 5));   // base
            put32(&p, fz_u8(f) % 30), put32(&p, fz_u8(f) % 30);   // gain, spend
            put32(&p, fz_u8(f) & 3);                       // chest (a few of them, so that records name the same one)
            memset(p, fz_u8(f), COOP_SIG_LEN), p += COOP_SIG_LEN;
        } else {
            put8(&p, e & 32 ? COOP_R_FLAG : (uint8_t)(1 + (e >> 6 & 3))), put8(&p, cat), put32(&p, hash);
            put32(&p, fz_u8(f) % 6);
        }
    }
    *count = sel & 4 ? (uint8_t)(made + 1) : made;
    put64(&p, sel & 8 ? fz_u64(f) : 1 + (uint64_t)(fz_u8(f) & 31));   // counter
    memset(p, fz_u8(f), COOP_SIG_LEN), p += COOP_SIG_LEN;
    FZ_REQUIRE((size_t)(p - out) <= COOP_MAX_MESSAGE, "the builder's section (%zu bytes) is within a message", (size_t)(p - out));
    return (size_t)(p - out);
}

// ---- operations

static int member_of(FzIn *f) { return (int)(fz_u8(f) % 6); }   // 0 and 5 are not members; 1 is L itself

static void op_tick(FzIn *f) {
    uint8_t a = fz_u8(f);
    now_ms += (uint64_t)(a & 0x7F) * (a & 0x80 ? 100u : 3u) + 1;
    box_l.refuse = fz_u8(f) & 1, box_r.refuse = fz_u8(f) & 1;
    coop_sync_tick(L, now_ms, send_fn, &box_l);
    coop_sync_tick(R, now_ms, send_fn, &box_r);
}

static void op_pass(FzIn *f) {
    uint8_t sel = fz_u8(f);
    Box *src = sel & 1 ? &box_l : &box_r;
    int from = sel & 1 ? 1 : 2;
    CoopSync *to = sel & 1 ? R : L;
    if (src->head == src->tail) return;
    unsigned k = src->tail + fz_u8(f) % (src->head - src->tail);
    Out o = src->q[k % OUTBOX];
    switch (sel >> 1 & 3) {
    case 1: o.bytes[fz_u16(f) % o.n] ^= (uint8_t)(1u << (sel >> 3 & 7)); break;
    case 2: o.n = 1 + fz_u16(f) % o.n; break;
    default: break;
    }
    coop_sync_receive(to, from, o.kind, o.bytes, o.n, now_ms);
    if (sel & 0x80) coop_sync_receive(to, from, o.kind, o.bytes, o.n, now_ms);
}

static void op_accept(FzIn *f) {
    uint8_t a = fz_u8(f);
    CoopSync *s = a & 1 ? R : L;
    CoopOffer o;
    if (coop_sync_offer(s, &o, now_ms)) {
        FZ_REQUIRE(o.n >= 0 && o.n <= COOP_MAX_MEMBERS && o.token != 0, "an offer lists at most 8 members and has a number");
        for (int i = 0; i < o.n; i++) FZ_REQUIRE(strlen(o.member[i].name) <= COOP_NAME_MAX && strlen(o.member[i].key) < sizeof o.member[i].key, "the offer's strings fit");
        FZ_REQUIRE(strlen(o.maker_key) < sizeof o.maker_key && strlen(o.refusal) < sizeof o.refusal, "the offer's strings fit");
        if (!(a & 2)) coop_sync_accept(s, a & 4 ? o.token ^ 1 : o.token);
        if (a & 8) coop_sync_presence_accept(s, o.token);
        if (a & 16) coop_sync_download_accept(s, o.token);
    }
    if (coop_sync_copy_wanted(s)) coop_sync_copied(s, !(a & 32));
}

static void op_local(FzIn *f) {
    uint8_t a = fz_u8(f);
    CoopSync *s = a & 1 ? R : L;
    int cat = (a >> 1) % CATS;
    uint32_t hash = hash_of(cat, fz_u8(f) % HASHES);
    if (coop_cat_is_pool(cat)) coop_sync_pool_local(s, cat, hash, (int32_t)(fz_u8(f) % 20), (int32_t)(fz_u8(f) % 40) - 1, now_ms);
    else {
        uint32_t value = fz_u8(f) % 6, max = limit_fn(cat, hash, NULL);
        // The game under test reports what its own table allows (coop_state.h: coop_sync_limits is the highest value of a flag or counter,
        // coop_sync_local a 1 for a flag and a count for an item); a value over it is another member's to send (R's game still does), and
        // the engine's checks of what it receives are for that.
        if (s == L && value > max) value %= max + 1;
        coop_sync_local(s, cat, hash, value, now_ms);
    }
}

static void op_room(FzIn *f) {
    uint8_t a = fz_u8(f);
    uint64_t sessions[4];
    for (int i = 0; i < 4; i++) sessions[i] = a >> i & 1 ? BASE_SESSIONS[i] + 0x100 * (uint64_t)(fz_u8(f) & 3) : BASE_SESSIONS[i];
    int n = 1 + (a >> 4) % 4;
    int maker = (a >> 6 & 3) % 4;   // 0 none
    if (a & 0x80) {   // another room, or none, and back
        coop_sync_room(L, "", 0, NULL, NULL, 0, 0, now_ms);
        forget();
        room_code = -1;
        in_room = 0;
        return;
    }
    put_room((a >> 5 & 1) % 2, maker, n < 2 ? 2 : n, sessions);
    in_room = 1;
}

static void op_take(FzIn *f) {
    uint8_t a = fz_u8(f);
    CoopApply ap[8];
    int n = coop_sync_take(L, ap, 1 + (int)(a & 7));
    FZ_REQUIRE(n >= 0 && n <= 8, "take gave %d", n);
    for (int i = 0; i < n; i++) {
        FZ_REQUIRE(ap[i].cat < CATS, "a value for category %u", ap[i].cat);
        uint32_t max = limit_fn(ap[i].cat, ap[i].hash, NULL);
        FZ_REQUIRE(max != 0, "the game was handed hash %x of category %u that it does not share", ap[i].hash, ap[i].cat);
        if (!ap[i].pool) FZ_REQUIRE(ap[i].value >= 0 && (uint32_t)ap[i].value <= max, "the game was handed %d for a flag with limit %u", ap[i].value, max);
        else FZ_REQUIRE(ap[i].value >= 0 && (uint32_t)ap[i].value <= max, "a pool counter set to %d, its cap %u", ap[i].value, max);
        if (a & 0x10 && i == 0) coop_sync_untake(L, &ap[i]);
        else if (ap[i].pool) coop_sync_pool_wrote(L, ap[i].hash, ap[i].value);
    }
}

static void op_admin(FzIn *f) {
    uint8_t a = fz_u8(f);
    CoopSync *s = a & 1 ? R : L;
    switch (a >> 1 & 7) {
    case 0: coop_sync_remove(s, 1 + (int)(fz_u8(f) % 4)); break;
    case 1: { uint8_t pk[COOP_PK_LEN]; key_of(fz_u8(f), pk); coop_sync_remove_key(s, kid_of_key(pk)); break; }
    case 2: coop_sync_reset_pools(s); break;
    case 3: coop_sync_rebind(s), forget(); break;
    case 4: coop_sync_temporary(s, a >> 4 & 1), forget(); break;
    case 5: coop_sync_presence_revoke(s); break;
    default: {
        CoopRules r;
        coop_rules_default(&r);
        for (int i = 0; i < CATS; i++) r.mode[i] = (uint8_t)(fz_u8(f) % 3);
        coop_rules_normalize(&r);
        coop_feature_set(&r, COOP_RULE_ROOM_MODE, COOP_ROOM_COOP);
        for (int i = 0, k = fz_u8(f) % 4; i < k; i++) {
            const CoopFeatureRule *rule = coop_feature_at(fz_u8(f) % 20);
            if (rule) coop_feature_set(&r, rule->id, rule->lo + (int)(fz_u8(f) % (unsigned)(rule->hi - rule->lo + 1)));
        }
        coop_sync_settings(s, &r, fz_u8(f) & 1);
        break;
    }
    }
}

static void check_engine(void) {
    CoopSyncStats st;
    coop_sync_stats(L, &st);
    FZ_REQUIRE(st.regs <= 65536 + 32 * 24, "registers stay bounded (%u)", st.regs);
    CoopRules rules;
    coop_sync_rules(L, &rules);
    CoopContributor c[16];
    int n = coop_sync_contributors(L, c, 16);
    FZ_REQUIRE(n >= 0 && n <= 16, "contributors %d", n);
    for (int cat = 0; cat < CATS && in_room; cat++)
        for (int k = 0; k < HASHES; k++) {
            if (coop_cat_is_pool(cat)) continue;
            uint32_t v = coop_sync_flag(L, cat, hash_of(cat, k));
            FZ_REQUIRE(v >= last_flag[cat][k], "a merged flag went down: category %d hash %x was %u and is %u", cat, hash_of(cat, k), last_flag[cat][k], v);
            last_flag[cat][k] = v;
        }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FzIn f = fz_in(data, size);
    setup(fz_u8(&f));
    for (int ops = 0; ops < 200 && fz_left(&f); ops++) {
        uint8_t buf[COOP_MAX_MESSAGE + 64];
        switch (fz_u8(&f) % 11) {
        case 0: case 1: {
            uint8_t kind = ops & 1 ? COOP_K_SECTION : COOP_K_DIGEST;
            int from = member_of(&f);
            size_t n = fz_blob(&f, buf, COOP_MAX_MESSAGE + 16);
            coop_sync_receive(L, from, kind, buf, n, now_ms += 1);
            break;
        }
        case 2: coop_sync_receive(L, 2 + (int)(fz_u8(&f) % 3), COOP_K_DIGEST, buf, build_digest(&f, buf), now_ms += 1); break;
        case 3: coop_sync_receive(L, 2 + (int)(fz_u8(&f) % 3), COOP_K_SECTION, buf, build_section(&f, buf), now_ms += 1); break;
        case 4: op_tick(&f); break;
        case 5: op_pass(&f); break;
        case 6: op_accept(&f); break;
        case 7: op_local(&f); break;
        case 8: op_room(&f); break;
        case 9: op_take(&f); break;
        default: op_admin(&f); break;
        }
        check_engine();
    }
    teardown();
    return 0;
}
