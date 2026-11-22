/* The game's items (host/game/items.c): what Link takes and checks, and the one way host code gives him an item. The
   Debug tab's Inventory page and the script runtime's `items` namespace (host/modapi/items.c) come here.

   What is known of the game's item path, and how (spike S2 of the Modding API plan): docs/dev/reference/items.md. In short:

     - every item that reaches the pouch passes through the pouch's add (f_8112d570): name, count and the game's own
       reason (ChangeReason: PickUp, Buy, Event, Script...). Two hook sites watch it (host/game/sites/<build>/sites.toml
       items.pouchAdd at its entry, items.pouchAdded at its return, which says whether the add happened). They are
       reached on the game's threads (worker): each add is recorded here and handed over at the next game_items_poll;
     - songs are not pouch contents: the game keeps them as IsGet.<actor> Bool flags, read here at each poll;
     - a checked place (a chest opened, a heart taken) is a Bool64bitKey flag named by the placement's 64-bit id
       (host/oot_heart_containers.c reads one for each boss heart). The game's setter was not found (docs/dev/reference/items.md), so the
       container is compared with its copy from the last poll: each flag that went from 0 to 1 is a check;
     - a save loaded puts the flags back as that save had them: a lasting flag (one the game never resets by itself)
       going from 1 to 0, or the container itself replaced, says so (GameItemsSink.reloaded).

   Nothing here runs with nothing watching: no site is on and no flag is read until game_items_watch(1) (parity gate 5).
   tests/test_game_items.py checks the scan, the record and the names over made-up guest memory (tests/game_items_test.c). */
#ifndef LONGSHOT_GAME_ITEMS_H
#define LONGSHOT_GAME_ITEMS_H
#include <stddef.h>
#include <stdint.h>

/* the game's functions this service calls or watches (build e0f3ccfa; another build may not have them: game_has) */
#define GAME_ITEMS_POUCH_ADD 0x8112d570ULL      /* the pouch's add: (pouch, &name, ?, count, reason, ...) -> bool */
#define GAME_ITEMS_ADD_OR_REMOVE 0x828d4a70ULL  /* the event action OneShotAddOrRemovePouchContent */
#define GAME_ITEMS_POUCH_COUNT 0x805b63e0ULL    /* the pouch manager's count of one content (QueryGetPouchContentNumByActorName's) */

#define GAME_ITEM_NAME 64     /* an item's name, its NUL included (the game's own are ASCII, at most 0x5f) */
#define GAME_ITEMS_RECORDED 256   /* adds recorded between two polls; more are counted and said once */

/* What this build provides (bits of game_items_features) */
enum {
    GAME_ITEMS_CHECKED = 1u << 0,   /* checks: the Bool64bitKey container (the game's flags) */
    GAME_ITEMS_GRANTED = 1u << 1,   /* items reaching the inventory: the pouch's add is in this build */
    GAME_ITEMS_GIVE = 1u << 2,      /* game_items_give: OneShotAddOrRemovePouchContent */
    GAME_ITEMS_HELD = 1u << 3,      /* game_items_held: the pouch's count */
};
unsigned game_items_features(void);

/* The game's ChangeReason, in its order (the names it compares an event's "Reason" with: docs/dev/reference/items.md), then Longshot's
   own for a song learned (a flag, not the pouch) */
enum {
    GAME_ITEM_PICK_UP, GAME_ITEM_USE, GAME_ITEM_PUT, GAME_ITEM_BREAK, GAME_ITEM_SELL, GAME_ITEM_BUY, GAME_ITEM_BORROW,
    GAME_ITEM_EVENT, GAME_ITEM_SEQ, GAME_ITEM_SCRIPT, GAME_ITEM_ENEMY_MUSEUM, GAME_ITEM_ENEMY_MUSEUM_RESTORE,
    GAME_ITEM_LEARNED, GAME_ITEM_REASONS
};
/* the game's name of a reason ("PickUp"), "Learned" for a song, NULL past the end */
const char *game_item_reason_name(int reason);

typedef struct {
    char item[GAME_ITEM_NAME];   /* the actor's name ("Item_Bomb"), "" when unreadable */
    int32_t count;               /* how many were added */
    int reason;                  /* GAME_ITEM_*, or the game's number when it is past GAME_ITEM_REASONS */
    uint32_t tag;                /* 0: the game's own; else the tag game_items_give was given */
} GameItemGrant;

typedef struct {
    char map[64];    /* the map at the poll (Sequence_CurrentBanc), "" when unreadable */
    uint64_t id;     /* the placement's 64-bit id */
    int resets;      /* the game resets the flag by itself later (its entry's reset kind is not 0) */
} GameItemCheck;

