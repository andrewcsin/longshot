/* (longshot) The map-lights feed's planner: host/map_lights_build.h. The rig and the world routes, the setting files, the files list. The routes and
   what each file is are in docs/map-data.md ("What the feed writes") and docs/development.md. */
#include "map_lights_plan.h"
#include "map_lights_names.h"
#include "map_lights_units.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GFX "System/GameGraphics/"
#define RIG_LIST_MAIN GFX "LocationalLightRigSettingList/Main.game__gfx__LocationalLightRigSettingList.bgyml"
#define OUR_GROUP "LongshotMapLights"
#define SLOT_FILE_MAX 1024   /* the size reserved for each slot setting file */
#define POOL_PARAM GFX "LocationalLightMgrInitializeParam/Main.game__gfx__LocationalLightMgrInitializeParam.bgyml"
#define PLACEMENT_DIR GFX "LocationalLightScenePlacement/"

/* the hashes of the enumerations' names (MurmurHash3 of the name): the entries' RefineType and LightType */
#define H_ACTOR 2517686024u
#define H_INSTANCE 2991838308u
#define H_SPOT 1420666488u
#define H_POINT 3165067330u
#define H_AMPLIFIER 399553389u

void ml_plan_say(MlPlan *p, const char *fmt, ...) {
    if (!p->log) return;
    char line[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    p->log(p->log_user, line);
}

/* a thing left out: logged, and counted */
static void skip(MlPlan *p, const char *fmt, ...) {
    if (p->log) {
        char line[600];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(line, sizeof line, fmt, ap);
        va_end(ap);
        p->log(p->log_user, line);
    }
    p->st.skipped++;
}

/* ---- the files list */

static int same_path(const char *a, const char *b) {
    for (;; a++, b++) {
        char x = *a == '\\' ? '/' : *a, y = *b == '\\' ? '/' : *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return 0;
        if (!x) return 1;
    }
}

MlFile *ml_plan_get(MlPlan *p, const char *rel) {
    for (size_t i = 0; i < p->nfiles; i++)
        if (same_path(p->files[i].rel, rel)) return &p->files[i];
    return NULL;
}

MlFile *ml_plan_add(MlPlan *p, const char *rel, uint8_t *data, size_t n, int zs, size_t old_n, uint32_t entry, const char *what) {
    MlFile *have = ml_plan_get(p, rel);
    if (have) {
        const int same = have->n == n && (n == 0 || !memcmp(have->data, data, n));
        free(data);
        return same ? have : NULL;
    }
    if (p->nfiles == p->capfiles) {
        const size_t cap = p->capfiles ? p->capfiles * 2 : 32;
        MlFile *q = (MlFile *)realloc(p->files, cap * sizeof *q);
        if (!q) return free(data), p->oom = 1, NULL;
        p->files = q, p->capfiles = cap;
    }
    MlFile *f = &p->files[p->nfiles++];
    memset(f, 0, sizeof *f);
    snprintf(f->rel, sizeof f->rel, "%s", rel);
    f->data = data, f->n = n, f->zs = zs, f->old_n = old_n, f->entry = entry;
    snprintf(f->what, sizeof f->what, "%s", what ? what : "");
    return f;
}

void ml_plan_put(MlPlan *p, BymlWNode *dict, const char *key, BymlWNode *value) {
    if (!bymlw_set(p->w, dict, key, value)) p->oom = 1;
}

BymlWNode *ml_plan_vec(MlPlan *p, const float v[3], const char *a, const char *b, const char *c) {
    BymlWNode *d = bymlw_dict(p->w);
    if (!d) return p->oom = 1, NULL;
    ml_plan_put(p, d, a, bymlw_f32(p->w, v[0])), ml_plan_put(p, d, b, bymlw_f32(p->w, v[1])), ml_plan_put(p, d, c, bymlw_f32(p->w, v[2]));
    return d;
}

const char *ml_plan_str(const BymlWNode *dict, const char *key) {
    const char *s = bymlw_text(bymlw_get(dict, key));
    return s ? s : "";
}

void ml_plan_own(MlPlan *p, const char *scene, const char *placement_ref, const char *world_ref) {
    MlSceneOwn *o = NULL;
    for (size_t i = 0; i < p->nown; i++)
        if (!strcmp(p->own[i].scene, scene)) o = &p->own[i];
    if (!o) {
        if (p->nown == p->capown) {
            const size_t cap = p->capown ? p->capown * 2 : 8;
            MlSceneOwn *q = (MlSceneOwn *)realloc(p->own, cap * sizeof *q);
            if (!q) { p->oom = 1; return; }
            p->own = q, p->capown = cap;
        }
        o = &p->own[p->nown++];
        memset(o, 0, sizeof *o);
        snprintf(o->scene, sizeof o->scene, "%s", scene);
    }
    if (placement_ref) snprintf(o->placement_ref, sizeof o->placement_ref, "%s", placement_ref);
    if (world_ref) snprintf(o->world_ref, sizeof o->world_ref, "%s", world_ref);
}

/* ---- reading the game's files into trees */

int ml_plan_ref_rel(const char *ref, char *rel, size_t cap) {
    const size_t n = strlen(ref);
    if (strncmp(ref, "Work/", 5) || n < 10 || strcmp(ref + n - 5, ".gyml")) return 0;
    if (n - 5 + 1 > cap - 1) return 0;
    memcpy(rel, ref + 5, n - 10), memcpy(rel + n - 10, ".bgyml", 7);
    return 1;
}

static BymlWNode *tree_of(MlPlan *p, const uint8_t *d, size_t n) {
    Byml b;
    if (!byml_open(&b, d, n) || byml_root(&b).type != BYML_DICT) return NULL;
    return bymlw_import(p->w, &b, byml_root(&b));
}

/* child over parent: dictionaries are merged where both have one, anything else is the child's */
static void merge_over(MlPlan *p, BymlWNode *base, BymlWNode *over) {
    const char *key;
    BymlWNode *v;
    for (size_t i = 0; bymlw_entry(over, i, &key, &v); i++) {
        BymlWNode *have = bymlw_get(base, key);
        if (have && bymlw_type(have) == BYML_DICT && bymlw_type(v) == BYML_DICT) merge_over(p, have, v);
        else ml_plan_put(p, base, key, v);
    }
}

typedef BymlWNode *(*Loader)(MlPlan *, const char *);

static BymlWNode *flat_with(MlPlan *p, Loader load, const char *rel, int depth) {
    BymlWNode *t = load(p, rel);
    if (!t) return NULL;
    const char *parent = bymlw_text(bymlw_get(t, "$parent"));
    if (parent && *parent && depth < 8) {
        char prel[ML_REL_MAX];
        BymlWNode *up = ml_plan_ref_rel(parent, prel, sizeof prel) ? flat_with(p, load, prel, depth + 1) : NULL;
        if (up) {   /* (a parent that is not there, as the game's own files have: the file is read without it) */
            merge_over(p, up, t);
            t = up;
        }
    }
    bymlw_remove(t, "$parent");
    return t;
}

static BymlWNode *load_loose(MlPlan *p, const char *rel) {
    size_t n;
    uint8_t *d = p->src.file ? p->src.file(p->src.user, rel, &n) : NULL;
    if (!d) return NULL;
    BymlWNode *t = tree_of(p, d, n);
    free(d);
    return t;
}

BymlWNode *ml_plan_flat(MlPlan *p, const char *rel) { return flat_with(p, load_loose, rel, 0); }

static BymlWNode *load_pack(MlPlan *p, const char *name) {
    if (!p->pack_loaded) {
        p->pack_loaded = 1;
        size_t n;
        snprintf(p->pack_rel, sizeof p->pack_rel, "Pack/EnvPalette.pack.zs");
        p->pack_bytes = p->src.unzs ? p->src.unzs(p->src.user, p->pack_rel, "pack.zsdic", &n) : NULL;
        if (p->pack_bytes) {
            p->pack_n = n;
            if (!ml_sarc_read(p->pack_bytes, n, &p->pack_files, &p->npack)) p->pack_files = NULL, p->npack = 0;
        }
    }
    for (size_t i = 0; i < p->npack; i++)
        if (!strcmp(p->pack_files[i].name, name)) return tree_of(p, p->pack_files[i].data, p->pack_files[i].n);
    for (size_t i = 0; i < p->nadds; i++)
        if (!strcmp(p->adds[i].name, name)) return tree_of(p, p->adds[i].data, p->adds[i].n);
    return NULL;
}

BymlWNode *ml_plan_flat_pack(MlPlan *p, const char *name) { return flat_with(p, load_pack, name, 0); }

/* ---- setting files of ours */

enum { K_RIG_SPOT, K_RIG_POINT, K_PLACED_SPOT, K_PLACED_POINT };
static const struct {
    const char *folder, *type;
    unsigned size_base;   /* the resource size table's entry: roundup32(size) + this (docs/development.md: checked on the game's files) */
} kinds[4] = {
    {GFX "LocationalLightRigSpotSetting", "game__gfx__LocationalLightRigSpotSetting", 5160},
    {GFX "LocationalLightRigPointSetting", "game__gfx__LocationalLightRigPointSetting", 5128},
    {GFX "LocationalLightSpotSetting", "game__gfx__LocationalLightSpotSetting", 5128},
    {GFX "LocationalLightPointSetting", "game__gfx__LocationalLightPointSetting", 5112},
};

static size_t r32(size_t v) { return (v + 31) & ~(size_t)31; }

/* What a setting of ours is made of: the values of a light in the game's keys */
typedef struct {
    int spot;
    float color[4], intensity, radius, near_fade, inner, outer;
    float offset[3], latitude, longitude;
} Values;

static BymlWNode *color_node(MlPlan *p, const float c[4]) {
    BymlWNode *d = bymlw_dict(p->w);
    if (!d) return p->oom = 1, NULL;
    ml_plan_put(p, d, "R", bymlw_f32(p->w, c[0])), ml_plan_put(p, d, "G", bymlw_f32(p->w, c[1]));
    ml_plan_put(p, d, "B", bymlw_f32(p->w, c[2])), ml_plan_put(p, d, "A", bymlw_f32(p->w, c[3]));
    return d;
}

static void put_f(MlPlan *p, BymlWNode *d, const char *key, float v) { ml_plan_put(p, d, key, bymlw_f32(p->w, v)); }
static void put_b(MlPlan *p, BymlWNode *d, const char *key, int v) { ml_plan_put(p, d, key, bymlw_bool(p->w, v)); }
static void put_s(MlPlan *p, BymlWNode *d, const char *key, const char *v) { ml_plan_put(p, d, key, bymlw_string(p->w, v)); }
static void put_u32(MlPlan *p, BymlWNode *d, const char *key, uint32_t v) { ml_plan_put(p, d, key, bymlw_u32(p->w, v)); }

/* A new setting from the values of a user's light (rig: with its offset and angles; placed: without) */
static BymlWNode *new_setting(MlPlan *p, const Values *v, int rig) {
    BymlWNode *d = bymlw_dict(p->w);
    if (!d) return p->oom = 1, NULL;
    put_s(p, d, "Name", "Longshot map light");
    ml_plan_put(p, d, "Color", color_node(p, v->color));
    put_b(p, d, "IsUseColorTemperature", 0);
    put_f(p, d, "Intensity", v->intensity);
    put_f(p, d, "SourceRadius", v->radius);
    put_b(p, d, "IsEnableExposure", 1);
    put_b(p, d, "IsEnableFlickering", 0);
    if (v->spot) {
        put_f(p, d, "InnerAngle", v->inner), put_f(p, d, "OuterAngle", v->outer);
        put_f(p, d, "SourceAttenuationDistance", v->near_fade);
    }
    put_b(p, d, "IsValidVolumeFog", 0);
    if (rig) {
        put_b(p, d, "IsEnable", 1);
        ml_plan_put(p, d, "PositionOffset", ml_plan_vec(p, v->offset, "X", "Y", "Z"));
        put_f(p, d, "Latitude", v->latitude), put_f(p, d, "Longitude", v->longitude);
    }
    return d;
}

/* The tree as a file of ours of a kind: its path and the reference to it (ref: "Work/....gyml"). The name follows the bytes, so equal settings are
   one file. 1, or 0 out of memory */
static int make_setting(MlPlan *p, int kind, BymlWNode *tree, const char *what, char *ref, size_t refcap) {
    size_t n;
    uint8_t *bytes = tree ? bymlw_write(tree, &n) : NULL;
    if (!bytes) return p->oom = 1, 0;
    uint32_t h = ml_murmur3(bytes, n);
    for (int tries = 0; tries < 64; tries++, h++) {
        char rel[ML_REL_MAX];
        snprintf(rel, sizeof rel, "%s/ML_%08x.%s.bgyml", kinds[kind].folder, h, kinds[kind].type);
        const MlFile *have = ml_plan_get(p, rel);
        if (have && (have->n != n || memcmp(have->data, bytes, n))) continue;   /* (a name taken by other bytes) */
        if (!have) {
            uint8_t *copy = (uint8_t *)malloc(n);
            if (!copy) return free(bytes), p->oom = 1, 0;
            memcpy(copy, bytes, n);
            ml_plan_add(p, rel, copy, n, 0, 0, (uint32_t)(r32(n) + kinds[kind].size_base), what);
        }
        snprintf(ref, refcap, "Work/%.*s.gyml", (int)strlen(rel) - 6, rel);
        free(bytes);
        return 1;
    }
    free(bytes);
    return 0;
}

/* ---- the rig */

static void load_rig(MlPlan *p) {
    if (p->rig_loaded) return;
    p->rig_loaded = 1;
    BymlWNode *list = ml_plan_flat(p, RIG_LIST_MAIN);
    BymlWNode *paths = bymlw_get(list, "LightRigGroupSettingPathList");
    size_t entries = 0;
    for (size_t i = 0; i < bymlw_count(paths) && p->ngroups < ML_MAX_GROUPS; i++) {
        MlRigGroup *g = &p->groups[p->ngroups];
        const char *ref = bymlw_text(bymlw_at(paths, i));
        if (!ref || !ml_plan_ref_rel(ref, g->rel, sizeof g->rel)) continue;
        size_t n;
        uint8_t *d = p->src.file ? p->src.file(p->src.user, g->rel, &n) : NULL;
        if (!d) continue;
        g->root = tree_of(p, d, n);
        free(d);
        g->list = bymlw_get(g->root, "LightRigSettingList");
        if (!g->list || bymlw_type(g->list) != BYML_ARRAY) continue;
        g->orig_size = n, g->orig_entries = bymlw_count(g->list);
        entries += g->orig_entries;
        p->ngroups++;
    }
    long pool = 512;   /* (Main's Rig_ObjNum; read from the file when it has it) */
    BymlWNode *init = ml_plan_flat(p, POOL_PARAM);
    double v;
    if (init && bymlw_number(bymlw_get(init, "Rig_ObjNum"), &v) && v > 0 && v < 1e6) pool = (long)v;
    p->rig_free = pool - (long)entries - ML_RIG_MARGIN;
}

/* One entry of ours; `slot` 0 point, 1 spot. exclusive: IsEnableExclusiveBind */
static BymlWNode *new_entry(MlPlan *p, uint64_t instance, const char *bone, int slot, const char *ref, int has_type, uint32_t type) {
    BymlWNode *e = bymlw_dict(p->w);
    if (!e) return p->oom = 1, NULL;
    put_s(p, e, "BonePrefix", bone && *bone ? bone : "Root");
    ml_plan_put(p, e, "InstanceID", bymlw_u64(p->w, instance));
    put_b(p, e, "IsEnableExclusiveBind", 1);
    put_b(p, e, "IsExactMatchBoneName", 1);
    if (has_type) put_u32(p, e, "LightType", type);
    put_u32(p, e, "RefineType", H_INSTANCE);
    put_u32(p, e, slot ? "SpotLightRigHash" : "PointLightRigHash", ml_murmur3(ref, strlen(ref)));
    put_s(p, e, slot ? "SpotLightRigSetting" : "PointLightRigSetting", ref);
    return e;
}

static int rig_push(MlPlan *p, MlRigGroup *g, BymlWNode *entry) {
    if (!entry || p->rig_free <= 0) return 0;
    if (!bymlw_push(p->w, g->list, entry)) return p->oom = 1, 0;
    p->rig_free--, g->changed++;
    return 1;
}

typedef struct {
    MlObject *objects;
    size_t n;
    int loaded, ok;
} Objects;

static int cmp_object(const void *a, const void *b) {
    const MlObject *x = (const MlObject *)a, *y = (const MlObject *)b;
    return (x->hash > y->hash) - (x->hash < y->hash);
}

static int objects_load(MlPlan *p, const char *scene, Objects *o) {
    if (!o->loaded) {
        o->loaded = 1;
        o->ok = p->src.objects && p->src.objects(p->src.user, scene, &o->objects, &o->n);
        if (o->ok && o->n) qsort(o->objects, o->n, sizeof *o->objects, cmp_object);
    }
    return o->ok;
}

static const MlObject *object_find(const Objects *o, uint64_t hash) {
    size_t lo = 0, hi = o->n;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (o->objects[mid].hash == hash) return &o->objects[mid];
        if (o->objects[mid].hash < hash) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

static int finite3(const float *v) { return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]); }

