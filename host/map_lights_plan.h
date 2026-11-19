/* (longshot) The planner's state, shared by host/map_lights_build.c (the rig and the world routes, the files) and host/map_lights_ambient.c
   (the palettes, the world parameters and the scenes' settings files). Not for anything else: host/map_lights_build.h is the interface. */
#pragma once
#include "map_lights_build.h"
#include "map_lights_files.h"
#include "oot_byml.h"
#include "oot_byml_write.h"

#define ML_MAX_GROUPS 32

typedef struct {
    char rel[ML_REL_MAX];
    BymlWNode *root, *list;
    size_t orig_entries, orig_size;
    unsigned changed;   /* entries added or settings re-pointed */
} MlRigGroup;

/* A scene's own copies, named by its settings file at the end */
typedef struct {
    char scene[80];
    char placement_ref[ML_REL_MAX];   /* "" for none */
    char world_ref[ML_REL_MAX];
} MlSceneOwn;

typedef struct {
    char name[ML_REL_MAX];   /* in the pack: "WorldMgr/ResEnvPalette/x.game__wm__ResEnvPalette.bgyml" */
    uint8_t *data;
    size_t n;
} MlPackAdd;

struct MlPlan {
    MlSource src;
    MlLog log;
    void *log_user;
    BymlW *w;
    int oom;
    MlFile *files;
    size_t nfiles, capfiles;
    MlStats st;
    /* the rig */
    int rig_loaded;
    MlRigGroup groups[ML_MAX_GROUPS];
    size_t ngroups;
    long rig_free;   /* entries of ours still allowed */
    /* the scenes' own files */
    MlSceneOwn *own;
    size_t nown, capown;
    /* the palette pack */
    int pack_loaded;
    uint8_t *pack_bytes;
    size_t pack_n;
    MlSarcFile *pack_files;
    size_t npack;
    MlPackAdd *adds;
    size_t nadds, capadds;
    char pack_rel[64];
    /* the scenes of the game and what is reserved for each */
    char **scenes;
    size_t nscenes;
    uint32_t *res_entry;   /* the placement file's reserved entry, 0 for a scene whose files could not be read */
};

void ml_plan_say(MlPlan *p, const char *fmt, ...);
/* A tree of a loose file of the game, `$parent` chain merged in (child over parent, dictionaries deeply), `$parent` removed; NULL when the file is
   not there or not a BYML. The root is a dictionary */
BymlWNode *ml_plan_flat(MlPlan *p, const char *rel);
/* The same for a file inside the palette pack */
BymlWNode *ml_plan_flat_pack(MlPlan *p, const char *name);
/* "Work/A/b.gyml" as the RomFS path of the file ("A/b.bgyml"); 0 when it is no such reference */
int ml_plan_ref_rel(const char *ref, char *rel, size_t cap);
/* A file added to the plan: takes `data`. Returns it; one of the same path with the same bytes is returned instead (the new bytes freed); NULL when
   out of memory or the path is taken by other bytes */
MlFile *ml_plan_add(MlPlan *p, const char *rel, uint8_t *data, size_t n, int zs, size_t old_n, uint32_t entry, const char *what);
MlFile *ml_plan_get(MlPlan *p, const char *rel);
void ml_plan_put(MlPlan *p, BymlWNode *dict, const char *key, BymlWNode *value);   /* (bymlw_set, out of memory noted) */
BymlWNode *ml_plan_vec(MlPlan *p, const float v[3], const char *a, const char *b, const char *c);
const char *ml_plan_str(const BymlWNode *dict, const char *key);   /* a string value of a dictionary, "" for none */
void ml_plan_own(MlPlan *p, const char *scene, const char *placement_ref, const char *world_ref);

/* host/map_lights_ambient.c */
void ml_plan_ambient(MlPlan *p, const char *scene, const MlAmbient *a);
int ml_plan_ambient_finish(MlPlan *p);   /* the pack and the settings files that name the scenes' own files */
void ml_plan_ambient_free(MlPlan *p);
