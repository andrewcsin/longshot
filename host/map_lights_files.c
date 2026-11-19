/* (longshot) host/map_lights_files.h: hashes, SARC, raw zstd frames and the resource size table. */
#include "map_lights_files.h"
#include <stdlib.h>
#include <string.h>

uint32_t ml_murmur3(const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t h = 0;
    const uint32_t c1 = 0xcc9e2d51u, c2 = 0x1b873593u;
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        uint32_t k = (uint32_t)p[i] | (uint32_t)p[i + 1] << 8 | (uint32_t)p[i + 2] << 16 | (uint32_t)p[i + 3] << 24;
        k *= c1, k = k << 15 | k >> 17, k *= c2;
        h ^= k, h = h << 13 | h >> 19, h = h * 5 + 0xe6546b64u;
    }
    uint32_t k = 0;
    switch (n & 3) {
    case 3: k ^= (uint32_t)p[i + 2] << 16; /* fall through */
    case 2: k ^= (uint32_t)p[i + 1] << 8; /* fall through */
    case 1:
        k ^= p[i];
        k *= c1, k = k << 15 | k >> 17, k *= c2;
        h ^= k;
    }
    h ^= (uint32_t)n;
    h ^= h >> 16, h *= 0x85ebca6bu, h ^= h >> 13, h *= 0xc2b2ae35u, h ^= h >> 16;
    return h;
}

uint32_t ml_crc32(const void *data, size_t n) {
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ c >> 1 : c >> 1;
            table[i] = c;
        }
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xff] ^ c >> 8;
    return c ^ 0xffffffffu;
}

/* ---- little endian helpers */

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }
static void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }

/* ---- SARC */

#define SARC_MULT 0x65u

static uint32_t sarc_hash(const char *name) {
    uint32_t h = 0;
    for (const uint8_t *p = (const uint8_t *)name; *p; p++) h = h * SARC_MULT + *p;
    return h;
}

void ml_sarc_free(MlSarcFile *files, size_t count) {
    if (!files) return;
    for (size_t i = 0; i < count; i++) free(files[i].name);
    free(files);
}

int ml_sarc_read(const uint8_t *d, size_t n, MlSarcFile **files, size_t *count) {
    if (n < 0x20 || memcmp(d, "SARC", 4) || rd16(d + 4) != 0x14 || rd16(d + 6) != 0xfeff || memcmp(d + 0x14, "SFAT", 4)) return 0;
    const size_t data = rd32(d + 0x0c), nodes = rd16(d + 0x14 + 6);
    if (data > n || rd32(d + 8) != n || rd32(d + 0x14 + 8) != SARC_MULT) return 0;
    const size_t names = 0x20 + 16 * nodes;
    if (names + 8 > n || memcmp(d + names, "SFNT", 4)) return 0;
    MlSarcFile *out = (MlSarcFile *)calloc(nodes ? nodes : 1, sizeof *out);
    if (!out) return 0;
    for (size_t i = 0; i < nodes; i++) {
        const uint8_t *e = d + 0x20 + 16 * i;
        const size_t at = names + 8 + 4 * (size_t)(rd32(e + 4) & 0xffffff), s = rd32(e + 8), t = rd32(e + 12);
        const uint8_t *nul = at < n ? (const uint8_t *)memchr(d + at, 0, n - at) : NULL;
        if (!nul || s > t || data + t > n || data + t < data) {
            ml_sarc_free(out, i);
            return 0;
        }
        const size_t len = (size_t)(nul - (d + at));
        out[i].name = (char *)malloc(len + 1);
        if (!out[i].name) {
            ml_sarc_free(out, i);
            return 0;
        }
        memcpy(out[i].name, d + at, len + 1);
        out[i].data = d + data + s, out[i].n = t - s;
        uint32_t a = 1;
        while (a < 8192 && (data + s) % (a * 2) == 0) a *= 2;
        out[i].align = a;
    }
    *files = out, *count = nodes;
    return 1;
}

typedef struct {
    uint32_t hash;
    const MlSarcFile *f;
} Sorted;

static int cmp_sorted(const void *a, const void *b) {
    const Sorted *x = (const Sorted *)a, *y = (const Sorted *)b;
    if (x->hash != y->hash) return x->hash < y->hash ? -1 : 1;
    return strcmp(x->f->name, y->f->name);
}

static size_t up(size_t v, size_t a) { return (v + a - 1) / a * a; }

