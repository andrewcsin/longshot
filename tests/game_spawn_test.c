/* The actor spawner (host/game/spawn.c, with host/game/flags.c) over made-up guest memory, for tests/test_game_spawn.py:
   a GameDataMgr of its own with the gate's flags (the play clock, the save loading, the scene changes), an event
   manager, the actor manager and system, and the game's routines recorded instead of run (game_call), each answering as
   the game's would: the create puts a request in its cell, the take gives the actor made for it, the delete ends it.
   Nothing of the game: the layout and the call sequence are the ones host/game/spawn.h names (pull request #68's). */
#include "hos.h"
#include "game/flags.h"
#include "game/game.h"
#include "game/spawn.h"
#include "game/state.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

unsigned char slots[0x400000], heap[0x200000];
unsigned long guest_reads;
char hos_main_build_id[64] = GAME_SPAWN_BUILD;
void hos_log(const char *fmt, ...) { (void)fmt; }
static int64_t now_ns = 1000000000;
int64_t hos_now_ns(void) { return now_ns; }

static void *at(uint64_t a, uint64_t n) { void *p = hos_guest_range(a, n); CHECK(p); return p; }
static void w64(uint64_t a, uint64_t v) { memcpy(at(a, 8), &v, 8); }
static void w32(uint64_t a, uint32_t v) { memcpy(at(a, 4), &v, 4); }
static void w8(uint64_t a, uint8_t v) { memcpy(at(a, 1), &v, 1); }
static uint64_t r64(uint64_t a) { uint64_t v; memcpy(&v, at(a, 8), 8); return v; }
static uint32_t r32(uint64_t a) { uint32_t v; memcpy(&v, at(a, 4), 4); return v; }
static float rf(uint64_t a) { float v; memcpy(&v, at(a, 4), 4); return v; }

static uint64_t heap_next = HEAP + 0x100;
static uint64_t alloc(uint64_t n) {
    const uint64_t a = heap_next;
    heap_next += (n + 15) & ~15ull;
    CHECK(heap_next < HEAP + 0x1e0000);
    memset(at(a, n), 0, n);
    return a;
}
static int sys_refuse, sys_allocs;
uint64_t hos_sys_alloc(uint64_t size, uint64_t align) {
    (void)align;
    sys_allocs++;
    return sys_refuse ? 0 : alloc(size);
}

/* ---- the game's flags, event manager, actor manager and system ---- */
static uint64_t mgr, events, queue, clock_at, loading_at, moving_at[4];
static uint32_t clock_s = 100;
static void container(int kind, uint32_t size) {
    const uint64_t b = mgr + game_flag_layout[kind].at;
    w64(b + 16, alloc((uint64_t)game_flag_layout[kind].stride * size));
    w64(b + 24, alloc(8ull * size));
    w32(b + 36, size);
    w32(b + 8, 0);
}
static uint64_t flag(int kind, uint32_t hash) {
    const uint64_t b = mgr + game_flag_layout[kind].at, table = r64(b + 24);
    const uint32_t size = r32(b + 36), count = r32(b + 8);
    uint32_t slot = hash % size;
    while (r32(table + slot * 8ull)) slot = (slot + 1) % size;
    w32(table + slot * 8ull, hash);
    w32(table + slot * 8ull + 4, count);
    w32(b + 8, count + 1);
    return r64(b + 16) + (uint64_t)count * game_flag_layout[kind].stride + game_flag_layout[kind].value;
}
static void world(void) {
    mgr = alloc(0x1000);
    const uint64_t holder = alloc(16);
    w64(GAME_FLAGS_SLOT, holder), w64(holder, mgr);
    container(GAME_FLAG_BOOL, 16), container(GAME_FLAG_UINT, 16);
    clock_at = flag(GAME_FLAG_UINT, GAME_SPAWN_F_PLAY_CLOCK);
    loading_at = flag(GAME_FLAG_BOOL, GAME_SPAWN_F_LOADING);
    const uint32_t moving[4] = {0x9a9506e7u, 0xf8633c7fu, 0xf96989b6u, 0xe19dfdd6u};
    for (int i = 0; i < 4; i++) moving_at[i] = flag(GAME_FLAG_BOOL, moving[i]);
    w32(clock_at, clock_s);
    const uint64_t eh = alloc(16);
    events = alloc(0x100);
    w64(GAME_EVENTMGR_SLOT, eh), w64(eh, events);
    w64(GAME_SPAWN_ACTOR_MGR, alloc(0x100));
    const uint64_t sys = alloc(0x500);
    queue = alloc(0x40);
    w64(GAME_SPAWN_ACTOR_SYS, sys), w64(sys + 0x458, queue);
}

