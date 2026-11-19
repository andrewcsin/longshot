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
enum { FN_DELETE, FN_LOCK, FN_UNLOCK, FN_DEATH, FNS };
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
static void fake_death_request(Ctx *c);
static void fake_life_step(Ctx *c);
static A64Fn a64_lookup(uint64_t addr) {
    if (addr == 0x800c6490ULL) return missing_fn == FN_DELETE ? NULL : fake_delete;
    if (addr == 0x803c8bb0ULL) return missing_fn == FN_DEATH ? NULL : fake_death_request;
    if (addr == 0x804bd8c0ULL) return fake_life_step;
    if (addr == 0x851047f0ULL) return fake_lock;
    if (addr == 0x851048a0ULL) return fake_unlock;
    return NULL;
}

/* ---- the game's actors: a system whose tree is a chain of entries (+8 the node: left at +0, right at +8 of it; +40 the actor; +56 the next) */
enum { E_NODE = 8, E_ACTOR = 40, E_NEXT = 56, E_SIZE = 64 };
static uint64_t the_sys, last_node;
static uint64_t ev_events;   /* the event manager's object ([[0x84c9e090]]): +104 is the event that plays now, 0 for none (the adapter's boss death waits for it) */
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

/* The game's Death_Request(death, reason, arg, force) (f_803c8bb0): it starts a death on the Death component it is given. death_mode 0: the game accepts (bit 14 of the death word, the
   actor's death starts, the answer is 1); 1: it refuses (nothing changes, the answer is 0). Every call is kept. */
