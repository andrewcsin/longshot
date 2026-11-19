/* Co-op's down but not out, the game-free part (host/coop_downed.c as it is). Directed cases for every rule in host/coop_downed.h
   (the guard, the machine, the roster, the reviver, the pad, the rules, the clock text), the cases of daurosk's own fixture
   (tests/lichii/dbno_test.cpp at dbb31c81) translated with the numbers they use, the hostile numbers a member can send, and two
   and three games with a reviver run against each other over a delayed lossy link, with 48 random worlds checked against
   invariants that are computed here from the inputs, not by the code under test. tests/test_coop_downed.py compiles this with the
   code under test, and again with each deliberately broken copy of it (--mutations): every one must fail here.

   Dropped from their fixture: the host's ask and the /dbno chat command (the rules come signed here: the "rules" case), and the
   English notices (presentation, not ported); "every status the machine sends is one the codec takes" is "satisfies
   coop_downed_status_valid". Their fixture has no notice of its own: it comes from daurosk's project, which is licensed under the GPL
   version 3 (its LICENSE file) and whose other files are marked GPL-3.0-or-later, used with his permission (docs/coop.md, "Credits
   and ports").

   The thread cases run real threads (a game thread against the frame) and, to put the interleavings that matter in order, a
   rendezvous inside the guard's step (COOP_DOWNED_RACE_POINT, defined by the driver for this fixture only). */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <float.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

#include "coop_downed.h"

static int failures;
static const char *current_case = "";
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL: %s:%d (%s): %s\n", __FILE__, __LINE__, current_case, #x); failures++; } } while (0)
/* doctest's Approx(b).epsilon(e), as their fixture means it */
#define APPROX(a, b, e) (fabs((double)(a) - (double)(b)) < (e) * (1.0 + fmax(fabs((double)(a)), fabs((double)(b)))))
#define CHECK_NEAR(a, b, tol) do { const int64_t a_ = (int64_t)(a), b_ = (int64_t)(b); if (a_ < b_ - (int64_t)(tol) || a_ > b_ + (int64_t)(tol)) { \
        fprintf(stderr, "FAIL: %s:%d (%s): %s is %" PRId64 ", wanted %" PRId64 " +-%d\n", __FILE__, __LINE__, current_case, #a, a_, b_, (int)(tol)); failures++; } } while (0)

#define S 1000000ull
#define FRAME 50000ull   /* 20 frames a second */
#define ABSENT COOP_DOWNED_ABSENT

#define UP COOP_DOWNED_STATE_UP
#define DOWNED COOP_DOWNED_STATE_DOWNED
#define ST_OUT COOP_DOWNED_STATE_OUT
#define ST_SPEC COOP_DOWNED_STATE_SPECTATING
#define OFF COOP_DOWNED_GUARD_OFF
#define LAST COOP_DOWNED_GUARD_LAST_STAND
#define SHIELD COOP_DOWNED_GUARD_SHIELDED

static uint64_t rng_state = 0x9e3779b97f4a7c15ull;
static uint32_t rnd32(void) {
    rng_state ^= rng_state >> 12, rng_state ^= rng_state << 25, rng_state ^= rng_state >> 27;
    return (uint32_t)((rng_state * 0x2545F4914F6CDD1Dull) >> 32);
}

static int status_eq(const CoopDownedStatus *a, const CoopDownedStatus *b) {
    return a->player_number == b->player_number && a->state == b->state && a->left_tenths == b->left_tenths && a->reviver == b->reviver &&
           a->progress == b->progress;
}
#define ST(p, s, l, r, pr) ((CoopDownedStatus){(p), (s), (l), (r), (pr)})
#define IS_STATUS(got, p, s, l, r, pr) status_eq(&(got), &(CoopDownedStatus){(p), (s), (l), (r), (pr)})

static CoopDownedRules rules_on(int bleed, int tenths, int life) { return coop_downed_rules(1, bleed, tenths, life, ABSENT); }
/* the same with the spectate rule signed too (rule 61) */
static CoopDownedRules rules_spec(int bleed, int tenths, int life) { return coop_downed_rules(1, bleed, tenths, life, 1); }

static CoopDownedTeammate mate_at(uint8_t number, float x, float y, float z, int state, const char *scene) {
    CoopDownedTeammate t;
    memset(&t, 0, sizeof t);
    t.number = number, t.state = (uint8_t)state, t.in_game = 1, t.has_position = 1;
    t.position[0] = x, t.position[1] = y, t.position[2] = z;
    snprintf(t.scene, sizeof t.scene, "%s", scene);
    return t;
}
static CoopDownedTeammate mate(uint8_t number) { return mate_at(number, 1, 0, 0, UP, "spot00"); }

/* ---- the game's side, as a fake: what the machine asks of the game (CoopDownedGame), answered by a script */
typedef struct {
    int beside_takes, entrance_takes;                  /* 1: the game takes the move; 0: it refuses at once */
    CoopDownedMoved beside_answers, entrance_answers;  /* what the frames after the ask hear of it: DONE, FAILED, or NONE (never answers) */
    CoopDownedMoved arriving;                          /* the answer of the move asked last, heard by the next poll */
    int beside_asks, entrance_asks, polls, enemy_polls;
    uint8_t beside_to;
    int enemy_near;
    int camera_calls, camera_ends;
    uint8_t camera_watching;
    int camera_here, camera_null;
    float camera_offset[3];
} Fake;
static int fk_beside(void *u, uint8_t number) {
    Fake *f = u;
    f->beside_asks++, f->beside_to = number;
    if (!f->beside_takes) return 0;
    f->arriving = f->beside_answers;   /* a new move replaces one under way: its late answer is gone */
    return 1;
}
static int fk_entrance(void *u) {
    Fake *f = u;
    f->entrance_asks++;
    if (!f->entrance_takes) return 0;
    f->arriving = f->entrance_answers;
    return 1;
}
static CoopDownedMoved fk_moved(void *u) {
    Fake *f = u;
    const CoopDownedMoved a = f->arriving;
    f->arriving = COOP_DOWNED_MOVED_NONE;   /* an answer is heard once */
    f->polls++;
    return a;
}
static int fk_enemy(void *u) {
    Fake *f = u;
    f->enemy_polls++;
    return f->enemy_near;
}
static void fk_camera(void *u, uint8_t watching, int here, const float *offset) {
    Fake *f = u;
    f->camera_calls++;
    f->camera_watching = watching, f->camera_here = here, f->camera_null = offset == NULL;
    if (offset) memcpy(f->camera_offset, offset, sizeof f->camera_offset);
    if (watching == 0 && !here && !offset) f->camera_ends++;
}

/* ---- one player's game: the machine, its clock and what the frame is given */
enum { MAX_SENT = 4096, MAX_EVENTS = 256, MAX_TEAM = 10 };
typedef struct {
    CoopDownedMachine m;
    uint64_t now;
    CoopDownedRules rules;
    uint8_t self;
    int connected, guard_live, has_life, has_max;
    int32_t life, max_life;
    char scene[COOP_DOWNED_SCENE];
    float pos[3];
    CoopDownedTeammate team[MAX_TEAM];
    size_t team_n;
    int button;
    Fake fk;
    CoopDownedGame hooks;
    CoopDownedStatus sent[MAX_SENT];
    size_t n_sent;
    CoopDownedEvent ev[MAX_EVENTS];
    size_t n_ev;
} Game;

static void game_init(Game *g) {
    memset(g, 0, sizeof *g);
    coop_downed_machine_init(&g->m);
    g->now = 10 * S;
    g->rules = rules_on(ABSENT, ABSENT, ABSENT);
    g->self = 8;
    g->connected = g->guard_live = g->has_life = g->has_max = 1;
    g->life = 12, g->max_life = 40;
    snprintf(g->scene, sizeof g->scene, "spot00");
    g->team[0] = mate(1), g->team_n = 1;
    g->fk.beside_takes = g->fk.entrance_takes = 1;
    g->fk.beside_answers = g->fk.entrance_answers = COOP_DOWNED_MOVED_DONE;
    g->hooks = (CoopDownedGame){&g->fk, fk_beside, fk_entrance, fk_moved, fk_enemy, fk_camera};
}
static void team_set(Game *g, int n, const CoopDownedTeammate *t) {
    g->team_n = (size_t)n;
    for (int i = 0; i < n; i++) g->team[i] = t[i];
}

static CoopDownedOutput g_step(Game *g, int lethal) {
    g->now += FRAME;
    CoopDownedInput in;
    memset(&in, 0, sizeof in);
    in.now_us = g->now, in.rules = g->rules, in.self = g->self, in.connected = g->connected, in.guard_live = g->guard_live;
    in.lethal = lethal, in.has_life = g->has_life, in.life = g->life, in.has_max_life = g->has_max, in.max_life = g->max_life;
    memcpy(in.scene, g->scene, sizeof in.scene);
    memcpy(in.position, g->pos, sizeof in.position);
    in.team = g->team, in.team_n = g->team_n, in.button = g->button;
    CoopDownedOutput out;
    coop_downed_game_frame(&g->m, &g->hooks, &in, &out);
    if (out.has_write_life) g->life = out.write_life;
    if (out.has_send && g->n_sent < MAX_SENT) g->sent[g->n_sent++] = out.send;
    if (out.has_event && g->n_ev < MAX_EVENTS) g->ev[g->n_ev++] = out.event;
    return out;
}
/* a lethal hit as the guard leaves it: a quarter heart, and the flag */
static CoopDownedOutput g_down(Game *g) {
    g->life = COOP_DOWNED_LIFE;
    return g_step(g, 1);
}
static CoopDownedOutput g_run(Game *g, uint64_t us) {
    CoopDownedOutput out;
    memset(&out, 0, sizeof out);
    for (const uint64_t until = g->now + us; g->now < until;) out = g_step(g, 0);
    return out;
}
/* the same with player `from` holding the revive button all along */
static CoopDownedOutput g_run_held(Game *g, uint64_t us, uint8_t from) {
    CoopDownedOutput out;
    memset(&out, 0, sizeof out);
    for (const uint64_t until = g->now + us; g->now < until;) {
        coop_downed_hold(&g->m, from, 1, g->now);
        out = g_step(g, 0);
    }
    return out;
}
static int g_saw(const Game *g, CoopDownedEvent e) {
    for (size_t i = 0; i < g->n_ev; i++)
        if (g->ev[i] == e) return 1;
    return 0;
}

/* ---- the guard */

static void guard_kills(void) {
    current_case = "guard-kills";
    CoopDownedTaken t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, 12, 4);
    CHECK(t.sum == 4 && !t.lethal);
    t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, 12, 11);
    CHECK(t.sum == 11 && !t.lethal);
    /* exactly the last life, and more than it */
    t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, 12, 12);
    CHECK(t.sum == 11 && t.lethal);
    t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, 12, 80);
    CHECK(t.sum == 11 && t.lethal);
    t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, 2, 2);
    CHECK(t.sum == 1 && t.lethal);
    t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, 2, 1);
    CHECK(t.sum == 1 && !t.lethal);
    /* already on the last quarter: nothing more to take, and down */
    t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, 1, 1);
    CHECK(t.sum == 0 && t.lethal);
    t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, 1, 0);
    CHECK(t.sum == 0 && !t.lethal);
    /* healing and nothing are never touched */
    t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, 4, -8);
    CHECK(t.sum == -8 && !t.lethal);
    t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, 4, 0);
    CHECK(t.sum == 0 && !t.lethal);
    t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, 4, INT32_MIN);
    CHECK(t.sum == INT32_MIN && !t.lethal);
    /* a Link the game already has at no life is the game's */
    t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, 0, 4);
    CHECK(t.sum == 4 && !t.lethal);
    t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, 0, 0);
    CHECK(t.sum == 0 && !t.lethal);
    t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, -3, 4);
    CHECK(t.sum == 4 && !t.lethal);
    t = coop_downed_guarded(COOP_DOWNED_GUARD_LAST_STAND, INT32_MAX, INT32_MAX);
    CHECK(t.sum == INT32_MAX - 1 && t.lethal);
}

static void guard_off_shielded(void) {
    current_case = "guard-off-shielded";
    CoopDownedTaken t = coop_downed_guarded(COOP_DOWNED_GUARD_OFF, 4, 80);
    CHECK(t.sum == 80 && !t.lethal);
    t = coop_downed_guarded(COOP_DOWNED_GUARD_OFF, 4, 4);
    CHECK(t.sum == 4 && !t.lethal);
    t = coop_downed_guarded(COOP_DOWNED_GUARD_SHIELDED, 1, 80);
    CHECK(t.sum == 0 && !t.lethal);
    t = coop_downed_guarded(COOP_DOWNED_GUARD_SHIELDED, 1, -8);   /* a downed Link does not heal himself up */
    CHECK(t.sum == 0 && !t.lethal);
    t = coop_downed_guarded(COOP_DOWNED_GUARD_SHIELDED, 12, 12);
    CHECK(t.sum == 0 && !t.lethal);
    t = coop_downed_guarded((CoopDownedGuard)77, 4, 80);   /* a guard that is none of the three is the game's own */
    CHECK(t.sum == 80 && !t.lethal);
}

static void life_guard(void) {
    current_case = "life-guard";
    CoopDownedLifeGuard g;
    memset(&g, 0, sizeof g);
    CHECK(!coop_downed_life_guard_live(&g));
    CHECK(coop_downed_life_guard_get(&g) == OFF);
    CHECK(coop_downed_life_guard_step(&g, 4, 80) == 80);   /* off until the frame says otherwise */
    CHECK(!coop_downed_life_guard_take_lethal(&g));

    coop_downed_life_guard_set(&g, COOP_DOWNED_GUARD_LAST_STAND);
    CHECK(coop_downed_life_guard_step(&g, 12, 4) == 4);
    CHECK(!coop_downed_life_guard_take_lethal(&g));
    CHECK(coop_downed_life_guard_step(&g, 8, 8) == 7);
    CHECK(coop_downed_life_guard_get(&g) == SHIELD);
    CHECK(coop_downed_life_guard_step(&g, 1, 8) == 0);   /* a second hit in the same frame */
    CHECK(coop_downed_life_guard_take_lethal(&g));
    CHECK(!coop_downed_life_guard_take_lethal(&g));
    /* healing in the last stand is the game's, and does not count */
    coop_downed_life_guard_set(&g, COOP_DOWNED_GUARD_LAST_STAND);
    CHECK(coop_downed_life_guard_step(&g, 4, -8) == -8);
    CHECK(coop_downed_life_guard_get(&g) == LAST);
    CHECK(!coop_downed_life_guard_take_lethal(&g));

    coop_downed_life_guard_set_live(&g, 1);
    CHECK(coop_downed_life_guard_live(&g) == 1);
    coop_downed_life_guard_set_live(&g, 7);
    CHECK(coop_downed_life_guard_live(&g) == 1);
    coop_downed_life_guard_set_live(&g, 0);
    CHECK(!coop_downed_life_guard_live(&g));
}

/* Player report 34 (Kerbex's 0.11.0 log): a PvP hit of 2 at life 2 went in as the game's own hit, which the guard held at 1 (downed);
   400 ms later PvP's fallback wrote the life it expected, 0, and the downed Link died. */
static void guarded_write(void) {
    current_case = "guarded-write";
    CoopDownedLifeGuard g;
    memset(&g, 0, sizeof g);
    coop_downed_life_guard_set(&g, COOP_DOWNED_GUARD_LAST_STAND);
    /* the game's own hit: held back, downed */
    CHECK(coop_downed_life_guard_step(&g, 2, 2) == 1);
    CHECK(coop_downed_life_guard_get(&g) == SHIELD);
    /* the fallback write of what PvP expected: nothing more is taken */
    CHECK(coop_downed_guarded_write(&g, 1, 0) == 1);
    CHECK(coop_downed_life_guard_take_lethal(&g));
    CHECK(!coop_downed_life_guard_take_lethal(&g));   /* counted once */
    /* without the game's hit (it never came): the write itself downs him */
    coop_downed_life_guard_set(&g, COOP_DOWNED_GUARD_LAST_STAND);
    CHECK(coop_downed_guarded_write(&g, 2, 0) == COOP_DOWNED_LIFE);
    CHECK(coop_downed_life_guard_take_lethal(&g));
    /* a write that does not kill, and the rules off: as asked */
    coop_downed_life_guard_set(&g, COOP_DOWNED_GUARD_LAST_STAND);
    CHECK(coop_downed_guarded_write(&g, 8, 6) == 6);
    CHECK(!coop_downed_life_guard_take_lethal(&g));
    coop_downed_life_guard_set(&g, COOP_DOWNED_GUARD_OFF);
    CHECK(coop_downed_guarded_write(&g, 2, 0) == 0);
    CHECK(coop_downed_guarded_write(&g, 2, 5) == 5);   /* a raise is never held */
    CHECK(coop_downed_guarded_write(&g, 2, 2) == 2);
    coop_downed_life_guard_set(&g, COOP_DOWNED_GUARD_LAST_STAND);
    CHECK(coop_downed_guarded_write(&g, 2, 5) == 5);
    CHECK(coop_downed_life_guard_get(&g) == LAST);
    /* numbers at the ends of the range do not wrap */
    CHECK(coop_downed_guarded_write(&g, 5, INT32_MIN) == COOP_DOWNED_LIFE);
    coop_downed_life_guard_set(&g, COOP_DOWNED_GUARD_OFF);
    CHECK(coop_downed_guarded_write(&g, 5, INT32_MIN) == INT32_MIN);
    CHECK(coop_downed_guarded_write(&g, INT32_MIN, INT32_MAX) == INT32_MAX);
    coop_downed_life_guard_set(&g, COOP_DOWNED_GUARD_SHIELDED);
    CHECK(coop_downed_guarded_write(&g, 7, 0) == 7);
    CHECK(coop_downed_guarded_write(&g, 7, 3) == 7);
}

/* ---- threads: the game's and the frame's may run at once */
#ifdef _WIN32
typedef HANDLE Thread;
typedef struct { void (*fn)(void *); void *arg; } Start;
static DWORD WINAPI thread_main(void *p) {
    Start s = *(Start *)p;
    free(p);
    s.fn(s.arg);
    return 0;
}
static Thread thread_new(void (*fn)(void *), void *arg) {
    Start *s = malloc(sizeof *s);
    s->fn = fn, s->arg = arg;
    return CreateThread(NULL, 0, thread_main, s, 0, NULL);
}
static void thread_join(Thread t) {
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
}
static void yield_cpu(void) { SwitchToThread(); }
#else
typedef pthread_t Thread;
typedef struct { void (*fn)(void *); void *arg; } Start;
static void *thread_main(void *p) {
    Start s = *(Start *)p;
    free(p);
    s.fn(s.arg);
    return NULL;
}
static Thread thread_new(void (*fn)(void *), void *arg) {
    Start *s = malloc(sizeof *s);
    Thread t;
    s->fn = fn, s->arg = arg;
    if (pthread_create(&t, NULL, thread_main, s)) abort();
    return t;
}
static void thread_join(Thread t) {
    if (pthread_join(t, NULL)) abort();
}
static void yield_cpu(void) { sched_yield(); }
#endif

typedef struct { CoopDownedLifeGuard *g; int32_t life; } Solo;
static void solo_game(void *p) {
    Solo *s = p;
    for (int i = 0; i < 20000 && s->life > 0; i++) s->life -= coop_downed_life_guard_step(s->g, s->life, 7);
}

/* the rendezvous in the guard's step (the engine calls this where COOP_DOWNED_RACE_POINT is) */
static struct {
    int mode, arrived, timeout;   /* 1: two Life steps meet here; 2: the frame sets the guard here, once */
    CoopDownedLifeGuard *guard;
    CoopDownedGuard to;
    int hits;
} race;
void coop_downed_test_race_point(void) {
    __atomic_add_fetch(&race.hits, 1, __ATOMIC_RELAXED);
    const int mode = __atomic_load_n(&race.mode, __ATOMIC_ACQUIRE);
    if (mode == 1) {
        __atomic_add_fetch(&race.arrived, 1, __ATOMIC_ACQ_REL);
        for (long spin = 0; __atomic_load_n(&race.arrived, __ATOMIC_ACQUIRE) < 2; spin++) {
            if (spin > 20000000L) {
                __atomic_store_n(&race.timeout, 1, __ATOMIC_RELEASE);
                return;
            }
            if (spin > 100) yield_cpu();
        }
    } else if (mode == 2 && race.guard) {
        race.mode = 0;
        coop_downed_life_guard_set(race.guard, race.to);
    }
}

typedef struct { CoopDownedLifeGuard *g; int32_t taken; } Racer;
static void racer(void *p) {
    Racer *r = p;
    r->taken = coop_downed_life_guard_step(r->g, 5, 7);
}

static void threads(void) {
    current_case = "threads";
    {
        CoopDownedLifeGuard guard;
        memset(&guard, 0, sizeof guard);
        coop_downed_life_guard_set(&guard, COOP_DOWNED_GUARD_LAST_STAND);
        Solo solo = {&guard, 1000};
        int lethal_seen = 0;
        Thread game = thread_new(solo_game, &solo);
        for (int i = 0; i < 20000; i++) lethal_seen += coop_downed_life_guard_take_lethal(&guard) ? 1 : 0;
        thread_join(game);
        lethal_seen += coop_downed_life_guard_take_lethal(&guard) ? 1 : 0;
        CHECK(solo.life == COOP_DOWNED_LIFE);   /* never 0, whatever the timing */
        CHECK(lethal_seen == 1);
    }
    /* two Life steps (two game threads) that are both about to be the lethal one: exactly one is, the other finds the guard shielded */
    for (int round = 0; round < 50; round++) {
        CoopDownedLifeGuard guard;
        memset(&guard, 0, sizeof guard);
        coop_downed_life_guard_set(&guard, COOP_DOWNED_GUARD_LAST_STAND);
        race.arrived = race.timeout = 0, race.guard = NULL, race.hits = 0;
        __atomic_store_n(&race.mode, 1, __ATOMIC_RELEASE);
        Racer a = {&guard, -1}, b = {&guard, -1};
        Thread ta = thread_new(racer, &a), tb = thread_new(racer, &b);
        thread_join(ta);
        thread_join(tb);
        __atomic_store_n(&race.mode, 0, __ATOMIC_RELEASE);
        CHECK(!race.timeout);
        CHECK((a.taken == 4 && b.taken == 0) || (a.taken == 0 && b.taken == 4));
        CHECK(coop_downed_life_guard_get(&guard) == SHIELD);
        CHECK(coop_downed_life_guard_take_lethal(&guard));
        CHECK(!coop_downed_life_guard_take_lethal(&guard));   /* counted once, not twice */
    }
    /* the frame sets the guard between the Life step's look and its change: the hit is decided again against what the guard is now */
    {
        CoopDownedLifeGuard guard;
        memset(&guard, 0, sizeof guard);
        coop_downed_life_guard_set(&guard, COOP_DOWNED_GUARD_LAST_STAND);
        race.guard = &guard, race.to = COOP_DOWNED_GUARD_OFF, race.hits = 0;
        __atomic_store_n(&race.mode, 2, __ATOMIC_RELEASE);
        CHECK(coop_downed_life_guard_step(&guard, 12, 12) == 12);   /* off: the game's own hit */
        CHECK(coop_downed_life_guard_get(&guard) == OFF);
        CHECK(!coop_downed_life_guard_take_lethal(&guard));
        CHECK(race.hits == 1);

        coop_downed_life_guard_set(&guard, COOP_DOWNED_GUARD_LAST_STAND);
        race.to = COOP_DOWNED_GUARD_SHIELDED, race.hits = 0;
        __atomic_store_n(&race.mode, 2, __ATOMIC_RELEASE);
        CHECK(coop_downed_life_guard_step(&guard, 12, 12) == 0);   /* another hit was lethal first: nothing more is taken */
        CHECK(coop_downed_life_guard_get(&guard) == SHIELD);
        CHECK(!coop_downed_life_guard_take_lethal(&guard));         /* and this one is not counted: the other one's was */
        CHECK(race.hits == 1);

        coop_downed_life_guard_set(&guard, COOP_DOWNED_GUARD_LAST_STAND);
        race.to = COOP_DOWNED_GUARD_LAST_STAND, race.hits = 0;      /* set again to what it was: the hit is the lethal one */
        __atomic_store_n(&race.mode, 2, __ATOMIC_RELEASE);
        CHECK(coop_downed_life_guard_step(&guard, 12, 12) == 11);
        CHECK(coop_downed_life_guard_get(&guard) == SHIELD);
        CHECK(coop_downed_life_guard_take_lethal(&guard));
        __atomic_store_n(&race.mode, 0, __ATOMIC_RELEASE);
        race.guard = NULL;
    }
}

/* ---- the machine */

static void up_guard(void) {
    current_case = "up-guard";
    Game g;
    game_init(&g);
    CHECK(g_step(&g, 0).guard == LAST);
    CHECK(g_step(&g, 0).state == UP);
    CHECK(g.n_sent == 0);   /* up is no news */

    g.team_n = 0;
    CHECK(g_step(&g, 0).guard == OFF);
    CoopDownedTeammate t = mate_at(1, 1, 0, 0, DOWNED, "spot00");
    team_set(&g, 1, &t);
    CHECK(g_step(&g, 0).guard == OFF);   /* nobody could revive us */
    t = mate(1);
    t.in_game = 0;   /* on the title screen */
    team_set(&g, 1, &t);
    CHECK(g_step(&g, 0).guard == OFF);
    t = mate_at(1, 900, 0, 0, UP, "spot01");
    team_set(&g, 1, &t);
    CHECK(g_step(&g, 0).guard == LAST);   /* far away still counts: they can come */
    t = mate(1);
    t.state = ST_OUT;
    team_set(&g, 1, &t);
    CHECK(g_step(&g, 0).guard == OFF);    /* out is not standing */
    t.state = 77;                          /* a state that is none of the three is not up */
    team_set(&g, 1, &t);
    CHECK(g_step(&g, 0).guard == OFF);
    /* someone who is no member of the room, or is this very player, is no one */
    CoopDownedTeammate odd[3] = {mate(0), mate(9), mate(g.self)};
    team_set(&g, 3, odd);
    CHECK(g_step(&g, 0).guard == OFF);
    CoopDownedTeammate odd2[2] = {mate(255), mate(3)};
    team_set(&g, 2, odd2);
    CHECK(g_step(&g, 0).guard == LAST);
    CoopDownedTeammate one = mate(1);
    team_set(&g, 1, &one);

    g.rules = coop_downed_rules(0, ABSENT, ABSENT, ABSENT, ABSENT);
    CHECK(g_step(&g, 0).guard == OFF);
    g.rules = rules_on(ABSENT, ABSENT, ABSENT);
    g.connected = 0;
    CHECK(g_step(&g, 0).guard == OFF);
    g.connected = 1;
    g.guard_live = 0;
    CHECK(g_step(&g, 0).guard == OFF);
    /* and a lethal flag from nowhere downs nobody then */
    CHECK(g_step(&g, 1).state == UP);
    g.guard_live = 1;
    g.rules = coop_downed_rules(0, ABSENT, ABSENT, ABSENT, ABSENT);
    CHECK(g_step(&g, 1).state == UP);   /* nor with the rule off */
    g.rules = coop_downed_rules(ABSENT, ABSENT, ABSENT, ABSENT, ABSENT);
    CHECK(g_step(&g, 1).state == UP);   /* nor with the rule absent */
    g.rules = rules_on(ABSENT, ABSENT, ABSENT);
    g.connected = 0;
    CHECK(g_step(&g, 1).state == UP);   /* nor with no room */
    g.connected = 1;
    CHECK(g_step(&g, 1).state == DOWNED);
}

static void goes_down(void) {
    current_case = "goes-down";
    Game g;
    game_init(&g);
    g_step(&g, 0);
    const CoopDownedOutput o = g_down(&g);
    CHECK(o.state == DOWNED);
    CHECK(o.guard == SHIELD);
    CHECK(g_saw(&g, COOP_DOWNED_EVENT_WENT_DOWN));
    CHECK(g.n_sent == 1);
    CHECK(IS_STATUS(g.sent[0], 0, DOWNED, 450, 0, 0));
    CHECK(o.left_us == 45 * S);
    CHECK(o.reviver == 0);

    const CoopDownedOutput later = g_run(&g, 10 * S);
    CHECK(later.state == DOWNED);
    CHECK(APPROX(later.left_us, 35.0 * S, 0.01));
    /* told again twice a second, not every frame */
    CHECK(g.n_sent >= 19);
    CHECK(g.n_sent <= 22);
    CHECK(APPROX(g.sent[g.n_sent - 1].left_tenths, 350, 0.02));
    CHECK(g.life == COOP_DOWNED_LIFE);
    /* a lethal hit while already downed changes nothing */
    CHECK(g_step(&g, 1).state == DOWNED);
    CHECK(g.n_ev == 1);
}