static void light_values(const MlLight *l, Values *v, float *lost) {
    memset(v, 0, sizeof *v);
    v->spot = l->kind == ML_KIND_SPOT;
    ml_units_color(l->color, v->color);
    v->intensity = ml_units_intensity(l->intensity);
    v->radius = l->radius > 0.0f ? l->radius : 0.0f;
    v->near_fade = l->range > 0.0f ? l->range : 0.0f;   /* (the editor shows a spot's range as the game's SourceAttenuationDistance) */
    if (v->spot) ml_units_cone(l->inner, l->outer, &v->inner, &v->outer);
    ml_units_angles(l->direction, &v->latitude, &v->longitude, lost);
    memcpy(v->offset, l->position, sizeof v->offset);
}

static int light_ok(const MlLight *l, const char **why) {
    if (!l->enabled) return *why = "it is switched off in the editor", 0;
    if (l->kind == ML_KIND_RECT) return *why = "a rectangle light has no kind of its own in the game's light manager", 0;
    if (!finite3(l->position) || !finite3(l->direction) || !finite3(l->color) || !isfinite(l->intensity) || !isfinite(l->range) ||
        !isfinite(l->radius) || !isfinite(l->inner) || !isfinite(l->outer))
        return *why = "a value is not a finite number", 0;
    return 1;
}

