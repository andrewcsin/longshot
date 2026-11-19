/* (longshot) The map-lights feed's host side: host/map_lights.h. Two kinds of file are served.

   MADE AT THE START, from the maps folder's files and the game's own, in memory (host/map_lights_build.h): what the game reads once at its start or a
   scene's first entry: the rig group files and their settings, the palette pack, the world parameters, the scenes' settings files (Banc/GameBancParam), the
   spare settings. They are written, at their first open, to the game's cache/map-lights folder (never the maps folder: nothing made from the game is
   written where a user might share it) and served from there.

   MADE AT EVERY OPEN of what the game reads at each load of a map: the scene's placement file (its placed lights of ours, the spares) and the settings those
   lights name (slots ML_<scene>_<nn>). The scene's file in the maps folder is looked at when the placement file is
   opened (its size and time): when it changed it is read again and the files are made again from it, so a saved edit shows at the next load of the map, with
   no restart. A made file is written to cache/map-lights/dyn/<scene>-<generation>/..., a new path for each making: a file the game still has open is never
   written over.

   The size table is served with an entry for each file of the first kind and a reserve for the second (the placement file at its largest, 64 slots of each
   kind a scene): it is read at the start only, so nothing can be added later. It goes on top of the table the runtime would serve without the feed (a mod's,
   or the one the button prompts raised: host/prompts.c).

   THREADS. The planner runs once, on the thread that starts the game, before any game thread. After that the plan is used under one lock, by whoever opens a
   file of the second kind; the first kind has an interlocked state per file (0 not made, 1 being made, 2 made, 3 could not be made), as host/prompts.c's.
   The planner reads the game's files through the file layer, which asks this module for each path: a thread that is making files is answered "not ours" (it
   wants the game's own), so nothing here waits for itself. The map editor's worker (host/map_editor_data.c) owns oot_banc.c and oot_model.c's state once a map's
   name is known: this module uses them only at the start, before it exists, and keeps what it learned (the placed objects of a scene, a bone's rest pose). */
#include "map_lights.h"
#include "hos_atomic_file.h"
#include "hos_paths.h"
#include "map_lights_build.h"
#include "map_lights_files.h"
#include "map_lights_names.h"
#include "oot_banc.h"
#include "oot_model.h"
#include "oot_romfs.h"
#include "../gpu/vk/compat/longshot_env.h"
#include "zstd.h"   /* (third_party/zstd: nx2/build.py's ZSTD_HOST) */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

void hos_log(const char *fmt, ...);                                                       /* host/hos_main.c */
const char *hos_maps_dir(void);                                                          /* host/map_editor_data.c */
extern const char *hos_romfs_dir;                                                        /* host/nn_fs.c */
int hos_mods_file(const char *rel, char *out, size_t cap);                               /* host/mods.c */
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap);          /* host/prompts.c */

volatile int hos_map_lights_on;

#define SIZES_PREFIX "system/resource/resourcesizetable."
#define SIZES_SUFFIX ".rsizetable.zs"

typedef struct {
    char key[ML_REL_MAX];   /* lower case, '/' */
    const MlFile *file;
    volatile LONG state;
    char path[MAX_PATH];
} Served;

typedef struct {
    char key[ML_REL_MAX];
    volatile LONG state;
    char path[MAX_PATH];
} Table;

static MlPlan *plan;
static Served *served;
static size_t nserved;
static Table tables[2];

static void lower_key(const char *rel, char *out, size_t cap) {
    size_t i = 0;
    for (; rel[i] && i + 1 < cap; i++) {
        const char c = rel[i] == '\\' ? '/' : rel[i];
        out[i] = (char)tolower((unsigned char)c);
    }
    out[i] = 0;
}

/* ---- the planner's view of the game */

static _Thread_local int in_build;   /* this thread is making files: the file layer's questions to us are answered "not ours" */
static int booted;                   /* the start is over: the game's threads and the map editor's worker may run */
static SRWLOCK dyn_lock = SRWLOCK_INIT;

