/* The item service (host/game/items.c) over made-up guest memory, for tests/test_game_items.py: a GameDataMgr of its own
   (a Bool container with a song's flag, a Bool64bitKey container of placements), the hook sites called as the game would
   call them, and a game_call that plays OneShotAddOrRemovePouchContent and the pouch's count. Nothing of the game. */
#include "hos.h"
#include "game/flags.h"
#include "game/game.h"
#include "game/items.h"
#include "game/sites.h"
#include "game/state.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

unsigned char slots[0x400000], heap[0x100000];
int self_is_guest;
Ctx self_ctx;
static char last_log[512];
void hos_log(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(last_log, sizeof last_log, fmt, a);
    va_end(a);
}

static void put64(uint64_t a, uint64_t v) { memcpy(hos_guest_range(a, 8), &v, 8); }
static void put32(uint64_t a, uint32_t v) { memcpy(hos_guest_range(a, 4), &v, 4); }
static void put8(uint64_t a, uint8_t v) { *(uint8_t *)hos_guest_range(a, 1) = v; }
static uint32_t get32(uint64_t a) { uint32_t v; memcpy(&v, hos_guest_range(a, 4), 4); return v; }

/* ---- the hook sites' host side (host/game/sites.c's place) ---- */
static struct { const char *name; HosSiteFn fn; } site[3] = {{"items.pouchAdd", 0}, {"items.pouchAdded", 0}, {"save.load", 0}};
static int sites_set;
int hos_site_set(const char *name, HosSiteFn fn) {
    for (int i = 0; i < 3; i++)
        if (!strcmp(site[i].name, name)) return site[i].fn = fn, sites_set++, 1;
    return 0;
}

/* ---- the game: its state, its functions ---- */
static GameMode mode = GAME_MODE_PLAY;
static int event_playing;
int game_state_read(GameState *s) {
    memset(s, 0, sizeof *s);
    s->mode = mode, s->event = event_playing;
    return 1;
}
int game_state_map(uint64_t mgr, char *buf, size_t size) { (void)mgr; return snprintf(buf, size, "TestMap"), 1; }
int game_has(uint64_t fn) { return fn == GAME_ITEMS_POUCH_ADD || fn == GAME_ITEMS_ADD_OR_REMOVE || fn == GAME_ITEMS_POUCH_COUNT; }

#define NAME_AT (HEAP + 0x20000)   /* a string object: its text's address first, the text at +0x10 */
static void name_object(const char *name) {
    put64(NAME_AT, NAME_AT + 0x10);
    memcpy(hos_guest_range(NAME_AT + 0x10, strlen(name) + 1), name, strlen(name) + 1);
}
/* the pouch's add as the game runs it: the entry site, then the return site with its answer */
static void game_adds(const char *name, int count, int reason, int added) {
    Ctx c;
    memset(&c, 0, sizeof c);
    name_object(name);
    c.x[1] = NAME_AT, c.x[3] = (uint32_t)count, c.x[4] = (uint32_t)reason;
    if (site[0].fn) site[0].fn(&c);
    c.x[0] = (uint64_t)added;
    if (site[1].fn) site[1].fn(&c);
}
static int pouch_held = 4, calls;
int game_call(Ctx *c, uint64_t fn, uint64_t sp, int nargs, const uint64_t *args, uint64_t *ret) {
    (void)c, (void)sp, (void)nargs;
    calls++;
    if (fn == GAME_ITEMS_ADD_OR_REMOVE) {
        const uint64_t ev = args[0];
        const char *name = (const char *)hos_guest_range(ev + 0x80, 1);
        uint64_t reason;
        memcpy(&reason, hos_guest_range(ev + 0x68, 8), 8);
        CHECK(reason == 0x83f0a6d8ULL);   /* (the reason's text: the game's "Script") */
        if (!strcmp(name, "Item_Nope")) return put32(ev + 0x18, 0xc0000000u), 1;
        const int delta = (int)get32(ev + 0x70);
        if (delta < 0) {   /* (a remove: the action takes what Link has, down to none; no add is seen) */
            pouch_held = pouch_held + delta < 0 ? 0 : pouch_held + delta;
            return put32(ev + 0x18, 0x80000000u), 1;
        }
        game_adds(name, delta, GAME_ITEM_SCRIPT, 1);
        put32(ev + 0x18, 0x80000000u);
        return 1;
    }
    if (fn == GAME_ITEMS_POUCH_COUNT) return *ret = (uint64_t)pouch_held, 1;
    return 0;
}

