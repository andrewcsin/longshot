/* (longshot) The lighting the game ships for a scene: host/oot_scene_light.h. The files and what is in them are in docs/map-data.md ("5.
   Lighting the game's artists authored"): parameter files in the RomFS (BYML with $parent), the palettes inside Pack/EnvPalette.pack.zs
   (a SARC), and the scene's placement lists for the fog volumes. The baked light list is host/oot_scene_light_baked.c. */
#include "oot_scene_light.h"
#include "oot_banc.h"
#include "oot_byml.h"
#include "oot_romfs.h"
#include "oot_scene_light_baked.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int heart_sarc_find(const uint8_t *d, size_t n, const char *name, size_t *start, size_t *end);   /* (host/oot_heart_containers.c) */
size_t ZSTD_freeDDict(struct ZSTD_DDict_s *dict);   /* (zstd.h's: this file needs nothing else of it) */

/* MurmurHash3 (x86, 32 bits, seed 0) of the enumeration names the files hash (docs/map-data.md, "BYML") */
#define H_POINT 3165067330u
#define H_SPOT 1420666488u
#define H_AMPLIFIER 399553389u
#define H_ACTOR 2517686024u
#define H_INSTANCE_ID 2991838308u

#define CHAIN_MAX 16

/* ---- what is held */

typedef struct Chunk {
    struct Chunk *next;
    size_t used, cap;
    char data[];
} Chunk;

typedef struct {
    uint64_t hash;
    const char *key;
} ObjKey;

typedef struct {
    const char *name;
    SlParams *params;   /* NULL when the file is not there */
} FogFile;

static struct {
    char scene[80];
    Chunk *pool;
    int oom;
    SlCounts *counts;
    SlPlacedLight *placed;
    size_t placed_n, placed_cap;
    SlRig *rig;
    size_t rig_n, rig_cap;
    SlEnv env;
    SlEnvLight *elights;
    size_t elight_n, elight_cap;
    SlSlot *slots;
    size_t slot_n, slot_cap;
    SlPalette *pals;
    size_t pal_n, pal_cap;
    SlTimeTable *tables;
    size_t table_n, table_cap;
    SlFogVolume *fog;
    size_t fog_n, fog_cap;
    FogFile *fogfiles;
    size_t fogfile_n, fogfile_cap;
    ObjKey *keys;
    size_t key_n, key_cap;
    SlLightTimeTable *ltt;
    size_t ltt_n;
} T;

static void *pool_alloc(size_t n) {   /* zeroed, 8-aligned, freed with the table */
    n = (n + 7) & ~(size_t)7;
    if (!T.pool || T.pool->cap - T.pool->used < n) {
        const size_t cap = n > 65536 ? n : 65536;
        Chunk *c = calloc(1, sizeof *c + cap);
        if (!c) return T.oom = 1, NULL;
        c->next = T.pool, c->cap = cap;
        T.pool = c;
    }
    void *at = T.pool->data + T.pool->used;
    T.pool->used += n;
    return at;
}

static const char *pool_str(const char *s, size_t len) {
    char *at = pool_alloc(len + 1);
    if (!at) return "";
    memcpy(at, s, len);
    return at;
}

static int arr_grow(void **arr, size_t *cap, size_t elem, size_t n) {
    if (n < *cap) return 1;
    const size_t nc = *cap ? *cap * 2 : 16;
    void *p = realloc(*arr, nc * elem);
    if (!p) return T.oom = 1, 0;
    memset((char *)p + *cap * elem, 0, (nc - *cap) * elem);
    *arr = p, *cap = nc;
    return 1;
}
#define ENSURE(arr, cap, n) arr_grow((void **)&(arr), &(cap), sizeof *(arr), (n))

void sl_free(void) {
    for (Chunk *c = T.pool, *next; c; c = next) next = c->next, free(c);
    free(T.placed), free(T.rig), free(T.elights), free(T.slots), free(T.pals), free(T.tables), free(T.fog), free(T.fogfiles), free(T.keys);
    free(T.ltt);
    slb_free();
    memset(&T, 0, sizeof T);
}

const char *sl_scene(void) { return T.scene; }

/* ---- BYML: the entries of a dictionary by index, the values of a file and of the files its $parent names */

static uint32_t rd(const Byml *b, size_t o, int bytes) {
    if (o > b->n || b->n - o < (size_t)bytes) return 0;
    uint32_t v = 0;
    for (int i = 0; i < bytes; i++) v |= (uint32_t)b->d[o + (b->be ? bytes - 1 - i : i)] << (8 * i);
    return v;
}

/* entry i of a dictionary node: its key (a pointer into the file, not ended) and value */
static int dict_entry(const Byml *b, BymlNode dict, size_t i, const char **key, size_t *klen, BymlNode *val) {
    if (dict.type != BYML_DICT || i >= byml_count(b, dict) || !b->keys) return 0;
    const size_t e = (size_t)dict.word + 4 + 8 * i, table = b->keys, ki = rd(b, e, 3);
    if (ki >= rd(b, table + 1, 3)) return 0;
    const size_t at = table + rd(b, table + 4 + 4 * ki, 4);
    if (at < table || at >= b->n) return 0;
    const void *end = memchr(b->d + at, 0, b->n - at);
    if (!end) return 0;
    *key = (const char *)b->d + at, *klen = (size_t)((const uint8_t *)end - (b->d + at));
    val->type = b->d[e + 3], val->word = rd(b, e + 4, 4);
    return 1;
}

/* a value of a file: its Byml and node */
typedef struct {
    const Byml *b;
    BymlNode n;
} FN;

typedef struct {
    Byml b[CHAIN_MAX];
    FN r[CHAIN_MAX];           /* the roots, the newest file's first */
    uint8_t *own[CHAIN_MAX];   /* (the buffer of a file read on its own) */
    int n;
} Chain;

static void chain_free(Chain *c) {
    for (int i = 0; i < c->n; i++) free(c->own[i]);
    c->n = 0;
}

static int chain_push(Chain *c, const uint8_t *d, size_t n, uint8_t *own) {
    if (c->n >= CHAIN_MAX || !byml_open(&c->b[c->n], d, n)) {
        free(own);
        return 0;
    }
    c->own[c->n] = own;
    c->r[c->n].b = &c->b[c->n], c->r[c->n].n = byml_root(&c->b[c->n]);
    c->n++;
    return 1;
}

/* a reference ("Work/System/X.type.gyml", "?Component/Y.gyml") as the file of its kind: "System/X.type.bgyml". 0: it is none */
static int ref_to_rel(const char *s, size_t len, char *out, size_t cap) {
    if (len && *s == '?') s++, len--;
    if (len > 5 && !strncmp(s, "Work/", 5)) s += 5, len -= 5;
    if (len < 6 || strcmp(s + len - 5, ".gyml") || len + 2 > cap || memchr(s, '\\', len)) return 0;
    for (size_t i = 0; i + 1 < len; i++)
        if (s[i] == '.' && s[i + 1] == '.') return 0;   /* (a reference stays inside the RomFS) */
    memcpy(out, s, len - 5);
    memcpy(out + len - 5, ".bgyml", 7);
    return 1;
}

