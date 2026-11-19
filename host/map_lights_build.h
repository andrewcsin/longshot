/* (longshot) The map-lights feed's planner (HOS_MAP_LIGHTS; docs/map-data.md, section 8; docs/development.md, "Feeding the editor's lights to
   the game"): from the lights, overrides and ambient the editor saved for some scenes and the game's own files, it works out which files
   the game opens must be served in another form, and makes those bytes. It reads the game only through MlSource and writes nothing: the
   host (host/map_lights.c) serves what it makes; tests/test_map_lights_build.py feeds it invented files.

   WHAT IT MAKES, by route (the names of the log and of the docs):
     rig       a light fixed to a placed object: an entry for the object's placement hash in a rig group file, naming a setting file of ours
     rig-edit  a change to a light the game ships on an object: a setting file of ours (the shipped one's values with the changes), named by
               the shipped entry (an entry of one instance), or by a new entry for each placement of the actor in the scene (an actor's entry)
     world     a light fixed to the world: a light of the scene's own copy of its placement file, with a setting file of ours
     world-edit a change to a placed light the game ships: the same file, the light's setting file replaced by one of ours
     ambient   a fixed ambient: the scene's own copies of the palettes and time tables it reaches (new files in the palette pack), and its own
               copy of the world parameter file that names them
   and, for what a scene's own copies of the placement and the world parameter files need, the scene's settings file (Banc/GameBancParam)
   pointing at them. A scene whose settings file another scene names as `$parent` and takes the changed key from gets its own settings
   file saying what that key was, so that no scene but the edited one changes. The resource size table is edited by the host from the files'
   sizes (MlFile.entry). */
#pragma once
#include "map_lights_json.h"
#include <stddef.h>
#include <stdint.h>

#define ML_REL_MAX 360

/* A placed object of a scene: its placement's hash and actor (for an override that names an actor's entry), where it is and which list it is in
   (a static one does not move: its lights are placed lights; a dynamic one may: its lights are rig lights), and its model */
typedef struct {
    uint64_t hash;
    char actor[96];
    int dynamic;                 /* 1: from the dynamic list */
    float translate[3], rotate[3], scale[3];   /* the placement's (rotate in radians) */
    char project[64], model[96]; /* Model/<project>.<model>.bfres.zs; "" for none */
} MlObject;


/* What the planner may ask of the game. Every function may be NULL (the planner then works without that part) */
typedef struct {
    void *user;
    /* a file of the game's folder (a mod's first) as the game would open it, a loose file as it is: "System/GameGraphics/x.bgyml"; malloc'd; NULL if none */
    uint8_t *(*file)(void *user, const char *rel, size_t *n);
    /* a `.zs` file decoded, with the named dictionary of Pack/ZsDic.pack.zs (NULL for none): "Pack/EnvPalette.pack.zs", "pack.zsdic" */
    uint8_t *(*unzs)(void *user, const char *rel, const char *dict, size_t *n);
    /* the files of a folder of the game ("Banc/GameBancParam": the `.bgyml` names), as a NULL-ended array of malloc'd strings (free each and it); 0 for none */
    int (*list)(void *user, const char *folder, char ***names);
    /* the placed objects of a scene (both lists): malloc'd array and its count; 0 when they cannot be read */
    int (*objects)(void *user, const char *scene, MlObject **list, size_t *n);
    /* a bone's rest pose in the model's space (3x4 row by row) of Model/<project>.<model>: 1 with it, 0 when there is no such bone or model */
    int (*bone)(void *user, const char *project, const char *model, const char *bone, float world[12]);
} MlSource;

typedef void (*MlLog)(void *user, const char *line);