/* ---- the scene's placement file (the world routes) */

typedef struct {
    BymlWNode *root;       /* the flattened placement file of the scene: Hash, GroupSetting */
    BymlWNode *groups;
    char name[80];
    unsigned added, changed;
    int ok, tried;
} Placement;

static int placement_open(MlPlan *p, const char *scene, Placement *pl) {
    char rel[ML_REL_MAX];
    if (pl->tried) return pl->ok;
    pl->tried = 1;
    snprintf(rel, sizeof rel, "Banc/GameBancParam/%s.game__banc__GameBancParam.bgyml", scene);
    BymlWNode *banc = ml_plan_flat(p, rel);
    if (!banc) {
        ml_plan_say(p, "feed: %s: the scene has no settings file (Banc/GameBancParam): its placed lights left out", scene);
        return 0;
    }
    const char *orig = ml_plan_str(banc, "LocationalLightScenePlacement");
    snprintf(pl->name, sizeof pl->name, "%s_ML", scene);
    if (*orig && ml_plan_ref_rel(orig, rel, sizeof rel)) pl->root = ml_plan_flat(p, rel);
    if (!pl->root) {   /* (a scene that names none, or whose file is not there: ours alone) */
        pl->root = bymlw_dict(p->w);
        if (!pl->root) return p->oom = 1, 0;
        ml_plan_put(p, pl->root, "Hash", bymlw_u32(p->w, ml_murmur3(pl->name, strlen(pl->name))));
    }
    pl->groups = bymlw_get(pl->root, "GroupSetting");
    if (!pl->groups || bymlw_type(pl->groups) != BYML_DICT) {
        pl->groups = bymlw_dict(p->w);
        ml_plan_put(p, pl->root, "GroupSetting", pl->groups);
    }
    return pl->ok = pl->groups != NULL;
}