static int chain_parent(const Chain *c, char *out, size_t cap) {
    const FN *r = &c->r[c->n - 1];
    BymlNode v;
    size_t len;
    const char *s;
    return byml_get(r->b, r->n, "$parent", &v) && (s = byml_string(r->b, v, &len)) && ref_to_rel(s, len, out, cap);
}

/* the chain of the RomFS file rel: 1 whole or ended by a parent that is not there (counted), 0 the first file is not there or a file is not a BYML */
static int romfs_chain(Chain *c, const char *rel) {
    char name[400];
    snprintf(name, sizeof name, "%s", rel);
    for (;;) {
        size_t n;
        uint8_t *d = romfs_read(name, &n);
        if (!d) {
            if (c->n == 0) return 0;
            T.counts->missing_parents++;
            return 1;
        }
        if (!chain_push(c, d, n, d)) return chain_free(c), 0;
        if (!chain_parent(c, name, sizeof name)) return 1;
    }
}

/* the same in a pack (d, n bytes of SARC) */
static int pack_chain(Chain *c, const uint8_t *d, size_t n, const char *first) {
    char name[400];
    snprintf(name, sizeof name, "%s", first);
    for (;;) {
        size_t s, e;
        if (!heart_sarc_find(d, n, name, &s, &e)) {
            if (c->n == 0) return 0;
            T.counts->missing_parents++;
            return 1;
        }
        if (!chain_push(c, d + s, e - s, NULL)) return chain_free(c), 0;
        if (!chain_parent(c, name, sizeof name)) return 1;
    }
}

/* ---- values over files: the nearest file that has a key gives it, and dictionaries merge */

static int fn_get(const FN *a, int na, const char *key, FN *out) {
    for (int i = 0; i < na; i++) {
        BymlNode v;
        if (byml_get(a[i].b, a[i].n, key, &v)) return out->b = a[i].b, out->n = v, 1;
    }
    return 0;
}

static int fn_get2(const FN *a, int na, const char *k1, const char *k2, FN *out) {
    for (int i = 0; i < na; i++) {
        BymlNode v;
        if (byml_get(a[i].b, a[i].n, k1, &v) && byml_get(a[i].b, v, k2, &v)) return out->b = a[i].b, out->n = v, 1;
    }
    return 0;
}

/* the dictionaries named key, one for each file that has one: how many (at most CHAIN_MAX) */
static int fn_collect(const FN *a, int na, const char *key, FN *out) {
    int n = 0;
    for (int i = 0; i < na && n < CHAIN_MAX; i++) {
        BymlNode v;
        if (byml_get(a[i].b, a[i].n, key, &v) && v.type == BYML_DICT) out[n].b = a[i].b, out[n++].n = v;
    }
    return n;
}

static const char *fn_str(const FN *a, int na, const char *key, size_t *len) {
    FN v;
    return fn_get(a, na, key, &v) ? byml_string(v.b, v.n, len) : NULL;
}

static int fn_float(const FN *a, int na, const char *k1, const char *k2, float *out) {
    FN v;
    return (k2 ? fn_get2(a, na, k1, k2, &v) : fn_get(a, na, k1, &v)) && byml_float(v.b, v.n, out);
}

static int fn_bool(const FN *a, int na, const char *key, uint8_t *out) {
    FN v;
    if (!fn_get(a, na, key, &v) || v.n.type != BYML_BOOL) return 0;
    *out = v.n.word != 0;
    return 1;
}

static int fn_u32(const FN *a, int na, const char *key, uint32_t *out) {
    FN v;
    uint64_t u;
    if (!fn_get(a, na, key, &v) || !byml_u64(v.b, v.n, &u) || u > 0xffffffffu) return 0;
    *out = (uint32_t)u;
    return 1;
}

static const char *const RGBA[4] = {"R", "G", "B", "A"}, *const XYZ[3] = {"X", "Y", "Z"};

/* {R, G, B, A} each channel from the nearest file that has it; the alpha a file leaves out is 1 (opaque) */
static int fn_color(const FN *a, int na, const char *key, float out[4]) {
    FN d;
    if (!fn_get(a, na, key, &d) || d.n.type != BYML_DICT) return 0;
    for (int i = 0; i < 3; i++)
        if (!fn_float(a, na, key, RGBA[i], &out[i])) return 0;
    if (!fn_float(a, na, key, "A", &out[3])) out[3] = 1;
    return 1;
}

static int fn_vec3(const FN *a, int na, const char *key, float out[3]) {
    FN d;
    if (!fn_get(a, na, key, &d) || d.n.type != BYML_DICT) return 0;
    for (int i = 0; i < 3; i++)
        if (!fn_float(a, na, key, XYZ[i], &out[i])) return 0;
    return 1;
}

typedef struct {
    const char *k;
    size_t len;
} Key;

/* the distinct keys of the dictionaries (not $parent), in the order of the files: malloc'd, count */
static size_t fn_keys(const FN *a, int na, Key **out) {
    size_t total = 0, n = 0;
    for (int i = 0; i < na; i++) total += byml_count(a[i].b, a[i].n);
    *out = malloc((total ? total : 1) * sizeof **out);
    if (!*out) return T.oom = 1, 0;
    for (int i = 0; i < na; i++) {
        const size_t count = byml_count(a[i].b, a[i].n);
        for (size_t j = 0; j < count; j++) {
            Key k;
            BymlNode v;
            if (!dict_entry(a[i].b, a[i].n, j, &k.k, &k.len, &v) || (k.len == 7 && !memcmp(k.k, "$parent", 7))) continue;
            size_t m = 0;
            while (m < n && !((*out)[m].len == k.len && !memcmp((*out)[m].k, k.k, k.len))) m++;
            if (m == n) (*out)[n++] = k;
        }
    }
    return n;
}

/* a key as a C string (a key too long for the buffer is one no file of the game has: 0) */
static int key_cstr(const Key *k, char *buf, size_t cap) {
    if (k->len >= cap) return 0;
    memcpy(buf, k->k, k->len), buf[k->len] = 0;
    return 1;
}

/* ---- generic parameter sets */

typedef struct {
    SlValue *v;
    size_t n, cap;
} VBuf;

static int vbuf_add(VBuf *vb, const char *path, uint8_t kind) {
    if (!ENSURE(vb->v, vb->cap, vb->n)) return 0;
    SlValue *s = &vb->v[vb->n++];
    memset(s, 0, sizeof *s);
    s->key = pool_str(path, strlen(path)), s->kind = kind, s->str = "";
    return 1;
}

