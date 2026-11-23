/* (longshot) The Progress page's game side (host/oot_progress.h): the game's saved flags read from the player's own
   RomFS, their values read and set on the game's thread, and the groups the page toggles (a dungeon, a part of the story,
   a side quest).

   Threads: the Debug tab shown (or the page's first open) starts a reader thread (the RomFS: GameDataList, the names in
   Event/EventFlow and Logic, every map's chests; their files read on 8 threads: read_many), which publishes the catalog
   and the groups once. The menu's thread asks values and queues
   changes; the game's thread (host/hos_main.c's debug tools, each frame: hos_oot_progress_frame) reads the values while
   the page is open and makes the changes through the game's own setters, a few dozen a frame:

       Bool   GameDataMgr_SetBool  f_806a2b20 (mgr, value, hash): queues the live value and the save's copy
       Int    the Int setter       f_80183b70 (mgr, value, hash): the same queue's form, for the Int table (mgr+0xe0)
       Enum   the Enum setter      f_80400980 (mgr, value's hash, hash): the same, the Enum table (mgr+0x260)
       Bool64bitKey               its entry's byte written in place (mgr+0xc58: a sorted array of {id, ..., value at +12});
                                  the game's queue drain (f_80bb9980) has no part for this kind, so the game writes it so too

   An area's title card is shown once: the game keeps IsVisitLocation.<location> (a Bool, a field of the Struct
   IsVisitLocation) for each of RSDB/Location's rows (Work/Location/<location>.game__location__Location.gyml), 36 of them,
   every one 1 on a finished save. A dungeon's goes with its group; the others are the page's Areas visited.

   A chest's "opened" is a Bool the chest's AI names at run time (AI/TreasureBox.module: QueryGetNonStructGameDataStruct
   with its instance id): IsTreasureBoxOpen.<its placement id in decimal>, declared in GameDataList like any other
   (checked on a finished save: every dungeon chest's is 1). Obj_TBox_A_04 has none: it is a Bool64bitKey by its id.

   The Enum setter was found by its container's offsets in the lifted code (the Int setter's shape at mgr+0x248's
   container: its table at +0x260, size +0x26c, queue +0x278, count +0x280): docs/dev/reference/progress.md. */
#include "hos.h"
#include "oot_progress.h"
#include "oot_heart_containers.h"   /* (heart_sarc_find: Pack/ZsDic.pack.zs's dictionaries) */
#include "../gpu/vk/oot_cheat_items.h"   /* (the Inventory editor's items: which chests matter to the story) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>   /* (the reader thread, the lock and the folder walk; on Linux host/posix's) */
#include "zstd.h"      /* (third_party/zstd: nx2/build.py's ZSTD_HOST) */

extern const char *hos_romfs_dir;   /* (host/nn_fs.c) */
void hos_log(const char *fmt, ...);
/* (host/hos_main.c) an item of the inventory editor had (1) or not (0), by its name or a chest's spelling of it: 1 done,
   0 nothing to do, -1 not an item it knows */
int hos_oot_item_set(Ctx *c, const char *name, int have);

#define GAMEDATA_SLOT 0x84c9e180ULL   /* GameDataMgr's holder (host/hos_main.c OOT_GAMEDATA_SLOT) */
#define SET_BOOL 0x806a2b20ULL
#define SET_INT 0x80183b70ULL
#define SET_ENUM 0x80400980ULL
#define BOOL64_AT 0xc58u

/* the containers of the kinds a slot's save has (as host/oot_state_tap.c reads them): where in GameDataMgr, an entry's
   size and its value's place */
static const struct { uint32_t at, stride, value; } BOX[PROGRESS_BOOL64] = {{0x008, 0x18, 0x16}, {0x0c8, 0x28, 0x1c},
                                                                           {0x248, 0x38, 0x1c}};

/* ---- the groups: the story's parts and the side quests, and the words that tell their flags (names only, written here) ---- */

typedef struct {
    const char *chapter;   /* one of the game's chapters (an Enum flag, Step_<chapter>) */
    const char *to;        /* the step this group ends at (NULL: Complete); an earlier group of the same chapter ends before it */
} StepDef;

typedef struct {
    const char *label;
    int side;                  /* 0 the story's, 1 a side quest */
    StepDef steps[2];
    const char *areas[3];      /* its maps' folders in romfs Banc, also its flags' first word (ForestTemple_..., DungeonInfo.ForestTemple.) */
    const char *words[3];      /* other first words of a name's parts that are its (a boss's) */
    const char *rewards[6];    /* what Link has after it that no chest of its gives (the inventory editor's names) */
    const char *shown[3];      /* first words of names shown with it but never set by its switch (a boss rush's records) */
} GroupDef;

static const GroupDef GROUPS[] = {
    {"Deku Tree", 0, {{"Step_Meet_DekuTree", NULL}, {"Step_Get_StoneOfForest", NULL}}, {"InsideTheDekuTree"}, {"Gohma"},
     {"Weapon_Sword_Kokiri", "Weapon_Shield_Deku", "Item_Ocarina_Fairy", "Item_Stone_Forest"}},
    {"Hyrule Castle", 0, {{"Step_Goto_HyruleCastle", NULL}, {"Step_DoorOfTime", "Step02"}}, {"HyruleCastle"}, {0}, {"Item_ZeldaLetter", "Item_Melody_ZeldaLullaby"}},
    {"Dodongo's Cavern", 0, {{"Step_Get_StoneOfFire", NULL}}, {"DodongoCavern"}, {"KingDodongo"},
     {"Item_Melody_SariaSong", "Item_Gauntlet_Goron", "Item_Stone_Fire"}},
    {"Jabu-Jabu's Belly", 0, {{"Step_Get_StoneOfWater", NULL}}, {"InsideJabuJabuBelly", "Insidejabujabu"}, {"Barinade"},
     {"Item_Stone_Water"}, {"InsidejaubjabuBelly"}},   /* (the game's own spelling, for its lift's switches) */
    /* (DoorOfTime's Step05: the Song of Time learnt (Dm_MelodyGet_Time), the door shut; the altar's event asks
       DoorOfTime_IsAfter_Step04_Exp and opens it (Dm_TimeTemple_0010, Step06), the Master Sword ends it) */
    {"Ocarina of Time", 0, {{"Step_DoorOfTime", "Step05"}}, {0}, {0}, {"Item_Ocarina_Time", "Item_Melody_TimeSong"}},
    {"Door of Time", 0, {{"Step_DoorOfTime", NULL}}, {"DoorOfTime", "TimeTemple"}, {"TimeTempleDoor", "TimeTemple_DeleteLightShaft"},
     {"Weapon_Sword_Master"}},
    {"Forest Temple", 0, {{"Step_SageOfForest", NULL}}, {"ForestTemple"}, {"PhantomGanon"},
     {"Item_Hookshot", "Item_Melody_ForestMinuet", "Item_Medal_Forest", "Item_Melody_LightPrelude"}},
    {"Fire Temple", 0, {{"Step_SageOfFire", NULL}}, {"FireTemple"}, {"Volvagia"}, {"Armor_Adult_Goron", "Item_Melody_FireBolero", "Item_Medal_Fire"}},
    {"Ice Cavern", 0, {{"Step_SageOfWater", "Step05"}}, {"IceCavern"}, {0},
     {"Armor_Adult_HeavyBoot", "Armor_Adult_Zora", "Item_Melody_WaterSerenade"}},
    {"Water Temple", 0, {{"Step_SageOfWater", NULL}}, {"WaterTemple"}, {"Morpha"}, {"Item_Medal_Water"}},
    {"Bottom of the Well", 0, {{"Step_SageOfShadow", "GetGlassTruth"}}, {"BottomOfTheWell"}, {0}, {"Item_GlassTruth"}},
    {"Shadow Temple", 0, {{"Step_SageOfShadow", NULL}}, {"ShadowTemple"}, {"BongoBongo"},
     {"Item_Melody_ShadowNocturne", "Item_Medal_Shadow"}},
    {"Gerudo Fortress", 0, {{"Step_SageOfSpirit", "Step03"}}, {"GerudoFortress", "GerudoValley"}, {0}, {"Item_Token_Gerudo"}},
    {"Spirit Temple (child)", 0, {{"Step_SageOfSpirit", "Step07_00"}}, {"DesertColossus"}, {0},
     {"Item_Melody_SpiritRequiem", "Armor_Adult_Gauntlet_Silver"}},
    {"Spirit Temple (adult)", 0, {{"Step_SageOfSpirit", NULL}}, {"SpiritTemple"}, {"Twinrova", "KotakeKoume"},
     {"Weapon_Shield_Mirror", "Item_Medal_Spirit"}},
    {"Ganon's Castle", 0, {{"Step_AllSage", NULL}}, {"InsideGanonCastle", "GanonCastle"}, {0}, {"Item_Medal_Light", "Item_Arrow_Light"}},
    {"Ganon", 0, {{"Step_Defeat_Ganon", NULL}, {"Step_EscapeFromCrumblingGanonCastle", NULL}},
     {"FinalBattleField", "EscapeFromCrumblingGanonCastle"}, {"DungeonBossGanon", "DungeonBossGanondorf", "FinalBattle"}, {0}},
    /* the side quests: their own chapters, never moved by the story's groups */
    {"Epona", 1, {{"Step_Get_Epona", NULL}}, {"LonLonRanch"}, {0}, {"Item_Melody_EponaSong"}},
    {"Biggoron's Sword", 1, {{"Step_SubEvent_GetSwordBigGoron", NULL}}, {0}, {0}, {"Weapon_Sword_Biggoron"}},
    {"Masks", 1, {{"Step_SubEvent_MaskSalesman", NULL}}, {0}, {0}, {0}},
    {"Scarecrow", 1, {{"Step_SubEvent_GetScarecrow", NULL}}, {0}, {0}, {0}},
    {"Song of Storms", 1, {{"Step_SubEvent_GetStormSong", NULL}}, {0}, {0}, {"Item_Melody_StormSong"}},
    {"Great Fairies", 1, {{"Step_Meet_GreatFairy", NULL}}, {0}, {0},
     {"Item_FairyBless_MP", "Item_FairyBless_MPDouble", "Item_FairyBless_DefenseDouble", "Item_DinFire", "Item_FaroreWind",
      "Item_NayruLove"}},
    {"Fire Arrows", 1, {{"Step_SubEvent_GetFireArrow", NULL}}, {0}, {0}, {"Item_Arrow_Fire"}},
    {"Ice Arrows", 1, {{"Step_SubEvent_GetIceArrow", NULL}}, {0}, {0}, {"Item_Arrow_Ice"}},
    {"Gerudo Training Ground", 1, {{0}}, {"GerudoTrainingGround"}, {0}, {0}},
    {"Running race", 1, {{"Step_SubEvent_RunningRace", NULL}}, {0}, {0}, {0}},
    {"Richard (the dog)", 1, {{"Step_SubEvent_FindRichard", NULL}}, {0}, {0}, {0}},
    {"Poe hunting", 1, {{"Step_SubEvent_GhostShop", NULL}}, {0}, {0}, {0}},
    {"Diving game", 1, {{"Step_MiniGame_Diving", NULL}}, {0}, {0}, {0}},
    {"Fishing", 1, {{"Step_MiniGame_Fishing", NULL}}, {0}, {0}, {0}},
    {"Target shooting", 1, {{"Step_MiniGame_HitTarget", NULL}}, {0}, {0}, {0}},
    {"Boss rush", 1, {{"Step_SubEvent_AllBossBattle", NULL}}, {0}, {0}, {0}, {"DreamWorld", "DreamBossStage", "Npc_Dream"}},
};
#define NGROUPS (int)(sizeof GROUPS / sizeof GROUPS[0])