/* an actor the game makes: its number, state and file name */
static uint32_t next_id = 500;
static uint64_t actor_new(const char *name) {
    const uint64_t a = alloc(0x400), t = alloc(64);
    memcpy(at(t, strlen(name) + 1), name, strlen(name) + 1);
    w32(a + 0x18, next_id++), w32(a + 0x2c, 3), w64(a + 0x260, t);
    return a;
}

/* ---- the game's routines, recorded: what each was called with, in order ---- */
enum { CREATE, TAKE, DROP, FIND, FREE_, DELETE_REQ, DELETE_ACTOR, SET_MTX, NFN };
static const uint64_t fn_addr[NFN] = {GAME_SPAWN_CREATE_FN, GAME_SPAWN_TAKE_FN, GAME_SPAWN_DROP_FN, GAME_SPAWN_QUEUE_FIND_FN,
                                      GAME_SPAWN_REQUEST_FREE_FN, GAME_SPAWN_REQUEST_DELETE_FN, GAME_SPAWN_ACTOR_DELETE_FN,
                                      GAME_SPAWN_SET_MTX_FN};
static int missing = -1;   /* (a routine this "build" lacks) */
int game_has(uint64_t fn) {
    for (int i = 0; i < NFN; i++)
        if (fn == fn_addr[i]) return i != missing;
    return 0;
}
typedef struct { int fn; uint64_t x[8], sp, stack[3]; Ctx *c; } Called;
static Called calls[64];
static int ncalls;
static Ctx ctx;
static int create_takes = 1, find_pending = 1;
static uint64_t last_request, made_for_request;
static int by_letter(const void *a, const void *b) { return *(const char *)a - *(const char *)b; }
static void order_any(const char *want) {   /* the same calls in any order (one slot's after another's) */
    char got[65], w[65];
    for (int i = 0; i < ncalls; i++) got[i] = "CTDFRXAM"[calls[i].fn];
    got[ncalls] = 0;
    snprintf(w, sizeof w, "%s", want);
    qsort(got, strlen(got), 1, by_letter), qsort(w, strlen(w), 1, by_letter);
    if (strcmp(got, w)) fprintf(stderr, "calls: got %s, want %s (any order)\n", got, w);
    CHECK(!strcmp(got, w));
}
static void order(const char *want) {   /* the calls since the last look, by letter: C T D F R X A M */
    char got[65];
    for (int i = 0; i < ncalls; i++) got[i] = "CTDFRXAM"[calls[i].fn];
    got[ncalls] = 0;
    if (strcmp(got, want)) fprintf(stderr, "calls: got %s, want %s\n", got, want);
    CHECK(!strcmp(got, want));
}
int game_call(Ctx *c, uint64_t fn, uint64_t sp, int nargs, const uint64_t *args, uint64_t *ret) {
    int k = 0;
    while (k < NFN && fn_addr[k] != fn) k++;
    CHECK(k < NFN && c == &ctx && ncalls < 64);
    Called *e = &calls[ncalls++];
    memset(e, 0, sizeof *e);
    e->fn = k, e->sp = sp, e->c = c;
    for (int i = 0; i < nargs; i++) e->x[i] = args[i];
    for (int i = 0; i < 3; i++) e->stack[i] = r64(sp + 8u * (unsigned)i);
    uint64_t r = 0;
    switch (k) {
    case CREATE:
        CHECK(nargs == 8);
        if (create_takes) {
            last_request = alloc(0x30);
            w64(e->x[3], last_request);
        }
        r = (uint64_t)create_takes;
        break;
    case TAKE: CHECK(nargs == 3); r = made_for_request; w32(made_for_request + 0x2c, 4); break;   /* (in the map) */
    case DROP: CHECK(nargs == 1); break;
    case FIND: CHECK(nargs == 2); r = (uint64_t)find_pending; break;
    case FREE_: case DELETE_REQ: CHECK(nargs == 2); break;
    case DELETE_ACTOR: CHECK(nargs == 2); w32(e->x[0] + 0x2c, 0); break;   /* (deleted: its state no longer 3 or 4) */
    case SET_MTX: CHECK(nargs == 3); break;
    }
    if (ret) *ret = r;
    return 1;
}