/* A file to serve in place of the game's (or new): rel as the game opens it ("System/GameGraphics/.../x.bgyml", ".zs" for a packed one) */
typedef struct {
    char rel[ML_REL_MAX];
    uint8_t *data;     /* the file's bytes (a `.zs` one: the content, not yet a zstd frame) */
    size_t n;
    int zs;            /* 1: served as a zstd frame of raw blocks (the content is `data`) */
    size_t old_n;      /* the game's file's size, 0 for a new one */
    uint32_t entry;    /* the size the resource size table must hold for it (at least); 0 for none */
    char what[256];    /* for the log: what was added or changed */
} MlFile;

typedef struct {
    unsigned scenes_read;      /* scenes with a file the planner took */
    unsigned scenes_failed;    /* files that could not be read: skipped */
    unsigned fed[5][2];        /* by route (ML_ROUTE_*), then point 0 or spot 1 */
    unsigned skipped;          /* lights, overrides and ambients left out, with the reason in the log */
    unsigned ambient_scenes;   /* scenes whose ambient was fed */
} MlStats;

#define ML_ROUTE_RIG 0
#define ML_ROUTE_RIG_EDIT 1
#define ML_ROUTE_WORLD 2
#define ML_ROUTE_WORLD_EDIT 3
#define ML_ROUTE_AMBIENT 4

/* Limits (the game's pools are finite: docs/development.md): what is fed is capped and what is left out is logged */
#define ML_MAX_WORLD_PER_SCENE 48     /* user lights in a scene as placed lights (the 16 + 16 spares come besides); the game's pools hold 400 points and 600 spots */
#define ML_SLOTS 64                   /* the settings files reserved for each kind in each scene: 48 for the user's lights, 16 for the changes to the game's placed lights */
#define ML_RIG_MARGIN 8               /* entries left free of the rig pool (Rig_ObjNum of LocationalLightMgrInitializeParam) after ours */

typedef struct MlPlan MlPlan;

MlPlan *ml_plan_new(const MlSource *src, MlLog log, void *log_user);
void ml_plan_free(MlPlan *p);
/* One scene's edits (scene: the scene's name as the maps folder's file names it). Logs what it leaves out and why. Call in a fixed order (by name)
   for the same files every time */
void ml_plan_scene(MlPlan *p, const char *scene, const MlSceneEdits *e);
/* The files a scene needs at every load of its map, made now from the edits as they are now (e may be NULL: the spares alone): its placement file, the settings
   it names (by slot: ML_<scene>_<nn>). objs are the scene's placed objects (the ones ml_plan_scene's source gave).
   Nothing is stored in the plan: *files (ml_files_free) is the caller's. keep: the counts and the log of what it did go to the plan's (the start), else not.
   1, or 0 when the scene has no settings file or memory ran out. Needs ml_plan_finish before (the shared spare settings) */
int ml_scene_build(MlPlan *p, const char *scene, const MlSceneEdits *e, const MlObject *objs, size_t nobj, int keep, MlFile **files, size_t *n);
void ml_files_free(MlFile *files, size_t n);
/* The scenes of the game (the settings files listed), and the size table entries reserved for what ml_scene_build makes: the placement file at its largest and
   every setting slot (the table is read at the start: nothing can be added later). fn(user, path, size) for each */
size_t ml_plan_scene_count(const MlPlan *p);
const char *ml_plan_scene_name(const MlPlan *p, size_t i);
typedef void (*MlReserveFn)(void *user, const char *rel, uint32_t entry);
void ml_plan_reserved(const MlPlan *p, MlReserveFn fn, void *user);
/* After the last scene: makes the files that gather what the scenes added (the rig group files, the palette pack, the settings files that name
   the scenes' own files). 1 when the plan is whole; 0 after running out of memory (nothing of it is to be used) */
int ml_plan_finish(MlPlan *p);

size_t ml_plan_count(const MlPlan *p);
const MlFile *ml_plan_file(const MlPlan *p, size_t i);
/* The file for a RomFS path (any case, '/'), NULL for none */
const MlFile *ml_plan_find(const MlPlan *p, const char *rel);
const MlStats *ml_plan_stats(const MlPlan *p);