/* the game's own Bool setter (host/game/flag_set.c's place): queued for the game's next update, which writes the live byte
   and the save's copy (save_copy_of: the save's byte of that flag, as the game keeps it apart) */
static struct { uint64_t mgr; uint32_t hash; int value; } setter_queue[8];
static int nsetter;
static uint8_t save_copy[64];
static uint32_t save_copy_hash[64];
int game_flag_set_bool_queued(uint64_t mgr, uint32_t hash, int value) {
    if (!mgr || nsetter == 8) return 0;
    setter_queue[nsetter].mgr = mgr, setter_queue[nsetter].hash = hash, setter_queue[nsetter].value = value, nsetter++;
    return 1;
}
static int save_copy_of(uint32_t hash) {
    for (int i = 0; i < 64; i++)
        if (save_copy_hash[i] == hash) return save_copy[i];
    return 0;
}
static void game_update(void) {   /* (applies the queued sets: the live byte through flags.c, the save's copy here) */
    for (int i = 0; i < nsetter; i++) {
        CHECK(game_flag_set_bool(setter_queue[i].mgr, setter_queue[i].hash, setter_queue[i].value));
        int k = 0;
        while (k < 63 && save_copy_hash[k] && save_copy_hash[k] != setter_queue[i].hash) k++;
        save_copy_hash[k] = setter_queue[i].hash, save_copy[k] = (uint8_t)setter_queue[i].value;
    }
    nsetter = 0;
}

/* ---- GameDataMgr: a Bool container (flags.c's layout) and the Bool64bitKey container ---- */
#define MGR (HEAP + 0x1000)
#define BOOL_ENTRIES (HEAP + 0x4000)
#define BOOL_TABLE (HEAP + 0x6000)
#define BOOL_SIZE 64u
#define B64 (HEAP + 0x8000)
static uint32_t nbools;
static uint64_t bool_flag(const char *name) {
    const uint32_t h = game_flag_hash(name, strlen(name));
    uint32_t slot = h % BOOL_SIZE;
    while (get32(BOOL_TABLE + slot * 8ULL)) slot = (slot + 1) % BOOL_SIZE;
    put32(BOOL_TABLE + slot * 8ULL, h), put32(BOOL_TABLE + slot * 8ULL + 4, nbools);
    const uint64_t e = BOOL_ENTRIES + nbools++ * 0x18ULL;
    put32(MGR + 0x008 + 8, nbools);
    return e + 0x16;   /* (the value's byte) */
}
/* an Int container (flags.c's layout: at +0xc8, entries of 0x28 with the value at +0x1c), for the dungeons' key counts */
#define INT_ENTRIES (HEAP + 0x40000)
#define INT_TABLE (HEAP + 0x42000)
static uint32_t nints;
static uint64_t int_flag(const char *name, int32_t value) {
    const uint32_t h = game_flag_hash(name, strlen(name));
    uint32_t slot = h % BOOL_SIZE;
    while (get32(INT_TABLE + slot * 8ULL)) slot = (slot + 1) % BOOL_SIZE;
    put32(INT_TABLE + slot * 8ULL, h), put32(INT_TABLE + slot * 8ULL + 4, nints);
    const uint64_t e = INT_ENTRIES + nints++ * 0x28ULL;
    put32(MGR + 0x0c8 + 8, nints);
    put64(MGR + 0x0c8 + 16, INT_ENTRIES), put64(MGR + 0x0c8 + 24, INT_TABLE), put32(MGR + 0x0c8 + 36, BOOL_SIZE);
    put32(e + 0x1c, (uint32_t)value);
    return e + 0x1c;
}
static void b64(int i, uint64_t id, int value, int resets) {
    put64(B64 + i * 16ULL, id), put8(B64 + i * 16ULL + 12, (uint8_t)value), put8(B64 + i * 16ULL + 15, (uint8_t)resets);
}
static void setup(void) {
    put64(GAME_FLAGS_SLOT, HEAP + 0x100), put64(HEAP + 0x100, MGR);
    put64(MGR + 0x008 + 16, BOOL_ENTRIES), put64(MGR + 0x008 + 24, BOOL_TABLE), put32(MGR + 0x008 + 36, BOOL_SIZE);
    put32(MGR + 0xc58, 3), put64(MGR + 0xc60, B64);
    b64(0, 0x00a1b2c3d4e5f607ULL, 0, 0), b64(1, 0x1111222233334444ULL, 0, 1), b64(2, 0x5555666677778888ULL, 1, 0);
    /* the pouch's singletons, as the action's caller checks them */
    put64(0x84c9e0d0ULL, HEAP + 0x30000), put64(HEAP + 0x30000, 1);
    put64(0x84c9e2a8ULL, HEAP + 0x30010), put64(HEAP + 0x30010, 1);
    put64(0x84eb6888ULL, HEAP + 0x30020), put64(0x84e8c060ULL, HEAP + 0x30030), put64(0x84e98e28ULL, HEAP + 0x30040);
    self_ctx.x[31] = HEAP + 0x80000;
}

