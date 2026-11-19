/* (longshot) A BYML writer (host/oot_byml_write.h): the tree, the copy from the reader, and the layout the game's own files have. */
#include "oot_byml_write.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *key;
    BymlWNode *v;
} Ent;

struct BymlWNode {
    uint8_t type;
    uint32_t n, cap;   /* (a container's entries) */
    uint32_t at;       /* (while writing: where a 64-bit value was put) */
    union {
        uint64_t bits;
        char *str;
        BymlWNode **items;
        Ent *ents;
    } u;
};

#define CHUNK_NODES 256
typedef struct NodeChunk {
    struct NodeChunk *next;
    uint32_t used;
    BymlWNode nodes[CHUNK_NODES];
} NodeChunk;

struct BymlW {
    NodeChunk *chunks;
};

BymlW *bymlw_new(void) { return (BymlW *)calloc(1, sizeof(BymlW)); }

void bymlw_free(BymlW *w) {
    if (!w) return;
    for (NodeChunk *c = w->chunks, *next; c; c = next) {
        next = c->next;
        for (uint32_t i = 0; i < c->used; i++) {
            BymlWNode *n = &c->nodes[i];
            if (n->type == BYML_STRING) free(n->u.str);
            else if (n->type == BYML_ARRAY) free(n->u.items);
            else if (n->type == BYML_DICT) {
                for (uint32_t k = 0; k < n->n; k++) free(n->u.ents[k].key);
                free(n->u.ents);
            }
        }
        free(c);
    }
    free(w);
}

static BymlWNode *node_new(BymlW *w, uint8_t type) {
    if (!w->chunks || w->chunks->used == CHUNK_NODES) {
        NodeChunk *c = (NodeChunk *)calloc(1, sizeof *c);
        if (!c) return NULL;
        c->next = w->chunks, w->chunks = c;
    }
    BymlWNode *n = &w->chunks->nodes[w->chunks->used++];
    n->type = type;
    return n;
}

BymlWNode *bymlw_dict(BymlW *w) { return node_new(w, BYML_DICT); }
BymlWNode *bymlw_array(BymlW *w) { return node_new(w, BYML_ARRAY); }
BymlWNode *bymlw_null(BymlW *w) { return node_new(w, BYML_NULL); }

BymlWNode *bymlw_string(BymlW *w, const char *s) {
    BymlWNode *n = node_new(w, BYML_STRING);
    if (!n) return NULL;
    const size_t len = strlen(s);
    n->u.str = (char *)malloc(len + 1);
    if (!n->u.str) return n->type = BYML_NULL, NULL;   /* (a null node: freed as nothing) */
    memcpy(n->u.str, s, len + 1);
    return n;
}

static BymlWNode *scalar(BymlW *w, uint8_t type, uint64_t bits) {
    BymlWNode *n = node_new(w, type);
    if (n) n->u.bits = bits;
    return n;
}
BymlWNode *bymlw_bool(BymlW *w, int v) { return scalar(w, BYML_BOOL, v != 0); }
BymlWNode *bymlw_s32(BymlW *w, int32_t v) { return scalar(w, BYML_S32, (uint32_t)v); }
BymlWNode *bymlw_u32(BymlW *w, uint32_t v) { return scalar(w, BYML_U32, v); }
BymlWNode *bymlw_s64(BymlW *w, int64_t v) { return scalar(w, BYML_S64, (uint64_t)v); }
BymlWNode *bymlw_u64(BymlW *w, uint64_t v) { return scalar(w, BYML_U64, v); }
BymlWNode *bymlw_f32(BymlW *w, float v) {
    uint32_t bits;
    memcpy(&bits, &v, 4);
    return scalar(w, BYML_F32, bits);
}
BymlWNode *bymlw_f64(BymlW *w, double v) {
    uint64_t bits;
    memcpy(&bits, &v, 8);
    return scalar(w, BYML_F64, bits);
}

/* ---- containers */

