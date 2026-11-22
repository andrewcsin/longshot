/* (longshot) The Progress page's game side (host/oot_progress.h): the game's saved flags read from the player's own
   RomFS, their values read and set on the game's thread, and the story slider's milestones.

   Threads: the page's first open starts a reader thread (the RomFS: GameDataList, the names in Event/EventFlow and
   Logic, each milestone's maps for its chests), which publishes the catalog once. The menu's thread asks values and
   queues changes; the game's thread (host/hos_main.c's debug tools, each frame: hos_oot_progress_frame) reads the values
   while the page is open and makes the changes through the game's own setters, a few dozen a frame:

       Bool   GameDataMgr_SetBool  f_806a2b20 (mgr, value, hash): queues the live value and the save's copy
       Int    the Int setter       f_80183b70 (mgr, value, hash): the same queue's form, for the Int table (mgr+0xe0)
       Enum   the Enum setter      f_80400980 (mgr, value's hash, hash): the same, the Enum table (mgr+0x260)
       Bool64bitKey               its entry's byte written in place (mgr+0xc58: a sorted array of {id, ..., value at +12});
                                  the game's queue drain (f_80bb9980) has no part for this kind, so the game writes it so too

   A chest's "opened" is a Bool the chest's AI names at run time (AI/TreasureBox.module: QueryGetNonStructGameDataStruct
   with its instance id): IsTreasureBoxOpen.<its placement id in decimal>, declared in GameDataList like any other
   (checked on a finished save: every dungeon chest's is 1). Obj_TBox_A_04 has none: it is a Bool64bitKey by its id.

   The Enum setter was found by its container's offsets in the lifted code (the Int setter's shape at mgr+0x248's
   container: its table at +0x260, size +0x26c, queue +0x278, count +0x280): docs/dev/reference/progress.md. */
#include "hos.h"
#include "oot_progress.h"
#include "oot_heart_containers.h"   /* (heart_sarc_find: Pack/ZsDic.pack.zs's dictionaries) */
#include "../gpu/vk/oot_cheat_items.h"   /* (the Inventory editor's items: which chests matter to the story)*/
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

/* ---- the milestones: the story's order and the words that tell each dungeon's flags (names only, written here) ---- */

typedef struct {
    const char *label;
    const char *chapters[3];   /* its chapters of the story (Enum flags), in order */
    const char *areas[3];      /* its maps' folders in romfs Banc, also its flags' first word (ForestTemple_..., DungeonInfo.ForestTemple.) */
    const char *words[3];      /* other first words of a name's parts that are its (a boss's) */
    const char *rewards[6];    /* what Link has after it that no chest of its gives (the inventory editor's names) */
} Milestone;

static const Milestone MILESTONES[] = {
    {"Deku Tree", {"Step_Meet_DekuTree", "Step_Get_StoneOfForest"}, {"InsideTheDekuTree"}, {"Gohma"},
     {"Weapon_Sword_Kokiri", "Weapon_Shield_Deku", "Item_Ocarina_Fairy", "Item_Stone_Forest"}},
    {"Hyrule Castle", {"Step_Goto_HyruleCastle"}, {"HyruleCastle"}, {0}, {"Item_ZeldaLetter", "Item_Melody_ZeldaLullaby"}},
    {"Dodongo's Cavern", {"Step_Get_StoneOfFire"}, {"DodongoCavern"}, {"KingDodongo"},
     {"Item_Melody_SariaSong", "Item_Gauntlet_Goron", "Item_Stone_Fire"}},
    {"Jabu-Jabu's Belly", {"Step_Get_StoneOfWater"}, {"InsideJabuJabuBelly", "Insidejabujabu"}, {"Barinade"},
     {"Item_Stone_Water"}},
    {"Door of Time", {"Step_DoorOfTime"}, {"DoorOfTime"}, {0}, {"Item_Ocarina_Time", "Item_Melody_TimeSong", "Weapon_Sword_Master"}},
    {"Forest Temple", {"Step_SageOfForest"}, {"ForestTemple"}, {"PhantomGanon"},
     {"Item_Hookshot", "Item_Melody_ForestMinuet", "Item_Medal_Forest", "Item_Melody_LightPrelude"}},
    {"Fire Temple", {"Step_SageOfFire"}, {"FireTemple"}, {"Volvagia"}, {"Armor_Adult_Goron", "Item_Melody_FireBolero", "Item_Medal_Fire"}},
    {"Water Temple", {"Step_SageOfWater"}, {"WaterTemple"}, {"Morpha"},
     {"Armor_Adult_HeavyBoot", "Armor_Adult_Zora", "Item_Melody_WaterSerenade", "Item_Medal_Water"}},
    {"Shadow Temple", {"Step_SageOfShadow"}, {"ShadowTemple", "BottomOfTheWell"}, {"BongoBongo"},
     {"Item_GlassTruth", "Item_Melody_ShadowNocturne", "Item_Medal_Shadow"}},
    {"Spirit Temple", {"Step_SageOfSpirit"}, {"SpiritTemple"}, {"Twinrova", "KotakeKoume"},
     {"Armor_Adult_Gauntlet_Silver", "Weapon_Shield_Mirror", "Item_Melody_SpiritRequiem", "Item_Medal_Spirit"}},
    {"Ganon's Castle", {"Step_AllSage"}, {"InsideGanonCastle"}, {0}, {"Item_Medal_Light", "Item_Arrow_Light"}},
    {"Ganon", {"Step_Defeat_Ganon", "Step_EscapeFromCrumblingGanonCastle"}, {"FinalBattleField", "EscapeFromCrumblingGanonCastle"},
     {"DungeonBossGanon", "DungeonBossGanondorf", "FinalBattle"}, {0}},
};
#define NMILESTONES (int)(sizeof MILESTONES / sizeof MILESTONES[0])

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
    int flag;        /* the chapter's Enum flag (-1: not in this game's data) */
    int base, steps; /* its positions: base + 1 .. base + steps are its values after NotReady */
} StoryChapter;

