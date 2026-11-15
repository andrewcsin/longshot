// Fuzz harness: co-op's signed checkpoint transfer (host/coop_save.c): the 352-byte offer, the 160-byte control message and the
// chunks of up to 8 KiB that carry a save from one player to another, with the sender's and the receiver's state machines, their
// timers and deadlines, the owner's acceptance, the disk (fake, in memory, and made to fail) and the consent that can be taken back.
//
// Two real transfer objects talk to each other: S (member 2, who offers the save) and L (member 1, who is offered it). The harness
// carries the messages each sends to the other, whole, changed, cut, repeated or not at all, and also gives either side
// bytes of its own making. EdDSA cannot be passed by mutating bytes, so coop_save.c is compiled with -Dcoop_sign_check=fz_sign_check
// (fuzz_common.h): the first input byte says whether signatures are judged really, all good, or by the first byte of the signature.
//
// Input: a settings byte, then operations until the input ends or 120 are done:
//    0 offer     S offers a save of the sizes the input gives (checked by coop_save_offer's own rules)
//    1 pump      both sides tick and their messages cross, for some rounds of 40 ms (changes and losses as the input says)
//    2 raw       bytes into one side as an offer, a control message or a chunk, from a member and session the input names
//    3 accept    L's owner accepts the manifest it was shown (its hash), or a hash that is not the manifest's
//    4 cancel    one side cancels
//    5 clock     the monotonic and the UTC clocks go on, or jump
//    6 consent   the binding of one side changes (a new epoch, another session) or is withdrawn, or comes back
//    7 disk      the next write, read, stage or publish of L's disk fails; S's source read fails
//    8 pass      one message from a queue crosses, changed or not
// Checked: L publishes a save only after its owner accepted exactly that manifest and only when the bytes on its disk are the ones
// the manifest names (their hashes); it never writes outside the sizes the manifest gives; a chunk is sent only while the transfer
// is running; no disk space staged is left behind unless it was published; and AddressSanitizer and UBSan watch every access.
#include <string.h>

#include "../../host/coop_proto.h"
#include "../../host/coop_save.h"
#include "fuzz_common.h"

enum { QUEUE = 32, STAGES = 4, SIDES = 2 };
typedef struct { uint8_t kind, id[16]; uint64_t deadline; uint8_t bytes[COOP_SAVE_OFFER_BYTES + 8 + COOP_SAVE_CHUNK + COOP_SAVE_CHUNK_HEAD]; size_t n; } Msg;
typedef struct {
    CoopSave *save;
    CoopSaveBinding binding;
    int have_binding;
    Msg q[QUEUE];
    unsigned head, tail;
    int refuse_send;
} Side;
static Side S, L;   // S offers, L is offered

static uint8_t sk_s[COOP_SK_LEN], pk_s[COOP_PK_LEN], sk_l[COOP_SK_LEN], pk_l[COOP_PK_LEN];
static uint64_t now_ms, utc_ms;
static int accepted_ok;        // L's owner accepted the manifest that is in flight: the hash, as coop_save_accept returned 1
static uint8_t accepted_hash[32];
static int fail_write, fail_read, fail_stage, fail_publish, fail_source;

// L's disk: staged transfers by number
static uint8_t (*disk)[2][COOP_SAVE_MAX];
static uint32_t disk_size[STAGES][2];
static int staged[STAGES];
static unsigned stage_serial;
static int published[STAGES];

static uint8_t source_byte(unsigned file, uint32_t offset, uint64_t generation) {
    uint64_t v = (uint64_t)offset * 0x9E3779B97F4A7C15ull + file * 77 + generation;
    v ^= v >> 29;
    return (uint8_t)(v * 0xBF58476D1CE4E5B9ull >> 56);
}

static Side *side_of(void *user) { return user; }

static int ops_binding(void *user, int member, CoopSaveBinding *out) {
    Side *s = side_of(user);
    if (!s->have_binding || member < 1 || member > COOP_MAX_MEMBERS || member != (s == &S ? 1 : 2)) return 0;
    *out = s->binding;
    return 1;
}