static int grow(void **p, uint32_t *cap, uint32_t n, size_t size) {
    if (n < *cap) return 1;
    const uint32_t c = *cap ? *cap * 2 : 4;
    if (c < *cap) return 0;
    void *q = realloc(*p, (size_t)c * size);
    if (!q) return 0;
    *p = q, *cap = c;
    return 1;
}

int bymlw_set(BymlW *w, BymlWNode *dict, const char *key, BymlWNode *value) {
    (void)w;
    if (!dict || !value || dict->type != BYML_DICT) return 0;
    for (uint32_t i = 0; i < dict->n; i++)
        if (!strcmp(dict->u.ents[i].key, key)) return dict->u.ents[i].v = value, 1;
    if (!grow((void **)&dict->u.ents, &dict->cap, dict->n, sizeof(Ent))) return 0;
    const size_t len = strlen(key);
    char *k = (char *)malloc(len + 1);
    if (!k) return 0;
    memcpy(k, key, len + 1);
    dict->u.ents[dict->n].key = k, dict->u.ents[dict->n].v = value, dict->n++;
    return 1;
}

int bymlw_push(BymlW *w, BymlWNode *arr, BymlWNode *value) {
    (void)w;
    if (!arr || !value || arr->type != BYML_ARRAY) return 0;
    if (!grow((void **)&arr->u.items, &arr->cap, arr->n, sizeof(BymlWNode *))) return 0;
    arr->u.items[arr->n++] = value;
    return 1;
}

int bymlw_remove(BymlWNode *dict, const char *key) {
    if (!dict || dict->type != BYML_DICT) return 0;
    for (uint32_t i = 0; i < dict->n; i++)
        if (!strcmp(dict->u.ents[i].key, key)) {
            free(dict->u.ents[i].key);
            memmove(&dict->u.ents[i], &dict->u.ents[i + 1], (size_t)(dict->n - i - 1) * sizeof(Ent));
            dict->n--;
            return 1;
        }
    return 0;
}

uint8_t bymlw_type(const BymlWNode *n) { return n ? n->type : 0; }
size_t bymlw_count(const BymlWNode *n) { return n && (n->type == BYML_DICT || n->type == BYML_ARRAY) ? n->n : 0; }

BymlWNode *bymlw_get(const BymlWNode *dict, const char *key) {
    if (!dict || dict->type != BYML_DICT) return NULL;
    for (uint32_t i = 0; i < dict->n; i++)
        if (!strcmp(dict->u.ents[i].key, key)) return dict->u.ents[i].v;
    return NULL;
}

BymlWNode *bymlw_at(const BymlWNode *arr, size_t i) { return arr && arr->type == BYML_ARRAY && i < arr->n ? arr->u.items[i] : NULL; }
const char *bymlw_text(const BymlWNode *n) { return n && n->type == BYML_STRING ? n->u.str : NULL; }
int bymlw_flag(const BymlWNode *n) { return n && n->type == BYML_BOOL && n->u.bits; }
uint64_t bymlw_bits(const BymlWNode *n) {
    return n && n->type != BYML_STRING && n->type != BYML_ARRAY && n->type != BYML_DICT ? n->u.bits : 0;
}

int bymlw_number(const BymlWNode *n, double *out) {
    if (!n) return 0;
    switch (n->type) {
    case BYML_F32: {
        float f;
        const uint32_t b = (uint32_t)n->u.bits;
        memcpy(&f, &b, 4);
        return *out = f, 1;
    }
    case BYML_F64:
        memcpy(out, &n->u.bits, 8);
        return 1;
    case BYML_S32: return *out = (double)(int32_t)(uint32_t)n->u.bits, 1;
    case BYML_U32: case BYML_U64: return *out = (double)n->u.bits, 1;
    case BYML_S64: return *out = (double)(int64_t)n->u.bits, 1;
    default: return 0;
    }
}

int bymlw_entry(const BymlWNode *dict, size_t i, const char **key, BymlWNode **value) {
    if (!dict || dict->type != BYML_DICT || i >= dict->n) return 0;
    *key = dict->u.ents[i].key, *value = dict->u.ents[i].v;
    return 1;
}