static uint8_t *src_file(void *user, const char *rel, size_t *n) {
    (void)user;
    return romfs_read(rel, n);   /* (a mod's file first, else the RomFS folder's) */
}

static uint8_t *src_unzs(void *user, const char *rel, const char *dict, size_t *n) {
    (void)user;
    size_t zn = 0;
    uint8_t *raw = romfs_read(rel, &zn), *out = NULL;
    if (!raw) return NULL;
    struct ZSTD_DDict_s *dd = dict ? romfs_dict(dict) : NULL;
    if (!dict || dd) out = romfs_unzstd(raw, zn, dd, n);
    if (dd) ZSTD_freeDDict((ZSTD_DDict *)dd);
    free(raw);
    return out;
}

static int src_list(void *user, const char *folder, char ***names) {
    (void)user;
    char pattern[MAX_PATH];
    if (!hos_romfs_dir || (size_t)snprintf(pattern, sizeof pattern, "%s/%s/*.bgyml", hos_romfs_dir, folder) >= sizeof pattern) return 0;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pattern, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    size_t n = 0, cap = 128;
    char **list = (char **)calloc(cap + 1, sizeof *list);
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (n == cap) {
            cap *= 2;
            char **q = (char **)realloc(list, (cap + 1) * sizeof *list);
            if (!q) break;
            list = q;
        }
        list[n++] = _strdup(fd.cFileName);
        list[n] = NULL;
    } while (list && FindNextFileA(f, &fd));
    FindClose(f);
    *names = list;
    return (int)n;
}

/* the placed objects of the scenes read at the start, kept: the scene's rebuilds at each open use them (oot_banc.c is the editor worker's after the start) */
typedef struct {
    char scene[80];
    MlObject *list;
    size_t n;
} ObjCache;
static ObjCache *ocache;
static size_t nocache;

static const ObjCache *ocache_find(const char *scene) {
    for (size_t i = 0; i < nocache; i++)
        if (!strcmp(ocache[i].scene, scene)) return &ocache[i];
    return NULL;
}

static int src_objects(void *user, const char *scene, MlObject **out, size_t *n) {
    (void)user;
    const ObjCache *c = ocache_find(scene);
    if (!c && booted) return 0;
    if (!c) {
        BancCounts counts;
        char why[200];
        if (!banc_load(scene, &counts, why, sizeof why)) {
            hos_log("map lights: %s: the placement lists cannot be read: %s", scene, why);
            return 0;
        }
        MlObject *list = (MlObject *)calloc(banc_count() + 1, sizeof *list);
        size_t k = 0;
        for (size_t i = 0; list && i < banc_count(); i++) {
            const BancEntry *e = banc_entry(i);
            if (!e || !e->actor || strlen(e->actor->name) >= sizeof list[k].actor) continue;
            list[k].hash = e->hash, list[k].dynamic = e->list == BANC_DYNAMIC;
            memcpy(list[k].translate, e->translate, 12), memcpy(list[k].rotate, e->rotate, 12), memcpy(list[k].scale, e->scale, 12);
            snprintf(list[k].actor, sizeof list[k].actor, "%s", e->actor->name);
            if (e->actor->project && e->actor->model && strlen(e->actor->project) < sizeof list[k].project && strlen(e->actor->model) < sizeof list[k].model)
                snprintf(list[k].project, sizeof list[k].project, "%s", e->actor->project), snprintf(list[k].model, sizeof list[k].model, "%s", e->actor->model);
            k++;
        }
        banc_free();
        if (!list) return 0;
        ObjCache *q = (ObjCache *)realloc(ocache, (nocache + 1) * sizeof *q);
        if (!q) return free(list), 0;
        ocache = q;
        snprintf(ocache[nocache].scene, sizeof ocache[nocache].scene, "%s", scene);
        ocache[nocache].list = list, ocache[nocache].n = k;
        c = &ocache[nocache++];
    }
    MlObject *copy = (MlObject *)malloc((c->n + 1) * sizeof *copy);
    if (!copy) return 0;
    memcpy(copy, c->list, c->n * sizeof *copy);
    *out = copy, *n = c->n;
    return 1;
}

