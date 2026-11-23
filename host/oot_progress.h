/* (longshot) The Progress page's game side: the game's saved flags, named, read and set (host/oot_progress.c).

   The game keeps its progress as flags in GameDataMgr, each named by the MurmurHash3 (x86, 32 bits, seed 0) of its name:
   Bools (a cutscene seen, an item had, a room cleared), Ints, Enums (the story: one chapter a flag, Step_SageOfForest,
   whose value is the hash of its step's name, NotReady to Complete) and Bool64bitKey flags (a chest opened, by the
   placement's 64-bit id). Which flags there are comes from the player's own RomFS (GameData/GameDataList.*.byml.zs, which
   holds their hashes only), their names from the strings of the game's event flows and logic files, hashed and matched:
   nothing of the game is written in this repository but the story's order and the words that tell a dungeon's flags
   (the groups in oot_progress.c). */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { PROGRESS_BOOL, PROGRESS_INT, PROGRESS_ENUM, PROGRESS_BOOL64, PROGRESS_KINDS } ProgressKind;

/* One flag of a slot's save (SaveFileIndex 0 in GameDataList) */
typedef struct ProgressFlag {
    uint64_t key;        /* its hash (a Bool64bitKey's: the placement id) */
    uint32_t name;       /* its name in the catalog's text (0: not named) */
    uint32_t reset;      /* GameDataList's ResetTypeValue */
    int32_t chapter;     /* an Enum's chapter (catalog.chapters), -1 none */
    uint8_t kind;        /* ProgressKind */
    uint8_t kept;        /* kept for good once set (no reset bit of a scene or a talk: PROGRESS_TEMPORARY) */
} ProgressFlag;

/* An Enum's values (a chapter of the story, or any Enum): their hashes and names */
typedef struct {
    uint32_t flag;       /* its flag (catalog.flags index) */
    uint32_t first, count;   /* its values: catalog.values[first .. first + count) */
} ProgressEnum;

typedef struct {
    uint32_t hash;
    uint32_t name;       /* in the catalog's text */
} ProgressValue;

typedef struct ProgressCatalog {
    ProgressFlag *flags;
    uint32_t nflags;
    ProgressEnum *chapters;   /* every Enum of a slot's save */
    uint32_t nchapters;
    ProgressValue *values;
    uint32_t nvalues;
    char *text;          /* names, NUL-ended, the first byte "" */
    uint32_t ntext, text_cap;
    uint32_t *index;     /* (open addressing over flags by key: size a power of two, ~0u empty) */
    uint32_t index_size;
    uint32_t named;      /* flags with a name */
} ProgressCatalog;

/* GameDataList's reset bits that make a flag temporary: 1 (left when the scene changes, as the guess goes), 32 (a talk's).
   A guess from what carries them (a missed song, the room Link is in): docs/dev/reference/progress.md */
#define PROGRESS_TEMPORARY (1u | 32u)

/* MurmurHash3 x86-32, seed 0, of n bytes */
uint32_t progress_hash(const void *data, size_t n);

/* The flags of a slot's save from GameDataList's BYML (n bytes, either byte order): 1, 0 when it is not one (cat empty).
   Frees what cat held first */
int progress_catalog_read(ProgressCatalog *cat, const uint8_t *d, size_t n);
/* The names found in a file's bytes: every run of name characters ([A-Za-z_] then [A-Za-z0-9_.[]], 4 to 95), whole and its
   parts between '.', '[' and ']', hashed and matched to the flags (an Enum also as Step_ and each of the run's beginnings
   that ends before an '_': the story's chapters, Step_SageOfForest from SageOfForest_IsAfter_Step01_Exp). How many flags
   got a name */
int progress_catalog_name(ProgressCatalog *cat, const uint8_t *d, size_t n);
void progress_catalog_free(ProgressCatalog *cat);
/* The flag of key in kind, -1 none */
int progress_catalog_find(const ProgressCatalog *cat, int kind, uint64_t key);
/* A flag's name, "" when it has none */
const char *progress_flag_name(const ProgressCatalog *cat, const ProgressFlag *f);
/* A flag named from what the game builds at run time (a chest's IsTreasureBoxOpen.<id>): 1 */
int progress_catalog_set_name(ProgressCatalog *cat, uint32_t flag, const char *name);

