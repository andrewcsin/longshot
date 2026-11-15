/* The resource size table (restbl.h). Layout of a decompressed RESTBL, little-endian:

     "RESTBL", u32 version (1), u32 name length (160), u32 hashed count, u32 named count
     hashed entries {u32 crc32 of the key, u32 size}, sorted by the hash
     named entries {char key[name length], u32 size}: the keys whose hash collides with another key's

   A key is a RomFS path without .zs or .mc.

   From valentderah/totk-pc-recomp runtime/restbl.c (MIT; the notice is in restbl.h), Copyright (c) 2026 Valiantsin Dzerakh.
   (hookshot) The estimates are Ocarina of Time's, measured against the 1.1.1 table and its own files: most types take the
   decompressed size plus at most 400 bytes (alignment, a header), a few a multiple of it (the largest seen: bfres and
   bgyml 10.6, bcul 5, bntx 3.65, bkprcb 2.73, bkprb 2.53, bkres 2.06, bbox 1.91, asb 1.42; bgyml and bkres also a constant
   of up to 8 KiB). A type the table does not list takes 1.5 times its size plus 8 KiB, as TOTK's does. A file that grew
   takes its entry in proportion (the same allowance per byte as the game's own copy), not TOTK's per-type factor: the
   types whose entry is a multiple of the size vary from file to file here.
   The members of packs (restbl_pack_raise, after the same project's runtime/restbl.c): the game loads each member of an
   actor pack as a resource of its own, in a heap of the member's own entry (its path inside the pack, e.g.
   "Component/AnimationParam/x.bgyml"; nearly every member of Ocarina of Time's packs has one, beside the pack's own), and
   the stock entries fit to the byte. A member that grows and keeps its entry loads, then the heap runs out for what is
   parsed out of it and the loading thread fails on a null object: the game waits at a loading screen for ever. */
#include <stdlib.h>
#include <string.h>

#include "restbl.h"

typedef struct { uint32_t hash, size; } Hashed;

struct Restbl {
    uint32_t version, name_len;
    Hashed *hashed;
    size_t nhashed, hashed_cap;
    uint8_t *named;   /* named entries as in the file: key (name_len bytes, NUL padded) then u32 size */
    size_t nnamed;
};

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i);
}