static BymlWNode *placement_light(const Placement *pl, const char *group, const char *key) {
    BymlWNode *g = bymlw_get(pl->groups, group);
    return bymlw_get(bymlw_get(g, "PlacementSetting"), key);
}

static BymlWNode *our_group(MlPlan *p, Placement *pl) {
    BymlWNode *g = bymlw_get(pl->groups, OUR_GROUP);
    if (g) return bymlw_get(g, "PlacementSetting");
    g = bymlw_dict(p->w);
    BymlWNode *settings = bymlw_dict(p->w);
    if (!g || !settings) return p->oom = 1, NULL;
    BymlWNode *hash = bymlw_get(pl->root, "Hash");
    put_b(p, g, "EnableGroupOffset", 0);
    ml_plan_put(p, g, "Hash", bymlw_u32(p->w, hash ? (uint32_t)bymlw_bits(hash) : 0));
    ml_plan_put(p, g, "PlacementSetting", settings);
    ml_plan_put(p, pl->groups, OUR_GROUP, g);
    return settings;
}

/* ---- overrides */

static void apply_override(MlPlan *p, BymlWNode *setting, const MlOverride *o, int rig, int spot) {
    if (rig && (o->set & ML_SET_POSITION)) ml_plan_put(p, setting, "PositionOffset", ml_plan_vec(p, o->position, "X", "Y", "Z"));
    if (rig && (o->set & ML_SET_DIRECTION)) {
        float lat, lon, lost;
        ml_units_angles(o->direction, &lat, &lon, &lost);
        put_f(p, setting, "Latitude", lat), put_f(p, setting, "Longitude", lon);
    }
    if (o->set & ML_SET_COLOR) {
        float c[4];
        ml_units_color(o->color, c);
        ml_plan_put(p, setting, "Color", color_node(p, c));
        put_b(p, setting, "IsUseColorTemperature", 0);
    }
    /* (the editor shows a shipped light with the game's own numbers: Intensity, SourceAttenuationDistance as its range, SourceRadius) */
    if (o->set & ML_SET_INTENSITY) put_f(p, setting, "Intensity", o->intensity);
    if (spot && (o->set & ML_SET_RANGE)) put_f(p, setting, "SourceAttenuationDistance", o->range);
    if (o->set & ML_SET_RADIUS) put_f(p, setting, "SourceRadius", o->radius);
    if (spot && (o->set & ML_SET_INNER)) put_f(p, setting, "InnerAngle", o->inner);
    if (spot && (o->set & ML_SET_OUTER)) put_f(p, setting, "OuterAngle", o->outer);
    if (o->disabled) put_f(p, setting, "Intensity", 0.0f);   /* (the game's own "off" form: a setting whose Intensity is 0) */
}

static int override_needs_setting(const MlOverride *o) {
    return o->disabled || (o->set & (ML_SET_COLOR | ML_SET_INTENSITY | ML_SET_RANGE | ML_SET_RADIUS | ML_SET_INNER | ML_SET_OUTER));
}

static int override_ok(const MlOverride *o, const char **why) {
    if (!finite3(o->position) || !finite3(o->direction) || !finite3(o->color) || !isfinite(o->intensity) || !isfinite(o->range) ||
        !isfinite(o->radius) || !isfinite(o->inner) || !isfinite(o->outer))
        return *why = "a value is not a finite number", 0;
    return 1;
}

static int object_name_match(const char *actor_ref, const char *name) {   /* "Work/Actor/<name>.engine__actor__ActorParam.gyml" */
    const char *s = strrchr(actor_ref, '/');
    s = s ? s + 1 : actor_ref;
    const size_t n = strlen(name);
    return !strncmp(s, name, n) && s[n] == '.';
}

static void rig_edit(MlPlan *p, const char *scene, const MlOverride *o, Objects *objs) {
    const char *why = "";
    if (!override_ok(o, &why)) { skip(p, "feed: %s: override of %s: %s: left out", scene, o->key, why); return; }
    if (o->slot < 0 || o->slot > 1) { skip(p, "feed: %s: override of %s: an amplifier's settings are no light values: left out", scene, o->key); return; }
    load_rig(p);
    const int spot = o->slot == 1;
    const char *slot_key = spot ? "SpotLightRigSetting" : "PointLightRigSetting";
    uint64_t instance = 0;
    const char *actor = NULL;
    if (!strncmp(o->key, "instance:", 9)) instance = strtoull(o->key + 9, NULL, 16);
    else if (!strncmp(o->key, "actor:", 6)) actor = o->key + 6;
    if (!instance && !actor) { skip(p, "feed: %s: override of %s: only an entry of an instance or of an actor is edited: left out", scene, o->key); return; }
    unsigned matched = 0, made = 0;
    for (size_t gi = 0; gi < p->ngroups; gi++) {
        MlRigGroup *g = &p->groups[gi];
        for (size_t ei = 0, n = bymlw_count(g->list); ei < n; ei++) {
            BymlWNode *e = bymlw_at(g->list, ei);
            const char *ref = ml_plan_str(e, slot_key);
            if (!*ref || strcmp(ml_plan_str(e, "BonePrefix"), o->bone)) continue;
            BymlWNode *inst = bymlw_get(e, "InstanceID");
            if (instance ? !(inst && bymlw_bits(inst) == instance) : (inst || !object_name_match(ml_plan_str(e, "Actor"), actor))) continue;
            matched++;
            char rel[ML_REL_MAX], newref[ML_REL_MAX];
            BymlWNode *setting = ml_plan_ref_rel(ref, rel, sizeof rel) ? ml_plan_flat(p, rel) : NULL;
            if (!setting) {
                ml_plan_say(p, "feed: %s: override of %s: the setting file %s is not there: left out", scene, o->key, ref);
                continue;
            }
            apply_override(p, setting, o, 1, spot);
            char what[160];
            snprintf(what, sizeof what, "%s's override of %s", scene, o->key);
            if (!make_setting(p, spot ? K_RIG_SPOT : K_RIG_POINT, setting, what, newref, sizeof newref)) continue;
            if (instance) {   /* (this one entry is the instance's own: it names our setting now) */
                put_s(p, e, slot_key, newref);
                put_u32(p, e, spot ? "SpotLightRigHash" : "PointLightRigHash", ml_murmur3(newref, strlen(newref)));
                g->changed++, made++;
                p->st.fed[ML_ROUTE_RIG_EDIT][spot]++;
            } else {          /* (the actor's entry holds for every instance in every scene: this scene's instances get an entry each) */
                if (!objects_load(p, scene, objs)) {
                    ml_plan_say(p, "feed: %s: override of %s: the scene's placement lists cannot be read: left out", scene, o->key);
                    continue;
                }
                int type_has = 0;
                uint32_t type = 0;
                BymlWNode *lt = bymlw_get(e, "LightType");
                if (lt) type_has = 1, type = (uint32_t)bymlw_bits(lt);
                for (size_t k = 0; k < objs->n; k++) {
                    if (strcmp(objs->objects[k].actor, actor)) continue;
                    if (!rig_push(p, g, new_entry(p, objs->objects[k].hash, o->bone, spot, newref, type_has, type))) {
                        ml_plan_say(p, "feed: %s: override of %s: the rig pool has no room: object %016llx left out", scene, o->key,
                                    (unsigned long long)objs->objects[k].hash);
                        p->st.skipped++;
                        continue;
                    }
                    made++, p->st.fed[ML_ROUTE_RIG_EDIT][spot]++;
                }
            }
        }
    }
    if (!matched) ml_plan_say(p, "feed: %s: override of %s: no such entry in the rig lists: left out", scene, o->key), p->st.skipped++;
    else if (!made) p->st.skipped++;
}

