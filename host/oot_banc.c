/* (longshot) A map's placed objects for the map editor: host/oot_banc.h. The files and what is in them are in
   docs/map-data.md: the scene's settings (Banc/GameBancParam, a BYML with $parent), the two placement lists (Banc/<Location>/
   <Scene>_Static and _Dynamic.bcett.byml.zs: a zstd frame made with a dictionary of Pack/ZsDic.pack.zs, a BYML inside) and,
   for each actor a list names, its pack (Pack/Actor/<Actor>.pack.zs: a SARC of parameter files) up to its model. */
#include "oot_banc.h"
#include "oot_byml.h"
#include "oot_romfs.h"
#include "zstd.h"   /* (third_party/zstd: nx2/build.py's ZSTD_HOST) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int heart_sarc_find(const uint8_t *d, size_t n, const char *name, size_t *start, size_t *end);   /* (host/oot_heart_containers.c) */

/* ---- strings kept for the table: chunks, freed together */

typedef struct Chunk {
    struct Chunk *next;
    size_t used, cap;
    char data[];
} Chunk;

static struct {
    char scene[80];
    BancSettings settings;
    BancEntry *entries;
    size_t n, cap;
    const char **gyaml;   /* (each entry's actor name while the table is built) */
    uint32_t *by_hash;    /* (entry indices, by hash, then index) */
    BancActor *actors;
    size_t actor_n;
    Chunk *pool;
} T;

static char *pool_dup(const char *s, size_t len) {
    if (!T.pool || T.pool->cap - T.pool->used <= len) {
        const size_t cap = len + 1 > 65536 ? len + 1 : 65536;
        Chunk *c = malloc(sizeof *c + cap);
        if (!c) return NULL;
        c->next = T.pool, c->used = 0, c->cap = cap;
        T.pool = c;
    }
    char *at = T.pool->data + T.pool->used;
    memcpy(at, s, len);
    at[len] = 0;
    T.pool->used += len + 1;
    return at;
}

void banc_free(void) {
    for (Chunk *c = T.pool, *next; c; c = next) next = c->next, free(c);
    free(T.entries), free(T.gyaml), free(T.by_hash), free(T.actors);
    memset(&T, 0, sizeof T);
}

/* ---- a file and the ones it names with $parent: the nearest file that has a value gives it */

#define CHAIN_MAX 16
typedef struct {
    Byml b[CHAIN_MAX];
    uint8_t *own[CHAIN_MAX];   /* (the buffer of a file read on its own) */
    int n;
} Chain;

static void chain_free(Chain *c) {
    for (int i = 0; i < c->n; i++) free(c->own[i]);
    c->n = 0;
}

/* d as the next file of the chain (own: a buffer to free with it, or NULL); 0, and own freed, when it is none or the chain is full */
static int chain_push(Chain *c, const uint8_t *d, size_t n, uint8_t *own) {
    if (c->n >= CHAIN_MAX || !byml_open(&c->b[c->n], d, n)) {
        free(own);
        return 0;
    }
    c->own[c->n++] = own;
    return 1;
}

/* The newest file's $parent as a file of its kind in the RomFS or in a pack: "Work/Banc/X.type.gyml" is "Banc/X.type.bgyml" */
static int chain_parent(const Chain *c, char *out, size_t cap) {
    const Byml *b = &c->b[c->n - 1];
    BymlNode v;
    size_t len;
    const char *s;
    if (!byml_get(b, byml_root(b), "$parent", &v) || !(s = byml_string(b, v, &len))) return 0;
    if (*s == '?') s++, len--;
    if (!strncmp(s, "Work/", 5)) s += 5, len -= 5;
    if (len < 5 || strcmp(s + len - 5, ".gyml") || len + 2 > cap) return 0;
    memcpy(out, s, len - 5);
    memcpy(out + len - 5, ".bgyml", 7);
    return 1;
}

/* The value of key1 (and its key2 when given), from the nearest file that has it whole */
static int chain_node(const Chain *c, const char *key1, const char *key2, int *file, BymlNode *out) {
    for (int i = 0; i < c->n; i++) {
        const Byml *b = &c->b[i];
        BymlNode v;
        if (!byml_get(b, byml_root(b), key1, &v) || (key2 && !byml_get(b, v, key2, &v))) continue;
        *file = i, *out = v;
        return 1;
    }
    return 0;
}

static const char *chain_string(const Chain *c, const char *key1, const char *key2, size_t *len) {
    int file;
    BymlNode v;
    return chain_node(c, key1, key2, &file, &v) ? byml_string(&c->b[file], v, len) : NULL;
}

