/* (longshot) A map's placed objects, read from the game's own files for the map editor (HOS_MAP_EDITOR=1; docs/map-data.md).
   For a scene (the game's map name, Sequence_CurrentBanc: "KakarikoVillage_Adult") the module holds, in memory, the scene's
   settings, every entry of its two placement lists (the static and the dynamic one) and, for each distinct actor, the model
   its parameter files lead to. Every read is bounds-checked: a missing, cut or lying file gives a failure with its reason,
   never a read past its end. One scene at a time; the table is read-only until the next banc_load or banc_free, and all of
   the functions are for one thread (the game's: host/hos_main.c's oot_map_refresh). */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define BANC_STATIC 0    /* BancEntry.list: Banc/<Location>/<Scene>_Static.bcett.byml.zs */
#define BANC_DYNAMIC 1   /* ... _Dynamic.bcett.byml.zs */

#define BANC_HAS_TRANSLATE 1   /* BancEntry.has: the entry has the value (else the values below are 0, 0, 0 / 0, 0, 0 / 1, 1, 1) */
#define BANC_HAS_ROTATE 2
#define BANC_HAS_SCALE 4

/* What an actor name leads to: Pack/Actor/<name>.pack.zs, its parameter file's ModelInfoRef, with $parent resolved */
typedef struct {
    const char *name;      /* the actor (Gyaml) */
    const char *project;   /* ModelProjectName and FmdbName: NULL both when the chain ends without a model */
    const char *model;     /* (the model file is Model/<project>.<model>.bfres.zs) */
    int model_file;        /* 1 when that file exists (a mod's or the RomFS's) */
} BancActor;

typedef struct {
    const BancActor *actor;
    const char *name;      /* the entry's own Name; NULL when it has none */
    uint64_t hash;         /* Hash: unique within a list */
    float translate[3], rotate[3], scale[3];
    uint8_t has;           /* BANC_HAS_* */
    uint8_t list;          /* BANC_STATIC or BANC_DYNAMIC */
} BancEntry;

/* The scene's settings (Banc/GameBancParam/<Scene>.game__banc__GameBancParam.bgyml, $parent resolved); "" where it has none */
typedef struct {
    char location[64];            /* the folder of the lists, from Banc.Main */
    const char *env_set;          /* EnvSetName */
    const char *world_mgr;        /* WorldMgrName */
    const char *light_placement;  /* LocationalLightScenePlacement */
    const char *terrain_scene;    /* TerrainSceneName */
    const char *foliage_scene;    /* FoliageScene */
    int has_aabb;                 /* WorldAabbMin and WorldAabbMax, both whole */
    float aabb_min[3], aabb_max[3];
} BancSettings;

typedef struct {
    int entries[2];   /* by list: BANC_STATIC, BANC_DYNAMIC */
    int actors;       /* distinct actor names */
    int models;       /* of them with a model (project and model name) */
    int model_files;  /* of those, with the model's file there */
    int failures;     /* entries, lists and actor packs that could not be read (the rest is in the table) */
} BancCounts;

/* Reads the scene's files (mods first, then the RomFS), replacing the table held. 1 with the counts (some failures may be in
   them), 0 with the reason in why (cap bytes) and nothing held. */
int banc_load(const char *scene, BancCounts *counts, char *why, size_t cap);
void banc_free(void);
/* The scene held ("" for none) and its settings */
const char *banc_scene(void);
const BancSettings *banc_settings(void);
/* All entries, the static list's first, each in the file's order */
size_t banc_count(void);
const BancEntry *banc_entry(size_t i);   /* NULL beyond the end */
/* The entry with this Hash; the static list's when both lists have it. NULL when none */
const BancEntry *banc_find(uint64_t hash);
size_t banc_actor_count(void);
const BancActor *banc_actor(size_t i);   /* NULL beyond the end; sorted by name */

/* (host/map_editor_data.c, called from host/hos_main.c with HOS_MAP_EDITOR=1) the map's name as the game's thread read it: when
   it differs from the last one's, a worker thread loads its table (the only thread that calls the functions above) and publishes
   a snapshot of it for the renderer (MkwVkHost.map_acquire) */
void hos_oot_banc_refresh(const char *scene);
