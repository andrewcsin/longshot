/* (longshot) A BYML reader with bounds (host/oot_byml.h). The layout is in docs/map-data.md: a header (`YB` or `BY`, the
   version, the offsets of the key table, the string table and the root), tables of zero-terminated strings (a count and
   offsets from the table's start), arrays (a type byte per element, then a word each) and dictionaries (per entry the
   key's index, the value's type and its word). A value word is the value for a string (its index), a bool, an s32, an f32
   and a u32; an offset for the 64-bit values and the containers. */
#include "oot_byml.h"
#include <string.h>

/* (a value of 1 to 4 bytes at o, 0 where it does not fit: every caller has checked what it needs to know the difference) */
static uint32_t rd(const Byml *b, size_t o, int bytes) {
    if (o > b->n || b->n - o < (size_t)bytes) return 0;
    uint32_t v = 0;
    for (int i = 0; i < bytes; i++) v |= (uint32_t)b->d[o + (b->be ? bytes - 1 - i : i)] << (8 * i);
    return v;
}

/* a string table (or 0) of which the count and the offsets fit in the file */
static size_t table_ok(const Byml *b, size_t at) {
    if (!at) return 0;
    if (at >= b->n || b->d[at] != 0xc2) return (size_t)-1;
    const size_t count = rd(b, at + 1, 3);
    if (b->n - at < 4 + 4 * (count + 1)) return (size_t)-1;
    return at;
}

int byml_open(Byml *b, const uint8_t *d, size_t n) {
    if (n < 16 || !((d[0] == 'Y' && d[1] == 'B') || (d[0] == 'B' && d[1] == 'Y'))) return 0;
    memset(b, 0, sizeof *b);
    b->d = d, b->n = n, b->be = d[0] == 'B';
    const uint32_t version = rd(b, 2, 2);
    b->keys = rd(b, 4, 4), b->strs = rd(b, 8, 4);
    const size_t root = rd(b, 12, 4);
    if (version != 7 || table_ok(b, b->keys) == (size_t)-1 || table_ok(b, b->strs) == (size_t)-1) return 0;
    if (root >= n || (d[root] != BYML_ARRAY && d[root] != BYML_DICT)) return 0;
    b->root = (uint32_t)root, b->root_type = d[root];
    return 1;
}

BymlNode byml_root(const Byml *b) {
    BymlNode r = {b->root_type, b->root};
    return r;
}

/* table entry i as text: a pointer into the file and the length; NULL when the index or the string is outside it */
static const char *table_text(const Byml *b, size_t table, uint32_t i, size_t *len) {
    if (!table || i >= rd(b, table + 1, 3)) return NULL;
    const size_t at = table + rd(b, table + 4 + 4 * (size_t)i, 4);
    if (at < table || at >= b->n) return NULL;
    const void *end = memchr(b->d + at, 0, b->n - at);
    if (!end) return NULL;
    *len = (size_t)((const uint8_t *)end - (b->d + at));
    return (const char *)b->d + at;
}

/* where the entries of a container are, and how many: a count the file has no room for gives 0 */
static size_t container(const Byml *b, BymlNode node, size_t *entries) {
    const size_t off = node.word;
    if ((node.type != BYML_ARRAY && node.type != BYML_DICT) || off >= b->n || b->d[off] != node.type) return 0;
    const size_t count = rd(b, off + 1, 3);
    const size_t room = b->n - off - 4;
    if (node.type == BYML_DICT) {
        *entries = off + 4;
        return count <= room / 8 ? count : 0;
    }
    const size_t types = (count + 3) & ~(size_t)3;   /* (the types first, padded to 4, then the words) */
    *entries = off + 4 + types;
    return types <= room && count <= (room - types) / 4 ? count : 0;
}

size_t byml_count(const Byml *b, BymlNode node) {
    size_t at;
    return container(b, node, &at);
}

int byml_get(const Byml *b, BymlNode dict, const char *key, BymlNode *out) {
    size_t at;
    const size_t count = dict.type == BYML_DICT ? container(b, dict, &at) : 0, want = strlen(key);
    for (size_t i = 0; i < count; i++) {
        const size_t e = at + 8 * i;
        size_t len;
        const char *k = table_text(b, b->keys, rd(b, e, 3), &len);
        if (!k || len != want || memcmp(k, key, want)) continue;
        out->type = b->d[e + 3], out->word = rd(b, e + 4, 4);
        return 1;
    }
    return 0;
}

int byml_at(const Byml *b, BymlNode arr, size_t i, BymlNode *out) {
    size_t at;
    const size_t count = arr.type == BYML_ARRAY ? container(b, arr, &at) : 0;
    if (i >= count) return 0;
    out->type = b->d[arr.word + 4 + i], out->word = rd(b, at + 4 * i, 4);
    return 1;
}

const char *byml_string(const Byml *b, BymlNode node, size_t *len) {
    return node.type == BYML_STRING ? table_text(b, b->strs, node.word, len) : NULL;
}

int byml_u64(const Byml *b, BymlNode node, uint64_t *out) {
    switch (node.type) {
    case BYML_U32:
        *out = node.word;
        return 1;
    case BYML_S32:
        if ((int32_t)node.word < 0) return 0;
        *out = node.word;
        return 1;
    case BYML_U64:
    case BYML_S64: {
        if (node.word > b->n || b->n - node.word < 8) return 0;
        const uint64_t a = rd(b, node.word, 4), c = rd(b, node.word + 4, 4);
        *out = b->be ? a << 32 | c : c << 32 | a;
        return node.type == BYML_U64 || (int64_t)*out >= 0;
    }
    default:
        return 0;
    }
}

int byml_float(const Byml *b, BymlNode node, float *out) {
    (void)b;
    if (node.type == BYML_F32) {
        memcpy(out, &node.word, 4);
        return 1;
    }
    if (node.type == BYML_S32) *out = (float)(int32_t)node.word;
    else if (node.type == BYML_U32) *out = (float)node.word;
    else return 0;
    return 1;
}

int byml_vec3(const Byml *b, BymlNode node, float out[3]) {
    if (node.type != BYML_ARRAY || byml_count(b, node) != 3) return 0;
    for (size_t i = 0; i < 3; i++) {
        BymlNode e;
        if (!byml_at(b, node, i, &e) || !byml_float(b, e, &out[i])) return 0;
    }
    return 1;
}
