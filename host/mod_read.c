/* (longshot) Facts read from the game's data: host/mod_read.h has the formats and the rules. */
#include "mod_read.h"
#include "mod_text.h"
#include "restbl.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define strdup _strdup   /* (the C runtime's own name: the Windows build links without oldnames.lib, issue 439) */
#endif

/* ---- a BYML document's bytes, read in place ---- */

typedef struct {
    const uint8_t *d;
    size_t n;
    int be;
    uint32_t keys, strs;   /* the key and string tables' offsets (0: none) */
    uint32_t nkeys, nstrs;
} Doc;

static uint32_t rd(const Doc *x, size_t o, int bytes) {
    uint32_t v = 0;
    for (int i = 0; i < bytes; i++) v |= (uint32_t)x->d[o + (size_t)(x->be ? bytes - 1 - i : i)] << (8 * i);
    return v;
}
static int fits(const Doc *x, size_t o, size_t len) { return o <= x->n && len <= x->n - o; }

/* a string table's (type 0xC2) count, or -1 when off is no table */
static int64_t table_count(const Doc *x, uint32_t off) {
    if (!off) return 0;
    if (!fits(x, off, 4) || x->d[off] != 0xC2) return -1;
    const uint32_t c = rd(x, off + 1, 3);
    return fits(x, off + 4, ((size_t)c + 1) * 4) ? (int64_t)c : -1;
}

/* string i of the table at off: its bytes and length, NULL when it is not one */
static const char *table_str(const Doc *x, uint32_t off, uint32_t count, uint32_t i, size_t *len) {
    if (!off || i >= count) return NULL;
    const uint32_t a = rd(x, off + 4 + 4 * (size_t)i, 4), b = rd(x, off + 4 + 4 * ((size_t)i + 1), 4);
    if (a > b || !fits(x, (size_t)off + a, b - a)) return NULL;
    const char *s = (const char *)x->d + off + a;
    const void *z = memchr(s, 0, b - a);
    if (!z) return NULL;
    *len = (size_t)((const char *)z - s);
    return s;
}

static int doc_open(Doc *x, const uint8_t *d, size_t n, uint32_t *root, const char **why) {
    memset(x, 0, sizeof *x);
    x->d = d, x->n = n;
    if (n < 16 || !((d[0] == 'B' && d[1] == 'Y') || (d[0] == 'Y' && d[1] == 'B'))) return *why = "not a BYML document", 0;
    x->be = d[0] == 'B';
    const uint32_t version = rd(x, 2, 2);
    if (version < 2 || version > 7) return *why = "a BYML version this does not read", 0;
    x->keys = rd(x, 4, 4), x->strs = rd(x, 8, 4), *root = rd(x, 12, 4);
    const int64_t nk = table_count(x, x->keys), ns = table_count(x, x->strs);
    if (nk < 0 || ns < 0) return *why = "its key or string table is broken", 0;
    x->nkeys = (uint32_t)nk, x->nstrs = (uint32_t)ns;
    return 1;
}

/* ---- JSON out ---- */

typedef struct {
    char *b;
    size_t n, cap;
    int failed;            /* 1 out of memory, 2 too large, 3 too deep or broken */
    size_t limit;          /* (0: MOD_READ_JSON) */
} Out;

static void put(Out *o, const char *s, size_t len) {
    if (o->failed) return;
    if (o->n + len > (o->limit ? o->limit : MOD_READ_JSON)) {
        o->failed = 2;
        return;
    }
    if (o->n + len + 1 > o->cap) {
        size_t cap = o->cap ? o->cap : 256;
        while (cap < o->n + len + 1) cap *= 2;
        char *g = (char *)realloc(o->b, cap);
        if (!g) {
            o->failed = 1;
            return;
        }
        o->b = g, o->cap = cap;
    }
    memcpy(o->b + o->n, s, len);
    o->n += len;
    o->b[o->n] = 0;
}
static void puts_(Out *o, const char *s) { put(o, s, strlen(s)); }