/* ---- a copy of what the reader opened */

static uint32_t rd(const Byml *b, size_t o, int bytes) {
    if (o > b->n || b->n - o < (size_t)bytes) return 0;
    uint32_t v = 0;
    for (int i = 0; i < bytes; i++) v |= (uint32_t)b->d[o + (b->be ? bytes - 1 - i : i)] << (8 * i);
    return v;
}

static const char *table_text(const Byml *b, size_t table, uint32_t i) {
    if (!table || i >= rd(b, table + 1, 3)) return NULL;
    const size_t at = table + rd(b, table + 4 + 4 * (size_t)i, 4);
    if (at < table || at >= b->n || !memchr(b->d + at, 0, b->n - at)) return NULL;
    return (const char *)b->d + at;
}

typedef struct {
    BymlW *w;
    const Byml *b;
    size_t budget;
} Imp;

static BymlWNode *imp(Imp *c, BymlNode in, int depth) {
    if (depth > BYMLW_MAX_DEPTH || !c->budget) return NULL;
    c->budget--;
    const Byml *b = c->b;
    switch (in.type) {
    case BYML_STRING: {
        const char *s = table_text(b, b->strs, in.word);
        return s ? bymlw_string(c->w, s) : NULL;
    }
    case BYML_BOOL: return bymlw_bool(c->w, in.word != 0);
    case BYML_S32: return bymlw_s32(c->w, (int32_t)in.word);
    case BYML_U32: return bymlw_u32(c->w, in.word);
    case BYML_F32: {
        BymlWNode *n = scalar(c->w, BYML_F32, in.word);
        return n;
    }
    case BYML_NULL: return bymlw_null(c->w);
    case BYML_S64: case BYML_U64: case BYML_F64: {
        if (in.word > b->n || b->n - in.word < 8) return NULL;
        const uint64_t a = rd(b, in.word, 4), h = rd(b, in.word + 4, 4);
        return scalar(c->w, in.type, b->be ? a << 32 | h : h << 32 | a);
    }
    case BYML_ARRAY: case BYML_DICT: {
        const size_t off = in.word;
        if (off >= b->n || b->d[off] != in.type) return NULL;
        const size_t count = rd(b, off + 1, 3), room = b->n - off - 4;
        BymlWNode *n = in.type == BYML_DICT ? bymlw_dict(c->w) : bymlw_array(c->w);
        if (!n) return NULL;
        if (in.type == BYML_DICT) {
            if (count > room / 8) return NULL;
            for (size_t i = 0; i < count; i++) {
                const size_t e = off + 4 + 8 * i;
                const char *key = table_text(b, b->keys, rd(b, e, 3));
                BymlNode child = {b->d[e + 3], rd(b, e + 4, 4)};
                BymlWNode *v = key ? imp(c, child, depth + 1) : NULL;
                if (!v || !bymlw_set(c->w, n, key, v)) return NULL;
            }
        } else {
            const size_t types = (count + 3) & ~(size_t)3;
            if (types > room || count > (room - types) / 4) return NULL;
            for (size_t i = 0; i < count; i++) {
                BymlNode child = {b->d[off + 4 + i], rd(b, off + 4 + types + 4 * i, 4)};
                BymlWNode *v = imp(c, child, depth + 1);
                if (!v || !bymlw_push(c->w, n, v)) return NULL;
            }
        }
        return n;
    }
    default: return NULL;
    }
}

BymlWNode *bymlw_import(BymlW *w, const Byml *b, BymlNode node) {
    /* (a file's containers may be shared by several parents, so a tree can be larger than the file has bytes; a cycle is stopped by the
       depth and by this: 64 nodes a byte of the file is far more than any file has) */
    Imp c = {w, b, 64 * b->n + 4096};
    return imp(&c, node, 0);
}

/* ---- writing */

typedef struct {
    uint8_t *d;
    size_t n, cap;
    int fail;
} Out;

