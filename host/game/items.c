/* The game's items (items.h): the pouch's adds as the hook sites see them, the checked places and the songs by their flags,
   and the one way host code gives Link an item.

   The Debug tab's Inventory page added and counted pouch contents with these calls before (host/hos_main.c
   oot_pouch_change and oot_pouch_count, now over game_items_pouch_change and game_items_pouch_count): its addresses moved
   here, so no host file outside host/game/ holds them. What was found of the game's item path and how: docs/dev/reference/items.md. */
#include "../hos.h"
#include "flags.h"
#include "game.h"
#include "items.h"
#include "sites.h"
#include "state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (the pouch's singletons and the event's parameters, as OneShotAddOrRemovePouchContent reads them: build e0f3ccfa) */
#define POUCH_SLOT 0x84c9e0d0ULL        /* the pouch (the add's x0) */
#define POUCH_STATE_SLOT 0x84c9e2a8ULL  /* the state the action looks at (+0x5c0) */
#define ACTOR_DB_SLOT 0x84eb6888ULL     /* the actor database it looks the name up in */
#define ACTOR_INFO_SLOT 0x84e8c060ULL   /* the pouch actor info table */
#define POUCH_MANAGER_SLOT 0x84e98e28ULL   /* the pouch manager the count asks */
#define REASON_SCRIPT_TEXT 0x83f0a6d8ULL   /* the game's text "Script", one of the ChangeReason names */

static const char *const reason_names[GAME_ITEM_REASONS] = {
    "PickUp", "Use", "Put", "Break", "Sell", "Buy", "Borrow", "Event", "Seq", "Script", "EnemyMuseum",
    "EnemyMuseumRestore", "Learned"};

const char *game_item_reason_name(int reason) {
    return reason >= 0 && reason < GAME_ITEM_REASONS ? reason_names[reason] : NULL;
}

int game_item_name_ok(const char *s, size_t n) {
    if (!s || !n || n >= GAME_ITEM_NAME) return 0;
    for (size_t i = 0; i < n; i++) {
        const char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return 0;
    }
    return 1;
}

/* The songs: Link learns one by its IsGet.<actor> Bool flag (no pouch content: host/hos_main.c's Inventory page reads them
   the same way). Their flags are hashed from the names at the first use */
static const char *const songs[] = {
    "Item_Melody_ZeldaLullaby", "Item_Melody_EponaSong", "Item_Melody_SariaSong", "Item_Melody_SunSong",
    "Item_Melody_TimeSong", "Item_Melody_StormSong", "Item_Melody_ForestMinuet", "Item_Melody_FireBolero",
    "Item_Melody_WaterSerenade", "Item_Melody_ShadowNocturne", "Item_Melody_SpiritRequiem", "Item_Melody_LightPrelude"};
#define SONGS ((int)(sizeof songs / sizeof *songs))

static uint32_t song_flag(int i) {
    static uint32_t hash[SONGS];
    if (!hash[i]) {
        char flag[96];
        const int n = snprintf(flag, sizeof flag, "IsGet.%s", songs[i]);
        __atomic_store_n(&hash[i], game_flag_hash(flag, (size_t)n), __ATOMIC_RELAXED);
    }
    return hash[i];
}

static int song_of(const char *name) {
    for (int i = 0; i < SONGS; i++)
        if (!strcmp(name, songs[i])) return i;
    return -1;
}

/* The dungeon items: the game keeps them in GameData's Struct DungeonInfo.<dungeon>, whose members are ordinary saved flags
   named DungeonInfo.<dungeon>.<member> (the queries QueryDungeonIsGetMap f_82a0bfd0, ...IsGetCompass f_82a0bea0,
   ...IsGetBossKey f_82a0bd70 and QueryDungeonGetSmallKeyNum f_82a0bb10 read them for the current scene's dungeon; the
   event actions OneShotDungeonGet* set them: docs/dev/reference/items.md). A mod names one Item_Dungeon_<kind>_<dungeon>:
   a Bool for a map, a compass and a boss key, the counts SmallKeyNum (held now) and SmallKeyTotalNum (got ever) for a
   small key. No pouch content */