/* ---- Link's updates, with the gate's inputs ---- */
static void tick(void) {   /* a second of play: the clock counts one, and Link is updated */
    now_ns += 1000000000;
    w32(clock_at, ++clock_s);
}
static void update(void) {
    ncalls = 0;
    game_spawn_link_update(&ctx);
}
static void active(void) {   /* the gate open: a save played, the clock seen ticking */
    game_spawn_play(1);
    update();
    tick();
    update();
}

static const float pos[3] = {1.5f, 2.0f, -3.0f};
static const float rot[9] = {0, 0, 1, 0, 1, 0, -1, 0, 0};   /* (yaw 90: forward +x) */

static void features_case(void) {
    CHECK(game_spawn_features() == GAME_SPAWN_ON);
    for (int i = 0; i < NFN; i++) {
        missing = i;
        CHECK(game_spawn_features() == 0);
    }
    missing = -1;
    hos_main_build_id[0] = '0';
    CHECK(game_spawn_features() == 0 && game_spawn_ask("Obj_Pot", pos, rot) == 0);
    hos_main_build_id[0] = 'e';
    CHECK(game_spawn_ask("bad name", pos, rot) == 0 && game_spawn_ask("", pos, rot) == 0);
    char long_name[80];
    memset(long_name, 'A', 64), long_name[64] = 0;
    CHECK(game_spawn_ask(long_name, pos, rot) == 0);
    const float nan_pos[3] = {NAN, 0, 0};
    CHECK(game_spawn_ask("Obj_Pot", nan_pos, rot) == 0);
    CHECK(game_spawn_busy() == 0);
    puts("PASS: spawn: offered only on build e0f3ccfa with every routine of #68 in the image; a name of letters, digits "
         "and _ (1 to 63) and a finite place only");
}

static void gate_case(void) {
    GameSpawnGateIn in = {1, 0, 0, 1, 100, 0};
    CHECK(game_spawn_gate(&in) == GAME_SPAWN_ACTIVE);
    in.event = 1;
    CHECK(game_spawn_gate(&in) == GAME_SPAWN_HELD);
    in.event = -1;
    CHECK(game_spawn_gate(&in) == GAME_SPAWN_HELD);   /* (no event manager to ask: nothing known, nothing done) */
    in.event = 0, in.clock_age_ms = GAME_SPAWN_CLOCK_MS;
    CHECK(game_spawn_gate(&in) == GAME_SPAWN_HELD);   /* (the clock stood: a menu, a pause) */
    in.clock_age_ms = 0, in.played = 0;
    CHECK(game_spawn_gate(&in) == GAME_SPAWN_CLOSED);
    in.played = 1, in.loading = 1;
    CHECK(game_spawn_gate(&in) == GAME_SPAWN_CLOSED);
    in.loading = 0, in.moving = 4;
    CHECK(game_spawn_gate(&in) == GAME_SPAWN_CLOSED);
    in.moving = 0, in.clock_seen = 0;
    CHECK(game_spawn_gate(&in) == GAME_SPAWN_CLOSED);
    puts("PASS: spawn: the gate is #68's: closed without a save played, while one loads, in a scene change or before the "
         "clock ticks; held while it stands or an event plays (or none can be asked); active otherwise");
}