/* a bone's rest pose: read at the start (oot_model.c is not for two threads), kept for the later makings */
typedef struct {
    char key[200];
    float world[12];
    int found;
} BoneCache;
static BoneCache *bcache;
static size_t nbcache;

static int src_bone(void *user, const char *project, const char *model, const char *bone, float world[12]) {
    (void)user;
    char key[200];
    snprintf(key, sizeof key, "%s|%s|%s", project, model, bone);
    for (size_t i = 0; i < nbcache; i++)
        if (!strcmp(bcache[i].key, key)) return bcache[i].found ? (memcpy(world, bcache[i].world, 48), 1) : 0;
    if (booted) return 0;   /* (a bone nobody asked for at the start: a restart) */
    BoneCache c;
    memset(&c, 0, sizeof c);
    snprintf(c.key, sizeof c.key, "%s", key);
    char why[160];
    ModelFile *m = model_load(project, model, why, sizeof why);
    for (int i = 0; m && i < model_bone_count(m); i++) {
        const ModelBone *b = model_bone(m, i);
        if (b && !strcmp(b->name, bone)) c.found = 1, memcpy(c.world, b->world, 48);
    }
    if (m) model_free(m);
    BoneCache *q = (BoneCache *)realloc(bcache, (nbcache + 1) * sizeof *q);
    if (!q) return 0;
    bcache = q, bcache[nbcache++] = c;
    if (c.found) memcpy(world, c.world, 48);
    return c.found;
}

static void plan_log(void *user, const char *line) {
    (void)user;
    hos_log("map lights: %s", line);
}

/* ---- the maps folder */

typedef struct {
    char scene[80];
    MlSceneEdits edits;
} Scene;

static int cmp_scene(const void *a, const void *b) { return strcmp(((const Scene *)a)->scene, ((const Scene *)b)->scene); }

static int scene_name_ok(const char *name, size_t len) {
    if (!len || len >= sizeof(((Scene *)0)->scene)) return 0;
    for (size_t i = 0; i < len; i++)
        if (!isalnum((unsigned char)name[i]) && name[i] != '_') return 0;
    return 1;
}

static uint8_t *read_small(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");   /* (a UTF-8 path) */
    if (!f) return NULL;
    uint8_t *d = NULL;
    long len = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    if (len >= 0 && len <= (8L << 20) && !fseek(f, 0, SEEK_SET) && (d = (uint8_t *)malloc((size_t)len + 1)) && fread(d, 1, (size_t)len, f) != (size_t)len)
        free(d), d = NULL;
    fclose(f);
    if (d) d[len] = 0, *n = (size_t)len;
    return d;
}

/* the scenes of the maps folder that have something to feed, by name; *skipped the files that could not be read */
static Scene *read_scenes(const char *dir, size_t *count, unsigned *skipped, unsigned *empty) {
    char pattern[MAX_PATH];
    *count = 0, *skipped = 0, *empty = 0;
    if ((size_t)snprintf(pattern, sizeof pattern, "%s/*.json", dir) >= sizeof pattern) return NULL;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pattern, &fd);
    if (f == INVALID_HANDLE_VALUE) {
        hos_log("map lights: no scene files in %s", dir);
        return NULL;
    }
    Scene *list = NULL;
    size_t cap = 0;
    do {
        const size_t len = strlen(fd.cFileName) - 5;   /* (".json") */
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !scene_name_ok(fd.cFileName, len)) continue;
        char path[MAX_PATH], why[240] = "";
        snprintf(path, sizeof path, "%s/%s", dir, fd.cFileName);
        size_t n;
        uint8_t *text = read_small(path, &n);
        Scene s;
        memset(&s, 0, sizeof s);
        memcpy(s.scene, fd.cFileName, len);
        if (!text || !ml_json_parse((const char *)text, n, &s.edits, why, sizeof why)) {
            hos_log("map lights: %s: %s: the scene is skipped", fd.cFileName, text ? why : "could not be read");
            (*skipped)++;
            free(text);
            continue;
        }
        free(text);
        const int fixed = s.edits.ambient.mode != ML_AMBIENT_PALETTE;
        if (!s.edits.nlights && !s.edits.noverrides && !fixed) {
            ml_json_free(&s.edits);
            (*empty)++;
            continue;
        }
        if (*count == cap) {
            cap = cap ? cap * 2 : 8;
            Scene *q = (Scene *)realloc(list, cap * sizeof *q);
            if (!q) {
                ml_json_free(&s.edits);
                break;
            }
            list = q;
        }
        list[(*count)++] = s;
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    if (*count > 1) qsort(list, *count, sizeof *list, cmp_scene);
    return list;
}