/* the names of the flags a finished game leaves off (where Link is, a fight going on, a puzzle's reset) and the talks had
   (HaveTalked: a conversation's, not progress): no group sets them. Checked on a finished save: what a dungeon's names
   with these words hold there is off; a talk stays in Other flags */
static int transient(const char *name) {
    if (!strncmp(name, "HaveTalked", 10)) return 1;
    static const char *const words[] = {"InBattle", "PlayerIs", "PlayerPos", "IsPlayerIn", "IsIn", "AreaCheck", "CameraInArea",
                                        "CorrectArea", "WasReset", "FightBegain", "NearThe", "_Near", "IsNear", "IsGoing",
                                        "OnLink", "OnPlayer", "_Playing", "IsBottom", "IsRightSide"};
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
        if (strstr(name, words[i])) return 1;
    return 0;
}

/* ---- what the reader thread publishes (never changed after) ---- */

typedef struct {
    uint32_t flag;   /* its IsTreasureBoxOpen.<id> Bool (or, for one with none, its Bool64bitKey) */
    char item[48];   /* its drop (Drop__DropActor) */
    char where[40];  /* its map's folder in romfs Banc */
    const char *key; /* the Inventory editor's item it gives (chest_key), NULL none */
    uint8_t matters; /* the story's: a key item or a dungeon's (a key, its map, compass, boss key); rupees and ammo not */
} Chest;

/* the Inventory editor's item (one had or not, not an amount) a chest's drop is, as hos_oot_item_set spells it: the name
   itself, or Item_X as Weapon_X, Armor_Adult_X or Armor_Child_X (a chest gives Item_Range_Bow, the editor knows
   Weapon_Range_Bow). NULL: not one */
#define KEY_ITEM_NAME(label, name, kind) {name, kind},
#define KEY_ITEM_NONE(name)
static const struct { const char *name; int kind; } KEY_ITEMS[] = {OOT_CHEAT_ITEMS(KEY_ITEM_NONE, KEY_ITEM_NAME)};
static const char *chest_key(const char *drop) {
    static const char *const prefixes[] = {"", "Weapon_", "Armor_Adult_", "Armor_Child_"};
    const char *rest = !strncmp(drop, "Item_", 5) ? drop + 5 : NULL;
    for (unsigned p = 0; p < (rest ? 4u : 1u); p++) {
        char spelled[96];
        snprintf(spelled, sizeof spelled, "%s%s", prefixes[p], p ? rest : drop);
        for (size_t i = 0; i < sizeof KEY_ITEMS / sizeof KEY_ITEMS[0]; i++)
            if (!KEY_ITEMS[i].kind && !strcmp(KEY_ITEMS[i].name, spelled)) return KEY_ITEMS[i].name;
    }
    return NULL;
}

typedef struct {
    int nsteps;
    int flag[2];        /* each chapter's Enum flag */
    int to[2], from[2]; /* its value's index done (to), and not done (from: the step an earlier group of it ends at, 0 NotReady) */
    uint32_t *flags;    /* its kept Bool flags */
    int nflags;
    Chest *chests;
    int nchests;
    uint32_t *opens;    /* the overworld's chests that give one of its rewards (the Kokiri Sword's): opened with it */
    int nopens;
    uint32_t *shown;    /* its other named flags (where Link is, a room's switches, a fight, its records): listed, left as they are */
    int nshown;
} Group;

/* a chapter that waits for another to be complete (RSDB/Challenge's DependFlagName, <chapter>_IsCompleted_Exp): the game
   moves it from NotReady to Ready when that one is done */
typedef struct {
    int flag;    /* its Enum flag (Step_<chapter>) */
    int on;      /* the Enum flag of the chapter it waits for */
    int ready;   /* its Ready's index among its values */
} Depend;

typedef struct {
    ProgressCatalog cat;
    Group groups[NGROUPS + 1];   /* (the last: the overworld's chests) */
    int8_t *owner;               /* (each flag's group, -1 none) */
    Depend depends[96];
    int ndepends;
    struct ChapterText *texts;   /* (by the catalog's chapter: the quest log's words, NULL none read) */
    /* the Three Spiritual Stones (Step_DoorOfTime) after Impa's Step02: the Goron Ruby's Step2_1 (Srep2_1_1: told of the
       Zoras), the Zora Sapphire's Step2_2, both Step03; its flag, the stones' chapters, those steps' indexes (-1 none) */
    int door, fire, water, step02, step21, srep211, step22, step03;
} Data;

/* a chapter's words in the game's quest log (romfs Mals/<language>: ChallengeMsg/Info_<chapter>.msbt): its title (the
   label Name) and, for each of its values, what has happened (the label of the step's name) and what to do next
   (<step>_NextAction); NULL where it has none */
typedef struct ChapterText {
    char *title;
    char **summary, **next;   /* (by the value's index) */
} ChapterText;

static Data data;
static int state;   /* 0 not read, 1 reading, 2 ready, -1 failed (atomic) */

/* ---- shared between the menu's thread and the game's: the values read, the changes asked ---- */

typedef struct {
    uint8_t op;       /* 0 a flag (kind's setter), 1 an item had or not, 2 the same for a put back (not recorded) */
    uint32_t flag;    /* op 0: the flag */
    int32_t value;    /* op 0: its value; op 1: had */
    const char *item; /* op 1 */
} Change;

static SRWLOCK lock = SRWLOCK_INIT;
static int32_t *values;   /* (data.cat.nflags, as last read) */
static uint8_t *known;
static unsigned long long drawn_at;   /* (GetTickCount64 at the page's last draw: open while it is recent) */
static unsigned version;
static Change *changes;
static size_t nchanges, changes_cap, changes_done;
static int asks[64], nasks;   /* (groups to set: g * 2 + done, for the game's thread) */
/* the snapshot (host/oot_progress.h hos_progress_pending): each flag's value before its first change, the items changed */
static uint8_t *touched;
static int32_t *before;
static int ntouched;
typedef struct { const char *item; int32_t had; } ItemUndo;
static ItemUndo *item_undo;
static size_t nitem_undo, item_undo_cap;
static int pending_count;   /* (flags touched + items changed: read without the lock) */
static char status[160];

/* ---- the reader thread ---- */

static uint8_t *read_all(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t *d = NULL;
    long len = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    if (len > 0 && len < (1L << 30) && !fseek(f, 0, SEEK_SET) && (d = malloc((size_t)len)) && fread(d, 1, (size_t)len, f) != (size_t)len)
        free(d), d = NULL;
    fclose(f);
    *n = d ? (size_t)len : 0;
    return d;
}

static uint8_t *unzstd(const uint8_t *src, size_t n, const ZSTD_DDict *dict, size_t *out_n) {
    const unsigned long long size = ZSTD_getFrameContentSize(src, n);
    if (size == ZSTD_CONTENTSIZE_UNKNOWN || size == ZSTD_CONTENTSIZE_ERROR || size == 0 || size > (1ull << 30)) return NULL;
    uint8_t *out = malloc((size_t)size);
    ZSTD_DCtx *dctx = out ? ZSTD_createDCtx() : NULL;
    const size_t got = dctx ? (dict ? ZSTD_decompress_usingDDict(dctx, out, (size_t)size, src, n, dict)
                                    : ZSTD_decompressDCtx(dctx, out, (size_t)size, src, n)) : 0;
    if (dctx) ZSTD_freeDCtx(dctx);
    if (!dctx || ZSTD_isError(got) || got != size) {
        free(out);
        return NULL;
    }
    *out_n = (size_t)size;
    return out;
}

