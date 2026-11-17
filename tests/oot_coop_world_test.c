/* The shared world's game side without the game: host/oot_coop_world.c from its first constant to its end (tests/test_oot_coop_world.py cuts it
   and defines OOT_COOP_WORLD_BODY), run on a fake guest memory with a made-up actor system, Link, session, consent and a second game (the real
   layer, host/coop_world.c, playing member 2). What the adapter does to the guest is observed in the guest's own memory and in the stand-ins
   for the game's routines. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32   /* (the Windows C library has no setenv/unsetenv: an empty value removes a variable) */
#define setenv(name, value, overwrite) _putenv_s(name, value)
#define unsetenv(name) _putenv_s(name, "")
#endif

#include "coop.h"
#include "coop_gameplay.h"
#include "coop_state.h"
#include "coop_world.h"
#include "coop_players.h"
#include OOT_LIFE_TYPES   /* OotCoopLifeChange and OotCoopLifePolicy, cut by the driver from host/oot_coop_hits.h so the two cannot drift apart */
#include "../gpu/vk/compat/longshot_env.h"

static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); failures++; } } while (0)

/* ---- the fake guest */
typedef struct { uint64_t x[32]; uint64_t pc; uint64_t vreg[32][2]; } Ctx;
typedef void (*A64Fn)(Ctx *);
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static int TryAcquireSRWLockExclusive(SRWLOCK *l) { (void)l; return 1; }
static void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; }

static struct { uint64_t base, size; uint8_t *mem; } regions[2] = {{0x83f00000ull, 0x1000000, NULL}, {0x10000000ull, 48u << 20, NULL}};
static unsigned reads, stores;   /* guest reads and writes of any kind */
static uint8_t *host_ptr(uint64_t a, uint64_t n) {
    for (int i = 0; i < 2; i++)
        if (a >= regions[i].base && n <= regions[i].size && a - regions[i].base <= regions[i].size - n) return regions[i].mem + (a - regions[i].base);
    return NULL;
}
static void *hos_guest_range(uint64_t a, uint64_t n) { reads++; return host_ptr(a, n); }
static uint64_t ld(uint64_t a, unsigned n) {
    uint64_t v = 0;
    const uint8_t *p = host_ptr(a, n);
    if (!p) { fprintf(stderr, "FAIL: a load outside the fake guest at %#llx\n", (unsigned long long)a); exit(1); }
    memcpy(&v, p, n);
    return v;
}
static void st(uint64_t a, uint64_t v, unsigned n) {
    uint8_t *p = host_ptr(a, n);
    if (!p) { fprintf(stderr, "FAIL: a store outside the fake guest at %#llx\n", (unsigned long long)a); exit(1); }
    memcpy(p, &v, n);
    stores++;
}
static uint64_t recomp_load8(Ctx *c, uint64_t a) { (void)c; reads++; return ld(a, 1); }
static uint64_t recomp_load32(Ctx *c, uint64_t a) { (void)c; reads++; return ld(a, 4); }
static uint64_t recomp_load64(Ctx *c, uint64_t a) { (void)c; reads++; return ld(a, 8); }
static void recomp_store32(Ctx *c, uint64_t a, uint64_t v) { (void)c; st(a, v, 4); }
static float ldf(uint64_t a) { float f; uint32_t v = (uint32_t)ld(a, 4); memcpy(&f, &v, 4); return f; }
static void stf(uint64_t a, float f) { uint32_t v; memcpy(&v, &f, 4); st(a, v, 4); }
static uint64_t heap_at = 0x10000000ull;
static uint64_t galloc(uint64_t n) {
    const uint64_t a = heap_at;
    heap_at += (n + 15) & ~15ull;
    if (!host_ptr(a, n)) { fprintf(stderr, "FAIL: the fake heap is full\n"); exit(1); }
    memset(host_ptr(a, n), 0, n);
    return a;
}
static uint64_t gtext(const char *s) {
    const uint64_t a = galloc(strlen(s) + 1);
    memcpy(host_ptr(a, 1), s, strlen(s) + 1);
    return a;
}

static char logbuf[1 << 16];
static size_t logat;
static void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (logat < sizeof logbuf) logat += (size_t)vsnprintf(logbuf + logat, sizeof logbuf - logat, fmt, ap);
    va_end(ap);
    if (logat < sizeof logbuf - 1) logbuf[logat++] = '\n', logbuf[logat] = 0;
}
static int logged(const char *text) {   /* (OOT_COOP_WORLD_DUMP=1 prints the whole log when a line is missing) */
    const int found = strstr(logbuf, text) != NULL;
    if (!found && getenv("OOT_COOP_WORLD_DUMP")) fprintf(stderr, "---- the log has no \"%s\":\n%s----\n", text, logbuf);
    return found;
}
static void log_clear(void) { logat = 0, logbuf[0] = 0; }
static const char *line_end(const char *p) { const char *e = strchr(p, '\n'); return e ? e : p + strlen(p); }
static int line_has(const char *a, const char *b) {   /* a log line that has `a` and, after it, `b` */
    for (const char *p = logbuf; *p;) {
        const char *end = line_end(p), *x = strstr(p, a);
        if (x && x < end) {
            const char *y = strstr(x + strlen(a), b);
            if (y && y < end) return 1;
        }
        p = *end ? end + 1 : end;
    }
    if (getenv("OOT_COOP_WORLD_DUMP")) fprintf(stderr, "---- no log line has \"%s\" and then \"%s\":\n%s----\n", a, b, logbuf);
    return 0;
}

static uint64_t now_ms = 5000000;
static uint64_t coop_now_ms(void) { return now_ms; }
static char hos_main_build_id[64] = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";
static int ini_share = -1;   /* coop_world_share in the options file: 0 or 1, or -1 for no such line */
int hos_ini_option(const char *key, int otherwise) { return !strcmp(key, "coop_world_share") && ini_share >= 0 ? ini_share : otherwise; }

/* ---- the game's routines */
enum { FN_DELETE, FN_LOCK, FN_UNLOCK, FNS };
static int calls[FNS], missing_fn = -1, locked;
static uint64_t deleted_actor[16];
static unsigned deletes;
static void clobber(Ctx *c) { for (int i = 1; i < 18; i++) c->x[i] = 0xdead0000 + (unsigned)i; c->x[31] -= 0x200, c->x[30] = 0xbad; }
static void tree_remove(uint64_t actor);
static int delete_removes = 1;   /* the game takes the actor out of its registry when asked to delete it */
static void fake_delete(Ctx *c) {
    calls[FN_DELETE]++;
    CHECK(c->x[1] == 0 && !(c->x[31] & 15));
    if (deletes < 16) deleted_actor[deletes] = c->x[0];
    deletes++;
    if (delete_removes) tree_remove(c->x[0]);
    c->x[0] = 1;
    clobber(c);
}
static void fake_lock(Ctx *c) { calls[FN_LOCK]++; CHECK(!locked); locked = 1; clobber(c); }
static void fake_unlock(Ctx *c) { calls[FN_UNLOCK]++; CHECK(locked); locked = 0; clobber(c); }
static A64Fn a64_lookup(uint64_t addr) {
    if (addr == 0x800c6490ULL) return missing_fn == FN_DELETE ? NULL : fake_delete;
    if (addr == 0x851047f0ULL) return fake_lock;
    if (addr == 0x851048a0ULL) return fake_unlock;
    return NULL;
}

/* ---- the game's actors: a system whose tree is a chain of entries (+8 the node: left at +0, right at +8 of it; +40 the actor; +56 the next) */
enum { E_NODE = 8, E_ACTOR = 40, E_NEXT = 56, E_SIZE = 64 };
static uint64_t the_sys, last_node;
typedef struct { uint64_t actor, orig, entry, life, cell, maxcell, record, death; uint32_t number; uint64_t dying_at; int deaf, keyed; } FakeActor;
static FakeActor actors[320];
static unsigned nactors;
static uint32_t next_number = 700;

static FakeActor *fake_find(uint64_t actor) {
    for (unsigned i = 0; i < nactors; i++) if (actors[i].orig == actor) return &actors[i];
    return NULL;
}
static int next_keyed = 1;   /* the record says the game keeps this placement's state by its hash */
static uint64_t add_actor(const char *file, uint64_t hash, int32_t life, float x, float y, float z, uint32_t state) {
    FakeActor *f = &actors[nactors++];
    f->number = next_number++;
    f->actor = f->orig = galloc(0x400);
    f->record = galloc(0x100);
    const uint64_t parts = galloc(0x500);
    f->life = galloc(0x1d00);
    f->cell = galloc(16);
    f->death = galloc(0x100);
    f->keyed = next_keyed;
    st(f->actor + 0x18, f->number, 4), st(f->actor + 0x2c, state, 4), st(f->actor + 0x260, gtext(file), 8);
    st(f->actor + 0x270, parts, 8), st(f->actor + 0x3d8, f->record, 8);
    stf(f->actor + 0x31c, x), stf(f->actor + 0x31c + 4, y), stf(f->actor + 0x31c + 8, z);
    st(f->record + 0x88, hash, 8), st(f->record + 0x14, f->keyed ? 8 : 0, 4);
    st(parts + 0x2b8, f->life, 8), st(parts + 0x1c0, f->death, 8);
    st(f->death + 0x20, 0, 4);   /* what the real game shows: an idle placed pot's death word reads 0x0 (the h3 hold: both pots of Kokiri Forest) */
    st(f->life, 0x84b6c460ull, 8), st(f->life + 0x18, f->actor, 8), st(f->life + 0x1c10, f->cell, 8);
    st(f->cell + 8, (uint64_t)(uint32_t)life, 4);
    f->entry = galloc(E_SIZE);
    st(f->entry + E_ACTOR, f->actor, 8);
    const uint64_t node = f->entry + E_NODE;
    if (last_node) st(last_node, node, 8);   /* the previous node's left */
    else st(the_sys + 56, node, 8);
    last_node = node;
    return f->actor;
}
/* A Deku Baba: its life component also holds the pointer to the maximum cell (life + 0x1c18; the value at cell + 8). */
static uint64_t add_baba(const char *file, uint64_t hash, int32_t life, int32_t max, float x) {
    const uint64_t a = add_actor(file, hash, life, x, 0, 0, 4);
    FakeActor *f = fake_find(a);
    f->maxcell = galloc(16);
    st(f->life + 0x1c18, f->maxcell, 8), st(f->maxcell + 8, (uint64_t)(uint32_t)max, 4);
    return a;
}
/* rebuilds the chain without `actor` (the game removed it) */
static void tree_remove(uint64_t actor) {
    FakeActor *f = fake_find(actor);
    if (!f) return;
    f->actor = 0;
    last_node = 0;
    st(the_sys + 56, 0, 8);
    for (unsigned i = 0; i < nactors; i++) {
        if (!actors[i].actor) continue;
        const uint64_t node = actors[i].entry + E_NODE;
        st(node, 0, 8), st(node + 8, 0, 8);
        if (last_node) st(last_node, node, 8);
        else st(the_sys + 56, node, 8);
        last_node = node;
    }
}
/* The game's own step for what it holds: a life that ran out starts a death whatever the death word says (bit 14 of it, at once unless the pot ignores it:
   `deaf`), and a death ends 300 ms later with the actor deleted. A throw that lands starts a death without touching the life: dying() does that. */
static void dying(uint64_t actor) { FakeActor *f = fake_find(actor); st(f->death + 0x20, 0x4000 | 0x2, 4); f->dying_at = now_ms; }
static void game_frame(void) {
    for (unsigned i = 0; i < nactors; i++) {
        FakeActor *f = &actors[i];
        if (!f->actor) continue;
        const uint32_t flags = (uint32_t)ld(f->death + 0x20, 4);
        if (!(flags & 0x4000) && (int32_t)ld(f->cell + 8, 4) <= 0 && !f->deaf) dying(f->actor);
        else if ((flags & 0x4000) && f->dying_at && now_ms - f->dying_at >= 300) tree_remove(f->actor);
    }
}
static int32_t life_of(uint64_t actor) { FakeActor *f = fake_find(actor); return (int32_t)ld(f->cell + 8, 4); }
static void set_life(uint64_t actor, int32_t v) { FakeActor *f = fake_find(actor); st(f->cell + 8, (uint64_t)(uint32_t)v, 4); }
static uint64_t link_actor;
static void clear_world(void) {
    memset(actors, 0, sizeof actors);
    nactors = 0, last_node = 0;
    st(the_sys + 56, 0, 8);
}

/* ---- the session and the consent */
static int playing = 1, temporary, offer_accepted = 1, member2_accepted = 1;
static int offer_present = 1, offer_has_rules = 1, ticket_missing;   /* the room's offer: there at all; carrying the room's rules (an epoch); the durable ticket is not given */
static int ticket_busy, member_ticket_busy, own_ticket_busy;   /* the gameplay lock is busy (the engine's thread holds it): for every ticket; for the members' tickets from this member id on (1: all of them, 3: member 3 and up); for the room's own ticket only */
static unsigned rule_bits = 1;
static int difficulty_rule = -1;   /* rule 51: -1 for absent, else its value */
static char map_name[64] = "TestField";
static CoopMsgFn msg_fn;
static CoopEventFn event_fn;
static CoopView view;
static CoopGameplay gameplay;
static int registered, rejected_register;
int hos_oot_current_map(char *out, size_t cap) { snprintf(out, cap, "%s", map_name); return (int)strlen(map_name); }
int coop_profile_active(void) { return temporary; }
int hos_oot_coop_playing(void) { return playing; }
int hos_oot_coop_offer(CoopOffer *out) {
    memset(out, 0, sizeof *out);
    if (!offer_present) return 0;                    /* (the room's offer is momentarily not there) */
    out->accepted = offer_accepted;
    if (offer_has_rules) {                           /* (a new offer that is not accepted yet may carry no rules at all: epoch 0, no rule 48) */
        out->rules.epoch = 1;
        if (rule_bits != 0xffff) coop_feature_set(&out->rules, COOP_RULE_WORLD, (int)rule_bits);
        if (difficulty_rule >= 0) coop_feature_set(&out->rules, COOP_RULE_DIFFICULTY, difficulty_rule);
    }
    return 1;
}
static void owner_context(void) {
    CoopGameplayContext c = {0};
    c.version = COOP_GAMEPLAY_VERSION, c.size = sizeof c;
    c.capabilities = COOP_GAMEPLAY_PRESENTATION | (temporary || !offer_accepted ? 0 : COOP_GAMEPLAY_DURABLE);
    c.offer = 9, c.rules_epoch = 3, c.terms = 7, c.room_session = 101, c.save_generation = 4, c.area_generation = 5;
    if (member2_accepted) c.accepted_session[2] = 202;
    coop_gameplay_publish(&gameplay, &c);
}
int hos_oot_coop_gameplay_register(const CoopGameplayWriter *writer) {
    if (rejected_register) return 0;
    registered++;
    return coop_gameplay_register(&gameplay, writer);
}
static int lock_busy_for(unsigned member) { return ticket_busy || (member && member_ticket_busy && member >= (unsigned)member_ticket_busy) || (!member && own_ticket_busy); }
/* host/oot_coop.c: the plain call reads a busy lock as no ticket (0), the _try call says -1 (no answer) */
int hos_oot_coop_gameplay_ticket(unsigned slot, unsigned member, CoopGameplayTicket *ticket) {
    if (ticket_missing || lock_busy_for(member)) return 0;
    owner_context();
    const uint64_t session = member && member <= COOP_GAMEPLAY_MEMBERS ? gameplay.context.accepted_session[member] : !member ? gameplay.context.room_session : 0;
    return coop_gameplay_ticket(&gameplay, slot, member, session, ticket);
}
static unsigned tries_busy;   /* how many asks the busy lock answered with -1 */
int hos_oot_coop_gameplay_ticket_try(unsigned slot, unsigned member, CoopGameplayTicket *ticket) {
    if (lock_busy_for(member)) return tries_busy++, -1;
    if (ticket_missing) return 0;
    owner_context();
    const uint64_t session = member && member <= COOP_GAMEPLAY_MEMBERS ? gameplay.context.accepted_session[member] : !member ? gameplay.context.room_session : 0;
    return coop_gameplay_ticket(&gameplay, slot, member, session, ticket);
}
static unsigned dispatch_refused;
static int dispatch_busy;   /* the owner's lock is busy this frame: the answer is -1 (deferred, not a refusal) */
int hos_oot_coop_gameplay_dispatch(const CoopGameplayTicket *ticket, const void *payload, size_t size, void *game) {
    if (dispatch_busy) return -1;
    owner_context();
    const int r = coop_gameplay_dispatch(&gameplay, ticket, payload, size, game);
    if (!r) dispatch_refused++;
    return r;
}
int coop_on_message(uint8_t kind, CoopMsgFn fn, void *user) { (void)user; if (kind == COOP_K_WORLD) msg_fn = fn; return 1; }
int coop_on_event(uint8_t kind, CoopEventFn fn, void *user) { (void)user; if (kind == COOP_K_WORLD_EVENT) event_fn = fn; return 1; }
void coop_view_get(CoopView *out) { *out = view; }
int coop_member_accepted(int member) { return member == 2 && member2_accepted; }

/* the Life hook's one policy slot (host/oot_coop_hits.c): the bound policy stays here so the fixture can call it as the lift does */
static const OotCoopLifePolicy *bound_policy;
static int bind_taken, bind_calls, policy_on_state, policy_on_calls, policy_on_ever;
int hos_oot_hits_bind(const OotCoopLifePolicy *p) {
    bind_calls++;
    if (bind_taken || !p || !p->before || !p->committed || (bound_policy && bound_policy != p)) return 0;
    bound_policy = p;
    return 1;
}
void hos_oot_hits_policy_on(int on) {
    policy_on_calls++;
    policy_on_state = on && bound_policy != NULL;
    if (policy_on_state) policy_on_ever = 1;
}
/* the players layer: where each other member's body is, as its snapshot says */
static CoopPos body_pose[COOP_MAX_MEMBERS + 1];
static int body_have[COOP_MAX_MEMBERS + 1];
static uint64_t body_age;
static unsigned snapshot_calls;
int hos_oot_coop_players_snapshot(int id, CoopPos *out, uint64_t *age_ms) {
    snapshot_calls++;
    if (id < 1 || id > COOP_MAX_MEMBERS || !body_have[id]) return 0;
    *out = body_pose[id], *age_ms = body_age;
    return 1;
}

/* what the adapter sends: kept for the second game */
typedef struct { int event; size_t n; uint8_t bytes[COOP_LEDGER_SET_BYTES]; } Out;
static Out outbox[256];
static unsigned outn, sent_to_others, sent_total;   /* sent_total: everything sent to the second game */
static int send_to_peer(int event, const void *bytes, size_t n) {
    sent_total++;
    CHECK(outn < 256 && n <= COOP_LEDGER_SET_BYTES);
    outbox[outn].event = event, outbox[outn].n = n, memcpy(outbox[outn].bytes, bytes, n), outn++;
    return 1;
}
int coop_send_to(int member, uint8_t kind, const void *bytes, size_t n) {
    CHECK(kind == COOP_K_WORLD);
    if (member != 2) { sent_to_others++; return 0; }
    return send_to_peer(0, bytes, n);
}
static int event_full;   /* the reliable queue to the second game is full: nothing goes out */
int coop_send_event(int member, uint8_t kind, const void *bytes, size_t n) {
    if (event_full) return COOP_EVENT_FULL;
    CHECK(kind == COOP_K_WORLD_EVENT);
    if (member != 2) { sent_to_others++; return COOP_EVENT_UNAVAILABLE; }
    return send_to_peer(1, bytes, n) ? COOP_EVENT_QUEUED : COOP_EVENT_FULL;
}

#include OOT_COOP_WORLD_BODY

/* ---- the second game: the real layer as member 2, in the same area */
static CoopWorld peer;
static CoopWorldRoom peer_room;
static Out to_adapter[256];
static unsigned to_adapter_n;
static int peer_datagram(void *u, int member, const uint8_t *b, size_t n) { (void)u; CHECK(member == 1 && to_adapter_n < 256); to_adapter[to_adapter_n].event = 0, to_adapter[to_adapter_n].n = n, memcpy(to_adapter[to_adapter_n++].bytes, b, n); return 1; }
static int peer_event(void *u, int member, const uint8_t *b, size_t n) { (void)u; CHECK(member == 1 && to_adapter_n < 256); to_adapter[to_adapter_n].event = 1, to_adapter[to_adapter_n].n = n, memcpy(to_adapter[to_adapter_n++].bytes, b, n); return 1; }
static uint64_t area_token(const char *name) { return coop_owner_area_token(name); }
static uint64_t event_id;

static uint64_t peer_hash[64];   /* what the second game lists of the enemies (as an adapter's walk would, about every 100 ms) */
static uint32_t peer_base[64];
static unsigned peer_n;

static void peer_start(const char *area) {
    const CoopWorldSink s = {peer_datagram, peer_event, NULL, NULL};
    coop_world_init(&peer, &s);
    memset(&peer_room, 0, sizeof peer_room);
    peer_room.bits = rule_bits >= 1 && rule_bits <= 3 ? rule_bits : 1, peer_room.self = 2, peer_room.area = area_token(area);
    peer_room.difficulty = difficulty_rule == 1 ? COOP_DIFFICULTY_AUTO : COOP_DIFFICULTY_OFF;
    peer_room.session[1] = 101, peer_room.session[2] = 202, peer_room.accepted = 1u << 1;
}

static void step(unsigned ms, Ctx *c) {
    for (unsigned t = 0; t < ms; t += 8) {
        now_ms += 8;
        game_frame();
        hos_oot_coop_world_update(c, link_actor);
        for (unsigned i = 0; i < outn; i++) coop_world_push(&peer, outbox[i].event, 1, 101, outbox[i].bytes, outbox[i].n, now_ms);
        outn = 0;
        coop_world_room(&peer, &peer_room, now_ms);
        if (peer_n && now_ms % 96 < 8)
            for (unsigned i = 0; i < peer_n; i++) coop_world_enemy_list(&peer, (CoopObjectId){0, peer_hash[i]}, peer_base[i], 0, now_ms);
        coop_world_frame(&peer, now_ms);
        for (unsigned i = 0; i < to_adapter_n; i++) {
            if (to_adapter[i].event) event_fn(2, 202, ++event_id, to_adapter[i].bytes, to_adapter[i].n, NULL);
            else msg_fn(2, to_adapter[i].bytes, to_adapter[i].n, NULL);
        }
        to_adapter_n = 0;
    }
}

static void fresh(void) {
    clear_world();
    memset(&W.item, 0, sizeof W.item), memset(&W.enemy, 0, sizeof W.enemy);
    memset(&W.n, 0, sizeof W.n), memset(&W.said, 0, sizeof W.said), memset(&W.census, 0, sizeof W.census);
    memset(&W.reg, 0, sizeof W.reg), W.reg_ms = 0, W.reg_area[0] = 0;
    W.full = 0, W.refresh_ms = W.walk_ms = W.said_ms = W.fast_until = 0, W.area[0] = 0, W.ticketed = 0, W.policy_state = 0, W.enemies_ok = 1, W.enemies_live = 0;
    W.said_state = 0, W.said_why = NULL, W.held_said = 0, W.busy_ms = 0;   /* (nothing said yet, no busy lock seen) */
    lp_reset();
    coop_world_init(&W.world, &(CoopWorldSink){sink_datagram, sink_event, on_owned, NULL});
    playing = 1, temporary = 0, offer_accepted = 1, member2_accepted = 1, rule_bits = 1, difficulty_rule = -1, offer_present = 1, offer_has_rules = 1, ticket_missing = 0;
    ticket_busy = member_ticket_busy = own_ticket_busy = 0, tries_busy = 0;
    snprintf(map_name, sizeof map_name, "TestField");
    outn = to_adapter_n = 0, deletes = 0, sent_to_others = 0, sent_total = 0, dispatch_refused = 0, dispatch_busy = 0, event_full = 0;
    policy_on_state = policy_on_calls = policy_on_ever = 0, peer_n = 0, snapshot_calls = 0, body_age = 0;
    memset(body_have, 0, sizeof body_have);
    W.share = 1;
    hos_oot_coop_world_tick(1);   /* (an open tick: no closed gate is being timed from an earlier case) */
    peer_start("TestField");
    log_clear();
}

static Ctx ctx;
static void join_settle(void) { step(2500, &ctx); }

static uint64_t pot_at(uint64_t hash, float x) { return add_actor("Obj_Pot_A_01", hash, 1, x, 0, 0, 4); }
static CoopObjectId idof(uint64_t hash) { CoopObjectId id = {0, hash}; return id; }

static void start_and_off(void) {
    /* before start: nothing is registered, Link's update reads nothing */
    reads = 0;
    hos_oot_coop_world_update(&ctx, link_actor);
    CHECK(reads == 0 && !W.on);
    /* another build: off, one line, no writer, no message kinds */
    snprintf(hos_main_build_id, sizeof hos_main_build_id, "ffffffff");
    log_clear();
    hos_oot_coop_world_start();
    CHECK(!W.on && !registered && !msg_fn && !event_fn && !bind_calls && logged("not the build of the game"));
    snprintf(hos_main_build_id, sizeof hos_main_build_id, "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348");
    /* a routine missing from the image: off */
    missing_fn = FN_DELETE;
    hos_oot_coop_world_start();
    CHECK(!W.on && !registered && !bind_calls);
    missing_fn = -1;
    /* a writer slot already taken: off */
    rejected_register = 1;
    hos_oot_coop_world_start();
    CHECK(!W.on && !bind_calls && logged("another world writer"));
    rejected_register = 0;
    /* the opt-out is read at the start; the environment wins over the options file */
    unsetenv("HOS_COOP_WORLD_SHARE");
    ini_share = 0;
    hos_oot_coop_world_start();
    CHECK(W.on && !W.share && registered == 1 && msg_fn && event_fn && logged("has opted out"));
    CHECK(bind_calls == 1 && bound_policy && W.enemies_ok);                      /* the Life hook's slot is taken once, on the known build */
    __atomic_store_n(&W.on, 0, __ATOMIC_RELEASE);
    gameplay = (CoopGameplay){0};
    registered = 0;
    ini_share = 1;
    setenv("HOS_COOP_WORLD_SHARE", "0", 1);
    hos_oot_coop_world_start();
    CHECK(W.on && !W.share);
    __atomic_store_n(&W.on, 0, __ATOMIC_RELEASE);
    gameplay = (CoopGameplay){0};
    registered = 0;
    unsetenv("HOS_COOP_WORLD_SHARE");
    ini_share = -1;
    hos_oot_coop_world_start();
    CHECK(W.on && W.share && registered == 1 && W.enemies_ok);
    const int binds = bind_calls;
    hos_oot_coop_world_start();                       /* once */
    CHECK(registered == 1 && bind_calls == binds);
    puts("PASS world game side: it starts only on the known build with every routine and a free writer slot, reads the opt-out from the environment and the options file, and starts once");
}