/* ---- the user's lights */

static void rig_light(MlPlan *p, const char *scene, const MlLight *l, const Objects *objs) {
    if (!object_find(objs, l->object)) {
        skip(p, "feed: %s: light %s: object %016llx is not in the scene's placement lists: left out", scene, l->id, (unsigned long long)l->object);
        return;
    }
    load_rig(p);
    if (!p->ngroups) { skip(p, "feed: %s: light %s: the rig lists are not there: left out", scene, l->id); return; }
    ml_plan_say(p, "feed: %s: light %s is on a moving object (the dynamic list): a rig light, not live: a restart shows a change to it", scene, l->id);
    Values v;
    float lost;
    light_values(l, &v, &lost);
    char ref[ML_REL_MAX], what[160];
    snprintf(what, sizeof what, "%s's light %s", scene, l->id);
    if (!make_setting(p, v.spot ? K_RIG_SPOT : K_RIG_POINT, new_setting(p, &v, 1), what, ref, sizeof ref)) return;
    if (!rig_push(p, &p->groups[0], new_entry(p, l->object, l->bone, v.spot, ref, 1, v.spot ? H_SPOT : H_POINT))) {
        skip(p, "feed: %s: light %s: the rig pool has no room: left out", scene, l->id);
        return;
    }
    if (v.spot && lost > 0.05f) ml_plan_say(p, "feed: %s: light %s: the direction's x part (%.2f) cannot be kept: the game's angles turn about one axis", scene, l->id, (double)lost);
    p->st.fed[ML_ROUTE_RIG][v.spot]++;
}

/* ---- the placed lights and the spares of a scene: made at the start (to size the table) and again at every load of the map */

static const float SPARE_POS[3] = {0.0f, -10000.0f, 0.0f};   /* (a spare is far from everything until the editor writes its place) */

static void rotation_zyx(const float r[3], float m[9]) {   /* Rz * Ry * Rx, radians: the editor's convention for a placement's Rotate */
    const float cx = cosf(r[0]), sx = sinf(r[0]), cy = cosf(r[1]), sy = sinf(r[1]), cz = cosf(r[2]), sz = sinf(r[2]);
    m[0] = cz * cy, m[1] = cz * sy * sx - sz * cx, m[2] = cz * sy * cx + sz * sx;
    m[3] = sz * cy, m[4] = sz * sy * sx + cz * cx, m[5] = sz * sy * cx - cz * sx;
    m[6] = -sy, m[7] = cy * sx, m[8] = cy * cx;
}

static void mul3(const float m[9], const float v[3], float o[3]) {
    o[0] = m[0] * v[0] + m[1] * v[1] + m[2] * v[2], o[1] = m[3] * v[0] + m[4] * v[1] + m[5] * v[2], o[2] = m[6] * v[0] + m[7] * v[1] + m[8] * v[2];
}

/* A light's place and axis in the world: the world's own, or its object's (the placement's transform, the bone's rest pose first). 1 placed, 2 on an object of
   the dynamic list (a rig light's), 0 with the reason */
static int resolve_light(MlPlan *p, const MlLight *l, const MlObject *objs, size_t nobj, float pos[3], float dir[3], const char **why) {
    if (l->world) return memcpy(pos, l->position, 12), memcpy(dir, l->direction, 12), 1;
    const MlObject *o = NULL;
    for (size_t i = 0; i < nobj && !o; i++)
        if (objs[i].hash == l->object) o = &objs[i];
    if (!o) return *why = "its object is not in the scene's placement lists", 0;
    if (o->dynamic) return 2;
    float q[3], d[3];
    memcpy(q, l->position, 12), memcpy(d, l->direction, 12);
    if (l->bone[0] && strcmp(l->bone, "Root")) {   /* (Root has no pose: its rest pose is the identity) */
        float b[12];
        if (!p->src.bone || !p->src.bone(p->src.user, o->project, o->model, l->bone, b)) return *why = "its bone is not in the object's model", 0;
        const float *v = l->position, *w = l->direction;
        q[0] = b[0] * v[0] + b[1] * v[1] + b[2] * v[2] + b[3], q[1] = b[4] * v[0] + b[5] * v[1] + b[6] * v[2] + b[7], q[2] = b[8] * v[0] + b[9] * v[1] + b[10] * v[2] + b[11];
        d[0] = b[0] * w[0] + b[1] * w[1] + b[2] * w[2], d[1] = b[4] * w[0] + b[5] * w[1] + b[6] * w[2], d[2] = b[8] * w[0] + b[9] * w[1] + b[10] * w[2];
    }
    float m[9], r[3];
    rotation_zyx(o->rotate, m);
    q[0] *= o->scale[0], q[1] *= o->scale[1], q[2] *= o->scale[2];
    mul3(m, q, r);
    pos[0] = o->translate[0] + r[0], pos[1] = o->translate[1] + r[1], pos[2] = o->translate[2] + r[2];
    mul3(m, d, dir);
    return 1;
}

