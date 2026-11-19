/* (longshot) Co-op progress sync, the game side (oot_coop.h), for the supported build e0f3ccfa.

   The flag database is the game's GameDataMgr (**0x84c9e180, as host/hos_main.c's debug tools reach it): typed
   containers of 0x60 bytes from +8: Bool at +0x008, Int at +0x0c8, UInt at +0x788. A container holds its entry count
   (+0x08), entries (+0x10), an open-addressing table of {u32 hash, u32 entry} slots probed from hash % capacity (+0x18,
   capacity +0x24) and a ring of pending sets (+0x28 capacity, +0x30 slots, +0x38 counter, its low 20 bits the count). A
   Bool entry is 0x18 bytes (+0x08 the reset kinds, +0x10 the save file, -1 none, +0x15 default, +0x16 current value), an
   Int or UInt entry 0x28 (+0x08, +0x10 the same, +0x18 default, +0x1c current). Structs group flags: the struct table
   (+0xc10 count, +0xc18 entries of 0x20, +0xc20 slots, +0xc2c capacity) maps a struct's hash to an entry whose member
   table (+0x08, capacity +0x14) holds {u32 member hash, u32 flag or struct hash} slots. Flags are named by MurmurHash3 of
   their names; the names stay out of this file, the hashes it needs are numbers below. Before anything is shared, the
   table is checked against the game's own getter (f_8022d9c0, as oot_gamedata_bool calls it): a build whose table reads
   otherwise shares nothing.

   Writes go through the game's own set routines, SetBool (f_806a2b20) and SetInt (f_80183b70), with x0 the manager, x1
   the value and x2 the hash: they queue the change on the ring, and the game's per-frame drain writes the current and
   saved values and its own bookkeeping, as for a change the game made. Never a direct write of the table (as
   oot_gamedata_set_bool does for the debug tools' age toggle): that would bypass the queue. Reads are of the entries'
   current values.

   What is shared (docs/coop.md has the reasons):
   - progress: every Bool that goes to progress.sav (save file 0) and is reset only by a new game or a load (reset kinds
     8, 16 and 32; flags with kind 1 or 256 revert at scene changes, 2 at a new day, 4 are options), except the songs,
     the first-get markers and the heart rewards below. Its register is 1 once the flag differs from its default (some
     start true and count down). Story, world and dungeon flags are one category: the game's flags carry no mark of which
     is which, and their names do not reach the runtime.
     The three of a dungeon (the struct's members IsGetMap, IsGetCompass, IsGetBossKey) have a mark of their own, GFlag.hud: the HUD's minimap shows one the
     room set only after the game's own refresh of the HUD screen, which co-op asks for (hud_note, hos_oot_coop_hud_due; host/oot_hud_refresh.c runs it).
   - items: the item counts of the pouch struct (except the lists below), the capacity struct (wallet, bag and quiver
     sizes), the magic meter's size (not set: given by the game's own pickup from Link's update, mend_meter), and the first-get struct's markers; the highest
     count wins.
   - songs: 13 first-get markers. quest: 11 pouch counts (medallions, stones, the stone of agony, the gerudo card).
   - keys: the small-key count of each dungeon (the dungeon struct's member); rupees: the wallet's count; ammunition: 7
     pouch counts. These three are counters the game spends: shared, they are pools (coop_state.h), else per player.
   - per player always: the trade sequence, rented masks, the knife that breaks, amiibo items and one unknown seed item
     (a highest-count merge would hand back what the game took away); heart pieces and gold skulltula tokens, and the 11
     heart reward flags (their pickups are mostly per-object flags this layer does not write, so a shared count would
     pay a piece twice); the flags a boss fight itself sets (where one player stands in it, the door, the arena's lighting, the
     intro's and the warp's played events: shared, they would shut the boss door on a player outside it; six of them in unshared_flags,
     the rest in boss_sets) and 68 more flags that are one player's own (saved Bools a game sets and clears again as its player moves,
     fights and fails: the places a room's areas set, the Water Temple's Dark Link room, the records of a failed try, a refill's
     respawn, Malon's and the Kokiri guards' that the game's own logic sets and clears, a Great Fairy fountain's visits; unshared_flags); life, the magic in the meter,
     bottle contents, equipment worn, the time of day, Link's place and his age.
   - a beaten boss: the one place where a set of flags is shared as a set (boss_sets below; docs/coop.md, "A beaten boss"). The
     flags the game's own end of a boss fight sets are the boss's end set: its proof (the saved Bools of the death flow) is
     carried by the room like any progress, but a game takes it as a whole (progress_write holds each proof flag back) and the
     whole end set and the quest's step are written together, in one frame, once, only while this game is outside the boss's
     dungeon and no event plays (boss_apply, asked by apply through the progress ticket).
   - a dungeon's guard flags: forty-three saved Bools of eight dungeons that a room's own logic reads to delete the actor that starts the room's event (guard_flags). They are
     shared like any progress, but a game holds one the room gives it while it is inside the dungeon that owns it, and sets it once it is outside (guard_hold, guard_apply).

   Threads: the game's presenting thread reads and applies (hos_oot_coop_present), never waiting on the co-op thread (a
   frame in which the engine is busy reads nothing); Link's update gives the magic meter the room has (hos_oot_coop_meter_update, under the same ticket) and
   asks the game's equipment for the ocarina the room gave (hos_oot_coop_ocarina_update, the same ticket);
   the co-op thread (host/coop.c's hooks) carries the engine's messages, the offer, the acceptance and the copy of the save.

   Progress sync is on with co-op: from the first present when HOS_COOP=1 or coop=1 in the options file asks for it (as
   host/coop.c's session reads them), else from the session's first callback, when the Co-op tab switches co-op on
   later (sync_on). Other switches (read at the first present): HOS_COOP_PROGRESS, _ITEMS,
   _SONGS, _QUEST (shared|own), HOS_COOP_KEYS, _RUPEES, _AMMO (pool|own) the rules a room this game makes uses,
   HOS_COOP_ACCEPT=always (every room's offer accepted: tests; the environment only, longshot_env.txt cannot set it),
   HOS_COOP_TRACE (a line per value sent, received and applied, and per save file the game read or wrote), and for tests HOS_COOP_PROBE=1 (with or without co-op:
   the table, its check against the getter and the gate logged; nothing written unless HOS_COOP_TEST_SET) and
   HOS_COOP_TEST_SET="hash=value@frame,..." (that flag set through the game's routine at that frame of play; the
   environment only). */
#include "coop_net.h"   /* (first: winsock2.h before windows.h) */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "hos.h"
#include "coop.h"
#include "coop_state.h"
#include "coop_gameplay.h"
#include "oot_coop.h"
#include "oot_inventory.h"
#include "oot_coop_hits.h"
#include "oot_coop_warp.h"
#include "coop_chat.h"
#include "coop_scenes.h"
#include "coop_owner.h"   /* (COOP_OWNER_ST_*: the words of the owner engine for what a game is doing) */
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif

extern const char *hos_user_dir;                     /* (nn_fs.c) */
#include "coop_profile.h"
#include "coop_save.h"
int hos_ini_option(const char *key, int otherwise);  /* (nn_applet.c: the options file) */
/* (the story-scene list is made from the game's own files: the host's reads of the RomFS, nn_fs.c, and of its dictionary-compressed files, hos_zstd.c) */
int hos_romfs_list(const char *rel, int (*each)(void *ctx, const char *name, int is_dir, uint64_t size), void *ctx);
int hos_romfs_read(const char *rel, uint8_t **data, size_t *size);
typedef struct HosZsReader HosZsReader;
HosZsReader *hos_zs_reader_open(const uint8_t *pack, size_t n);
int hos_zs_read(HosZsReader *r, const uint8_t *in, size_t n, uint8_t **out, size_t *out_n);
void hos_zs_reader_close(HosZsReader *r);

#define GAMEDATA_SLOT 0x84c9e180ULL   /* GameDataMgr's holder (host/hos_main.c OOT_GAMEDATA_SLOT), dereferenced twice */
#define GET_BOOL_FN 0x8022d9c0ULL     /* GameDataMgr::GetBool(mgr, out, hash): 1 when found (oot_gamedata_bool) */
#define SET_BOOL_FN 0x806a2b20ULL     /* SetBool(mgr, value, hash) */
#define SET_INT_FN 0x80183b70ULL      /* SetInt(mgr, value, hash) */
#define SET_ENUM_FN 0x80400980ULL     /* SetEnum(mgr, hash of the value's name, flag hash) */
#define PLAYER_PTR 0x84e571d0ULL      /* [PLAYER_PTR] + 0x480: the Player actor, none before the first load */
#define S64_PUSH_FN 0x8378b9b0ULL     /* the game's String64 queue push (container at manager + 0x608, &{char *text, u32 hash at +8}) */
#define REFRESH_KIND_FN 0x82e16c80ULL /* EquipmentUser_RefreshKind(eu, kind): re-derives one kind's piece from what the player has chosen; a bool in x0 (mend_equip) */

enum {
    C_BOOL = 0x008, C_INT = 0x0c8, C_ENUM = 0x248, C_UINT = 0x788, C_STRING64 = 0x608,
    CN_COUNT = 0x08, CN_ENTRIES = 0x10, CN_TABLE = 0x18, CN_CAP = 0x24, CN_RING_CAP = 0x28, CN_RING = 0x30, CN_RING_CTR = 0x38,
    BOOL_SIZE = 0x18, INT_SIZE = 0x28, ENUM_SIZE = 0x38, S64_SIZE = 0x108, S64_TEXT = 0x68, S64_SLOT = 0x58,   /* (String64: entry, its text pointer, a ring slot) */
    E_RESET = 0x08, E_FILE = 0x10, B_DEFAULT = 0x15, B_CURRENT = 0x16, I_CURRENT = 0x1c,
    ST_COUNT = 0xc10, ST_ENTRIES = 0xc18, ST_TABLE = 0xc20, ST_CAP = 0xc2c, ST_SIZE = 0x20, STE_MEMBERS = 0x08, STE_MCAP = 0x14,
    MGR_SIZE = 0xd80,
    RESET_NEW_GAME = 8 | 16 | 32, RESET_TEMPORARY = 1 | 2 | 4 | 256,
    SLICES = 4,             /* a quarter of the flags is read each frame: every flag every 4 frames */
    APPLY_PER_FRAME = 16,
    INT_MAX_ITEM = 999,     /* the highest item count or counter the room may set: the game's counters show three digits */
    KEY_MAX = 15,           /* the most small keys of one dungeon the room may set (the most any dungeon has is 9) */
    CLOCK_MS = 2500,        /* progress/travel still require a recent native clock tick; body grace is separate */
    CHECK_FLAGS = 24,       /* Bool flags read both ways (the table, the game's getter) before a save is shared */
    RING_MAX = 0xFFFFF,     /* the most slots a ring can have: the queue word counts the slots taken in 20 bits */
};
#define SCENE_UNSEEN INT32_MIN   /* a story-scene flag's "last value" while the room keeps it this player's own: no value the game shows */
enum { SCENE_STORY = 1, SCENE_HINT = 2 };   /* what makes a progress flag this player's own unless the room shares scenes: a story scene's played flag, or a hint, tutorial or first-talk marker */

/* Struct and member hashes (MurmurHash3 of the names the game uses). */
#define S_POUCH 0x3da094e3u      /* item counts, one struct per item */
#define M_STOCK 0x22344481u      /* an item's count */
#define S_FIRST_GET 0xade0ef78u  /* "got it once" markers, one per item */
#define S_DUNGEON 0xf5a32cdcu    /* one struct per dungeon: map, compass, boss key, small keys */
#define M_SMALL_KEYS 0x1af87831u
#define M_GET_MAP 0x58aeb8fbu    /* members of a dungeon's struct the HUD's minimap and Map page show: IsGetMap, IsGetCompass, IsGetBossKey (the hashes of their names) */
#define M_GET_COMPASS 0xc7692e3fu
#define M_GET_BOSS_KEY 0x5fb83617u
#define S_CAPACITY 0xf80f8077u   /* wallet, bomb bag, quiver, seed bag, stick and nut capacities */
#define S_TREASURE_BOX 0xce0c4dfeu   /* IsTreasureBoxOpen: one saved Bool for each chest, which the game sets when the chest's event ends (the hash of the struct's name) */
/* The structs of the game's "seen it" markers, one saved Bool a hint, a tutorial or a person: Navi's hint balloons, the action guide's tutorial hints (one struct
   for "is new", one for "is done"), the first talk to each NPC and the special lines an NPC's own flow sets and asks (the hashes of the structs' names). Their members that
   nothing else reads are each player's own; for the special lines, the one flow that names a member by itself is not "something else". */
#define S_HINT_BALLOON 0x86b99550u
#define S_GUIDE_NEW 0x541947d0u
#define S_GUIDE_END 0x57f52eb8u
#define S_FIRST_TALK 0x81fb8547u
#define S_SPECIAL_TALK 0xab601492u   /* the lines a person says after a special first talk, which that person's own event flow sets and asks by the marker's full name */
#define F_RUPEES 0xa77921d7u
#define F_MAGIC_SIZE 0x12d63a97u
#define F_LIFT_GRADE 0x59979321u /* Enum: what Link can lift: None, Low, Middle, High */
#define F_EQUIP_OCARINA 0xb72cd3fcu /* String64: PlayerStatus.EquipOcarina, the ocarina D-pad Left takes out ("" until Link has one) */
#define F_OCARINA_FAIRY 0xb7df60f1u /* Int: PouchData.Item_Ocarina_Fairy.StockNum */
#define F_OCARINA_TIME 0x54e2a3d1u  /* Int: PouchData.Item_Ocarina_Time.StockNum */
/* The save's total play time, never reset by an area change. The former counter (0xe53eb6d1) was seconds in the
   current area: every area change reset it and was mistaken for loading another save. */
#define F_PLAY_CLOCK 0xe573f564u
#define F_LOADING 0xf5deef0au    /* Bool: a save is being loaded */
#define F_LIFE 0x31ab5580u       /* Int: PlayerStatus.Life, Link's life in quarter hearts (the game rewrites it from the player object's own word within a frame) */
#define F_CURRENT_MAP 0x1d6189dau /* String64: Sequence_CurrentBanc, the map Link is in */
#define BOSS_ASK 0xb05500a5u     /* the hash of the request apply() makes for the bosses' end sets (category COOP_CAT_N, as F_MAGIC_SIZE marks the meter's) */
#define GUARD_ASK 0xb05500a6u    /* the hash of the request apply() makes for the guard flags a game holds (category COOP_CAT_N, as BOSS_ASK) */
#define CAP_RUPEES 0x3b58ca14u   /* the capacity member of the wallet */

/* Scene changes in progress (Bool, not saved): nothing is read or written while one is set. */
static const uint32_t transition_flags[] = {0x9a9506e7, 0xf8633c7f, 0xf96989b6, 0xe19dfdd6};
static const uint32_t song_flags[] = {0x01c20002, 0xb492ac33, 0xd3f8bfcc, 0x165dd1ad, 0x03b3450e, 0x2b39dd4f, 0xdc0a0b54,
                                      0x49041ab9, 0x3fa63986, 0xc2fb95f4, 0x802a36a8, 0xd6320ba4, 0x5e86fb4d};
static const uint32_t heart_reward_flags[] = {0x6b8fc751, 0x1d1793e9, 0xb5127e75, 0xe41e1597, 0x98ca7aab, 0xf1891f6e,
                                              0x3f43245b, 0x1657d7d8, 0xa666baa8, 0x5ff7aa30, 0xf2fab510};
/* Flags that say where ONE player is in a boss fight, not what the group has done (the door shut behind whoever went in, the
   arena's floor as the fight starts): shared, they shut the boss door on a player who is still outside it (players of another
   co-op were locked out of the Deku Tree's boss room that way). Saved Bools like the rest, so no mark of the game tells them
   apart: six, of five dungeons. And what one player's own game owns: Link's age (Sequence_IsChildhood, a saved Bool that
   STARTS true, so an adult is "changed from its default"): shared, it made every child player adult at the accept while the
   map stayed the child's (bw-after-burst-apart: B's log "applied progress cea220d3 = 0", its state "age adult" in
   KokiriForest_Child), and a player's age is his own to change (the Temple of Time's event, the Debug tab's age row). */
/* And a flag the game sets and clears again is not progress. Sixty more saved Bools, each about ONE player: where he stands (a
   room graph's area or sensor nodes set the flag as Link comes and goes and clear it as he leaves, and only that player's own event
   reads it, no room graph), what his own game is fighting, that his try failed or was reset, the refill of a pot that comes back
   for the player who has none, or what the game's own logic sets and clears (Malon's, the Kokiri guards'). Shared, one player's "Link stands here" lands in the others' games (the other co-op's report 108: one
   player's Song of Time event took the other Link's side of the block). They are saved Bools like the rest, reset 8, file 0, default
   0 in the game's list, so classify would share every one and no mark of the game tells them apart: they are listed, by the hash
   of the name the game uses (docs/coop.md names the groups and credits the project whose findings they are, and tests/oot_coop_test.c
   hashes every name again). What a graph sets both ways for the room (switches, fires, air walls, lifts) is the room's state and
   stays shared. The eight flags of a Great Fairy fountain's visits are listed after them: not a flag set and cleared again, but the
   record of a visit that only the player who made it has made. The list is part of the table, so of the schema: a game with another
   list does not merge with this one. */
static const uint32_t unshared_flags[] = {
    /* where one player stands in a boss fight (6) */
    0xe44433dc, 0x88b1b922, 0xf0adbc2e, 0x3822d87a, 0x8046b089, 0x0d94327f,
    /* Link's age, Sequence_IsChildhood */
    0xcea220d3,
    /* places: where one player stands, set and cleared by a room graph's area and sensor nodes (28) */
    0xece4e747,   /* ForestTemple_IsInFallingCeilingRoom */
    0xaa70c440,   /* ForestTemple_IsLeftOfTimeBLock */
    0x4777f331,   /* BottomOfTheWell_Level_Room_01_InTheCenterArea */
    0xc6a4aa65,   /* BottomOfTheWell_Level_Room_01_InTheDivingArea */
    0x99da5f45,   /* BottomOfTheWell_Level_Room_01_InTheReturnArea */
    0x5601772d,   /* BottomOfTheWell_Level_Room_09_NearRock */
    0x7d1f6539,   /* DodongoCavern_Room10_PlayerOutOfRoom */
    0x6aaaf7d2,   /* FireTemple_Room04_IsAtCorrectArea */
    0xbfe66553,   /* FireTemple_Room12_IsAtCorrectArea */
    0x7c5d6ee1,   /* ForestTemple_Room08_ClimbIvy_Near */
    0xef8de0e5,   /* GerudoTrainingGround_Dungeon_Room03_InSecretRoom */
    0xfe3d998c,   /* GerudoTrainingGround_Dungeon_Room08_InSecretRoom */
    0x111201d5,   /* IceCavern_Room01Demo_Far */
    0xf99477ee,   /* InsideJabuJabuBelly_Room09_TBoxNearRuto */
    0xc3cf4176,   /* InsideJabuJabuBelly_Room12_TBoxNearRuto */
    0xd0440e02,   /* InsideJabuJabuBelly_Room14_IsNearGimmick */
    0xafd95a4a,   /* InsideJabuJabuBelly_Room14_PlayerIsUnder */
    0x3d1102e5,   /* InsideJabuJabuBelly_Room18_IsInHiddenArea */
    0xe27b79a0,   /* InsideTheDekuTree_RoomA_NearScaffold */
    0x645bf023,   /* ShadowTemple_Level_Room_09_Away */
    0x89758470,   /* ShadowTemple_Level_Room_13_PlayerPosCheck */
    0x9121e5ba,   /* SpiritTemple_LevelRoom_02_PlayerPosChange1_2 */
    0x58b66e09,   /* SpiritTemple_LevelRoom_02_PlayerPosChange2 */
    0x1632014b,   /* SpiritTemple_LevelRoom_02_PlayerPosChange2_2 */
    0x2ea866dc,   /* SpiritTemple_Level_Room_02_PlayerPosChange1 */
    0x833295b6,   /* SpiritTemple_Room16_PlayerPosCheck */
    0xc0f55710,   /* WaterTemple_Room00_Switch_NearThePlatform */
    0x2f3bb3de,   /* WaterTemple_Room00_Switch_NearTheShutter */
    /* the same kind by the other co-op's words for "one player alone" (IsPlayerIn, InBattle, DoorSide, RightSide, InTheWater): the
       Water Temple's Dark Link room, two rooms' sides, the Well's water source (7) */
    0x3b9398e7,   /* WaterTemple_IsPlayerInDarkLinkRoom */
    0x127c57f8,   /* WaterTemple_DarkLink_InBattle */
    0x670a179c,   /* WaterTemple_DarkLinkRoom_DoorSide */
    0x3ff7a89a,   /* WaterTemple_DarkLinkRoom_RightSide */
    0xe1006e4c,   /* WaterTemple_Room02_IsRightSide */
    0xa0c0e173,   /* IceCavern_Room07_RightSide */
    0x15c45ec4,   /* BottomOfTheWell_Level_Room_01_InTheWaterSource */
    /* records of one player's failed or reset try, set by a room graph and read by none (5) */
    0xf0368aad,   /* InsideTheDekuTree_RoomK_Failure */
    0x55e67eba,   /* FireTemple_Room08_SwitchWasReset */
    0x92ac81e8,   /* FireTemple_Room10_SwitchWasReset */
    0x0e86f3db,   /* FireTemple_Room13_SwitchWasReset */
    0xe5ba1fc5,   /* InsideGanonCastle_Dungeon_Room08_CandleWasReset */
    /* room Bools of a graph's unnamed gimmicks that are one player's own (15): the game's list has the hash and keeps the name in
       its struct AutogenGameDataLogicNode, none of its own, so each says what it is and where */
    0x85dc97ff,   /* Bottom of the Well: a refill respawn */
    0x9c7297e5,   /* Bottom of the Well: a refill respawn */
    0xbf6652d9,   /* Bottom of the Well: a refill respawn */
    0xaecf3cfe,   /* Dodongo's Cavern: a gossip stone's fairy */
    0xbd902a5b,   /* Forest Temple: a refill respawn */
    0x58445aa7,   /* Gerudo Training Ground: a refill respawn */
    0xcfcfd932,   /* Gerudo Training Ground: a refill respawn */
    0x9de51737,   /* Ganon's Castle: one player walked into an area */
    0x21958973,   /* Deku Tree: a refill respawn */
    0xfe6d1779,   /* Deku Tree: a refill respawn */
    0x0fa9d971,   /* Shadow Temple: a refill respawn */
    0x20062808,   /* Shadow Temple: a refill respawn */
    0x47c1b028,   /* Shadow Temple: a refill respawn */
    0x695215f6,   /* Shadow Temple: a refill respawn */
    0x186adf43,   /* Spirit Temple: a refill respawn */
    /* flags the game's own logic sets AND clears again (5): Malon's appearance in the market and at the castle, the Kokiri guards of the
       forest, the Lost Woods and the forest exit. A 1 raised in one game stays in the room's registers (the merge only raises), and a game
       that cleared it itself gets it back when its register is filled from the room at its next load */
    0x291f87b2,   /* IsMalonAppear_Market */
    0xfd1b310e,   /* IsMalonAppear_HyruleCastleSecondTime */
    0xc6724c2e,   /* KokiriForest_Npc_Kokiri_Blocker */
    0xa1eb22e6,   /* LostWood_Npc_Kokiri_Blocker */
    0xf0fde374,   /* KokiriForest_Npc_Kokiri_007_Child_Blocker */
    /* a Great Fairy fountain's visits (8), each one player's own record of the visits he made (the other co-op's issue 244 keeps them with
       each game): the first meeting, the flag named for no magic at Din's Fire demo, the five meetings, the completion message. Shared,
       a game would take the record of a visit it never made. Co-op version 8 (r25) carries the change: no build of it had been released */
    0x508b472d,   /* GreatFairy_MeetFirst */
    0xccb86260,   /* GreatFairy_HasNoMPOnDinDemo */
    0x9cfe9836,   /* Meet_GreatFairy_01 */
    0xf8106300,   /* Meet_GreatFairy_02 */
    0x3ff29ed3,   /* Meet_GreatFairy_03 */
    0x732acbf1,   /* Meet_GreatFairy_04 */
    0xbe878637,   /* Meet_GreatFairy_05 */
    0x2fe03182,   /* Meet_GreatFairy_CompleteMessage */
};

/* A boss that was beaten is one set for the room (docs/coop.md, "A beaten boss"). What the game's own end of a boss fight sets (read from the player's
   own data: the boss's death setting, an event flow, sets the saved Bools below, plays the boss's outro and raises the dungeon's quest to its step) is the
   boss's END SET, and a game that did not fight is given all of it or none:
   - proof: the saved Bools the death flow sets (the dungeon's death setting played, the outro played, a defeat flag where there is one), each with the
     value the end leaves it at (1, or 0 for one that starts true). They stay in the table, so the room carries them like any progress, but this game
     takes them as a set: progress_write holds each one back (boss_hold) and boss_apply writes them with the rest, once every one is here;
   - members: the rest of the end set (the intro played, the arena's ground, the appear flag back to 0), in no register: they come with the proof;
   - fight: what only the fight and the warp set (the door that shut, the arena's lighting, the setting of the fight's start played, the warp's events):
     each game's own, in no register, never written. The six flags the line kept out for the fights are among these and members;
   - the quest's step Enum, Step_<quest>, raised to end from a step before it (steps lists the Enum's enumerators in the game's order, by the hash
     of each name); at or after end, or Complete, it is left alone.
   No heart container flag is in any list: the one the data names (InsideTheDekuTree_Heart_Container_Obtained) is among heart_reward_flags, the data names none for the
   others (their placements carry no flag: per-object flags this layer does not write), so a game given the set still finds its own container and takes it itself.
   The flags' names are in the comments; the lists are the player's own GameDataList read in place (all saved Bools, reset by a new game, file 0), and
   tests/oot_coop_boss_checks.h hashes each name again. Nothing of the game's data is in the source but these hashes. */