static ZSTD_DDict *dict_zs, *dict_pack, *dict_bcett;

/* a RomFS file's bytes, unpacked when it ends in .zs */
static uint8_t *romfs_file(const char *path, size_t *n) {
    size_t raw_n = 0;
    uint8_t *raw = read_all(path, &raw_n);
    const size_t len = strlen(path);
    if (!raw || len < 3 || strcmp(path + len - 3, ".zs")) return *n = raw_n, raw;
    const ZSTD_DDict *d = len > 14 && !strcmp(path + len - 14, ".bcett.byml.zs") ? dict_bcett
                        : len > 8 && !strcmp(path + len - 8, ".pack.zs") ? dict_pack : dict_zs;
    uint8_t *out = unzstd(raw, raw_n, d, n);
    free(raw);
    return out;
}

/* ---- many RomFS files read at once ----
   Windows Defender checks a file the first time it is opened (~8-10 ms, whatever its size), and again once new definitions
   come or its cache has let the file go: the names' 2,700 files one after another took 25 s at a page's first open, on 8
   threads ~4 s (1.5 ms a file; more threads gain nothing). The files are read and unpacked on READERS threads, at most
   AHEAD before the one in use, and used in their order on the calling thread (the catalog and the groups are not shared,
   and the order keeps the result the same as one thread's) */
#define READERS 8
#define AHEAD 64

typedef struct {
    char *path;
    char *folder;   /* (the chests: the map's folder under Banc) */
    int g;          /* (the chests: the group of that folder) */
} RomfsEntry;

typedef struct {
    RomfsEntry *at;
    int n, cap;
} RomfsList;

static void list_add(RomfsList *l, const char *path, const char *folder, int g) {
    if (l->n == l->cap) {
        const int cap = l->cap ? l->cap * 2 : 256;
        RomfsEntry *at = realloc(l->at, (size_t)cap * sizeof *at);
        if (!at) return;
        l->at = at, l->cap = cap;
    }
    RomfsEntry *e = &l->at[l->n];
    e->path = strdup(path), e->folder = folder ? strdup(folder) : NULL, e->g = g;
    if (e->path && (!folder || e->folder)) l->n++;
    else free(e->path), free(e->folder);
}

static void list_free(RomfsList *l) {
    for (int i = 0; i < l->n; i++) free(l->at[i].path), free(l->at[i].folder);
    free(l->at);
    memset(l, 0, sizeof *l);
}

typedef struct {
    const RomfsList *list;
    uint8_t **bytes;
    size_t *sizes;
    uint8_t *ready;
    int next, used;
    SRWLOCK lk;
    CONDITION_VARIABLE cv;
} Readers;

static DWORD WINAPI readers_work(void *arg) {
    Readers *r = arg;
    for (;;) {
        AcquireSRWLockExclusive(&r->lk);
        while (r->next < r->list->n && r->next >= r->used + AHEAD) SleepConditionVariableSRW(&r->cv, &r->lk, INFINITE, 0);
        const int i = r->next < r->list->n ? r->next++ : -1;
        ReleaseSRWLockExclusive(&r->lk);
        if (i < 0) return 0;
        size_t n = 0;
        uint8_t *d = romfs_file(r->list->at[i].path, &n);
        AcquireSRWLockExclusive(&r->lk);
        r->bytes[i] = d, r->sizes[i] = n, r->ready[i] = 1;
        ReleaseSRWLockExclusive(&r->lk);
        WakeAllConditionVariable(&r->cv);
    }
}

/* each file of the list, unpacked, to use (in the list's order; a file not read is skipped) */
static void read_many(const RomfsList *list, void (*use)(const RomfsEntry *e, const uint8_t *d, size_t n)) {
    Readers r;
    memset(&r, 0, sizeof r);
    r.list = list;
    r.bytes = calloc((size_t)list->n + 1, sizeof *r.bytes);
    r.sizes = calloc((size_t)list->n + 1, sizeof *r.sizes);
    r.ready = calloc((size_t)list->n + 1, 1);
    InitializeSRWLock(&r.lk);
    InitializeConditionVariable(&r.cv);
    HANDLE t[READERS];
    int nt = 0;
    for (int k = 0; r.bytes && r.sizes && r.ready && k < READERS && k < list->n; k++)
        if ((t[nt] = CreateThread(NULL, 0, readers_work, &r, 0, NULL))) nt++;
    for (int i = 0; i < list->n; i++) {
        uint8_t *d;
        size_t n;
        if (nt) {
            AcquireSRWLockExclusive(&r.lk);
            while (!r.ready[i]) SleepConditionVariableSRW(&r.cv, &r.lk, INFINITE, 0);
            d = r.bytes[i], n = r.sizes[i], r.bytes[i] = NULL, r.used = i + 1;
            ReleaseSRWLockExclusive(&r.lk);
            WakeAllConditionVariable(&r.cv);
        } else {   /* (no threads: one file after another, as before) */
            n = 0;
            d = romfs_file(list->at[i].path, &n);
        }
        if (d) use(&list->at[i], d, n);
        free(d);
    }
    if (nt) WaitForMultipleObjects((DWORD)nt, t, TRUE, INFINITE);
    for (int k = 0; k < nt; k++) CloseHandle(t[k]);
    free(r.bytes), free(r.sizes), free(r.ready);
}

/* every file under folder (and its folders, 4 deep) into the list: named only, none opened */
static void list_folder(RomfsList *l, const char *folder, int depth) {
    char pattern[1024], path[1024];
    snprintf(pattern, sizeof pattern, "%s/*", folder);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        snprintf(path, sizeof path, "%s/%s", folder, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < 4) list_folder(l, path, depth + 1);
            continue;
        }
        list_add(l, path, NULL, 0);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

/* a file's bytes to the catalog's names */
static void use_names(const RomfsEntry *e, const uint8_t *d, size_t n) {
    (void)e;
    progress_catalog_name(&data.cat, d, n);
}

/* the first word of a name's parts (split at '_', '.', '[' and ']') that begins with w, as a part's start */
static int has_part(const char *name, const char *w) {
    const size_t n = strlen(w);
    for (const char *p = name; *p;) {
        if (!strncmp(p, w, n)) return 1;
        while (*p && *p != '_' && *p != '.' && *p != '[' && *p != ']') p++;
        while (*p == '_' || *p == '.' || *p == '[' || *p == ']') p++;
    }
    return 0;
}

/* pieces of heart and Gold Skulltulas are collectibles, not the story's: no group takes them (their flags or a chest that
   gives one) */
static int collectible(const char *name) {
    static const char *const words[] = {"HeartPiece", "Heart_Piece", "PieceOfHeart", "Skulltula_Gold", "GoldSkulltula",
                                        "Token_Gold", "Sta_Gold"};
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
        if (strstr(name, words[i])) return 1;
    return 0;
}

/* a flag's group by its name: the first whose area or word it begins with; else one whose chapter it names (the last group
   of that chapter: SageOfWater_EscapeFromWaterTemple is the Water Temple's, not the Ice Cavern's); -1 none */
static int group_of(const char *name) {
    if (collectible(name) || transient(name)) return -1;
    if (!strncmp(name, "IsVisitLocation.", 16)) {   /* (an area's title card seen: its dungeon's group, or none) */
        for (int g = 0; g < NGROUPS; g++)
            for (int a = 0; a < 3 && GROUPS[g].areas[a]; a++)
                if (!strcmp(name + 16, GROUPS[g].areas[a])) return g;
        return -1;
    }
    for (int g = 0; g < NGROUPS; g++) {
        for (int a = 0; a < 3 && GROUPS[g].areas[a]; a++) {
            const char *area = GROUPS[g].areas[a];
            const size_t n = strlen(area);
            if (!strncmp(name, area, n) && (name[n] == '_' || name[n] == '.' || !name[n])) return g;
            char info[96];
            snprintf(info, sizeof info, "DungeonInfo.%s.", area);
            if (!strncmp(name, info, strlen(info))) return g;
        }
        for (int w = 0; w < 3 && GROUPS[g].words[w]; w++)
            if (has_part(name, GROUPS[g].words[w])) return g;
    }
    for (int g = NGROUPS - 1; g >= 0; g--)
        for (int k = 0; k < 2 && GROUPS[g].steps[k].chapter; k++) {
            const char *word = GROUPS[g].steps[k].chapter + 5;   /* (the chapter's name without Step_) */
            if (strstr(name, word)) return g;
            if (!strncmp(word, "SubEvent_", 9) && strstr(name, word + 9)) return g;   /* (GetSwordBigGoron_...: a side quest's) */
        }
    return -1;
}

/* BYML: a map file's chests (Obj_TBox... with a Drop__DropActor) into group g (a small reader of its own: the catalog's is
   for GameDataList) */