/* A slot's setting file: System/GameGraphics/LocationalLight{Spot,Point}Setting/ML_<scene>_<nn>; 0 when it does not fit the size reserved for it */
static int slot_setting(MlPlan *p, const char *scene, int slot, int spot, BymlWNode *tree, const char *what, char *ref, size_t cap) {
    const int kind = spot ? K_PLACED_SPOT : K_PLACED_POINT;
    size_t n;
    uint8_t *bytes = tree ? bymlw_write(tree, &n) : NULL;
    if (!bytes) return p->oom = 1, 0;
    if (n > SLOT_FILE_MAX) return free(bytes), 0;
    char rel[ML_REL_MAX];
    snprintf(rel, sizeof rel, "%s/ML_%s_%02d.%s.bgyml", kinds[kind].folder, scene, slot, kinds[kind].type);
    if (!ml_plan_add(p, rel, bytes, n, 0, 0, 0, what)) return 0;
    snprintf(ref, cap, "Work/%.*s.gyml", (int)strlen(rel) - 6, rel);
    return 1;
}

static BymlWNode *placed_entry(MlPlan *p, const float pos[3], const char *name, int spot, const char *ref, float lat, float lon) {
    BymlWNode *e = bymlw_dict(p->w);
    if (!e) return p->oom = 1, NULL;
    ml_plan_put(p, e, "Position", ml_plan_vec(p, pos, "X", "Y", "Z"));
    put_u32(p, e, "RandomHash", ml_name_hash(name));
    put_s(p, e, "SearchHash", name);
    if (spot) {
        put_s(p, e, "SpotLightSetting", ref);
        put_u32(p, e, "LightType", H_SPOT);
        put_f(p, e, "Latitude", lat), put_f(p, e, "Longitude", lon);
    } else {
        put_s(p, e, "PointLightSetting", ref);   /* (the plain point light: no LightType, as 26 of the game's have) */
    }
    return e;
}

static void spare_ref(int spot, char *ref, size_t cap) {
    snprintf(ref, cap, "Work/%s/ML_Spare%s.%s.gyml", kinds[spot ? K_PLACED_SPOT : K_PLACED_POINT].folder, spot ? "Spot" : "Point", kinds[spot ? K_PLACED_SPOT : K_PLACED_POINT].type);
}

/* An override of a light of the game's placement file: its setting is a slot of ours, its place and direction the entry's own keys */
static void placed_override(MlPlan *p, const char *scene, const MlOverride *o, Placement *pl, int *slot) {
    const char *why = "";
    if (!override_ok(o, &why)) { skip(p, "feed: %s: override of %s/%s: %s: left out", scene, o->group, o->key, why); return; }
    BymlWNode *e = placement_light(pl, o->group, o->key);
    if (!e) { skip(p, "feed: %s: override of %s/%s: no such placed light: left out", scene, o->group, o->key); return; }
    BymlWNode *lt = bymlw_get(e, "LightType");
    const uint32_t type = lt ? (uint32_t)bymlw_bits(lt) : H_POINT;
    if (type == H_AMPLIFIER) { skip(p, "feed: %s: override of %s/%s: an amplifier's settings are no light values: left out", scene, o->group, o->key); return; }
    const int spot = type == H_SPOT;
    const char *slot_key = spot ? "SpotLightSetting" : "PointLightSetting";
    if (override_needs_setting(o)) {
        const char *ref = ml_plan_str(e, slot_key);
        char rel[ML_REL_MAX], newref[ML_REL_MAX], what[160];
        BymlWNode *setting = *ref && ml_plan_ref_rel(ref, rel, sizeof rel) ? ml_plan_flat(p, rel) : NULL;
        if (!setting) { skip(p, "feed: %s: override of %s/%s: the setting file is not there: its values left out", scene, o->group, o->key); return; }
        if (*slot >= ML_SLOTS) { skip(p, "feed: %s: override of %s/%s: the %d setting slots of a kind are used: left out", scene, o->group, o->key, ML_SLOTS); return; }
        apply_override(p, setting, o, 0, spot);
        snprintf(what, sizeof what, "%s's override of %s/%s", scene, o->group, o->key);
        if (!slot_setting(p, scene, (*slot)++, spot, setting, what, newref, sizeof newref)) { skip(p, "feed: %s: override of %s/%s: its setting is too large for its slot: left out", scene, o->group, o->key); return; }
        put_s(p, e, slot_key, newref);
    }
    if (o->set & ML_SET_POSITION) ml_plan_put(p, e, "Position", ml_plan_vec(p, o->position, "X", "Y", "Z"));
    if (spot && (o->set & ML_SET_DIRECTION)) {
        float lat, lon, lost;
        ml_units_angles(o->direction, &lat, &lon, &lost);
        put_f(p, e, "Latitude", lat), put_f(p, e, "Longitude", lon);
    }
    p->st.fed[ML_ROUTE_WORLD_EDIT][spot]++;
}