static int ops_send(void *user, int member, uint8_t kind, const uint8_t id[16], uint64_t deadline, const void *bytes, size_t n) {
    Side *s = side_of(user);
    FZ_REQUIRE(member == (s == &S ? 1 : 2), "a transfer message goes to its peer");
    FZ_REQUIRE(kind >= COOP_K_SAVE_OFFER && kind <= COOP_K_SAVE_CHUNK, "kind %u", kind);
    FZ_REQUIRE((kind == COOP_K_SAVE_OFFER && n == COOP_SAVE_OFFER_BYTES) || (kind == COOP_K_SAVE_CONTROL && n == COOP_SAVE_CONTROL_BYTES) ||
               (kind == COOP_K_SAVE_CHUNK && n >= COOP_SAVE_CHUNK_HEAD && n <= COOP_SAVE_CHUNK_HEAD + COOP_SAVE_CHUNK), "kind %u of %zu bytes", kind, n);
    if (kind == COOP_K_SAVE_CHUNK) {
        CoopSaveView v;
        coop_save_view(s->save, &v);
        FZ_REQUIRE(v.outgoing == COOP_SAVE_TRANSFERRING, "a chunk is sent only while the transfer runs (state %d)", v.outgoing);
    }
    if (s->refuse_send) return 0;
    Msg *m = &s->q[s->head++ % QUEUE];
    if (s->head - s->tail > QUEUE) s->tail = s->head - QUEUE;
    m->kind = kind, m->deadline = deadline, m->n = n;
    memcpy(m->id, id, 16), memcpy(m->bytes, bytes, n);
    return 1;
}

static void ops_cancel(void *user, const uint8_t id[16]) { (void)user, (void)id; }

static int ops_source_read(void *user, const char *local_id, unsigned file, uint32_t offset, void *out, size_t n) {
    (void)user;
    if (fail_source) { fail_source = 0; return 0; }
    FZ_REQUIRE(file < 2 && n <= COOP_SAVE_CHUNK, "the sender reads file %u, %zu bytes", file, n);
    uint64_t generation = 0;
    for (const char *c = local_id; *c; c++) generation = generation * 31 + (uint8_t)*c;
    for (size_t i = 0; i < n; i++) ((uint8_t *)out)[i] = source_byte(file, offset + (uint32_t)i, generation);
    return 1;
}

static int ops_stage(void *user, char local_id[33]) {
    (void)user;
    if (fail_stage) { fail_stage = 0; return 0; }
    unsigned slot = stage_serial++ % STAGES;
    FZ_REQUIRE(!staged[slot], "a staged transfer is abandoned or published before its place is used again");
    staged[slot] = 1, published[slot] = 0;
    memset(disk_size[slot], 0, sizeof disk_size[slot]);
    snprintf(local_id, 33, "stage%u", slot);
    return 1;
}

static unsigned slot_of(const char *id) {
    FZ_REQUIRE(!strncmp(id, "stage", 5) && id[5] >= '0' && id[5] < '0' + STAGES && !id[6], "a local id the harness made: %s", id);
    return (unsigned)(id[5] - '0');
}

static int ops_write(void *user, const char *id, unsigned file, uint32_t offset, const void *bytes, size_t n) {
    (void)user;
    unsigned slot = slot_of(id);
    FZ_REQUIRE(staged[slot], "a write goes to a staged transfer");
    FZ_REQUIRE(file < 2 && n <= COOP_SAVE_CHUNK && (uint64_t)offset + n <= COOP_SAVE_MAX, "a write of %zu bytes at %u of file %u", n, offset, file);
    if (fail_write) { fail_write = 0; return 0; }
    memcpy(disk[slot][file] + offset, bytes, n);
    if (offset + n > disk_size[slot][file]) disk_size[slot][file] = offset + (uint32_t)n;
    return 1;
}