enum { BOSS_N = 8, BOSS_PROOF = 3, BOSS_MEMBERS = 3, BOSS_FIGHT = 8, BOSS_STEPS = 21 };
typedef struct { uint32_t hash; uint8_t end; } BossFlag;
typedef struct {
    const char *name, *scene;       /* the boss, and the map its dungeon is (Sequence_CurrentBanc) */
    uint32_t quest, end;            /* the quest's step Enum, and the hash of the step name the end of the fight leaves it at */
    unsigned end_at;                /* the end step's place in steps */
    uint32_t steps[BOSS_STEPS];     /* the Enum's enumerators in the game's order (0 after the last) */
    BossFlag proof[BOSS_PROOF], members[BOSS_MEMBERS];   /* (hash 0 after the last) */
    uint32_t fight[BOSS_FIGHT];
} BossSet;
static const BossSet boss_sets[BOSS_N] = {
    /* Queen Gohma (InsideTheDekuTree): Step_Get_StoneOfForest, the steps
       NotReady, Ready, GoInside, MeetBoss, GoToBossRoom, DefeatBoss, GoToWarpPoint, Complete */
    {"Gohma", "InsideTheDekuTree", 0x7d776b61, 0xd52b1014, 6,
     {0x57b849f0, 0x17bfaa46, 0xd6266e42, 0xebe0b5b7, 0xb5df43cb, 0x576277fa, 0xd52b1014,
      0x4c0a63f4},
     {{0x6b093b51, 1},   /* Gohma_DefeatBoss */
      {0x3419ccb3, 1},   /* HavePlayedEvent.InsideTheDekuTree_BossDie */
      {0x5882768c, 1}},   /* HavePlayedEvent.Dm_Deku_BossOut */
     {{0x00c0a2f6, 1}},   /* HavePlayedEvent.Dm_Deku_BossIn */
     {0x3d5c0bad,   /* Gohma_IsLightingForBattle */
      0x88b1b922,   /* InsideTheDekuTree_BossArea_ChangeENVForBoss */
      0xe44433dc,   /* InsideTheDekuTree_BossArea_ShutIn */
      0x6eef10c6,   /* HavePlayedEvent.InsideTheDekuTree_BossAppear */
      0xffde6400,   /* HavePlayedEvent.InsideTheDekuTree_BossArea_ShutIn */
      0x7f08acdb,   /* HavePlayedEvent.Dm_Deku_0003 */
      0x66b97a4a,   /* HavePlayedEvent.InsideTheDekuTree_BossArea_Warp */
      0x1776df84}},   /* HavePlayedEvent.Dm_Deku_0010 */
    /* King Dodongo (DodongoCavern): Step_Get_StoneOfFire, the steps
       NotReady, Ready, KakarikoVillageNpc, KakarikoVillageLetter, DeathMtTrailIn, DeathMtTrailNpc, GoronCityIn,
       GoronCityDarniaroomNpcTalk01, GoronCityDarniaroomOpen, GoronCityDarniaTalk, DarniaRoomKokiriTalk, KokiriForestNPCTalk,
       KokiriForestFire, KokiriForestIn, SariaMelodyGet, SariaMelodyPlay, DodongoCavernOpne, DungeonStart, BossBattle, EscapeDungeon,
       Complete */
    {"Dodongo", "DodongoCavern", 0x1002b466, 0x3ecd8c01, 19,
     {0x57b849f0, 0x17bfaa46, 0x4011c4aa, 0x4d329ec9, 0x1d5e4b01, 0xf05c8740, 0x4968c687,
      0x49a9bc8c, 0xe4167a6a, 0xfa1d363a, 0xdf107a36, 0xf8649356, 0x70e44053, 0xfef39213,
      0x19e79ac0, 0xc9879474, 0x1dfb4ab5, 0x22a0fc04, 0xb83d269b, 0x3ecd8c01, 0x4c0a63f4},
     {{0xc1df671e, 1},   /* HavePlayedEvent.Get_StoneOfFire_DefeatBoss */
      {0x764b65d6, 1}},   /* HavePlayedEvent.Dm_DodongoCave_BossOut */
     {{0xa3003ce0, 1},   /* HavePlayedEvent.Dm_DodongoCave_BossIn */
      {0x8046b089, 1},   /* DodongoCavern_BossGroundChange */
      {0xe7922fed, 0}},   /* Enemy_DungeonBoss_Dodongo_BossAppear */
     {0xe7922fed,   /* Enemy_DungeonBoss_Dodongo_BossAppear */
      0x8046b089,   /* DodongoCavern_BossGroundChange */
      0x7653b7e0}},   /* HavePlayedEvent.Get_StoneOfFire_AppearBoss */
    /* Barinade (InsideJabuJabuBelly): Step_Get_StoneOfWater, the steps
       NotReady, Ready, Step01, Step02, Step03, Step03_Impa, Step04, Step05, Step05_01, Step06, Step07, Step08, Step09, Step10, Step11,
       Step12, Step13, Step13_01, Step14, Complete */
    {"Barinade", "InsideJabuJabuBelly", 0x5bca02a6, 0x84be6ff1, 18,
     {0x57b849f0, 0x17bfaa46, 0xeb62add9, 0x0e5afad8, 0x6f917dfe, 0x8b4b69e2, 0x27f660fe,
      0x5cde171f, 0xec4c4a24, 0x21d6fa38, 0xee867c27, 0xa594ed54, 0x5daeca58, 0x0be69809,
      0x02428c32, 0xc25a29d8, 0x2f0ed242, 0xa6447454, 0x84be6ff1, 0x4c0a63f4},
     {{0xc930ec0e, 1},   /* HavePlayedEvent.Get_StoneOfWater_DestroyBoss */
      {0x8ad33d7f, 1}},   /* HavePlayedEvent.Dm_InsideJabu_Jabu_BossOut */
     {{0x5c3d744e, 1}},   /* HavePlayedEvent.Dm_InsideJabu_Jabu_BossIn */
     {0x234d84c4}},   /* HavePlayedEvent.Get_StoneOfWater_BossAppear */
    /* Phantom Ganon (ForestTemple): Step_SageOfForest, the steps
       NotReady, Ready, Step01, Step02, Step03, Step04, Step05, Step06, Step06_1_0, Step06_1_1, Step06_1_2, Step06_2, Step07, Step08,
       Step09, Complete */
    {"PhantomGanon", "ForestTemple", 0xa9632cca, 0x5daeca58, 14,
     {0x57b849f0, 0x17bfaa46, 0xeb62add9, 0x0e5afad8, 0x6f917dfe, 0x27f660fe, 0x5cde171f,
      0x21d6fa38, 0x40794ca8, 0x277efd68, 0xe34876d6, 0xf03e3072, 0xee867c27, 0xa594ed54,
      0x5daeca58, 0x4c0a63f4},
     {{0x7a50372a, 1},   /* HavePlayedEvent.ForestTemple_SageOfForest_PhantomGanonDefeat */
      {0xda2c0485, 1},   /* HavePlayedEvent.Dm_ForestTemple_BossOut */
      {0x94a743fb, 0}},   /* SageOfForest_IsBefore_Step08 (starts true) */
     {{0x06c2973a, 1}},   /* HavePlayedEvent.Dm_ForestTemple_BossIn */
     {0xd99e718a,   /* ForestTemple_SageOfForest_BossAppearance */
      0x9d5dc65e}},   /* HavePlayedEvent.ForestTemple_SageOfForest_PhantomGanonAppearance */
    /* Volvagia (FireTemple): Step_SageOfFire, the steps
       NotReady, Ready, StopDaruniaJr, TalkDaruniaJr, MoveStatue, EnterCrater, MeetSheik, EnterTemple, MeetDarunia, GetBossKey, MeetBoss,
       DefeatBoss, GoToWarpPoint, Complete */
    {"Volvagia", "FireTemple", 0xeea87aec, 0xd52b1014, 12,
     {0x57b849f0, 0x17bfaa46, 0xa4c817b4, 0x570698a8, 0xb489ca02, 0x76464840, 0xd29ec1c0,
      0x2a0e89c3, 0x961c1579, 0x0f0f0d43, 0xebe0b5b7, 0x576277fa, 0xd52b1014, 0x4c0a63f4},
     {{0xe8a30d2a, 1},   /* Volvagia_TemporaryDelete */
      {0x19b706f1, 1},   /* HavePlayedEvent.SageOfFire_DefeatBoss */
      {0x9aed592a, 1}},   /* HavePlayedEvent.Dm_FireTemple_BossOut */
     {{0xdfe6ba57, 1},   /* HavePlayedEvent.Dm_FireTemple_BossIn */
      {0x0d94327f, 1},   /* FireTemple_BossGroundChange */
      {0xb0d64502, 0}},   /* Enemy_DungeonBoss_Volvagia_BossAppear */
     {0xb0d64502,   /* Enemy_DungeonBoss_Volvagia_BossAppear */
      0x0d94327f,   /* FireTemple_BossGroundChange */
      0xbda88571}},   /* HavePlayedEvent.SageOfFire_BossAppear */
    /* Morpha (WaterTemple): Step_SageOfWater, the steps
       NotReady, Ready, Step00, Step01, Step03, Step04, Step05, Step06, Step07, Step07_00, Step07_1, Step07_1_Safety, Step07_2, Step08,
       Complete */
    {"Morpha", "WaterTemple", 0x560a64af, 0xa594ed54, 13,
     {0x57b849f0, 0x17bfaa46, 0x98635bad, 0xeb62add9, 0x6f917dfe, 0x27f660fe, 0x5cde171f,
      0x21d6fa38, 0xee867c27, 0xfb707ef9, 0x23c23c52, 0x144bdea0, 0xb6355e0c, 0xa594ed54,
      0x4c0a63f4},
     {{0xcbcb98fc, 1},   /* Morpha_DeleteWater */
      {0x4a9f3392, 1},   /* HavePlayedEvent.Demo_SageOfWater_BossDefeat */
      {0x65f3ba2e, 1}},   /* HavePlayedEvent.Dm_WaterTemple_BossOut */
     {{0xfe39c09c, 1}},   /* HavePlayedEvent.Dm_WaterTemple_BossIn */
     {0xfa2798b1,   /* WaterTemple_Room23_LightSwitch (starts true) */
      0x713abc8f}},   /* HavePlayedEvent.Demo_SageOfWater_BossAppears */
    /* Bongo Bongo (ShadowTemple): Step_SageOfShadow, the steps
       NotReady, Ready, GoToDungeon, GotGlassTruth, GetGlassTruth, MeetBoss, BattleOnShip, BeforeBossRoom, DefeatBoss, GoToWarpPoint,
       Complete */
    {"BongoBongo", "ShadowTemple", 0x7a91dbd5, 0xd52b1014, 9,
     {0x57b849f0, 0x17bfaa46, 0xf3b75b4a, 0x6a0e9e21, 0xc83991ec, 0xebe0b5b7, 0xe5463507,
      0x50d665b4, 0x576277fa, 0xd52b1014, 0x4c0a63f4},
     {{0x6f8c3f4d, 1},   /* HavePlayedEvent.ShadowTemple_BossWin */
      {0x3dfbf016, 1}},   /* HavePlayedEvent.Dm_ShadowTemple_BossOut */
     {{0x9789a176, 1}},   /* HavePlayedEvent.Dm_ShadowTemple_BossIn */
     {0xf0adbc2e,   /* ShadowTemple_Level_StartBossBattle */
      0x64eabea6,   /* HavePlayedEvent.ShadowTemple_BossAppear */
      0x24c35501,   /* HavePlayedEvent.ShadowTemple_BossArea_Warp */
      0x1960bfaf,   /* HavePlayedEvent.Dm_ShadowTemple_0020 */
      0xd044d7f8}},   /* HavePlayedEvent.ShadowTemple_BossRoomIn_AfterBossWin */
    /* Twinrova (SpiritTemple): Step_SageOfSpirit, the steps
       NotReady, Ready, Step01, Step02, Step03, Step04, Step05, Step05_01, Step05_02, Step05_03, Step06, Step07, Step07_pre00, Step07_00,
       Step08, Step08_01, Step09, Step09_01, Step10, Complete */
    {"Twinrova", "SpiritTemple", 0x19189e9d, 0x0be69809, 18,
     {0x57b849f0, 0x17bfaa46, 0xeb62add9, 0x0e5afad8, 0x6f917dfe, 0x27f660fe, 0x5cde171f,
      0xec4c4a24, 0x1281a968, 0x4236a72e, 0x21d6fa38, 0xee867c27, 0x3ef71c9d, 0xfb707ef9,
      0xa594ed54, 0xd677164b, 0x5daeca58, 0xd2f8add5, 0x0be69809, 0x4c0a63f4},
     {{0x0a789ead, 1},   /* HavePlayedEvent.SageOfSpirit_BossEnd */
      {0x9c48fb26, 1}},   /* HavePlayedEvent.Dm_SpiritTemple_BossOut */
     {{0xae65c8f6, 1}},   /* HavePlayedEvent.Dm_SpiritTemple_BossIn */
     {0xfadc6f48,   /* SageOfSpirit_BossIn */
      0xb1c575c1,   /* HavePlayedEvent.SageOfSpirit_BossStart */
      0x97cda54b,   /* HavePlayedEvent.SageOfSpirit_BossChange */
      0x8191398d,   /* HavePlayedEvent.Dm_SpiritTemple_0030 */
      0xc2a38cd0}},   /* SageOfSpirit_DungeonBoss_KotakeKoume_Off */
};

/* A flag of a boss's fight or end set that no register carries (the fight's own, and the end set's besides its proof): never sent, never taken. */
static int boss_own(uint32_t h) {
    for (unsigned b = 0; b < BOSS_N; b++) {
        for (unsigned i = 0; i < BOSS_MEMBERS && boss_sets[b].members[i].hash; i++)
            if (boss_sets[b].members[i].hash == h) return 1;
        for (unsigned i = 0; i < BOSS_FIGHT && boss_sets[b].fight[i]; i++)
            if (boss_sets[b].fight[i] == h) return 1;
    }
    return 0;
}

/* The boss whose proof a flag is, and its place in that proof (bit); -1 when it is none's. */
static int boss_proof_of(uint32_t h, unsigned *bit) {
    for (unsigned b = 0; b < BOSS_N; b++)
        for (unsigned i = 0; i < BOSS_PROOF && boss_sets[b].proof[i].hash; i++)
            if (boss_sets[b].proof[i].hash == h) return *bit = i, (int)b;
    return -1;
}

/* A dungeon's guard flags. In a dungeon a room's own switch, eye or cleared mark starts the room's event through an actor of the room that asks for it, and the room's logic
   deletes that actor (or shuts an AND gate on its trigger) once a saved Bool of the room says the event is done: these forty-three Bools, of eight dungeons, are such flags.
   They are shared like any progress, and a game that was inside the dungeon when another player's flag arrived lost the actor its own switch needed: the room's own change was
   not made and its eye started nothing (the other co-op's issue 129, where the ladder of the Deku Tree's slingshot room stayed up). So a game holds one the room gives it
   while it is inside the dungeon that owns it (the map's name, Sequence_CurrentBanc, is the dungeon's: guard_scenes) and sets it, by the game's own setter, once it is outside
   (guard_apply, asked by apply through the progress ticket as the bosses' end sets are); one that arrives while the game is in another map is set at once, as it always was.
   The list is the other co-op's finding (docs/coop.md, "Findings used, no code taken"): its tools name these flags from the game's own room logic. Each is a saved Bool, reset
   by a new game, file 0, default 0 in the player's own flag list (read there), and tests/oot_coop_guard_checks.h hashes each name again. The list is not part of the schema:
   what a game does with a value it is given is its own, and the flags are carried as before. docs/coop.md, "A dungeon's guard flags". */
enum { GUARD_N = 43, GUARD_SCENES = 8 };
typedef struct { uint32_t hash; uint8_t scene; } GuardFlag;   /* scene: the place in guard_scenes of the dungeon that owns the flag */
static const char *const guard_scenes[GUARD_SCENES] = {"FireTemple", "ForestTemple", "GerudoTrainingGround", "InsideGanonCastle", "InsideJabuJabuBelly", "InsideTheDekuTree",
                                                       "SpiritTemple", "WaterTemple"};
static const GuardFlag guard_flags[GUARD_N] = {
    {0xfde7f2be, 0},   /* FireTemple_FireStair_First_WasOn */
    {0x44e03b0d, 0},   /* FireTemple_FireStair_Second_WasOn */
    {0x52c99edc, 0},   /* FireTemple_Room14_HammmerStair_Complete */
    {0x1e0ce831, 1},   /* ForestTemple_Room02_GoldEyeSwitch_On */
    {0xeb6e7c9e, 1},   /* ForestTemple_Room07_Cleard */
    {0x2662855d, 1},   /* ForestTemple_Room08_EyeSwitch_Clear */
    {0x36ff4d30, 1},   /* ForestTemple_Room15_Cleard */
    {0x34525d96, 2},   /* GerudoTrainingGround_Dungeon_Room00_EyeSwitch */
    {0x9961be86, 2},   /* GerudoTrainingGround_Dungeon_Room03_StepSwitch */
    {0xc290227a, 2},   /* GerudoTrainingGround_Dungeon_Room04_StoneStatue */
    {0xbaf13261, 2},   /* GerudoTrainingGround_Dungeon_Room05_StepSwitch */
    {0x77a2b4c5, 2},   /* GerudoTrainingGround_Dungeon_Room06_Fire */
    {0x108dfa5a, 2},   /* GerudoTrainingGround_Room10_EyeSwitchTBox */
    {0x87af57b7, 3},   /* InsideGanonCastle_Dungeon_Room03_StepSwitch */
    {0x79c94a4f, 3},   /* InsideGanonCastle_Dungeon_Room06_HmmerSwitch */
    {0x2bd3636f, 3},   /* InsideGanonCastle_Dungeon_Room08_HummerSwitch */
    {0x7126a506, 3},   /* InsideGanonCastle_Dungeon_Room08_StepSwitch */
    {0xd02ce38b, 3},   /* InsideGanonCastle_Dungeon_Room17_HitSwitch_Bombchu */
    {0x7e05d77e, 3},   /* InsideGanonCastle_Dungeon_Room17_SolarSwitch */
    {0x3efe21f5, 3},   /* InsideGanonCastle_Dungeon_Room17_SolarSwitch_Fake01 */
    {0x97d55535, 3},   /* InsideGanonCastle_Dungeon_Room17_SolarSwitch_Fake02 */
    {0xec68ae57, 3},   /* InsideGanonCastle_Dungeon_Room17_SolarSwitch_Fake03 */
    {0x73b398db, 4},   /* InsideJabuJabuBelly_Gimmick_Onswitch_first */
    {0x6c3100bf, 4},   /* InsideJabuJabuBelly_Room01_LiftMoveDown_GimmickClear */
    {0xf44b79ed, 4},   /* InsideJabuJabuBelly_Room14_PlayedSwitchEvent_Lower */
    {0xf036b3a1, 4},   /* InsideJabuJabuBelly_Room14_PlayedSwitchEvent_Upper */
    {0x77279a83, 5},   /* InsideTheDekuTree_RoomC_Cleared */
    {0x6fb4f455, 5},   /* InsideTheDekuTree_RoomD_StepSwitch_On_01 */
    {0xc90d4ed1, 5},   /* InsideTheDekuTree_RoomF_Cleared */
    {0x8d2b85ef, 5},   /* InsideTheDekuTree_RoomG_WaterLevel */
    {0x90629ec0, 4},   /* Insidejabujabu_Gimmick_Room7Event */
    {0x2d748eb5, 4},   /* Insidejabujabu_Room0_Cleared */
    {0xeddaa0bd, 4},   /* Insidejabujabu_Room14_Cleared */
    {0x695a1137, 4},   /* Insidejabujabu_Room5_Cleared */
    {0xf2a61eb8, 6},   /* SpiritTemple_Room03_BoardNet_On */
    {0x392e5cd9, 6},   /* SpiritTemple_Room07_TBox_On */
    {0x834c77fa, 6},   /* SpiritTemple_Room10_Unlocked */
    {0xbfc10905, 6},   /* SpiritTemple_Room19_LightSwitch_On_01 */
    {0xefdf00a1, 6},   /* SpiritTemple_Room19_LightSwitch_On_04 */
    {0xbc8d4ca2, 6},   /* SpiritTemple_Room30_Floor_On */
    {0x79d251c2, 6},   /* SpiritTemple_Room32_TBox_On */
    {0x236cee78, 7},   /* WaterTemple_Room02_00 */
    {0xd6ed78c9, 7},   /* WaterTemple_Waterlevelrise_Room06 */
};

/* Story-scene flags (host/coop_scenes.h) that the game's own CODE reads, named there by their hashes, which no file of the game's data holds
   (the list the data's names make cannot see them): the day clock's stepping, the opening, an actor's start state, a table of story progress,
   the pause map's markers, a record of progress, Navi's hints. Something depends on each, as on the flags the data names, so they stay shared
   whatever the room's rule for story scenes says. Found by reading the game's code for each played flag's hash, as a constant, as a member of
   the played-flag struct and in one table of hashes; a read whose hash the code makes at run time is not found. */
static const uint32_t code_read_scenes[] = {0x0dcdd8ed, 0x15b67d0e, 0x19984997, 0x1f1ea94d, 0x2e91309b, 0x42f2a2b5, 0x44ca113d, 0x47607f90, 0x48d0a2b4,
                                            0x60992704, 0x6c763708, 0x78525c68, 0x78a420f6, 0xa8bf4fdd, 0xac8176c5, 0xace7885f, 0xe9235fd3, 0xf66ceb94};
/* The kinds of "seen it" marker as the scene list needs them (host/coop_scenes.h: CoopSceneFiles.kinds). */
static const CoopSceneKind seen_kinds[] = {{S_HINT_BALLOON, 28, 0}, {S_GUIDE_NEW, 17, 0}, {S_GUIDE_END, 17, 0}, {S_FIRST_TALK, 10, 0}, {S_SPECIAL_TALK, 18, 1}};   /* (each struct's hash, the length of its name, and whether the one flow that names a member is its own) */
/* Members of those structs that the game's own CODE reads by their hashes, which no file of the game's data names (the map's icon of a shop appears once the shop's keeper has
   been talked to): shared whatever the room's rule says, as the flags the data names are. Found as the story scenes' were, by reading the code for each member's hash as a
   constant in a function that holds its struct's handle; a read whose hash the code makes at run time (an NPC's own first-talk test) is the marker's own and not listed. */
static const uint32_t code_read_hints[] = {0x5aaf665c,
                                            /* the special lines that a BoolExp program of the game's flag list or its code reads (7): most are also named by another file, three are named by their own flow alone */
                                            0x7742091f, 0xb8c0d92b, 0x43351858, 0x87fb0ec1, 0x6a848145, 0x19dadb95, 0x58bc20c6};
/* PlayerStatus.LiftGrade's values (the hashes of their names, None to High) and the strength items that give Low, Middle and
   High: the Goron's Bracelet, the Silver and the Golden Gauntlets (their counts). */
static const uint32_t lift_values[] = {0xb6eede09, 0xd9e40095, 0xb6a1ccdf, 0x165af889};
static const uint32_t lift_items[] = {0xd1317941, 0x0012b8c0, 0x40ae1183};
static const uint32_t quest_counts[] = {0x692d57cb, 0x5ce254a6, 0x0151a68f, 0x0c7a5fd0, 0x204d2063, 0x235c7d9a,
                                        0xcbd1e58c, 0x7d69ad47, 0xb8e3bf45, 0xf3b14ce2, 0xfeb4d56b};
static const uint32_t own_counts[] = {0x07f10aaf, 0x0165e7ca, 0x51d89ef0, 0x07de3e6f, 0x58c9bc78, 0xa862d276, 0x2815c82a,
                                      0x897cf7eb, 0x919ea324, 0x5c41a6b1, 0xded8e8d3, 0x24596e8e, 0xb6ca6093, 0x6be5c3b0,
                                      0x7e607033, 0x0e94a8df, 0xfc508da7, 0xb5c10899, 0x47b2d775, 0xf046629e, 0x96459cd3,
                                      0x924e9a46, 0xf5e647da, 0x486c59a4, 0x20820479, 0x396a5c02, 0x8d02f5ea,
                                      0x600e29eb, 0x51ec97b3, 0x04735978};
/* Ammunition counts and the capacity member that caps each (0: none known). */
static const struct { uint32_t count, cap_member; } ammo[] = {
    {0xdb1bcd4f, 0xc0f40041}, {0xdf7c517a, 0}, {0x518ec74b, 0x59663556}, {0xf30d9f54, 0x83d2e406},
    {0x5fadf7fc, 0x483d0f84}, {0xb9494411, 0xf9e54315}, {0xb003124d, 0},
};

static int in_list(const uint32_t *list, size_t n, uint32_t h) {
    for (size_t i = 0; i < n; i++)
        if (list[i] == h) return 1;
    return 0;
}
#define COOP_FLAG_IN(list, h) in_list(list, sizeof list / sizeof list[0], h)

typedef struct {
    uint32_t hash;
    uint8_t is_int, cat, inv, scene;   /* scene: SCENE_STORY (a story-scene flag) or SCENE_HINT (a hint, tutorial or first-talk marker): host/coop_scenes.h; progress that is each player's own unless the room shares scenes */
    uint8_t hud;            /* a dungeon's map, compass or boss key (Bool): the HUD screen shows what the room set only after the game's refresh of it (hud_note) */
    uint8_t chest;          /* a chest's own flag (a member of the struct S_TREASURE_BOX): its turning on in this game is the end of the chest's event (chest_opened) */
    uint8_t room_set;       /* a chest flag: the room's set of it was handed to the game and its turning on has not been seen yet, so that turning on is not this player's own opening */
    uint32_t max;           /* the highest register value the room may set: 1 for a Bool, KEY_MAX or INT_MAX_ITEM for an Int */
    int32_t last;           /* the raw value last reported */
    uint64_t addr;          /* the entry */
    uint64_t cap_addr;      /* a pool counter's capacity entry (Int), 0 none */
} GFlag;

/* A set of hashes (open addressing, 0 empty, cap a power of two), for the struct memberships while the table is built. */
typedef struct { uint32_t *h; unsigned cap; } HSet;
static void hset_add(HSet *s, uint32_t h) {
    if (!h || !s->h) return;
    unsigned i = h & (s->cap - 1), k = 0;
    while (s->h[i] && s->h[i] != h && ++k < s->cap) i = (i + 1) & (s->cap - 1);
    if (k < s->cap) s->h[i] = h;
}
static int hset_has(const HSet *s, uint32_t h) {
    if (!h || !s->h) return 0;
    unsigned i = h & (s->cap - 1);
    for (unsigned k = 0; s->h[i] && k < s->cap; k++, i = (i + 1) & (s->cap - 1))
        if (s->h[i] == h) return 1;
    return 0;
}
/* The struct memberships the classification asks about. */
typedef struct { HSet first_get, pouch, keys, capacity, hud, hints, chests; const CoopScenes *scenes; } Sets;

typedef struct { uint32_t hash; int32_t value; uint32_t frame; int done; } TestSet;
enum { PUB_CONTRIBUTORS = 24 };
enum { ST_UNSEEN, ST_STARTING, ST_OFF, ST_ON };

static struct {
    int state;              /* ST_*: the present's one read (atomic) */
    int on;                 /* progress sync is on (atomic: sync_on, on the game thread or the co-op thread) */
    int probe, trace;
    TestSet test[8];        /* HOS_COOP_TEST_SET */
    int ntest;

    SRWLOCK lock;           /* around eng (the game thread only tries it) */
    CoopSync *eng;
    uint64_t self_id;
    CoopGameplay gameplay;  /* one writer per native state domain; serialized by lock */
    uint64_t save_generation, area_generation;
    OotCoopKitRun kit;       /* game-thread setup, retained after cancellation; lock */
    OotCoopKitWork kit_work;
    uint32_t kit_offer, kit_epoch;
    uint64_t kit_session, kit_generation;

    /* the game thread's */
    uint64_t mgr, bool_entries, int_entries;
    GFlag *flags;           /* flags first, then the pool counters */
    int *by_hash;           /* indices of flags in hash order */
    int nflags, npools, cap;
    int *chests;            /* indices (in flags) of the chests' own flags: they are read every frame, not in slices, so that a chest's turning on is seen the frame it happens */
    int nchests;
    unsigned count[COOP_CAT_N];
    unsigned nscene, nhint; /* of the progress flags, those that are story scenes, and those that are hints, tutorials or first talks (both are each player's own unless the room shares scenes) */
    int bound, gate, slice, checked, refused;
    int loaded;             /* a save was loaded since the title screen last started (its clock runs too) */
    unsigned binds;         /* the saves bound so far (the first is no other save's: a bind after it is the same save again or another one) */
    int looked;             /* the gate has looked at the game once since sync was switched on */
    int titles;             /* title_starts when last seen */
    int player;             /* the Player actor stands in the world (player_in_world) */
    int scene;              /* valid native scene, independent of clock liveness */
    uint32_t clock;
    uint64_t clock_at, clock_entry, loading_entry, transition_entry[4];
    uint32_t frames;        /* frames played since the save was bound */
    unsigned applied[COOP_CAT_N], applied_total;
    unsigned ring_waits;    /* sets kept for a later frame: the game's ring had no room */
    uint64_t ring_said;
    unsigned mend_lift;               /* presents left to raise the lift grade after the room gave the item */
    unsigned mend_ocarina, ocarina_wait; /* presents left to equip the ocarina the room gave; presents a pushed name waits for the game's drain */
    int ocarina_pushed;                  /* a name was pushed: the next look says it showed */
    int ocarina_wish;                    /* the mend ended with the ocarina's name right: the game's equipment is asked for it once, from Link's update (mend_equip) */
    unsigned ocarina_seen;               /* updates of Link in a row that read the same ocarina name (ocarina_read) */
    char ocarina_read[64];
    int mend_lift_rank;               /* the grade the room's strength item gives (1 Low to 3 High) */
    int32_t meter_want;               /* the size the room's magic meter has and this game does not yet (0 none): given by the game's own pickup from Link's update */
    unsigned meter_wait, meter_gives; /* updates of Link left before the next give (the game's drain shows the last one); gives made for this size */
    uint64_t event_since;             /* an event is playing: when the present first saw it (ms); what the room has waits until it ends (events_hold) */
    int event_on, event_said, event_released;   /* one is being waited for; its wait was said; the cap passed and the room's values are set while it goes on */
    unsigned event_held;              /* the values the room owes this game, at the last look during the event */
    uint64_t ev_start, ev_end;        /* the latest chain of events (events that follow each other within CHEST_EVENT_MS are one): when it began, and when the game was last seen idle after it (ms; 0 none) */
    uint64_t hud_at;                  /* when the room last gave a dungeon's map, compass or boss key (ms, never 0; 0 none owed): the game's HUD refresh is owed after it (hud_note); atomic */
    uint64_t applied_log_at;
    uint32_t boss_have[BOSS_N];       /* each boss's proof flags the room gave this game and it holds back (a bit each; boss_hold) */
    unsigned boss_wait, boss_said, boss_skipped;   /* the bosses with proof held and no end set given yet; the bosses whose wait was said (a bit each); end sets skipped as a whole since the start */
    uint64_t boss_session, boss_save, boss_gen;    /* the room's session and the save generation what is held came in: another room or save forgets it; the scene count (area_generation) when the last flag came */
    uint64_t guard_held;              /* the guard flags the room gave this game while it was inside their dungeon, and it holds back (a bit each of guard_flags; guard_hold) */
    uint64_t guard_session, guard_save;   /* the room's session and the save generation what is held came in: another room or save forgets it */
    unsigned guard_said;              /* the dungeons whose hold was said (a bit each of guard_scenes) */
    uint32_t schema;        /* of the table: games merge only with the same */
    int probed;