/* ---- the cache */

static int cache_dir(char *out, size_t cap) {
    char path[MAX_PATH];
    const DWORD len = hos_game_path_a(path, MAX_PATH);
    char *slash = len ? (strrchr(path, 92) ? strrchr(path, 92) : strrchr(path, 47)) : NULL;   /* (linux: '/') */
    if (!slash) return 0;
    slash[1] = 0;
    if (snprintf(out, cap, "%scache", path) >= (int)cap) return 0;
    CreateDirectoryA(out, NULL);
    if (snprintf(out, cap, "%scache/map-lights", path) >= (int)cap) return 0;
    CreateDirectoryA(out, NULL);
    const DWORD a = GetFileAttributesA(out);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static void make_parents(const char *path, size_t from) {
    char tmp[MAX_PATH];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + from; *p; p++)
        if (*p == '/' || *p == '\\') {
            const char c = *p;
            *p = 0;
            CreateDirectoryA(tmp, NULL);
            *p = c;
        }
}

/* the bytes of a served file into the cache at rel ("<cache>/<rel>"); 1 when written */
static int cache_write(const char *rel, const uint8_t *data, size_t n, char *out, size_t cap) {
    char dir[MAX_PATH];
    if (!cache_dir(dir, sizeof dir) || (size_t)snprintf(out, cap, "%s/%s", dir, rel) >= cap) return 0;
    make_parents(out, strlen(dir) + 1);
    return hos_atomic_write(out, data, n);
}

/* ---- serving */

static void serve_file(Served *s) {
    const MlFile *f = s->file;
    size_t n = f->n;
    uint8_t *frame = NULL;
    const uint8_t *bytes = f->data;
    if (f->zs) {
        frame = ml_zstd_raw(f->data, f->n, &n);
        bytes = frame;
    }
    const int ok = bytes && cache_write(f->rel, bytes, n, s->path, sizeof s->path);
    if (ok) hos_log("map lights: %s: %s (%zu -> %zu bytes%s)", f->rel, f->what, f->old_n, f->n, f->old_n ? "" : ", a new file");
    else hos_log("map lights: %s: could not be written to the cache: the game's own file is used", f->rel);
    free(frame);
    InterlockedExchange(&s->state, ok ? 2 : 3);
}

/* the resource size table as the runtime would serve it without us: the base's decoded bytes, malloc'd */
static uint8_t *table_base(const char *rel, const char *key, size_t *n) {
    char path[MAX_PATH], mod[MAX_PATH];
    const char *from = NULL;
    if (hos_mods_file(key, mod, sizeof mod)) from = hos_prompts_romfs(key, mod, path, sizeof path) ? path : mod;   /* (a mod's, with the prompts' sizes merged in) */
    else if (hos_prompts_romfs(key, NULL, path, sizeof path)) from = path;
    size_t zn;
    char own[MAX_PATH];   /* (the game's own file by its path: romfs_read would come back here) */
    if (!from && hos_romfs_dir && (size_t)snprintf(own, sizeof own, "%s/%s", hos_romfs_dir, rel) < sizeof own) from = own;
    uint8_t *raw = from ? romfs_read_path(from, &zn) : NULL;
    uint8_t *out = raw ? romfs_unzstd(raw, zn, NULL, n) : NULL;
    free(raw);
    return out;
}