static void life_put_back(void) {
    current_case = "life-put-back";
    Game g;
    game_init(&g);
    g_down(&g);
    g.life = 8;   /* a heart rolled into him */
    CoopDownedOutput o = g_step(&g, 0);
    CHECK(o.has_write_life && o.write_life == COOP_DOWNED_LIFE);
    o = g_step(&g, 0);
    CHECK(!o.has_write_life);
    g.has_life = 0;   /* no Link to read: nothing to put back */
    CHECK(!g_step(&g, 0).has_write_life);
}

static void bled_out(void) {
    current_case = "bled-out";
    Game g;
    game_init(&g);
    g.rules = rules_on(10, ABSENT, ABSENT);
    g_down(&g);
    const CoopDownedOutput o = g_run(&g, 10 * S + FRAME);
    CHECK(o.state == ST_OUT);
    CHECK(o.guard == OFF);
    CHECK(g_saw(&g, COOP_DOWNED_EVENT_BLED_OUT));
    CHECK(!g_saw(&g, COOP_DOWNED_EVENT_WIPED));
    CHECK(g.life == 0);
    CHECK(IS_STATUS(g.sent[g.n_sent - 1], 0, ST_OUT, 0, 0, 0));

    /* dead on the ground, the game over screen (no Link), then a continue */
    g_run(&g, 2 * S);
    g.has_life = 0;
    g_run(&g, 3 * S);
    CHECK(coop_downed_now(&g.m) == ST_OUT);
    g.has_life = 1, g.life = 12;
    CHECK(g_step(&g, 0).state == UP);
    CHECK(g_saw(&g, COOP_DOWNED_EVENT_BACK));
    CHECK(IS_STATUS(g.sent[g.n_sent - 1], 0, UP, 0, 0, 0));
    CHECK(g_step(&g, 0).guard == LAST);
}

static void out_again(void) {
    current_case = "out-again";
    Game g;
    game_init(&g);
    g.rules = rules_on(10, ABSENT, ABSENT);
    g_down(&g);
    g_run(&g, 10 * S);   /* the bleed-out's last frame: out, life written 0 */
    CHECK(coop_downed_now(&g.m) == ST_OUT);
    g.life = 1;   /* the game put it back before it looked */
    int writes = 0;
    for (int i = 0; i < 20; i++) {   /* one second */
        const CoopDownedOutput o = g_step(&g, 0);
        if (o.has_write_life) {
            CHECK(o.write_life == 0);
            if (writes == 0) CHECK(i == 9);   /* half a second after the first write, not at once */
            writes++;
            g.life = 1;
        }
    }
    CHECK(writes == 2);
    CHECK(coop_downed_now(&g.m) == ST_OUT);
    g.life = 0;
    g_step(&g, 0);
    g.life = 20;   /* the fairy */
    CHECK(g_step(&g, 0).state == UP);
    CHECK(g_saw(&g, COOP_DOWNED_EVENT_BACK));
}

static void revive_ring(void) {
    current_case = "revive-ring";
    Game g;
    game_init(&g);
    g_down(&g);
    g_run(&g, 5 * S);
    const uint64_t left = g_step(&g, 0).left_us;
    g.n_sent = 0;

    CoopDownedOutput o = g_run_held(&g, 1500000, 1);
    CHECK(o.state == DOWNED);
    CHECK(o.reviver == 1);
    CHECK(APPROX(o.progress, 0.5f, 0.05));
    CHECK(o.left_us == left);   /* stands still */
    /* the ring is told ten times a second, with the reviver */
    CHECK(g.n_sent >= 14);
    CHECK(g.n_sent <= 16);
    CHECK(g.sent[0].reviver == 1);
    CHECK(APPROX(g.sent[g.n_sent - 1].progress, 127, 0.1));

    o = g_run_held(&g, 1500000 + FRAME, 1);
    CHECK(o.state == UP);
    CHECK(g_saw(&g, COOP_DOWNED_EVENT_REVIVED));
    CHECK(g.life == 12);
    CHECK(IS_STATUS(g.sent[g.n_sent - 1], 0, UP, 0, 0, 0));
    /* shielded for a moment, then the last stand again */
    CHECK(o.guard == SHIELD);
    CHECK(g_run(&g, S).guard == SHIELD);
    CHECK(g_run(&g, S + FRAME).guard == LAST);
    /* the ring is empty for the next down, even when a hold is there in the very frame after it */
    g_down(&g);
    coop_downed_hold(&g.m, 1, 1, g.now);
    o = g_step(&g, 0);
    CHECK(o.state == DOWNED && o.reviver == 1 && o.progress < 0.1f);
}

static void revive_by(void) {
    current_case = "revive-by";
    Game g;
    game_init(&g);
    CoopDownedTeammate t[2] = {mate_at(1, 50, 0, 0, UP, "spot00"), mate(3)};
    team_set(&g, 2, t);
    g.max_life = 8;
    g.rules = rules_on(ABSENT, ABSENT, 40);
    g_down(&g);
    CoopDownedOutput o;
    memset(&o, 0, sizeof o);
    for (int i = 0; i < 70 && coop_downed_now(&g.m) == DOWNED; i++) {
        coop_downed_hold(&g.m, 3, 1, g.now);
        o = g_step(&g, 0);
    }
    CHECK(coop_downed_now(&g.m) == UP);
    CHECK(o.by == 3);
    CHECK(g.life == 8);
    /* a Link whose maximum is not known gets the rules' hearts, and one whose maximum is nothing, too */
    for (int variant = 0; variant < 3; variant++) {
        Game h;
        game_init(&h);
        h.rules = rules_on(ABSENT, ABSENT, 40);
        h.has_max = variant != 0, h.max_life = variant == 0 ? 8 : variant == 1 ? 100 : 0;   /* not known (a stale 8), too big, none */
        g_down(&h);
        g_run_held(&h, 4 * S, 1);
        CHECK(coop_downed_now(&h.m) == UP);
        CHECK(h.life == 40);
    }
    Game h;   /* a maximum of 100 is more than the rules ask: the rules' */
    game_init(&h);
    h.rules = rules_on(ABSENT, ABSENT, 3);
    h.max_life = 1000;
    g_down(&h);
    g_run_held(&h, 4 * S, 1);
    CHECK(h.life == 3);
    game_init(&h);   /* and never under the downed life, whatever the maximum says */
    h.rules = rules_on(ABSENT, ABSENT, 3);
    h.max_life = -4;
    g_down(&h);
    g_run_held(&h, 4 * S, 1);
    CHECK(h.life == 3);
}

static void let_go(void) {
    current_case = "let-go";
    Game g;
    game_init(&g);
    g_down(&g);
    CoopDownedOutput o = g_run_held(&g, 2 * S, 1);
    CHECK(o.progress > 0.6f);
    const uint64_t left = o.left_us;
    coop_downed_hold(&g.m, 1, 0, g.now);
    o = g_step(&g, 0);
    CHECK(o.reviver == 0);
    CHECK(o.progress == 0.0f);
    CHECK(g.sent[g.n_sent - 1].reviver == 0);
    CHECK(g.sent[g.n_sent - 1].progress == 0);
    o = g_run(&g, S);
    CHECK(o.left_us < left);
    /* starting over starts from nothing */
    o = g_run_held(&g, S, 1);
    CHECK(APPROX(o.progress, 1.0f / 3.0f, 0.1));
}

static void hold_live(void) {
    current_case = "hold-live";
    Game g;
    game_init(&g);
    g_down(&g);
    g_run_held(&g, S, 1);
    CHECK(g_run(&g, COOP_DOWNED_HOLD_LIVE_US - 2 * FRAME).reviver == 1);
    CHECK(g_run(&g, 4 * FRAME).reviver == 0);
    Game z;   /* a game whose clock starts at nothing: no hold is no hold, however early it is */
    game_init(&z);
    z.now = 0;
    g_down(&z);
    CHECK(g_run(&z, 500000).reviver == 0);
}

static void who_revives(void) {
    current_case = "who-revives";
    {
        Game g;
        game_init(&g);
        CoopDownedTeammate t = mate_at(1, 4.0f, 0, 0, UP, "spot00");   /* too far (reach 2.5 m, a little slack) */
        team_set(&g, 1, &t);
        g_down(&g);
        CHECK(g_run_held(&g, S, 1).reviver == 0);
        t = mate_at(1, 3.0f, 0, 0, UP, "spot00");   /* within the slack */
        team_set(&g, 1, &t);
        CHECK(g_run_held(&g, S, 1).reviver == 1);
    }
    {
        Game g;
        game_init(&g);
        CoopDownedTeammate t = mate_at(1, 1, 3.5f, 0, UP, "spot00");   /* on the ledge above */
        team_set(&g, 1, &t);
        g_down(&g);
        CHECK(g_run_held(&g, S, 1).reviver == 0);
        t = mate_at(1, 1, 2.5f, 0, UP, "spot00");   /* within the slack of the height */
        team_set(&g, 1, &t);
        CHECK(g_run_held(&g, S, 1).reviver == 1);
    }
    {
        Game g;
        game_init(&g);
        CoopDownedTeammate t = mate_at(1, 1, 0, 0, UP, "spot01");
        team_set(&g, 1, &t);
        g_down(&g);
        CHECK(g_run_held(&g, S, 1).reviver == 0);
    }
    {
        Game g;
        game_init(&g);
        CoopDownedTeammate t[2] = {mate(1), mate_at(2, 1, 0, 0, DOWNED, "spot00")};
        team_set(&g, 2, t);
        g_down(&g);
        CHECK(g_run_held(&g, S, 2).reviver == 0);     /* the downed cannot revive */
        CHECK(g_run_held(&g, S, 9).reviver == 0);     /* nor someone who is not in the game */
        CHECK(g_run_held(&g, S, 0).reviver == 0);
        CHECK(g_run_held(&g, S, 200).reviver == 0);
        CHECK(g_run_held(&g, S, 5).reviver == 0);     /* nor a member who is not in our list */
        CHECK(g_run_held(&g, S, g.self).reviver == 0);   /* nor ourselves */
    }
    {
        Game g;   /* a teammate who carries our own number is us: no reviver, whatever he holds */
        game_init(&g);
        CoopDownedTeammate t = mate(g.self);
        team_set(&g, 1, &t);
        g_down(&g);
        CHECK(g_run_held(&g, S, g.self).reviver == 0);
        CHECK(g_run_held(&g, S, 1).reviver == 0);
    }
    {
        Game g;
        game_init(&g);
        CoopDownedTeammate t = mate(1);
        t.has_position = 0;   /* no puppet to measure from */
        team_set(&g, 1, &t);
        g_down(&g);
        CHECK(g_run_held(&g, S, 1).reviver == 0);
        t = mate_at(1, nanf(""), 0, 0, UP, "spot00");
        team_set(&g, 1, &t);
        CHECK(g_run_held(&g, S, 1).reviver == 0);
    }
    {
        Game g;   /* a teammate who is on the title screen, or out, cannot revive; one who is up and here can */
        game_init(&g);
        CoopDownedTeammate t = mate(1);
        t.in_game = 0;
        team_set(&g, 1, &t);
        g_down(&g);
        CHECK(g_run_held(&g, S, 1).reviver == 0);
        t = mate(1);
        t.state = ST_OUT;
        team_set(&g, 1, &t);
        CHECK(g_run_held(&g, S, 1).reviver == 0);
        t = mate(1);
        team_set(&g, 1, &t);
        CHECK(g_run_held(&g, S, 1).reviver == 1);
    }
    {
        Game g;   /* we are in no scene ourselves: nobody is in ours */
        game_init(&g);
        g_down(&g);
        g.scene[0] = 0;
        CHECK(g_run_held(&g, S, 1).reviver == 0);
        snprintf(g.scene, sizeof g.scene, "spot00");
        CHECK(g_run_held(&g, S, 1).reviver == 1);
    }
    {
        Game g;   /* nobody has a scene: that is no scene in common */
        game_init(&g);
        CoopDownedTeammate t = mate(1);
        t.scene[0] = 0;
        team_set(&g, 1, &t);
        g.scene[0] = 0;
        g_down(&g);
        CHECK(g_run_held(&g, S, 1).reviver == 0);
    }
    {
        Game g;   /* a hold that came before we were down is not a hold of this down */
        game_init(&g);
        coop_downed_hold(&g.m, 1, 1, g.now);
        g_down(&g);
        CHECK(g_run(&g, FRAME).reviver == 0);
    }
}

static void two_revivers(void) {
    current_case = "two-revivers";
    Game g;
    game_init(&g);
    CoopDownedTeammate t[2] = {mate(1), mate(3)};
    team_set(&g, 2, t);
    g_down(&g);
    coop_downed_hold(&g.m, 3, 1, g.now);
    CHECK(g_step(&g, 0).reviver == 3);
    coop_downed_hold(&g.m, 1, 1, g.now);
    coop_downed_hold(&g.m, 3, 1, g.now);
    CHECK(g_step(&g, 0).reviver == 3);
    coop_downed_hold(&g.m, 3, 0, g.now);
    const CoopDownedOutput o = g_step(&g, 0);
    CHECK(o.reviver == 1);
    CHECK(o.progress > 0.0f);   /* the ring is the downed player's: it goes on */
    /* neither began: the lower number */
    Game h;
    game_init(&h);
    team_set(&h, 2, t);
    g_down(&h);
    coop_downed_hold(&h.m, 3, 1, h.now);
    coop_downed_hold(&h.m, 1, 1, h.now);
    CHECK(g_step(&h, 0).reviver == 1);
    /* the same, with the list the other way round */
    CoopDownedTeammate u[2] = {mate(3), mate(1)};
    Game k;
    game_init(&k);
    team_set(&k, 2, u);
    g_down(&k);
    coop_downed_hold(&k.m, 3, 1, k.now);
    coop_downed_hold(&k.m, 1, 1, k.now);
    CHECK(g_step(&k, 0).reviver == 1);
    /* two hands are not twice as fast: one ring, filled at the speed of one hold */
    Game d;
    game_init(&d);
    team_set(&d, 2, t);
    g_down(&d);
    for (int i = 0; i < 40; i++) {   /* two seconds of three */
        coop_downed_hold(&d.m, 1, 1, d.now);
        coop_downed_hold(&d.m, 3, 1, d.now);
        g_step(&d, 0);
    }
    CHECK(coop_downed_now(&d.m) == DOWNED);
    for (int i = 0; i < 30 && coop_downed_now(&d.m) == DOWNED; i++) {
        coop_downed_hold(&d.m, 1, 1, d.now);
        coop_downed_hold(&d.m, 3, 1, d.now);
        g_step(&d, 0);
    }
    CHECK(coop_downed_now(&d.m) == UP);
    CHECK(g_saw(&d, COOP_DOWNED_EVENT_REVIVED));
}

static void wipe(void) {
    current_case = "wipe";
    Game g;
    game_init(&g);
    g_down(&g);
    g.team[0].state = DOWNED;
    CHECK(g_run(&g, 2 * S).state == DOWNED);
    g.team[0].state = UP;
    g_step(&g, 0);
    g.team[0].state = DOWNED;
    CHECK(g_run(&g, 2 * S).state == DOWNED);   /* counted from the start again */
    CHECK(g_run(&g, S + 2 * FRAME).state == ST_OUT);
    CHECK(g_saw(&g, COOP_DOWNED_EVENT_WIPED));
    CHECK(!g_saw(&g, COOP_DOWNED_EVENT_BLED_OUT));
    CHECK(g.life == 0);
    CHECK(IS_STATUS(g.sent[g.n_sent - 1], 0, ST_OUT, 0, 0, 0));
    /* nobody in the list at all is nobody up too */
    Game h;
    game_init(&h);
    g_down(&h);
    h.team_n = 0;
    CHECK(g_run(&h, 2 * S).state == DOWNED);
    CHECK(g_run(&h, S + 2 * FRAME).state == ST_OUT);
    CHECK(g_saw(&h, COOP_DOWNED_EVENT_WIPED));
    /* a teammate who is up but on the title screen is not standing */
    Game k;
    game_init(&k);
    g_down(&k);
    k.team[0].in_game = 0;
    CHECK(g_run(&k, 3 * S + 2 * FRAME).state == ST_OUT);
}

static void connection_drop(void) {
    current_case = "connection-drop";
    Game g;
    game_init(&g);
    g_down(&g);
    g.n_sent = 0;
    g.connected = 0;
    CHECK(g_run(&g, 2 * S).state == DOWNED);
    CHECK(g.n_sent == 0);
    /* back in time: still down, and the new connection is told */
    g.connected = 1;
    CHECK(g_step(&g, 0).state == DOWNED);
    CHECK(g.n_sent == 1);
    CHECK(g.sent[0].state == DOWNED);
    /* a long blip is no wipe; the bleed-out still ends it */
    g.connected = 0;
    g.team[0].state = DOWNED;
    CHECK(g_run(&g, 10 * S).state == DOWNED);
    CHECK(!g_saw(&g, COOP_DOWNED_EVENT_WIPED));
    CHECK(g_run(&g, coop_downed_bleed_us(&g.rules)).state == ST_OUT);
    CHECK(g_saw(&g, COOP_DOWNED_EVENT_BLED_OUT));
    CHECK(!g_saw(&g, COOP_DOWNED_EVENT_WIPED));
    CHECK(g.life == 0);
    /* a drop while up, and the rules not yet heard: no guard, no down */
    Game h;
    game_init(&h);
    h.connected = 0;
    CHECK(g_step(&h, 1).state == UP);
    CHECK(h.n_sent == 0);
}

static void rules_off(void) {
    current_case = "rules-off";
    Game g;
    game_init(&g);
    g_down(&g);
    g.rules = coop_downed_rules(0, ABSENT, ABSENT, ABSENT, ABSENT);
    const CoopDownedOutput o = g_step(&g, 0);
    CHECK(o.state == UP);
    CHECK(o.guard == OFF);
    CHECK(g_saw(&g, COOP_DOWNED_EVENT_GOT_UP));
    CHECK(g.life == 12);
    CHECK(IS_STATUS(g.sent[g.n_sent - 1], 0, UP, 0, 0, 0));
    /* the rule gone from the charter is off too; a drop of the room is not an off */
    Game h;
    game_init(&h);
    g_down(&h);
    h.rules = coop_downed_rules(ABSENT, 60, 20, 8, ABSENT);
    CHECK(g_step(&h, 0).state == UP);
    Game k;
    game_init(&k);
    g_down(&k);
    k.rules = coop_downed_rules(0, ABSENT, ABSENT, ABSENT, ABSENT);
    k.connected = 0;
    CHECK(g_step(&k, 0).state == DOWNED);
}

static void game_kills(void) {
    current_case = "game-kills";
    Game g;
    game_init(&g);
    g_down(&g);
    g.life = 0;
    const CoopDownedOutput o = g_step(&g, 0);
    CHECK(o.state == ST_OUT);
    CHECK(!o.has_write_life);
    CHECK(g_saw(&g, COOP_DOWNED_EVENT_DIED));
    CHECK(!g_saw(&g, COOP_DOWNED_EVENT_BLED_OUT));
    g.life = 12;
    CHECK(g_step(&g, 0).state == UP);
    /* a negative life is dead too */
    Game h;
    game_init(&h);
    g_down(&h);
    h.life = -3;
    CHECK(g_step(&h, 0).state == ST_OUT);
}

/* K2: a teammate who is loading (a door, a loading zone, a teleport) is standing, however long it takes, while it is connected: the last
   one through a door must not wipe everyone. The title screen (no Link, nothing loading) is not standing. */
static void loading_stands(void) {
    current_case = "loading-stands";
    Game g;
    game_init(&g);
    g.rules = rules_on(120, ABSENT, ABSENT);   /* the wipe is under test, not the bleed-out */
    g.team[0] = mate_at(2, 30, 0, 0, UP, "spot00");
    g.team[0].in_game = 0, g.team[0].loading = 1;
    /* up, the only teammate loading: the last stand holds, as it does with one in the map */
    CHECK(g_step(&g, 0).guard == LAST);
    g_down(&g);
    CHECK(g_run(&g, 40 * S).state == DOWNED);   /* a slow first load: as long as it takes */
    CHECK(!g_saw(&g, COOP_DOWNED_EVENT_WIPED));
    CHECK(g_run(&g, 70 * S).state == DOWNED);   /* even for a minute and more: no limit is invented here */
    CHECK(!g_saw(&g, COOP_DOWNED_EVENT_WIPED));
    /* it leaves the room (a crash, a quit): nobody is up, the wipe three seconds later and not before */
    g.team_n = 0;
    CHECK(g_run(&g, 3 * S - FRAME).state == DOWNED);
    CHECK(g_step(&g, 0).state == ST_OUT);
    CHECK(g_saw(&g, COOP_DOWNED_EVENT_WIPED));
    CHECK(g.life == 0);

    /* a teammate who is down or out is not standing, loading or not */
    for (int state = DOWNED; state <= ST_OUT; state++) {
        Game h;
        game_init(&h);
        g_down(&h);
        h.team[0].state = (uint8_t)state, h.team[0].in_game = 0, h.team[0].loading = 1;
        CHECK(g_run(&h, 3 * S + FRAME).state == ST_OUT);
        CHECK(g_saw(&h, COOP_DOWNED_EVENT_WIPED));
    }
    /* nor is one on the title screen, with no Link and nothing loading */
    Game k;
    game_init(&k);
    g_down(&k);
    k.team[0].in_game = 0, k.team[0].loading = 0;
    CHECK(g_run(&k, 3 * S + FRAME).state == ST_OUT);
    /* a teammate in the map who is flagged loading too is standing (the flags are not exclusive) */
    Game m;
    game_init(&m);
    m.rules = rules_on(120, ABSENT, ABSENT);
    g_down(&m);
    m.team[0].loading = 1;
    CHECK(g_run(&m, 10 * S).state == DOWNED);
    /* a loading teammate who is no member, or is this very player, is no one */
    Game n;
    game_init(&n);
    n.rules = rules_on(120, ABSENT, ABSENT);
    g_down(&n);
    CoopDownedTeammate odd[3] = {mate(0), mate(9), mate(n.self)};
    for (int i = 0; i < 3; i++) odd[i].in_game = 0, odd[i].loading = 1;
    team_set(&n, 3, odd);
    CHECK(g_run(&n, 3 * S + FRAME).state == ST_OUT);
    /* a loading teammate does not revive and is not the one beside: only one in the map does */
    Game r;
    game_init(&r);
    g_down(&r);
    r.team[0] = mate_at(1, 1, 0, 0, UP, "spot00");
    r.team[0].in_game = 0, r.team[0].loading = 1;
    CoopDownedOutput out = g_run_held(&r, 4 * S, 1);
    CHECK(out.state == DOWNED && out.reviver == 0 && out.progress == 0.0f);
}

/* K3: the last one standing, at no life with nobody to revive him (the guard is off: the game's own death runs), is not out at once: a
   fairy in a bottle reads 0 while it revives him. Out only when the Link is gone or the life stays 0 for COOP_DOWNED_DYING_US. */
static void last_standing(void) {
    current_case = "last-standing";
    Game g;
    game_init(&g);
    g.team_n = 0;
    CHECK(g_step(&g, 0).guard == OFF);
    g.life = 0;
    CoopDownedOutput o = g_run(&g, 8 * S);   /* 160 frames of it: one frame short of the number, which is eight seconds */
    CHECK(o.state == UP);
    CHECK(g.n_sent == 0 && g.n_ev == 0);   /* nothing is said while a fairy may still save him */
    o = g_step(&g, 0);
    CHECK(o.state == ST_OUT);
    CHECK(!o.has_write_life);   /* the game's death runs by itself: nothing of ours is written */
    CHECK(g_saw(&g, COOP_DOWNED_EVENT_DIED));
    CHECK(g.n_ev == 1);
    CHECK(g.n_sent == 1 && IS_STATUS(g.sent[0], 0, ST_OUT, 0, 0, 0));   /* so the others know nobody is up */
    CHECK(o.guard == OFF);
    /* out, then a continue: back */
    g.life = 12;
    o = g_step(&g, 0);
    CHECK(o.state == UP);
    CHECK(g_saw(&g, COOP_DOWNED_EVENT_BACK));
    CHECK(g.n_sent == 2 && IS_STATUS(g.sent[1], 0, UP, 0, 0, 0));

    /* the Link gone while the life was 0 (the game over screen, a reload): out at once */
    Game h;
    game_init(&h);
    h.team_n = 0;
    h.life = 0;
    CHECK(g_run(&h, S).state == UP);
    h.has_life = 0;
    o = g_step(&h, 0);
    CHECK(o.state == ST_OUT);
    CHECK(g_saw(&h, COOP_DOWNED_EVENT_DIED));
    CHECK(h.n_sent == 1 && IS_STATUS(h.sent[0], 0, ST_OUT, 0, 0, 0));
    h.has_life = 1, h.life = 12;
    CHECK(g_step(&h, 0).state == UP);   /* Try Again */
    CHECK(g_saw(&h, COOP_DOWNED_EVENT_BACK));

    /* no Link is a load, whatever stale life the game side hands over with it: nothing */
    Game k;
    game_init(&k);
    k.team_n = 0;
    k.has_life = 0, k.life = 0;
    CHECK(g_run(&k, 30 * S).state == UP);
    CHECK(k.n_ev == 0 && k.n_sent == 0);
    k.has_life = 1;
    CHECK(g_step(&k, 0).state == UP);

    /* the fairy: 0 for two seconds, then life: never out, and the count starts over, it is not kept */
    Game f;
    game_init(&f);
    f.team_n = 0;
    f.life = 0;
    CHECK(g_run(&f, 2 * S).state == UP);
    f.life = 20;
    CHECK(g_run(&f, COOP_DOWNED_DYING_US).state == UP);
    f.life = 0;
    CHECK(g_run(&f, COOP_DOWNED_DYING_US).state == UP);   /* 8 s counted from this 0, not 10 s from the first */
    f.life = 20;   /* the fairy's life comes in the very frame the time would be up: saved, not out */
    CHECK(g_step(&f, 0).state == UP);
    CHECK(f.n_ev == 0 && f.n_sent == 0);
    f.life = 4;
    CHECK(g_run(&f, S).state == UP);
    f.life = 0;
    CHECK(g_run(&f, COOP_DOWNED_DYING_US).state == UP);
    CHECK(g_step(&f, 0).state == ST_OUT);   /* a life that stays 0 for the whole time with a Link: out after all */
    CHECK(g_saw(&f, COOP_DOWNED_EVENT_DIED));

    /* a negative life reads as no life */
    Game n;
    game_init(&n);
    n.team_n = 0;
    n.life = -2;
    CHECK(g_run(&n, COOP_DOWNED_DYING_US).state == UP);
    CHECK(g_step(&n, 0).state == ST_OUT);

    /* the rules not in force (off, no room, no live guard) take no part: the game's own death, nothing of ours, and the count is dropped */
    for (int variant = 0; variant < 8; variant++) {
        Game q;
        game_init(&q);
        q.team_n = 0;
        q.life = 0;
        g_run(&q, 6 * S);
        if (variant % 4 == 0) q.rules = coop_downed_rules(0, ABSENT, ABSENT, ABSENT, ABSENT);
        if (variant % 4 == 1) q.connected = 0;
        if (variant % 4 == 2) q.guard_live = 0;
        if (variant % 4 == 3) q.rules = coop_downed_rules(0, ABSENT, ABSENT, ABSENT, ABSENT), q.has_life = 0;   /* out of force and no Link in one frame */
        CHECK(g_run(&q, 20 * S).state == UP);
        if (variant < 4) {   /* a Link gone for a while, or not: the count is dropped either way */
            q.has_life = 0;
            CHECK(g_run(&q, S).state == UP);
            CHECK(q.n_ev == 0 && q.n_sent == 0);
        }
        q.has_life = 1;
        q.rules = rules_on(ABSENT, ABSENT, ABSENT), q.connected = 1, q.guard_live = 1;
        CHECK(g_run(&q, COOP_DOWNED_DYING_US).state == UP);   /* counted again from the first frame it is in force */
        CHECK(g_step(&q, 0).state == ST_OUT);
    }

    /* a lethal hit, as always, downs a Link who has someone to revive him, whatever the count */
    Game d;
    game_init(&d);
    d.life = 0;
    g_run(&d, S);
    d.life = COOP_DOWNED_LIFE;
    CHECK(g_step(&d, 1).state == DOWNED);
    /* and the count it had is gone with it: revived, a Link that is gone in the very next frame is a load, not a death */
    for (int i = 0; i < 100 && coop_downed_now(&d.m) == DOWNED; i++) {
        coop_downed_hold(&d.m, 1, 1, d.now);
        g_step(&d, 0);
    }
    CHECK(coop_downed_now(&d.m) == UP);
    d.has_life = 0;
    CHECK(g_step(&d, 0).state == UP);
    CHECK(!g_saw(&d, COOP_DOWNED_EVENT_DIED));

    /* a clock that starts at nothing counts as well as any: the count is told from its first frame */
    {
        CoopDownedMachine m;
        coop_downed_machine_init(&m);
        CoopDownedInput in;
        memset(&in, 0, sizeof in);
        in.rules = rules_on(ABSENT, ABSENT, ABSENT), in.self = 8, in.connected = in.guard_live = in.has_life = 1;
        snprintf(in.scene, sizeof in.scene, "spot00");
        CoopDownedOutput out;
        in.now_us = 0, in.life = 0;
        coop_downed_frame(&m, &in, &out);
        in.now_us = COOP_DOWNED_DYING_US;   /* a clock of nothing is read as 1: the count began there */
        coop_downed_frame(&m, &in, &out);
        CHECK(out.state == UP);
        in.now_us = COOP_DOWNED_DYING_US + 1;
        coop_downed_frame(&m, &in, &out);
        CHECK(out.state == ST_OUT && out.has_event && out.event == COOP_DOWNED_EVENT_DIED);
    }
}