/* nothing in use: Link's update reads no guest memory and calls nothing */
static void idle_case(void) {
    guest_reads = 0;
    for (int i = 0; i < 5; i++) update();
    CHECK(!ncalls && !guest_reads && !sys_allocs);
    puts("PASS: spawn: with nothing asked, Link's update reads nothing and calls nothing (parity gate 5)");
}

/* the create, the take, the placement and the delete, with #68's arguments */
static void sequence_case(void) {
    const int s = game_spawn_ask("Obj_Pot_Middle", pos, rot);
    CHECK(s >= 1 && game_spawn_busy() == 1 && game_spawn_poll(s, NULL) == GAME_SPAWN_WAITING);
    game_spawn_play(1);
    update();   /* (the clock read for the first time: not seen ticking, closed: nothing asked) */
    order("");
    CHECK(sys_allocs == 0);
    tick();
    update();
    order("C");   /* (asked, then followed in the same update: the request still at 0) */
    CHECK(sys_allocs == 1);
    const Called *k = &calls[0];
    const uint64_t b = k->x[1];   /* (the slot's cells: x1 is B_NAME) */
    CHECK(k->x[0] == r64(GAME_SPAWN_ACTOR_MGR) && k->x[2] == b + 0x20 && k->x[3] == b + 0x08 && k->x[4] == 1 &&
          !k->x[5] && !k->x[6] && !k->x[7]);
    CHECK(k->stack[0] == 0 && k->stack[1] == b + 0x10 && k->stack[2] == 0);
    CHECK(k->sp == ((ctx.x[31] - 0x100) & ~0xfull) && k->sp < ctx.x[31]);
    CHECK(r64(b) == b + 0xd0 && !strcmp((const char *)at(b + 0xd0, 15), "Obj_Pot_Middle"));
    const uint64_t place = b + 0x20;
    CHECK(rf(place) == 1.5f && rf(place + 4) == 2.0f && rf(place + 8) == -3.0f);
    for (int i = 0; i < 9; i++) CHECK(rf(place + 0x0c + 4u * (unsigned)i) == rot[i]);
    CHECK(rf(place + 0x30) == 1 && rf(place + 0x34) == 1 && rf(place + 0x38) == 1);
    CHECK(r64(place + 0x40) == GAME_SPAWN_EMPTY_TEXT && *(uint8_t *)at(place + 0x98, 1) == 1);
    CHECK(r64(b + 0x08) == last_request);
    const uint64_t request = last_request;
    update();   /* (not made yet: nothing called) */
    order("");
    CHECK(game_spawn_poll(s, NULL) == GAME_SPAWN_WAITING);
    /* made: taken (request, 1, 0), its cell cleared, then placed once with the 3x4 by rows and its own copies */
    const uint64_t a = actor_new("Obj_Pot_Middle");
    made_for_request = a;
    w32(request, 0x10003);   /* (the state in the low 16 bits) */
    update();
    order("TM");
    CHECK(calls[0].x[0] == request && calls[0].x[1] == 1 && calls[0].x[2] == 0 && r64(b + 0x08) == 0);
    CHECK(calls[1].x[0] == a && calls[1].x[2] == 0);
    const uint64_t m = calls[1].x[1];
    const float want[12] = {0, 0, 1, 1.5f, 0, 1, 0, 2.0f, -1, 0, 0, -3.0f};
    for (int i = 0; i < 12; i++) CHECK(rf(m + 4u * (unsigned)i) == want[i]);
    for (int i = 0; i < 3; i++) CHECK(rf(a + 0x31c + 4u * (unsigned)i) == pos[i] && rf(a + 0x2ec + 4u * (unsigned)i) == pos[i]);
    for (int i = 0; i < 9; i++) CHECK(rf(a + 0x328 + 4u * (unsigned)i) == rot[i] && rf(a + 0x2f8 + 4u * (unsigned)i) == rot[i]);
    GameSpawnInfo info;
    CHECK(game_spawn_poll(s, &info) == GAME_SPAWN_MADE && info.actor == a && info.actor_id == r32(a + 0x18));
    update();   /* (made and alive: nothing more, never placed again) */
    order("");
    /* removed: the generic delete (actor, 0), once */
    game_spawn_remove(s);
    update();
    order("A");
    CHECK(calls[0].x[0] == a && calls[0].x[1] == 0);
    CHECK(game_spawn_poll(s, &info) == GAME_SPAWN_ENDED && info.why == GAME_SPAWN_WHY_REMOVED);
    update();
    order("");
    game_spawn_release(s);
    CHECK(game_spawn_poll(s, NULL) == GAME_SPAWN_NONE && game_spawn_busy() == 0);
    /* (a slot's cells are not asked with again for GAME_SPAWN_AGAIN_MS: the next ask takes another slot) */
    const int s2 = game_spawn_ask("Obj_Pot_Middle", pos, rot);
    CHECK(s2 >= 1 && s2 != s);
    game_spawn_remove(s2);
    update();   /* (never asked of the game: ended without a call) */
    order("");
    CHECK(game_spawn_poll(s2, &info) == GAME_SPAWN_ENDED && info.why == GAME_SPAWN_WHY_CANCELLED);
    game_spawn_release(s2);
    now_ns += (int64_t)GAME_SPAWN_AGAIN_MS * 1000000;
    puts("PASS: spawn: #68's create (the manager, the name cell, the placement, the request cell, 1, 0, 0, 0; on the stack 0, "
         "the outcome, 0), its take (request, 1, 0) once made, the placement (3x4 by rows, then the actor's copies) once, "
         "the delete (actor, 0) when removed; nothing more while it waits or stays");
}