/* the chain of the RomFS file rel: 1 whole, 0 a file of it is not there or not a BYML */
static int romfs_chain(Chain *c, const char *rel) {
    char name[300];
    snprintf(name, sizeof name, "%s", rel);
    for (;;) {
        size_t n;
        uint8_t *d = romfs_read(name, &n);
        if (!d || !chain_push(c, d, n, d)) return 0;
        if (!chain_parent(c, name, sizeof name)) return 1;
    }
}

/* the chain of the parameter file first in the pack (d, n bytes of SARC): 1 whole (a parent that is not in the pack ends it),
   0 the first file is not in the pack, -1 a file of it is not a BYML */
static int pack_chain(Chain *c, const uint8_t *d, size_t n, const char *first) {
    char name[300];
    snprintf(name, sizeof name, "%s", first);
    for (;;) {
        size_t s, e;
        if (!heart_sarc_find(d, n, name, &s, &e)) return c->n > 0;
        if (!chain_push(c, d + s, e - s, NULL)) return -1;
        if (!chain_parent(c, name, sizeof name)) return 1;
    }
}

/* ---- the scene's settings */

static const char *setting_text(const Chain *c, const char *key) {
    size_t len;
    const char *s = chain_string(c, key, NULL, &len);
    return s ? pool_dup(s, len) : "";
}

static int read_settings(const char *scene, char *why, size_t cap) {
    Chain c = {0};
    char rel[300];
    snprintf(rel, sizeof rel, "Banc/GameBancParam/%s.game__banc__GameBancParam.bgyml", scene);
    if (!romfs_chain(&c, rel)) {
        snprintf(why, cap, "the scene's settings are not there or not a BYML (%s)", rel);
        return 0;
    }
    size_t len;
    const char *main_list = chain_string(&c, "Banc", "Main", &len), *at = main_list ? strstr(main_list, "Banc/Scene/") : NULL;
    BancSettings *s = &T.settings;
    if (at) {
        at += strlen("Banc/Scene/");
        const char *end = strchr(at, '/');
        len = end ? (size_t)(end - at) : 0;
        if (len && len < sizeof s->location) memcpy(s->location, at, len);
    }
    for (const char *p = s->location; *p; p++)
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_')) s->location[0] = 0;
    if (!s->location[0]) {
        snprintf(why, cap, "the scene's settings name no location (Banc.Main)");
        chain_free(&c);
        return 0;
    }
    s->env_set = setting_text(&c, "EnvSetName"), s->world_mgr = setting_text(&c, "WorldMgrName");
    s->light_placement = setting_text(&c, "LocationalLightScenePlacement");
    s->terrain_scene = setting_text(&c, "TerrainSceneName"), s->foliage_scene = setting_text(&c, "FoliageScene");
    static const char *const axes[3] = {"X", "Y", "Z"};
    int have = 1;
    for (int i = 0; i < 3; i++) {
        int file;
        BymlNode v;
        have &= chain_node(&c, "WorldAabbMin", axes[i], &file, &v) && byml_float(&c.b[file], v, &s->aabb_min[i]);
        have &= chain_node(&c, "WorldAabbMax", axes[i], &file, &v) && byml_float(&c.b[file], v, &s->aabb_max[i]);
    }
    s->has_aabb = have;
    chain_free(&c);
    return s->env_set && s->world_mgr && s->light_placement && s->terrain_scene && s->foliage_scene;
}

/* ---- the placement lists */

static int push_entry(const BancEntry *e, const char *gyaml) {
    if (T.n == T.cap) {
        const size_t cap = T.cap ? T.cap * 2 : 1024;
        BancEntry *ne = realloc(T.entries, cap * sizeof *ne);
        if (ne) T.entries = ne;
        const char **ng = realloc(T.gyaml, cap * sizeof *ng);
        if (ng) T.gyaml = ng;
        if (!ne || !ng) return 0;
        T.cap = cap;
    }
    T.entries[T.n] = *e, T.gyaml[T.n++] = gyaml;
    return 1;
}