static const char *const dungeons[] = {
    "BottomOfTheWell", "DodongoCavern", "FinalBattleField", "FireTemple", "ForestTemple", "GerudoFortress",
    "GerudoTrainingGround", "IceCavern", "InsideGanonCastle", "InsideJabuJabuBelly", "InsideTheDekuTree", "ShadowTemple",
    "SpiritTemple", "WaterTemple"};
enum { DUN_MAP, DUN_COMPASS, DUN_BOSS_KEY, DUN_SMALL_KEY };
static const char *const dungeon_kinds[] = {"Map", "Compass", "BossKey", "SmallKey"};
static const char *const dungeon_members[] = {"IsGetMap", "IsGetCompass", "IsGetBossKey", "SmallKeyNum"};

/* Item_Dungeon_<kind>_<dungeon>: 1 with its kind and the hash of its member's flag (total: SmallKeyTotalNum's), else 0 */
static int dungeon_item(const char *name, int *kind, uint32_t *flag, uint32_t *total) {
    if (strncmp(name, "Item_Dungeon_", 13)) return 0;
    for (int k = 0; k < 4; k++) {
        const size_t kl = strlen(dungeon_kinds[k]);
        if (strncmp(name + 13, dungeon_kinds[k], kl) || name[13 + kl] != '_') continue;
        const char *d = name + 14 + kl;
        for (size_t i = 0; i < sizeof dungeons / sizeof *dungeons; i++) {
            if (strcmp(d, dungeons[i])) continue;
            char f[96];
            int n = snprintf(f, sizeof f, "DungeonInfo.%s.%s", d, dungeon_members[k]);
            *kind = k, *flag = game_flag_hash(f, (size_t)n);
            n = snprintf(f, sizeof f, "DungeonInfo.%s.SmallKeyTotalNum", d);
            *total = game_flag_hash(f, (size_t)n);
            return 1;
        }
    }
    return 0;
}

int game_items_dungeon_item(const char *name) {
    int k;
    uint32_t f, t;
    return name && dungeon_item(name, &k, &f, &t);
}

unsigned game_items_features(void) {
    if (hos_game_is_mkw()) return 0;
    return GAME_ITEMS_CHECKED | (game_has(GAME_ITEMS_POUCH_ADD) ? GAME_ITEMS_GRANTED : 0) |
        (game_has(GAME_ITEMS_ADD_OR_REMOVE) ? GAME_ITEMS_GIVE : 0) | (game_has(GAME_ITEMS_POUCH_COUNT) ? GAME_ITEMS_HELD : 0);
}

/* ---- what the sites record (on the game's threads) ---- */

/* The adds since the last poll, in their order: the sites write under the lock (a few stores, no call), the poll takes them
   all at once */
static GameItemGrant recorded[GAME_ITEMS_RECORDED];
static int nrecorded;
static unsigned dropped;           /* adds past GAME_ITEMS_RECORDED since the last poll */
static volatile long record_lock;
static volatile int watching;
static volatile uint32_t loads, saves;   /* save.load reached, and save requests let through (counters, any thread) */

static void record(const GameItemGrant *g) {
    while (__sync_lock_test_and_set(&record_lock, 1)) {}
    if (nrecorded < GAME_ITEMS_RECORDED) recorded[nrecorded++] = *g;
    else dropped++;
    __sync_lock_release(&record_lock);
}

/* Each thread's adds under way (the add calls itself for a wallet's or a quiver's growth): the entry pushes, the return
   pops. tag: game_items_give's while it calls the game on this thread */
#define ADD_DEPTH 8
static _Thread_local struct {
    GameItemGrant open[ADD_DEPTH];
    int depth;
    uint32_t tag;
    int added;   /* game_items_give: an add of its tag happened (the pouch took it; a full one takes nothing) */
} tl;