/* a request cancelled before it is made: found pending and freed, or not found and its actor deleted */
static void cancel_case(void) {
    for (int pending = 1; pending >= 0; pending--) {
        find_pending = pending;
        const int s = game_spawn_ask("Enemy_Octorok", pos, rot);
        tick();
        update();
        order("C");
        const uint64_t b = calls[0].x[1], request = last_request;
        game_spawn_remove(s);
        update();
        order(pending ? "FR" : "FX");
        CHECK(calls[0].x[0] == queue && calls[0].x[1] == b + 0xc0);
        CHECK(r64(b + 0xc0) == GAME_SPAWN_MATCH_VTBL && r64(b + 0xc8) == b + 0x08);
        CHECK(calls[1].x[0] == request && calls[1].x[1] == 1 && r64(b + 0x08) == 0);
        GameSpawnInfo info;
        CHECK(game_spawn_poll(s, &info) == GAME_SPAWN_ENDED && info.why == GAME_SPAWN_WHY_CANCELLED);
        game_spawn_release(s);
    }
    find_pending = 1;
    /* the game gave it up (state 4): dropped; it failed (5, 6): cancelled; not made in 20 s: cancelled */
    const struct { uint32_t state; const char *calls; GameSpawnWhy why; } ends[] = {
        {4, "D", GAME_SPAWN_WHY_GIVEN_UP}, {5, "FR", GAME_SPAWN_WHY_FAILED}, {6, "FR", GAME_SPAWN_WHY_FAILED}};
    for (int i = 0; i < 3; i++) {
        const int s = game_spawn_ask("Enemy_Octorok", pos, rot);
        tick();
        update();
        order("C");
        w32(last_request, ends[i].state);
        const uint64_t request = last_request;
        update();
        order(ends[i].calls);
        CHECK(calls[0].x[0] == (ends[i].state == 4 ? request : queue));
        GameSpawnInfo info;
        CHECK(game_spawn_poll(s, &info) == GAME_SPAWN_ENDED && info.why == ends[i].why);
        game_spawn_release(s);
    }
    const int s = game_spawn_ask("Enemy_Octorok", pos, rot);
    tick();
    update();
    order("C");
    for (int i = 0; i < 19; i++) {   /* (the clock ticks on: active, nothing made) */
        tick();
        update();
        order("");
    }
    tick();
    update();
    order("FR");
    GameSpawnInfo info;
    CHECK(game_spawn_poll(s, &info) == GAME_SPAWN_ENDED && info.why == GAME_SPAWN_WHY_TIMEOUT);
    game_spawn_release(s);
    /* refused at the ask (its answer's bit 0): nothing to cancel */
    create_takes = 0;
    const int r = game_spawn_ask("Enemy_Octorok", pos, rot);
    tick();
    update();
    order("C");
    CHECK(game_spawn_poll(r, &info) == GAME_SPAWN_ENDED && info.why == GAME_SPAWN_WHY_REFUSED);
    game_spawn_release(r);
    create_takes = 1;
    puts("PASS: spawn: a pending request cancelled as #68 does (the queue's find with {0x84c795e0, the cell}, then the free, "
         "else the request's delete (request, 1)); given up dropped; failed or not made in 20 s cancelled; refused ended");
}