static void flatten(VBuf *vb, const FN *nodes, int nn, const char *prefix, int depth) {
    Key *keys;
    const size_t kn = fn_keys(nodes, nn, &keys);
    for (size_t i = 0; i < kn && !T.oom; i++) {
        char name[160], path[320];
        FN first;
        if (!key_cstr(&keys[i], name, sizeof name) || !fn_get(nodes, nn, name, &first)) continue;
        snprintf(path, sizeof path, "%s%s%s", prefix, prefix[0] ? "." : "", name);
        const Byml *b = first.b;
        const BymlNode v = first.n;
        float c[4];
        FN sub[CHAIN_MAX];
        uint64_t u;
        size_t len;
        const char *s;
        switch (v.type) {
        case BYML_DICT: {
            const int ns = fn_collect(nodes, nn, name, sub);
            Key *sk = NULL;
            const size_t skn = ns ? fn_keys(sub, ns, &sk) : 0;
            int is_color = skn >= 3 && skn <= 4, is_vec = skn == 3;   /* (a colour or a vector: dictionaries of the channels alone) */
            for (size_t j = 0; j < skn; j++) {
                const char ch = sk[j].len == 1 ? sk[j].k[0] : 0;
                is_color &= ch == 'R' || ch == 'G' || ch == 'B' || ch == 'A';
                is_vec &= ch == 'X' || ch == 'Y' || ch == 'Z';
            }
            free(sk);
            if (is_color && fn_color(nodes, nn, name, c)) {
                if (vbuf_add(vb, path, SL_V_COLOR)) memcpy(vb->v[vb->n - 1].v, c, sizeof c);
            } else if (is_vec && fn_vec3(nodes, nn, name, c)) {
                if (vbuf_add(vb, path, SL_V_VEC3)) memcpy(vb->v[vb->n - 1].v, c, 3 * sizeof *c);
            } else if (depth < 3 && ns) {
                flatten(vb, sub, ns, path, depth + 1);
            }
            break;
        }
        case BYML_BOOL:
            if (vbuf_add(vb, path, SL_V_BOOL)) vb->v[vb->n - 1].v[0] = v.word != 0;
            break;
        case BYML_S32:
        case BYML_U32:
        case BYML_F32:
        case BYML_U64:
            if (v.type == BYML_U64) {
                if (!byml_u64(b, v, &u)) break;
                c[0] = (float)u;
            } else {
                if (!byml_float(b, v, &c[0])) break;
                u = v.type == BYML_S32 ? (uint64_t)(int64_t)(int32_t)v.word : v.type == BYML_U32 ? v.word : 0;   /* (an f32 has none) */
            }
            if (vbuf_add(vb, path, SL_V_NUMBER)) vb->v[vb->n - 1].v[0] = c[0], vb->v[vb->n - 1].u = u;
            break;
        case BYML_STRING:
            if ((s = byml_string(b, v, &len)) && vbuf_add(vb, path, SL_V_STRING)) vb->v[vb->n - 1].str = pool_str(s, len);
            break;
        default:
            break;   /* (arrays and the rest: not values of a parameter set) */
        }
    }
    free(keys);
}

/* the scalar values of the chain's files into out (file: where from), with its Name */
static void params_from_chain(const Chain *c, const char *file, SlParams *out) {
    VBuf vb = {0};
    flatten(&vb, c->r, c->n, "", 0);
    SlValue *vals = vb.n ? pool_alloc(vb.n * sizeof *vals) : NULL;
    if (vals) memcpy(vals, vb.v, vb.n * sizeof *vals);
    free(vb.v);
    out->file = pool_str(file, strlen(file));
    out->found = 1;
    out->count = vals ? vb.n : 0;
    out->values = vals;
    const SlValue *nm = sl_param(out, "Name");
    out->name = nm && nm->kind == SL_V_STRING ? nm->str : "";
}

const SlValue *sl_param(const SlParams *p, const char *key) {
    for (size_t i = 0; p && i < p->count; i++)
        if (!strcmp(p->values[i].key, key)) return &p->values[i];
    return NULL;
}

/* ---- a light's setting file */

static void light_read(SlLight *L, const char *ref, size_t len) {
    char rel[400];
    memset(L, 0, sizeof *L);
    L->file = L->name = "";
    if (!ref || !ref_to_rel(ref, len, rel, sizeof rel)) return;
    L->file = pool_str(rel, strlen(rel));
    Chain c = {0};
    if (!romfs_chain(&c, rel)) return;
    const FN *r = c.r;
    const int n = c.n;
    size_t sl;
    const char *s = fn_str(r, n, "Name", &sl);
    if (s) L->name = pool_str(s, sl);
    L->found = 1;
#define GET_F(key, field, bit) do { float f_; if (fn_float(r, n, key, NULL, &f_)) L->field = f_, L->has |= bit; } while (0)
#define GET_B(key, field, bit) do { uint8_t b_; if (fn_bool(r, n, key, &b_)) L->field = b_, L->has |= bit; } while (0)
#define GET_V(key, field, bit) do { if (fn_vec3(r, n, key, L->field)) L->has |= bit; } while (0)
    if (fn_color(r, n, "Color", L->color)) L->has |= SL_HAS_COLOR;
    GET_F("ColorTemperature", color_temperature, SL_HAS_TEMPERATURE);
    GET_B("IsUseColorTemperature", use_temperature, SL_HAS_USE_TEMPERATURE);
    GET_F("Intensity", intensity, SL_HAS_INTENSITY);
    GET_B("IsEnableExposure", enable_exposure, SL_HAS_EXPOSURE);
    GET_B("IsEnableFlickering", flicker, SL_HAS_FLICKER);
    GET_F("FlickeringSpeed", flicker_speed, SL_HAS_FLICKER_SPEED);
    GET_F("FlickeringIntensityRate", flicker_rate, SL_HAS_FLICKER_RATE);
    GET_F("InnerAngle", inner_angle, SL_HAS_INNER);
    GET_F("OuterAngle", outer_angle, SL_HAS_OUTER);
    GET_F("SourceRadius", source_radius, SL_HAS_RADIUS);
    GET_F("SourceAttenuationDistance", attenuation_distance, SL_HAS_ATTENUATION);
    GET_V("PositionOffset", position_offset, SL_HAS_OFFSET);
    const int lat = fn_float(r, n, "Latitude", NULL, &L->latitude), lon = fn_float(r, n, "Longitude", NULL, &L->longitude);
    if (lat && lon) L->has |= SL_HAS_LATLON;
    GET_B("IsEnable", enable, SL_HAS_ENABLE);
    GET_B("IsValidVolumeFog", volume_fog, SL_HAS_VOLUME_FOG);
    GET_B("IsUseTimeTalbe", use_time_table, SL_HAS_TIME_TABLE);
    GET_F("InitAmplifyCoef", amplify_coef, SL_HAS_AMPLIFY);
    GET_V("Scale", scale, SL_HAS_SCALE);
    GET_V("Rot", rot, SL_HAS_ROT);
    GET_V("StartChangeDist", start_dist, SL_HAS_START_DIST);
    if (fn_vec3(r, n, "EndChangeDist", L->end_dist) || fn_vec3(r, n, "EndShangeDist", L->end_dist)) L->has |= SL_HAS_END_DIST;
#undef GET_F
#undef GET_B
#undef GET_V
    chain_free(&c);
}