/* a C string at a guest address, bounded: at most GAME_ITEM_NAME - 1 bytes, "" when unreadable */
static void guest_text(uint64_t at, char *out, size_t cap) {
    size_t n = 0;
    for (; n + 1 < cap; n++) {
        char ch;
        if (!game_peek(at + n, &ch, 1) || !ch) break;
        out[n] = ch;
    }
    out[n] = 0;
}

int game_items_site_add(Ctx *c) {
    const int d = tl.depth++;
    if (d >= ADD_DEPTH) return 0;   /* (deeper than the game goes: counted, not recorded) */
    GameItemGrant *g = &tl.open[d];
    uint64_t text = 0;
    g->item[0] = 0;
    if (game_peek(c->x[1], &text, 8)) guest_text(text, g->item, sizeof g->item);
    g->count = (int32_t)(uint32_t)c->x[3];
    g->reason = (int)(uint32_t)c->x[4];
    g->tag = tl.tag;
    return 0;
}

int game_items_site_added(Ctx *c) {
    if (tl.depth <= 0) return 0;   /* (the site was turned on during this add: its entry was not seen) */
    const int d = --tl.depth;
    if (d >= ADD_DEPTH) return 0;
    if ((c->x[0] & 1) && tl.tag && tl.open[d].tag == tl.tag) tl.added = 1;
    if ((c->x[0] & 1) && __atomic_load_n(&watching, __ATOMIC_RELAXED) && tl.open[d].count > 0 && tl.open[d].item[0])
        record(&tl.open[d]);
    return 0;
}

static int site_save_load(Ctx *c) {
    (void)c;
    __atomic_add_fetch(&loads, 1, __ATOMIC_RELEASE);
    return 0;
}

void game_items_note_save(void) {
    if (__atomic_load_n(&watching, __ATOMIC_RELAXED)) __atomic_add_fetch(&saves, 1, __ATOMIC_RELEASE);
}

/* ---- the checks: the Bool64bitKey container compared with its copy ---- */

#define BOOL64_AT 0xc58u   /* GameDataMgr + this: the count (u32), then +8 the entries (16 bytes each) (flags.h) */
#define ENTRY 16u
#define ENTRY_VALUE 12u    /* the flag (the game's getters f_80858960, f_83781680 read this byte) */
#define ENTRY_RESETS 15u   /* the reset kind: the game's reset loop (f_811c4c70) clears only entries where it is not 0 */
#define BOOL64_MAX (1u << 20)

void game_items_scan_drop(GameItemsScan *s) {
    free(s->copy);
    s->copy = NULL, s->entries = 0, s->count = 0;
}

static int retake(GameItemsScan *s, uint64_t entries, const uint8_t *now, uint32_t n) {
    uint8_t *copy = n ? (uint8_t *)realloc(s->copy, (size_t)n * ENTRY) : NULL;
    if (n && !copy) {
        game_items_scan_drop(s);
        return 0;
    }
    if (!n) free(s->copy);
    if (n) memcpy(copy, now, (size_t)n * ENTRY);
    s->copy = copy, s->entries = entries, s->count = n;
    return 1;
}