/* ---- what the sink was told ---- */
static GameItemCheck checks[16];
static GameItemGrant grants[300];
static int nchecks, ngrants, reloads, saves;
static void on_checked(void *u, const GameItemCheck *e) { (void)u; if (nchecks < 16) checks[nchecks] = *e; nchecks++; }
static void on_granted(void *u, const GameItemGrant *e) { (void)u; if (ngrants < 300) grants[ngrants] = *e; ngrants++; }
static int certain_reloads;
static void on_reloaded(void *u, int certain) { (void)u; reloads++, certain_reloads += certain; }
static void on_saved(void *u) { (void)u; saves++; }
static const GameItemsSink sink = {on_checked, on_granted, on_reloaded, on_saved};
static void poll(void) {
    nchecks = ngrants = reloads = saves = 0;
    game_items_poll(&sink, NULL);
}

/* ---- the scan alone, over plain memory ---- */
static int seen;
static void count_check(void *u, const GameItemCheck *e) { (void)u, (void)e; seen++; }
static void scan_alone(void) {
    uint8_t now[4 * 16];
    memset(now, 0, sizeof now);
    for (int i = 0; i < 4; i++) now[i * 16] = (uint8_t)(i + 1);   /* (ids 1..4) */
    now[3 * 16 + 15] = 1;                                         /* (the fourth resets) */
    GameItemsScan s = {0};
    CHECK(game_items_scan(&s, 0x1000, now, 4, "M", count_check, NULL) == -1 && !seen);   /* first: the copy only */
    CHECK(game_items_scan(&s, 0x1000, now, 4, "M", count_check, NULL) == 0 && !seen);
    now[16 + 12] = 1, now[3 * 16 + 12] = 1;
    CHECK(game_items_scan(&s, 0x1000, now, 4, "M", count_check, NULL) == 0 && seen == 2);
    seen = 0;
    now[3 * 16 + 12] = 0;   /* a flag the game resets, back to 0: nothing */
    CHECK(game_items_scan(&s, 0x1000, now, 4, "M", count_check, NULL) == 0 && !seen);
    now[16 + 12] = 0;       /* a lasting one back to 0: a save loaded */
    now[2 * 16 + 12] = 1;   /* (and what changed with it is not reported) */
    CHECK(game_items_scan(&s, 0x1000, now, 4, "M", count_check, NULL) == 1 && !seen);
    CHECK(game_items_scan(&s, 0x2000, now, 4, "M", count_check, NULL) == 1);   /* another container */
    CHECK(game_items_scan(&s, 0x2000, now, 3, "M", count_check, NULL) == 1);   /* another count */
    now[0] = 9;                                                                 /* another id in a place */
    CHECK(game_items_scan(&s, 0x2000, now, 3, "M", count_check, NULL) == 1 && !seen);
    game_items_scan_drop(&s);
    /* more than GAME_ITEMS_SCAN_MAX at once: a load, not the player */
    enum { N = GAME_ITEMS_SCAN_MAX + 1 };
    static uint8_t many[N * 16];
    memset(many, 0, sizeof many);
    for (int i = 0; i < N; i++) many[i * 16] = (uint8_t)i, many[i * 16 + 1] = 1;
    CHECK(game_items_scan(&s, 0x3000, many, N, "M", count_check, NULL) == -1);
    for (int i = 0; i < N; i++) many[i * 16 + 12] = 1;
    CHECK(game_items_scan(&s, 0x3000, many, N, "M", count_check, NULL) == 1 && !seen);
    game_items_scan_drop(&s);
}

