/* Rays against the game's own collision (world.h): the game's query, built below the caller's stack and run with
   game_call under a shared hold of the physics world's lock taken without a wait that could hang; the hit's kind found
   by the same ray against one kind's layers at a time, its actor by its body's handle; every hit along a ray by casting
   on from past each. Shapes (a sphere, a capsule, a box) swept or put in place by the game's own shape query, built
   the same way, under the same lock, every hit from its collector and each hit's kind its body's own layer. What was
   read of the game: world.h and docs/dev/reference/world.md. */
#include "../hos.h"
#ifndef LONGSHOT_ENV_H   /* (env_on_or: the switches' one rule) */
#include "../../gpu/vk/compat/longshot_env.h"
#endif
#include "actors.h"
#include "flags.h"
#include "game.h"
#include "world.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* (host/hos_thread.c, host/nn_os_sync.c: nn::os's HLE, called as the game's own calls reach it) */
void imp__ZN2nn2os11GetTlsValueENS0_7TlsSlotE(Ctx *c);
void imp__ZN2nn2os16GetCurrentThreadEv(Ctx *c);
void imp__ZN2nn2os17GetThreadPriorityEPKNS0_10ThreadTypeE(Ctx *c);
void imp__ZN2nn2os12TryLockMutexEPNS0_9MutexTypeE(Ctx *c);
void imp__ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE(Ctx *c);
void imp__ZN2nn2os23SignalConditionVariableEPNS0_21ConditionVariableTypeE(Ctx *c);