/* ================ spectating and the respawn: the spectate rule (rule 61) signed ================ */

/* a Link bled out into spectating: ten seconds of bleeding, and the last frame run is the one that entered the state */
static CoopDownedOutput g_spectate(Game *g) {
    g->rules = rules_spec(10, ABSENT, ABSENT);
    g_down(g);
    return g_run(g, 10 * S);
}
/* a teammate in our map, `x` metres away, with its last threat message (1: an enemy near it) */
static CoopDownedTeammate mate_foe(uint8_t number, float x, int enemy_near) {
    CoopDownedTeammate t = mate_at(number, x, 0, 0, UP, "spot00");
    t.enemy_near = enemy_near;
    return t;
}

static void spectate_rule(void) {
    current_case = "spectate-rule";
    CHECK(coop_downed_rules(1, ABSENT, ABSENT, ABSENT, 1).spectate == 1);
    CHECK(coop_downed_rules(1, ABSENT, ABSENT, ABSENT, ABSENT).spectate == 0);   /* absent means off */
    CHECK(coop_downed_rules(1, ABSENT, ABSENT, ABSENT, 0).spectate == 0);
    const int not_one[] = {2, 3, -1, 255, 256, 257, 100, INT32_MAX, INT32_MIN + 1, -2};
    for (size_t i = 0; i < sizeof not_one / sizeof *not_one; i++) CHECK(coop_downed_rules(1, 60, 25, 8, not_one[i]).spectate == 0);
    /* it is nothing without the mode */
    CHECK(coop_downed_rules(0, ABSENT, ABSENT, ABSENT, 1).spectate == 0);
    CHECK(coop_downed_rules(ABSENT, ABSENT, ABSENT, ABSENT, 1).spectate == 0);
    CHECK(coop_downed_rules(2, ABSENT, ABSENT, ABSENT, 1).spectate == 0);
    /* and the other numbers are as they were */
    const CoopDownedRules r = coop_downed_rules(1, 60, 25, 8, 1);
    CHECK(r.on == 1 && r.bleed_s == 60 && r.revive_tenths == 25 && r.revive_life == 8);

    /* the frame takes a hand-made switch as a switch: nonzero is on, zero is off */
    Game g;
    game_init(&g);
    g.team[0] = mate_at(3, 20, 0, 0, UP, "spot00");
    g.rules = rules_on(10, ABSENT, ABSENT);
    g.rules.spectate = 2;
    g_down(&g);
    CHECK(g_run(&g, 10 * S).state == ST_SPEC);
    Game h;
    game_init(&h);
    h.team[0] = mate_at(3, 20, 0, 0, UP, "spot00");
    h.rules = rules_on(10, ABSENT, ABSENT);
    h.rules.spectate = 0;
    g_down(&h);
    CHECK(g_run(&h, 10 * S).state == ST_OUT);
    /* the switch is nothing while the frame's mode is off (offline, the rules not heard again yet): out, as without it */
    Game k;
    game_init(&k);
    k.team[0] = mate_at(3, 20, 0, 0, UP, "spot00");
    k.rules = rules_spec(10, ABSENT, ABSENT);
    g_down(&k);
    k.rules.on = 0;
    k.connected = 0;
    CHECK(g_run(&k, 10 * S).state == ST_OUT);
    CHECK(g_saw(&k, COOP_DOWNED_EVENT_BLED_OUT));
}

static void spectate_bleed_out(void) {
    current_case = "spectate-bleed-out";
    Game g;
    game_init(&g);
    g.team[0] = mate_at(3, 20, 0, 0, UP, "spot00");
    g.rules = rules_spec(10, ABSENT, ABSENT);
    g_down(&g);
    CHECK(g_run(&g, 10 * S - FRAME).state == DOWNED);   /* one frame short */
    CoopDownedOutput o = g_step(&g, 0);
    CHECK(o.state == ST_SPEC);
    CHECK(coop_downed_now(&g.m) == ST_SPEC);
    CHECK(o.guard == SHIELD);   /* nothing hurts a spectator */
    CHECK(o.watching == 3 && o.by == 3);
    CHECK(o.has_event && o.event == COOP_DOWNED_EVENT_BLED_OUT);
    CHECK(g.n_ev == 2 && !g_saw(&g, COOP_DOWNED_EVENT_WIPED));   /* went down, bled out */
    CHECK(!o.has_write_life && g.life == COOP_DOWNED_LIFE);   /* the life stays a quarter heart: the game's death does not run */
    CHECK(o.has_send && IS_STATUS(o.send, 0, ST_SPEC, 0, 0, 0) && coop_downed_status_valid(&o.send, g.self));
    CHECK(o.reviver == 0 && o.left_us == 0 && o.progress == 0.0f);
    CHECK(o.move_beside == 0 && !o.move_entrance);
    /* a heart rolled in is put back, once; with no Link to read there is nothing to put back */
    g.life = 8;
    o = g_step(&g, 0);
    CHECK(o.has_write_life && o.write_life == COOP_DOWNED_LIFE);
    CHECK(!g_step(&g, 0).has_write_life);
    g.has_life = 0;
    g.life = 8;
    CHECK(!g_step(&g, 0).has_write_life);

    /* without the rule the same bleed-out is out, as it was: life 0 written, nobody watched */
    Game h;
    game_init(&h);
    h.team[0] = mate_at(3, 20, 0, 0, UP, "spot00");
    h.rules = rules_on(10, ABSENT, ABSENT);
    g_down(&h);
    o = g_run(&h, 10 * S);
    CHECK(o.state == ST_OUT && o.watching == 0 && o.by == 0 && h.life == 0);
    CHECK(g_saw(&h, COOP_DOWNED_EVENT_BLED_OUT));

    /* nobody standing in the last three seconds of it: the wipe, not a spectator with nobody to watch (spectate on or off) */
    for (int spec = 0; spec < 2; spec++) {
        Game w;
        game_init(&w);
        w.team[0] = mate_at(2, 20, 0, 0, UP, "spot00");
        w.rules = spec ? rules_spec(10, ABSENT, ABSENT) : rules_on(10, ABSENT, ABSENT);
        g_down(&w);
        g_run(&w, 7 * S);
        w.team[0].state = DOWNED;   /* the count of three seconds ends in the very frame the bleed-out does */
        CHECK(g_run(&w, 3 * S - FRAME).state == DOWNED);
        o = g_step(&w, 0);
        CHECK(o.state == ST_OUT && g_saw(&w, COOP_DOWNED_EVENT_WIPED) && !g_saw(&w, COOP_DOWNED_EVENT_BLED_OUT));
        CHECK(w.life == 0);
    }
    /* and with everyone down from the start, long before it: out after the three seconds, never spectating */
    Game z;
    game_init(&z);
    z.team[0] = mate_at(2, 20, 0, 0, DOWNED, "spot00");
    z.rules = rules_spec(60, ABSENT, ABSENT);
    g_down(&z);
    CHECK(g_run(&z, 3 * S - FRAME).state == DOWNED);
    CHECK(g_step(&z, 0).state == ST_OUT);
    CHECK(!g_saw(&z, COOP_DOWNED_EVENT_BLED_OUT) && g_saw(&z, COOP_DOWNED_EVENT_WIPED));
}

static void spectate_watch(void) {
    current_case = "spectate-watch";
    Game g;
    game_init(&g);
    CoopDownedTeammate away = mate_at(5, 3, 0, 0, UP, "other");   /* nearer, but in another map */
    CoopDownedTeammate distant = mate_at(2, 40, 0, 0, UP, "spot00");
    CoopDownedTeammate closest = mate_at(4, 10, 0, 0, UP, "spot00");
    CoopDownedTeammate down = mate_at(3, 1, 0, 0, DOWNED, "spot00");
    CoopDownedTeammate load = mate_at(6, 2, 0, 0, UP, "spot00");
    load.in_game = 0, load.loading = 1;
    CoopDownedTeammate title = mate_at(7, 1, 0, 0, UP, "spot00");
    title.in_game = 0;
    CoopDownedTeammate team[6] = {away, distant, closest, down, load, title};
    team_set(&g, 6, team);
    CoopDownedOutput o = g_spectate(&g);
    CHECK(o.state == ST_SPEC && o.watching == 4);   /* the nearest in our map who is up and in it */
    /* the one watched stays, though another comes nearer */
    g.team[1].position[0] = 5;
    CHECK(g_step(&g, 0).watching == 4);
    /* a press of A watches the next one by number (2, 4, 5), round again; holding it is one press */
    g.button = 1;
    CHECK(g_step(&g, 0).watching == 5);
    CHECK(g_step(&g, 0).watching == 5);
    CHECK(g_step(&g, 0).watching == 5);
    g.button = 0;
    CHECK(g_step(&g, 0).watching == 5);
    g.button = 1;
    CHECK(g_step(&g, 0).watching == 2);
    g.button = 0;
    g_step(&g, 0);
    g.button = 1;
    CHECK(g_step(&g, 0).watching == 4);
    g.button = 0;
    CHECK(g_step(&g, 0).watching == 4);
    /* the one watched goes down: the first pick again, the nearest in our map (2 is at 5 m now) */
    g.team[2].state = DOWNED;
    CHECK(g_step(&g, 0).watching == 2);
    g.team[2].state = UP;
    CHECK(g_step(&g, 0).watching == 2);   /* and the one watched stays */
    /* it goes between maps: not watched while it loads */
    g.team[1].in_game = 0, g.team[1].loading = 1;
    CHECK(g_step(&g, 0).watching == 4);
    g.team[1].loading = 0, g.team[1].state = ST_OUT;
    g.team[2].state = ST_SPEC;
    CHECK(g_step(&g, 0).watching == 5);   /* out and spectating ones are not watched either: only 5 is standing in a map */

    /* a press already held when spectating begins is not a press of it */
    Game h;
    game_init(&h);
    h.team[0] = mate_at(2, 40, 0, 0, UP, "spot00");
    h.team[1] = mate_at(4, 10, 0, 0, UP, "spot00");
    h.team_n = 2;
    h.button = 1;
    CHECK(g_spectate(&h).watching == 4);
    CHECK(g_step(&h, 0).watching == 4);
    CHECK(g_step(&h, 0).watching == 4);

    /* nobody standing in a map, only a loading one: nobody watched, and no wipe (it is standing); it comes back and is watched */
    Game k;
    game_init(&k);
    k.team[0] = mate_at(2, 3, 0, 0, UP, "spot00");
    k.team[0].in_game = 0, k.team[0].loading = 1;
    o = g_spectate(&k);
    CHECK(o.state == ST_SPEC && o.watching == 0 && !o.watch_here);
    CHECK(g_run(&k, 10 * S).state == ST_SPEC);
    CHECK(!g_saw(&k, COOP_DOWNED_EVENT_WIPED) && k.fk.beside_asks == 0);   /* nobody to be moved beside */
    k.team[0].in_game = 1, k.team[0].loading = 0;
    CHECK(g_step(&k, 0).watching == 2);

    /* no member, a number that is none, and ourselves are never watched */
    Game s;
    game_init(&s);
    CoopDownedTeammate odd[4] = {mate(0), mate(9), mate(s.self), load};
    team_set(&s, 4, odd);
    CHECK(g_spectate(&s).watching == 0);
    CHECK(g_step(&s, 0).watching == 0);
    CHECK(g_run(&s, 30 * S).state == ST_SPEC && s.fk.beside_asks == 0 && s.fk.entrance_asks == 0);   /* nobody to be moved beside, as long as it lasts */

    /* the first pick without a place to measure from: the lowest number standing in a map */
    Game p;
    game_init(&p);
    CoopDownedTeammate lone[3] = {mate_at(5, 3, 0, 0, UP, "other"), mate_at(3, 3, 0, 0, UP, "other2"), mate_at(6, 3, 0, 0, UP, "spot00")};
    lone[2].has_position = 0;
    team_set(&p, 3, lone);
    CHECK(g_spectate(&p).watching == 3);
    /* a place that is not finite is never the nearest */
    Game q;
    game_init(&q);
    CoopDownedTeammate nan2 = mate_at(2, 1, 0, 0, UP, "spot00");
    nan2.position[0] = nanf("");
    CoopDownedTeammate inf3 = mate_at(3, 1, 0, 0, UP, "spot00");
    inf3.position[2] = INFINITY;
    CoopDownedTeammate ok4 = mate_at(4, 30, 0, 0, UP, "spot00");
    CoopDownedTeammate nan_first[3] = {nan2, inf3, ok4};
    team_set(&q, 3, nan_first);
    CHECK(g_spectate(&q).watching == 4);
    /* a tie: the first in the list */
    Game t;
    game_init(&t);
    CoopDownedTeammate tie[2] = {mate_at(4, 10, 0, 0, UP, "spot00"), mate_at(2, 10, 0, 0, UP, "spot00")};
    team_set(&t, 2, tie);
    CHECK(g_spectate(&t).watching == 4);
    Game u;
    game_init(&u);
    CoopDownedTeammate tie2[2] = {tie[1], tie[0]};
    team_set(&u, 2, tie2);
    CHECK(g_spectate(&u).watching == 2);
    /* our own place not finite, or no map of ours: the lowest number */
    Game v;
    game_init(&v);
    CoopDownedTeammate two[2] = {mate_at(4, 10, 0, 0, UP, "spot00"), mate_at(2, 40, 0, 0, UP, "spot00")};
    team_set(&v, 2, two);
    v.pos[1] = nanf("");
    CHECK(g_spectate(&v).watching == 2);
    Game w;
    game_init(&w);
    team_set(&w, 2, two);
    w.scene[0] = 0;
    CHECK(g_spectate(&w).watching == 2);
}

static void spectate_view(void) {
    current_case = "spectate-view";
    Game g;
    game_init(&g);
    g.pos[0] = 1, g.pos[1] = 2, g.pos[2] = 3;
    g.team[0] = mate_at(4, 11, 5, -7, UP, "spot00");
    g.team[0].enemy_near = 1;   /* nobody comes back while we look */
    CoopDownedOutput o = g_spectate(&g);
    CHECK(o.watching == 4 && o.watch_here);
    CHECK(o.watch_offset[0] == 10.0f && o.watch_offset[1] == 3.0f && o.watch_offset[2] == -10.0f);
    CHECK(g.fk.camera_calls == 1 && g.fk.camera_watching == 4 && g.fk.camera_here && !g.fk.camera_null);   /* the camera is told */
    CHECK(g.fk.camera_offset[0] == 10.0f && g.fk.camera_offset[1] == 3.0f && g.fk.camera_offset[2] == -10.0f);
    g.team[0].position[0] = 21;   /* they move: the offset follows */
    o = g_step(&g, 0);
    CHECK(o.watch_offset[0] == 20.0f && g.fk.camera_offset[0] == 20.0f && g.fk.camera_calls == 2);
    /* another map, no place, a place that is not finite, or a place of ours that is not: out of sight, no offset */
    for (int variant = 0; variant < 7; variant++) {
        Game h;
        game_init(&h);
        h.pos[0] = 1, h.pos[1] = 2, h.pos[2] = 3;
        h.team[0] = mate_at(4, 11, 5, -7, UP, "spot00");
        h.team[0].enemy_near = 1;
        g_spectate(&h);
        if (variant == 0) snprintf(h.team[0].scene, sizeof h.team[0].scene, "other");
        if (variant == 1) h.team[0].has_position = 0;
        if (variant == 2) h.team[0].position[1] = nanf("");
        if (variant == 3) h.team[0].position[2] = INFINITY;
        if (variant == 4) h.pos[0] = nanf("");
        if (variant == 5) h.scene[0] = 0;
        if (variant == 6) memset(h.team[0].scene, 'q', sizeof h.team[0].scene);   /* a scene that does not end is none */
        o = g_step(&h, 0);
        CHECK(o.state == ST_SPEC && o.watching == 4 && !o.watch_here);
        CHECK(o.watch_offset[0] == 0.0f && o.watch_offset[1] == 0.0f && o.watch_offset[2] == 0.0f);
        CHECK(h.fk.camera_watching == 4 && !h.fk.camera_here && h.fk.camera_null);
    }
    /* a number listed twice (a stale entry): the one who is up in a map is the one watched */
    for (int variant = 0; variant < 2; variant++) {
        Game d;
        game_init(&d);
        CoopDownedTeammate stale = mate_at(4, 11, 5, -7, variant ? UP : DOWNED, "other");
        stale.in_game = variant ? 0 : 1;
        stale.loading = variant;
        stale.enemy_near = 1;
        CoopDownedTeammate live = mate_at(4, 11, 5, -7, UP, "spot00");
        live.enemy_near = 1;
        CoopDownedTeammate both[2] = {stale, live};
        team_set(&d, 2, both);
        d.pos[0] = 1, d.pos[1] = 2, d.pos[2] = 3;
        o = g_spectate(&d);
        CHECK(o.watching == 4 && o.watch_here && o.watch_offset[0] == 10.0f);
    }
    /* not spectating: nobody is watched and no camera is told */
    Game k;
    game_init(&k);
    g_down(&k);
    o = g_step(&k, 0);
    CHECK(o.state == DOWNED && o.watching == 0 && !o.watch_here && k.fk.camera_calls == 0);
}

static void spectate_respawn(void) {
    current_case = "spectate-respawn";
    Game g;
    game_init(&g);
    g.team[0] = mate_foe(2, 30, 1);
    CoopDownedOutput o = g_spectate(&g);
    CHECK(o.state == ST_SPEC && o.watching == 2);
    /* a fight goes on near them: no respawn however long */
    CHECK(g_run(&g, 20 * S).state == ST_SPEC);
    CHECK(!g_saw(&g, COOP_DOWNED_EVENT_RESPAWNED) && g.fk.beside_asks == 0);
    /* it is over: three seconds later (to the frame) his Link is moved beside them, and the frame after he is up */
    g.team[0].enemy_near = 0;
    CHECK(g_run(&g, 3 * S - FRAME).state == ST_SPEC);
    CHECK(g.fk.beside_asks == 0);
    o = g_step(&g, 0);
    CHECK(o.state == ST_SPEC && o.move_beside == 2 && !o.move_entrance);
    CHECK(g.fk.beside_asks == 1 && g.fk.beside_to == 2 && g.fk.entrance_asks == 0);
    CHECK(!g_saw(&g, COOP_DOWNED_EVENT_RESPAWNED) && g.life == COOP_DOWNED_LIFE);
    o = g_step(&g, 0);
    CHECK(o.state == UP && o.by == 2 && o.watching == 0 && !o.watch_here);
    CHECK(o.has_event && o.event == COOP_DOWNED_EVENT_RESPAWNED);
    CHECK(g.life == 12 && o.has_write_life && o.write_life == 12);   /* the continue's three hearts */
    CHECK(g.fk.beside_asks == 1 && g.fk.entrance_asks == 0);
    CHECK(IS_STATUS(g.sent[g.n_sent - 1], 0, UP, 0, 0, 0));
    CHECK(o.move_beside == 0 && !o.move_entrance);
    /* nothing hurts him for two seconds, then the last stand is back (a teammate is up) */
    CHECK(o.guard == SHIELD);
    CHECK(g_run(&g, 2 * S - FRAME).guard == SHIELD);
    CHECK(g_step(&g, 0).guard == LAST);
    CHECK(g.n_ev == 3);   /* went down, bled out, respawned */
    /* going down again starts a bleed-out from scratch: nothing of the spectating is left */
    CoopDownedOutput d = g_down(&g);
    CHECK(d.state == DOWNED && d.left_us == 10 * S && d.watching == 0);
    g.team[1] = mate_foe(4, 5, 1);   /* a nearer teammate has come, in a fight */
    g.team_n = 2;
    g.team[0].enemy_near = 1;
    o = g_run(&g, 10 * S);
    CHECK(o.state == ST_SPEC && o.watching == 4);   /* a first pick again, not the one watched the time before */
    /* he comes back beside the one the move was asked for, though a press has moved the camera to another since */
    Game b;
    game_init(&b);
    CoopDownedTeammate beside_two[2] = {mate(2), mate_at(4, 10, 0, 0, UP, "spot00")};
    beside_two[0].position[0] = 40;
    team_set(&b, 2, beside_two);
    CHECK(g_spectate(&b).watching == 4);
    g_run(&b, 3 * S - FRAME);
    CHECK(g_step(&b, 0).move_beside == 4);
    b.button = 1;   /* the answer comes in the frame the press watches the next one (2) */
    CoopDownedOutput back = g_step(&b, 0);
    CHECK(back.state == UP && back.by == 4);
    /* the hearts are the continue's, whatever the revive gives */
    Game r;
    game_init(&r);
    r.team[0] = mate(2);
    r.rules = rules_spec(10, ABSENT, 20);
    g_down(&r);
    g_run(&r, 10 * S);
    g_run(&r, 3 * S + FRAME);
    CHECK(coop_downed_now(&r.m) == UP && r.life == 12);

    /* the hearts are the continue's, capped at his own maximum, and never nothing */
    static const struct { int has_max; int32_t max; int32_t want; } hearts[] = {
        {1, 40, 12}, {1, 12, 12}, {1, 11, 11}, {1, 8, 8}, {1, 1, 1}, {0, 8, 12}, {1, 0, 12}, {1, -3, 12}, {1, 1000, 12},
    };
    for (size_t i = 0; i < sizeof hearts / sizeof *hearts; i++) {
        Game h;
        game_init(&h);
        h.team[0] = mate(2);
        h.has_max = hearts[i].has_max, h.max_life = hearts[i].max;
        g_spectate(&h);
        g_run(&h, 3 * S + FRAME);
        CHECK(coop_downed_now(&h.m) == UP);
        CHECK(h.life == hearts[i].want);
    }
    /* a quiet teammate whose last threat was never heard is no hold-up either, and the move beside is asked just once */
    Game k;
    game_init(&k);
    k.team[0] = mate(2);
    g_spectate(&k);
    g_run(&k, 3 * S + 2 * FRAME);
    CHECK(coop_downed_now(&k.m) == UP && g_saw(&k, COOP_DOWNED_EVENT_RESPAWNED) && k.fk.beside_asks == 1);
}

static void spectate_quiet(void) {
    current_case = "spectate-quiet";
    /* a fight near anyone up in the watched one's map holds the respawn; one in another map does not */
    Game g;
    game_init(&g);
    CoopDownedTeammate team[3] = {mate_foe(2, 30, 0), mate_foe(3, 35, 1), mate_at(4, 0, 0, 0, UP, "elsewhere")};
    team[2].enemy_near = 1;
    team_set(&g, 3, team);
    CHECK(g_spectate(&g).watching == 2);
    CHECK(g_run(&g, 10 * S).state == ST_SPEC);
    CHECK(g.fk.beside_asks == 0);
    g.team[1].enemy_near = 0;   /* 3's fight is over: 4's is in another map */
    CHECK(g_run(&g, 3 * S - FRAME).state == ST_SPEC);
    CHECK(g_step(&g, 0).move_beside == 2);

    /* a fight near the one watched holds it, and one frame of it starts the three seconds again */
    Game h;
    game_init(&h);
    h.team[0] = mate_foe(2, 30, 1);
    g_spectate(&h);
    CHECK(g_run(&h, 5 * S).state == ST_SPEC);
    h.team[0].enemy_near = 0;
    g_run(&h, 3 * S - 2 * FRAME);   /* 2.9 s of quiet */
    h.team[0].enemy_near = 1;
    g_step(&h, 0);
    h.team[0].enemy_near = 0;
    CHECK(g_run(&h, 3 * S - FRAME).state == ST_SPEC);   /* 2.95 s: not yet */
    CHECK(h.fk.beside_asks == 0);
    CHECK(g_step(&h, 0).move_beside == 2);

    /* a fight near somebody who is not standing in a map is nothing: down, out, spectating, loading, on the title screen, or no one */
    Game k;
    game_init(&k);
    CoopDownedTeammate crowd[9] = {mate_foe(2, 30, 0), mate_foe(3, 2, 1), mate_foe(4, 2, 1), mate_foe(5, 2, 1), mate_foe(6, 2, 1),
                                   mate_foe(7, 2, 1), mate_foe(0, 2, 1), mate_foe(9, 2, 1), mate_foe(k.self, 2, 1)};
    crowd[1].state = DOWNED, crowd[2].state = ST_OUT, crowd[3].state = ST_SPEC;
    crowd[4].in_game = 0, crowd[4].loading = 1;
    crowd[5].in_game = 0;
    team_set(&k, 9, crowd);
    CHECK(g_spectate(&k).watching == 2);
    CHECK(g_run(&k, 3 * S - FRAME).state == ST_SPEC);
    CHECK(g_step(&k, 0).move_beside == 2);
    /* ... and it holds when it is near one who is up and standing in the watched one's map, whoever else is where */
    Game l;
    game_init(&l);
    CoopDownedTeammate watched_and_other[2] = {mate_foe(2, 30, 0), mate_foe(3, 40, 1)};
    team_set(&l, 2, watched_and_other);
    g_spectate(&l);
    CHECK(g_run(&l, 6 * S).state == ST_SPEC && l.fk.beside_asks == 0);

    /* the watched one is loading, so not standing in a map: nobody is watched and nothing is asked until it is back */
    Game m;
    game_init(&m);
    m.team[0] = mate_foe(2, 30, 0);
    g_spectate(&m);
    g_run(&m, S);
    m.team[0].in_game = 0, m.team[0].loading = 1;
    CHECK(g_run(&m, 10 * S).state == ST_SPEC && m.fk.beside_asks == 0);
    m.team[0].in_game = 1, m.team[0].loading = 0;
    CHECK(g_run(&m, 3 * S - FRAME).state == ST_SPEC);
    CHECK(g_step(&m, 0).move_beside == 2);   /* the three seconds count from its return */

    /* an enemy near our own Link is not a hold on the move beside them */
    Game n;
    game_init(&n);
    n.team[0] = mate_foe(2, 30, 0);
    n.fk.enemy_near = 1;
    g_spectate(&n);
    g_run(&n, 3 * S - FRAME);
    CHECK(g_step(&n, 0).move_beside == 2);

    /* quiet counts only in a room and with a Link: a blip, or a load, takes no time off it */
    Game o;
    game_init(&o);
    o.team[0] = mate_foe(2, 30, 0);
    g_spectate(&o);
    o.connected = 0;
    CHECK(g_run(&o, 10 * S).state == ST_SPEC && o.fk.beside_asks == 0);
    o.connected = 1;
    CHECK(g_run(&o, 3 * S - FRAME).state == ST_SPEC);
    CHECK(g_step(&o, 0).move_beside == 2);
    Game p;
    game_init(&p);
    p.team[0] = mate_foe(2, 30, 0);
    g_spectate(&p);
    p.has_life = 0;
    CHECK(g_run(&p, 10 * S).state == ST_SPEC && p.fk.beside_asks == 0);
    p.has_life = 1;
    CHECK(g_run(&p, 3 * S - FRAME).state == ST_SPEC);
    CHECK(g_step(&p, 0).move_beside == 2);
    /* a hitch (the window dragged) counts a quarter second of it at most */
    Game q;
    game_init(&q);
    q.team[0] = mate_foe(2, 30, 0);
    g_spectate(&q);
    q.now += 30 * S;
    CHECK(g_step(&q, 0).state == ST_SPEC && q.fk.beside_asks == 0);
    CHECK(g_run(&q, 2 * S + 650000).state == ST_SPEC && q.fk.beside_asks == 0);   /* 0.25 s + 2.65 s + the frame to come */
    CHECK(g_step(&q, 0).move_beside == 0);
    CHECK(g_step(&q, 0).move_beside == 2);
}