int game_items_scan(GameItemsScan *s, uint64_t entries, const uint8_t *now, uint32_t n, const char *map,
                    void (*checked)(void *user, const GameItemCheck *e), void *user) {
    if (!s->entries && !s->copy) {   /* (the first pass: the copy only) */
        retake(s, entries, now, n);
        return -1;
    }
    if (entries != s->entries || n != s->count) {   /* another container, or another size: a save's */
        retake(s, entries, now, n);
        return 1;
    }
    unsigned ups = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *a = s->copy + (size_t)i * ENTRY, *b = now + (size_t)i * ENTRY;
        if (memcmp(a, b, 8)) {   /* (another id in the place: the container was written anew) */
            retake(s, entries, now, n);
            return 1;
        }
        const int was = a[ENTRY_VALUE] != 0, is = b[ENTRY_VALUE] != 0;
        if (was && !is && !b[ENTRY_RESETS]) {   /* a lasting flag back to 0: only a save loaded does that */
            retake(s, entries, now, n);
            return 1;
        }
        ups += !was && is;
    }
    if (ups > GAME_ITEMS_SCAN_MAX) {   /* (a save loaded on top of one with fewer done: not the player's doing) */
        retake(s, entries, now, n);
        return 1;
    }
    for (uint32_t i = 0; ups && i < n; i++) {
        const uint8_t *a = s->copy + (size_t)i * ENTRY, *b = now + (size_t)i * ENTRY;
        if (a[ENTRY_VALUE] || !b[ENTRY_VALUE]) continue;
        GameItemCheck e;
        memset(&e, 0, sizeof e);
        snprintf(e.map, sizeof e.map, "%s", map ? map : "");
        memcpy(&e.id, b, 8);
        e.resets = b[ENTRY_RESETS] != 0;
        if (checked) checked(user, &e);
    }
    memcpy(s->copy, now, (size_t)n * ENTRY);
    return 0;
}

/* ---- the poll (the acquire phase) ---- */

static GameItemsScan scan;
static uint8_t *scan_buf;
static size_t scan_cap;
static signed char song_was[SONGS];   /* -1 not known yet */
/* a song a mod gave through the game's own setter (game_items_give): its grant's tag, reported by the poll when the flag
   is seen set (the setter applies at the game's next update), 0 none */
static uint32_t song_tag[SONGS];
/* a song a mod took away (game_items_take): its flag going back to 0 is the mod's doing, not a load */
static unsigned char song_taken[SONGS];
static uint32_t loads_seen, saves_seen;

void game_items_watch(int on) {
    if (on == __atomic_load_n(&watching, __ATOMIC_RELAXED)) return;
    if (on) {
        loads_seen = __atomic_load_n(&loads, __ATOMIC_ACQUIRE), saves_seen = __atomic_load_n(&saves, __ATOMIC_ACQUIRE);
        memset(song_was, -1, sizeof song_was);
        memset(song_tag, 0, sizeof song_tag);
        memset(song_taken, 0, sizeof song_taken);
        __atomic_store_n(&watching, 1, __ATOMIC_RELEASE);
        hos_site_set("items.pouchAdd", game_items_site_add);
        hos_site_set("items.pouchAdded", game_items_site_added);
        hos_site_set("save.load", site_save_load);
    } else {
        hos_site_set("items.pouchAdd", NULL);
        hos_site_set("items.pouchAdded", NULL);
        hos_site_set("save.load", NULL);
        __atomic_store_n(&watching, 0, __ATOMIC_RELEASE);
        game_items_scan_drop(&scan);
        free(scan_buf), scan_buf = NULL, scan_cap = 0;
    }
}

int game_items_watching(void) { return __atomic_load_n(&watching, __ATOMIC_ACQUIRE); }

/* the container now, into scan_buf: its count (0 when there is none: no save loaded), its entries' guest address */
static uint32_t bool64_now(uint64_t mgr, uint64_t *entries) {
    uint32_t n = 0;
    *entries = 0;
    if (!mgr || !game_peek(mgr + BOOL64_AT, &n, 4) || !game_peek(mgr + BOOL64_AT + 8, entries, 8) || !n || n > BOOL64_MAX)
        return 0;
    if ((size_t)n * ENTRY > scan_cap) {
        uint8_t *b = (uint8_t *)realloc(scan_buf, (size_t)n * ENTRY);
        if (!b) return 0;
        scan_buf = b, scan_cap = (size_t)n * ENTRY;
    }
    return game_peek(*entries, scan_buf, (size_t)n * ENTRY) ? n : 0;
}

typedef struct {
    const GameItemsSink *sink;
    void *user;
} Relay;

