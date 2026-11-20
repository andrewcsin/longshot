/* The game-state and player services (host/game/state.c, player.c) over guest memory made up here: two bounded windows
   (the singleton slots and a heap; every address outside them reads as unmapped), a GameDataMgr with the flags the
   services read, EventMgr, and Link's actor with his components. tests/test_game_state.py builds it with a hos.h of its
   own (the clock, the game's kind and the guest windows) and runs it. Nothing is taken from a dump: the flags are named by
   the hashes the host's source gives, the offsets are the ones state.h and player.h declare. */
#include "hos.h"
#include "game/flags.h"
#include "game/player.h"
#include "game/state.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

unsigned char slots[0x100000], heap[0x100000];
int marks, mkw;
int64_t now = 1000000000LL;
static int movie;
int hos_movie_playing(void) { return movie; }

static void *at(uint64_t a, uint64_t n) { void *p = hos_guest_range(a, n); CHECK(p); return p; }
static void w64(uint64_t a, uint64_t v) { memcpy(at(a, 8), &v, 8); }
static void w32(uint64_t a, uint32_t v) { memcpy(at(a, 4), &v, 4); }
static void w8(uint64_t a, uint8_t v) { memcpy(at(a, 1), &v, 1); }
static void wf(uint64_t a, float v) { memcpy(at(a, 4), &v, 4); }
static uint64_t r64(uint64_t a) { uint64_t v; memcpy(&v, at(a, 8), 8); return v; }
static uint32_t r32(uint64_t a) { uint32_t v; memcpy(&v, at(a, 4), 4); return v; }
static uint64_t heap_next = HEAP + 0x1000;
static uint64_t alloc(uint64_t n) {
    const uint64_t a = heap_next;
    heap_next += (n + 15) & ~15ull;
    CHECK(heap_next < HEAP + sizeof heap);
    memset(at(a, n), 0, n);
    return a;
}
static uint64_t text(const char *s) {
    const uint64_t a = alloc(64);
    memcpy(at(a, strlen(s) + 1), s, strlen(s) + 1);
    return a;
}
static void container(uint64_t mgr, int kind, uint32_t size) {
    const uint64_t b = mgr + game_flag_layout[kind].at;
    w64(b + 16, alloc((uint64_t)game_flag_layout[kind].stride * size));
    w64(b + 24, alloc(8ull * size));
    w32(b + 36, size);
    w32(b + 8, 0);
}
static uint64_t flag(uint64_t mgr, int kind, uint32_t hash) {
    const uint64_t b = mgr + game_flag_layout[kind].at, table = r64(b + 24);
    const uint32_t size = r32(b + 36), count = r32(b + 8);
    CHECK(hash && count < size);
    uint32_t slot = hash % size;
    while (r32(table + slot * 8ull)) slot = (slot + 1) % size;
    w32(table + slot * 8ull, hash);
    w32(table + slot * 8ull + 4, count);
    w32(b + 8, count + 1);
    return r64(b + 16) + (uint64_t)count * game_flag_layout[kind].stride + game_flag_layout[kind].value;
}

/* the made-up game */
static uint64_t mgr, holder, map_value, loading, child, rot, life, max_life, rupees, events, eholder, actor, movement;