static int ops_read(void *user, const char *id, unsigned file, uint32_t offset, void *out, size_t n) {
    (void)user;
    unsigned slot = slot_of(id);
    FZ_REQUIRE(staged[slot] && file < 2 && n <= COOP_SAVE_CHUNK && (uint64_t)offset + n <= COOP_SAVE_MAX, "a read of %zu bytes at %u of file %u", n, offset, file);
    if (fail_read) { fail_read = 0; return 0; }
    FZ_REQUIRE((uint64_t)offset + n <= disk_size[slot][file], "a read of bytes that were never written (%u + %zu of %u)", offset, n, disk_size[slot][file]);
    memcpy(out, disk[slot][file] + offset, n);
    return 1;
}

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int ops_publish(void *user, int member, const char *id, const uint8_t manifest[COOP_SAVE_OFFER_BYTES], const CoopSaveBinding *expected,
                       uint64_t deadline_ms, uint64_t expiry_utc_ms) {
    (void)user, (void)member, (void)expected, (void)deadline_ms, (void)expiry_utc_ms;
    unsigned slot = slot_of(id);
    FZ_REQUIRE(staged[slot], "publish names a staged transfer");
    uint8_t hash[32];
    coop_blake2b(hash, 32, NULL, 0, manifest, COOP_SAVE_OFFER_BYTES);
    FZ_REQUIRE(accepted_ok && !memcmp(hash, accepted_hash, 32), "L published a save whose manifest its owner did not accept");
    uint32_t size0 = le32(manifest + 156), size1 = le32(manifest + 160);
    FZ_REQUIRE(disk_size[slot][0] == size0 && disk_size[slot][1] == size1, "the published save is %u+%u bytes, the manifest says %u+%u", disk_size[slot][0], disk_size[slot][1], size0, size1);
    uint8_t one[32];
    coop_blake2b(one, 32, NULL, 0, disk[slot][0], size0);
    FZ_REQUIRE(!memcmp(one, manifest + 164, 32), "the first file on L's disk is not the one the manifest names");
    coop_blake2b(one, 32, NULL, 0, disk[slot][1], size1);
    FZ_REQUIRE(!memcmp(one, manifest + 196, 32), "the second file on L's disk is not the one the manifest names");
    if (fail_publish) { fail_publish = 0; return 0; }
    published[slot] = 1, staged[slot] = 0;   // (the save is handed over: it is no longer the transfer's to abandon)
    FZ_NOTE("L published the save (%u + %u bytes)", size0, size1);
    return 1;
}

static void ops_abandon(void *user, const char *id) {
    (void)user;
    unsigned slot = slot_of(id);
    FZ_REQUIRE(staged[slot], "abandon names a staged transfer");
    staged[slot] = 0;
}

static const CoopSaveOps OPS = {ops_binding, ops_send, ops_cancel, ops_source_read, ops_stage, ops_write, ops_read, ops_publish, ops_abandon};

static void set_binding(Side *s, int epoch, uint64_t own_session, uint64_t peer_session, const uint8_t own_pk[32], const uint8_t peer_pk[32], const uint8_t sk[64]) {
    memset(&s->binding, 0, sizeof s->binding);
    memcpy(s->binding.own, own_pk, 32), memcpy(s->binding.peer, peer_pk, 32), memcpy(s->binding.sk, sk, 64);
    for (int i = 0; i < 16; i++) s->binding.room[i] = (uint8_t)(0xA0 + i);
    s->binding.own_session = own_session, s->binding.peer_session = peer_session, s->binding.epoch = (uint32_t)epoch;
    s->have_binding = 1;
}

static void setup(uint8_t cfg) {
    fz_sig_mode = cfg & 3;
    uint8_t seed[32];
    memset(seed, 0x11, 32), coop_sign_keypair(seed, sk_s, pk_s);
    memset(seed, 0x22, 32), coop_sign_keypair(seed, sk_l, pk_l);
    memset(&S, 0, sizeof S), memset(&L, 0, sizeof L);
    set_binding(&S, 1, 0x5555, 0x6666, pk_s, pk_l, sk_s);
    set_binding(&L, 1, 0x6666, 0x5555, pk_l, pk_s, sk_l);
    S.save = coop_save_new(&OPS, &S);
    L.save = coop_save_new(&OPS, &L);
    FZ_REQUIRE(S.save && L.save, "transfer objects are made");
    now_ms = 100000, utc_ms = 1700000000000ull;
    accepted_ok = 0;
    fail_write = fail_read = fail_stage = fail_publish = fail_source = 0;
    memset(staged, 0, sizeof staged), memset(published, 0, sizeof published), memset(disk_size, 0, sizeof disk_size);
    stage_serial = 0;
}