static void relay_checked(void *user, const GameItemCheck *e) {
    const Relay *r = (const Relay *)user;
    if (r->sink->checked) r->sink->checked(r->user, e);
}

void game_items_poll(const GameItemsSink *sink, void *user) {
    if (!__atomic_load_n(&watching, __ATOMIC_ACQUIRE) || !sink) return;
    const uint64_t mgr = game_flags_mgr();
    int reloaded = 0, certain = 0;

    const uint32_t l = __atomic_load_n(&loads, __ATOMIC_ACQUIRE);
    if (l != loads_seen) loads_seen = l, reloaded = certain = 1;
    const uint32_t sv = __atomic_load_n(&saves, __ATOMIC_ACQUIRE);
    if (sv != saves_seen) {
        saves_seen = sv;
        if (sink->saved) sink->saved(user);
    }

    /* the checks: with no save loaded (no container) the copy stays as it was, so the next save's is a reload */
    char map[64];
    if (!game_state_map(mgr, map, sizeof map)) map[0] = 0;
    uint64_t entries;
    const uint32_t n = bool64_now(mgr, &entries);
    if (n) {
        Relay r = {sink, user};
        if (reloaded) {   /* (save.load said so: the copy taken anew, nothing reported) */
            game_items_scan_drop(&scan);
            game_items_scan(&scan, entries, scan_buf, n, map, NULL, NULL);
        } else if (game_items_scan(&scan, entries, scan_buf, n, map, relay_checked, &r) > 0) {
            reloaded = 1;
        }
    }

    /* the songs */
    int song_now[SONGS];
    for (int i = 0; i < SONGS; i++) {
        int v;
        song_now[i] = game_flag_bool(mgr, song_flag(i), &v) ? v : -1;
        if (song_now[i] == 0 && song_was[i] == 1) {
            if (song_taken[i]) song_taken[i] = 0;   /* (a mod took it: game_items_take) */
            else reloaded = 1;                      /* (a song is never forgotten but by a load) */
        }
    }
    for (int i = 0; i < SONGS; i++) {
        if (!reloaded && song_now[i] == 1 && song_was[i] == 0) {
            GameItemGrant g;
            memset(&g, 0, sizeof g);
            snprintf(g.item, sizeof g.item, "%s", songs[i]);
            g.count = 1, g.reason = GAME_ITEM_LEARNED, g.tag = song_tag[i];   /* (a mod's, when it gave it) */
            record(&g);
            song_tag[i] = 0;
        }
        if (reloaded) song_tag[i] = 0;   /* (a load before the setter applied: the grant's queue gives it again) */
        if (song_now[i] >= 0) song_was[i] = (signed char)song_now[i];
    }

    if (reloaded && sink->reloaded) sink->reloaded(user, certain);

    /* the adds, in their order */
    static GameItemGrant taken[GAME_ITEMS_RECORDED];
    while (__sync_lock_test_and_set(&record_lock, 1)) {}
    const int k = nrecorded;
    const unsigned lost = dropped;
    memcpy(taken, recorded, (size_t)k * sizeof *taken);
    nrecorded = 0, dropped = 0;
    __sync_lock_release(&record_lock);
    if (lost) hos_log("items: %u item adds in one frame past the %d kept: not reported", lost, GAME_ITEMS_RECORDED);
    for (int i = 0; i < k; i++)
        if (sink->granted) sink->granted(user, &taken[i]);
}

/* ---- giving ---- */

int game_items_ready(void) {
    GameState s;
    return game_state_read(&s) && s.mode == GAME_MODE_PLAY && !s.event && !s.loading;
}