static void consent_and_off(void) {
    fresh();
    link_actor = galloc(0x400);
    pot_at(0x1111, 3);
    /* each consent missing in turn: Link's update reads nothing of the actor system and writes nothing */
    struct { const char *what; int *flag; int off; } cases[] = {
        {"not playing", &playing, 0}, {"a temporary copy", &temporary, 1}, {"the room not accepted", &offer_accepted, 0}};
    for (unsigned i = 0; i < 3; i++) {
        fresh();
        pot_at(0x1111, 3);
        *cases[i].flag = cases[i].off;
        reads = stores = 0;
        step(1000, &ctx);
        const unsigned walks = W.n.walks;
        CHECK(walks == 0 && stores == 0 && !W.world.running);
        if (walks) fprintf(stderr, "   (%s)\n", cases[i].what);
        *cases[i].flag = !cases[i].off;
    }
    fresh();
    pot_at(0x1111, 3);
    rule_bits = 0;                                    /* the rule is off */
    step(1000, &ctx);
    CHECK(W.n.walks == 0 && !W.world.running);
    rule_bits = 0xffff;                               /* the rule is absent */
    step(500, &ctx);
    CHECK(W.n.walks == 0 && !W.world.running);
    rule_bits = 4;                                    /* a kind this build does not act on (drops: enemies, bit 2, are the layer's since round 2) */
    step(500, &ctx);
    CHECK(W.n.walks == 0 && !W.world.running);
    rule_bits = 1, W.share = 0, stores = 0;           /* this game opted out */
    step(500, &ctx);
    CHECK(W.n.walks == 0 && !W.world.running && stores == 0);
    W.share = 1;
    member2_accepted = 0;                             /* the other game is not accepted: the engines run but nobody is in the room */
    step(1000, &ctx);
    CHECK(W.world.running && coop_world_players(&W.world) == 1 && sent_to_others == 0 && outn == 0);
    puts("PASS world game side: not playing, a temporary copy, an unaccepted room, the rule off or absent, a kind not acted on, the opt-out: no walk, no write, no engine");
}

static void walk_and_classify(void) {
    fresh();
    W.trace = 1;
    pot_at(0xA001, 1);                                                           /* a pot, placed */
    add_actor("Obj_BrokenBox_A_01", 0xA002, 1, 2, 0, 0, 4);                      /* a crate, placed */
    add_actor("Obj_Pot_A_02_Respawn", 0xA003, 1, 3, 0, 0, 4);                    /* one the game puts back */
    add_actor("Obj_Pot_A_01", ~0ULL, 1, 4, 0, 0, 4);                             /* a made one: no placement */
    add_actor("Obj_Pot_A_01", 0xA005, 1, 5, 0, 0, 3);                            /* not in the map yet */
    add_actor("Obj_Plant_Grass_A_01", 0xA006, 1, 6, 0, 0, 4);                    /* not a family this build shares */
    add_actor("Enemy_Dekubaba_Withered", 0xA007, 1, 7, 0, 0, 4);
    add_actor("Obj_Pot_A_01", 0, 1, 8, 0, 0, 4);                                 /* a record with no hash at all */
    const uint64_t noparts = add_actor("Obj_Pot_A_01", 0xA009, 1, 9, 0, 0, 4);   /* a life component that is not a life component */
    st(fake_find(noparts)->life, 0, 8);
    const uint64_t strange = add_actor("Obj_Pot_A_01", 0xA00A, 1, 10, 0, 0, 4);  /* a life component of another actor */
    st(fake_find(strange)->life + 0x18, 0x1234, 8);
    add_actor("Obj_Pot_A_03_Dream", 0xA00B, 1, 11, 0, 0, 4);                     /* a dream-world copy */
    const uint64_t nodeath = add_actor("Obj_Pot_A_01", 0xA00C, 1, 12, 0, 0, 4);  /* no death component */
    st(rd64(NULL, nodeath + 0x270) + 0x1c0, 0, 8);
    next_keyed = 0;
    add_actor("Obj_Pot_A_06", 0xA00D, 1, 13, 0, 0, 4);                           /* a pot the game does not keep by its placement: listed all the same */
    next_keyed = 1;
    stores = 0;
    join_settle();
    CHECK(W.n.listed == 3 && item_of(0xA001) && item_of(0xA002) && item_of(0xA00D));
    CHECK(!item_of(0xA003) && !item_of(0xA005) && !item_of(0xA006) && !item_of(0xA007) && !item_of(0xA009) && !item_of(0xA00A) && !item_of(0xA00B) &&
          !item_of(0xA00C));
    CHECK(logged("placement 000000000000a001, life 1, kept by its placement, death flags 0x0") &&
          logged("placement 000000000000a00d, life 1, not kept by its placement, death flags 0x0") && !logged("armed"));
    /* the walk's census names how many actors had a family's name and why one was left out (what a first run in the real game reads when nothing is listed) */
    CHECK(logged("the last walk saw 8 named for a family (3 listed, 2 with no placement, 2 with no life component, 1 with no death component)"));
    CHECK(calls[FN_LOCK] == calls[FN_UNLOCK] && calls[FN_LOCK] > 5 && !locked);   /* the system's lock is held around each walk, and let go */
    CHECK(W.n.breaks == 0 && !stores);                                           /* looking changes nothing */
    CHECK(ctx.x[1] == 0x11 && ctx.x[31] == 0x7000);                              /* (the registers are as they were) */
    W.trace = 0;
    puts("PASS world game side: it lists a placed pot and crate in the map and nothing else (not a made one, a respawning or dream one, one not yet in the map, grass, an enemy, a bad life or no death component)");
}

static void own_break(void) {
    fresh();
    const uint64_t pot = pot_at(0xB001, 1), thrown = pot_at(0xB003, 2);
    pot_at(0xB002, 3);
    join_settle();
    CHECK(coop_world_in_area(&peer) == (1u << 1) && !coop_world_room_broke(&peer, idof(0xB001)));
    set_life(pot, 0);                                                            /* a sword: the life runs out, the game starts the death */
    step(400, &ctx);
    CHECK(W.n.breaks == 1 && coop_world_room_broke(&peer, idof(0xB001)) && !coop_world_room_broke(&peer, idof(0xB002)));   /* the other game has it, once */
    CHECK(!coop_world_room_broke(&W.world, idof(0xB001)));                       /* and it is not this game's to apply back */
    dying(thrown);                                                               /* a thrown pot lands: a death starts and the life is not touched */
    CHECK(life_of(thrown) == 1);
    step(200, &ctx);
    CHECK(W.n.breaks == 2 && coop_world_room_broke(&peer, idof(0xB003)));
    step(2000, &ctx);
    CHECK(W.n.breaks == 2 && W.n.applied == 0 && deletes == 0);
    /* the game puts a new pot in the same place (a respawn, a reload): the room's set does not touch what this game broke itself */
    const uint64_t again = pot_at(0xB001, 1);
    step(1500, &ctx);
    CHECK(life_of(again) == 1 && deletes == 0 && W.n.applied == 0);
    puts("PASS world game side: a pot that breaks (its life runs out or a thrown one lands) is told to the room once and is never applied back to this game, also when the game puts a new one in the same place");
}

static void vanish(void) {
    fresh();
    link_actor = galloc(0x400);
    stf(link_actor + 0x31c, 0), stf(link_actor + 0x320, 0), stf(link_actor + 0x324, 0);
    const uint64_t near_pot = pot_at(0xC001, 1.5f), far_pot = pot_at(0xC002, 60), moved = pot_at(0xC003, 20);
    join_settle();
    tree_remove(near_pot);                                                       /* gone from beside Link, life never read 0 */
    tree_remove(far_pot);                                                        /* gone from far away: the area unloaded it */
    step(500, &ctx);
    CHECK(W.n.breaks == 0);                                                      /* not yet: it has to stay away */
    step(400, &ctx);
    CHECK(W.n.breaks == 1 && coop_world_room_broke(&peer, idof(0xC001)) && !coop_world_room_broke(&peer, idof(0xC002)));
    /* a pot that was moved is a break within 8 m, not 3 */
    stf(fake_find(moved)->actor + 0x31c, 27);                                    /* carried 7 m from where it stood */
    step(200, &ctx);
    stf(link_actor + 0x31c, 27 - 5.0f);                                          /* Link is 5 m from it */
    step(200, &ctx);
    tree_remove(moved);
    step(1000, &ctx);
    CHECK(W.n.breaks == 2 && coop_world_room_broke(&peer, idof(0xC003)));
    /* an area change ends it: what was listed is forgotten, nothing is told */
    puts("PASS world game side: a pot that leaves the map beside Link and stays away is a break; one that leaves from far away was unloaded; a moved one counts within 8 m");
}

static void room_breaks(void) {
    fresh();
    W.trace = 1;
    const uint64_t a = pot_at(0xD001, 1), b = add_actor("Obj_BrokenBox_A_01", 0xD002, 4, 2, 0, 0, 4), keep = pot_at(0xD003, 3);
    join_settle();
    coop_world_break(&peer, idof(0xD001), now_ms);                               /* the other game broke a pot and a crate */
    coop_world_break(&peer, idof(0xD002), now_ms);
    step(200, &ctx);
    CHECK(life_of(a) == 0 && life_of(b) == 0 && life_of(keep) == 1);             /* each broke the game's own way: its life is 0 */
    CHECK(W.n.applied == 2 && deletes == 0 && W.world.stats.breaks_applied == 2);
    step(200, &ctx);                                                             /* (a walk later it sees the game's own death under way: 300 ms before the actor is gone) */
    CHECK(logged("placement 000000000000d001: the room's break started its death") && logged("placement 000000000000d002: the room's break started its death"));
    step(2500, &ctx);
    CHECK(deletes == 0 && W.n.deleted == 0);                                     /* the game's own death took them out: nothing to delete */
    CHECK(!fake_find(a) || !fake_find(a)->actor);
    CHECK(line_has("placement 000000000000d001: left the map (last seen: death word 0x4002, life 0, ", " ms before)"));   /* what a listed breakable's last walk saw */
    CHECK(line_has("placement 000000000000d001: left the map ", " ms after the write") && line_has("placement 000000000000d002: left the map ", " ms after the write"));
    W.trace = 0;
    CHECK(W.n.breaks == 0);                                                      /* what the room did here is not this game's own break */
    CHECK(!coop_world_room_broke(&peer, idof(0xD003)) && life_of(keep) == 1);
    puts("PASS world game side: a pot and a crate the room broke have their life written 0 and break by themselves; nothing is deleted and nothing else is touched");
}

static void fallback_delete(void) {
    fresh();
    const uint64_t a = pot_at(0xE001, 1);
    fake_find(a)->deaf = 1;                                                      /* the game does not start a death for it (its death word reads 0 like any idle pot's) */
    join_settle();
    coop_world_break(&peer, idof(0xE001), now_ms);
    step(1000, &ctx);
    CHECK(life_of(a) == 0 && deletes == 0 && W.n.applied == 1 && W.n.refused == 0);   /* the life was written; no death started yet */
    const uint64_t tried = item_of(0xE001)->tried_ms;
    while (!deletes && now_ms < tried + 3000) step(8, &ctx);
    CHECK(deletes == 1 && deleted_actor[0] == a && W.n.deleted == 1);            /* APPLY_DELETE_MS after the first try: removed, once */
    CHECK(now_ms - tried >= 1500 && now_ms - tried <= 1500 + 110);
    step(1000, &ctx);
    CHECK(deletes == 1 && W.n.applied == 1 && W.n.refused == 0);
    puts("PASS world game side: a pot whose death never starts after the life write is removed with the game's delete 1.5 s after the first try, once");
}

/* What the real game shows: an idle placed pot's death word reads 0x0 (the h3 hold). The write of the life must not wait for any bit of it. */
static void idle_word_is_written(void) {
    fresh();
    W.trace = 1;
    const uint64_t a = pot_at(0xE101, 1);
    CHECK(ld(fake_find(a)->death + 0x20, 4) == 0);
    join_settle();
    CHECK(logged("lists a breakable at") && logged("(placement 000000000000e101, life 1, kept by its placement, death flags 0x0)"));
    coop_world_break(&peer, idof(0xE101), now_ms);                               /* the other game broke it */
    step(200, &ctx);
    CHECK(life_of(a) == 0 && W.n.applied == 1 && W.n.refused == 0 && deletes == 0 && W.world.stats.breaks_applied == 1);   /* written, not refused, not deleted */
    CHECK(logged("coop: world: the room broke placement 000000000000e101: its life is written 0") && !logged("did not start to break"));
    step(300, &ctx);
    CHECK(logged("placement 000000000000e101: the room's break started its death"));   /* and the game's own step breaks it */
    step(3000, &ctx);
    CHECK((!fake_find(a) || !fake_find(a)->actor) && deletes == 0 && W.n.deleted == 0 && W.n.refused == 0 && W.n.breaks == 0);
    W.trace = 0;
    puts("PASS world game side: a pot whose death word reads 0 gets the room's break written into its life, is not refused and breaks by itself with nothing deleted");
}

/* The write is gated by a death already requested (bit 14) and by a life that already ran out, and by nothing else of the word. */
static void only_a_requested_death_stops_the_write(void) {
    fresh();
    const uint32_t free_words[] = {0x0, 0x2000, 0x2, 0xe, 0x1000, 0x8000, 0xa00e, 0x2002, 0x1fff};
    for (unsigned i = 0; i < sizeof free_words / sizeof *free_words; i++) {
        const uint64_t p = pot_at(0x9000 + i, 1);
        st(fake_find(p)->death + 0x20, free_words[i], 4);
        WorldWrite w = {p, 0x9000 + i, fake_find(p)->number, WRITE_LIFE, 0};
        CHECK(world_write(&ctx, &w) == 1 && life_of(p) == 0);
        if (life_of(p) != 0) fprintf(stderr, "   (word 0x%x)\n", free_words[i]);
        CHECK(world_write(&ctx, &w) == 0);                                       /* its life ran out: nothing more to write */
    }
    const uint32_t requested[] = {0x4000, 0x4002, 0x6000, 0xffff, 0x400e};
    for (unsigned i = 0; i < sizeof requested / sizeof *requested; i++) {
        const uint64_t p = pot_at(0x9100 + i, 1);
        st(fake_find(p)->death + 0x20, requested[i], 4);
        WorldWrite w = {p, 0x9100 + i, fake_find(p)->number, WRITE_LIFE, 0};
        CHECK(world_write(&ctx, &w) == 0 && life_of(p) == 1);                    /* a death is already requested: it breaks by itself */
        if (life_of(p) != 1) fprintf(stderr, "   (word 0x%x)\n", requested[i]);
    }
    puts("PASS world game side: only a death already requested (bit 14) or a life that ran out stops the write of the life; no other bit of the death word does");
}

static void late_pot(void) {
    fresh();
    join_settle();
    coop_world_break(&peer, idof(0xF001), now_ms);                               /* broken before this game's pot is even in the map */
    step(400, &ctx);
    const uint64_t late = pot_at(0xF001, 4);                                     /* the area makes it as Link walks up */
    step(200, &ctx);
    CHECK(life_of(late) == 0 && W.n.applied == 1);
    /* a break for a placement this game does not list is nothing to do: no actor is named by a packet */
    coop_world_break(&peer, idof(0xF777), now_ms);
    step(400, &ctx);
    CHECK(W.n.applied == 1 && stores == stores && deletes == 0);
    puts("PASS world game side: a break that came before the pot was in the map is applied as the pot appears, and a break for a placement this game does not list does nothing");
}

static void refused_and_revoked(void) {
    fresh();
    const uint64_t a = pot_at(0x1A01, 1);
    join_settle();
    coop_world_break(&peer, idof(0x1A01), now_ms);
    step(32, &ctx);                                                              /* the break is in; the walk has not carried it out yet */
    member2_accepted = 0;                                                        /* the consent goes before the write */
    offer_accepted = 0;
    step(400, &ctx);
    CHECK(life_of(a) == 1 && deletes == 0 && W.n.applied == 0);                  /* never written: the writer's ticket died with the consent */
    offer_accepted = 1, member2_accepted = 1;
    step(5000, &ctx);                                                            /* and when it is back the room catches this game up */
    CHECK(life_of(a) == 0);
    /* the actor changes under the packet: another actor with the same address and another number, or another hash */
    fresh();
    const uint64_t b = pot_at(0x1A02, 1);
    join_settle();
    WorldWrite w = {b, 0x1A02, fake_find(b)->number + 1, WRITE_LIFE, 0};         /* a stale number */
    CHECK(!world_write(&ctx, &w) && life_of(b) == 1);
    w.number = fake_find(b)->number, w.hash = 0x1A03;
    CHECK(!world_write(&ctx, &w) && life_of(b) == 1);
    w.hash = 0x1A02, w.mode = 7;
    CHECK(!world_write(&ctx, &w) && life_of(b) == 1);
    w.mode = WRITE_LIFE, w.actor = 0;
    CHECK(!world_write(&ctx, &w));
    w.actor = b;
    dying(b);
    CHECK(!world_write(&ctx, &w) && life_of(b) == 1);                            /* already breaking: nothing to write */
    set_life(b, 0);
    CHECK(!world_write(&ctx, &w));                                               /* already broken: nothing to write */
    puts("PASS world game side: a break waits for the consent and is carried out when it is back; a write for another actor, another placement or an unknown mode does nothing");
}

/* W.n.refused counts what the capability or the writer really said no to, once for each breakable: not a write that was only deferred (the owner's lock busy),
   and not a pot whose death word reads 0 (the idle word of the real game). The break is held in the layer and carried out by hand, so no walk is in between. */
static void real_refusals_only(void) {
    fresh();
    const uint64_t a = pot_at(0x1B01, 1);
    join_settle();
    coop_world_break(&peer, idof(0x1B01), now_ms);
    for (unsigned i = 0; i < 50 && !coop_world_room_broke(&W.world, idof(0x1B01)); i++) W.walk_ms = now_ms, step(8, &ctx);   /* (no walk until the break is in) */
    CHECK(coop_world_room_broke(&W.world, idof(0x1B01)) && W.n.applied == 0 && life_of(a) == 1);
    dispatch_busy = 1;                                                           /* deferred: not a refusal, and tried again */
    carry_out(&ctx, now_ms);
    carry_out(&ctx, now_ms);
    dispatch_busy = 0;
    CHECK(W.n.refused == 0 && W.n.applied == 0 && life_of(a) == 1);
    offer_accepted = 0;                                                          /* the consent is gone: a real refusal, counted once */
    carry_out(&ctx, now_ms);
    carry_out(&ctx, now_ms);
    CHECK(W.n.refused == 1 && W.n.applied == 0 && life_of(a) == 1 && deletes == 0);
    offer_accepted = 1;                                                          /* and when it is back (a new ticket: the old one died with the consent) the same pot is written (word 0) */
    CoopWorldRoom room;
    refresh(now_ms, 1, &room);
    carry_out(&ctx, now_ms);
    CHECK(W.n.refused == 1 && W.n.applied == 1 && life_of(a) == 0);
    puts("PASS world game side: refused counts only what the capability or the writer said no to, once for each breakable; a deferred write and a pot whose death word reads 0 are not refusals");
}

static void area_changes(void) {
    fresh();
    pot_at(0x2A01, 1);
    join_settle();
    CHECK(W.n.listed == 1);
    snprintf(map_name, sizeof map_name, "OtherField");                          /* this game walks into another area: what it listed is another area's */
    step(300, &ctx);
    CHECK(W.world.room.area == coop_owner_area_token("OtherField"));
    coop_world_break(&peer, idof(0x2A01), now_ms);                               /* the other game breaks it in the old area */
    step(500, &ctx);
    CHECK(deletes == 0);
    puts("PASS world game side: a break in an area this game has left is not applied in the one it is in");
}

static void stops_when_not_played(void) {
    fresh();
    pot_at(0x3A01, 1);
    join_settle();
    CHECK(W.world.running && item_of(0x3A01));
    log_clear();
    hos_oot_coop_world_tick(1);                                                  /* playing: nothing */
    CHECK(W.world.running);
    hos_oot_coop_world_tick(0);                                                  /* the gate closes (a menu, a pause, a load): the layer waits, the items are dropped */
    CHECK(!W.world.running && W.world.kept && !item_of(0x3A01) && !W.ticketed);
    hos_oot_coop_world_end();                                                    /* no save is loaded, a temporary copy: forgotten at once, also what was waiting */
    CHECK(!W.world.running && !W.world.kept && !item_of(0x3A01) && !W.ticketed);
    fresh();
    pot_at(0x3A02, 1);
    join_settle();
    CHECK(W.world.running && item_of(0x3A02));
    hos_oot_coop_world_end();                                                    /* from a world that runs: at once */
    CHECK(!W.world.running && !W.world.kept && !item_of(0x3A02) && !W.ticketed);
    playing = 0;
    reads = 0;
    step(200, &ctx);
    CHECK(reads == 0);                                                           /* and Link's update reads nothing */
    puts("PASS world game side: when the game is not played a closed gate makes the layer wait, a hard stop makes it forget at once, and Link's update reads nothing");
}

static void flood_of_breaks(void) {
    fresh();
    for (unsigned i = 0; i < 40; i++) pot_at(0x4000 + i, 0.5f * (float)i);
    join_settle();
    for (unsigned i = 0; i < 40; i++) coop_world_break(&peer, idof(0x4000 + i), now_ms);
    step(48, &ctx);
    CHECK(W.n.applied <= 8 * 3);                                                 /* at most 8 a walk: the guest thread is not flooded */
    step(10000, &ctx);                                                           /* (the part the layer's allowance held back comes with the periodic comparison) */
    CHECK(W.n.applied == 40);
    puts("PASS world game side: 40 breaks at once are carried out 8 a walk, all of them in the end");
}

static void room_for_items(void) {
    fresh();
    for (unsigned i = 0; i < 60; i++) pot_at(0x5000 + i, 0.5f * (float)i);
    join_settle();
    CHECK(W.n.listed == 60 && W.full == 0);
    puts("PASS world game side: 60 breakables are tracked");
}

static void late_member_is_given_the_set(void) {
    fresh();
    W.trace = 1;
    member2_accepted = 0;                                                        /* this game makes the room and accepts it alone */
    const uint64_t a = pot_at(0x7A01, 1), b = pot_at(0x7A02, 3);
    join_settle();
    CHECK(W.world.running && W.n.listed == 2 && coop_world_players(&W.world) == 1);
    set_life(a, 0);                                                              /* it breaks a pot with nobody else in the room */
    step(400, &ctx);
    CHECK(W.n.breaks == 1);
    /* a member arrives: the whole room must be accepted again, so the durable capability is gone and the layer waits, keeping what it knew */
    offer_accepted = 0;
    step(300, &ctx);
    const unsigned walks = W.n.walks;
    step(1000, &ctx);
    CHECK(!W.world.running && W.world.kept && W.n.walks == walks && !W.ticketed);
    set_life(b, 0);                                                              /* a pot that breaks while the room waits is not recorded: nothing is shared yet */
    step(400, &ctx);
    CHECK(W.n.breaks == 1 && sent_to_others == 0);
    /* both accept: the newcomer is a game of its own that asks, and is given the set */
    offer_accepted = 1, member2_accepted = 1;
    peer_start("TestField");
    step(5000, &ctx);
    CHECK(W.world.running && coop_world_room_broke(&peer, idof(0x7A01)) && !coop_world_room_broke(&peer, idof(0x7A02)));
    CHECK(deletes == 0);                                                         /* and this game applied nothing to itself */
    W.trace = 0;
    puts("PASS world game side: a member that arrives after this game broke a pot is given it once the room is accepted again; what broke while the room waited is not shared");
}

static void waiting_forgets_when_it_should(void) {
    /* the rule goes off while the room waits */
    fresh();
    member2_accepted = 0;
    const uint64_t a = pot_at(0x7B01, 1);
    join_settle();
    set_life(a, 0);
    step(400, &ctx);
    CHECK(W.n.breaks == 1);
    offer_accepted = 0;
    step(500, &ctx);
    CHECK(W.world.kept);
    rule_bits = 0;                                                               /* the rule of an offer that is not accepted is not consent, either way: it waits on */
    step(300, &ctx);
    CHECK(W.world.kept && !W.world.running);
    offer_accepted = 1;                                                          /* accepted with the rule off: now it stops, and forgets */
    step(300, &ctx);
    CHECK(!W.world.kept && !W.world.running);
    rule_bits = 1, offer_accepted = 1, member2_accepted = 1;
    peer_start("TestField");
    step(5000, &ctx);
    CHECK(W.world.running && !coop_world_room_broke(&peer, idof(0x7B01)));
    /* a temporary copy, a game with no save loaded, an opt-out, or a game that left the room: nothing is kept either (the present's two hard stops call
       hos_oot_coop_world_end: forgotten at once, without waiting for Link's update, which is not called then) */
    struct { const char *what; int *flag; int off; int via_end; } cases[] = {
        {"a temporary copy", &temporary, 1, 0}, {"no save is loaded", &playing, 0, 1}, {"a temporary copy at the present", &temporary, 1, 1}};
    for (unsigned i = 0; i < 3; i++) {
        fresh();
        member2_accepted = 0;
        const uint64_t p = pot_at(0x7B10 + i, 1);
        join_settle();
        set_life(p, 0);
        step(400, &ctx);
        offer_accepted = 0;
        step(500, &ctx);
        CHECK(W.world.kept);
        *cases[i].flag = cases[i].off;
        if (cases[i].via_end) hos_oot_coop_world_end();
        else step(300, &ctx);
        CHECK(!W.world.kept && !W.world.running);
        if (W.world.kept) fprintf(stderr, "   (%s)\n", cases[i].what);
        *cases[i].flag = !cases[i].off;
    }
    fresh();
    member2_accepted = 0;
    pot_at(0x7B20, 1);
    join_settle();
    offer_accepted = 0;
    step(500, &ctx);
    CHECK(W.world.kept);
    const CoopView saved = view;
    view.state = COOP_RECONNECTING;                                              /* the relay went silent: the same member joins the same room again; nothing is forgotten */
    step(300, &ctx);
    CHECK(W.world.kept && !W.world.running);
    view.state = COOP_LEFT;                                                      /* it left the room */
    step(300, &ctx);
    CHECK(!W.world.kept && !W.world.running);
    view = saved;
    W.share = 0;                                                                 /* an opt-out has nothing to wait with */
    fresh();
    W.share = 0, offer_accepted = 0;
    step(500, &ctx);
    CHECK(!W.world.kept && !W.world.running && W.n.walks == 0);
    puts("PASS world game side: while the room waits what the layer kept is forgotten when the rule goes off, on a temporary copy, when no save is loaded or the room is left; an opt-out keeps nothing");
}

