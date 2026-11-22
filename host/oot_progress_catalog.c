/* (longshot) The Progress page's catalog of the game's saved flags (host/oot_progress.h): GameDataList read, the flags
   named. Pure: no game, no files (tests/test_progress_catalog.py compiles it alone); host/oot_progress.c reads the files. */
#include "oot_progress.h"
#include <stdlib.h>
#include <string.h>

uint32_t progress_hash(const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data;
    const uint32_t c1 = 0xcc9e2d51u, c2 = 0x1b873593u;
    uint32_t h = 0, k;
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        k = (uint32_t)p[i] | (uint32_t)p[i + 1] << 8 | (uint32_t)p[i + 2] << 16 | (uint32_t)p[i + 3] << 24;
        k *= c1, k = k << 15 | k >> 17, k *= c2;
        h ^= k, h = h << 13 | h >> 19, h = h * 5 + 0xe6546b64u;
    }
    k = 0;
    switch (n & 3) {
    case 3: k ^= (uint32_t)p[i + 2] << 16; /* fall through */
    case 2: k ^= (uint32_t)p[i + 1] << 8; /* fall through */
    case 1: k ^= p[i], k *= c1, k = k << 15 | k >> 17, k *= c2, h ^= k;
    }
    h ^= (uint32_t)n;
    h ^= h >> 16, h *= 0x85ebca6bu, h ^= h >> 13, h *= 0xc2b2ae35u, h ^= h >> 16;
    return h;
}

/* ---- BYML, read with bounds: anything short or odd reads as nothing ---- */

typedef struct {
    const uint8_t *d;
    size_t n;
    int be;
    size_t keys, strs;
} Byml;

static uint32_t rd(const Byml *b, size_t o, int bytes) {
    if (o > b->n || b->n - o < (size_t)bytes) return 0;
    uint32_t v = 0;
    for (int i = 0; i < bytes; i++) v |= (uint32_t)b->d[o + (b->be ? bytes - 1 - i : i)] << (8 * i);
    return v;
}
static uint64_t rd64(const Byml *b, size_t o) {
    const uint64_t x = rd(b, o, 4), y = rd(b, o + 4, 4);
    return b->be ? x << 32 | y : y << 32 | x;
}
/* a container's type byte and count: 0 when off is not one */
static int node(const Byml *b, size_t off, uint32_t *count) {
    if (!off || off >= b->n || b->n - off < 4) return 0;
    *count = rd(b, off + 1, 3);
    return b->d[off];
}
/* string i of a string table, NULL when there is none; *len its length */
static const char *table_str(const Byml *b, size_t table, uint32_t i, size_t *len) {
    uint32_t count;
    if (node(b, table, &count) != 0xc2 || i >= count) return NULL;
    const size_t at = table + rd(b, table + 4 + 4 * (size_t)i, 4);
    if (at >= b->n) return NULL;
    const uint8_t *end = memchr(b->d + at, 0, b->n - at);
    if (!end) return NULL;
    *len = (size_t)(end - (b->d + at));
    return (const char *)b->d + at;
}
/* key's value in the dictionary at off: its type (0 none) and its 4-byte word's place */
static int dict_get(const Byml *b, size_t off, const char *key, size_t *word) {
    uint32_t count;
    if (node(b, off, &count) != 0xc1) return 0;
    const size_t want = strlen(key);
    for (uint32_t i = 0; i < count; i++) {
        const size_t e = off + 4 + 8 * (size_t)i;
        if (e + 8 > b->n) return 0;
        size_t len;
        const char *k = table_str(b, b->keys, rd(b, e, 3), &len);   /* (the key's index, 3 bytes; its type the fourth) */
        if (k && len == want && !memcmp(k, key, want)) {
            *word = e + 4;
            return b->d[e + 3];
        }
    }
    return 0;
}
/* an array's item i: its type and word's place */
static int array_at(const Byml *b, size_t off, uint32_t i, size_t *word) {
    uint32_t count;
    if (node(b, off, &count) != 0xc0 || i >= count) return 0;
    *word = off + 4 + (((size_t)count + 3) & ~(size_t)3) + 4 * (size_t)i;
    return *word + 4 <= b->n ? b->d[off + 4 + i] : 0;
}
/* a number's value (int, uint, a 64-bit one through its offset); 0 when not a number */
static int number(const Byml *b, int type, size_t word, int64_t *v) {
    switch (type) {
    case 0xd1: *v = (int32_t)rd(b, word, 4); return 1;
    case 0xd3: *v = rd(b, word, 4); return 1;
    case 0xd4: case 0xd5: *v = (int64_t)rd64(b, rd(b, word, 4)); return 1;
    default: return 0;
    }
}