int game_items_pouch_change(Ctx *c, const char *name, int delta) {
    if (!c) return -1;
    const uint64_t pouch_singleton = recomp_load64(c, POUCH_SLOT);
    const uint64_t state_singleton = recomp_load64(c, POUCH_STATE_SLOT);
    const uint64_t actor_db = recomp_load64(c, ACTOR_DB_SLOT);
    const uint64_t actor_info = recomp_load64(c, ACTOR_INFO_SLOT);
    if (!game_has(GAME_ITEMS_ADD_OR_REMOVE) || !pouch_singleton || !recomp_load64(c, pouch_singleton) ||
        !state_singleton || !recomp_load64(c, state_singleton) || !actor_db || !actor_info || !delta ||
        strlen(name) >= 0x60) return -1;

    /* OneShotAddOrRemovePouchContent reads the event's parameters through pointers: they go below the caller's stack */
    const uint64_t event = (c->x[31] - 0xe0) & ~0xfULL;
    memset(A64_PTR(event), 0, 0xe0);
    memcpy(A64_PTR(event + 0x80), name, strlen(name) + 1);
    recomp_store64_sp(c, event + 0x20, event + 0x60);
    recomp_store64_sp(c, event + 0x30, event + 0x70);
    recomp_store64_sp(c, event + 0x38, event + 0x68);
    recomp_store64_sp(c, event + 0x48, event + 0x74);
    recomp_store64_sp(c, event + 0x50, event + 0x74);
    recomp_store64_sp(c, event + 0x60, event + 0x80);
    recomp_store64_sp(c, event + 0x68, REASON_SCRIPT_TEXT);   /* the reason: "Script" */
    recomp_store32_sp(c, event + 0x70, (uint32_t)delta);
    if (!game_call(c, GAME_ITEMS_ADD_OR_REMOVE, event, 1, (const uint64_t[]){event}, NULL)) return -1;
    return (int)(recomp_load32(c, event + 0x18) >> 30);
}

int game_items_pouch_count(Ctx *c, const char *name) {
    const uint64_t manager = c ? recomp_load64(c, POUCH_MANAGER_SLOT) : 0;
    if (!manager || !game_has(GAME_ITEMS_POUCH_COUNT) || strlen(name) >= 0x60) return -1;
    const uint64_t frame = (c->x[31] - 0x80) & ~0xfULL;
    memcpy(A64_PTR(frame + 0x10), name, strlen(name) + 1);
    recomp_store64_sp(c, frame, frame + 0x10);
    uint64_t n;
    if (!game_call(c, GAME_ITEMS_POUCH_COUNT, frame, 4, (const uint64_t[]){manager, frame, 0, 0}, &n)) return -1;
    return (int)(int32_t)n;
}

static Ctx *own_ctx(void) { return hos_self() ? hos_ctx() : NULL; }

int game_items_held(const char *name) {
    if (!name || !game_item_name_ok(name, strlen(name))) return -1;
    int kind;
    uint32_t flag, total;
    if (dungeon_item(name, &kind, &flag, &total)) {
        int64_t n;
        int v;
        if (kind == DUN_SMALL_KEY) return game_flag_number(game_flags_mgr(), GAME_FLAG_INT, flag, &n) ? (int)n : -1;
        return game_flag_bool(game_flags_mgr(), flag, &v) ? v : -1;
    }
    const int song = song_of(name);
    if (song >= 0) {
        int v;
        return game_flag_bool(game_flags_mgr(), song_flag(song), &v) ? v : -1;
    }
    return game_items_pouch_count(own_ctx(), name);
}

static void record(const GameItemGrant *g);