typedef struct { uint64_t death, reason, arg, force, at; } DeathCall;
static DeathCall death_call[64];
static unsigned life_step_calls, life_step_seen[16];   /* the game's Life step (the test switch calls it): the calls and the hit amount each saw at +0x228 */
static int life_step_guarded, life_step_kills;   /* life_step_kills: the game's Life step starts the actor's death itself when the cell reaches 0 (its own Death_Request) */
static unsigned life_step_guard_after;           /* the guard starts after this many calls (0: it does not) */
static unsigned death_calls_n;
static int death_mode;
static void fake_death_request(Ctx *c) {
    calls[FN_DEATH]++;
    CHECK(!(c->x[31] & 15));
    if (death_calls_n < 64) death_call[death_calls_n] = (DeathCall){c->x[0], c->x[1], c->x[2], c->x[3], now_ms};
    death_calls_n++;
    uint64_t answer = 0;
    if (death_mode == 0)
        for (unsigned i = 0; i < nactors; i++)
            if (actors[i].actor && actors[i].death == c->x[0]) dying(actors[i].actor), answer = 1;
    c->x[0] = answer;
    clobber(c);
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
static int damage_rule = -1;       /* rule 52: -1 for absent, else its value */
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
        if (damage_rule >= 0) coop_feature_set(&out->rules, COOP_RULE_DAMAGE, damage_rule);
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
/* down but not out's guard (host/oot_coop_downed.c): the policy asks it first; the stand-in answers for the cell the fixture names */
static uint64_t downed_cell;
static uint32_t downed_answer;
static unsigned downed_asked;
int hos_oot_coop_downed_life(const OotCoopLifeChange *ch, uint32_t *answer) {
    downed_asked++;
    if (!downed_cell || ch->cell != downed_cell) return 0;
    *answer = downed_answer;
    return 1;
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
static uint32_t peer_base[64], peer_flags[64];
static unsigned peer_n;
static int peer_ready[64];       /* a boss it lists: its game says its copy is in the fight */

static void peer_start(const char *area) {
    const CoopWorldSink s = {peer_datagram, peer_event, NULL, NULL};
    coop_world_init(&peer, &s);
    memset(&peer_room, 0, sizeof peer_room);
    peer_room.bits = (rule_bits & 35) && !(rule_bits & ~35u) ? rule_bits : 1, peer_room.self = 2, peer_room.area = area_token(area);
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
            for (unsigned i = 0; i < peer_n; i++) {
                coop_world_enemy_list(&peer, (CoopObjectId){0, peer_hash[i]}, peer_base[i], peer_flags[i], now_ms);
                if (peer_ready[i]) coop_world_enemy_ready(&peer, (CoopObjectId){0, peer_hash[i]}, 1, now_ms);
            }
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
    playing = 1, temporary = 0, offer_accepted = 1, member2_accepted = 1, rule_bits = 1, difficulty_rule = -1, damage_rule = -1, offer_present = 1, offer_has_rules = 1, ticket_missing = 0;
    DM.pct = DM.carry = 0, W.damage_rule = 0;
    ticket_busy = member_ticket_busy = own_ticket_busy = 0, tries_busy = 0;
    snprintf(map_name, sizeof map_name, "TestField");
    outn = to_adapter_n = 0, deletes = 0, sent_to_others = 0, sent_total = 0, dispatch_refused = 0, dispatch_busy = 0, event_full = 0;
    policy_on_state = policy_on_calls = policy_on_ever = 0, peer_n = 0, snapshot_calls = 0, body_age = 0, death_mode = 0, death_calls_n = 0, life_step_calls = 0, life_step_guarded = 0, life_step_kills = 0, life_step_guard_after = 0, W.test_n = 0, W.test_death = 0, W.ltest_n = 0, W.ltest_i = 0, W.ltest_start_ms = 0;
    if (ev_events) st(ev_events + 104, 0, 8);   /* no event plays */
    memset(body_have, 0, sizeof body_have);
    W.share = 1;
    hos_oot_coop_world_tick(1, 0);   /* (an open tick: no closed gate is being timed from an earlier case) */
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
    hos_oot_coop_world_tick(1, 0);                                               /* playing: nothing */
    CHECK(W.world.running);
    hos_oot_coop_world_tick(0, 0);                                               /* the gate closes (a menu, a pause, a load): the layer waits, the items are dropped */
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
static void peer_lists(uint64_t hash, uint32_t base) { peer_hash[peer_n] = hash, peer_base[peer_n] = base, peer_flags[peer_n] = 0, peer_ready[peer_n++] = 0; }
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

/* The game's own Life step (f_804bd8c0, x0 the Life component) as far as the test switch needs it: the damage terms it adds into the total include the hit amount at +0x228 of the component, and the
   one damage site goes through the policy exactly as lift_hit does. life_step_guarded: the step skips the damage (bit 8 of +0x1d18: the hit-state bytes say the actor is guarded). Every call is kept. */
static void fake_life_step(Ctx *c) {
    CHECK(!(c->x[31] & 15));
    const uint64_t life = c->x[0];
    const uint32_t amount = (uint32_t)ld(life + 0x228, 4);
    if (life_step_calls < 16) life_step_seen[life_step_calls] = amount;
    life_step_calls++;
    if (!(life_step_guarded || (life_step_guard_after && life_step_calls > life_step_guard_after)) && amount) {
        const uint64_t actor = ld(life + 0x18, 8);
        if (actor == link_actor) {   /* Link's own component: the damage hook (host/oot_damage.c) scales the hit by rule 52's percentage, with the carry, and the life falls by what it returns (Protect hearts off) */
            FakeActor *lf = fake_find(actor);
            const uint32_t before = (uint32_t)ld(lf->cell + 8, 4), taken = hos_oot_coop_world_damage(amount);
            st(lf->cell + 8, taken >= before ? 0 : before - taken, 4);
        } else {
            lift_hit(actor, amount);
            if (life_step_kills && life_of(actor) <= 0) dying(actor);
        }
    }
    clobber(c);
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

/* the test switch is read from the environment when the world starts, and from nowhere else */
static void gohma_test_hits_are_read_from_the_environment(void) {
    __atomic_store_n(&W.on, 0, __ATOMIC_RELEASE);
    gameplay = (CoopGameplay){0};
    registered = 0;
    setenv("HOS_COOP_TEST_BOSS_HIT", "3@1,4@2", 1);
    setenv("HOS_COOP_TEST_BOSS_DEATH", "step", 1);
    setenv("HOS_COOP_TEST_LINK_HIT", "4@1,8@2", 1);
    log_clear();
    hos_oot_coop_world_start();
    CHECK(W.on && W.test_n == 2 && W.test[0].points == 3 && W.test[1].at_s == 2 && logged("coop: test: HOS_COOP_TEST_BOSS_HIT is on: 2 hits"));
    CHECK(W.test_death == TEST_DEATH_STEP && logged("coop: test: HOS_COOP_TEST_BOSS_DEATH is on"));
    CHECK(W.ltest_n == 2 && W.ltest[0].points == 4 && W.ltest[1].points == 8 && W.ltest[1].at_s == 2 && logged("coop: test: HOS_COOP_TEST_LINK_HIT is on: 2 hits"));
    unsetenv("HOS_COOP_TEST_BOSS_HIT");
    unsetenv("HOS_COOP_TEST_BOSS_DEATH");
    unsetenv("HOS_COOP_TEST_LINK_HIT");
    __atomic_store_n(&W.on, 0, __ATOMIC_RELEASE);
    gameplay = (CoopGameplay){0};
    registered = 0;
    hos_oot_coop_world_start();
    CHECK(W.on && W.test_n == 0 && W.test_death == TEST_DEATH_ASK && W.ltest_n == 0);   /* not set: no hit, the death asked as before, no hit on Link */
    puts("PASS world game side: the test switch is read from HOS_COOP_TEST_BOSS_HIT when the world starts, and is off when it is not set");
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
    /* down but not out's guard is asked first: a loss on the cell it names is its answer, whatever the table says; any other cell is the table's */
    downed_cell = 0xD0D0, downed_answer = 9;
    ch.before = 8, ch.requested = 0, ch.cell = 0xD0D0, ch.owner = baba;
    downed_asked = 0;
    CHECK(p->before(&ch, p->user) == 9 && downed_asked == 1);
    ch.cell = f->cell;
    CHECK(p->before(&ch, p->user) == 1 && downed_asked == 2);                   /* the listed Baba's own hold, as before */
    downed_cell = 0;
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

static void a_hit_before_the_owners_percentage_says_so(void) {
    /* the other game owns the Baba and its life has not started: this game's first hit counts at this game's own count (140%, two players) and its line says it is provisional; the owner's life starts with
       that total and its seed brings the owner's percentage (the same one), after which a hit's line says nothing of it */
    fresh();
    enemies_on(1);
    new_link();
    W.trace = 1;
    peer_lists(0xCE11, 4);
    step(2500, &ctx);
    const uint64_t baba = baba_at(0xCE11, 4, 4, 3);
    step(1000, &ctx);
    CoopWorldEnemyView v, pv;
    CHECK(view_of(&W.world, 0xCE11, &v) && v.owner == 2 && !v.mine && !v.started && v.pct == 140 && v.provisional);
    CHECK(lift_hit(baba, 2) == 2);                                               /* (4 to 2: not lethal, as the game wanted it) */
    step(300, &ctx);
    CHECK(W.n.hits == 1 && view_of(&W.world, 0xCE11, &v) && v.total == 142 && v.remaining == 258 && v.started);
    CHECK(logged("coop: world: enemy 000000000000ce11: a hit of 2 points counts 142 units at 140% (2 players in the area): 258 of 400 units left (provisional: this game does not own it and the owner's percentage has not reached it)"));
    step(500, &ctx);
    CHECK(coop_world_enemy_view(&peer, idof(0xCE11), &pv) && pv.mine && pv.started && pv.pct == 140);   /* the owner's life started with this game's total */
    CHECK(view_of(&W.world, 0xCE11, &v) && v.started && !v.provisional && v.pct == 140 && W.world.stats.seeds_taken == 1);
    CHECK(W.world.stats.hits_provisional == 1 && W.world.stats.pct_replaced == 0);
    lift_hit(baba, 1);
    step(300, &ctx);
    CHECK(W.n.hits == 2 && logged("a hit of 1 points counts 71 units at 140% (2 players in the area): 187 of 400 units left") && !logged("187 of 400 units left (provisional"));
    W.trace = 0;
    puts("PASS world game side: a hit counted before the owner's percentage reached this game says so in its line (the owner's seed ends it), and the next hit's line does not");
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
    hos_oot_coop_world_tick(0, 0);                                               /* the game is not played: the layer stops and forgets */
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
        hos_oot_coop_world_tick(0, 0);
    }
}
/* The gate opens again: the present says so, and Link's next update brings the room back. */
static void reopened(void) {
    playing = 1;
    hos_oot_coop_world_tick(1, 0);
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
    hos_oot_coop_world_tick(0, 0);                                               /* the first closed tick starts the timer */
    const uint64_t since = now_ms;
    CHECK(W.world.kept && breaks_held() == 1);
    now_ms = since + 59999;
    hos_oot_coop_world_tick(0, 0);
    CHECK(W.world.kept && !W.world.running && breaks_held() == 1 && !logged("shared world stops"));   /* a millisecond short of a minute: still waiting */
    now_ms = since + 60000;
    hos_oot_coop_world_tick(0, 0);
    CHECK(!W.world.kept && !W.world.running && breaks_held() == 0);              /* a minute: stopped and forgotten, as it was before */
    CHECK(line_has("the game was not played for 60 s: the shared world stops and forgets", "breaks held 1"));
    hos_oot_coop_world_tick(0, 0);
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
    hos_oot_coop_world_tick(0, 0);
    const uint64_t since = now_ms;
    CHECK(policy_on_state == 0 && !pol_hold(b2) && !enemy_of(0xBA02) && W.world.kept);
    now_ms = since + 60000;
    hos_oot_coop_world_tick(0, 0);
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
    hos_oot_coop_world_tick(0, 0);
    CHECK(!W.world.kept && breaks_held() == 0 && logged_count("coop: world: breaks held 1 -> 0") == 1);
    hos_oot_coop_world_tick(1, 0);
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

/* ---- Queen Gohma shared (round 3's adapter): bit 32 of rule 48 lists her in the Deku Tree, her game says when its own copy is in the fight, the cell of her Life is the room's remainder, and
   her death is the game's own (Death_Request on her Death component), asked when the room has killed her or all her life is counted, never a write of her life and never a delete */

#define DEKU "InsideTheDekuTree"
enum { V_DORMANT = 0x1, V_PRE = 0x8, V_HANG = 0xc, V_LAND = 0xf };   /* her brain verbs as the third observation read them: outside her room, the pre-battle hang, the hanging battle, the next */
static uint64_t gohma_at(uint64_t hash, uint32_t verb) { return add_boss(BOSS, hash, 21, 21, 4, 6, 0, 0, verb); }
static void gohma_room_in(const char *map, unsigned bits, int difficulty) {
    fresh();
    snprintf(map_name, sizeof map_name, "%s", map);
    rule_bits = bits, difficulty_rule = difficulty;
    peer_start(map);
    new_link();
    W.trace = 1;
}
static void gohma_room(unsigned bits, int difficulty) { gohma_room_in(DEKU, bits, difficulty); }
static void peer_boss(uint64_t hash, int ready) { peer_hash[peer_n] = hash, peer_base[peer_n] = 21, peer_flags[peer_n] = COOP_OBJ_BOSS, peer_ready[peer_n++] = ready; }
static int gohma_view(uint64_t hash, CoopWorldEnemyView *v) { return view_of(&W.world, hash, v); }
static void event_plays(int on) { st(ev_events + 104, on ? 0x1234 : 0, 8); }
/* Her intro ends: the copy is seen in its pre-battle hang, then in the fight */
static void gohma_wakes(uint64_t g) {
    boss_verb(g, V_PRE);
    step(300, &ctx);
    boss_verb(g, V_HANG);
    step(300, &ctx);
}

static void gohma_is_listed_by_bit_32_in_her_map(void) {
    CoopWorldEnemyView v;
    gohma_room(32, 0);                                                           /* bit 32 alone: her, and no Baba */
    const uint64_t g = gohma_at(0xD401, V_PRE);
    baba_at(0xD402, 2, 2, 3);
    join_settle();
    CHECK(coop_world_on(&W.world, COOP_WORLD_BOSSES) && !coop_world_on(&W.world, COOP_WORLD_ENEMIES));
    CHECK(W.n.e_listed == 1 && enemy_of(0xD401) && !enemy_of(0xD402));
    CHECK(gohma_view(0xD401, &v) && v.boss && !v.ready && v.base == 2100 && v.remaining == 2100 && !v.started && v.owner == 0 && !v.mine);   /* (unready: nobody owns her) */
    CHECK(policy_on_state == 1 && pol_known(g) && pol_hold(g));
    CHECK(logged("coop: world: lists a boss at 6.00 0.00 0.00 (placement 000000000000d401, life 21 of 21, brain verb 0x8)") && !logged("lists an enemy"));
    CHECK(ctx.x[1] == 0x11 && ctx.x[31] == 0x7000);                              /* (the registers are as they were) */
    gohma_room(2, 0);                                                            /* bit 2 alone: the Baba, not her */
    gohma_at(0xD411, V_PRE), baba_at(0xD412, 2, 2, 3);
    join_settle();
    CHECK(W.n.e_listed == 1 && enemy_of(0xD412) && !enemy_of(0xD411));
    gohma_room(34, 0);                                                           /* both: each in its own class */
    gohma_at(0xD421, V_PRE), baba_at(0xD422, 2, 2, 3);
    join_settle();
    CHECK(W.n.e_listed == 2 && gohma_view(0xD421, &v) && v.boss && gohma_view(0xD422, &v) && !v.boss);
    gohma_room(1, 0);                                                            /* breakables only: nothing of her, and no policy */
    gohma_at(0xD431, V_PRE);
    join_settle();
    CHECK(W.n.e_listed == 0 && !enemy_of(0xD431) && policy_on_calls == 0);
    static const char *const elsewhere[] = {"DreamWorld", "TestField", "InsideTheDekuTreeX", "InsideTheDeku", "insidethedekutree", ""};
    for (unsigned i = 0; i < sizeof elsewhere / sizeof *elsewhere; i++) {        /* only the Deku Tree's map: the Dream World's rematch is another fight */
        gohma_room_in(elsewhere[i], 32, 0);
        gohma_at(0xD440 + i, V_PRE);
        join_settle();
        CHECK(W.n.e_listed == 0 && !enemy_of(0xD440 + i));
        if (W.n.e_listed) fprintf(stderr, "   (a Gohma listed in the map \"%s\")\n", elsewhere[i]);
    }
    gohma_room(32, 0);                                                           /* her name exactly: not her egg, a display actor, a larva, another boss or a name that only starts like hers */
    add_boss("Enemy_DungeonBoss_Gohma_Egg", 0xD451, 1, 1, 4, 1, 0, 0, V_PRE);
    add_boss("Enemy_DungeonBoss_Gohma_Dictionary", 0xD452, 21, 21, 4, 2, 0, 0, V_PRE);
    add_boss("Enemy_Gohma_Larva", 0xD453, 2, 2, 4, 3, 0, 0, V_PRE);
    add_boss("Enemy_DungeonBoss_Dodongo", 0xD454, 21, 21, 4, 4, 0, 0, V_PRE);
    add_boss("Enemy_DungeonBoss_GohmaX", 0xD455, 21, 21, 4, 5, 0, 0, V_PRE);
    add_boss("enemy_dungeonboss_gohma", 0xD456, 21, 21, 4, 6, 0, 0, V_PRE);
    join_settle();
    CHECK(W.n.e_listed == 0);
    for (unsigned i = 0; i < 6; i++) CHECK(!enemy_of(0xD451 + i));
    gohma_room(32, 0);                                                           /* a Gohma that is not a placed, whole, living one in the map */
    add_boss(BOSS, ~0ULL, 21, 21, 4, 1, 0, 0, V_PRE);                            /* an actor the game made: no placement */
    add_boss(BOSS, 0, 21, 21, 4, 2, 0, 0, V_PRE);                                /* a record with no hash at all */
    add_boss(BOSS, 0xD462, 21, 21, 3, 3, 0, 0, V_PRE);                           /* not in the map yet */
    const uint64_t nolife = gohma_at(0xD463, V_PRE), nodeath = gohma_at(0xD464, V_PRE), nomax = gohma_at(0xD465, V_PRE), zero = gohma_at(0xD466, V_PRE), huge = gohma_at(0xD467, V_PRE);
    st(fake_find(nolife)->life, 0, 8);                                           /* a life component that is not a life component */
    boss_part(nodeath, 0x1c0, 0);                                                /* no death component */
    st(fake_find(nomax)->life + 0x1c18, 0, 8);                                   /* no pointer to the maximum cell: her life is not a base to take from what she has now */
    boss_max(zero, 0);
    boss_max(huge, 5000);
    join_settle();
    CHECK(W.n.e_listed == 0);
    for (unsigned i = 0; i < 6; i++) CHECK(!enemy_of(0xD462 + i));
    gohma_room(32, 0);                                                           /* the game's own death routine is not in the image: she is not shared (the breakables and the Babas go on) */
    missing_fn = FN_DEATH;
    __atomic_store_n(&W.on, 0, __ATOMIC_RELEASE);
    gameplay = (CoopGameplay){0};
    registered = 0;
    log_clear();
    hos_oot_coop_world_start();
    CHECK(W.on && logged("the shared boss is off") && logged("death routine"));
    W.trace = 1;
    gohma_at(0xD471, V_PRE);
    join_settle();
    CHECK(W.n.e_listed == 0 && !enemy_of(0xD471));
    missing_fn = -1;
    __atomic_store_n(&W.on, 0, __ATOMIC_RELEASE);
    gameplay = (CoopGameplay){0};
    registered = 0;
    hos_oot_coop_world_start();
    CHECK(W.on && W.enemies_ok);
    puts("PASS world game side: bit 32 lists Queen Gohma (her exact name, a placed one in the Deku Tree's map with a Life component and a readable maximum) as a boss, unready, with the Life policy on; bit 2 lists the Baba and not her; the Dream World, her egg, a display actor and other names are not her; without the game's death routine she is not shared");
}

static void gohma_ready_follows_her_brain(void) {
    CoopWorldEnemyView v;
    gohma_room(32, 0);                                                           /* outside her room, then the pre-battle hang, then the fight: ready, once */
    uint64_t g = gohma_at(0xD501, V_DORMANT);
    join_settle();
    CHECK(gohma_view(0xD501, &v) && !v.ready && v.owner == 0);
    boss_verb(g, V_PRE);
    step(1000, &ctx);
    CHECK(gohma_view(0xD501, &v) && !v.ready && v.owner == 0 && !logged("is in the fight") && W.n.e_listed == 1);
    boss_verb(g, V_HANG);
    step(300, &ctx);
    CHECK(gohma_view(0xD501, &v) && v.ready);
    CHECK(logged("coop: world: boss 000000000000d501: brain verb 0x8 -> 0xc: this game's copy is in the fight (ready)") && logged_count("is in the fight") == 1);
    step(2500, &ctx);
    CHECK(gohma_view(0xD501, &v) && v.ready && v.mine && logged_count("is in the fight") == 1 && W.n.b_ready == 1);   /* (elected once ready, and said once) */
    step(10000, &ctx);                                                           /* (the summary says it too) */
    CHECK(logged("coop: world: Queen Gohma: her copy told in the fight 1 times, her death asked 0 times (given up 0), the Life policy answered 0 losses with her cell as the room has it"));
    gohma_room(32, 0);                                                           /* the next verb the observation read, 0xf, is the fight too */
    g = gohma_at(0xD511, V_PRE);
    join_settle();
    boss_verb(g, V_LAND);
    step(300, &ctx);
    CHECK(gohma_view(0xD511, &v) && v.ready && logged("brain verb 0x8 -> 0xf: this game's copy is in the fight (ready)"));
    gohma_room(32, 0);                                                           /* first met already in the fight (the world was away): never seen asleep, so not ready; said once */
    g = gohma_at(0xD521, V_HANG);
    join_settle();
    CHECK(gohma_view(0xD521, &v) && !v.ready && v.owner == 0 && logged_count("never seen asleep") == 1);
    step(3000, &ctx);
    CHECK(gohma_view(0xD521, &v) && !v.ready && logged_count("never seen asleep") == 1);
    gohma_wakes(g);                                                              /* ... until it is seen asleep and then in the fight */
    CHECK(gohma_view(0xD521, &v) && v.ready);
    gohma_room(32, 0);                                                           /* outside her room straight to the fight: not asleep in it, not ready */
    g = gohma_at(0xD531, V_DORMANT);
    join_settle();
    boss_verb(g, V_HANG);
    step(1000, &ctx);
    CHECK(gohma_view(0xD531, &v) && !v.ready && logged("never seen asleep"));
    gohma_room(32, 0);                                                           /* any other verb after the hang is not the fight */
    g = gohma_at(0xD541, V_PRE);
    join_settle();
    static const uint32_t others[] = {0x0, 0x2, 0x7, 0x9, 0xb, 0xd, 0xe, 0x10, 0xffffffffu};
    for (unsigned i = 0; i < sizeof others / sizeof *others; i++) {
        boss_verb(g, others[i]);
        step(300, &ctx);
        CHECK(gohma_view(0xD541, &v) && !v.ready);
        boss_verb(g, V_PRE);
        step(300, &ctx);
    }
    boss_verb(g, V_HANG);
    step(300, &ctx);
    CHECK(gohma_view(0xD541, &v) && v.ready);
    gohma_room(32, 0);                                                           /* no brain component: no verb to read, never ready, and her line says so */
    g = gohma_at(0xD551, V_PRE);
    boss_part(g, 0x188, 0);
    join_settle();
    step(3000, &ctx);
    CHECK(gohma_view(0xD551, &v) && !v.ready && logged("brain verb none)"));
    gohma_room(32, 0);                                                           /* the other game's copy is in the fight and owns her: an unready game is no owner */
    peer_boss(0xD561, 1);
    step(2500, &ctx);
    gohma_at(0xD561, V_PRE);
    step(2000, &ctx);
    CHECK(gohma_view(0xD561, &v) && !v.ready && v.owner == 2 && !v.mine);
    puts("PASS world game side: her copy is ready once it was seen in the pre-battle hang (verb 8) and is now in the fight (c or f), said once; never asleep, outside her room or another verb is not; an unready game owns nothing");
}

static void gohma_ready_is_latched_for_the_visit(void) {
    CoopWorldEnemyView v;
    gohma_room(32, 0);
    uint64_t g = gohma_at(0xD601, V_PRE);
    join_settle();
    gohma_wakes(g);
    step(2500, &ctx);
    CHECK(gohma_view(0xD601, &v) && v.ready && v.mine);
    boss_verb(g, 0x7), step(500, &ctx);                                          /* the fight goes through other verbs: still ready */
    CHECK(gohma_view(0xD601, &v) && v.ready);
    boss_verb(g, V_DORMANT), step(500, &ctx);
    CHECK(gohma_view(0xD601, &v) && v.ready);
    boss_verb(g, V_LAND), step(500, &ctx);
    CHECK(gohma_view(0xD601, &v) && v.ready);
    boss_verb(g, V_PRE), step(500, &ctx);                                        /* back in her pre-battle hang: not in the fight any more */
    CHECK(gohma_view(0xD601, &v) && !v.ready && logged("asleep again: not ready (a new visit)"));
    boss_verb(g, V_HANG), step(500, &ctx);
    CHECK(gohma_view(0xD601, &v) && v.ready);
    tree_remove(g);                                                              /* her actor leaves and a new one is put there: a new visit, asleep, not ready */
    step(700, &ctx);
    g = gohma_at(0xD601, V_DORMANT);
    step(500, &ctx);
    CHECK(gohma_view(0xD601, &v) && !v.ready && logged_count("is in the fight") == 2);
    gohma_room(32, 0);                                                           /* a closed gate (a menu, the intro): the world waits and keeps her ready */
    g = gohma_at(0xD611, V_PRE);
    join_settle();
    gohma_wakes(g);
    step(2500, &ctx);
    CHECK(gohma_view(0xD611, &v) && v.ready && v.mine);
    closed_for(5000);
    reopened();
    step(3000, &ctx);
    CHECK(gohma_view(0xD611, &v) && v.ready && pol_known(g) && pol_hold(g) && logged_count("is in the fight") == 1);
    gohma_room(32, 0);                                                           /* a minute of it: the world forgets, her copy is still in the fight: it is ready again */
    g = gohma_at(0xD621, V_PRE);
    join_settle();
    gohma_wakes(g);
    step(2500, &ctx);
    closed_for(65000);
    reopened();
    step(3000, &ctx);
    CHECK(gohma_view(0xD621, &v) && v.ready && pol_known(g) && v.mine);
    gohma_room(32, 0);                                                           /* no save is loaded (a hard stop): a new visit, she is first met in the fight and is not ready */
    g = gohma_at(0xD631, V_PRE);
    join_settle();
    gohma_wakes(g);
    step(2500, &ctx);
    CHECK(gohma_view(0xD631, &v) && v.ready);
    hos_oot_coop_world_end();
    playing = 1;
    hos_oot_coop_world_tick(1, 0);
    step(3000, &ctx);
    CHECK(gohma_view(0xD631, &v) && !v.ready && logged("never seen asleep"));
    gohma_room(32, 0);                                                           /* another map and back: a new visit (the copy there is not the one that was seen) */
    g = gohma_at(0xD641, V_PRE);
    join_settle();
    gohma_wakes(g);
    step(2500, &ctx);
    CHECK(gohma_view(0xD641, &v) && v.ready);
    snprintf(map_name, sizeof map_name, "TestField");
    step(1500, &ctx);
    snprintf(map_name, sizeof map_name, "%s", DEKU);
    step(3000, &ctx);
    CHECK(gohma_view(0xD641, &v) && !v.ready && logged("never seen asleep"));
    puts("PASS world game side: her readiness is latched for the visit (other verbs and the dormant one change nothing), ends when she is seen in the pre-battle hang again or a new actor takes her place, and stays through a closed gate and a minute's pause but not a hard stop");
}

/* Her Life, the room's: a hit counts exactly what her percentage says, her cell is what the room has left, and her game's own number never takes more of it */
static void gohma_hits_are_scaled_by_her_percentage(void) {
    CoopWorldEnemyView v, pv;
    gohma_room(32, 1);                                                           /* rule 51 on: two members list her, so her life is 200% */
    peer_boss(0xD701, 1);
    step(2500, &ctx);                                                            /* the other game's copy is in the fight and owns her */
    const uint64_t g = gohma_at(0xD701, V_PRE);
    step(300, &ctx);
    boss_verb(g, V_HANG);
    step(400, &ctx);
    CHECK(gohma_view(0xD701, &v) && v.ready && v.owner == 2 && v.pct == 200 && v.listers == 2 && v.base == 2100 && v.remaining == 2100 && !v.started);
    CHECK(policy_on_state == 1 && pol_hold(g));
    for (unsigned n = 1; n <= 12; n++) {                                         /* a hit of 1 counts 50 of 2100 units; her cell is ceil(remaining / 100): it falls every second hit */
        const int32_t want = (int32_t)((2100 - 50 * n + 99) / 100);
        CHECK(lift_hit(g, 1) == (uint32_t)want && life_of(g) == want);
        if (life_of(g) != want) fprintf(stderr, "   (hit %u: her cell reads %d, the room says %d)\n", n, (int)life_of(g), (int)want);
        step(250, &ctx);
        CHECK(gohma_view(0xD701, &v) && v.started && v.pct == 200 && v.total == 50 * n && v.remaining == 2100 - 50 * n);
    }
    CHECK(W.n.hits == 12 && W.n.lowered == 0 && life_of(g) == 15);               /* (the policy kept the cell: the walk never had to lower it) */
    CHECK(coop_world_enemy_view(&peer, idof(0xD701), &pv) && pv.total == 600 && pv.remaining == 1500);
    CHECK(logged("coop: world: boss 000000000000d701: a hit of 1 points counts 50 units at 200% (2 listers): 2050 of 2100 units left"));
    CHECK(logged("a hit of 1 points counts 50 units at 200% (2 listers): 2050 of 2100 units left (provisional: this game does not own it and the owner's percentage has not reached it)"));   /* the first: her owner's life had not started */
    CHECK(!logged("2000 of 2100 units left (provisional"));                      /* the second: the owner's percentage had come */
    set_life(g, 1);                                                              /* her cell is 1: a lethal hit is held there (it is not her death) */
    CHECK(lift_hit(g, 1) == 1 && life_of(g) == 1 && LP.held == 1);
    step(300, &ctx);
    CHECK(!death_started(g) && W.n.died == 0 && death_calls_n == 0 && gohma_view(0xD701, &v) && v.total == 650 && v.remaining == 1450);
    FakeActor *f = fake_find(g);                                                 /* what is not a loss is left alone: a heal, no change, and any other Life component */
    OotCoopLifeChange ch = {1, f->life, g, f->cell, 5, 9, 9, 4, 0};
    CHECK(bound_policy->before(&ch, bound_policy->user) == 9);
    ch.requested = 5, ch.after = 5, ch.delta = 0;
    CHECK(bound_policy->before(&ch, bound_policy->user) == 5);
    ch = (OotCoopLifeChange){1, f->life, link_actor, f->cell, 8, 2, 2, -6, 0};
    CHECK(bound_policy->before(&ch, bound_policy->user) == 2);
    puts("PASS world game side: at 200% (two members list her) a hit of 1 counts 50 of her 2100 units and her cell is ceil(remaining / 100), so it falls every second hit; a lethal hit is held at 1; a heal, no change and another Life component are left alone");
}

static void gohma_unready_hits_are_not_counted(void) {
    CoopWorldEnemyView v;
    gohma_room(32, 0);
    const uint64_t g = gohma_at(0xD711, V_PRE);
    join_settle();
    CHECK(lift_hit(g, 1) == 20 && life_of(g) == 20);                             /* her game's own number: nothing of the room's applies to a copy that is not in the fight */
    step(500, &ctx);
    CHECK(LP.losses == 0 && W.n.hits == 0 && gohma_view(0xD711, &v) && v.total == 0 && !v.started && life_of(g) == 20);
    set_life(g, 1);
    CHECK(lift_hit(g, 1) == 1 && life_of(g) == 1);                               /* a lethal hit is held at 1 all the same: a listed copy never dies of its own hit */
    step(500, &ctx);
    CHECK(!death_started(g) && W.n.died == 0 && death_calls_n == 0 && W.n.hits == 0 && gohma_view(0xD711, &v) && v.total == 0);
    puts("PASS world game side: a copy that is not in the fight has its hits left as the game made them, none counted, and a lethal one held at 1");
}

static void gohma_follows_the_totals_of_the_room_once_ready(void) {
    CoopWorldEnemyView v;
    gohma_room(32, 0);
    peer_boss(0xD721, 1);
    step(2500, &ctx);
    const uint64_t g = gohma_at(0xD721, V_PRE);
    step(300, &ctx);
    CHECK(coop_world_enemy_hit(&peer, idof(0xD721), 6, 0, now_ms) == 1500);      /* the other game's hits: 600 of her 2100 units */
    step(600, &ctx);
    CHECK(gohma_view(0xD721, &v) && v.total == 600 && v.started && !v.ready);
    CHECK(life_of(g) == 21 && W.n.lowered == 0);                                 /* a copy that is not in the fight keeps the life it has */
    boss_verb(g, V_HANG);
    step(300, &ctx);
    CHECK(life_of(g) == 15 && W.n.lowered == 1 && W.n.hits == 0);
    CHECK(logged("coop: world: enemy 000000000000d721: life written 15 (the room has 1500 units left)"));
    CHECK(coop_world_enemy_hit(&peer, idof(0xD721), 4, 0, now_ms) == 1100);
    step(400, &ctx);
    CHECK(life_of(g) == 11 && W.n.lowered == 2);
    set_life(g, 3);                                                              /* never raised */
    step(500, &ctx);
    CHECK(life_of(g) == 3 && W.n.lowered == 2);
    CHECK(coop_world_enemy_hit(&peer, idof(0xD721), 10, 0, now_ms) == 100);      /* a unit of her life left: the cell is 1, never 0 */
    step(500, &ctx);
    CHECK(life_of(g) == 1 && W.n.lowered == 3 && !death_started(g) && death_calls_n == 0 && W.n.died == 0);
    puts("PASS world game side: the other game's totals lower her copy's cell to ceil(remaining / 100) once her game says the copy is in the fight, never before, never up and never to 0");
}

static void gohma_dies_by_her_own_death_flow_when_the_room_kills_her(void) {
    for (int ready = 0; ready < 2; ready++) {                                    /* her copy asleep or in the fight: a listed copy dies either way */
        gohma_room(32, 0);
        const uint64_t h = 0xD731 + (uint64_t)ready;
        peer_boss(h, 1);
        step(2500, &ctx);
        const uint64_t g = gohma_at(h, V_PRE);
        step(500, &ctx);
        if (ready) boss_verb(g, V_HANG);
        step(1000, &ctx);
        CoopWorldEnemyView v;
        CHECK(gohma_view(h, &v) && v.owner == 2 && !death_started(g) && death_calls_n == 0);
        CHECK(coop_world_enemy_kill(&peer, idof(h), now_ms) == 1);               /* the owner's game killed her */
        step(500, &ctx);
        CHECK(coop_world_room_killed(&W.world, idof(h)));
        CHECK(death_calls_n == 1 && death_call[0].death == fake_find(g)->death && death_call[0].reason == 10 && death_call[0].arg == 0 && death_call[0].force == 0);
        CHECK(death_started(g) && W.n.died == 1 && life_of(g) == 21 && deletes == 0);   /* her own death routine: no write of her life, no delete */
        CHECK(logged("the room killed her: Death_Request asked (answer 1)"));
        step(3000, &ctx);
        CHECK(death_calls_n == 1 && W.n.kill_calls == 0 && W.n.kills == 0 && W.world.stats.kills_sent == 0 && deletes == 0 && !logged("killed here"));   /* (her own death flow is no kill to tell back) */
    }
    puts("PASS world game side: a kill the room made is carried out on her copy, asleep or in the fight, as one Death_Request on her Death component (reason 10), once, with no write of her life, no delete, and not told back");
}

static void gohma_death_waits_for_an_event_and_is_retried_but_never_deleted(void) {
    gohma_room(32, 0);                                                           /* an event plays in her game (a cutscene): the death waits and is asked when it ends */
    peer_boss(0xD741, 1);
    step(2500, &ctx);
    uint64_t g = gohma_at(0xD741, V_PRE);
    step(1000, &ctx);
    event_plays(1);
    CHECK(coop_world_enemy_kill(&peer, idof(0xD741), now_ms) == 1);
    step(5000, &ctx);
    CHECK(coop_world_room_killed(&W.world, idof(0xD741)) && death_calls_n == 0 && !death_started(g) && logged_count("her death waits: an event plays") == 1);
    event_plays(0);
    step(300, &ctx);
    CHECK(death_calls_n == 1 && death_started(g));
    gohma_room(32, 0);                                                           /* an event manager that cannot be read is not idle: the death waits for it */
    peer_boss(0xD745, 1);
    step(2500, &ctx);
    g = gohma_at(0xD745, V_PRE);
    step(1000, &ctx);
    const uint64_t holder = ld(0x84c9e090ull, 8);
    st(0x84c9e090ull, 0, 8);
    CHECK(coop_world_enemy_kill(&peer, idof(0xD745), now_ms) == 1);
    step(3000, &ctx);
    CHECK(death_calls_n == 0 && !death_started(g) && logged("her death waits: an event plays"));
    st(0x84c9e090ull, holder, 8);
    step(300, &ctx);
    CHECK(death_calls_n == 1 && death_started(g));
    gohma_room(32, 0);                                                           /* the game does not accept the request: asked about once a second for 10 s, then given up, and she is never deleted */
    death_mode = 1;
    peer_boss(0xD742, 1);
    step(2500, &ctx);
    g = gohma_at(0xD742, V_PRE);
    step(1000, &ctx);
    CHECK(coop_world_enemy_kill(&peer, idof(0xD742), now_ms) == 1);
    step(15000, &ctx);
    CHECK(death_calls_n >= 9 && death_calls_n <= 11 && !death_started(g) && deletes == 0 && logged_count("given up (she is never deleted)") == 1 && W.n.died == 0);
    CHECK(logged("her death did not start") && logged("she is never deleted"));
    const unsigned asked = death_calls_n;
    step(8000, &ctx);
    CoopWorldEnemyView still;
    CHECK(death_calls_n == asked && deletes == 0 && gohma_view(0xD742, &still) && still.killed);   /* (the room has her dead; her copy does not die: it is asked no more) */
    gohma_room(32, 0);                                                           /* a request that is accepted on the fourth try is the last */
    death_mode = 1;
    peer_boss(0xD743, 1);
    step(2500, &ctx);
    g = gohma_at(0xD743, V_PRE);
    step(1000, &ctx);
    CHECK(coop_world_enemy_kill(&peer, idof(0xD743), now_ms) == 1);
    for (unsigned t = 0; t < 8000 && death_calls_n < 3; t += 8) step(8, &ctx);
    CHECK(death_calls_n == 3 && !death_started(g));
    death_mode = 0;
    step(1500, &ctx);
    CHECK(death_calls_n == 4 && death_started(g));
    step(3000, &ctx);
    CHECK(death_calls_n == 4);
    gohma_room(32, 0);                                                           /* a copy whose own death has started already is not asked again */
    peer_boss(0xD744, 1);
    step(2500, &ctx);
    g = gohma_at(0xD744, V_PRE);
    step(1000, &ctx);
    boss_death(g, 0x4000);
    step(300, &ctx);
    CHECK(!pol_hold(g));                                                         /* (her death has started: nothing is held for her any more) */
    CHECK(coop_world_enemy_kill(&peer, idof(0xD744), now_ms) == 1);
    step(3000, &ctx);
    CHECK(coop_world_room_killed(&W.world, idof(0xD744)) && death_calls_n == 0 && deletes == 0);
    puts("PASS world game side: her death waits for an event, is asked about once a second for 10 s when the game does not take it, then given up with one line, and she is never deleted; a copy already dying is not asked");
}

static void gohma_forged_deaths_do_nothing(void) {
    CoopWorldEnemyView v;
    gohma_room(32, 0);
    const uint64_t h = 0xD751, g = gohma_at(h, V_PRE);
    join_settle();
    boss_verb(g, V_HANG);
    step(2500, &ctx);
    CHECK(gohma_view(h, &v) && v.mine && v.ready);                               /* her copy is in the fight, alone in the room: this game owns her */
    uint8_t b[96];
    CoopLedgerDeltaMsg d;
    memset(&d, 0, sizeof d);
    d.area = area_token(DEKU), d.kind = COOP_LEDGER_KILL, d.n = 1, d.e[0].id = idof(h), d.e[0].value = 1;
    const size_t n = coop_ledger_delta_pack(b, sizeof b, &d);
    CHECK(n > 0);
    event_fn(2, 202, ++event_id, b, n, NULL);                                    /* a kill from a member that is not her owner, with her totals short */
    step(1000, &ctx);
    CHECK(W.world.stats.kills_unproven == 1 && !coop_world_room_killed(&W.world, idof(h)) && death_calls_n == 0 && !death_started(g) && W.n.died == 0 && deletes == 0);
    const uint32_t refused = W.world.stats.refused;
    event_fn(2, 999, ++event_id, b, n, NULL);                                    /* one from a session that is not the roster's */
    step(500, &ctx);
    CHECK(W.world.stats.refused > refused && !coop_world_room_killed(&W.world, idof(h)) && death_calls_n == 0);
    d.e[0].id = idof(0xD752);                                                    /* a kill of something this game does not list */
    const size_t other = coop_ledger_delta_pack(b, sizeof b, &d);
    event_fn(2, 202, ++event_id, b, other, NULL);
    step(500, &ctx);
    CHECK(!coop_world_room_killed(&W.world, idof(0xD752)) && death_calls_n == 0);
    d.e[0].id = idof(h), d.area = area_token("TestField");                       /* one for another area */
    const size_t elsewhere = coop_ledger_delta_pack(b, sizeof b, &d);
    event_fn(2, 202, ++event_id, b, elsewhere, NULL);
    step(500, &ctx);
    CHECK(!coop_world_room_killed(&W.world, idof(h)) && death_calls_n == 0 && !death_started(g) && W.n.died == 0 && deletes == 0 && W.n.lowered == 0);
    step(3000, &ctx);
    CHECK(death_calls_n == 0 && life_of(g) == 21 && gohma_view(h, &v) && !v.killed && v.mine);
    puts("PASS world game side: a kill from a member that is not her owner with her totals short, from a session the roster does not have, for another placement or another area does nothing to her copy");
}

static void gohma_dies_when_all_her_life_is_counted(void) {
    CoopWorldEnemyView v;
    gohma_room(32, 0);                                                           /* the other game's hits reach her whole life: no kill word yet, the totals prove it: her copy dies, and this game tells the kill */
    peer_boss(0xD761, 1);
    step(2500, &ctx);
    uint64_t g = gohma_at(0xD761, V_PRE);
    step(300, &ctx);
    boss_verb(g, V_HANG);
    step(500, &ctx);
    CHECK(coop_world_enemy_hit(&peer, idof(0xD761), 21, 0, now_ms) == 0);
    step(600, &ctx);
    CHECK(death_calls_n == 1 && death_started(g) && W.n.died == 1 && life_of(g) == 21 && deletes == 0 && W.n.e_refused == 0);
    CHECK(logged("all her life is counted: Death_Request asked (answer 1)"));
    step(1000, &ctx);
    CHECK(W.n.kill_calls == 1 && W.n.kills == 1 && W.world.stats.kills_sent == 1 && coop_world_room_killed(&peer, idof(0xD761)));
    gohma_room(32, 0);                                                           /* this game owns her and lands the last point itself: held at 1, then the walk's death */
    g = gohma_at(0xD762, V_PRE);
    join_settle();
    gohma_wakes(g);
    step(2500, &ctx);
    CHECK(gohma_view(0xD762, &v) && v.mine && v.ready && v.pct == 100);
    for (unsigned n = 1; n <= 20; n++) {
        CHECK(lift_hit(g, 1) == 21 - n);
        step(250, &ctx);
    }
    CHECK(life_of(g) == 1 && !death_started(g) && death_calls_n == 0 && gohma_view(0xD762, &v) && v.remaining == 100);
    CHECK(lift_hit(g, 1) == 1 && life_of(g) == 1 && death_calls_n == 0);         /* the last point is held at 1: her death is not her own hit's */
    step(400, &ctx);
    CHECK(death_calls_n == 1 && death_started(g) && W.n.died == 1 && W.n.kills == 1 && W.world.stats.kills_sent == 1);
    CHECK(logged("all her life is counted: Death_Request asked") && logged("coop: world: enemy 000000000000d762: killed here: told to the room"));
    puts("PASS world game side: when the totals reach her whole life (the other game's hits, or this game's own last point held at 1) her copy's own death is asked once, and this game tells the kill, which the owner accepts");
}

static void gohma_late_joiner_is_seeded_and_not_made_to_fight_again(void) {
    CoopWorldEnemyView v, pv;
    gohma_room(32, 1);
    peer_boss(0xD771, 1);
    step(2500, &ctx);
    CHECK(coop_world_enemy_hit(&peer, idof(0xD771), 6, 400, now_ms) == 1950);    /* the other game's first hit starts her life at 400%: 6 points are 150 of 2100 units */
    step(300, &ctx);
    const uint64_t g = gohma_at(0xD771, V_DORMANT);                              /* this game's Link comes later: her copy is asleep, at full life */
    step(1500, &ctx);
    CHECK(gohma_view(0xD771, &v) && v.started && v.pct == 400 && v.total == 150 && v.remaining == 1950 && !v.ready && v.gen == 1);
    CHECK(W.world.stats.seeds_taken == 1 && life_of(g) == 21 && W.n.lowered == 0);   /* (its copy keeps full life until it is in the fight) */
    boss_verb(g, V_PRE);
    step(500, &ctx);
    boss_verb(g, V_HANG);
    step(300, &ctx);
    CHECK(gohma_view(0xD771, &v) && v.ready && life_of(g) == 20 && W.n.lowered == 1);   /* ceil(1950 / 100): as hurt as the room's, at once */
    CHECK(lift_hit(g, 4) == 19);                                                 /* a hit of 4 at 400% counts 100: 1850 left, her cell 19 */
    step(300, &ctx);
    CHECK(gohma_view(0xD771, &v) && v.total == 250 && v.remaining == 1850 && v.pct == 400 && v.gen == 1 && W.world.stats.resets_sent == 0);
    CHECK(coop_world_enemy_view(&peer, idof(0xD771), &pv) && pv.total == 250);
    gohma_room(32, 0);                                                           /* the other way: this game owns her, hurt; the other game lists her later and is told */
    const uint64_t a = gohma_at(0xD772, V_PRE);
    join_settle();
    gohma_wakes(a);
    step(2500, &ctx);
    CHECK(lift_hit(a, 6) == 15);
    step(500, &ctx);
    peer_boss(0xD772, 0);
    step(2000, &ctx);
    CHECK(coop_world_enemy_view(&peer, idof(0xD772), &pv) && pv.started && pv.total == 600 && pv.pct == 100 && !pv.ready && W.world.stats.seeds_sent == 1);
    puts("PASS world game side: a game that lists her later is given the totals and her percentage by the owner, keeps her copy's full life until it is in the fight and then lowers it to the room's at once; a late lister of this game's fight is told the same");
}

static void gohma_late_joiner_after_her_death_sees_her_die(void) {
    gohma_room(32, 0);
    peer_boss(0xD781, 1);
    step(2500, &ctx);
    CHECK(coop_world_enemy_kill(&peer, idof(0xD781), now_ms) == 1);              /* she died in the other game, before this one's Link came */
    step(500, &ctx);
    const uint64_t g = gohma_at(0xD781, V_PRE);                                  /* her copy here is asleep */
    step(12000, &ctx);                                                           /* (the sets are compared every 5 s) */
    CHECK(coop_ledger_killed(&W.world.ledger, idof(0xD781)) == 1 && death_calls_n == 1 && death_started(g) && W.n.died == 1 && deletes == 0);
    CHECK(W.n.kill_calls == 0 && W.world.stats.kills_sent == 0);
    puts("PASS world game side: a game whose Link comes after her death is told the kill and her copy dies its own way, once");
}

static void gohma_abandoned_fight_starts_over(void) {
    CoopWorldEnemyView v;
    gohma_room(32, 0);                                                           /* the other game fought her, then left; this game's copy is asleep at the door */
    peer_boss(0xD791, 1);
    step(2500, &ctx);
    CHECK(coop_world_enemy_hit(&peer, idof(0xD791), 6, 0, now_ms) == 1500);
    step(300, &ctx);
    const uint64_t g = gohma_at(0xD791, V_PRE);
    step(1500, &ctx);
    CHECK(gohma_view(0xD791, &v) && v.started && v.total == 600 && !v.ready && v.gen == 1 && life_of(g) == 21);
    member2_accepted = 0, peer_n = 0;
    step(19000, &ctx);
    CHECK(gohma_view(0xD791, &v) && v.gen == 1 && v.total == 600 && W.world.stats.resets_sent == 0);
    step(2500, &ctx);
    CHECK(gohma_view(0xD791, &v) && v.gen == 2 && !v.started && v.total == 0 && v.remaining == 2100 && !v.killed && W.world.stats.resets_sent == 1);
    CHECK(life_of(g) == 21 && death_calls_n == 0 && !death_started(g) && deletes == 0);   /* nothing is killed, her copy is as it was */
    CHECK(logged("her life restarted (generation 2)"));
    boss_verb(g, V_HANG);                                                        /* she wakes: a hit counts in the new life, from the whole of it */
    step(300, &ctx);
    CHECK(gohma_view(0xD791, &v) && v.ready);
    CHECK(lift_hit(g, 1) == 20);
    step(300, &ctx);
    CHECK(gohma_view(0xD791, &v) && v.gen == 2 && v.started && v.total == 100 && v.remaining == 2000);
    gohma_room(32, 0);                                                           /* a copy that is in the fight does not take a RESET: it is the fight */
    peer_boss(0xD792, 1);
    step(2500, &ctx);
    const uint64_t r = gohma_at(0xD792, V_PRE);
    step(300, &ctx);
    boss_verb(r, V_HANG);
    step(300, &ctx);
    CHECK(coop_world_enemy_hit(&peer, idof(0xD792), 6, 0, now_ms) == 1500);
    step(600, &ctx);
    CHECK(life_of(r) == 15 && gohma_view(0xD792, &v) && v.ready);
    member2_accepted = 0, peer_n = 0;
    step(30000, &ctx);
    CHECK(gohma_view(0xD792, &v) && v.gen == 1 && v.started && v.total == 600 && W.world.stats.resets_sent == 0 && life_of(r) == 15);
    puts("PASS world game side: a fight that only an asleep copy is left in ends after 20 s without a death and her copy then meets her whole life; a copy that is in the fight never takes a reset");
}

static void gohma_follows_the_rule_and_the_consent(void) {
    CoopWorldEnemyView v;
    gohma_room(32, 0);                                                           /* the rule loses the bit: she is let go (the Baba's bit is not hers) */
    uint64_t g = gohma_at(0xD7A1, V_PRE);
    join_settle();
    gohma_wakes(g);
    step(1000, &ctx);
    CHECK(gohma_view(0xD7A1, &v) && v.ready && pol_known(g));
    rule_bits = 2, peer_start(DEKU);
    step(2500, &ctx);
    CHECK(!gohma_view(0xD7A1, &v) && !pol_known(g) && lift_hit(g, 1) == 20);
    rule_bits = 32, peer_start(DEKU);
    step(2500, &ctx);
    CHECK(gohma_view(0xD7A1, &v) && v.boss && pol_known(g));
    W.share = 0;                                                                 /* this game opts out: nothing of her is shared or applied */
    step(1000, &ctx);
    CHECK(!gohma_view(0xD7A1, &v) && !pol_known(g));
    gohma_room(32, 0);                                                           /* the room's offer is not accepted at the moment the walk would carry the kill out: nothing is asked, and it is when the room is back */
    peer_boss(0xD7A2, 1);
    step(2500, &ctx);
    g = gohma_at(0xD7A2, V_PRE);
    step(1000, &ctx);
    CHECK(coop_world_enemy_kill(&peer, idof(0xD7A2), now_ms) == 1);
    W.walk_ms = now_ms;                                                          /* (no walk for the next 100 ms) */
    step(32, &ctx);                                                              /* the kill is in; the walk has not carried it out yet */
    member2_accepted = 0;
    offer_accepted = 0;
    step(1000, &ctx);
    CHECK(death_calls_n == 0 && !death_started(g) && deletes == 0);
    offer_accepted = 1, member2_accepted = 1;
    step(6000, &ctx);
    CHECK(death_calls_n == 1 && death_started(g) && deletes == 0);
    gohma_room(32, 0);                                                           /* a temporary copy: no durable ticket, the world stops and forgets, nothing is asked meanwhile; the real save that comes back is caught up once */
    peer_boss(0xD7A3, 1);
    step(2500, &ctx);
    g = gohma_at(0xD7A3, V_PRE);
    step(1000, &ctx);
    CHECK(coop_world_enemy_kill(&peer, idof(0xD7A3), now_ms) == 1);
    W.walk_ms = now_ms;
    step(32, &ctx);
    temporary = 1;
    step(3000, &ctx);
    CHECK(death_calls_n == 0 && !death_started(g) && deletes == 0);
    temporary = 0;
    step(6000, &ctx);
    CHECK(death_calls_n == 1 && death_started(g) && deletes == 0);
    puts("PASS world game side: a room that drops bit 32, an opt-out, a temporary copy and an offer that is not accepted share nothing of her and ask no death");
}

/* K7 of reports/SquadalaDiff.md ("gone is not dead": Game Over, an area change, a quit or a host that loads are guesses, and only a reading of her own death counts): a copy that leaves, a world that stops
   or forgets, an area change, or a cell that reads 0 with no death requested is no kill; her death word saying a death was requested is. */
static void gohma_gone_is_not_dead(void) {
    CoopWorldEnemyView v;
    for (int how = 0; how < 4; how++) {
        gohma_room(32, 0);
        const uint64_t h = 0xD801 + (uint64_t)how, g = gohma_at(h, V_PRE);
        join_settle();
        gohma_wakes(g);
        step(2500, &ctx);
        CHECK(lift_hit(g, 6) == 15);                                             /* hurt: 600 of her 2100 units, alone in the room, so this game owns her */
        step(300, &ctx);
        CHECK(gohma_view(h, &v) && v.mine && v.total == 600);
        if (how == 0) tree_remove(g);                                            /* Game Over: she leaves the registry */
        else if (how == 1) closed_for(65000);                                    /* a long pause: the world forgets */
        else if (how == 2) snprintf(map_name, sizeof map_name, "TestField");     /* an area change */
        else hos_oot_coop_world_end();                                           /* a quit: no save is loaded */
        step(5000, &ctx);
        if (how == 1) reopened();
        else if (how == 3) playing = 1, hos_oot_coop_world_tick(1, 0);
        step(3000, &ctx);
        CHECK(W.n.kill_calls == 0 && W.n.kills == 0 && W.world.stats.kills_sent == 0 && coop_ledger_killed(&W.world.ledger, idof(h)) == 0 && death_calls_n == 0 && deletes == 0);
        CHECK(!coop_world_room_killed(&peer, idof(h)) && !coop_ledger_killed(&peer.ledger, idof(h)));
        if (W.n.kills || death_calls_n) fprintf(stderr, "   (case %d)\n", how);
    }
    gohma_room(32, 0);                                                           /* a cell that reads 0 is no death; her death word saying one was requested is, and the owner tells it once */
    const uint64_t g = gohma_at(0xD811, V_PRE);
    join_settle();
    gohma_wakes(g);
    step(2500, &ctx);
    fake_find(g)->deaf = 1;                                                      /* (the game does not start a death for it: a cell that reads 0, nothing more) */
    set_life(g, 0);
    step(3000, &ctx);
    CHECK(W.n.kill_calls == 0 && W.world.stats.kills_sent == 0 && death_calls_n == 0);
    set_life(g, 21);
    boss_death(g, 0x4000);
    step(500, &ctx);
    CHECK(W.n.kill_calls == 1 && W.n.kills == 1 && W.world.stats.kills_sent == 1 && coop_ledger_killed(&W.world.ledger, idof(0xD811)) == 1 && death_calls_n == 0);
    puts("PASS world game side: a copy that leaves, a world that stops, forgets or changes area, and a cell that reads 0 are no kill; her death word saying a death was requested is, told once by her owner");
}

/* a kill from a game whose copy is not in the fight (it lists her unready), or whose owner is elsewhere, is not believed by the game that is */
static void gohma_a_kill_from_a_copy_that_is_not_in_the_fight_is_not_believed(void) {
    CoopWorldEnemyView v;
    gohma_room(32, 0);
    const uint64_t h = 0xD821, g = gohma_at(h, V_PRE);
    peer_boss(h, 0);                                                             /* the other game lists her too, asleep */
    join_settle();
    boss_verb(g, V_HANG);
    step(2500, &ctx);
    CHECK(gohma_view(h, &v) && v.mine && v.ready && v.listers == 2);             /* only this game's copy is in the fight: it owns her */
    uint8_t b[96];
    CoopLedgerDeltaMsg d;
    memset(&d, 0, sizeof d);
    d.area = area_token(DEKU), d.kind = COOP_LEDGER_KILL, d.n = 1, d.e[0].id = idof(h), d.e[0].value = 1;
    const size_t n = coop_ledger_delta_pack(b, sizeof b, &d);
    event_fn(2, 202, ++event_id, b, n, NULL);
    step(1500, &ctx);
    CHECK(W.world.stats.kills_unproven == 1 && !coop_world_room_killed(&W.world, idof(h)) && death_calls_n == 0 && !death_started(g) && gohma_view(h, &v) && !v.killed && v.mine);
    puts("PASS world game side: a kill from a game that lists her asleep is not believed by the game whose copy is in the fight: nothing is asked of her copy");
}

/* K8 ("a copy held at 1 when the owner's session ends"): the owner leaves with her at 1 unit of life; this game's copy is held at 1 too, becomes the owner and finishes her with the totals; and a room that stops
   sharing her lets her copy go (nothing is held, nothing is written, her cell is never raised) and holds it again when it comes back */
static void gohma_owner_leaves_and_the_fight_goes_on(void) {
    CoopWorldEnemyView v;
    gohma_room(32, 0);
    peer_boss(0xD831, 1);
    step(2500, &ctx);
    const uint64_t g = gohma_at(0xD831, V_PRE);
    step(300, &ctx);
    boss_verb(g, V_HANG);
    step(300, &ctx);
    CHECK(coop_world_enemy_hit(&peer, idof(0xD831), 20, 0, now_ms) == 100);      /* 2000 of 2100 units: her cell here is 1 */
    step(600, &ctx);
    CHECK(life_of(g) == 1 && gohma_view(0xD831, &v) && v.owner == 2 && v.ready);
    member2_accepted = 0, peer_n = 0;                                            /* the owner's session ends */
    step(7000, &ctx);
    CHECK(gohma_view(0xD831, &v) && v.mine && v.ready && v.total == 2000 && v.remaining == 100 && !v.killed && death_calls_n == 0 && !death_started(g));
    CHECK(lift_hit(g, 1) == 1 && life_of(g) == 1);                               /* held at 1: her death is not her own hit's, and nobody holds it for her but this game */
    step(500, &ctx);
    CHECK(death_calls_n == 1 && death_started(g) && W.n.kills == 1 && W.world.stats.kills_sent == 1);
    gohma_room(32, 0);                                                           /* the rule loses her bit mid-fight, and gets it back */
    const uint64_t a = gohma_at(0xD832, V_PRE);
    join_settle();
    gohma_wakes(a);
    step(2500, &ctx);
    CHECK(lift_hit(a, 6) == 15);
    step(300, &ctx);
    rule_bits = 2, peer_start(DEKU);
    step(2500, &ctx);
    CHECK(!gohma_view(0xD832, &v) && !pol_known(a) && life_of(a) == 15 && death_calls_n == 0 && W.n.kill_calls == 0 && W.world.stats.kills_sent == 0);
    CHECK(lift_hit(a, 3) == 12);                                                 /* nothing is shared: the game's own number, held by no one, counted by no one */
    rule_bits = 32, peer_start(DEKU);
    step(2500, &ctx);
    CHECK(gohma_view(0xD832, &v) && v.boss && v.ready && pol_hold(a) && v.total == 600 && v.remaining == 1500 && life_of(a) == 12 && W.n.lowered == 0);   /* her totals come back with the bit; her cell, below them, is never raised */
    set_life(a, 1);
    CHECK(lift_hit(a, 1) == 1 && life_of(a) == 1);                               /* held at 1 again */
    step(500, &ctx);
    CHECK(!death_started(a) && death_calls_n == 0 && gohma_view(0xD832, &v) && v.total == 700);
    puts("PASS world game side: when her owner's session ends this game's copy, held at 1, becomes the owner and finishes her with the totals; a room that stops sharing her lets her copy go untouched and holds it again, never raising her cell");
}

/* K9 ("both walk through the boss door at once"): two copies asleep, then both in the fight in the same frame: one owner (the lowest member), the same for both games, and her percentage is the count when her life
   starts, whoever leaves after */
static void gohma_both_wake_in_the_same_frame(void) {
    CoopWorldEnemyView v, pv;
    gohma_room(32, 1);
    const uint64_t h = 0xD841, g = gohma_at(h, V_PRE);
    peer_boss(h, 0);
    step(2500, &ctx);
    CHECK(gohma_view(h, &v) && !v.ready && v.owner == 0 && v.listers == 2 && v.pct == 200);
    peer_ready[0] = 1;
    boss_verb(g, V_HANG);                                                        /* both are in the fight in the same frame */
    step(3000, &ctx);
    CHECK(gohma_view(h, &v) && v.ready && coop_world_enemy_view(&peer, idof(h), &pv) && pv.ready);
    CHECK((v.owner == 1 || v.owner == 2) && v.owner == pv.owner && v.mine == (v.owner == 1) && pv.mine == (pv.owner == 2));   /* one owner, the same in both games (which one is the engine's: its fixtures pin the lowest member of a same-epoch claim) */
    CHECK(lift_hit(g, 1) == 21);                                                 /* a hit of 1 counts 50 units at 200%: her life has started with the count of two */
    step(300, &ctx);
    member2_accepted = 0, peer_n = 0;                                            /* the other leaves: her percentage is the life's, not the count's now */
    step(8000, &ctx);
    CHECK(gohma_view(h, &v) && v.mine && v.started && v.pct == 200 && v.listers == 1 && v.total == 50);
    CHECK(lift_hit(g, 1) == 20);                                                 /* the second hit: 50 more units, 2000 left, her cell 20 */
    step(300, &ctx);
    CHECK(gohma_view(h, &v) && v.pct == 200 && v.total == 100 && v.remaining == 2000 && life_of(g) == 20);
    puts("PASS world game side: two copies that wake in the same frame have one owner, the same in both games, and her percentage stays what the count was when her life started");
}

/* The writer's boss mode and the policy's table, called as the lift and the walk call them: what the room asks of her copy and of nothing else */
static void gohma_writer_and_policy_white_box(void) {
    gohma_room(32, 0);
    const uint64_t h = 0xD851, g = gohma_at(h, V_PRE), pot = pot_at(0xD852, 3);
    join_settle();
    gohma_wakes(g);
    step(500, &ctx);
    FakeActor *f = fake_find(g);
    const uint32_t number = f->number;
    WorldWrite d = {g, h, number, WRITE_DEATH, 0};
    CHECK(world_write(&ctx, &d) == 1 && death_calls_n == 1 && death_call[0].death == f->death && death_call[0].reason == 10 && death_call[0].arg == 0 && death_call[0].force == 0 && W.death_answer == 1);
    CHECK(life_of(g) == 21 && deletes == 0);                                     /* (no write of her life, no delete) */
    boss_death(g, 0x0);                                                          /* the fake game's answer started a death: put her back to ask again */
    f->dying_at = 0;
    d.number = number + 1;
    CHECK(!world_write(&ctx, &d) && death_calls_n == 1);                         /* another actor's number */
    d.number = number, d.hash = 0xD8FF;
    CHECK(!world_write(&ctx, &d) && death_calls_n == 1);                         /* another placement */
    d.hash = h, d.actor = 0;
    CHECK(!world_write(&ctx, &d) && death_calls_n == 1);
    d.actor = pot, d.hash = 0xD852, d.number = fake_find(pot)->number;           /* a pot is no boss */
    CHECK(!world_write(&ctx, &d) && death_calls_n == 1);
    d = (WorldWrite){g, h, number, WRITE_DELETE, 0};                             /* she is never deleted */
    CHECK(!world_write(&ctx, &d) && deletes == 0 && death_calls_n == 1);
    d.mode = WRITE_DIE;                                                          /* her cell is never written 0 */
    CHECK(!world_write(&ctx, &d) && life_of(g) == 21);
    d.mode = WRITE_LIFE;
    CHECK(!world_write(&ctx, &d) && life_of(g) == 21);
    d.mode = WRITE_LOWER, d.value = 15;                                          /* lowered, never up, never to 0 */
    CHECK(world_write(&ctx, &d) == 1 && life_of(g) == 15);
    d.value = 20;
    CHECK(!world_write(&ctx, &d) && life_of(g) == 15);
    d.value = 0;
    CHECK(!world_write(&ctx, &d) && life_of(g) == 15);
    d.mode = WRITE_DEATH;
    boss_death(g, 0x4000);                                                       /* a death already requested: not asked again */
    CHECK(!world_write(&ctx, &d) && death_calls_n == 1);
    boss_death(g, 0x0);
    missing_fn = FN_DEATH;                                                       /* the routine is not in the image: the writer does not call a thing */
    CHECK(!world_write(&ctx, &d) && death_calls_n == 1);
    missing_fn = -1;
    const uint64_t baba = baba_at(0xD853, 2, 2, 5);                              /* a Baba never takes a Death_Request: its death is its cell's */
    d = (WorldWrite){baba, 0xD853, fake_find(baba)->number, WRITE_DEATH, 0};
    CHECK(!world_write(&ctx, &d) && death_calls_n == 1);
    /* the policy's table: a ready boss answers a loss with her cell as the room has it, and only then */
    ring_drop();
    pol_publish(g, 1, POL_BOSS_READY, 1500, 200);
    const OotCoopLifePolicy *p = bound_policy;
    OotCoopLifeChange ch = {1, f->life, g, f->cell, 21, 20, 20, -1, 0};
    CHECK(p->before(&ch, p->user) == 20);                                        /* the room has 15, the game took 1: never more of a loss than the game wanted */
    ch = (OotCoopLifeChange){1, f->life, g, f->cell, 15, 14, 14, -1, 0};
    CHECK(p->before(&ch, p->user) == 15);                                        /* a hit of 1 is 50 units at 200%: 1450 left, ceil 15: nothing lost */
    pol_publish(g + 0x40, 1, POL_BOSS_READY, 1500, 200);                         /* a slot that is new carries its kind at once (the walk that made it may be the only one): the room's cell, not the game's */
    ch = (OotCoopLifeChange){1, f->life, g + 0x40, f->cell, 15, 14, 14, -1, 0};
    CHECK(p->before(&ch, p->user) == 15);
    pol_clear(g + 0x40);
    ch = (OotCoopLifeChange){1, f->life, g, f->cell, 15, 13, 13, -2, 0};
    CHECK(p->before(&ch, p->user) == 14);                                        /* 100 units: 1400 left */
    ch = (OotCoopLifeChange){1, f->life, g, f->cell, 1, 0, 0, -1, 0};
    CHECK(p->before(&ch, p->user) == 1);                                         /* a lethal hit at 1 is held at 1 */
    pol_publish(g, 1, POL_BOSS_READY, 250, 200);
    ch = (OotCoopLifeChange){1, f->life, g, f->cell, 3, (uint32_t)-2, 0, -5, 0};
    CHECK(p->before(&ch, p->user) == 1);                                         /* an overkill: 250 units are all that is left, her cell is 1, never 0 */
    ch = (OotCoopLifeChange){1, f->life, g, f->cell, 3, 2, 2, -1, 0};
    CHECK(p->before(&ch, p->user) == 2);                                         /* a hit of 1 counts 50 of 250 units: 200 left, ceil 2 */
    pol_publish(g, 1, POL_BOSS_READY, 2100, 800);
    ch = (OotCoopLifeChange){1, f->life, g, f->cell, 21, 18, 18, -3, 0};
    CHECK(p->before(&ch, p->user) == 21);                                        /* 3 points at 800% are 37 units (floor): 2063 left, ceil 21 */
    pol_publish(g, 1, POL_BOSS_READY, 1500, 200);
    ch = (OotCoopLifeChange){1, f->life, g, f->cell, 21, 22, 22, 1, 0};
    CHECK(p->before(&ch, p->user) == 22);                                        /* a heal is left alone */
    ch.requested = 21, ch.after = 21, ch.delta = 0;
    CHECK(p->before(&ch, p->user) == 21);
    ch = (OotCoopLifeChange){1, f->life, g, f->cell, 0, 0, 0, 0, 0};
    CHECK(p->before(&ch, p->user) == 0);                                         /* a life that is over is not held up */
    pol_publish(g, 0, POL_BOSS_READY, 1500, 200);                                /* not held (her death has started): as requested */
    ch = (OotCoopLifeChange){1, f->life, g, f->cell, 21, 20, 20, -1, 0};
    CHECK(p->before(&ch, p->user) == 20);
    ch = (OotCoopLifeChange){1, f->life, g, f->cell, 3, 0, 0, -3, 0};
    CHECK(p->before(&ch, p->user) == 0);
    pol_publish(g, 1, POL_BOSS_ASLEEP, 1500, 200);                               /* a copy that is not in the fight: held at 1, otherwise the game's own number, nothing queued */
    ch = (OotCoopLifeChange){1, f->life, g, f->cell, 21, 20, 20, -1, 0};
    CHECK(p->before(&ch, p->user) == 20);
    ch = (OotCoopLifeChange){1, f->life, g, f->cell, 3, 0, 0, -3, 0};
    CHECK(p->before(&ch, p->user) == 1);
    const uint32_t losses = LP.losses;
    p->committed(&ch, p->user);
    CHECK(LP.losses == losses);
    pol_publish(g, 1, POL_BOSS_READY, 1500, 200);                                /* a loss on a copy that is in the fight is queued with the percentage the policy used */
    ch = (OotCoopLifeChange){1, f->life, g, f->cell, 21, 20, 20, -1, 0};
    p->committed(&ch, p->user);
    HitSlot hit;
    CHECK(LP.losses == losses + 1 && ring_take(&hit) && hit.actor == g && hit.points == 1 && hit.pct == 200 && !ring_take(&hit));
    pol_set(g, 1);                                                               /* a Baba's slot: the percentage is the layer's own (0 in the queue) */
    p->committed(&ch, p->user);
    CHECK(ring_take(&hit) && hit.pct == 0);
    CHECK(LP.scaled >= 6);
    /* what the room says of a copy, carried out: a room that killed her does not lower her cell, a copy that is not in the fight is not lowered, all her life counted is asked and not lowered to 0 */
    gohma_room(32, 0);
    const uint64_t g2 = gohma_at(0xD861, V_PRE);
    join_settle();
    gohma_wakes(g2);
    step(500, &ctx);
    Enemy *e2 = enemy_of(0xD861);
    CoopWorldEnemyView cv;
    memset(&cv, 0, sizeof cv);
    cv.ready = 1, cv.remaining = 1500, cv.gen = e2->gen, cv.pct = 100, cv.base = 2100, cv.boss = 1;
    unsigned done = 0;
    carry_boss(&ctx, e2, 1, &cv, 1, &done, now_ms);
    CHECK(W.n.lowered == 0 && life_of(g2) == 21 && death_calls_n == 1);
    gohma_room(32, 0);
    const uint64_t g3 = gohma_at(0xD862, V_PRE);
    join_settle();
    gohma_wakes(g3);
    step(500, &ctx);
    e2 = enemy_of(0xD862);
    cv.gen = e2->gen, done = 0;
    cv.ready = 0;
    carry_boss(&ctx, e2, 1, &cv, 0, &done, now_ms);
    CHECK(W.n.lowered == 0 && life_of(g3) == 21 && death_calls_n == 0);
    cv.ready = 1;
    carry_boss(&ctx, e2, 1, &cv, 0, &done, now_ms);
    CHECK(W.n.lowered == 1 && life_of(g3) == 15 && death_calls_n == 0);
    cv.remaining = 0;
    carry_boss(&ctx, e2, 1, &cv, 0, &done, now_ms);
    CHECK(W.n.lowered == 1 && life_of(g3) == 15 && death_calls_n == 1 && W.n.e_refused == 0);   /* (all her life is counted: her death, no write of her cell) */
    /* a hit counted with the percentage the policy used, not the one the room would give now */
    gohma_room(32, 0);
    const uint64_t g4 = gohma_at(0xD863, V_PRE);
    join_settle();
    gohma_wakes(g4);
    step(500, &ctx);
    ring_drop();
    ring_put_pct(g4, 3, 400);
    drain_hits(now_ms);
    CHECK(gohma_view(0xD863, &cv) && cv.pct == 400 && cv.total == 75 && cv.started);
    puts("PASS world game side: the writer's boss mode asks Death_Request on her Death component only (never a delete, never a write of her cell to 0, never a pot, a Baba, a dying or a stale copy, nothing without the routine); the policy answers a loss on her copy with the room's cell, never more than the game wanted or above what she has, and queues only what is counted");
}

/* The damage the local Link takes (rule 52): +20% for each member of the fight beyond the first, published by the walk, applied at the damage hook with a carry; off unless the rule is on and the world runs */
static unsigned damage_taken(unsigned hits, uint32_t each) {
    unsigned total = 0;
    for (unsigned i = 0; i < hits; i++) total += hos_oot_coop_world_damage(each);
    return total;
}
static void damage_is_scaled_by_the_members_of_the_fight(void) {
    fresh();                                                                     /* two players in the area, a Baba shared: 120% when the rule is signed, nothing when it is not */
    enemies_on(1);
    new_link();
    peer_lists(0xDA01, 2);
    baba_at(0xDA01, 2, 2, 3);
    join_settle();
    CHECK(coop_world_players(&W.world) == 2 && hos_oot_coop_world_damage(5) == 5 && hos_oot_coop_world_damage(1) == 1);   /* (the rule is absent) */
    damage_rule = 0;
    step(400, &ctx);
    CHECK(hos_oot_coop_world_damage(5) == 5);
    damage_rule = 2;                                                             /* no value but 1 is on */
    step(400, &ctx);
    CHECK(hos_oot_coop_world_damage(5) == 5);
    damage_rule = 1;
    step(400, &ctx);
    CHECK(DM.pct == 120);
    CHECK(hos_oot_coop_world_damage(1) == 1 && hos_oot_coop_world_damage(1) == 1 && hos_oot_coop_world_damage(1) == 1 && hos_oot_coop_world_damage(1) == 1 && hos_oot_coop_world_damage(1) == 2);
    CHECK(damage_taken(20, 1) == 24 && hos_oot_coop_world_damage(10) == 12 && hos_oot_coop_world_damage(0) == 0);   /* every five 1-point hits cost six, and the carry is back to 0 */
    for (unsigned i = 0; i < 4; i++) hos_oot_coop_world_damage(1);               /* the carry is 80: a rule that goes off ends it ... */
    damage_rule = 0;
    step(400, &ctx);
    CHECK(DM.pct == 100 && DM.carry == 0 && hos_oot_coop_world_damage(3) == 3);
    damage_rule = 1;
    step(400, &ctx);
    CHECK(hos_oot_coop_world_damage(1) == 1);                                    /* ... and the next fight starts at 0 (a stale 80 would have made it 2) */
    for (unsigned i = 0; i < 3; i++) hos_oot_coop_world_damage(1);
    closed_for(2000);                                                            /* a closed gate: the game is not played, the damage is the game's own and the carry is over */
    CHECK(DM.pct == 100 && DM.carry == 0 && hos_oot_coop_world_damage(7) == 7);
    reopened();
    step(600, &ctx);
    CHECK(DM.pct == 120 && hos_oot_coop_world_damage(1) == 1);
    rule_bits = 1, peer_start("TestField");                                      /* the world no longer shares enemies: nothing is scaled, though the rule is signed */
    step(600, &ctx);
    CHECK(DM.pct == 100 && hos_oot_coop_world_damage(9) == 9);
    rule_bits = 3, peer_start("TestField");
    step(3000, &ctx);
    CHECK(DM.pct == 120);
    hos_oot_coop_world_end();                                                    /* a hard stop */
    CHECK(DM.pct == 100 && hos_oot_coop_world_damage(9) == 9);
    playing = 1, hos_oot_coop_world_tick(1, 0);
    member2_accepted = 0;                                                        /* alone in the area again: the same damage */
    step(3000, &ctx);
    CHECK(coop_world_players(&W.world) == 1 && DM.pct == 100 && hos_oot_coop_world_damage(4) == 4);
    puts("PASS world game side: with rule 52 signed and the world running, the damage the local Link takes is +20% for each player in the area beyond the first, with a carry that makes five 1-point hits cost six; nothing without the rule (absent, 0, another value), a room that does not run enemies, a closed gate, a hard stop or alone");
}

static void damage_in_a_boss_fight_counts_her_lifes_members(void) {
    CoopWorldEnemyView v;
    gohma_room(32, 1);                                                           /* her life was fixed for four members: the damage counts four (160%), not the two in the area (120%) */
    damage_rule = 1;
    peer_boss(0xDA11, 1);
    step(2500, &ctx);
    const uint64_t g = gohma_at(0xDA11, V_PRE);
    step(300, &ctx);
    CHECK(coop_world_enemy_hit(&peer, idof(0xDA11), 6, 400, now_ms) == 1950);
    step(600, &ctx);
    CHECK(gohma_view(0xDA11, &v) && v.started && v.pct == 400 && !v.ready && DM.pct == 120);   /* (her copy is asleep: the players in the area count) */
    gohma_wakes(g);
    step(300, &ctx);
    CHECK(gohma_view(0xDA11, &v) && v.ready && DM.pct == 160);
    CHECK(damage_taken(5, 1) == 8);
    gohma_room(32, 1);                                                           /* eight members: 100 + 140 = 240%, a boss's cap (an ordinary enemy's would stop at 200%) */
    damage_rule = 1;
    peer_boss(0xDA12, 1);
    step(2500, &ctx);
    const uint64_t h = gohma_at(0xDA12, V_PRE);
    step(300, &ctx);
    CHECK(coop_world_enemy_hit(&peer, idof(0xDA12), 6, 800, now_ms) == 2100 - 75);
    gohma_wakes(h);
    step(600, &ctx);
    CHECK(gohma_view(0xDA12, &v) && v.pct == 800 && v.ready && DM.pct == 240 && damage_taken(5, 1) == 12);
    gohma_room(32, 1);                                                           /* a bosses-only room with the rule signed and her life not started: the players in the area, two */
    damage_rule = 1;
    const uint64_t k = gohma_at(0xDA13, V_PRE);
    join_settle();
    gohma_wakes(k);
    step(600, &ctx);
    CHECK(gohma_view(0xDA13, &v) && v.ready && !v.started && coop_world_players(&W.world) == 2 && DM.pct == 120);   /* (the two players in the area) */
    puts("PASS world game side: in a boss fight the damage counts the members her life was fixed for (400% is four: 160%, 800% is eight: the boss's 240%), not the players in the area; a copy that is asleep or a life that has not started counts the players");
}

/* K1: a gate closed for 6 s at a stretch (a menu, a pause, a long load) makes this game say "paused" to the room, once; an open tick starts the six seconds again; the game that runs again says it is fit */
static void a_closed_gate_says_paused_after_six_seconds(void) {
    fresh();
    W.trace = 1;
    pot_at(0x9A01, 1);
    join_settle();                                                               /* both games are in the room from the start */
    CHECK(W.world.running && peer.owner.m[1].status == 0 && W.world.status_said == 0);
    closed_for(5900);                                                            /* a menu: nothing is said ... */
    step(100, &ctx);
    CHECK(W.world.kept && peer.owner.m[1].status == 0 && !logged("its status, paused"));
    closed_for(300);                                                             /* ... and after 6 s the game says paused to the room */
    step(100, &ctx);
    CHECK(peer.owner.m[1].status == COOP_OWNER_ST_PAUSED && logged_count("its status, paused, is told to the room") == 1 && W.world.status_said == COOP_OWNER_ST_PAUSED);
    closed_for(20000);
    step(100, &ctx);
    CHECK(logged_count("its status, paused, is told to the room") == 1 && peer.owner.m[1].status == COOP_OWNER_ST_PAUSED);   /* said once */
    reopened();
    step(600, &ctx);
    CHECK(W.world.running && peer.owner.m[1].status == 0);                       /* it runs again: its own list says it is fit */
    closed_for(5000);                                                            /* the six seconds start again with an open tick */
    reopened();
    step(200, &ctx);
    closed_for(5000);
    step(100, &ctx);
    CHECK(peer.owner.m[1].status == 0 && logged_count("its status, paused, is told to the room") == 1);
    closed_for(2000);                                                            /* a second stretch of 7 s says it again */
    step(100, &ctx);
    CHECK(peer.owner.m[1].status == COOP_OWNER_ST_PAUSED && logged_count("its status, paused, is told to the room") == 2);
    reopened();
    step(600, &ctx);
    W.trace = 0;
    puts("PASS world game side: a gate closed for 6 s says paused to the room once (the owner engine cannot: the layer waits), an open tick starts the six seconds again, and the game that runs again is fit");
}

/* A gate closed for a reason the present knows (K1, the rest of it): a save loading says "loading" at once, Link's life at 0 says "dead" after 10 s of it at a stretch, any
   other closed gate says "paused" after 6 s as before. The reason is the present's second argument; an open gate has none. */
static void closed_because(unsigned why, unsigned ms) {
    playing = 0;
    for (unsigned t = 0; t < ms; t += 8) {
        step(8, &ctx);
        hos_oot_coop_world_tick(0, why);
    }
}
static void a_closed_gate_says_why(void) {
    fresh();
    W.trace = 1;
    pot_at(0x9B01, 1);
    join_settle();
    CHECK(W.world.running && peer.owner.m[1].status == 0 && W.world.status_said == 0);

    /* loading: at once, once, and it stays while the load lasts */
    closed_because(COOP_OWNER_ST_LOADING, 100);
    CHECK(W.world.kept && peer.owner.m[1].status == COOP_OWNER_ST_LOADING && W.world.status_said == COOP_OWNER_ST_LOADING);
    CHECK(logged_count("its status, loading, is told to the room") == 1 && !logged("its status, paused"));
    closed_because(COOP_OWNER_ST_LOADING, 8000);
    CHECK(peer.owner.m[1].status == COOP_OWNER_ST_LOADING && logged_count("its status, loading, is told to the room") == 1 && !logged("its status, paused"));
    closed_because(0, 1500);                                                     /* the load is over, the gate is still closed (a menu): 9.6 s closed, so it is paused now */
    step(100, &ctx);
    CHECK(peer.owner.m[1].status == COOP_OWNER_ST_PAUSED && logged_count("its status, paused, is told to the room") == 1);
    reopened();
    step(600, &ctx);
    CHECK(W.world.running && peer.owner.m[1].status == 0);                       /* it runs again: its own list says it is fit */

    /* dead: nothing for 6 s, paused from 6 s, dead from 10 s of Link's life at 0, once */
    closed_because(COOP_OWNER_ST_DEAD, 5900);
    step(100, &ctx);
    CHECK(peer.owner.m[1].status == 0 && !logged("its status, dead"));
    closed_because(COOP_OWNER_ST_DEAD, 300);
    step(100, &ctx);
    CHECK(peer.owner.m[1].status == COOP_OWNER_ST_PAUSED && logged_count("its status, paused, is told to the room") == 2 && !logged("its status, dead"));
    closed_because(COOP_OWNER_ST_DEAD, 3500);                                    /* 9.8 s of it: not yet */
    step(100, &ctx);
    CHECK(peer.owner.m[1].status == COOP_OWNER_ST_PAUSED && !logged("its status, dead"));
    closed_because(COOP_OWNER_ST_DEAD, 600);
    step(100, &ctx);
    CHECK(peer.owner.m[1].status == COOP_OWNER_ST_DEAD && W.world.status_said == COOP_OWNER_ST_DEAD && logged_count("its status, dead, is told to the room") == 1);
    closed_because(COOP_OWNER_ST_DEAD, 20000);
    step(100, &ctx);
    CHECK(peer.owner.m[1].status == COOP_OWNER_ST_DEAD && logged_count("its status, dead, is told to the room") == 1);   /* said once */
    closed_because(COOP_OWNER_ST_LOADING | COOP_OWNER_ST_DEAD, 200);            /* Continue: the save loads again with the old life still 0; loading counts before dead */
    step(100, &ctx);
    CHECK(peer.owner.m[1].status == COOP_OWNER_ST_LOADING && logged_count("its status, loading, is told to the room") == 2);
    reopened();
    step(600, &ctx);
    CHECK(W.world.running && peer.owner.m[1].status == 0);

    /* a dead stretch that is broken off starts again: 9 s, a moment of another reason, 9 s is paused, not dead; 10.5 s in a row is dead */
    closed_because(COOP_OWNER_ST_DEAD, 9000);
    closed_because(0, 100);
    closed_because(COOP_OWNER_ST_DEAD, 9000);
    step(100, &ctx);
    CHECK(peer.owner.m[1].status == COOP_OWNER_ST_PAUSED && logged_count("its status, dead, is told to the room") == 1);
    closed_because(COOP_OWNER_ST_DEAD, 1500);
    step(100, &ctx);
    CHECK(peer.owner.m[1].status == COOP_OWNER_ST_DEAD && logged_count("its status, dead, is told to the room") == 2);
    reopened();
    step(600, &ctx);
    CHECK(W.world.running && peer.owner.m[1].status == 0);

    /* an open gate has no reason: a Link at 0 while the game runs says nothing, and an open tick ends the dead count */
    playing = 1;
    for (unsigned t = 0; t < 12000; t += 8) step(8, &ctx), hos_oot_coop_world_tick(1, COOP_OWNER_ST_DEAD);
    CHECK(W.world.running && peer.owner.m[1].status == 0 && logged_count("its status, dead, is told to the room") == 2);
    closed_because(COOP_OWNER_ST_DEAD, 9000);
    step(100, &ctx);
    CHECK(peer.owner.m[1].status == COOP_OWNER_ST_PAUSED && logged_count("its status, dead, is told to the room") == 2);   /* the open ticks did not count */
    reopened();
    step(600, &ctx);

    /* the bits that are not these two (downed: the downed engine's, not set here) say nothing of their own: a closed gate is paused after 6 s */
    closed_because(COOP_OWNER_ST_DOWNED, 10500);                                 /* (10.5 s of it: not a dead count either) */
    step(100, &ctx);
    CHECK(peer.owner.m[1].status == COOP_OWNER_ST_PAUSED && !logged("its status, downed"));
    reopened();
    step(600, &ctx);
    W.trace = 0;
    puts("PASS world game side: a gate closed for a save that loads says loading at once, for a Link at 0 life says dead after 10 s at a stretch (paused from 6 s), for anything else paused after 6 s; loading counts before dead, an open gate has no reason, the downed status is not set here");
}

/* HOS_COOP_TEST_BOSS_HIT (a test switch): "points@seconds,..." (at most 16): after this game's copy of her is in the fight, each hit is applied that many seconds later, through the game's own Life step
   on her Life component (the hit amount at +0x228 of it, put back after the call), so the Life policy and the room see it as any hit. Nothing else is touched. */
static void gohma_test_hits_parse(void) {
    const char *bad[] = {"", "3", "3@", "@3", "0@1", "22@1", "3@x", "3@1,,4@2", "3@1;4@2", "3@3601", "x", "3@1 4@2", "-3@1", "3@-1", "3@1,4"};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        W.test_n = 7;
        test_hits_parse(bad[i]);
        CHECK(W.test_n == 0);
    }
    log_clear();
    test_hits_parse("3@1,4@20,21@3600,");
    CHECK(W.test_n == 3 && W.test[0].points == 3 && W.test[0].at_s == 1 && W.test[1].points == 4 && W.test[1].at_s == 20 && W.test[2].points == 21 && W.test[2].at_s == 3600);
    CHECK(logged("coop: test: HOS_COOP_TEST_BOSS_HIT is on: 3 hits through the game's own Life step") && logged("aim, hit zones"));
    test_hits_parse(NULL);
    CHECK(W.test_n == 0);
    char many[128] = "";
    for (unsigned i = 0; i < 17; i++) strcat(many, "1@1,");
    test_hits_parse(many);
    CHECK(W.test_n == 0);                                                        /* seventeen are too many: none is taken */
    many[16 * 4] = 0;
    test_hits_parse(many);
    CHECK(W.test_n == 16);
    log_clear();
    test_hits_parse("0@1");
    CHECK(logged("coop: test: HOS_COOP_TEST_BOSS_HIT is \"points@seconds,...\"") && logged("stopped at \"0@1\""));
    W.test_n = 0;
    puts("PASS world game side: HOS_COOP_TEST_BOSS_HIT takes \"points@seconds,...\" (1 to 21 points, up to an hour, at most 16 hits) and nothing else, and says what it is");
}

static void gohma_test_hits_go_through_the_games_life_step(void) {
    CoopWorldEnemyView v;
    gohma_room(34, 1);
    test_hits_parse("3@2,3@4");
    const uint64_t g = gohma_at(0xDB01, V_PRE);
    const uint64_t baba = baba_at(0xDB02, 3, 3, 4);
    FakeActor *f = fake_find(g);
    join_settle();
    step(6000, &ctx);
    CHECK(life_step_calls == 0 && gohma_view(0xDB01, &v) && !v.ready);           /* her copy is asleep: nothing is hit */
    gohma_wakes(g);
    step(1500, &ctx);
    CHECK(gohma_view(0xDB01, &v) && v.ready && life_step_calls == 0);            /* in the fight: the first hit comes 2 s after that */
    step(1200, &ctx);
    CHECK(life_step_calls == 1 && life_step_seen[0] == 3 && ld(f->life + 0x228, 4) == 0);   /* the game's step saw the amount, and it is put back */
    CHECK(logged("coop: test: HOS_COOP_TEST_BOSS_HIT: hit 1 of 2 (3 points, try 1) through the game's Life step: her cell 21 -> 18, the Life policy counted it"));
    CHECK(logged("a hit of 3 points counts 300 units at 100% (1 listers): 1800 of 2100 units left") && life_of(g) == 18);
    step(2500, &ctx);
    CHECK(life_step_calls == 2 && life_step_seen[1] == 3 && life_of(g) == 15 && gohma_view(0xDB01, &v) && v.remaining == 1500 && ld(f->life + 0x228, 4) == 0);
    step(10000, &ctx);
    CHECK(life_step_calls == 2 && life_of(baba) == 3);                           /* the list is done, and a Baba beside her was never hit */
    CHECK(logged_count("coop: test: HOS_COOP_TEST_BOSS_HIT: hit") == 2);
    puts("PASS world game side: the test switch hits her through the game's own Life step, 2 s and 4 s after her copy is in the fight (not while it is asleep), the amount put back, the policy counting each hit at the room's percentage, nothing else hit");
}

static void gohma_test_hits_kill_her_by_the_totals(void) {
    CoopWorldEnemyView v;
    gohma_room(32, 1);
    test_hits_parse("21@1,3@2");
    const uint64_t g = gohma_at(0xDB11, V_PRE);
    join_settle();
    gohma_wakes(g);
    step(3000, &ctx);
    CHECK(life_step_calls == 1 && life_step_seen[0] == 21);
    CHECK(!gohma_view(0xDB11, &v));                                              /* all her life is counted: the layer's life of her is over, it has no view of it */
    CHECK(death_calls_n == 1 && death_started(g) && logged("Death_Request asked (answer 1)"));   /* all her life is counted: her own death is asked */
    step(8000, &ctx);
    CHECK(life_step_calls == 1 && death_calls_n == 1);                           /* nothing is hit when nothing is left, and her death was asked once */
    puts("PASS world game side: the test switch's hits that count all her life ask her death once, and the hit after it is not made");
}

static void gohma_test_hits_meet_her_guard(void) {
    gohma_room(32, 1);
    test_hits_parse("3@1,3@1");
    const uint64_t g = gohma_at(0xDB21, V_PRE);
    FakeActor *f = fake_find(g);
    life_step_guarded = 1;                                                       /* her hit-state bytes make the step skip the damage */
    join_settle();
    gohma_wakes(g);
    step(1700, &ctx);
    CHECK(life_step_calls == 1);                                                 /* the first try 1 s after she is in the fight, the next a second after it */
    step(18300, &ctx);
    CHECK(life_step_calls == 10 && life_step_seen[0] == 3 && life_step_seen[9] == 3 && life_of(g) == 21 && W.n.hits == 0 && ld(f->life + 0x228, 4) == 0);   /* five tries a second apart for each hit */
    CHECK(logged_count("no damage was taken (her guard: the step skipped it)") == 10 && logged_count("given up after 5 tries (her guard took none of them)") == 2);
    CHECK(logged("hit 1 of 2 (3 points, try 5)") && logged("hit 2 of 2 (3 points, try 1)") && !logged("try 6"));
    life_step_guarded = 0;
    puts("PASS world game side: a hit her guard does not let through is tried five times a second apart, said each time, given up, and the next hit goes on");
}

/* HOS_COOP_TEST_BOSS_DEATH (a test switch): the death as asked (default, force 0), with force 1, or her last life taken by the game's own Life step */
static void gohma_test_death_modes(void) {
    const char *bad[] = {"x", "Step", "forced", "ask "};
    log_clear();
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        W.test_death = 9;
        test_death_parse(bad[i]);
        CHECK(W.test_death == TEST_DEATH_ASK);
    }
    CHECK(!logged("HOS_COOP_TEST_BOSS_DEATH is on") && logged("stopped at \"forced\""));   /* (a value that is not taken is not said to be on) */
    log_clear();
    test_death_parse("force");
    CHECK(W.test_death == TEST_DEATH_FORCE && logged("coop: test: HOS_COOP_TEST_BOSS_DEATH is on: her death is Death_Request with force 1"));
    test_death_parse("step");
    CHECK(W.test_death == TEST_DEATH_STEP && logged("her death is her last life taken by the game's own Life step"));
    test_death_parse("ask");
    CHECK(W.test_death == TEST_DEATH_ASK);
    test_death_parse(NULL);
    CHECK(W.test_death == TEST_DEATH_ASK);
    test_death_parse("");
    CHECK(W.test_death == TEST_DEATH_ASK);
    /* the default: Death_Request(death, 10, 0, 0) */
    gohma_room(32, 1);
    test_hits_parse("21@1");
    uint64_t g = gohma_at(0xDB31, V_PRE);
    join_settle();
    gohma_wakes(g);
    step(3000, &ctx);
    CHECK(death_calls_n == 1 && death_call[0].reason == 10 && death_call[0].arg == 0 && death_call[0].force == 0 && death_started(g));
    /* force: the same call with force 1 */
    gohma_room(32, 1);
    test_hits_parse("21@1");
    test_death_parse("force");
    g = gohma_at(0xDB41, V_PRE);
    join_settle();
    gohma_wakes(g);
    step(3000, &ctx);
    CHECK(death_calls_n == 1 && death_call[0].reason == 10 && death_call[0].arg == 0 && death_call[0].force == 1 && death_started(g));
    /* step: no Death_Request from here; the policy lets the last life through; the game's own step takes it and starts her death */
    gohma_room(32, 1);
    test_hits_parse("21@1");
    test_death_parse("step");
    life_step_kills = 1;
    g = gohma_at(0xDB51, V_PRE);
    join_settle();
    gohma_wakes(g);
    step(3000, &ctx);
    CHECK(death_calls_n == 0 && life_step_calls == 2 && life_step_seen[0] == 21 && life_step_seen[1] == 21 && life_of(g) == 0 && death_started(g));   /* (her last life's hit is the largest a hit can be: the game may take part of a small one away) */
    CHECK(logged("coop: test: HOS_COOP_TEST_BOSS_DEATH: boss 000000000000db51: all her life is counted: her last life (1) is taken by the game's own Life step: her cell 1 -> 0") && !logged("Death_Request asked"));
    CHECK(logged_count("a hit of ") == 1);                                       /* the 21-point hit counted; her last life's hit is not a counted hit */
    CHECK(logged_count("the Life policy at her last life: before 1, requested 0, her slot found (hold 0, kind 1)") == 1 && logged_count("the Life policy at her last life") == 1);   /* (HOS_COOP_TEST_BOSS_DEATH=step: what the policy was asked at the one step that takes her last life: not at the 21-point hit before it) */
    {   /* the trace is off again once the step is over: a change the policy is asked about afterwards says nothing (the writer clears it itself; the block below sets and clears it by hand) */
        OotCoopLifeChange ch = {1, 0, 0xBADBADull, 0, 5, 3, 3, -2, 0};
        const uint32_t answer = bound_policy->before(&ch, bound_policy->user);
        CHECK(answer == 3 && logged_count("the Life policy at her last life") == 1);
    }
    {   /* the trace for an actor the policy has no slot for: said as not found, with 0 and 0 (the policy answers the request as asked) */
        OotCoopLifeChange ch = {1, 0, 0xBADBADull, 0, 5, 3, 3, -2, 0};
        __atomic_store_n(&step_trace, 1, __ATOMIC_RELAXED);
        const uint32_t answer = bound_policy->before(&ch, bound_policy->user);
        __atomic_store_n(&step_trace, 0, __ATOMIC_RELAXED);
        CHECK(answer == 3 && logged("the Life policy at her last life: before 5, requested 3, her slot not found (hold 0, kind 0)"));
    }
    step(5000, &ctx);
    CHECK(life_step_calls == 2 && death_calls_n == 0 && LP.losses == 1);        /* once, and only the 21-point hit was a loss of the policy's (her last life's is not) */
    /* step, her guard stops it: tried every second, given up after 10 s, never deleted, her cell stays 1 */
    gohma_room(32, 1);
    test_hits_parse("21@1");
    test_death_parse("step");
    life_step_kills = 1;
    g = gohma_at(0xDB61, V_PRE);
    join_settle();
    life_step_guard_after = 1;                                                   /* the hit (call 1) goes through, her guard stops every call after it: the last life is not taken */
    gohma_wakes(g);
    step(15700, &ctx);
    CHECK(life_step_calls >= 6 && life_step_calls <= 14 && life_of(g) == 1 && !death_started(g) && deletes == 0);
    CHECK(logged("her death did not start within 10 s") && death_calls_n == 0);
    CHECK(!logged("the Life policy at her last life"));                          /* (the guard stops the step before its damage site: the policy is not asked, and the trace of the scenario before is off) */
    life_step_guard_after = 0;
    puts("PASS world game side: HOS_COOP_TEST_BOSS_DEATH asks her death as before (force 0), with force 1, or has her last life taken by the game's own Life step (no Death_Request from here, the lethal hit let through, tried every second and given up after 10 s when her guard stops it)");
}

/* HOS_COOP_TEST_LINK_HIT (a test switch, H5 of the Gohma holds): "quarters@seconds,..." (1 to 40 quarter hearts, at most 16 hits), each made that many seconds after rule 52's percentage first reads above 100, through
   the game's own Life step on Link's own Life component (the hit amount at +0x228 of it, put back after the call), so that the damage hook scales it as any hit Link takes. Nothing else is touched. */
static void link_test_hits_parse(void) {
    const char *bad[] = {"", "4", "4@", "@4", "0@1", "41@1", "4@x", "4@1,,5@2", "4@1;5@2", "4@3601", "x", "4@1 5@2", "-4@1", "4@-1", "4@1,5"};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        W.ltest_n = 7;
        link_hits_parse(bad[i]);
        CHECK(W.ltest_n == 0);
    }
    log_clear();
    link_hits_parse("4@1,40@20,1@3600,");
    CHECK(W.ltest_n == 3 && W.ltest[0].points == 4 && W.ltest[0].at_s == 1 && W.ltest[1].points == 40 && W.ltest[1].at_s == 20 && W.ltest[2].points == 1 && W.ltest[2].at_s == 3600);
    CHECK(logged("coop: test: HOS_COOP_TEST_LINK_HIT is on: 3 hits through the game's own Life step on Link's Life component") && logged("rule 52"));
    link_hits_parse(NULL);
    CHECK(W.ltest_n == 0);
    char many[128] = "";
    for (unsigned i = 0; i < 17; i++) strcat(many, "1@1,");
    link_hits_parse(many);
    CHECK(W.ltest_n == 0);                                                       /* seventeen are too many: none is taken */
    many[16 * 4] = 0;
    link_hits_parse(many);
    CHECK(W.ltest_n == 16);
    log_clear();
    link_hits_parse("0@1");
    CHECK(logged("coop: test: HOS_COOP_TEST_LINK_HIT is \"quarters@seconds,...\"") && logged("stopped at \"0@1\""));
    W.ltest_n = 0;
    puts("PASS world game side: HOS_COOP_TEST_LINK_HIT takes \"quarters@seconds,...\" (1 to 40 quarter hearts, up to an hour, at most 16 hits) and nothing else, and says what it is");
}

static void link_test_hits_go_through_the_games_life_step(void) {
    fresh();                                                                     /* rule 52 signed, two players, a Baba shared (the world runs): 120% */
    enemies_on(1);
    link_actor = add_actor("Player_Link", ~0ULL, 80, 0, 0, 0, 4);
    peer_lists(0xDC01, 2);
    baba_at(0xDC01, 2, 2, 3);
    join_settle();
    link_hits_parse("4@1,4@2,4@3,4@4,4@5,4@6");
    FakeActor *l = fake_find(link_actor);
    step(2000, &ctx);                                                            /* the rule is absent: the percentage is 100 and no hit is made, however long it waits */
    CHECK(DM.pct == 100 && life_step_calls == 0 && W.ltest_i == 0 && life_of(link_actor) == 80);
    damage_rule = 1;
    step(400, &ctx);
    CHECK(DM.pct == 120 && life_step_calls == 0);                                /* (the first hit waits its second from here) */
    step(1000, &ctx);
    CHECK(life_step_calls == 1 && life_step_seen[0] == 4 && life_of(link_actor) == 76 && ld(l->life + 0x228, 4) == 0);   /* 4 x 120% = 4.8: 4 now, the carry 80 */
    CHECK(logged("coop: test: HOS_COOP_TEST_LINK_HIT: hit 1 of 6 (4 quarter hearts) at 120%: Link's life 80 -> 76 (lost 4)"));
    step(5500, &ctx);
    CHECK(life_step_calls == 6 && life_of(link_actor) == 52 && W.ltest_i == 6);   /* 4, 5, 5, 5, 5, 4: floor(24 x 1.2) = 28 */
    CHECK(logged("hit 2 of 6 (4 quarter hearts) at 120%: Link's life 76 -> 71 (lost 5)") && logged("hit 6 of 6 (4 quarter hearts) at 120%: Link's life 56 -> 52 (lost 4)"));
    step(8000, &ctx);
    CHECK(life_step_calls == 6 && life_of(link_actor) == 52);                    /* the six are all */
    /* the rule goes off in the middle: nothing is made while the percentage is 100, and the seconds are counted again from the next time it is above 100 */
    fresh();
    enemies_on(1);
    link_actor = add_actor("Player_Link", ~0ULL, 80, 0, 0, 0, 4);
    peer_lists(0xDC02, 2);
    baba_at(0xDC02, 2, 2, 3);
    join_settle();
    damage_rule = 1;
    link_hits_parse("8@1,8@2");
    step(1500, &ctx);
    CHECK(life_step_calls == 1 && W.ltest_i == 1);
    damage_rule = 0;
    step(3000, &ctx);
    CHECK(DM.pct == 100 && life_step_calls == 1);                                /* nothing while the rule is off */
    damage_rule = 1;
    step(900, &ctx);
    CHECK(life_step_calls == 1);                                                 /* (the seconds start again: the second hit is 2 s from the new start) */
    step(2000, &ctx);
    CHECK(life_step_calls == 2 && W.ltest_i == 2);
    /* Link has no Life component (a game that is not in play yet): said once, nothing is made, nothing is retried */
    fresh();
    enemies_on(1);
    new_link();
    peer_lists(0xDC03, 2);
    baba_at(0xDC03, 2, 2, 3);
    join_settle();
    damage_rule = 1;
    link_hits_parse("4@1,4@2");
    log_clear();
    step(6000, &ctx);
    CHECK(life_step_calls == 0 && logged_count("HOS_COOP_TEST_LINK_HIT: Link's Life component was not found") == 1);
    puts("PASS world game side: HOS_COOP_TEST_LINK_HIT hits Link through the game's own Life step once rule 52's percentage is above 100 (the seconds counted from there, again after a pause), the damage hook scales each hit with its carry, nothing without the rule, and a missing Life component is said once");
}

int main(int argc, char **argv) {
    (void)argc, (void)argv;
    regions[0].mem = calloc(1, regions[0].size), regions[1].mem = calloc(1, regions[1].size);
    the_sys = galloc(0x1000);
    st(0x84eb0d90ull, the_sys, 8);
    {   /* the event manager: a holder that points at the manager object, no event playing */
        const uint64_t holder = galloc(16);
        ev_events = galloc(0x80);
        st(0x84c9e090ull, holder, 8), st(holder, ev_events, 8);
    }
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
    gohma_test_hits_are_read_from_the_environment();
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
    a_hit_before_the_owners_percentage_says_so();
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
    gohma_is_listed_by_bit_32_in_her_map();
    gohma_ready_follows_her_brain();
    gohma_ready_is_latched_for_the_visit();
    gohma_hits_are_scaled_by_her_percentage();
    gohma_unready_hits_are_not_counted();
    gohma_follows_the_totals_of_the_room_once_ready();
    gohma_dies_by_her_own_death_flow_when_the_room_kills_her();
    gohma_death_waits_for_an_event_and_is_retried_but_never_deleted();
    gohma_forged_deaths_do_nothing();
    gohma_dies_when_all_her_life_is_counted();
    gohma_late_joiner_is_seeded_and_not_made_to_fight_again();
    gohma_late_joiner_after_her_death_sees_her_die();
    gohma_abandoned_fight_starts_over();
    gohma_follows_the_rule_and_the_consent();
    gohma_gone_is_not_dead();
    gohma_a_kill_from_a_copy_that_is_not_in_the_fight_is_not_believed();
    gohma_owner_leaves_and_the_fight_goes_on();
    gohma_both_wake_in_the_same_frame();
    gohma_writer_and_policy_white_box();
    damage_is_scaled_by_the_members_of_the_fight();
    damage_in_a_boss_fight_counts_her_lifes_members();
    a_closed_gate_ends_the_busy_count();
    a_closed_gate_says_paused_after_six_seconds();
    a_closed_gate_says_why();
    gohma_test_hits_parse();
    gohma_test_hits_go_through_the_games_life_step();
    gohma_test_hits_kill_her_by_the_totals();
    gohma_test_hits_meet_her_guard();
    gohma_test_death_modes();
    link_test_hits_parse();
    link_test_hits_go_through_the_games_life_step();
    if (failures) {
        fprintf(stderr, "FAIL: %d checks\n", failures);
        return 1;
    }
    puts("PASS: the shared world's game side");
    return 0;
}