    /* the story-scene list (host/coop_scenes.h): made once, on a thread of its own (scenes_work), then only read */
    CoopScenes scenes_made;
    int scenes_state;       /* SC_*: atomic */
    char scenes_why[200];   /* why it could not be made (set before the state says so) */
    int scenes_shared;      /* the room's rule, from the offer: scenes are everybody's (atomic) */
    int scenes_said;        /* the failure has been said (the game thread's) */
    unsigned schema_other_seen;
    uint32_t schema_said[COOP_MAX_MEMBERS + 1];   /* the other schema last said for each member (the co-op thread's) */

    /* the co-op thread's (G.lock for what the game thread reads too): nothing from a room is applied before the player
       accepted what the room is (the engine's offer: identities, rules and their key, the save) and a copy of the save
       exists to go back to; coop_sync_take checks it again under the lock */
    CoopView view;
    unsigned view_seen;     /* the view's version last applied to the engine */
    int view_any;           /* a copied view before engine creation is still pending */
    char first_rooms[8][COOP_SECRET_TEXT + 1];   /* rooms whose first copy of the save was made in this start */
    unsigned nfirst;
    uint32_t logged;        /* the offer last logged */
    int logged_unid, said_disagree;
    unsigned rules_seen, rejected_seen, ignored_seen, own_key_seen, key_changes_seen, key_moves_seen;
    uint64_t checked_at, own_key_said, spent_seen, spent_at;
    int open;               /* the current offer is accepted and the copy exists: the game thread applies (atomic) */
    int copy_busy_said;
    int playing;            /* co-op is on and the game is being played (gate): what Link's update reads (atomic) */
    int presence_play;      /* COOP_PRESENCE_* native body lifetime state (atomic) */
    uint32_t pub_shown;     /* bit id: a member of the accepted offer whose key the player accepted (atomic) */
    int presence;           /* accepted signed presentation mask, atomic; absence is off */

    /* the maker's key for a room (the co-op thread's) */
    char key_code[COOP_SECRET_TEXT + 1];
    uint8_t room_key[32];
    int has_room_key, said_random;

    /* what the menu reads and asks without waiting for G.lock: copies the co-op thread publishes at each step under
       pub_lock, held only for a copy, and requests the co-op thread carries out at its next step (dropped after 2 s) */
    SRWLOCK pub_lock;
    CoopOffer pub;
    int pub_has, pub_maker;
    CoopContributor pub_contrib[PUB_CONTRIBUTORS];
    int pub_ncontrib;
    uint64_t pub_contrib_at;
    uint32_t want_accept;   /* atomic */
    uint64_t want_reset;    /* atomic: when (ms) */
    char want_remove[24];   /* pub_lock */
    uint64_t want_remove_at;
} G = {.lock = SRWLOCK_INIT, .pub_lock = SRWLOCK_INIT};

#define TRACE_ON (G.trace)

/* ---- reading the database (a guest pointer the game holds is read only inside the guest window, above its first MB) */

static int rd_ok(uint64_t a, uint64_t n) { return a >= 0x100000 && hos_guest_range(a, n) != NULL; }

/* The entry of hash in the container at base (stride bytes per entry), 0 when absent. */
static uint64_t entry_of(Ctx *c, uint64_t mgr, unsigned base, unsigned stride, uint32_t hash) {
    const uint64_t k = mgr + base, table = recomp_load64(c, k + CN_TABLE), entries = recomp_load64(c, k + CN_ENTRIES);
    const uint32_t cap = (uint32_t)recomp_load32(c, k + CN_CAP), count = (uint32_t)recomp_load32(c, k + CN_COUNT);
    if (!hash || !cap || !count || !rd_ok(table, 8ull * cap) || !rd_ok(entries, (uint64_t)count * stride)) return 0;
    for (uint32_t i = hash % cap, n = 0; n < cap; n++, i = i + 1 == cap ? 0 : i + 1) {
        const uint32_t h = (uint32_t)recomp_load32(c, table + 8ull * i);
        if (h == hash) {
            const uint32_t idx = (uint32_t)recomp_load32(c, table + 8ull * i + 4);
            return idx < count ? entries + (uint64_t)idx * stride : 0;
        }
        if (!h) return 0;
    }
    return 0;
}

static uint64_t struct_of(Ctx *c, uint64_t mgr, uint32_t hash) {
    const uint64_t table = recomp_load64(c, mgr + ST_TABLE), entries = recomp_load64(c, mgr + ST_ENTRIES);
    const uint32_t cap = (uint32_t)recomp_load32(c, mgr + ST_CAP), count = (uint32_t)recomp_load32(c, mgr + ST_COUNT);
    if (!hash || !cap || !count || !rd_ok(table, 8ull * cap) || !rd_ok(entries, (uint64_t)count * ST_SIZE)) return 0;
    for (uint32_t i = hash % cap, n = 0; n < cap; n++, i = i + 1 == cap ? 0 : i + 1) {
        const uint32_t h = (uint32_t)recomp_load32(c, table + 8ull * i);
        if (h == hash) {
            const uint32_t idx = (uint32_t)recomp_load32(c, table + 8ull * i + 4);
            return idx < count ? entries + (uint64_t)idx * ST_SIZE : 0;
        }
        if (!h) return 0;
    }
    return 0;
}

/* fn(member hash, flag or struct hash, user) for each member of struct entry e. */
static void members(Ctx *c, uint64_t e, void (*fn)(Ctx *c, uint32_t m, uint32_t v, void *u), void *u) {
    const uint64_t t = recomp_load64(c, e + STE_MEMBERS);
    const uint32_t cap = (uint32_t)recomp_load32(c, e + STE_MCAP);
    if (!cap || cap > 65536 || !rd_ok(t, 8ull * cap)) return;
    for (uint32_t i = 0; i < cap; i++) {
        const uint32_t m = (uint32_t)recomp_load32(c, t + 8ull * i);
        if (m) fn(c, m, (uint32_t)recomp_load32(c, t + 8ull * i + 4), u);
    }
}

typedef struct { uint64_t mgr; HSet *set; uint32_t want; } Walk;
static void add_member(Ctx *c, uint32_t m, uint32_t v, void *u) { (void)c, (void)m, hset_add(((Walk *)u)->set, v); }
static void pick(Ctx *c, uint32_t m, uint32_t v, void *u) {
    (void)c;
    Walk *w = u;
    if (m == w->want) hset_add(w->set, v);
}
/* A struct of structs: the flag of member want in each. */
static void add_nested(Ctx *c, uint32_t m, uint32_t v, void *u) {
    (void)m;
    Walk *w = u;
    const uint64_t e = struct_of(c, w->mgr, v);
    if (e) members(c, e, pick, w);
}
/* A struct of structs: the Bool flags of the members the HUD's minimap shows (IsGetMap, IsGetCompass, IsGetBossKey) in each. */
static void pick_hud(Ctx *c, uint32_t m, uint32_t v, void *u) {
    (void)c;
    if (m == M_GET_MAP || m == M_GET_COMPASS || m == M_GET_BOSS_KEY) hset_add(((Walk *)u)->set, v);
}
static void add_nested_hud(Ctx *c, uint32_t m, uint32_t v, void *u) {
    (void)m;
    Walk *w = u;
    const uint64_t e = struct_of(c, w->mgr, v);
    if (e) members(c, e, pick_hud, w);
}

typedef struct { uint64_t mgr; uint32_t member; uint64_t flag; } FindMember;
static void find_member(Ctx *c, uint32_t m, uint32_t v, void *u) {
    FindMember *f = u;
    if (m == f->member) f->flag = entry_of(c, f->mgr, C_INT, INT_SIZE, v);
}
/* The Int entry a struct member names, 0 when absent. */
static uint64_t member_entry(Ctx *c, uint64_t mgr, uint32_t s, uint32_t member) {
    const uint64_t e = struct_of(c, mgr, s);
    FindMember f = {mgr, member, 0};
    if (e) members(c, e, find_member, &f);
    return f.flag;
}

/* ---- the classification (the header comment's rules): the category of a flag, -1 when it is not shared */

typedef struct { int cat; uint8_t inv, scene; uint32_t max, cap_member; } Class;

/* Bool (is_int 0) or Int flag hash with its entry's reset kinds and save file (Bool) and its default (Bool: inv = the
   default is true). cap_member: the capacity struct's member that caps a pool counter (0 none). */
static Class classify(int is_int, uint32_t h, uint32_t reset, int32_t file, int default_true, const Sets *s) {
    Class k = {-1, 0, 0, 0, 0};
    if (!is_int) {
        if (file != 0 || reset & RESET_TEMPORARY || !(reset & RESET_NEW_GAME) || COOP_FLAG_IN(heart_reward_flags, h) ||
            COOP_FLAG_IN(unshared_flags, h) || boss_own(h)) return k;
        k.cat = COOP_FLAG_IN(song_flags, h) ? COOP_CAT_SONGS : hset_has(&s->first_get, h) ? COOP_CAT_ITEMS : COOP_CAT_PROGRESS;
        k.inv = default_true != 0;
        unsigned proof_bit = 0;   /* a boss's proof flags are never scenes: its end set is given only when the whole proof is here, which "each player's own" would keep from happening */
        if (k.cat == COOP_CAT_PROGRESS) {
            if (coop_scenes_has(s->scenes, h) && !COOP_FLAG_IN(code_read_scenes, h) && boss_proof_of(h, &proof_bit) < 0) k.scene = SCENE_STORY;
            /* a hint, a tutorial or a first talk: each player's own too, unless a file of the game names it or its code reads it (a shop's map icon, a person that moves by it) */
            else if (hset_has(&s->hints, h) && !coop_scenes_named(s->scenes, h) && !COOP_FLAG_IN(code_read_hints, h)) k.scene = SCENE_HINT;
        }
    } else if (h == F_RUPEES) {
        k.cat = COOP_CAT_RUPEES, k.cap_member = CAP_RUPEES;
    } else if (hset_has(&s->keys, h)) {
        k.cat = COOP_CAT_KEYS;
    } else if (hset_has(&s->pouch, h)) {
        if (COOP_FLAG_IN(own_counts, h)) return k;
        k.cat = COOP_FLAG_IN(quest_counts, h) ? COOP_CAT_QUEST : COOP_CAT_ITEMS;
        for (size_t i = 0; i < sizeof ammo / sizeof ammo[0]; i++)
            if (ammo[i].count == h) k.cat = COOP_CAT_AMMO, k.cap_member = ammo[i].cap_member;
    } else if (hset_has(&s->capacity, h) || h == F_MAGIC_SIZE) {
        k.cat = COOP_CAT_ITEMS;
    }
    if (k.cat >= 0) k.max = !is_int ? 1 : k.cat == COOP_CAT_KEYS ? KEY_MAX : INT_MAX_ITEM;
    return k;
}

static GFlag *add_flag(void) {
    if (G.nflags == G.cap) {
        const int nc = G.cap ? G.cap * 2 : 4096;
        GFlag *nf = realloc(G.flags, (size_t)nc * sizeof *nf);
        if (!nf) return NULL;
        G.flags = nf, G.cap = nc;
    }
    GFlag *f = &G.flags[G.nflags++];
    memset(f, 0, sizeof *f);
    return f;
}

static int cmp_pool_last(const void *a, const void *b) {
    const GFlag *x = a, *y = b;
    const int px = coop_cat_is_pool(x->cat), py = coop_cat_is_pool(y->cat);
    return px != py ? px - py : (x->addr > y->addr) - (x->addr < y->addr);   /* (a total order: qsort is not stable) */
}

static int cmp_by_hash(const void *a, const void *b) {
    const uint32_t x = G.flags[*(const int *)a].hash, y = G.flags[*(const int *)b].hash;
    return x < y ? -1 : x > y;
}

/* The classified table of the manager's flags. 0 when the database is not readable. */
static int build_table(Ctx *c, uint64_t mgr) {
    G.nflags = G.npools = 0;
    memset(G.count, 0, sizeof G.count);
    Sets s = {.scenes = &G.scenes_made};
    G.nscene = G.nhint = 0;
    HSet *sets[] = {&s.first_get, &s.pouch, &s.keys, &s.capacity, &s.hud, &s.hints, &s.chests};
    for (int i = 0; i < 7; i++) sets[i]->cap = i == 5 ? 4096 : 1024, sets[i]->h = calloc(sets[i]->cap, sizeof *sets[i]->h);   /* (room for far more markers than this game has) */
    uint64_t e;
    Walk w = {mgr, &s.first_get, 0};
    if ((e = struct_of(c, mgr, S_FIRST_GET))) members(c, e, add_member, &w);
    w.set = &s.pouch, w.want = M_STOCK;
    if ((e = struct_of(c, mgr, S_POUCH))) members(c, e, add_nested, &w);
    w.set = &s.keys, w.want = M_SMALL_KEYS;
    if ((e = struct_of(c, mgr, S_DUNGEON))) members(c, e, add_nested, &w);
    w.set = &s.capacity;
    if ((e = struct_of(c, mgr, S_CAPACITY))) members(c, e, add_member, &w);
    w.set = &s.hud;
    if ((e = struct_of(c, mgr, S_DUNGEON))) members(c, e, add_nested_hud, &w);
    w.set = &s.hints;
    for (size_t i = 0; i < sizeof seen_kinds / sizeof *seen_kinds; i++)
        if ((e = struct_of(c, mgr, seen_kinds[i].hash))) members(c, e, add_member, &w);
    w.set = &s.chests;
    if ((e = struct_of(c, mgr, S_TREASURE_BOX))) members(c, e, add_member, &w);

    for (int type = 0; type < 2; type++) {
        const unsigned base = type ? C_INT : C_BOOL, stride = type ? INT_SIZE : BOOL_SIZE;
        const uint64_t k = mgr + base, table = recomp_load64(c, k + CN_TABLE), entries = recomp_load64(c, k + CN_ENTRIES);
        const uint32_t cap = (uint32_t)recomp_load32(c, k + CN_CAP), count = (uint32_t)recomp_load32(c, k + CN_COUNT);
        if (!cap || !count || count > 1000000 || cap > 4000000 || !rd_ok(table, 8ull * cap) ||
            !rd_ok(entries, (uint64_t)count * stride))
            continue;
        for (uint32_t i = 0; i < cap; i++) {
            const uint32_t h = (uint32_t)recomp_load32(c, table + 8ull * i), idx = (uint32_t)recomp_load32(c, table + 8ull * i + 4);
            if (!h || idx >= count) continue;
            const uint64_t a = entries + (uint64_t)idx * stride;
            const Class cl = classify(type, h, (uint32_t)recomp_load32(c, a + E_RESET), (int32_t)recomp_load32(c, a + E_FILE),
                                      !type && recomp_load8(c, a + B_DEFAULT) != 0, &s);
            if (cl.cat < 0) continue;
            GFlag *f = add_flag();
            if (!f) break;
            f->hash = h, f->is_int = (uint8_t)type, f->cat = (uint8_t)cl.cat, f->inv = cl.inv, f->scene = cl.scene, f->addr = a, f->max = cl.max;
            G.nscene += cl.scene == SCENE_STORY, G.nhint += cl.scene == SCENE_HINT;
            f->cap_addr = cl.cap_member ? member_entry(c, mgr, S_CAPACITY, cl.cap_member) : 0;
            f->hud = !type && hset_has(&s.hud, h);
            f->chest = !type && cl.cat == COOP_CAT_PROGRESS && hset_has(&s.chests, h);
            G.count[cl.cat]++;
        }
    }
    for (int i = 0; i < 7; i++) free(sets[i]->h);
    qsort(G.flags, (size_t)G.nflags, sizeof *G.flags, cmp_pool_last);   /* the scan reads flags in slices, the pools every frame */
    free(G.chests);
    G.nchests = 0;
    G.chests = malloc((size_t)(G.nflags ? G.nflags : 1) * sizeof *G.chests);
    for (int i = 0; i < G.nflags && G.chests; i++)
        if (G.flags[i].chest) G.chests[G.nchests++] = i;
    for (int i = 0; i < G.nflags; i++) G.npools += coop_cat_is_pool(G.flags[i].cat);
    free(G.by_hash);
    G.by_hash = malloc((size_t)(G.nflags ? G.nflags : 1) * sizeof *G.by_hash);
    if (!G.by_hash) return G.nflags = 0;
    for (int i = 0; i < G.nflags; i++) G.by_hash[i] = i;
    qsort(G.by_hash, (size_t)G.nflags, sizeof *G.by_hash, cmp_by_hash);
    /* the schema: this layer's version, the game's build, and the table (every hash with its category, type, limit and whether it is a
       story scene), so that two builds that classify or limit differently, or that made another list of story scenes, do not merge (FNV-1a) */
    uint64_t sh = 0xcbf29ce484222325ull;
    /* wire-protocol constants: a later rename of the project must not change these */
    for (const char *p = "longshot-coop-sync/1 "; *p; p++) sh = (sh ^ (uint8_t)*p) * 0x100000001b3ull;
    for (const char *p = hos_main_build_id; *p; p++) sh = (sh ^ (uint8_t)*p) * 0x100000001b3ull;
    for (int i = 0; i < G.nflags; i++) {
        const GFlag *f = &G.flags[G.by_hash[i]];
        const uint64_t row[2] = {f->hash | (uint64_t)f->cat << 32 | (uint64_t)f->is_int << 40 | (uint64_t)f->scene << 41, f->max};
        for (int b = 0; b < 16; b++) sh = (sh ^ (uint8_t)(row[b / 8] >> 8 * (b % 8))) * 0x100000001b3ull;
    }
    G.schema = (uint32_t)(sh ^ sh >> 32);
    if (!G.schema) G.schema = 1;   /* (0 is the engine's "not known yet") */
    return G.nflags > 0;
}

static int32_t raw_of(Ctx *c, const GFlag *f) {
    return f->is_int ? (int32_t)recomp_load32(c, f->addr + I_CURRENT) : (int32_t)recomp_load8(c, f->addr + B_CURRENT);
}
static uint32_t reg_of(const GFlag *f, int32_t raw) {
    if (!f->is_int) return (raw != 0) != f->inv;   /* 1: differs from its default */
    return raw > 0 ? (uint32_t)raw : 0;
}