/* the gate: held makes nothing happen, closed removes what exists, the game's own removal is never deleted again */
static void gate_effects_case(void) {
    GameSpawnInfo info;
    int s = game_spawn_ask("Obj_Pot", pos, rot);
    tick();
    update();
    order("C");
    const uint64_t a = actor_new("Obj_Pot");
    made_for_request = a;
    w32(last_request, 3);
    update();
    order("TM");
    /* an event plays: nothing asked, taken or removed */
    w64(events + 104, 0x1234);
    const int s2 = game_spawn_ask("Obj_Pot", pos, rot);
    game_spawn_remove(s);
    tick();
    update();
    order("");
    CHECK(game_spawn_poll(s, NULL) == GAME_SPAWN_MADE && game_spawn_poll(s2, NULL) == GAME_SPAWN_WAITING);
    w64(events + 104, 0);
    /* the clock stands 2.5 s (a pause): held too */
    now_ns += (int64_t)GAME_SPAWN_CLOCK_MS * 1000000;
    update();
    order("");
    /* it ticks again: the removal made, the waiting one asked */
    tick();
    update();
    order_any("AC");
    CHECK(game_spawn_poll(s, &info) == GAME_SPAWN_ENDED && info.why == GAME_SPAWN_WHY_REMOVED);
    game_spawn_release(s);
    /* a scene change: the asked one cancelled and a made one deleted, at once (#68's remove_all), and nothing after */
    s = game_spawn_ask("Obj_Pot", pos, rot);
    tick();
    update();   /* (s2 followed: nothing; s asked) */
    order("C");
    const uint64_t a3 = actor_new("Obj_Pot");
    made_for_request = a3;
    w32(last_request, 3);
    update();
    order("TM");   /* (s made; s2 still pending) */
    w8(moving_at[2], 1);
    update();
    order_any("FRA");
    CHECK(game_spawn_poll(s2, &info) == GAME_SPAWN_ENDED && info.why == GAME_SPAWN_WHY_CLOSED);
    CHECK(game_spawn_poll(s, &info) == GAME_SPAWN_ENDED && info.why == GAME_SPAWN_WHY_CLOSED);
    game_spawn_release(s), game_spawn_release(s2);
    const int s3 = game_spawn_ask("Obj_Pot", pos, rot);   /* (asked while closed: waits, never asked of the game) */
    tick();
    update();
    order("");
    w8(moving_at[2], 0);
    /* the save loading, and no save played (the caller's say), close it too; the clock jumping (another save) closes it
       until it ticks again */
    w8(loading_at, 1);
    tick();
    update();
    order("");
    w8(loading_at, 0);
    game_spawn_play(0);
    tick();
    update();
    order("");
    game_spawn_play(1);
    clock_s += 1000, w32(clock_at, clock_s);
    update();
    order("");
    CHECK(game_spawn_poll(s3, NULL) == GAME_SPAWN_WAITING);
    tick();
    update();
    order("C");
    /* made, then removed by the game (its map went, or killed): found gone, never deleted by this file */
    made_for_request = actor_new("Obj_Pot");
    w32(last_request, 3);
    update();
    order("TM");
    w32(made_for_request + 0x2c, 0);
    update();
    order("");
    CHECK(game_spawn_poll(s3, &info) == GAME_SPAWN_ENDED && info.why == GAME_SPAWN_WHY_GONE);
    game_spawn_release(s3);
    /* another actor in its memory (its number another): gone too, not deleted */
    const int s4 = game_spawn_ask("Obj_Pot", pos, rot);
    tick();
    update();
    made_for_request = actor_new("Obj_Pot");
    w32(last_request, 3);
    update();
    order("TM");
    w32(made_for_request + 0x18, 9999);
    game_spawn_remove(s4);
    update();
    order("");
    CHECK(game_spawn_poll(s4, &info) == GAME_SPAWN_ENDED && info.why == GAME_SPAWN_WHY_GONE);
    game_spawn_release(s4);
    /* a request older than 20 s that was never asked (held all along) ends without a call */
    w64(events + 104, 1);
    const int s5 = game_spawn_ask("Obj_Pot", pos, rot);
    now_ns += (int64_t)GAME_SPAWN_ASK_MS * 1000000;
    update();
    order("");
    CHECK(game_spawn_poll(s5, &info) == GAME_SPAWN_ENDED && info.why == GAME_SPAWN_WHY_TIMEOUT);
    game_spawn_release(s5);
    w64(events + 104, 0);
    CHECK(game_spawn_busy() == 0);
    puts("PASS: spawn: held (an event, the clock standing) asks, takes and removes nothing; closed (a scene change, a load, "
         "no save, the clock jumping) cancels and deletes what exists at once and asks nothing; an actor the game removed, "
         "or another in its memory, is gone and never deleted again");
}