/* ---- 1. the lights placed in the scene */

static const char *const SETTING_KEY[3] = {"PointLightSetting", "SpotLightSetting", "AmplifierLightSetting"};

static void placed_one(const FN *ln, int nl, const char *group, const FN *gn, int ng, const char *name) {
    if (!ENSURE(T.placed, T.placed_cap, T.placed_n)) return;
    SlPlacedLight *p = &T.placed[T.placed_n++];
    size_t len;
    const char *s;
    p->group = group, p->name = name;
    p->search_hash = (s = fn_str(ln, nl, "SearchHash", &len)) ? pool_str(s, len) : "";
    fn_u32(gn, ng, "Hash", &p->group_hash);
    fn_bool(gn, ng, "EnableGroupOffset", &p->group_offset);
    fn_u32(ln, nl, "RandomHash", &p->random_hash);
    fn_u32(ln, nl, "BakeType", &p->bake_type);
    fn_vec3(ln, nl, "Position", p->position);
    const int lat = fn_float(ln, nl, "Latitude", NULL, &p->latitude), lon = fn_float(ln, nl, "Longitude", NULL, &p->longitude);
    if (lat && lon) p->flags |= SL_PLACED_LATLON;
    if (fn_bool(ln, nl, "IsSetPositionDirect", &p->direct)) p->flags |= SL_PLACED_DIRECT;
    if (fn_bool(ln, nl, "IsValidVolumeFog", &p->volume_fog)) p->flags |= SL_PLACED_VOLUME_FOG;
    const char *ref[3];
    size_t rlen[3];
    for (int k = 0; k < 3; k++) {
        ref[k] = fn_str(ln, nl, SETTING_KEY[k], &rlen[k]);
        if (ref[k] && rlen[k]) p->settings_present |= (uint8_t)(1u << k);
    }
    uint32_t type;
    int kind = 0;
    if (fn_u32(ln, nl, "LightType", &type) && (type == H_POINT || type == H_SPOT || type == H_AMPLIFIER)) {
        kind = type == H_POINT ? SL_POINT : type == H_SPOT ? SL_SPOT : SL_AMPLIFIER;
        p->flags |= SL_PLACED_KIND_FROM_FILE;
    } else {
        for (int k = 2; k >= 0; k--)
            if (p->settings_present & (1u << k)) kind = k + 1;   /* (the first present: point, spot, amplifier) */
    }
    p->kind = (uint8_t)kind;
    if (kind) {
        light_read(&p->light, ref[kind - 1], ref[kind - 1] ? rlen[kind - 1] : 0);
        if (p->settings_present & (1u << (kind - 1)) && !p->light.found) T.counts->placed_unresolved++;
    } else {
        memset(&p->light, 0, sizeof p->light);
        p->light.file = p->light.name = "";
    }
    T.counts->placed++;
}

static void read_placed(const BancSettings *s) {
    char rel[400];
    if (!s->light_placement[0]) return;
    Chain c = {0};
    if (!ref_to_rel(s->light_placement, strlen(s->light_placement), rel, sizeof rel) || !romfs_chain(&c, rel)) {
        T.counts->failures++;
        return;
    }
    T.counts->placed_files = c.n;
    FN groups[CHAIN_MAX];
    const int ngroups = fn_collect(c.r, c.n, "GroupSetting", groups);
    Key *gkeys;
    const size_t gk = ngroups ? fn_keys(groups, ngroups, &gkeys) : 0;
    for (size_t g = 0; g < gk && !T.oom; g++) {
        char gname[260];
        FN gn[CHAIN_MAX], pl[CHAIN_MAX];
        if (!key_cstr(&gkeys[g], gname, sizeof gname)) continue;
        const int ng = fn_collect(groups, ngroups, gname, gn), npl = fn_collect(gn, ng, "PlacementSetting", pl);
        const char *group = pool_str(gname, strlen(gname));
        Key *lkeys;
        const size_t lk = npl ? fn_keys(pl, npl, &lkeys) : 0;
        for (size_t l = 0; l < lk && !T.oom; l++) {
            char lname[260];
            FN ln[CHAIN_MAX];
            if (!key_cstr(&lkeys[l], lname, sizeof lname)) continue;
            const int nl = fn_collect(pl, npl, lname, ln);
            if (nl) placed_one(ln, nl, group, gn, ng, pool_str(lname, strlen(lname)));
        }
        if (npl) free(lkeys);
    }
    if (ngroups) free(gkeys);
    chain_free(&c);
}

void sl_direction(float latitude, float longitude, float out[3]) {
    const float k = 3.14159265358979f / 180.0f, la = latitude * k, lo = longitude * k;
    out[0] = cosf(la) * sinf(lo), out[1] = sinf(la), out[2] = cosf(la) * cosf(lo);
}

/* ---- 2. the lights rigged to objects */

static const char *const RIG_KEY[3] = {"PointLightRigSetting", "SpotLightRigSetting", "AmplifierLightRigSetting"};
static const char *const RIG_HASH[3] = {"PointLightRigHash", "SpotLightRigHash", "AmplifierLightRigHash"};

/* "Work/Actor/<x>.engine__actor__ActorParam.gyml" -> <x> */
static const char *actor_name(const char *s, size_t len) {
    const char *base = s;
    for (size_t i = 0; i < len; i++)
        if (s[i] == '/') base = s + i + 1;
    size_t n = (size_t)(s + len - base), dot = 0;
    while (dot < n && base[dot] != '.') dot++;
    return pool_str(base, dot);
}