/* ---- the catalog ---- */

static const char *const KIND_NAMES[PROGRESS_KINDS] = {"Bool", "Int", "Enum", "Bool64bitKey"};

static uint32_t text_add(ProgressCatalog *cat, const char *s, size_t len) {
    if (cat->ntext + len + 1 > cat->text_cap) {
        uint32_t cap = cat->text_cap ? cat->text_cap : 4096;
        while (cat->ntext + len + 1 > cap) cap *= 2;
        char *t = realloc(cat->text, cap);
        if (!t) return 0;
        cat->text = t, cat->text_cap = cap;
    }
    const uint32_t at = cat->ntext;
    memcpy(cat->text + at, s, len);
    cat->text[at + len] = 0;
    cat->ntext += (uint32_t)len + 1;
    return at;
}

static uint32_t slot_of(uint64_t key, int kind) { return (uint32_t)(key ^ key >> 32) * 2654435761u ^ (uint32_t)kind; }

int progress_catalog_find(const ProgressCatalog *cat, int kind, uint64_t key) {
    if (!cat->index_size) return -1;
    for (uint32_t i = slot_of(key, kind) & (cat->index_size - 1), probe = 0; probe < cat->index_size;
         probe++, i = (i + 1) & (cat->index_size - 1)) {
        const uint32_t f = cat->index[i];
        if (f == ~0u) return -1;
        if (cat->flags[f].key == key && cat->flags[f].kind == kind) return (int)f;
    }
    return -1;
}

void progress_catalog_free(ProgressCatalog *cat) {
    free(cat->flags), free(cat->chapters), free(cat->values), free(cat->text), free(cat->index);
    memset(cat, 0, sizeof *cat);
}

const char *progress_flag_name(const ProgressCatalog *cat, const ProgressFlag *f) {
    return cat->text && f->name < cat->ntext ? cat->text + f->name : "";
}

int progress_catalog_set_name(ProgressCatalog *cat, uint32_t flag, const char *name) {
    if (flag >= cat->nflags || !*name) return 0;
    const uint32_t at = text_add(cat, name, strlen(name));
    if (!at) return 0;
    if (!cat->flags[flag].name) cat->named++;
    cat->flags[flag].name = at;
    return 1;
}

int progress_catalog_read(ProgressCatalog *cat, const uint8_t *d, size_t n) {
    progress_catalog_free(cat);
    if (n < 16 || !((d[0] == 'Y' && d[1] == 'B') || (d[0] == 'B' && d[1] == 'Y'))) return 0;
    Byml b = {d, n, d[0] == 'B', 0, 0};
    b.keys = rd(&b, 4, 4), b.strs = rd(&b, 8, 4);
    size_t word;
    if (dict_get(&b, rd(&b, 12, 4), "Data", &word) != 0xc1) return 0;
    const size_t data = rd(&b, word, 4);
    uint32_t total = 0, values = 0, enums = 0;
    size_t lists[PROGRESS_KINDS] = {0};
    for (int k = 0; k < PROGRESS_KINDS; k++) {
        uint32_t count = 0;
        if (dict_get(&b, data, KIND_NAMES[k], &word) == 0xc0 && node(&b, lists[k] = rd(&b, word, 4), &count) == 0xc0)
            total += count;
        else lists[k] = 0;
    }
    if (!total || total > (1u << 22)) return 0;
    cat->flags = calloc(total, sizeof *cat->flags);
    cat->chapters = calloc(total, sizeof *cat->chapters);
    if (!cat->flags || !cat->chapters) goto fail;
    text_add(cat, "", 0);   /* (offset 0: no name) */
    if (cat->ntext != 1) goto fail;
    for (int k = 0; k < PROGRESS_KINDS; k++) {
        uint32_t count = 0;
        if (!lists[k]) continue;
        node(&b, lists[k], &count);
        for (uint32_t i = 0; i < count; i++) {
            size_t w, f;
            if (array_at(&b, lists[k], i, &w) != 0xc1) continue;
            const size_t e = rd(&b, w, 4);
            int64_t hash = 0, file = -1, reset = 0;
            const int ht = dict_get(&b, e, "Hash", &f);
            if (!number(&b, ht, f, &hash)) continue;
            const int ft = dict_get(&b, e, "SaveFileIndex", &f);
            if (ft) number(&b, ft, f, &file);
            const int rt = dict_get(&b, e, "ResetTypeValue", &f);
            if (rt) number(&b, rt, f, &reset);
            if (file != 0) continue;   /* (a slot's progress.sav only: the options, the caption and the account are not progress) */
            ProgressFlag *pf = &cat->flags[cat->nflags];
            pf->key = (uint64_t)hash, pf->kind = (uint8_t)k, pf->reset = (uint32_t)reset, pf->chapter = -1;
            pf->kept = !(pf->reset & PROGRESS_TEMPORARY);
            if (k == PROGRESS_ENUM && dict_get(&b, e, "RawValues", &f) == 0xc0) {
                const size_t raw = rd(&b, f, 4);
                uint32_t nv = 0;
                node(&b, raw, &nv);
                if (nv && nv < 4096) {
                    ProgressValue *v = realloc(cat->values, (values + nv) * sizeof *v);
                    if (!v) goto fail;
                    cat->values = v;
                    ProgressEnum *ch = &cat->chapters[enums];
                    ch->flag = cat->nflags, ch->first = values, ch->count = 0;
                    for (uint32_t j = 0; j < nv; j++) {
                        size_t vw, len;
                        if (array_at(&b, raw, j, &vw) != 0xa0) continue;
                        const char *s = table_str(&b, b.strs, rd(&b, vw, 4), &len);
                        if (!s) continue;
                        v[values].hash = progress_hash(s, len);
                        v[values].name = text_add(cat, s, len);
                        values++, ch->count++;
                    }
                    pf->chapter = (int32_t)enums++;
                }
            }
            cat->nflags++;
        }
    }
    cat->nchapters = enums, cat->nvalues = values;
    uint32_t size = 16;
    while (size < cat->nflags * 2) size *= 2;
    cat->index = malloc(size * sizeof *cat->index);
    if (!cat->index) goto fail;
    memset(cat->index, 0xff, size * sizeof *cat->index);
    cat->index_size = size;
    for (uint32_t f = 0; f < cat->nflags; f++) {
        uint32_t i = slot_of(cat->flags[f].key, cat->flags[f].kind) & (size - 1);
        while (cat->index[i] != ~0u) i = (i + 1) & (size - 1);
        cat->index[i] = f;
    }
    return cat->nflags > 0;
fail:
    progress_catalog_free(cat);
    return 0;
}