/* one element of Actors: its entry in *e, and its actor's name in *gyaml; 0 when it lacks the Gyaml or the Hash */
static int read_entry(const Byml *b, BymlNode node, BancEntry *e, const char **gyaml, int list) {
    BymlNode v;
    size_t len;
    const char *s;
    memset(e, 0, sizeof *e);
    if (node.type != BYML_DICT || !byml_get(b, node, "Gyaml", &v) || !(s = byml_string(b, v, &len)) || !len) return 0;
    if (!(*gyaml = pool_dup(s, len)) || !byml_get(b, node, "Hash", &v) || !byml_u64(b, v, &e->hash)) return 0;
    e->scale[0] = e->scale[1] = e->scale[2] = 1;
    e->list = (uint8_t)list;
    e->has = (uint8_t)((byml_get(b, node, "Translate", &v) && byml_vec3(b, v, e->translate) ? BANC_HAS_TRANSLATE : 0) |
                       (byml_get(b, node, "Rotate", &v) && byml_vec3(b, v, e->rotate) ? BANC_HAS_ROTATE : 0) |
                       (byml_get(b, node, "Scale", &v) && byml_vec3(b, v, e->scale) ? BANC_HAS_SCALE : 0));
    if (byml_get(b, node, "Name", &v) && (s = byml_string(b, v, &len))) e->name = pool_dup(s, len);
    return 1;
}

/* The scene's list of this kind into the table: 1 read (it may have no entries), 0 not there or not a list; failures counts
   the entries it lacks */
static int read_list(const char *scene, const char *kind, int list, const ZSTD_DDict *dict, int *failures) {
    char rel[400];
    size_t n = 0, dn = 0;
    snprintf(rel, sizeof rel, "Banc/%s/%s_%s.bcett.byml.zs", T.settings.location, scene, kind);
    uint8_t *packed = romfs_read(rel, &n), *d = packed ? romfs_unzstd(packed, n, dict, &dn) : NULL;
    free(packed);
    Byml b;
    BymlNode actors;
    int ok = d && byml_open(&b, d, dn) && byml_root(&b).type == BYML_DICT;
    if (ok && byml_get(&b, byml_root(&b), "Actors", &actors)) {   /* (a list may have none) */
        const size_t count = actors.type == BYML_ARRAY ? byml_count(&b, actors) : 0;
        ok = actors.type == BYML_ARRAY;
        for (size_t i = 0; ok && i < count; i++) {
            BymlNode el;
            BancEntry e;
            const char *g;
            if (!byml_at(&b, actors, i, &el) || !read_entry(&b, el, &e, &g, list)) (*failures)++;
            else ok = push_entry(&e, g);
        }
    }
    free(d);
    return ok;
}

/* ---- the actors and their models */

static int by_gyaml_cmp(const void *a, const void *b) { return strcmp(T.gyaml[*(const uint32_t *)a], T.gyaml[*(const uint32_t *)b]); }

static int by_hash_cmp(const void *a, const void *b) {
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    const uint64_t hx = T.entries[x].hash, hy = T.entries[y].hash;
    return hx < hy ? -1 : hx > hy ? 1 : x < y ? -1 : x > y;
}

/* the model of an actor: ModelProjectName and FmdbName of the model info its parameter file refers to. 0: its pack or the files
   in it are not readable */
static int actor_model(BancActor *a, const ZSTD_DDict *dict) {
    char rel[300];
    size_t n = 0, pn = 0;
    if ((size_t)snprintf(rel, sizeof rel, "Pack/Actor/%s.pack.zs", a->name) >= sizeof rel) return 0;
    uint8_t *packed = romfs_read(rel, &n), *pack = packed ? romfs_unzstd(packed, n, dict, &pn) : NULL;
    free(packed);
    if (!pack) return 0;
    Chain param = {0}, info = {0};
    snprintf(rel, sizeof rel, "Actor/%s.engine__actor__ActorParam.bgyml", a->name);
    size_t len;
    int readable = pack_chain(&param, pack, pn, rel) == 1;
    const char *ref = readable ? chain_string(&param, "Components", "ModelInfoRef", &len) : NULL;
    if (ref) {
        const int found = pack_chain(&info, pack, pn, ref + (*ref == '?'));   /* (a reference not in the pack: no model) */
        readable = found >= 0;
        size_t plen, mlen;
        const char *project = found > 0 ? chain_string(&info, "ModelProjectName", NULL, &plen) : NULL;
        const char *model = found > 0 ? chain_string(&info, "FmdbName", NULL, &mlen) : NULL;
        if (project && model && plen && mlen) {
            a->project = pool_dup(project, plen), a->model = pool_dup(model, mlen);
            if (!a->project || !a->model) a->project = a->model = NULL;
        }
    }
    chain_free(&param), chain_free(&info);
    free(pack);
    if (a->project && !strpbrk(a->project, "/\\") && !strpbrk(a->model, "/\\") &&
        (size_t)snprintf(rel, sizeof rel, "Model/%s.%s.bfres.zs", a->project, a->model) < sizeof rel)
        a->model_file = romfs_exists(rel);
    return readable;
}