typedef struct { const uint8_t *d; size_t n; int be; size_t keys, strs; } Map;
static uint32_t mrd(const Map *b, size_t o, int bytes) {
    if (o > b->n || b->n - o < (size_t)bytes) return 0;
    uint32_t v = 0;
    for (int i = 0; i < bytes; i++) v |= (uint32_t)b->d[o + (b->be ? bytes - 1 - i : i)] << (8 * i);
    return v;
}
static const char *mstr(const Map *b, size_t table, uint32_t i) {
    if (!table || table >= b->n || b->d[table] != 0xc2 || i >= mrd(b, table + 1, 3)) return NULL;
    const size_t at = table + mrd(b, table + 4 + 4 * (size_t)i, 4);
    return at < b->n && memchr(b->d + at, 0, b->n - at) ? (const char *)b->d + at : NULL;
}
static int mget(const Map *b, size_t off, const char *key, size_t *word) {
    if (!off || off >= b->n || b->d[off] != 0xc1) return 0;
    const uint32_t count = mrd(b, off + 1, 3);
    for (uint32_t i = 0; i < count; i++) {
        const size_t e = off + 4 + 8 * (size_t)i;
        if (e + 8 > b->n) return 0;
        const char *k = mstr(b, b->keys, mrd(b, e, 3));
        if (k && !strcmp(k, key)) return *word = e + 4, b->d[e + 3];
    }
    return 0;
}
static void map_chests(int g, const char *where, const uint8_t *d, size_t n) {
    if (n < 16 || !((d[0] == 'Y' && d[1] == 'B') || (d[0] == 'B' && d[1] == 'Y'))) return;
    Map b = {d, n, d[0] == 'B', 0, 0};
    b.keys = mrd(&b, 4, 4), b.strs = mrd(&b, 8, 4);
    size_t w;
    if (mget(&b, mrd(&b, 12, 4), "Actors", &w) != 0xc0) return;
    const size_t list = mrd(&b, w, 4);
    if (list >= n || d[list] != 0xc0) return;
    const uint32_t count = mrd(&b, list + 1, 3);
    const size_t types = list + 4, words = types + ((count + 3u) & ~3u);
    Group *gr = &data.groups[g];
    for (uint32_t i = 0; i < count; i++) {
        if (types + i >= n || d[types + i] != 0xc1) continue;
        const size_t actor = mrd(&b, words + 4 * (size_t)i, 4);
        const char *gyaml = mget(&b, actor, "Gyaml", &w) == 0xa0 ? mstr(&b, b.strs, mrd(&b, w, 4)) : NULL;
        if (!gyaml || strncmp(gyaml, "Obj_TBox", 8)) continue;
        if (mget(&b, actor, "Hash", &w) != 0xd5) continue;
        const size_t at = mrd(&b, w, 4);
        const uint64_t id = b.be ? (uint64_t)mrd(&b, at, 4) << 32 | mrd(&b, at + 4, 4) : (uint64_t)mrd(&b, at + 4, 4) << 32 | mrd(&b, at, 4);
        const char *drop = NULL;
        size_t dyn;
        if (mget(&b, actor, "Dynamic", &dyn) == 0xc1) {
            const size_t dd = mrd(&b, dyn, 4);
            if (mget(&b, dd, "Drop__OverwriteDropActor", &w) == 0xa0 || mget(&b, dd, "Drop__DropActor", &w) == 0xa0)
                drop = mstr(&b, b.strs, mrd(&b, w, 4));
        }
        char name[64];
        snprintf(name, sizeof name, "IsTreasureBoxOpen.%llu", (unsigned long long)id);
        int f = progress_catalog_find(&data.cat, PROGRESS_BOOL, progress_hash(name, strlen(name)));
        if (f >= 0) progress_catalog_set_name(&data.cat, (uint32_t)f, name);
        else f = progress_catalog_find(&data.cat, PROGRESS_BOOL64, id);
        if (f < 0 || (data.owner && data.owner[f] >= 0) || (drop && collectible(drop))) continue;   /* (a chest in two maps: once) */
        Chest *c = realloc(gr->chests, (size_t)(gr->nchests + 1) * sizeof *c);
        if (!c) return;
        gr->chests = c;
        c += gr->nchests++;
        c->flag = (uint32_t)f;
        if (data.owner) data.owner[f] = (int8_t)g;
        snprintf(c->item, sizeof c->item, "%s", drop ? drop : "");
        snprintf(c->where, sizeof c->where, "%s", where);
        c->key = drop ? chest_key(drop) : NULL;
        c->matters = c->key || (drop && !strncmp(drop, "Item_Dungeon_", 13));
    }
}

/* each group's chapters: their flags, the step each ends at, the step an earlier group of the same chapter ends at */
static void group_steps(void) {
    for (int g = 0; g < NGROUPS; g++) {
        Group *gr = &data.groups[g];
        for (int k = 0; k < 2 && GROUPS[g].steps[k].chapter; k++) {
            const char *nm = GROUPS[g].steps[k].chapter;
            const int f = progress_catalog_find(&data.cat, PROGRESS_ENUM, progress_hash(nm, strlen(nm)));
            if (f < 0 || data.cat.flags[f].chapter < 0) {
                hos_log("progress: %s's chapter %s is not in this game's data", GROUPS[g].label, nm);
                continue;
            }
            const ProgressEnum *e = &data.cat.chapters[data.cat.flags[f].chapter];
            int to = (int)e->count - 1;   /* (Complete: the last) */
            if (GROUPS[g].steps[k].to) {
                const uint32_t want = progress_hash(GROUPS[g].steps[k].to, strlen(GROUPS[g].steps[k].to));
                for (uint32_t j = 0; j < e->count; j++)
                    if (data.cat.values[e->first + j].hash == want) to = (int)j;
            }
            int from = 0;   /* (NotReady, or where an earlier group of it ends) */
            for (int p = 0; p < g; p++)
                for (int q = 0; q < data.groups[p].nsteps; q++)
                    if (data.groups[p].flag[q] == f && data.groups[p].to[q] < to && data.groups[p].to[q] > from) from = data.groups[p].to[q];
            const int s = gr->nsteps++;
            gr->flag[s] = f, gr->to[s] = to, gr->from[s] = from;
            if (data.owner) data.owner[f] = (int8_t)g;
        }
    }
}

/* RSDB/Challenge's rows (a BYML array of dicts): each chapter's DependFlagName, <chapter>_IsCompleted_Exp, as a Depend
   (a row's __RowId is Work/Challenge/<chapter>.game__challenge__Challenge.gyml; its Enum is Step_<chapter>) */
/* the group whose maps' folder or shown words a name begins with (its rooms' state, a boss rush's records), -1 none */
static int shown_group(const char *name) {
    for (int g = 0; g < NGROUPS; g++)
        for (int k = 0; k < 6; k++) {
            const char *w = k < 3 ? GROUPS[g].areas[k] : GROUPS[g].shown[k - 3];
            if (!w) continue;
            const size_t n = strlen(w);
            if (!strncmp(name, w, n) && (name[n] == '_' || name[n] == '.' || !name[n])) return g;
        }
    return -1;
}

/* a map file's chests to the group of its folder (read_many) */
static void use_chests(const RomfsEntry *e, const uint8_t *d, size_t n) { map_chests(e->g, e->folder, d, n); }

static void challenge_depends(const uint8_t *d, size_t n) {
    if (n < 16 || !((d[0] == 'Y' && d[1] == 'B') || (d[0] == 'B' && d[1] == 'Y'))) return;
    Map b = {d, n, d[0] == 'B', 0, 0};
    b.keys = mrd(&b, 4, 4), b.strs = mrd(&b, 8, 4);
    const size_t list = mrd(&b, 12, 4);
    if (!list || list >= n || d[list] != 0xc0) return;
    const uint32_t count = mrd(&b, list + 1, 3);
    const size_t types = list + 4, words = types + ((count + 3u) & ~3u);
    static const char row[] = "Work/Challenge/", done[] = "_IsCompleted_Exp";
    for (uint32_t i = 0; i < count && data.ndepends < (int)(sizeof data.depends / sizeof data.depends[0]); i++) {
        if (types + i >= n || d[types + i] != 0xc1) continue;
        const size_t entry = mrd(&b, words + 4 * (size_t)i, 4);
        size_t w;
        const char *id = mget(&b, entry, "__RowId", &w) == 0xa0 ? mstr(&b, b.strs, mrd(&b, w, 4)) : NULL;
        const char *dep = mget(&b, entry, "DependFlagName", &w) == 0xa0 ? mstr(&b, b.strs, mrd(&b, w, 4)) : NULL;
        if (!id || !dep || strncmp(id, row, sizeof row - 1)) continue;
        const char *name = id + sizeof row - 1, *dot = strchr(name, '.');
        const size_t dl = strlen(dep);
        if (!dot || dl <= sizeof done - 1 || strcmp(dep + dl - (sizeof done - 1), done)) continue;
        char a[96], o[96];
        snprintf(a, sizeof a, "Step_%.*s", (int)(dot - name), name);
        snprintf(o, sizeof o, "Step_%.*s", (int)(dl - (sizeof done - 1)), dep);
        const int fa = progress_catalog_find(&data.cat, PROGRESS_ENUM, progress_hash(a, strlen(a)));
        const int fo = progress_catalog_find(&data.cat, PROGRESS_ENUM, progress_hash(o, strlen(o)));
        if (fa < 0 || fo < 0 || data.cat.flags[fa].chapter < 0 || data.cat.flags[fo].chapter < 0) continue;
        const ProgressEnum *e = &data.cat.chapters[data.cat.flags[fa].chapter];
        const uint32_t want = progress_hash("Ready", 5);
        int ready = -1;
        for (uint32_t j = 0; j < e->count; j++)
            if (data.cat.values[e->first + j].hash == want) ready = (int)j;
        if (ready > 0) data.depends[data.ndepends++] = (Depend){fa, fo, ready};
    }
}