/* a dungeon item given (by the game's flag setters) or taken: 1, 0 not now */
static int dungeon_change(const char *name, int delta, uint32_t tag) {
    int kind;
    uint32_t flag, total;
    dungeon_item(name, &kind, &flag, &total);
    const uint64_t mgr = game_flags_mgr();
    int ok;
    if (kind != DUN_SMALL_KEY) {
        int v;
        if (!game_flag_bool(mgr, flag, &v)) return 0;
        ok = game_flag_set_bool_queued(mgr, flag, delta > 0);
    } else {   /* (the count held, never below 0; a give adds to the count ever got too, as OneShotDungeonGetSmallKey) */
        int64_t n, t = 0;
        if (!game_flag_number(mgr, GAME_FLAG_INT, flag, &n)) return 0;
        const int64_t now = n + delta < 0 ? 0 : n + delta > 99 ? 99 : n + delta;
        ok = game_flag_set_int(mgr, flag, (int32_t)now);
        if (ok && delta > 0 && game_flag_number(mgr, GAME_FLAG_INT, total, &t)) game_flag_set_int(mgr, total, (int32_t)(t + delta));
    }
    if (ok && delta > 0) {   /* (reported to the next poll as the pouch's adds are: the grant's tag) */
        GameItemGrant g;
        memset(&g, 0, sizeof g);
        snprintf(g.item, sizeof g.item, "%s", name);
        g.count = kind == DUN_SMALL_KEY ? delta : 1, g.reason = GAME_ITEM_SCRIPT, g.tag = tag;
        record(&g);
    }
    return ok ? 1 : 0;
}

int game_items_give(const char *name, int count, uint32_t tag) {
    if (!name || !game_item_name_ok(name, strlen(name)) || count < 1 || count > 999) return -1;
    if (game_items_dungeon_item(name)) return dungeon_change(name, count, tag);
    const int song = song_of(name);
    if (song >= 0) {
        const uint64_t mgr = game_flags_mgr();
        int v;
        if (!game_flag_bool(mgr, song_flag(song), &v)) return 0;
        if (v || song_tag[song]) return 1;   /* (known already, or given and not applied yet: nothing more is reported) */
        /* the game's own Bool setter, which queues the live value and the save's copy for its next update (writing the
           live byte alone would be lost at the next load: the save's copy would not have it). The poll reports it with
           the tag when it sees the flag set */
        if (!game_flag_set_bool_queued(mgr, song_flag(song), 1)) return 0;
        song_tag[song] = tag ? tag : 1;
        return 1;
    }
    if (!(game_items_features() & GAME_ITEMS_GIVE)) return -1;
    Ctx *c = own_ctx();
    if (!c) return 0;
    tl.tag = tag, tl.added = 0;   /* (the add the action makes on this thread is reported with it) */
    const int status = game_items_pouch_change(c, name, count);
    const int added = tl.added;
    tl.tag = 0, tl.added = 0;
    /* status 2: the action finished, whether or not the pouch had room (a full pouch takes nothing, as for the game's own
       events: only the add that happened is reported); 3: it refused (the name is no pouch content); -1: not ready. With
       the add site on (the service watched) a finish with no add of its tag is a full pouch: GAME_ITEMS_FULL, not taken */
    if (status < 0) return 0;
    if (status != 2) return -1;
    return added || !__atomic_load_n(&watching, __ATOMIC_RELAXED) ? 1 : GAME_ITEMS_FULL;
}

int game_items_take(const char *name, int count) {
    if (!name || !game_item_name_ok(name, strlen(name)) || count < 1 || count > 999) return -1;
    if (game_items_dungeon_item(name)) return dungeon_change(name, -count, 0);
    const int song = song_of(name);
    if (song >= 0) {
        const uint64_t mgr = game_flags_mgr();
        int v;
        if (!game_flag_bool(mgr, song_flag(song), &v)) return 0;
        if (!v) return 1;   /* (he does not know it: nothing to take) */
        /* the game's own Bool setter, as a grant's (the save's copy follows); the poll sees the flag go to 0 as this, not a load */
        song_taken[song] = 1;
        if (!game_flag_set_bool_queued(mgr, song_flag(song), 0)) return song_taken[song] = 0, 0;
        return 1;
    }
    if (!(game_items_features() & GAME_ITEMS_GIVE)) return -1;
    const int status = game_items_pouch_change(own_ctx(), name, -count);   /* (the action takes what he has, down to none) */
    if (status < 0) return 0;
    return status == 2 ? 1 : -1;
}