static void put(Out *o, const void *p, size_t k) {
    if (o->fail) return;
    if (o->cap - o->n < k) {
        size_t cap = o->cap ? o->cap : 4096;
        while (cap - o->n < k) {
            if (cap > ((size_t)1 << 31)) return (void)(o->fail = 1);
            cap *= 2;
        }
        uint8_t *q = (uint8_t *)realloc(o->d, cap);
        if (!q) return (void)(o->fail = 1);
        o->d = q, o->cap = cap;
    }
    if (k) memcpy(o->d + o->n, p, k);
    o->n += k;
    if (o->n > 0x7fffffffu) o->fail = 1;
}
static void put32(Out *o, uint32_t v) {
    const uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    put(o, b, 4);
}
static void put24(Out *o, uint32_t v) {
    const uint8_t b[3] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16)};
    put(o, b, 3);
}
static void put64(Out *o, uint64_t v) { put32(o, (uint32_t)v), put32(o, (uint32_t)(v >> 32)); }
static void pad4(Out *o) {
    static const uint8_t zero[4] = {0};
    put(o, zero, (4 - (o->n & 3)) & 3);
}
static void patch32(Out *o, size_t at, uint32_t v) {
    if (o->fail || at + 4 > o->n) return;
    o->d[at] = (uint8_t)v, o->d[at + 1] = (uint8_t)(v >> 8), o->d[at + 2] = (uint8_t)(v >> 16), o->d[at + 3] = (uint8_t)(v >> 24);
}

typedef struct {
    const char **v;
    size_t n, cap;
    int fail;
} Strs;

static void strs_add(Strs *s, const char *p) {
    if (s->fail) return;
    if (s->n == s->cap) {
        const size_t cap = s->cap ? s->cap * 2 : 256;
        const char **q = (const char **)realloc((void *)s->v, cap * sizeof *q);
        if (!q) return (void)(s->fail = 1);
        s->v = q, s->cap = cap;
    }
    s->v[s->n++] = p;
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }
static int cmp_ent(const void *a, const void *b) { return strcmp(((const Ent *)a)->key, ((const Ent *)b)->key); }

/* sorts and drops the duplicates */
static void strs_close(Strs *s) {
    if (s->n > 1) qsort((void *)s->v, s->n, sizeof *s->v, cmp_str);
    size_t k = 0;
    for (size_t i = 0; i < s->n; i++)
        if (!k || strcmp(s->v[k - 1], s->v[i])) s->v[k++] = s->v[i];
    s->n = k;
}

static uint32_t strs_index(const Strs *s, const char *p) {
    const char *const *at = (const char *const *)bsearch(&p, (void *)s->v, s->n, sizeof *s->v, cmp_str);
    return at ? (uint32_t)(at - s->v) : 0;
}

/* every key and string of the tree, and each dictionary's entries in key order. 0 when too deep or too large */
static int gather(BymlWNode *n, int depth, Strs *keys, Strs *strs) {
    if (depth > BYMLW_MAX_DEPTH) return 0;
    if (n->type == BYML_STRING) strs_add(strs, n->u.str);
    else if (n->type == BYML_ARRAY) {
        if (n->n > 0xffffff) return 0;
        for (uint32_t i = 0; i < n->n; i++)
            if (!gather(n->u.items[i], depth + 1, keys, strs)) return 0;
    } else if (n->type == BYML_DICT) {
        if (n->n > 0xffffff) return 0;
        if (n->n > 1) qsort(n->u.ents, n->n, sizeof(Ent), cmp_ent);
        for (uint32_t i = 0; i < n->n; i++) {
            strs_add(keys, n->u.ents[i].key);
            if (!gather(n->u.ents[i].v, depth + 1, keys, strs)) return 0;
        }
    }
    return !keys->fail && !strs->fail;
}