/* ---- the quest log's words (an MSBT: its labels, LBL1, and texts, TXT2, UTF-8 or UTF-16; the tags left out) ---- */

static uint32_t rd_at(const uint8_t *d, size_t n, size_t o, int bytes, int be) {
    if (o > n || n - o < (size_t)bytes) return 0;
    uint32_t v = 0;
    for (int i = 0; i < bytes; i++) v |= (uint32_t)d[o + (be ? bytes - 1 - i : i)] << (8 * i);
    return v;
}

/* text i of TXT2 (at, size) as UTF-8 without its tags, malloc'd ("" when empty), NULL when it does not fit */
static char *msbt_text(const uint8_t *t, size_t tn, uint32_t i, int be, int utf8) {
    const uint32_t count = rd_at(t, tn, 0, 4, be);
    if (i >= count || 4 + 4 * (size_t)count > tn) return NULL;
    const size_t from = rd_at(t, tn, 4 + 4 * (size_t)i, 4, be), to = i + 1 < count ? rd_at(t, tn, 8 + 4 * (size_t)i, 4, be) : tn;
    if (from > to || to > tn) return NULL;
    char *out = malloc((to - from) * 2 + 1);   /* (a UTF-16 unit is at most 3 bytes of UTF-8 for its 2) */
    if (!out) return NULL;
    size_t o = 0, j = from;
    while (j < to) {
        uint32_t ch = utf8 ? t[j] : rd_at(t, tn, j, 2, be);
        if (ch == 0) break;
        if (ch == 0x0e) {   /* (a tag: group, type, size, its data) */
            const size_t size = rd_at(t, tn, j + (utf8 ? 5 : 6), 2, be);
            j += (utf8 ? 7 : 8) + size;
            continue;
        }
        if (ch == 0x0f) {   /* (a tag's end) */
            j += utf8 ? 5 : 6;
            continue;
        }
        if (utf8) {
            out[o++] = (char)(ch == '\n' ? ' ' : ch);
            j++;
            continue;
        }
        j += 2;
        if (ch >= 0xd800 && ch < 0xdc00 && j + 2 <= to) {   /* (a pair: one character past the first plane) */
            const uint32_t lo = rd_at(t, tn, j, 2, be);
            if (lo >= 0xdc00 && lo < 0xe000) ch = 0x10000 + ((ch - 0xd800) << 10) + (lo - 0xdc00), j += 2;
        }
        if (ch == '\n') ch = ' ';
        if (ch < 0x80) out[o++] = (char)ch;
        else if (ch < 0x800) out[o++] = (char)(0xc0 | ch >> 6), out[o++] = (char)(0x80 | (ch & 63));
        else if (ch < 0x10000) out[o++] = (char)(0xe0 | ch >> 12), out[o++] = (char)(0x80 | (ch >> 6 & 63)), out[o++] = (char)(0x80 | (ch & 63));
        else out[o++] = (char)(0xf0 | ch >> 18), out[o++] = (char)(0x80 | (ch >> 12 & 63)), out[o++] = (char)(0x80 | (ch >> 6 & 63)),
             out[o++] = (char)(0x80 | (ch & 63));
    }
    out[o] = 0;
    return out;
}

/* one chapter's file into its ChapterText: each label's text by the chapter's value of that name */
static void chapter_text(ChapterText *ct, const ProgressEnum *e, const uint8_t *b, size_t n) {
    if (n < 0x20 || memcmp(b, "MsgStdBn", 8)) return;
    const int be = b[8] == 0xfe && b[9] == 0xff, utf8 = b[0x0c] == 0;
    const uint32_t sections = rd_at(b, n, 0x0e, 2, be);
    const uint8_t *lbl = NULL, *txt = NULL;
    size_t lbl_n = 0, txt_n = 0, o = 0x20;
    for (uint32_t s = 0; s < sections && o + 16 <= n; s++) {
        const size_t size = rd_at(b, n, o + 4, 4, be);
        if (size > n - o - 16) break;
        if (!memcmp(b + o, "LBL1", 4)) lbl = b + o + 16, lbl_n = size;
        if (!memcmp(b + o, "TXT2", 4)) txt = b + o + 16, txt_n = size;
        o = (o + 16 + size + 15) & ~(size_t)15;
    }
    if (!lbl || !txt) return;
    const uint32_t slots = rd_at(lbl, lbl_n, 0, 4, be);
    for (uint32_t i = 0; i < slots && 4 + 8 * (size_t)(i + 1) <= lbl_n; i++) {
        const uint32_t labels = rd_at(lbl, lbl_n, 4 + 8 * (size_t)i, 4, be);
        size_t p = rd_at(lbl, lbl_n, 8 + 8 * (size_t)i, 4, be);
        for (uint32_t k = 0; k < labels && p < lbl_n; k++) {
            const size_t len = lbl[p];
            if (p + 1 + len + 4 > lbl_n) break;
            char label[80];
            if (len >= sizeof label) { p += 1 + len + 4; continue; }
            memcpy(label, lbl + p + 1, len), label[len] = 0;
            const uint32_t index = rd_at(lbl, lbl_n, p + 1 + len, 4, be);
            p += 1 + len + 4;
            char **slot = NULL;
            if (!strcmp(label, "Name")) slot = &ct->title;
            const size_t ll = strlen(label);
            const int next = ll > 11 && !strcmp(label + ll - 11, "_NextAction");
            if (next) label[ll - 11] = 0;
            const uint32_t h = progress_hash(label, strlen(label));
            for (uint32_t j = 0; !slot && j < e->count; j++)
                if (data.cat.values[e->first + j].hash == h) slot = next ? &ct->next[j] : &ct->summary[j];
            if (!slot || *slot) continue;
            *slot = msbt_text(txt, txt_n, index, be, utf8);
        }
    }
}

extern char hos_texts_mals[128];   /* (host/texts.c: the game's text archive, the player's language) */