uint8_t *ml_sarc_write(const MlSarcFile *files, size_t count, size_t *n) {
    if (!count || count > 0xffff) return NULL;
    Sorted *s = (Sorted *)malloc(count * sizeof *s);
    if (!s) return NULL;
    for (size_t i = 0; i < count; i++) s[i].hash = sarc_hash(files[i].name), s[i].f = &files[i];
    qsort(s, count, sizeof *s, cmp_sorted);
    size_t names_len = 0;
    for (size_t i = 0; i < count; i++) {
        if (i && !strcmp(s[i - 1].f->name, s[i].f->name)) return free(s), NULL;
        names_len += up(strlen(s[i].f->name) + 1, 4);
    }
    const size_t names = 0x20 + 16 * count, names_end = names + 8 + names_len;
    uint32_t first = s[0].f->align < 4 ? 4 : s[0].f->align;
    size_t at = up(names_end, first);
    const size_t data = at;
    size_t total = data;
    for (size_t i = 0; i < count; i++) {   /* (the places, as the data start fixes them) */
        const uint32_t a = s[i].f->align < 4 ? 4 : s[i].f->align;
        total = up(total, a) + s[i].f->n;
    }
    if (total > 0xffffffffu) return free(s), NULL;
    uint8_t *out = (uint8_t *)calloc(total ? total : 1, 1);
    if (!out) return free(s), NULL;
    memcpy(out, "SARC", 4), wr16(out + 4, 0x14), wr16(out + 6, 0xfeff), wr32(out + 8, (uint32_t)total), wr32(out + 12, (uint32_t)data);
    wr16(out + 16, 0x100), wr16(out + 18, 0);
    memcpy(out + 0x14, "SFAT", 4), wr16(out + 0x14 + 4, 0xc), wr16(out + 0x14 + 6, (uint32_t)count), wr32(out + 0x14 + 8, SARC_MULT);
    memcpy(out + names, "SFNT", 4), wr16(out + names + 4, 8), wr16(out + names + 6, 0);
    size_t name_at = names + 8, pos = data;
    for (size_t i = 0; i < count; i++) {
        uint8_t *e = out + 0x20 + 16 * i;
        const uint32_t a = s[i].f->align < 4 ? 4 : s[i].f->align;
        pos = up(pos, a);
        wr32(e, s[i].hash), wr32(e + 4, 0x01000000u | (uint32_t)((name_at - names - 8) / 4));
        wr32(e + 8, (uint32_t)(pos - data)), wr32(e + 12, (uint32_t)(pos - data + s[i].f->n));
        memcpy(out + name_at, s[i].f->name, strlen(s[i].f->name) + 1);
        name_at += up(strlen(s[i].f->name) + 1, 4);
        if (s[i].f->n) memcpy(out + pos, s[i].f->data, s[i].f->n);
        pos += s[i].f->n;
    }
    free(s);
    *n = total;
    return out;
}

/* ---- zstd, raw blocks */

uint8_t *ml_zstd_raw(const uint8_t *data, size_t n, size_t *out_n) {
    if (n > 0xffffffffu) return NULL;
    const size_t blocks = n ? (n + 131071) / 131072 : 1;
    uint8_t *out = (uint8_t *)malloc(10 + 3 * blocks + n);
    if (!out) return NULL;
    out[0] = 0x28, out[1] = 0xb5, out[2] = 0x2f, out[3] = 0xfd, out[4] = 0x80, out[5] = 7 << 3;
    wr32(out + 6, (uint32_t)n);
    size_t o = 10, at = 0;
    for (size_t b = 0; b < blocks; b++) {
        const size_t k = n - at < 131072 ? n - at : 131072;
        const uint32_t head = (uint32_t)(k << 3) | (b + 1 == blocks ? 1u : 0u);
        out[o] = (uint8_t)head, out[o + 1] = (uint8_t)(head >> 8), out[o + 2] = (uint8_t)(head >> 16);
        if (k) memcpy(out + o + 3, data + at, k);
        o += 3 + k, at += k;
    }
    *out_n = o;
    return out;
}

/* ---- the resource size table */

typedef struct {
    uint32_t crc, size;
} Hashed;

static int cmp_hashed(const void *a, const void *b) {
    const Hashed *x = (const Hashed *)a, *y = (const Hashed *)b;
    return (x->crc > y->crc) - (x->crc < y->crc);
}

static int head(const uint8_t *t, size_t n, uint32_t *name, uint32_t *hashed, uint32_t *named) {
    if (n < 22 || memcmp(t, "RESTBL", 6)) return 0;
    *name = rd32(t + 10), *hashed = rd32(t + 14), *named = rd32(t + 18);
    return *name && *name <= 1024 && 22 + 8 * (uint64_t)*hashed + (*name + 4ull) * *named == n;
}