/* ---- the Deku Baba: the shared enemies' game side */

static void enemies_on(int difficulty) { rule_bits = 3, difficulty_rule = difficulty; peer_start("TestField"); }
static void peer_lists(uint64_t hash, uint32_t base) { peer_hash[peer_n] = hash, peer_base[peer_n++] = base; }
static uint64_t baba_at(uint64_t hash, int32_t life, int32_t max, float x) { return add_baba("Enemy_Dekubaba", hash, life, max, x); }
static uint64_t withered_at(uint64_t hash, float x) { return add_baba("Enemy_Dekubaba_Withered", hash, 1, 1, x); }
static int view_of(const CoopWorld *w, uint64_t hash, CoopWorldEnemyView *v) { return coop_world_enemy_view(w, idof(hash), v); }
static int death_started(uint64_t actor) { return (ld(fake_find(actor)->death + 0x20, 4) & 0x4000) != 0; }
static void new_link(void) { link_actor = galloc(0x400); }
/* ---- the registry census */

static unsigned longest_line(const char *prefix) {   /* the longest log line that starts with `prefix` (a census line stays under 400 characters) */
    unsigned longest = 0;
    for (const char *p = logbuf; p && *p;) {
        const char *end = strchr(p, '\n');
        const size_t n = end ? (size_t)(end - p) : strlen(p);
        if (!strncmp(p, prefix, strlen(prefix)) && n > longest) longest = (unsigned)n;
        p = end ? end + 1 : NULL;
    }
    return longest;
}
static unsigned logged_count(const char *text) {
    unsigned n = 0;
    for (const char *p = logbuf; (p = strstr(p, text)) != NULL; p += strlen(text)) n++;
    return n;
}

/* One native life step as the lift hands it to the policy (host/oot_coop_hits.c, hos_oot_hits_before and _committed): the game wants the life to fall by
   `raw`, to a value not below 0; the policy, when it is on, may keep it higher (never lower than wanted, never above what it was); the committed hook
   then sees the loss. Returns the life that was stored. */
static uint32_t lift_hit(uint64_t actor, uint32_t raw) {
    FakeActor *f = fake_find(actor);
    const uint32_t before = (uint32_t)ld(f->cell + 8, 4), wanted = raw >= before ? 0 : before - raw;
    uint32_t desired = wanted;
    OotCoopLifeChange ch = {1, f->life, actor, f->cell, before, wanted, wanted, -(int64_t)raw, 0};
    const int on = bound_policy && policy_on_state;
    if (on) {
        const uint32_t filtered = bound_policy->before(&ch, bound_policy->user);
        if (desired < before) desired = filtered >= desired && filtered <= before ? filtered : before;
    }
    st(f->cell + 8, desired, 4);
    ch.after = desired;
    if (on) bound_policy->committed(&ch, bound_policy->user);
    return desired;
}

static void policy_slot_taken(void) {
    /* another layer holds the Life hook's one slot: the shared enemies stay off, with one line, and the breakables go on */
    __atomic_store_n(&W.on, 0, __ATOMIC_RELEASE);
    gameplay = (CoopGameplay){0};
    registered = 0;
    bind_taken = 1;
    log_clear();
    hos_oot_coop_world_start();
    CHECK(W.on && !W.enemies_ok && logged("the Life policy slot is taken") && logged("shared enemies stay off"));
    fresh();
    W.enemies_ok = 0;
    enemies_on(1);
    new_link();
    const uint64_t pot = pot_at(0xC901, 1), baba = baba_at(0xC902, 2, 2, 3);
    join_settle();
    CHECK(coop_world_on(&W.world, COOP_WORLD_ENEMIES) && W.n.listed == 1 && W.n.e_listed == 0 && !enemy_of(0xC902));   /* (the engines run; this game lists no enemy) */
    CHECK(!policy_on_ever && lift_hit(baba, 2) == 0 && life_of(pot) == 1);
    coop_world_break(&peer, idof(0xC901), now_ms);                               /* and the pots still follow the room */
    step(300, &ctx);
    CHECK(life_of(pot) == 0);
    bind_taken = 0;
    __atomic_store_n(&W.on, 0, __ATOMIC_RELEASE);
    gameplay = (CoopGameplay){0};
    registered = 0;
    hos_oot_coop_world_start();
    CHECK(W.on && W.enemies_ok);
    puts("PASS world game side: when another layer holds the Life policy slot the shared enemies stay off with one line, and the pots still follow the room");
}

static void enemy_classification(void) {
    fresh();
    enemies_on(0);
    new_link();
    W.trace = 1;
    baba_at(0xB101, 2, 2, 1);                                                    /* an ordinary Baba, placed */
    withered_at(0xB102, 2);                                                      /* a withered one */
    add_baba("Enemy_Dekubaba_DekuStickDrop", 0xB103, 1, 1, 3);                   /* the stalk it leaves behind: not an enemy */
    add_baba("Enemy_Dekubaba_Withered_DekuStickDrop", 0xB104, 1, 1, 4);
    add_baba("Enemy_Dekubaba_Dictionary", 0xB105, 1, 1, 5);                      /* the museum's display actors */
    add_baba("Enemy_Dekubaba_Withered_Dictionary", 0xB106, 1, 1, 6);
    add_baba("Enemy_Dekubaba_Dictionary_Undefeated", 0xB107, 1, 1, 7);
    add_baba("Enemy_Dekubaba", ~0ULL, 2, 2, 8);                                  /* a made one: no placement */
    add_baba("Enemy_Dekubaba", 0, 2, 2, 9);                                      /* a record with no hash at all */
    const uint64_t nolife = baba_at(0xB10A, 2, 2, 10);                           /* a life component that is not a life component */
    st(fake_find(nolife)->life, 0, 8);
    const uint64_t nodeath = baba_at(0xB10B, 2, 2, 11);                          /* no death component */
    st(rd64(NULL, nodeath + 0x270) + 0x1c0, 0, 8);
    add_actor("Enemy_Dekubaba", 0xB10C, 2, 12, 0, 0, 3);                         /* not in the map yet */
    add_actor("Enemy_Keese", 0xB10D, 1, 13, 0, 0, 4);                            /* another enemy: not this round's */
    pot_at(0xB10E, 14);                                                          /* a pot, listed beside them (the rule has both bits) */
    const uint64_t nomax = baba_at(0xB10F, 1, 0, 15);                            /* no pointer to the maximum cell: the current life stands */
    st(fake_find(nomax)->life + 0x1c18, 0, 8);
    baba_at(0xB110, 1, 5000, 16);                                                /* a maximum out of 1..4096: the current life stands */
    baba_at(0xB111, 1, 0, 17);                                                   /* a maximum of 0 */
    baba_at(0xB112, 1, 2, 18);                                                   /* already hurt when first listed: its base is the maximum, 2 */
    const uint64_t nobase = baba_at(0xB113, 0, 0, 19);                           /* life 0 and no maximum: no base to list it with */
    st(fake_find(nobase)->life + 0x1c18, 0, 8);
    join_settle();
    CHECK(W.n.e_listed == 6 && W.n.listed == 1);
    CoopWorldEnemyView v;
    CHECK(enemy_of(0xB101) && enemy_of(0xB102) && enemy_of(0xB10F) && enemy_of(0xB110) && enemy_of(0xB111) && enemy_of(0xB112));
    CHECK(!enemy_of(0xB103) && !enemy_of(0xB104) && !enemy_of(0xB105) && !enemy_of(0xB106) && !enemy_of(0xB107) && !enemy_of(0xB10A) && !enemy_of(0xB10B) &&
          !enemy_of(0xB10C) && !enemy_of(0xB10D) && !enemy_of(0xB113));
    CHECK(view_of(&W.world, 0xB101, &v) && v.base == 200 && view_of(&W.world, 0xB102, &v) && v.base == 100);
    CHECK(view_of(&W.world, 0xB112, &v) && v.base == 200);                       /* the maximum cell, not the life it has now */
    CHECK(view_of(&W.world, 0xB10F, &v) && v.base == 100 && view_of(&W.world, 0xB110, &v) && v.base == 100 && view_of(&W.world, 0xB111, &v) && v.base == 100);
    CHECK(logged("enemy 000000000000b10f: no maximum life readable") && logged("enemy 000000000000b110: no maximum life readable") &&
          logged("enemy 000000000000b111: no maximum life readable") && !logged("enemy 000000000000b101: no maximum life readable"));
    CHECK(logged("coop: world: lists an enemy at 1.00 0.00 0.00 (placement 000000000000b101, life 2 of 2, death flags 0x0, kept by its placement)"));   /* an idle Baba's word reads 0x0, as a pot's */
    CHECK(logged("coop: world: lists an enemy at 18.00 0.00 0.00 (placement 000000000000b112, life 1 of 2, death flags 0x0, kept by its placement)") && !logged("armed"));
    CHECK(logged("the last walk saw 11 named Dekubaba (6 listed, 2 with no placement, 2 with no life component, 1 with no death component)"));
    CHECK(logged("the last walk saw 1 named for a family (1 listed, 0 with no placement, 0 with no life component, 0 with no death component)"));
    CHECK(policy_on_state == 1 && policy_on_calls == 1);
    CHECK(ctx.x[1] == 0x11 && ctx.x[31] == 0x7000);                              /* (the registers are as they were) */
    W.trace = 0;
    puts("PASS world game side: a placed Deku Baba in the map is listed with its maximum life as its base (not a stalk, a display actor, a made one, one with no life or death component, one not in the map, or another enemy)");
}

static void bits_pick_the_kinds(void) {
    fresh();
    new_link();
    pot_at(0xF101, 1);
    const uint64_t baba = baba_at(0xF102, 2, 2, 2);
    join_settle();                                                               /* the rule has bit 1 only: breakables */
    CHECK(W.n.listed == 1 && W.n.e_listed == 0 && !enemy_of(0xF102) && !policy_on_ever && policy_on_calls == 0);
    CHECK(W.census.kind[K_BREAKABLE].named == 1 && W.census.kind[K_ENEMY].named == 0);   /* (the walk does not even look at the kind that is not shared) */
    CHECK(lift_hit(baba, 2) == 0);                                               /* the game's own: nothing held */
    step(400, &ctx);
    CHECK(W.n.hits == 0 && W.n.kill_calls == 0 && W.n.kills == 0 && W.n.died == 0);
    fresh();
    new_link();
    pot_at(0xF101, 1);
    baba_at(0xF102, 2, 2, 2);
    rule_bits = 2;                                                               /* bit 2 only: enemies */
    peer_start("TestField");
    join_settle();
    CHECK(W.n.listed == 0 && W.n.e_listed == 1 && enemy_of(0xF102) && !item_of(0xF101) && policy_on_state == 1);
    CHECK(W.census.kind[K_BREAKABLE].named == 0 && W.census.kind[K_ENEMY].named == 1);
    puts("PASS world game side: bit 1 lists the pots and crates and runs no policy, bit 2 lists the Babas and runs it, both do both");
}

static void policy_rules(void) {
    fresh();
    enemies_on(1);
    new_link();
    const uint64_t baba = baba_at(0xC001, 2, 2, 3);
    join_settle();
    FakeActor *f = fake_find(baba);
    const OotCoopLifePolicy *p = bound_policy;
    CHECK(policy_on_state && p && p->user == NULL);
    OotCoopLifeChange ch = {1, f->life, baba, f->cell, 2, 0, 0, -2, 0};
    CHECK(p->before(&ch, p->user) == 1);                                         /* a lethal request on a living life: held at 1 */
    ch.before = 1;
    CHECK(p->before(&ch, p->user) == 1);                                         /* at 1 it stays there */
    ch.before = 0;
    CHECK(p->before(&ch, p->user) == 0);                                         /* a life that is over is not held up (and never healed) */
    ch.before = 2, ch.requested = (uint32_t)-3;
    CHECK(p->before(&ch, p->user) == 1);                                         /* a request below 0 is as lethal as 0 */
    CHECK(LP.held == 3);
    ch.before = 4, ch.requested = 3;
    CHECK(p->before(&ch, p->user) == 3);                                         /* not lethal: as requested */
    ch.before = 2, ch.requested = 5;
    CHECK(p->before(&ch, p->user) == 5 && LP.held == 3);                         /* a heal is left alone: the policy never invents healing or a bigger loss */
    ch.before = 8, ch.requested = 0, ch.owner = link_actor;
    CHECK(p->before(&ch, p->user) == 0);                                         /* Link's own life component, and any other, is not in the table */
    ch.owner = 0x1234;
    CHECK(p->before(&ch, p->user) == 0 && LP.held == 3);
    /* the committed hook queues a loss on a listed enemy and nothing else */
    ch = (OotCoopLifeChange){1, f->life, baba, f->cell, 2, 0, 1, -2, 0};
    p->committed(&ch, p->user);
    CHECK(LP.losses == 1);
    ch.delta = 3;                                                                /* a heal */
    p->committed(&ch, p->user);
    ch.delta = 0;
    p->committed(&ch, p->user);
    ch.delta = -4, ch.owner = link_actor;                                        /* Link's own loss */
    p->committed(&ch, p->user);
    ch.owner = 0x1234;
    p->committed(&ch, p->user);
    CHECK(LP.losses == 1);
    step(200, &ctx);
    CHECK(W.n.hits == 1 && W.n.hits_lost == 0 && LP.path1 == 0);                 /* the one loss, counted once on the game thread */
    OotCoopLifeChange second = {1, f->life, baba, f->cell, 2, 0, 1, -1, 1};      /* a loss by the Life step's second path: queued, and counted as such */
    p->committed(&second, p->user);
    CHECK(LP.losses == 2 && LP.path1 == 1);
    step(200, &ctx);
    CHECK(W.n.hits == 2);
    CHECK(ctx.x[1] == 0x11 && ctx.x[31] == 0x7000);
    puts("PASS world game side: the Life policy holds a lethal request on a listed living Baba at 1, leaves everything else (a heal, a hit that is not lethal, a dead life, Link's own component) as requested, and queues only the losses of listed enemies");
}

static void two_players_hold(void) {
    fresh();
    enemies_on(1);
    new_link();
    W.trace = 1;
    const uint64_t baba = baba_at(0xC001, 2, 2, 3);
    peer_lists(0xC001, 2);
    join_settle();
    CoopWorldEnemyView v, pv;
    CHECK(coop_world_players(&W.world) == 2 && view_of(&W.world, 0xC001, &v) && v.pct == 140 && v.mine && v.base == 200 && !v.started);
    CHECK(policy_on_state == 1 && logged("enemy 000000000000c001: owned by member 1 (epoch 1)"));
    /* a hit of 2 on a Baba of life 2: the game wants 0, the policy holds it at 1 (the hit reaction plays), the walk counts 142 of 200 units: 58 left */
    CHECK(lift_hit(baba, 2) == 1 && life_of(baba) == 1 && LP.held == 1);
    step(200, &ctx);
    CHECK(W.n.hits == 1 && view_of(&W.world, 0xC001, &v) && v.remaining == 58 && v.started && v.pct == 140);
    CHECK(logged("coop: world: enemy 000000000000c001: a hit of 2 points counts 142 units at 140% (2 players in the area): 58 of 200 units left"));
    CHECK(life_of(baba) == 1 && W.n.died == 0 && !death_started(baba) && W.n.kill_calls == 0 && pol_hold(baba));   /* alive, in its hit reaction, still held */
    CHECK(coop_world_enemy_view(&peer, idof(0xC001), &pv) && pv.remaining == 58);               /* the other game has the total */
    CHECK(!coop_world_room_killed(&peer, idof(0xC001)));
    /* the second kills it: the sum reaches the life, the game's own life step starts the death, the kill is told once */
    CHECK(lift_hit(baba, 2) == 1);
    step(120, &ctx);
    CHECK(life_of(baba) == 0 && !pol_hold(baba));                                /* written 0: nothing is held for it any more */
    step(280, &ctx);
    CHECK(W.n.hits == 2 && W.n.died == 1 && W.n.kills == 1 && W.n.kill_calls == 1 && W.world.stats.kills_sent == 1);
    CHECK(life_of(baba) == 0 && death_started(baba));
    CHECK(logged("coop: world: enemy 000000000000c001: life written 0 (the room has 0 units left)"));
    CHECK(logged("coop: world: enemy 000000000000c001: its death started ") && logged(" ms after the write"));
    CHECK(logged("coop: world: enemy 000000000000c001: killed here: told to the room"));
    CHECK(coop_world_room_killed(&peer, idof(0xC001)));                          /* the other game's room_killed is set */
    step(2000, &ctx);
    CHECK(W.world.stats.kills_sent == 1 && W.n.kills == 1 && W.n.kill_calls == 1 && deletes == 0);   /* told once, nothing deleted */
    CHECK(logged("coop: world: enemy 000000000000c001: left the map ") && logged(" ms after the write"));
    CHECK(!view_of(&W.world, 0xC001, &v));                                       /* and it is unlisted once it has been away a while */
    CHECK(ctx.x[1] == 0x11 && ctx.x[31] == 0x7000);
    W.trace = 0;
    puts("PASS world game side: at 140% (2 players) a lethal hit on a Baba of life 2 is held at 1 and leaves 58 of 200 units; the second kills it (the game's own death), and the kill is told once");
}

static void solo_and_withered(void) {
    /* alone in the area (100%): the same hit kills it at once */
    fresh();
    enemies_on(1);
    new_link();
    member2_accepted = 0;
    const uint64_t baba = baba_at(0xC101, 2, 2, 3);
    join_settle();
    CoopWorldEnemyView v;
    CHECK(coop_world_players(&W.world) == 1 && view_of(&W.world, 0xC101, &v) && v.pct == 100);
    CHECK(lift_hit(baba, 2) == 1);                                               /* (held for the walk: the death is the game's own, a step later) */
    for (unsigned i = 0; i < 40 && !W.n.died; i++) step(8, &ctx);                /* the walk writes the 0: from that moment nothing is held for it */
    CHECK(W.n.died == 1 && !pol_hold(baba));
    step(300, &ctx);
    CHECK(W.n.died == 1 && death_started(baba) && W.n.kills == 1 && life_of(baba) == 0);
    /* a withered one (life 1) dies to the first hit, also at 140% */
    fresh();
    enemies_on(1);
    new_link();
    const uint64_t w = withered_at(0xC201, 3);
    peer_lists(0xC201, 1);
    join_settle();
    CHECK(coop_world_players(&W.world) == 2);
    CHECK(lift_hit(w, 2) == 1);
    step(300, &ctx);
    CHECK(W.n.hits == 1 && W.n.died == 1 && death_started(w) && W.n.kills == 1);
    CHECK(view_of(&W.world, 0xC201, &v) && v.killed && v.remaining == 0);
    puts("PASS world game side: alone (100%) a hit of 2 kills a Baba of life 2 at once, and a withered one (life 1) dies to the first hit also at 140%");
}

static void non_lethal_passes(void) {
    fresh();
    enemies_on(1);
    new_link();
    const uint64_t baba = baba_at(0xC11, 2, 2, 3);
    join_settle();
    CHECK(lift_hit(baba, 1) == 1 && LP.held == 0);                               /* 2 -> 1: not lethal: as the game wanted it */
    step(200, &ctx);
    CoopWorldEnemyView v;
    CHECK(W.n.hits == 1 && view_of(&W.world, 0xC11, &v) && v.remaining == 129 && life_of(baba) == 1);   /* counts 71 of 200 units */
    CHECK(W.n.lowered == 0 && W.n.e_refused == 0 && life_of(baba) == 1);        /* the cell the room would have is 2: it is never raised (and never even tried) */
    step(1000, &ctx);
    CHECK(life_of(baba) == 1 && W.n.lowered == 0 && deletes == 0);
    CHECK(lift_hit(baba, 1) == 1 && LP.held == 1);                               /* now it is lethal: held at 1 */
    step(200, &ctx);
    CHECK(view_of(&W.world, 0xC11, &v) && v.remaining == 58 && !death_started(baba) && W.n.died == 0);
    CHECK(lift_hit(baba, 1) == 1 && LP.held == 2);
    step(400, &ctx);
    CHECK(W.n.died == 1 && death_started(baba) && W.n.kills == 1);               /* the third raw hit of 1 (71 + 71 + 71 of 200) */
    puts("PASS world game side: a hit that is not lethal passes unchanged and its units count; the cell is never raised to what the room has; the third hit of 1 kills at 140%");
}

static void other_games_total(void) {
    fresh();
    enemies_on(1);
    new_link();
    W.trace = 1;
    const uint64_t a = baba_at(0xC301, 2, 2, 3), b = baba_at(0xC302, 2, 2, 4);
    peer_lists(0xC301, 2);
    peer_lists(0xC302, 2);
    join_settle();
    /* the other game hits the first for 2 (142 of 200): this game's copy has its life cell lowered to ceil(58 / 100) = 1 */
    CHECK(coop_world_enemy_hit(&peer, idof(0xC301), 2, 0, now_ms) == 58);
    step(300, &ctx);
    CHECK(life_of(a) == 1 && W.n.lowered == 1 && W.n.hits == 0 && !death_started(a));
    CHECK(logged("coop: world: enemy 000000000000c301: life written 1 (the room has 58 units left)"));
    /* a total that leaves 129 (a hit of 1): the cell is not touched; one this game's own hit has lowered further is never raised */
    CHECK(coop_world_enemy_hit(&peer, idof(0xC302), 1, 0, now_ms) == 129);
    step(300, &ctx);
    CHECK(life_of(b) == 2 && W.n.lowered == 1);
    set_life(b, 1);
    step(500, &ctx);
    CHECK(life_of(b) == 1 && W.n.lowered == 1);
    /* the other game finishes it: the sum reaches the life, this game writes 0, its own death flow runs and it tells the kill (it owns it) */
    CHECK(coop_world_enemy_hit(&peer, idof(0xC302), 2, 0, now_ms) == 0);
    step(500, &ctx);
    CHECK(life_of(b) == 0 && W.n.died == 1 && death_started(b) && W.n.kills == 1);
    CHECK(!death_started(a) && life_of(a) == 1);
    W.trace = 0;
    puts("PASS world game side: the other game's total lowers this copy's life cell to ceil(remaining / 100) and never raises it; a total that reaches the life makes this game write 0 and tell the kill");
}

static void write_rules(void) {
    fresh();
    enemies_on(0);
    new_link();
    const uint64_t baba = baba_at(0xCA01, 2, 2, 3), pot = pot_at(0xCA02, 4);
    join_settle();
    const uint32_t n = fake_find(baba)->number;
    WorldWrite w = {baba, 0xCA01, n, WRITE_LOWER, 1};
    CHECK(world_write(&ctx, &w) == 1 && life_of(baba) == 1);                     /* 2 -> 1 */
    CHECK(!world_write(&ctx, &w) && life_of(baba) == 1);                         /* not below what it is: nothing */
    w.value = 2;
    CHECK(!world_write(&ctx, &w) && life_of(baba) == 1);                         /* never raised */
    set_life(baba, 3);
    w.value = 0;
    CHECK(!world_write(&ctx, &w) && life_of(baba) == 3);                         /* 0 is the death's, not a lowering */
    w.value = 3;
    CHECK(!world_write(&ctx, &w) && life_of(baba) == 3);                         /* equal: nothing */
    w.value = 2;
    CHECK(world_write(&ctx, &w) == 1 && life_of(baba) == 2);
    w.number = n + 1;
    w.value = 1;
    CHECK(!world_write(&ctx, &w) && life_of(baba) == 2);                         /* another actor's number */
    w.number = n, w.hash = 0xCA99;
    CHECK(!world_write(&ctx, &w) && life_of(baba) == 2);                         /* another placement */
    w.hash = 0xCA01;
    dying(baba);
    CHECK(!world_write(&ctx, &w) && life_of(baba) == 2);                         /* never written to a dying one */
    /* the death: a store of 0 where no death is requested and the life has not run out (an idle Baba's word reads 0x0: no other bit is asked) */
    const uint64_t b2 = baba_at(0xCA03, 2, 2, 5), b3 = baba_at(0xCA04, 2, 2, 6), b4 = baba_at(0xCA05, 2, 2, 7);
    join_settle();
    CHECK(ld(fake_find(b2)->death + 0x20, 4) == 0 && ld(fake_find(b3)->death + 0x20, 4) == 0);
    WorldWrite d = {b2, 0xCA03, fake_find(b2)->number, WRITE_DIE, 0};
    CHECK(world_write(&ctx, &d) == 1 && life_of(b2) == 0);
    CHECK(!world_write(&ctx, &d) && life_of(b2) == 0);                           /* a life that is over */
    st(fake_find(b3)->death + 0x20, 0x2002, 4);                                  /* a stage bit and bit 13 set: still no reason to refuse */
    d.actor = b3, d.hash = 0xCA04, d.number = fake_find(b3)->number;
    CHECK(world_write(&ctx, &d) == 1 && life_of(b3) == 0);
    dying(b4);                                                                   /* a death is already requested: it dies by itself */
    d.actor = b4, d.hash = 0xCA05, d.number = fake_find(b4)->number;
    CHECK(!world_write(&ctx, &d) && life_of(b4) == 2);
    d.actor = baba, d.hash = 0xCA01, d.number = n + 1;                           /* a stale number */
    CHECK(!world_write(&ctx, &d));
    {   /* the same words as a pot's: every word but a requested death is written for a Baba too, none of those is refused */
        const uint32_t free_words[] = {0x0, 0x2000, 0x2, 0xe, 0x1000, 0x8000, 0xa00e, 0x2002, 0x1fff};
        for (unsigned i = 0; i < sizeof free_words / sizeof *free_words; i++) {
            const uint64_t q = baba_at(0xCA10 + i, 2, 2, 10.0f + (float)i);
            st(fake_find(q)->death + 0x20, free_words[i], 4);
            WorldWrite e = {q, 0xCA10 + i, fake_find(q)->number, WRITE_DIE, 0};
            CHECK(world_write(&ctx, &e) == 1 && life_of(q) == 0);
            if (life_of(q) != 0) fprintf(stderr, "   (a Baba's word 0x%x)\n", free_words[i]);
        }
        const uint32_t requested[] = {0x4000, 0x4002, 0x6000, 0xffff, 0x400e};
        for (unsigned i = 0; i < sizeof requested / sizeof *requested; i++) {
            const uint64_t q = baba_at(0xCA20 + i, 2, 2, 30.0f + (float)i);
            st(fake_find(q)->death + 0x20, requested[i], 4);
            WorldWrite e = {q, 0xCA20 + i, fake_find(q)->number, WRITE_DIE, 0};
            CHECK(world_write(&ctx, &e) == 0 && life_of(q) == 2);
        }
    }
    /* each mode on the kind it is for: a pot is no Baba, a Baba is no pot */
    set_life(pot, 3);
    WorldWrite k = {pot, 0xCA02, fake_find(pot)->number, WRITE_LOWER, 2};
    CHECK(!world_write(&ctx, &k) && life_of(pot) == 3);
    k.mode = WRITE_DIE;
    CHECK(!world_write(&ctx, &k) && life_of(pot) == 3);
    k.mode = WRITE_LIFE;
    const uint64_t b5 = baba_at(0xCA06, 2, 2, 8);
    join_settle();
    k = (WorldWrite){b5, 0xCA06, fake_find(b5)->number, WRITE_LIFE, 0};
    CHECK(!world_write(&ctx, &k) && life_of(b5) == 2);
    k.mode = WRITE_DELETE;                                                       /* the delete fallback is for both */
    CHECK(world_write(&ctx, &k) == 1 && deletes == 1 && deleted_actor[0] == b5);
    const uint64_t b6 = baba_at(0xCA07, 2, 2, 9);
    join_settle();
    k = (WorldWrite){b6, 0xCA07, fake_find(b6)->number, 7, 0};                   /* a mode nobody knows, on a Baba that would take a store */
    CHECK(!world_write(&ctx, &k) && life_of(b6) == 2);
    puts("PASS world game side: the lowering never raises, never writes 0 or to a dying one; the death write is gated by a death already requested (bit 14) or a life that ran out and by no other bit of the word; each mode is for its own kind; a stale actor is refused");
}

