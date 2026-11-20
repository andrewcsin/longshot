/* What a placement gives, on the game's side (host/game/rewards.c): the mods' reward table (rules.rewards of
   longshot/rules, host/modapi/rules.c), applied in C where the game sets up an actor's drop, never by script (the
   Modding API spec's 8.2: a data rule). For randomizers: a chest's item, by the chest's placement id.

   Where it applies (docs/dev/reference/items.md, "What a placement gives"): when the game creates an actor that drops
   something (a chest, a pot, an enemy), it reads the drop's actor name from the actor's placement, its dynamic parameter
   Drop__DropActor (or Drop__OverwriteDropActor), into the drop's record (f_80bf1c00: the name's buffer at +0x48, its
   size at +0x50). The two callers of that reader (f_82f145e0, f_82f162f0) are the inline sites rewards.drop and
   rewards.dropOther, just after the call; each reads the table published as "rewards.drop" (host/game/sites.def's
   HOS_TABLE line) and, while one is published, calls hos_rewards_drop with the drop's record and the record whose +0x40
   is the dropping actor. The actor's placement id is its saved key: [actor + 0x3d8] is its placement record, whose
   byte +0x14 bit 3 says the save keeps it by id and whose +0x88 is that id (the event query QueryActorGetIsRespawn reads
   exactly these, and looks the id up in the Bool64bitKey flags the item service's checks are named by). A rule whose
   location's id is that id writes its item's name in place of the game's.

   So a reward is the item the drop is, its model and what reaches the pouch (the item actor's own count: a reward names
   an item, not a count); it applies to drops the game sets up after the table is published, which is when the
   placement's actor is created (its map loaded, or the actor coming back in range): a rule added while the chest is
   already there takes effect when its map is loaded again. A placement whose id cannot be read (no saved key: a drop the
   save does not keep) is never matched. With no table published the sites cost one load. */
#ifndef LONGSHOT_GAME_REWARDS_H
#define LONGSHOT_GAME_REWARDS_H
#include <stdint.h>

/* the drop-name reader whose callers the sites are at (build e0f3ccfa) */
#define GAME_REWARDS_DROP_READ 0x80bf1c00ULL
#define GAME_DROP_INFO_ACTOR_AT 0x40        /* the reader's second argument: the dropping actor at +0x40 */
#define GAME_DROP_NAME_AT 0x48              /* the drop's record: its actor name's buffer, then its size (an int) */
#define GAME_DROP_NAME_CAP_AT 0x50
#define GAME_ACTOR_PLACEMENT_AT 0x3d8       /* an actor's placement record (QueryActorGetIsRespawn) */
#define GAME_PLACEMENT_FLAGS_AT 0x14        /* bit 3: the save keeps it by its id */
#define GAME_PLACEMENT_SAVED 0x8u
#define GAME_PLACEMENT_ID_AT 0x88           /* its 64-bit placement id: a Bool64bitKey flag's key */
#define GAME_REWARD_ITEM 64                 /* an item's name, its NUL included */
#define GAME_REWARDS_MAX 4096               /* rules in one table */

typedef struct {
    uint64_t id;                  /* the placement id */
    char item[GAME_REWARD_ITEM];  /* the item it gives, by its actor's name ("Item_Bomb") */
} GameReward;

/* What this build provides: 1 when the drop reader the sites are after is in it */
unsigned game_rewards_features(void);

/* The rewards from now on (n 0: none, and the sites go back to one load). Copied and sorted by id; a later rule for the
   same id wins. Any thread; the table replaced is freed once no site can still hold it (host/game/sites.h). 1 when
   published, 0 when it could not be (no memory: the rewards before stay) */
int game_rewards_set(const GameReward *rewards, int n);

/* The placement id of an actor (bounded reads: any thread), 0 when it has none the save keeps */
uint64_t game_actor_placement_id(uint64_t actor);

/* Drops rewarded since the start (the tests', and the log's) */
unsigned game_rewards_given(void);

/* (the sites' inline C, nx2/hooks.py reward_rules_drop: just after the drop's name was read, while a table is
   published) drop: the drop's record; info: the reader's second argument */
typedef struct GuestContext Ctx;
void hos_rewards_drop(Ctx *c, const void *table, uint64_t drop, uint64_t info);

#endif
