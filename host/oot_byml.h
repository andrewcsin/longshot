/* (longshot) A read-only view of a BYML file as it lies in memory, for the actor filter's layout reader (host/oot_actor_ties.h). Plain
   C: nothing is written, nothing is allocated, and every offset is checked against the length the caller gives, so a damaged file
   (or a pointer that is not one) is refused and never read past its end.

   Only what a map's layout uses: little-endian files ("YB"), the key table and the string table (a string table node, 0xc2), dictionaries
   (0xc1: an entry is a 24-bit key index, a type byte and a 32-bit value), arrays (0xc0: the types, padded to four, then the values),
   strings (0xa0, an index into the string table), and 64-bit unsigned values (0xd5, the offset of eight bytes). A value is its type
   and the 32-bit field the file holds for it: for a container or a 64-bit value an offset from the start of the file.
   tests/test_actor_ties.py builds such files from invented data. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum { OBY_STR = 0xa0, OBY_ARRAY = 0xc0, OBY_DICT = 0xc1, OBY_STRTAB = 0xc2, OBY_BOOL = 0xd0, OBY_INT = 0xd1, OBY_FLOAT = 0xd2,
       OBY_UINT = 0xd3, OBY_INT64 = 0xd4, OBY_UINT64 = 0xd5 };
#define OBY_NO_KEY 0xffffffffu

typedef struct { const uint8_t *d; size_t n; uint32_t keys, strs, root; } OByml;
typedef struct { uint8_t type; uint32_t v; } OVal;

static inline int oby_u32(const OByml *b, uint64_t off, uint32_t *out) {
    if (off > b->n || b->n - off < 4) return 0;
    const uint8_t *p = b->d + off;
    *out = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    return 1;
}

/* the node at off (a dictionary, an array or a string table): its type and count, the whole node inside the file */
static inline int oby_node(const OByml *b, uint32_t off, uint8_t *type, uint32_t *count) {
    uint32_t w;
    if (!oby_u32(b, off, &w)) return 0;
    const uint8_t t = (uint8_t)w;
    const uint64_t n = w >> 8;
    uint64_t need;
    if (t == OBY_DICT) need = 4 + 8 * n;
    else if (t == OBY_ARRAY) need = 4 + ((n + 3) & ~(uint64_t)3) + 4 * n;
    else if (t == OBY_STRTAB) need = 4 + 4 * (n + 1);
    else return 0;
    if (off > b->n || b->n - off < need) return 0;
    *type = t, *count = (uint32_t)n;
    return 1;
}

/* the text at index i of a string table (the key table, or the string table), ended inside the file; NULL when there is none */
static inline const char *oby_table_str(const OByml *b, uint32_t table, uint32_t i) {
    uint8_t t;
    uint32_t n, o;
    if (!table || !oby_node(b, table, &t, &n) || t != OBY_STRTAB || i >= n) return NULL;
    if (!oby_u32(b, (uint64_t)table + 4 + 4 * (uint64_t)i, &o)) return NULL;
    const uint64_t at = (uint64_t)table + o;
    if (at >= b->n || !memchr(b->d + at, 0, b->n - (size_t)at)) return NULL;
    return (const char *)b->d + at;
}

/* d, n: the file; 1 when it is a little-endian BYML whose tables and root can be read */
static inline int oby_open(OByml *b, const uint8_t *d, size_t n) {
    memset(b, 0, sizeof *b);
    if (!d || n < 16 || d[0] != 'Y' || d[1] != 'B') return 0;
    b->d = d, b->n = n;
    uint8_t t;
    uint32_t c;
    if (!oby_u32(b, 4, &b->keys) || !oby_u32(b, 8, &b->strs) || !oby_u32(b, 12, &b->root)) return 0;
    if (!oby_node(b, b->keys, &t, &c) || t != OBY_STRTAB || !oby_node(b, b->strs, &t, &c) || t != OBY_STRTAB) return 0;
    if (!oby_node(b, b->root, &t, &c) || (t != OBY_DICT && t != OBY_ARRAY)) return 0;
    return 1;
}

static inline OVal oby_root(const OByml *b) {
    uint8_t t = 0;
    uint32_t c;
    oby_node(b, b->root, &t, &c);
    OVal v = {t, b->root};
    return v;
}

/* a key's index in the key table, OBY_NO_KEY when the file has no such key (so no dictionary has it) */
static inline uint32_t oby_key(const OByml *b, const char *name) {
    uint8_t t;
    uint32_t n;
    if (!oby_node(b, b->keys, &t, &n)) return OBY_NO_KEY;
    for (uint32_t i = 0; i < n; i++) {
        const char *s = oby_table_str(b, b->keys, i);
        if (s && !strcmp(s, name)) return i;
    }
    return OBY_NO_KEY;
}

/* the dictionary's value for a key index (oby_key); 0 when it has none */
static inline int oby_dict_get(const OByml *b, OVal dict, uint32_t key, OVal *out) {
    uint8_t t;
    uint32_t n;
    if (key == OBY_NO_KEY || dict.type != OBY_DICT || !oby_node(b, dict.v, &t, &n) || t != OBY_DICT) return 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t a, v;
        if (!oby_u32(b, (uint64_t)dict.v + 4 + 8 * (uint64_t)i, &a) || !oby_u32(b, (uint64_t)dict.v + 8 + 8 * (uint64_t)i, &v)) return 0;
        if ((a & 0xffffff) == key) {
            out->type = (uint8_t)(a >> 24), out->v = v;
            return 1;
        }
    }
    return 0;
}

static inline int oby_array_len(const OByml *b, OVal arr, uint32_t *n) {
    uint8_t t;
    return arr.type == OBY_ARRAY && oby_node(b, arr.v, &t, n) && t == OBY_ARRAY;
}

static inline int oby_array_at(const OByml *b, OVal arr, uint32_t i, OVal *out) {
    uint8_t t;
    uint32_t n, v;
    if (arr.type != OBY_ARRAY || !oby_node(b, arr.v, &t, &n) || t != OBY_ARRAY || i >= n) return 0;
    const uint64_t types = (uint64_t)arr.v + 4, values = types + ((n + 3) & ~(uint32_t)3);
    if (!oby_u32(b, values + 4 * (uint64_t)i, &v)) return 0;
    out->type = b->d[types + i], out->v = v;
    return 1;
}

static inline const char *oby_str(const OByml *b, OVal v) { return v.type == OBY_STR ? oby_table_str(b, b->strs, v.v) : NULL; }

/* an unsigned value of up to 64 bits: a 64-bit one (its eight bytes at the offset) or a 32-bit one */
static inline int oby_u64(const OByml *b, OVal v, uint64_t *out) {
    uint32_t lo, hi;
    if (v.type == OBY_UINT) {
        *out = v.v;
        return 1;
    }
    if ((v.type != OBY_UINT64 && v.type != OBY_INT64) || !oby_u32(b, v.v, &lo) || !oby_u32(b, (uint64_t)v.v + 4, &hi)) return 0;
    *out = (uint64_t)lo | (uint64_t)hi << 32;
    return 1;
}