/* the length of the UTF-8 sequence at s (n bytes left), 0 when it is not one */
static int utf8_len(const unsigned char *s, size_t n) {
    const unsigned c = s[0];
    int k;
    uint32_t cp;
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) k = 2, cp = c & 0x1F;
    else if (c >= 0xE0 && c <= 0xEF) k = 3, cp = c & 0x0F;
    else if (c >= 0xF0 && c <= 0xF4) k = 4, cp = c & 0x07;
    else return 0;
    if ((size_t)k > n) return 0;
    for (int i = 1; i < k; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        cp = cp << 6 | (s[i] & 0x3F);
    }
    if ((k == 3 && cp < 0x800) || (k == 4 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
    return k;
}

static void put_str(Out *o, const char *s, size_t len) {
    put(o, "\"", 1);
    const unsigned char *p = (const unsigned char *)s;
    for (size_t i = 0; i < len && !o->failed;) {
        const unsigned c = p[i];
        if (c == '"' || c == '\\') {
            const char e[2] = {'\\', (char)c};
            put(o, e, 2), i++;
        } else if (c < 0x20) {
            char e[8];
            snprintf(e, sizeof e, "\\u%04x", c);
            puts_(o, e), i++;
        } else {
            const int k = utf8_len(p + i, len - i);
            if (k) put(o, (const char *)p + i, (size_t)k), i += (size_t)k;
            else puts_(o, "\\ufffd"), i++;
        }
    }
    put(o, "\"", 1);
}

char *mod_read_json_string(const char *s, size_t n, size_t *len) {
    Out o = {0};
    put_str(&o, s, n);
    if (o.failed) {
        free(o.b);
        return NULL;
    }
    *len = o.n;
    return o.b;
}

static void put_double(Out *o, double v, int digits) {
    if (!isfinite(v)) {
        puts_(o, "null");
        return;
    }
    char b[40];
    snprintf(b, sizeof b, "%.*g", digits, v);
    puts_(o, b);
}

#define TWO53 9007199254740992.0
static void put_i64(Out *o, int64_t v) {
    char b[32];
    if ((double)v > TWO53 || (double)v < -TWO53) snprintf(b, sizeof b, "\"%lld\"", (long long)v);
    else snprintf(b, sizeof b, "%lld", (long long)v);
    puts_(o, b);
}
static void put_u64(Out *o, uint64_t v) {
    char b[32];
    snprintf(b, sizeof b, (double)v > TWO53 ? "\"%llu\"" : "%llu", (unsigned long long)v);
    puts_(o, b);
}

static uint64_t rd64(const Doc *x, size_t o) {
    const uint64_t lo = rd(x, o, 4), hi = rd(x, o + 4, 4);
    return x->be ? lo << 32 | hi : hi << 32 | lo;
}

static void node(const Doc *x, Out *o, uint8_t type, uint32_t v, int depth);

static void container(const Doc *x, Out *o, uint32_t off, int depth) {
    if (depth >= MOD_READ_DEPTH || !fits(x, off, 4)) {
        o->failed = 3;
        return;
    }
    const uint8_t t = x->d[off];
    const uint32_t n = rd(x, off + 1, 3);
    if (t == 0xC0) {   /* (an array: the types, padded to 4, then the values) */
        const size_t vals = off + 4 + (((size_t)n + 3) & ~(size_t)3);
        if (!fits(x, off + 4, n) || !fits(x, vals, (size_t)n * 4)) {
            o->failed = 3;
            return;
        }
        put(o, "[", 1);
        for (uint32_t i = 0; i < n && !o->failed; i++) {
            if (i) put(o, ",", 1);
            node(x, o, x->d[off + 4 + i], rd(x, vals + 4 * (size_t)i, 4), depth + 1);
        }
        put(o, "]", 1);
    } else if (t == 0xC1) {   /* (a dictionary: u24 key index, u8 type, u32 value) */
        if (!fits(x, off + 4, (size_t)n * 8)) {
            o->failed = 3;
            return;
        }
        put(o, "{", 1);
        for (uint32_t i = 0; i < n && !o->failed; i++) {
            const size_t e = off + 4 + 8 * (size_t)i;
            size_t kl;
            const char *k = table_str(x, x->keys, x->nkeys, rd(x, e, 3), &kl);
            if (!k) {
                o->failed = 3;
                return;
            }
            if (i) put(o, ",", 1);
            put_str(o, k, kl);
            put(o, ":", 1);
            node(x, o, x->d[e + 3], rd(x, e + 4, 4), depth + 1);
        }
        put(o, "}", 1);
    } else if (t == 0x20 || t == 0x21) {   /* (a hash map: entries of a hash and a value, then the types) */
        const size_t hb = t == 0x20 ? 4 : 8, eb = hb + 4, types = off + 4 + (size_t)n * eb;
        if (!fits(x, off + 4, (size_t)n * eb) || !fits(x, types, n)) {
            o->failed = 3;
            return;
        }
        put(o, "{", 1);
        for (uint32_t i = 0; i < n && !o->failed; i++) {
            const size_t e = off + 4 + eb * (size_t)i;
            char k[24];
            snprintf(k, sizeof k, "%llu", (unsigned long long)(hb == 4 ? rd(x, e, 4) : rd64(x, e)));
            if (i) put(o, ",", 1);
            put_str(o, k, strlen(k));
            put(o, ":", 1);
            node(x, o, x->d[types + i], rd(x, e + hb, 4), depth + 1);
        }
        put(o, "}", 1);
    } else o->failed = 3;
}

static void node(const Doc *x, Out *o, uint8_t type, uint32_t v, int depth) {
    if (o->failed) return;
    switch (type) {
    case 0xA0: {
        size_t len;
        const char *s = table_str(x, x->strs, x->nstrs, v, &len);
        if (!s) o->failed = 3;
        else put_str(o, s, len);
        return;
    }
    case 0xC0: case 0xC1: case 0x20: case 0x21: container(x, o, v, depth); return;
    case 0xD0: puts_(o, v ? "true" : "false"); return;
    case 0xD1: put_i64(o, (int32_t)v); return;
    case 0xD2: {
        float f;
        memcpy(&f, &v, 4);
        put_double(o, f, 9);
        return;
    }
    case 0xD3: put_u64(o, v); return;
    case 0xD4: case 0xD5: case 0xD6: {
        if (!fits(x, v, 8)) {
            o->failed = 3;
            return;
        }
        const uint64_t b = rd64(x, v);
        if (type == 0xD4) put_i64(o, (int64_t)b);
        else if (type == 0xD5) put_u64(o, b);
        else {
            double d;
            memcpy(&d, &b, 8);
            put_double(o, d, 17);
        }
        return;
    }
    case 0xFF: case 0xA1: case 0xA2: puts_(o, "null"); return;   /* (binary data: no value of play) */
    default: o->failed = 3; return;
    }
}

/* ---- tables ---- */

typedef struct {
    const char *key;
    size_t len;
    uint32_t off;   /* the row's dictionary */
} Row;

struct ModReadTable {
    uint8_t *data;
    Doc doc;
    Row *rows;
    int nrows;
};

static int row_cmp(const void *a, const void *b) {
    const Row *x = (const Row *)a, *y = (const Row *)b;
    const size_t n = x->len < y->len ? x->len : y->len;
    const int c = memcmp(x->key, y->key, n);
    return c ? c : (x->len > y->len) - (x->len < y->len);
}

/* the index of key in the key table (sorted, in byte order: a binary search), -1 none */
static int64_t key_index(const Doc *x, const char *key) {
    const size_t kl = strlen(key);
    int64_t lo = 0, hi = (int64_t)x->nkeys - 1;
    while (lo <= hi) {
        const int64_t mid = (lo + hi) / 2;
        size_t ml;
        const char *m = table_str(x, x->keys, x->nkeys, (uint32_t)mid, &ml);
        if (!m) return -1;
        const Row a = {m, ml, 0}, b = {key, kl, 0};
        const int c = row_cmp(&a, &b);
        if (!c) return mid;
        if (c < 0) lo = mid + 1;
        else hi = mid - 1;
    }
    for (uint32_t i = 0; i < x->nkeys; i++) {   /* (a table out of order: looked through) */
        size_t ml;
        const char *m = table_str(x, x->keys, x->nkeys, i, &ml);
        if (m && ml == kl && !memcmp(m, key, kl)) return i;
    }
    return -1;
}

ModReadTable *mod_read_table(uint8_t *data, size_t n, const char **why) {
    ModReadTable *t = (ModReadTable *)calloc(1, sizeof *t);
    if (!t) {
        free(data);
        return *why = "out of memory", NULL;
    }
    t->data = data;
    uint32_t root;
    if (!doc_open(&t->doc, data, n, &root, why)) goto fail;
    const Doc *x = &t->doc;
    if (!root || !fits(x, root, 4) || x->d[root] != 0xC0) {
        *why = "its root is not an array of rows";
        goto fail;
    }
    const uint32_t count = rd(x, root + 1, 3);
    const size_t vals = root + 4 + (((size_t)count + 3) & ~(size_t)3);
    if (count > MOD_READ_ROWS || !fits(x, root + 4, count) || !fits(x, vals, (size_t)count * 4)) {
        *why = "its array of rows does not fit";
        goto fail;
    }
    const int64_t rowid = key_index(x, "__RowId");
    if (!(t->rows = (Row *)calloc(count ? count : 1, sizeof *t->rows))) {
        *why = "out of memory";
        goto fail;
    }
    for (uint32_t i = 0; i < count && rowid >= 0; i++) {
        const uint32_t off = rd(x, vals + 4 * (size_t)i, 4);
        if (x->d[root + 4 + i] != 0xC1 || !fits(x, off, 4) || x->d[off] != 0xC1) continue;
        const uint32_t ne = rd(x, off + 1, 3);
        if (!fits(x, off + 4, (size_t)ne * 8)) continue;
        for (uint32_t k = 0; k < ne; k++) {
            const size_t e = off + 4 + 8 * (size_t)k;
            if (rd(x, e, 3) != (uint32_t)rowid) continue;
            size_t len;
            const char *s = x->d[e + 3] == 0xA0 ? table_str(x, x->strs, x->nstrs, rd(x, e + 4, 4), &len) : NULL;
            if (s) t->rows[t->nrows++] = (Row){s, len, off};
            break;
        }
    }
    qsort(t->rows, (size_t)t->nrows, sizeof *t->rows, row_cmp);
    return t;
fail:
    mod_read_table_free(t);
    return NULL;
}

int mod_read_table_row(const ModReadTable *t, const char *key, size_t klen, char **json, size_t *len, const char **why) {
    *json = NULL, *len = 0;
    const Row want = {key, klen, 0};
    const Row *r = (const Row *)bsearch(&want, t->rows, (size_t)t->nrows, sizeof *t->rows, row_cmp);
    if (!r) return 0;
    Out o = {0};
    container(&t->doc, &o, r->off, 0);
    if (o.failed) {
        free(o.b);
        *why = o.failed == 1 ? "out of memory" : o.failed == 2 ? "the row is over 256 KiB as JSON" : "the row is broken or nested too deep";
        return -1;
    }
    *json = o.b, *len = o.n;
    return 1;
}

int mod_read_doc_json(const uint8_t *data, size_t n, char **json, size_t *len, const char **why) {
    *json = NULL, *len = 0;
    Doc x;
    uint32_t root = 0;
    if (!doc_open(&x, data, n, &root, why)) return -1;
    if (!root || !fits(&x, root, 4) || (data[root] != 0xC0 && data[root] != 0xC1)) return *why = "its root is no container", -1;
    Out o = {0};
    container(&x, &o, root, 0);
    if (o.failed) {
        free(o.b);
        *why = o.failed == 1 ? "out of memory" : o.failed == 2 ? "it is over 256 KiB as JSON" : "it is broken or nested too deep";
        return -1;
    }
    *json = o.b, *len = o.n;
    return 1;
}

/* ---- a map's placements ---- */

/* the value of key in the dictionary at off: 1 with its type and value word, 0 when it has none */
static int dict_get(const Doc *x, uint32_t off, const char *key, uint8_t *type, uint32_t *v) {
    if (!fits(x, off, 4) || x->d[off] != 0xC1) return 0;
    const uint32_t n = rd(x, off + 1, 3);
    if (!fits(x, off + 4, (size_t)n * 8)) return 0;
    const size_t kl = strlen(key);
    for (uint32_t i = 0; i < n; i++) {
        const size_t e = off + 4 + 8 * (size_t)i;
        size_t len;
        const char *k = table_str(x, x->keys, x->nkeys, rd(x, e, 3), &len);
        if (k && len == kl && !memcmp(k, key, kl)) {
            *type = x->d[e + 3], *v = rd(x, e + 4, 4);
            return 1;
        }
    }
    return 0;
}

/* a placement's Translate, three finite numbers (ints, uints, floats or doubles), as "[x,y,z]" into b: 1, or 0 when it is
   not one */
static int position(const Doc *x, uint32_t off, char *b, size_t cap) {
    if (!fits(x, off, 4 + 4 + 12) || x->d[off] != 0xC0 || rd(x, off + 1, 3) != 3) return 0;
    size_t at = 0;
    for (int i = 0; i < 3; i++) {
        const uint8_t t = x->d[off + 4 + (size_t)i];
        const uint32_t v = rd(x, off + 8 + 4 * (size_t)i, 4);
        double d;
        if (t == 0xD1) d = (int32_t)v;
        else if (t == 0xD3) d = v;
        else if (t == 0xD2) {
            float f;
            memcpy(&f, &v, 4);
            d = f;
        } else if ((t == 0xD4 || t == 0xD5 || t == 0xD6) && fits(x, v, 8)) {
            const uint64_t q = rd64(x, v);
            if (t == 0xD4) d = (double)(int64_t)q;
            else if (t == 0xD5) d = (double)q;
            else memcpy(&d, &q, 8);
        } else return 0;
        if (!isfinite(d)) return 0;
        at += (size_t)snprintf(b + at, cap - at, "%s%.*g", i ? "," : "[", t == 0xD2 ? 9 : 17, d);
    }
    snprintf(b + at, cap - at, "]");
    return 1;
}

int mod_read_placements_part(const uint8_t *data, size_t n, const char *layer, const char *file, const char *param,
                             const char *actor, uint32_t *next, size_t part, char **json, size_t *len, int *count,
                             const char **why) {
    Doc x;
    uint32_t root = 0, actors = 0;
    uint8_t t;
    if (!doc_open(&x, data, n, &root, why)) return -1;
    if (!dict_get(&x, root, "Actors", &t, &actors) || t != 0xC0 || !fits(&x, actors, 4) || x.d[actors] != 0xC0)
        return *why = "it has no Actors array", -1;
    const uint32_t na = rd(&x, actors + 1, 3);
    const size_t vals = actors + 4 + (((size_t)na + 3) & ~(size_t)3);
    if (!fits(&x, actors + 4, na) || !fits(&x, vals, (size_t)na * 4)) return *why = "its Actors array is broken", -1;
    Out o = {*json, *len, *json ? *len + 1 : 0, 0, part ? part + MOD_READ_JSON + 1024 : MOD_READ_PLACEMENTS_JSON};
    uint32_t i = *next;
    for (; i < na && !o.failed && !(part && o.n >= part); i++) {
        if (x.d[actors + 4 + i] != 0xC1) continue;
        const uint32_t a = rd(&x, vals + 4 * (size_t)i, 4);
        uint8_t gt, ht, tt, dt;
        uint32_t gv, hv, tv, dv;
        size_t gl;
        const char *g = dict_get(&x, a, "Gyaml", &gt, &gv) && gt == 0xA0 ? table_str(&x, x.strs, x.nstrs, gv, &gl) : NULL;
        if (!g || !dict_get(&x, a, "Hash", &ht, &hv)) continue;
        if (actor && (gl != strlen(actor) || memcmp(g, actor, gl))) continue;
        uint64_t id;
        if ((ht == 0xD4 || ht == 0xD5) && fits(&x, hv, 8)) id = rd64(&x, hv);
        else if (ht == 0xD1 || ht == 0xD3) id = hv;
        else continue;
        if (!id) continue;   /* (0 is no placement's id: nothing names a check by it) */
        char pos[200] = "[0,0,0]";
        if (dict_get(&x, a, "Translate", &tt, &tv) && (tt != 0xC0 || !position(&x, tv, pos, sizeof pos))) continue;
        const int has_dynamic = dict_get(&x, a, "Dynamic", &dt, &dv) && dt == 0xC1;
        if (param && !(has_dynamic && dict_get(&x, dv, param, &t, &tv))) continue;
        const size_t start = o.n;
        char head[64];
        snprintf(head, sizeof head, "%s{\"id\":\"%016llx\",\"actor\":", *count ? "," : "", (unsigned long long)id);
        puts_(&o, head);
        put_str(&o, g, gl);
        puts_(&o, ",\"layer\":");
        put_str(&o, layer, strlen(layer));
        if (file) puts_(&o, ",\"file\":"), put_str(&o, file, strlen(file));
        {   /* its Name, when it has one: a Gossip Stone's is its message's label */
            uint8_t nt;
            uint32_t nv;
            size_t nl;
            const char *nm = dict_get(&x, a, "Name", &nt, &nv) && nt == 0xA0 ? table_str(&x, x.strs, x.nstrs, nv, &nl) : NULL;
            if (nm) puts_(&o, ",\"name\":"), put_str(&o, nm, nl);
        }
        puts_(&o, ",\"position\":");
        puts_(&o, pos);
        puts_(&o, ",\"params\":");
        if (has_dynamic) node(&x, &o, dt, dv, 1);
        else puts_(&o, "{}");
        puts_(&o, "}");
        if (part && !o.failed && o.n - start > MOD_READ_JSON) o.failed = 2;   /* (one placement: at most a row's size) */
        ++*count;
    }
    *json = o.b, *len = o.n, *next = i;
    if (o.failed) return *why = o.failed == 1 ? "out of memory" : o.failed == 3 ? "a placement is broken or nested too deep"
                                : part ? "a placement is over 256 KiB as JSON" : "its placements are over 8 MiB as JSON", -1;
    return i < na ? 2 : 1;
}

int mod_read_placements_json(const uint8_t *data, size_t n, const char *layer, const char *file, const char *param,
                             const char *actor, char **json, size_t *len, int *count, const char **why) {
    uint32_t next = 0;
    return mod_read_placements_part(data, n, layer, file, param, actor, &next, 0, json, len, count, why);
}

int mod_read_table_rows(const ModReadTable *t) { return t ? t->nrows : 0; }
size_t mod_read_table_bytes(const ModReadTable *t) { return t ? t->doc.n + (size_t)t->nrows * sizeof *t->rows : 0; }

void mod_read_table_free(ModReadTable *t) {
    if (!t) return;
    free(t->data), free(t->rows), free(t);
}

/* ---- texts ---- */

#define TEXT_FILES 32   /* message files kept read in one archive; past it, the oldest is read again when asked */

typedef struct {
    char *name;
    Msbt m;
} Kept;

struct ModReadTexts {
    uint8_t *sarc;
    size_t n;
    Kept kept[TEXT_FILES];
    int nkept, next;
};

ModReadTexts *mod_read_texts(uint8_t *sarc, size_t n, const char **why) {
    if (n < 0x14 || memcmp(sarc, "SARC", 4)) {
        free(sarc);
        return *why = "not a SARC archive", NULL;
    }
    ModReadTexts *t = (ModReadTexts *)calloc(1, sizeof *t);
    if (!t) {
        free(sarc);
        return *why = "out of memory", NULL;
    }
    t->sarc = sarc, t->n = n;
    return t;
}

typedef struct { const char *want; const uint8_t *data; size_t size; int found; } Find;
static void find_member(const char *name, const uint8_t *data, size_t size, void *ctx) {
    Find *f = (Find *)ctx;
    if (!f->found && !strcmp(name, f->want)) f->data = data, f->size = size, f->found = 1;
}

int mod_read_text(ModReadTexts *t, const char *file, const char *label, char **out, size_t *len, const char **why) {
    *out = NULL, *len = 0;
    Msbt *m = NULL;
    for (int i = 0; i < t->nkept && !m; i++)
        if (t->kept[i].name && !strcmp(t->kept[i].name, file)) m = &t->kept[i].m;
    if (!m) {
        Find f = {file, NULL, 0, 0};
        if (!restbl_sarc_each(t->sarc, t->n, find_member, &f)) return *why = "the text archive is broken", -1;
        if (!f.found) return 0;
        Kept *k = t->nkept < TEXT_FILES ? &t->kept[t->nkept++] : &t->kept[t->next++ % TEXT_FILES];
        if (k->name) free(k->name), msbt_free(&k->m);   /* (the oldest let go: read again when asked) */
        k->name = NULL;
        memset(&k->m, 0, sizeof k->m);
        if (!msbt_read(f.data, f.size, &k->m, why)) {
            msbt_free(&k->m);
            memset(&k->m, 0, sizeof k->m);
            return -1;
        }
        if (!(k->name = strdup(file))) {
            msbt_free(&k->m);
            memset(&k->m, 0, sizeof k->m);
            return *why = "out of memory", -1;
        }
        m = &k->m;
    }
    const int i = msbt_find(m, label);
    if (i < 0) return 0;
    const MsbtEntry *e = &m->v[i];
    char *s = (char *)malloc(3 * e->len + 1);
    if (!s) return *why = "out of memory", -1;
    *len = mod_read_plain(e->text, e->len, m->encoding, s);
    *out = s;
    return 1;
}

size_t mod_read_texts_bytes(const ModReadTexts *t) { return t ? t->n : 0; }

void mod_read_texts_free(ModReadTexts *t) {
    if (!t) return;
    for (int i = 0; i < t->nkept; i++)
        if (t->kept[i].name) free(t->kept[i].name), msbt_free(&t->kept[i].m);
    free(t->sarc), free(t);
}

size_t mod_read_plain(const uint8_t *text, size_t len, int encoding, char *out) {
    size_t w = 0;
    if (encoding == 0) {
        for (size_t i = 0; i < len;) {
            const uint8_t c = text[i];
            if (!c) break;
            if (c == 0x0E) {   /* (a tag: group, type, the parameters' size, the parameters) */
                if (len - i < 7) break;
                const size_t size = (size_t)text[i + 5] | (size_t)text[i + 6] << 8;
                i += 7 + size;
                continue;
            }
            if (c == 0x0F) {   /* (a tag's end: group, type) */
                i += 5;
                continue;
            }
            const int k = utf8_len(text + i, len - i);
            if (k) memcpy(out + w, text + i, (size_t)k), w += (size_t)k, i += (size_t)k;
            else memcpy(out + w, "\xEF\xBF\xBD", 3), w += 3, i++;
        }
    } else {
        for (size_t i = 0; i + 1 < len;) {
            uint32_t u = (uint32_t)text[i] | (uint32_t)text[i + 1] << 8;
            if (!u) break;
            if (u == 0x0E) {   /* (group, type and the size in units, then the parameters' bytes) */
                if (len - i < 8) break;
                const size_t size = (size_t)text[i + 6] | (size_t)text[i + 7] << 8;
                i += 8 + size;
                continue;
            }
            if (u == 0x0F) {
                i += 6;
                continue;
            }
            i += 2;
            if (u >= 0xD800 && u <= 0xDBFF && i + 1 < len) {
                const uint32_t lo = (uint32_t)text[i] | (uint32_t)text[i + 1] << 8;
                if (lo >= 0xDC00 && lo <= 0xDFFF) u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00), i += 2;
            }
            if (u >= 0xD800 && u <= 0xDFFF) u = 0xFFFD;
            if (u < 0x80) out[w++] = (char)u;
            else if (u < 0x800) out[w++] = (char)(0xC0 | u >> 6), out[w++] = (char)(0x80 | (u & 0x3F));
            else if (u < 0x10000)
                out[w++] = (char)(0xE0 | u >> 12), out[w++] = (char)(0x80 | (u >> 6 & 0x3F)), out[w++] = (char)(0x80 | (u & 0x3F));
            else
                out[w++] = (char)(0xF0 | u >> 18), out[w++] = (char)(0x80 | (u >> 12 & 0x3F)),
                out[w++] = (char)(0x80 | (u >> 6 & 0x3F)), out[w++] = (char)(0x80 | (u & 0x3F));
        }
    }
    out[w] = 0;
    return w;
}