static void make_game(void) {
    mgr = alloc(0x1000), holder = alloc(16);
    for (int k = 0; k < GAME_FLAG_KINDS; k++) container(mgr, k, 16);
    map_value = flag(mgr, GAME_FLAG_TEXT, GAME_FLAG_CURRENT_BANC);
    w64(map_value, text("KokiriForest_Child"));
    loading = flag(mgr, GAME_FLAG_BOOL, GAME_FLAG_LOADING_BANC), child = flag(mgr, GAME_FLAG_BOOL, GAME_FLAG_CHILDHOOD);
    w8(loading, 0), w8(child, 1);
    rot = flag(mgr, GAME_FLAG_FLOAT, GAME_FLAG_PLAYER_ROT);
    wf(rot, -71.43f);
    life = flag(mgr, GAME_FLAG_INT, GAME_FLAG_LIFE), max_life = flag(mgr, GAME_FLAG_INT, GAME_FLAG_MAX_LIFE);
    rupees = flag(mgr, GAME_FLAG_INT, GAME_FLAG_RUPEES);
    w32(life, 10), w32(max_life, 12), w32(rupees, 99);
    events = alloc(128), eholder = alloc(16);
    w64(GAME_EVENTMGR_SLOT, eholder), w64(eholder, events), w64(events + 104, 0);
    actor = alloc(0x400);
    const uint64_t components = alloc(0x400);
    movement = alloc(64);
    w64(actor, GAME_PLAYER_VTABLE), w64(actor + GAME_PLAYER_COMPONENTS_AT, components), w64(components + 800, movement);
    w64(movement + 24, actor);
    wf(actor + GAME_PLAYER_POS_AT, -20.1f), wf(actor + GAME_PLAYER_POS_AT + 4, 0.5f), wf(actor + GAME_PLAYER_POS_AT + 8, 6.8f);
}

static GameState state(void) {
    GameState s;
    memset(&s, 0x5a, sizeof s);   /* (every field is written: no stale byte comes back) */
    game_state_read(&s);
    return s;
}

static void feature_case(void) {
    const unsigned s = game_state_features(), p = game_player_features();
    CHECK(s & GAME_STATE_MODE && s & GAME_STATE_MAP && s & GAME_STATE_AGE && s & GAME_STATE_LOADING && s & GAME_STATE_PAUSED);
    CHECK(s & GAME_STATE_EVENT && s & GAME_STATE_MOVIE);
    CHECK(s & GAME_STATE_TIME_OF_DAY);
    CHECK(p & GAME_PLAYER_PRESENT && p & GAME_PLAYER_POS && p & GAME_PLAYER_LIFE && p & GAME_PLAYER_MAX_LIFE);
    CHECK(p & GAME_PLAYER_RUPEES && p & GAME_PLAYER_FACING);
    CHECK(p & GAME_PLAYER_VEL && p & GAME_PLAYER_WALLET);
    mkw = 1;
    GameState g;
    GamePlayer pl;
    CHECK(!game_state_features() && !game_player_features());
    CHECK(!game_state_read(&g) && !g.have && g.mode == GAME_MODE_TITLE);
    CHECK(!game_player_read(&pl) && !pl.have && !pl.present);
    mkw = 0;
    puts("PASS: the features: mode, map, age, loading, paused, event, movie; Link present, pos, life, rupees, facing; "
         "time of day, velocity, wallet; nothing on another game");
}

static void title_case(void) {
    GameState s = state();
    CHECK(s.mode == GAME_MODE_TITLE && !s.have && !s.map[0]);   /* (no GameDataMgr: the first frames) */
    GamePlayer p;
    CHECK(!game_player_read(&p) && !p.present && p.have == GAME_PLAYER_PRESENT && !p.life);
    w64(GAME_FLAGS_SLOT, holder), w64(holder, mgr);
    s = state();   /* (the flags made, Link never updated: the title, the file select) */
    CHECK(s.mode == GAME_MODE_TITLE && s.have & GAME_STATE_MODE && !(s.have & (GAME_STATE_MAP | GAME_STATE_AGE)) && !s.map[0]);
    CHECK(s.have & GAME_STATE_LOADING && !s.loading && !s.paused);
    puts("PASS: the title before the game's flags and before Link's first update, with no map or age");
}

/* the world's clock (state.h GAME_WORLD_*): the holder, the world, its clock of the class with the game's method, the
   record and the seconds at +8 plus 0x20 (0x50 with the record's bit) */