static void rig_entry(const Byml *b, BymlNode el, int list, const char *group_file) {
    if (el.type != BYML_DICT || !ENSURE(T.rig, T.rig_cap, T.rig_n)) return;
    SlRig *r = &T.rig[T.rig_n++];
    BymlNode v;
    size_t len;
    const char *s;
    r->list = (uint8_t)list, r->group_file = group_file;
    r->actor = r->fmdb = r->bone = "";
    if (byml_get(b, el, "Actor", &v) && (s = byml_string(b, v, &len))) r->actor = actor_name(s, len);
    if (byml_get(b, el, "Fmdb", &v) && (s = byml_string(b, v, &len))) r->fmdb = pool_str(s, len);
    if (byml_get(b, el, "BonePrefix", &v) && (s = byml_string(b, v, &len))) r->bone = pool_str(s, len);
    if (byml_get(b, el, "InstanceID", &v)) byml_u64(b, v, &r->instance_id);
    if (byml_get(b, el, "IsExactMatchBoneName", &v) && v.type == BYML_BOOL) r->bone_exact = v.word != 0;
    if (byml_get(b, el, "IsEnableExclusiveBind", &v) && v.type == BYML_BOOL) r->exclusive_bind = v.word != 0, r->has_exclusive_bind = 1;
    uint64_t u;
    if (byml_get(b, el, "RefineType", &v) && byml_u64(b, v, &u)) r->refine_type = (uint32_t)u;
    if (byml_get(b, el, "LightType", &v) && byml_u64(b, v, &u))
        r->kind = u == H_POINT ? SL_POINT : u == H_SPOT ? SL_SPOT : u == H_AMPLIFIER ? SL_AMPLIFIER : 0;
    r->key_kind = r->refine_type == H_ACTOR && r->actor[0] ? SL_RIG_ACTOR : r->refine_type == H_INSTANCE_ID && r->instance_id ? SL_RIG_INSTANCE : SL_RIG_NONE;
    for (int k = 0; k < 3; k++) {
        const char *ref = byml_get(b, el, RIG_KEY[k], &v) ? byml_string(b, v, &len) : NULL;
        if (byml_get(b, el, RIG_HASH[k], &v) && byml_u64(b, v, &u)) r->rig_hash[k] = (uint32_t)u;
        r->has_slot[k] = ref && len;
        light_read(&r->slot[k], ref, ref ? len : 0);
        if (r->has_slot[k] && !r->slot[k].found) T.counts->rig_unresolved++;
    }
    T.counts->rig_entries++;
    T.counts->rig_main += list == 0;
    char pack[300];
    if (r->key_kind == SL_RIG_ACTOR) {
        if ((size_t)snprintf(pack, sizeof pack, "Pack/Actor/%s.pack.zs", r->actor) < sizeof pack && romfs_exists(pack)) T.counts->rig_actor_found++;
    } else if (r->key_kind == SL_RIG_INSTANCE && banc_find(r->instance_id)) {
        T.counts->rig_actor_found++;
    }
    for (size_t i = 0; i < banc_count(); i++) {
        const BancEntry *e = banc_entry(i);
        if ((r->key_kind == SL_RIG_ACTOR && !strcmp(e->actor->name, r->actor)) || (r->key_kind == SL_RIG_INSTANCE && e->hash == r->instance_id))
            r->scene_objects++;
    }
}

static void rig_group(const char *rel, int list) {
    Chain c = {0};
    if (!romfs_chain(&c, rel)) {
        T.counts->failures++;
        return;
    }
    FN arr;
    const char *file = pool_str(rel, strlen(rel));
    if (fn_get(c.r, c.n, "LightRigSettingList", &arr) && arr.n.type == BYML_ARRAY) {
        const size_t count = byml_count(arr.b, arr.n);
        for (size_t i = 0; i < count && !T.oom; i++) {
            BymlNode el;
            if (byml_at(arr.b, arr.n, i, &el)) rig_entry(arr.b, el, list, file);
        }
    }
    chain_free(&c);
}

static void read_rig(void) {
    static const char *const lists[2] = {"Main", "UI"};
    for (int l = 0; l < 2; l++) {
        char rel[300];
        snprintf(rel, sizeof rel, "System/GameGraphics/LocationalLightRigSettingList/%s.game__gfx__LocationalLightRigSettingList.bgyml", lists[l]);
        Chain c = {0};
        if (!romfs_chain(&c, rel)) {
            T.counts->failures++;
            continue;
        }
        FN arr;
        if (fn_get(c.r, c.n, "LightRigGroupSettingPathList", &arr) && arr.n.type == BYML_ARRAY) {
            const size_t count = byml_count(arr.b, arr.n);
            for (size_t i = 0; i < count && !T.oom; i++) {
                BymlNode el;
                size_t len;
                const char *s;
                if (byml_at(arr.b, arr.n, i, &el) && (s = byml_string(arr.b, el, &len)) && ref_to_rel(s, len, rel, sizeof rel)) rig_group(rel, l);
            }
        }
        chain_free(&c);
    }
}

size_t sl_rig_for_object(uint64_t hash, size_t *out, size_t cap) {
    const BancEntry *e = banc_find(hash);
    size_t n = 0;
    for (size_t i = 0; e && i < T.rig_n; i++) {
        const SlRig *r = &T.rig[i];
        if ((r->key_kind == SL_RIG_ACTOR && e->actor && !strcmp(r->actor, e->actor->name)) || (r->key_kind == SL_RIG_INSTANCE && r->instance_id == hash)) {
            if (out && n < cap) out[n] = i;
            n++;
        }
    }
    return n;
}

/* ---- 3. the environment */

static void palette_pick(const SlParams *p, uint32_t *has, uint32_t bit, const char *key, float *out, int n) {
    const SlValue *v = sl_param(p, key);
    if (!v || (v->kind != SL_V_NUMBER && v->kind != SL_V_COLOR)) return;
    for (int i = 0; i < n; i++) out[i] = v->v[i];
    *has |= bit;
}

void sl_palette_summary(const SlParams *p, SlPaletteSummary *o) {
    memset(o, 0, sizeof *o);
    palette_pick(p, &o->has, SL_PS_AMBIENT, "AmbientIntensity", &o->ambient_intensity, 1);
    palette_pick(p, &o->has, SL_PS_HEMI_TOP, "HemiLightColorTop", o->hemi_top, 4);
    palette_pick(p, &o->has, SL_PS_HEMI_BOTTOM, "HemiLightColorBottom", o->hemi_bottom, 4);
    palette_pick(p, &o->has, SL_PS_HEMI_INTENSITY, "HemiLightIntensity", &o->hemi_intensity, 1);
    palette_pick(p, &o->has, SL_PS_SUN_COLOR, "SkySunColor", o->sun_color, 4);
    palette_pick(p, &o->has, SL_PS_SUN_INTENSITY, "SkySunColorIntensity", &o->sun_intensity, 1);
    palette_pick(p, &o->has, SL_PS_FOG_COLOR, "FogColor", o->fog_color, 4);
    palette_pick(p, &o->has, SL_PS_FOG_START, "FogStart", &o->fog_start, 1);
    palette_pick(p, &o->has, SL_PS_FOG_END, "FogEnd", &o->fog_end, 1);
    palette_pick(p, &o->has, SL_PS_EXPOSURE, "ExposureValue", &o->exposure, 1);
    palette_pick(p, &o->has, SL_PS_BLOOM_INTENSITY, "BloomIntensity", &o->bloom_intensity, 1);
    palette_pick(p, &o->has, SL_PS_BLOOM_THRESHOLD, "BloomThreshold", &o->bloom_threshold, 1);
    palette_pick(p, &o->has, SL_PS_BG_DIF_COLOR, "BgDifColor", o->bg_dif_color, 4);
    palette_pick(p, &o->has, SL_PS_BG_DIF_INTENSITY, "BgDifIntensity", &o->bg_dif_intensity, 1);
    palette_pick(p, &o->has, SL_PS_BG_DIF_TEMPERATURE, "BgDifTemperature", &o->bg_dif_temperature, 1);
    palette_pick(p, &o->has, SL_PS_WHITE_BALANCE, "WhiteBalanceTemperature", &o->white_balance_temperature, 1);
}