static void copy_dies_alone(void) {
    /* the other game owns the Baba; this game's copy dies for a reason the owner does not share (a burn): the kill is refused, logged, and nothing else happens */
    fresh();
    enemies_on(0);
    new_link();
    W.trace = 1;
    peer_lists(0xC401, 2);
    step(2500, &ctx);                                                            /* the other game lists it alone and takes it */
    CoopWorldEnemyView v, pv;
    CHECK(coop_world_enemy_view(&peer, idof(0xC401), &pv) && pv.mine);
    const uint64_t baba = baba_at(0xC401, 2, 2, 3);
    step(1000, &ctx);
    CHECK(view_of(&W.world, 0xC401, &v) && v.owner == 2 && !v.mine);
    CHECK(logged("enemy 000000000000c401: owned by member 2 (epoch 1)"));
    dying(baba);                                                                 /* its death flow starts and its life is untouched */
    step(400, &ctx);
    CHECK(W.world.stats.kills_refused == 1 && W.n.kills_refused == 1 && W.n.kills == 0 && W.n.kill_calls == 1);
    CHECK(logged("coop: world: enemy 000000000000c401: kill refused (not the owner, totals short)"));
    CHECK(!coop_world_room_killed(&peer, idof(0xC401)) && W.n.died == 0 && W.n.lowered == 0 && deletes == 0 && life_of(baba) == 2);
    step(2000, &ctx);
    CHECK(W.world.stats.kills_refused == 1 && W.n.kill_calls == 1 && !coop_world_room_killed(&peer, idof(0xC401)));   /* said once */
    W.trace = 0;
    puts("PASS world game side: a copy whose death the owner does not share is refused once, logged, and nothing else happens");
}

static void room_kills_the_copy(void) {
    fresh();
    enemies_on(0);
    new_link();
    W.trace = 1;
    peer_lists(0xC501, 2);
    step(2500, &ctx);
    const uint64_t baba = baba_at(0xC501, 2, 2, 3);
    step(1000, &ctx);
    CoopWorldEnemyView v;
    CHECK(view_of(&W.world, 0xC501, &v) && v.owner == 2 && !death_started(baba));
    CHECK(coop_world_enemy_kill(&peer, idof(0xC501), now_ms) == 1);              /* the owner's game killed it */
    step(500, &ctx);
    CHECK(coop_world_room_killed(&W.world, idof(0xC501)) && life_of(baba) == 0 && death_started(baba) && W.n.died == 1);
    CHECK(logged("coop: world: enemy 000000000000c501: the room killed it: its life is written 0"));
    step(2000, &ctx);
    CHECK(W.n.kill_calls == 0 && W.n.kills == 0 && W.world.stats.kills_sent == 0 && W.world.stats.kills_refused == 0);   /* this game's death flow is no kill to tell */
    CHECK(deletes == 0 && !logged("killed here"));
    W.trace = 0;
    puts("PASS world game side: a kill the room made is carried out on the copy as its own death flow, which is not told back");
}

static void delete_fallback_enemy(void) {
    /* a Baba whose death does not start after the write is removed 1.5 s later, and the kill (the sum reached its life) is told first */
    fresh();
    enemies_on(1);
    new_link();
    member2_accepted = 0;
    W.trace = 1;
    const uint64_t baba = baba_at(0xCB01, 2, 2, 3);
    fake_find(baba)->deaf = 1;
    join_settle();
    CHECK(lift_hit(baba, 2) == 1);
    step(1000, &ctx);
    CHECK(life_of(baba) == 0 && deletes == 0 && W.n.died == 1 && !death_started(baba));
    step(1000, &ctx);
    CHECK(deletes == 1 && deleted_actor[0] == baba && W.n.e_deleted == 1 && W.n.kills == 1);
    CHECK(logged("coop: world: enemy 000000000000cb01: did not start to die: removed"));
    step(1000, &ctx);
    CHECK(deletes == 1 && W.n.kills == 1);
    /* a Baba whose life already reads 0 and whose death never starts has nothing to write: refused once, and removed all the same */
    fresh();
    enemies_on(1);
    new_link();
    member2_accepted = 0;
    const uint64_t b = baba_at(0xCB02, 2, 2, 3);
    fake_find(b)->deaf = 1;
    join_settle();
    CHECK(lift_hit(b, 2) == 1);                                                  /* held at 1: the walk is about to write the 0 */
    set_life(b, 0);                                                              /* (the game's own step took the rest by a path the policy does not hold) */
    step(1000, &ctx);
    CHECK(life_of(b) == 0 && deletes == 0 && W.n.e_refused == 1 && W.n.died == 0);
    step(1000, &ctx);
    CHECK(deletes == 1 && deleted_actor[0] == b && life_of(b) == 0 && W.n.e_refused == 1);
    W.trace = 0;
    puts("PASS world game side: a Baba that does not start to die after the write, or whose life already reads 0, is removed with the game's delete 1.5 s after the first try");
}

static void hand_over(void) {
    /* the other game owns three Babas and its Link is far from them; this game's Link is near: after 3 s nearer (and 5 s since the owner changed) this game asks and gets them */
    fresh();
    enemies_on(0);
    new_link();
    W.trace = 1;
    for (unsigned i = 0; i < 3; i++) peer_lists(0xC601 + i, 2);
    step(2500, &ctx);
    for (unsigned i = 0; i < 3; i++) baba_at(0xC601 + i, 2, 2, 3.0f + (float)i);
    body_have[2] = 1, body_pose[2].flags = COOP_POS_IN_WORLD, body_pose[2].pos[0] = 60, body_age = 100;
    snprintf(body_pose[2].area, sizeof body_pose[2].area, "TestField");
    step(2000, &ctx);
    CoopWorldEnemyView v;
    CHECK(view_of(&W.world, 0xC601, &v) && v.owner == 2);
    step(10000, &ctx);
    CHECK(W.world.owner.stats.asks == 3 && W.world.stats.handovers_taken == 3);
    CHECK(view_of(&W.world, 0xC601, &v) && v.mine && view_of(&W.world, 0xC603, &v) && v.mine);
    CHECK(logged("coop: world: enemy 000000000000c601: owned by member 1 (epoch 2)"));
    CHECK(snapshot_calls > 0 && snapshot_calls <= W.n.walks);                    /* the owner's body is read once a walk, not once an enemy */
    W.trace = 0;
    /* the owner's body is not known, is in another map, is stale, sends nothing or is not in a world: no ask */
    for (unsigned k = 0; k < 5; k++) {
        fresh();
        enemies_on(0);
        new_link();
        peer_lists(0xC611, 2);
        step(2500, &ctx);
        baba_at(0xC611, 2, 2, 3);
        body_have[2] = k != 0, body_pose[2].flags = (k == 4 ? 0 : COOP_POS_IN_WORLD) | (k == 3 ? COOP_POS_SLOW : 0), body_pose[2].pos[0] = 60, body_age = k == 2 ? 3000 : 100;
        snprintf(body_pose[2].area, sizeof body_pose[2].area, "%s", k == 1 ? "OtherField" : "TestField");
        step(14000, &ctx);
        CHECK(view_of(&W.world, 0xC611, &v) && v.owner == 2 && W.world.owner.stats.asks == 0);
    }
    /* the owner's Link is nearer than this one: no ask either */
    fresh();
    enemies_on(0);
    new_link();
    peer_lists(0xC611, 2);
    step(2500, &ctx);
    baba_at(0xC611, 2, 2, 3);
    body_have[2] = 1, body_pose[2].flags = COOP_POS_IN_WORLD, body_pose[2].pos[0] = 4, body_age = 100;
    snprintf(body_pose[2].area, sizeof body_pose[2].area, "TestField");
    step(14000, &ctx);
    CHECK(W.world.owner.stats.asks == 0);
    puts("PASS world game side: the walk tells the owner election how far this Link and the owner's body are from each copy (the owner's body from the players layer, only when it is current, in this map and at the full rate); a nearer player is handed the enemies");
}

static void copy_kills_by_totals(void) {
    /* the other game owns the Baba; this game's own hits on its copy are held at 1 (a copy never ends a life the owner has not) until the sum reaches the life:
       then this game writes 0, its own death flow runs, and the kill is accepted (the totals reach the life) and reaches the owner */
    fresh();
    enemies_on(1);
    new_link();
    W.trace = 1;
    peer_lists(0xCE01, 2);
    step(2500, &ctx);
    const uint64_t baba = baba_at(0xCE01, 2, 2, 3);
    step(1000, &ctx);
    CoopWorldEnemyView v, pv;
    CHECK(view_of(&W.world, 0xCE01, &v) && v.owner == 2 && !v.mine && v.pct == 140);
    CHECK(lift_hit(baba, 2) == 1);                                               /* held at 1 */
    step(300, &ctx);
    CHECK(W.n.hits == 1 && life_of(baba) == 1 && !death_started(baba) && coop_world_enemy_view(&peer, idof(0xCE01), &pv) && pv.remaining == 58);
    CHECK(lift_hit(baba, 2) == 1);
    step(500, &ctx);
    CHECK(W.n.died == 1 && death_started(baba) && W.n.kills == 1 && W.n.kills_refused == 0 && W.world.stats.kills_sent == 1);
    CHECK(coop_world_room_killed(&peer, idof(0xCE01)));                          /* the owner's game has the kill: the totals reach the life */
    CHECK(logged("coop: world: enemy 000000000000ce01: killed here: told to the room"));
    W.trace = 0;
    puts("PASS world game side: a copy whose own hits reach the life with the sum is held at 1 until then, dies its own way and tells a kill the owner accepts");
}

static void handed_to_the_other_game(void) {
    /* this game owns the Baba; the other game's Link chases it, asks and is handed it: the answer is the layer's, the line is the owner's change */
    fresh();
    enemies_on(0);
    new_link();
    W.trace = 1;
    baba_at(0xCC01, 2, 2, 3);
    peer_lists(0xCC01, 2);
    step(3000, &ctx);
    CoopWorldEnemyView v;
    CHECK(view_of(&W.world, 0xCC01, &v) && v.mine);
    for (unsigned t = 0; t < 12000; t += 8) {
        step(8, &ctx);
        coop_world_enemy_hint(&peer, idof(0xCC01), 3.0f, 60.0f, now_ms);
    }
    CHECK(W.world.stats.handovers_given == 1 && view_of(&W.world, 0xCC01, &v) && v.owner == 2 && !v.mine);
    CHECK(logged("coop: world: enemy 000000000000cc01: owned by member 2 (epoch 2)") && !logged("owned by member 2 (epoch 1)"));   /* (the ask is no change) */
    W.trace = 0;
    puts("PASS world game side: when the other game asks for a Baba this game owns and is handed it, the owner's change is logged once (the ask is not)");
}

static void respawn(void) {
    /* the game puts a new Baba on the placement of one that died: it is the next life, listed, held and killed again */
    fresh();
    enemies_on(1);
    new_link();
    member2_accepted = 0;
    const uint64_t first = baba_at(0xCD01, 2, 2, 3);
    join_settle();
    CHECK(lift_hit(first, 2) == 1);
    step(2000, &ctx);                                                            /* it dies, leaves the map and is unlisted */
    CoopWorldEnemyView v;
    CHECK(W.n.died == 1 && W.n.kills == 1 && W.world.stats.kills_sent == 1 && !view_of(&W.world, 0xCD01, &v));
    const uint64_t again = baba_at(0xCD01, 2, 2, 3);                             /* a new actor on the same placement */
    step(500, &ctx);
    CHECK(W.n.e_listed == 2 && view_of(&W.world, 0xCD01, &v) && !v.killed && !v.started && v.remaining == 200 && pol_hold(again));
    CHECK(lift_hit(again, 2) == 1);                                              /* held at 1 again, and the new life ends the same way */
    step(400, &ctx);
    CHECK(W.n.died == 2 && W.n.kills == 2 && W.world.stats.kills_sent == 2 && death_started(again));
    puts("PASS world game side: a new Baba on a placement whose Baba died is the next life: listed, held, counted and killed again");
}

static void forty_enemies(void) {
    fresh();
    enemies_on(1);
    new_link();
    uint64_t b[40];
    for (unsigned i = 0; i < 40; i++) b[i] = baba_at(0xD000 + i, 2, 2, 0.5f * (float)i);
    join_settle();
    CHECK(W.n.e_listed == 40 && W.full == 0);
    for (unsigned i = 0; i < 40; i++) CHECK(lift_hit(b[i], 2) == 1);
    CHECK(LP.held == 40);
    step(400, &ctx);
    CoopWorldEnemyView v;
    CHECK(W.n.hits == 40 && W.n.died == 0 && W.n.kills == 0);
    for (unsigned i = 0; i < 40; i++) CHECK(view_of(&W.world, 0xD000 + i, &v) && v.remaining == 58 && life_of(b[i]) == 1);
    puts("PASS world game side: 40 enemies are tracked, held and counted");
}

static void sharing_ends(void) {
    fresh();
    enemies_on(1);
    new_link();
    const uint64_t baba = baba_at(0xE101, 2, 2, 3);
    join_settle();
    CHECK(policy_on_state == 1 && pol_hold(baba) && enemy_of(0xE101));
    rule_bits = 1;                                                               /* the room's rule loses the enemies bit */
    step(300, &ctx);
    CHECK(policy_on_state == 0 && !pol_hold(baba) && !enemy_of(0xE101) && !coop_world_on(&W.world, COOP_WORLD_ENEMIES));
    CHECK(lift_hit(baba, 2) == 0);                                               /* the game's own: nothing is held any more */
    fresh();
    enemies_on(1);
    new_link();
    const uint64_t b2 = baba_at(0xE102, 2, 2, 3);
    join_settle();
    CHECK(policy_on_state == 1 && pol_hold(b2));
    hos_oot_coop_world_tick(0);                                                  /* the game is not played: the layer stops and forgets */
    CHECK(policy_on_state == 0 && !pol_hold(b2) && !enemy_of(0xE102));
    fresh();
    enemies_on(1);
    new_link();
    const uint64_t b3 = baba_at(0xE103, 2, 2, 3);
    join_settle();
    member2_accepted = 0;
    offer_accepted = 0;                                                          /* the room waits for its acceptance (a member arrived): nothing is held meanwhile */
    step(500, &ctx);
    CHECK(policy_on_state == 0 && !pol_hold(b3));
    puts("PASS world game side: when enemies stop being shared (the rule's bit gone, the game not played, the room waiting) the policy is off and the table empty");
}

static void consent_and_off_enemies(void) {
    struct { const char *what; int *flag; int off; } cases[] = {
        {"not playing", &playing, 0}, {"a temporary copy", &temporary, 1}, {"the room not accepted", &offer_accepted, 0}};
    for (unsigned i = 0; i < 3; i++) {
        fresh();
        enemies_on(1);
        new_link();
        baba_at(0xC801, 2, 2, 3);
        *cases[i].flag = cases[i].off;
        reads = stores = snapshot_calls = 0;
        step(1000, &ctx);
        CHECK(W.n.walks == 0 && stores == 0 && !W.world.running && !policy_on_ever && policy_on_calls == 0 && W.n.e_listed == 0 && snapshot_calls == 0);
        if (i == 0) CHECK(reads == 0);
        if (W.n.walks || policy_on_ever) fprintf(stderr, "   (%s)\n", cases[i].what);
        *cases[i].flag = !cases[i].off;
    }
    fresh();
    enemies_on(1);
    new_link();
    baba_at(0xC801, 2, 2, 3);
    rule_bits = 0;                                                               /* the rule is off */
    step(1000, &ctx);
    CHECK(W.n.walks == 0 && !policy_on_ever && W.n.e_listed == 0);
    rule_bits = 0xffff;                                                          /* the rule is absent */
    step(500, &ctx);
    CHECK(W.n.walks == 0 && !policy_on_ever && W.n.e_listed == 0);
    rule_bits = 4;                                                               /* a kind this build does not act on */
    step(500, &ctx);
    CHECK(W.n.walks == 0 && !policy_on_ever && W.n.e_listed == 0);
    rule_bits = 3, W.share = 0, stores = 0;                                      /* this game opted out */
    step(500, &ctx);
    CHECK(W.n.walks == 0 && !policy_on_ever && W.n.e_listed == 0 && stores == 0);
    W.share = 1;
    rule_bits = 1;                                                               /* only breakables are signed: Babas are not listed, the policy never runs */
    step(500, &ctx);
    CHECK(W.n.walks > 0 && W.n.e_listed == 0 && !policy_on_ever && snapshot_calls == 0);
    puts("PASS world game side: not playing, a temporary copy, an unaccepted room, the rule off or absent, a kind not acted on, the opt-out, a room that shares only the pots: no Baba listed, no policy, no write");
}

static void ring_is_bounded(void) {
    fresh();
    enemies_on(1);
    new_link();
    const uint64_t baba = baba_at(0xC701, 2, 2, 3);
    join_settle();
    FakeActor *f = fake_find(baba);
    OotCoopLifeChange loss = {1, f->life, baba, f->cell, 2, 0, 1, -1, 0};
    for (unsigned i = 0; i < 2 * RING; i++) bound_policy->committed(&loss, NULL);
    CHECK(LP.losses == 2 * RING && LP.lost == RING);                             /* a full ring drops (and counts) what it cannot keep */
    step(200, &ctx);
    CHECK(W.n.hits == RING && W.n.hits_lost == RING && LP.lost == 0);
    puts("PASS world game side: a full queue of hits drops and counts the rest; every kept hit is counted once");
}

#ifndef _WIN32
#include <pthread.h>
static unsigned hammer_done, hammer_bad;
static void *hammer(void *arg) {
    const uint64_t actor = 0x5000 + (uintptr_t)arg;
    OotCoopLifeChange ch = {1, 0, actor, 0, 3, 0, 1, -1, 0};
    for (unsigned i = 0; i < 20000; i++) {
        const uint32_t r = bound_policy->before(&ch, NULL);
        if (r != 0 && r != 1) __atomic_fetch_add(&hammer_bad, 1, __ATOMIC_RELAXED);
        bound_policy->committed(&ch, NULL);
    }
    __atomic_fetch_add(&hammer_done, 1, __ATOMIC_RELEASE);
    return NULL;
}
static void policy_threads(void) {
    /* four guest worker threads at the policy while the game thread flips what is held and drains the queue: every loss is taken once or counted lost */
    fresh();
    hammer_done = hammer_bad = 0;
    for (unsigned k = 0; k < 4; k++) pol_set(0x5000 + k, 1);
    pthread_t t[4];
    for (unsigned k = 0; k < 4; k++) pthread_create(&t[k], NULL, hammer, (void *)(uintptr_t)k);
    uint64_t taken = 0;
    HitSlot h;
    for (unsigned spin = 0; __atomic_load_n(&hammer_done, __ATOMIC_ACQUIRE) < 4; spin++) {
        for (unsigned k = 0; k < 4; k++) pol_set(0x5000 + k, (spin + k) & 1);
        while (ring_take(&h)) {
            taken++;
            CHECK(h.points == 1 && h.actor >= 0x5000 && h.actor < 0x5004);
        }
    }
    for (unsigned k = 0; k < 4; k++) pthread_join(t[k], NULL);
    while (ring_take(&h)) taken++;
    CHECK(hammer_bad == 0 && taken + LP.lost == 80000 && LP.losses == 80000 && LP.asked == 80000);
    puts("PASS world game side: four threads at the Life policy while the walk flips and drains it: every loss is taken once or counted lost");
}
#endif
/* the components of a breakable's shape: a Destruction and a Drop beside the Death and Life it has, and no Target */
static void make_shaped(uint64_t actor) {
    const uint64_t parts = rd64(NULL, actor + 0x270);
    st(parts + 0xf0, 1, 8), st(parts + 0x1c8, 1, 8);
}

static void registry_census(void) {
    fresh();
    W.trace = 1;
    link_actor = add_actor("Player_Link", ~0ULL, 1, 0, 0, 0, 4);                 /* Link is in the registry: the proof that the walk reads it */
    add_actor("CoopPuppet_Member2", ~0ULL, 1, 20, 0, 0, 4);                      /* the other player's body */
    const uint64_t shaped_pot = pot_at(0xA101, 1);
    add_actor("Obj_BrokenBox_A_01", 0xA102, 1, 2, 0, 0, 4);
    pot_at(0xA103, 3);
    add_actor("Obj_Pot_A_02", 0xA104, 1, 4, 0, 0, 3);                            /* family-named, in state 3 */
    add_actor("Obj_Pot_A_03", 0xA105, 1, 5, 0, 0, 5);                            /* ... in state 5 */
    add_actor("Obj_Pot_A_04", 0xA106, 1, 6, 0, 0, 9);                            /* ... in state 9 */
    add_actor("Obj_Grass", ~0ULL, 1, 7, 0, 0, 1);                                /* not live (state 1) */
    add_actor("Obj_Grass", ~0ULL, 1, 8, 0, 0, 2);                                /* the same name again, state 2 */
    const uint64_t box = add_actor("Obj_Secret_Box", ~0ULL, 1, 9, 0, 0, 4);      /* a breakable's shape under a name nobody listed */
    const uint64_t odd = add_actor("Obj_Odd", ~0ULL, 1, 10, 0, 0, 4);
    st(odd + 0x260, gtext("\x01\x02"), 8);                                       /* a name that is not text */
    make_shaped(shaped_pot), make_shaped(box);
    const uint64_t keese = add_actor("Enemy_Keese", ~0ULL, 1, 11, 0, 0, 4);      /* every component of a breakable's shape, and a Target: an enemy */
    make_shaped(keese);
    st(rd64(NULL, keese + 0x270) + 0x418, 1, 8);
    add_actor("Obj_Pot_A_01_Respawn", 0xA107, 1, 30, 0, 0, 4);                   /* family-named, but a kind this build does not share: the census counts it all the same */
    const uint64_t hidden = add_actor("Obj_Hidden_Thing", ~0ULL, 1, 40, 0, 0, 9);   /* a breakable's shape in a state the census does not look at */
    make_shaped(hidden);
    const uint64_t bad = add_actor("Obj_Bad", ~0ULL, 1, 0, 0, 0, 4);
    st(fake_find(bad)->entry + 40, 0x1234, 8);                                   /* an entry whose actor is outside the game's memory */
    step(200, &ctx);
    CHECK(logged("coop: world: census in TestField: locked 1, nodes 16 (depth 0), entries 16 (bounded 0), unreadable 1, states 0-1:1 2:1 3:1 4:9 5:1 6:0 7+:2, "
                 "printable 14, Link seen 1 (state 4), puppets 1, family-named by state 3:1 4:4 5:1 6:0 (any state 7), shaped 2 (other-named 1)"));
    CHECK(logged("coop: world: census names 1-8: Player_Link x1 s4, CoopPuppet_Member2 x1 s4, Obj_Pot_A_01 x2 s4, Obj_BrokenBox_A_01 x1 s4, Obj_Pot_A_02 x1 s3, "
                 "Obj_Pot_A_03 x1 s5, Obj_Pot_A_04 x1 s9, Obj_Grass x2 s1"));
    CHECK(logged("coop: world: census names 9-12: Obj_Secret_Box x1 s4, Enemy_Keese x1 s4, Obj_Pot_A_01_Respawn x1 s4, Obj_Hidden_Thing x1 s9") && !logged("Obj_Odd"));
    CHECK(logged("coop: world: census shaped like a breakable and not family-named (1): Obj_Secret_Box"));
    CHECK(logged("coop: world: nearest to Link: Player_Link s4 0.00 m; Obj_Pot_A_01 s4 1.00 m; Obj_BrokenBox_A_01 s4 2.00 m; Obj_Pot_A_01 s4 3.00 m; "
                 "Obj_Pot_A_02 s3 4.00 m; Obj_Pot_A_03 s5 5.00 m"));
    CHECK(logged("coop: world: nearest to Link: Obj_Pot_A_04 s9 6.00 m; Obj_Grass s2 8.00 m; Obj_Secret_Box s4 9.00 m; (no text) s4 10.00 m; Enemy_Keese s4 11.00 m; "
                 "CoopPuppet_Member2 s4 20.00 m"));
    CHECK(line_has("coop: world: breakables listed 3, ", "the last walk visited 16 registry entries; the last census in TestField: 16 entries, 9 in state 4, 7 family-named (4 in state 4), 2 shaped like a breakable, Link seen 1"));
    CHECK(longest_line("coop: world: census") < 400 && longest_line("coop: world: nearest") < 400);
    CHECK(W.n.listed == 3 && W.census.kind[K_BREAKABLE].named == 3);            /* what the walk lists is what it was: the pots in state 4 (the census decides nothing) */
    /* once for each area, then every 10 s: not every walk */
    log_clear();
    step(9000, &ctx);
    CHECK(!logged("coop: world: census in"));
    step(1500, &ctx);
    CHECK(logged_count("coop: world: census in TestField:") == 1);
    log_clear();
    snprintf(map_name, sizeof map_name, "OtherField");                           /* another area: a census at its first walk, not after 10 s */
    step(300, &ctx);
    CHECK(logged("coop: world: census in OtherField: locked 1, nodes 16") && logged_count("coop: world: census in") == 1);
    /* the small reads the walk is made of */
    char buf[64];
    CHECK(actor_state(&ctx, actors[0].actor) == 4 && actor_state(&ctx, actors[8].actor) == 1);
    CHECK(!strcmp(actor_name(&ctx, actors[0].actor, buf, sizeof buf), "Player_Link") && !actor_name(&ctx, odd, buf, sizeof buf)[0]);
    CHECK(entry_actor(&ctx, actors[0].entry) == actors[0].actor && entry_next(&ctx, actors[0].entry) == 0 && node_entry(actors[0].entry + 8) == actors[0].entry);
    CHECK(tree_root(&ctx, the_sys) == actors[0].entry + 8 && node_left(&ctx, actors[0].entry + 8) == actors[1].entry + 8 && node_right(&ctx, actors[0].entry + 8) == 0);
    /* the registry reads nothing at all (the actor system's pointer is 0): the census says so, in numbers */
    st(0x84eb0d90ull, 0, 8);
    W.reg_ms = 0;
    log_clear();
    step(200, &ctx);
    CHECK(logged("coop: world: census in OtherField: locked 0, nodes 0 (depth 0), entries 0 (bounded 0), unreadable 0, states 0-1:0 2:0 3:0 4:0 5:0 6:0 7+:0, "
                 "printable 0, Link seen 0 (state 0)") && W.census.visited == 0);
    st(0x84eb0d90ull, the_sys, 8);
    /* Link is not in the registry: the census says that too; with HOS_COOP_TRACE off there is no census at all */
    link_actor = galloc(0x400);
    W.reg_ms = 0;
    log_clear();
    step(200, &ctx);
    CHECK(logged("Link seen 0 (state 0)") && W.reg.entries == 16);
    W.trace = 0, W.reg_ms = 0;
    memset(&W.reg, 0, sizeof W.reg);
    log_clear();
    step(300, &ctx);
    CHECK(W.reg.entries == 0 && !logged("coop: world: census") && W.census.visited == 16);   /* (the cheap count of a walk stays) */
    puts("PASS world game side: a census walk counts the registry step by step (entries, nodes, unreadable, states, printable names, Link, puppets, family-named by state, shaped, nearest), once for each area and then every 10 s, and only with the trace on");
}