static uint64_t clock_record, clock_vt, clock_world;
static void make_clock(void) {
    const uint64_t whold = alloc(16), clock = alloc(0xe00);
    clock_world = alloc(0x600), clock_vt = alloc(0x40), clock_record = alloc(0x80);
    w64(GAME_WORLD_SLOT, whold), w64(whold, clock_world), w64(clock_world + GAME_WORLD_CLOCK_AT, clock), w64(clock, clock_vt);
    w64(clock_vt + GAME_WORLD_CLOCK_SLOT, GAME_WORLD_CLOCK_TIME), w64(clock + GAME_WORLD_TIME_AT, clock_record);
    w32(clock_record + 8 + 0x20, 6 * 3600 + 30 * 60);   /* 6:30 */
    w32(clock_record + 8 + 0x50, 21 * 3600);            /* (the other half's: 21:00) */
}
static void clock_case(void) {
    GameState s = state();
    CHECK(!(s.have & GAME_STATE_TIME_OF_DAY) && s.hours == 0);   /* (no clock yet) */
    make_clock();
    s = state();
    CHECK(s.mode == GAME_MODE_PLAY && s.have & GAME_STATE_TIME_OF_DAY && fabs(s.hours - 6.5) < 1e-9);
    w8(clock_record + 9, 2);
    CHECK(fabs(state().hours - 21.0) < 1e-9);
    w32(clock_record + 8 + 0x50, (uint32_t)-3600);      /* (before midnight, taken modulo a day as the query does) */
    CHECK(fabs(state().hours - 23.0) < 1e-9);
    w32(clock_record + 8 + 0x50, 86400 + 1800);
    CHECK(fabs(state().hours - 0.5) < 1e-9);
    w64(clock_vt + GAME_WORLD_CLOCK_SLOT, 0x1234);      /* (a clock of another class: not read) */
    CHECK(!(state().have & GAME_STATE_TIME_OF_DAY));
    w64(clock_vt + GAME_WORLD_CLOCK_SLOT, GAME_WORLD_CLOCK_TIME);
    const uint64_t clock = r64(clock_world + GAME_WORLD_CLOCK_AT);
    w64(clock_world + GAME_WORLD_CLOCK_AT, 0x7000000000ull);   /* (out of the window) */
    CHECK(!(state().have & GAME_STATE_TIME_OF_DAY));
    w64(clock_world + GAME_WORLD_CLOCK_AT, clock);
    now += GAME_IN_MAP_NS;   /* (at the title: no time of day, as no map) */
    s = state();
    CHECK(s.mode == GAME_MODE_TITLE && !(s.have & GAME_STATE_TIME_OF_DAY) && s.hours == 0);
    game_player_seen(actor);
    puts("PASS: the time of day from the world's clock, either half of its record, modulo a day; another class, an "
         "unreadable clock or the title left out");
}