static GFlag *flag_by_hash(uint32_t hash) {
    int lo = 0, hi = G.nflags - 1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        GFlag *f = &G.flags[G.by_hash[mid]];
        if (f->hash == hash) return f;
        if (f->hash < hash) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

/* A set of this hash waits on the Int ring (the game changed it this frame): a pool write now would overwrite it. */
static int int_pending(Ctx *c, uint64_t mgr, uint32_t hash) {
    const uint64_t k = mgr + C_INT, ring = recomp_load64(c, k + CN_RING);
    const uint32_t n = (uint32_t)recomp_load32(c, k + CN_RING_CTR) & 0xFFFFF, cap = (uint32_t)recomp_load32(c, k + CN_RING_CAP);
    if (n > cap || (n && !rd_ok(ring, 12ull * n))) return 1;
    for (uint32_t i = 0; i < n; i++)
        if ((uint32_t)recomp_load32(c, ring + 12ull * i + 4) == hash) return 1;
    return 0;
}

/* Room in a container's ring of pending sets for want more of ours (base: C_BOOL, C_INT or C_ENUM). The game takes a set by a slot
   of that ring and ends the game when the ring is full, or when its drain empties the ring between a setter's taking a slot
   and its finishing (the queue word: bits 0-19 the slots taken, 20-27 finished, 28-31 the round); so sets of ours are made
   only while the slots taken and the ones we want stay within half of them, which leaves the game's own sets in the same frame their room. A ring
   that does not read as such (no capacity, a capacity beyond what a ring holds, slots outside the guest, more taken than
   there are) has none: the set waits. A boss's end set asks for all it needs at once, so that it is made whole or not at all. */
static int ring_room_n(Ctx *c, uint64_t mgr, unsigned base, uint32_t want) {
    const uint64_t k = mgr + base, ring = recomp_load64(c, k + CN_RING);
    const uint32_t n = (uint32_t)recomp_load32(c, k + CN_RING_CTR) & 0xFFFFF, cap = (uint32_t)recomp_load32(c, k + CN_RING_CAP);
    return cap && cap <= RING_MAX && n <= cap && want <= cap / 2 && n <= cap / 2 - want && rd_ok(ring, 8ull * cap);
}
static int ring_room(Ctx *c, uint64_t mgr, unsigned base) { return ring_room_n(c, mgr, base, 1); }

/* A story-scene flag is this game's own, not told to the engine and not taken from it, unless the room's rule shares scenes. */
static int scene_held(const GFlag *f) { return f->scene && !__atomic_load_n(&G.scenes_shared, __ATOMIC_ACQUIRE); }

/* What the game is given for apply a of flag f (the engine checked it against the limits already; this is the check of
   last resort): 1 and the value to set, 0 when it is refused. A flag of another category here, a Bool set to anything
   but "changed", a count above the flag's limit or below 0: refused. Values are only raised: a flag is set to the value
   it does not have by default, an Int written only above what the game shows, except a pool counter, whose value is
   the pool's (it may go down when another player spends, within 0 and the limit). */
static int apply_value(const GFlag *f, const CoopApply *a, int32_t now, int32_t *out) {
    if (!f || f->cat != a->cat || coop_cat_is_pool(f->cat) != (a->pool != 0) || scene_held(f)) return 0;
    const int32_t v = a->value;
    if (!f->is_int) {
        if (a->pool || v != 1) return 0;
        *out = !f->inv;
        return now != *out;
    }
    if (v < 0 || v > (int32_t)f->max) return 0;
    if (!a->pool && v <= now) return 0;
    *out = v;
    return v != now;
}

/* ---- calling the game, on the presenting thread: the guest's registers as they were at the present afterwards */

static int game_get_bool(Ctx *c, uint64_t mgr, uint32_t hash, int *value) {
    A64Fn get = a64_lookup(GET_BOOL_FN);
    if (!get) return 0;
    const Ctx saved = *c;
    const uint64_t out = (c->x[31] - 0x40) & ~0xfULL;
    recomp_store64_sp(c, out, 0);
    c->x[31] = out;
    c->x[0] = mgr, c->x[1] = out, c->x[2] = hash, c->x[30] = 0;
    get(c);
    const int found = (int)(c->x[0] & 1);
    *value = (int)(recomp_load8(c, out) & 1);
    *c = saved;
    return found;
}

/* When the event that gives a chest's item began: the one that plays now or that ended a moment ago (the game sets a chest's flag when the
   chest's event ends), 0 when none did. Events that follow each other within CHEST_EVENT_MS are one: a chest's item may come in the first. */
enum { CHEST_EVENT_MS = 1000 };
static uint64_t chest_since(uint64_t now) {
    if (G.event_on) return G.ev_start;
    return G.ev_end && now - G.ev_end <= CHEST_EVENT_MS ? G.ev_start : 0;
}

/* A chest's own flag turned on in this game. When this player's own game set it (the chest's event ended: the room's set is the one progress_write
   notes and the game hands the flag on), what the pools gained since the event began is the chest's gift: the engine ties it to this chest, so that
   another player's game that opened the same chest does not count it twice (coop_sync_chest, docs/coop.md "Known limits of progress sync").
   G.lock held. */
static void chest_opened(GFlag *f, uint64_t now) {
    const int room = f->room_set;
    f->room_set = 0;
    const uint64_t since = chest_since(now);
    if (room || !since) return;
    const int tied = coop_sync_chest(G.eng, f->hash, since, now);
    if (TRACE_ON && tied) hos_log("coop: sync: the chest %08x was opened here: its gift (%d pool%s) is tied to it", f->hash, tied, tied == 1 ? "" : "s");
}

/* One flag of a slice, told to the engine when its value changed (G.lock held). A story-scene flag the room keeps this player's own is not
   read at all and its last value is forgotten, so that the moment the rule shares scenes the value it has then is told, set or not. */
static void scan_flag(Ctx *c, uint64_t mgr, GFlag *f, uint64_t now) {
    if (scene_held(f)) {
        f->last = SCENE_UNSEEN;
        return;
    }
    const int32_t raw = raw_of(c, f);
    if (raw == f->last) return;
    f->last = raw;
    coop_sync_local(G.eng, f->cat, f->hash, reg_of(f, raw), now);
    if (f->chest && reg_of(f, raw) == 1) chest_opened(f, now);
    if (TRACE_ON) {   /* (what the game shows now, a value of its own or one the room gave it, and its getter's reading) */
        int got = -1;
        const int found = f->is_int ? 0 : game_get_bool(c, mgr, f->hash, &got);
        hos_log("coop: sync: the game shows %s %08x = %d%s", coop_cat_name(f->cat), f->hash, (int)raw,
                f->is_int ? "" : found && got == raw ? " (its getter agrees)" : " (its getter DIFFERS)");
    }
}

/* The game's own set routine of a container (base, its ring) with the registers it takes. 0, nothing called, when there is no
   routine or the ring has no room for it (ring_room): the caller keeps the value and asks again at a later frame. */
static int call_set(Ctx *c, uint64_t fn, unsigned base, uint64_t mgr, uint32_t hash, int32_t value) {
    A64Fn set = a64_lookup(fn);
    if (!set || !ring_room(c, mgr, base)) return 0;
    const Ctx saved = *c;
    c->x[0] = mgr, c->x[1] = (uint64_t)(uint32_t)value, c->x[2] = hash, c->x[30] = 0;
    set(c);
    *c = saved;
    return 1;
}
static int set_flag(Ctx *c, uint64_t mgr, int is_int, uint32_t hash, int32_t value) {
    return call_set(c, is_int ? SET_INT_FN : SET_BOOL_FN, is_int ? C_INT : C_BOOL, mgr, hash, value);
}
static int set_enum(Ctx *c, uint64_t mgr, uint32_t hash, uint32_t value) { return call_set(c, SET_ENUM_FN, C_ENUM, mgr, hash, (int32_t)value); }

/* What the game does when the player gets an item himself and a set of the item's flags does not do. They follow what the room
   gave (mend_note), once the game's own value was set:
   - the Goron's Bracelet and the gauntlets raise PlayerStatus.LiftGrade, an Enum (what Link can lift). Without it every bomb
     Link takes out of the bag is deleted at once (the other co-op's players met that with a shared bracelet);
   - an ocarina names itself in PlayerStatus.EquipOcarina, a String64 ("" until Link gets one himself): D-pad Left takes out the
     ocarina that names, so the player who was given one by the room had it in the menu and nothing came out.
   All only raise, and a flag nobody gave to this game is left as its player has it. MEND_FRAMES presents wait for the
   game's drain to show what was set before the mend gives up.
   The magic meter is not one of these mends: a set of its size does not fill it (below, mend_meter). */
enum { MEND_FRAMES = 120 };

static void mend_note(uint32_t hash, int32_t value) {
    if (value <= 0) return;
    for (int i = 0; i < 3; i++)
        if (lift_items[i] == hash) {
            G.mend_lift = MEND_FRAMES;
            if (G.mend_lift_rank < i + 1) G.mend_lift_rank = i + 1;
        }
    if (hash == F_OCARINA_FAIRY || hash == F_OCARINA_TIME) G.mend_ocarina = MEND_FRAMES;
}

/* A dungeon's map, compass or boss key the room gave. The minimap and the Map page draw from the HUD screen's own copy of them, which the game reads in
   only at the screen's init and in its refresh of the screen (f_83404200: it runs after the game's own get scene, on the Map page and at a room load),
   so a flag set during play reaches none of those and the minimap stays blank until the Map page or a room load. progress_write notes the write
   (hud_note: when) and the HUD's own update asks hos_oot_coop_hud_due, which owes the game's refresh once, HUD_REFRESH_MS after the last write, while
   Link is in play and no event plays. host/oot_hud_refresh.c runs it, on the thread that runs the HUD screen's update, on every platform. */
enum { HUD_REFRESH_MS = 300 };

static void hud_note(void) {
    const uint64_t now = coop_now_ms();
    if (!__atomic_exchange_n(&G.hud_at, now ? now : 1, __ATOMIC_ACQ_REL))
        hos_log("coop: sync: a dungeon map, compass or boss key came from the room: the game's HUD refresh is asked for at the HUD screen's next update, %u ms after the last one",
                (unsigned)HUD_REFRESH_MS);
}

static int lift_rank(uint32_t value) {
    for (int i = 0; i < 4; i++)
        if (lift_values[i] == value) return i;
    return -1;
}

/* One look at the grade: raised to what the room's item gives or the player holds. 1 when a set was made. */
static int mend_lift_step(Ctx *c, uint64_t mgr) {
    const uint64_t grade = entry_of(c, mgr, C_ENUM, ENUM_SIZE, F_LIFT_GRADE);
    const int now = grade ? lift_rank((uint32_t)recomp_load32(c, grade + I_CURRENT)) : -1;
    if (now < 0) {   /* no such flag, or a value this file does not know: left alone */
        G.mend_lift = 0, G.mend_lift_rank = 0;
        return 0;
    }
    int want = G.mend_lift_rank;
    for (int i = 0; i < 3; i++) {
        const uint64_t e = entry_of(c, mgr, C_INT, INT_SIZE, lift_items[i]);
        if (e && (int32_t)recomp_load32(c, e + I_CURRENT) > 0 && want < i + 1) want = i + 1;
    }
    if (now >= want) {   /* the grade is there, as the room's item gives it */
        if (G.mend_lift_rank) hos_log("coop: sync: Link's lift grade is %s, as the strength item the room gave needs", want == 1 ? "Low" : want == 2 ? "Middle" : "High");
        G.mend_lift = 0, G.mend_lift_rank = 0;
        return 0;
    }
    if (!set_enum(c, mgr, F_LIFT_GRADE, lift_values[want])) return 0;
    hos_log("coop: sync: Link's lift grade raised to %s for the strength item the room gave", want == 1 ? "Low" : want == 2 ? "Middle" : "High");
    return 1;
}

/* The lift grade mend, once a present while the room's item waits for it, and for MEND_FRAMES presents at most. */
static int mend_lift(Ctx *c, uint64_t mgr) {
    if (!G.mend_lift) return 0;
    const int set = mend_lift_step(c, mgr);
    if (G.mend_lift) G.mend_lift--;
    if (!G.mend_lift) G.mend_lift_rank = 0;
    return set;
}

/* The text of a String64 flag of the manager: 1 and the text in out, 0 when the flag is not there or its text is not plain
   printable ASCII ending within the buffer's 64 bytes. */
static int string_text(Ctx *c, uint64_t mgr, uint32_t hash, char out[64]) {
    const uint64_t e = entry_of(c, mgr, C_STRING64, S64_SIZE, hash);
    if (!e) return 0;
    const uint64_t at = recomp_load64(c, e + S64_TEXT);
    if (!rd_ok(at, 64)) return 0;
    for (unsigned i = 0; i < 64; i++) {
        const uint8_t ch = (uint8_t)recomp_load8(c, at + i);
        out[i] = (char)ch;
        if (!ch) return 1;
        if (ch < 0x20 || ch > 0x7e) return 0;
    }
    return 0;
}

/* A String64 write the way the game's own push makes it (f_8378b9b0: a slot of its ring taken by the queue word, the text copied
   into the slot's own buffer, the hash beside it): the game's drain then writes the live text AND the saved copy, so the name
   lasts through scene loads and saves; a text written into the live buffer alone is put back to the saved one by the next load
   (the other co-op's players could never play the ocarina they were given: issue 57). 0, nothing called, when there is no
   routine, the text is not at most 63 printable bytes, or the ring has no room (as ring_room: the game ends when it is full). */
static int push_string(Ctx *c, uint64_t mgr, uint32_t hash, const char *text) {
    A64Fn push = a64_lookup(S64_PUSH_FN);
    const size_t n = strlen(text);
    if (!push || n > 63) return 0;
    for (size_t i = 0; i < n; i++)
        if ((uint8_t)text[i] < 0x20 || (uint8_t)text[i] > 0x7e) return 0;
    const uint64_t ring = recomp_load64(c, mgr + C_STRING64 + CN_RING);
    const uint32_t slots = (uint32_t)recomp_load32(c, mgr + C_STRING64 + CN_RING_CAP);
    if (!ring_room(c, mgr, C_STRING64) || !rd_ok(ring, (uint64_t)S64_SLOT * slots)) return 0;
    const Ctx saved = *c;
    const uint64_t arg = (c->x[31] - 0x100) & ~0xfULL, body = arg + 16;   /* below the stack pointer: {text, hash}, then the text */
    uint8_t bytes[72] = {0};
    memcpy(bytes, text, n);
    for (unsigned i = 0; i < 9; i++) {
        uint64_t word;
        memcpy(&word, bytes + 8 * i, 8);
        recomp_store64_sp(c, body + 8ull * i, word);
    }
    recomp_store64_sp(c, arg, body);
    recomp_store64_sp(c, arg + 8, hash);
    c->x[31] = arg, c->x[0] = mgr + C_STRING64, c->x[1] = arg, c->x[30] = 0;
    push(c);
    *c = saved;
    return 1;
}

static const char *const ocarina_names[2] = {"Item_Ocarina_Fairy", "Item_Ocarina_Time"};
/* OCARINA_WAIT: presents a pushed name waits for the game's drain before the mend looks again. OCARINA_STABLE: updates of Link in a row that read the same ocarina name
   before the game's equipment is asked for it (mend_equip). OCARINA_SLOT_A and _B: the two accessory kinds of EquipmentUser_RefreshKind that read EquipOcarina. */
enum { OCARINA_WAIT = 20, OCARINA_STABLE = 30, OCARINA_SLOT_A = 13, OCARINA_SLOT_B = 16 };

static int item_held(Ctx *c, uint64_t mgr, uint32_t hash) {
    const uint64_t e = entry_of(c, mgr, C_INT, INT_SIZE, hash);
    return e && (int32_t)recomp_load32(c, e + I_CURRENT) > 0;
}

static int ocarina_known(const char *name) { return !strcmp(name, ocarina_names[0]) || !strcmp(name, ocarina_names[1]); }

/* The game's equipment is asked once for the ocarina's piece, from Link's update (mend_equip, hos_oot_coop_ocarina_update): wanted from now on, until it was asked,
   the routine is missing or another save is played (ocarina_drop). */
static void ocarina_wish(void) {
    G.ocarina_wish = 1;
    __atomic_store_n(&hos_oot_coop_ocarina_wanted, 1, __ATOMIC_RELEASE);
}

static void ocarina_drop(void) {
    G.ocarina_wish = 0, G.ocarina_seen = 0, G.ocarina_read[0] = 0;
    __atomic_store_n(&hos_oot_coop_ocarina_wanted, 0, __ATOMIC_RELEASE);
}

/* The ocarina the room gave, named in PlayerStatus.EquipOcarina: the Ocarina of Time when it is held, else the Fairy Ocarina,
   when the name is "" (or the Fairy Ocarina and the Ocarina of Time is held). Never lowered; a name this file does not know, or a flag
   that does not read, is left alone. 1 when a name was pushed. When it ends with the name an ocarina's (the one it pushed shows, or it was there, or a better
   one is), the game's equipment is asked for the piece, once (ocarina_wish): a name alone puts nothing into Link's hands (mend_equip). */
static int mend_ocarina(Ctx *c, uint64_t mgr) {
    if (!G.mend_ocarina) return 0;
    G.mend_ocarina--;
    if (G.ocarina_wait) {
        G.ocarina_wait--;
        return 0;
    }
    const int time = item_held(c, mgr, F_OCARINA_TIME), fairy = item_held(c, mgr, F_OCARINA_FAIRY);
    if (!time && !fairy) return 0;   /* the game's own counts show nothing yet: look again */
    const char *want = ocarina_names[time ? 1 : 0];
    char now[64];
    if (!string_text(c, mgr, F_EQUIP_OCARINA, now)) {
        G.mend_ocarina = G.ocarina_pushed = 0;
        return 0;
    }
    if (!strcmp(now, want) || (now[0] && strcmp(now, ocarina_names[0]))) {   /* there, or better than asked, or a name this file does not know */
        if (G.ocarina_pushed && !strcmp(now, want)) hos_log("coop: sync: Link's ocarina is '%s', as the ocarina the room gave needs", want);
        if (ocarina_known(now)) ocarina_wish();
        G.mend_ocarina = G.ocarina_pushed = 0;
        return 0;
    }
    if (!push_string(c, mgr, F_EQUIP_OCARINA, want)) return 0;
    G.ocarina_wait = OCARINA_WAIT, G.ocarina_pushed = 1;
    hos_log("coop: sync: Link's ocarina '%s' -> '%s' for the ocarina the room gave (through the game's String64 queue)", now, want);
    return 1;
}

/* The magic meter (PlayerStatus.MPMax is its size, PlayerStatus.MP the magic in it). The game writes the magic it holds back into MP at every frame,
   behind any set from outside (in a solo game MP was set to 100 and 240 by the same drain, ours first, and read 240; a set of MP after a set of the size,
   an add to PlayerStatus.MPEconomy from either thread and a set from Link's update changed nothing either): no set of MP lands, and a set of the size
   alone leaves the bar empty. What changes the held magic is the game's own pickup (Pouch_AddByActorName, f_8112d570): the Magic Meter writes size and
   magic together (240), but only while the size is 0 or less, so a size set by flag first blocks it; Double Magic always writes (480), also over a size
   of 0 (a solo game filled the bar from 0 with each, and from 240 with Double Magic, within ten presents of the give from Link's update, also with
   the items' own count already 1). So a size the room gave is not set by flag: progress_write notes it (meter_note) and Link's update
   (hos_oot_coop_meter_update, the game thread, under the progress ticket) gives the item by name through the game's own give (oot_pouch_change): the
   Magic Meter when the player has no meter and the room's is 240 or less, else Double Magic, so a room's 480 given to a player with none is Double
   Magic at once. Only upward (apply_value refused a size the game has), once the game is idle (no event, room in its rings, the manager the one
   bound) and never on a temporary copy (no ticket). A give waits METER_WAIT updates for the drain to show the size; a size that never shows is
   asked at most METER_GIVES times and then given up. */
enum { METER_WAIT = 20, METER_GIVES = 6, METER_SINGLE = 240 };
static const char *const meter_items[2] = {"Item_FairyBless_MP", "Item_FairyBless_MPDouble"};

/* No event is playing: [[0x84c9e090] + 104] (the event manager's current event) is 0, as the present reads it for the chat and the kit for its give. */
static int events_idle(Ctx *c) {
    const uint64_t holder = recomp_load64(c, 0x84c9e090ULL), events = rd_ok(holder, 8) ? recomp_load64(c, holder) : 0;
    return rd_ok(events, 112) && !recomp_load64(c, events + 104);
}

/* An event is playing in this game (events_idle: the one test of the chat's feed, the kit's give and the meter's): what the room has waits.
   The present goes on reading this game's flags and sending them, and calls no apply while the event lasts: the values stay queued in the
   engine (coop_sync_pending counts them; none is lost, a flag the game got itself meanwhile is not set again) and are set in the first
   frame after it ends. A cutscene or a conversation watches and changes flags as it plays (a door that opens in it, a chest it shows); a
   value set from outside in the middle of it is not what the scene was written for. One event holds at most EVENT_HOLD_MS (a
   conversation left open, a scene that does not end, an event manager that does not read: events_idle is false then too): after that
   the values are set while it goes on, with a line, and the next event is held again from its start. 1: hold this frame. It is called
   once a frame while Link is in play, so a pause menu or a load in the middle of an event ends the count (events_forget). */
enum { EVENT_HOLD_MS = 300000 };

static void events_forget(void) {
    G.event_since = 0, G.event_on = G.event_said = G.event_released = 0, G.event_held = 0;
}

static int events_hold(Ctx *c, uint64_t now) {
    if (events_idle(c)) {
        if (G.event_on) G.ev_end = now;
        if (G.event_said) hos_log("coop: sync: the event ended after %.1f s: the room's values (%u) are set now", (double)(now - G.event_since) / 1000.0, G.event_held);
        events_forget();
        return 0;
    }
    if (G.event_released) return 0;
    if (!G.event_on) G.event_on = 1, G.event_since = now, G.ev_start = G.ev_end && now - G.ev_end <= CHEST_EVENT_MS ? G.ev_start : now;
    if (G.eng && TryAcquireSRWLockExclusive(&G.lock)) {   /* (the co-op thread has the engine some frames: the last count stands) */
        G.event_held = (unsigned)coop_sync_pending(G.eng);
        ReleaseSRWLockExclusive(&G.lock);
    }
    if (now - G.event_since >= EVENT_HOLD_MS) {
        G.event_released = 1, G.event_said = 0;
        hos_log("coop: sync: an event has played for %u s: the room's values (%u) are set now, while it plays", EVENT_HOLD_MS / 1000, G.event_held);
        return 0;
    }
    if (!G.event_said && G.event_held) {
        G.event_said = 1;
        hos_log("coop: sync: an event is playing: the room's values (%u) are set when it ends (at most %u s)", G.event_held, EVENT_HOLD_MS / 1000);
    }
    return 1;
}

/* ---- a beaten boss: the room's proof is held back, and the end set is given whole (boss_sets above; docs/coop.md, "A beaten boss") */

/* What the room gave of the bosses' sets is forgotten (a save is played anew): the proof must come again. */
static void boss_clear(void) {
    memset(G.boss_have, 0, sizeof G.boss_have);
    G.boss_wait = G.boss_said = 0;
}

/* A value the room gave this game (an apply the engine handed out, that the game does not show yet): a boss's proof flag is held, not written. 1 when it was one.
   What is held belongs to the room and the save it came in. Called by progress_write, with G.lock held. */
static int boss_hold(uint32_t hash) {
    unsigned bit = 0;
    const int b = boss_proof_of(hash, &bit);
    if (b < 0) return 0;
    if (G.boss_wait && (G.boss_session != G.gameplay.context.room_session || G.boss_save != G.save_generation)) boss_clear();
    G.boss_session = G.gameplay.context.room_session, G.boss_save = G.save_generation, G.boss_gen = G.area_generation;
    G.boss_have[b] |= 1u << bit, G.boss_wait |= 1u << b;
    return 1;
}

/* The ask the present makes through the progress ticket at each frame while a boss's proof is held (G.boss_wait). For each such boss whose proof is whole (every
   flag of it held from the room, or this game's own value already the one the end leaves) and not all this game's own (a game that fought and won itself keeps
   its own end), once this game is outside the boss's dungeon (and out of the dream world, where a rematch plays the same death settings) and no event plays, the
   whole end set is written in this frame: the proof flags and the rest of the set not at the value the end leaves them at, in the order of the list, then the quest's
   step from a step before the end. All of it or none: a flag or the quest step this game lacks (or a step the Enum does not list) skips the set (counted, said), a
   ring with no room for all of it waits for the next frame. 1 when a set was given. */
static int boss_apply(Ctx *c, uint64_t mgr) {
    if (!G.boss_wait) return 0;
    if (G.boss_session != G.gameplay.context.room_session || G.boss_save != G.save_generation) {   /* the room or the save it came from is gone */
        boss_clear();
        return 0;
    }
    int given = 0;
    char map[64];
    const int known = string_text(c, mgr, F_CURRENT_MAP, map);
    for (unsigned b = 0; b < BOSS_N; b++) {
        if (!(G.boss_wait >> b & 1)) continue;
        const BossSet *s = &boss_sets[b];
        unsigned np = 0, nm = 0, nsteps = 0, have = 0, local = 0;
        while (np < BOSS_PROOF && s->proof[np].hash) np++;
        while (nm < BOSS_MEMBERS && s->members[nm].hash) nm++;
        while (nsteps < BOSS_STEPS && s->steps[nsteps]) nsteps++;
        uint64_t e[BOSS_PROOF + BOSS_MEMBERS];
        uint32_t lacks = 0;
        for (unsigned i = 0; i < np + nm; i++) {
            const BossFlag *f = i < np ? &s->proof[i] : &s->members[i - np];
            e[i] = entry_of(c, mgr, C_BOOL, BOOL_SIZE, f->hash);
            if (!e[i]) lacks = f->hash;
        }
        for (unsigned i = 0; i < np; i++) {
            if (e[i] && (recomp_load8(c, e[i] + B_CURRENT) != 0) == (s->proof[i].end != 0)) local |= 1u << i;
            if ((local | G.boss_have[b]) >> i & 1) have |= 1u << i;
        }
        if (have != (1u << np) - 1) continue;   /* the proof is not whole: nothing is given of a boss that may not have died */
        if (local == (1u << np) - 1) {          /* this game's own end of the fight: it stands */
            G.boss_have[b] = 0, G.boss_wait &= ~(1u << b);
            continue;
        }
        const uint64_t step = entry_of(c, mgr, C_ENUM, ENUM_SIZE, s->quest);
        const uint32_t cur = step ? (uint32_t)recomp_load32(c, step + I_CURRENT) : 0;
        int at = -1;
        for (unsigned k = 0; k < nsteps; k++)
            if (s->steps[k] == cur) at = (int)k;
        if (!lacks && !step) lacks = s->quest;
        if (!lacks && at < 0) lacks = cur;
        if (lacks) {
            G.boss_have[b] = 0, G.boss_wait &= ~(1u << b), G.boss_skipped++;
            hos_log("coop: boss: %s was beaten in the room, but %08x of its end set is not in this game's data: it is skipped as a whole (%u so far)", s->name, lacks, G.boss_skipped);
            continue;
        }
        if (!events_idle(c) || !known || G.boss_gen == G.area_generation || !strcmp(map, s->scene) || !strcmp(map, "DreamWorld")) {
            if (!(G.boss_said >> b & 1)) {
                G.boss_said |= 1u << b;
                hos_log("coop: boss: %s was beaten in the room: its end set (%u flags and the quest step) waits until this game is outside %s and no event plays (and, when the proof came in this scene, until the next scene loads)", s->name, np + nm, s->scene);
            }
            continue;
        }
        unsigned nb = 0;
        for (unsigned i = 0; i < np + nm; i++) {
            const BossFlag *f = i < np ? &s->proof[i] : &s->members[i - np];
            nb += (recomp_load8(c, e[i] + B_CURRENT) != 0) != (f->end != 0);
        }
        const int write_step = at < (int)s->end_at;
        if (!a64_lookup(SET_BOOL_FN) || (write_step && !a64_lookup(SET_ENUM_FN)) || !ring_room_n(c, mgr, C_BOOL, nb) ||
            (write_step && !ring_room_n(c, mgr, C_ENUM, 1)))
            continue;   /* the game's queues have no room for all of it: the next frame */
        unsigned wrote = 0;
        for (unsigned i = 0; i < np + nm; i++) {
            const BossFlag *f = i < np ? &s->proof[i] : &s->members[i - np];
            if ((recomp_load8(c, e[i] + B_CURRENT) != 0) != (f->end != 0) && set_flag(c, mgr, 0, f->hash, f->end)) wrote++;
        }
        if (write_step && set_enum(c, mgr, s->quest, s->end)) wrote++;
        G.boss_have[b] = 0, G.boss_wait &= ~(1u << b);
        G.applied[COOP_CAT_PROGRESS] += wrote, G.applied_total += wrote;
        hos_log("coop: boss: %s was beaten in the room: its end set is given in one frame: %u flags%s", s->name, nb,
                write_step ? " and the quest step" : " (the quest step is at its end already)");
        given = 1;
    }
    return given;
}

/* ---- a dungeon's guard flags: held while this game is inside their dungeon (guard_flags above; docs/coop.md, "A dungeon's guard flags") */

/* What the room gave of the guard flags is forgotten (a save is played anew: the room hands its values out again). */
static void guard_clear(void) {
    G.guard_held = 0, G.guard_said = 0;
}

/* The place of a flag in guard_flags, -1 when it is none of them. */
static int guard_of(uint32_t hash) {
    for (unsigned i = 0; i < GUARD_N; i++)
        if (guard_flags[i].hash == hash) return (int)i;
    return -1;
}

/* A value the room gave this game, that the game does not show yet: a guard flag is held, not written, while this game is inside the dungeon that owns it or does not know
   where it is (it may be in it). 1 when it was held; 0 for any other flag, and for a guard flag while the game is in another map. What is held belongs to the room and the
   save it came in. Called by progress_write, with G.lock held. */
static int guard_hold(Ctx *c, uint64_t mgr, uint32_t hash) {
    const int i = guard_of(hash);
    if (i < 0) return 0;
    const char *scene = guard_scenes[guard_flags[i].scene];
    char map[64];
    if (string_text(c, mgr, F_CURRENT_MAP, map) && strcmp(map, scene)) return 0;   /* another map: nothing of the dungeon is built here, so the flag is set at once */
    if (G.guard_session != G.gameplay.context.room_session || G.guard_save != G.save_generation) guard_clear();   /* another room or save: what was held is not this one's */
    G.guard_session = G.gameplay.context.room_session, G.guard_save = G.save_generation;
    G.guard_held |= 1ull << i;
    if (!(G.guard_said >> guard_flags[i].scene & 1)) {
        G.guard_said |= 1u << guard_flags[i].scene;
        hos_log("coop: sync: the room gave this game a flag of %s that the rooms there read as they are built: it is held until this game is outside it", scene);
    }
    return 1;
}

/* The ask the present makes through the progress ticket at each frame while a guard flag is held (G.guard_held): the held flags of the dungeons this game is not inside are set,
   in the list's order, by the game's own setter, once each. One the game shows already is dropped without a set (its own switch was first), so is one this game's table lacks,
   and a ring with no room for the next one waits for the next frame; while this game does not know where it is nothing is set. 1 when a flag was set. */
static int guard_apply(Ctx *c, uint64_t mgr) {
    if (G.guard_session != G.gameplay.context.room_session || G.guard_save != G.save_generation) guard_clear();   /* the room or the save it came from is gone */
    char map[64];
    if (!string_text(c, mgr, F_CURRENT_MAP, map)) return 0;
    unsigned wrote = 0;
    for (unsigned i = 0; i < GUARD_N; i++) {
        if (!(G.guard_held >> i & 1) || !strcmp(map, guard_scenes[guard_flags[i].scene])) continue;
        const GFlag *f = flag_by_hash(guard_flags[i].hash);
        if (f && raw_of(c, f) != !f->inv) {
            if (!set_flag(c, mgr, 0, f->hash, !f->inv)) break;   /* the game's queue has no room for it: the next frame */
            wrote++;
        }
        G.guard_held &= ~(1ull << i), G.guard_said &= ~(1u << guard_flags[i].scene);
    }
    G.applied[COOP_CAT_PROGRESS] += wrote, G.applied_total += wrote;
    if (wrote) hos_log("coop: sync: this game is in %s: the %u guard flag%s the room gave it inside their dungeon %s set now", map, wrote, wrote == 1 ? "" : "s", wrote == 1 ? "is" : "are");
    return wrote != 0;
}

static void meter_clear(void) {
    G.meter_want = 0, G.meter_wait = 0, G.meter_gives = 0;
    __atomic_store_n(&hos_oot_coop_meter_wanted, 0, __ATOMIC_RELEASE);
}

/* The room's size, as the progress writer took it (above what the game shows): wanted from now on, never lowered. */
static void meter_note(int32_t value) {
    if (value <= G.meter_want) return;
    G.meter_want = value;
    __atomic_store_n(&hos_oot_coop_meter_wanted, 1, __ATOMIC_RELEASE);
    hos_log("coop: sync: the room's magic meter is %d: Link's game is given it by the game's own pickup, from Link's update", value);
}

/* One look from Link's update at the size: the game's pickup asked for the next item when the size is below what the room gave. 1 when the give was
   called (its event status is not an error), else 0: waiting for the drain or for the game to be idle, done, or given up. */
static int mend_meter(Ctx *c, uint64_t mgr) {
    if (!G.meter_want) return 0;
    const uint64_t size = entry_of(c, mgr, C_INT, INT_SIZE, F_MAGIC_SIZE);
    if (!size) {   /* no such flag: left alone */
        meter_clear();
        return 0;
    }
    const int32_t now = (int32_t)recomp_load32(c, size + I_CURRENT);
    if (now >= G.meter_want) {
        if (G.meter_gives) hos_log("coop: sync: Link's magic meter is %d, as the room's meter needs (the game's own pickup filled it)", now);
        meter_clear();
        return 0;
    }
    if (G.meter_wait) {
        G.meter_wait--;
        return 0;
    }
    if (G.meter_gives >= METER_GIVES) {
        hos_log("coop: sync: Link's magic meter stays %d after %u gives of the game's pickup; gave up (the room's meter is %d)", now, G.meter_gives, G.meter_want);
        meter_clear();
        return 0;
    }
    const uint64_t holder = recomp_load64(c, GAMEDATA_SLOT);
    if (!rd_ok(holder, 8) || recomp_load64(c, holder) != mgr || !events_idle(c) || !ring_room(c, mgr, C_INT) || !ring_room(c, mgr, C_BOOL)) return 0;
    const char *item = meter_items[now > 0 || G.meter_want > METER_SINGLE];
    const int status = oot_pouch_change(c, item, 1);   /* (-1: the pouch is not ready and nothing happened) */
    G.meter_gives++, G.meter_wait = METER_WAIT;
    hos_log("coop: sync: Link's magic meter is %d, the room's %d: %s given through the game's own pickup (event status %d)", now, G.meter_want, item, status);
    return status >= 0;
}

/* Link's equipment user, [[actor + 0x270] + 0x200], whose +0x18 names the actor as its owner (as host/oot_coop_players.c reads it for the bodies): 0 when a link of the
   chain does not read or does not lead back to the actor, so that the game is never called with something that is not Link's. */
static uint64_t link_equipment(Ctx *c, uint64_t actor) {
    const uint64_t parts = rd_ok(actor, 0x278) ? recomp_load64(c, actor + 0x270) : 0;
    const uint64_t eu = rd_ok(parts, 0x208) ? recomp_load64(c, parts + 0x200) : 0;
    return rd_ok(eu, 0x13c4) && recomp_load64(c, eu + 0x18) == actor ? eu : 0;
}

/* The ocarina in Link's hands. PlayerStatus.EquipOcarina names the ocarina D-pad Left takes out, but the game puts the piece into Link's equipment only when it asks the
   equipment user for the accessory kinds (EquipmentUser_RefreshKind, f_82e16c80(eu, kind); kinds 13 to 16, of which 13 and 16 read EquipOcarina): when a save loads and
   when the equipment user is set up with its actor (f_82e16290, read in the lifted code and not seen in a run), not because a name was written while he stands there (a
   pair run: the name read back, D-pad Left took nothing out). So once the mend has the name right (ocarina_wish), Link's update asks the game for kinds 13 and 16, once (the
   game's own refresh of every slot asks the same, and its AI node that equips one slot from the game's data asks for one kind): when the live name has read as the same
   ocarina's for OCARINA_STABLE updates of Link in a row, with no event playing, his equipment user at hand and the manager the bound one
   (hos_oot_coop_ocarina_update has seen to the ticket: a save played, no pause or load, consent, never a copy).
   A name that does not read, is none, is not an ocarina's or changes starts the count again; a build without the routine drops the wish. 1 when the game was asked. */
static int mend_equip(Ctx *c, uint64_t mgr, uint64_t actor) {
    if (!G.ocarina_wish) return 0;
    const A64Fn refresh = a64_lookup(REFRESH_KIND_FN);
    if (!refresh) {
        hos_log("coop: sync: the game's equipment refresh (f_82e16c80) is missing in this build: the ocarina the room gave comes out of the next load");
        ocarina_drop();
        return 0;
    }
    const uint64_t holder = recomp_load64(c, GAMEDATA_SLOT), eu = link_equipment(c, actor);
    char now[64];
    if (!rd_ok(holder, 8) || recomp_load64(c, holder) != mgr || !events_idle(c) || !eu || !string_text(c, mgr, F_EQUIP_OCARINA, now) || !ocarina_known(now)) {
        G.ocarina_seen = 0;
        return 0;
    }
    if (G.ocarina_seen && !strcmp(now, G.ocarina_read)) G.ocarina_seen++;
    else G.ocarina_seen = 1, snprintf(G.ocarina_read, sizeof G.ocarina_read, "%s", now);
    if (G.ocarina_seen < OCARINA_STABLE) return 0;
    const unsigned slot[2] = {OCARINA_SLOT_A, OCARINA_SLOT_B};
    int answer[2];
    for (int i = 0; i < 2; i++) {
        const Ctx saved = *c;
        c->x[0] = eu, c->x[1] = slot[i], c->x[30] = 0;
        refresh(c);
        answer[i] = (int)(c->x[0] & 1);
        *c = saved;
    }
    hos_log("coop: sync: Link's equipment asked for the ocarina '%s' (slots %u and %u, the game answered %d and %d)", now, slot[0], slot[1], answer[0], answer[1]);
    ocarina_drop();
    return 1;
}

/* The table read both ways before a save is shared: CHECK_FLAGS Bool flags spread over the table and the scene-change
   flags, each by the table and by the game's getter. The mismatches (0: the table is as this file reads it). */
static int check_table(Ctx *c, uint64_t mgr, int *checked) {
    const uint64_t k = mgr + C_BOOL, table = recomp_load64(c, k + CN_TABLE), entries = recomp_load64(c, k + CN_ENTRIES);
    const uint32_t cap = (uint32_t)recomp_load32(c, k + CN_CAP), count = (uint32_t)recomp_load32(c, k + CN_COUNT);
    int bad = 0, n = 0;
    *checked = 0;
    if (!cap || !count || !rd_ok(table, 8ull * cap) || !rd_ok(entries, (uint64_t)count * BOOL_SIZE)) return 1;
    uint32_t hashes[CHECK_FLAGS + 4];
    for (uint32_t i = 0, step = cap / CHECK_FLAGS ? cap / CHECK_FLAGS : 1; i < cap && n < CHECK_FLAGS; i += step) {
        uint32_t j = i;
        while (j < cap && !recomp_load32(c, table + 8ull * j)) j++;
        if (j < cap) hashes[n++] = (uint32_t)recomp_load32(c, table + 8ull * j);
    }
    for (int i = 0; i < 4; i++) hashes[n++] = transition_flags[i];
    for (int i = 0; i < n; i++) {
        const uint64_t e = entry_of(c, mgr, C_BOOL, BOOL_SIZE, hashes[i]);
        int got = 0;
        const int found = game_get_bool(c, mgr, hashes[i], &got);
        if (!found && !e) continue;
        ++*checked;
        if (!found || !e || (int)(recomp_load8(c, e + B_CURRENT) & 1) != got) {
            bad++;
            hos_log("coop: sync: flag %08x reads %d in the table (entry %#llx) and %d (found %d) by the game's getter", hashes[i],
                    e ? (int)recomp_load8(c, e + B_CURRENT) : -1, (unsigned long long)e, got, found);
        }
    }
    return bad;
}

/* ---- settings */

/* A category's mode: HOS_COOP_<CAT> (shared, own, pool) over the options file's coop_<cat> (the Co-op tab's rows: 0 own,
   1 shared, 2 pool); -1 when neither is set, -2 when the one set names a mode the category does not have. */
static int mode_of(const char *env, const char *key, int pool) {
    const char *v = getenv(env);
    int m = hos_ini_option(key, -1);
    if (v && *v) m = !strcmp(v, "own") ? COOP_MODE_OWN : !strcmp(v, "shared") ? COOP_MODE_SHARED : !strcmp(v, "pool") ? COOP_MODE_POOL : -2;
    return m == -1 || m == COOP_MODE_OWN || m == (pool ? COOP_MODE_POOL : COOP_MODE_SHARED) ? m : -2;
}

static void read_rules(CoopRules *r, int say) {
    static const char *const envs[COOP_CAT_N] = {"HOS_COOP_PROGRESS", "HOS_COOP_ITEMS", "HOS_COOP_SONGS", "HOS_COOP_QUEST",
                                                 "HOS_COOP_KEYS", "HOS_COOP_RUPEES", "HOS_COOP_AMMO"};
    static const char *const keys[COOP_CAT_N] = {"coop_progress", "coop_items", "coop_songs", "coop_quest", "coop_keys",
                                                 "coop_rupees", "coop_ammo"};
    coop_rules_default(r);
    for (int k = 0; k < COOP_CAT_N; k++) {
        const int m = mode_of(envs[k], keys[k], coop_cat_is_pool(k));
        if (m >= 0) r->mode[k] = (uint8_t)m;
        else if (m == -2 && say)
            hos_log("coop: sync: %s (or %s in the options file) is not %s; the default, %s, is used", envs[k], keys[k],
                    coop_cat_is_pool(k) ? "pool or own" : "shared or own", coop_mode_name(r->mode[k]));
    }
    for (int i = 0; ; i++) {
        const CoopFeatureRule *d = coop_feature_at(i);
        if (!d) break;
        const int value = hos_ini_option(d->key, d->def);
        if (!coop_feature_set(r, d->id, value) && say)
            hos_log("coop: sync: %s must be %d..%d; the default, %d, is used", d->key, d->lo, d->hi, d->def);
    }
    CoopRules as_set = *r;
    if (coop_rules_normalize(r) && say) {
        char a[200], b[200];
        coop_rules_text(&as_set, a, sizeof a);
        coop_rules_text(r, b, sizeof b);
        hos_log("coop: sync: the settings ask for %s; a room made with them uses %s", a, b);
    }
}

/* "hash=value@frame" items separated by ',' or ';' (hash in hex): set that flag at that frame of play, for tests. */
static void read_test_aid(void) {
    G.ntest = 0;
    const char *t = getenv("HOS_COOP_TEST_SET");
    while (t && *t && G.ntest < (int)(sizeof G.test / sizeof G.test[0])) {
        char *end;
        const unsigned long h = strtoul(t, &end, 16);
        if (*end != '=') break;
        const long v = strtol(end + 1, &end, 0);
        if (*end != '@') break;
        const unsigned long fr = strtoul(end + 1, &end, 0);
        G.test[G.ntest++] = (TestSet){(uint32_t)h, (int32_t)v, (uint32_t)fr, 0};
        while (*end == ',' || *end == ';' || *end == ' ') end++;
        t = end;
    }
    if (t && *t) hos_log("coop: test: HOS_COOP_TEST_SET is \"hash=value@frame,...\" (hex hash); stopped at \"%s\"", t);
}

/* ---- the engine's side of the co-op thread */

static void trace_line(void *user, const char *line) { (void)user, hos_log("coop: sync: %s", line); }

/* The engine's limits (coop_sync_limits), with G.lock held: a flag or counter of the table in that category. */
static uint32_t limit_fn(int cat, uint32_t hash, void *user) {
    (void)user;
    const GFlag *f = flag_by_hash(hash);
    return f && f->cat == cat ? f->max : 0;
}

static int ensure_engine(void) {
    if (G.eng) return 1;
    G.self_id = coop_client_id();
    CoopSync *e = coop_sync_new(G.self_id, 0);   /* the schema is the table's, once a save is played (bind) */
    if (!e) return 0;
    uint8_t key[16 + 32];   /* the index's key, and the seed of this start's identities and offer numbers */
    if (!G.self_id || !coop_random(key, sizeof key)) {   /* a seed others could guess would let them sign as this player */
        coop_sync_free(e);
        if (!G.said_random) hos_log("coop: sync: the system's random source failed; progress sync stays off");
        G.said_random = 1;
        return 0;
    }
    coop_sync_index_key(e, key);
    coop_sync_seed(e, key + 16);
    coop_sync_limits(e, limit_fn, NULL);
    coop_sync_observe_shared(e, hos_coop_chat_shared, NULL);
    coop_sync_temporary(e, coop_profile_active());
    if (TRACE_ON) coop_sync_trace(e, trace_line, NULL);
    AcquireSRWLockExclusive(&G.lock);
    G.eng = e;
    ReleaseSRWLockExclusive(&G.lock);
    return 1;
}

static int send_fn(int member, uint8_t kind, const uint8_t *bytes, size_t n, void *user) {
    (void)user;
    if (coop_profile_active() && kind != COOP_K_DIGEST) return 0; /* no borrowed progress can leave */
    return member ? coop_send_to(member, kind, bytes, n) : coop_send(kind, bytes, n);
}


/* G.lock held. What may be shown now, which is presentation only: not a save write, inventory change or download. 0: nothing (co-op is off, the live view is
   not joined or is of another room session than the engine was told, or the room's terms are not accepted: the rules, a permission, the key that signs them,
   the save, the room's mode, or on a copy the acceptance). Otherwise 1, plus 2 when the whole offer is accepted as well, which the durable capability needs
   (and the offer's numbers in the context, and a copy's kit): a member that just appeared, one not yet identified or one nobody accepted leaves the 1 as it
   is (the engine's presence does not depend on who else is in the room), and Go to friend (the temporary capability of a normal save) stands on the terms and
   on the one friend, not on the 2.
   *o: the engine's offer, its terms, unidentified and disagree counted as they concern the members shown. *members: the members this player accepted that the
   LIVE roster lists in the session the engine accepted them in. A roster the engine has not heard yet (the frames between the session's publication and
   view_changed) only changes who is in it: a newcomer is not, a member that left is not, the others are. *terms: what presentation is bound to. */
static int presentation_locked(const CoopView *v, CoopOffer *o, uint32_t *members, uint32_t *terms) {
    *members = *terms = 0;
    if (!G.eng || v->state != COOP_JOINED || v->session != G.view.session) return 0;
    coop_sync_temporary(G.eng, coop_profile_active());
    const int offered = coop_sync_offer(G.eng, o, coop_now_ms());
    CoopPresence p;
    if (!coop_sync_presence(G.eng, &p, coop_now_ms())) return 0;
    for (int i = 0; i < v->n; i++) {
        const int id = v->member[i].id;
        if (id >= 1 && id <= COOP_MAX_MEMBERS && (p.members >> id & 1) && p.session[id] == v->member[i].session) *members |= 1u << id;
    }
    o->rules = p.rules, o->terms = p.terms, o->unidentified = 0, o->disagree = p.disagree;
    *terms = p.terms;
    return 1 | (offered && (coop_profile_active() ? o->presence_accepted : o->accepted && coop_sync_open(G.eng)) ? 2 : 0);
}
/* Kit consent is local and separate from see/talk, bound to this exact copy load. G.lock held. */
static int kit_consent_locked(const CoopView *view, const CoopOffer *offer) {
    return coop_profile_active() && offer->presence_accepted && G.kit_offer &&
           G.kit_offer == offer->token && G.kit_epoch == offer->rules.epoch &&
           G.kit_session == view->session && G.kit_generation == G.save_generation;
}
/* Which part of the kit's consent (kit_consent_locked) failed, for the log when a setup is cancelled (hold n7: "the kit's consent no longer holds" on both games, which
   says nothing about what). G.lock held. */
static const char *kit_consent_why(const CoopView *view, const CoopOffer *offer) {
    if (!coop_profile_active()) return "this is not a temporary copy";
    if (!offer->presence_accepted) return "this game's see-and-talk acceptance is gone";
    if (!G.kit_offer) return "no kit consent is recorded";
    if (G.kit_offer != offer->token) return "the room's offer is not the one the kit was accepted for";
    if (G.kit_epoch != offer->rules.epoch) return "the room's rules epoch is not the one the kit was accepted for";
    if (G.kit_session != view->session) return "the kit's consent was given in another room session";
    if (G.kit_generation != G.save_generation) return "the save was loaded again or its tables were rebuilt";
    return "the kit's consent no longer holds";
}
static int kit_stamp_locked(const CoopView *view, const CoopOffer *offer, char *out, size_t cap) {
    OotCoopKit kit;
    if (!coop_profile_active() || !offer->presence_accepted || !G.loaded || !G.gate || !G.save_generation ||
        oot_coop_kit_parse(&offer->rules, &kit) != OOT_KIT_VALID) return 0;
    return snprintf(out, cap, "%08x:%08x:%016llx:%016llx", offer->token, offer->rules.epoch,
                    (unsigned long long)view->session, (unsigned long long)G.save_generation) == 51;
}
int hos_oot_coop_kit_token(char *out, size_t cap) {
    if (!out || cap < 52) return 0;
    out[0] = 0;
    if (!coop_profile_active() || !TryAcquireSRWLockExclusive(&G.lock)) return 0;
    CoopView view;
    CoopOffer offer;
    uint32_t members = 0, terms = 0;
    coop_view_get(&view);
    const int ok = presentation_locked(&view, &offer, &members, &terms) && kit_stamp_locked(&view, &offer, out, cap);
    ReleaseSRWLockExclusive(&G.lock);
    return ok;
}
int hos_oot_coop_kit_accept(const char *stamp, uint32_t token) {
    if (!stamp || !coop_profile_active() || !TryAcquireSRWLockExclusive(&G.lock)) return 0;
    CoopView view;
    CoopOffer offer;
    uint32_t members = 0, terms = 0;
    char expected[64] = {0};
    coop_view_get(&view);
    const int ok = presentation_locked(&view, &offer, &members, &terms) && token == offer.token &&
                   kit_stamp_locked(&view, &offer, expected, sizeof expected) && !strcmp(stamp, expected);
    if (ok) {
        G.kit_offer = offer.token, G.kit_epoch = offer.rules.epoch;
        G.kit_session = view.session, G.kit_generation = G.save_generation;
        hos_log("coop: kit: explicitly accepted this copy's sword-practice kit; normal saves are unchanged");
    }
    ReleaseSRWLockExclusive(&G.lock);
    return ok;
}

/* The engine owns consent; the session gets only current member/session bindings (G.lock held). The session thread may only narrow what the game thread
   granted: everything when the room's terms or this player's own room are not the ones it was given for; the durable capability and the offer's numbers when
   the whole offer is not accepted as it was (a newcomer, a member that left, an admission); on a copy the temporary capability (the kit's) and the kit
   consent when the whole offer is not accepted as it was or this copy load's consent is not what it was; and the binding of a member that is no longer
   accepted. A newcomer or a member that left takes nothing from the others, and nothing of what stands on the terms and one friend (bodies, labels, chat,
   Go to friend on a normal save).
   Read the live view, not G.view: a roster and a removal can arrive in the same receive batch before on_view. */
static void gameplay_revoke_locked(const CoopView *v) {
    CoopGameplayContext c = G.gameplay.context;
    if (!c.capabilities) return;
    CoopOffer o;
    uint32_t members = 0, terms = 0;
    const int present = presentation_locked(v, &o, &members, &terms);
    int drop_kit = 0;
    const char *why = "";     /* what the log says when this cancels a kit setup (hold n6: a ready kit was cancelled with nothing in the log) */
    if (!present || v->session != c.room_session || terms != c.terms) {
        why = !present ? "presence is no longer accepted (the room's terms or the members this game accepted changed)" :
              v->session != c.room_session ? "this game's own room session changed" : "the room's terms changed";
        c = (CoopGameplayContext){0};
        drop_kit = 1;
    } else {
        const int whole = (present & 2) && o.token == c.offer && o.rules.epoch == c.rules_epoch;
        const unsigned drop = (!whole || coop_profile_active() ? COOP_GAMEPLAY_DURABLE : 0) |
                              (coop_profile_active() && (!whole || !kit_consent_locked(v, &o)) ? COOP_GAMEPLAY_TEMPORARY : 0);
        if (!whole) c.offer = c.rules_epoch = 0;
        if (c.capabilities & drop) c.capabilities &= ~drop, drop_kit = 1,
            why = !whole ? "the whole offer is no longer accepted as it was (a newcomer, a member that left, other rules)" : kit_consent_why(v, &o);
        if (G.kit_offer && !((present & 2) && kit_consent_locked(v, &o))) drop_kit = 1, why = why[0] ? why : kit_consent_why(v, &o);
        for (int id = 1; id <= COOP_GAMEPLAY_MEMBERS; id++)
            if (c.accepted_session[id] && !(members & (1u << id))) c.accepted_session[id] = 0;
    }
    if (drop_kit) {
        G.kit_offer = 0;
        __atomic_store_n(&hos_oot_coop_kit_active, 0, __ATOMIC_RELEASE);
        if (G.kit.state == OOT_KIT_APPLYING || G.kit.state == OOT_KIT_READY) {
            hos_log("coop: kit: setup cancelled: %s; restart a temporary baseline for another kit", why);
            G.kit.state = OOT_KIT_CANCELLED;
        }
    }
    coop_gameplay_publish(&G.gameplay, c.capabilities ? &c : NULL);
    if (!(c.capabilities & COOP_GAMEPLAY_PRESENTATION)) __atomic_store_n(&G.presence, 0, __ATOMIC_RELEASE);
}

static void publish_members(void) {
    CoopView v;
    coop_view_get(&v);
    if (G.eng) coop_sync_temporary(G.eng, coop_profile_active());
    uint32_t members = 0;
    for (int i = 0; G.eng && v.state == COOP_JOINED && i < v.n; i++)
        if (coop_sync_member_accepted(G.eng, v.member[i].id, v.member[i].session))
            members |= 1u << v.member[i].id;
    coop_accept_members(&v, members);
    CoopOffer offer;
    uint32_t presented = 0, terms = 0;
    const int presentation = presentation_locked(&v, &offer, &presented, &terms) != 0;
    coop_presence_members(&v, presentation ? presented : 0);
    __atomic_store_n(&G.pub_shown, presentation ? presented : 0, __ATOMIC_RELEASE);
    hos_oot_hits_room(presentation ? &offer.rules : NULL, presentation);
    gameplay_revoke_locked(&v);
    coop_download_members(&v, G.eng ? coop_sync_download_members(G.eng) : 0);
    offer.accepted = presentation;
    hos_coop_chat_room(&v, presentation ? &offer : NULL, presentation ? presented : 0);
}

static void on_message(int from, const uint8_t *bytes, size_t n, void *user) {
    const uint8_t kind = (uint8_t)(uintptr_t)user;
    if (coop_profile_active() && kind == COOP_K_SECTION) return;   /* identity/charter only, no temporary progress */
    AcquireSRWLockExclusive(&G.lock);
    if (G.eng) coop_sync_receive(G.eng, from, kind, bytes, n, coop_now_ms());
    publish_members();   /* revocations take effect before the next event in this receive batch */
    ReleaseSRWLockExclusive(&G.lock);
}

/* A file of n bytes only this account reads: written beside path and moved over it. 1 when done. */
static int write_private(const char *path, const void *bytes, size_t n) {
    char tmp[1100];
    if ((size_t)snprintf(tmp, sizeof tmp, "%s.tmp", path) >= sizeof tmp) return 0;
#ifdef _WIN32
    FILE *f = fopen(tmp, "wb");
    const int ok = f && fwrite(bytes, 1, n, f) == n;
    if (f && fclose(f)) return 0;
#else
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    int ok = fd >= 0 && write(fd, bytes, n) == (ssize_t)n;
    if (fd >= 0) ok &= fsync(fd) == 0, ok &= close(fd) == 0;
#endif
    return ok && MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING);
}