typedef struct {
    ProgressCatalog cat;
    StoryChapter chapters[NMILESTONES * 3];
    int nchapters, length;
    ProgressMilestone marks[NMILESTONES];
    int first_chapter[NMILESTONES], last_chapter[NMILESTONES];   /* (each milestone's chapters, -1 none) */
    uint32_t *flags_of[NMILESTONES];   /* its kept Bool flags */
    int nflags_of[NMILESTONES];
    Chest *chests_of[NMILESTONES + 1];   /* (the last: the chests of no milestone, the overworld's) */
    int nchests_of[NMILESTONES + 1];
    uint32_t *opens_of[NMILESTONES];   /* the overworld's chests that give one of its rewards (the Kokiri Sword's): opened with it */
    int nopens_of[NMILESTONES];
    int8_t *owner;   /* (each flag's milestone, -1 none) */
} Data;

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
static int story_now = -1, story_ask = -1;
static unsigned long long drawn_at;   /* (GetTickCount64 at the page's last draw: open while it is recent) */
static unsigned version;
static Change *changes;
static size_t nchanges, changes_cap, changes_done;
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

/* every file under folder (and its folders): its bytes to the catalog's names */
static void name_folder(const char *folder, int depth) {
    char pattern[1024], path[1024];
    snprintf(pattern, sizeof pattern, "%s/*", folder);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        snprintf(path, sizeof path, "%s/%s", folder, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < 4) name_folder(path, depth + 1);
            continue;
        }
        size_t n = 0;
        uint8_t *d = romfs_file(path, &n);
        if (d) progress_catalog_name(&data.cat, d, n);
        free(d);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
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

/* pieces of heart and Gold Skulltulas are collectibles, not the story's: no milestone takes them (their flags or a chest
   that gives one) */
static int collectible(const char *name) {
    static const char *const words[] = {"HeartPiece", "Heart_Piece", "PieceOfHeart", "Skulltula_Gold", "GoldSkulltula",
                                        "Token_Gold", "Sta_Gold"};
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
        if (strstr(name, words[i])) return 1;
    return 0;
}

static int milestone_of(const char *name) {
    if (collectible(name)) return -1;
    for (int m = 0; m < NMILESTONES; m++) {
        for (int a = 0; a < 3 && MILESTONES[m].areas[a]; a++) {
            const char *area = MILESTONES[m].areas[a];
            const size_t n = strlen(area);
            if (!strncmp(name, area, n) && (name[n] == '_' || name[n] == '.' || !name[n])) return m;
            char info[96];
            snprintf(info, sizeof info, "DungeonInfo.%s.", area);
            if (!strncmp(name, info, strlen(info))) return m;
        }
        for (int w = 0; w < 3 && MILESTONES[m].words[w]; w++)
            if (has_part(name, MILESTONES[m].words[w])) return m;
    }
    return -1;
}