static void spectate_moves(void) {
    current_case = "spectate-moves";
    /* the game refuses the move beside them: the entrance is asked in the next frame, and when that is done he is up */
    Game g;
    game_init(&g);
    g.team[0] = mate_at(2, 30, 0, 0, UP, "spot00");
    g.fk.beside_takes = 0;
    g_spectate(&g);
    CHECK(g_run(&g, 3 * S - FRAME).state == ST_SPEC);
    CoopDownedOutput o = g_step(&g, 0);
    CHECK(o.move_beside == 2 && !o.move_entrance && g.fk.beside_asks == 1 && g.fk.entrance_asks == 0);
    o = g_step(&g, 0);   /* the refusal is a failed move */
    CHECK(o.state == ST_SPEC && o.move_entrance && o.move_beside == 0 && g.fk.entrance_asks == 1);
    o = g_step(&g, 0);
    CHECK(o.state == UP && g_saw(&g, COOP_DOWNED_EVENT_RESPAWNED) && o.by == 2 && g.life == 12);   /* beside the one watched, by name */
    CHECK(g.fk.beside_asks == 1 && g.fk.entrance_asks == 1);

    /* the same with an enemy near him: the entrance's answer brings him up whatever, and a refused ask does not stay a failure */
    Game g2;
    game_init(&g2);
    g2.team[0] = mate_at(2, 30, 0, 0, UP, "spot00");
    g2.fk.beside_takes = 0;
    g2.fk.enemy_near = 1;
    g_spectate(&g2);
    g_run(&g2, 3 * S - FRAME);
    CHECK(g_step(&g2, 0).move_beside == 2);
    CHECK(g_step(&g2, 0).move_entrance);
    CHECK(g_step(&g2, 0).state == UP);
    /* a refusal is heard as a failure whatever else the game says in that frame */
    Game g3;
    game_init(&g3);
    g3.team[0] = mate_at(2, 30, 0, 0, UP, "spot00");
    g3.fk.beside_takes = 0;
    g_spectate(&g3);
    g_run(&g3, 3 * S - FRAME);
    CHECK(g_step(&g3, 0).move_beside == 2);
    g3.fk.arriving = COOP_DOWNED_MOVED_DONE;   /* a stray answer in the very frame the refusal is heard */
    CoopDownedOutput refused = g_step(&g3, 0);
    CHECK(refused.state == ST_SPEC && refused.move_entrance);
    /* the move beside answers that it failed: the same */
    Game h;
    game_init(&h);
    h.team[0] = mate_at(2, 30, 0, 0, UP, "spot00");
    h.fk.beside_answers = COOP_DOWNED_MOVED_FAILED;
    g_spectate(&h);
    g_run(&h, 3 * S - FRAME);
    CHECK(g_step(&h, 0).move_beside == 2);
    CHECK(g_step(&h, 0).move_entrance);   /* it answers in the next poll */
    o = g_step(&h, 0);
    CHECK(o.state == UP && o.by == 2 && h.fk.beside_asks == 1 && h.fk.entrance_asks == 1);

    /* the entrance fails too, and an enemy is near him: he keeps watching, and it is asked again after three quiet seconds */
    Game k;
    game_init(&k);
    k.team[0] = mate_at(2, 30, 0, 0, UP, "spot00");
    k.fk.beside_answers = k.fk.entrance_answers = COOP_DOWNED_MOVED_FAILED;
    k.fk.enemy_near = 1;
    g_spectate(&k);
    g_run(&k, 3 * S - FRAME);
    CHECK(g_step(&k, 0).move_beside == 2);
    CHECK(g_step(&k, 0).move_entrance);
    CHECK(g_step(&k, 0).state == ST_SPEC);   /* failed twice: up where he lies only when nothing is near */
    CHECK(!g_saw(&k, COOP_DOWNED_EVENT_RESPAWNED) && k.life == COOP_DOWNED_LIFE);
    CHECK(g_run(&k, 3 * S - FRAME).state == ST_SPEC && k.fk.beside_asks == 1);   /* the three seconds start again */
    CHECK(g_step(&k, 0).move_beside == 2 && k.fk.beside_asks == 2);
    CHECK(g_step(&k, 0).move_entrance && k.fk.entrance_asks == 2);
    k.fk.enemy_near = 0;   /* now nothing is near him */
    o = g_step(&k, 0);
    CHECK(o.state == UP && g_saw(&k, COOP_DOWNED_EVENT_RESPAWNED) && o.by == 2 && k.life == 12);
    CHECK(k.fk.beside_asks == 2 && k.fk.entrance_asks == 2);

    /* both refused at once, nothing near: up where he lies, in the third frame */
    Game l;
    game_init(&l);
    l.team[0] = mate_at(2, 30, 0, 0, UP, "spot00");
    l.fk.beside_takes = l.fk.entrance_takes = 0;
    g_spectate(&l);
    g_run(&l, 3 * S - FRAME);
    CHECK(g_step(&l, 0).move_beside == 2);
    CHECK(g_step(&l, 0).move_entrance);
    o = g_step(&l, 0);
    CHECK(o.state == UP && o.by == 2 && l.life == 12 && l.fk.beside_asks == 1 && l.fk.entrance_asks == 1);

    /* a move that never answers counts as failed after twenty seconds, to the frame, the entrance too */
    Game m;
    game_init(&m);
    m.team[0] = mate_at(2, 30, 0, 0, UP, "spot00");
    m.fk.beside_answers = m.fk.entrance_answers = COOP_DOWNED_MOVED_NONE;
    g_spectate(&m);
    g_run(&m, 3 * S - FRAME);
    CHECK(g_step(&m, 0).move_beside == 2);
    CHECK(g_run(&m, 20 * S - FRAME).state == ST_SPEC && m.fk.entrance_asks == 0);
    CHECK(g_step(&m, 0).move_entrance && m.fk.entrance_asks == 1);
    CHECK(g_run(&m, 20 * S - FRAME).state == ST_SPEC);
    o = g_step(&m, 0);
    CHECK(o.state == UP && o.by == 2 && g_saw(&m, COOP_DOWNED_EVENT_RESPAWNED));
    CHECK(m.fk.beside_asks == 1 && m.fk.entrance_asks == 1);

    /* an answer that comes with no move asked, or after the move was given up, brings nobody back */
    Game n;
    game_init(&n);
    n.team[0] = mate_foe(2, 30, 1);
    g_spectate(&n);
    n.fk.arriving = COOP_DOWNED_MOVED_DONE;
    CHECK(g_step(&n, 0).state == ST_SPEC);
    CHECK(n.fk.arriving == COOP_DOWNED_MOVED_NONE);   /* heard, and dropped */
    n.fk.arriving = COOP_DOWNED_MOVED_FAILED;
    n.team[0].enemy_near = 0;
    g_step(&n, 0);
    CHECK(g_run(&n, 3 * S - 2 * FRAME).state == ST_SPEC);   /* the stale answer took no time off the three seconds */
    CHECK(n.fk.beside_asks == 0);
    CHECK(g_step(&n, 0).move_beside == 2);
    CHECK(g_step(&n, 0).state == UP);

    /* the wipe goes on under a move: nobody standing for three seconds is out, whatever was asked */
    Game wp;
    game_init(&wp);
    wp.team[0] = mate_at(2, 30, 0, 0, UP, "spot00");
    wp.fk.beside_answers = COOP_DOWNED_MOVED_NONE;
    g_spectate(&wp);
    g_run(&wp, 3 * S - FRAME);
    CHECK(g_step(&wp, 0).move_beside == 2);
    wp.team[0].state = DOWNED;
    CHECK(g_run(&wp, 3 * S - FRAME).state == ST_SPEC);
    CoopDownedOutput w = g_step(&wp, 0);
    CHECK(w.state == ST_OUT && g_saw(&wp, COOP_DOWNED_EVENT_WIPED) && wp.life == 0);
    CHECK(w.move_beside == 0 && !w.move_entrance);
}

static void spectate_ends(void) {
    current_case = "spectate-ends";
    /* the one watched goes down and nobody is standing: out after three seconds, the game's own death asked for */
    Game g;
    game_init(&g);
    g.team[0] = mate_foe(2, 30, 1);
    g_spectate(&g);
    g.team[0].state = DOWNED;
    CHECK(g_run(&g, 2 * S).state == ST_SPEC);
    g.team[0].state = UP;   /* standing again: the three seconds start over */
    CHECK(g_step(&g, 0).watching == 2);
    g.team[0].state = DOWNED;
    CHECK(g_run(&g, 3 * S - FRAME).state == ST_SPEC);
    CoopDownedOutput o = g_step(&g, 0);
    CHECK(o.state == ST_OUT && o.guard == OFF && o.has_write_life && o.write_life == 0 && g.life == 0);
    CHECK(g_saw(&g, COOP_DOWNED_EVENT_WIPED) && IS_STATUS(g.sent[g.n_sent - 1], 0, ST_OUT, 0, 0, 0));
    CHECK(o.watching == 0 && !o.watch_here);
    /* and the game's own death and its game over: a continue brings him back */
    g_run(&g, S);
    g.has_life = 0;
    g_run(&g, S);
    g.has_life = 1, g.life = 12;
    CHECK(g_step(&g, 0).state == UP && g_saw(&g, COOP_DOWNED_EVENT_BACK));
    /* a teammate who is loading is standing: no wipe */
    Game h;
    game_init(&h);
    h.team[0] = mate_foe(2, 30, 1);
    g_spectate(&h);
    h.team[0].in_game = 0, h.team[0].loading = 1;
    CHECK(g_run(&h, 30 * S).state == ST_SPEC);
    /* offline nobody is counted: no wipe however long */
    h.connected = 0;
    h.team[0].state = DOWNED, h.team[0].loading = 0;
    CHECK(g_run(&h, 30 * S).state == ST_SPEC);
    CHECK(!g_saw(&h, COOP_DOWNED_EVENT_WIPED));

    /* the game takes the life anyway (a pit, a script): its death runs, and he is out, with nothing written */
    Game k;
    game_init(&k);
    k.team[0] = mate_foe(2, 30, 1);
    g_spectate(&k);
    k.life = 0;
    o = g_step(&k, 0);
    CHECK(o.state == ST_OUT && !o.has_write_life && g_saw(&k, COOP_DOWNED_EVENT_DIED) && !g_saw(&k, COOP_DOWNED_EVENT_WIPED));
    k.life = 12;
    CHECK(g_step(&k, 0).state == UP && g_saw(&k, COOP_DOWNED_EVENT_BACK));

    /* the room turns the mode off: up where he lies with the rules' hearts, and up is told to those who knew him as spectating */
    Game l;
    game_init(&l);
    l.team[0] = mate_foe(2, 30, 1);
    g_spectate(&l);
    l.rules = coop_downed_rules(0, ABSENT, ABSENT, ABSENT, ABSENT);
    o = g_step(&l, 0);
    CHECK(o.state == UP && g_saw(&l, COOP_DOWNED_EVENT_GOT_UP) && l.life == 12 && o.guard == OFF && o.watching == 0);
    CHECK(IS_STATUS(l.sent[l.n_sent - 1], 0, UP, 0, 0, 0));
    /* offline it is not an off: he goes on watching; back in the room he is up (a new room is told nothing of one who is up) */
    Game l2;
    game_init(&l2);
    l2.team[0] = mate_foe(2, 30, 1);
    g_spectate(&l2);
    l2.rules = coop_downed_rules(0, ABSENT, ABSENT, ABSENT, ABSENT);
    l2.connected = 0;
    CHECK(g_step(&l2, 0).state == ST_SPEC);
    l2.connected = 1;
    CHECK(g_step(&l2, 0).state == UP && g_saw(&l2, COOP_DOWNED_EVENT_GOT_UP) && l2.life == 12);
    /* the spectate rule turned off alone changes nothing for one who is spectating already */
    Game m;
    game_init(&m);
    m.team[0] = mate_foe(2, 30, 1);
    g_spectate(&m);
    m.rules.spectate = 0;
    CHECK(g_run(&m, 10 * S).state == ST_SPEC);

    /* no Link for twenty seconds (the title screen): up again without a word; a Link back before then starts the count over */
    Game n;
    game_init(&n);
    n.team[0] = mate_foe(2, 30, 1);
    g_spectate(&n);
    n.has_life = 0;
    g_run(&n, 19 * S);
    n.has_life = 1, n.life = COOP_DOWNED_LIFE;
    g_step(&n, 0);
    n.has_life = 0;
    CHECK(g_run(&n, 19 * S).state == ST_SPEC);
    const size_t told = n.n_sent;
    const size_t said = n.n_ev;
    o = g_run(&n, 2 * S);
    CHECK(o.state == UP && n.n_ev == said && !o.has_write_life);
    CHECK(n.n_sent == told + 1 && IS_STATUS(n.sent[told], 0, UP, 0, 0, 0));

    /* a revive does not reach a spectator: nobody is revived while watching, hold or not */
    Game p;
    game_init(&p);
    p.team[0] = mate_foe(1, 1, 1);
    g_spectate(&p);
    CHECK(g_run_held(&p, 10 * S, 1).state == ST_SPEC);
    CHECK(!g_saw(&p, COOP_DOWNED_EVENT_REVIVED));

    /* what is told: a state is news when it changes, and again when asked or when a new room is joined */
    Game q;
    game_init(&q);
    q.team[0] = mate_foe(2, 30, 1);
    g_spectate(&q);
    CHECK(q.sent[q.n_sent - 1].state == ST_SPEC);
    const size_t before = q.n_sent;
    g_run(&q, 5 * S);
    CHECK(q.n_sent == before);   /* no news, nothing said */
    coop_downed_tell_again(&q.m);
    g_step(&q, 0);
    CHECK(q.n_sent == before + 1 && IS_STATUS(q.sent[before], 0, ST_SPEC, 0, 0, 0));
    q.connected = 0;
    g_step(&q, 0);
    CHECK(q.n_sent == before + 1);   /* no room, nothing said */
    q.connected = 1;
    g_step(&q, 0);
    CHECK(q.n_sent == before + 2 && IS_STATUS(q.sent[before + 1], 0, ST_SPEC, 0, 0, 0));   /* a new room knows nothing of us */
}

static void spectate_status(void) {
    current_case = "spectate-status";
    const uint8_t self = 8;
    struct { CoopDownedStatus s; int ok; } cases[] = {
        {ST(0, ST_SPEC, 0, 0, 0), 1},   {ST(5, ST_SPEC, 0, 0, 0), 1},   {ST(self, ST_SPEC, 0, 0, 0), 0}, {ST(9, ST_SPEC, 0, 0, 0), 0},
        {ST(0, ST_SPEC, 1, 0, 0), 0},   {ST(0, ST_SPEC, 0, 1, 0), 0},   {ST(0, ST_SPEC, 0, 0, 1), 0},   {ST(5, ST_SPEC, 450, 6, 20), 0},
        {ST(0, 4, 0, 0, 0), 0},         {ST(0, 255, 0, 0, 0), 0},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        if (coop_downed_status_valid(&cases[i].s, self) != cases[i].ok) {
            fprintf(stderr, "FAIL: %s:%d (%s): status case %u: wanted %d\n", __FILE__, __LINE__, current_case, (unsigned)i, cases[i].ok);
            failures++;
        }
    }
    /* the roster keeps a spectator as one, and a spectator is nobody to revive */
    CoopDownedRoster r;
    coop_downed_roster_init(&r, self);
    CoopDownedStatus s = ST(3, ST_SPEC, 0, 0, 0);
    CHECK(coop_downed_roster_set(&r, &s, 1000));
    CHECK(coop_downed_roster_state_of(&r, 3) == ST_SPEC);
    CoopDownedEntry e;
    CHECK(!coop_downed_roster_downed(&r, 3, &e));
    s = ST(3, 4, 0, 0, 0);
    CHECK(!coop_downed_roster_set(&r, &s, 2000));
    CHECK(coop_downed_roster_state_of(&r, 3) == ST_SPEC);
}

static void spectate_pad(void) {
    current_case = "spectate-pad";
    CoopDownedPad in = {COOP_DOWNED_PAD_A | COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS | COOP_DOWNED_PAD_STICK_L_DIRS | COOP_DOWNED_PAD_STICK_R_DIRS | (1ull << 4),
                        {30000, -20000, 1000, -2000}};
    const CoopDownedPad out = coop_downed_spectator_pad(&in);
    CHECK(out.buttons == (COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS | COOP_DOWNED_PAD_STICK_R_DIRS));   /* pause and the camera: A is ours, Link does not move */
    CHECK(out.stick[0] == 0 && out.stick[1] == 0 && out.stick[2] == 1000 && out.stick[3] == -2000);
    const CoopDownedPad none = coop_downed_spectator_pad(&(CoopDownedPad){0, {0, 0, 0, 0}});
    CHECK(none.buttons == 0 && none.stick[2] == 0 && none.stick[3] == 0);
}

static void threat_messages(void) {
    current_case = "threat-messages";
    const uint8_t self = 8;
    struct { CoopDownedThreat t; int ok; } cases[] = {
        {{0, 0}, 1}, {{0, 1}, 1}, {{3, 0}, 1}, {{3, 1}, 1}, {{1, 1}, 1}, {{8, 1}, 0}, {{8, 0}, 0}, {{9, 1}, 0}, {{255, 0}, 0},
        {{0, 2}, 0}, {{0, -1}, 0}, {{3, 2}, 0}, {{3, 255}, 0}, {{3, INT32_MIN}, 0},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        if (coop_downed_threat_valid(&cases[i].t, self) != cases[i].ok) {
            fprintf(stderr, "FAIL: %s:%d (%s): threat case %u: wanted %d\n", __FILE__, __LINE__, current_case, (unsigned)i, cases[i].ok);
            failures++;
        }
    }
    CHECK(!coop_downed_threat_valid(NULL, self));
    /* a game that does not know its number takes a message as the room sent it */
    CHECK(coop_downed_threat_valid(&(CoopDownedThreat){8, 1}, 0));
    /* and every one the teller sends is valid, whoever is who */
    CoopDownedThreatTeller t;
    memset(&t, 0, sizeof t);
    CoopDownedThreatOut o;
    coop_downed_threat_frame(&t, 5 * S, 1, 1, &o);
    CHECK(o.has_send && coop_downed_threat_valid(&o.send, 1) && o.send.player_number == 0);
}

static void threat_near(void) {
    current_case = "threat-near";
    const float self[3] = {0, 0, 0};
    CHECK(!coop_downed_any_near(self, NULL, 0));
    CHECK(!coop_downed_any_near(self, NULL, 3));
    const CoopDownedFoe none[1] = {{{1, 0, 0}}};
    CHECK(!coop_downed_any_near(self, none, 0));
    const struct { float foe[3]; int hit; } cases[] = {
        {{10, 1, 10}, 1},    /* 14.1 m level */
        {{15, 0, 0}, 1},     /* exactly the reach */
        {{15.01f, 0, 0}, 0},
        {{0, 0, -15}, 1},
        {{0, 0, -15.01f}, 0},
        {{20, 0, 0}, 0},     /* fled out of range */
        {{1, 8, 0}, 1},      /* exactly the height */
        {{1, 8.01f, 0}, 0},
        {{1, -8, 0}, 1},
        {{1, -8.01f, 0}, 0},
        {{1, 20, 0}, 0},     /* another floor */
        {{nanf(""), 0, 0}, 0},
        {{0, nanf(""), 0}, 0},
        {{0, 0, INFINITY}, 0},
        {{-INFINITY, 0, 0}, 0},
        {{0, 0, 0}, 1},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        const CoopDownedFoe foes[1] = {{{cases[i].foe[0], cases[i].foe[1], cases[i].foe[2]}}};
        if (coop_downed_any_near(self, foes, 1) != cases[i].hit) {
            fprintf(stderr, "FAIL: %s:%d (%s): foe case %u: wanted %d\n", __FILE__, __LINE__, current_case, (unsigned)i, cases[i].hit);
            failures++;
        }
    }
    /* any of them, as many as are given, and a place of ours that is not finite sees none */
    const CoopDownedFoe two[2] = {{{40, 0, 0}}, {{3, 0, 4}}};
    CHECK(coop_downed_any_near(self, two, 2));
    CHECK(!coop_downed_any_near(self, two, 1));
    const float nan_self[3] = {nanf(""), 0, 0};
    CHECK(!coop_downed_any_near(nan_self, two, 2));
    const float high_self[3] = {0, 100, 0};
    const CoopDownedFoe below[1] = {{{3, 95, 4}}};
    CHECK(coop_downed_any_near(high_self, below, 1));   /* the height is apart, not above the ground */
    const CoopDownedFoe other[1] = {{{3, 80, 4}}};
    CHECK(!coop_downed_any_near(high_self, other, 1));
}

static void threat_teller(void) {
    current_case = "threat-teller";
    CoopDownedThreatTeller t;
    memset(&t, 0, sizeof t);
    CoopDownedThreatOut o;
    const uint64_t t0 = 5 * S;
    coop_downed_threat_frame(&t, t0, 0, 1, &o);
    CHECK(!o.has_send);   /* not able: nothing said */
    coop_downed_threat_frame(&t, t0, 1, 1, &o);
    CHECK(o.has_send && o.send.player_number == 0 && o.send.enemy_near == 1);
    coop_downed_threat_frame(&t, t0 + S, 1, 1, &o);
    CHECK(!o.has_send);
    coop_downed_threat_frame(&t, t0 + S + FRAME, 1, 0, &o);   /* a change: at once */
    CHECK(o.has_send && o.send.enemy_near == 0);
    coop_downed_threat_frame(&t, t0 + 2 * S, 1, 0, &o);
    CHECK(!o.has_send);
    coop_downed_threat_frame(&t, t0 + S + FRAME + COOP_DOWNED_THREAT_SEND_US - 1, 1, 0, &o);
    CHECK(!o.has_send);
    coop_downed_threat_frame(&t, t0 + S + FRAME + COOP_DOWNED_THREAT_SEND_US, 1, 0, &o);   /* and again, to the microsecond */
    CHECK(o.has_send && o.send.enemy_near == 0);
    /* any nonzero is "near", and is no change from near */
    coop_downed_threat_frame(&t, t0 + 5 * S, 1, 7, &o);
    CHECK(o.has_send && o.send.enemy_near == 1);
    coop_downed_threat_frame(&t, t0 + 5 * S + FRAME, 1, 3, &o);
    CHECK(!o.has_send);
    /* not able: nothing, and the next able frame tells at once, whatever was told last */
    coop_downed_threat_frame(&t, t0 + 5 * S + 2 * FRAME, 0, 1, &o);
    CHECK(!o.has_send);
    coop_downed_threat_frame(&t, t0 + 5 * S + 3 * FRAME, 1, 1, &o);
    CHECK(o.has_send && o.send.enemy_near == 1);
    /* two seconds, as the number says */
    CoopDownedThreatTeller two;
    memset(&two, 0, sizeof two);
    coop_downed_threat_frame(&two, 5 * S, 1, 1, &o);
    coop_downed_threat_frame(&two, 7 * S - 1, 1, 1, &o);
    CHECK(!o.has_send);
    coop_downed_threat_frame(&two, 7 * S, 1, 1, &o);
    CHECK(o.has_send);
    /* a clock of nothing still tells, and a clock that goes back tells nothing new */
    CoopDownedThreatTeller z;
    memset(&z, 0, sizeof z);
    coop_downed_threat_frame(&z, 0, 1, 0, &o);
    CHECK(o.has_send);
    coop_downed_threat_frame(&z, 0, 1, 0, &o);
    CHECK(!o.has_send);
}

static void threat_roster(void) {
    current_case = "threat-roster";
    CoopDownedRoster r;
    coop_downed_roster_init(&r, 8);
    CHECK(!coop_downed_roster_enemy_near(&r, 3, 100));   /* none heard: unknown, which holds nothing back */
    CoopDownedThreat t = {3, 1};
    CHECK(coop_downed_roster_threat_set(&r, &t, 1000000));
    CHECK(coop_downed_roster_enemy_near(&r, 3, 1000000));
    CHECK(coop_downed_roster_enemy_near(&r, 3, 1000000 + COOP_DOWNED_THREAT_STALE_US - 1));
    CHECK(!coop_downed_roster_enemy_near(&r, 3, 1000000 + COOP_DOWNED_THREAT_STALE_US));   /* older than six seconds: unknown */
    CHECK(coop_downed_roster_enemy_near(&r, 3, 1000000 + 6 * S - 1));   /* six seconds, as the number says */
    CHECK(!coop_downed_roster_enemy_near(&r, 3, 1000000 + 6 * S));
    CHECK(!coop_downed_roster_enemy_near(&r, 4, 1000000));
    t.enemy_near = 0;
    CHECK(coop_downed_roster_threat_set(&r, &t, 2000000));
    CHECK(!coop_downed_roster_enemy_near(&r, 3, 2000000));
    t.enemy_near = 1;
    CHECK(coop_downed_roster_threat_set(&r, &t, 3000000));
    CHECK(coop_downed_roster_enemy_near(&r, 3, 3000000));
    /* what a receiver would not take changes nothing */
    const CoopDownedThreat bad[] = {{3, 2}, {3, -1}, {8, 1}, {9, 1}, {0, 1}, {255, 1}};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        CHECK(!coop_downed_roster_threat_set(&r, &bad[i], 3500000));
        CHECK(coop_downed_roster_enemy_near(&r, 3, 3000000));
        if (bad[i].player_number != 3) CHECK(!coop_downed_roster_enemy_near(&r, bad[i].player_number, 3500000));
    }
    /* a status of the same player is another thing: it neither adds nor takes a threat away */
    CoopDownedStatus s = ST(3, DOWNED, 450, 0, 0);
    CHECK(coop_downed_roster_set(&r, &s, 3000000));
    CHECK(coop_downed_roster_enemy_near(&r, 3, 3000000));
    /* a player who left, or the room that is left, takes the threats with it; others stay */
    CHECK(coop_downed_roster_threat_set(&r, &(CoopDownedThreat){5, 1}, 3000000));
    coop_downed_roster_left(&r, 3);
    CHECK(!coop_downed_roster_enemy_near(&r, 3, 3000000));
    CHECK(coop_downed_roster_enemy_near(&r, 5, 3000000));
    coop_downed_roster_left(&r, 0);
    coop_downed_roster_left(&r, 9);
    CHECK(coop_downed_roster_enemy_near(&r, 5, 3000000));
    coop_downed_roster_clear(&r);
    CHECK(!coop_downed_roster_enemy_near(&r, 5, 3000000));
    CHECK(!coop_downed_roster_enemy_near(&r, 0, 3000000) && !coop_downed_roster_enemy_near(&r, 9, 3000000));
}

static void game_hooks(void) {
    current_case = "game-hooks";
    Game g;
    game_init(&g);
    /* every frame the game is asked what it knows; the camera hears nothing while we are up or down */
    g_run(&g, S);
    CHECK(g.fk.polls == 20 && g.fk.enemy_polls == 20 && g.fk.camera_calls == 0);
    g.team[0].enemy_near = 1;
    g_spectate(&g);
    CHECK(g.fk.camera_calls == 1 && g.fk.camera_watching == 1 && g.fk.camera_here);
    g_run(&g, S);
    CHECK(g.fk.camera_calls == 21);   /* every frame while spectating */
    /* when spectating ends the camera is told once, that it follows nobody */
    g.rules = coop_downed_rules(0, ABSENT, ABSENT, ABSENT, ABSENT);
    CoopDownedOutput o = g_step(&g, 0);
    CHECK(o.state == UP && g.fk.camera_calls == 22 && g.fk.camera_watching == 0 && !g.fk.camera_here && g.fk.camera_null);
    g_run(&g, S);
    CHECK(g.fk.camera_calls == 22);
    /* the hook's own enemy answer is read as a yes or no */
    Game h;
    game_init(&h);
    h.fk.enemy_near = 5;
    h.fk.beside_answers = h.fk.entrance_answers = COOP_DOWNED_MOVED_FAILED;
    h.team[0] = mate_at(2, 30, 0, 0, UP, "spot00");
    g_spectate(&h);
    g_run(&h, 3 * S + 2 * FRAME);
    CHECK(coop_downed_now(&h.m) == ST_SPEC);   /* an enemy is near him, and both moves failed */
}