int main(void) {
    /* names */
    CHECK(!strcmp(game_item_reason_name(GAME_ITEM_PICK_UP), "PickUp") && !strcmp(game_item_reason_name(GAME_ITEM_SCRIPT), "Script"));
    CHECK(!strcmp(game_item_reason_name(GAME_ITEM_LEARNED), "Learned") && !game_item_reason_name(GAME_ITEM_REASONS));
    CHECK(game_item_name_ok("Item_Bomb", 9) && !game_item_name_ok("Item Bomb", 9) && !game_item_name_ok("", 0));
    CHECK(game_item_name_ok("Item_Bomb/x", 9) && !game_item_name_ok("Item_Bomb/x", 11));
    char long_name[80];
    memset(long_name, 'A', sizeof long_name);
    CHECK(game_item_name_ok(long_name, 63) && !game_item_name_ok(long_name, 64));

    scan_alone();

    setup();
    const uint64_t saria = bool_flag("IsGet.Item_Melody_SariaSong"), sun = bool_flag("IsGet.Item_Melody_SunSong");
    for (const char *const *s = (const char *const[]){"IsGet.Item_Melody_ZeldaLullaby", "IsGet.Item_Melody_EponaSong", NULL}; *s; s++)
        bool_flag(*s);
    CHECK(game_items_features() == (GAME_ITEMS_CHECKED | GAME_ITEMS_GRANTED | GAME_ITEMS_GIVE | GAME_ITEMS_HELD));

    /* nothing watched: no site on, nothing told */
    poll();
    CHECK(!sites_set && !nchecks && !ngrants && !reloads && !game_items_watching());
    game_adds("Item_Bomb", 1, 0, 1);
    poll();
    CHECK(!ngrants);

    game_items_watch(1);
    CHECK(site[0].fn && site[1].fn && site[2].fn && game_items_watching());
    poll();   /* (the first: the copies only) */
    CHECK(!nchecks && !ngrants && !reloads);

    /* checks: a lasting place and one that resets, with the map */
    put8(B64 + 12, 1), put8(B64 + 16 + 12, 1);
    poll();
    CHECK(nchecks == 2 && checks[0].id == 0x00a1b2c3d4e5f607ULL && !checks[0].resets && !strcmp(checks[0].map, "TestMap"));
    CHECK(checks[1].id == 0x1111222233334444ULL && checks[1].resets && !reloads);
    put8(B64 + 16 + 12, 0);   /* the game resets it: nothing */
    poll();
    CHECK(!nchecks && !reloads);
    put8(B64 + 2 * 16 + 12, 0);   /* a lasting flag back to 0: a save loaded, the flags alone say so */
    certain_reloads = 0;
    poll();
    CHECK(!nchecks && reloads == 1 && !certain_reloads);
    site[2].fn(&self_ctx);   /* save.load reached */
    put8(B64 + 2 * 16 + 12, 1);
    poll();
    CHECK(reloads == 1 && certain_reloads == 1 && !nchecks);   /* (what changed with the load is not a check) */
    game_items_note_save();
    poll();
    CHECK(saves == 1 && !reloads);

    /* adds, as the sites see them */
    game_adds("Item_Bomb", 5, GAME_ITEM_BUY, 1);
    game_adds("Item_Arrow_Normal", 10, GAME_ITEM_PICK_UP, 0);   /* (the pouch had no room: no add) */
    poll();
    CHECK(ngrants == 1 && !strcmp(grants[0].item, "Item_Bomb") && grants[0].count == 5 && grants[0].reason == GAME_ITEM_BUY);
    CHECK(grants[0].tag == 0);
    {   /* an add inside an add (a wallet's growth): the inner one added, the outer not */
        Ctx o, i;
        memset(&o, 0, sizeof o), memset(&i, 0, sizeof i);
        name_object("Item_Wallet");
        o.x[1] = NAME_AT, o.x[3] = 1, o.x[4] = GAME_ITEM_EVENT;
        site[0].fn(&o);
        name_object("Item_Purse");
        i.x[1] = NAME_AT, i.x[3] = 2, i.x[4] = GAME_ITEM_EVENT;
        site[0].fn(&i);
        i.x[0] = 1, site[1].fn(&i);
        o.x[0] = 0, site[1].fn(&o);
        poll();
        CHECK(ngrants == 1 && !strcmp(grants[0].item, "Item_Purse") && grants[0].count == 2);
    }
    for (int k = 0; k < GAME_ITEMS_RECORDED + 44; k++) game_adds("Item_DekuSeed", 1, 0, 1);
    last_log[0] = 0;
    poll();
    CHECK(ngrants == GAME_ITEMS_RECORDED && strstr(last_log, "44"));
    game_adds("Item_Bomb", 0, 0, 1);   /* (a count of 0 adds nothing) */
    poll();
    CHECK(!ngrants);

    /* songs: by their IsGet flags */
    put8(saria, 1);
    poll();
    CHECK(ngrants == 1 && !strcmp(grants[0].item, "Item_Melody_SariaSong") && grants[0].reason == GAME_ITEM_LEARNED);
    /* a song given by a mod: through the game's own setter (queued: the live byte and the save's copy at its next update),
       reported with the grant's tag once it is set, and not before */
    CHECK(game_items_give("Item_Melody_SunSong", 1, 9) == 1 && *(uint8_t *)hos_guest_range(sun, 1) == 0 && nsetter == 1);
    CHECK(game_items_give("Item_Melody_SunSong", 1, 11) == 1 && nsetter == 1);   /* (given, not applied yet: once) */
    poll();
    CHECK(!ngrants);
    game_update();
    CHECK(*(uint8_t *)hos_guest_range(sun, 1) == 1);
    CHECK(save_copy_of(game_flag_hash("IsGet.Item_Melody_SunSong", strlen("IsGet.Item_Melody_SunSong"))) == 1);
    poll();
    CHECK(ngrants == 1 && !strcmp(grants[0].item, "Item_Melody_SunSong") && grants[0].tag == 9);
    poll();
    CHECK(!ngrants);   /* (once) */
    CHECK(game_items_give("Item_Melody_SunSong", 1, 10) == 1);   /* known already: taken, nothing reported */
    poll();
    CHECK(!ngrants);
    CHECK(game_items_held("Item_Melody_SunSong") == 1 && game_items_held("Item_Melody_StormSong") == -1);
    /* a song taken by a mod (game_items_take): through the setter, and its flag going back to 0 is no load */
    CHECK(game_items_take("Item_Melody_SunSong", 1) == 1 && nsetter == 1);
    game_update();
    CHECK(*(uint8_t *)hos_guest_range(sun, 1) == 0);
    CHECK(save_copy_of(game_flag_hash("IsGet.Item_Melody_SunSong", strlen("IsGet.Item_Melody_SunSong"))) == 0);
    poll();
    CHECK(reloads == 0 && !ngrants);
    CHECK(game_items_take("Item_Melody_SunSong", 1) == 1 && nsetter == 0);   /* (not known: nothing to take) */
    CHECK(game_items_take("Item_Melody_StormSong", 1) == 0);   /* (no such flag here: not now) */
    put8(saria, 0);   /* a song forgotten: only a load does that */
    poll();
    CHECK(reloads == 1 && !ngrants);

    /* the pouch */
    self_is_guest = 0;
    CHECK(game_items_give("Item_Bomb", 3, 7) == 0 && game_items_held("Item_Bomb") == -1);   /* not a guest thread: not now */
    self_is_guest = 1;
    CHECK(game_items_give("Item_Bomb", 3, 7) == 1);
    poll();
    CHECK(ngrants == 1 && grants[0].tag == 7 && grants[0].count == 3 && grants[0].reason == GAME_ITEM_SCRIPT);
    CHECK(game_items_give("Item_Nope", 1, 8) == -1);   /* the action refused it */
    CHECK(game_items_give("Item Bomb", 1, 8) == -1 && game_items_give("Item_Bomb", 0, 8) == -1 && game_items_give("Item_Bomb", 1000, 8) == -1);
    CHECK(game_items_held("Item_Bomb") == 4);
    /* a pouch content taken: the same action with a negative count, down to none; nothing reported */
    CHECK(game_items_take("Item_Bomb", 3) == 1 && game_items_held("Item_Bomb") == 1);
    CHECK(game_items_take("Item_Bomb", 9) == 1 && game_items_held("Item_Bomb") == 0);
    poll();
    CHECK(!ngrants);
    CHECK(game_items_take("Item_Nope", 1) == -1 && game_items_take("Item_Bomb", 0) == -1 && game_items_take("Item Bomb", 1) == -1);
    pouch_held = 4;
    put64(0x84c9e0d0ULL, 0);   /* no pouch yet */
    CHECK(game_items_give("Item_Bomb", 1, 8) == 0);
    CHECK(game_items_take("Item_Bomb", 1) == 0);
    put64(0x84c9e0d0ULL, HEAP + 0x30000);

    /* dungeon items: Item_Dungeon_<kind>_<dungeon>, the game's DungeonInfo.<dungeon> flags (a Bool through the setter, the
       key counts in place), each give reported with its tag, never below 0 keys, an unknown dungeon or kind no item */
    {
        const uint64_t map = bool_flag("DungeonInfo.ForestTemple.IsGetMap");
        const uint64_t keys = int_flag("DungeonInfo.ForestTemple.SmallKeyNum", 0);
        const uint64_t total = int_flag("DungeonInfo.ForestTemple.SmallKeyTotalNum", 0);
        CHECK(game_items_dungeon_item("Item_Dungeon_Map_ForestTemple") && game_items_dungeon_item("Item_Dungeon_SmallKey_WaterTemple"));
        CHECK(!game_items_dungeon_item("Item_Dungeon_Map_Nowhere") && !game_items_dungeon_item("Item_Dungeon_Key_ForestTemple")
              && !game_items_dungeon_item("Item_Dungeon_Map"));
        CHECK(game_items_held("Item_Dungeon_Map_ForestTemple") == 0 && game_items_held("Item_Dungeon_SmallKey_ForestTemple") == 0);
        CHECK(game_items_held("Item_Dungeon_Map_FireTemple") == -1);   /* (no such flag here) */
        CHECK(game_items_give("Item_Dungeon_Map_ForestTemple", 1, 21) == 1 && nsetter == 1);
        game_update();
        CHECK(*(uint8_t *)hos_guest_range(map, 1) == 1 && game_items_held("Item_Dungeon_Map_ForestTemple") == 1);
        CHECK(game_items_give("Item_Dungeon_SmallKey_ForestTemple", 2, 22) == 1);
        CHECK((int32_t)get32(keys) == 2 && (int32_t)get32(total) == 2 && game_items_held("Item_Dungeon_SmallKey_ForestTemple") == 2);
        poll();
        CHECK(ngrants == 2 && !strcmp(grants[0].item, "Item_Dungeon_Map_ForestTemple") && grants[0].tag == 21
              && !strcmp(grants[1].item, "Item_Dungeon_SmallKey_ForestTemple") && grants[1].count == 2 && grants[1].tag == 22);
        CHECK(game_items_take("Item_Dungeon_SmallKey_ForestTemple", 5) == 1 && (int32_t)get32(keys) == 0 && (int32_t)get32(total) == 2);
        CHECK(game_items_take("Item_Dungeon_Map_ForestTemple", 1) == 1);
        game_update();
        CHECK(*(uint8_t *)hos_guest_range(map, 1) == 0);
        poll();
        CHECK(!ngrants);
        CHECK(game_items_give("Item_Dungeon_BossKey_ForestTemple", 1, 23) == 0);   /* (no such flag here: not now) */
    }

    /* ready: in play, no event */
    CHECK(game_items_ready());
    event_playing = 1;
    CHECK(!game_items_ready());
    event_playing = 0, mode = GAME_MODE_LOADING;
    CHECK(!game_items_ready());
    mode = GAME_MODE_PLAY;

    /* off: the sites off, nothing more */
    game_items_watch(0);
    CHECK(!site[0].fn && !site[1].fn && !site[2].fn && !game_items_watching());
    put8(B64 + 16 + 12, 1);
    poll();
    CHECK(!nchecks && !ngrants);
    puts("game items: ok");
    return 0;
}