static void make_private_dir(const char *dir) {
#ifdef _WIN32
    CreateDirectoryA(dir, NULL);
#else
    mkdir(dir, 0700);
    chmod(dir, 0700);   /* (a folder an earlier run made readable to others) */
#endif
}

/* The maker's key for the room of code (32 random bytes) in <user>/coop-keys, so that a maker whose game started again
   signs the room's rules and removals with the same key. The file is named by a hash of the room's secret, and the key
   is mixed with the secret before use (coop_state.c), so the file alone signs nothing; with the secret, whoever can read
   it acts as the room's maker, so the folder is this account's alone (0700, the file 0600). make: a room this session
   made gets one when it has none. 1 and the key in key when there is one. */
static int room_key(const char *code, int make, uint8_t key[32]) {
    if (!hos_user_dir) return 0;
    uint8_t h[8];
    coop_blake2b(h, sizeof h, NULL, 0, code, strlen(code));
    char dir[1024], path[1100];
    if ((size_t)snprintf(dir, sizeof dir, "%s/coop-keys", hos_user_dir) >= sizeof dir) return 0;
    snprintf(path, sizeof path, "%s/%02x%02x%02x%02x%02x%02x%02x%02x.key", dir, h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7]);
    FILE *f = fopen(path, "rb");
    uint8_t b[33];
    const size_t n = f ? fread(b, 1, sizeof b, f) : 0;
    if (f) fclose(f);
    if (n == 32) {
        memcpy(key, b, 32);
        make_private_dir(dir);
#ifndef _WIN32
        chmod(path, 0600);
#endif
        return 1;
    }
    if (f)
        hos_log("coop: sync: the room's key file in %s is damaged (not 32 bytes); %s", dir,
                make ? "a new key replaces it, so this game no longer signs the rules the room accepted from it"
                     : "this game does not sign the room's rules");
    if (!make || !coop_random(key, 32)) return 0;
    make_private_dir(dir);
    if (!write_private(path, key, 32)) {
        hos_log("coop: sync: the room's key could not be kept in %s; a restart of this game ends its say over the room's rules", dir);
        return 1;
    }
    hos_log("coop: sync: the key this game signs the room's rules with is kept in %s (with the room's secret it acts as the "
            "room's maker: never hand out a copy of this folder or of the user folder)", path);
    return 1;
}

static void view_changed(const CoopView *v) {
    int ids[COOP_MAX_MEMBERS], n = 0;
    uint64_t sessions[COOP_MAX_MEMBERS];
    const int in_room = v->state == COOP_JOINED || v->state == COOP_RECONNECTING;
    int maker = in_room ? v->maker : 0;
    for (int i = 0; in_room && i < v->n; i++) {
        /* a member whose co-op version has not matched this game's yet, or is refused (host/coop.c's gate: nothing of it reaches here and nothing is
           sent to it) is not the engine's: not waited for to identify itself, offered or accepted, and the room goes on without it. It is
           the engine's from the moment its number matches, which is when the digest to a new member can go */
        if (v->member[i].compat != COOP_COMPAT_SAME) {
            if (v->member[i].id == maker) maker = 0;
            continue;
        }
        /* this player's own session is the one it joined with (the engine signs for it), whatever a roster lists */
        sessions[n] = v->member[i].id == v->self && v->session ? v->session : v->member[i].session;
        ids[n++] = v->member[i].id;
    }
    if (in_room && (strcmp(G.key_code, v->code) || (v->made && !G.has_room_key))) {   /* the file once per room, outside the lock */
        snprintf(G.key_code, sizeof G.key_code, "%s", v->code);
        G.has_room_key = room_key(v->code, v->made, G.room_key);
    }
    AcquireSRWLockExclusive(&G.lock);
    if (G.kit.state && (v->state != COOP_JOINED || v->session != G.view.session || strcmp(v->code, G.view.code))) {
        if (G.kit.state != OOT_KIT_CANCELLED)
            hos_log("coop: kit: setup cancelled: this game's view of the room changed (%s); restart a temporary baseline for another kit",
                    v->state != COOP_JOINED ? "no longer joined" : v->session != G.view.session ? "a new session" : "another room");
        G.kit.state = OOT_KIT_CANCELLED;
        __atomic_store_n(&hos_oot_coop_kit_active, 0, __ATOMIC_RELEASE);
    }
    G.view = *v;
    G.view_any = G.eng != NULL;   /* JOINED can arrive before the presenting thread creates the engine */
    if (G.eng) {
        G.view_seen = v->version;
        coop_sync_name(G.eng, v->name);   /* the player's own name, signed: the relay's roster may say another */
        if (in_room && G.has_room_key) coop_sync_room_seed(G.eng, v->code, G.room_key);
        coop_sync_room(G.eng, in_room ? v->code : "", v->self, ids, sessions, n, maker, coop_now_ms());
        CoopRules mine;
        read_rules(&mine, 0);
        coop_sync_settings(G.eng, &mine, in_room && v->made);
    }
    publish_members();
    ReleaseSRWLockExclusive(&G.lock);
}

/* Progress sync is on from here, once: at the game's start when HOS_COOP or the options file's coop= asks for co-op
   (start), or when the session first calls back, which it does only while its thread runs: co-op switched on in the
   Co-op tab after the start (coop_configure). Says what the settings ask for, then lets the present read the game. */
static void sync_on(void) {
    if (__atomic_exchange_n(&G.on, 1, __ATOMIC_ACQ_REL)) return;
    CoopRules r;
    read_rules(&r, 1);
    __atomic_store_n(&G.state, ST_ON, __ATOMIC_RELEASE);
}

static void on_view(const CoopView *v, void *user) {
    (void)user;
    if (v->state == COOP_OFF) {
        __atomic_store_n(&hos_oot_coop_kit_active, 0, __ATOMIC_RELEASE);
        view_changed(v);
        __atomic_store_n(&G.playing, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&G.presence_play, COOP_PRESENCE_CLOSED, __ATOMIC_RELEASE);
        __atomic_store_n(&G.on, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&G.state, G.probe ? ST_ON : ST_OFF, __ATOMIC_RELEASE);
        return;
    }
    sync_on();
    view_changed(v);
}

/* HOS_COOP_ACCEPT=always: every offer accepted, from the environment only (longshot_env.txt, a file players hand each
   other, cannot set it: host/hos_main.c env_line_allowed), so a file nobody checked cannot make a game take a room. */
static int accept_always(void) {
    const char *v = getenv("HOS_COOP_ACCEPT");
    return v && !strcmp(v, "always");
}

/* The engine's offer, with the relay's names for members not identified yet (G.lock held). */
static int offer_of(CoopOffer *o, uint64_t now) {
    const int has = coop_sync_offer(G.eng, o, now);
    OotCoopKit kit;
    const int status = oot_coop_kit_parse(&o->rules, &kit);
    if (has && !coop_profile_active() && status != OOT_KIT_OFF) {
        snprintf(o->refusal, sizeof o->refusal, "%s", status < 0 ? "Unsupported or incompatible temporary kit." :
                 "This kit needs Temporary save. Leave, make a copy, then join again.");
        o->accepted = 0, o->terms = 0;
        return 0;
    }
    for (int i = 0; i < o->n; i++)
        for (int k = 0; !o->member[i].name[0] && k < G.view.n; k++)
            if (G.view.member[k].id == o->member[i].id) snprintf(o->member[i].name, sizeof o->member[i].name, "%s", G.view.member[k].name);
    return has;
}

/* A key this player accepted, G.lock held. */
static int key_accepted(const char *key) {
    uint64_t kid;
    return coop_sync_key_parse(key, &kid) && coop_sync_accepted_key(G.eng, kid);
}

/* The members the other layers may show (host/oot_coop_players.c): in the room, identified, not removed by the maker,
   under the name their key was accepted with, and that key accepted by this player. */
static uint32_t shown_of(const CoopOffer *o) {
    uint32_t shown = 0;
    for (int i = 0; i < o->n && i < COOP_MAX_MEMBERS; i++) {
        const CoopOfferMember *m = &o->member[i];
        if (m->id >= 1 && m->id <= COOP_MAX_MEMBERS && m->heard && !m->removed && !m->accepted_as[0] && m->key[0] && key_accepted(m->key))
            shown |= 1u << m->id;
    }
    return shown;
}

/* What the menu reads (G.lock held): the offer offer_update settled on, whether this game is the maker, the
   contributors at most every 500 ms; and the members that may be shown. */