static void census_tables(void) {
    fresh();
    W.trace = 1;
    link_actor = add_actor("Player_Link", ~0ULL, 1, 0, 0, 0, 4);
    char name[80];
    for (unsigned i = 0; i < 30; i++) {                                          /* 30 distinct long names, the far ones first: only 24 names and the 12 nearest are kept */
        snprintf(name, sizeof name, "Id%02u_Enemy_Dekubaba_Withered_DekuStickDrop", i);
        add_actor(name, ~0ULL, 1, (float)(30 - i), 0, 0, 4);
    }
    for (unsigned i = 30; i < 33; i++) {                                         /* three far ones last: a full table turns them away */
        snprintf(name, sizeof name, "Id%02u_Enemy_Dekubaba_Withered_DekuStickDrop", i);
        add_actor(name, ~0ULL, 1, (float)(10 + i), 0, 0, 4);
    }
    step(200, &ctx);
    CHECK(logged("coop: world: census names 1-8: Player_Link x1 s4, Id00_Enemy_Dekubaba_Withered_De x1 s4, Id01_Enemy_Dekubaba_Withered_De x1 s4"));   /* (31 characters of each name) */
    CHECK(logged("coop: world: census names 17-24: ") && !logged("census names 25") && logged_count("coop: world: census names") == 3);
    CHECK(logged("coop: world: nearest to Link: Player_Link s4 0.00 m; Id29_Enemy_Dekubaba_Withered_De s4 1.00 m; Id28_Enemy_Dekubaba_Withered_De s4 2.00 m;"));
    CHECK(logged("Id19_Enemy_Dekubaba_Withered_De s4 11.00 m") && !logged("12.00 m") && !logged("Id18_Enemy_Dekubaba_Withered_De s4"));   /* the 12 nearest: Link and the 11 next */
    CHECK(logged("census in TestField: locked 1, nodes 34 (depth 0), entries 34 (bounded 0), unreadable 0") && !logged("Id30_Enemy_Dekubaba_Withered_De s4 40.00 m"));
    CHECK(longest_line("coop: world: census") < 400 && longest_line("coop: world: nearest") < 400);
    CHECK(longest_line("coop: world: census names") > 300);                      /* (the lines are full: the limit is real) */
    puts("PASS world game side: the census keeps 24 distinct names and the 12 nearest to Link, 31 characters of each name, every line under 400 characters");
}

static void census_beyond_the_cap(void) {
    /* the census goes on to the end of the registry when the walk has all the breakables it can keep (ITEMS): Link is the last entry */
    fresh();
    W.trace = 1;
    for (unsigned i = 0; i < ITEMS + 3; i++) pot_at(0x6000 + i, 0.5f * (float)i);
    link_actor = add_actor("Player_Link", ~0ULL, 1, 0, 0, 0, 4);
    step(200, &ctx);
    CHECK(W.n.listed == ITEMS && logged("entries 196 (bounded 0)") && logged("Link seen 1 (state 4)") && W.census.visited == ITEMS);   /* (an ordinary walk stops when it has all it can keep) */
    puts("PASS world game side: the census goes on to the end of the registry when the walk has all the breakables it can keep (Link, the last entry, is seen)");
}

static void census_depth(void) {
    /* a tree with right branches: the walk goes down the left and comes back for the right, and the census says how deep it went */
    fresh();
    W.trace = 1;
    link_actor = add_actor("Player_Link", ~0ULL, 1, 0, 0, 0, 4);
    add_actor("Obj_A", ~0ULL, 1, 1, 0, 0, 4);
    add_actor("Obj_B", ~0ULL, 1, 2, 0, 0, 4);
    add_actor("Obj_C", ~0ULL, 1, 3, 0, 0, 4);
    const uint64_t n0 = actors[0].entry + E_NODE, n1 = actors[1].entry + E_NODE, n2 = actors[2].entry + E_NODE;
    st(n0, n1, 8), st(n0 + 8, n2, 8);                                            /* n0: left n1, right n2 */
    st(n1, 0, 8), st(n1 + 8, 0, 8);
    st(n2, 0, 8), st(n2 + 8, 0, 8);
    st(actors[2].entry + E_NEXT, actors[3].entry, 8);                            /* n2's entry is followed by another of the same key (the entry chain) */
    st(actors[3].entry + E_NEXT, 0, 8);
    step(200, &ctx);
    CHECK(logged("nodes 3 (depth 1), entries 4 (bounded 0)") && logged("Link seen 1 (state 4)"));
    puts("PASS world game side: the census counts the tree's nodes and how deep the walk went when the tree has right branches");
}

/* ---- Queen Gohma, looked at: the observation build of round 3. With the trace on, the walk says what her actor shows (state, place, distance to Link, placement hash,
   Life cell and its maximum, death word, brain verb), once when it first meets her and then when one of those changes (at most once a second); it lists, shares, sends and writes nothing */

#define BOSS "Enemy_DungeonBoss_Gohma"
/* A boss as the real game builds it: a Life component with its maximum cell, a death word, and the BSA component (parts + 0x188) whose brain verb is at +0x28. */
static uint64_t add_boss(const char *file, uint64_t hash, int32_t life, int32_t max, uint32_t state, float x, float y, float z, uint32_t verb) {
    const uint64_t a = add_actor(file, hash, life, x, y, z, state);
    FakeActor *f = fake_find(a);
    f->maxcell = galloc(16);
    st(f->life + 0x1c18, f->maxcell, 8), st(f->maxcell + 8, (uint64_t)(uint32_t)max, 4);
    const uint64_t bsa = galloc(0x100);
    st(rd64(NULL, a + 0x270) + 0x188, bsa, 8), st(bsa + 0x28, verb, 4);
    return a;
}
static void boss_verb(uint64_t actor, uint32_t verb) { st(rd64(NULL, rd64(NULL, actor + 0x270) + 0x188) + 0x28, verb, 4); }
static void boss_death(uint64_t actor, uint32_t flags) { st(fake_find(actor)->death + 0x20, flags, 4); }
static void boss_state(uint64_t actor, uint32_t state) { st(actor + 0x2c, state, 4); }
static void boss_max(uint64_t actor, int32_t max) { st(fake_find(actor)->maxcell + 8, (uint64_t)(uint32_t)max, 4); }
static void boss_part(uint64_t actor, unsigned offset, uint64_t value) { st(rd64(NULL, actor + 0x270) + offset, value, 8); }   /* a component pointer of the actor's parts */
static unsigned boss_lines(void) { return logged_count("coop: world: boss "); }
/* the hold's room: a world that runs with rule 48 = 2 (enemies), the trace on, Link in the registry at 0 0 0 */
static void boss_world(void) {
    fresh();
    W.trace = 1;
    rule_bits = 2;
    peer_start("TestField");
    link_actor = add_actor("Player_Link", ~0ULL, 1, 0, 0, 0, 4);
}

static void boss_first_sight_and_changes(void) {
    boss_world();
    const uint64_t g = add_boss(BOSS, 0xE1E1, 21, 21, 4, 6, 8, 0, 0x7);
    stores = 0;
    step(300, &ctx);
    CHECK(logged("coop: world: boss Enemy_DungeonBoss_Gohma: first seen: state 4, at 6.00 8.00 0.00 (10.00 m from Link), placement 000000000000e1e1, life 21 of 21, "
                 "death flags 0x0, brain verb 0x7") && boss_lines() == 1);
    step(3000, &ctx);
    CHECK(boss_lines() == 1 && W.n.walks > 20);                                  /* said once, not at every walk */
    CHECK(W.n.e_listed == 0 && W.n.listed == 0 && !logged("lists an enemy") && !logged("lists a breakable") && !enemy_of(0xE1E1) && !pol_known(g));   /* a boss is looked at, not listed */
    CHECK(stores == 0 && deletes == 0 && W.n.died == 0 && W.n.lowered == 0 && W.n.kill_calls == 0 && W.n.applied == 0 && W.n.hits == 0);   /* and nothing is written */
    stf(link_actor + 0x31c, 3.0f);                                               /* Link moves: the distance is not a change */
    step(1500, &ctx);
    CHECK(boss_lines() == 1);
    set_life(g, 20);                                                             /* a change: one line, old -> new, the distance as it is now */
    step(120, &ctx);
    CHECK(boss_lines() == 2 && logged("coop: world: boss Enemy_DungeonBoss_Gohma: state 4 -> 4, death flags 0x0 -> 0x0, life 21 of 21 -> 20 of 21, brain verb 0x7 -> 0x7, 8.54 m from Link"));
    /* at most one line a second: a change inside the second waits for it, and is not lost */
    set_life(g, 19);
    step(120, &ctx);
    CHECK(boss_lines() == 2);
    step(700, &ctx);
    CHECK(boss_lines() == 2);                                                    /* (about 0.9 s after the last line) */
    step(300, &ctx);
    CHECK(boss_lines() == 3 && logged("life 20 of 21 -> 19 of 21, brain verb 0x7 -> 0x7, 8.54 m from Link"));
    set_life(g, 18);                                                             /* back to what the last line said before the second is up: nothing to say */
    step(200, &ctx);
    set_life(g, 19);
    step(1500, &ctx);
    CHECK(boss_lines() == 3);
    /* each of the five alone, then all at once */
    boss_state(g, 5);
    step(1100, &ctx);
    CHECK(boss_lines() == 4 && logged("state 4 -> 5, death flags 0x0 -> 0x0, life 19 of 21 -> 19 of 21, brain verb 0x7 -> 0x7"));
    boss_death(g, 0x4000);
    step(1100, &ctx);
    CHECK(boss_lines() == 5 && logged("state 5 -> 5, death flags 0x0 -> 0x4000, life 19 of 21 -> 19 of 21, brain verb 0x7 -> 0x7"));
    boss_verb(g, 0xc);
    step(1100, &ctx);
    CHECK(boss_lines() == 6 && logged("state 5 -> 5, death flags 0x4000 -> 0x4000, life 19 of 21 -> 19 of 21, brain verb 0x7 -> 0xc"));
    boss_max(g, 25);
    step(1100, &ctx);
    CHECK(boss_lines() == 7 && logged("state 5 -> 5, death flags 0x4000 -> 0x4000, life 19 of 21 -> 19 of 25, brain verb 0xc -> 0xc"));
    boss_state(g, 4), boss_death(g, 0x0), boss_verb(g, 0x7), boss_max(g, 21), set_life(g, 3);
    step(1100, &ctx);
    CHECK(boss_lines() == 8 && logged("state 5 -> 4, death flags 0x4000 -> 0x0, life 19 of 25 -> 3 of 21, brain verb 0xc -> 0x7, 8.54 m from Link"));
    step(2500, &ctx);
    CHECK(boss_lines() == 8);
    CHECK(longest_line("coop: world: boss") < 400);
    CHECK(ctx.x[1] == 0x11 && ctx.x[31] == 0x7000);                              /* (the registers are as they were) */
    W.trace = 0;
    puts("PASS world game side: with the trace on, a walk says Queen Gohma once when it first meets her (state, place, distance, placement, life and its maximum, death word, brain verb) and again when her state, life, maximum, death word or brain verb changes, at most once a second; she is not listed and nothing is written");
}

static void boss_is_one_exact_name(void) {
    boss_world();
    add_boss("Enemy_DungeonBoss_Gohma_Egg", 0xE201, 1, 1, 4, 1, 0, 0, 1);       /* her egg, her larva, the museum's display actors, another boss: not her */
    add_boss("Enemy_DungeonBoss_Gohma_Dictionary", 0xE202, 21, 21, 4, 2, 0, 0, 1);
    add_boss("Enemy_Gohma_Larva", 0xE203, 2, 2, 4, 3, 0, 0, 1);
    add_boss("Enemy_Gohma_Egg_Dictionary", 0xE204, 1, 1, 4, 4, 0, 0, 1);
    add_boss("Enemy_DungeonBoss_Dodongo", 0xE205, 30, 30, 4, 5, 0, 0, 1);
    add_boss("Enemy_DungeonBoss_Gohm", 0xE206, 21, 21, 4, 6, 0, 0, 1);
    add_boss("enemy_dungeonboss_gohma", 0xE207, 21, 21, 4, 7, 0, 0, 1);
    add_boss("Enemy_DungeonBoss_Gohma2", 0xE208, 21, 21, 4, 8, 0, 0, 1);
    step(1000, &ctx);
    CHECK(boss_lines() == 0 && W.n.walks > 5);
    add_boss(BOSS, 0xE2FF, 21, 21, 4, 9, 0, 0, 2);                               /* she, among them: the one line */
    add_boss(BOSS, 0xE2FE, 21, 21, 4, 10, 0, 0, 3);                              /* a second actor of her name: the first the walk meets stands */
    step(300, &ctx);
    CHECK(boss_lines() == 1 && !logged("e2fe") && logged("first seen: state 4, at 9.00 0.00 0.00 (9.00 m from Link), placement 000000000000e2ff, life 21 of 21, death flags 0x0, brain verb 0x2"));
    W.trace = 0;
    puts("PASS world game side: the boss line is for the exact file name only: not her egg, her larva, the museum's display actors, another boss or a name that only starts like hers");
}

static void boss_odd_facts_are_said(void) {
    boss_world();                                                                /* an actor the game made: no placement */
    add_boss(BOSS, ~0ULL, 21, 21, 4, 6, 8, 0, 0x7);
    step(300, &ctx);
    CHECK(logged("first seen: state 4, at 6.00 8.00 0.00 (10.00 m from Link), no placement, life 21 of 21, death flags 0x0, brain verb 0x7") && !logged("ffffffff"));
    boss_world();                                                                /* a record with no hash at all */
    add_boss(BOSS, 0, 21, 21, 4, 6, 8, 0, 0x7);
    step(300, &ctx);
    CHECK(logged("(10.00 m from Link), no placement, life 21 of 21"));
    boss_world();                                                                /* not in the map yet (state 3): the walk would not list her, the line still says what she is */
    add_boss(BOSS, 0xE301, 21, 21, 3, 6, 8, 0, 0x7);
    step(300, &ctx);
    CHECK(logged("first seen: state 3, at 6.00 8.00 0.00 (10.00 m from Link), placement 000000000000e301, life 21 of 21"));
    boss_world();                                                                /* high above Link: the distance is in space, not on the ground */
    add_boss(BOSS, 0xE302, 21, 21, 4, 0, 12, 5, 0x7);
    step(300, &ctx);
    CHECK(logged("at 0.00 12.00 5.00 (13.00 m from Link)"));
    boss_world();                                                                /* a life component of another class: the cells are read all the same, the line says what it is */
    uint64_t g = add_boss(BOSS, 0xE303, 21, 21, 4, 6, 8, 0, 0x7);
    st(fake_find(g)->life, 0x1234, 8);
    step(300, &ctx);
    CHECK(logged("life 21 of 21 (not the Life component the walk knows: vtable 0x1234, owner 0x") && !logged("life 21 of 21, "));
    boss_world();                                                                /* one that does not point back to her */
    g = add_boss(BOSS, 0xE304, 21, 21, 4, 6, 8, 0, 0x7);
    st(fake_find(g)->life + 0x18, 0x5678, 8);
    step(300, &ctx);
    CHECK(logged("life 21 of 21 (not the Life component the walk knows: vtable 0x84b6c460, owner 0x5678), death flags"));
    boss_world();                                                                /* the one the walk knows: no note */
    add_boss(BOSS, 0xE305, 21, 21, 4, 6, 8, 0, 0x7);
    step(300, &ctx);
    CHECK(!logged("not the Life component"));
    boss_world();                                                                /* no Life component at all */
    g = add_boss(BOSS, 0xE306, 21, 21, 4, 6, 8, 0, 0x7);
    boss_part(g, 0x2b8, 0);
    step(300, &ctx);
    CHECK(logged("placement 000000000000e306, life none, death flags 0x0, brain verb 0x7"));
    boss_world();                                                                /* no pointer to the maximum cell */
    g = add_boss(BOSS, 0xE307, 21, 21, 4, 6, 8, 0, 0x7);
    st(fake_find(g)->life + 0x1c18, 0, 8);
    step(300, &ctx);
    CHECK(logged("life 21 of ?, death flags 0x0"));
    boss_world();                                                                /* no pointer to the value cell */
    g = add_boss(BOSS, 0xE308, 21, 21, 4, 6, 8, 0, 0x7);
    st(fake_find(g)->life + 0x1c10, 0, 8);
    step(300, &ctx);
    CHECK(logged("life ? of 21, death flags 0x0"));
    boss_world();                                                                /* no death component */
    g = add_boss(BOSS, 0xE309, 21, 21, 4, 6, 8, 0, 0x7);
    boss_part(g, 0x1c0, 0);
    step(300, &ctx);
    CHECK(logged("life 21 of 21, death flags none, brain verb 0x7"));
    boss_world();                                                                /* no BSA component */
    g = add_boss(BOSS, 0xE30A, 21, 21, 4, 6, 8, 0, 0x7);
    boss_part(g, 0x188, 0);
    step(300, &ctx);
    CHECK(logged("death flags 0x0, brain verb none"));
    boss_world();                                                                /* a negative life reads as it is */
    add_boss(BOSS, 0xE30B, -3, 21, 4, 6, 8, 0, 0x7);
    step(300, &ctx);
    CHECK(logged("life -3 of 21, death flags 0x"));                              /* (the fixture's game starts a death for a life that ran out: the word is not 0x0 here) */
    boss_world();                                                                /* a component that appears later is a change (none -> the cells) */
    g = add_boss(BOSS, 0xE30C, 21, 21, 4, 6, 8, 0, 0x7);
    const uint64_t life = rd64(NULL, rd64(NULL, g + 0x270) + 0x2b8);
    boss_part(g, 0x2b8, 0);
    step(300, &ctx);
    CHECK(logged("life none, death flags 0x0"));
    boss_part(g, 0x2b8, life);
    step(1100, &ctx);
    CHECK(logged("life none -> 21 of 21, brain verb 0x7 -> 0x7") && boss_lines() == 2);
    boss_part(g, 0x1c0, 0);
    step(1100, &ctx);
    CHECK(logged("death flags 0x0 -> none, life 21 of 21 -> 21 of 21") && boss_lines() == 3);
    boss_part(g, 0x188, 0);
    step(1100, &ctx);
    CHECK(logged("death flags none -> none, life 21 of 21 -> 21 of 21, brain verb 0x7 -> none") && boss_lines() == 4);
    W.trace = 0;
    puts("PASS world game side: the boss line says what is odd instead of guessing: no placement, a state other than 4, a Life component the walk does not know, a missing Life, cell, maximum, death or brain component, and a component that appears later");
}

static void boss_line_needs_the_trace(void) {
    boss_world();
    W.trace = 0;
    const float at[3] = {0, 0, 0};
    Census cold = {0};
    const uint64_t g = add_boss(BOSS, 0xE401, 21, 21, 4, 6, 8, 0, 0x7);
    walk(&ctx, W.seen, WANT_E, &cold, NULL, link_actor, at);
    CHECK(cold.visited == 2 && !cold.boss.found);                                /* the walk itself does not even look for her without the trace */
    step(1000, &ctx);
    CHECK(boss_lines() == 0 && W.n.walks > 5);                                   /* without the trace nothing is said (and the cheap walk goes on as it was) */
    set_life(g, 20);
    step(1200, &ctx);
    CHECK(boss_lines() == 0);
    W.trace = 1;                                                                 /* the trace turned on: the first walk after it is her first sight */
    step(300, &ctx);
    CHECK(boss_lines() == 1 && logged("first seen: state 4, at 6.00 8.00 0.00 (10.00 m from Link), placement 000000000000e401, life 20 of 21"));
    Census looked = {0};                                                         /* what a walk reads of her (boss_entry), all of it */
    walk(&ctx, W.seen, WANT_E, &looked, NULL, link_actor, at);
    CHECK(looked.boss.found && looked.boss.number == fake_find(g)->number && looked.boss.state == 4 && looked.boss.hash == 0xE401 && looked.boss.pos[0] == 6.0f &&
          looked.boss.pos[1] == 8.0f && looked.boss.pos[2] == 0.0f && looked.boss.life_seen && looked.boss.known && looked.boss.cell_ok && looked.boss.max_ok &&
          looked.boss.life == 20 && looked.boss.max == 21 && looked.boss.death_ok && looked.boss.flags == 0 && looked.boss.verb_ok && looked.boss.verb == 7 && looked.visited == 2);
    W.trace = 0;
    puts("PASS world game side: the boss line is said only with HOS_COOP_TRACE on");
}

static void boss_first_line_starts_the_second(void) {
    boss_world();
    const uint64_t g = add_boss(BOSS, 0xE701, 21, 21, 4, 6, 8, 0, 0x7);
    step(300, &ctx);
    CHECK(boss_lines() == 1);
    set_life(g, 20);                                                             /* a change right after the first sight waits for the second that began with it */
    step(300, &ctx);
    CHECK(boss_lines() == 1);
    step(900, &ctx);
    CHECK(boss_lines() == 2 && logged("life 21 of 21 -> 20 of 21"));
    W.trace = 0;
    puts("PASS world game side: the second between two boss lines begins at the first sight too");
}

static void boss_line_follows_the_walk(void) {
    /* a walk that does not run says nothing: the rule off or absent, a kind this build does not act on, the room not accepted; the walk of bit 1 (breakables) and of bit 2 sees her too */
    boss_world();
    rule_bits = 0;
    add_boss(BOSS, 0xE501, 21, 21, 4, 6, 8, 0, 0x7);
    step(600, &ctx);
    CHECK(W.n.walks == 0 && boss_lines() == 0);
    rule_bits = 4;
    step(600, &ctx);
    CHECK(W.n.walks == 0 && boss_lines() == 0);
    rule_bits = 1;                                                               /* breakables only: the walk runs, and she is on it */
    step(300, &ctx);
    CHECK(W.n.walks > 0 && boss_lines() == 1 && W.n.e_listed == 0);
    boss_world();
    add_boss(BOSS, 0xE502, 21, 21, 4, 6, 8, 0, 0x7);
    offer_accepted = 0;
    step(600, &ctx);
    CHECK(W.n.walks == 0 && boss_lines() == 0);
    offer_accepted = 1;
    step(300, &ctx);
    CHECK(boss_lines() == 1);
    W.trace = 0;
    puts("PASS world game side: the boss line comes from the registry walk: no walk (rule off, absent or not acted on, the room not accepted) means no line, bit 1 or bit 2 means one");
}