typedef struct {
    MlSizeEntry *v;
    size_t n, cap;
} Wants;

static void wants_add(void *user, const char *rel, uint32_t entry) {
    Wants *w = (Wants *)user;
    if (w->n == w->cap) {
        const size_t cap = w->cap ? w->cap * 2 : 1024;
        MlSizeEntry *q = (MlSizeEntry *)realloc(w->v, cap * sizeof *q);
        if (!q) return;
        w->v = q, w->cap = cap;
    }
    char *copy = _strdup(rel);
    if (!copy) return;
    w->v[w->n].path = copy, w->v[w->n].size = entry, w->n++;
}

static void serve_table(Table *t, const char *rel) {
    size_t n = 0, out_n = 0, frame_n = 0;
    unsigned raised = 0, added = 0;
    const ULONGLONG t0 = GetTickCount64();
    Wants w = {0};
    for (size_t i = 0; i < ml_plan_count(plan); i++)
        if (ml_plan_file(plan, i)->entry) wants_add(&w, ml_plan_file(plan, i)->rel, ml_plan_file(plan, i)->entry);
    const size_t made = w.n;
    ml_plan_reserved(plan, wants_add, &w);   /* (what the files made at each open may need: the table is read at the start only) */
    uint8_t *base = table_base(rel, t->key, &n), *edited = NULL, *frame = NULL;
    int ok = base && ml_restbl_edit(base, n, w.v, w.n, &edited, &out_n, &raised, &added);
    frame = ok ? ml_zstd_raw(edited, out_n, &frame_n) : NULL;
    ok = frame && cache_write("rsizetable.zs", frame, frame_n, t->path, sizeof t->path);
    if (ok) hos_log("map lights: %s: %u entries raised, %u added (%zu for files made at the start, %zu reserved for the files made at each open): %zu -> %zu bytes, %llu ms",
                    rel, raised, added, made, w.n - made, n, out_n, (unsigned long long)(GetTickCount64() - t0));
    else hos_log("map lights: %s: the table cannot take our entries (%s): the files of ours that are larger than the game's entry are dropped by the game", rel,
                 base ? "it is not a table as the game's or not writable" : "it could not be read");
    for (size_t i = 0; i < w.n; i++) free((void *)w.v[i].path);
    free(w.v), free(base), free(edited), free(frame);
    InterlockedExchange(&t->state, ok ? 2 : 3);
}

/* ---- the files made at every open */

typedef struct {
    char scene[80];
    uint64_t stamp;         /* the scene file's size and time when it was last read (0: none) */
    uint64_t bad_stamp;     /* a stamp whose file could not be read, said once */
    MlSceneEdits edits;
    int have_edits, built;
    MlFile *files;
    size_t nfiles;
    char (*paths)[MAX_PATH];   /* where each made file was written ("" not yet) */
    unsigned gen;
} DynScene;

static DynScene *dyn;      /* (dyn_lock's) */
static size_t ndyn;

static uint64_t stamp_of(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return ((uint64_t)st.st_size << 32) ^ (uint64_t)st.st_mtime ^ 1;
}

static void dyn_forget(DynScene *d) {
    ml_files_free(d->files, d->nfiles);
    free(d->paths);
    d->files = NULL, d->paths = NULL, d->nfiles = 0;
}