static void publish(const CoopOffer *o, int has, uint64_t now) {
    publish_members();
    const int maker = coop_sync_is_maker(G.eng), fresh = !G.pub_contrib_at || now - G.pub_contrib_at >= 500;
    CoopContributor k[PUB_CONTRIBUTORS];
    const int n = fresh ? coop_sync_contributors(G.eng, k, PUB_CONTRIBUTORS) : 0;
    if (!coop_profile_active()) __atomic_store_n(&G.pub_shown, shown_of(o), __ATOMIC_RELEASE);
    AcquireSRWLockExclusive(&G.pub_lock);
    G.pub = *o, G.pub_has = has, G.pub_maker = maker;
    if (fresh) memcpy(G.pub_contrib, k, sizeof *k * (size_t)n), G.pub_ncontrib = n, G.pub_contrib_at = now;
    ReleaseSRWLockExclusive(&G.pub_lock);

}

uint32_t hos_oot_coop_shown(void) { return __atomic_load_n(&G.pub_shown, __ATOMIC_ACQUIRE); }
int hos_oot_coop_playing(void) { return __atomic_load_n(&G.playing, __ATOMIC_ACQUIRE); }
int hos_oot_coop_presence_play(void) { return __atomic_load_n(&G.presence_play, __ATOMIC_ACQUIRE); }
int hos_oot_coop_presence(void) { return __atomic_load_n(&G.presence, __ATOMIC_ACQUIRE); }

/* From the HUD screen's own update (host/oot_hud_refresh.c, on the game's thread that runs it; never waiting): 1 once, when the game's HUD refresh is owed
   now and the caller makes it. It is owed HUD_REFRESH_MS after the last dungeon map, compass or boss key the room gave (hud_note), waits while the game
   is not in play (a load, the title screen, a scene change, the pause menu: the play clock stands) or an event plays (a cutscene, a conversation, the
   game's own get scene; an event manager that does not read counts as one), and is taken only by the call that returns 1: a write that came meanwhile
   keeps its own wait. */