static void put_table(Out *o, const Strs *s) {
    const size_t start = o->n;
    put32(o, 0xc2u | (uint32_t)s->n << 8);
    size_t off = 4 + 4 * (s->n + 1);
    for (size_t i = 0; i < s->n; i++) put32(o, (uint32_t)off), off += strlen(s->v[i]) + 1;
    put32(o, (uint32_t)off);
    for (size_t i = 0; i < s->n; i++) put(o, s->v[i], strlen(s->v[i]) + 1);
    pad4(o);
    (void)start;
}

static void wide_values(Out *o, BymlWNode *n) {
    if (n->type == BYML_DICT) {
        for (uint32_t i = 0; i < n->n; i++) wide_values(o, n->u.ents[i].v);
    } else if (n->type == BYML_ARRAY) {
        for (uint32_t i = 0; i < n->n; i++) wide_values(o, n->u.items[i]);
    } else if (n->type == BYML_S64 || n->type == BYML_U64 || n->type == BYML_F64) {
        n->at = (uint32_t)o->n;
        put64(o, n->u.bits);
    }
}

typedef struct {
    Out *o;
    const Strs *keys, *strs;
} Emit;

static uint32_t field(const Emit *e, const BymlWNode *c) {
    switch (c->type) {
    case BYML_STRING: return strs_index(e->strs, c->u.str);
    case BYML_BOOL: return c->u.bits ? 1 : 0;
    case BYML_S32: case BYML_F32: case BYML_U32: return (uint32_t)c->u.bits;
    case BYML_S64: case BYML_U64: case BYML_F64: return c->at;
    default: return 0;   /* (null, and the containers: patched once placed) */
    }
}

static int container_type(uint8_t t) { return t == BYML_ARRAY || t == BYML_DICT; }

static uint32_t emit(const Emit *e, BymlWNode *n) {
    Out *o = e->o;
    const uint32_t at = (uint32_t)o->n;
    size_t words;   /* where the children's words are */
    if (n->type == BYML_DICT) {
        put32(o, 0xc1u | n->n << 8);
        words = o->n + 4;
        for (uint32_t i = 0; i < n->n; i++) {
            const BymlWNode *c = n->u.ents[i].v;
            put24(o, strs_index(e->keys, n->u.ents[i].key));
            const uint8_t t = c->type;
            put(o, &t, 1);
            put32(o, field(e, c));
        }
    } else {
        put32(o, 0xc0u | n->n << 8);
        for (uint32_t i = 0; i < n->n; i++) put(o, &n->u.items[i]->type, 1);
        pad4(o);
        words = o->n;
        for (uint32_t i = 0; i < n->n; i++) put32(o, field(e, n->u.items[i]));
    }
    for (uint32_t i = 0; i < n->n; i++) {
        BymlWNode *c = n->type == BYML_DICT ? n->u.ents[i].v : n->u.items[i];
        if (!container_type(c->type)) continue;
        const uint32_t child = emit(e, c);
        patch32(o, words + (n->type == BYML_DICT ? 8 : 4) * i, child);
    }
    return at;
}

uint8_t *bymlw_write(BymlWNode *root, size_t *n) {
    if (!root || !container_type(root->type)) return NULL;
    Strs keys = {0}, strs = {0};
    Out o = {0};
    uint8_t *result = NULL;
    if (!gather(root, 0, &keys, &strs)) goto done;
    strs_close(&keys), strs_close(&strs);
    static const uint8_t blank[16] = {0};
    put(&o, blank, 16);
    const size_t kt = keys.n ? o.n : 0;
    if (keys.n) put_table(&o, &keys);
    const size_t st = strs.n ? o.n : 0;
    if (strs.n) put_table(&o, &strs);
    wide_values(&o, root);
    const Emit e = {&o, &keys, &strs};
    const uint32_t root_at = emit(&e, root);
    if (o.fail) goto done;
    o.d[0] = 'Y', o.d[1] = 'B', o.d[2] = 7, o.d[3] = 0;
    patch32(&o, 4, (uint32_t)kt), patch32(&o, 8, (uint32_t)st), patch32(&o, 12, root_at);
    result = o.d, *n = o.n, o.d = NULL;
done:
    free(o.d), free((void *)keys.v), free((void *)strs.v);
    return result;
}
