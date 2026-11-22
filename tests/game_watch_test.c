/* The game's moments for the script runtime (host/game/watch.c: map loads, save requests, watched flags) over guest memory
   made up here, as tests/game_state_test.c makes it: two bounded windows (the singleton slots and a heap), a GameDataMgr
   with the flags the polls read. tests/test_game_watch.py builds it with a hos.h of its own and runs it. Nothing is taken
   from a dump: the flags are named by the hashes the host's source gives (state.h), the others by made-up hashes. */
#include "hos.h"
#include "game/flags.h"
#include "game/player.h"
#include "game/state.h"
#include "game/watch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

unsigned char slots[0x100000], heap[0x100000];
int marks, mkw;
int64_t now = 1000000000LL;
int hos_movie_playing(void) { return 0; }

static void *at(uint64_t a, uint64_t n) { void *p = hos_guest_range(a, n); CHECK(p); return p; }
static void w64(uint64_t a, uint64_t v) { memcpy(at(a, 8), &v, 8); }
static void w32(uint64_t a, uint32_t v) { memcpy(at(a, 4), &v, 4); }
static void w8(uint64_t a, uint8_t v) { memcpy(at(a, 1), &v, 1); }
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

/* the made-up game: the map and the load flag state.c reads, Link's actor (his update makes the mode play), and four
   number flags of made-up hashes, one of each kind game.flags reads */
#define H_SWITCH 0x1111u
#define H_COUNT 0x2222u
#define H_ENUM 0x3333u
#define H_UINT 0x4444u
#define H_NONE 0x5555u
static uint64_t mgr, holder, map_value, loading, actor, f_switch, f_count, f_enum, f_uint;
static uint64_t map_texts[4];

static void make_game(void) {
    mgr = alloc(0x1000), holder = alloc(16);
    for (int k = 0; k < GAME_FLAG_KINDS; k++) container(mgr, k, 16);
    map_value = flag(mgr, GAME_FLAG_TEXT, GAME_FLAG_CURRENT_BANC);
    static const char *const maps[] = {"KokiriForest_Child", "LostWood_Child", "HyruleField_Child", ""};
    for (int i = 0; i < 4; i++) {
        map_texts[i] = alloc(64);
        memcpy(at(map_texts[i], strlen(maps[i]) + 1), maps[i], strlen(maps[i]) + 1);
    }
    w64(map_value, map_texts[0]);
    loading = flag(mgr, GAME_FLAG_BOOL, GAME_FLAG_LOADING_BANC);
    w8(loading, 0);
    f_switch = flag(mgr, GAME_FLAG_BOOL, H_SWITCH), f_count = flag(mgr, GAME_FLAG_INT, H_COUNT);
    f_enum = flag(mgr, GAME_FLAG_ENUM, H_ENUM), f_uint = flag(mgr, GAME_FLAG_UINT, H_UINT);
    w8(f_switch, 0), w32(f_count, 10), w32(f_enum, 2), w32(f_uint, 7);
    actor = alloc(0x400);
    w64(actor, GAME_PLAYER_VTABLE);
}

/* what the sinks were told, as text: "loading <from>;" and "loaded <map> <from>;" ("-" for "") */
static char told[1024];
static void on_loading(void *user, const char *from) {
    (void)user;
    snprintf(told + strlen(told), sizeof told - strlen(told), "loading %s;", from[0] ? from : "-");
}
static void on_loaded(void *user, const char *map, const char *from) {
    (void)user;
    snprintf(told + strlen(told), sizeof told - strlen(told), "loaded %s %s;", map, from[0] ? from : "-");
}
static const GameMapSink sink = {on_loading, on_loaded};
static const char *poll(void) {
    told[0] = 0;
    game_watch_maps_poll(&sink, NULL);
    return told;
}
static void play(void) { game_player_seen(actor); }   /* (Link updated now: the mode is play, not the title) */

static void off_case(void) {
    CHECK(!game_watch_maps_on() && !game_watch_saves_on() && !game_watch_flags_count());
    CHECK(!strcmp(poll(), ""));   /* (off: nothing read, nothing told, before the game's flags too) */
    game_watch_note_save();
    game_watch_saves(1);
    CHECK(game_watch_saves_take() == 0);   /* (a request while off was not counted) */
    game_watch_saves(0);
    int64_t v = 0;
    CHECK(game_watch_flag_value(H_COUNT, &v) == -1);   /* (no GameDataMgr yet: not known) */
    puts("PASS: off, nothing is read or counted; before the game's flags, a flag is not known (-1)");
}