static void mode_case(void) {
    game_player_seen(actor);
    CHECK(game_player_seen_ns() == now);
    GameState s = state();
    CHECK(s.mode == GAME_MODE_PLAY && !strcmp(s.map, "KokiriForest_Child") && s.child == 1 && !s.paused);
    CHECK(s.have & GAME_STATE_MAP && s.have & GAME_STATE_AGE && s.have & GAME_STATE_EVENT && !s.event);
    w8(child, 0);
    CHECK(state().child == 0 && state().have & GAME_STATE_AGE);
    w8(loading, 1);
    s = state();
    CHECK(s.mode == GAME_MODE_LOADING && s.loading);
    w8(loading, 0), w64(events + 104, 0x10002000);
    s = state();
    CHECK(s.mode == GAME_MODE_MOVIE && s.event);   /* (an event plays: a cutscene, a map change's) */
    w64(events + 104, 0);
    now += GAME_PLAYER_PRESENT_NS - 1;
    CHECK(state().mode == GAME_MODE_PLAY);
    now += 1;
    s = state();
    CHECK(s.mode == GAME_MODE_PAUSED && s.paused);   /* (Link's update stopped, a map loaded: the pause menu) */
    movie = 1;
    CHECK(state().mode == GAME_MODE_MOVIE && state().movie);   /* (a movie player updating while Link is not) */
    movie = 0;
    now = game_player_seen_ns() + GAME_IN_MAP_NS - 1;
    CHECK(state().mode == GAME_MODE_PAUSED);
    now += 1;
    s = state();
    CHECK(s.mode == GAME_MODE_TITLE && !s.map[0] && !(s.have & GAME_STATE_AGE));   /* (back at the title) */
    game_player_seen(actor);
    w64(map_value, text(""));
    CHECK(state().mode == GAME_MODE_TITLE);   /* (no map's name) */
    w64(map_value, 0x7000000000ull);
    CHECK(state().mode == GAME_MODE_TITLE && !(state().have & GAME_STATE_MAP));   /* (its text out of the window) */
    w64(map_value, text("KokiriForest_Child"));
    w64(eholder, 0x7000000000ull);
    s = state();
    CHECK(s.mode == GAME_MODE_PLAY && !(s.have & GAME_STATE_EVENT));   /* (EventMgr unreadable: no event, not a guess) */
    w64(eholder, events);
    w64(GAME_EVENTMGR_SLOT, 0);
    CHECK(!(state().have & GAME_STATE_EVENT));
    w64(GAME_EVENTMGR_SLOT, eholder);
    puts("PASS: the mode: title, play, loading, movie (an event or a movie player), paused (Link stopped, within the "
         "in-map time), title again past it; unreadable fields left out");
}

