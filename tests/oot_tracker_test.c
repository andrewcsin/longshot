/* The Progress tab's live read (game/oot_tracker.c) over a GameDataMgr made up here, in two windows of guest memory (the
   singleton slots, which hold the pouch manager's, and a heap; every address outside them reads as unmapped).
   tests/test_oot_tracker.py builds it with a hos.h of its own and game/flags.c. No flag name, value or layout is taken
   from a dump: the layout is game/flags.h's, the hashes are made up. */
#include "hos.h"
#include "game/game.h"
#include "game/flags.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

unsigned char slots[0x300000], heap[0x100000];

int game_track_read_from(uint64_t mgr, const GameTrackFlag *flags, int n, int32_t *values, int *at);

/* (game/oot_tools.c's, the map Link is in: here, the test's) */
static const char *test_map;
int game_current_map(char *out, size_t cap) {
    if (!test_map) return 0;
    snprintf(out, cap, "%s", test_map);
    return 1;
}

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
/* the 64-bit keys (GameDataMgr + 0xc58: the count, the records of 16 bytes, the key at +0 and the value at +12) */
static void keys(uint64_t mgr, const uint64_t *k, const uint8_t *v, uint32_t n) {
    const uint64_t r = alloc(16ull * n);
    for (uint32_t i = 0; i < n; i++) w64(r + 16ull * i, k[i]), w8(r + 16ull * i + 12, v[i]);
    w32(mgr + 0xc58, n), w64(mgr + 0xc58 + 8, r);
}

int main(void) {
    const GameTrackFlag f[] = {
        {GAME_TRACK_BOOL, 101}, {GAME_TRACK_BOOL, 102}, {GAME_TRACK_INT, 201}, {GAME_TRACK_ENUM, 301},
        {GAME_TRACK_KEY64, 0x8000000000000001ull}, {GAME_TRACK_KEY64, 0x42}, {GAME_TRACK_KEY64, 0x43},
        {GAME_TRACK_BOOL, 0x100000000ull}, {7, 5}, {GAME_TRACK_BOOL, 103},
    };
    enum { N = sizeof f / sizeof f[0] };
    int32_t v[N];
    int pos[N];
    for (int i = 0; i < N; i++) pos[i] = -1;

    /* no GameDataMgr, then no pouch manager (the title): no save loaded */
    CHECK(game_track_read(f, N, v, pos) == -1);
    const uint64_t mgr = alloc(0x1000), holder = alloc(16);
    w64(GAME_FLAGS_SLOT, holder), w64(holder, mgr);
    CHECK(game_track_read(f, N, v, pos) == -1);
    w64(0x84e98e28ull, alloc(64));

    /* a GameDataMgr whose Bools do not read as a container: refused, not read as all absent */
    CHECK(game_track_read(f, N, v, pos) == -2);
    for (int k = 0; k < GAME_FLAG_KINDS; k++) container(mgr, k, 16);
    CHECK(game_track_read(f, N, v, pos) == -2);   /* (no Bool at all: not a save's) */

    w8(flag(mgr, GAME_FLAG_BOOL, 101), 1);
    w8(flag(mgr, GAME_FLAG_BOOL, 999), 1);
    w8(flag(mgr, GAME_FLAG_BOOL, 103), 2);   /* (a Bool is its low bit) */
    w32(flag(mgr, GAME_FLAG_INT, 201), (uint32_t)-3);
    w32(flag(mgr, GAME_FLAG_ENUM, 301), 0xdeadbeefu);
    const uint64_t k[] = {0x42, 0x43, 0x8000000000000001ull};
    const uint8_t kv[] = {0, 1, 1};
    keys(mgr, k, kv, 3);
    CHECK(game_track_read(f, N, v, pos) == N);
    CHECK(v[0] == 1 && v[1] == GAME_TRACK_NONE && v[9] == 0);   /* (a Bool, one the game has none of, one at 0) */
    CHECK(v[2] == -3 && v[3] == (int32_t)0xdeadbeefu);     /* (an Int, an Enum's hash) */
    CHECK(v[4] == 1 && v[5] == 0 && v[6] == 1);            /* (keys: a top bit set, not taken, taken) */
    CHECK(pos[4] == 2 && pos[5] == 0 && pos[6] == 1);      /* (where each was found, for the next read) */
    CHECK(v[7] == GAME_TRACK_NONE && v[8] == GAME_TRACK_NONE);   /* (a hash past 32 bits, a type there is none of) */

    /* the game takes a key: its record moves; the read finds it again */
    const uint64_t k2[] = {0x41, 0x42, 0x43, 0x8000000000000001ull};
    const uint8_t kv2[] = {1, 1, 1, 1};
    keys(mgr, k2, kv2, 4);
    CHECK(game_track_read(f, N, v, pos) == N && v[5] == 1 && pos[5] == 1 && pos[4] == 3);
    w32(mgr + 0xc58, 0);   /* (no keys: each one not known) */
    CHECK(game_track_read(f, N, v, pos) == N && v[4] == GAME_TRACK_NONE && v[0] == 1);

    CHECK(game_track_read(f, 0, NULL, NULL) == 0 && game_track_read(NULL, 1, v, pos) == -1);

    /* the area Link is in: the map's to its '_'; on Hyrule Field's map, the lake or the ranch the last save named */
    char area[32];
    CHECK(!game_track_area(area, sizeof area));   /* (no map yet) */
    test_map = "KakarikoVillage_Child";
    CHECK(game_track_area(area, sizeof area) && !strcmp(area, "KakarikoVillage"));
    test_map = "HyruleField_Adult";
    CHECK(game_track_area(area, sizeof area) && !strcmp(area, "HyruleField"));   /* (no location written) */
    const char *name = "CaptionData.LocationName";
    const uint64_t text = alloc(64);
    memcpy(at(text, 10), "LakeHylia", 10);
    w64(flag(mgr, GAME_FLAG_TEXT, game_flag_hash(name, strlen(name))), text);
    CHECK(game_track_area(area, sizeof area) && !strcmp(area, "LakeHylia"));
    memcpy(at(text, 16), "KakarikoVillage", 16);   /* (a save elsewhere: the field's map is the field) */
    CHECK(game_track_area(area, sizeof area) && !strcmp(area, "HyruleField"));
    test_map = "LakeHylia_Child";   /* (a map of its own: as it is) */
    CHECK(game_track_area(area, sizeof area) && !strcmp(area, "LakeHylia"));
    puts("PASS: the Progress tab reads the game's flags live, and says when there is no save or no readable flag");
    return 0;
}