/* looks at the scene's file in the maps folder and makes the files again when it changed (dyn_lock held) */
static void dyn_refresh(DynScene *d) {
    char path[MAX_PATH];
    if ((size_t)snprintf(path, sizeof path, "%s/%s.json", hos_maps_dir(), d->scene) >= sizeof path) return;
    const uint64_t stamp = stamp_of(path);
    if (d->built && stamp == d->stamp) return;
    const ULONGLONG t0 = GetTickCount64();
    MlSceneEdits fresh;
    memset(&fresh, 0, sizeof fresh);
    int have = 0;
    if (stamp) {
        char why[240] = "";
        size_t n;
        uint8_t *text = read_small(path, &n);
        have = text && ml_json_parse((const char *)text, n, &fresh, why, sizeof why);
        free(text);
        if (!have && stamp != d->bad_stamp) {
            hos_log("map lights: %s.json: %s: %s", d->scene, text || n ? why : "could not be read", d->built ? "the last good state is kept" : "the scene has the spares alone");
            d->bad_stamp = stamp;
        }
        if (!have && d->built) {
            d->stamp = stamp;   /* (not looked at again until the file changes) */
            return;
        }
    }
    const ObjCache *oc = ocache_find(d->scene);
    if (have && !oc && fresh.nlights && stamp != d->bad_stamp)
        hos_log("map lights: %s: its placed objects were not read at the start (no scene file then): a light on an object needs a restart", d->scene);
    MlFile *files = NULL;
    size_t nf = 0;
    in_build = 1;
    const int ok = ml_scene_build(plan, d->scene, have ? &fresh : NULL, oc ? oc->list : NULL, oc ? oc->n : 0, 1, &files, &nf);
    in_build = 0;
    if (!ok) {
        hos_log("map lights: %s: the files could not be made: the game's own are used", d->scene);
        if (have) ml_json_free(&fresh);
        d->stamp = stamp, d->built = 1;
        return;
    }
    dyn_forget(d);
    if (d->have_edits) ml_json_free(&d->edits);
    d->edits = fresh, d->have_edits = have;
    d->files = files, d->nfiles = nf, d->stamp = stamp, d->built = 1, d->gen++;
    d->paths = (char (*)[MAX_PATH])calloc(nf ? nf : 1, sizeof *d->paths);
    hos_log("map lights: %s: %s: %zu files made (%llu ms)", d->scene, stamp ? (d->gen > 1 ? "the scene file changed" : "the scene file read") : "no scene file", nf,
            (unsigned long long)(GetTickCount64() - t0));
}

static DynScene *dyn_get(const char *scene) {
    for (size_t i = 0; i < ndyn; i++)
        if (!strcmp(dyn[i].scene, scene)) return &dyn[i];
    DynScene *q = (DynScene *)realloc(dyn, (ndyn + 1) * sizeof *q);
    if (!q) return NULL;
    dyn = q;
    memset(&dyn[ndyn], 0, sizeof dyn[ndyn]);
    snprintf(dyn[ndyn].scene, sizeof dyn[ndyn].scene, "%s", scene);
    return &dyn[ndyn++];
}

static int same_rel(const char *a, const char *b) {
    for (;; a++, b++) {
        if (tolower((unsigned char)(*a == '\\' ? '/' : *a)) != tolower((unsigned char)(*b == '\\' ? '/' : *b))) return 0;
        if (!*a) return 1;
    }
}

/* which scene a file of the second kind is the placement file or a slot setting of */
static int dyn_classify(const char *key, const char *rel, char *scene, size_t cap) {
    static const char place_dir[] = "system/gamegraphics/locationallightsceneplacement/";
    static const char place_end[] = "_ml.game__gfx__locationallightsceneplacement.bgyml";
    static const char spot_dir[] = "system/gamegraphics/locationallightspotsetting/ml_";
    static const char point_dir[] = "system/gamegraphics/locationallightpointsetting/ml_";
    const size_t kn = strlen(key);
    size_t from = 0, to = 0;
    if (!strncmp(key, place_dir, sizeof place_dir - 1) && kn > sizeof place_dir + sizeof place_end && !strcmp(key + kn - (sizeof place_end - 1), place_end)) {
        from = sizeof place_dir - 1, to = kn - (sizeof place_end - 1);
    } else {
        const int spot = !strncmp(key, spot_dir, sizeof spot_dir - 1);
        if (!spot && strncmp(key, point_dir, sizeof point_dir - 1)) return 0;
        const char *end = spot ? ".game__gfx__locationallightspotsetting.bgyml" : ".game__gfx__locationallightpointsetting.bgyml";
        const size_t en = strlen(end);
        if (kn < en || strcmp(key + kn - en, end)) return 0;
        from = (spot ? sizeof spot_dir : sizeof point_dir) - 1;   /* (after "ml_") */
        to = kn - en;
        if (to < from + 3 || key[to - 3] != '_' || !isdigit((unsigned char)key[to - 2]) || !isdigit((unsigned char)key[to - 1])) return 0;
        to -= 3;
    }
    if (to <= from || to - from >= cap) return 0;
    memcpy(scene, rel + from, to - from), scene[to - from] = 0;
    return 1;
}