/* BYML: a map file's chests (Obj_TBox... with a Drop__DropActor) into milestone m (a small reader of its own: the
   catalog's is for GameDataList) */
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
static void map_chests(int m, const char *where, const uint8_t *d, size_t n) {
    if (n < 16 || !((d[0] == 'Y' && d[1] == 'B') || (d[0] == 'B' && d[1] == 'Y'))) return;
    Map b = {d, n, d[0] == 'B', 0, 0};
    b.keys = mrd(&b, 4, 4), b.strs = mrd(&b, 8, 4);
    size_t w;
    if (mget(&b, mrd(&b, 12, 4), "Actors", &w) != 0xc0) return;
    const size_t list = mrd(&b, w, 4);
    if (list >= n || d[list] != 0xc0) return;
    const uint32_t count = mrd(&b, list + 1, 3);
    const size_t types = list + 4, words = types + ((count + 3u) & ~3u);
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
        Chest *c = realloc(data.chests_of[m], (size_t)(data.nchests_of[m] + 1) * sizeof *c);
        if (!c) return;
        data.chests_of[m] = c;
        c[data.nchests_of[m]].flag = (uint32_t)f;
        if (data.owner) data.owner[f] = (int8_t)m;
        snprintf(c[data.nchests_of[m]].item, sizeof c->item, "%s", drop ? drop : "");
        snprintf(c[data.nchests_of[m]].where, sizeof c->where, "%s", where);
        c[data.nchests_of[m]].key = drop ? chest_key(drop) : NULL;
        c[data.nchests_of[m]].matters = c[data.nchests_of[m]].key || (drop && !strncmp(drop, "Item_Dungeon_", 13));
        data.nchests_of[m]++;
    }
}