static void limits_case(void) {
    int got[GAME_SPAWN_SLOTS + 1], n = 0;
    now_ns += (int64_t)GAME_SPAWN_AGAIN_MS * 1000000;   /* (the slots released before are free again) */
    for (;;) {
        const int s = game_spawn_ask("Obj_Pot", pos, rot);
        if (!s) break;
        CHECK(n < GAME_SPAWN_SLOTS);
        got[n++] = s;
    }
    CHECK(n == GAME_SPAWN_SLOTS && game_spawn_busy() == GAME_SPAWN_SLOTS);
    for (int i = 0; i < n; i++) game_spawn_remove(got[i]);
    tick();
    update();
    for (int i = 0; i < n; i++) game_spawn_release(got[i]);
    CHECK(game_spawn_busy() == 0);
    puts("PASS: spawn: at most GAME_SPAWN_SLOTS slots at once, every user's together");
}

/* the request cells cannot be allocated: nothing is asked, every request ends NO_MEMORY */
static void memory_case(void) {
    /* (a fresh spawner is not to be had in one process: this runs first, before anything allocated) */
    sys_refuse = 1;
    const int s = game_spawn_ask("Obj_Pot", pos, rot);
    active();
    order("");
    GameSpawnInfo info;
    CHECK(game_spawn_poll(s, &info) == GAME_SPAWN_ENDED && info.why == GAME_SPAWN_WHY_NO_MEMORY);
    game_spawn_release(s);
    puts("PASS: spawn: without its cells (hos_sys_alloc refused) nothing is asked of the game");
}

int main(void) {
    ctx.x[31] = HEAP + 0x1f0000;
    world();
    features_case();
    gate_case();
    idle_case();
    if (getenv("SPAWN_MEMORY_CASE")) {
        memory_case();
        return 0;
    }
    sequence_case();
    cancel_case();
    gate_effects_case();
    limits_case();
    GameSpawnCounts n;
    game_spawn_counts(&n);
    CHECK(n.made == 5 && n.removed == 2 && n.closed == 1 && n.gone == 2);
    return 0;
}