static void closed_for(unsigned ms);   /* (the gate's helpers are further down) */
static void reopened(void);
static void boss_state_follows_the_world(void) {
    boss_world();
    uint64_t g = add_boss(BOSS, 0xE601, 21, 21, 4, 6, 8, 0, 0x7);
    step(300, &ctx);
    CHECK(boss_lines() == 1);
    /* a cutscene (the intro) closes the gate: the world waits, the walk stops, and what her brain does meanwhile is one change line when it runs again, not a second first sight */
    closed_for(3000);
    boss_verb(g, 0xc), set_life(g, 20);
    reopened();
    step(400, &ctx);
    CHECK(boss_lines() == 2 && logged("state 4 -> 4, death flags 0x0 -> 0x0, life 21 of 21 -> 20 of 21, brain verb 0x7 -> 0xc") && logged_count("first seen") == 1);
    /* another area is another registry: she is met again */
    snprintf(map_name, sizeof map_name, "OtherField");
    step(300, &ctx);
    CHECK(boss_lines() == 3 && logged_count("first seen") == 2 && logged("first seen: state 4, at 6.00 8.00 0.00 (10.00 m from Link), placement 000000000000e601, life 20 of 21"));
    /* the game put another actor of her name there (a new number): met again; the old one leaving is not said */
    tree_remove(g);
    step(300, &ctx);
    CHECK(boss_lines() == 3);
    g = add_boss(BOSS, 0xE601, 21, 21, 4, 6, 8, 0, 0x2);
    step(300, &ctx);
    CHECK(boss_lines() == 4 && logged_count("first seen") == 3 && logged("placement 000000000000e601, life 21 of 21, death flags 0x0, brain verb 0x2"));
    /* a world that stopped and forgets (no save loaded, or a gate closed for a minute) starts as a new one: she is met again */
    hos_oot_coop_world_end();
    reopened();
    step(300, &ctx);
    CHECK(boss_lines() == 5 && logged_count("first seen") == 4);
    closed_for(61000);
    reopened();
    step(300, &ctx);
    CHECK(boss_lines() == 6 && logged_count("first seen") == 5);
    W.trace = 0;
    puts("PASS world game side: a closed gate (the intro) does not make her a new sight, another area, a new actor of her name, a hard stop or a gate closed for a minute does");
}

/* ---- what the next run has to read: the death word and the life when they change, a breakable's last sight, the walk's period, the summary */

static void changes_are_logged(void) {
    fresh();
    W.trace = 1;
    const uint64_t a = pot_at(0xC101, 1);
    pot_at(0xC102, 2);
    join_settle();
    CHECK(!logged("death word 0x"));                                             /* the first sight of a breakable is not a change */
    log_clear();
    step(300, &ctx);
    CHECK(!logged("death word 0x"));                                             /* nothing changed: nothing said */
    st(fake_find(a)->death + 0x20, 0x4, 4);                                      /* the word changes, the life does not */
    step(300, &ctx);
    CHECK(logged("coop: world: placement 000000000000c101: death word 0x0 -> 0x4, life 1 -> 1") && logged_count("placement 000000000000c101: death word") == 1);
    CHECK(!logged("placement 000000000000c102: death word"));                    /* only the one that changed */
    set_life(a, 5);                                                              /* the life changes, the word does not */
    step(300, &ctx);
    CHECK(logged("placement 000000000000c101: death word 0x4 -> 0x4, life 1 -> 5") && logged_count("placement 000000000000c101: death word") == 2);
    st(fake_find(a)->death + 0x20, 0x6, 4), set_life(a, 2);                      /* both at once: one line */
    step(300, &ctx);
    CHECK(logged("placement 000000000000c101: death word 0x4 -> 0x6, life 5 -> 2") && logged_count("placement 000000000000c101: death word") == 3);
    step(1000, &ctx);
    CHECK(logged_count("placement 000000000000c101: death word") == 3);          /* once for each change, not for each walk */
    W.trace = 0;                                                                 /* only with the trace on */
    log_clear();
    st(fake_find(a)->death + 0x20, 0x7, 4);
    step(300, &ctx);
    CHECK(!logged("death word"));
    /* a break the room made: the life written, then each change of the word and the life on the walks that still list it */
    fresh();
    W.trace = 1;
    const uint64_t d = pot_at(0xC201, 1);
    fake_find(d)->deaf = 1;
    join_settle();
    coop_world_break(&peer, idof(0xC201), now_ms);
    step(300, &ctx);
    CHECK(life_of(d) == 0 && logged("coop: world: placement 000000000000c201: death word 0x0 -> 0x0, life 1 -> 0"));
    st(fake_find(d)->death + 0x20, 0x8, 4);
    step(100, &ctx);
    CHECK(logged("placement 000000000000c201: death word 0x0 -> 0x8, life 0 -> 0"));
    st(fake_find(d)->death + 0x20, 0x10, 4);
    step(100, &ctx);
    CHECK(logged("placement 000000000000c201: death word 0x8 -> 0x10, life 0 -> 0") && logged_count("placement 000000000000c201: death word") == 3);
    CHECK(deletes == 0);
    W.trace = 0;
    puts("PASS world game side: with the trace on, a listed breakable's death word and life are logged once each time either changes between walks (not at the first sight), also after the room's write");
}

static unsigned ms_before(const char *prefix) {   /* the number that follows `prefix` in the log, or ~0u */
    const char *p = strstr(logbuf, prefix);
    return p ? (unsigned)strtoul(p + strlen(prefix), NULL, 10) : ~0u;
}

static void last_sight_when_it_leaves(void) {
    fresh();
    W.trace = 1;
    link_actor = galloc(0x400);                                                  /* Link at 0 0 0: these pots are far away, a leave is no break */
    const uint64_t a = pot_at(0xC301, 60), b = pot_at(0xC302, 61), c = pot_at(0xC303, 62);
    join_settle();
    st(fake_find(a)->death + 0x20, 0x6, 4), set_life(a, 3);
    step(120, &ctx);                                                             /* seen: the last sight of it has the word 0x6 and the life 3 */
    log_clear();
    tree_remove(a);
    step(120, &ctx);
    CHECK(logged("coop: world: placement 000000000000c301: left the map (last seen: death word 0x6, life 3, "));
    const unsigned quick = ms_before("placement 000000000000c301: left the map (last seen: death word 0x6, life 3, ");
    CHECK(quick >= 33 && quick <= 48);                                           /* the time since the walk that saw it last (the walks are 33 ms apart just after a change) */
    CHECK(line_has("placement 000000000000c301: left the map (last seen: death word 0x6, life 3, ", " ms before)"));
    step(1000, &ctx);
    CHECK(logged_count("placement 000000000000c301: left the map") == 1 && !logged("placement 000000000000c302: left the map"));   /* once, and only the one that left */
    /* one that was never written to and never changed: the same line, the walks 100 ms apart */
    step(800, &ctx);
    log_clear();
    tree_remove(b);
    step(300, &ctx);
    CHECK(logged("placement 000000000000c302: left the map (last seen: death word 0x0, life 1, "));
    const unsigned idle = ms_before("placement 000000000000c302: left the map (last seen: death word 0x0, life 1, ");
    CHECK(idle >= 100 && idle <= 112 && !logged("ms after the write"));
    /* the game puts another actor in the place of one between two walks: the old one left */
    log_clear();
    tree_remove(c);
    pot_at(0xC303, 62);
    step(300, &ctx);
    CHECK(logged("placement 000000000000c303: left the map (last seen: death word 0x0, life 1, ") && logged("lists a breakable at 62.00"));
    /* without the trace, nothing */
    W.trace = 0;
    const uint64_t e = pot_at(0xC304, 63);
    step(300, &ctx);
    log_clear();
    tree_remove(e);
    step(300, &ctx);
    CHECK(!logged("left the map"));
    puts("PASS world game side: with the trace on, every listed breakable that leaves the registry is logged once with its last word, its last life and the time since it was last seen");
}

static unsigned walks_in(unsigned ms) {
    const unsigned before = W.n.walks;
    step(ms, &ctx);
    return W.n.walks - before;
}

static void walk_period(void) {
    /* every 100 ms (104 with the fixture's 8 ms steps) while nothing changes; every 33 ms (40) while a word or a life changes or a room break is carried out */
    fresh();
    const uint64_t a = pot_at(0xC501, 1);
    join_settle();
    const unsigned idle = walks_in(2000);
    CHECK(idle >= 17 && idle <= 20);
    st(fake_find(a)->death + 0x20, 0x2, 4);                                      /* the word changes: seen at the next walk, then the walks come faster */
    step(112, &ctx);
    const unsigned quick = walks_in(400);
    CHECK(quick >= 9);
    step(900, &ctx);                                                             /* nothing changes any more: back to every 100 ms */
    const unsigned again = walks_in(2000);
    CHECK(again >= 17 && again <= 20);
    if (idle < 17 || idle > 20 || quick < 9 || again < 17 || again > 20) fprintf(stderr, "   (walks: idle %u, after a change %u, quiet again %u)\n", idle, quick, again);
    /* a room break being carried out (a pot whose death never starts: the life written, nothing else changes after that) */
    fresh();
    const uint64_t d = pot_at(0xC601, 1);
    fake_find(d)->deaf = 1;
    join_settle();
    coop_world_break(&peer, idof(0xC601), now_ms);
    while (!item_of(0xC601)->tried_ms) step(8, &ctx);
    const uint64_t tried = item_of(0xC601)->tried_ms;
    while (now_ms < tried + 700) step(8, &ctx);                                  /* (the change of the life has been seen and is long past) */
    CHECK(life_of(d) == 0 && deletes == 0);
    const unsigned carrying = walks_in(600);
    CHECK(carrying >= 13 && deletes == 0);
    if (carrying < 13) fprintf(stderr, "   (walks while the room's break is carried out: %u)\n", carrying);
    while (!deletes && now_ms < tried + 3000) step(8, &ctx);
    CHECK(deletes == 1);
    step(900, &ctx);                                                             /* carried out: back to every 100 ms */
    const unsigned done = walks_in(2000);
    CHECK(done >= 17 && done <= 20);
    puts("PASS world game side: the walk is every 100 ms, every 33 ms while a death word or a life changes or a room break is carried out, and back to 100 ms after");
}

static void summary_carries_the_census(void) {
    fresh();
    W.trace = 1;
    link_actor = add_actor("Player_Link", ~0ULL, 1, 0, 0, 0, 4);
    pot_at(0xC701, 1);
    add_actor("Obj_Pot_A_02", 0xC702, 1, 4, 0, 0, 3);                            /* family-named, not in the map */
    add_actor("Obj_Pot_A_03", 0xC703, 1, 5, 0, 0, 5);
    step(200, &ctx);
    CHECK(line_has("coop: world: breakables listed 1, ", "the last census in TestField: 4 entries, 2 in state 4, 3 family-named (1 in state 4), 0 shaped like a breakable, Link seen 1"));
    CHECK(!logged("(the last census: "));
    fresh();                                                                     /* without the trace there is no census: the line says so */
    W.trace = 0;
    pot_at(0xC711, 1);
    step(200, &ctx);
    CHECK(line_has("coop: world: breakables listed 1, ", "no census taken (HOS_COOP_TRACE is off)"));
    puts("PASS world game side: the periodic summary line carries the last census's counters (entries, state 4, family-named, shaped, Link) or says there is none");
}

/* ---- a closed gate (a menu, a pause, a cutscene, a loading screen, an area change) makes the world wait; it does not make it forget
   (the second hold, h4: the player opened the Insert menu to press Accept, the gate closed, and the world forgot the two pots this game had broken) */

static unsigned breaks_held(void) { return coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK); }

/* The gate is closed for `ms`: Link's update is not called (the game is not being played) and the present ticks it closed at every frame. */
static void closed_for(unsigned ms) {
    playing = 0;
    for (unsigned t = 0; t < ms; t += 8) {
        step(8, &ctx);
        hos_oot_coop_world_tick(0);
    }
}
/* The gate opens again: the present says so, and Link's next update brings the room back. */
static void reopened(void) {
    playing = 1;
    hos_oot_coop_world_tick(1);
}
/* A member arrives: every game accepts the room again (this one waits meanwhile), and the newcomer is a game of its own that asks. */
static void newcomer_arrives(void) {
    offer_accepted = 0;
    step(300, &ctx);
    offer_accepted = 1, member2_accepted = 1;
    peer_start("TestField");
    step(5000, &ctx);
}
/* This game plays alone, with two pots, and breaks the first (its life runs out: the walk sees it and tells a room of one). */
static void alone_breaks_one(uint64_t first, uint64_t second) {
    fresh();
    W.trace = 1;
    member2_accepted = 0;
    link_actor = galloc(0x400);
    const uint64_t a = pot_at(first, 1);
    pot_at(second, 3);
    join_settle();
    set_life(a, 0);
    step(400, &ctx);
    CHECK(W.world.running && W.n.breaks == 1 && breaks_held() == 1);
}

static void a_closed_gate_keeps_what_the_game_knew(void) {
    alone_breaks_one(0x7C01, 0x7C02);
    const unsigned walks = W.n.walks, sent = sent_total, gone = deletes;
    stores = 0;
    log_clear();
    closed_for(20000);                                                           /* the player has the menu open: 2,500 closed ticks */
    CHECK(!W.world.running && W.world.kept && breaks_held() == 1);               /* the layer waits and holds the break (its own state: nothing is copied here) */
    CHECK(W.n.walks == walks && sent_total == sent && sent_to_others == 0 && stores == 0 && deletes == gone);   /* nothing ran, was sent or was written */
    CHECK(!W.ticketed && !item_of(0x7C02));
    CHECK(logged_count("the game is not being played: the shared world waits") == 1 && line_has("the shared world waits", "breaks held 1") && !logged("shared world stops"));
    reopened();
    step(300, &ctx);
    CHECK(W.world.running && !W.world.kept && breaks_held() == 1 && W.n.walks > walks && item_of(0x7C02));   /* the next refresh brings the room back */
    CHECK(!logged("this game is in"));                                           /* in the same area: nothing new to say */
    newcomer_arrives();                                                          /* then a game joins, and is given the break */
    CHECK(W.world.running && coop_world_room_broke(&peer, idof(0x7C01)) && !coop_world_room_broke(&peer, idof(0x7C02)));
    CHECK(line_has("member 2 is given the area's set: 1 breaks, 0 kills", "breaks held 1"));
    CHECK(W.n.breaks == 1 && deletes == gone && !coop_world_room_broke(&W.world, idof(0x7C01)));   /* and what this game broke is not applied back to it */
    W.trace = 0;
    puts("PASS world game side: a gate closed for 20 s keeps the breaks the layer knew, runs, sends and writes nothing meanwhile, and a game that joins afterwards is given them");
}

static void a_closed_gate_while_the_room_waits(void) {
    alone_breaks_one(0x7C11, 0x7C12);
    offer_accepted = 0;                                                          /* a member arrives: this game waits for the room to be accepted again ... */
    step(300, &ctx);
    CHECK(W.world.kept && !W.world.running && breaks_held() == 1);
    log_clear();
    closed_for(20000);                                                           /* ... and the player opens the Insert menu to press Accept */
    CHECK(W.world.kept && !W.world.running && breaks_held() == 1 && !logged("shared world stops"));
    reopened();
    offer_accepted = 1, member2_accepted = 1;
    peer_start("TestField");
    step(5000, &ctx);
    CHECK(W.world.running && coop_world_room_broke(&peer, idof(0x7C11)) && !coop_world_room_broke(&peer, idof(0x7C12)) && W.n.breaks == 1);
    W.trace = 0;
    puts("PASS world game side: a gate that closes while the room waits for its acceptance keeps the breaks too (the h4 case)");
}

static void a_gate_closed_for_a_minute_forgets(void) {
    alone_breaks_one(0x7C21, 0x7C22);
    playing = 0;
    hos_oot_coop_world_tick(0);                                                  /* the first closed tick starts the timer */
    const uint64_t since = now_ms;
    CHECK(W.world.kept && breaks_held() == 1);
    now_ms = since + 59999;
    hos_oot_coop_world_tick(0);
    CHECK(W.world.kept && !W.world.running && breaks_held() == 1 && !logged("shared world stops"));   /* a millisecond short of a minute: still waiting */
    now_ms = since + 60000;
    hos_oot_coop_world_tick(0);
    CHECK(!W.world.kept && !W.world.running && breaks_held() == 0);              /* a minute: stopped and forgotten, as it was before */
    CHECK(line_has("the game was not played for 60 s: the shared world stops and forgets", "breaks held 1"));
    hos_oot_coop_world_tick(0);
    CHECK(logged_count("shared world stops") == 1);                              /* said once */
    log_clear();
    reopened();
    newcomer_arrives();
    CHECK(W.world.running && !coop_world_room_broke(&peer, idof(0x7C21)) && breaks_held() == 0);   /* nothing is given: the world was forgotten */
    CHECK(logged("coop: world: this game is in TestField") && logged("coop: world: census in TestField:"));   /* and it starts as a new one: the area and the census are said again */
    W.trace = 0;
    puts("PASS world game side: a gate closed for a whole minute (59,999 ms is not) stops the world and forgets what it kept, once, and a game that joins is given nothing");
}

static void an_open_tick_cancels_the_timer(void) {
    alone_breaks_one(0x7C31, 0x7C32);
    closed_for(40000);
    CHECK(W.world.kept && breaks_held() == 1);
    reopened();
    step(300, &ctx);
    CHECK(W.world.running && breaks_held() == 1);                                /* played again for a moment: the world is back */
    closed_for(40000);                                                           /* 80 s after the first closed tick, but never a minute closed at once */
    CHECK(W.world.kept && !W.world.running && breaks_held() == 1);
    reopened();
    newcomer_arrives();
    CHECK(W.world.running && coop_world_room_broke(&peer, idof(0x7C31)));
    W.trace = 0;
    puts("PASS world game side: an open tick cancels the closed-gate timer: two stretches of 40 s with a moment of play between them forget nothing");
}

static void a_flicker_costs_one_refresh(void) {
    alone_breaks_one(0x7C41, 0x7C42);
    step(1000, &ctx);                                                            /* (the walks are at their ordinary 100 ms again) */
    while (now_ms - W.refresh_ms > 8) step(8, &ctx);                             /* just after a refresh and a walk */
    const unsigned walks = W.n.walks;
    closed_for(8);                                                               /* one closed tick: the play flag was off for a frame */
    CHECK(W.world.kept && !W.world.running);
    reopened();
    step(8, &ctx);
    CHECK(W.world.running && breaks_held() == 1);                                /* the very next update brings the room back, not 100 ms later ... */
    CHECK(W.n.walks == walks + 1 && item_of(0x7C42));                            /* ... and walks again: what was listed is listed again at once */
    W.trace = 0;
    puts("PASS world game side: a gate that closes for one frame costs one refresh and one walk: the very next update brings the room back and lists again");
}

static void an_area_change_while_closed_invents_no_break(void) {
    fresh();
    W.trace = 1;
    member2_accepted = 0;
    link_actor = galloc(0x400);                                                  /* Link stands at 0 0 0 */
    const uint64_t b = pot_at(0x7C52, 5);
    pot_at(0x7C51, 1.5f);                                                        /* a pot that stands beside him and is not broken */
    join_settle();
    set_life(b, 0);
    step(400, &ctx);
    CHECK(W.n.breaks == 1 && breaks_held() == 1 && item_of(0x7C51));
    closed_for(3000);                                                            /* a loading screen: the game loads another area */
    clear_world();
    snprintf(map_name, sizeof map_name, "OtherField");
    pot_at(0x7C61, 40);
    reopened();
    step(2000, &ctx);
    CHECK(W.world.running && W.world.room.area == coop_owner_area_token("OtherField"));
    CHECK(W.n.breaks == 1 && W.n.vanished == 0 && breaks_held() == 0);          /* the pot that stood beside Link in the old area did not "leave the map" in the new one */
    closed_for(3000);                                                            /* and back */
    clear_world();
    snprintf(map_name, sizeof map_name, "TestField");
    pot_at(0x7C51, 1.5f);
    reopened();
    step(2000, &ctx);
    CHECK(W.world.running && breaks_held() == 1 && W.n.breaks == 1 && W.n.vanished == 0);   /* the old area's break is still held */
    W.trace = 0;
    puts("PASS world game side: an area change while the gate is closed drops what was listed (no break is invented in the new area) and keeps each area's breaks");
}

static void a_hard_stop_forgets_at_once(void) {
    alone_breaks_one(0x7C71, 0x7C72);
    hos_oot_coop_world_end();                                                    /* no save is loaded, or a temporary copy */
    CHECK(!W.world.running && !W.world.kept && breaks_held() == 0 && !item_of(0x7C72) && !W.ticketed);
    CHECK(line_has("the game is not being played: the shared world stops", "breaks held 1"));
    log_clear();
    reopened();
    newcomer_arrives();
    CHECK(W.world.running && !coop_world_room_broke(&peer, idof(0x7C71)));
    CHECK(logged("coop: world: this game is in TestField") && logged("coop: world: census in TestField:"));   /* a stopped world starts as a new one (the census is not 10 s old: it is taken again because of the stop) */
    alone_breaks_one(0x7C73, 0x7C74);                                            /* a world that waits behind a closed gate is forgotten at once too */
    closed_for(5000);
    CHECK(W.world.kept && breaks_held() == 1);
    hos_oot_coop_world_end();
    CHECK(!W.world.kept && !W.world.running && breaks_held() == 0);
    alone_breaks_one(0x7C75, 0x7C76);                                            /* a temporary copy: Link's update says no consent, the present's end says stop */
    temporary = 1;
    hos_oot_coop_world_end();
    CHECK(!W.world.kept && !W.world.running && breaks_held() == 0);
    const unsigned walks = W.n.walks;
    step(1000, &ctx);
    CHECK(!W.world.kept && !W.world.running && W.n.walks == walks);              /* and it does not come back */
    temporary = 0;
    W.trace = 0;
    puts("PASS world game side: a hard stop (no save loaded, a temporary copy) forgets at once, a running world and one that waits behind a closed gate alike");
}

static void breaks_held_is_said(void) {
    fresh();
    W.trace = 1;
    const uint64_t a = pot_at(0x7D01, 1);
    pot_at(0x7D02, 3);
    join_settle();                                                               /* both games are in the room from the start */
    set_life(a, 0);
    step(400, &ctx);
    CHECK(W.n.breaks == 1 && breaks_held() == 1);
    log_clear();
    step(10500, &ctx);
    CHECK(line_has("coop: world: breakables listed 2, ", "breaks held 1"));    /* the summary says what this game knows of its area */
    CHECK(!logged("is given the area's set"));                                   /* nobody was given a set: the other game had the delta, and the periodic checks answer empty sets */
    /* a game that joins later is given the set, and the trace line says how many breaks this game holds */
    alone_breaks_one(0x7D11, 0x7D12);
    newcomer_arrives();
    CHECK(logged_count("is given the area's set") == 1 && line_has("coop: world: member 2 is given the area's set: 1 breaks, 0 kills; ", "breaks held 1"));
    /* a set that does not go out (the reliable queue is full) is not one that was given: the line comes with the set that does */
    alone_breaks_one(0x7D31, 0x7D32);
    event_full = 1;
    newcomer_arrives();
    CHECK(!coop_world_room_broke(&peer, idof(0x7D31)) && !logged("is given the area's set"));
    event_full = 0;
    step(10000, &ctx);
    CHECK(coop_world_room_broke(&peer, idof(0x7D31)) && logged_count("is given the area's set") == 1);
    /* only with the trace on */
    alone_breaks_one(0x7D21, 0x7D22);
    W.trace = 0;
    log_clear();
    newcomer_arrives();
    CHECK(coop_world_room_broke(&peer, idof(0x7D21)) && !logged("is given the area's set"));
    puts("PASS world game side: the summary line and the line for a game that is given the set say how many breaks this game holds (HOS_COOP_TRACE: the second only with it, and only for a set with something in it)");
}

/* The Babas follow the closed gate as the pots do: what this game listed is dropped, the Life policy's table is emptied and the policy is turned off (it stays bound)
   while the world waits, and Link's next update brings them back; the layer keeps a life that has started. */
static void a_closed_gate_drops_the_babas(void) {
    fresh();
    enemies_on(1);
    new_link();
    member2_accepted = 0;
    W.trace = 1;
    const uint64_t baba = baba_at(0xBA01, 2, 2, 3);
    join_settle();
    CHECK(policy_on_state == 1 && pol_hold(baba) && enemy_of(0xBA01) && W.enemies_live && W.n.e_listed == 1);
    CHECK(lift_hit(baba, 1) == 1);                                               /* a hit that is not lethal: 100 of 200 units counted, the life started */
    step(300, &ctx);
    CoopWorldEnemyView v;
    CHECK(W.n.hits == 1 && view_of(&W.world, 0xBA01, &v) && v.remaining == 100 && life_of(baba) == 1);
    const int binds = bind_calls;
    log_clear();
    closed_for(20000);                                                           /* the menu is open */
    CHECK(!W.world.running && W.world.kept);
    CHECK(policy_on_state == 0 && !pol_hold(baba) && !pol_known(baba));         /* the policy is off and its table empty: a hit now is the game's own */
    CHECK(!enemy_of(0xBA01) && !W.enemies_live && !W.ticketed);                  /* what was listed is dropped */
    CHECK(bound_policy == &life_policy && W.enemies_ok && bind_calls == binds);  /* ... and the policy stays bound */
    CHECK(logged("coop: world: the Life policy is off") && logged_count("the Life policy is off") == 1);
    reopened();
    step(600, &ctx);
    CHECK(W.world.running && policy_on_state == 1 && pol_hold(baba) && enemy_of(0xBA01) && W.enemies_live);   /* played again: listed again and held again */
    CHECK(logged_count("the Life policy is on") == 1 && W.n.e_listed == 2);
    CHECK(view_of(&W.world, 0xBA01, &v) && v.remaining == 100);                  /* the layer kept the life that had started */
    CHECK(lift_hit(baba, 1) == 1);                                               /* the lethal request is held at 1 again, and counted */
    step(400, &ctx);
    CHECK(W.n.hits == 2 && W.n.died == 1 && life_of(baba) == 0 && death_started(baba));
    /* a gate closed for a minute, and a hard stop: the same, and the world forgets */
    fresh();
    enemies_on(1);
    new_link();
    member2_accepted = 0;
    const uint64_t b2 = baba_at(0xBA02, 2, 2, 3);
    join_settle();
    CHECK(policy_on_state == 1 && pol_hold(b2));
    playing = 0;
    hos_oot_coop_world_tick(0);
    const uint64_t since = now_ms;
    CHECK(policy_on_state == 0 && !pol_hold(b2) && !enemy_of(0xBA02) && W.world.kept);
    now_ms = since + 60000;
    hos_oot_coop_world_tick(0);
    CHECK(policy_on_state == 0 && !pol_hold(b2) && !enemy_of(0xBA02) && !W.world.kept && !W.world.running);
    reopened();
    step(600, &ctx);
    CHECK(policy_on_state == 1 && pol_hold(b2) && enemy_of(0xBA02) && W.world.running);
    hos_oot_coop_world_end();
    CHECK(policy_on_state == 0 && !pol_hold(b2) && !enemy_of(0xBA02) && !W.world.kept && !W.world.running && bound_policy == &life_policy);
    W.trace = 0;
    puts("PASS world game side: a closed gate drops what the adapter listed of the Babas, empties the Life policy's table and turns the policy off (it stays bound) until the game is played again; a minute or a hard stop forgets");
}