int ml_scene_build(MlPlan *p, const char *scene, const MlSceneEdits *e, const MlObject *objs, size_t nobj, int keep, MlFile **files, size_t *nfiles) {
    BymlW *saved_w = p->w;
    MlFile *saved_files = p->files;
    const size_t saved_n = p->nfiles, saved_cap = p->capfiles;
    const MlStats saved_stats = p->st;
    const int saved_oom = p->oom;
    MlLog saved_log = p->log;
    if (!keep) p->log = NULL;
    p->w = bymlw_new();
    p->files = NULL, p->nfiles = 0, p->capfiles = 0, p->oom = 0;
    int ok = p->w != NULL;
    Placement pl = {0};
    if (ok && !(ok = placement_open(p, scene, &pl))) p->st.skipped++;
    unsigned lights = 0, overrides = 0;
    if (ok) {
        BymlWNode *group = our_group(p, &pl);
        int slot = 0;
        for (size_t i = 0; group && e && i < e->nlights; i++) {
            const MlLight *l = &e->lights[i];
            const char *why = "";
            if (!light_ok(l, &why)) {
                if (l->enabled) skip(p, "feed: %s: light %s: %s: left out", scene, l->id, why);
                else if (keep) ml_plan_say(p, "feed: %s: light %s: %s: not fed", scene, l->id, why);
                continue;
            }
            float pos[3], dir[3];
            const int where = resolve_light(p, l, objs, nobj, pos, dir, &why);
            if (where == 2) continue;   /* (a rig light: made at the start, ml_plan_scene) */
            if (!where) { skip(p, "feed: %s: light %s: %s: left out", scene, l->id, why); continue; }
            char name[ML_NAME_MAX], ref[ML_REL_MAX], what[160];
            if (strlen(l->id) > ML_ID_MAX || !ml_name_user(scene, l->id, name, sizeof name, NULL)) { skip(p, "feed: %s: light %s: its id is longer than %d characters: left out", scene, l->id, ML_ID_MAX); continue; }
            if (slot >= ML_MAX_WORLD_PER_SCENE) { skip(p, "feed: %s: light %s: %d lights of ours are the most a scene takes: left out", scene, l->id, ML_MAX_WORLD_PER_SCENE); continue; }
            if (bymlw_get(group, name)) { skip(p, "feed: %s: light %s: the id is taken: left out", scene, l->id); continue; }
            Values v;
            float lost;
            light_values(l, &v, &lost);
            ml_units_angles(dir, &v.latitude, &v.longitude, &lost);
            snprintf(what, sizeof what, "%s's light %s", scene, l->id);
            if (!slot_setting(p, scene, slot, v.spot, new_setting(p, &v, 0), what, ref, sizeof ref)) { skip(p, "feed: %s: light %s: its setting does not fit its slot: left out", scene, l->id); continue; }
            ml_plan_put(p, group, name, placed_entry(p, pos, name, v.spot, ref, v.latitude, v.longitude));
            slot++, lights++;
            p->st.fed[ML_ROUTE_WORLD][v.spot]++;
        }
        for (int spot = 0; group && spot < 2; spot++)
            for (int k = 0; k < ML_SPARES; k++) {
                char name[ML_NAME_MAX], ref[ML_REL_MAX];
                ml_name_spare(scene, spot, k, name, sizeof name, NULL);
                spare_ref(spot, ref, sizeof ref);
                ml_plan_put(p, group, name, placed_entry(p, SPARE_POS, name, spot, ref, 0.0f, 0.0f));
            }
        int oslot = ML_MAX_WORLD_PER_SCENE;
        for (size_t i = 0; e && i < e->noverrides; i++)
            if (e->overrides[i].source == ML_SRC_PLACED) placed_override(p, scene, &e->overrides[i], &pl, &oslot), overrides++;
        size_t n, groups = bymlw_count(pl.groups), total = 0;
        const char *gname;
        BymlWNode *g;
        for (size_t i = 0; bymlw_entry(pl.groups, i, &gname, &g); i++) total += bymlw_count(bymlw_get(g, "PlacementSetting"));
        uint8_t *bytes = bymlw_write(pl.root, &n);
        if (!bytes) ok = 0;
        else {
            char rel[ML_REL_MAX], what[200];
            snprintf(rel, sizeof rel, PLACEMENT_DIR "%s.game__gfx__LocationalLightScenePlacement.bgyml", pl.name);
            snprintf(what, sizeof what, "%s's own placement file: %u lights of ours, %d spares, %u changes (%zu groups, %zu lights in all)", scene, lights, 2 * ML_SPARES, overrides, groups, total);
            if (!ml_plan_add(p, rel, bytes, n, 0, 0, (uint32_t)(r32(n) + 5112 + 184 * (groups + total) + 4096), what)) ok = 0;   /* (the entry that holds it with some room) */
        }
        if (keep && lights + overrides) ml_plan_say(p, "feed: %s: %u placed lights and %u changes to placed lights (live: a map reload shows a saved edit)", scene, lights, overrides);
    }
    ok = ok && !p->oom;
    MlFile *made = p->files;
    size_t made_n = p->nfiles;
    const MlStats now = p->st;
    if (p->w) bymlw_free(p->w);
    p->w = saved_w, p->files = saved_files, p->nfiles = saved_n, p->capfiles = saved_cap, p->oom = saved_oom, p->log = saved_log;
    p->st = keep ? now : saved_stats;
    if (!ok) return ml_files_free(made, made_n), 0;
    *files = made, *nfiles = made_n;
    return 1;
}

void ml_files_free(MlFile *files, size_t n) {
    for (size_t i = 0; i < n; i++) free(files[i].data);
    free(files);
}

void ml_plan_scene(MlPlan *p, const char *scene, const MlSceneEdits *e) {
    p->st.scenes_read++;
    Objects objs = {0};
    int want_objects = 0;
    for (size_t i = 0; i < e->nlights; i++) want_objects |= !e->lights[i].world;
    if (want_objects) objects_load(p, scene, &objs);
    for (size_t i = 0; i < e->nlights; i++) {
        const MlLight *l = &e->lights[i];
        const char *why = "";
        if (l->world || !light_ok(l, &why)) continue;   /* (the placed ones are said by ml_scene_build) */
        const MlObject *o = objs.ok ? object_find(&objs, l->object) : NULL;
        if (o && o->dynamic) rig_light(p, scene, l, &objs);
    }
    for (size_t i = 0; i < e->noverrides; i++) {
        const MlOverride *o = &e->overrides[i];
        if (o->source == ML_SRC_RIG) rig_edit(p, scene, o, &objs);
        else if (o->source == ML_SRC_BAKED) {
            ml_plan_say(p, "feed: %s: override of a baked light: the game's baked list has no route a file can feed: left out", scene);
            p->st.skipped++;
        }
    }
    MlFile *files = NULL;
    size_t nf = 0;
    if (ml_scene_build(p, scene, e, objs.objects, objs.n, 1, &files, &nf)) ml_files_free(files, nf);
    if (e->ambient.mode == ML_AMBIENT_FIXED) ml_plan_ambient(p, scene, &e->ambient);
    else if (e->ambient.mode == ML_AMBIENT_SKY) {
        ml_plan_say(p, "feed: %s: ambient: sky_average has no parameter in the game's files: left out", scene);
        p->st.skipped++;
    }
    free(objs.objects);
}

/* ---- the plan */

MlPlan *ml_plan_new(const MlSource *src, MlLog log, void *log_user) {
    MlPlan *p = (MlPlan *)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->src = *src, p->log = log, p->log_user = log_user;
    p->w = bymlw_new();
    if (!p->w) return free(p), NULL;
    return p;
}

void ml_plan_free(MlPlan *p) {
    if (!p) return;
    for (size_t i = 0; i < p->nfiles; i++) free(p->files[i].data);
    free(p->files), free(p->own), free(p->res_entry);
    for (size_t i = 0; i < p->nscenes; i++) free(p->scenes[i]);
    free(p->scenes);
    ml_plan_ambient_free(p);
    bymlw_free(p->w);
    free(p);
}