int hos_oot_coop_hud_due(Ctx *c) {
    uint64_t at = __atomic_load_n(&G.hud_at, __ATOMIC_ACQUIRE);
    if (!at || coop_now_ms() < at + HUD_REFRESH_MS || !__atomic_load_n(&G.playing, __ATOMIC_ACQUIRE) || !events_idle(c)) return 0;
    return __atomic_compare_exchange_n(&G.hud_at, &at, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

int hos_oot_coop_presentation(CoopRules *rules, uint32_t *members) { return hos_oot_coop_presentation_wait(rules, members, 0) > 0; }

/* The same look with a wait: 1 presented, 0 not presented, -1 the lock stayed busy for all of wait_ms (nothing was read, so a busy lock says nothing of the terms: the duel's Ready waits the
   time it waits the kit's lock and then says "busy", never "not accepted"; the adapter's and the menu's looks give no wait and read a busy lock as 0 through the plain look above). */
int hos_oot_coop_presentation_wait(CoopRules *rules, uint32_t *members, uint32_t wait_ms) {
    if (rules) memset(rules, 0, sizeof *rules);
    if (members) *members = 0;
    if (!__atomic_load_n(&G.on, __ATOMIC_ACQUIRE)) return 0;
    const uint64_t start = coop_now_ms();
    while (!TryAcquireSRWLockExclusive(&G.lock)) {
        if (coop_now_ms() - start >= wait_ms) return -1;
        coop_sleep_ms(1);
    }
    CoopView view;
    CoopOffer offer;
    uint32_t mask = 0, terms = 0;
    coop_view_get(&view);
    const int ok = presentation_locked(&view, &offer, &mask, &terms) != 0;
    if (ok) {
        if (rules) *rules = offer.rules;
        if (members) *members = mask;
    }
    ReleaseSRWLockExclusive(&G.lock);
    return ok;
}

int hos_oot_coop_gameplay_register(const CoopGameplayWriter *writer) {
    AcquireSRWLockExclusive(&G.lock);
    const int ok = coop_gameplay_register(&G.gameplay, writer);
    ReleaseSRWLockExclusive(&G.lock);
    return ok;
}

int hos_oot_coop_gameplay_ticket(unsigned slot, unsigned member, CoopGameplayTicket *ticket) {
    if (!TryAcquireSRWLockExclusive(&G.lock)) return 0;
    const uint64_t session = member && member <= COOP_GAMEPLAY_MEMBERS ? G.gameplay.context.accepted_session[member] :
                             !member ? G.gameplay.context.room_session : 0;
    const int ok = coop_gameplay_ticket(&G.gameplay, slot, member, session, ticket);
    ReleaseSRWLockExclusive(&G.lock);
    return ok;
}

/* The same ask, told apart (the shared world's decision reads it): 1 given, 0 not available, -1 the lock is busy this moment (the ask is deferred, it is no revocation:
   hos_oot_coop_gameplay_ticket above says 0 for a busy lock, which is right for a caller that asks once a frame and only wants the ticket). *ticket is left alone for -1. */
int hos_oot_coop_gameplay_ticket_try(unsigned slot, unsigned member, CoopGameplayTicket *ticket) {
    if (!TryAcquireSRWLockExclusive(&G.lock)) return -1;
    const uint64_t session = member && member <= COOP_GAMEPLAY_MEMBERS ? G.gameplay.context.accepted_session[member] :
                             !member ? G.gameplay.context.room_session : 0;
    const int ok = coop_gameplay_ticket(&G.gameplay, slot, member, session, ticket);
    ReleaseSRWLockExclusive(&G.lock);
    return ok;
}

int hos_oot_coop_gameplay_dispatch(const CoopGameplayTicket *ticket, const void *payload, size_t size, void *game) {
    if (!TryAcquireSRWLockExclusive(&G.lock)) return -1;   /* defer, not a revocation */
    const int ok = coop_gameplay_dispatch(&G.gameplay, ticket, payload, size, game);
    ReleaseSRWLockExclusive(&G.lock);
    return ok;
}


/* No engine (co-op off, or no save played yet): nothing to read. */
static void publish_none(void) {
    coop_accept_members(NULL, 0);
    hos_coop_chat_room(NULL, NULL, 0);
    hos_coop_chat_scene(0);
    coop_presence_members(NULL, 0);
    AcquireSRWLockExclusive(&G.lock);
    coop_gameplay_publish(&G.gameplay, NULL);
    G.kit_offer = 0;
    __atomic_store_n(&G.scenes_shared, 0, __ATOMIC_RELEASE);   /* (no room: scenes are each player's own) */
    __atomic_store_n(&hos_oot_coop_kit_active, 0, __ATOMIC_RELEASE);
    if (G.eng && coop_profile_active()) coop_sync_presence_revoke(G.eng);
    __atomic_store_n(&G.presence, 0, __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&G.lock);
    coop_download_members(NULL, 0);
    __atomic_store_n(&G.pub_shown, 0, __ATOMIC_RELEASE);
    AcquireSRWLockExclusive(&G.pub_lock);
    if (G.pub_has || G.pub.n || G.pub_ncontrib || G.pub_maker)
        memset(&G.pub, 0, sizeof G.pub), G.pub_has = G.pub_maker = G.pub_ncontrib = 0, G.pub_contrib_at = 0;
    ReleaseSRWLockExclusive(&G.pub_lock);
    hos_oot_hits_room(NULL, 0);
}

/* The room's rule for story scenes, from the maker's signed rules: scenes are everybody's only when it says 1. A rule that is absent (an
   older maker's rules) or 0 is each player's own: the absence of a rule never shares anything. */
static int scenes_rule(const CoopRules *r) {
    int v = 0;
    return r && coop_feature_present(r, COOP_RULE_SCENES, &v) && v == 1;
}

/* The offer of the room (the co-op thread, G.lock held): accepted by the menu or the switch, logged when it changed and
   is not accepted, and published for the menu. */
static void offer_update(uint64_t now) {
    CoopOffer o;
    const uint32_t menu = __atomic_exchange_n(&G.want_accept, 0, __ATOMIC_ACQ_REL);   /* of the offer the menu showed */
    int has = offer_of(&o, now);
    const char *how = !has || o.accepted ? NULL : menu == o.token ? "in the menu" : accept_always() ? "HOS_COOP_ACCEPT=always" : NULL;
    if (how && coop_sync_accept(G.eng, o.token)) {
        int mode = COOP_ROOM_OFF;
        coop_feature_present(&o.rules, COOP_RULE_ROOM_MODE, &mode);
        hos_log("coop: sync: room accepted (%s); %s", how, coop_profile_active() ? "temporary kit only; no progress return" : mode == COOP_ROOM_PVP_SETUP ? "PvP setup only; no progress is shared" :
                coop_sync_copy_wanted(G.eng) ? "the save is copied first" : "values from it are applied");
        has = offer_of(&o, now);
    }
    if (o.token && !o.accepted && (o.token != G.logged || o.unidentified != G.logged_unid)) {
        const int again = G.logged != 0;
        G.logged = o.token, G.logged_unid = o.unidentified;
        char who[COOP_MAX_MEMBERS * 160] = "", rules[200];
        size_t at = 0;
        for (int i = 0; i < o.n && at < sizeof who; i++) {
            const CoopOfferMember *m = &o.member[i];
            at += (size_t)snprintf(who + at, sizeof who - at, "%s%s (member %d, %s%s%s%s%s%s)", i ? ", " : "", m->name, m->id,
                                   m->heard ? "key " : "not identified", m->key, m->accepted_as[0] ? ", a key you accepted as " : "",
                                   m->accepted_as, m->maker ? ", signs the rules" : "", m->removed ? ", removed by the maker: ignored" : "");
        }
        coop_rules_text(&o.rules, rules, sizeof rules);
        hos_log("coop: sync: %s; in the room: %s; rules: %s, signed by key %s",
                o.new_save ? "another save is played in the room: it gets the room's progress, which holds what the last save brought"
                : again    ? "the room changed (a member, the rules or the key that signs them)"
                           : "a room to accept",
                o.n ? who : "nobody else", rules, o.maker_key);
        if (o.maker_moved) hos_log("coop: sync: the relay names another member as the maker than the one whose key signs the rules; the signed rules stay");
        if (o.disagree)
            hos_log("coop: sync: members carry rules signed by different keys: before accepting, compare the key that signs these rules with the "
                    "maker's, by voice or chat");
        {
            int kept = 0;
            for (int i = 0; i < o.n; i++) kept += o.member[i].accepted;
            if (kept)
                hos_log("coop: sync: the %d player(s) you accepted stay shown and in chat; the %d player(s) who are new or changed wait until you accept "
                        "them. Only a change of the rules, a permission, the key that signs them or the save takes everyone until you accept again",
                        kept, o.pending);
        }
        if (o.unidentified)
            hos_log("coop: sync: %d member(s) in the room are not identified (never said who they are, or two keys present themselves for "
                    "one): the room cannot be accepted while they are in it (the maker can remove them, or everyone moves to a new room); "
                    "they get nothing, and the players you accepted are not affected",
                    o.unidentified);
        else if (coop_profile_active())
            hos_log("coop: presence: playing a temporary copy; accept the named members to see and talk. "
                    "No progress, items, pools or saves are shared (offer %08x)", o.token);
        else
            hos_log("coop: sync: nothing from the room is applied to this game until you accept it on the Co-op tab (offer %08x); the "
                    "save is copied to coop-backup in the user folder first. Your key pools count only the players you accept, among "
                    "those the maker lets use the pools at all; your story flags take what the players you accept took from the "
                    "players they accepted", o.token);
    }
    if (!o.token && o.disagree && !G.said_disagree)
        hos_log("coop: sync: the members carry rules signed by different keys, so this game takes no rules and applies nothing; ask the "
                "room's maker which key is theirs");
    G.said_disagree = !o.token && o.disagree;
    __atomic_store_n(&G.open, !coop_profile_active() && coop_sync_open(G.eng), __ATOMIC_RELEASE);
    {   /* the rule for story scenes, as the offer carries it, said when it changes */
        const int shared = has && scenes_rule(&o.rules);
        if (shared != __atomic_load_n(&G.scenes_shared, __ATOMIC_RELAXED)) {
            __atomic_store_n(&G.scenes_shared, shared, __ATOMIC_RELEASE);
            if (has)
                hos_log("coop: sync: story scenes: %s", shared ? "the room shares them: a scene one player watched counts as watched for everyone"
                        : "each player's own: every player watches each scene in their own game; what a scene gives stays shared");
        }
    }
    publish(&o, has, now);
}

int hos_oot_coop_offer(CoopOffer *out) {
    AcquireSRWLockShared(&G.pub_lock);
    *out = G.pub;
    const int has = G.pub_has;
    ReleaseSRWLockShared(&G.pub_lock);
    return has;
}
/* Download consent is separate from the native in-play/copy/apply gate. */
int hos_oot_coop_save_accept(uint32_t token) {
    AcquireSRWLockExclusive(&G.lock);
    int ok = G.eng && coop_sync_download_accept(G.eng, token);
    publish_members();
    ReleaseSRWLockExclusive(&G.lock);
    return ok;
}
int hos_oot_coop_save_binding(int member, CoopSaveBinding *out) {
    CoopView v;
    coop_view_get(&v);
    if (v.state != COOP_JOINED) return 0;
    AcquireSRWLockExclusive(&G.lock);
    int ok = G.eng && coop_sync_save_binding(G.eng, member, out) && out->own_session == v.session;
    if (ok) {
        int present = 0;
        for (int i = 0; i < v.n; i++) present |= v.member[i].id == member && v.member[i].session == out->peer_session;
        ok = present;
    }
    ReleaseSRWLockExclusive(&G.lock);
    return ok;
}

int hos_oot_coop_presence_accept(uint32_t token) {
    if (!coop_profile_active()) return 0;
    CoopView view;
    coop_view_get(&view);
    AcquireSRWLockExclusive(&G.lock);
    if (G.eng) coop_sync_temporary(G.eng, 1);
    const int ok = G.eng && view.state == COOP_JOINED && view.version == G.view.version &&
                   view.session == G.view.session && coop_sync_presence_accept(G.eng, token);
    if (ok) {
        CoopOffer offer;
        const int has = offer_of(&offer, coop_now_ms());
        publish(&offer, has, coop_now_ms());
        hos_log("coop: presence: see-and-talk acceptance on this temporary copy; no progress, items, pools or saves shared");
    }
    ReleaseSRWLockExclusive(&G.lock);
    return ok;
}

int hos_oot_coop_accept(uint32_t token) {
    if (coop_profile_active()) return 0;   /* see/talk and kit consent have separate explicit actions */
    AcquireSRWLockShared(&G.pub_lock);
    const int same = token && G.pub_has && token == G.pub.token, done = same && G.pub.accepted;
    const int ok = same && !G.pub.accepted && !G.pub.unidentified && !G.pub.refusal[0];
    ReleaseSRWLockShared(&G.pub_lock);
    if (ok) __atomic_store_n(&G.want_accept, token, __ATOMIC_RELEASE);
    return ok || done;
}

int hos_oot_coop_is_maker(void) {
    AcquireSRWLockShared(&G.pub_lock);
    const int maker = G.pub_maker;
    ReleaseSRWLockShared(&G.pub_lock);
    return maker;
}
/* The menu saved the maker's local draft. Publish it through the existing locked engine, never the joiner's defaults. */
int hos_oot_coop_rules_changed(void) {
    CoopRules mine;
    read_rules(&mine, 0);
    AcquireSRWLockExclusive(&G.lock);
    const int maker = G.eng && coop_sync_is_maker(G.eng);
    if (maker) {
        coop_sync_settings(G.eng, &mine, 1);
        if (coop_profile_active()) coop_sync_presence_revoke(G.eng);
        publish_members();
    }
    ReleaseSRWLockExclusive(&G.lock);
    return maker;
}


/* The maker's pool reset (G.lock held). A player still in the room when the pools are reset joins the new ones with
   what it took already taken, so a drainer is removed first. */
static void reset_pools(void) {
    const int ok = G.eng && coop_sync_reset_pools(G.eng);
    G.pub_contrib_at = 0;
    if (ok)
        hos_log("coop: sync: the pools are reset: every game joins them again with what they held for the players in the room; a player "
                "who drained a pool and is still in the room keeps what it took, so remove it first, then reset");
    else hos_log("coop: sync: pool reset refused: only the room's maker resets the pools");
}

int hos_oot_coop_reset_pools(void) {
    if (coop_profile_active()) return 0;
    const int maker = hos_oot_coop_is_maker();
    if (maker) __atomic_store_n(&G.want_reset, coop_now_ms(), __ATOMIC_RELEASE);
    else hos_log("coop: sync: pool reset refused: only the room's maker resets the pools");
    return maker;
}

/* The maker removes a key (G.lock held): a member that left, or one in the room. */
static void remove_key(const char *fingerprint) {
    uint64_t kid;
    const int ok = G.eng && coop_sync_key_parse(fingerprint, &kid) && coop_sync_remove_key(G.eng, kid);
    if (ok) hos_log("coop: sync: key %s removed: every game drops it and its pool records, and ignores it from now on", fingerprint);
    else hos_log("coop: sync: key %s was not removed: only the room's maker removes, and only a key the room knows", fingerprint);
    G.pub_contrib_at = 0;
    publish_members();
}

int hos_oot_coop_remove_key(const char *fingerprint) {
    uint64_t kid;
    if (!fingerprint || !coop_sync_key_parse(fingerprint, &kid)) return 0;
    AcquireSRWLockExclusive(&G.pub_lock);
    const int maker = G.pub_maker;
    if (maker) snprintf(G.want_remove, sizeof G.want_remove, "%s", fingerprint), G.want_remove_at = coop_now_ms();
    ReleaseSRWLockExclusive(&G.pub_lock);
    if (!maker) hos_log("coop: sync: key %s was not removed: only the room's maker removes", fingerprint);
    return maker;
}

int hos_oot_coop_contributors(CoopContributor *out, int max) {
    AcquireSRWLockShared(&G.pub_lock);
    const int n = G.pub_ncontrib < max ? G.pub_ncontrib : max;
    if (n > 0) memcpy(out, G.pub_contrib, sizeof *out * (size_t)n);
    ReleaseSRWLockShared(&G.pub_lock);
    return n > 0 ? n : 0;
}

/* A removal by fingerprint from the menu (the co-op thread, without G.lock): a member in the room that holds the key is
   removed at the relay too (coop_remove_member signs it through on_remove). */
static void remove_by_fingerprint(const char *fp) {
    uint64_t kid = 0, k;
    int member = 0;
    CoopOffer o;
    o.n = 0;
    AcquireSRWLockExclusive(&G.lock);
    if (G.eng && coop_sync_key_parse(fp, &kid)) coop_sync_offer(G.eng, &o, coop_now_ms());
    for (int i = 0; i < o.n; i++)
        if (o.member[i].heard && coop_sync_key_parse(o.member[i].key, &k) && k == kid) member = o.member[i].id;
    ReleaseSRWLockExclusive(&G.lock);
    if (member && coop_remove_member(member)) return;
    AcquireSRWLockExclusive(&G.lock);
    remove_key(fp);
    ReleaseSRWLockExclusive(&G.lock);
}

/* coop_remove_member's hook (coop.h): the maker's removal, signed, so that every game drops that identity. */
static int on_remove(int member, void *user) {
    (void)user;
    AcquireSRWLockExclusive(&G.lock);
    const int ok = G.eng && coop_sync_remove(G.eng, member);
    publish_members();
    ReleaseSRWLockExclusive(&G.lock);
    if (ok) hos_log("coop: sync: member %d removed: every game drops its identity and its pool records", member);
    return ok;
}

/* For the maker: the pool contributors that took more from the pools than they brought, when that changed (at most every
   10 s), G.lock held. A player who used keys others found is among them too; a drainer is the one nobody expected. */
static void say_spenders(uint64_t now) {
    if (now - G.spent_at < 10000 || !coop_sync_is_maker(G.eng)) return;
    CoopContributor k[24];
    const int n = coop_sync_contributors(G.eng, k, 24);
    uint64_t h = 0;
    for (int i = 0; i < n; i++)
        if (!k[i].self && !k[i].removed && (k[i].spent[0] > 0 || k[i].spent[1] > 0 || k[i].spent[2] > 0))
            for (int j = 0; j < 3; j++) h = (h ^ (uint64_t)k[i].spent[j] ^ (uint64_t)(uint8_t)k[i].key[j * 5] ^ (uint64_t)k[i].member << 40) * 0x100000001b3ull;
    if (h == G.spent_seen) return;
    G.spent_seen = h, G.spent_at = now;
    for (int i = 0; h && i < n; i++) {
        if (k[i].self || k[i].removed || !(k[i].spent[0] > 0 || k[i].spent[1] > 0 || k[i].spent[2] > 0)) continue;
        char who[COOP_NAME_MAX + 40];
        if (k[i].member) snprintf(who, sizeof who, "member %d, %s", k[i].member, k[i].name);
        else snprintf(who, sizeof who, "not in the room");
        hos_log("coop: sync: key %s (%s) took %lld keys, %lld rupees and %lld ammunition from the pools beyond what it brought; "
                "removing it gives back what it took (remove it before a pool reset: a reset while it is in the room keeps what it took)",
                k[i].key, who, (long long)k[i].spent[0], (long long)k[i].spent[1], (long long)k[i].spent[2]);
    }
}

/* The copy of the save an accepted room waits for, on the co-op thread without G.lock (it takes a while). The first copy
   for a room in this start of the game is kept out of the rotation ("first-<time>"), so the save from before the room
   outlasts the copies of later acceptances. A save being written meanwhile: the copy waits for the next step. */
static void make_snapshot(void) {
    AcquireSRWLockExclusive(&G.lock);
    const int want = G.eng && coop_sync_copy_wanted(G.eng);
    char room[sizeof G.view.code];
    snprintf(room, sizeof room, "%s", G.view.code);
    int first = 1;
    for (unsigned i = 0; i < G.nfirst && i < 8; i++) first &= strcmp(G.first_rooms[i], room) != 0;
    ReleaseSRWLockExclusive(&G.lock);
    if (!want) return;
    char path[1200];
    const int ok = hos_save_copy("coop-backup", first ? "first-" : NULL, 8, path, sizeof path);
    if (ok < 0) {
        if (!G.copy_busy_said) hos_log("coop: sync: the game is writing its save; the copy waits for it to finish");
        G.copy_busy_said = 1;
        return;
    }
    G.copy_busy_said = 0;
    if (ok && path[0])
        hos_log("coop: sync: the save as it was before this room%s is in %s (docs/coop.md: going back)%s", first ? "" : " was accepted again",
                path, first ? "; it is kept until you delete it" : "");
    else if (ok) hos_log("coop: sync: nothing saved yet, so nothing to copy before this room");
    else hos_log("coop: sync: the save could not be copied; nothing from the room is applied (accept again to try once more)");
    AcquireSRWLockExclusive(&G.lock);
    if (G.eng) coop_sync_copied(G.eng, ok);
    if (ok && first) snprintf(G.first_rooms[G.nfirst++ % 8], sizeof G.first_rooms[0], "%s", room);
    __atomic_store_n(&G.open, G.eng && coop_sync_open(G.eng), __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&G.lock);
}

/* What the engine refused and the identities it questioned, once a second (G.lock held). */
static void say_stats(uint64_t now) {
    if (now - G.checked_at < 1000) return;
    G.checked_at = now;
    CoopSyncStats st;
    coop_sync_stats(G.eng, &st);
    const unsigned ign = coop_sync_ignored(G.eng);
    if (st.rejected != G.rejected_seen)
        hos_log("coop: sync: %u values from the room were refused (flags this game does not share or values it does not take); %u in "
                "this session", st.rejected - G.rejected_seen, st.rejected);
    for (int id = 1; id <= COOP_MAX_MEMBERS; id++)
        if (ign >> id & 1 && !(G.ignored_seen >> id & 1))
            hos_log("coop: sync: member %d sent values this game does not take; nothing more is taken from it while it stays in the room", id);
    G.rejected_seen = st.rejected, G.ignored_seen = ign;
    if (st.schema_other != G.schema_other_seen) {
        G.schema_other_seen = st.schema_other;
        const int id = st.schema_other_member;
        if (id >= 1 && id <= COOP_MAX_MEMBERS && G.schema_said[id] != st.schema_other_value) {
            G.schema_said[id] = st.schema_other_value;
            hos_log("coop: sync: member %d's progress table is not this game's (its schema %08x, this game's %08x): another build of the game or another "
                    "list of story scenes. Nothing is merged with it and the room cannot be accepted while it is in it", id, st.schema_other_value, G.schema);
        }
    }
    if (st.own_key != G.own_key_seen && (!G.own_key_said || now - G.own_key_said >= 60000)) {
        G.own_key_said = now, G.own_key_seen = st.own_key;
        hos_log("coop: sync: member %d presents this game's own key for the room: another game holds a copy of this user folder's "
                "coop-keys folder (or of the whole user folder) and can act as the room's maker; it stays not identified, so nobody can "
                "accept the room while it is in it", st.own_key_member);
    }
    if (st.key_changes != G.key_changes_seen) {
        G.key_changes_seen = st.key_changes;
        hos_log("coop: sync: member %d presents another key than the one it was identified by in its session (%u times in this room): "
                "it counts as nobody while both are presented, and the other takes its place 10 s after the first stops; compare the "
                "fingerprints the room's offer shows", st.key_change_member, st.key_changes);
    }
    if (st.key_moves != G.key_moves_seen) {
        G.key_moves_seen = st.key_moves;
        CoopOffer o;
        const CoopOfferMember *m = NULL;
        coop_sync_offer(G.eng, &o, now);
        for (int i = 0; i < o.n; i++)
            if (o.member[i].id == st.key_move_member) m = &o.member[i];
        char was[48] = "";
        if (st.key_move_from && st.key_move_from != st.key_move_member) snprintf(was, sizeof was, " as member %d", st.key_move_from);
        hos_log("coop: sync: member %d (%s, key %s) presents a key you accepted%s%s%s%s", st.key_move_member, m ? m->name : "?",
                m ? m->key : "?", was, m && m->accepted_as[0] ? " under the name " : "", m ? m->accepted_as : "",
                m && m->accepted_as[0] ? ": under this name it is a new offer" : "");
    }
    say_spenders(now);
}

static void on_tick(uint64_t now, void *user) {
    (void)user;
    sync_on();
    {   /* a room joined before these hooks were registered, or a view hook that came and went: the view as it is */
        CoopView v;
        coop_view_get(&v);
        if (!G.view_any || v.version != G.view_seen) view_changed(&v);
    }
    if (!coop_profile_active()) make_snapshot();
    char asked[sizeof G.want_remove];
    AcquireSRWLockExclusive(&G.pub_lock);
    snprintf(asked, sizeof asked, "%s", now - G.want_remove_at < 2000 ? G.want_remove : "");
    G.want_remove[0] = 0;
    ReleaseSRWLockExclusive(&G.pub_lock);
    if (asked[0]) remove_by_fingerprint(asked);
    const uint64_t reset_at = __atomic_exchange_n(&G.want_reset, 0, __ATOMIC_ACQ_REL);
    AcquireSRWLockExclusive(&G.lock);
    if (!G.eng) {
        ReleaseSRWLockExclusive(&G.lock);
        publish_none();
        return;
    }
    if (!coop_profile_active() && reset_at && now - reset_at < 2000) reset_pools();
    coop_sync_tick(G.eng, now, send_fn, NULL);
    CoopRules r;
    const unsigned ver = coop_sync_rules(G.eng, &r);
    if (ver != G.rules_seen) {
        G.rules_seen = ver;
        if (r.epoch) {
            char text[200];
            coop_rules_text(&r, text, sizeof text);
            hos_log("coop: sync: the room's rules: %s (from member %d)", text, r.maker);
        }
    }
    offer_update(now);
    say_stats(now);
    ReleaseSRWLockExclusive(&G.lock);
}

/* ---- the story-scene list (host/coop_scenes.h)

   Which saved flags only say "this scene was played" is not in the source: it is made from this PC's own game files, the EventSetting table's
   events and the names other data of the game reads (a few thousand files, a few seconds), so on a thread of its own, once per game copy: the
   result is kept in the user folder, keyed by the sizes of the files it was made from, and read back at the next start. The table is not
   built, and so nothing shared, until the list is there. */
enum { SC_NONE, SC_RUNNING, SC_READY, SC_FAILED };
#define SCENES_CACHE "coop-scene-flags.bin"
static CoopThread scenes_thread;

typedef struct { HosZsReader *reader; } SceneFs;
static int scenes_list(void *user, const char *rel, int (*each)(void *ctx, const char *name, int is_dir, uint64_t size), void *ctx) {
    (void)user;
    return hos_romfs_list(rel, each, ctx);
}
static int scenes_read(void *user, const char *rel, uint8_t **data, size_t *size) {
    (void)user;
    return hos_romfs_read(rel, data, size);
}
static int scenes_unzs(void *user, const char *rel, const uint8_t *in, size_t n, uint8_t **out, size_t *out_n) {
    (void)rel;
    return ((SceneFs *)user)->reader && hos_zs_read(((SceneFs *)user)->reader, in, n, out, out_n);
}

/* The cache file, whole (at most 4 MiB), NULL when there is none. */
static uint8_t *scenes_cache_read(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t *b = NULL;
    if (!fseek(f, 0, SEEK_END)) {
        const long size = ftell(f);
        if (size > 0 && size <= (4 << 20) && !fseek(f, 0, SEEK_SET) && (b = malloc((size_t)size)) != NULL) {
            if (fread(b, 1, (size_t)size, f) == (size_t)size) *n = (size_t)size;
            else free(b), b = NULL;
        }
    }
    fclose(f);
    return b;
}

static void scenes_work(void *arg) {
    (void)arg;
    const uint64_t began = coop_now_ms();
    char path[1100] = "", why[200] = "";
    if (hos_user_dir && (size_t)snprintf(path, sizeof path, "%s/" SCENES_CACHE, hos_user_dir) >= sizeof path) path[0] = 0;
    SceneFs fs = {NULL};
    uint8_t *pack = NULL;
    size_t pack_n = 0;
    if (hos_romfs_read("Pack/ZsDic.pack.zs", &pack, &pack_n)) fs.reader = hos_zs_reader_open(pack, pack_n);
    free(pack);
    const CoopSceneFiles files = {&fs, scenes_list, scenes_read, scenes_unzs, seen_kinds, sizeof seen_kinds / sizeof *seen_kinds};
    const uint32_t key = coop_scenes_key(&files);
    CoopScenes made = {0};
    int ok = 0, cached = 0;
    if (key && path[0]) {
        size_t n = 0;
        uint8_t *b = scenes_cache_read(path, &n);
        cached = ok = b && coop_scenes_unpack(b, n, key, &made);
        free(b);
    }
    if (!ok) ok = coop_scenes_make(&files, &made, why, sizeof why);
    hos_zs_reader_close(fs.reader);
    if (ok && !cached && key && path[0]) {
        uint8_t *b = NULL;
        size_t n = 0;
        if (coop_scenes_pack(&made, key, &b, &n) && !write_private(path, b, n))
            hos_log("coop: sync: the list of story scenes could not be kept in %s: it is made again at each start", path);
        free(b);
    }
    if (!ok) {
        snprintf(G.scenes_why, sizeof G.scenes_why, "%s", why[0] ? why : "unknown");
        __atomic_store_n(&G.scenes_state, SC_FAILED, __ATOMIC_RELEASE);
        return;
    }
    if (cached)
        hos_log("coop: sync: story scenes: %zu of this game's events are each player's own unless the room shares scenes (the list kept in %s, "
                "made from this game's own files; list %08x)", made.n, path, made.stamp);
    else
        hos_log("coop: sync: story scenes: %zu of this game's %u events are each player's own unless the room shares scenes; the other %u are named by "
                "other data of the game (a door, a person, a way that opens by them) and stay shared. Made from %u files of this game in %.1f s%s (list %08x)",
                made.n, made.events, made.gated, made.files, (double)(coop_now_ms() - began) / 1000.0,
                made.skipped ? "; some files could not be read, so those are not searched" : "", made.stamp);
    hos_log("coop: sync: hints, tutorials and first talks: %zu names of them are read by other data of the game (a map icon, a person that moves, another hint, another flow) and stay shared; "
            "%u more are named by one event flow alone, the one that sets and asks them; the rest are each player's own unless the room shares scenes", made.nnamed, made.flow_only);
    G.scenes_made = made;
    __atomic_store_n(&G.scenes_state, SC_READY, __ATOMIC_RELEASE);
}

/* 1 when the list is there, 0 while it is being made (started at the first call), -1 when it could not be. */
static int scenes_ready(void) {
    int state = __atomic_load_n(&G.scenes_state, __ATOMIC_ACQUIRE);
    if (state == SC_READY) return 1;
    if (state == SC_FAILED) return -1;
    if (state == SC_NONE && __atomic_compare_exchange_n(&G.scenes_state, &state, SC_RUNNING, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) &&
        !coop_thread_start(&scenes_thread, scenes_work, NULL)) {
        snprintf(G.scenes_why, sizeof G.scenes_why, "no thread to make it on");
        __atomic_store_n(&G.scenes_state, SC_FAILED, __ATOMIC_RELEASE);
        return -1;
    }
    return 0;
}

/* ---- the game thread */

/* Which save a load is. The play clock and the loading Bool say that a save was loaded; the file the load reads says which one. The title screen's Continue
   reads the slot's progress.sav (the loader opens it twice: a trace of the game's files shows it), and Game Over's Try Again goes through the same load
   module with the latest save's slot. host/nn_fs.c tells this layer, on the file thread, of every read of a file of the game (hos_oot_coop_rom_open: the
   title screen's event flow too) and of every file opened for writing in the save folder (hos_oot_coop_save_written). The files of the save this game
   plays in a room, the one it loaded and every one it wrote since (the game's latest save, the file Try Again reads, is the one written last, not always
   the one loaded), are one save until the title screen comes back: a load that reads one of them is the same save again, and anything else (a file this
   game did not play, a load whose file was not seen, a title screen between) is another save, a new offer. A file written after a load read it as another
   save's belongs to that save and not to the one before. */
enum { SAVE_SLOTS = 64 };
static struct {
    SRWLOCK lock;
    uint64_t lineage;    /* the files (a bit per slot) of the save this game plays: what it loaded and what it wrote since */
    uint64_t after;      /* the same once the load under way binds: a file read as another save's starts it, and what is written meanwhile joins it */
    int pending, slot, same;   /* a load was seen since the last bind: the file it read last, and whether that file was in the lineage when it was read */
    int bound_since_title;     /* a save was bound since the title screen last started */
} files = {.lock = SRWLOCK_INIT};

/* The slot of "save:/slot_07/progress.sav" (7); any other path, -1. */
static int slot_of(const char *path) {
    if (strncmp(path, "save:/slot_", 11)) return -1;
    int n = 0, digits = 0;
    for (path += 11; *path >= '0' && *path <= '9' && digits < 3; path++, digits++) n = n * 10 + (*path - '0');
    return digits && !strcmp(path, "/progress.sav") && n < SAVE_SLOTS ? n : -1;
}

/* The title screen starts: no save is played any longer, and what was written or read before it belongs to no save of this game's. */
static void files_title(void) {
    AcquireSRWLockExclusive(&files.lock);
    files.lineage = files.after = 0, files.pending = files.same = 0, files.slot = -1, files.bound_since_title = 0;
    ReleaseSRWLockExclusive(&files.lock);
}

/* A file of the save folder was read (a load) or opened for writing: slot -1 is no save file. */
static void files_note(int slot, int write) {
    if (slot < 0) return;
    const uint64_t bit = 1ull << slot;
    AcquireSRWLockExclusive(&files.lock);
    if (write) {
        if (files.pending) files.after |= bit;
        else files.lineage |= bit;
    } else {
        files.pending = 1, files.slot = slot, files.same = (files.lineage & bit) != 0;
        files.after = files.same ? files.lineage : bit;
    }
    const int same = files.same, pending = files.pending;
    ReleaseSRWLockExclusive(&files.lock);
    if (TRACE_ON)   /* (HOS_COOP_TRACE=1: what the game read and wrote of its saves, which is what says whether a load is the same save) */
        hos_log("coop: sync: the game %s the save file of slot %02d%s", write ? "wrote" : "read", slot,
                write ? (pending ? " (a load waits to be bound)" : "") : same ? " (a file of the save played in the room)" : " (not a file of the save played in the room)");
}

/* A save is being bound (the game thread): 1 when it is the same save as the one bound before, with the file its load read in *slot (-1: none was seen).
   The files of the save now played are settled here. */
static int files_commit(int *slot) {
    AcquireSRWLockExclusive(&files.lock);
    const int same = files.pending && files.same;
    *slot = files.pending ? files.slot : -1;
    if (files.pending) files.lineage = files.after;
    else if (files.bound_since_title) files.lineage = 0;   /* a bind with no load seen (the flags made anew): nothing is known of its files */
    files.pending = files.same = 0, files.after = 0, files.bound_since_title = 1;
    ReleaseSRWLockExclusive(&files.lock);
    return same;
}

static void unbind(const char *why) {
    if (!G.bound) return;
    G.bound = 0;
    __atomic_store_n(&G.hud_at, 0, __ATOMIC_RELEASE);   /* (another save: its HUD reads the flags at its own init) */
    hos_log("coop: sync: %s; nothing is read or written until a save is played", why);
}

static void say_counts(const char *what) {
    hos_log("coop: sync: %s: %u progress flags (%u of them story scenes and %u of them hints, tutorials and first talks: each player's own unless the room shares scenes), "
            "%u items, %u songs, %u quest items, %u key counters, %u rupee counter, %u ammunition counters; the room's rules decide which are shared",
            what, G.count[COOP_CAT_PROGRESS], G.nscene, G.nhint, G.count[COOP_CAT_ITEMS], G.count[COOP_CAT_SONGS], G.count[COOP_CAT_QUEST],
            G.count[COOP_CAT_KEYS], G.count[COOP_CAT_RUPEES], G.count[COOP_CAT_AMMO]);
}

static void bind_tables(Ctx *c, uint64_t mgr) {
    const int scenes = scenes_ready();
    if (scenes <= 0) {   /* the list of story scenes is being made (the next frame), or could not be: nothing is shared without it */
        if (scenes < 0 && !G.scenes_said) {
            G.scenes_said = 1;
            hos_log("coop: sync: the list of story scenes could not be made from this game's files (%s); progress sync shares nothing "
                    "(restart the game to try again: docs/coop.md, Story scenes)", G.scenes_why);
        }
        return;
    }
    const uint64_t be = recomp_load64(c, mgr + C_BOOL + CN_ENTRIES), ie = recomp_load64(c, mgr + C_INT + CN_ENTRIES);
    if (!TryAcquireSRWLockExclusive(&G.lock)) return;   /* the co-op thread has the engine: the next frame */
    if (mgr != G.mgr || be != G.bool_entries || ie != G.int_entries || !G.nflags) {
        G.checked = 0;
        if (!build_table(c, mgr)) {   /* under the lock: the engine's limits read the table on the co-op thread */
            ReleaseSRWLockExclusive(&G.lock);
            return;
        }
        G.mgr = mgr, G.bool_entries = be, G.int_entries = ie;
    }
    if (!G.checked) {   /* the table against the game's getter, once per table */
        int n = 0;
        const int bad = check_table(c, mgr, &n);
        G.checked = 1, G.refused = bad || n < CHECK_FLAGS / 2;
        if (G.refused)
            hos_log("coop: sync: the game's flags do not read as this build expects (%d of %d checked differ from the game's getter): "
                    "progress sync shares nothing", bad, n);
        else hos_log("coop: sync: the flag table reads as the game's getter does (%d flags checked)", n);
    }
    if (G.refused) {
        ReleaseSRWLockExclusive(&G.lock);
        return;
    }
    const uint64_t now = coop_now_ms();
    int slot;
    const int same = files_commit(&slot);
    if (G.eng) {
        coop_sync_schema(G.eng, G.schema);
        if (same) coop_sync_reload(G.eng);   /* the same file again (Game Over's Try Again): the acceptance and the copy stand, what was merged is learned again */
        else coop_sync_rebind(G.eng);
        if (same)
            hos_log("coop: sync: the same save was loaded again (slot %02d, no title screen between): the room's acceptance and the copy of the save stand; "
                    "the room's values are applied again", slot);
        else if (G.binds)
            hos_log("coop: sync: another save was loaded (%s): the room's offer is new", slot < 0 ? "no save file was read" : "a file this game did not play in the room, or the title screen came between");
    }
    G.binds++;
    G.save_generation++;   /* (a ticket of the gameplay owner for the world before the load ends with it, the acceptance does not) */
    meter_clear();   /* a size the room gave another save is not given to this one */
    ocarina_drop();  /* nor is the game's equipment asked for the ocarina the room gave another save */
    boss_clear();    /* nor what it gave of a boss's end set */
    guard_clear();   /* nor the guard flags it gave a dungeon's rooms */
    publish_members();   /* another save must be accepted before its members count again; the same one keeps them */
    for (int i = 0; i < G.nflags; i++) {
        GFlag *f = &G.flags[i];
        f->last = scene_held(f) ? SCENE_UNSEEN : raw_of(c, f);
        f->room_set = 0;
        if (G.eng && !coop_cat_is_pool(f->cat) && f->last != SCENE_UNSEEN && reg_of(f, f->last)) coop_sync_local(G.eng, f->cat, f->hash, reg_of(f, f->last), now);
    }
    ReleaseSRWLockExclusive(&G.lock);
    G.bound = 1, G.frames = 0, G.slice = 0;
    say_counts("playing a save");
}

/* Link stands in the world: the Player actor, [[PLAYER_PTR] + 0x480], exists (its name, [+0x20], reads "Player") away from
   the origin (its position in metres at +0x31c). There is none on the title screen at the start, so this holds sync back
   while the first load builds the world; after a return to the title screen the actor stays (title_starts marks that). */
static int player_in_world(Ctx *c) {
    const uint64_t m = recomp_load64(c, PLAYER_PTR), a = rd_ok(m + 0x480, 8) ? recomp_load64(c, m + 0x480) : 0;
    const uint64_t name = rd_ok(a + 0x20, 8) ? recomp_load64(c, a + 0x20) : 0;
    if (!rd_ok(name, 7) || memcmp(GP(name), "Player", 7) || !rd_ok(a + 0x31c, 12)) return 0;
    float p[3];
    memcpy(p, GP(a + 0x31c), sizeof p);
    return isfinite(p[0]) && isfinite(p[2]) && fabsf(p[0]) + fabsf(p[2]) >= 1.0f;
}

/* The title screen's event flow is opened each time the title screen starts: at boot and after the pause menu's Title
   Screen. From then until a save is loaded the flags are the title's, and the play clock runs on from the save's value.
   Counted whether co-op is on or not: sync switched on later must know the title screen came back before it. */
static volatile int title_starts;
void hos_oot_coop_rom_open(const char *guest_path) {
    if (strstr(guest_path, "/Event/EventFlow/TitleEvent.bfevfl")) {
        __atomic_add_fetch(&title_starts, 1, __ATOMIC_RELAXED);
        files_title();
    } else {
        files_note(slot_of(guest_path), 0);
    }
}

/* A file opened for writing in the save folder (host/nn_fs.c, once it is open): the game saved it, so a later load of it is a load of the save this game plays. */
void hos_oot_coop_save_written(const char *guest_path) {
    files_note(slot_of(guest_path), 1);
}

/* The game is being played: a save was loaded since the title screen, Link stands in the world, the clock runs, no save
   is loading, no scene is changing. Notes a save change (unbind). */
static int gate(Ctx *c, uint64_t mgr) {
    if (mgr != G.mgr || !G.clock_entry) {   /* the addresses of the few flags read every frame */
        G.clock_entry = entry_of(c, mgr, C_UINT, INT_SIZE, F_PLAY_CLOCK);
        G.loading_entry = entry_of(c, mgr, C_BOOL, BOOL_SIZE, F_LOADING);
        for (int i = 0; i < 4; i++) G.transition_entry[i] = entry_of(c, mgr, C_BOOL, BOOL_SIZE, transition_flags[i]);
        if (!G.clock_entry) {
            if (G.scene) G.area_generation++;
            G.scene = G.gate = 0;
            __atomic_store_n(&G.playing, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&G.presence_play, COOP_PRESENCE_CLOSED, __ATOMIC_RELEASE);
            return 0;
        }
    }
    const uint64_t now = coop_now_ms();
    const int titles = __atomic_load_n(&title_starts, __ATOMIC_RELAXED);
    if (titles != G.titles) {
        G.titles = titles;
        unbind("the title screen came back");
        G.loaded = 0;
    }
    const uint32_t clock = (uint32_t)recomp_load32(c, G.clock_entry + I_CURRENT);
    const int loading = G.loading_entry && recomp_load8(c, G.loading_entry + B_CURRENT);
    unsigned moving = 0;
    for (int i = 0; i < 4; i++) moving |= (unsigned)(G.transition_entry[i] && recomp_load8(c, G.transition_entry[i] + B_CURRENT)) << i;
    if (clock != G.clock) {
        /* the clock counts seconds one by one, on the title screen too; any other change is a save being loaded (a load, a
           new game, the same save again from where it was saved), which also sets the flags: play starts at the next tick
           after one */
        const int tick = clock > G.clock && clock - G.clock <= 5;
        if (!tick) unbind("another save was loaded"), G.loaded = 1;
        G.clock = clock;
        G.clock_at = tick ? now : 0;
    }
    if (loading) unbind("a save is loading"), G.loaded = 1;
    if (!G.looked) {
        /* the first look: a clock that appears reads as a load. That is right when sync is on from the game's start. Sync
           switched on later, after the title screen came back, may be looking at the title screen, where Link's actor
           stays and the clock runs: whether a save is played is not known until one is loaded */
        G.looked = 1;
        if (titles > 1 && !loading) {
            G.loaded = 0;
            hos_log("coop: sync: co-op was switched on after the title screen came back: progress is shared once a save is loaded");
        }
    }
    const int player = player_in_world(c);
    if (player != G.player && (TRACE_ON || G.probe)) hos_log("coop: sync: Link %s the world", player ? "stands in" : "is not in");
    G.player = player;
    const int scene = G.loaded && player && !loading && !moving && G.clock_at;
    const uint64_t age = G.clock_at ? now - G.clock_at : 0;
    const int open = scene && age < CLOCK_MS;
    const int body = !scene ? COOP_PRESENCE_CLOSED : open ? COOP_PRESENCE_ACTIVE :
                     age < COOP_PLAYERS_GRACE_MS ? COOP_PRESENCE_HELD : COOP_PRESENCE_EXPIRED;
    if (open != G.gate && (TRACE_ON || G.probe))
        hos_log("coop: sync: game %s (play clock %u, loading %d, scene change %#x)", open ? "running" : "paused", clock, loading, moving);
    if (scene != G.scene) G.area_generation++;   /* clock stalls are not scene changes or new body grants */
    G.scene = scene, G.gate = open;
    const int on = __atomic_load_n(&G.on, __ATOMIC_ACQUIRE);
    __atomic_store_n(&G.playing, open && on, __ATOMIC_RELEASE);
    __atomic_store_n(&G.presence_play, on ? body : COOP_PRESENCE_CLOSED, __ATOMIC_RELEASE);
    return open;
}

/* Why the gate is closed, in the owner engine's own words (COOP_OWNER_ST_*, the one hos_oot_coop_world_tick takes): a save is loading (the game's own flag), or Link's life
   reads 0 in a save that was loaded (a dead Link's, through the death and the Game Over screens; the title screen's table is not one), else 0: a menu, a pause, a cutscene, a
   scene change or a clock that stands. Loading counts before dead: a Game Over's Continue loads the save again. */
static unsigned closed_reason(Ctx *c, uint64_t mgr) {
    const uint64_t loading = entry_of(c, mgr, C_BOOL, BOOL_SIZE, F_LOADING);
    if (loading && recomp_load8(c, loading + B_CURRENT)) return COOP_OWNER_ST_LOADING;
    const uint64_t life = G.loaded ? entry_of(c, mgr, C_INT, INT_SIZE, F_LIFE) : 0;
    return life && !recomp_load32(c, life + I_CURRENT) ? COOP_OWNER_ST_DEAD : 0;
}

static void run_test_aid(Ctx *c, uint64_t mgr) {
    for (int i = 0; i < G.ntest; i++) {
        TestSet *t = &G.test[i];
        if (t->done == 1 && G.frames >= t->frame + 30) {   /* half a second later: what the game shows now */
            t->done = 2;
            const uint64_t e = entry_of(c, mgr, C_BOOL, BOOL_SIZE, t->hash);
            int got = -1;
            const int found = e ? game_get_bool(c, mgr, t->hash, &got) : 0;
            const uint64_t ie = e ? 0 : entry_of(c, mgr, C_INT, INT_SIZE, t->hash);
            if (e) hos_log("coop: test: Bool %08x reads %d in the table and %d (found %d) by the game's getter", t->hash,
                           (int)recomp_load8(c, e + B_CURRENT), got, found);
            else if (ie) hos_log("coop: test: Int %08x reads %d in the table", t->hash, (int)recomp_load32(c, ie + I_CURRENT));
        }
        if (t->done || G.frames < t->frame) continue;
        const int is_int = entry_of(c, mgr, C_BOOL, BOOL_SIZE, t->hash) ? 0 : entry_of(c, mgr, C_INT, INT_SIZE, t->hash) ? 1 : -1;
        if (is_int < 0) {
            hos_log("coop: test: no Bool or Int flag %08x", t->hash);
            t->done = 2;
            continue;
        }
        if (!set_flag(c, mgr, is_int, t->hash, t->value)) continue;   /* the game's ring has no room: the next frame */
        t->done = 1;
        hos_log("coop: test: set %s %08x = %d at frame %u", is_int ? "Int" : "Bool", t->hash, t->value, G.frames);
    }
}

typedef struct { Ctx *ctx; uint64_t mgr, actor; } ProgressWrite;   /* (actor: Link, from his update; 0 on the present thread) */

/* Called only by the registered progress owner, with G.lock held. Native setters do not re-enter this engine. A request of category COOP_CAT_N is not from
   the room: it asks the mends of the items the room gave (apply makes it, once a frame), or, with the hash F_MAGIC_SIZE, the give of the room's magic meter, or, with
   the hash F_EQUIP_OCARINA, the game's equipment for the ocarina the room gave (Link's update makes these two: hos_oot_coop_meter_update and
   hos_oot_coop_ocarina_update; never the present, which only notes the size and wishes the ask). */
static int progress_write(void *game, const void *payload) {
    const ProgressWrite *w = game;
    const CoopApply *a = payload;
    if (a->cat == COOP_CAT_N)
        return a->hash == F_MAGIC_SIZE ? mend_meter(w->ctx, w->mgr) : a->hash == F_EQUIP_OCARINA ? mend_equip(w->ctx, w->mgr, w->actor) :
               a->hash == BOSS_ASK ? boss_apply(w->ctx, w->mgr) : a->hash == GUARD_ASK ? guard_apply(w->ctx, w->mgr) : mend_lift(w->ctx, w->mgr) + mend_ocarina(w->ctx, w->mgr);
    GFlag *f = flag_by_hash(a->hash);
    int32_t value = 0;
    if (f && a->pool && int_pending(w->ctx, w->mgr, f->hash)) {
        coop_sync_untake(G.eng, a);
        return 0;
    }
    if (!apply_value(f, a, f ? raw_of(w->ctx, f) : 0, &value)) return 0;
    if (boss_hold(f->hash)) {   /* a boss's proof flag: held until the whole proof is here, never written alone (boss_apply) */
        if (TRACE_ON) hos_log("coop: sync: held %s %08x for its boss's end set", coop_cat_name(f->cat), f->hash);
        return 0;
    }
    if (guard_hold(w->ctx, w->mgr, f->hash)) {   /* a guard flag of the dungeon this game is inside: held until it is outside (guard_apply) */
        if (TRACE_ON) hos_log("coop: sync: held %s %08x for the dungeon this game is inside", coop_cat_name(f->cat), f->hash);
        return 0;
    }
    if (f->hash == F_MAGIC_SIZE) {   /* not set: a set of the size leaves the bar empty and blocks the Magic Meter's pickup; the game's own pickup gives it */
        meter_note(value);
        return 0;
    }
    if (!set_flag(w->ctx, w->mgr, f->is_int, f->hash, value)) {
        coop_sync_untake(G.eng, a);
        G.ring_waits++;
        if (coop_now_ms() - G.ring_said >= 10000) {
            G.ring_said = coop_now_ms();
            hos_log("coop: sync: a set waits: the game's queue of pending %s sets is half full (or its routine is missing); %u waits so far, "
                    "each value is kept for the next frame", f->is_int ? "Int" : "Bool", G.ring_waits);
        }
        return 0;
    }
    if (f->chest) f->room_set = 1;   /* the chest's flag turns on in the game because of the room, not because this player opened it */
    if (a->pool) coop_sync_pool_wrote(G.eng, f->hash, value);
    if (f->cat == COOP_CAT_ITEMS && f->is_int) mend_note(f->hash, value);
    if (f->hud) hud_note();
    G.applied[f->cat]++, G.applied_total++;
    if (TRACE_ON) hos_log("coop: sync: applied %s %08x = %d", coop_cat_name(f->cat), f->hash, value);
    return 1;
}

/* The game thread alone publishes native context. The session thread may only close it on revocation. */
static void gameplay_context_locked(void) {
    CoopGameplayContext context = {0};
    CoopOffer offer;
    CoopView view;
    int presence = 0;
    coop_view_get(&view);
    const int temporary = coop_profile_active();
    uint32_t members = 0, terms = 0;
    int present = 0;
    if (G.eng && (G.bound || temporary) && G.gate && G.loaded &&
        (present = presentation_locked(&view, &offer, &members, &terms))) {
        context.version = COOP_GAMEPLAY_VERSION, context.size = sizeof context;
        /* presentation is granted with the room's terms; what a game does or writes needs the whole offer as well, so a member nobody accepted yet holds those
           (and only those) back: the durable capability, the offer's numbers that bind it, and a copy's kit. Go to friend (the temporary capability of a normal
           save) stands on the terms and on the friend it uses, not on the whole offer. */
        context.capabilities = temporary || !(present & 2) ? 0 : COOP_GAMEPLAY_DURABLE;
        if (coop_feature_present(&offer.rules, COOP_RULE_PRESENCE, &presence) &&
            (presence & (COOP_PRESENCE_BODIES | COOP_PRESENCE_HEALTH | COOP_PRESENCE_ARROWS | COOP_PRESENCE_PLACE)))
            context.capabilities |= COOP_GAMEPLAY_PRESENTATION;
        int warp = 0;
        if ((!temporary && coop_feature_present(&offer.rules, COOP_RULE_WARP, &warp) && warp == 1) ||
            ((present & 2) && temporary && kit_consent_locked(&view, &offer)))
            context.capabilities |= COOP_GAMEPLAY_TEMPORARY;
        context.terms = terms;
        if (present & 2) context.offer = offer.token, context.rules_epoch = offer.rules.epoch;
        context.room_session = view.session;
        context.save_generation = G.save_generation, context.area_generation = G.area_generation;
        for (int i = 0; i < view.n && i < COOP_MAX_MEMBERS; i++) {
            const int id = view.member[i].id;
            if (id > 0 && id <= COOP_GAMEPLAY_MEMBERS && (members & (1u << id)))
                context.accepted_session[id] = view.member[i].session;
        }
    }
    coop_gameplay_publish(&G.gameplay, &context);
    __atomic_store_n(&G.presence, (G.gameplay.context.capabilities & COOP_GAMEPLAY_PRESENTATION) ? presence : 0, __ATOMIC_RELEASE);
}

static void apply(Ctx *c, uint64_t mgr) {
    CoopApply a[APPLY_PER_FRAME];
    if (!G.eng || !__atomic_load_n(&G.open, __ATOMIC_ACQUIRE)) return;   /* not accepted, or no copy of the save yet: values wait */
    if (!TryAcquireSRWLockExclusive(&G.lock)) return;   /* the co-op thread has the engine: nothing is applied this frame */
    if (!G.gameplay.writer[COOP_GAMEPLAY_PROGRESS].write) {
        const CoopGameplayWriter writer = {COOP_GAMEPLAY_VERSION, sizeof writer, COOP_GAMEPLAY_PROGRESS,
                                          COOP_GAMEPLAY_DURABLE, sizeof(CoopApply), progress_write};
        if (!coop_gameplay_register(&G.gameplay, &writer)) {
            ReleaseSRWLockExclusive(&G.lock);
            return;
        }
    }
    gameplay_context_locked();
    CoopGameplayTicket ticket;
    const int allowed = coop_gameplay_ticket(&G.gameplay, COOP_GAMEPLAY_PROGRESS, 0,
                                            G.gameplay.context.room_session, &ticket);
    const int n = allowed ? coop_sync_take(G.eng, a, APPLY_PER_FRAME) : 0;
    ProgressWrite game = {.ctx = c, .mgr = mgr};
    // Keep the existing engine lock across this bounded batch, not a second lock with inverse lock order.
    // Revocation cannot race a native write after a receive-time-only check.
    for (int i = 0; i < n; i++)
        coop_gameplay_dispatch(&G.gameplay, &ticket, &a[i], sizeof a[i], &game);
    if (allowed && (G.mend_lift || G.mend_ocarina)) {   /* what the items the room gave still need (a lift grade, an ocarina's name) */
        const CoopApply mend = {.cat = COOP_CAT_N};
        coop_gameplay_dispatch(&G.gameplay, &ticket, &mend, sizeof mend, &game);
    }
    if (allowed && G.boss_wait) {   /* a boss was beaten in the room: its end set is given whole once this game is outside its dungeon and no event plays */
        const CoopApply ask = {.cat = COOP_CAT_N, .hash = BOSS_ASK};
        coop_gameplay_dispatch(&G.gameplay, &ticket, &ask, sizeof ask, &game);
    }
    if (allowed && G.guard_held) {   /* the room gave this game flags of the dungeon it was inside: they are set once it is outside */
        const CoopApply ask = {.cat = COOP_CAT_N, .hash = GUARD_ASK};
        coop_gameplay_dispatch(&G.gameplay, &ticket, &ask, sizeof ask, &game);
    }
    ReleaseSRWLockExclusive(&G.lock);
    const uint64_t now = coop_now_ms();
    if (G.applied_total && now - G.applied_log_at >= 5000) {
        char text[200];
        size_t at = 0;
        for (int k = 0; k < COOP_CAT_N; k++)
            if (G.applied[k] && at < sizeof text)
                at += (size_t)snprintf(text + at, sizeof text - at, "%s%s %u", at ? ", " : "", coop_cat_name(k), G.applied[k]);
        hos_log("coop: sync: took %u values from the room (%s)", G.applied_total, text);
        memset(G.applied, 0, sizeof G.applied);
        G.applied_total = 0;
        G.applied_log_at = now;
    }
}

static void scan(Ctx *c, uint64_t mgr, uint64_t now) {
    const int nflat = G.nflags - G.npools;
    const int from = nflat * G.slice / SLICES, to = nflat * (G.slice + 1) / SLICES;
    if (!G.eng || !TryAcquireSRWLockExclusive(&G.lock)) return;   /* the co-op thread has the engine: this frame reads nothing */
    G.slice = (G.slice + 1) % SLICES;
    for (int i = from; i < to; i++) scan_flag(c, mgr, &G.flags[i], now);
    for (int i = 0; i < G.nchests; i++) {   /* the chests' flags every frame (the others a slice of them: the frame a chest's event ends is the one its gift is tied in) */
        GFlag *f = &G.flags[G.chests[i]];
        if (f->last != 1) scan_flag(c, mgr, f, now);
    }
    for (int i = nflat; i < G.nflags; i++) {
        GFlag *f = &G.flags[i];
        f->last = raw_of(c, f);
        const int32_t cap = f->cap_addr ? (int32_t)recomp_load32(c, f->cap_addr + I_CURRENT) : -1;
        coop_sync_pool_local(G.eng, f->cat, f->hash, f->last, cap > 0 ? cap : -1, now);
    }
    ReleaseSRWLockExclusive(&G.lock);
}

/* HOS_COOP_PROBE: what this file reads of the game, once a save is played (the containers, their tables, the entries'
   own hashes, the structs it uses, the classification, the scene-change flags and the songs against the game's getter,
   and the converted address of the manager's holder from the other port's layout, 0x84ea42a8, against GameDataMgr's).
   Nothing is written. */
static void probe(Ctx *c, uint64_t mgr) {
    const uint64_t holder = recomp_load64(c, GAMEDATA_SLOT), other = recomp_load64(c, 0x84ea42a8ULL);
    hos_log("coop: probe: GameDataMgr: [%#llx] = %#llx, [%#llx] = %#llx (the manager); [0x84ea42a8] = %#llx (%s)",
            (unsigned long long)GAMEDATA_SLOT, (unsigned long long)holder, (unsigned long long)holder, (unsigned long long)mgr,
            (unsigned long long)other, other == mgr ? "the same manager" : other == holder ? "the holder" : "another value");
    static const struct { unsigned base, stride; const char *name; } kinds[] = {
        {C_BOOL, BOOL_SIZE, "Bool"}, {C_INT, INT_SIZE, "Int"}, {C_UINT, INT_SIZE, "UInt"}};
    for (int t = 0; t < 3; t++) {
        const uint64_t k = mgr + kinds[t].base, table = recomp_load64(c, k + CN_TABLE), entries = recomp_load64(c, k + CN_ENTRIES);
        const uint32_t cap = (uint32_t)recomp_load32(c, k + CN_CAP), count = (uint32_t)recomp_load32(c, k + CN_COUNT);
        uint32_t used = 0, out_of_range = 0, own_hash = 0, own_hash8 = 0, dup = 0;
        if (cap && cap <= 4000000 && rd_ok(table, 8ull * cap) && rd_ok(entries, (uint64_t)count * kinds[t].stride)) {
            for (uint32_t i = 0; i < cap; i++) {
                const uint32_t h = (uint32_t)recomp_load32(c, table + 8ull * i), idx = (uint32_t)recomp_load32(c, table + 8ull * i + 4);
                if (!h) continue;
                used++;
                if (idx >= count) { out_of_range++; continue; }
                const uint64_t e = entries + (uint64_t)idx * kinds[t].stride;
                own_hash += (uint32_t)recomp_load32(c, e) == h, own_hash8 += (uint32_t)recomp_load32(c, e + 4) == h;
                dup += entry_of(c, mgr, kinds[t].base, kinds[t].stride, h) != e;
            }
        }
        hos_log("coop: probe: %s container at mgr+%#x: %u entries of %#x bytes at %#llx, table %#llx of %u slots, %u used, %u past the "
                "entries, %u found elsewhere by a lookup, entry+0 holds its hash in %u, entry+4 in %u; ring %u of %u",
                kinds[t].name, kinds[t].base, count, kinds[t].stride, (unsigned long long)entries, (unsigned long long)table, cap, used,
                out_of_range, dup, own_hash, own_hash8, (uint32_t)recomp_load32(c, k + CN_RING_CTR) & 0xFFFFF,
                (uint32_t)recomp_load32(c, k + CN_RING_CAP));
        if (count && rd_ok(entries, 2ull * kinds[t].stride)) {
            char hex[2 * 0x28 * 2 + 4];
            size_t at = 0;
            for (unsigned b = 0; b < 2 * kinds[t].stride; b++)
                at += (size_t)snprintf(hex + at, sizeof hex - at, "%02x%s", (unsigned)recomp_load8(c, entries + b), b + 1 == kinds[t].stride ? " | " : "");
            hos_log("coop: probe: %s entries 0 and 1: %s", kinds[t].name, hex);
        }
    }
    const uint32_t scount = (uint32_t)recomp_load32(c, mgr + ST_COUNT), scap = (uint32_t)recomp_load32(c, mgr + ST_CAP);
    hos_log("coop: probe: structs: %u in a table of %u slots; pouch %s, first-get %s, dungeon %s, capacity %s; wallet capacity entry %#llx",
            scount, scap, struct_of(c, mgr, S_POUCH) ? "found" : "missing", struct_of(c, mgr, S_FIRST_GET) ? "found" : "missing",
            struct_of(c, mgr, S_DUNGEON) ? "found" : "missing", struct_of(c, mgr, S_CAPACITY) ? "found" : "missing",
            (unsigned long long)member_entry(c, mgr, S_CAPACITY, CAP_RUPEES));
    say_counts("probe: the classification");
    char line[1024];
    size_t at = 0;
    static const uint32_t named[] = {F_LOADING, 0xcea220d3u /* Sequence_IsChildhood */, 0xef2b60c2u /* Sequence_IsLoadingBanc */};
    uint32_t list[sizeof named / sizeof *named + sizeof transition_flags / sizeof *transition_flags + sizeof song_flags / sizeof *song_flags];
    size_t n = 0;
    for (size_t i = 0; i < sizeof named / sizeof *named; i++) list[n++] = named[i];
    for (size_t i = 0; i < sizeof transition_flags / sizeof *transition_flags; i++) list[n++] = transition_flags[i];
    for (size_t i = 0; i < sizeof song_flags / sizeof *song_flags; i++) list[n++] = song_flags[i];
    int same = 0, differ = 0;
    for (size_t i = 0; i < n; i++) {
        const uint64_t e = entry_of(c, mgr, C_BOOL, BOOL_SIZE, list[i]);
        int got = -1;
        const int found = game_get_bool(c, mgr, list[i], &got);
        const int mine = e ? (int)(recomp_load8(c, e + B_CURRENT) & 1) : -1;
        same += found && e && mine == got, differ += !(found && e && mine == got) && (found || e);
        if (at < sizeof line - 40) at += (size_t)snprintf(line + at, sizeof line - at, " %08x=%d/%d%s", list[i], mine, found ? got : -1,
                                                          e && found ? (mine == got ? "" : "!") : "?");
    }
    hos_log("coop: probe: known flags (table/getter): %d agree, %d differ:%s", same, differ, line);
    int checked = 0;
    const int bad = check_table(c, mgr, &checked);
    hos_log("coop: probe: the check before sharing: %d of %d differ; Link %s the world; play clock %u (entry %#llx)", bad, checked,
            player_in_world(c) ? "stands in" : "is not in", G.clock_entry ? (uint32_t)recomp_load32(c, G.clock_entry + I_CURRENT) : 0,
            (unsigned long long)G.clock_entry);
}

volatile int hos_oot_coop_kit_active;
volatile int hos_oot_coop_meter_wanted;
volatile int hos_oot_coop_ocarina_wanted;

/* The isolated profile uses the existing native load gate, but never binds or
   scans progress. The central owner is the only way into its bounded writer. */
static int kit_write(void *game, const void *payload) {
    return oot_coop_kit_step(game, &G.kit, payload);
}

static void temporary_kit_present(Ctx *c, uint64_t mgr, int open) {
    (void)mgr;
    (void)c;
    if (!TryAcquireSRWLockExclusive(&G.lock)) return;
    CoopView view;
    CoopOffer offer;
    uint32_t members = 0, terms = 0;
    OotCoopKit kit;
    coop_view_get(&view);
    const int allowed = open && presentation_locked(&view, &offer, &members, &terms) &&
                        kit_consent_locked(&view, &offer) &&
                        oot_coop_kit_parse(&offer.rules, &kit) == OOT_KIT_VALID &&
                        (G.gameplay.context.capabilities & COOP_GAMEPLAY_TEMPORARY);
    __atomic_store_n(&hos_oot_coop_kit_active, allowed &&
                     (G.kit.state == OOT_KIT_IDLE || G.kit.state == OOT_KIT_APPLYING), __ATOMIC_RELEASE);
    if (!allowed) {
        if (G.kit.state == OOT_KIT_APPLYING) G.kit.state = OOT_KIT_CANCELLED;
        /* the consent ends with the scene, not with a pause or an event: a stall (the play clock not ticking) and an event (a death's, a conversation's: not safe to play, the same
           scene) both close `open` while the scene stands (G.scene), and a ready kit must outlive them (holds n6, n7 and n9); a load, a map change, a transition or Link leaving
           the world (no scene) still end it, as do a change of the room, the save or the rules (kit_consent_locked and gameplay_revoke_locked) */
        if (!open && !G.scene) G.kit_offer = 0;
        ReleaseSRWLockExclusive(&G.lock);
        return;
    }
    if (!G.gameplay.writer[COOP_GAMEPLAY_KIT].write) {
        const CoopGameplayWriter writer = {COOP_GAMEPLAY_VERSION, sizeof writer, COOP_GAMEPLAY_KIT,
                                          COOP_GAMEPLAY_TEMPORARY, sizeof(OotCoopKitWork), kit_write};
        if (!coop_gameplay_register(&G.gameplay, &writer)) {
            ReleaseSRWLockExclusive(&G.lock);
            return;
        }
    }
    G.kit_work = (OotCoopKitWork){kit, offer.token, offer.rules.epoch, G.save_generation};
    ReleaseSRWLockExclusive(&G.lock);
}

/* Native actor/equipment requests run on Link's update worker, like the debug
   inventory and body adapter, never on the renderer or network thread. */
void hos_oot_coop_kit_update(Ctx *c) {
    if (!__atomic_load_n(&G.on, __ATOMIC_ACQUIRE) || !__atomic_load_n(&hos_oot_coop_kit_active, __ATOMIC_ACQUIRE) ||
        !TryAcquireSRWLockExclusive(&G.lock)) return;
    CoopView view;
    coop_view_get(&view);
    gameplay_revoke_locked(&view);
    CoopGameplayTicket ticket;
    if (coop_gameplay_ticket(&G.gameplay, COOP_GAMEPLAY_KIT, 0, view.session, &ticket))
        coop_gameplay_dispatch(&G.gameplay, &ticket, &G.kit_work, sizeof G.kit_work, c);
    ReleaseSRWLockExclusive(&G.lock);
}

/* The room's magic meter, given by the game's own pickup (mend_meter) from Link's update, on the guest thread that runs it, like the kit and the body: the
   same progress ticket as the present's writes (so never on a temporary copy, where no progress is shared, and never after consent was revoked) and the
   save the ticket was published for. Only while a size is wanted: one read otherwise (host/hos_main.c reads the flag first). */
void hos_oot_coop_meter_update(Ctx *c) {
    if (!__atomic_load_n(&G.on, __ATOMIC_ACQUIRE) || !__atomic_load_n(&hos_oot_coop_meter_wanted, __ATOMIC_ACQUIRE) ||
        !TryAcquireSRWLockExclusive(&G.lock)) return;
    CoopView view;
    coop_view_get(&view);
    gameplay_revoke_locked(&view);
    CoopGameplayTicket ticket;
    if (G.bound && G.mgr && !coop_profile_active() &&
        coop_gameplay_ticket(&G.gameplay, COOP_GAMEPLAY_PROGRESS, 0, view.session, &ticket)) {
        ProgressWrite game = {.ctx = c, .mgr = G.mgr};
        const CoopApply meter = {.cat = COOP_CAT_N, .hash = F_MAGIC_SIZE};
        coop_gameplay_dispatch(&G.gameplay, &ticket, &meter, sizeof meter, &game);
    }
    ReleaseSRWLockExclusive(&G.lock);
}

/* The game's equipment asked for the ocarina the room gave (mend_equip) from Link's update, on the guest thread that runs it, as the meter's give above and under the
   same progress ticket: never on a temporary copy, never after consent was revoked, only for the save the ticket was published for and while the game is played
   (a pause, a load and a scene change close the context). actor is Link, as the update has him. A look that does not go through (no ticket, not the bound manager,
   nothing to ask for yet) starts the count of updates again; a wish waits for the next one. Only while one is wanted: one read otherwise (host/hos_main.c reads
   the flag first). */
void hos_oot_coop_ocarina_update(Ctx *c, uint64_t actor) {
    if (!__atomic_load_n(&G.on, __ATOMIC_ACQUIRE) || !__atomic_load_n(&hos_oot_coop_ocarina_wanted, __ATOMIC_ACQUIRE) ||
        !TryAcquireSRWLockExclusive(&G.lock)) return;
    CoopView view;
    coop_view_get(&view);
    gameplay_revoke_locked(&view);
    CoopGameplayTicket ticket;
    if (G.bound && G.mgr && !coop_profile_active() &&
        coop_gameplay_ticket(&G.gameplay, COOP_GAMEPLAY_PROGRESS, 0, view.session, &ticket)) {
        ProgressWrite game = {.ctx = c, .mgr = G.mgr, .actor = actor};
        const CoopApply ask = {.cat = COOP_CAT_N, .hash = F_EQUIP_OCARINA};
        coop_gameplay_dispatch(&G.gameplay, &ticket, &ask, sizeof ask, &game);
    } else G.ocarina_seen = 0;
    ReleaseSRWLockExclusive(&G.lock);
}

/* One look at whether this copy's sword-practice kit is verified for the room's offer. 1: verified. 0: not, and `why` (when given) names the first condition that
   failed (the kit's state, the context's temporary capability, the offer, the epoch, the save's generation). -1: the lock stayed busy for all of `wait_ms`
   (a Ready that is asked for answers with a wait; the PvP update's own look gives none, it holds its last good read for 600 ms instead). */
int hos_oot_coop_kit_check(uint32_t offer, uint32_t epoch, uint32_t wait_ms, char *why, size_t cap) {
    if (why && cap) why[0] = 0;
    const uint64_t start = coop_now_ms();
    while (!TryAcquireSRWLockExclusive(&G.lock)) {
        if (coop_now_ms() - start >= wait_ms) {
            if (why && cap) snprintf(why, cap, "the kit's lock was busy%s", wait_ms ? " for the whole wait" : "");
            return -1;
        }
        coop_sleep_ms(1);
    }
    CoopView view;
    coop_view_get(&view);
    gameplay_revoke_locked(&view);
    const CoopGameplayContext *context = &G.gameplay.context;
    char said[200];
    said[0] = 0;
    if (G.kit.state == OOT_KIT_CANCELLED)   /* the setup does not come back when the room or the game changes (docs/coop.md): say so and what gets a kit again, with the state's number as before */
        snprintf(said, sizeof said, "the kit's state is %d, not ready (%d): its setup was cancelled when the room or the game changed (a player left or came back, a map change, a load); leave and make a new temporary copy",
                 (int)G.kit.state, OOT_KIT_READY);
    else if (G.kit.state != OOT_KIT_READY) snprintf(said, sizeof said, "the kit's state is %d, not ready (%d)", (int)G.kit.state, OOT_KIT_READY);
    else if (!(context->capabilities & COOP_GAMEPLAY_TEMPORARY))
        snprintf(said, sizeof said, "no temporary capability in the room's gameplay context (capabilities %#x)", (unsigned)context->capabilities);
    else if (!offer || offer != G.kit.offer || offer != context->offer)
        snprintf(said, sizeof said, "the offer differs (asked %08x, kit %08x, context %08x)", offer, G.kit.offer, context->offer);
    else if (epoch != G.kit.epoch || epoch != context->rules_epoch)
        snprintf(said, sizeof said, "the rules epoch differs (asked %u, kit %u, context %u)", epoch, G.kit.epoch, context->rules_epoch);
    else if (G.kit.generation != context->save_generation)
        snprintf(said, sizeof said, "the save's generation differs (kit %llu, context %llu)", (unsigned long long)G.kit.generation,
                 (unsigned long long)context->save_generation);
    ReleaseSRWLockExclusive(&G.lock);
    if (why && cap) snprintf(why, cap, "%s", said);
    return said[0] ? 0 : 1;
}

int hos_oot_coop_kit_ready(uint32_t offer, uint32_t epoch) { return hos_oot_coop_kit_check(offer, epoch, 0, NULL, 0) == 1; }

/* The three counters a duel pins (docs/coop.md, "Diagnostic arena readiness and duel ledger"): this save's load, the area's scene,
   and the kit's readback. 1 only while the kit is verified, so a revoked or unfinished kit pins nothing. */
int hos_oot_coop_duel_generations(uint64_t *save, uint64_t *area, uint64_t *kit) {
    if (!save || !area || !kit) return 0;
    *save = __atomic_load_n(&G.save_generation, __ATOMIC_ACQUIRE);
    *area = __atomic_load_n(&G.area_generation, __ATOMIC_ACQUIRE);
    *kit = G.kit.state == OOT_KIT_READY ? __atomic_load_n(&G.kit.generation, __ATOMIC_ACQUIRE) : 0;
    return *save && *kit;
}

/* The switches, once, at the first present, and the session's hooks: registered whether co-op is on or not, since the
   Co-op tab may switch it on later (they are called only while the session's thread runs). */
static int start(void) {
    const char *on = getenv("HOS_COOP"), *pr = getenv("HOS_COOP_PROBE");
    const int want = on ? !env_value_off(on) : hos_ini_option("coop", 0) != 0;   /* (as host/coop.c coop_init reads it) */
    G.probe = pr && !env_value_off(pr);
    G.trace = env_on("HOS_COOP_TRACE");
    read_test_aid();
    if (G.probe) hos_log("coop: probe: HOS_COOP_PROBE: the flag table is logged once a save is played%s", want ? "" : "; co-op is off");
    __atomic_store_n(&G.state, G.probe ? ST_ON : ST_OFF, __ATOMIC_RELEASE);   /* (before the hooks: one may switch sync on at once) */
    coop_on_message(COOP_K_DIGEST, on_message, (void *)(uintptr_t)COOP_K_DIGEST);
    coop_on_message(COOP_K_SECTION, on_message, (void *)(uintptr_t)COOP_K_SECTION);
    coop_on_view(on_view, NULL);
    coop_on_tick(on_tick, NULL);
    coop_on_remove(on_remove, NULL);
    hos_oot_hits_start();
    hos_coop_chat_start();
    /* host/oot_coop_players.c: the other players in the world, when its own switch asks for them. Its hooks are
       registered like the ones above, whether co-op is on or not; it does nothing in the game until "being played" is
       published, which needs co-op on (gate) */
    hos_oot_coop_players_start();
    /* host/oot_coop_clock.c: the shared day and night; it registers its writer and handler here and does nothing until the
       maker's signed rule 57 says 1 and the room is accepted in full */
    hos_oot_coop_clock_start();
    hos_oot_coop_world_start();   /* host/oot_coop_world.c: the shared world's breakables (the room's rule 48 decides; the writer is durable) */
    /* host/oot_coop_downed.c: down but not out; it registers its writer (temporary) and the handler of kind 23 here and does nothing until the maker's
       signed rule 56 says 1 and the room is accepted */
    hos_oot_coop_downed_start();
    if (want) sync_on();
    return __atomic_load_n(&G.state, __ATOMIC_ACQUIRE);
}

/* Copy play still needs the existing read-only native play/area gate and schema classification. It never binds
   the progress scanner, reports a local value, applies a value, requests a backup or runs the flag test aid. */
static void copy_present(Ctx *c) {
    const uint64_t holder = recomp_load64(c, GAMEDATA_SLOT), mgr = rd_ok(holder, 8) ? recomp_load64(c, holder) : 0;
    const int valid = rd_ok(mgr, MGR_SIZE);
    int open = valid && gate(c, mgr);
    if (!valid) {
        G.scene = 0;
        __atomic_store_n(&G.presence_play, COOP_PRESENCE_CLOSED, __ATOMIC_RELEASE);
    }
    const int body = hos_oot_coop_presence_play();
    if (!open) __atomic_store_n(&hos_oot_coop_kit_active, 0, __ATOMIC_RELEASE);
    if (TryAcquireSRWLockExclusive(&G.lock)) {
        if (G.eng && open && (mgr != G.mgr || !G.nflags)) {
            if (scenes_ready() == 1 && build_table(c, mgr)) {
                G.mgr = mgr;
                coop_sync_schema(G.eng, G.schema);
                G.save_generation++;
            } else open = 0;
        }
        if (open) gameplay_context_locked();
        else if (body != COOP_PRESENCE_HELD && body != COOP_PRESENCE_EXPIRED) {
            coop_gameplay_publish(&G.gameplay, NULL);
            __atomic_store_n(&G.presence, 0, __ATOMIC_RELEASE);
        }
        ReleaseSRWLockExclusive(&G.lock);
    }
    __atomic_store_n(&G.playing, open && __atomic_load_n(&G.on, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
    const uint64_t eh = recomp_load64(c, 0x84c9e090ULL);
    const uint64_t events = rd_ok(eh, 8) ? recomp_load64(c, eh) : 0;
    const int safe = open && rd_ok(events, 112) && !recomp_load64(c, events + 104);
    hos_coop_chat_scene(safe);
    temporary_kit_present(c, mgr, safe);
    hos_oot_coop_players_tick(G.loaded, open);
    hos_oot_coop_world_end();   /* a temporary copy never shares the world: a hard stop, forgotten at once */
    if (__atomic_load_n(&hos_oot_hits_active, __ATOMIC_RELAXED)) {
        char area[COOP_POS_TEXT + 1] = {0};
        int hos_oot_current_map(char *out, size_t cap);
        if (open) hos_oot_current_map(area, sizeof area);
        hos_oot_hits_frame(area, open);
    }
}

void hos_oot_coop_present(Ctx *c) {
    int s = __atomic_load_n(&G.state, __ATOMIC_ACQUIRE);
    if (s == ST_OFF) { hos_oot_hits_frame(NULL, 0); return; }
    if (s == ST_UNSEEN) {
        int unseen = ST_UNSEEN;
        if (!__atomic_compare_exchange_n(&G.state, &unseen, ST_STARTING, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
        s = start();
        if (s == ST_OFF) { hos_oot_hits_frame(NULL, 0); return; }
    }
    if (s != ST_ON) return;   /* (another thread is starting) */
    const int on = __atomic_load_n(&G.on, __ATOMIC_ACQUIRE);
    if (on && !G.eng && !ensure_engine()) { hos_oot_hits_frame(NULL, 0); return; }
    if (coop_profile_active()) { copy_present(c); return; }   /* never bind, scan or apply progress */
    const uint64_t holder = recomp_load64(c, GAMEDATA_SLOT), mgr = rd_ok(holder, 8) ? recomp_load64(c, holder) : 0;
    if (!rd_ok(mgr, MGR_SIZE)) {
        unbind("the game's flags are gone");
        hos_oot_hits_frame(NULL, 0);
        __atomic_store_n(&G.playing, 0, __ATOMIC_RELEASE);
        G.scene = 0;
        __atomic_store_n(&G.presence_play, COOP_PRESENCE_CLOSED, __ATOMIC_RELEASE);
        if (on) hos_coop_chat_scene(0);
        hos_oot_coop_players_tick(0, 0);   /* (no save: the title screen as far as the room is told) */
        hos_oot_coop_world_end();   /* (no save: nothing to wait for: forgotten at once; the closed gate of a save that is played only waits) */
        return;
    }
    if (G.bound && (mgr != G.mgr || recomp_load64(c, mgr + C_BOOL + CN_ENTRIES) != G.bool_entries ||
                    recomp_load64(c, mgr + C_INT + CN_ENTRIES) != G.int_entries))
        unbind("the game made its flags anew");
    const int open = gate(c, mgr);
    if (on) {
        /* Reuse the body adapter's tested EventMgr gate. Hide during ALL events, including dialogue;
           unknown manager state is unsafe. The renderer receives only this boolean, never guest memory. */
        const uint64_t holder = recomp_load64(c, 0x84c9e090ULL);
        const uint64_t events = rd_ok(holder, 8) ? recomp_load64(c, holder) : 0;
        hos_coop_chat_scene(open && rd_ok(events, 112) && !recomp_load64(c, events + 104));
    }
    hos_oot_coop_players_tick(G.loaded, open);   /* the other players' layer: this game's map and state outside play */
    hos_oot_coop_world_tick(open, open ? 0 : closed_reason(c, mgr));
    hos_oot_coop_warp_present(c);   /* pending travel only; no native effect from the present */
    if (__atomic_load_n(&hos_oot_hits_active, __ATOMIC_RELAXED)) {
        char area[COOP_POS_TEXT + 1] = {0};
        int hos_oot_current_map(char *out, size_t cap);
        if (open) hos_oot_current_map(area, sizeof area);
        hos_oot_hits_frame(area, open);
    }
    if (!open) {
        events_forget();
        return;
    }
    if (!G.bound) bind_tables(c, mgr);
    if (!G.bound) {
        events_forget();
        return;
    }
    if (G.probe && !G.probed) G.probed = 1, probe(c, mgr);
    G.frames++;
    run_test_aid(c, mgr);
    if (!on) {
        events_forget();
        return;
    }
    const uint64_t now = coop_now_ms();
    scan(c, mgr, now);
    if (!events_hold(c, now)) apply(c, mgr);   /* an event is playing: the room's values wait (they are read and sent all the same) */
}