/* name a 32-bit-keyed flag of any kind with this text, once */
static int try_name(ProgressCatalog *cat, const char *s, size_t len) {
    const uint32_t h = progress_hash(s, len);
    int got = 0;
    for (int k = 0; k < PROGRESS_KINDS; k++) {
        if (k == PROGRESS_BOOL64) continue;
        const int f = progress_catalog_find(cat, k, h);
        if (f < 0 || cat->flags[f].name) continue;
        const uint32_t at = text_add(cat, s, len);
        if (!at) return got;
        cat->flags[f].name = at;
        cat->named++, got++;
    }
    return got;
}

/* an Enum of the story is named Step_<chapter>, and the chapter's other names begin with it (SageOfForest_IsAfter_Step01_Exp):
   "Step_" and each of the text's beginnings that ends before an '_', tried as an Enum's name */
static int try_chapter(ProgressCatalog *cat, const char *s, size_t len) {
    char buf[104] = "Step_";
    int got = 0;
    for (size_t k = 4; k <= len && k < sizeof buf - 6; k++) {
        if (k < len && s[k] != '_') continue;
        memcpy(buf + 5, s, k);
        const int f = progress_catalog_find(cat, PROGRESS_ENUM, progress_hash(buf, k + 5));
        if (f < 0 || cat->flags[f].name) continue;
        const uint32_t at = text_add(cat, buf, k + 5);
        if (!at) return got;
        cat->flags[f].name = at;
        cat->named++, got++;
    }
    return got;
}

static int name_char(uint8_t c, int first) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' ||
           (!first && ((c >= '0' && c <= '9') || c == '.' || c == '[' || c == ']'));
}

int progress_catalog_name(ProgressCatalog *cat, const uint8_t *d, size_t n) {
    int got = 0;
    for (size_t i = 0; i < n;) {
        if (!name_char(d[i], 1)) {
            i++;
            continue;
        }
        size_t j = i + 1;
        while (j < n && name_char(d[j], 0)) j++;
        const size_t len = j - i;
        if (len >= 4 && len <= 95) {
            const char *s = (const char *)d + i;
            got += try_name(cat, s, len) + try_chapter(cat, s, len);
            for (size_t a = 0, k = 0; k <= len; k++) {   /* (its parts: "HavePlayedEvent" and "Dm_Deku_BossIn" of the whole) */
                if (k < len && s[k] != '.' && s[k] != '[' && s[k] != ']') continue;
                if (k - a >= 4 && k - a < len) got += try_name(cat, s + a, k - a);
                a = k + 1;
            }
        }
        i = j;
    }
    return got;
}