typedef struct {
    void (*checked)(void *user, const GameItemCheck *e);
    void (*granted)(void *user, const GameItemGrant *e);
    /* a save was loaded: the flags went back; checks were taken anew, none reported. certain: the game's save.load was
       reached; 0 when only the flags said so (a lasting flag back to 0, the container replaced, a song forgotten), which
       the game's own give of an item can do too */
    void (*reloaded)(void *user, int certain);
    void (*saved)(void *user);      /* the game was asked to save since the last poll (and did not drop the request) */
} GameItemsSink;

/* On: the sites on, the flags compared from the next poll (its first takes the copy and reports nothing). Off: the sites
   off and the copies dropped. Any thread */
void game_items_watch(int on);
int game_items_watching(void);

/* At the acquire phase (the main thread, host/game/phases.h): the adds recorded since the last poll, in their order, and the
   checks, the songs and a reload since the last one, to sink (a NULL member is skipped). Nothing when not watching */
void game_items_poll(const GameItemsSink *sink, void *user);

/* 1 when the game can take an item now: a save loaded, Link in play, no event, nothing loading */
int game_items_ready(void);

/* Gives Link count of the item named (the acquire phase, the main thread, game_items_ready): a pouch content through the
   event action OneShotAddOrRemovePouchContent with the reason Script (as the Debug tab's Inventory page has always added
   one), a song (Item_Melody_*) by its IsGet flag. The add is reported to the next poll's sink with this tag (0 for none):
   1 the game took it, 0 not now (the pouch or the flags are not ready: try at a later frame), -1 refused (no such item,
   or this build cannot), GAME_ITEMS_FULL: the action ran and nothing was added (the pouch has no room for it: seen only
   while the service watches, its add site on) */
#define GAME_ITEMS_FULL 2
int game_items_give(const char *name, int count, uint32_t tag);

/* 1 when the name is a dungeon item, Item_Dungeon_<Map|Compass|BossKey|SmallKey>_<dungeon> (ForestTemple, ...): the game
   keeps those in its DungeonInfo.<dungeon> flags, and give, held and take read and write them (no pouch content) */
int game_items_dungeon_item(const char *name);

/* Takes count of the item from Link (the acquire phase, the main thread, game_items_ready): a pouch content through the same
   action with a negative count, a song by clearing its IsGet flag (marked, so the poll does not read it as a load). 1 done
   (or nothing to take), 0 not now, -1 refused (no such item, or this build cannot) */
int game_items_take(const char *name, int count);

/* How many of the item Link holds now: a pouch content's count, 1 or 0 for a song; -1 when not known (no save loaded,
   this build cannot, or not a guest thread). The acquire phase or a guest thread (it calls the game) */
int game_items_held(const char *name);

/* The pouch's add and count by name, for the Debug tab's Inventory page (host/hos_main.c) too: delta > 0 adds, < 0
   removes, with the reason Script. The event's status (2 done, 3 refused), or -1 when the pouch is not ready. c: the
   calling guest thread's context (game_call's) */
typedef struct GuestContext Ctx;
int game_items_pouch_change(Ctx *c, const char *name, int delta);
int game_items_pouch_count(Ctx *c, const char *name);

/* host/hos_main.c's trace of the save manager's requests (the save.request site), for a request it let through */
void game_items_note_save(void);

/* An item name as the game names its actors: 1 to 63 of [A-Za-z0-9_] */
int game_item_name_ok(const char *s, size_t n);

/* ---- the sites' callbacks (host/game/sites.def) ---- */
int game_items_site_add(Ctx *c);     /* items.pouchAdd, the entry: x1 the name's string, w3 the count, w4 the reason */
int game_items_site_added(Ctx *c);   /* items.pouchAdded, the return: w0 bit 0 whether it added */

/* ---- for the tests: the scan over a container given as plain memory ---- */
typedef struct {
    uint64_t entries;   /* the container's entries as last copied (guest address), 0 before the first */
    uint32_t count;
    uint8_t *copy;      /* count * 16 bytes: the entries as the last poll saw them */
} GameItemsScan;
/* One pass over the n entries now at `now` (16 bytes each: id at +0, value at +12, reset kind at +15) against s's copy,
   with the container's guest address `entries`: each 0 -> 1 to checked (with map), and 1 when it was a reload (the copy is
   taken anew and nothing is reported: a lasting entry back to 0, another container, another count, or more than
   GAME_ITEMS_SCAN_MAX at once). 0 otherwise; -1 for the first pass (the copy taken). The copy is s's (malloc'd) */
#define GAME_ITEMS_SCAN_MAX 64
int game_items_scan(GameItemsScan *s, uint64_t entries, const uint8_t *now, uint32_t n, const char *map,
                    void (*checked)(void *user, const GameItemCheck *e), void *user);
void game_items_scan_drop(GameItemsScan *s);

#endif