static void load_time(void) {
    current_case = "load-time";
    Game g;
    game_init(&g);
    g_down(&g);
    const uint64_t left = g_step(&g, 0).left_us;
    g.has_life = 0;
    CoopDownedOutput o = g_run(&g, 15 * S);
    CHECK(o.state == DOWNED);
    CHECK(o.left_us == left);
    g.has_life = 1, g.life = COOP_DOWNED_LIFE;
    o = g_run(&g, S);
    CHECK(o.state == DOWNED);
    CHECK(APPROX((double)o.left_us, (double)(left - S), 0.01));

    g.has_life = 0;
    g.n_ev = 0;
    o = g_run(&g, 20 * S + FRAME);
    CHECK(o.state == UP);
    CHECK(g.n_ev == 0);
    CHECK(!o.has_write_life);
    CHECK(IS_STATUS(g.sent[g.n_sent - 1], 0, UP, 0, 0, 0));
    /* a Link back just before the twenty seconds are out starts the count again */
    Game h;
    game_init(&h);
    g_down(&h);
    h.has_life = 0;
    g_run(&h, 19 * S);
    h.has_life = 1, h.life = COOP_DOWNED_LIFE;
    g_step(&h, 0);
    h.has_life = 0;
    CHECK(g_run(&h, 19 * S).state == DOWNED);
    /* the same time with a Link is no title screen */
    Game k;
    game_init(&k);
    k.rules = rules_on(240, ABSENT, ABSENT);
    g_down(&k);
    CHECK(g_run(&k, 30 * S).state == DOWNED);
}

static void hitch(void) {
    current_case = "hitch";
    Game g;
    game_init(&g);
    g.rules = rules_on(10, ABSENT, ABSENT);
    g_down(&g);
    g.now += 30 * S;   /* the window was dragged */
    const CoopDownedOutput o = g_step(&g, 0);
    CHECK(o.state == DOWNED);
    CHECK(o.left_us == 10 * S - COOP_DOWNED_MAX_STEP_US);
    /* a clock that goes back takes nothing off, and the next frame counts from where it is now */
    const uint64_t left = o.left_us;
    g.now -= 5 * S;
    CHECK(g_step(&g, 0).left_us == left);   /* back in time: nothing off */
    CHECK(g_step(&g, 0).left_us == left - FRAME);   /* and the next frame counts from where it is */
    /* the same frame twice */
    g.now -= FRAME;
    CHECK(g_step(&g, 0).left_us == left - FRAME);
    /* a hitch while a revive is held counts a quarter second of it at most too */
    Game h;
    game_init(&h);
    g_down(&h);
    coop_downed_hold(&h.m, 1, 1, h.now + 30 * S);
    h.now += 30 * S;
    const CoopDownedOutput p = g_step(&h, 0);
    CHECK(p.reviver == 1);
    CHECK(APPROX(p.progress, 250000.0 / 3000000.0, 0.01));
}

static void tell_again(void) {
    current_case = "tell-again";
    Game g;
    game_init(&g);
    g_step(&g, 0);
    coop_downed_tell_again(&g.m);
    g_step(&g, 0);
    CHECK(g.n_sent == 0);
    g_down(&g);
    g.n_sent = 0;
    coop_downed_tell_again(&g.m);
    g_step(&g, 0);
    CHECK(g.n_sent == 1);
    CHECK(g.sent[0].state == DOWNED);
    g_step(&g, 0);
    CHECK(g.n_sent == 1);
    /* a request while up is not kept for the next down */
    Game h;
    game_init(&h);
    g_step(&h, 0);
    coop_downed_tell_again(&h.m);
    g_step(&h, 0);
    g_down(&h);
    CHECK(h.n_sent == 1);
    g_step(&h, 0);
    CHECK(h.n_sent == 1);
}

static void statuses_valid(void) {
    current_case = "statuses-valid";
    Game g;
    game_init(&g);
    g.rules = rules_on(COOP_DOWNED_MAX_BLEED_S, ABSENT, ABSENT);
    g_down(&g);
    g_run_held(&g, 2 * S, 1);
    g_run(&g, S);
    g_run_held(&g, 4 * S, 1);
    CHECK(g.n_sent > 20);
    for (size_t i = 0; i < g.n_sent; i++) CHECK(coop_downed_status_valid(&g.sent[i], g.self));
    /* the first status after a down says the longest time a status may carry, and no more */
    CHECK(g.sent[0].left_tenths == COOP_DOWNED_MAX_LEFT_TENTHS);
    /* and the ones of a bled out, a wipe and a revive */
    Game h;
    game_init(&h);
    h.rules = rules_on(10, ABSENT, ABSENT);
    g_down(&h);
    g_run(&h, 11 * S);
    for (size_t i = 0; i < h.n_sent; i++) CHECK(coop_downed_status_valid(&h.sent[i], h.self));
    CHECK(h.sent[h.n_sent - 1].state == ST_OUT);
}

/* ---- the roster */

static void roster(void) {
    current_case = "roster";
    CoopDownedRoster r;
    coop_downed_roster_init(&r, 1);
    CoopDownedEntry e;
    CHECK(coop_downed_roster_state_of(&r, 2) == UP);
    CHECK(!coop_downed_roster_downed(&r, 2, &e));
    CoopDownedStatus s = ST(2, DOWNED, 300, 0, 0);
    CHECK(coop_downed_roster_set(&r, &s, 5 * S));
    s = ST(3, ST_OUT, 0, 0, 0);
    CHECK(coop_downed_roster_set(&r, &s, 5 * S));
    s = ST(0, DOWNED, 300, 0, 0);   /* no player: nothing */
    CHECK(!coop_downed_roster_set(&r, &s, 5 * S));
    s = ST(200, DOWNED, 300, 0, 0);
    CHECK(!coop_downed_roster_set(&r, &s, 5 * S));
    s = ST(9, DOWNED, 300, 0, 0);
    CHECK(!coop_downed_roster_set(&r, &s, 5 * S));
    CHECK(coop_downed_roster_state_of(&r, 2) == DOWNED);
    CHECK(coop_downed_roster_state_of(&r, 3) == ST_OUT);
    CHECK(coop_downed_roster_state_of(&r, 0) == UP);
    CHECK(coop_downed_roster_state_of(&r, 200) == UP);
    CHECK(coop_downed_roster_state_of(&r, 9) == UP);
    CHECK(!coop_downed_roster_downed(&r, 3, &e));
    CHECK(coop_downed_roster_downed(&r, 2, &e));
    CHECK(coop_downed_roster_left_us(&e, 5 * S) == 30 * S);
    CHECK(coop_downed_roster_left_us(&e, 15 * S) == 20 * S);
    CHECK(coop_downed_roster_left_us(&e, 90 * S) == 0);
    CHECK(coop_downed_roster_left_us(&e, 1 * S) == 30 * S);
    CHECK(coop_downed_roster_left_us(&e, 0) == 30 * S);
    CHECK(coop_downed_roster_left_us(&e, UINT64_MAX) == 0);
    /* while someone revives them it stands still */
    s = ST(2, DOWNED, 300, 1, 40);
    CHECK(coop_downed_roster_set(&r, &s, 5 * S));
    CHECK(coop_downed_roster_downed(&r, 2, &e));
    CHECK(coop_downed_roster_left_us(&e, 15 * S) == 30 * S);

    coop_downed_roster_left(&r, 2);
    CHECK(coop_downed_roster_state_of(&r, 2) == UP);
    coop_downed_roster_left(&r, 200);   /* no member: nothing happens */
    coop_downed_roster_left(&r, 0);
    CoopDownedStatus s3 = ST(3, DOWNED, 100, 0, 0);
    CHECK(coop_downed_roster_set(&r, &s3, S));
    coop_downed_roster_clear(&r);
    CHECK(coop_downed_roster_state_of(&r, 3) == UP);
    CHECK(coop_downed_roster_state_of(&r, 2) == UP);
    /* a status says what it says: the newest wins, even to up */
    s = ST(4, DOWNED, 300, 0, 0);
    coop_downed_roster_set(&r, &s, S);
    s = ST(4, UP, 0, 0, 0);
    coop_downed_roster_set(&r, &s, 2 * S);
    CHECK(coop_downed_roster_state_of(&r, 4) == UP);
    CHECK(!coop_downed_roster_downed(&r, 4, &e));
}

/* ---- the reviver */

static const float ORIGIN[3] = {0, 0, 0};
static CoopDownedFallen fallen_at(uint8_t number, const char *scene, float x, float y, float z) {
    CoopDownedFallen f;
    memset(&f, 0, sizeof f);
    f.number = number, f.position[0] = x, f.position[1] = y, f.position[2] = z;
    snprintf(f.scene, sizeof f.scene, "%s", scene);
    return f;
}
static int revive_is(const CoopDownedReviverOut *o, uint8_t target, int holding) {
    return o->has_send && o->send.player_number == 0 && o->send.target == target && o->send.holding == holding;
}

static void reviver_sends(void) {
    current_case = "reviver-sends";
    CoopDownedReviver r;
    coop_downed_reviver_reset(&r);
    CoopDownedReviverOut o;
    const CoopDownedFallen fallen[1] = {fallen_at(2, "spot00", 1, 0, 0)};
    uint64_t now = S;
    /* in reach, not holding: the prompt, and A is ours */
    coop_downed_reviver_frame(&r, now, 1, 0, ORIGIN, "spot00", 1, fallen, 1, &o);
    CHECK(o.target == 2);
    CHECK(!o.holding);
    CHECK(!o.has_send);
    CHECK(coop_downed_reviver_takes_button(&r));

    int sends = 0;
    for (int i = 0; i < 20; i++) {   /* one second */
        now += FRAME;
        coop_downed_reviver_frame(&r, now, 1, 1, ORIGIN, "spot00", 1, fallen, 1, &o);
        CHECK(o.holding);
        if (o.has_send) {
            CHECK(revive_is(&o, 2, 1));
            sends++;
        }
    }
    CHECK(sends == 5);

    now += FRAME;
    coop_downed_reviver_frame(&r, now, 1, 0, ORIGIN, "spot00", 1, fallen, 1, &o);
    CHECK(revive_is(&o, 2, 0));
    CHECK(!o.holding);
    CHECK(o.target == 2);
    now += FRAME;
    coop_downed_reviver_frame(&r, now, 1, 0, ORIGIN, "spot00", 1, fallen, 1, &o);
    CHECK(!o.has_send);
    /* pressing again starts again at once */
    now += FRAME;
    coop_downed_reviver_frame(&r, now, 1, 1, ORIGIN, "spot00", 1, fallen, 1, &o);
    CHECK(revive_is(&o, 2, 1));
    /* a hold that goes on is sent again exactly when 200 ms are out */
    coop_downed_reviver_frame(&r, now + COOP_DOWNED_HOLD_SEND_US - 1, 1, 1, ORIGIN, "spot00", 1, fallen, 1, &o);
    CHECK(!o.has_send);
    coop_downed_reviver_frame(&r, now + COOP_DOWNED_HOLD_SEND_US, 1, 1, ORIGIN, "spot00", 1, fallen, 1, &o);
    CHECK(revive_is(&o, 2, 1));
}

static void reviver_none(void) {
    current_case = "reviver-none";
    CoopDownedReviver r;
    coop_downed_reviver_reset(&r);
    CoopDownedReviverOut o;
    coop_downed_reviver_frame(&r, S, 1, 1, ORIGIN, "spot00", 1, NULL, 0, &o);
    CHECK(o.target == 0);
    CHECK(!coop_downed_reviver_takes_button(&r));
    CoopDownedFallen f[1] = {fallen_at(2, "spot00", 2.6f, 0, 0)};
    coop_downed_reviver_frame(&r, S, 1, 1, ORIGIN, "spot00", 1, f, 1, &o);
    CHECK(o.target == 0);
    f[0] = fallen_at(2, "spot00", 1, 2.1f, 0);
    coop_downed_reviver_frame(&r, S, 1, 1, ORIGIN, "spot00", 1, f, 1, &o);
    CHECK(o.target == 0);
    f[0] = fallen_at(2, "spot01", 1, 0, 0);
    coop_downed_reviver_frame(&r, S, 1, 1, ORIGIN, "spot00", 1, f, 1, &o);
    CHECK(o.target == 0);
    f[0] = fallen_at(2, "spot00", 1, 0, 0);
    coop_downed_reviver_frame(&r, S, 0, 1, ORIGIN, "spot00", 1, f, 1, &o);   /* we are down, or in a cutscene */
    CHECK(o.target == 0);
    coop_downed_reviver_frame(&r, S, 1, 1, ORIGIN, NULL, 1, f, 1, &o);
    CHECK(o.target == 0);
    coop_downed_reviver_frame(&r, S, 1, 1, ORIGIN, "", 1, f, 1, &o);
    CHECK(o.target == 0);
    coop_downed_reviver_frame(&r, S, 1, 1, ORIGIN, "spot00", 1, NULL, 0, &o);
    CHECK(!o.has_send);
    /* a downed player who is no member, or is us, or has no place, is nobody to revive */
    const CoopDownedFallen bad[4] = {fallen_at(0, "spot00", 1, 0, 0), fallen_at(9, "spot00", 1, 0, 0), fallen_at(1, "spot00", 1, 0, 0),
                                     fallen_at(255, "spot00", 1, 0, 0)};
    coop_downed_reviver_frame(&r, S, 1, 1, ORIGIN, "spot00", 1, bad, 4, &o);
    CHECK(o.target == 0 && !o.has_send);
    const float nan3[3] = {nanf(""), 0, 0};
    CoopDownedFallen far_one = fallen_at(2, "spot00", 1, 0, 0);
    coop_downed_reviver_frame(&r, S, 1, 1, nan3, "spot00", 1, &far_one, 1, &o);
    CHECK(o.target == 0 && !o.has_send);
    far_one = fallen_at(2, "spot00", INFINITY, 0, 0);
    coop_downed_reviver_frame(&r, S, 1, 1, ORIGIN, "spot00", 1, &far_one, 1, &o);
    CHECK(o.target == 0 && !o.has_send);
    /* a scene that does not end within its bytes is none: here both run on into a NUL (ours is a buffer a byte longer, theirs is
       followed by the 1.0f of the position, whose first byte is 0), so a copy that took them for a scene would find them equal */
    CoopDownedFallen loose = fallen_at(2, "spot00", 1, 0, 0);
    memset(loose.scene, 'a', sizeof loose.scene);
    char loose_scene[COOP_DOWNED_SCENE + 1];
    memset(loose_scene, 'a', COOP_DOWNED_SCENE);
    loose_scene[COOP_DOWNED_SCENE] = 0;
    coop_downed_reviver_frame(&r, S, 1, 1, ORIGIN, loose_scene, 1, &loose, 1, &o);
    CHECK(o.target == 0 && !o.has_send);
}

static void reviver_nearest(void) {
    current_case = "reviver-nearest";
    CoopDownedReviver r;
    coop_downed_reviver_reset(&r);
    CoopDownedReviverOut o;
    CoopDownedFallen fallen[2] = {fallen_at(2, "spot00", 2, 0, 0), fallen_at(3, "spot00", 1, 0, 0)};
    uint64_t now = S;
    coop_downed_reviver_frame(&r, now, 1, 1, ORIGIN, "spot00", 1, fallen, 2, &o);
    CHECK(o.target == 3);
    CHECK(o.has_send && o.send.target == 3);

    /* 3 crawls to 2.8 m: past the reach, within the keep */
    fallen[1] = fallen_at(3, "spot00", 2.8f, 0, 0);
    now += FRAME;
    coop_downed_reviver_frame(&r, now, 1, 1, ORIGIN, "spot00", 1, fallen, 2, &o);
    CHECK(o.target == 3);
    CHECK(o.holding);

    /* and on to 3.2 m: let go of 3, then hold 2 */
    fallen[1] = fallen_at(3, "spot00", 3.2f, 0, 0);
    now += FRAME;
    coop_downed_reviver_frame(&r, now, 1, 1, ORIGIN, "spot00", 1, fallen, 2, &o);
    CHECK(revive_is(&o, 3, 0));
    CHECK(o.target == 2);
    CHECK(!o.holding);
    now += FRAME;
    coop_downed_reviver_frame(&r, now, 1, 1, ORIGIN, "spot00", 1, fallen, 2, &o);
    CHECK(revive_is(&o, 2, 1));

    /* we go down ourselves while holding: let go */
    now += FRAME;
    coop_downed_reviver_frame(&r, now, 0, 1, ORIGIN, "spot00", 1, fallen, 2, &o);
    CHECK(revive_is(&o, 2, 0));
    CHECK(o.target == 0);
    CHECK(!coop_downed_reviver_takes_button(&r));

    /* a tie goes to the lower number */
    coop_downed_reviver_reset(&r);
    const CoopDownedFallen tie[2] = {fallen_at(5, "spot00", 1, 0, 0), fallen_at(4, "spot00", -1, 0, 0)};
    coop_downed_reviver_frame(&r, now, 1, 0, ORIGIN, "spot00", 1, tie, 2, &o);
    CHECK(o.target == 4);
    /* the nearest, whatever the order */
    coop_downed_reviver_reset(&r);
    const CoopDownedFallen order[3] = {fallen_at(2, "spot00", 2.4f, 0, 0), fallen_at(6, "spot00", 0.5f, 0, 0), fallen_at(3, "spot00", 1.5f, 0, 0)};
    coop_downed_reviver_frame(&r, now, 1, 0, ORIGIN, "spot00", 1, order, 3, &o);
    CHECK(o.target == 6);
    /* the level distance is what counts: a ledge above within the height is not nearer for being close in the plane */
    coop_downed_reviver_reset(&r);
    const CoopDownedFallen up_a_bit[2] = {fallen_at(2, "spot00", 1.0f, 1.9f, 0), fallen_at(3, "spot00", 1.5f, 0, 0)};
    coop_downed_reviver_frame(&r, now, 1, 0, ORIGIN, "spot00", 1, up_a_bit, 2, &o);
    CHECK(o.target == 2);
    /* the one we are at stays ours when a nearer one comes, as long as we are within the keep */
    coop_downed_reviver_reset(&r);
    CoopDownedFallen sticky[2] = {fallen_at(2, "spot00", 2.0f, 0, 0), fallen_at(3, "spot00", 2.2f, 0, 0)};
    coop_downed_reviver_frame(&r, now, 1, 0, ORIGIN, "spot00", 1, sticky, 2, &o);
    CHECK(o.target == 2);
    sticky[1] = fallen_at(3, "spot00", 0.5f, 0, 0);
    coop_downed_reviver_frame(&r, now + FRAME, 1, 0, ORIGIN, "spot00", 1, sticky, 2, &o);
    CHECK(o.target == 2);
    sticky[0] = fallen_at(2, "spot00", 3.1f, 0, 0);   /* past the keep: the nearest */
    coop_downed_reviver_frame(&r, now + 2 * FRAME, 1, 0, ORIGIN, "spot00", 1, sticky, 2, &o);
    CHECK(o.target == 3);
    /* not holding any more when the button is let go while the target goes: one let-go message, then nothing */
    coop_downed_reviver_reset(&r);
    const CoopDownedFallen one[1] = {fallen_at(2, "spot00", 1, 0, 0)};
    coop_downed_reviver_frame(&r, now, 1, 1, ORIGIN, "spot00", 1, one, 1, &o);
    CHECK(revive_is(&o, 2, 1));
    coop_downed_reviver_frame(&r, now + FRAME, 1, 1, ORIGIN, "spot00", 1, NULL, 0, &o);
    CHECK(revive_is(&o, 2, 0));
    CHECK(o.target == 0 && !o.holding);
    coop_downed_reviver_frame(&r, now + 2 * FRAME, 1, 1, ORIGIN, "spot00", 1, NULL, 0, &o);
    CHECK(!o.has_send);
}

/* ---- the pad */

static void pad(void) {
    current_case = "pad";
    const uint64_t everything = 0xFFFFFFull;
    const CoopDownedPad in = {everything, {32767, -32767, 1000, -2000}};
    const CoopDownedPad down = coop_downed_downed_pad(&in);
    CHECK(down.buttons == (COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS | COOP_DOWNED_PAD_STICK_L_DIRS | COOP_DOWNED_PAD_STICK_R_DIRS));
    CHECK(down.stick[0] == 32767 * 30 / 100);
    CHECK(down.stick[1] == -32767 * 30 / 100);
    CHECK(down.stick[2] == 1000);
    CHECK(down.stick[3] == -2000);
    CHECK((down.buttons & COOP_DOWNED_PAD_A) == 0);

    const CoopDownedPad rev = coop_downed_reviver_pad(&in);
    CHECK(rev.buttons == (everything & ~COOP_DOWNED_PAD_A));
    CHECK(rev.stick[0] == in.stick[0] && rev.stick[1] == in.stick[1] && rev.stick[2] == in.stick[2] && rev.stick[3] == in.stick[3]);
    const CoopDownedPad none = {0, {0, 0, 0, 0}};
    const CoopDownedPad nothing = coop_downed_downed_pad(&none);
    CHECK(nothing.buttons == 0 && nothing.stick[0] == 0 && nothing.stick[1] == 0 && nothing.stick[2] == 0 && nothing.stick[3] == 0);
    /* the bits are the Switch pad's */
    CHECK(COOP_DOWNED_PAD_A == 1ull && COOP_DOWNED_PAD_PLUS == 0x400ull && COOP_DOWNED_PAD_MINUS == 0x800ull);
    CHECK(COOP_DOWNED_PAD_STICK_L_DIRS == 0xF0000ull && COOP_DOWNED_PAD_STICK_R_DIRS == 0xF00000ull);
    /* each button of the pad, one at a time: only the pause buttons and the stick directions go through a downed Link */
    for (int bit = 0; bit < 40; bit++) {
        const CoopDownedPad one = {1ull << bit, {0, 0, 0, 0}};
        const int allowed = bit == 10 || bit == 11 || (bit >= 16 && bit < 24);
        CHECK((coop_downed_downed_pad(&one).buttons != 0) == allowed);
        CHECK((coop_downed_reviver_pad(&one).buttons != 0) == (bit != 0));
    }
    /* the crawl is 30 percent of the stick, either way, and never wraps */
    const CoopDownedPad small = {0, {100, -100, 7, -7}};
    const CoopDownedPad crawl = coop_downed_downed_pad(&small);
    CHECK(crawl.stick[0] == 30 && crawl.stick[1] == -30 && crawl.stick[2] == 7 && crawl.stick[3] == -7);
    const CoopDownedPad extreme = {0, {INT32_MAX, INT32_MIN, INT32_MAX, INT32_MIN}};
    const CoopDownedPad slow = coop_downed_downed_pad(&extreme);
    CHECK(slow.stick[0] == (int32_t)((int64_t)INT32_MAX * 30 / 100) && slow.stick[1] == (int32_t)((int64_t)INT32_MIN * 30 / 100));
    CHECK(slow.stick[2] == INT32_MAX && slow.stick[3] == INT32_MIN);
}

/* ---- the rules */

static void rules(void) {
    current_case = "rules";
    CoopDownedRules r = coop_downed_rules(1, 60, 25, 8, ABSENT);
    CHECK(r.on);
    CHECK(coop_downed_bleed_us(&r) == 60 * S);
    CHECK(coop_downed_revive_us(&r) == 2500000);
    CHECK(r.revive_life == 8);
    CoopDownedRules zero;
    memset(&zero, 0, sizeof zero);
    CHECK(!zero.on);   /* off until it is given */

    /* ABSENT MEANS OFF, and any value of the switch but 1 */
    r = coop_downed_rules(ABSENT, ABSENT, ABSENT, ABSENT, ABSENT);
    CHECK(!r.on);
    CHECK(r.bleed_s == 45 && r.revive_tenths == 30 && r.revive_life == 12);   /* the defaults for numbers the charter does not carry */
    r = coop_downed_rules(ABSENT, 60, 25, 8, ABSENT);
    CHECK(!r.on);
    CHECK(r.bleed_s == 60 && r.revive_tenths == 25 && r.revive_life == 8);
    const int not_one[] = {0, 2, 3, -1, 255, 256, 257, 100, INT32_MAX, INT32_MIN + 1, -2};
    for (size_t i = 0; i < sizeof not_one / sizeof *not_one; i++) {
        CHECK(!coop_downed_rules(not_one[i], 60, 25, 8, ABSENT).on);
        CHECK(!coop_downed_rules(not_one[i], ABSENT, ABSENT, ABSENT, ABSENT).on);
    }
    CHECK(coop_downed_rules(1, ABSENT, ABSENT, ABSENT, ABSENT).on);

    /* each number brought within its limits */
    const struct { int in, out; } bleed[] = {{INT32_MIN + 1, 10}, {-5, 10}, {0, 10}, {9, 10}, {10, 10}, {11, 11}, {45, 45}, {239, 239}, {240, 240}, {241, 240}, {100000, 240}, {INT32_MAX, 240}};
    for (size_t i = 0; i < sizeof bleed / sizeof *bleed; i++) CHECK(coop_downed_rules(1, bleed[i].in, 30, 12, ABSENT).bleed_s == bleed[i].out);
    const struct { int in, out; } hold[] = {{INT32_MIN + 1, 5}, {-5, 5}, {0, 5}, {4, 5}, {5, 5}, {6, 6}, {99, 99}, {100, 100}, {101, 100}, {100000, 100}, {INT32_MAX, 100}};
    for (size_t i = 0; i < sizeof hold / sizeof *hold; i++) CHECK(coop_downed_rules(1, 45, hold[i].in, 12, ABSENT).revive_tenths == hold[i].out);
    const struct { int in, out; } hearts[] = {{INT32_MIN + 1, 1}, {-5, 1}, {0, 1}, {1, 1}, {2, 2}, {79, 79}, {80, 80}, {81, 80}, {100000, 80}, {INT32_MAX, 80}};
    for (size_t i = 0; i < sizeof hearts / sizeof *hearts; i++) CHECK(coop_downed_rules(1, 45, 30, hearts[i].in, ABSENT).revive_life == hearts[i].out);
    r = coop_downed_rules(0, 0, 0, 0, 0);
    CHECK(!r.on && r.bleed_s == COOP_DOWNED_MIN_BLEED_S && r.revive_tenths == COOP_DOWNED_MIN_REVIVE_TENTHS && r.revive_life == COOP_DOWNED_MIN_REVIVE_LIFE);
    r = coop_downed_rules(1, 100000, 100000, 100000, 100000);
    CHECK(r.on && r.bleed_s == COOP_DOWNED_MAX_BLEED_S && r.revive_tenths == COOP_DOWNED_MAX_REVIVE_TENTHS && r.revive_life == COOP_DOWNED_MAX_REVIVE_LIFE);
    /* the times are what the numbers say */
    r = rules_on(240, 100, 80);
    CHECK(coop_downed_bleed_us(&r) == 240 * S && coop_downed_revive_us(&r) == 10 * S);
    r = rules_on(10, 5, 1);
    CHECK(coop_downed_bleed_us(&r) == 10 * S && coop_downed_revive_us(&r) == 500000);

    /* a struct a caller filled in by hand is brought within the limits in the frame: no bleed-out of nothing, no revive in no time */
    Game g;
    game_init(&g);
    g.rules = (CoopDownedRules){1, 0, 0, 0, 0};
    CoopDownedOutput o = g_down(&g);
    CHECK(o.left_us == 10 * S);   /* the least bleed-out time */
    CHECK(g_run(&g, 5 * S).state == DOWNED);
    o = g_run_held(&g, 400000, 1);
    CHECK(o.state == DOWNED);   /* the least hold is half a second, not none */
    o = g_run_held(&g, 400000, 1);
    CHECK(o.state == UP);
    CHECK(g.life == 1);   /* and the least hearts is the quarter heart */
    g.rules = (CoopDownedRules){7, 255, 255, 255, 0};   /* any number that is not 0 is on, and a number above its limit is its limit */
    g_down(&g);
    CHECK(g_step(&g, 0).left_us == 240 * S - FRAME);
    g_run_held(&g, 11 * S, 1);
    CHECK(g.life == 40);   /* the rules' 80 hearts, to a Link whose maximum is 40 */
}

/* ---- lowering */

static void lowered(void) {
    current_case = "lowered";
    CHECK(coop_downed_lowered(5, 0, -1) == 0);   /* nothing wanted */
    CHECK(coop_downed_lowered(5, 2, -1) == 2);
    CHECK(coop_downed_lowered(5, 0, 1) == 4);    /* a downed Link healed to 5: back to a quarter */
    CHECK(coop_downed_lowered(5, 0, 0) == 5);    /* out: all of it, the game's death */
    CHECK(coop_downed_lowered(5, 5, 0) == 5);
    CHECK(coop_downed_lowered(5, 8, 1) == 8);    /* the game takes more already */
    CHECK(coop_downed_lowered(1, 0, 1) == 0);    /* already there */
    CHECK(coop_downed_lowered(1, 0, 3) == 0);    /* a raise is not this step's (it is written) */
    CHECK(coop_downed_lowered(5, 0, -2) == 0);   /* any negative is nothing wanted */
    CHECK(coop_downed_lowered(5, 0, INT32_MIN) == 0);
    CHECK(coop_downed_lowered(5, 4, 1) == 4);    /* exactly to the wanted life: the game's own */
    CHECK(coop_downed_lowered(5, 3, 1) == 4);    /* the step takes less than it wants to: it takes the wanted down */
    CHECK(coop_downed_lowered(INT32_MAX, 0, 0) == INT32_MAX);
    CHECK(coop_downed_lowered(INT32_MIN, 0, 0) == 0);
    CHECK(coop_downed_lowered(INT32_MIN, INT32_MAX, 1) == INT32_MAX);
}