/* ---- names ---- */

static int ieq(const char *a, size_t n, const char *b) {
    if (strlen(b) != n) return 0;
    for (size_t i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return 0;
    }
    return 1;
}

const char *mod_read_archive_code(const char *l, size_t n) {
    static const char *const codes[] = {"USen", "EUen", "EUfr", "USfr", "EUde", "EUit", "EUes", "USes", "USpt", "EUnl",
                                        "EUpl", "EUru", "JPja", "KRko", "CNzh", "TWzh"};
    /* (host/nn_applet.c's languages, each its archive; then the short tags, each its main one) */
    static const struct { const char *tag, *code; } tags[] = {
        {"en-US", "USen"}, {"en-GB", "EUen"}, {"fr", "EUfr"}, {"fr-CA", "USfr"}, {"de", "EUde"}, {"it", "EUit"},
        {"es", "EUes"}, {"es-419", "USes"}, {"pt-BR", "USpt"}, {"nl", "EUnl"}, {"pl", "EUpl"}, {"ru", "EUru"},
        {"ja", "JPja"}, {"ko", "KRko"}, {"zh-Hans", "CNzh"}, {"zh-Hant", "TWzh"}, {"en", "USen"}, {"pt", "USpt"},
        {"fr-FR", "EUfr"}, {"es-ES", "EUes"}, {"es-MX", "USes"}, {"de-DE", "EUde"}, {"it-IT", "EUit"}, {"ja-JP", "JPja"},
        {"ko-KR", "KRko"}, {"zh-CN", "CNzh"}, {"zh-TW", "TWzh"}, {"zh", "CNzh"}, {"ru-RU", "EUru"}, {"nl-NL", "EUnl"},
        {"pl-PL", "EUpl"},
    };
    if (!l) return NULL;
    for (size_t i = 0; i < sizeof codes / sizeof *codes; i++)
        if (n == 4 && !memcmp(l, codes[i], 4)) return codes[i];
    for (size_t i = 0; i < sizeof tags / sizeof *tags; i++)
        if (ieq(l, n, tags[i].tag)) return tags[i].code;
    return NULL;
}

int mod_read_name_ok(const char *s, size_t n, int kind) {
    if (n < 1 || n > (kind ? 200u : 64u)) return 0;
    size_t part = 0;
    for (size_t i = 0; i < n; i++) {
        const char c = s[i];
        const int alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!kind) {
            if (!alnum) return 0;
            continue;
        }
        if (c == '/') {
            if (!part || (part == 1 && s[i - 1] == '.') || (part == 2 && s[i - 1] == '.' && s[i - 2] == '.')) return 0;
            part = 0;
            continue;
        }
        if (!alnum && c != '_' && c != '-' && c != '.') return 0;
        part++;
    }
    if (kind && (!part || (part == 1 && s[n - 1] == '.') || (part == 2 && s[n - 1] == '.' && s[n - 2] == '.'))) return 0;
    return 1;
}