/* the environment's lights: the EnvObj files of the set's EnvObjMgrParam files */
static void env_light(const char *rel) {
    for (size_t i = 0; i < T.elight_n; i++)
        if (!strcmp(T.elights[i].params.file, rel)) return;   /* (a file once) */
    const int dir = strstr(rel, "/DirectionalLightParam/") != NULL, hemi = strstr(rel, "/HemisphereLightParam/") != NULL;
    if (!dir && !hemi) {
        T.env.env_objects_skipped++;
        return;
    }
    Chain c = {0};
    if (!romfs_chain(&c, rel)) {
        T.counts->failures++;
        return;
    }
    if (ENSURE(T.elights, T.elight_cap, T.elight_n)) {
        SlEnvLight *l = &T.elights[T.elight_n++];
        l->kind = dir ? SL_ENV_DIRECTIONAL : SL_ENV_HEMISPHERE;
        params_from_chain(&c, rel, &l->params);
    }
    chain_free(&c);
}

static void read_env_set(const char *name) {
    char rel[400];
    if (!name[0] || strpbrk(name, "/\\") || (size_t)snprintf(rel, sizeof rel, "gsys/EnvSetParam/%s.gsys__EnvSetParam.bgyml", name) >= sizeof rel) return;
    Chain c = {0};
    if (!romfs_chain(&c, rel)) {
        if (romfs_exists(rel)) T.counts->failures++;   /* (24 scenes of the game name a set that has no file: Master_Field) */
        else T.counts->env_set_missing++;
        return;
    }
    params_from_chain(&c, rel, &T.env.env_set_params);
    FN arr;
    if (fn_get(c.r, c.n, "EnvObj", &arr) && arr.n.type == BYML_ARRAY) {
        const size_t count = byml_count(arr.b, arr.n);
        for (size_t i = 0; i < count && !T.oom; i++) {
            BymlNode el;
            size_t len;
            const char *s;
            Chain mgr = {0};
            if (!byml_at(arr.b, arr.n, i, &el) || !(s = byml_string(arr.b, el, &len)) || !ref_to_rel(s, len, rel, sizeof rel)) continue;
            if (!romfs_chain(&mgr, rel)) {
                T.counts->failures++;
                continue;
            }
            FN objs;
            if (fn_get(mgr.r, mgr.n, "EnvObj", &objs) && objs.n.type == BYML_ARRAY) {
                const size_t m = byml_count(objs.b, objs.n);
                for (size_t j = 0; j < m && !T.oom; j++) {
                    BymlNode o;
                    char lrel[400];
                    if (byml_at(objs.b, objs.n, j, &o) && (s = byml_string(objs.b, o, &len)) && ref_to_rel(s, len, lrel, sizeof lrel)) env_light(lrel);
                }
            }
            chain_free(&mgr);
        }
    }
    chain_free(&c);
}

/* the palette file ref (of a kind) in the pack: its index among the palettes, -1 when it is not there */
static int palette_get(const uint8_t *pack, size_t pn, const char *ref, size_t len, int kind) {
    char rel[400];
    if (!ref_to_rel(ref, len, rel, sizeof rel)) return -1;
    for (size_t i = 0; i < T.pal_n; i++)
        if (!strcmp(T.pals[i].params.file, rel)) return (int)i;
    Chain c = {0};
    if (!pack || !pack_chain(&c, pack, pn, rel) || !ENSURE(T.pals, T.pal_cap, T.pal_n)) return -1;
    SlPalette *p = &T.pals[T.pal_n++];
    p->kind = (uint8_t)kind;
    params_from_chain(&c, rel, &p->params);
    chain_free(&c);
    return (int)T.pal_n - 1;
}

static void time_entries(const FN *arr, SlTimeTable *t, const uint8_t *pack, size_t pn) {
    const size_t count = arr && arr->n.type == BYML_ARRAY ? byml_count(arr->b, arr->n) : 0;
    SlTimeEntry *es = count ? pool_alloc(count * sizeof *es) : NULL;
    size_t n = 0;
    for (size_t i = 0; es && i < count; i++) {
        BymlNode el, v;
        const Byml *b = arr->b;
        size_t len;
        const char *s;
        if (!byml_at(b, arr->n, i, &el) || el.type != BYML_DICT) continue;
        SlTimeEntry *e = &es[n++];
        float f;
        e->name = e->curve_type = e->palette_file = "";
        e->palette = -1;
        if (byml_get(b, el, "Name", &v) && (s = byml_string(b, v, &len))) e->name = pool_str(s, len);
        if (byml_get(b, el, "Hour", &v) && byml_float(b, v, &f)) e->hour = (int)f;
        if (byml_get(b, el, "Min", &v) && byml_float(b, v, &f)) e->minute = (int)f, e->has_minute = 1;
        if (byml_get(b, el, "BlendTime", &v)) byml_float(b, v, &e->blend_time);
        if (byml_get(b, el, "IsBlendCurve", &v) && v.type == BYML_BOOL) e->is_blend_curve = v.word != 0;
        BymlNode cv;
        if (byml_get(b, el, "Curve", &cv) && cv.type == BYML_DICT) {
            e->has_curve = 1;
            if (byml_get(b, cv, "Type", &v) && (s = byml_string(b, v, &len))) e->curve_type = pool_str(s, len);
            if (byml_get(b, cv, "MaxX", &v)) byml_float(b, v, &e->curve_max_x);
            if (byml_get(b, cv, "Data", &v) && v.type == BYML_ARRAY) {
                const size_t m = byml_count(b, v);
                for (size_t j = 0; j < m && j < 4; j++) {
                    BymlNode d;
                    if (byml_at(b, v, j, &d)) byml_float(b, d, &e->curve_data[j]);
                }
            }
        }
        if (byml_get(b, el, "EnvPalette", &v) && (s = byml_string(b, v, &len))) {
            e->palette_file = pool_str(s, len);
            e->palette = palette_get(pack, pn, s, len, SL_PAL_ENV);
        }
    }
    t->entry_count = n;
    t->entries = es;
}