static int dyn_serve(const char *rel, const char *key, char *out, size_t cap) {
    char scene[80];
    if (key[0] != 's' || !dyn_classify(key, rel, scene, sizeof scene)) return 0;
    int result = 0;
    AcquireSRWLockExclusive(&dyn_lock);
    DynScene *d = dyn_get(scene);
    if (d) dyn_refresh(d);
    for (size_t k = 0; d && k < d->nfiles && !result; k++) {
        const MlFile *f = &d->files[k];
        if (!same_rel(f->rel, rel)) continue;
        if (!d->paths[k][0]) {
            size_t n = f->n;
            uint8_t *frame = f->zs ? ml_zstd_raw(f->data, f->n, &n) : NULL;
            char where[ML_REL_MAX + 100];
            snprintf(where, sizeof where, "dyn/%s-%u/%s", d->scene, d->gen, f->rel);
            if (!cache_write(where, frame ? frame : f->data, n, d->paths[k], sizeof d->paths[k])) d->paths[k][0] = 0;
            else hos_log("map lights: %s: %s (%zu bytes)", f->rel, f->what, f->n);
            free(frame);
        }
        if (d->paths[k][0]) snprintf(out, cap, "%s", d->paths[k]), result = 1;
    }
    ReleaseSRWLockExclusive(&dyn_lock);
    return result;
}