static void lowering(void) {
    current_case = "lowering";
    CoopDownedLowering l;
    memset(&l, 0, sizeof l);
    int32_t w = -9;
    const uint64_t t0 = 1000000;
    CHECK(!coop_downed_lowering_ask(&l, 0, t0, &w));
    CHECK(coop_downed_lowering_take(&l) == 0);   /* the step took it */
    CHECK(coop_downed_lowering_take(&l) == -1);
    CHECK(!coop_downed_lowering_ask(&l, 0, t0 + 100000, &w));   /* asked again: a new wait */
    CHECK(!coop_downed_lowering_ask(&l, 0, t0 + 200000, &w));
    CHECK(!coop_downed_lowering_ask(&l, 0, t0 + 100000 + COOP_DOWNED_TAKE_WAIT_US - 1, &w));
    CHECK(w == -9);
    CHECK(coop_downed_lowering_ask(&l, 0, t0 + 100000 + COOP_DOWNED_TAKE_WAIT_US, &w) && w == 0);
    CHECK(coop_downed_lowering_take(&l) == -1);   /* written: the step has nothing left to do */
    CHECK(!coop_downed_lowering_ask(&l, 1, t0 + 400000, &w));
    coop_downed_lowering_drop(&l);
    CHECK(coop_downed_lowering_take(&l) == -1);
    CHECK(!coop_downed_lowering_ask(&l, 1, t0 + 900000, &w));   /* after a drop the wait starts again */
    /* the step takes what is asked, whatever the number is */
    CHECK(coop_downed_lowering_take(&l) == 1);
    CHECK(!coop_downed_lowering_ask(&l, 7, t0 + 1000000, &w));
    CHECK(coop_downed_lowering_take(&l) == 7);
    CHECK(!coop_downed_lowering_ask(&l, INT32_MAX, t0 + 1100000, &w));
    CHECK(coop_downed_lowering_take(&l) == INT32_MAX);
    /* an ask with the life changed meanwhile asks the latest; the wait is from the first ask of a run */
    CHECK(!coop_downed_lowering_ask(&l, 3, t0 + 2000000, &w));
    CHECK(!coop_downed_lowering_ask(&l, 2, t0 + 2100000, &w));
    CHECK(coop_downed_lowering_ask(&l, 2, t0 + 2000000 + COOP_DOWNED_TAKE_WAIT_US, &w) && w == 2);
    /* an ask at time 0 still starts a wait */
    coop_downed_lowering_drop(&l);
    CHECK(!coop_downed_lowering_ask(&l, 0, 0, &w));
    CHECK(!coop_downed_lowering_ask(&l, 0, COOP_DOWNED_TAKE_WAIT_US - 1, &w));
    CHECK(coop_downed_lowering_ask(&l, 0, COOP_DOWNED_TAKE_WAIT_US + 1, &w) && w == 0);
    /* no life to lower to is no ask, and drops one */
    CHECK(!coop_downed_lowering_ask(&l, 4, t0, &w));
    CHECK(!coop_downed_lowering_ask(&l, -1, t0 + 1, &w));
    CHECK(coop_downed_lowering_take(&l) == -1);
}

/* ---- the clock text */

static void clock_text(void) {
    current_case = "clock";
    char b[32];
    coop_downed_clock(45 * S, b, sizeof b);
    CHECK(!strcmp(b, "0:45"));
    coop_downed_clock(44 * S + 1, b, sizeof b);   /* rounds up: 0:00 only at the end */
    CHECK(!strcmp(b, "0:45"));
    coop_downed_clock(65 * S, b, sizeof b);
    CHECK(!strcmp(b, "1:05"));
    coop_downed_clock(0, b, sizeof b);
    CHECK(!strcmp(b, "0:00"));
    coop_downed_clock(1, b, sizeof b);
    CHECK(!strcmp(b, "0:01"));
    coop_downed_clock(59 * S + 1, b, sizeof b);
    CHECK(!strcmp(b, "1:00"));
    coop_downed_clock(60 * S, b, sizeof b);
    CHECK(!strcmp(b, "1:00"));
    coop_downed_clock(600 * S, b, sizeof b);
    CHECK(!strcmp(b, "10:00"));
    coop_downed_clock(240 * S, b, sizeof b);
    CHECK(!strcmp(b, "4:00"));
    coop_downed_clock(9 * S, b, sizeof b);
    CHECK(!strcmp(b, "0:09"));
    coop_downed_clock(10 * S, b, sizeof b);
    CHECK(!strcmp(b, "0:10"));
    /* the largest number does not wrap, and a short buffer is cut, as snprintf cuts it */
    CHECK(coop_downed_clock(UINT64_MAX, b, sizeof b) > 4);
    CHECK(b[0] != '0' || b[1] != ':');
    char small[3] = {'x', 'x', 'x'};
    CHECK(coop_downed_clock(45 * S, small, sizeof small) == 4);
    CHECK(small[2] == 0 && !strcmp(small, "0:"));
}

/* ---- the messages a receiver would take */

static void messages(void) {
    current_case = "messages";
    const uint8_t self = 8;
    struct { CoopDownedStatus s; int ok; } cases[] = {
        {ST(0, UP, 0, 0, 0), 1},          {ST(0, DOWNED, 450, 0, 0), 1},    {ST(0, DOWNED, 450, 3, 200), 1},  {ST(0, DOWNED, 450, 3, 0), 1},
        {ST(0, DOWNED, 0, 0, 0), 1},      {ST(0, ST_OUT, 0, 0, 0), 1},         {ST(5, UP, 0, 0, 0), 1},          {ST(5, DOWNED, 2400, 6, 255), 1},
        {ST(5, DOWNED, 2401, 6, 255), 0}, {ST(5, DOWNED, 65535, 0, 0), 0},  {ST(5, DOWNED, 450, 5, 1), 0},    {ST(0, DOWNED, 450, 8, 5), 0},
        {ST(5, DOWNED, 450, 8, 5), 1},    {ST(5, DOWNED, 450, 9, 5), 0},    {ST(5, DOWNED, 450, 255, 5), 0},  {ST(5, DOWNED, 450, 0, 5), 0},
        {ST(0, UP, 1, 0, 0), 0},          {ST(0, UP, 0, 1, 0), 0},          {ST(0, UP, 0, 0, 1), 0},          {ST(0, ST_OUT, 1, 0, 0), 0},
        {ST(0, ST_OUT, 0, 1, 0), 0},         {ST(0, ST_OUT, 0, 0, 1), 0},         {ST(0, 4, 0, 0, 0), 0},           {ST(0, 255, 0, 0, 0), 0},
        {ST(9, UP, 0, 0, 0), 0},          {ST(255, UP, 0, 0, 0), 0},        {ST(self, UP, 0, 0, 0), 0},       {ST(self, DOWNED, 450, 0, 0), 0},
        {ST(1, DOWNED, 450, 1, 9), 0},    {ST(8, ST_OUT, 0, 0, 0), 0},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        if (coop_downed_status_valid(&cases[i].s, self) != cases[i].ok) {
            fprintf(stderr, "FAIL: %s:%d (%s): status case %u: wanted %d\n", __FILE__, __LINE__, current_case, (unsigned)i, cases[i].ok);
            failures++;
        }
    }
    CHECK(!coop_downed_status_valid(NULL, self));
    /* a game that does not know its own number takes a status as sent by the room */
    CHECK(coop_downed_status_valid(&cases[1].s, 0));
    CoopDownedStatus s = ST(0, DOWNED, 450, 3, 200);
    CHECK(coop_downed_status_valid(&s, 3) == 0);   /* its own reviver is no reviver of itself */
    CHECK(coop_downed_status_valid(&s, 4) == 1);

    struct { CoopDownedRevive r; int ok; } rv[] = {
        {{0, 3, 1}, 1},   {{0, 3, 0}, 1},   {{2, 3, 1}, 1},   {{0, 8, 1}, 0},   {{2, 2, 1}, 0},   {{0, 0, 1}, 0},   {{0, 9, 1}, 0},
        {{0, 255, 1}, 0}, {{9, 3, 1}, 0},   {{255, 3, 1}, 0}, {{8, 3, 1}, 0},   {{0, 3, 2}, 0},   {{0, 3, -1}, 0},  {{1, 8, 0}, 1},
        {{1, 1, 0}, 0},   {{0, 1, 1}, 1},
    };
    for (size_t i = 0; i < sizeof rv / sizeof *rv; i++) {
        if (coop_downed_revive_valid(&rv[i].r, self) != rv[i].ok) {
            fprintf(stderr, "FAIL: %s:%d (%s): revive case %u: wanted %d\n", __FILE__, __LINE__, current_case, (unsigned)i, rv[i].ok);
            failures++;
        }
    }
    CHECK(!coop_downed_revive_valid(NULL, self));
    /* every revive and status the reviver and the machine send is valid, whoever is who */
    CoopDownedRevive made = {0, 3, 1};
    CHECK(coop_downed_revive_valid(&made, 1));
    CHECK(!coop_downed_revive_valid(&made, 3));   /* we are 3: no revive of oneself */
}

/* ---- hostile numbers */

static float hostile_float(void) {
    switch (rnd32() % 9) {
    case 0: return nanf("");
    case 1: return INFINITY;
    case 2: return -INFINITY;
    case 3: return FLT_MAX;
    case 4: return -FLT_MAX;
    case 5: return 1e30f;
    case 6: return (float)(int32_t)rnd32();
    default: return (float)((int)(rnd32() % 80) - 40) / 8.0f;
    }
}

static int terminated(const char *s) { return memchr(s, 0, COOP_DOWNED_SCENE) != NULL; }

/* who may revive, in the fixture's own words (it does not call the code under test for this) */
static int team_may_revive(const CoopDownedTeammate *t, const CoopDownedInput *in) {
    if (t->number < 1 || t->number > 8 || t->number == in->self || t->state != UP || !t->in_game || !t->has_position) return 0;
    if (!terminated(t->scene) || !terminated(in->scene) || !t->scene[0] || strcmp(t->scene, in->scene)) return 0;
    for (int i = 0; i < 3; i++)
        if (!isfinite(t->position[i]) || !isfinite(in->position[i])) return 0;
    const float dx = in->position[0] - t->position[0], dz = in->position[2] - t->position[2];
    return fabsf(in->position[1] - t->position[1]) <= COOP_DOWNED_REVIVE_HIGH_M * COOP_DOWNED_REVIVE_SLACK &&
           sqrtf(dx * dx + dz * dz) <= COOP_DOWNED_REVIVE_REACH_M * COOP_DOWNED_REVIVE_SLACK;
}

/* who may be watched, and be moved beside, in the fixture's own words: a member who is not us, up, and in a map */
static int team_may_watch(const CoopDownedTeammate *t, const CoopDownedInput *in) {
    return t->number >= 1 && t->number <= 8 && t->number != in->self && t->state == UP && t->in_game;
}

/* two scenes are one map, in the fixture's own words: both end within their bytes, neither is empty, and they are equal */
static int scene_eq_fx(const char *a, const char *b) {
    return terminated(a) && terminated(b) && a[0] && b[0] && !strcmp(a, b);
}

/* no enemy near the players standing around `watching`: him, and every member up in a map who is in his map; nobody watched is not quiet */
static int quiet_fx(const CoopDownedTeammate *team, size_t n, uint8_t self, uint8_t watching) {
    const CoopDownedTeammate *w = NULL;
    for (size_t i = 0; watching && i < n && !w; i++)
        if (team[i].number == watching && team[i].state == UP && team[i].in_game) w = &team[i];
    if (!w) return 0;
    for (size_t i = 0; i < n; i++) {
        const CoopDownedTeammate *t = &team[i];
        if (t->number < 1 || t->number > 8 || t->number == self || t->state != UP || !t->in_game) continue;
        if ((t == w || scene_eq_fx(t->scene, w->scene)) && t->enemy_near) return 0;
    }
    return 1;
}

static int roster_same(const CoopDownedRoster *a, const CoopDownedRoster *b) {
    if (a->self != b->self) return 0;
    for (int i = 0; i <= COOP_DOWNED_MAX_PLAYERS; i++)
        if (a->entries[i].present != b->entries[i].present || (a->entries[i].present && (!status_eq(&a->entries[i].status, &b->entries[i].status) || a->entries[i].at_us != b->entries[i].at_us)) ||
            a->threats[i].present != b->threats[i].present || (a->threats[i].present && (a->threats[i].enemy_near != b->threats[i].enemy_near || a->threats[i].at_us != b->threats[i].at_us))) return 0;
    return 1;
}

static void hostile(void) {
    current_case = "hostile";
    rng_state = 0xfeedfacecafebeefull;
    /* 1. whatever a member says, the roster keeps what a receiver accepts and nothing else */
    {
        CoopDownedRoster r;
        coop_downed_roster_init(&r, 3);
        CoopDownedRoster before = r;
        int kept = 0;
        for (int i = 0; i < 200000; i++) {
            CoopDownedStatus s = {(uint8_t)rnd32(), (uint8_t)(rnd32() % 6), (uint16_t)(rnd32() % 4 ? rnd32() % 2500 : rnd32()), (uint8_t)(rnd32() % 12),
                                  (uint8_t)(rnd32() % 3 ? rnd32() : 0)};
            if (rnd32() % 4) s.player_number = (uint8_t)(1 + rnd32() % 10);
            const uint64_t now = rnd32() % 3 ? (uint64_t)rnd32() * 1000 : (uint64_t)rnd32() << 32;
            before = r;
            const int ok = coop_downed_roster_set(&r, &s, now);
            if (ok) {
                kept++;
                CHECK(coop_downed_status_valid(&s, 3) && s.player_number >= 1 && s.player_number <= 8 && s.player_number != 3);
                CHECK(coop_downed_roster_state_of(&r, s.player_number) == s.state);
                CoopDownedEntry e;
                if (coop_downed_roster_downed(&r, s.player_number, &e)) {
                    const uint64_t said = (uint64_t)e.status.left_tenths * 100000;
                    CHECK(said <= 240 * S);
                    const uint64_t at = rnd32() % 2 ? e.at_us + (uint64_t)rnd32() * 1000 : (uint64_t)rnd32();   /* any time, before or after */
                    const uint64_t left = coop_downed_roster_left_us(&e, at);
                    CHECK(left <= said);
                    if (at <= e.at_us || e.status.reviver != 0) CHECK(left == said);   /* never runs backwards: it only stands or runs down */
                    if (at > e.at_us && e.status.reviver == 0) CHECK(left == (said > at - e.at_us ? said - (at - e.at_us) : 0));
                }
            } else {
                CHECK(roster_same(&before, &r));   /* a refused status changes nothing */
                CHECK(!(coop_downed_status_valid(&s, 3) && s.player_number >= 1 && s.player_number <= 8));
            }
        }
        CHECK(kept > 1000);
    }
    /* 2. a machine fed hostile teams, lives, scenes, holds and clocks: it never leaves its states, never makes a bleed-out run
       backwards, never revives with someone who may not, and never writes a life the rules do not name */
    int total_revives = 0;
    for (int world = 0; world < 8; world++) {
        CoopDownedMachine m;
        coop_downed_machine_init(&m);
        CoopDownedRules rules = world >= 2 ? (world & 1 ? rules_spec(10, 5, 1) : rules_spec(45, 30, 12)) : (world & 1 ? rules_on(10, 5, 1) : rules_on(45, 30, 12));
        uint64_t now = 1000000, left_prev = UINT64_MAX;
        int was_downed = 0, downs = 0, revives = 0;
        CoopDownedState prev = UP;
        CoopDownedTeammate team[8];
        for (int frame = 0; frame < 20000; frame++) {
            CoopDownedInput in;
            memset(&in, 0, sizeof in);
            const uint32_t t = rnd32() % 16;
            now = t == 0 ? (uint64_t)rnd32() << rnd32() % 33 : t == 1 ? now - rnd32() % 100000 : now + 20000 + rnd32() % 60000;
            if (world >= 6 && frame > 10000) now = UINT64_MAX - rnd32() % 1000;
            in.now_us = now;
            in.rules = world & 2 ? (CoopDownedRules){(int)rnd32(), (uint8_t)rnd32(), (uint8_t)rnd32(), (uint8_t)rnd32(), (int)rnd32()} : rules;
            in.button = rnd32() % 4 == 0, in.enemy_near_us = rnd32() % 3 == 0, in.moved = (CoopDownedMoved)(rnd32() % 4);
            in.self = (uint8_t)(rnd32() % 4 ? 8 : rnd32());
            in.connected = rnd32() % 16 != 0, in.guard_live = rnd32() % 32 != 0, in.lethal = rnd32() % 12 == 0;
            in.has_life = rnd32() % 24 != 0;
            in.life = rnd32() % 3 ? (int32_t)(rnd32() % 14) - 1 : (int32_t)rnd32();
            if (in.life == 0 && rnd32() % 4) in.life = 1;
            in.has_max_life = rnd32() % 3 != 0, in.max_life = rnd32() % 4 ? (int32_t)(rnd32() % 50) - 3 : (int32_t)rnd32();
            if (rnd32() % 5) snprintf(in.scene, sizeof in.scene, "spot%02u", rnd32() % 2);
            else if (rnd32() % 2) memset(in.scene, 'q', sizeof in.scene);
            for (int i = 0; i < 3; i++) in.position[i] = rnd32() % 6 ? (float)((int)(rnd32() % 16) - 8) / 4.0f : hostile_float();
            const int mild = world == 4 || world == 5;   /* worlds where the numbers are the plausible ones, so that lives, downs and revives follow */
            if (mild) {
                in.connected = in.guard_live = 1, in.has_life = rnd32() % 40 != 0, in.lethal = rnd32() % 25 == 0, in.life = 1 + (int32_t)(rnd32() % 12);
                snprintf(in.scene, sizeof in.scene, "spot00");
                for (int i = 0; i < 3; i++) in.position[i] = (float)(int)(rnd32() % 4) * 0.25f;
            }
            const size_t n = mild ? 1 + rnd32() % 8 : rnd32() % 9;
            for (size_t i = 0; i < n; i++) {
                memset(&team[i], 0, sizeof team[i]);
                team[i].number = (uint8_t)(rnd32() % 4 ? 1 + rnd32() % 8 : rnd32());
                team[i].state = (uint8_t)(rnd32() % 3 ? rnd32() % 4 : rnd32());
                team[i].in_game = rnd32() % 5 != 0;
                team[i].loading = rnd32() % 4 == 0;
                team[i].enemy_near = rnd32() % 3 == 0 ? (int)rnd32() : 0;
                team[i].has_position = rnd32() % 8 != 0;
                for (int k = 0; k < 3; k++) team[i].position[k] = rnd32() % 6 ? (float)((int)(rnd32() % 16) - 8) / 4.0f : hostile_float();
                if (rnd32() % 6) snprintf(team[i].scene, sizeof team[i].scene, "spot%02u", rnd32() % 2);
                else if (rnd32() % 2) memset(team[i].scene, 'q', sizeof team[i].scene);
                if (rnd32() % 2) coop_downed_hold(&m, (uint8_t)(rnd32() % 4 ? 1 + rnd32() % 9 : rnd32()), 1, now);
            }
            if (n > 0 && (mild || rnd32() % 2)) {   /* now and then one who may: up, in the game, in our scene, beside us, and holding */
                CoopDownedTeammate *good = &team[0];
                good->number = (uint8_t)(1 + rnd32() % 7), good->state = UP, good->in_game = 1, good->has_position = 1;
                memcpy(good->scene, in.scene, sizeof good->scene);
                for (int k = 0; k < 3; k++) good->position[k] = in.position[k] + 0.25f * (float)(int)(rnd32() % 3);
                coop_downed_hold(&m, good->number, 1, now);
            }
            if (n == 0 && rnd32() % 2) in.team = NULL, in.team_n = rnd32() % 4;   /* a list that is not there, with a count */
            else in.team = team, in.team_n = n;
            CoopDownedOutput out;
            coop_downed_frame(&m, &in, &out);
            CHECK(out.state == UP || out.state == DOWNED || out.state == ST_OUT || out.state == ST_SPEC);
            CHECK((prev == UP && out.state != ST_SPEC) || (prev == DOWNED) || (prev == ST_OUT && (out.state == ST_OUT || out.state == UP)) ||
                  (prev == ST_SPEC && out.state != DOWNED));   /* the states and the ways between them */
            if (out.state == ST_SPEC) {
                CHECK(out.guard == SHIELD);
                int may = out.watching == 0;
                for (size_t i = 0; in.team && i < in.team_n && !may; i++) may = in.team[i].number == out.watching && team_may_watch(&in.team[i], &in);
                CHECK(may);   /* nobody, or a teammate who is up and in a map */
                if (out.watch_here)
                    for (int k = 0; k < 3; k++) CHECK(isfinite(out.watch_offset[k]));
                CHECK(out.watching != 0 || !out.watch_here);
            } else {
                CHECK(out.watching == 0 && !out.watch_here && !out.move_beside && !out.move_entrance);
            }
            CHECK(!(out.move_beside && out.move_entrance));
            if (out.move_beside) {
                int may = 0;
                for (size_t i = 0; in.team && i < in.team_n && !may; i++) may = in.team[i].number == out.move_beside && team_may_watch(&in.team[i], &in);
                CHECK(may);   /* only ever beside a teammate who is up and in a map */
            }
            CHECK(out.state == (CoopDownedState)coop_downed_now(&m));
            CHECK(out.guard == OFF || out.guard == LAST || out.guard == SHIELD);
            CHECK(out.progress >= 0.0f && out.progress <= 1.0f);
            if (out.has_write_life) CHECK(out.write_life >= 0 && out.write_life <= COOP_DOWNED_MAX_REVIVE_LIFE);
            if (out.has_send) {
                CHECK(coop_downed_status_valid(&out.send, in.self));
                CHECK(out.send.player_number == 0);
            }
            if (out.state == DOWNED) {
                CHECK(out.left_us <= 240 * S);
                if (was_downed) CHECK(out.left_us <= left_prev);   /* never runs backwards, never restarts */
                CHECK(out.guard == SHIELD);
                left_prev = out.left_us;
            }
            if (out.has_event && out.event == COOP_DOWNED_EVENT_REVIVED) {
                revives++;
                int fine = 0;
                for (size_t i = 0; i < in.team_n; i++)
                    if (in.team[i].number == out.by && team_may_revive(&in.team[i], &in)) fine = 1;
                CHECK(fine);
                CHECK(out.by >= 1 && out.by <= 8 && out.by != in.self);
            } else if (out.has_event && ((out.event == COOP_DOWNED_EVENT_BLED_OUT && out.state == ST_SPEC) || out.event == COOP_DOWNED_EVENT_RESPAWNED)) {
                CHECK(out.by <= 8 && out.by != in.self);   /* whom he watches or came back beside (nobody, when none was standing in a map) */
                if (out.event == COOP_DOWNED_EVENT_RESPAWNED) CHECK(prev == ST_SPEC && out.state == UP && out.by >= 1);
            } else {
                CHECK(out.by == 0);
            }
            if (out.has_event && out.event == COOP_DOWNED_EVENT_WENT_DOWN) downs++;
            prev = out.state;
            was_downed = out.state == DOWNED;
            if (!was_downed) left_prev = UINT64_MAX;
        }
        if (downs <= 20) fprintf(stderr, "hostile world %d: only %d downs\n", world, downs);
        CHECK(downs > 20);
        total_revives += revives;
    }
    CHECK(total_revives > 0);   /* the check of who may revive ran at least once */
    /* 3. the reviver and the pad take hostile numbers as well */
    for (int run = 0; run < 10; run++) {
        CoopDownedReviver r;
        coop_downed_reviver_reset(&r);
        for (int i = 0; i < 4000; i++) {
            CoopDownedFallen f[6];
            const size_t n = rnd32() % 7;
            for (size_t k = 0; k < n; k++) {
                memset(&f[k], 0, sizeof f[k]);
                f[k].number = (uint8_t)(rnd32() % 3 ? 1 + rnd32() % 9 : rnd32());
                for (int a = 0; a < 3; a++) f[k].position[a] = rnd32() % 6 ? (float)((int)(rnd32() % 16) - 8) / 4.0f : hostile_float();
                if (rnd32() % 6) snprintf(f[k].scene, sizeof f[k].scene, "spot%02u", rnd32() % 2);
                else memset(f[k].scene, 'q', sizeof f[k].scene);
            }
            float self[3];
            for (int a = 0; a < 3; a++) self[a] = rnd32() % 6 ? (float)((int)(rnd32() % 16) - 8) / 4.0f : hostile_float();
            const uint8_t me = (uint8_t)(run == 9 ? 200 : run);   /* a game's own number does not change under it */
            char scene[COOP_DOWNED_SCENE];
            snprintf(scene, sizeof scene, "spot%02u", rnd32() % 2);
            CoopDownedReviverOut o;
            coop_downed_reviver_frame(&r, 1000000 + (uint64_t)i * 20000, rnd32() % 4 != 0, rnd32() % 2, self, rnd32() % 8 ? scene : NULL, me, n ? f : NULL, n, &o);
            CHECK(o.target <= 8 && (o.target == 0 || o.target != me));
            if (o.has_send) CHECK(coop_downed_revive_valid(&o.send, me) && o.send.player_number == 0);
            CHECK(coop_downed_reviver_takes_button(&r) == (o.target != 0));
            if (o.target) {
                int found = 0;
                for (size_t k = 0; k < n; k++) found |= f[k].number == o.target;
                CHECK(found);
            }
            CoopDownedPad p = {((uint64_t)rnd32() << 32) | rnd32(), {(int32_t)rnd32(), (int32_t)rnd32(), (int32_t)rnd32(), (int32_t)rnd32()}};
            const CoopDownedPad d = coop_downed_downed_pad(&p);
            CHECK((d.buttons & ~(COOP_DOWNED_PAD_PLUS | COOP_DOWNED_PAD_MINUS | COOP_DOWNED_PAD_STICK_L_DIRS | COOP_DOWNED_PAD_STICK_R_DIRS)) == 0);
            CHECK(llabs(d.stick[0]) <= llabs(p.stick[0]) && llabs(d.stick[1]) <= llabs(p.stick[1]) && d.stick[2] == p.stick[2] && d.stick[3] == p.stick[3]);
            CHECK((coop_downed_reviver_pad(&p).buttons & COOP_DOWNED_PAD_A) == 0);
        }
    }
    /* 4. the guard and the write, whatever the numbers */
    for (int i = 0; i < 100000; i++) {
        CoopDownedLifeGuard g;
        memset(&g, 0, sizeof g);
        const CoopDownedGuard guard = (CoopDownedGuard)(rnd32() % 4);
        coop_downed_life_guard_set(&g, guard);
        const int32_t life = rnd32() % 2 ? (int32_t)(rnd32() % 20) - 3 : (int32_t)rnd32();
        const int32_t sum = rnd32() % 2 ? (int32_t)(rnd32() % 20) - 3 : (int32_t)rnd32();
        const int32_t taken = coop_downed_life_guard_step(&g, life, sum);
        if (guard == LAST && sum > 0 && life > 0) CHECK((int64_t)life - taken >= 1);   /* a Link in the last stand is never taken to 0 */
        if (guard == SHIELD) CHECK(taken == 0);
        if (guard == OFF) CHECK(taken == sum);
        const int32_t written = coop_downed_guarded_write(&g, life, sum);
        CHECK(sum >= life ? written == sum : written <= life);
        const int32_t low = coop_downed_lowered(life, sum, (int32_t)(rnd32() % 8) - 2);
        CHECK(low >= sum);
    }
}

/* ---- two and three games and a reviver, over a delayed lossy link */

enum { WP = 3, QMAX = 2048, NUM = 9 };
typedef struct { uint64_t at; int to, from, revive, threat; CoopDownedStatus st; CoopDownedRevive rv; CoopDownedThreat th; } Msg;

typedef struct {
    CoopDownedMachine m;
    CoopDownedReviver rev;
    CoopDownedRoster roster;
    CoopDownedLifeGuard guard;
    CoopDownedThreatTeller teller;
    int connected, has_life, button;
    int32_t life, max_life;
    char scene[COOP_DOWNED_SCENE];
    float pos[3], prev[3];
    uint64_t dead_since, dead_until, off_until, scene_until, button_until, door_until;
    int in_door;   /* the Link is taking a door: it exists, and is loading */
    /* what the oracle knows: computed here from the inputs, never from the machine's own numbers */
    uint64_t hold_at[NUM], last_us, held_c, unheld, alone_c, mercy_until, prev_left, dying;   /* dying: since when it has been up at no life; 0 not */
    CoopDownedStatus last_sent;
    int has_last, told_again;
    uint64_t rev_last_send;
    int rev_target, rev_holding;
    /* spectating, as the fixture counts it: the enemy near this Link, the moves the game was asked for and how they will go, what was watched */
    int foe, button_prev, move_state, move_pending, watch_prev;   /* move_state: 0 none, 1 beside, 2 entrance */
    uint64_t quiet_c, move_asked, move_due;
    CoopDownedMoved move_result;
    uint8_t move_to;
} Wp;