static int table_get(const uint8_t *pack, size_t pn, const char *ref, size_t len) {
    char rel[400];
    if (!ref_to_rel(ref, len, rel, sizeof rel)) return -1;
    for (size_t i = 0; i < T.table_n; i++)
        if (!strcmp(T.tables[i].params.file, rel)) return (int)i;
    Chain c = {0};
    if (!pack || !pack_chain(&c, pack, pn, rel) || !ENSURE(T.tables, T.table_cap, T.table_n)) return -1;
    const size_t at = T.table_n++;   /* (the entries' palettes are added to T.pals, not to the tables) */
    SlTimeTable t = {0};
    params_from_chain(&c, rel, &t.params);
    FN arr;
    time_entries(fn_get(c.r, c.n, "TimeTableArray", &arr) ? &arr : NULL, &t, pack, pn);
    T.tables[at] = t;
    chain_free(&c);
    return (int)at;
}

static void slot_add(const uint8_t *pack, size_t pn, int slot, const char *condition, const char *ref, size_t len) {
    if (!len || !ENSURE(T.slots, T.slot_cap, T.slot_n)) return;
    SlSlot *s = &T.slots[T.slot_n++];
    s->slot = (uint8_t)slot, s->condition = condition, s->file = pool_str(ref, len);
    s->index = slot >= SL_SLOT_BLUESKY ? table_get(pack, pn, ref, len)
                                       : palette_get(pack, pn, ref, len, slot == SL_SLOT_DEFAULT ? SL_PAL_ENV : slot == SL_SLOT_INDOOR ? SL_PAL_FIXED : SL_PAL_AREA);
}

static const char *const SLOT_KEY[5] = {"DefaultEnvPalette", "IndoorFixedEnvPalette", "AreaUniquePalette", "BasePalette_Bluesky", "BasePalette_Cloudy"};

static void read_world(const char *world, const uint8_t *pack, size_t pn) {
    char rel[400];
    if (!world[0] || !ref_to_rel(world, strlen(world), rel, sizeof rel)) return;
    Chain c = {0};
    if (!romfs_chain(&c, rel)) {
        T.counts->failures++;
        return;
    }
    T.env.world_params.found = 1;
    params_from_chain(&c, rel, &T.env.world_params);
    for (int k = 0; k < 5; k++) {
        size_t len;
        const char *s = fn_str(c.r, c.n, SLOT_KEY[k], &len);
        if (s) slot_add(pack, pn, k + 1, NULL, s, len);
    }
    FN arr;
    if (fn_get(c.r, c.n, "ConditionEnvTimePalette", &arr) && arr.n.type == BYML_ARRAY) {
        const size_t count = byml_count(arr.b, arr.n);
        for (size_t i = 0; i < count && !T.oom; i++) {
            BymlNode el, v;
            size_t len, clen;
            const char *s, *cond = "";
            if (!byml_at(arr.b, arr.n, i, &el) || el.type != BYML_DICT) continue;
            if (byml_get(arr.b, el, "GameDataCondition", &v) && (s = byml_string(arr.b, v, &clen))) cond = pool_str(s, clen);
            for (int k = 0; k < 5; k++)
                if (byml_get(arr.b, el, SLOT_KEY[k], &v) && (s = byml_string(arr.b, v, &len))) slot_add(pack, pn, k + 1, cond, s, len);
        }
    }
    chain_free(&c);
}

static void read_env(const BancSettings *s) {
    uint8_t *pack = NULL;
    size_t fn = 0, pn = 0;
    struct ZSTD_DDict_s *dict = romfs_dict("pack.zsdic");
    uint8_t *file = romfs_read("Pack/EnvPalette.pack.zs", &fn);
    if (file && dict) pack = romfs_unzstd(file, fn, dict, &pn);
    free(file);
    if (dict) ZSTD_freeDDict(dict);
    if (!pack) T.counts->failures++;
    T.env.env_set = pool_str(s->env_set, strlen(s->env_set)), T.env.world = pool_str(s->world_mgr, strlen(s->world_mgr));
    read_env_set(s->env_set);
    read_world(s->world_mgr, pack, pn);
    free(pack);
}

const SlEnv *sl_env(void) {
    SlParams *none[2] = {&T.env.env_set_params, &T.env.world_params};   /* (a set or a world that is not there: found 0, no values, text "") */
    for (int i = 0; i < 2; i++)
        if (!none[i]->file) none[i]->file = none[i]->name = "";
    if (!T.env.env_set) T.env.env_set = T.env.world = "";
    T.env.light_count = T.elight_n, T.env.lights = T.elights;
    T.env.slot_count = T.slot_n, T.env.slots = T.slots;
    T.env.palette_count = T.pal_n, T.env.palettes = T.pals;
    T.env.table_count = T.table_n, T.env.tables = T.tables;
    return &T.env;
}

/* ---- 4. the fog volumes, and the placed objects' time table keys: one pass over the two placement lists */

static SlParams *fog_file(const char *name) {
    char rel[400];
    for (size_t i = 0; i < T.fogfile_n; i++)
        if (!strcmp(T.fogfiles[i].name, name)) return T.fogfiles[i].params;
    if (!name[0] || strpbrk(name, "/\\") || (size_t)snprintf(rel, sizeof rel, "System/GameGraphics/VolumeFogAreaParam/%s.game__gfx__VolumeFogAreaParam.bgyml", name) >= sizeof rel)
        return NULL;
    SlParams *p = NULL;
    Chain c = {0};
    if (romfs_chain(&c, rel) && (p = pool_alloc(sizeof *p))) params_from_chain(&c, rel, p);
    chain_free(&c);
    if (ENSURE(T.fogfiles, T.fogfile_cap, T.fogfile_n)) T.fogfiles[T.fogfile_n].name = pool_str(name, strlen(name)), T.fogfiles[T.fogfile_n++].params = p;
    return p;
}

static void list_entry(const Byml *b, BymlNode el, int list) {
    BymlNode v, dyn;
    size_t len;
    const char *s;
    uint64_t hash;
    if (el.type != BYML_DICT || !byml_get(b, el, "Gyaml", &v) || !(s = byml_string(b, v, &len)) || !byml_get(b, el, "Hash", &v) || !byml_u64(b, v, &hash))
        return;
    const int fogarea = len == 13 && !memcmp(s, "VolumeFogArea", 13);
    const int has_dyn = byml_get(b, el, "Dynamic", &dyn) && dyn.type == BYML_DICT;
    if (has_dyn && byml_get(b, dyn, "GameModelController_LightTimeTableParamKey", &v) && (s = byml_string(b, v, &len)) && ENSURE(T.keys, T.key_cap, T.key_n))
        T.keys[T.key_n].hash = hash, T.keys[T.key_n++].key = pool_str(s, len);
    if (!fogarea || !ENSURE(T.fog, T.fog_cap, T.fog_n)) return;
    SlFogVolume *f = &T.fog[T.fog_n++];
    f->hash = hash, f->list = (uint8_t)list, f->scale[0] = f->scale[1] = f->scale[2] = 1, f->fog_params = "";
    f->has = (uint8_t)((byml_get(b, el, "Translate", &v) && byml_vec3(b, v, f->translate) ? 1 : 0) |
                       (byml_get(b, el, "Rotate", &v) && byml_vec3(b, v, f->rotate) ? 2 : 0) |
                       (byml_get(b, el, "Scale", &v) && byml_vec3(b, v, f->scale) ? 4 : 0));
    if (has_dyn && byml_get(b, dyn, "FogParams", &v) && (s = byml_string(b, v, &len))) {
        f->fog_params = pool_str(s, len);
        f->params = fog_file(f->fog_params);
    }
    if (!f->params) T.counts->fog_unresolved++;
}