/* The periodic summary is two lines (the log buffer is 1,024 bytes): the breakables' and the layer's, then the enemies', the Life policy's and the hand-overs'. */
static void summary_says_the_enemies(void) {
    fresh();
    enemies_on(1);
    new_link();
    member2_accepted = 0;
    const uint64_t baba = baba_at(0xBA11, 2, 2, 3);
    const uint64_t alive = baba_at(0xBA13, 2, 2, 4);                             /* (one that lives, for the last walk to see) */
    pot_at(0xBA12, 6);
    join_settle();
    CHECK(lift_hit(baba, 2) == 1);                                               /* a lethal request: held at 1, and counted as a loss of 2 */
    ring_put(0xDEAD0001ull, 1);                                                  /* a loss queued for an actor this game does not list: counted lost */
    const OotCoopLifeChange second = {1, fake_find(alive)->life, alive, fake_find(alive)->cell, 2, 1, 1, -1, 1};   /* a loss by the Life step's second path */
    bound_policy->committed(&second, bound_policy->user);
    W.world.stats.handovers_given = 2, W.world.stats.handovers_taken = 3;
    step(10500, &ctx);
    CHECK(line_has("coop: world: enemies listed 2, hits counted 2 (1 lost), lowered 1, written 0 1, removed 0, refused 0, kills asked 1 (told 1, refused 0); ",
                   "the Life policy was asked 1 times, held 1 at 1 and saw 2 losses (1 by its second path); hand-overs given 2 and taken 3; "
                   "the last walk saw 1 named Dekubaba (1 listed, 0 with no placement, 0 with no life component, 0 with no death component)"));
    CHECK(line_has("coop: world: breakables listed 1, ", "the last walk saw 1 named for a family (1 listed, 0 with no placement, 0 with no life component, 0 with no death component)"));
    CHECK(longest_line("coop: world: breakables listed") < 1024 && longest_line("coop: world: enemies listed") < 1024);
    puts("PASS world game side: the periodic summary says what the Babas and the Life policy did on a second line, and both lines fit the log buffer");
}

/* ---- the room's offer is absent or not accepted yet: the world waits and forgets nothing; only a consent that is really not there stops it
   (the fifth hold, h5: a member arrived, the room's offer changed and carried no rule until it was accepted, and the layer had forgotten the breaks by the first closed gate) */

/* One row of the decision table: the facts, what the layer is told (run, hold = wait, forget = stop, or no answer at all: 'D'efer, for a gameplay lock that is busy when
   the ticket is asked) and the trace line that says why. */
typedef struct {
    const char *what;
    int playing, share, copy, state, self;     /* the game, the opt-out, a temporary copy, and the place in the room */
    int present, accepted, rules, bits;        /* the offer: there at all; accepted by this player; carrying the room's rules (an epoch); rule 48's value (0xffff: none) */
    int ticket;                                /* the durable ticket is given */
    char verdict;                              /* 'R'un, 'H'old, 'F'orget, 'D'efer */
    const char *line;                          /* the trace line, after "coop: world: the shared world " */
    int busy, member_busy, own_busy;           /* the gameplay lock is busy: for every ticket; for the members' tickets only; for the room's own ticket only */
} Row;

static Row row_base(const char *what, char verdict, const char *line) {
    Row r = {what, 1, 1, 0, COOP_JOINED, 1, 1, 1, 1, 1, 1, verdict, line, 0, 0, 0};
    return r;
}

static int has_line(const char *text) {   /* a log line that is exactly `text` */
    const size_t n = strlen(text);
    for (const char *p = logbuf; *p;) {
        const char *end = line_end(p);
        if ((size_t)(end - p) == n && !strncmp(p, text, n)) return 1;
        p = *end ? end + 1 : end;
    }
    if (getenv("OOT_COOP_WORLD_DUMP")) fprintf(stderr, "---- no log line is exactly \"%s\":\n%s----\n", text, logbuf);
    return 0;
}

static void check_row(const Row *r) {
    fresh();
    W.trace = 1;
    const CoopView saved = view;
    view.state = (CoopState)r->state, view.self = r->self;
    W.share = r->share, temporary = r->copy, offer_present = r->present, offer_accepted = r->accepted, offer_has_rules = r->rules, rule_bits = (unsigned)r->bits;
    ticket_missing = !r->ticket, ticket_busy = r->busy, member_ticket_busy = r->member_busy, own_ticket_busy = r->own_busy;
    W.self = 0, W.session = 0;
    W.busy_ms = r->verdict == 'D' ? 0 : 7;                                       /* (an answer ends a count of busy refreshes; no answer starts one) */
    const int before = failures;
    CoopWorldRoom room, none;
    memset(&none, 0, sizeof none);
    const int answered = refresh(now_ms, r->playing, &room);
    if (r->verdict == 'D') {                                                     /* no answer: nothing is changed, nothing is said */
        CHECK(!answered && tries_busy > 0 && W.busy_ms == now_ms && !W.ticketed && W.self == 0 && W.session == 0 && W.area[0] == 0);
        CHECK(W.said_state == WORLD_UNSAID && !W.said_why && logged_count("coop: world: ") == 0);
        if (failures != before) fprintf(stderr, "   (row: %s)\n", r->what);
        view = saved;
        return;
    }
    CHECK(answered && W.busy_ms == 0 && tries_busy == 0);                         /* (a row that is decided before the ticket is asked never asks the busy lock) */
    if (r->verdict == 'R')
        CHECK(room.bits == (unsigned)r->bits && !room.holding && room.self == 1 && room.session[1] == 101 && room.accepted == 1u << 2 && room.session[2] == 202 &&
              W.ticketed && W.self == 1 && W.session == 101);
    else if (r->verdict == 'H')
        CHECK(!room.bits && room.holding == 1 && room.self == 1 && room.session[1] == 101 && !W.ticketed && W.self == 1 && W.session == 101);   /* (the layer waits with them) */
    else
        CHECK(!memcmp(&room, &none, sizeof room) && !W.ticketed);
    char text[200];
    snprintf(text, sizeof text, "coop: world: the shared world %s", r->line);
    CHECK(has_line(text) && logged_count("coop: world: the shared world ") == 1);
    if (failures != before) fprintf(stderr, "   (row: %s)\n", r->what);
    view = saved;
}
#define ROW(what, verdict, line, ...) do { Row r = row_base(what, verdict, line); __VA_ARGS__; check_row(&r); } while (0)

static void decision_table(void) {
    /* a consent or a place that is not there: the layer is told nothing and forgets */
    ROW("not playing", 'F', "stops: the game is not being played", r.playing = 0);
    ROW("this game opted out", 'F', "stops: this game opted out", r.share = 0);
    ROW("a temporary copy", 'F', "stops: a temporary copy", r.copy = 1);
    ROW("left the room", 'F', "stops: not in a room", r.state = COOP_LEFT);
    ROW("no member id", 'F', "stops: not in a room", r.self = 0);
    ROW("a member id out of range", 'F', "stops: not in a room", r.self = COOP_OWNER_MEMBERS + 1);
    ROW("left the room, the offer gone too", 'F', "stops: not in a room", r.state = COOP_LEFT, r.present = 0);
    ROW("a temporary copy, the offer gone too", 'F', "stops: a temporary copy", r.copy = 1, r.present = 0);
    /* the offer is not there or not accepted yet: the layer waits, whatever the rules of an offer that is not accepted say (they are not consent, and may be absent) */
    ROW("the offer is not there", 'H', "waits: the room's offer is not there", r.present = 0);
    ROW("not accepted, no rules at all", 'H', "waits: the room's offer is not accepted", r.accepted = 0, r.rules = 0);
    ROW("not accepted, rule 48 signed 0", 'H', "waits: the room's offer is not accepted", r.accepted = 0, r.bits = 0);
    ROW("not accepted, no rule 48 among the rules", 'H', "waits: the room's offer is not accepted", r.accepted = 0, r.bits = 0xffff);
    ROW("not accepted, a kind this build does not act on", 'H', "waits: the room's offer is not accepted", r.accepted = 0, r.bits = 4);
    ROW("not accepted, rule 48 on", 'H', "waits: the room's offer is not accepted", r.accepted = 0);
    ROW("not accepted, the relay silent too", 'H', "waits: the room's offer is not accepted", r.accepted = 0, r.state = COOP_RECONNECTING);
    /* an accepted offer whose rule is off or absent: the room's consent is withdrawn (or never was): the layer stops and forgets */
    ROW("accepted, rule 48 signed 0", 'F', "stops: the room's rule is off", r.bits = 0);
    ROW("accepted, no rule 48 among the rules", 'F', "stops: the room's rule is off", r.bits = 0xffff);
    ROW("accepted, no rules at all", 'F', "stops: the room's rule is off", r.rules = 0);
    ROW("accepted, a kind this build does not act on", 'F', "stops: the room's rule is off", r.bits = 4);
    ROW("accepted, rule off, the relay silent", 'F', "stops: the room's rule is off", r.bits = 0, r.state = COOP_RECONNECTING);
    ROW("accepted, rule off, no durable ticket", 'F', "stops: the room's rule is off", r.bits = 0, r.ticket = 0);
    /* accepted with the rule on: a silent relay or no durable ticket wait, else it runs */
    ROW("the relay is silent", 'H', "waits: the relay is silent", r.state = COOP_RECONNECTING);
    ROW("no durable ticket", 'H', "waits: no durable ticket", r.ticket = 0);
    ROW("everything is there", 'R', "runs", r.share = 1);
    ROW("the rule is on for breakables and enemies", 'R', "runs", r.bits = 3);
    /* the gameplay lock is busy when the ticket is asked (the engine's thread holds it for a moment): that is no answer, and no revoked capability: the layer is told nothing, nothing is
       said and nothing is changed; a row that is decided before the ticket is asked never asks the lock, so a busy lock changes none of them */
    ROW("busy: not playing", 'F', "stops: the game is not being played", r.playing = 0, r.busy = 1);
    ROW("busy: this game opted out", 'F', "stops: this game opted out", r.share = 0, r.busy = 1);
    ROW("busy: a temporary copy", 'F', "stops: a temporary copy", r.copy = 1, r.busy = 1);
    ROW("busy: left the room", 'F', "stops: not in a room", r.state = COOP_LEFT, r.busy = 1);
    ROW("busy: the offer is not there", 'H', "waits: the room's offer is not there", r.present = 0, r.busy = 1);
    ROW("busy: the offer is not accepted", 'H', "waits: the room's offer is not accepted", r.accepted = 0, r.busy = 1);
    ROW("busy: accepted, rule off", 'F', "stops: the room's rule is off", r.bits = 0, r.busy = 1);
    ROW("busy: the relay is silent", 'H', "waits: the relay is silent", r.state = COOP_RECONNECTING, r.busy = 1);
    ROW("busy: the room's own ticket", 'D', "", r.busy = 1);
    ROW("busy: the room's own ticket, the rule for breakables and enemies", 'D', "", r.busy = 1, r.bits = 3);
    ROW("busy: the room's own ticket alone (the members' are given)", 'D', "", r.own_busy = 1);
    ROW("busy: the members' tickets", 'D', "", r.member_busy = 1);
    ROW("busy: the members' tickets, no durable ticket of its own", 'H', "waits: no durable ticket", r.member_busy = 1, r.ticket = 0);   /* (a real 0 for the room's own is asked first) */
    puts("PASS world game side: the room's decision table: not playing, an opt-out, a temporary copy or no place in a room stop; an offer that is absent or not accepted waits whatever its rules say; an accepted offer without the rule stops; a silent relay or no durable ticket wait; else it runs, each with its trace line; a busy gameplay lock when the ticket is asked is no answer at all");
}

/* A gap in the room's offer, as the real game shows it when a member arrives or the relay hiccups. */
enum { GAP_NO_RULES, GAP_ABSENT, GAP_RULE_ZERO, GAP_RELAY, GAP_NO_TICKET, GAPS };
static const char *const gap_name[GAPS] = {"a new offer, not accepted, with no rules", "the offer is not there", "a new offer, not accepted, rule 48 signed 0", "the relay is silent", "no durable ticket"};
static const char *const gap_line[GAPS] = {"waits: the room's offer is not accepted", "waits: the room's offer is not there", "waits: the room's offer is not accepted", "waits: the relay is silent",
                                           "waits: no durable ticket"};
static void gap_begins(int gap) {
    switch (gap) {
    case GAP_NO_RULES: offer_accepted = 0, offer_has_rules = 0; break;
    case GAP_ABSENT: offer_present = 0; break;
    case GAP_RULE_ZERO: offer_accepted = 0, rule_bits = 0; break;
    case GAP_RELAY: view.state = COOP_RECONNECTING; break;
    default: ticket_missing = 1; break;
    }
}
static void gap_ends(void) { offer_present = 1, offer_has_rules = 1, offer_accepted = 1, rule_bits = 1, ticket_missing = 0, view.state = COOP_JOINED; }

static void a_gap_in_the_offer_keeps_the_breaks(void) {
    for (int gap = 0; gap < GAPS; gap++) {
        const int before = failures;
        const uint64_t first = 0x8A01 + 0x10u * (unsigned)gap, second = first + 1;
        alone_breaks_one(first, second);                                         /* this game plays alone and breaks a pot */
        const unsigned walks = W.n.walks, gone = deletes;
        log_clear();
        gap_begins(gap);
        step(2000, &ctx);                                                        /* twenty refreshes, however many walks' time */
        CHECK(!W.world.running && W.world.kept && breaks_held() == 1);           /* the layer waits and holds the break */
        CHECK(W.n.walks == walks && sent_to_others == 0 && deletes == gone);
        char waits[160];
        snprintf(waits, sizeof waits, "coop: world: the shared world %s", gap_line[gap]);
        CHECK(logged_count(waits) == 1 && !logged("the shared world stops") && !logged("the shared world runs"));   /* said once, not at every refresh */
        gap_ends();                                                              /* the offer is accepted again, and a game that is in the room asks */
        member2_accepted = 1;
        peer_start("TestField");
        step(5000, &ctx);
        CHECK(W.world.running && coop_world_room_broke(&peer, idof(first)) && !coop_world_room_broke(&peer, idof(second)));   /* the newcomer is given the break */
        CHECK(line_has("member 2 is given the area's set: 1 breaks, 0 kills", "breaks held 1"));
        CHECK(logged_count("coop: world: the shared world runs") == 1 && W.n.breaks == 1 && deletes == gone);
        if (failures != before) fprintf(stderr, "   (gap: %s)\n", gap_name[gap]);
    }
    W.trace = 0;
    puts("PASS world game side: an offer that is absent or not accepted (with no rules, or the rule signed 0), a silent relay or no durable ticket make the layer wait and keep its breaks, said once; a game that joins afterwards is given them");
}

/* The h5 hold in the fixture: both pots of the first pair broken by this game alone, a member joins (the offer changes, carries no rule and is not accepted), this game
   accepts, opens the Insert menu (the gate closes), and the newcomer is given both pots. */
static void the_h5_sequence(void) {
    fresh();
    W.trace = 1;
    member2_accepted = 0;
    link_actor = galloc(0x400);
    const uint64_t a = pot_at(0x8B01, 1), b = pot_at(0x8B02, 3);
    pot_at(0x8B03, 6);                                                           /* a pot nobody broke */
    join_settle();
    set_life(a, 0), set_life(b, 0);
    step(600, &ctx);
    CHECK(W.world.running && W.n.breaks == 2 && breaks_held() == 2);
    offer_accepted = 0, offer_has_rules = 0;                                     /* B joins: the room's new offer carries no rule until it is accepted */
    step(3000, &ctx);
    CHECK(W.world.kept && !W.world.running && breaks_held() == 2);
    offer_accepted = 1, offer_has_rules = 1;                                     /* this game presses Accept (alone: B has not yet) */
    step(600, &ctx);
    CHECK(W.world.running && breaks_held() == 2);
    log_clear();
    closed_for(20000);                                                           /* the Insert menu: the first closed gate */
    CHECK(W.world.kept && !W.world.running && breaks_held() == 2);
    CHECK(line_has("the game is not being played: the shared world waits", "breaks held 2"));   /* (h5 read: breaks held 0) */
    reopened();
    member2_accepted = 1;                                                        /* B accepts: it is given both pots */
    peer_start("TestField");
    step(5000, &ctx);
    CHECK(W.world.running && coop_world_room_broke(&peer, idof(0x8B01)) && coop_world_room_broke(&peer, idof(0x8B02)) && !coop_world_room_broke(&peer, idof(0x8B03)));
    CHECK(line_has("member 2 is given the area's set: 2 breaks, 0 kills", "breaks held 2") && W.n.breaks == 2 && deletes == 0);
    /* the gate closes while the offer is still not accepted */
    alone_breaks_one(0x8B11, 0x8B12);
    offer_accepted = 0, offer_has_rules = 0;
    step(300, &ctx);
    closed_for(20000);
    CHECK(W.world.kept && !W.world.running && breaks_held() == 1);
    reopened();
    step(300, &ctx);
    CHECK(W.world.kept && !W.world.running && breaks_held() == 1);               /* still not accepted: still waiting, nothing lost */
    offer_accepted = 1, offer_has_rules = 1, member2_accepted = 1;
    peer_start("TestField");
    step(5000, &ctx);
    CHECK(W.world.running && coop_world_room_broke(&peer, idof(0x8B11)) && !coop_world_room_broke(&peer, idof(0x8B12)));
    W.trace = 0;
    puts("PASS world game side: the h5 sequence: two breaks, a new offer without the rule, Accept, the Insert menu, then the newcomer is given both (also when the gate closes before Accept)");
}

static void an_accepted_rule_that_is_off_forgets_at_once(void) {
    for (int variant = 0; variant < 3; variant++) {                              /* rule 48 signed 0; no rule 48 among the rules; no rules at all */
        const int before = failures;
        const uint64_t first = 0x8C01 + 0x10u * (unsigned)variant;
        alone_breaks_one(first, first + 1);
        log_clear();
        if (variant == 0) rule_bits = 0;
        else if (variant == 1) rule_bits = 0xffff;
        else offer_has_rules = 0;
        step(120, &ctx);                                                         /* one refresh: the offer is accepted and its rule is not there */
        const unsigned walks = W.n.walks;
        CHECK(!W.world.running && !W.world.kept && breaks_held() == 0 && !W.ticketed);
        CHECK(logged_count("coop: world: the shared world stops: the room's rule is off") == 1 && logged_count("coop: world: breaks held 1 -> 0") == 1);
        step(2000, &ctx);
        CHECK(W.n.walks == walks && logged_count("the shared world stops") == 1 && logged_count("breaks held 1 -> 0") == 1);   /* said once */
        rule_bits = 1, offer_has_rules = 1, member2_accepted = 1;                /* the rule is back and a game joins: there is nothing to give */
        peer_start("TestField");
        step(5000, &ctx);
        CHECK(W.world.running && !coop_world_room_broke(&peer, idof(first)) && breaks_held() == 0);
        if (failures != before) fprintf(stderr, "   (variant %d)\n", variant);
    }
    W.trace = 0;
    puts("PASS world game side: an accepted offer whose rule 48 is signed 0, absent or without rules at all stops the world at once and it forgets, said once");
}

/* the trace's "the shared world ..." lines in order, each without its prefix, joined by " | " */
static const char *state_lines(void) {
    static char out[2048];
    const char prefix[] = "coop: world: the shared world ";
    out[0] = 0;
    for (const char *p = logbuf; *p;) {
        const char *end = line_end(p);
        if (!strncmp(p, prefix, sizeof prefix - 1)) {
            size_t at = strlen(out);
            const size_t n = (size_t)(end - p) - (sizeof prefix - 1);
            if (at + n + 4 < sizeof out) {
                if (at) memcpy(out + at, " | ", 3), at += 3;
                memcpy(out + at, p + sizeof prefix - 1, n), out[at + n] = 0;
            }
        }
        p = *end ? end + 1 : end;
    }
    return out;
}

static void each_change_of_state_is_said_once(void) {
    fresh();
    W.trace = 1;
    pot_at(0x8D01, 1);
    step(400, &ctx);                                                             /* it runs: said once, not at every refresh */
    CHECK(!strcmp(state_lines(), "runs"));
    offer_present = 0, step(400, &ctx);
    offer_present = 1, offer_accepted = 0, offer_has_rules = 0, step(400, &ctx);   /* another reason, the same state: a line */
    offer_has_rules = 1, step(400, &ctx);                                        /* the rules come, still not accepted: the same state and reason: nothing */
    offer_accepted = 1, step(400, &ctx);
    view.state = COOP_RECONNECTING, step(400, &ctx);
    view.state = COOP_JOINED, step(400, &ctx);
    ticket_missing = 1, step(400, &ctx);
    ticket_missing = 0, step(400, &ctx);
    rule_bits = 0, step(400, &ctx);
    rule_bits = 1, step(400, &ctx);
    view.state = COOP_LEFT, step(400, &ctx);
    view.state = COOP_JOINED, step(400, &ctx);
    temporary = 1, step(400, &ctx);
    temporary = 0, step(400, &ctx);
    W.share = 0, step(400, &ctx);
    W.share = 1, step(400, &ctx);
    const char *want = "runs | waits: the room's offer is not there | waits: the room's offer is not accepted | runs | waits: the relay is silent | runs | waits: no durable ticket | runs | "
                       "stops: the room's rule is off | runs | stops: not in a room | runs | stops: a temporary copy | runs | stops: this game opted out | runs";
    CHECK(!strcmp(state_lines(), want));
    if (strcmp(state_lines(), want)) fprintf(stderr, "   (said: %s)\n   (want: %s)\n", state_lines(), want);
    W.trace = 0;                                                                 /* only with the trace on */
    log_clear();
    offer_present = 0, step(400, &ctx);
    CHECK(!logged("the shared world"));
    offer_present = 1;
    puts("PASS world game side: with the trace on, every change of the world's state or of its reason is one line (runs, waits: why, stops: why), never one for each frame or refresh");
}

static void a_closed_gate_and_its_end_are_said_once(void) {
    alone_breaks_one(0x8E01, 0x8E02);
    log_clear();
    closed_for(2000);                                                            /* a menu: the world waits (the line of the closed gate) ... */
    CHECK(logged_count("the game is not being played: the shared world waits") == 1 && !logged("coop: world: the shared world"));
    reopened();
    step(300, &ctx);
    CHECK(!strcmp(state_lines(), "runs"));                                       /* ... and the next refresh says it runs again, once */
    step(2000, &ctx);
    CHECK(!strcmp(state_lines(), "runs"));
    temporary = 1;                                                               /* a world that is stopped says nothing more for a closed gate */
    step(300, &ctx);
    closed_for(2000);
    log_clear();
    reopened();
    step(300, &ctx);
    CHECK(state_lines()[0] == 0);
    hos_oot_coop_world_end();                                                    /* the present's hard stop at every frame of a temporary copy: nothing was kept, nothing is said again */
    hos_oot_coop_world_end();
    step(300, &ctx);
    CHECK(state_lines()[0] == 0);
    alone_breaks_one(0x8E11, 0x8E12);
    closed_for(60016);                                                           /* a whole minute: it stops and forgets */
    CHECK(!W.world.kept && !W.world.running);
    log_clear();
    reopened();
    step(300, &ctx);
    CHECK(!strcmp(state_lines(), "runs"));                                       /* and starts again as a new one: said again */
    alone_breaks_one(0x8E21, 0x8E22);
    hos_oot_coop_world_end();                                                    /* a hard stop of a world that runs (no gate waited first) forgets it ... */
    log_clear();
    step(300, &ctx);
    CHECK(!strcmp(state_lines(), "runs"));                                       /* ... and it starts again as a new one: said again */
    W.trace = 0;
    puts("PASS world game side: a closed gate that made a running world wait or forget is followed by one line when it runs again; a stopped world says nothing for a closed gate");
}

static void breaks_held_changes_are_said(void) {
    fresh();
    W.trace = 1;
    const uint64_t a = pot_at(0x8F01, 1);
    pot_at(0x8F02, 3);
    join_settle();
    CHECK(!logged("coop: world: breaks held "));                                 /* nothing held: nothing changed */
    set_life(a, 0);                                                              /* this game breaks a pot */
    step(400, &ctx);
    CHECK(logged_count("coop: world: breaks held 0 -> 1") == 1 && logged_count("coop: world: breaks held ") == 1);
    coop_world_break(&peer, idof(0x8F09), now_ms);                               /* the other game breaks one */
    step(400, &ctx);
    CHECK(logged_count("coop: world: breaks held 1 -> 2") == 1 && logged_count("coop: world: breaks held ") == 2);
    step(3000, &ctx);
    closed_for(2000);
    reopened();
    step(300, &ctx);
    CHECK(logged_count("coop: world: breaks held ") == 2);                       /* nothing changes while nothing is held or lost: no line */
    hos_oot_coop_world_end();                                                    /* a hard stop forgets them */
    CHECK(logged_count("coop: world: breaks held 2 -> 0") == 1 && logged_count("coop: world: breaks held ") == 3);
    fresh();                                                                     /* a wait for another session than the layer kept its breaks for forgets them (the layer's rule): said too */
    W.trace = 1;
    member2_accepted = 0;
    const uint64_t d = pot_at(0x8F21, 1);
    pot_at(0x8F22, 3);
    join_settle();
    set_life(d, 0);
    step(400, &ctx);
    offer_accepted = 0;
    step(300, &ctx);
    CHECK(W.world.kept && breaks_held() == 1);
    W.session = 999;
    hos_oot_coop_world_tick(0);
    CHECK(!W.world.kept && breaks_held() == 0 && logged_count("coop: world: breaks held 1 -> 0") == 1);
    hos_oot_coop_world_tick(1);
    fresh();                                                                     /* only with the trace on */
    W.trace = 0;
    const uint64_t c = pot_at(0x8F11, 1);
    join_settle();
    set_life(c, 0);
    step(400, &ctx);
    CHECK(breaks_held() == 1 && !logged("coop: world: breaks held "));
    puts("PASS world game side: with the trace on, each change of the number of breaks the layer holds is one line (N -> M): a break of this game, of the room, a hard stop; not while it only waits");
}