typedef struct {
    int n, random, hostile;
    uint64_t now;
    unsigned latency, loss;
    CoopDownedRules rules;
    Wp p[WP];
    Msg q[QMAX];
    int nq, fail;
    struct { int downs, revives, bled, wiped, died, back, holds, status, dropped, blips, hostile_msgs, spec, respawns, threats; } n_;
} World;

static void world_fail(World *w, const char *what, int who) {
    if (!w->fail) fprintf(stderr, "FAIL: %s (%s): player %d at %" PRIu64 " ms: %s\n", __FILE__, current_case, who + 1, w->now / 1000, what);
    w->fail = 1;
    failures++;
}
#define WCHECK(w, i, x) do { if (!(x)) world_fail((w), #x, (i)); } while (0)

static void world_init(World *w, int n, unsigned latency, unsigned loss, int random, int hostile) {
    memset(w, 0, sizeof *w);
    w->n = n, w->latency = latency, w->loss = loss, w->random = random, w->hostile = hostile;
    w->now = 10 * S;
    const int bleed = random ? 10 + (int)(rnd32() % 50) : 45, tenths = random ? 5 + (int)(rnd32() % 25) : 30;
    w->rules = random && rnd32() % 2 ? rules_spec(bleed, tenths, 12) : rules_on(bleed, tenths, 12);   /* half the random worlds let the bled out watch */
    for (int i = 0; i < n; i++) {
        Wp *p = &w->p[i];
        coop_downed_machine_init(&p->m);
        coop_downed_reviver_reset(&p->rev);
        coop_downed_roster_init(&p->roster, (uint8_t)(i + 1));
        p->connected = p->has_life = 1;
        p->life = 12, p->max_life = 12 + (int32_t)(random ? rnd32() % 28 : 0);
        snprintf(p->scene, sizeof p->scene, "spot00");
        p->pos[0] = p->prev[0] = (float)i;
        p->prev_left = UINT64_MAX;
        coop_downed_life_guard_set_live(&p->guard, 1);
    }
}

static void world_send(World *w, int from, int to, const CoopDownedStatus *st, const CoopDownedRevive *rv, const CoopDownedThreat *th) {
    if (w->loss && rnd32() % 100 < w->loss) {
        w->n_.dropped++;
        return;
    }
    if (w->nq >= QMAX) return;
    Msg *m = &w->q[w->nq++];
    memset(m, 0, sizeof *m);
    m->at = w->now + w->latency, m->from = from, m->to = to;
    if (rv) m->revive = 1, m->rv = *rv;
    else if (th) m->threat = 1, m->th = *th;
    else m->st = *st;
}

/* a hit as the game's Life step takes it: through the guard, on this thread, between frames */
static void world_hit(World *w, int i, int dmg) {
    Wp *p = &w->p[i];
    const CoopDownedGuard was = coop_downed_life_guard_get(&p->guard);
    const int32_t before = p->life;
    p->life -= coop_downed_life_guard_step(&p->guard, p->life, dmg);
    if (was == LAST && before > 0 && dmg > 0) WCHECK(w, i, p->life >= 1);   /* the last stand holds */
    if (was == SHIELD) WCHECK(w, i, p->life == before);
    if (p->life <= 0) p->life = 0, p->dead_since = w->now;
}

static void world_frame(World *w) {
    w->now += FRAME;
    for (int i = 0; i < w->n; i++) {
        Wp *p = &w->p[i];
        const uint8_t me = (uint8_t)(i + 1);
        /* the link: what is due comes in, to a player who is connected */
        for (int k = 0; k < w->nq;) {
            Msg q = w->q[k];
            if (q.to != i || q.at > w->now) {
                k++;
                continue;
            }
            memmove(&w->q[k], &w->q[k + 1], (size_t)(w->nq - k - 1) * sizeof w->q[0]);
            w->nq--;
            if (!p->connected) continue;
            if (q.revive) {
                CoopDownedRevive r = q.rv;
                r.player_number = (uint8_t)(q.from + 1);
                if (coop_downed_revive_valid(&r, me) && r.target == me) {   /* what the game side does with one */
                    coop_downed_hold(&p->m, r.player_number, r.holding, w->now);
                    p->hold_at[r.player_number] = r.holding ? w->now : 0;
                }
            } else if (q.threat) {
                CoopDownedThreat t = q.th;
                t.player_number = (uint8_t)(q.from + 1);
                WCHECK(w, i, coop_downed_roster_threat_set(&p->roster, &t, w->now) == coop_downed_threat_valid(&t, me));
            } else {
                CoopDownedStatus s = q.st;
                s.player_number = (uint8_t)(q.from + 1);
                WCHECK(w, i, coop_downed_roster_set(&p->roster, &s, w->now) == coop_downed_status_valid(&s, me));
            }
        }
        /* hostile members: a status or a revive from anyone, with any numbers */
        if (w->hostile && p->connected && rnd32() % 3 == 0) {
            w->n_.hostile_msgs++;
            CoopDownedStatus s = {(uint8_t)(rnd32() % 4 ? 1 + rnd32() % 10 : rnd32()), (uint8_t)(rnd32() % 5), (uint16_t)(rnd32() % 3000), (uint8_t)(rnd32() % 11), (uint8_t)rnd32()};
            const CoopDownedRoster before = p->roster;
            const int ok = coop_downed_roster_set(&p->roster, &s, w->now);
            WCHECK(w, i, ok == (coop_downed_status_valid(&s, me) && s.player_number >= 1 && s.player_number <= 8));
            if (!ok) WCHECK(w, i, roster_same(&before, &p->roster));
            CoopDownedRevive r = {(uint8_t)(rnd32() % 4 ? 1 + rnd32() % 9 : rnd32()), (uint8_t)(rnd32() % 10), (int)(rnd32() % 3)};
            if (coop_downed_revive_valid(&r, me) && r.target == me) {
                coop_downed_hold(&p->m, r.player_number, r.holding, w->now);   /* a hold from a member is a hold: whether he may revive is decided by his place */
                p->hold_at[r.player_number] = r.holding ? w->now : 0;
            }
        }
        /* connection blips */
        if (w->random) {
            if (p->connected && rnd32() % 2500 == 0) {
                p->connected = 0, p->off_until = w->now + 500000 + (uint64_t)(rnd32() % 5500) * 1000;
                w->n_.blips++;
            } else if (!p->connected && w->now >= p->off_until) {
                p->connected = 1;
                coop_downed_roster_clear(&p->roster);
                coop_downed_tell_again(&p->m);
                p->told_again = 1;
                for (int j = 0; j < w->n; j++)
                    if (j != i) coop_downed_tell_again(&w->p[j].m), w->p[j].told_again = 1;
            }
        }
        /* the game: movement, scenes, hits, healing, the pit, death and the continue */
        if (w->random) {
            memcpy(p->prev, p->pos, sizeof p->pos);
            p->pos[0] += (float)((int)(rnd32() % 5) - 2) * 0.25f, p->pos[2] += (float)((int)(rnd32() % 5) - 2) * 0.25f;
            if (p->pos[0] > 4) p->pos[0] = 4;
            if (p->pos[0] < -4) p->pos[0] = -4;
            if (p->pos[2] > 4) p->pos[2] = 4;
            if (p->pos[2] < -4) p->pos[2] = -4;
            if (rnd32() % 100 == 0) p->pos[1] = p->pos[1] == 0 ? 3.0f : 0.0f;
            if (rnd32() % 1500 == 0) snprintf(p->scene, sizeof p->scene, "spot01"), p->scene_until = w->now + S + (uint64_t)(rnd32() % 2000) * 1000;
            if (p->scene_until && w->now >= p->scene_until) snprintf(p->scene, sizeof p->scene, "spot00"), p->scene_until = 0;
            if (!p->in_door && rnd32() % 1200 == 0) p->in_door = 1, p->door_until = w->now + S + (uint64_t)(rnd32() % 7000) * 1000;
            if (p->in_door && w->now >= p->door_until) p->in_door = 0;
            if (rnd32() % 300 == 0) p->foe = !p->foe;   /* an enemy comes near this Link, or goes */
            if (p->has_life && p->life > 0) {
                if (rnd32() % 1000 < 5 + (unsigned)w->hostile) world_hit(w, i, 1 + (int)(rnd32() % 8));
                if (coop_downed_now(&p->m) == UP && p->life > 0 && rnd32() % 1000 < 3) p->life = p->life + 2 > p->max_life ? p->max_life : p->life + 2;
                if (rnd32() % 4000 == 0) p->life = 0, p->dead_since = w->now;   /* a pit: the game's own death, whatever the guard says */
            }
            if (p->has_life && p->life <= 0 && w->now >= p->dead_since + 150000) {
                p->has_life = 0, p->dead_until = w->now + S + (uint64_t)(rnd32() % 3000) * 1000;
            } else if (!p->has_life && w->now >= p->dead_until) {
                p->has_life = 1, p->life = rnd32() % 4 ? 12 : p->max_life;
                if (p->life > p->max_life) p->life = p->max_life;
            }
        }
        /* the team as this game sees it */
        CoopDownedTeammate team[WP + 1];
        size_t team_n = 0;
        for (int j = 0; j < w->n; j++) {
            if (j == i) continue;
            Wp *o = &w->p[j];
            CoopDownedTeammate t;
            memset(&t, 0, sizeof t);
            t.number = (uint8_t)(j + 1);
            t.state = (uint8_t)coop_downed_roster_state_of(&p->roster, t.number);
            t.enemy_near = coop_downed_roster_enemy_near(&p->roster, t.number, w->now);   /* what its last message said, if it is fresh */
            t.in_game = o->has_life && o->connected && !o->in_door;
            t.loading = o->has_life && o->connected && o->in_door;
            memcpy(t.scene, o->scene, sizeof t.scene);
            t.has_position = 1;
            memcpy(t.position, o->prev, sizeof t.position);
            if (w->hostile && rnd32() % 25 == 0) {
                switch (rnd32() % 5) {
                case 0: t.position[0] = nanf(""); break;
                case 1: t.position[2] = INFINITY; break;
                case 2: t.has_position = 0; break;
                case 3: t.state = (uint8_t)(3 + rnd32() % 250); break;
                default: memset(t.scene, 'z', sizeof t.scene); break;
                }
            }
            team[team_n++] = t;
        }
        if (w->hostile && rnd32() % 50 == 0) {   /* a member that is us, or none */
            team[team_n] = mate(rnd32() % 2 ? me : 0);
            team_n++;
        }
        /* the oracle's view of this frame: who is standing, and who may revive */
        const uint64_t step = p->last_us == 0 || w->now <= p->last_us || !p->has_life ? 0 : (w->now - p->last_us < 250000 ? w->now - p->last_us : 250000);
        p->last_us = w->now;
        CoopDownedInput probe;
        memset(&probe, 0, sizeof probe);
        probe.self = me;
        memcpy(probe.scene, p->scene, sizeof probe.scene);
        memcpy(probe.position, p->pos, sizeof probe.position);
        int valid_any = 0, someone = 0;
        uint8_t valid_set[NUM] = {0};
        for (size_t k = 0; k < team_n; k++) {
            const uint8_t num = team[k].number;
            if (num >= 1 && num <= 8 && num != me && team[k].state == UP && (team[k].in_game || team[k].loading)) someone = 1;
            if (num >= 1 && num <= 8 && p->hold_at[num] != 0 && w->now <= p->hold_at[num] + 700000 && team_may_revive(&team[k], &probe)) valid_set[num] = 1, valid_any = 1;
        }
        /* the frame */
        const CoopDownedState before = coop_downed_now(&p->m);
        CoopDownedMoved heard = COOP_DOWNED_MOVED_NONE;   /* what the game says of the move it was asked for, when it says it */
        if (p->move_pending && w->now >= p->move_due) heard = p->move_result;
        else if (w->random && rnd32() % 400 == 0) heard = rnd32() % 2 ? COOP_DOWNED_MOVED_DONE : COOP_DOWNED_MOVED_FAILED;   /* and a stray answer for no move */
        CoopDownedInput in;
        memset(&in, 0, sizeof in);
        in.now_us = w->now, in.rules = w->rules, in.self = me, in.connected = p->connected, in.guard_live = 1;
        in.lethal = coop_downed_life_guard_take_lethal(&p->guard);
        in.has_life = p->has_life, in.life = p->life, in.has_max_life = 1, in.max_life = p->max_life;
        memcpy(in.scene, p->scene, sizeof in.scene);
        memcpy(in.position, p->pos, sizeof in.position);
        in.team = team, in.team_n = team_n, in.button = p->button, in.enemy_near_us = p->foe, in.moved = heard;
        CoopDownedOutput out;
        coop_downed_frame(&p->m, &in, &out);
        coop_downed_life_guard_set(&p->guard, out.guard);
        if (out.has_write_life) {
            p->life = out.write_life;
            if (p->life == 0) p->dead_since = w->now;
        }
        const CoopDownedState after = out.state;
        const uint64_t bleed = coop_downed_bleed_us(&w->rules), hold = coop_downed_revive_us(&w->rules);
        /* invariants */
        /* K3, in the fixture's own words: up with the rules in force and no lethal hit, a Link at no life is dying; a Link gone, or a life that has
           been 0 for COOP_DOWNED_DYING_US since it began to be read, ends it */
        int expect_died = 0;
        if (before == UP && !(in.lethal && p->connected)) {
            if (!(w->rules.on && p->connected)) p->dying = 0;
            else if (p->dying != 0 && (!in.has_life || (in.life <= 0 && w->now >= p->dying + COOP_DOWNED_DYING_US))) expect_died = 1;
            else if (in.has_life && in.life <= 0) p->dying = p->dying ? p->dying : w->now;
            else if (in.has_life) p->dying = 0;
        }
        if (before == UP) {
            WCHECK(w, i, after == (in.lethal && p->connected ? DOWNED : expect_died ? ST_OUT : UP));   /* a lethal hit downs, in a room; a Link that died saying so is out; nothing else changes it */
            if (after == DOWNED) {
                WCHECK(w, i, out.has_event && out.event == COOP_DOWNED_EVENT_WENT_DOWN);
                WCHECK(w, i, out.left_us == bleed);
                p->held_c = p->unheld = p->alone_c = 0, p->prev_left = UINT64_MAX;
                w->n_.downs++;
            } else if (after == ST_OUT) {
                WCHECK(w, i, out.has_event && out.event == COOP_DOWNED_EVENT_DIED && !out.has_write_life && out.by == 0);
                WCHECK(w, i, !in.has_life || in.life <= 0);
                w->n_.died++;
            } else {
                WCHECK(w, i, !out.has_event);
            }
            if (after != UP) p->dying = 0;
        } else if (before == DOWNED) {
            const int died = out.has_event && out.event == COOP_DOWNED_EVENT_DIED;
            if (!died) {
                p->alone_c = someone || !p->connected ? 0 : p->alone_c + step;
                if (valid_any) p->held_c += step;
                else p->held_c = 0, p->unheld += step;
            }
            if (after == DOWNED) {
                WCHECK(w, i, !out.has_event);
                WCHECK(w, i, p->held_c < hold && p->unheld < bleed && p->alone_c < COOP_DOWNED_WIPE_GRACE_US);   /* nothing ends it early */
                WCHECK(w, i, out.left_us == bleed - p->unheld);                                                   /* the clock is the time not held */
                WCHECK(w, i, out.left_us <= p->prev_left);                                                         /* never backwards, never again */
                WCHECK(w, i, p->life == COOP_DOWNED_LIFE);
                WCHECK(w, i, out.guard == SHIELD);
                WCHECK(w, i, out.reviver == 0 || valid_set[out.reviver]);
                WCHECK(w, i, (out.reviver == 0) == !valid_any);                                                    /* the ring is filled by someone who may */
                WCHECK(w, i, out.progress == (float)p->held_c / (float)hold);
                p->prev_left = out.left_us;
            } else if (after == UP) {
                WCHECK(w, i, out.has_event && out.event == COOP_DOWNED_EVENT_REVIVED);   /* up again only by a revive */
                WCHECK(w, i, p->held_c >= hold);                                          /* held for the whole time, by one ring */
                WCHECK(w, i, out.by >= 1 && out.by <= 8 && valid_set[out.by]);            /* by a teammate who is up, here and beside */
                WCHECK(w, i, p->life == (w->rules.revive_life < p->max_life ? w->rules.revive_life : p->max_life));
                p->mercy_until = w->now + COOP_DOWNED_MERCY_US;
                w->n_.revives++;
            } else if (after == ST_SPEC) {
                WCHECK(w, i, w->rules.spectate && out.has_event && out.event == COOP_DOWNED_EVENT_BLED_OUT);   /* bled out, with the room's leave to watch */
                WCHECK(w, i, p->unheld >= bleed && !valid_any && p->alone_c < COOP_DOWNED_WIPE_GRACE_US && p->life == COOP_DOWNED_LIFE);
                int standing = 0, listed = out.watching == 0;
                for (size_t k = 0; k < team_n; k++) {
                    standing |= team_may_watch(&team[k], &in);
                    listed |= team[k].number == out.watching && team_may_watch(&team[k], &in);
                }
                WCHECK(w, i, out.by == out.watching && listed && (out.watching == 0) == !standing);
                p->watch_prev = out.watching, p->quiet_c = p->alone_c = 0, p->move_state = p->move_pending = 0;   /* a state entered starts its counts over */
                w->n_.spec++;
            } else {
                WCHECK(w, i, out.has_event && out.by == 0);
                if (out.event == COOP_DOWNED_EVENT_BLED_OUT) {
                    WCHECK(w, i, p->unheld >= bleed && !valid_any && p->life == 0 && !w->rules.spectate);
                    w->n_.bled++;
                } else if (out.event == COOP_DOWNED_EVENT_WIPED) {
                    WCHECK(w, i, p->alone_c >= COOP_DOWNED_WIPE_GRACE_US && !someone && p->life == 0);
                    w->n_.wiped++;
                } else if (out.event == COOP_DOWNED_EVENT_DIED) {
                    WCHECK(w, i, p->life <= 0 && p->has_life);
                    w->n_.died++;
                } else {
                    WCHECK(w, i, 0);
                }
            }
        } else if (before == ST_SPEC) {
            /* spectating, in the fixture's own words: the game's death ends it; nobody standing for three seconds ends it; else he watches a
               teammate who is up in a map, and when no enemy has been near the players around him for three seconds he is moved and comes back */
            const int took = in.has_life && in.life <= 0;
            if (!took) p->alone_c = someone || !p->connected ? 0 : p->alone_c + step;
            const int press = in.button && !p->button_prev;
            if (took) {
                WCHECK(w, i, after == ST_OUT && out.has_event && out.event == COOP_DOWNED_EVENT_DIED && !out.has_write_life && out.by == 0);
                w->n_.died++;
            } else if (p->alone_c >= COOP_DOWNED_WIPE_GRACE_US) {
                WCHECK(w, i, after == ST_OUT && out.has_event && out.event == COOP_DOWNED_EVENT_WIPED && out.has_write_life && out.write_life == 0 && out.by == 0 && !someone);
                w->n_.wiped++;
            } else if (after == ST_SPEC) {
                WCHECK(w, i, !out.has_event && out.by == 0 && p->life == COOP_DOWNED_LIFE && out.guard == SHIELD);
                int standing = 0, listed = out.watching == 0, current = 0, lowest = 0, next_up = 0;
                for (size_t k = 0; k < team_n; k++) {
                    if (!team_may_watch(&team[k], &in)) continue;
                    const int num = team[k].number;
                    standing = 1;
                    listed |= num == out.watching;
                    current |= num == p->watch_prev;
                    if (!lowest || num < lowest) lowest = num;
                    if (num > p->watch_prev && (!next_up || num < next_up)) next_up = num;
                }
                WCHECK(w, i, listed && (out.watching == 0) == !standing);   /* nobody only when nobody is standing in a map */
                if (current) WCHECK(w, i, out.watching == (press ? (next_up ? next_up : lowest) : p->watch_prev));   /* he stays on the one watched until a press */
                p->watch_prev = out.watching;
                p->quiet_c = p->connected && quiet_fx(team, team_n, me, out.watching) ? p->quiet_c + step : 0;
                WCHECK(w, i, !(p->move_state != 0 && heard == COOP_DOWNED_MOVED_DONE));   /* a move that is done brings him back */
                if (out.move_beside) {
                    WCHECK(w, i, p->move_state == 0 && p->quiet_c >= COOP_DOWNED_QUIET_US && out.move_beside == out.watching && !out.move_entrance);
                    p->move_state = 1, p->move_to = out.move_beside, p->move_asked = w->now;
                } else if (p->move_state != 0 && (heard == COOP_DOWNED_MOVED_FAILED || w->now >= p->move_asked + COOP_DOWNED_RESPAWN_WAIT_US)) {
                    if (p->move_state == 1) {
                        WCHECK(w, i, out.move_entrance);   /* the move beside failed or never answered: the entrance */
                        p->move_state = 2, p->move_asked = w->now;
                    } else {
                        WCHECK(w, i, in.enemy_near_us && !out.move_entrance);   /* neither took him and an enemy is near: he keeps watching, and it is tried again */
                        p->move_state = 0, p->quiet_c = 0;
                    }
                } else {
                    WCHECK(w, i, !out.move_entrance);
                }
                if (out.move_beside || out.move_entrance) {   /* the game answers: at once and well in a scripted world, as it happens to in a random one */
                    const int r = w->random ? (int)(rnd32() % 100) : 0;
                    p->move_pending = 1, p->move_due = w->now + (w->random ? 1 + rnd32() % 8 : 1) * FRAME;
                    p->move_result = r < 65 ? COOP_DOWNED_MOVED_DONE : r < 93 ? COOP_DOWNED_MOVED_FAILED : COOP_DOWNED_MOVED_NONE;
                }
            } else {
                WCHECK(w, i, after == UP && out.has_event && out.event == COOP_DOWNED_EVENT_RESPAWNED && p->move_state != 0);
                WCHECK(w, i, heard == COOP_DOWNED_MOVED_DONE ||
                                 (p->move_state == 2 && (heard == COOP_DOWNED_MOVED_FAILED || w->now >= p->move_asked + COOP_DOWNED_RESPAWN_WAIT_US) && !in.enemy_near_us));
                WCHECK(w, i, out.by == p->move_to && out.by >= 1 && out.by <= 8 && !out.move_beside && !out.move_entrance);
                WCHECK(w, i, out.has_write_life && p->life == (p->max_life < COOP_DOWNED_RESPAWN_LIFE ? p->max_life : COOP_DOWNED_RESPAWN_LIFE));
                p->mercy_until = w->now + COOP_DOWNED_MERCY_US;
                w->n_.respawns++;
            }
            if (after != ST_SPEC) p->move_state = p->move_pending = 0;
        } else if (after == UP) {
            WCHECK(w, i, out.has_event && out.event == COOP_DOWNED_EVENT_BACK && p->life > 0);
            w->n_.back++;
        } else {
            WCHECK(w, i, after == ST_OUT && !out.has_event);
        }
        if (p->move_pending && w->now >= p->move_due && heard == p->move_result && before == after) p->move_pending = 0;   /* the answer is heard once */
        p->button_prev = in.button;
        if (after == ST_SPEC) WCHECK(w, i, out.guard == SHIELD && out.watching <= 8 && out.watching != me);
        if (after == UP) WCHECK(w, i, out.guard == (w->now < p->mercy_until ? SHIELD : (w->rules.on && p->connected && someone) ? LAST : OFF));
        if (after == ST_OUT) WCHECK(w, i, out.guard == OFF);
        if (after != ST_SPEC) WCHECK(w, i, out.watching == 0 && !out.watch_here && !out.move_beside && !out.move_entrance);
        if (before != after) memset(p->hold_at, 0, sizeof p->hold_at);   /* a change of state forgets the holds, as the machine does */
        /* what is told */
        if (!p->connected) {
            WCHECK(w, i, !out.has_send);   /* nothing to a room we are not in */
            p->has_last = 0, p->told_again = 1;
        } else {
            const uint8_t known_state = p->has_last ? p->last_sent.state : (uint8_t)UP;
            const uint8_t known_reviver = p->has_last ? p->last_sent.reviver : 0;
            if (out.has_send) {
                WCHECK(w, i, coop_downed_status_valid(&out.send, me));
                WCHECK(w, i, out.send.player_number == 0 && out.send.state == after);
                if (after == DOWNED)   /* what it says is what the screen has: the time left rounded up, who revives, how far the ring is */
                    WCHECK(w, i, out.send.left_tenths == (out.left_us + 99999) / 100000 && out.send.reviver == out.reviver &&
                                     out.send.progress == (out.reviver ? (uint8_t)(out.progress * 255.0f) : 0));
                else WCHECK(w, i, out.send.left_tenths == 0 && out.send.reviver == 0 && out.send.progress == 0);
                WCHECK(w, i, !(known_state == UP && out.send.state == UP));   /* up is no news, to someone who thinks he is up */
                if (p->has_last && status_eq(&p->last_sent, &out.send)) WCHECK(w, i, p->told_again);   /* the same twice only when asked to */
                p->last_sent = out.send, p->has_last = 1, p->told_again = 0;
                w->n_.status++;
                for (int j = 0; j < w->n; j++)
                    if (j != i) world_send(w, i, j, &out.send, NULL, NULL);
            } else {
                WCHECK(w, i, after == known_state && (after != DOWNED || out.reviver == known_reviver));   /* every change is told in its frame */
            }
            /* what our game says of the enemies near it: only while it is up in a room */
            CoopDownedThreatOut to;
            coop_downed_threat_frame(&p->teller, w->now, p->connected && w->rules.on && after == UP && p->has_life, p->foe, &to);
            if (to.has_send) {
                WCHECK(w, i, coop_downed_threat_valid(&to.send, me) && to.send.player_number == 0 && to.send.enemy_near == (p->foe != 0) && p->connected && after == UP);
                w->n_.threats++;
                for (int j = 0; j < w->n; j++)
                    if (j != i) world_send(w, i, j, NULL, NULL, &to.send);
            }
        }
        /* the reviver */
        CoopDownedFallen fallen[WP];
        size_t fallen_n = 0;
        for (int j = 0; j < w->n; j++) {
            CoopDownedEntry e;
            if (j == i || !coop_downed_roster_downed(&p->roster, (uint8_t)(j + 1), &e)) continue;
            Wp *o = &w->p[j];
            memset(&fallen[fallen_n], 0, sizeof fallen[fallen_n]);
            fallen[fallen_n].number = (uint8_t)(j + 1);
            memcpy(fallen[fallen_n].scene, o->scene, sizeof o->scene);
            memcpy(fallen[fallen_n].position, o->prev, sizeof o->prev);
            fallen_n++;
        }
        if (w->random && w->now >= p->button_until) {
            p->button = rnd32() % 100 < 70;
            p->button_until = w->now + 500000 + (uint64_t)(rnd32() % 7000) * 1000;
        }
        const int able = p->connected && w->rules.on && after == UP && p->has_life;
        CoopDownedReviverOut ro;
        coop_downed_reviver_frame(&p->rev, w->now, able, p->button, p->pos, p->scene, me, fallen, fallen_n, &ro);
        WCHECK(w, i, coop_downed_reviver_takes_button(&p->rev) == (ro.target != 0));
        if (ro.target) {
            int listed = 0;
            for (size_t k = 0; k < fallen_n; k++) listed |= fallen[k].number == ro.target;
            WCHECK(w, i, listed && able && ro.target != me);
        }
        if (ro.holding) WCHECK(w, i, p->button && able && ro.target != 0);
        if (ro.has_send) {
            WCHECK(w, i, coop_downed_revive_valid(&ro.send, me) && ro.send.player_number == 0);
            if (ro.send.holding) {
                int listed = 0;
                for (size_t k = 0; k < fallen_n; k++) listed |= fallen[k].number == ro.send.target;
                WCHECK(w, i, listed && p->button && able);
                if (p->rev_holding) WCHECK(w, i, p->rev_target == ro.send.target && w->now >= p->rev_last_send + COOP_DOWNED_HOLD_SEND_US);   /* a hold that goes on is said every 200 ms; another target is let go of first */
                p->rev_target = ro.send.target, p->rev_holding = 1, p->rev_last_send = w->now;
            } else {
                WCHECK(w, i, p->rev_holding && p->rev_target == ro.send.target);   /* a let-go says what was held, once */
                p->rev_holding = 0;
            }
            w->n_.holds++;
            if (p->connected) world_send(w, i, ro.send.target - 1, NULL, &ro.send, NULL);
        } else if (p->rev_holding) {
            WCHECK(w, i, ro.holding && ro.target == p->rev_target);
            WCHECK(w, i, w->now < p->rev_last_send + COOP_DOWNED_HOLD_SEND_US);   /* a hold that goes on is said every 200 ms */
        }
        WCHECK(w, i, p->rev_holding == ro.holding);
    }
}