static void player_case(void) {
    game_player_seen(actor);
    GamePlayer p;
    memset(&p, 0x5a, sizeof p);
    CHECK(game_player_read(&p) == 1 && p.present);
    CHECK(p.have == (GAME_PLAYER_PRESENT | GAME_PLAYER_POS | GAME_PLAYER_FACING | GAME_PLAYER_LIFE | GAME_PLAYER_MAX_LIFE |
                     GAME_PLAYER_RUPEES));   /* (no controller, no wallet flag yet) */
    CHECK(p.pos[0] == -20.1f && p.pos[1] == 0.5f && p.pos[2] == 6.8f);
    CHECK(fabs(p.facing - 108.57) < 1e-3);   /* (-71.43 on the map's rotation: + 180) */
    CHECK(p.life == 10 && p.max_life == 12 && p.rupees == 99 && !p.wallet && !p.vel[0] && !p.vel[1] && !p.vel[2]);
    {   /* his wallet (its flag, above 0) and his velocity (his controller's body, the class with the game's method) */
        const uint64_t wallet = flag(mgr, GAME_FLAG_INT, GAME_FLAG_MAX_RUPEES);
        w32(wallet, 0);
        CHECK(game_player_read(&p) && !(p.have & GAME_PLAYER_WALLET) && !p.wallet);   /* (0: not set yet) */
        w32(wallet, 200);
        CHECK(game_player_read(&p) && p.have & GAME_PLAYER_WALLET && p.wallet == 200);
        const uint64_t comps = r64(actor + GAME_PLAYER_COMPONENTS_AT), a = alloc(64), b = alloc(64), d = alloc(64),
                       cct = alloc(64), vt = alloc(0x100), body = alloc(0x100);
        w64(comps + 0x50, a), w64(a + 0x20, b), w64(b + 0x10, d), w64(d + 0x08, cct), w64(cct, vt);
        w64(vt + GAME_PLAYER_CCT_SLOT, GAME_PLAYER_CCT_METHOD), w64(cct + GAME_PLAYER_CCT_BODY_AT, body);
        wf(body + GAME_PLAYER_CCT_VELOCITY_AT, 1.5f), wf(body + GAME_PLAYER_CCT_VELOCITY_AT + 4, -9.0f);
        wf(body + GAME_PLAYER_CCT_VELOCITY_AT + 8, 0.25f);
        CHECK(game_player_read(&p) && p.have & GAME_PLAYER_VEL && p.vel[0] == 1.5f && p.vel[1] == -9.0f && p.vel[2] == 0.25f);
        wf(body + GAME_PLAYER_CCT_VELOCITY_AT + 4, NAN);
        CHECK(game_player_read(&p) && !(p.have & GAME_PLAYER_VEL) && !p.vel[0]);
        wf(body + GAME_PLAYER_CCT_VELOCITY_AT + 4, -9.0f);
        w64(vt + GAME_PLAYER_CCT_SLOT, 0x1234);   /* (a controller of another class) */
        CHECK(game_player_read(&p) && !(p.have & GAME_PLAYER_VEL));
        w64(vt + GAME_PLAYER_CCT_SLOT, GAME_PLAYER_CCT_METHOD);
        w64(comps + 0x50, 0);
        w32(wallet, 0);
    }
    wf(rot, 179.0f);
    CHECK(game_player_read(&p) && fabs(p.facing - -1.0) < 1e-3);
    wf(rot, -180.0f);
    CHECK(game_player_read(&p) && fabs(p.facing) < 1e-3);
    wf(rot, INFINITY);
    CHECK(game_player_read(&p) && !(p.have & GAME_PLAYER_FACING) && p.facing == 0);
    wf(rot, -71.43f);

    wf(actor + GAME_PLAYER_POS_AT + 4, NAN);   /* (a torn or freed actor's floats) */
    CHECK(game_player_read(&p) && p.present && !(p.have & GAME_PLAYER_POS) && !p.pos[0]);
    wf(actor + GAME_PLAYER_POS_AT + 4, 2e6f);
    CHECK(game_player_read(&p) && !(p.have & GAME_PLAYER_POS));
    wf(actor + GAME_PLAYER_POS_AT + 4, 0.5f);

    w64(actor, GAME_PLAYER_VTABLE + 8);   /* (the actor deleted and its memory another object's) */
    CHECK(!game_player_read(&p) && !p.present && !(p.have & GAME_PLAYER_POS) && p.have & GAME_PLAYER_LIFE && p.life == 10);
    w64(actor, GAME_PLAYER_VTABLE);
    w64(movement + 24, actor + 16);   /* (his movement another actor's) */
    CHECK(!game_player_read(&p));
    w64(movement + 24, actor);
    w64(actor + GAME_PLAYER_COMPONENTS_AT, 0x7000000000ull);   /* (his components out of the window) */
    CHECK(!game_player_read(&p));
    {   /* (back as make_game left him) */
        const uint64_t components = alloc(0x400);
        w64(actor + GAME_PLAYER_COMPONENTS_AT, components), w64(components + 800, movement);
    }
    CHECK(game_player_read(&p) == 1);
    game_player_seen(0x7000000000ull);   /* (an actor outside the window) */
    CHECK(!game_player_read(&p));
    game_player_seen(actor);
    now += GAME_PLAYER_PRESENT_NS;   /* (his update stopped: a menu, a load) */
    CHECK(!game_player_read(&p) && p.have & GAME_PLAYER_RUPEES && p.rupees == 99);

    float pos[3] = {1, 2, 3};
    CHECK(!game_player_pos(0, pos) && pos[0] == 1);
    CHECK(game_player_pos(actor, pos) && pos[2] == 6.8f);
    int64_t v = 7;
    CHECK(!game_player_number(0, GAME_FLAG_LIFE, &v) && v == 7);
    w64(GAME_FLAGS_SLOT, 0);
    CHECK(!game_player_read(&p) && p.have == GAME_PLAYER_PRESENT);   /* (no GameDataMgr: no flag) */
    w64(GAME_FLAGS_SLOT, holder);
    puts("PASS: Link: present while updated and his actor still his, position finite and bounded, facing turned, life "
         "and rupees from the flags in menus too; the wallet from its flag, velocity from his controller");
}

int main(void) {
    feature_case();
    make_game();
    title_case();
    mode_case();
    game_player_seen(actor);
    clock_case();
    player_case();
    CHECK(!marks);   /* (read-only: nothing written into the game) */
    return 0;
}