static void finish(void) {
    coop_save_free(S.save);
    coop_save_free(L.save);   // (cancels: what was staged is abandoned)
    for (int i = 0; i < STAGES; i++) FZ_REQUIRE(!staged[i], "disk space staged for a transfer was left behind (slot %d)", i);
}

// ---- operations

static void source_for(FzIn *f, CoopSaveSource *src) {
    memset(src, 0, sizeof *src);
    uint8_t sel = fz_u8(f);
    uint32_t a = sel & 1 ? fz_u16(f) % 30000 + 1 : sel & 2 ? (uint32_t)fz_u8(f) * 8192 + (uint32_t)(sel >> 4) : fz_u32(f) % (COOP_SAVE_MAX + 4);
    uint32_t b = sel & 4 ? fz_u16(f) % 30000 + 1 : sel & 8 ? (uint32_t)fz_u8(f) * 4096 : fz_u32(f) % (COOP_SAVE_MAX + 4);
    src->size[0] = a, src->size[1] = b;
    src->generation = sel & 0x80 ? 0 : 1 + (fz_u8(f) & 15);
    snprintf(src->local_id, sizeof src->local_id, "g%u", (unsigned)src->generation);
    uint64_t generation = 0;
    for (const char *c = src->local_id; *c; c++) generation = generation * 31 + (uint8_t)*c;
    if (a > COOP_SAVE_MAX || b > COOP_SAVE_MAX || !a || !b) return;   // (not a source the offer takes; its hashes do not matter)
    // the hashes of the files the sender's source_read makes, and the package's
    static uint8_t buf[8 + 2 * COOP_SAVE_MAX];
    for (unsigned file = 0; file < 2; file++) {
        uint32_t size = src->size[file];
        uint8_t *at = buf + 8 + (file ? a : 0);
        for (uint32_t i = 0; i < size; i++) at[i] = source_byte(file, i, generation);
        coop_blake2b(src->hash[file], 32, NULL, 0, at, size);
    }
    for (int i = 0; i < 4; i++) buf[i] = (uint8_t)(a >> 8 * i), buf[4 + i] = (uint8_t)(b >> 8 * i);
    coop_blake2b(src->package, 32, NULL, 0, buf, 8 + (size_t)a + b);
}

static void deliver(Side *from, unsigned k, FzIn *f, int mutate) {
    Msg m = from->q[k % QUEUE];
    if (mutate) {
        uint8_t how = fz_u8(f);
        if (how & 1) m.bytes[fz_u16(f) % m.n] ^= (uint8_t)(1u << (how >> 1 & 7));
        if (how & 0x10) m.n = 1 + fz_u16(f) % m.n;
        if (how & 0x20) m.kind = (uint8_t)(COOP_K_SAVE_OFFER + fz_u8(f) % 3);
    }
    Side *to = from == &S ? &L : &S;
    coop_save_receive(to->save, from == &S ? 2 : 1, from->binding.own_session, m.kind, m.bytes, m.n, now_ms, utc_ms);
}

static void op_pump(FzIn *f) {
    int rounds = 1 + fz_u8(f) % 80;
    uint8_t chaos = fz_u8(f);
    for (int r = 0; r < rounds; r++) {
        now_ms += 40, utc_ms += 40;
        coop_save_tick(S.save, now_ms, utc_ms);
        coop_save_tick(L.save, now_ms, utc_ms);
        for (Side *from = &S; from; from = from == &S ? &L : NULL) {
            while (from->tail != from->head) {
                unsigned k = from->tail++;
                uint8_t roll = (uint8_t)(chaos + k * 37 + (unsigned)r * 11);
                if (chaos && roll % 16 == 0) continue;                 // lost
                deliver(from, k, f, chaos && roll % 16 == 1);          // changed
                if (chaos && roll % 16 == 2) deliver(from, k, f, 0);   // twice
            }
        }
    }
}