/* ---- the page's side (any thread; host/oot_progress.c). The renderer reaches these through MkwVkHost's progress
   (gpu/vk/vk_api.h, version 46), filled in host/rx_backend.c ---- */

/* 0 not read yet (the page's first open asks it: hos_progress_open), 1 reading the RomFS, 2 ready, -1 failed */
int hos_progress_state(void);
/* The page is drawn (each frame it is: the first asks the RomFS read): while it was in the last half second the game's
   thread reads the flags' values every quarter second */
void hos_progress_open(void);
/* The RomFS read started, once, with no values read (the Debug tab asks it as it is shown, so the read is done or nearly
   by the time the Progress page opens) */
void hos_progress_read(void);
/* A count that moves when a read of the values changed one (the page redraws then) */
unsigned hos_progress_version(void);
/* The catalog, once ready (never changes after): NULL before */
const ProgressCatalog *hos_progress_catalog(void);
/* flag's value as last read (a Bool 0/1, an Int, an Enum's value hash): 1, 0 not known yet */
int hos_progress_value(uint32_t flag, int32_t *value);
/* A flag set by the game's own setter at its next update (queued): 1, 0 refused (not ready, full) */
int hos_progress_set(uint32_t flag, int32_t value);
/* One of the Inventory editor's items had (1) or not (0), as the editor would, at the game's next update: 1 queued */
int hos_progress_item(const char *name, int have);

/* The groups: a dungeon or a part of the story (the game's chapters' steps up to where the group ends), or a side quest.
   Each has its chapters' steps, its kept flags, its chests and the items it gives; done, all at the finished game's
   values; not done, back to before it (docs/dev/reference/progress.md). Group hos_progress_groups()'s count is the
   overworld's chests (chests only, no state) */
typedef enum { PROGRESS_GROUP_NONE, PROGRESS_GROUP_PART, PROGRESS_GROUP_DONE } ProgressGroupState;
int hos_progress_groups(void);
const char *hos_progress_group_label(int g);
/* 0 the story's, 1 a side quest */
int hos_progress_group_side(int g);
/* none, part or done, from the values last read: -1 not known yet */
int hos_progress_group_state(int g);
/* a chapter's (an Enum flag's) words in the game's quest log, in the player's language: which 0 its title (step
   ignored), 1 what has happened at its step (an index among its values), 2 what to do next there; "" none */
const char *hos_progress_step_text(uint32_t flag, int step, int which);
/* the group done (1) or not (0), queued for the game's thread: 1 */
int hos_progress_group_set(int g, int done);
/* its rows: its chapters (Enum flags), its chests (*item its drop, *where its map's folder, *matters 1 when the group
   opens it: a key item's or a dungeon's key, map, compass or boss key), the items it gives (the Inventory editor's
   names), its kept flags */
int hos_progress_group_chapters(int g);
uint32_t hos_progress_group_chapter(int g, int i);
int hos_progress_group_chests(int g);
uint32_t hos_progress_group_chest(int g, int i, const char **item, const char **where, int *matters);
int hos_progress_group_rewards(int g);
const char *hos_progress_group_reward(int g, int i);
int hos_progress_group_flags(int g);
uint32_t hos_progress_group_flag(int g, int i);
/* A group's other named flags (where Link is in its maps, a room's switches, a fight, a boss rush's records): listed with it,
   set only by hand, never by its switch */
int hos_progress_group_shown(int g);
uint32_t hos_progress_group_shown_flag(int g, int i);
/* A flag's group (the count for an overworld chest), -1 none */
int hos_progress_flag_group(uint32_t flag);

/* The changes since the page was opened, or since the last keep or put back (the snapshot): each flag's value before its
   first change, each item given or taken. Kept: the snapshot dropped, the changes stay in the game's data (a save keeps them,
   as any of the game's own changes). Put back: every changed flag and item back to the snapshot. While there are changes
   neither kept nor put back, the game's autosaves at a map change wait (host/hos_main.c hos_oot_trace_save): a save the
   player makes is the only way they reach a save file. How many flags and items are changed */
int hos_progress_pending(void);
void hos_progress_keep(void);
int hos_progress_put_back(void);
/* What the last change did, in words ("" none) */
const char *hos_progress_status(void);

#ifdef __cplusplus
}
#endif