static DWORD WINAPI reader(void *arg) {
    (void)arg;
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
    snprintf(path, sizeof path, "%s/Event/EventFlow", hos_romfs_dir);
    name_folder(path, 0);
    snprintf(path, sizeof path, "%s/Logic", hos_romfs_dir);
    name_folder(path, 0);
    /* the story: each milestone's chapters, their steps after NotReady */
    for (int m = 0; m < NMILESTONES; m++) {
        data.first_chapter[m] = data.last_chapter[m] = -1;
        for (int k = 0; k < 3 && MILESTONES[m].chapters[k]; k++) {
            const char *nm = MILESTONES[m].chapters[k];
            const int f = progress_catalog_find(&data.cat, PROGRESS_ENUM, progress_hash(nm, strlen(nm)));
            StoryChapter *ch = &data.chapters[data.nchapters];
            ch->flag = f, ch->base = data.length;
            ch->steps = f >= 0 && data.cat.flags[f].chapter >= 0 ? (int)data.cat.chapters[data.cat.flags[f].chapter].count - 1 : 0;
            if (ch->steps <= 0) {
                hos_log("progress: the story's chapter %s is not in this game's data", nm);
                continue;
            }
            data.length += ch->steps;
            if (data.first_chapter[m] < 0) data.first_chapter[m] = data.nchapters;
            data.last_chapter[m] = data.nchapters++;
        }
        data.marks[m].label = MILESTONES[m].label;
        data.marks[m].end = data.length;
    }
    /* each milestone's kept Bools, by name; its chests, from its maps */
    data.owner = malloc(data.cat.nflags);
    if (data.owner) memset(data.owner, -1, data.cat.nflags);
    for (uint32_t f = 0; f < data.cat.nflags; f++) {
        const ProgressFlag *pf = &data.cat.flags[f];
        if (pf->kind != PROGRESS_BOOL || !pf->kept || !pf->name) continue;
        const int m = milestone_of(progress_flag_name(&data.cat, pf));
        if (m < 0) continue;
        uint32_t *l = realloc(data.flags_of[m], (size_t)(data.nflags_of[m] + 1) * sizeof *l);
        if (!l) continue;
        data.flags_of[m] = l;
        l[data.nflags_of[m]++] = f;
        if (data.owner) data.owner[f] = (int8_t)m;
    }
    int chests = 0;
    char pattern[1024];
    snprintf(pattern, sizeof pattern, "%s/Banc/*", hos_romfs_dir);
    HANDLE fh = dict_bcett ? FindFirstFileA(pattern, &fd) : INVALID_HANDLE_VALUE;
    if (fh != INVALID_HANDLE_VALUE) {
        do {   /* (each folder of Banc: a milestone's when it is one of its areas, else the overworld's) */
            if (fd.cFileName[0] == '.' || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            char folder[260];
            snprintf(folder, sizeof folder, "%s", fd.cFileName);
            int m = NMILESTONES;
            for (int k = 0; k < NMILESTONES && m == NMILESTONES; k++)
                for (int a = 0; a < 3 && MILESTONES[k].areas[a]; a++)
                    if (!strcmp(MILESTONES[k].areas[a], folder)) m = k;
            WIN32_FIND_DATAA md;
            snprintf(path, sizeof path, "%s/Banc/%s/*.bcett.byml.zs", hos_romfs_dir, folder);
            HANDLE mh = FindFirstFileA(path, &md);
            if (mh == INVALID_HANDLE_VALUE) continue;
            do {
                snprintf(path, sizeof path, "%s/Banc/%s/%s", hos_romfs_dir, folder, md.cFileName);
                uint8_t *map = romfs_file(path, &n);
                if (map) map_chests(m, folder, map, n);
                free(map);
            } while (FindNextFileA(mh, &md));
            FindClose(mh);
        } while (FindNextFileA(fh, &fd));
        FindClose(fh);
    }
    for (int m = 0; m <= NMILESTONES; m++) chests += data.nchests_of[m];
    /* an overworld chest that gives a milestone's reward opens with it (the first that names it) */
    for (int i = 0; i < data.nchests_of[NMILESTONES]; i++) {
        const Chest *ch = &data.chests_of[NMILESTONES][i];
        for (int m = 0; ch->key && m < NMILESTONES; m++) {
            int named = 0;
            for (int r = 0; r < 6 && MILESTONES[m].rewards[r] && !named; r++) named = !strcmp(MILESTONES[m].rewards[r], ch->key);
            if (!named) continue;
            uint32_t *l = realloc(data.opens_of[m], (size_t)(data.nopens_of[m] + 1) * sizeof *l);
            if (l) data.opens_of[m] = l, l[data.nopens_of[m]++] = ch->flag;
            break;
        }
    }
    AcquireSRWLockExclusive(&lock);
    values = calloc(data.cat.nflags, sizeof *values);
    known = calloc(data.cat.nflags, 1);
    touched = calloc(data.cat.nflags, 1);
    before = calloc(data.cat.nflags, sizeof *before);
    ReleaseSRWLockExclusive(&lock);
    hos_log("progress: %u flags of a slot's save, %u named; the story %d steps in %d chapters; %d chests, %d of them the overworld's",
            data.cat.nflags, data.cat.named, data.length, data.nchapters, chests, data.nchests_of[NMILESTONES]);
    __atomic_store_n(&state, values && known && touched && before && data.owner ? 2 : -1, __ATOMIC_RELEASE);
    return 0;
}

/* ---- the page's side ---- */

int hos_progress_state(void) { return __atomic_load_n(&state, __ATOMIC_ACQUIRE); }

void hos_progress_open(void) {
    __atomic_store_n(&drawn_at, (unsigned long long)GetTickCount64(), __ATOMIC_RELAXED);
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

int hos_progress_story_length(void) { return hos_progress_state() == 2 ? data.length : 0; }

int hos_progress_story_now(void) { return __atomic_load_n(&story_now, __ATOMIC_RELAXED); }

int hos_progress_milestones(const ProgressMilestone **out) {
    if (hos_progress_state() != 2) return 0;
    *out = data.marks;
    return NMILESTONES;
}

const char *hos_progress_story_label(int position, char *buf, size_t cap) {
    buf[0] = 0;
    if (hos_progress_state() != 2) return buf;
    if (position <= 0) return snprintf(buf, cap, "The start"), buf;
    for (int i = 0; i < data.nchapters; i++) {
        const StoryChapter *ch = &data.chapters[i];
        if (position > ch->base + ch->steps) continue;
        const ProgressFlag *f = &data.cat.flags[ch->flag];
        const ProgressEnum *e = &data.cat.chapters[f->chapter];
        int m = 0;
        while (m < NMILESTONES - 1 && data.last_chapter[m] < i) m++;
        snprintf(buf, cap, "%s: %s", MILESTONES[m].label, data.cat.text + data.cat.values[e->first + (position - ch->base)].name);
        return buf;
    }
    return snprintf(buf, cap, "The end"), buf;
}

int hos_progress_story_go(int position) {
    if (hos_progress_state() != 2 || position < 0 || position > data.length) return 0;
    __atomic_store_n(&story_ask, position, __ATOMIC_RELEASE);
    return 1;
}

const char *hos_progress_status(void) { return status; }

unsigned hos_progress_version(void) { return __atomic_load_n(&version, __ATOMIC_RELAXED); }
int hos_progress_chapters(void) { return hos_progress_state() == 2 ? data.nchapters : 0; }
uint32_t hos_progress_chapter_flag(int i) { return (uint32_t)data.chapters[i].flag; }
int hos_progress_milestone_flags(int m) { return hos_progress_state() == 2 && m >= 0 && m < NMILESTONES ? data.nflags_of[m] : 0; }
uint32_t hos_progress_milestone_flag(int m, int i) { return data.flags_of[m][i]; }
int hos_progress_milestone_chests(int m) { return hos_progress_state() == 2 && m >= 0 && m <= NMILESTONES ? data.nchests_of[m] : 0; }
uint32_t hos_progress_milestone_chest(int m, int i, const char **item, const char **where) {
    *item = data.chests_of[m][i].item;
    *where = data.chests_of[m][i].where;
    return data.chests_of[m][i].flag;
}
int hos_progress_flag_milestone(uint32_t flag) {
    return hos_progress_state() == 2 && flag < data.cat.nflags ? data.owner[flag] : -1;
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

/* the story's position the values say (the lock held) */
static int position_now(void) {
    for (int i = 0; i < data.nchapters; i++) {
        const StoryChapter *ch = &data.chapters[i];
        const ProgressEnum *e = &data.cat.chapters[data.cat.flags[ch->flag].chapter];
        if (!known[ch->flag]) return -1;
        int step = 0;
        for (uint32_t j = 0; j < e->count; j++)
            if ((uint32_t)values[ch->flag] == data.cat.values[e->first + j].hash) step = (int)j;
        if (step < ch->steps) return ch->base + step;
    }
    return data.length;
}

/* a flag's change queued, its value taken as made (a next move plans from it; the next read says what the game took) */
static int want(uint32_t f, int32_t v) {
    if (known[f] && values[f] == v) return 0;
    snapshot(f);
    if (!queue(&(Change){0, f, v, NULL})) return 0;
    values[f] = v, known[f] = 1;
    return 1;
}

/* the changes of a move from position from to position to (the lock held): each chapter's step, and each milestone
   whose end lies between: its flags, chests and their items, and its rewards, set (forward) or undone (back) */
static void plan_move(int from, int to) {
    int flags = 0, items = 0;
    for (int i = 0; i < data.nchapters; i++) {
        const StoryChapter *ch = &data.chapters[i];
        const ProgressEnum *e = &data.cat.chapters[data.cat.flags[ch->flag].chapter];
        const int step = to <= ch->base ? 0 : to >= ch->base + ch->steps ? ch->steps : to - ch->base;
        const int32_t v = (int32_t)data.cat.values[e->first + step].hash;
        flags += want((uint32_t)ch->flag, v);
    }
    for (int m = 0; m < NMILESTONES; m++) {
        const int was = from >= data.marks[m].end, now = to >= data.marks[m].end;
        if (was == now || data.first_chapter[m] < 0) continue;
        for (int i = 0; i < data.nflags_of[m]; i++) {
            flags += want(data.flags_of[m][i], now);
        }
        for (int i = 0; i < data.nchests_of[m]; i++) {   /* (the chests that matter to the story; rupees and ammo left) */
            const Chest *ch = &data.chests_of[m][i];
            if (!ch->matters) continue;
            flags += want(ch->flag, now);
            if (ch->key) queue(&(Change){1, 0, now, ch->key}), items++;
        }
        for (int i = 0; i < data.nopens_of[m]; i++) flags += want(data.opens_of[m][i], now);   /* (its rewards' chests) */
        for (int r = 0; r < 6 && MILESTONES[m].rewards[r]; r++) queue(&(Change){1, 0, now, MILESTONES[m].rewards[r]}), items++;
    }
    char from_s[96], to_s[96];
    snprintf(status, sizeof status, "%s %s: %d flags and %d items to change%s", to < from ? "Back to" : "On to",
             hos_progress_story_label(to, to_s, sizeof to_s), flags, items,
             to < from ? " (the world follows after a map change)" : "");
    hos_log("progress: the story from %s to %s: %d flags, %d items", hos_progress_story_label(from, from_s, sizeof from_s),
            to_s, flags, items);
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
    const int ask = __atomic_exchange_n(&story_ask, -1, __ATOMIC_ACQ_REL);
    AcquireSRWLockExclusive(&lock);
    const int open = (unsigned long long)GetTickCount64() - __atomic_load_n(&drawn_at, __ATOMIC_RELAXED) < 500;
    if ((open && now >= next) || ask >= 0) {
        read_values(c, mgr);
        __atomic_store_n(&story_now, position_now(), __ATOMIC_RELAXED);
        next = now + 250000000LL;
    }
    if (ask >= 0) plan_move(story_now < 0 ? 0 : story_now, ask);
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