static void op_raw(FzIn *f) {
    uint8_t sel = fz_u8(f);
    Side *to = sel & 1 ? &S : &L;
    uint8_t kind = (uint8_t)(COOP_K_SAVE_OFFER + (sel >> 1) % 4);   // (the fourth is no save kind)
    static uint8_t buf[COOP_SAVE_CHUNK + COOP_SAVE_CHUNK_HEAD + 64];
    size_t n = fz_blob(f, buf, sizeof buf);
    int from = sel & 8 ? (int)(fz_u8(f) % 10) : (to == &S ? 1 : 2);
    uint64_t session = sel & 16 ? fz_u64(f) : to->binding.peer_session;
    coop_save_receive(to->save, from, session, kind, buf, n, now_ms, utc_ms);
}

static void op_accept(FzIn *f) {
    uint8_t sel = fz_u8(f);
    CoopSaveView v;
    coop_save_view(L.save, &v);
    uint8_t hash[32];
    memcpy(hash, v.manifest_hash, 32);
    if (sel & 1) hash[fz_u8(f) % 32] ^= 1;
    if (sel & 2) memset(hash, fz_u8(f), 32);
    int ok = coop_save_accept(L.save, hash, now_ms, utc_ms);
    if (ok) {
        accepted_ok = 1;
        memcpy(accepted_hash, hash, 32);
    }
}

static void op_consent(FzIn *f) {
    uint8_t sel = fz_u8(f);
    Side *s = sel & 1 ? &S : &L;
    switch (sel >> 1 & 3) {
    case 0: s->have_binding = 0; break;
    case 1: s->have_binding = 1; break;
    case 2: s->binding.epoch += 1 + fz_u8(f) % 3; break;
    default: s->binding.peer_session ^= 1; break;
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FzIn f = fz_in(data, size);
    if (!disk) disk = calloc(STAGES, sizeof *disk);
    setup(fz_u8(&f));
    for (int ops = 0; ops < 120 && fz_left(&f); ops++) {
        switch (fz_u8(&f) % 9) {
        case 0: {
            CoopSaveSource src;
            source_for(&f, &src);
            coop_save_offer(S.save, 1, &src, now_ms, utc_ms);
            break;
        }
        case 1: op_pump(&f); break;
        case 2: op_raw(&f); break;
        case 3: op_accept(&f); break;
        case 4: coop_save_cancel(fz_u8(&f) & 1 ? S.save : L.save, now_ms); break;
        case 5: {
            uint8_t a = fz_u8(&f);
            now_ms += (uint64_t)(a & 0x7F) * (a & 0x80 ? 2000u : 20u);
            utc_ms += (uint64_t)(fz_u8(&f) & 0x7F) * (fz_u8(&f) & 1 ? 2000u : 20u);
            if (fz_u8(&f) % 16 == 0) now_ms -= now_ms > 1000 ? 1000 : 0;   // (a clock that goes back)
            break;
        }
        case 6: op_consent(&f); break;
        case 7: {
            uint8_t a = fz_u8(&f);
            fail_write = a & 1, fail_read = a >> 1 & 1, fail_stage = a >> 2 & 1, fail_publish = a >> 3 & 1, fail_source = a >> 4 & 1;
            S.refuse_send = a >> 5 & 1, L.refuse_send = a >> 6 & 1;
            break;
        }
        default: {
            Side *from = fz_u8(&f) & 1 ? &S : &L;
            if (from->head != from->tail) deliver(from, from->tail + fz_u8(&f) % (from->head - from->tail), &f, fz_u8(&f) & 1);
            break;
        }
        }
        CoopSaveView v;
        coop_save_view(L.save, &v);
        CoopSaveView sv;
        coop_save_view(S.save, &sv);
        FZ_NOTE("op %d: sender %d (%u sent), receiver %d (%u of %u received)", ops, sv.outgoing, sv.sent_bytes, v.incoming, v.received_bytes, v.total_bytes);
        FZ_REQUIRE(v.received_bytes <= COOP_SAVE_MAX && v.total_bytes <= COOP_SAVE_MAX, "a transfer of %u of %u bytes", v.received_bytes, v.total_bytes);
        if (v.incoming == COOP_SAVE_VERIFIED) FZ_REQUIRE(accepted_ok && v.verified_id[0], "a verified transfer has a local id and was accepted");
    }
    finish();
    return 0;
}