int hos_map_lights_romfs(const char *rel, char *out, size_t cap) {
    if (!hos_map_lights_on || in_build) return 0;
    char key[ML_REL_MAX];
    lower_key(rel, key, sizeof key);
    const size_t kn = strlen(key);
    if (!strncmp(key, SIZES_PREFIX, sizeof SIZES_PREFIX - 1) && kn > sizeof SIZES_SUFFIX && !strcmp(key + kn - (sizeof SIZES_SUFFIX - 1), SIZES_SUFFIX)) {
        static SRWLOCK tlock = SRWLOCK_INIT;
        Table *t = NULL;
        AcquireSRWLockExclusive(&tlock);
        for (int i = 0; i < 2 && !t; i++) {   /* (a table is made for the first two names asked: the game has one) */
            if (!tables[i].key[0]) snprintf(tables[i].key, sizeof tables[i].key, "%s", key);
            if (!strcmp(tables[i].key, key)) t = &tables[i];
        }
        ReleaseSRWLockExclusive(&tlock);
        if (!t) return 0;
        if (InterlockedCompareExchange(&t->state, 1, 0) == 0) {
            in_build = 1;
            serve_table(t, rel);
            in_build = 0;
        }
        while (t->state == 1) Sleep(1);
        if (t->state != 2) return 0;
        snprintf(out, cap, "%s", t->path);
        return 1;
    }
    size_t lo = 0, hi = nserved;
    while (lo < hi) {   /* (served is sorted by key) */
        const size_t mid = (lo + hi) / 2;
        const int c = strcmp(served[mid].key, key);
        if (!c) {
            Served *s = &served[mid];
            if (InterlockedCompareExchange(&s->state, 1, 0) == 0) serve_file(s);
            while (s->state == 1) Sleep(1);
            if (s->state != 2) return 0;
            snprintf(out, cap, "%s", s->path);
            return 1;
        }
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return dyn_serve(rel, key, out, cap);
}

static int cmp_served(const void *a, const void *b) { return strcmp(((const Served *)a)->key, ((const Served *)b)->key); }

/* the files an earlier start left in the cache's dyn folder: gone (the folder is the game's own, only ever ours) */
static void remove_tree(const char *dir) {
    char pattern[MAX_PATH];
    if ((size_t)snprintf(pattern, sizeof pattern, "%s/*", dir) >= sizeof pattern) return;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pattern, &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            char sub[MAX_PATH];
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..") || (size_t)snprintf(sub, sizeof sub, "%s/%s", dir, fd.cFileName) >= sizeof sub) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(sub);
            else DeleteFileA(sub);
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
    RemoveDirectoryA(dir);
}

void hos_map_lights_init(void) {
    const char *dir = hos_maps_dir();
    size_t count;
    unsigned skipped, empty;
    Scene *scenes = read_scenes(dir, &count, &skipped, &empty);
    char cache[MAX_PATH], old[MAX_PATH];
    if (cache_dir(cache, sizeof cache) && (size_t)snprintf(old, sizeof old, "%s/dyn", cache) < sizeof old) remove_tree(old);
    const MlSource src = {NULL, src_file, src_unzs, src_list, src_objects, src_bone};
    const ULONGLONG t0 = GetTickCount64();
    in_build = 1;
    plan = ml_plan_new(&src, plan_log, NULL);
    for (size_t i = 0; plan && i < count; i++) ml_plan_scene(plan, scenes[i].scene, &scenes[i].edits);
    const int whole = plan && ml_plan_finish(plan);
    in_build = 0;
    size_t emissive = 0;
    for (size_t i = 0; i < count; i++) emissive += scenes[i].edits.nemissive, ml_json_free(&scenes[i].edits);
    free(scenes);
    if (emissive) hos_log("map lights: %zu emissive entries read: they are data for ray tracing only (how much light a surface casts), not used by the game's renderer: no model or material is changed", emissive);
    if (!whole || !ml_plan_count(plan)) {
        const MlStats *st = plan ? ml_plan_stats(plan) : NULL;
        hos_log("map lights: %zu scene files read, %u left out: %s: the game is not changed", count, st ? st->skipped : 0,
                whole ? "no file to serve" : "the plan could not be made (out of memory)");
        ml_plan_free(plan), plan = NULL;
        return;
    }
    served = (Served *)calloc(ml_plan_count(plan), sizeof *served);
    if (!served) {
        hos_log("map lights: out of memory: the game is not changed");
        return;
    }
    for (size_t i = 0; i < ml_plan_count(plan); i++) {
        const MlFile *f = ml_plan_file(plan, i);
        lower_key(f->rel, served[nserved].key, sizeof served[nserved].key);
        served[nserved++].file = f;
    }
    qsort(served, nserved, sizeof *served, cmp_served);
    const MlStats *st = ml_plan_stats(plan);
    hos_log("map lights: %zu scenes of the game (the spares in each: %d spots and %d points), %u scene files read (%u unreadable, %u with nothing to feed): fed as placed lights %u spots %u points, "
            "on moving objects (rig, not live) %u spots %u points, edits of shipped lights on objects %u and in the world %u, ambient in %u scenes; %u left out; %zu files made at the start "
            "(%llu ms)",
            ml_plan_scene_count(plan), ML_SPARES, ML_SPARES, st->scenes_read, skipped, empty, st->fed[ML_ROUTE_WORLD][1], st->fed[ML_ROUTE_WORLD][0], st->fed[ML_ROUTE_RIG][1], st->fed[ML_ROUTE_RIG][0],
            st->fed[ML_ROUTE_RIG_EDIT][0] + st->fed[ML_ROUTE_RIG_EDIT][1], st->fed[ML_ROUTE_WORLD_EDIT][0] + st->fed[ML_ROUTE_WORLD_EDIT][1], st->ambient_scenes, st->skipped, nserved,
            (unsigned long long)(GetTickCount64() - t0));
    booted = 1;
    hos_map_lights_on = 1;
}