static uint32_t crc32_of(const char *s) {
    uint32_t c = ~0u;
    for (; *s; s++) {
        c ^= (uint8_t)*s;
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

Restbl *restbl_parse(const uint8_t *data, size_t n) {
    if (n < 22 || memcmp(data, "RESTBL", 6)) return NULL;
    uint32_t version = rd32(data + 6), name_len = rd32(data + 10), nh = rd32(data + 14), nn = rd32(data + 18);
    if (!name_len || name_len > 4096 || (uint64_t)nh * 8 + (uint64_t)nn * (name_len + 4) != n - 22) return NULL;
    Restbl *t = (Restbl *)calloc(1, sizeof *t);
    if (!t) return NULL;
    t->version = version, t->name_len = name_len;
    t->hashed = (Hashed *)malloc(((size_t)nh + 1) * sizeof *t->hashed);
    t->named = (uint8_t *)malloc((size_t)nn * (name_len + 4) + 1);
    if (!t->hashed || !t->named) {
        restbl_free(t);
        return NULL;
    }
    for (uint32_t i = 0; i < nh; i++) t->hashed[i] = (Hashed){rd32(data + 22 + i * 8), rd32(data + 26 + i * 8)};
    t->nhashed = t->hashed_cap = nh;
    if (!t->hashed_cap) t->hashed_cap = 1;
    memcpy(t->named, data + 22 + (size_t)nh * 8, (size_t)nn * (name_len + 4));
    t->nnamed = nn;
    return t;
}

void restbl_free(Restbl *t) {
    if (!t) return;
    free(t->hashed);
    free(t->named);
    free(t);
}

size_t restbl_count(const Restbl *t) { return t->nhashed + t->nnamed; }

const char *restbl_key(const char *path, char *buf, size_t n) {
    size_t len = strlen(path);
    if (len >= 3 && (!strcmp(path + len - 3, ".zs") || !strcmp(path + len - 3, ".mc"))) len -= 3;
    if (len >= n) len = n - 1;
    memcpy(buf, path, len);
    buf[len] = 0;
    return buf;
}

/* The named entry of key, or NULL */
static uint8_t *named_of(const Restbl *t, const char *key) {
    size_t len = strlen(key);
    if (len >= t->name_len) return NULL;
    for (size_t i = 0; i < t->nnamed; i++) {
        uint8_t *e = t->named + i * (t->name_len + 4);
        if (!memcmp(e, key, len + 1)) return e;
    }
    return NULL;
}

/* The position of hash in the hashed entries, or where it would go */
static size_t hashed_at(const Restbl *t, uint32_t hash) {
    size_t lo = 0, hi = t->nhashed;
    while (lo < hi) {
        size_t m = lo + (hi - lo) / 2;
        if (t->hashed[m].hash < hash) lo = m + 1;
        else hi = m;
    }
    return lo;
}

int restbl_get(const Restbl *t, const char *key, uint32_t *size) {
    const uint8_t *e = named_of(t, key);
    if (e) {
        *size = rd32(e + t->name_len);
        return 1;
    }
    uint32_t h = crc32_of(key);
    size_t i = hashed_at(t, h);
    if (i < t->nhashed && t->hashed[i].hash == h) {
        *size = t->hashed[i].size;
        return 1;
    }
    return 0;
}

/* The hashed entry of hash raised to size (added when missing); 1 when the table changed */
static int raise_hash(Restbl *t, uint32_t h, uint32_t size) {
    size_t i = hashed_at(t, h);
    if (i < t->nhashed && t->hashed[i].hash == h) {
        if (t->hashed[i].size >= size) return 0;
        t->hashed[i].size = size;
        return 1;
    }
    if (t->nhashed == t->hashed_cap) {
        size_t cap = t->hashed_cap * 2;
        Hashed *grown = (Hashed *)realloc(t->hashed, cap * sizeof *grown);
        if (!grown) return 0;
        t->hashed = grown, t->hashed_cap = cap;
    }
    memmove(t->hashed + i + 1, t->hashed + i, (t->nhashed - i) * sizeof *t->hashed);
    t->hashed[i] = (Hashed){h, size};
    t->nhashed++;
    return 1;
}

int restbl_raise(Restbl *t, const char *key, uint32_t size) {
    uint8_t *e = named_of(t, key);
    if (!e) return raise_hash(t, crc32_of(key), size);
    if (rd32(e + t->name_len) >= size) return 0;
    wr32(e + t->name_len, size);
    return 1;
}

int restbl_merge(Restbl *t, const Restbl *base, const Restbl *shipped) {
    int raised = 0;
    for (size_t i = 0; i < shipped->nhashed; i++) {
        Hashed s = shipped->hashed[i];
        size_t k = hashed_at(base, s.hash);
        if (k < base->nhashed && base->hashed[k].hash == s.hash && base->hashed[k].size >= s.size) continue;
        raised += raise_hash(t, s.hash, s.size);
    }
    if (shipped->name_len != t->name_len) return raised;
    for (size_t i = 0; i < shipped->nnamed; i++) {
        const uint8_t *e = shipped->named + i * (shipped->name_len + 4);
        char key[4097];
        memcpy(key, e, shipped->name_len);
        key[shipped->name_len] = 0;
        uint32_t size = rd32(e + shipped->name_len), have;
        if (restbl_get(base, key, &have) && have >= size) continue;
        uint8_t *mine = named_of(t, key);
        if (mine) {
            if (rd32(mine + t->name_len) < size) wr32(mine + t->name_len, size), raised++;
            continue;
        }
        uint8_t *grown = (uint8_t *)realloc(t->named, (t->nnamed + 1) * (t->name_len + 4));
        if (!grown) return raised;
        t->named = grown;
        memcpy(t->named + t->nnamed * (t->name_len + 4), e, t->name_len + 4);
        t->nnamed++;
        raised++;
    }
    return raised;
}

uint8_t *restbl_write(const Restbl *t, size_t *n) {
    size_t size = 22 + t->nhashed * 8 + t->nnamed * (t->name_len + 4);
    uint8_t *out = (uint8_t *)malloc(size);
    if (!out) return NULL;
    memcpy(out, "RESTBL", 6);
    wr32(out + 6, t->version);
    wr32(out + 10, t->name_len);
    wr32(out + 14, (uint32_t)t->nhashed);
    wr32(out + 18, (uint32_t)t->nnamed);
    for (size_t i = 0; i < t->nhashed; i++) {
        wr32(out + 22 + i * 8, t->hashed[i].hash);
        wr32(out + 26 + i * 8, t->hashed[i].size);
    }
    memcpy(out + 22 + t->nhashed * 8, t->named, t->nnamed * (t->name_len + 4));
    *n = size;
    return out;
}

/* ---- estimates */

/* The factor a type's entry needs over its decompressed size (1000 = 1.0); 0 for a type the table never lists. The
   type is the key's last extension (Ocarina of Time's keys carry more than one: "x.anim.bfres", "x.child.bake_ao.extm") */
static unsigned type_factor(const char *key) {
    static const struct { const char *ext; unsigned f; } types[] = {
        {"bfres", 10700}, {"bgyml", 10700}, {"bcul", 5000}, {"bntx", 3650}, {"bkprcb", 2730}, {"bkprb", 2530},
        {"bkres", 2060}, {"bbox", 1910}, {"asb", 1420}, {"bars", 1370}, {"blarc", 1270}, {"byml", 1120},
        {"bphsc", 1050}, {"sarc", 1030}, {"extm", 1000}, {"pack", 1000}, {"bphsh", 1000}, {"hght", 1000},
        {"mate", 1000}, {"ainb", 1000}, {"bpvsts", 1000}, {"baev", 1000}, {"bfevfl", 1000}, {"bphnm", 1000},
        {"flnt", 1000}, {"bphcl", 1000}, {"bklight", 1000}, {"bkprmb", 1000}, {"tscb", 1000}, {"bfotf", 1000},
        {"bfttf", 1000}, {"bfarc", 1000}, {"bfsha", 1000}, {"belnk", 1000}, {"wbr", 1000}, {"genvb", 1000},
        {"bslnk", 1000}, {"baatarc", 1000}, {"bagst", 1000},
        {"bwav", 0}, {"webm", 0},
    };
    const char *leaf = strrchr(key, '/') ? strrchr(key, '/') + 1 : key, *dot = strrchr(leaf, '.');
    if (!dot) return 1500;
    for (size_t i = 0; i < sizeof types / sizeof *types; i++)
        if (!strcmp(dot + 1, types[i].ext)) return types[i].f;
    return 1500;
}

static uint32_t clamp32(uint64_t v) { return v > 0xFFFFFFF0u ? 0xFFFFFFF0u : (uint32_t)v; }

uint32_t restbl_estimate(const char *key, uint64_t size) {
    unsigned f = type_factor(key);
    if (!f) return 0;
    uint64_t e = (size * f + 999) / 1000 + 8192;
    return clamp32((e + 4095) & ~(uint64_t)4095);
}

/* A BYML parameter file (.bgyml, .byml) is parsed into objects in the heap its entry sizes, and what a mod adds to one is
   mostly list elements, which cost far more there than their bytes: over the game's 5,602 ControllerSetParam files the entry
   is 6,619 + 1.04 a byte + 60 to 180 an element of each list (least squares, at most 319 off), over its 170 ClothParam files
   4,653 + 1.90 a byte + 289 a mesh + 31 a collision shape (at most 784 off). A player's ControllerSetParam grown from 15,256
   to 56,116 bytes by 555 cloth reactions and options needs about 178,600 by that fit (3.5 a byte grown); in proportion it got
   125,664 and the game's loading thread failed on a null object. So a grown BYML file gets at least RESTBL_BYML_GROWTH entry
   bytes for each byte it grew, plus RESTBL_BYML_SLACK: twice what the fits ask of such growth, and what a character mod's own
   table gives these files, which load in the game (365,136 for that file). A file whose elements are far smaller than these
   (many short references to one string) could still need more: only parsing it would tell. */
#define RESTBL_BYML_GROWTH 8
#define RESTBL_BYML_SLACK 4096
static int is_byml(const char *key) {
    const size_t n = strlen(key);
    return (n >= 6 && !strcmp(key + n - 6, ".bgyml")) || (n >= 5 && !strcmp(key + n - 5, ".byml"));
}

uint32_t restbl_grow(const char *key, uint32_t entry, uint64_t old, uint64_t new_size) {
    if (new_size <= old) return entry;
    if (!old) return restbl_estimate(key, new_size) > entry ? restbl_estimate(key, new_size) : entry;
    /* (in proportion, and never less than the growth itself on top of the entry; a BYML file more: above) */
    uint64_t scaled = ((uint64_t)entry * new_size + old - 1) / old, plus = entry + (new_size - old);
    uint64_t e = scaled > plus ? scaled : plus;
    if (is_byml(key)) {
        const uint64_t byml = entry + (new_size - old) * RESTBL_BYML_GROWTH + RESTBL_BYML_SLACK;
        e = byml > e ? byml : e;
    }
    return clamp32((e + 31) & ~(uint64_t)31);
}

/* ---- packs. SARC: "SARC", u16 header size, u16 byte order mark 0xfeff, u32 archive size, u32 data offset, u16 version, u16
   pad; SFAT: "SFAT", u16 header size, u16 node count, u32 hash key, then per node {u32 name hash, u32 attributes (bit 24: it
   has a name, bits 0-23: the name's offset in SFNT / 4), u32 data start, u32 data end}, the data offsets relative to the
   archive's data offset; SFNT: "SFNT", u16 header size, u16 pad, then the NUL-terminated names */
static uint32_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }

int restbl_sarc_each(const uint8_t *p, size_t n, RestblMember *each, void *ctx) {
    if (n < 0x14 || memcmp(p, "SARC", 4) || rd16(p + 6) != 0xfeff) return 0;
    const size_t head = rd16(p + 4), data = rd32(p + 12);
    if (head + 12 > n || memcmp(p + head, "SFAT", 4) || data > n) return 0;
    const size_t count = rd16(p + head + 6), nodes = head + rd16(p + head + 4);
    size_t names = nodes + count * 16;
    if (names + 8 > n || memcmp(p + names, "SFNT", 4) || rd16(p + names + 4) < 8) return 0;
    names += rd16(p + names + 4);
    for (size_t i = 0; i < count; i++) {
        const uint8_t *e = p + nodes + i * 16;
        const uint32_t attr = rd32(e + 4), lo = rd32(e + 8), hi = rd32(e + 12);
        if (!(attr >> 24)) continue;   /* (without a name: nothing the game looks up by path) */
        const size_t s = names + (size_t)(attr & 0xffffff) * 4;
        if (s >= n || !memchr(p + s, 0, n - s) || lo > hi || hi > n - data) return 0;
        each((const char *)p + s, p + data + lo, hi - lo, ctx);
    }
    return 1;
}

/* The decompressed size a zstd frame p[0..n) records (its content size); 4 times n when it records none (as host/zs.c
   hos_zs_content_size takes a loose file's), n when it is not a frame */
static uint64_t frame_content_size(const uint8_t *p, size_t n) {
    static const uint8_t did_bytes[4] = {0, 1, 2, 4};
    if (n < 6 || rd32(p) != 0xFD2FB528u) return n;
    const uint8_t fhd = p[4];
    const int single = fhd >> 5 & 1, fcs = fhd >> 6;
    const size_t at = 5 + !single + did_bytes[fhd & 3], len = fcs ? (size_t)1 << fcs : (size_t)single;
    if (!len || at + len > n) return (uint64_t)n * 4;
    uint64_t v = 0;
    for (size_t i = 0; i < len; i++) v |= (uint64_t)p[at + i] << 8 * i;
    return len == 2 ? v + 256 : v;
}

typedef struct { const char *name; uint64_t size; } Member;
typedef struct { Member *m; size_t n, cap; int full; } Members;

static int ends_with(const char *s, const char *tail) {
    const size_t n = strlen(s), k = strlen(tail);
    return n >= k && !strcmp(s + n - k, tail);
}

/* a member's size as the game unpacks it: a .zs member's content size, else its bytes */
static void member_add(const char *name, const uint8_t *data, size_t size, void *ctx) {
    Members *ms = (Members *)ctx;
    if (ms->n == ms->cap) {
        const size_t cap = ms->cap ? ms->cap * 2 : 64;
        Member *grown = (Member *)realloc(ms->m, cap * sizeof *grown);
        if (!grown) {
            ms->full = 1;
            return;
        }
        ms->m = grown, ms->cap = cap;
    }
    ms->m[ms->n++] = (Member){name, ends_with(name, ".zs") ? frame_content_size(data, size) : size};
}

static int by_name(const void *a, const void *b) { return strcmp(((const Member *)a)->name, ((const Member *)b)->name); }

int restbl_pack_raise(Restbl *t, const Restbl *base, const uint8_t *mod, size_t mod_n, const uint8_t *orig, size_t orig_n,
                      RestblNote *note, void *ctx) {
    Members m = {0}, o = {0};
    int raised = -1;
    if (!restbl_sarc_each(mod, mod_n, member_add, &m) || m.full ||
        (orig && (!restbl_sarc_each(orig, orig_n, member_add, &o) || o.full)))
        goto done;
    if (o.n) qsort(o.m, o.n, sizeof *o.m, by_name);
    raised = 0;
    for (size_t i = 0; i < m.n; i++) {
        char key[1024];
        uint32_t entry, before = 0, want;
        restbl_key(m.m[i].name, key, sizeof key);
        const Member *was = o.n ? (const Member *)bsearch(&m.m[i], o.m, o.n, sizeof *o.m, by_name) : NULL;
        if (was) {
            if (m.m[i].size <= was->size) continue;   /* (as the game's, or smaller: its entry fits) */
            if (!restbl_get(base, key, &entry)) continue;   /* (the game sizes it without the table: streamed) */
            want = restbl_grow(key, entry, was->size, m.m[i].size);
        } else {   /* (new to this pack: no copy of the game's to grow from) */
            want = restbl_estimate(key, m.m[i].size);
        }
        restbl_get(t, key, &before);
        if (want && restbl_raise(t, key, want)) {
            raised++;
            if (note) note(key, before, want, ctx);
        }
    }
done:
    free(m.m);
    free(o.m);
    return raised;
}