static void maps_case(void) {
    game_watch_maps(1);
    CHECK(!strcmp(poll(), ""));   /* (the game's flags not made: nothing, and no baseline yet) */
    w64(GAME_FLAGS_SLOT, holder), w64(holder, mgr);
    play();
    CHECK(!strcmp(poll(), ""));   /* (the baseline: Kokiri Forest, nothing loading) */
    CHECK(!strcmp(poll(), ""));
    w8(loading, 1);
    CHECK(!strcmp(poll(), "loading KokiriForest_Child;"));
    w64(map_value, map_texts[1]);   /* (the map's name changes mid-load, as the loader's threads write it) */
    CHECK(!strcmp(poll(), ""));
    w8(loading, 0);
    CHECK(!strcmp(poll(), "loaded LostWood_Child KokiriForest_Child;"));
    CHECK(!strcmp(poll(), ""));
    w64(map_value, map_texts[2]);   /* (a change the polls saw no load for: both at once) */
    CHECK(!strcmp(poll(), "loading LostWood_Child;loaded HyruleField_Child LostWood_Child;"));
    puts("PASS: a load told at its start with the map left and at its end with the map now; a change with no load seen, both");

    now += GAME_IN_MAP_NS + 1;   /* (the title screen: Link not updated for long) */
    w8(loading, 1);
    CHECK(!strcmp(poll(), "loading -;"));   /* (from the title: no map left, whatever the flag keeps) */
    w64(map_value, map_texts[0]);
    w8(loading, 0);
    CHECK(!strcmp(poll(), "loaded KokiriForest_Child -;"));   /* (Link not updated yet: the map is the load's, all the same) */
    play();
    CHECK(!strcmp(poll(), ""));   /* (Link's first update after the load is no change) */
    w8(loading, 1);
    poll();
    w64(map_value, map_texts[3]);
    w8(loading, 0);
    CHECK(!strcmp(poll(), ""));   /* (a load that ends with no map: nothing told) */
    w64(map_value, map_texts[2]);
    CHECK(!strcmp(poll(), "loading -;loaded HyruleField_Child -;"));
    puts("PASS: from the title screen no map left; a load's end told with its map before Link updates; none with no map");

    w8(loading, 1);
    game_watch_maps(0);
    CHECK(!strcmp(poll(), ""));   /* (off) */
    game_watch_maps(1);
    CHECK(!strcmp(poll(), ""));   /* (on again mid-load: the baseline) */
    w64(map_value, map_texts[1]);
    w8(loading, 0);
    CHECK(!strcmp(poll(), "loaded LostWood_Child -;"));   /* (the load seen only at its end: from no map) */
    w64(holder, 0);
    CHECK(!strcmp(poll(), ""));   /* (GameDataMgr gone: nothing read, nothing told) */
    w64(holder, mgr);
    game_watch_maps(0);
    puts("PASS: on again in a load, its end told from no map; off, and with no GameDataMgr, nothing");
}

static void saves_case(void) {
    game_watch_saves(1);
    CHECK(game_watch_saves_on());
    game_watch_note_save(), game_watch_note_save();
    CHECK(game_watch_saves_take() == 2 && game_watch_saves_take() == 0);
    game_watch_note_save();
    game_watch_saves(0);
    game_watch_saves(1);
    CHECK(game_watch_saves_take() == 0);   /* (off drops what was counted) */
    game_watch_saves(0);
    puts("PASS: save requests counted while on, taken once each, dropped when off");
}

static char changes[512];
static void on_changed(void *user, uint32_t hash, int64_t value, int64_t previous) {
    (void)user;
    snprintf(changes + strlen(changes), sizeof changes - strlen(changes), "%x %lld %lld;", hash, (long long)value,
             (long long)previous);
}
static const char *flag_poll(void) {
    changes[0] = 0;
    game_watch_flags_poll(on_changed, NULL);
    return changes;
}

static void flags_case(void) {
    int64_t v = -9;
    CHECK(game_watch_flag_value(H_SWITCH, &v) == 1 && v == 0);
    CHECK(game_watch_flag_value(H_COUNT, &v) == 1 && v == 10);
    CHECK(game_watch_flag_value(H_ENUM, &v) == 1 && v == 2);
    CHECK(game_watch_flag_value(H_UINT, &v) == 1 && v == 7);
    CHECK(game_watch_flag_value(H_NONE, &v) == 0);
    const uint32_t set[] = {H_SWITCH, H_COUNT, H_NONE};
    game_watch_flags_set(set, 3);
    CHECK(game_watch_flags_count() == 3);
    CHECK(!strcmp(flag_poll(), ""));   /* (the first read tells nothing) */
    w32(f_count, 11), w8(f_switch, 1);
    CHECK(!strcmp(flag_poll(), "1111 1 0;2222 11 10;"));   /* (in the order set; a switch reads 0 or 1) */
    CHECK(!strcmp(flag_poll(), ""));
    w32(f_count, 12), w32(f_count, 11);
    CHECK(!strcmp(flag_poll(), ""));   /* (a change and its change back between two polls: not seen) */
    puts("PASS: watched flags read once a poll, a change told with the value before, in the order set; one not in the game never");

    const uint32_t fewer[] = {H_COUNT, H_ENUM};
    w32(f_count, 13);
    game_watch_flags_set(fewer, 2);
    CHECK(!strcmp(flag_poll(), "2222 13 11;"));   /* (kept: its last read stays; the new one's first read tells nothing) */
    w32(f_enum, 3);
    CHECK(!strcmp(flag_poll(), "3333 3 2;"));
    w8(f_switch, 0);
    game_watch_flags_set(set, 3);
    CHECK(!strcmp(flag_poll(), ""));   /* (watched again: from its next read, not from before) */
    w64(holder, 0);
    w32(f_count, 20);
    CHECK(!strcmp(flag_poll(), ""));   /* (no GameDataMgr: nothing read, the last value kept) */
    w64(holder, mgr);
    CHECK(!strcmp(flag_poll(), "2222 20 13;"));
    game_watch_flags_set(NULL, 0);
    w32(f_count, 21);
    CHECK(!game_watch_flags_count() && !strcmp(flag_poll(), ""));
    uint32_t many[GAME_WATCH_FLAGS_MAX + 8];
    for (int i = 0; i < GAME_WATCH_FLAGS_MAX + 8; i++) many[i] = 0x10000u + (uint32_t)i;
    game_watch_flags_set(many, GAME_WATCH_FLAGS_MAX + 8);
    CHECK(game_watch_flags_count() == GAME_WATCH_FLAGS_MAX);
    game_watch_flags_set(NULL, 0);
    puts("PASS: a new set keeps what stays, starts what is new from its next read; no GameDataMgr keeps the last value; at most the limit");
}

int main(void) {
    make_game();
    off_case();
    maps_case();
    saves_case();
    flags_case();
    return 0;
}