static void scenes_load(MlPlan *p) {
    char **names = NULL;
    const int n = p->src.list ? p->src.list(p->src.user, "Banc/GameBancParam", &names) : 0;
    p->scenes = (char **)calloc((size_t)n + 1, sizeof *p->scenes);
    p->res_entry = (uint32_t *)calloc((size_t)n + 1, sizeof *p->res_entry);
    for (int i = 0; i < n && p->scenes && names && names[i]; i++) {
        const size_t len = strcspn(names[i], ".");
        p->scenes[p->nscenes] = (char *)malloc(len + 1);
        if (!p->scenes[p->nscenes]) break;
        memcpy(p->scenes[p->nscenes], names[i], len), p->scenes[p->nscenes][len] = 0;
        p->nscenes++;
    }
    for (int i = 0; i < n && names && names[i]; i++) free(names[i]);
    free(names);
}

/* the two spare settings every scene's spares name: Intensity 0 (a spare is switched on by a write in the game's memory) */
static int spare_settings(MlPlan *p) {
    for (int spot = 0; spot < 2; spot++) {
        Values v;
        memset(&v, 0, sizeof v);
        v.spot = spot, v.color[0] = v.color[1] = v.color[2] = v.color[3] = 1.0f, v.radius = 0.1f, v.near_fade = 1.0f, v.inner = 20.0f, v.outer = 40.0f;
        BymlWNode *t = new_setting(p, &v, 0);
        size_t n;
        uint8_t *bytes = t ? bymlw_write(t, &n) : NULL;
        if (!bytes) return p->oom = 1, 0;
        const int kind = spot ? K_PLACED_SPOT : K_PLACED_POINT;
        char rel[ML_REL_MAX];
        snprintf(rel, sizeof rel, "%s/ML_Spare%s.%s.bgyml", kinds[kind].folder, spot ? "Spot" : "Point", kinds[kind].type);
        ml_plan_add(p, rel, bytes, n, 0, 0, (uint32_t)(r32(n) + kinds[kind].size_base), spot ? "the spare spot's setting (intensity 0)" : "the spare point's setting (intensity 0)");
    }
    return 1;
}

/* every scene's placement file at its largest (48 lights with the longest ids, the spares) names the size to reserve, and the scene's settings file names the file */
static void reserve_scenes(MlPlan *p) {
    MlLight lights[ML_MAX_WORLD_PER_SCENE];
    memset(lights, 0, sizeof lights);
    for (int i = 0; i < ML_MAX_WORLD_PER_SCENE; i++) {
        MlLight *l = &lights[i];
        snprintf(l->id, sizeof l->id, "%.*s%04d", ML_ID_MAX - 4, "uuuuuuuuuuuuuuuuuuuuuuuu", i);
        l->kind = ML_KIND_SPOT, l->enabled = 1, l->world = 1, l->intensity = 1, l->range = 1, l->radius = 0.1f, l->inner = 20, l->outer = 40;
        l->direction[1] = -1, l->color[0] = l->color[1] = l->color[2] = 1;
    }
    MlSceneEdits dummy;
    memset(&dummy, 0, sizeof dummy);
    dummy.lights = lights, dummy.nlights = ML_MAX_WORLD_PER_SCENE;
    for (size_t i = 0; i < p->nscenes; i++) {
        MlFile *files = NULL;
        size_t nf = 0;
        if (!ml_scene_build(p, p->scenes[i], &dummy, NULL, 0, 0, &files, &nf)) continue;
        for (size_t k = 0; k < nf; k++)
            if (strstr(files[k].rel, PLACEMENT_DIR)) p->res_entry[i] = files[k].entry;
        ml_files_free(files, nf);
        if (!p->res_entry[i]) continue;
        char ref[ML_REL_MAX];
        snprintf(ref, sizeof ref, "Work/" PLACEMENT_DIR "%s_ML.game__gfx__LocationalLightScenePlacement.gyml", p->scenes[i]);
        ml_plan_own(p, p->scenes[i], ref, NULL);
    }
}

size_t ml_plan_scene_count(const MlPlan *p) { return p->nscenes; }
const char *ml_plan_scene_name(const MlPlan *p, size_t i) { return i < p->nscenes ? p->scenes[i] : ""; }

void ml_plan_reserved(const MlPlan *p, MlReserveFn fn, void *user) {
    for (size_t i = 0; i < p->nscenes; i++) {
        if (!p->res_entry[i]) continue;
        char rel[ML_REL_MAX];
        snprintf(rel, sizeof rel, PLACEMENT_DIR "%s_ML.game__gfx__LocationalLightScenePlacement.bgyml", p->scenes[i]);
        fn(user, rel, p->res_entry[i]);
        for (int spot = 0; spot < 2; spot++) {
            const int kind = spot ? K_PLACED_SPOT : K_PLACED_POINT;
            for (int nn = 0; nn < ML_SLOTS; nn++) {
                snprintf(rel, sizeof rel, "%s/ML_%s_%02d.%s.bgyml", kinds[kind].folder, p->scenes[i], nn, kinds[kind].type);
                fn(user, rel, (uint32_t)(r32(SLOT_FILE_MAX) + kinds[kind].size_base));
            }
        }
    }
}

int ml_plan_finish(MlPlan *p) {
    for (size_t gi = 0; gi < p->ngroups; gi++) {
        MlRigGroup *g = &p->groups[gi];
        if (!g->changed) continue;
        size_t n;
        uint8_t *bytes = bymlw_write(g->root, &n);
        if (!bytes) return p->oom = 1, 0;
        char what[160];
        snprintf(what, sizeof what, "rig group: %zu entries added, %u changed in all", bymlw_count(g->list) - g->orig_entries, g->changed);
        ml_plan_add(p, g->rel, bytes, n, 0, g->orig_size, (uint32_t)(r32(n) + 5096 + 160 * bymlw_count(g->list)), what);
    }
    if (!spare_settings(p)) return 0;
    scenes_load(p);
    reserve_scenes(p);
    if (!ml_plan_ambient_finish(p)) return 0;
    return !p->oom;
}

size_t ml_plan_count(const MlPlan *p) { return p->nfiles; }
const MlFile *ml_plan_file(const MlPlan *p, size_t i) { return i < p->nfiles ? &p->files[i] : NULL; }
const MlFile *ml_plan_find(const MlPlan *p, const char *rel) { return ml_plan_get((MlPlan *)p, rel); }
const MlStats *ml_plan_stats(const MlPlan *p) { return &p->st; }