static int strip_zs(const char *path, char *out, size_t cap) {
    size_t len = strlen(path);
    if (len > 3 && !strcmp(path + len - 3, ".zs")) len -= 3;
    if (len + 1 > cap) return 0;
    memcpy(out, path, len), out[len] = 0;
    return 1;
}

uint32_t ml_restbl_get(const uint8_t *t, size_t n, const char *path) {
    uint32_t name, hashed, named;
    char p[512];
    if (!head(t, n, &name, &hashed, &named) || !strip_zs(path, p, sizeof p)) return 0;
    const uint8_t *named_at = t + 22 + 8 * (size_t)hashed;
    for (uint32_t i = 0; i < named; i++)
        if (!strncmp((const char *)named_at + (name + 4ull) * i, p, name)) return rd32(named_at + (name + 4ull) * i + name);
    const uint32_t crc = ml_crc32(p, strlen(p));
    size_t lo = 0, hi = hashed;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        const uint32_t c = rd32(t + 22 + 8 * mid);
        if (c == crc) return rd32(t + 26 + 8 * mid);
        if (c < crc) lo = mid + 1;
        else hi = mid;
    }
    return 0;
}

int ml_restbl_edit(const uint8_t *t, size_t n, const MlSizeEntry *want, size_t nwant, uint8_t **out, size_t *out_n, unsigned *raised, unsigned *added) {
    uint32_t name, hashed, named;
    if (!head(t, n, &name, &hashed, &named)) return 0;
    Hashed *h = (Hashed *)malloc(((size_t)hashed + 1) * sizeof *h);
    Hashed *fresh = (Hashed *)malloc((nwant + 1) * sizeof *fresh);   /* (the entries the table lacks, sorted below) */
    uint8_t *res = (uint8_t *)malloc(n + 8);
    if (!h || !fresh || !res) return free(h), free(fresh), free(res), 0;
    for (uint32_t i = 0; i < hashed; i++) {
        h[i].crc = rd32(t + 22 + 8 * (size_t)i), h[i].size = rd32(t + 26 + 8 * (size_t)i);
        if (i && h[i - 1].crc >= h[i].crc) return free(h), free(fresh), free(res), 0;
    }
    memcpy(res, t, n);
    uint8_t *named_at = res + 22 + 8 * (size_t)hashed;
    unsigned r = 0, nfresh = 0;
    for (size_t w = 0; w < nwant; w++) {
        char p[512];
        if (!strip_zs(want[w].path, p, sizeof p) || !want[w].size) continue;
        int done = 0;
        for (uint32_t i = 0; i < named && !done; i++)
            if (!strncmp((const char *)named_at + (name + 4ull) * i, p, name)) {
                uint8_t *e = named_at + (name + 4ull) * i + name;
                if (rd32(e) < want[w].size) wr32(e, want[w].size), r++;
                done = 1;
            }
        if (done) continue;
        const Hashed key = {ml_crc32(p, strlen(p)), want[w].size};
        Hashed *at = (Hashed *)bsearch(&key, h, hashed, sizeof *h, cmp_hashed);
        if (at) {
            if (at->size < key.size) at->size = key.size, r++;
        } else {
            fresh[nfresh++] = key;
        }
    }
    qsort(fresh, nfresh, sizeof *fresh, cmp_hashed);
    size_t k = 0;   /* (equal CRCs in what is new: the larger size, one entry) */
    for (unsigned i = 0; i < nfresh; i++) {
        if (k && fresh[k - 1].crc == fresh[i].crc) {
            if (fresh[k - 1].size < fresh[i].size) fresh[k - 1].size = fresh[i].size;
        } else {
            fresh[k++] = fresh[i];
        }
    }
    const size_t total = hashed + k;
    uint8_t *table = (uint8_t *)malloc(22 + 8 * total + (name + 4ull) * named);
    if (!table) return free(h), free(fresh), free(res), 0;
    memcpy(table, res, 22);
    wr32(table + 14, (uint32_t)total);
    size_t a = 0, b = 0, o = 0;
    while (a < hashed || b < k) {
        const Hashed *x = (b >= k || (a < hashed && h[a].crc < fresh[b].crc)) ? &h[a++] : &fresh[b++];
        wr32(table + 22 + 8 * o, x->crc), wr32(table + 26 + 8 * o, x->size);
        o++;
    }
    memcpy(table + 22 + 8 * total, named_at, (name + 4ull) * named);
    free(h), free(fresh), free(res);
    *out = table, *out_n = 22 + 8 * total + (name + 4ull) * named, *raised = r, *added = (unsigned)k;
    return 1;
}