/* The Babas follow the same table as the pots (decide). A gap in the room's offer (the offer absent, a new one not accepted yet with no rules or with the rule signed 0, a silent
   relay, no durable ticket) makes the world WAIT: the layer keeps its ledger (a life that started keeps its count), but what this game listed of the Babas is dropped, the Life
   policy's table is emptied and the policy is off (it stays bound) for as long as the world waits; accepted again, the world runs, the policy is on and the Babas are listed again
   with the count they had. An accepted offer whose rule is off STOPS it: the layer forgets the count too, and the policy is off (bound) until the rule is back. */
static void a_gap_in_the_offer_holds_the_babas(void) {
    for (int gap = 0; gap < GAPS; gap++) {
        const int before = failures;
        const uint64_t hash = 0xBA31 + 0x10u * (unsigned)gap;
        fresh();
        enemies_on(1);
        new_link();
        member2_accepted = 0;
        W.trace = 1;
        const uint64_t baba = baba_at(hash, 2, 2, 3);
        join_settle();
        CHECK(policy_on_state == 1 && pol_hold(baba) && enemy_of(hash) && W.enemies_live);
        CHECK(lift_hit(baba, 1) == 1);                                           /* a hit that is not lethal: 100 of 200 units counted, the life started */
        step(300, &ctx);
        CoopWorldEnemyView v;
        CHECK(W.n.hits == 1 && view_of(&W.world, hash, &v) && v.remaining == 100 && coop_ledger_total(&W.world.ledger, idof(hash)) == 100);
        const int binds = bind_calls;
        log_clear();
        gap_begins(gap);
        step(2000, &ctx);
        CHECK(!W.world.running && W.world.kept);                                 /* the layer waits ... */
        CHECK(coop_ledger_total(&W.world.ledger, idof(hash)) == 100);            /* ... and keeps the count of the life that started */
        CHECK(!enemy_of(hash) && !W.enemies_live && !pol_known(baba) && !pol_hold(baba) && policy_on_state == 0);   /* what was listed is dropped, the policy is off */
        CHECK(bound_policy == &life_policy && W.enemies_ok && bind_calls == binds);   /* ... and still bound */
        char waits[160];
        snprintf(waits, sizeof waits, "coop: world: the shared world %s", gap_line[gap]);
        CHECK(logged_count(waits) == 1 && logged_count("the Life policy is off") == 1 && !logged("the shared world stops"));
        gap_ends();
        rule_bits = 3;                                                           /* (gap_ends signs the pots only) */
        step(600, &ctx);
        CHECK(W.world.running && policy_on_state == 1 && pol_hold(baba) && enemy_of(hash) && W.enemies_live && W.n.e_listed == 2);   /* played again: listed again, held again */
        CHECK(view_of(&W.world, hash, &v) && v.remaining == 100 && logged_count("the Life policy is on") == 1);   /* with the count it had */
        CHECK(lift_hit(baba, 1) == 1);                                           /* the lethal request is held at 1 again, and counted */
        step(400, &ctx);
        CHECK(W.n.hits == 2 && W.n.died == 1 && life_of(baba) == 0 && death_started(baba));
        if (failures != before) fprintf(stderr, "   (gap: %s)\n", gap_name[gap]);
    }
    {   /* an accepted offer whose rule 48 is signed 0: the consent is gone, the world stops and forgets */
        const int before = failures;
        fresh();
        enemies_on(1);
        new_link();
        member2_accepted = 0;
        W.trace = 1;
        const uint64_t baba = baba_at(0xBA91, 2, 2, 3);
        join_settle();
        CHECK(lift_hit(baba, 1) == 1);
        step(300, &ctx);
        CoopWorldEnemyView v;
        CHECK(view_of(&W.world, 0xBA91, &v) && v.remaining == 100 && coop_ledger_total(&W.world.ledger, idof(0xBA91)) == 100);
        const int binds = bind_calls;
        log_clear();
        rule_bits = 0;
        step(500, &ctx);
        CHECK(!W.world.running && !W.world.kept && coop_ledger_total(&W.world.ledger, idof(0xBA91)) == 0);
        CHECK(!enemy_of(0xBA91) && !W.enemies_live && !pol_known(baba) && !pol_hold(baba) && policy_on_state == 0);
        CHECK(bound_policy == &life_policy && W.enemies_ok && bind_calls == binds);
        CHECK(logged_count("coop: world: the shared world stops: the room's rule is off") == 1 && logged_count("the Life policy is off") == 1 && !logged("the shared world waits"));
        rule_bits = 3;
        step(600, &ctx);
        CHECK(W.world.running && policy_on_state == 1 && pol_hold(baba) && enemy_of(0xBA91));
        CHECK(view_of(&W.world, 0xBA91, &v) && v.remaining == 200);              /* what the layer forgot is not counted: a start from nothing */
        if (failures != before) fprintf(stderr, "   (the rule signed 0 on an accepted offer)\n");
    }
    W.trace = 0;
    puts("PASS world game side: a gap in the room's offer holds the Babas as it holds the pots (the list and the Life policy's table dropped, the policy off but bound, the count kept, all back when the offer is accepted); a rule that is off on an accepted offer stops the Babas and forgets their count");
}

/* ---- a gameplay lock that is busy is no revoked capability (the seventh hold, h7: both games' logs said `the shared world waits: no durable ticket` and then `runs` about every
   15 s, 25 times in A's and 9 in B's: the ticket call only TRIES the engine's lock, and a lock the co-op thread held for a moment read as a ticket that was gone. Each flip made the
   layer drop its engines, so the owner election of a Baba started again, and turned the enemies' Life policy off for the refresh). The call now tells a busy lock (-1) from a ticket
   that is not there (0), and a refresh that finds the lock busy has no answer: the layer, the roster, the ticket, the decision's state and its trace stay as they were. */

static const char busy_waits[] = "coop: world: the shared world waits: no durable ticket: the gameplay lock stayed busy for 3 s";
static unsigned state_lines_said(void) { return logged_count("coop: world: the shared world "); }
static int owner_of(uint64_t hash, uint32_t *epoch) { return coop_owner_owner(&W.world.owner, idof(hash), epoch); }
static int same_room(const CoopWorldRoom *a, const CoopWorldRoom *b) {   /* (field by field: the struct has padding) */
    return a->bits == b->bits && a->self == b->self && !memcmp(a->session, b->session, sizeof a->session) && a->accepted == b->accepted && a->area == b->area &&
           a->status == b->status && a->holding == b->holding && a->difficulty == b->difficulty;
}

/* Both games in the room, this game's Link near a Deku Baba that the other game listed first (so it owned it) and whose body is far: after the wait this game asks and is handed it
   (owner: member 1, epoch 2). One of its two pots is broken by this game, and the Baba has taken a hit that is not lethal (100 of 200 units counted: its life has started). */
typedef struct { uint64_t baba, broken, standing, h_baba, h_broken, h_standing; uint32_t epoch; } BusyScene;
static BusyScene busy_scene(uint64_t hash) {
    BusyScene s = {0};
    fresh();
    enemies_on(0);
    new_link();
    W.trace = 1;
    s.h_broken = hash + 1, s.h_standing = hash + 2, s.h_baba = hash + 3;
    peer_lists(s.h_baba, 2);
    step(2500, &ctx);
    s.baba = baba_at(s.h_baba, 2, 2, 3.0f);
    s.broken = pot_at(s.h_broken, 1), s.standing = pot_at(s.h_standing, 5);
    body_have[2] = 1, body_pose[2].flags = COOP_POS_IN_WORLD, body_pose[2].pos[0] = 60, body_age = 100;
    snprintf(body_pose[2].area, sizeof body_pose[2].area, "TestField");
    step(12000, &ctx);
    CHECK(owner_of(s.h_baba, &s.epoch) == 1 && s.epoch == 2);
    CHECK(lift_hit(s.baba, 1) == 1);
    set_life(s.broken, 0);
    step(500, &ctx);
    CoopWorldEnemyView v;
    CHECK(W.n.hits == 1 && view_of(&W.world, s.h_baba, &v) && v.mine && v.remaining == 100 && coop_ledger_total(&W.world.ledger, idof(s.h_baba)) == 100);
    CHECK(W.n.breaks == 1 && breaks_held() == 1 && W.world.running && W.ticketed && policy_on_state == 1 && pol_hold(s.baba) && enemy_of(s.h_baba) && item_of(s.h_standing));
    log_clear();
    return s;
}

static void a_busy_lock_is_not_a_revoked_capability(void) {
    BusyScene s = busy_scene(0xBB10);
    const CoopWorldRoom room0 = W.world.room;
    const CoopGameplayTicket ticket0 = W.ticket;
    const unsigned walks = W.n.walks, applied = W.n.applied;
    uint32_t epoch = 0;
    CoopWorldEnemyView v;
    ticket_busy = 1;                                                             /* the engine's thread holds the gameplay lock: every ask says -1 ... */
    step(2000, &ctx);                                                            /* ... for 19 refreshes, and for 8 more below: 2.8 s in all, a little less than the bound (3 s) */
    CHECK(tries_busy >= 17 && W.busy_ms != 0);
    CHECK(state_lines_said() == 0 && !logged("the Life policy is "));            /* no waits, no runs: nothing is said (h7 said both about every 15 s) */
    CHECK(W.world.running && !W.world.kept && W.ticketed && W.said_state == WORLD_RUNS && !memcmp(&W.ticket, &ticket0, sizeof ticket0));
    CHECK(same_room(&W.world.room, &room0));                                     /* the layer's room is the last one told: its roster, its sessions, its area */
    CHECK(owner_of(s.h_baba, &epoch) == 1 && epoch == s.epoch);                  /* the owner engine did not start again: the Baba is this game's, at the same epoch */
    CHECK(policy_on_state == 1 && pol_hold(s.baba) && enemy_of(s.h_baba) && W.enemies_live && item_of(s.h_standing));   /* the Life policy is on, the listing stands */
    CHECK(W.n.walks >= walks + 17);                                              /* the walks went on, on the ticket it had */
    CHECK(coop_ledger_total(&W.world.ledger, idof(s.h_baba)) == 100 && breaks_held() == 1 && view_of(&W.world, s.h_baba, &v) && v.mine && v.remaining == 100);
    coop_world_break(&peer, idof(s.h_standing), now_ms);                         /* the world plays on: the other game breaks the pot that stands, and it is carried out */
    step(800, &ctx);
    CHECK(W.n.applied == applied + 1 && death_started(s.standing) && state_lines_said() == 0 && W.world.running && W.busy_ms != 0);
    ticket_busy = 0;                                                             /* the lock answers: the same room, nothing to say */
    step(300, &ctx);
    CHECK(W.busy_ms == 0 && state_lines_said() == 0 && owner_of(s.h_baba, &epoch) == 1 && epoch == s.epoch && W.world.running);
    /* the lock busy now and then (300 ms of every 1,500, the h7 pace, about three refreshes of fifteen) for 20 s: the world never flips */
    const unsigned tries = tries_busy;
    unsigned lost = 0;
    for (unsigned t = 0; t < 20000; t += 8) {
        ticket_busy = now_ms % 1500 < 300;
        step(8, &ctx);
        lost += !W.world.running || W.world.kept || !W.ticketed || !policy_on_state || W.said_state != WORLD_RUNS;
    }
    ticket_busy = 0;
    CHECK(tries_busy >= tries + 20 && lost == 0 && state_lines_said() == 0 && !logged("the Life policy is "));
    CHECK(owner_of(s.h_baba, &epoch) == 1 && epoch == s.epoch && coop_ledger_total(&W.world.ledger, idof(s.h_baba)) == 100 && breaks_held() == 2);   /* (this game's pot and the other game's) */
    puts("PASS world game side: a gameplay lock that is busy when the ticket is asked is no revoked capability: the world keeps running (no waits or runs line, the Baba's owner and epoch, the Life policy, the ledger, the breaks and the room as they were), through 2.8 s of it and a lock busy now and then");
}

/* A busy lock on a member's ticket is no answer either: the member stays in the roster. A lock that answers 0 for it later is a member that is not accepted. */
static void a_busy_member_ticket_keeps_the_member(void) {
    BusyScene s = busy_scene(0xBB30);
    uint32_t epoch = 0;
    CHECK((W.world.room.accepted >> 2 & 1) && W.world.room.session[2] == 202);
    const CoopWorldRoom room0 = W.world.room;
    member_ticket_busy = 1;                                                      /* only the members' tickets: the room's own is there */
    step(2000, &ctx);
    CHECK(tries_busy >= 15 && W.busy_ms != 0 && state_lines_said() == 0 && W.world.running && W.ticketed);
    CHECK(same_room(&W.world.room, &room0));                                     /* member 2 is still accepted, with its session, and nobody else is */
    CHECK(owner_of(s.h_baba, &epoch) == 1 && epoch == s.epoch && policy_on_state == 1);
    member2_accepted = 0;                                                        /* the member leaves while the lock is busy: no word of it ... */
    step(1000, &ctx);
    CHECK((W.world.room.accepted >> 2 & 1) && W.world.room.session[2] == 202 && state_lines_said() == 0 && W.world.running);
    member_ticket_busy = 0;                                                      /* ... until the lock answers: a real 0 takes it out of the roster, the world runs on */
    step(300, &ctx);
    CHECK(!(W.world.room.accepted >> 2 & 1) && W.world.room.session[2] == 0 && W.world.running && W.busy_ms == 0 && state_lines_said() == 0);
    puts("PASS world game side: a busy lock on a member's ticket keeps the member in the roster and the room as it was; a member that is really not accepted leaves it when the lock answers");
}

/* A lock that never answers is a ticket this game does not get: after 3 s in a row the world waits, and the trace says why. */
static void a_lock_that_stays_busy_makes_the_world_wait(void) {
    BusyScene s = busy_scene(0xBB20);
    uint32_t epoch = 0;
    ticket_busy = 1;
    step(2900, &ctx);
    CHECK(W.world.running && state_lines_said() == 0 && owner_of(s.h_baba, &epoch) == 1 && epoch == s.epoch);   /* (as for any busy lock, below the bound) */
    step(600, &ctx);                                                             /* 3.5 s of a lock that never answers */
    CHECK(W.world.kept && !W.world.running && !W.ticketed && W.said_state == WORLD_WAITS);
    CHECK(has_line(busy_waits) && state_lines_said() == 1);
    CHECK(breaks_held() == 1 && coop_ledger_total(&W.world.ledger, idof(s.h_baba)) == 100);   /* a wait keeps the ledger */
    CHECK(!enemy_of(s.h_baba) && !W.enemies_live && policy_on_state == 0 && logged_count("the Life policy is off") == 1);
    const unsigned walks = W.n.walks;
    step(10000, &ctx);
    CHECK(W.n.walks == walks && state_lines_said() == 1 && W.world.kept && !W.world.running);   /* it goes on waiting, said once, and nothing is walked */
    ticket_busy = 0;
    step(600, &ctx);
    CoopWorldEnemyView v;
    CHECK(W.world.running && W.ticketed && W.busy_ms == 0 && logged_count("coop: world: the shared world runs") == 1 && state_lines_said() == 2);
    CHECK(breaks_held() == 1 && view_of(&W.world, s.h_baba, &v) && v.remaining == 100 && policy_on_state == 1);   /* and plays again with what it kept */
    puts("PASS world game side: a gameplay lock that stays busy for 3 s is taken for a ticket that is not there: the world waits (said once, with the reason), keeps its ledger, and runs again when the lock answers");
}

/* The bound, exactly (refresh called with its own clock): 3,000 ms of refreshes in a row that found the lock busy; the first one starts the count, a real answer ends it. */
static void the_busy_bound_is_three_seconds(void) {
    for (int which = 0; which < 4; which++) {                                    /* every ticket; the members' tickets; the third member's (the second one's was given first); the room's own alone */
        const int before = failures;
        fresh();
        W.trace = 1;
        CoopWorldRoom room;
        int *busy = which == 3 ? &own_ticket_busy : which ? &member_ticket_busy : &ticket_busy;
        const int on = which == 2 ? 3 : 1;
        const uint64_t t0 = now_ms + 1000;
        CHECK(refresh(now_ms, 1, &room) == 1 && W.ticketed && W.busy_ms == 0 && W.said_state == WORLD_RUNS);
        log_clear();
        *busy = on;
        CHECK(refresh(t0, 1, &room) == 0 && W.busy_ms == t0 && W.ticketed && W.said_state == WORLD_RUNS);   /* the first -1 starts the count and answers nothing */
        CHECK(refresh(t0 + 1500, 1, &room) == 0 && W.busy_ms == t0 && refresh(t0 + 2999, 1, &room) == 0 && W.ticketed && state_lines_said() == 0);
        CHECK(refresh(t0 + 3000, 1, &room) == 1);                                /* 3,000 ms: the lock is taken for a ticket that is not there */
        CHECK(room.holding == 1 && !room.bits && !room.accepted && room.self == 1 && room.session[1] == 101 && !W.ticketed && W.self == 1 && W.session == 101);
        CHECK(has_line(busy_waits) && state_lines_said() == 1 && W.said_state == WORLD_WAITS);
        CHECK(refresh(t0 + 3100, 1, &room) == 1 && room.holding == 1 && !W.ticketed && state_lines_said() == 1 && W.busy_ms == t0);   /* it goes on waiting, said once */
        *busy = 0;
        CHECK(refresh(t0 + 3200, 1, &room) == 1 && room.bits == 1 && !room.holding && W.ticketed && W.busy_ms == 0);
        CHECK(has_line("coop: world: the shared world runs") && state_lines_said() == 2);
        /* two stretches that are not one: a real answer between them ends the count */
        log_clear();
        const uint64_t t1 = t0 + 10000;
        *busy = on;
        CHECK(refresh(t1, 1, &room) == 0 && refresh(t1 + 2999, 1, &room) == 0);
        *busy = 0;
        CHECK(refresh(t1 + 3000, 1, &room) == 1 && W.busy_ms == 0 && room.bits == 1);
        *busy = on;
        CHECK(refresh(t1 + 3100, 1, &room) == 0 && W.busy_ms == t1 + 3100 && refresh(t1 + 3100 + 2999, 1, &room) == 0 && W.ticketed && state_lines_said() == 0);
        if (failures != before) fprintf(stderr, "   (the %s)\n", which == 3 ? "room's own ticket alone" : which == 2 ? "third member's ticket" : which ? "members' tickets" : "tickets");
    }
    puts("PASS world game side: the busy bound is 3,000 ms of refreshes in a row (2,999 is not), for every ticket, the room's own alone and the members' (the first and a later one), and a real answer between two stretches ends the count");
}

/* No answer leaves the state of the decision as it was: nothing yet (the first refresh finds the lock busy), or a wait that the busy lock keeps. */
static void no_answer_leaves_everything_as_it_was(void) {
    CoopWorldRoom room;
    fresh();
    W.trace = 1;
    W.self = 0, W.session = 0;
    ticket_busy = 1;
    CHECK(refresh(now_ms, 1, &room) == 0 && !W.ticketed && W.self == 0 && W.session == 0 && W.said_state == WORLD_UNSAID && !W.area[0] && logged_count("coop: world: ") == 0);
    fresh();
    W.trace = 1;
    offer_accepted = 0;                                                          /* the room waits for its acceptance ... */
    CHECK(refresh(now_ms, 1, &room) == 1 && room.holding == 1 && W.said_state == WORLD_WAITS && state_lines_said() == 1);
    offer_accepted = 1, ticket_busy = 1;                                         /* ... it is accepted, and the lock is busy: no word yet, so it still waits, and says nothing */
    log_clear();
    CHECK(refresh(now_ms + 100, 1, &room) == 0 && W.said_state == WORLD_WAITS && !W.ticketed && state_lines_said() == 0);
    ticket_busy = 0;
    CHECK(refresh(now_ms + 200, 1, &room) == 1 && room.bits == 1 && W.ticketed && has_line("coop: world: the shared world runs") && state_lines_said() == 1);
    puts("PASS world game side: a refresh that finds the lock busy changes and says nothing: not the first one, and not the one after a wait; the world runs when the lock answers");
}

/* A real 0 is still a ticket that is not there: the world waits, says so at once and drops its engines (the owner election, the listing, the Life policy), and the ledger stays. */
static void a_real_missing_ticket_still_waits_and_drops_only_the_engines(void) {
    BusyScene s = busy_scene(0xBB40);
    ticket_missing = 1;
    step(1000, &ctx);
    CHECK(logged_count("coop: world: the shared world waits: no durable ticket") == 1 && state_lines_said() == 1 && !logged("gameplay lock"));
    CHECK(W.world.kept && !W.world.running && !W.ticketed && W.said_state == WORLD_WAITS && W.busy_ms == 0 && tries_busy == 0);
    CHECK(owner_of(s.h_baba, NULL) == 0 && !enemy_of(s.h_baba) && !W.enemies_live && policy_on_state == 0);   /* the engines are gone ... */
    CHECK(breaks_held() == 1 && coop_ledger_total(&W.world.ledger, idof(s.h_baba)) == 100);   /* ... the ledger is not */
    ticket_missing = 0;
    step(600, &ctx);
    CoopWorldEnemyView v;
    CHECK(W.world.running && W.ticketed && state_lines_said() == 2 && breaks_held() == 1 && view_of(&W.world, s.h_baba, &v) && v.remaining == 100 && policy_on_state == 1);
    puts("PASS world game side: a ticket that is really not there (0) still makes the world wait at once and drop its engines, and forget nothing else");
}

/* A closed gate ends a count of busy refreshes as it ends the listing: a lock that was busy for 2.5 s before a menu is not busy for 3 s a second and a half after it. */
static void a_closed_gate_ends_the_busy_count(void) {
    BusyScene s = busy_scene(0xBB50);
    ticket_busy = 1;
    step(2500, &ctx);
    CHECK(W.busy_ms != 0 && W.world.running);
    closed_for(1000);                                                            /* a menu: the gate's own wait */
    CHECK(W.world.kept && !W.world.running && W.busy_ms == 0);
    reopened();
    step(1500, &ctx);                                                            /* the lock is still busy: no answer, so the world is still waiting; 1.5 s of it, not 5 */
    CHECK(W.world.kept && !W.world.running && !logged("gameplay lock") && W.busy_ms != 0);
    ticket_busy = 0;
    step(600, &ctx);
    CoopWorldEnemyView v;
    CHECK(W.world.running && breaks_held() == 1 && view_of(&W.world, s.h_baba, &v) && v.remaining == 100 && W.busy_ms == 0);
    puts("PASS world game side: a closed gate ends the count of busy refreshes: the lock is not taken for gone 3 s after a menu that came in the middle of it");
}

int main(int argc, char **argv) {
    (void)argc, (void)argv;
    regions[0].mem = calloc(1, regions[0].size), regions[1].mem = calloc(1, regions[1].size);
    the_sys = galloc(0x1000);
    st(0x84eb0d90ull, the_sys, 8);
    memset(&view, 0, sizeof view);
    view.state = COOP_JOINED, view.self = 1, view.session = 101, view.n = 2;
    view.member[0].id = 1, view.member[0].session = 101, view.member[0].compat = COOP_COMPAT_SAME;
    view.member[1].id = 2, view.member[1].session = 202, view.member[1].compat = COOP_COMPAT_SAME;
    memset(&ctx, 0, sizeof ctx);
    ctx.x[1] = 0x11, ctx.x[31] = 0x7000;
    link_actor = galloc(0x400);
    start_and_off();
    consent_and_off();
    walk_and_classify();
    own_break();
    vanish();
    room_breaks();
    fallback_delete();
    idle_word_is_written();
    only_a_requested_death_stops_the_write();
    late_pot();
    refused_and_revoked();
    real_refusals_only();
    area_changes();
    stops_when_not_played();
    flood_of_breaks();
    room_for_items();
    late_member_is_given_the_set();
    waiting_forgets_when_it_should();
    policy_slot_taken();
    enemy_classification();
    bits_pick_the_kinds();
    policy_rules();
    two_players_hold();
    solo_and_withered();
    non_lethal_passes();
    other_games_total();
    write_rules();
    copy_dies_alone();
    room_kills_the_copy();
    delete_fallback_enemy();
    hand_over();
    handed_to_the_other_game();
    copy_kills_by_totals();
    respawn();
    registry_census();
    census_tables();
    census_beyond_the_cap();
    census_depth();
    boss_first_sight_and_changes();
    boss_is_one_exact_name();
    boss_odd_facts_are_said();
    boss_line_needs_the_trace();
    boss_first_line_starts_the_second();
    boss_line_follows_the_walk();
    boss_state_follows_the_world();
    changes_are_logged();
    last_sight_when_it_leaves();
    walk_period();
    summary_carries_the_census();
    a_closed_gate_keeps_what_the_game_knew();
    a_closed_gate_while_the_room_waits();
    a_gate_closed_for_a_minute_forgets();
    an_open_tick_cancels_the_timer();
    a_flicker_costs_one_refresh();
    an_area_change_while_closed_invents_no_break();
    a_hard_stop_forgets_at_once();
    breaks_held_is_said();
    a_closed_gate_drops_the_babas();
    summary_says_the_enemies();
    forty_enemies();
    sharing_ends();
    consent_and_off_enemies();
    ring_is_bounded();
#ifndef _WIN32
    policy_threads();
#endif
    decision_table();
    a_gap_in_the_offer_keeps_the_breaks();
    the_h5_sequence();
    an_accepted_rule_that_is_off_forgets_at_once();
    each_change_of_state_is_said_once();
    a_closed_gate_and_its_end_are_said_once();
    breaks_held_changes_are_said();
    a_gap_in_the_offer_holds_the_babas();
    a_busy_lock_is_not_a_revoked_capability();
    a_busy_member_ticket_keeps_the_member();
    a_lock_that_stays_busy_makes_the_world_wait();
    the_busy_bound_is_three_seconds();
    no_answer_leaves_everything_as_it_was();
    a_real_missing_ticket_still_waits_and_drops_only_the_engines();
    a_closed_gate_ends_the_busy_count();
    if (failures) {
        fprintf(stderr, "FAIL: %d checks\n", failures);
        return 1;
    }
    puts("PASS: the shared world's game side");
    return 0;
}
