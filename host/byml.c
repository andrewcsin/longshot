/* (longshot) BYML read into a tree and written back: byml.h has the format and the rules. Longshot's own. */
#include "byml.h"
#include <stdlib.h>
#include <string.h>

/* ---- nodes */
BymlNode *byml_new(uint8_t type) {
    BymlNode *node = (BymlNode *)calloc(1, sizeof *node);
    if (node) node->type = type;
    return node;
}

void byml_node_free(BymlNode *node) {
    if (!node) return;
    for (int i = 0; i < node->n; i++) {
        byml_node_free(node->items[i]);
        if (node->keys) free(node->keys[i]);
    }
    free(node->items), free(node->keys), free(node->hashes), free(node->str);
    free(node);
}

void byml_free(Byml *b) {
    byml_node_free(b->root);
    b->root = NULL;
}

static int is_container(uint8_t t) { return t == BYML_ARRAY || t == BYML_DICT || t == BYML_HASH32 || t == BYML_HASH64; }

static char *dup_bytes(const char *s, size_t n) {
    char *d = (char *)malloc(n + 1);
    if (!d) return NULL;
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

/* room for one more child */
static int grow(BymlNode *c) {
    if (c->n < c->cap) return 1;
    const int cap = c->cap ? c->cap * 2 : 4;
    BymlNode **items = (BymlNode **)realloc(c->items, sizeof *items * (size_t)cap);
    if (!items) return 0;
    c->items = items;
    if (c->type == BYML_DICT) {
        char **keys = (char **)realloc(c->keys, sizeof *keys * (size_t)cap);
        if (!keys) return 0;
        c->keys = keys;
    }
    if (c->type == BYML_HASH32 || c->type == BYML_HASH64) {
        uint64_t *hashes = (uint64_t *)realloc(c->hashes, sizeof *hashes * (size_t)cap);
        if (!hashes) return 0;
        c->hashes = hashes;
    }
    c->cap = cap;
    return 1;
}

BymlNode *byml_copy(const BymlNode *node) {
    BymlNode *c = byml_new(node->type);
    if (!c) return NULL;
    c->bits = node->bits, c->len = node->len;
    if (node->str && !(c->str = dup_bytes(node->str, node->len))) goto fail;
    for (int i = 0; i < node->n; i++) {
        if (!grow(c)) goto fail;
        if (c->keys && !(c->keys[c->n] = dup_bytes(node->keys[i], strlen(node->keys[i])))) goto fail;
        if (c->hashes) c->hashes[c->n] = node->hashes[i];
        if (!(c->items[c->n] = byml_copy(node->items[i]))) {
            if (c->keys) free(c->keys[c->n]);
            goto fail;
        }
        c->n++;
    }
    return c;
fail:
    byml_node_free(c);
    return NULL;
}

int byml_dict_find(const BymlNode *dict, const char *key) {
    if (!dict || dict->type != BYML_DICT) return -1;
    int lo = 0, hi = dict->n;
    while (lo < hi) {
        const int m = lo + (hi - lo) / 2, c = strcmp(dict->keys[m], key);
        if (!c) return m;
        if (c < 0) lo = m + 1;
        else hi = m;
    }
    return -1;
}

int byml_hash_find(const BymlNode *map, uint64_t hash) {
    if (!map || (map->type != BYML_HASH32 && map->type != BYML_HASH64)) return -1;
    for (int i = 0; i < map->n; i++)
        if (map->hashes[i] == hash) return i;
    return -1;
}

int byml_insert(BymlNode *c, int at, const char *key, uint64_t hash, BymlNode *child) {
    if (!c || !is_container(c->type) || !child || !grow(c)) return 0;
    char *k = NULL;
    if (c->type == BYML_DICT) {
        if (!key || byml_dict_find(c, key) >= 0 || !(k = dup_bytes(key, strlen(key)))) return 0;
        at = 0;
        while (at < c->n && strcmp(c->keys[at], key) < 0) at++;
    } else if (c->type != BYML_ARRAY) {
        if (byml_hash_find(c, hash) >= 0) return 0;
        at = 0;
        while (at < c->n && c->hashes[at] < hash) at++;
    } else if (at < 0 || at > c->n) {
        at = c->n;
    }
    memmove(c->items + at + 1, c->items + at, sizeof *c->items * (size_t)(c->n - at));
    c->items[at] = child;
    if (c->keys) memmove(c->keys + at + 1, c->keys + at, sizeof *c->keys * (size_t)(c->n - at)), c->keys[at] = k;
    if (c->hashes) memmove(c->hashes + at + 1, c->hashes + at, sizeof *c->hashes * (size_t)(c->n - at)), c->hashes[at] = hash;
    c->n++;
    return 1;
}

void byml_remove(BymlNode *c, int i) {
    if (!c || i < 0 || i >= c->n) return;
    byml_node_free(c->items[i]);
    if (c->keys) free(c->keys[i]);
    memmove(c->items + i, c->items + i + 1, sizeof *c->items * (size_t)(c->n - i - 1));
    if (c->keys) memmove(c->keys + i, c->keys + i + 1, sizeof *c->keys * (size_t)(c->n - i - 1));
    if (c->hashes) memmove(c->hashes + i, c->hashes + i + 1, sizeof *c->hashes * (size_t)(c->n - i - 1));
    c->n--;
}

int byml_equal(const BymlNode *a, const BymlNode *b) {
    if (!a || !b) return a == b;
    if (a->type != b->type || a->bits != b->bits || a->len != b->len || a->n != b->n) return 0;
    if ((a->str || b->str) && (!a->str || !b->str || memcmp(a->str, b->str, a->len))) return 0;
    for (int i = 0; i < a->n; i++) {
        if (a->keys && strcmp(a->keys[i], b->keys[i])) return 0;
        if (a->hashes && a->hashes[i] != b->hashes[i]) return 0;
        if (!byml_equal(a->items[i], b->items[i])) return 0;
    }
    return 1;
}

/* ---- reading */
typedef struct {
    const uint8_t *p;
    size_t n;
    int be;
    long nodes;
    uint64_t bytes;         /* (the strings, keys and binaries copied so far: BYML_BYTES at most) */
    const char *why;
    const char **keys, **strs;
    uint32_t *key_lens, *str_lens;
    uint32_t nkeys, nstrs;
} Reader;

static uint32_t rd32(const Reader *r, size_t at) {
    const uint8_t *q = r->p + at;
    return r->be ? (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3]
                 : (uint32_t)q[3] << 24 | (uint32_t)q[2] << 16 | (uint32_t)q[1] << 8 | q[0];
}
static uint64_t rd64(const Reader *r, size_t at) {
    const uint64_t a = rd32(r, at), b = rd32(r, at + 4);
    return r->be ? a << 32 | b : b << 32 | a;
}
/* the u24 after a type byte (a container's count), or of a dictionary entry's first three bytes (its key's index) */
static uint32_t count_at(const Reader *r, size_t at) {
    const uint8_t *q = r->p + at + 1;
    return r->be ? (uint32_t)q[0] << 16 | (uint32_t)q[1] << 8 | q[2] : (uint32_t)q[2] << 16 | (uint32_t)q[1] << 8 | q[0];
}
static uint32_t key_at(const Reader *r, size_t at) {
    const uint8_t *q = r->p + at;
    return r->be ? (uint32_t)q[0] << 16 | (uint32_t)q[1] << 8 | q[2] : (uint32_t)q[2] << 16 | (uint32_t)q[1] << 8 | q[0];
}
static int fits(const Reader *r, uint64_t at, uint64_t len) { return at <= r->n && len <= r->n - at; }

/* a key or string table at off (0: none) */
static int read_table(Reader *r, uint32_t off, const char ***out, uint32_t **lens, uint32_t *count) {
    *count = 0;
    if (!off) return 1;
    if (!fits(r, off, 4) || r->p[off] != 0xC2) return r->why = "a key or string table is not one", 0;
    const uint32_t c = count_at(r, off);
    if (!fits(r, (uint64_t)off + 4, ((uint64_t)c + 1) * 4)) return r->why = "a key or string table lies outside the file", 0;
    *out = (const char **)malloc(sizeof **out * ((size_t)c + 1));
    *lens = (uint32_t *)malloc(sizeof **lens * ((size_t)c + 1));
    if (!*out || !*lens) return r->why = "out of memory", 0;
    const uint64_t first = (uint64_t)off + 4 + ((uint64_t)c + 1) * 4;
    for (uint32_t i = 0; i < c; i++) {
        const uint64_t s = (uint64_t)off + rd32(r, off + 4 + (size_t)i * 4);
        if (s < first || s >= r->n) return r->why = "a string lies outside its table", 0;
        const uint8_t *end = (const uint8_t *)memchr(r->p + s, 0, r->n - (size_t)s);
        if (!end) return r->why = "a string has no end", 0;
        (*out)[i] = (const char *)r->p + s;
        (*lens)[i] = (uint32_t)(end - (r->p + s));
    }
    *count = c;
    return 1;
}

static BymlNode *read_value(Reader *r, uint8_t type, uint32_t word, int depth);

/* len more bytes copied out of the document: 0 past BYML_BYTES (a string referred to many times is a copy each time) */
static int spend(Reader *r, size_t len) {
    if ((r->bytes += len + 1) > BYML_BYTES) return r->why = "too many bytes of strings, keys and binaries", 0;
    return 1;
}

/* a dictionary's or hash map's children sorted by key (the game looks keys up by halves): the order kept by its file when
   sorted already; a key twice is refused. Insertion sort while the input is sorted, qsort else. The node being sorted is
   the comparator's through a thread's own variable: content.read's reader thread and the main thread both read BYML */
static _Thread_local const BymlNode *sorting;
static int by_key(const void *a, const void *b) {
    const int x = *(const int *)a, y = *(const int *)b;
    if (sorting->type == BYML_DICT) return strcmp(sorting->keys[x], sorting->keys[y]);
    return sorting->hashes[x] < sorting->hashes[y] ? -1 : sorting->hashes[x] > sorting->hashes[y];
}
static int sort_children(Reader *r, BymlNode *c) {
    int sorted = 1;
    for (int i = 1; i < c->n && sorted; i++)
        sorted = c->type == BYML_DICT ? strcmp(c->keys[i - 1], c->keys[i]) < 0 : c->hashes[i - 1] < c->hashes[i];
    if (sorted) return 1;
    int *o = (int *)malloc(sizeof *o * (size_t)c->n);
    BymlNode **items = (BymlNode **)malloc(sizeof *items * (size_t)c->n);
    char **keys = c->keys ? (char **)malloc(sizeof *keys * (size_t)c->n) : NULL;
    uint64_t *hashes = c->hashes ? (uint64_t *)malloc(sizeof *hashes * (size_t)c->n) : NULL;
    if (!o || !items || (c->keys && !keys) || (c->hashes && !hashes)) {
        free(o), free(items), free(keys), free(hashes);
        return r->why = "out of memory", 0;
    }
    for (int i = 0; i < c->n; i++) o[i] = i;
    sorting = c;
    qsort(o, (size_t)c->n, sizeof *o, by_key);
    int dup = 0;
    for (int i = 0; i < c->n; i++) {
        items[i] = c->items[o[i]];
        if (keys) keys[i] = c->keys[o[i]];
        if (hashes) hashes[i] = c->hashes[o[i]];
        if (i && !dup) dup = keys ? !strcmp(keys[i - 1], keys[i]) : hashes[i - 1] == hashes[i];
    }
    memcpy(c->items, items, sizeof *items * (size_t)c->n);
    if (keys) memcpy(c->keys, keys, sizeof *keys * (size_t)c->n);
    if (hashes) memcpy(c->hashes, hashes, sizeof *hashes * (size_t)c->n);
    free(o), free(items), free(keys), free(hashes);
    if (dup) return r->why = "a dictionary or hash map with a key twice", 0;
    return 1;
}

static BymlNode *read_container(Reader *r, uint8_t type, uint32_t off, int depth) {
    if (depth > BYML_DEPTH) return r->why = "containers too deep inside each other", NULL;
    if (!fits(r, off, 4) || r->p[off] != type) return r->why = "a container is not where its offset says", NULL;
    const uint32_t c = count_at(r, off);
    uint64_t need;
    switch (type) {
    case BYML_ARRAY: need = 4 + (((uint64_t)c + 3) & ~(uint64_t)3) + (uint64_t)c * 4; break;
    case BYML_DICT: need = 4 + (uint64_t)c * 8; break;
    case BYML_HASH32: need = 4 + (uint64_t)c * 9; break;
    default: need = 4 + (uint64_t)c * 13; break;
    }
    if (!fits(r, off, need)) return r->why = "a container lies outside the file", NULL;
    if ((r->nodes += c) > BYML_NODES) return r->why = "too many nodes", NULL;
    BymlNode *node = byml_new(type);
    if (!node) return r->why = "out of memory", NULL;
    for (uint32_t i = 0; i < c; i++) {
        uint8_t t;
        uint32_t word, key = 0;
        uint64_t hash = 0;
        if (type == BYML_ARRAY) {
            t = r->p[off + 4 + i];
            word = rd32(r, off + 4 + ((c + 3) & ~3u) + (size_t)i * 4);
        } else if (type == BYML_DICT) {
            key = key_at(r, off + 4 + (size_t)i * 8);
            t = r->p[off + 4 + (size_t)i * 8 + 3];
            word = rd32(r, off + 4 + (size_t)i * 8 + 4);
            if (key >= r->nkeys) {
                r->why = "a dictionary's key is not in the key table";
                goto fail;
            }
        } else if (type == BYML_HASH32) {
            hash = rd32(r, off + 4 + (size_t)i * 8);
            word = rd32(r, off + 4 + (size_t)i * 8 + 4);
            t = r->p[off + 4 + (size_t)c * 8 + i];
        } else {
            hash = rd64(r, off + 4 + (size_t)i * 12);
            word = rd32(r, off + 4 + (size_t)i * 12 + 8);
            t = r->p[off + 4 + (size_t)c * 12 + i];
        }
        BymlNode *child = read_value(r, t, word, depth + 1);
        if (!child || !grow(node)) {
            byml_node_free(child);
            if (!r->why) r->why = "out of memory";
            goto fail;
        }
        if (type == BYML_DICT && (!spend(r, r->key_lens[key]) || !(node->keys[node->n] = dup_bytes(r->keys[key], r->key_lens[key])))) {
            byml_node_free(child);
            if (!r->why) r->why = "out of memory";
            goto fail;
        }
        if (node->hashes) node->hashes[node->n] = hash;
        node->items[node->n++] = child;
    }
    if (type != BYML_ARRAY && !sort_children(r, node)) goto fail;
    return node;
fail:
    byml_node_free(node);
    return NULL;
}

static BymlNode *read_value(Reader *r, uint8_t type, uint32_t word, int depth) {
    if (++r->nodes > BYML_NODES) return r->why = "too many nodes", NULL;
    if (is_container(type)) return read_container(r, type, word, depth);
    BymlNode *node = byml_new(type);
    if (!node) return r->why = "out of memory", NULL;
    switch (type) {
    case BYML_STRING:
        if (word >= r->nstrs) {
            r->why = "a string is not in the string table";
            goto fail;
        }
        node->len = r->str_lens[word];
        if (!spend(r, node->len)) goto fail;
        if (!(node->str = dup_bytes(r->strs[word], node->len))) goto oom;
        break;
    case BYML_BINARY: {
        if (!fits(r, word, 4) || !fits(r, (uint64_t)word + 4, rd32(r, word))) {
            r->why = "a binary lies outside the file";
            goto fail;
        }
        node->len = rd32(r, word);
        if (!spend(r, node->len)) goto fail;
        if (!(node->str = dup_bytes((const char *)r->p + word + 4, node->len))) goto oom;
        break;
    }
    case BYML_BOOL: case BYML_INT: case BYML_FLOAT: case BYML_UINT:
        node->bits = word;
        break;
    case BYML_INT64: case BYML_UINT64: case BYML_DOUBLE:
        if (!fits(r, word, 8)) {
            r->why = "a 64-bit value lies outside the file";
            goto fail;
        }
        node->bits = rd64(r, word);
        break;
    case BYML_NULL:
        break;
    default:
        r->why = "a node of a type this does not read";
        goto fail;
    }
    return node;
oom:
    r->why = "out of memory";
fail:
    byml_node_free(node);
    return NULL;
}

int byml_read(const uint8_t *data, size_t n, Byml *b, const char **why) {
    memset(b, 0, sizeof *b);
    Reader r = {data, n, 0, 0, 0, NULL, NULL, NULL, NULL, NULL, 0, 0};
    *why = NULL;
    if (n < 16 || !((data[0] == 'B' && data[1] == 'Y') || (data[0] == 'Y' && data[1] == 'B'))) return *why = "not a BYML document", 0;
    r.be = data[0] == 'B';
    const int version = r.be ? data[2] << 8 | data[3] : data[3] << 8 | data[2];
    if (version < 2 || version > 7) return *why = "a BYML version this does not read", 0;
    const uint32_t keys = rd32(&r, 4), strs = rd32(&r, 8), root = rd32(&r, 12);
    int ok = read_table(&r, keys, &r.keys, &r.key_lens, &r.nkeys) && read_table(&r, strs, &r.strs, &r.str_lens, &r.nstrs);
    if (ok && root) {
        if (!fits(&r, root, 4) || !is_container(data[root])) r.why = "the root is not a container", ok = 0;
        else ok = (b->root = read_container(&r, data[root], root, 0)) != NULL;
    }
    free(r.keys), free(r.strs), free(r.key_lens), free(r.str_lens);
    if (!ok) {
        byml_free(b);
        *why = r.why ? r.why : "out of memory";
        return 0;
    }
    b->big_endian = r.be, b->version = version;
    return 1;
}

/* ---- writing */
typedef struct {
    uint8_t *b;
    size_t n, cap;
    int be, fail;
    const char **keys, **strs;
    size_t nkeys, nstrs, cap_keys, cap_strs;
} Writer;

static size_t reserve(Writer *w, size_t len, size_t align) {
    size_t at = (w->n + align - 1) & ~(align - 1);
    if (w->fail || at + len > BYML_MAX) return w->fail = 1, 0;
    if (at + len > w->cap) {
        size_t cap = w->cap ? w->cap : 4096;
        while (cap < at + len) cap *= 2;
        uint8_t *grown = (uint8_t *)realloc(w->b, cap);
        if (!grown) return w->fail = 1, 0;
        w->b = grown, w->cap = cap;
    }
    memset(w->b + w->n, 0, at + len - w->n);
    w->n = at + len;
    return at;
}
static void wr32(Writer *w, size_t at, uint32_t v) {
    if (w->fail) return;
    uint8_t *q = w->b + at;
    for (int i = 0; i < 4; i++) q[w->be ? 3 - i : i] = (uint8_t)(v >> 8 * i);
}
static void wr64(Writer *w, size_t at, uint64_t v) {
    wr32(w, at + (w->be ? 4 : 0), (uint32_t)v);
    wr32(w, at + (w->be ? 0 : 4), (uint32_t)(v >> 32));
}
static void wr24(Writer *w, size_t at, uint32_t v) {   /* (the 3 bytes at at: a count after its type, a key's index) */
    if (w->fail) return;
    uint8_t *q = w->b + at;
    for (int i = 0; i < 3; i++) q[w->be ? 2 - i : i] = (uint8_t)(v >> 8 * i);
}

static void add_string(Writer *w, const char ***v, size_t *n, size_t *cap, const char *s) {
    if (*n == *cap) {
        const size_t c = *cap ? *cap * 2 : 64;
        const char **grown = (const char **)realloc(*v, sizeof *grown * c);
        if (!grown) {
            w->fail = 1;
            return;
        }
        *v = grown, *cap = c;
    }
    (*v)[(*n)++] = s;
}
static void collect(Writer *w, const BymlNode *node) {
    if (node->type == BYML_STRING) add_string(w, &w->strs, &w->nstrs, &w->cap_strs, node->str);
    for (int i = 0; i < node->n; i++) {
        if (node->type == BYML_DICT) add_string(w, &w->keys, &w->nkeys, &w->cap_keys, node->keys[i]);
        collect(w, node->items[i]);
    }
}
static int str_cmp(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }
static size_t unique(const char **v, size_t n) {
    if (!n) return 0;
    qsort(v, n, sizeof *v, str_cmp);
    size_t u = 1;
    for (size_t i = 1; i < n; i++)
        if (strcmp(v[u - 1], v[i])) v[u++] = v[i];
    return u;
}
static uint32_t index_of(const char **v, size_t n, const char *s) {
    const char **hit = (const char **)bsearch(&s, v, n, sizeof *v, str_cmp);
    return hit ? (uint32_t)(hit - v) : 0;
}

/* a key or string table: its offset, 0 for none */
static size_t write_table(Writer *w, const char **v, size_t count) {
    if (!count) return 0;
    if (count > 0xFFFFFF) return w->fail = 1, 0;
    const size_t at = reserve(w, 4 + (count + 1) * 4, 4);
    if (w->fail) return 0;
    w->b[at] = 0xC2;
    wr24(w, at + 1, (uint32_t)count);
    for (size_t i = 0; i < count; i++) {
        const size_t len = strlen(v[i]) + 1, s = reserve(w, len, 1);
        if (w->fail) return 0;
        memcpy(w->b + s, v[i], len);
        wr32(w, at + 4 + i * 4, (uint32_t)(s - at));
    }
    wr32(w, at + 4 + count * 4, (uint32_t)(w->n - at));
    reserve(w, 0, 4);
    return at;
}

static uint32_t write_value(Writer *w, const BymlNode *node, int depth);

/* the order a container's children are written in: a dictionary's by key, a hash map's by hash, an array's as it is */
static int *child_order(const BymlNode *c) {
    int *o = (int *)malloc(sizeof *o * ((size_t)c->n + 1));
    if (!o) return NULL;
    for (int i = 0; i < c->n; i++) o[i] = i;
    for (int i = 1; i < c->n; i++)   /* (insertion sort: the tree keeps them sorted, so this is one pass) */
        for (int j = i; j > 0; j--) {
            const int x = o[j - 1], y = o[j];
            const int after = c->type == BYML_DICT ? strcmp(c->keys[x], c->keys[y]) > 0
                              : c->type == BYML_ARRAY ? 0 : c->hashes[x] > c->hashes[y];
            if (!after) break;
            o[j - 1] = y, o[j] = x;
        }
    return o;
}

static size_t write_container(Writer *w, const BymlNode *c, int depth) {
    if (depth > BYML_DEPTH || c->n > 0xFFFFFF) return w->fail = 1, 0;
    const size_t n = (size_t)c->n;
    size_t size, slots;
    switch (c->type) {
    case BYML_ARRAY: slots = 4 + ((n + 3) & ~(size_t)3); size = slots + n * 4; break;
    case BYML_DICT: slots = 4; size = 4 + n * 8; break;
    case BYML_HASH32: slots = 4; size = ((4 + n * 9) + 3) & ~(size_t)3; break;
    default: slots = 4; size = ((4 + n * 13) + 3) & ~(size_t)3; break;
    }
    const size_t at = reserve(w, size, 4);
    int *o = w->fail ? NULL : child_order(c);
    if (!o) return w->fail = 1, 0;
    w->b[at] = c->type;
    wr24(w, at + 1, (uint32_t)n);
    for (size_t k = 0; k < n && !w->fail; k++) {
        const BymlNode *child = c->items[o[k]];
        const uint32_t word = write_value(w, child, depth + 1);
        if (w->fail) break;
        switch (c->type) {
        case BYML_ARRAY:
            w->b[at + 4 + k] = child->type;
            wr32(w, at + slots + k * 4, word);
            break;
        case BYML_DICT:
            wr24(w, at + 4 + k * 8, index_of(w->keys, w->nkeys, c->keys[o[k]]));
            w->b[at + 4 + k * 8 + 3] = child->type;
            wr32(w, at + 4 + k * 8 + 4, word);
            break;
        case BYML_HASH32:
            wr32(w, at + 4 + k * 8, (uint32_t)c->hashes[o[k]]);
            wr32(w, at + 4 + k * 8 + 4, word);
            w->b[at + 4 + n * 8 + k] = child->type;
            break;
        default:
            wr64(w, at + 4 + k * 12, c->hashes[o[k]]);
            wr32(w, at + 4 + k * 12 + 8, word);
            w->b[at + 4 + n * 12 + k] = child->type;
            break;
        }
    }
    free(o);
    return at;
}

static uint32_t write_value(Writer *w, const BymlNode *node, int depth) {
    size_t at;
    switch (node->type) {
    case BYML_STRING: return index_of(w->strs, w->nstrs, node->str);
    case BYML_BINARY:
        if (node->len > 0xFFFFFFFFu) return w->fail = 1, 0;
        at = reserve(w, 4 + node->len, 4);
        if (w->fail) return 0;
        wr32(w, at, (uint32_t)node->len);
        memcpy(w->b + at + 4, node->str, node->len);
        return (uint32_t)at;
    case BYML_BOOL: return node->bits != 0;
    case BYML_INT: case BYML_FLOAT: case BYML_UINT: return (uint32_t)node->bits;
    case BYML_INT64: case BYML_UINT64: case BYML_DOUBLE:
        at = reserve(w, 8, 8);
        wr64(w, at, node->bits);
        return (uint32_t)at;
    case BYML_NULL: return 0;
    default:
        if (!is_container(node->type)) return w->fail = 1, 0;
        return (uint32_t)write_container(w, node, depth);
    }
}

uint8_t *byml_write(const Byml *b, size_t *n) {
    Writer w;
    memset(&w, 0, sizeof w);
    w.be = b->big_endian;
    if (b->root && !is_container(b->root->type)) return NULL;
    if (b->root) collect(&w, b->root);
    w.nkeys = unique(w.keys, w.nkeys), w.nstrs = unique(w.strs, w.nstrs);
    const size_t head = reserve(&w, 16, 4);
    if (!w.fail) {
        w.b[head] = w.be ? 'B' : 'Y', w.b[head + 1] = w.be ? 'Y' : 'B';
        const int v = b->version ? b->version : 7;
        w.b[head + 2] = (uint8_t)(w.be ? v >> 8 : v), w.b[head + 3] = (uint8_t)(w.be ? v : v >> 8);
    }
    const size_t keys = write_table(&w, w.keys, w.nkeys), strs = write_table(&w, w.strs, w.nstrs);
    const size_t root = b->root ? write_container(&w, b->root, 0) : 0;
    wr32(&w, 4, (uint32_t)keys), wr32(&w, 8, (uint32_t)strs), wr32(&w, 12, (uint32_t)root);
    free(w.keys), free(w.strs);
    if (w.fail) {
        free(w.b);
        return NULL;
    }
    *n = w.n;
    return w.b;
}