/* the distinct actors, the entries' links to them, the entries by hash; and the models. 0: out of memory */
static int build(BancCounts *counts, const ZSTD_DDict *pack_dict) {
    uint32_t *order = malloc((T.n ? T.n : 1) * sizeof *order);
    T.by_hash = malloc((T.n ? T.n : 1) * sizeof *T.by_hash);
    T.actors = calloc(T.n ? T.n : 1, sizeof *T.actors);
    if (!order || !T.by_hash || !T.actors) {
        free(order);
        return 0;
    }
    for (size_t i = 0; i < T.n; i++) order[i] = T.by_hash[i] = (uint32_t)i;
    qsort(order, T.n, sizeof *order, by_gyaml_cmp);
    qsort(T.by_hash, T.n, sizeof *T.by_hash, by_hash_cmp);
    for (size_t i = 0; i < T.n; i++) {
        const char *g = T.gyaml[order[i]];
        if (!T.actor_n || strcmp(T.actors[T.actor_n - 1].name, g)) T.actors[T.actor_n++].name = g;
        T.entries[order[i]].actor = &T.actors[T.actor_n - 1];
    }
    free(order);
    for (size_t i = 0; i < T.actor_n; i++) {
        if (!actor_model(&T.actors[i], pack_dict)) counts->failures++;
        counts->models += T.actors[i].project != NULL;
        counts->model_files += T.actors[i].model_file;
    }
    counts->actors = (int)T.actor_n;
    return 1;
}

int banc_load(const char *scene, BancCounts *counts, char *why, size_t cap) {
    banc_free();
    memset(counts, 0, sizeof *counts);
    size_t len = strlen(scene);
    for (size_t i = 0; i < len; i++)
        if (!((scene[i] >= 'A' && scene[i] <= 'Z') || (scene[i] >= 'a' && scene[i] <= 'z') || (scene[i] >= '0' && scene[i] <= '9') || scene[i] == '_')) len = 0;
    if (!len || len >= sizeof T.scene) {
        snprintf(why, cap, "not a scene name");
        return 0;
    }
    memcpy(T.scene, scene, len + 1);
    ZSTD_DDict *list_dict = NULL, *pack_dict = NULL;
    int lists = 0, ok = read_settings(scene, why, cap);
    if (ok) {
        list_dict = romfs_dict("bcett.byml.zsdic"), pack_dict = romfs_dict("pack.zsdic");
        if (!list_dict || !pack_dict) snprintf(why, cap, "a dictionary of Pack/ZsDic.pack.zs is not there"), ok = 0;
    }
    if (ok) {
        lists = read_list(scene, "Static", BANC_STATIC, list_dict, &counts->failures);
        counts->entries[BANC_STATIC] = (int)T.n;
        lists += read_list(scene, "Dynamic", BANC_DYNAMIC, list_dict, &counts->failures);
        counts->entries[BANC_DYNAMIC] = (int)T.n - counts->entries[BANC_STATIC];
        counts->failures += 2 - lists;
        if (!lists) snprintf(why, cap, "neither placement list of %s is there or readable", T.settings.location), ok = 0;
    }
    if (ok && !build(counts, pack_dict)) snprintf(why, cap, "out of memory"), ok = 0;
    if (list_dict) ZSTD_freeDDict(list_dict);
    if (pack_dict) ZSTD_freeDDict(pack_dict);
    if (!ok) banc_free();
    return ok;
}

const char *banc_scene(void) { return T.scene; }
const BancSettings *banc_settings(void) { return &T.settings; }
size_t banc_count(void) { return T.n; }
const BancEntry *banc_entry(size_t i) { return i < T.n ? &T.entries[i] : NULL; }
size_t banc_actor_count(void) { return T.actor_n; }
const BancActor *banc_actor(size_t i) { return i < T.actor_n ? &T.actors[i] : NULL; }

const BancEntry *banc_find(uint64_t hash) {
    size_t lo = 0, hi = T.n;   /* (the first entry by hash that is not below it) */
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (T.entries[T.by_hash[mid]].hash < hash) lo = mid + 1;
        else hi = mid;
    }
    return lo < T.n && T.entries[T.by_hash[lo]].hash == hash ? &T.entries[T.by_hash[lo]] : NULL;
}