static void read_lists(const char *scene, const BancSettings *bs, const struct ZSTD_DDict_s *dict) {
    static const char *const kinds[2] = {"Static", "Dynamic"};
    for (int l = 0; l < 2; l++) {
        char rel[400];
        size_t n = 0, dn = 0;
        snprintf(rel, sizeof rel, "Banc/%s/%s_%s.bcett.byml.zs", bs->location, scene, kinds[l]);
        uint8_t *packed = romfs_read(rel, &n), *d = packed ? romfs_unzstd(packed, n, dict, &dn) : NULL;
        free(packed);
        Byml b;
        BymlNode actors;
        if (!d || !byml_open(&b, d, dn) || byml_root(&b).type != BYML_DICT) {
            T.counts->failures++;
        } else if (byml_get(&b, byml_root(&b), "Actors", &actors) && actors.type == BYML_ARRAY) {
            const size_t count = byml_count(&b, actors);
            for (size_t i = 0; i < count && !T.oom; i++) {
                BymlNode el;
                if (byml_at(&b, actors, i, &el)) list_entry(&b, el, l);
            }
        }
        free(d);
    }
}

size_t sl_fog_count(void) { return T.fog_n; }
const SlFogVolume *sl_fog(size_t i) { return i < T.fog_n ? &T.fog[i] : NULL; }

const char *sl_object_time_key(uint64_t hash) {
    for (size_t i = 0; i < T.key_n; i++)
        if (T.keys[i].hash == hash) return T.keys[i].key;
    return "";
}

/* ---- LightTimeTableList */

static void read_light_times(void) {
    static const char rel[] = "System/GameGraphics/LightTimeTableList/Main.game__gfx__LightTimeTableList.bgyml";
    Chain c = {0};
    if (!romfs_chain(&c, rel)) {
        T.counts->failures++;
        return;
    }
    FN tl;
    if (fn_get(c.r, c.n, "TimeTableList", &tl) && tl.n.type == BYML_DICT) {
        const size_t count = byml_count(tl.b, tl.n);
        T.ltt = calloc(count ? count : 1, sizeof *T.ltt);
        if (!T.ltt) T.oom = 1;
        for (size_t i = 0; T.ltt && i < count; i++) {
            const char *k;
            size_t klen;
            BymlNode tv, arr;
            if (!dict_entry(tl.b, tl.n, i, &k, &klen, &tv) || tv.type != BYML_DICT) continue;
            SlLightTimeTable *t = &T.ltt[T.ltt_n++];
            t->name = pool_str(k, klen);
            if (!byml_get(tl.b, tv, "TimeTableArray", &arr) || arr.type != BYML_ARRAY) continue;
            const size_t m = byml_count(tl.b, arr);
            SlLightTime *es = m ? pool_alloc(m * sizeof *es) : NULL;
            size_t n = 0;
            for (size_t j = 0; es && j < m; j++) {
                BymlNode el, v;
                float f;
                const char *s;
                size_t len;
                if (!byml_at(tl.b, arr, j, &el) || el.type != BYML_DICT) continue;
                SlLightTime *e = &es[n++];
                e->name = t->name, e->entry_name = "";
                if (byml_get(tl.b, el, "Hour", &v) && byml_float(tl.b, v, &f)) e->hour = (int)f;
                if (byml_get(tl.b, el, "Intensity", &v)) byml_float(tl.b, v, &e->intensity);
                if (byml_get(tl.b, el, "Name", &v) && (s = byml_string(tl.b, v, &len))) e->entry_name = pool_str(s, len);
                if (byml_get(tl.b, el, "Color", &v) && v.type == BYML_DICT) {
                    for (int ch = 0; ch < 4; ch++) {
                        BymlNode cv;
                        e->color[ch] = ch == 3 ? 1 : 0;
                        if (byml_get(tl.b, v, RGBA[ch], &cv)) byml_float(tl.b, cv, &e->color[ch]);
                    }
                }
            }
            t->count = n, t->entries = es;
        }
    }
    chain_free(&c);
    T.counts->time_tables = (int)T.ltt_n;
}

size_t sl_light_time_table_count(void) { return T.ltt_n; }
const SlLightTimeTable *sl_light_time_table(size_t i) { return i < T.ltt_n ? &T.ltt[i] : NULL; }

/* ---- the table */

size_t sl_placed_count(void) { return T.placed_n; }
const SlPlacedLight *sl_placed(size_t i) { return i < T.placed_n ? &T.placed[i] : NULL; }
size_t sl_rig_count(void) { return T.rig_n; }
const SlRig *sl_rig(size_t i) { return i < T.rig_n ? &T.rig[i] : NULL; }

int sl_load(const char *scene, SlCounts *counts, char *why, size_t cap) {
    sl_free();
    memset(counts, 0, sizeof *counts);
    const BancSettings *bs = banc_settings();
    if (!scene || !*scene || strlen(scene) >= sizeof T.scene || strcmp(scene, banc_scene()) || !bs->location[0]) {
        snprintf(why, cap, "banc_load(%s) has not been done", scene ? scene : "");
        return 0;
    }
    memcpy(T.scene, scene, strlen(scene) + 1);
    T.counts = counts;
    struct ZSTD_DDict_s *list_dict = romfs_dict("bcett.byml.zsdic");
    read_placed(bs);
    read_rig();
    read_env(bs);
    if (list_dict) read_lists(scene, bs, list_dict);
    else counts->failures++;
    if (list_dict) ZSTD_freeDDict(list_dict);
    read_light_times();
    const int baked = slb_load(scene, why, cap);   /* (the reason is for the log: a scene's list that is not there is a count) */
    if (baked < 0) T.oom = 1;
    else if (!baked) counts->failures++;
    for (int k = 0; k < 3; k++) counts->baked[k] = (int)sl_baked_count(k);
    counts->palettes = (int)T.pal_n, counts->tables = (int)T.table_n, counts->slots = (int)T.slot_n, counts->env_lights = (int)T.elight_n;
    counts->fog_volumes = (int)T.fog_n;
    if (T.oom) {
        snprintf(why, cap, "out of memory");
        sl_free();
        return 0;
    }
    return 1;
}