#define LOCK_READERS 0x10000ULL     /* the state's mark of readers (bits 16 and up 1: no writer) */
#define LOCK_WRITER 0x20000ULL      /* a state of this or more: a writer's thread in bits 16 and up */
#define BUSY_SPIN_NS 50000          /* a busy lock tried again for this long (a body's change: 2 to 81 us in the runs) */
#define BUSY_SLEEP_NS 1000000       /* then, once a frame, slept on this long with the core given up: no CPU of the mod's
                                       (its callbacks' budget is CPU time), at most this much of the frame */

static volatile uint64_t n_casts, n_requests, n_busy_tries, n_slept, n_busy_given_up, n_ns, n_slowest_ns;

/* HOS_WORLD_RAY=0 (a kill switch): no ray, as on a build without one (has("world.ray") false) */
int game_world_ray_ready(void) {
    static int ready = -1;
    int r = __atomic_load_n(&ready, __ATOMIC_RELAXED);
    if (r < 0) {
        r = env_on_or("HOS_WORLD_RAY", 1) && !hos_game_is_mkw() && !strcmp(hos_main_build_id, GAME_WORLD_BUILD) &&
            game_has(GAME_RAY_EXECUTE) && game_has(GAME_WORLD_READ_LOCK) && game_has(GAME_WORLD_READ_UNLOCK);
        __atomic_store_n(&ready, r, __ATOMIC_RELAXED);
    }
    return r;
}

void game_world_ray_stats(uint64_t *casts, uint64_t *busy_tries, uint64_t *slept, uint64_t *busy_given_up) {
    *casts = __atomic_load_n(&n_casts, __ATOMIC_RELAXED);
    *busy_tries = __atomic_load_n(&n_busy_tries, __ATOMIC_RELAXED);
    *slept = __atomic_load_n(&n_slept, __ATOMIC_RELAXED);
    *busy_given_up = __atomic_load_n(&n_busy_given_up, __ATOMIC_RELAXED);
}

static uint64_t peek64(uint64_t base, uint64_t off) {
    uint64_t v = 0;
    return game_peek_at(base, off, &v, 8) ? v : 0;
}

/* an nn::os HLE called with one argument on this thread's context, as the game's call would; its x0 */
static uint64_t os_call(Ctx *c, void (*f)(Ctx *), uint64_t a0) {
    const uint64_t x0 = c->x[0];
    c->x[0] = a0;
    f(c);
    const uint64_t r = c->x[0];
    c->x[0] = x0;
    return r;
}

/* the priority the world's lock reads for this thread (f_81211350): its game thread record's, else nn::os's */
static uint32_t lock_priority(Ctx *c, uint64_t runtime) {
    uint32_t slot = 0, prio = 0;
    if (game_peek_at(runtime, GAME_RUNTIME_TLS_SLOT_AT, &slot, 4)) {
        const uint64_t rec = os_call(c, imp__ZN2nn2os11GetTlsValueENS0_7TlsSlotE, slot);
        const uint64_t info = rec && peek64(rec, GAME_THREAD_RECORD_THREAD_AT) ? peek64(rec, GAME_THREAD_RECORD_INFO_AT) : 0;
        if (info && game_peek_at(info, GAME_THREAD_INFO_PRIORITY_AT, &prio, 4)) return prio;
    }
    const uint64_t self = os_call(c, imp__ZN2nn2os16GetCurrentThreadEv, 0);
    return (uint32_t)os_call(c, imp__ZN2nn2os17GetThreadPriorityEPKNS0_10ThreadTypeE, self);
}

/* the shared hold, as the game's shared lock takes it, never waiting: 1 held; 0 busy (a writer, or the mutex held).
   hp: a thread of priority 16 or less (a reader counts 1, no mutex held while it reads) */
static int try_read(Ctx *c, uint64_t world, int hp) {
    uint64_t *state = (uint64_t *)game_guest_at(world, GAME_WORLD_LOCK_STATE_AT, 8);
    if (!state || ((uintptr_t)state & 7)) return 0;
    const uint64_t mutex = world + GAME_WORLD_LOCK_MUTEX_AT, cond = world + GAME_WORLD_LOCK_COND_AT;
    const uint64_t inc = hp ? 1 : 0x400;
    uint64_t s = __atomic_load_n(state, __ATOMIC_ACQUIRE);
    if (hp) {   /* others reading: added by a compare-and-swap, as the game's fast path does */
        while ((s & ~0xffffULL) == LOCK_READERS)
            if (__atomic_compare_exchange_n(state, &s, s + inc, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                HOS_WRITTEN(state, 8);
                return 1;
            }
        if (s) return 0;   /* (a writer) */
    }
    /* from 0 (or any count, for a reader above 16): under the mutex, taken only if free */
    if (!os_call(c, imp__ZN2nn2os12TryLockMutexEPNS0_9MutexTypeE, mutex)) return 0;
    s = __atomic_load_n(state, __ATOMIC_ACQUIRE);
    if (s >= LOCK_WRITER) {   /* (a writer holds the mutex while it writes: not seen with it ours, but not taken) */
        os_call(c, imp__ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE, mutex);
        return 0;
    }
    while (!__atomic_compare_exchange_n(state, &s, s ? s + inc : (inc | LOCK_READERS), 0, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
    }
    HOS_WRITTEN(state, 8);
    if (!s) os_call(c, imp__ZN2nn2os23SignalConditionVariableEPNS0_21ConditionVariableTypeE, cond);   /* (the game's) */
    if (hp) os_call(c, imp__ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE, mutex);   /* (above 16 it stays held, as the game's) */
    return 1;
}

static void put32(uint8_t *p, size_t at, uint32_t v) { memcpy(p + at, &v, 4); }
static void put64(uint8_t *p, size_t at, uint64_t v) { memcpy(p + at, &v, 8); }

/* ---- one cast ---- */

typedef struct {
    Ctx *c;
    uint64_t world, filter_vt, frame;
    int hp;                 /* the lock's reader of priority 16 or less */
    uint32_t group;         /* the collision group passed through (ignore), and its flag */
    int group_on, group_flag;
} Caster;

typedef struct {
    int hit;
    float pos[3], normal[3];
    uint64_t body;          /* the hit body's handle */
} RawHit;

static uint64_t busy_frame = ~0ULL, slept_frame = ~0ULL;   /* (main thread only: the frame the lock was busy, slept in) */

/* the shared hold, never a wait that could hang: tried again for BUSY_SPIN_NS, then once a frame a sleep of BUSY_SLEEP_NS
   with the core given up (the mod's CPU untouched), then busy for the rest of the frame. 1 held, 0 busy */
static int acquire(Caster *k) {
    if (try_read(k->c, k->world, k->hp)) return 1;
    __atomic_add_fetch(&n_busy_tries, 1, __ATOMIC_RELAXED);
    if (busy_frame == k->frame) goto given_up;   /* (still busy this frame: no wait again) */
    for (const int64_t t0 = hos_now_ns(); hos_now_ns() - t0 < BUSY_SPIN_NS;) {
        hos_vcore_yield();
        if (try_read(k->c, k->world, k->hp)) return 1;
    }
    if (slept_frame != k->frame) {
        slept_frame = k->frame;
        __atomic_add_fetch(&n_slept, 1, __ATOMIC_RELAXED);
        hos_sleep_ns(BUSY_SLEEP_NS);   /* (the core given up: host/hos_thread.c sleep_away) */
        if (try_read(k->c, k->world, k->hp)) return 1;
    }
given_up:
    busy_frame = k->frame;
    __atomic_add_fetch(&n_busy_given_up, 1, __ATOMIC_RELAXED);
    return 0;
}

/* the query, as the game builds its own (f_80e865e0): from `from` to `to`, the entity layers and sub-layers it hits,
   the collision group it passes through (f_80e86ac0's fields) */
static void build_query(uint8_t *p, uint64_t q, const Caster *k, const float from[3], const float to[3],
                        uint64_t layers, uint64_t sublayers) {
    memset(p, 0, GAME_RAY_QUERY_SIZE);
    put64(p, 0x00, GAME_RAY_QUERY_VTABLE);
    memcpy(p + 0x08, from, 12);
    memcpy(p + 0x14, to, 12);
    const float none = -1.0f;   /* (the fraction before a hit) */
    memcpy(p + 0x3c, &none, 4);
    put64(p, 0x60, q + 0x128);   /* its filter */
    put32(p, 0x90, 1);
    put32(p, 0x114, 1);
    p[0x118] = 4;
    put64(p, 0x120, ~0ULL);      /* (the hit body: none yet) */
    put64(p, 0x128, k->filter_vt + 0x10);
    put32(p, 0x130, 3 | (k->group_on && k->group_flag ? 0x1000u : 0));   /* the ray's own layer (the player's) */
    put32(p, 0x134, k->group_on ? k->group : 0);                         /* the collision group it passes through */
    put64(p, 0x138, layers & ~0xc000ULL);   /* the entity layers it hits (bits 14 and 15 cleared, as the game's) */
    put64(p, 0x140, sublayers);
    put64(p, 0x148, 0x3fffff);
    put64(p, 0x150, GAME_SUBLAYERS_DEFAULT);
    put64(p, 0x158, 1);
    if (k->group_on) put32(p, 0x94, k->group), p[0x98] = (uint8_t)(k->group_flag != 0);
}

static int finite3(const float v[3]) { return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]); }

/* the game's nearest hit from a to b: 1 cast, 0 busy, -1 the call failed */
static int raw_cast(Caster *k, const float a[3], const float b[3], uint64_t layers, uint64_t sublayers, RawHit *o) {
    memset(o, 0, sizeof *o);
    if (!layers) return 1;   /* (nothing to hit) */
    const uint64_t q = (k->c->x[31] - 0x200) & ~0xfULL;   /* (below the caller's stack, as game_call's callers put it) */
    uint8_t *p = (uint8_t *)hos_guest_range(q, GAME_RAY_QUERY_SIZE);
    if (!p) return -1;
    if (!acquire(k)) return 0;
    build_query(p, q, k, a, b, layers, sublayers);
    HOS_WRITTEN(p, GAME_RAY_QUERY_SIZE);
    uint64_t hit = 0;
    const int ran = game_call(k->c, GAME_RAY_EXECUTE, q, 1, (const uint64_t[]){q}, &hit);
    game_call(k->c, GAME_WORLD_READ_UNLOCK, q, 1, (const uint64_t[]){k->world}, NULL);   /* (the game's own unlock) */
    if (!ran) return -1;
    __atomic_add_fetch(&n_casts, 1, __ATOMIC_RELAXED);
    if ((hit & 1) && (p[0x20] & 1)) {
        memcpy(o->pos, p + 0x24, 12);
        memcpy(o->normal, p + 0x30, 12);
        memcpy(&o->body, p + 0x120, 8);
        if (o->body == ~0ULL) o->body = 0;
        o->hit = finite3(o->pos) && finite3(o->normal);
    }
    return 1;
}

/* ---- what to hit, and what was hit ---- */

static uint64_t kind_layers(int kind) {
    switch (kind) {
    case GAME_RAY_GROUND: return GAME_LAYERS_GROUND;
    case GAME_RAY_OBJECT: return GAME_LAYERS_OBJECT;
    case GAME_RAY_CHARACTER: return GAME_LAYERS_CHARACTER;
    case GAME_RAY_PLAYER: return GAME_LAYERS_PLAYER;
    case GAME_RAY_WATER: return GAME_LAYERS_WATER;
    default: return 0;
    }
}

static float dist3(const float a[3], const float b[3]) {
    const float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    return sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

/* the nearest hit of a request's kinds from a to b: 1 cast, 0 busy, -1 failed */
static int nearest(Caster *k, const float a[3], const float b[3], unsigned kinds, RawHit *o) {
    uint64_t layers = 0;
    for (int kd = 0; kd < GAME_RAY_KINDS; kd++)
        if (kinds >> kd & 1) layers |= kind_layers(kd);
    return raw_cast(k, a, b, layers, GAME_SUBLAYERS_DEFAULT, o);
}

/* the same body hit again (by its handle; without one, at the same place) */
static int same_hit(const RawHit *h, const RawHit *g) {
    if (!h->hit || !g->hit) return 0;
    if (h->body && g->body) return h->body == g->body;
    return dist3(h->pos, g->pos) < 0.01f;
}

/* which of the asked kinds the hit is: the ray again with one kind's layers at a time, the commonest first, until the
   same body is hit (the last kind left needs no cast). -1 when the lock was busy */
static int classify(Caster *k, const float a[3], const float b[3], unsigned kinds, const RawHit *h) {
    static const int order[] = {GAME_RAY_GROUND, GAME_RAY_CHARACTER, GAME_RAY_OBJECT, GAME_RAY_WATER, GAME_RAY_PLAYER};
    unsigned left = kinds & GAME_RAY_ALL_KINDS;
    for (unsigned i = 0; i < sizeof order / sizeof order[0]; i++) {
        const int kd = order[i];
        if (!(left >> kd & 1)) continue;
        if (!(left & ~(1u << kd))) return kd;   /* (the last one left) */
        RawHit g;
        const int r = nearest(k, a, b, 1u << kd, &g);
        if (r != 1) return -1;
        if (same_hit(h, &g)) return kd;
        left &= ~(1u << kd);
    }
    return GAME_RAY_GROUND;
}

/* a rigid body's handle, as the query reports a hit body (f_8121dd00) */
static uint64_t body_handle(uint64_t body) {
    const uint64_t h = body ? peek64(body, GAME_BODY_HANDLE_AT) : 0;
    return h ? peek64(h, 8) : 0;
}

/* an actor's bodies: its main rigid body, its character controller's own (+0x20), and the body the controller drives
   (controller +0x10 -> +0x108: Link's, found in a run by its handle) */
#define ACTOR_BODIES 3
static int actor_bodies(uint64_t actor, uint64_t out[ACTOR_BODIES]) {
    int n = 0;
    const uint64_t main = game_actor_body(actor), cct = game_actor_controller(actor);
    const uint64_t own = cct ? peek64(cct, 0x20) : 0, driver = cct ? peek64(cct, 0x10) : 0;
    const uint64_t driven = driver ? peek64(driver, 0x108) : 0;
    if (main) out[n++] = main;
    if (own) out[n++] = own;
    if (driven) out[n++] = driven;
    return n;
}

/* the listed actor one of whose bodies has the handle */
static int actor_of(uint64_t handle, uint32_t *id, uint32_t *generation) {
    if (!handle) return 0;
    for (int i = 0, n = game_actors_count(); i < n; i++) {
        const GameActor *a = game_actors_at(i);
        uint64_t bodies[ACTOR_BODIES];
        const int nb = a ? actor_bodies(a->address, bodies) : 0;
        for (int j = 0; j < nb; j++)
            if (body_handle(bodies[j]) == handle) {
                *id = a->id, *generation = a->generation;
                return 1;
            }
    }
    return 0;
}

/* the collision group an actor's bodies share (f_803f2dd0's: the body's +0x150 -> +0xc, its flag +9 & 0xf0) */
static int actor_group(uint64_t actor, uint32_t *group, int *flag) {
    uint64_t bodies[ACTOR_BODIES];
    const int nb = actor_bodies(actor, bodies);
    for (int j = 0; j < nb; j++) {
        const uint64_t info = peek64(bodies[j], GAME_BODY_GROUP_AT);
        uint8_t f = 0;
        if (info && game_peek_at(info, 0xc, group, 4) && game_peek_at(info, 9, &f, 1)) {
            *flag = (f & 0xf0) != 0;
            return 1;
        }
    }
    return 0;
}

/* a raw hit as the API's, its distance from `from` (the ray's own start), its kind and actor */
static void finish(GameRayHit *o, const RawHit *h, const float from[3], const float cast_from[3], int kind, int find) {
    memset(o, 0, sizeof *o);
    o->hit = 1;
    memcpy(o->position, h->pos, 12);
    memcpy(o->normal, h->normal, 12);
    o->distance = dist3(from, h->pos);
    o->inside = dist3(cast_from, h->pos) < 1e-3f;
    o->kind = kind;
    o->body = h->body;
    memcpy(o->center, h->pos, 12);
    if (find && kind != GAME_RAY_GROUND && kind != GAME_RAY_WATER)
        actor_of(h->body, &o->actor_id, &o->actor_generation);
}

/* HOS_RAY_TRACE=1 (a diagnostic): the first casts each logged, busy waits, and every 600 casts the counts and times */
static int ray_trace(void) {
    static int v = -1;
    int on = __atomic_load_n(&v, __ATOMIC_RELAXED);
    if (on < 0) {
        const char *e = getenv("HOS_RAY_TRACE");
        __atomic_store_n(&v, on = e && *e && *e != '0', __ATOMIC_RELAXED);
    }
    return on;
}

/* the world to ask now, and who asks (its lock's reader), passing through an actor's bodies: 0 no world (the title
   screen, a load) */
static int caster(Ctx *c, uint64_t ignore, uint64_t frame, Caster *k) {
    const uint64_t runtime = peek64(GAME_RUNTIME_SLOT, 0);
    const uint64_t manager = runtime ? peek64(runtime, GAME_RUNTIME_PHYSICS_AT) : 0;
    const uint64_t world = manager ? peek64(manager, GAME_PHYSICS_WORLD_AT) : 0;
    const uint64_t vt = world ? peek64(world, 0) : 0;
    const uint64_t filter_vt = peek64(GAME_FILTER_VTABLE_SLOT, 0);
    if (!vt || peek64(vt, GAME_WORLD_READ_LOCK_SLOT) != GAME_WORLD_READ_LOCK ||
        peek64(vt, GAME_WORLD_READ_UNLOCK_SLOT) != GAME_WORLD_READ_UNLOCK || !filter_vt)
        return 0;
    *k = (Caster){.c = c, .world = world, .filter_vt = filter_vt, .frame = frame, .hp = lock_priority(c, runtime) <= 16};
    if (ignore) k->group_on = actor_group(ignore, &k->group, &k->group_flag);
    return 1;
}

static int cast(Ctx *c, const GameRayRequest *r, GameRayHit *out, int max, int find) {
    Caster k;
    if (!caster(c, r->ignore, r->frame, &k)) return -1;
    const unsigned kinds = r->kinds & GAME_RAY_ALL_KINDS;

    /* the hits from `from` on: after each, on from just past it; a body hit again at once (the ray inside it) is
       stepped through, so each body is one hit */
    const float len = dist3(r->from, r->to);
    const float dir[3] = {len > 0 ? (r->to[0] - r->from[0]) / len : 0, len > 0 ? (r->to[1] - r->from[1]) / len : 0,
                          len > 0 ? (r->to[2] - r->from[2]) / len : 0};
    float at[3] = {r->from[0], r->from[1], r->from[2]};
    RawHit last = {0};
    int n = 0;
    for (int casts = 0; n < max && casts < 4 * GAME_RAY_ALL_MAX; casts++) {
        RawHit h;
        const int rr = nearest(&k, at, r->to, kinds, &h);
        if (rr != 1) return -1;
        if (!h.hit) break;
        const float d = dist3(r->from, h.pos);
        if (same_hit(&h, &last) || d >= len) {   /* (still inside the last body: on through it) */
            const float step = 0.1f;
            float next = dist3(r->from, at) + step;
            if (next >= len) break;
            for (int i = 0; i < 3; i++) at[i] = r->from[i] + dir[i] * next;
            continue;
        }
        const int kind = classify(&k, at, r->to, kinds, &h);
        if (kind < 0) return -1;
        finish(&out[n++], &h, r->from, at, kind, find);
        last = h;
        const float next = d + 0.01f;
        if (next >= len) break;
        for (int i = 0; i < 3; i++) at[i] = r->from[i] + dir[i] * next;
    }
    if (ray_trace()) {
        static volatile long told;
        if (__atomic_add_fetch(&told, 1, __ATOMIC_RELAXED) <= 40)
            hos_log("world.ray: (%.2f %.2f %.2f)->(%.2f %.2f %.2f) kinds %#x ignore %s (group %#x): %d hit%s%s%s",
                    r->from[0], r->from[1], r->from[2], r->to[0], r->to[1], r->to[2], kinds,
                    r->ignore ? "an actor" : "none", k.group_on ? k.group : 0, n, n == 1 ? "" : "s",
                    n ? ", the first " : "", n ? (out[0].actor_id ? "an actor's" : "no actor's") : "");
    }
    return n;
}

static void count_request(int64_t t0);

int game_world_cast(const GameRayRequest *r, GameRayHit *out, int max, int find_actor) {
    Ctx *const c = hos_self() ? hos_ctx() : NULL;
    if (!c || !game_world_ray_ready()) return -2;
    if (max < 1) max = 1;
    if (max > GAME_RAY_ALL_MAX) max = GAME_RAY_ALL_MAX;
    /* (the core taken for the whole of it, as the game's own code holds one: nn::os's checkpoints and the calls) */
    const int take = !hos_vcore_held();
    if (take) hos_vcore_back();
    const int64_t t0 = hos_now_ns();
    const int n = cast(c, r, out, max, find_actor);
    if (n >= 0) count_request(t0);
    if (take) hos_vcore_away();
    return n;
}

/* the trace's time of a request (rays and shapes together), the core's taking left out */
static void count_request(int64_t t0) {
    const uint64_t ns = (uint64_t)(hos_now_ns() - t0);
    __atomic_add_fetch(&n_ns, ns, __ATOMIC_RELAXED);
    __atomic_add_fetch(&n_requests, 1, __ATOMIC_RELAXED);
    uint64_t was = __atomic_load_n(&n_slowest_ns, __ATOMIC_RELAXED);
    while (ns > was && !__atomic_compare_exchange_n(&n_slowest_ns, &was, ns, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
    const uint64_t req = __atomic_load_n(&n_requests, __ATOMIC_RELAXED);
    if (ray_trace() && req % 600 == 0)
        hos_log("world.ray: %llu requests, %llu casts (%.1f us a request on average, the slowest %.1f us), %llu busy "
                "at the first try, %llu slept on, %llu given up", (unsigned long long)req,
                (unsigned long long)__atomic_load_n(&n_casts, __ATOMIC_RELAXED),
                __atomic_load_n(&n_ns, __ATOMIC_RELAXED) / 1e3 / (double)req,
                __atomic_load_n(&n_slowest_ns, __ATOMIC_RELAXED) / 1e3,
                (unsigned long long)__atomic_load_n(&n_busy_tries, __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&n_slept, __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&n_busy_given_up, __ATOMIC_RELAXED));
}

/* ---- shapes (world.h): the game's shape query, built below the caller's stack as the ray's is ---- */

#define SQ_SHAPE_AT 0x08
#define SQ_FROM_AT 0x10
#define SQ_TO_AT 0x1c
#define SQ_COLLECTOR_AT 0x70
#define SQ_PASS_AT 0x8c          /* the groups passed through: 8 bytes each (the group, its flag), the count at +0x10c */
#define SQ_PASS_COUNT_AT 0x10c
#define SQ_PASS_MAX 16
#define SQ_FLAGS_AT 0x110
#define SQ_FLAGS_GAME 0xc        /* (as the game's own sphere query sets them, f_82ac68d0) */
#define SQ_FLAG_CLOSEST 0x80     /* with no length: the closest points (an overlap) in place of a sweep */
#define SQ_REACH_AT 0x11c        /* the closest points' distance */
#define SQ_OWN_LAYER_AT 0x128
#define SQ_GROUP_AT 0x12c
#define SQ_LAYERS_AT 0x130
#define SQ_HOLDER_AT 0xec0       /* the builder's, the shape at +8 */
#define SQ_MODE_NEAREST 0
#define SQ_MODE_ALL 2
#define SQ_ARGS 0x40             /* below the query: the builders' vectors */
#define SQ_CONTACTS_MAX 1024     /* (the collector's contacts read at most) */

typedef struct {
    uint64_t class_slot, build, free;
} ShapeClass;

static const ShapeClass shape_classes[] = {
    [GAME_SHAPE_SPHERE] = {GAME_SHAPE_SPHERE_CLASS_SLOT, GAME_SHAPE_SPHERE_BUILD, GAME_SHAPE_SPHERE_FREE},
    [GAME_SHAPE_CAPSULE] = {GAME_SHAPE_CAPSULE_CLASS_SLOT, GAME_SHAPE_CAPSULE_BUILD, GAME_SHAPE_CAPSULE_FREE},
    [GAME_SHAPE_BOX] = {GAME_SHAPE_BOX_CLASS_SLOT, GAME_SHAPE_BOX_BUILD, GAME_SHAPE_BOX_FREE},
};

int game_world_shape_ready(void) {
    static int ready = -1;
    int r = __atomic_load_n(&ready, __ATOMIC_RELAXED);
    if (r < 0) {
        r = game_world_ray_ready() && game_has(GAME_SHAPE_QUERY_INIT) && game_has(GAME_SHAPE_EXECUTE);
        for (unsigned i = 0; r && i < sizeof shape_classes / sizeof shape_classes[0]; i++)
            r = game_has(shape_classes[i].build) && game_has(shape_classes[i].free);
        __atomic_store_n(&ready, r, __ATOMIC_RELAXED);
    }
    return r;
}

typedef struct {
    float pos[3], normal[3];   /* the contact on what was hit, the normal as the game gives it */
    float fraction, depth;     /* the sweep's fraction at it, and how far the shape went (an overlap's: 0, its depth) */
    uint64_t body;             /* the hit rigid body (0: none the game names) */
    uint32_t layer;            /* its own layer word (the filter's +0x150 -> +8): the layer in bits 0 to 5 */
    uint32_t group;            /* its collision group (+0x150 -> +0xc): an actor's bodies share one */
} Contact;

static int layer_kind(uint32_t word);

/* the same thing hit: the same body, or another body of the same actor (its collision group; not the ground's or the
   water's, whose bodies may share one) */
static int same_thing(const Contact *a, const Contact *b) {
    if (a->body && a->body == b->body) return 1;
    const int k = layer_kind(a->layer);
    return a->group && a->group == b->group && k != GAME_RAY_GROUND && k != GAME_RAY_WATER && k == layer_kind(b->layer);
}

/* one query of the shape: 1 run (up to max contacts in cs, each body's nearest, *nc of them), 0 busy, -1 the calls
   failed */
static int shape_query(Caster *k, const GameShapeRequest *r, uint64_t layers, int mode, Contact *cs, int max, int *nc) {
    *nc = 0;
    if (!layers) return 1;
    if (r->shape < 0 || r->shape > GAME_SHAPE_BOX) return -1;
    const ShapeClass *sc = &shape_classes[r->shape];
    const uint64_t cls = peek64(sc->class_slot, 0);
    if (!cls || peek64(cls + 0x10, GAME_SHAPE_FREE_SLOT) != sc->free) return -1;
    /* the builders' vectors at base, the query above them; the calls run below base */
    const uint64_t base = (k->c->x[31] - 0x200 - SQ_ARGS - GAME_SHAPE_QUERY_SIZE) & ~0x3fULL, q = base + SQ_ARGS;
    uint8_t *const a = (uint8_t *)hos_guest_range(base, SQ_ARGS + GAME_SHAPE_QUERY_SIZE);
    if (!a) return -1;
    uint8_t *const p = a + SQ_ARGS;
    memset(a, 0, SQ_ARGS + GAME_SHAPE_QUERY_SIZE);
    HOS_WRITTEN(a, SQ_ARGS + GAME_SHAPE_QUERY_SIZE);
    if (!game_call(k->c, GAME_SHAPE_QUERY_INIT, base, 7, (const uint64_t[]){q, 0, (uint64_t)mode, 3, 0, 1, 0}, NULL))
        return -1;
    put64(p, 0, cls + 0x10);
    GameCallMore more = {0};
    uint64_t args[3] = {q + SQ_HOLDER_AT, base, base + 0x10};
    int nargs = 3;
    float *v = (float *)a;   /* (a: base +0, b: base +0x10) */
    switch (r->shape) {
    case GAME_SHAPE_SPHERE:
        nargs = 1, more.floats = 1, more.in_s[0] = r->radius;
        break;
    case GAME_SHAPE_CAPSULE:
        v[1] = -r->half_height, v[5] = r->half_height;
        more.floats = 1, more.in_s[0] = r->radius;
        break;
    default:   /* a box: its half extents, its centre the query's position */
        memcpy(v, r->half, 12);
        break;
    }
    HOS_WRITTEN(a, SQ_ARGS);
    HOS_WRITTEN(p, 8);
    uint64_t shape = 0;
    if (game_call_more(k->c, sc->build, base, nargs, args, NULL, &more)) shape = peek64(q + SQ_HOLDER_AT, 8);
    int ran = 0;
    if (shape) {
        put64(p, SQ_SHAPE_AT, shape);
        memcpy(p + SQ_FROM_AT, r->from, 12);
        memcpy(p + SQ_TO_AT, r->overlap ? r->from : r->to, 12);
        put32(p, SQ_OWN_LAYER_AT, 3 | (k->group_on && k->group_flag ? 0x1000u : 0));   /* (the player's, as the ray's) */
        put32(p, SQ_GROUP_AT, k->group_on ? k->group : 0);
        put64(p, SQ_LAYERS_AT, layers & ~0xc000ULL);
        uint32_t passes;
        memcpy(&passes, p + SQ_PASS_COUNT_AT, 4);
        if (k->group_on && passes < SQ_PASS_MAX) {   /* (as f_8387ad90 adds one) */
            put32(p, SQ_PASS_AT + 8 * passes, k->group);
            p[SQ_PASS_AT + 8 * passes + 4] = (uint8_t)(k->group_flag != 0);
            put32(p, SQ_PASS_COUNT_AT, passes + 1);
        }
        uint16_t flags;
        memcpy(&flags, p + SQ_FLAGS_AT, 2);
        flags |= SQ_FLAGS_GAME | (r->overlap ? SQ_FLAG_CLOSEST : 0);
        memcpy(p + SQ_FLAGS_AT, &flags, 2);
        const float reach = 0;
        memcpy(p + SQ_REACH_AT, &reach, 4);
        HOS_WRITTEN(p, 0x180);
        if (acquire(k)) {
            ran = game_call(k->c, GAME_SHAPE_EXECUTE, base, 1, (const uint64_t[]){q}, NULL) ? 1 : -1;
            game_call(k->c, GAME_WORLD_READ_UNLOCK, base, 1, (const uint64_t[]){k->world}, NULL);
        }
    }
    if (ran == 1) {
        __atomic_add_fetch(&n_casts, 1, __ATOMIC_RELAXED);
        const uint64_t coll = peek64(q, SQ_COLLECTOR_AT);
        uint32_t count = 0;
        const uint64_t entries = coll && game_peek_at(coll, 8, &count, 4) ? peek64(coll, 0x28) : 0;
        /* every contact (a mesh gives one a triangle), each body's first in the sweep kept */
        for (uint32_t i = 0; entries && i < count && i < SQ_CONTACTS_MAX; i++) {
            const uint64_t rec = peek64(entries + 16 * i, 0);
            uint8_t ef = 0;
            uint16_t rf = 0;
            Contact ct;
            if (!rec || !game_peek_at(entries + 16 * i, 8, &ef, 1) || !game_peek_at(rec, 0x5c, &rf, 2)) continue;
            if ((rf & 4) || (ef & 2)) continue;   /* (the game's own reader skips it) */
            if (!game_peek_at(rec, 0, ct.pos, 12) || !game_peek_at(rec, 0x18, ct.normal, 12) ||
                !game_peek_at(rec, 0x50, &ct.fraction, 4) || !game_peek_at(rec, 0x54, &ct.depth, 4))
                continue;
            if (!(ef & 1))   /* the contact on what was hit (f_80aeb9e0's side 1) */
                for (int j = 0; j < 3; j++) ct.pos[j] += ct.normal[j] * ct.depth;
            if (!finite3(ct.pos) || !finite3(ct.normal) || !(ct.fraction >= 0 && ct.fraction <= 1)) continue;
            ct.body = (ef & 1) ? peek64(rec, 0x68) : (rf & 0x800) ? 0 : peek64(rec, 0x60);
            const uint64_t info = ct.body ? peek64(ct.body, GAME_BODY_GROUP_AT) : 0;
            ct.layer = ~0u, ct.group = 0;
            if (info) game_peek_at(info, 8, &ct.layer, 4), game_peek_at(info, 0xc, &ct.group, 4);
            int j = 0;
            while (j < *nc && !same_thing(&ct, &cs[j])) j++;
            if (j < *nc) {
                if (ct.fraction < cs[j].fraction) cs[j] = ct;
            } else if (*nc < max) {
                cs[(*nc)++] = ct;
            } else {   /* (full: the farthest given way to a nearer one) */
                int far = 0;
                for (int m = 1; m < *nc; m++)
                    if (cs[m].fraction > cs[far].fraction) far = m;
                if (ct.fraction < cs[far].fraction) cs[far] = ct;
            }
        }
    }
    /* the class's destructor, the shape's too (none made: nothing of the query's own on the heap yet, and the destructor
       would read the missing shape) */
    if (shape) game_call(k->c, sc->free, base, 1, (const uint64_t[]){q}, NULL);
    return ran == 1 ? 1 : ran == 0 && shape ? 0 : -1;
}

/* the kind of a hit body by its own layer (-1: no layer read) */
static int layer_kind(uint32_t word) {
    if (word == ~0u) return -1;
    for (int kd = 0; kd < GAME_RAY_KINDS; kd++)
        if (kind_layers(kd) >> (word & 0x3f) & 1) return kd;
    return -1;
}

static int shape_cast(Ctx *c, const GameShapeRequest *r, GameRayHit *out, int max, int find) {
    Caster k;
    if (!caster(c, r->ignore, r->frame, &k)) return -1;
    const unsigned kinds = r->kinds & GAME_RAY_ALL_KINDS;
    uint64_t layers = 0;
    for (int kd = 0; kd < GAME_RAY_KINDS; kd++)
        if (kinds >> kd & 1) layers |= kind_layers(kd);
    Contact cs[GAME_SHAPE_ALL_MAX];
    int nc;
    const int all = max > 1 || r->overlap;
    if (shape_query(&k, r, layers, all ? SQ_MODE_ALL : SQ_MODE_NEAREST, cs, all ? GAME_SHAPE_ALL_MAX : 1, &nc) != 1)
        return -1;
    for (int i = 1; i < nc; i++)   /* (nearest first) */
        for (int j = i; j > 0 && cs[j].fraction < cs[j - 1].fraction; j--) {
            const Contact t = cs[j];
            cs[j] = cs[j - 1], cs[j - 1] = t;
        }
    const float len = r->overlap ? 0 : dist3(r->from, r->to);
    int n = 0;
    for (int i = 0; i < nc && n < max; i++) {
        GameRayHit *o = &out[n];
        memset(o, 0, sizeof *o);
        o->hit = 1;
        memcpy(o->position, cs[i].pos, 12);
        memcpy(o->normal, cs[i].normal, 12);
        const float f = r->overlap ? 0 : cs[i].fraction;
        o->distance = len * f;
        for (int j = 0; j < 3; j++) o->center[j] = r->from[j] + (r->to[j] - r->from[j]) * f;
        o->inside = r->overlap || o->distance < 1e-3f;
        const int kd = layer_kind(cs[i].layer);
        o->kind = kd >= 0 ? kd : GAME_RAY_GROUND;
        o->body = body_handle(cs[i].body);
        if (find && o->kind != GAME_RAY_GROUND && o->kind != GAME_RAY_WATER)
            actor_of(o->body, &o->actor_id, &o->actor_generation);
        n++;
    }
    return n;
}

int game_world_shape_cast(const GameShapeRequest *r, GameRayHit *out, int max, int find_actor) {
    Ctx *const c = hos_self() ? hos_ctx() : NULL;
    if (!c || !game_world_shape_ready()) return -2;
    if (max < 1) max = 1;
    if (max > GAME_SHAPE_ALL_MAX) max = GAME_SHAPE_ALL_MAX;
    const int take = !hos_vcore_held();
    if (take) hos_vcore_back();
    const int64_t t0 = hos_now_ns();
    const int n = shape_cast(c, r, out, max, find_actor);
    if (n >= 0) count_request(t0);
    if (take) hos_vcore_away();
    return n;
}