/* every chapter's words from the game's text archive (the one it loaded; else US English) */
static void chapter_texts(void) {
    char path[1024];
    WIN32_FIND_DATAA fd;
    if (hos_texts_mals[0]) snprintf(path, sizeof path, "%s/Mals/%s", hos_romfs_dir, hos_texts_mals);
    else {
        snprintf(path, sizeof path, "%s/Mals/USen.Product.*.sarc.zs", hos_romfs_dir);
        HANDLE h = FindFirstFileA(path, &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        snprintf(path, sizeof path, "%s/Mals/%s", hos_romfs_dir, fd.cFileName);
        FindClose(h);
    }
    size_t n = 0;
    uint8_t *arc = romfs_file(path, &n);
    data.texts = arc ? calloc(data.cat.nchapters ? data.cat.nchapters : 1, sizeof *data.texts) : NULL;
    int found = 0;
    for (uint32_t c = 0; data.texts && c < data.cat.nchapters; c++) {
        const ProgressEnum *e = &data.cat.chapters[c];
        const char *name = progress_flag_name(&data.cat, &data.cat.flags[e->flag]);
        if (!name || strncmp(name, "Step_", 5)) continue;
        char file[160];
        snprintf(file, sizeof file, "ChallengeMsg/Info_%s.msbt", name + 5);
        size_t s, t;
        if (!heart_sarc_find(arc, n, file, &s, &t)) continue;
        ChapterText *ct = &data.texts[c];
        ct->summary = calloc(e->count, sizeof *ct->summary);
        ct->next = calloc(e->count, sizeof *ct->next);
        if (!ct->summary || !ct->next) continue;
        chapter_text(ct, e, arc + s, t - s);
        found++;
    }
    free(arc);
    hos_log("progress: the quest log's words for %d chapters (%s)", found, path);
}

static DWORD WINAPI reader(void *arg) {
    (void)arg;
    const unsigned long long t0 = GetTickCount64();
    char path[1024];
    size_t n = 0, pack_n = 0;
    snprintf(path, sizeof path, "%s/Pack/ZsDic.pack.zs", hos_romfs_dir);
    uint8_t *file = read_all(path, &n), *pack = file ? unzstd(file, n, NULL, &pack_n) : NULL;
    free(file);
    size_t s, e;
    if (pack && heart_sarc_find(pack, pack_n, "zs.zsdic", &s, &e)) dict_zs = ZSTD_createDDict(pack + s, e - s);
    if (pack && heart_sarc_find(pack, pack_n, "pack.zsdic", &s, &e)) dict_pack = ZSTD_createDDict(pack + s, e - s);
    if (pack && heart_sarc_find(pack, pack_n, "bcett.byml.zsdic", &s, &e)) dict_bcett = ZSTD_createDDict(pack + s, e - s);
    free(pack);
    /* GameDataList.<build>.byml.zs: the one there is */
    char list[1024] = "";
    snprintf(path, sizeof path, "%s/GameData/GameDataList.*.byml.zs", hos_romfs_dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(path, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        snprintf(list, sizeof list, "%s/GameData/%s", hos_romfs_dir, fd.cFileName);
        FindClose(h);
    }
    uint8_t *gdl = list[0] && dict_zs ? romfs_file(list, &n) : NULL;
    const int ok = gdl && progress_catalog_read(&data.cat, gdl, n);
    free(gdl);
    if (!ok) {
        hos_log("progress: the game's list of flags was not read (%s)", list[0] ? list : "no GameData/GameDataList");
        __atomic_store_n(&state, -1, __ATOMIC_RELEASE);
        return 0;
    }
    const unsigned long long t_list = GetTickCount64();
    RomfsList files = {0};
    snprintf(path, sizeof path, "%s/Event/EventFlow", hos_romfs_dir);
    list_folder(&files, path, 0);
    snprintf(path, sizeof path, "%s/Logic", hos_romfs_dir);
    list_folder(&files, path, 0);
    read_many(&files, use_names);
    const int named_files = files.n;
    list_free(&files);
    const unsigned long long t_names = GetTickCount64();
    /* the areas' title cards seen: IsVisitLocation.<location> for each row of RSDB/Location (its rows' names in the file:
       Work/Location/<location>.game__location__Location.gyml) */
    snprintf(path, sizeof path, "%s/RSDB/Location.*.rstbl.byml.zs", hos_romfs_dir);
    h = FindFirstFileA(path, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        snprintf(path, sizeof path, "%s/RSDB/%s", hos_romfs_dir, fd.cFileName);
        FindClose(h);
        uint8_t *rows = romfs_file(path, &n);
        static const char row[] = "Work/Location/";
        int visits = 0;
        for (size_t i = 0; rows && i + sizeof row < n; i++) {
            if (memcmp(rows + i, row, sizeof row - 1)) continue;
            const char *at = (const char *)rows + i + sizeof row - 1, *dot = memchr(at, '.', n - (i + sizeof row - 1));
            if (!dot || dot - at <= 0 || dot - at > 60) continue;
            char name[96];
            snprintf(name, sizeof name, "IsVisitLocation.%.*s", (int)(dot - at), at);
            const int f = progress_catalog_find(&data.cat, PROGRESS_BOOL, progress_hash(name, strlen(name)));
            if (f >= 0) visits += progress_catalog_set_name(&data.cat, (uint32_t)f, name);
        }
        free(rows);
        hos_log("progress: %d areas' title cards (IsVisitLocation)", visits);
    }
    data.owner = malloc(data.cat.nflags);
    if (data.owner) memset(data.owner, -1, data.cat.nflags);
    group_steps();
    {   /* the Three Spiritual Stones' steps (stones_step) */
        int *const at[] = {&data.step02, &data.step21, &data.srep211, &data.step22, &data.step03};
        static const char *const names[] = {"Step02", "Step2_1", "Srep2_1_1", "Step2_2", "Step03"};
        data.door = progress_catalog_find(&data.cat, PROGRESS_ENUM, progress_hash("Step_DoorOfTime", 15));
        data.fire = progress_catalog_find(&data.cat, PROGRESS_ENUM, progress_hash("Step_Get_StoneOfFire", 20));
        data.water = progress_catalog_find(&data.cat, PROGRESS_ENUM, progress_hash("Step_Get_StoneOfWater", 21));
        for (int k = 0; k < 5; k++) *at[k] = -1;
        if (data.door >= 0 && data.cat.flags[data.door].chapter < 0) data.door = -1;
        if (data.fire >= 0 && data.cat.flags[data.fire].chapter < 0) data.fire = -1;
        if (data.water >= 0 && data.cat.flags[data.water].chapter < 0) data.water = -1;
        for (int k = 0; data.door >= 0 && k < 5; k++) {
            const ProgressEnum *e = &data.cat.chapters[data.cat.flags[data.door].chapter];
            const uint32_t h = progress_hash(names[k], strlen(names[k]));
            for (uint32_t j = 0; j < e->count; j++)
                if (data.cat.values[e->first + j].hash == h) *at[k] = (int)j;
        }
    }
    chapter_texts();
    /* the chapters that wait for another (RSDB/Challenge): a group done moves them on to Ready, as the game does */
    snprintf(path, sizeof path, "%s/RSDB/Challenge.*.rstbl.byml.zs", hos_romfs_dir);
    h = FindFirstFileA(path, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        snprintf(path, sizeof path, "%s/RSDB/%s", hos_romfs_dir, fd.cFileName);
        FindClose(h);
        uint8_t *rows = romfs_file(path, &n);
        if (rows) challenge_depends(rows, n);
        free(rows);
    }
    hos_log("progress: %d chapters wait for another (RSDB/Challenge)", data.ndepends);
    /* each group's kept Bools, by name */
    for (uint32_t f = 0; f < data.cat.nflags; f++) {
        const ProgressFlag *pf = &data.cat.flags[f];
        if (pf->kind != PROGRESS_BOOL || !pf->kept || !pf->name) continue;
        const int g = group_of(progress_flag_name(&data.cat, pf));
        if (g < 0) continue;
        Group *gr = &data.groups[g];
        uint32_t *l = realloc(gr->flags, (size_t)(gr->nflags + 1) * sizeof *l);
        if (!l) continue;
        gr->flags = l;
        l[gr->nflags++] = f;
        if (data.owner) data.owner[f] = (int8_t)g;
    }
    /* every map's chests: a group's when the folder is one of its areas, else the overworld's */
    char pattern[1024];
    snprintf(pattern, sizeof pattern, "%s/Banc/*", hos_romfs_dir);
    HANDLE fh = dict_bcett ? FindFirstFileA(pattern, &fd) : INVALID_HANDLE_VALUE;
    if (fh != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == '.' || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            char folder[260];
            snprintf(folder, sizeof folder, "%s", fd.cFileName);
            int g = NGROUPS;
            for (int k = 0; k < NGROUPS && g == NGROUPS; k++)
                for (int a = 0; a < 3 && GROUPS[k].areas[a]; a++)
                    if (!strcmp(GROUPS[k].areas[a], folder)) g = k;
            WIN32_FIND_DATAA md;
            snprintf(path, sizeof path, "%s/Banc/%s/*.bcett.byml.zs", hos_romfs_dir, folder);
            HANDLE mh = FindFirstFileA(path, &md);
            if (mh == INVALID_HANDLE_VALUE) continue;
            do {
                snprintf(path, sizeof path, "%s/Banc/%s/%s", hos_romfs_dir, folder, md.cFileName);
                list_add(&files, path, folder, g);
            } while (FindNextFileA(mh, &md));
            FindClose(mh);
        } while (FindNextFileA(fh, &fd));
        FindClose(fh);
        read_many(&files, use_chests);
        list_free(&files);
    }
    /* an overworld chest that gives a group's reward opens with it (the first that names it) */
    const Group *world = &data.groups[NGROUPS];
    for (int i = 0; i < world->nchests; i++) {
        const Chest *ch = &world->chests[i];
        for (int g = 0; ch->key && g < NGROUPS; g++) {
            int named = 0;
            for (int r = 0; r < 6 && GROUPS[g].rewards[r] && !named; r++) named = !strcmp(GROUPS[g].rewards[r], ch->key);
            if (!named) continue;
            Group *gr = &data.groups[g];
            uint32_t *l = realloc(gr->opens, (size_t)(gr->nopens + 1) * sizeof *l);
            if (l) gr->opens = l, l[gr->nopens++] = ch->flag;
            break;
        }
    }
    /* the rest of each group's named flags (no switch sets them: a talk's stay in the lists) */
    int shown = 0;
    for (uint32_t f = 0; data.owner && f < data.cat.nflags; f++) {
        const ProgressFlag *pf = &data.cat.flags[f];
        if (!pf->name || pf->kind == PROGRESS_BOOL64 || data.owner[f] >= 0) continue;
        const char *name = progress_flag_name(&data.cat, pf);
        if (!strncmp(name, "HaveTalked", 10) || !strncmp(name, "IsVisitLocation.", 16)) continue;
        const int g = shown_group(name);
        if (g < 0) continue;
        Group *gr = &data.groups[g];
        uint32_t *l = realloc(gr->shown, (size_t)(gr->nshown + 1) * sizeof *l);
        if (!l) continue;
        gr->shown = l, l[gr->nshown++] = f, data.owner[f] = (int8_t)g, shown++;
    }
    hos_log("progress: %d flags shown with their groups, left as they are (rooms, fights, records)", shown);
    const unsigned long long t_chests = GetTickCount64();
    int chests = 0;
    for (int g = 0; g <= NGROUPS; g++) chests += data.groups[g].nchests;
    AcquireSRWLockExclusive(&lock);
    values = calloc(data.cat.nflags, sizeof *values);
    known = calloc(data.cat.nflags, 1);
    touched = calloc(data.cat.nflags, 1);
    before = calloc(data.cat.nflags, sizeof *before);
    ReleaseSRWLockExclusive(&lock);
    hos_log("progress: %u flags of a slot's save, %u named; %d groups; %d chests, %d of them the overworld's",
            data.cat.nflags, data.cat.named, NGROUPS, chests, world->nchests);
    hos_log("progress: read in %llu ms (the list %llu, the names %llu from %d files, the title cards, groups and chests %llu, the "
            "rest %llu; %d readers)",
            GetTickCount64() - t0, t_list - t0, t_names - t_list, named_files, t_chests - t_names, GetTickCount64() - t_chests,
            READERS);
    __atomic_store_n(&state, values && known && touched && before && data.owner ? 2 : -1, __ATOMIC_RELEASE);
    return 0;
}

/* ---- the page's side ---- */

int hos_progress_state(void) { return __atomic_load_n(&state, __ATOMIC_ACQUIRE); }

void hos_progress_open(void) {
    __atomic_store_n(&drawn_at, (unsigned long long)GetTickCount64(), __ATOMIC_RELAXED);
    hos_progress_read();
}

void hos_progress_read(void) {
    int none = 0;
    if (hos_romfs_dir && __atomic_compare_exchange_n(&state, &none, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        HANDLE t = CreateThread(NULL, 0, reader, NULL, 0, NULL);
        if (t) CloseHandle(t);
        else __atomic_store_n(&state, -1, __ATOMIC_RELEASE);
    }
}

const ProgressCatalog *hos_progress_catalog(void) { return hos_progress_state() == 2 ? &data.cat : NULL; }

int hos_progress_value(uint32_t flag, int32_t *value) {
    if (hos_progress_state() != 2 || flag >= data.cat.nflags) return 0;
    AcquireSRWLockShared(&lock);
    const int k = known[flag];
    if (k) *value = values[flag];
    ReleaseSRWLockShared(&lock);
    return k;
}

static int queue(const Change *ch) {   /* (the lock held) */
    if (nchanges == changes_cap) {
        if (changes_done) {   /* (the done ones dropped first) */
            memmove(changes, changes + changes_done, (nchanges - changes_done) * sizeof *changes);
            nchanges -= changes_done, changes_done = 0;
        }
        if (nchanges == changes_cap) {
            const size_t cap = changes_cap ? changes_cap * 2 : 256;
            if (cap > 1u << 18) return 0;
            Change *c = realloc(changes, cap * sizeof *c);
            if (!c) return 0;
            changes = c, changes_cap = cap;
        }
    }
    changes[nchanges++] = *ch;
    return 1;
}

/* a flag's value before its first change, for a put back (the lock held; a value not read yet cannot be put back) */
static void snapshot(uint32_t f) {
    if (touched[f] || !known[f]) return;
    touched[f] = 1, before[f] = values[f], ntouched++;
    __atomic_store_n(&pending_count, ntouched + (int)nitem_undo, __ATOMIC_RELAXED);
}

int hos_progress_pending(void) { return __atomic_load_n(&pending_count, __ATOMIC_RELAXED); }

static void snapshot_drop(void) {   /* (the lock held) */
    if (touched) memset(touched, 0, data.cat.nflags);
    ntouched = 0, nitem_undo = 0;
    __atomic_store_n(&pending_count, 0, __ATOMIC_RELAXED);
}

void hos_progress_keep(void) {
    if (hos_progress_state() != 2) return;
    AcquireSRWLockExclusive(&lock);
    snapshot_drop();
    snprintf(status, sizeof status, "Kept: a save keeps them for good, as it keeps the game's own changes");
    version++;
    ReleaseSRWLockExclusive(&lock);
}

int hos_progress_put_back(void) {
    if (hos_progress_state() != 2) return 0;
    AcquireSRWLockExclusive(&lock);
    int n = 0;
    for (size_t i = nitem_undo; i-- > 0;)   /* (the items first, newest first) */
        n += queue(&(Change){2, 0, item_undo[i].had, item_undo[i].item});
    for (uint32_t f = 0; f < data.cat.nflags; f++) {
        if (!touched[f]) continue;
        n += queue(&(Change){0, f, before[f], NULL});
        values[f] = before[f];
    }
    snapshot_drop();
    snprintf(status, sizeof status, "Put back as it was: %d changes undone", n);
    version++;
    ReleaseSRWLockExclusive(&lock);
    return n;
}

int hos_progress_set(uint32_t flag, int32_t value) {
    if (hos_progress_state() != 2 || flag >= data.cat.nflags) return 0;
    AcquireSRWLockExclusive(&lock);
    snapshot(flag);
    const int ok = queue(&(Change){0, flag, value, NULL});
    if (ok) values[flag] = value, known[flag] = 1;   /* (shown at once; the next read says what the game took) */
    ReleaseSRWLockExclusive(&lock);
    return ok;
}

int hos_progress_item(const char *name, int have) {
    if (hos_progress_state() != 2 || !name) return 0;
    AcquireSRWLockExclusive(&lock);
    const int ok = queue(&(Change){1, 0, have ? 1 : 0, name});
    ReleaseSRWLockExclusive(&lock);
    return ok;
}

const char *hos_progress_status(void) { return status; }
unsigned hos_progress_version(void) { return __atomic_load_n(&version, __ATOMIC_RELAXED); }

int hos_progress_groups(void) { return hos_progress_state() == 2 ? NGROUPS : 0; }
const char *hos_progress_group_label(int g) { return g >= 0 && g < NGROUPS ? GROUPS[g].label : "Overworld chests"; }
int hos_progress_group_side(int g) { return g >= 0 && g < NGROUPS ? GROUPS[g].side : 1; }
static const Group *grp(int g) { return hos_progress_state() == 2 && g >= 0 && g <= NGROUPS ? &data.groups[g] : NULL; }
int hos_progress_group_chapters(int g) { return grp(g) ? grp(g)->nsteps : 0; }
uint32_t hos_progress_group_chapter(int g, int i) { return (uint32_t)data.groups[g].flag[i]; }
int hos_progress_group_chests(int g) { return grp(g) ? grp(g)->nchests : 0; }
uint32_t hos_progress_group_chest(int g, int i, const char **item, const char **where, int *matters) {
    const Chest *c = &data.groups[g].chests[i];
    *item = c->item, *where = c->where, *matters = c->matters;
    return c->flag;
}
int hos_progress_group_rewards(int g) {
    int n = 0;
    while (g >= 0 && g < NGROUPS && n < 6 && GROUPS[g].rewards[n]) n++;
    return n;
}
const char *hos_progress_group_reward(int g, int i) { return GROUPS[g].rewards[i]; }
int hos_progress_group_flags(int g) { return grp(g) ? grp(g)->nflags : 0; }
uint32_t hos_progress_group_flag(int g, int i) { return data.groups[g].flags[i]; }
int hos_progress_group_shown(int g) { return grp(g) ? grp(g)->nshown : 0; }
uint32_t hos_progress_group_shown_flag(int g, int i) { return data.groups[g].shown[i]; }
int hos_progress_flag_group(uint32_t flag) { return hos_progress_state() == 2 && flag < data.cat.nflags ? data.owner[flag] : -1; }

/* an Enum flag's value as its index among its values (the lock held): -1 not known */
static int step_of(int f) {
    if (f < 0 || !known[f]) return -1;
    const ProgressEnum *e = &data.cat.chapters[data.cat.flags[f].chapter];
    for (uint32_t j = 0; j < e->count; j++)
        if ((uint32_t)values[f] == data.cat.values[e->first + j].hash) return (int)j;
    return -1;
}

/* where a chapter not done rests (the lock held): from, or its Ready when it is NotReady's and the chapter it waits for is
   complete (the game has moved it on) */
static int chapter_complete(int f) { return f >= 0 && step_of(f) == (int)data.cat.chapters[data.cat.flags[f].chapter].count - 1; }

/* the Three Spiritual Stones' step between Step02 and Step03 as the stones had say (s: its step now), -1 when outside them */
static int stones_step(int s) {
    if (data.door < 0 || data.step02 < 0 || data.step03 < 0 || s < data.step02 || s > data.step03) return -1;
    const int fire = chapter_complete(data.fire), water = chapter_complete(data.water);
    if (fire && water) return data.step03;
    if (fire) return s == data.srep211 && data.srep211 >= 0 ? s : data.step21 >= 0 ? data.step21 : s;
    if (water) return data.step22 >= 0 ? data.step22 : s;
    return data.step02;
}

static int rest_step(int f, int from) {
    if (f == data.door && stones_step(from) >= 0) return stones_step(from);
    for (int i = 0; from == 0 && i < data.ndepends; i++) {
        const Depend *dp = &data.depends[i];
        if (dp->flag == f && step_of(dp->on) == (int)data.cat.chapters[data.cat.flags[dp->on].chapter].count - 1) return dp->ready;
    }
    return from;
}

/* a chapter's words (which 0: its title, the step ignored; 1: what has happened at step; 2: what to do next), "" none */
const char *hos_progress_step_text(uint32_t flag, int step, int which) {
    if (hos_progress_state() != 2 || !data.texts || flag >= data.cat.nflags || data.cat.flags[flag].chapter < 0) return "";
    const ChapterText *ct = &data.texts[data.cat.flags[flag].chapter];
    const ProgressEnum *e = &data.cat.chapters[data.cat.flags[flag].chapter];
    const char *t = which == 0 ? ct->title : step < 0 || (uint32_t)step >= e->count || !ct->summary ? NULL
                  : which == 1 ? ct->summary[step] : ct->next[step];
    return t ? t : "";
}

int hos_progress_group_state(int g) {
    if (hos_progress_state() != 2 || g < 0 || g >= NGROUPS) return -1;
    const Group *gr = &data.groups[g];
    int done = 1, none = 1, any = 0;
    AcquireSRWLockShared(&lock);
    for (int k = 0; k < gr->nsteps; k++) {
        const int s = step_of(gr->flag[k]);
        if (s < 0) continue;
        any = 1, done &= s >= gr->to[k], none &= s <= rest_step(gr->flag[k], gr->from[k]);
    }
    for (int i = 0; i < gr->nflags; i++) {
        const uint32_t f = gr->flags[i];
        if (!known[f]) continue;
        any = 1, done &= values[f] != 0, none &= values[f] == 0;
    }
    for (int i = 0; i < gr->nchests; i++) {
        const uint32_t f = gr->chests[i].flag;
        if (!gr->chests[i].matters || !known[f]) continue;
        any = 1, done &= values[f] != 0, none &= values[f] == 0;
    }
    ReleaseSRWLockShared(&lock);
    return !any ? -1 : done ? PROGRESS_GROUP_DONE : none ? PROGRESS_GROUP_NONE : PROGRESS_GROUP_PART;
}

int hos_progress_group_set(int g, int done) {
    if (hos_progress_state() != 2 || g < 0 || g >= NGROUPS) return 0;
    AcquireSRWLockExclusive(&lock);
    const int ok = nasks < (int)(sizeof asks / sizeof asks[0]);
    if (ok) asks[nasks++] = g * 2 + (done ? 1 : 0);
    ReleaseSRWLockExclusive(&lock);
    return ok;
}

/* ---- the game's thread ---- */

static uint64_t u64(Ctx *c, uint64_t a) { return a >= 0x100000 && hos_guest_range(a, 8) ? recomp_load64(c, a) : 0; }
static uint32_t u32(Ctx *c, uint64_t a) { return a >= 0x100000 && hos_guest_range(a, 4) ? recomp_load32(c, a) : 0; }

/* every flag's value from the game's containers into values (the lock held) */
static void read_values(Ctx *c, uint64_t mgr) {
    for (int k = 0; k < PROGRESS_BOOL64; k++) {
        const uint64_t box = mgr + BOX[k].at, entries = u64(c, box + 16), table = u64(c, box + 24);
        const uint32_t count = u32(c, box + 8), size = u32(c, box + 36);
        if (!entries || !table || !size || size > (1u << 22) || count > size) continue;
        const uint32_t *t = hos_guest_range(table, (uint64_t)size * 8);
        const uint8_t *e = hos_guest_range(entries, (uint64_t)count * BOX[k].stride);
        if (!t || !e) continue;
        for (uint32_t s = 0; s < size; s++) {
            const uint32_t hash = t[2 * s], index = t[2 * s + 1];
            if (!hash || index >= count) continue;
            const int f = progress_catalog_find(&data.cat, k, hash);
            if (f < 0) continue;
            const uint8_t *v = e + (size_t)index * BOX[k].stride + BOX[k].value;
            int32_t x;
            if (k == PROGRESS_BOOL) x = *v & 1;
            else memcpy(&x, v, 4);
            if (!known[f] || values[f] != x) version++;
            values[f] = x, known[f] = 1;
        }
    }
    const uint32_t count = u32(c, mgr + BOOL64_AT);
    const uint64_t entries = u64(c, mgr + BOOL64_AT + 8);
    const uint8_t *e = count && count <= (1u << 20) && entries ? hos_guest_range(entries, (uint64_t)count * 16) : NULL;
    for (uint32_t i = 0; e && i < count; i++) {
        uint64_t id;
        memcpy(&id, e + (size_t)i * 16, 8);
        const int f = progress_catalog_find(&data.cat, PROGRESS_BOOL64, id);
        if (f < 0) continue;
        const int32_t x = e[(size_t)i * 16 + 12] != 0;
        if (!known[f] || values[f] != x) version++;
        values[f] = x, known[f] = 1;
    }
}

/* a flag's change queued, its value taken as made (a next change plans from it; the next read says what the game took) */
static int want(uint32_t f, int32_t v) {
    if (known[f] && values[f] == v) return 0;
    snapshot(f);
    if (!queue(&(Change){0, f, v, NULL})) return 0;
    values[f] = v, known[f] = 1;
    return 1;
}

/* a group done or not (the lock held): its chapters to the step it ends at (not back from a later one) or back to the step
   before it (not on from an earlier one); its kept flags, the chests that matter and its rewards' overworld chests set
   or cleared; the key items its chests give and its rewards given or taken */
static void plan_group(int g, int done) {
    const Group *gr = &data.groups[g];
    int flags = 0, items = 0;
    for (int k = 0; k < gr->nsteps; k++) {
        const int f = gr->flag[k], s = step_of(f);
        int target = done ? (s > gr->to[k] ? s : gr->to[k]) : (s >= 0 && s < gr->from[k] ? s : gr->from[k]);
        const ProgressEnum *e = &data.cat.chapters[data.cat.flags[f].chapter];
        if (!done) target = rest_step(f, target);
        flags += want((uint32_t)f, (int32_t)data.cat.values[e->first + target].hash);
        /* the chapters that wait for this one: on to Ready when it is complete, back to NotReady from Ready when not (as
           the game's own end of a chapter does; one further on is left as it is) */
        const int complete = target == (int)e->count - 1;
        for (int i = 0; i < data.ndepends; i++) {
            const Depend *dp = &data.depends[i];
            if (dp->on != f) continue;
            const int ds = step_of(dp->flag);
            const ProgressEnum *de = &data.cat.chapters[data.cat.flags[dp->flag].chapter];
            if (complete && ds == 0) flags += want((uint32_t)dp->flag, (int32_t)data.cat.values[de->first + dp->ready].hash);
            else if (!complete && ds == dp->ready) flags += want((uint32_t)dp->flag, (int32_t)data.cat.values[de->first].hash);
        }
    }
    for (int i = 0; i < gr->nflags; i++) flags += want(gr->flags[i], done);
    for (int i = 0; i < gr->nchests; i++) {   /* (the chests that matter to the story; rupees and ammo left) */
        const Chest *ch = &gr->chests[i];
        if (!ch->matters) continue;
        flags += want(ch->flag, done);
        if (ch->key) queue(&(Change){1, 0, done, ch->key}), items++;
    }
    for (int i = 0; i < gr->nopens; i++) flags += want(gr->opens[i], done);   /* (its rewards' chests) */
    for (int r = 0; r < 6 && GROUPS[g].rewards[r]; r++) queue(&(Change){1, 0, done, GROUPS[g].rewards[r]}), items++;
    snprintf(status, sizeof status, "%s %s: %d flags and %d items to change (the world follows after a map change)",
             GROUPS[g].label, done ? "done" : "undone", flags, items);
    /* the Three Spiritual Stones after the stones' chapters changed (the game's: a stone's end moves it on) */
    const int ds = data.door >= 0 ? step_of(data.door) : -1, dt = stones_step(ds);
    if (dt >= 0 && dt != ds) {
        const ProgressEnum *e = &data.cat.chapters[data.cat.flags[data.door].chapter];
        flags += want((uint32_t)data.door, (int32_t)data.cat.values[e->first + dt].hash);
    }
    hos_log("progress: %s %s: %d flags, %d items", GROUPS[g].label, done ? "done" : "undone", flags, items);
}

/* one change made on the game's thread */
static void apply(Ctx *c, uint64_t mgr, const Change *ch) {
    if (ch->op) {
        if (hos_oot_item_set(c, ch->item, ch->value) == 1 && ch->op == 1) {   /* (changed: what a put back undoes) */
            AcquireSRWLockExclusive(&lock);
            if (nitem_undo == item_undo_cap) {
                const size_t cap = item_undo_cap ? item_undo_cap * 2 : 64;
                ItemUndo *u = realloc(item_undo, cap * sizeof *u);
                if (u) item_undo = u, item_undo_cap = cap;
            }
            if (nitem_undo < item_undo_cap) item_undo[nitem_undo++] = (ItemUndo){ch->item, !ch->value};
            __atomic_store_n(&pending_count, ntouched + (int)nitem_undo, __ATOMIC_RELAXED);
            version++;
            ReleaseSRWLockExclusive(&lock);
        }
        return;
    }
    const ProgressFlag *f = &data.cat.flags[ch->flag];
    if (f->kind == PROGRESS_BOOL64) {   /* (in place: the entry of its id in the sorted array) */
        const uint32_t count = u32(c, mgr + BOOL64_AT);
        const uint64_t entries = u64(c, mgr + BOOL64_AT + 8);
        uint8_t *e = count && count <= (1u << 20) && entries ? hos_guest_range(entries, (uint64_t)count * 16) : NULL;
        for (uint32_t i = 0; e && i < count; i++) {
            uint64_t id;
            memcpy(&id, e + (size_t)i * 16, 8);
            if (id == f->key) {
                e[(size_t)i * 16 + 12] = ch->value ? 1 : 0;
                break;
            }
        }
        return;
    }
    A64Fn set = a64_lookup(f->kind == PROGRESS_BOOL ? SET_BOOL : f->kind == PROGRESS_INT ? SET_INT : SET_ENUM);
    if (!set) return;
    const Ctx saved = *c;
    c->x[0] = mgr, c->x[1] = f->kind == PROGRESS_BOOL ? (ch->value ? 1u : 0u) : (uint32_t)ch->value, c->x[2] = (uint32_t)f->key;
    set(c);
    *c = saved;
}

void hos_oot_progress_frame(Ctx *c, int64_t now) {
    if (hos_progress_state() != 2) return;
    static int64_t next;
    const uint64_t holder = u64(c, GAMEDATA_SLOT), mgr = holder ? u64(c, holder) : 0;
    if (!mgr) return;
    AcquireSRWLockExclusive(&lock);
    const int open = (unsigned long long)GetTickCount64() - __atomic_load_n(&drawn_at, __ATOMIC_RELAXED) < 500;
    if ((open && now >= next) || nasks) {
        read_values(c, mgr);
        next = now + 250000000LL;
    }
    for (int i = 0; i < nasks; i++) plan_group(asks[i] / 2, asks[i] & 1);
    if (nasks) version++;
    nasks = 0;
    Change batch[48];   /* (a few dozen flags a frame, the game's queues take a frame's worth; 4 items: each is an event) */
    size_t n = 0, items = 0;
    while (changes_done < nchanges && n < sizeof batch / sizeof batch[0] && items < 4) {
        items += changes[changes_done].op != 0;
        batch[n++] = changes[changes_done++];
    }
    if (changes_done == nchanges) nchanges = changes_done = 0;
    ReleaseSRWLockExclusive(&lock);
    for (size_t i = 0; i < n; i++) apply(c, mgr, &batch[i]);
}