static void world_run(World *w, uint64_t us) {
    for (const uint64_t until = w->now + us; w->now < until;) world_frame(w);
}
static void world_at(World *w, int i, float x, float y, float z) {
    Wp *p = &w->p[i];
    p->pos[0] = p->prev[0] = x, p->pos[1] = p->prev[1] = y, p->pos[2] = p->prev[2] = z;
}
static CoopDownedState world_state(const World *w, int i) { return coop_downed_now(&w->p[i].m); }

/* the same two games, scripted: a hit, a revive, a bleed-out */
static void pair(void) {
    current_case = "pair";
    rng_state = 0x1234567;
    World w;
    world_init(&w, 2, 80000, 0, 0, 0);
    world_at(&w, 0, 0, 0, 0);
    world_at(&w, 1, 1.5f, 0, 0);
    world_run(&w, 2 * S);
    CHECK(world_state(&w, 0) == UP && world_state(&w, 1) == UP);
    CHECK(w.n_.status == 0);   /* two players who are up say nothing */
    CHECK(coop_downed_life_guard_get(&w.p[0].guard) == LAST && coop_downed_life_guard_get(&w.p[1].guard) == LAST);

    /* a hit that would kill: down, told, and seen by the other after the link's delay */
    world_hit(&w, 0, 20);
    CHECK(w.p[0].life == COOP_DOWNED_LIFE);
    world_frame(&w);
    CHECK(world_state(&w, 0) == DOWNED);
    CHECK(coop_downed_roster_state_of(&w.p[1].roster, 1) == UP);   /* not yet: the link takes 80 ms */
    world_run(&w, 150000);
    CHECK(coop_downed_roster_state_of(&w.p[1].roster, 1) == DOWNED);
    CHECK(coop_downed_reviver_takes_button(&w.p[1].rev));   /* A is B's, and next to B */
    CHECK(!w.p[1].rev.holding);
    /* a hit on a downed player takes nothing */
    world_hit(&w, 0, 8);
    CHECK(w.p[0].life == COOP_DOWNED_LIFE);

    /* B holds A: three seconds and a link's delay */
    w.p[1].button = 1;
    const uint64_t pressed = w.now;
    world_run(&w, 2 * S);
    CHECK(world_state(&w, 0) == DOWNED);
    CoopDownedEntry e;
    CHECK(coop_downed_roster_downed(&w.p[1].roster, 1, &e));
    CHECK(e.status.reviver == 2 && e.status.progress > 100);   /* B sees the ring fill, from A's own status */
    while (world_state(&w, 0) == DOWNED && w.now < pressed + 8 * S) world_frame(&w);
    CHECK(world_state(&w, 0) == UP);
    CHECK(w.now >= pressed + 3 * S && w.now <= pressed + 3 * S + 400000);
    CHECK(w.p[0].life == 12);
    w.p[1].button = 0;
    world_run(&w, 300000);
    CHECK(coop_downed_roster_state_of(&w.p[1].roster, 1) == UP);
    CHECK(!coop_downed_reviver_takes_button(&w.p[1].rev));
    /* shielded for two seconds, then the last stand again */
    CHECK(coop_downed_life_guard_get(&w.p[0].guard) == SHIELD);
    world_hit(&w, 0, 20);
    CHECK(w.p[0].life == 12);
    world_run(&w, 2 * S);
    CHECK(coop_downed_life_guard_get(&w.p[0].guard) == LAST);

    /* nobody comes: it bleeds out in 45 seconds, and the other sees it out after the link's delay */
    world_hit(&w, 0, 20);
    world_frame(&w);
    CHECK(world_state(&w, 0) == DOWNED);
    const uint64_t down_at = w.now;
    world_at(&w, 1, 20, 0, 0);   /* B is far */
    w.p[1].button = 1;
    while (world_state(&w, 0) == DOWNED && w.now < down_at + 60 * S) world_frame(&w);
    CHECK(world_state(&w, 0) == ST_OUT);
    CHECK(w.now >= down_at + 45 * S && w.now <= down_at + 45 * S + 2 * FRAME);
    CHECK(w.p[0].life == 0);
    world_run(&w, 200000);
    CHECK(coop_downed_roster_state_of(&w.p[1].roster, 1) == ST_OUT);
    CHECK(w.n_.revives == 1 && w.n_.bled == 1);
    CHECK(!w.fail);

    /* B, alone and up, is hit: A is out, nobody could revive B, so the guard is off and the game's death runs */
    CHECK(coop_downed_life_guard_get(&w.p[1].guard) == OFF);
    world_hit(&w, 1, 20);
    world_frame(&w);
    CHECK(w.p[1].life == 0 && world_state(&w, 1) == UP);
    CHECK(!w.fail);
}

/* K3 between two games: the last one standing dies; once its Link is gone it says out, and the one who was bleeding out is wiped three
   seconds after it hears so (before, it was left to bleed on, believing a teammate was still up) */
static void dying_pair(void) {
    current_case = "dying-pair";
    rng_state = 0x5eed5eed;
    World w;
    world_init(&w, 2, 60000, 0, 0, 0);
    w.rules = rules_on(120, 30, 12);
    world_at(&w, 0, 0, 0, 0);
    world_at(&w, 1, 30, 0, 0);   /* B is far: nobody revives A */
    world_run(&w, S);
    world_hit(&w, 0, 20);
    world_run(&w, 300000);
    CHECK(world_state(&w, 0) == DOWNED);
    CHECK(coop_downed_life_guard_get(&w.p[1].guard) == OFF);   /* B alone and up: nobody could revive B, the game's own death */
    world_hit(&w, 1, 20);
    CHECK(w.p[1].life == 0);
    world_run(&w, 2 * S);
    CHECK(world_state(&w, 1) == UP);   /* a fairy in a bottle may save B: nothing is told yet */
    CHECK(coop_downed_roster_state_of(&w.p[0].roster, 2) == UP);
    w.p[1].has_life = 0;   /* the game over screen: no Link */
    world_run(&w, 200000);
    CHECK(world_state(&w, 1) == ST_OUT);
    CHECK(coop_downed_roster_state_of(&w.p[0].roster, 2) == ST_OUT);
    CHECK(world_state(&w, 0) == DOWNED);
    const uint64_t told = w.now;
    while (world_state(&w, 0) == DOWNED && w.now < told + 10 * S) world_frame(&w);
    CHECK(world_state(&w, 0) == ST_OUT);
    CHECK(w.now >= told + 2 * S && w.now <= told + 3 * S + 100000);
    CHECK(w.n_.wiped == 1 && w.n_.died == 1);
    CHECK(!w.fail);
}

/* two games, spectating: A bleeds out far from B and watches B; B is in a fight, so A waits; the fight ends and three seconds later A is
   moved beside B and is up; and a fight B told of and then went silent about is no hold once its word is six seconds old */
static void pair_spectate(void) {
    current_case = "pair-spectate";
    rng_state = 0x8badf00d;
    World w;
    world_init(&w, 2, 80000, 0, 0, 0);
    w.rules = rules_spec(10, 30, 12);
    world_at(&w, 0, 0, 0, 0);
    world_at(&w, 1, 20, 0, 0);   /* B is far: nobody revives A */
    w.p[1].foe = 1;              /* and B is in a fight */
    world_run(&w, S);
    world_hit(&w, 0, 20);
    world_run(&w, 300000);
    CHECK(world_state(&w, 0) == DOWNED);
    const uint64_t down_at = w.now;
    while (world_state(&w, 0) == DOWNED && w.now < down_at + 15 * S) world_frame(&w);
    CHECK(world_state(&w, 0) == ST_SPEC);
    CHECK(w.now >= down_at + 9 * S && w.now <= down_at + 10 * S);
    CHECK(w.p[0].life == COOP_DOWNED_LIFE);
    world_run(&w, 200000);
    CHECK(coop_downed_roster_state_of(&w.p[1].roster, 1) == ST_SPEC);   /* B knows A is watching */
    world_run(&w, 15 * S);
    CHECK(world_state(&w, 0) == ST_SPEC && w.n_.respawns == 0);   /* the fight goes on: A waits */
    CHECK(coop_downed_roster_enemy_near(&w.p[0].roster, 2, w.now));
    w.p[1].foe = 0;
    const uint64_t quiet_at = w.now;
    while (world_state(&w, 0) == ST_SPEC && w.now < quiet_at + 10 * S) world_frame(&w);
    CHECK(world_state(&w, 0) == UP);
    CHECK(w.now >= quiet_at + 3 * S && w.now <= quiet_at + 3 * S + 600000);   /* three quiet seconds, and the link's delay */
    CHECK(w.p[0].life == 12 && w.n_.respawns == 1);
    world_run(&w, 300000);
    CHECK(coop_downed_roster_state_of(&w.p[1].roster, 1) == UP);

    /* the second time B fights again and then its messages stop coming: after six seconds what it said is unknown, and A comes back */
    world_run(&w, 3 * S);
    w.p[1].foe = 1;
    world_run(&w, 2 * S);
    CHECK(coop_downed_roster_enemy_near(&w.p[0].roster, 2, w.now));
    world_hit(&w, 0, 20);
    CHECK(w.p[0].life == COOP_DOWNED_LIFE);
    const uint64_t hit_at = w.now;
    while (world_state(&w, 0) != ST_SPEC && w.now < hit_at + 15 * S) world_frame(&w);
    CHECK(world_state(&w, 0) == ST_SPEC);
    const uint64_t silent_at = w.now;
    w.loss = 100;
    w.p[1].foe = 0;
    world_run(&w, 6 * S + 500000);
    CHECK(world_state(&w, 0) == ST_SPEC);   /* what B said last is under six seconds old, plus three quiet seconds after it is not */
    while (world_state(&w, 0) == ST_SPEC && w.now < silent_at + 14 * S) world_frame(&w);
    CHECK(world_state(&w, 0) == UP);
    CHECK(w.n_.respawns == 2 && !w.fail);
}

/* three games: two hands on one ring are one ring, and the wipe is when the last one standing is down */
static void trio(void) {
    current_case = "trio";
    rng_state = 0x7654321;
    World w;
    world_init(&w, 3, 60000, 0, 0, 0);
    world_at(&w, 0, 0, 0, 0);
    world_at(&w, 1, 1, 0, 0);
    world_at(&w, 2, -1, 0, 0);
    world_run(&w, S);
    world_hit(&w, 0, 20);
    world_run(&w, 300000);
    CHECK(world_state(&w, 0) == DOWNED);
    w.p[1].button = w.p[2].button = 1;
    const uint64_t pressed = w.now;
    while (world_state(&w, 0) == DOWNED && w.now < pressed + 8 * S) world_frame(&w);
    CHECK(world_state(&w, 0) == UP);
    CHECK(w.now >= pressed + 3 * S && w.now <= pressed + 3 * S + 300000);   /* not 1.5 s: the ring has one speed */
    w.p[1].button = w.p[2].button = 0;
    world_run(&w, 3 * S);

    /* all three go down: each is out three seconds after the last one standing went down (or bleeds out first) */
    world_hit(&w, 1, 20);
    world_hit(&w, 2, 20);
    world_run(&w, 100000);
    CHECK(world_state(&w, 1) == DOWNED && world_state(&w, 2) == DOWNED);
    world_hit(&w, 0, 20);
    const uint64_t third = w.now;
    world_run(&w, 200000);
    CHECK(world_state(&w, 0) == DOWNED);
    world_run(&w, 4 * S);
    CHECK(world_state(&w, 0) == ST_OUT && world_state(&w, 1) == ST_OUT && world_state(&w, 2) == ST_OUT);
    CHECK(w.n_.wiped == 3 && w.n_.bled == 0);
    CHECK(w.now < third + 6 * S);
    CHECK(!w.fail);
}

/* a lossy link: a long hold still revives, and the invariants hold for every message that is lost or late */
static void lossy(void) {
    current_case = "lossy";
    rng_state = 0x2468ace;
    for (int loss = 5; loss <= 35; loss += 10) {
        World w;
        world_init(&w, 2, 120000, (unsigned)loss, 0, 0);
        world_at(&w, 0, 0, 0, 0);
        world_at(&w, 1, 1, 0, 0);
        world_run(&w, S);
        world_hit(&w, 0, 20);
        world_run(&w, 2 * S);
        CHECK(world_state(&w, 0) == DOWNED);   /* nobody is holding yet: still down, and (told again if the first was lost) the other knows */
        CHECK(coop_downed_roster_state_of(&w.p[1].roster, 1) == DOWNED);
        w.p[1].button = 1;
        const uint64_t pressed = w.now;
        while (world_state(&w, 0) == DOWNED && w.now < pressed + 30 * S) world_frame(&w);
        CHECK(world_state(&w, 0) == UP);
        CHECK(w.n_.revives == 1 && w.n_.bled == 0);
        CHECK(!w.fail);
    }
}

static void random_worlds(void) {
    current_case = "random";
    struct { int downs, revives, bled, wiped, died, back, holds, status, dropped, blips, hostile_msgs, spec, respawns, threats; } total = {0};
    for (int seed = 0; seed < 48; seed++) {
        rng_state = 0x9e3779b97f4a7c15ull ^ ((uint64_t)(seed + 1) * 0x100000001b3ull);
        rnd32(), rnd32();
        World w;
        world_init(&w, 2 + seed % 2, 20000 + (rnd32() % 180) * 1000, rnd32() % 16, 1, seed % 4 == 3);
        for (int f = 0; f < 6000 && !w.fail; f++) world_frame(&w);
        total.downs += w.n_.downs, total.revives += w.n_.revives, total.bled += w.n_.bled, total.wiped += w.n_.wiped, total.died += w.n_.died;
        total.back += w.n_.back, total.holds += w.n_.holds, total.status += w.n_.status, total.dropped += w.n_.dropped, total.blips += w.n_.blips;
        total.hostile_msgs += w.n_.hostile_msgs, total.spec += w.n_.spec, total.respawns += w.n_.respawns, total.threats += w.n_.threats;
    }
    /* the property runs are no use if nothing happens in them */
    CHECK(total.downs >= 150 && total.revives >= 60 && total.bled >= 20 && total.wiped >= 5 && total.died >= 5 && total.back >= 30);
    CHECK(total.holds >= 500 && total.status >= 1000 && total.dropped >= 100 && total.blips >= 20 && total.hostile_msgs >= 1000);
    CHECK(total.spec >= 20 && total.respawns >= 10 && total.threats >= 500);
    printf("random worlds: %d downs, %d revives, %d bled out, %d wiped, %d died, %d back; %d spectated, %d respawned; %d statuses, %d holds, %d threats, %d lost, %d blips, %d hostile messages\n",
           total.downs, total.revives, total.bled, total.wiped, total.died, total.back, total.spec, total.respawns, total.status, total.holds, total.threats, total.dropped, total.blips,
           total.hostile_msgs);
}

/* a teammate loading for more than two minutes is stuck, not passing a door, and stops counting as standing (a cap of ours, not measured) */
static void loading_cap(void) {
    current_case = "loading-cap";
    const uint64_t cap = 120 * S;
    CHECK(COOP_DOWNED_LOADING_CAP_US == cap);
    for (int past = 0; past < 3; past++) {
        Game g;
        game_init(&g);
        g.rules = rules_on(240, ABSENT, ABSENT);
        g.team[0] = mate_at(2, 30, 0, 0, UP, "spot00");
        g.team[0].in_game = 0, g.team[0].loading = 1;
        g.team[0].loading_us = past == 0 ? cap - 1 : past == 1 ? cap : cap + 1;   /* just under, exactly, just over */
        g_down(&g);
        const int stands = past < 2;
        CoopDownedOutput o = g_run(&g, 3 * S + FRAME);
        CHECK((o.state == DOWNED) == stands);
        CHECK(g_saw(&g, COOP_DOWNED_EVENT_WIPED) == !stands);
    }
    /* the guard follows the same word: a stuck loader is nobody to revive us */
    Game h;
    game_init(&h);
    h.team[0] = mate_at(2, 30, 0, 0, UP, "spot00");
    h.team[0].in_game = 0, h.team[0].loading = 1, h.team[0].loading_us = cap + 1;
    CHECK(g_step(&h, 0).guard == OFF);
    h.team[0].loading_us = cap;
    CHECK(g_step(&h, 0).guard == LAST);
    /* one in a map is standing whatever its loading count says */
    h.team[0].in_game = 1;
    h.team[0].loading_us = 5 * cap;
    CHECK(g_step(&h, 0).guard == LAST);
    /* a spectator is not kept waiting by a stuck loader: nobody standing for three seconds is out */
    Game k;
    game_init(&k);
    k.team[0] = mate_at(2, 30, 0, 0, UP, "spot00");
    k.team[0].in_game = 0, k.team[0].loading = 1, k.team[0].loading_us = 200 * S;
    g_spectate(&k);
    CHECK(coop_downed_now(&k.m) == ST_OUT && g_saw(&k, COOP_DOWNED_EVENT_WIPED));
}

/* ---- the wire: kind 23 */

static void wire(void) {
    current_case = "wire";
    uint8_t b[16];
    CoopDownedMsg m;
    /* the bytes, as the document says them */
    const CoopDownedStatus down = ST(0, DOWNED, 450, 3, 200);
    CHECK(coop_downed_pack_status(b, sizeof b, &down) == 6);
    CHECK(b[0] == 1 && b[1] == 1 && b[2] == 0xC2 && b[3] == 0x01 && b[4] == 3 && b[5] == 200);
    CHECK(coop_downed_parse(b, 6, &m) && m.type == COOP_DOWNED_MSG_STATUS && status_eq(&m.status, &down));
    const CoopDownedStatus spec = ST(0, ST_SPEC, 0, 0, 0), up = ST(0, UP, 0, 0, 0), out_s = ST(0, ST_OUT, 0, 0, 0);
    const CoopDownedStatus all[] = {spec, up, out_s, ST(0, DOWNED, 2400, 8, 255), ST(0, DOWNED, 0, 0, 0), ST(0, DOWNED, 1, 1, 0)};
    for (size_t i = 0; i < sizeof all / sizeof *all; i++) {
        CHECK(coop_downed_pack_status(b, sizeof b, &all[i]) == 6);
        CHECK(coop_downed_parse(b, 6, &m) && m.type == 1 && status_eq(&m.status, &all[i]) && m.status.player_number == 0);
    }
    const CoopDownedRevive rv = {0, 5, 1};
    CHECK(coop_downed_pack_revive(b, sizeof b, &rv) == 3 && b[0] == 2 && b[1] == 5 && b[2] == 1);
    CHECK(coop_downed_parse(b, 3, &m) && m.type == COOP_DOWNED_MSG_REVIVE && m.revive.target == 5 && m.revive.holding == 1 && m.revive.player_number == 0);
    const CoopDownedRevive let_go = {0, 8, 0};
    CHECK(coop_downed_pack_revive(b, sizeof b, &let_go) == 3 && b[1] == 8 && b[2] == 0);
    CHECK(coop_downed_parse(b, 3, &m) && m.revive.holding == 0);
    const CoopDownedThreat th = {0, 1};
    CHECK(coop_downed_pack_threat(b, sizeof b, &th) == 2 && b[0] == 3 && b[1] == 1);
    CHECK(coop_downed_parse(b, 2, &m) && m.type == COOP_DOWNED_MSG_THREAT && m.threat.enemy_near == 1 && m.threat.player_number == 0);
    const CoopDownedThreat clear = {0, 0};
    CHECK(coop_downed_pack_threat(b, sizeof b, &clear) == 2 && b[1] == 0);
    /* the sender's number is never a byte: whatever the struct says (even a number no member has), nothing of it is sent */
    const uint8_t numbers[] = {1, 5, 8, 9, 99, 255};
    for (size_t i = 0; i < sizeof numbers; i++) {
        CoopDownedStatus named = down;
        named.player_number = numbers[i];
        CoopDownedRevive named_r = rv;
        named_r.player_number = numbers[i];
        CoopDownedThreat named_t = th;
        named_t.player_number = numbers[i];
        uint8_t c[8], d[8], e[8];
        CHECK(coop_downed_pack_status(b, sizeof b, &down) == 6 && coop_downed_pack_status(c, sizeof c, &named) == 6 && !memcmp(b, c, 6));
        CHECK(coop_downed_pack_revive(d, sizeof d, &rv) == 3 && coop_downed_pack_revive(e, sizeof e, &named_r) == 3 && !memcmp(d, e, 3));
        CHECK(coop_downed_pack_threat(d, sizeof d, &th) == 2 && coop_downed_pack_threat(e, sizeof e, &named_t) == 2 && !memcmp(d, e, 2));
    }
    CHECK(!coop_downed_parse(NULL, 0, &m) && m.type == 0);
    /* a message that does not fit, or is not one a receiver takes, is not written */
    CHECK(coop_downed_pack_status(b, 5, &down) == 0 && coop_downed_pack_revive(b, 2, &rv) == 0 && coop_downed_pack_threat(b, 1, &th) == 0);
    CHECK(coop_downed_pack_status(b, 0, &down) == 0);
    const CoopDownedStatus bad_s[] = {ST(0, 4, 0, 0, 0), ST(0, UP, 1, 0, 0), ST(0, DOWNED, 2401, 0, 0), ST(0, DOWNED, 10, 9, 0), ST(0, DOWNED, 10, 0, 7)};
    for (size_t i = 0; i < sizeof bad_s / sizeof *bad_s; i++) CHECK(coop_downed_pack_status(b, sizeof b, &bad_s[i]) == 0);
    const CoopDownedRevive bad_r[] = {{0, 0, 1}, {0, 9, 1}, {0, 3, 2}, {0, 3, -1}};
    for (size_t i = 0; i < sizeof bad_r / sizeof *bad_r; i++) CHECK(coop_downed_pack_revive(b, sizeof b, &bad_r[i]) == 0);
    const CoopDownedThreat bad_t[] = {{0, 2}, {0, -1}};
    for (size_t i = 0; i < sizeof bad_t / sizeof *bad_t; i++) CHECK(coop_downed_pack_threat(b, sizeof b, &bad_t[i]) == 0);
    /* a parser takes an exact length of a known type: nothing shorter, longer, empty or of another type */
    CHECK(coop_downed_pack_status(b, sizeof b, &down) == 6);
    for (size_t n = 0; n <= 8; n++) {
        uint8_t x[8] = {1, 1, 0xC2, 0x01, 3, 200, 0, 0};
        CHECK(coop_downed_parse(x, n, &m) == (n == 6));
        if (n != 6) CHECK(m.type == 0 && m.status.state == 0 && m.revive.target == 0 && m.threat.enemy_near == 0);
    }
    for (size_t n = 0; n <= 5; n++) {
        uint8_t x[8] = {2, 3, 1, 0, 0, 0, 0, 0};
        CHECK(coop_downed_parse(x, n, &m) == (n == 3));
        uint8_t y[8] = {3, 1, 0, 0, 0, 0, 0, 0};
        CHECK(coop_downed_parse(y, n, &m) == (n == 2));
    }
    /* a type that is none of the three is nothing, at any length */
    for (int type = 0; type < 256; type++) {
        if (type >= 1 && type <= 3) continue;
        uint8_t x[6] = {(uint8_t)type, 1, 0, 0, 0, 0};
        for (size_t n = 1; n <= 6; n++) CHECK(!coop_downed_parse(x, n, &m) && m.type == 0);
    }
    /* values a receiver would not take, in a message of the right length */
    const uint8_t bad_status[][6] = {{1, 4, 0, 0, 0, 0}, {1, 1, 0x62, 0x09, 0, 0}, {1, 0, 1, 0, 0, 0}, {1, 1, 10, 0, 9, 0}, {1, 1, 10, 0, 0, 5}, {1, 1, 10, 0, 255, 0}};
    for (size_t i = 0; i < sizeof bad_status / sizeof *bad_status; i++) CHECK(!coop_downed_parse(bad_status[i], 6, &m));
    const uint8_t bad_revive[][3] = {{2, 0, 1}, {2, 9, 1}, {2, 3, 2}, {2, 3, 255}};
    for (size_t i = 0; i < sizeof bad_revive / sizeof *bad_revive; i++) CHECK(!coop_downed_parse(bad_revive[i], 3, &m));
    const uint8_t bad_threat[][2] = {{3, 2}, {3, 255}};
    for (size_t i = 0; i < sizeof bad_threat / sizeof *bad_threat; i++) CHECK(!coop_downed_parse(bad_threat[i], 2, &m));
    /* whatever the bytes, what is taken is a canonical message of a known type and what packs again is those bytes */
    int taken = 0;
    for (int i = 0; i < 300000; i++) {
        uint8_t x[8];
        const size_t n = rnd32() % 8;
        for (size_t k = 0; k < sizeof x; k++) x[k] = (uint8_t)(rnd32() % 4 ? rnd32() % 4 : rnd32());
        if (n >= 1 && rnd32() % 2) x[0] = (uint8_t)(1 + rnd32() % 3);
        if (!coop_downed_parse(x, n, &m)) {
            CHECK(m.type == 0);
            continue;
        }
        taken++;
        uint8_t y[8];
        size_t w = 0;
        if (m.type == 1) {
            w = coop_downed_pack_status(y, sizeof y, &m.status);
            CHECK(n == 6 && coop_downed_status_valid(&m.status, 0) && m.status.player_number == 0);
        } else if (m.type == 2) {
            w = coop_downed_pack_revive(y, sizeof y, &m.revive);
            CHECK(n == 3 && coop_downed_revive_valid(&m.revive, 0) && m.revive.player_number == 0);
        } else if (m.type == 3) {
            w = coop_downed_pack_threat(y, sizeof y, &m.threat);
            CHECK(n == 2 && coop_downed_threat_valid(&m.threat, 0) && m.threat.player_number == 0);
        } else {
            CHECK(0);
        }
        CHECK(w == n && !memcmp(x, y, n));
    }
    CHECK(taken > 1000);
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*fn)(void); } cases[] = {
        {"wire", wire}, {"guard-kills", guard_kills}, {"guard-off-shielded", guard_off_shielded}, {"life-guard", life_guard}, {"guarded-write", guarded_write},
        {"threads", threads}, {"up-guard", up_guard}, {"goes-down", goes_down}, {"life-put-back", life_put_back}, {"bled-out", bled_out},
        {"out-again", out_again}, {"revive-ring", revive_ring}, {"revive-by", revive_by}, {"let-go", let_go}, {"hold-live", hold_live},
        {"who-revives", who_revives}, {"two-revivers", two_revivers}, {"wipe", wipe}, {"connection-drop", connection_drop}, {"rules-off", rules_off},
        {"game-kills", game_kills}, {"loading-stands", loading_stands}, {"loading-cap", loading_cap}, {"last-standing", last_standing}, {"spectate-rule", spectate_rule},
        {"spectate-bleed-out", spectate_bleed_out}, {"spectate-watch", spectate_watch}, {"spectate-view", spectate_view},
        {"spectate-respawn", spectate_respawn}, {"spectate-quiet", spectate_quiet}, {"spectate-moves", spectate_moves}, {"spectate-ends", spectate_ends},
        {"spectate-status", spectate_status}, {"spectate-pad", spectate_pad}, {"threat-messages", threat_messages}, {"threat-near", threat_near},
        {"threat-teller", threat_teller}, {"threat-roster", threat_roster}, {"game-hooks", game_hooks},
        {"load-time", load_time}, {"hitch", hitch},
        {"tell-again", tell_again}, {"statuses-valid", statuses_valid},
        {"roster", roster}, {"reviver-sends", reviver_sends}, {"reviver-none", reviver_none}, {"reviver-nearest", reviver_nearest}, {"pad", pad},
        {"rules", rules}, {"lowered", lowered}, {"lowering", lowering}, {"clock", clock_text}, {"messages", messages}, {"hostile", hostile},
        {"pair", pair}, {"dying-pair", dying_pair}, {"pair-spectate", pair_spectate}, {"trio", trio}, {"lossy", lossy}, {"random", random_worlds},
    };
    int ran = 0;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++)
        if (argc < 2 || !strcmp(argv[1], cases[i].name)) cases[i].fn(), ran++;
    if (!ran) {
        fprintf(stderr, "no case named %s\n", argv[1]);
        return 2;
    }
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("PASS: down but not out, the engine: guard, threads, machine, roster, reviver, pad, rules, clock text, messages, hostile numbers, two and three games, random worlds");
    return 0;
}
