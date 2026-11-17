/* Co-op, story scenes (host/coop_scenes.h): the list made from the game's own files. */
#include "coop_scenes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define strdup _strdup   /* (the Windows build for the MSVC target links without oldnames.lib, issue 439: the C runtime's own name) */
#endif

#define PLAYED_PREFIX "HavePlayedEvent."
#define PLAYED_PREFIX_LEN (sizeof PLAYED_PREFIX - 1)
#define MAX_FILES 200000u      /* far more than the folders scanned hold */
#define MAX_DEPTH 12u
#define MAX_PATH_LEN 512u
#define MAX_LIST (1u << 20)    /* names in one list */
#define CACHE_MAGIC 0x4e43534cu   /* "LSCN" */
#define FLOW_FOLDER "Event/EventFlow/"   /* the folder of the event flows (one of the scanned roots) */

/* The folders the scan reads: where the game keeps what reads a flag (flows, map placements, logic graphs, AI schedules, actor packs,
   tables). The folders of pictures, models, sounds, voices, movies and shaders hold none and are the weight of the game. */
static const char *const scan_roots[] = {
    "AI", "AISchedule", "ActorSystem", "AoC1", "BSA", "Banc", "Chemical", "Component", "Env", "Event/EventFlow", "Event/ResidentEventList",
    "Game", "GameData", "GameParameter", "Layout2Shader", "Lib", "Life", "Logic", "Pack", "Perception", "RSDB", "Reaction", "Scene",
    "Sequence", "System", "VolumeStats", "WorldMgr",
};
#define TABLE_FOLDER "RSDB"
#define TABLE_START "EventSetting.Product."
#define TABLE_END ".rstbl.byml.zs"

/* ---- MurmurHash3 x86 32, seed 0 (the game names its flags by it) */

static uint32_t rotl32(uint32_t x, int r) { return x << r | x >> (32 - r); }

static uint32_t murmur(const uint8_t *data, size_t len) {
    uint32_t h = 0;
    const size_t blocks = len / 4;
    for (size_t i = 0; i < blocks; i++) {
        uint32_t k = (uint32_t)data[4 * i] | (uint32_t)data[4 * i + 1] << 8 | (uint32_t)data[4 * i + 2] << 16 | (uint32_t)data[4 * i + 3] << 24;
        k *= 0xcc9e2d51u, k = rotl32(k, 15), k *= 0x1b873593u;
        h ^= k, h = rotl32(h, 13), h = h * 5 + 0xe6546b64u;
    }
    const uint8_t *tail = data + 4 * blocks;
    uint32_t k = 0;
    switch (len & 3) {
    case 3: k ^= (uint32_t)tail[2] << 16; /* fall through */
    case 2: k ^= (uint32_t)tail[1] << 8;  /* fall through */
    case 1: k ^= tail[0], k *= 0xcc9e2d51u, k = rotl32(k, 15), k *= 0x1b873593u, h ^= k;
    }
    h ^= (uint32_t)len;
    h ^= h >> 16, h *= 0x85ebca6bu, h ^= h >> 13, h *= 0xc2b2ae35u, h ^= h >> 16;
    return h;
}

uint32_t coop_scene_hash(const char *name) { return murmur((const uint8_t *)name, strlen(name)); }

static uint32_t fnv32(uint32_t h, const void *data, size_t n) {
    const uint8_t *p = data;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
#define FNV_START 2166136261u

uint32_t coop_scenes_stamp(const uint32_t *hash, size_t n) {
    if (!hash || !n) return 0;
    const uint32_t version = COOP_SCENES_VERSION;
    uint32_t h = fnv32(FNV_START, &version, sizeof version);
    for (size_t i = 0; i < n; i++) {
        const uint8_t b[4] = {(uint8_t)hash[i], (uint8_t)(hash[i] >> 8), (uint8_t)(hash[i] >> 16), (uint8_t)(hash[i] >> 24)};
        h = fnv32(h, b, 4);
    }
    return h ? h : 1;
}

/* ---- growing lists of hashes */

typedef struct { uint32_t *v; size_t n, cap; } List;

static int push(List *l, uint32_t v) {
    if (l->n == MAX_LIST) return 0;
    if (l->n == l->cap) {
        const size_t nc = l->cap ? l->cap * 2 : 4096;
        uint32_t *nv = realloc(l->v, nc * sizeof *nv);
        if (!nv) return 0;
        l->v = nv, l->cap = nc;
    }
    l->v[l->n++] = v;
    return 1;
}

/* (hash << 32 | file number) pairs: which files of the flows hold a member of a kind that keeps its own flow's */
typedef struct { uint64_t *v; size_t n, cap; } List64;

static int push64(List64 *l, uint64_t v) {
    if (l->n == MAX_LIST) return 0;
    if (l->n == l->cap) {
        const size_t nc = l->cap ? l->cap * 2 : 1024;
        uint64_t *nv = realloc(l->v, nc * sizeof *nv);
        if (!nv) return 0;
        l->v = nv, l->cap = nc;
    }
    l->v[l->n++] = v;
    return 1;
}

static int cmp64(const void *a, const void *b) {
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static int cmp32(const void *a, const void *b) {
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static void sort_unique(List *l) {
    if (l->n < 2) return;
    qsort(l->v, l->n, sizeof *l->v, cmp32);
    size_t out = 1;
    for (size_t i = 1; i < l->n; i++)
        if (l->v[i] != l->v[out - 1]) l->v[out++] = l->v[i];
    l->n = out;
}

/* ---- the tree */

typedef struct { char *path; uint64_t size; } File;
typedef struct { File *f; size_t n, cap; int bad; } Tree;

typedef struct { char name[256]; int is_dir; uint64_t size; } Child;
typedef struct { Child *c; size_t n, cap; int bad; } Children;

static int child_each(void *ctx, const char *name, int is_dir, uint64_t size) {
    Children *c = ctx;
    if (!name[0] || !strcmp(name, ".") || !strcmp(name, "..")) return 1;
    if (strlen(name) >= sizeof c->c->name) return c->bad = 1;   /* a name this long is not the game's: the tree is not read whole */
    if (c->n == c->cap) {
        const size_t nc = c->cap ? c->cap * 2 : 64;
        Child *nv = realloc(c->c, nc * sizeof *nv);
        if (!nv) return c->bad = 1, 0;
        c->c = nv, c->cap = nc;
    }
    Child *k = &c->c[c->n++];
    snprintf(k->name, sizeof k->name, "%s", name);
    k->is_dir = is_dir != 0, k->size = size;
    return 1;
}

static int tree_add(Tree *t, const char *path, uint64_t size) {
    if (t->n >= MAX_FILES) return 0;
    if (t->n == t->cap) {
        const size_t nc = t->cap ? t->cap * 2 : 1024;
        File *nf = realloc(t->f, nc * sizeof *nf);
        if (!nf) return 0;
        t->f = nf, t->cap = nc;
    }
    t->f[t->n].path = strdup(path);
    if (!t->f[t->n].path) return 0;
    t->f[t->n++].size = size;
    return 1;
}

/* The files under rel, depth first; 0 when rel itself could not be listed (the caller says whether that is an error: a game may lack a
   folder). A folder under it that cannot be read, a path too long or a tree too large is an error: the list would be made from part of
   the game. */
static int walk(const CoopSceneFiles *files, Tree *t, const char *rel, unsigned depth) {
    Children c = {0};
    const int listed = files->list(files->user, rel, child_each, &c);
    if (c.bad) t->bad = 1;
    for (size_t i = 0; listed && !t->bad && i < c.n; i++) {
        char path[MAX_PATH_LEN];
        if ((size_t)snprintf(path, sizeof path, "%s/%s", rel, c.c[i].name) >= sizeof path) {
            t->bad = 1;
            break;
        }
        if (!c.c[i].is_dir) {
            if (!tree_add(t, path, c.c[i].size)) t->bad = 1;
        } else if (depth >= MAX_DEPTH) t->bad = 1;
        else if (!walk(files, t, path, depth + 1)) t->bad = 1;
    }
    free(c.c);
    return listed;
}

static int cmp_file(const void *a, const void *b) { return strcmp(((const File *)a)->path, ((const File *)b)->path); }

static void tree_free(Tree *t) {
    for (size_t i = 0; i < t->n; i++) free(t->f[i].path);
    free(t->f);
    memset(t, 0, sizeof *t);
}

/* Every file of the scanned folders, sorted by path (nothing depends on the order a folder lists them in). 0: the tree cannot be listed. */
static int tree_make(const CoopSceneFiles *files, Tree *t) {
    memset(t, 0, sizeof *t);
    if (!files || !files->list) return 0;
    int any = 0;
    for (size_t i = 0; i < sizeof scan_roots / sizeof *scan_roots && !t->bad; i++) {
        if (walk(files, t, scan_roots[i], 0)) any = 1;
        else if (!strcmp(scan_roots[i], TABLE_FOLDER)) t->bad = 1;   /* the folder the table is in must be there */
    }
    if (t->bad || !any) {
        tree_free(t);
        return 0;
    }
    qsort(t->f, t->n, sizeof *t->f, cmp_file);
    return 1;
}

uint32_t coop_scenes_key(const CoopSceneFiles *files) {
    Tree t;
    if (!tree_make(files, &t)) return 0;
    uint32_t h = FNV_START;
    const uint32_t version = COOP_SCENES_VERSION;
    h = fnv32(h, &version, sizeof version);
    for (size_t i = 0; files->kinds && i < files->nkinds; i++)   /* (the second list is made for these kinds) */
        h = fnv32(h, &files->kinds[i].hash, sizeof files->kinds[i].hash), h = fnv32(h, &files->kinds[i].length, sizeof files->kinds[i].length),
        h = fnv32(h, &files->kinds[i].own_flow, sizeof files->kinds[i].own_flow);
    for (size_t i = 0; i < t.n; i++) {
        h = fnv32(h, t.f[i].path, strlen(t.f[i].path) + 1);
        h = fnv32(h, &t.f[i].size, sizeof t.f[i].size);
    }
    tree_free(&t);
    return h ? h : 1;
}

/* ---- reading the files */

static int ends_with(const char *s, const char *tail) {
    const size_t n = strlen(s), m = strlen(tail);
    return n >= m && !memcmp(s + n - m, tail, m);
}

static int name_char(uint8_t c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; }

/* A file's content, decoded when it is a .zs: 1 with *data malloc'd. */
static int content(const CoopSceneFiles *files, const char *rel, uint8_t **data, size_t *size) {
    uint8_t *raw = NULL;
    size_t n = 0;
    if (!files->read || !files->read(files->user, rel, &raw, &n)) return 0;
    if (!ends_with(rel, ".zs")) {
        *data = raw, *size = n;
        return 1;
    }
    uint8_t *out = NULL;
    size_t out_n = 0;
    const int ok = files->unzs && files->unzs(files->user, rel, raw, n, &out, &out_n);
    free(raw);
    if (!ok) return 0;
    *data = out, *size = out_n;
    return 1;
}

/* Every "HavePlayedEvent.<name>" in b: the flag's hash when the name is 1 to COOP_SCENES_NAME_MAX name characters long. */
static int scan_names(const uint8_t *b, size_t n, List *gates) {
    for (size_t i = 0; i + PLAYED_PREFIX_LEN <= n;) {
        const uint8_t *p = memchr(b + i, PLAYED_PREFIX[0], n - i - PLAYED_PREFIX_LEN + 1);
        if (!p) break;
        i = (size_t)(p - b);
        if (memcmp(p, PLAYED_PREFIX, PLAYED_PREFIX_LEN)) {
            i++;
            continue;
        }
        size_t j = i + PLAYED_PREFIX_LEN;
        while (j < n && name_char(b[j])) j++;
        const size_t len = j - (i + PLAYED_PREFIX_LEN);
        if (len >= 1 && len <= COOP_SCENES_NAME_MAX && !push(gates, murmur(b + i, PLAYED_PREFIX_LEN + len))) return 0;
        i = j;
    }
    return 1;
}

/* Every "<kind>.<member>" in b for a kind of kinds (the hash and length of a struct's name, ended by the dot) and a member that is a whole token of 1 to
   COOP_SCENES_NAME_MAX name characters: the flag's hash, which is the hash of the whole name. What comes before the kind does not matter (as with the played flags'
   prefix). A lower case kind, a kind with other letters before the dot, another separator and a member past the bound name nothing. The dots are what is looked for, so no
   name of the game is kept here. A member of a kind with own_flow that the file of an event flow (in_flow) holds goes to flowed with the file's number, not to named: whether
   it is read by anything else is decided when every file has been read (the flow that names it alone is its own). */
static int scan_kinds(const uint8_t *b, size_t n, const CoopSceneKind *kinds, size_t nkinds, int in_flow, uint32_t file, List *named, List64 *flowed) {
    if (!kinds || !nkinds) return 1;
    for (size_t i = 1; i + 1 < n;) {
        const uint8_t *p = memchr(b + i, '.', n - i - 1);
        if (!p) break;
        i = (size_t)(p - b);
        size_t end = i + 1;
        while (end < n && name_char(b[end])) end++;
        const size_t len = end - (i + 1);
        if (len >= 1 && len <= COOP_SCENES_NAME_MAX) {
            for (size_t k = 0; k < nkinds; k++) {
                const size_t kl = kinds[k].length;
                if (!kl || i < kl || murmur(b + i - kl, kl) != kinds[k].hash) continue;
                const uint32_t flag = murmur(b + i - kl, kl + 1 + len);
                if (kinds[k].own_flow && in_flow ? !push64(flowed, (uint64_t)flag << 32 | file) : !push(named, flag)) return 0;
            }
        }
        i = end > i + 1 ? end : i + 1;
    }
    return 1;
}

/* ---- the EventSetting table (a BYML: an array of dictionaries, each with a string "__RowId"; both byte orders) */

typedef struct { const uint8_t *b; size_t n; int be; } Byml;

static uint32_t u32(const Byml *y, size_t at) {
    const uint8_t *p = y->b + at;
    return y->be ? (uint32_t)p[3] | (uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24
                 : (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
/* a node's kind (its first byte, in either byte order) and count (the three bytes after it) */
static unsigned node_kind(const Byml *y, size_t at) { return y->b[at]; }
static uint32_t node_count(const Byml *y, size_t at) {
    return y->be ? (uint32_t)y->b[at + 1] << 16 | (uint32_t)y->b[at + 2] << 8 | y->b[at + 3]
                 : (uint32_t)y->b[at + 1] | (uint32_t)y->b[at + 2] << 8 | (uint32_t)y->b[at + 3] << 16;
}

/* the string idx of the string table at node `at`: its start and length, 0 when the table or the string is not sound */
static int table_string(const Byml *y, size_t at, uint32_t idx, const uint8_t **s, size_t *len) {
    if (at > y->n || y->n - at < 4 || node_kind(y, at) != 0xc2) return 0;
    const uint32_t count = node_count(y, at);
    if (idx >= count || y->n - at < 4 + 4ull * ((uint64_t)count + 1)) return 0;
    const uint32_t off = u32(y, at + 4 + 4ull * idx);
    if (off >= y->n - at) return 0;
    const uint8_t *start = y->b + at + off, *end = memchr(start, 0, y->n - at - off);
    if (!end) return 0;
    *s = start, *len = (size_t)(end - start);
    return 1;
}

/* the index of the key "__RowId" in the key table, -1 when there is none */
static int64_t row_id_key(const Byml *y, size_t at) {
    if (at > y->n || y->n - at < 4 || node_kind(y, at) != 0xc2) return -1;
    const uint32_t count = node_count(y, at);
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *s;
        size_t len;
        if (!table_string(y, at, i, &s, &len)) return -1;
        if (len == 7 && !memcmp(s, "__RowId", 7)) return i;
    }
    return -1;
}

/* The events of the table: each row's __RowId, 1 to COOP_SCENES_NAME_MAX name characters, as the flag hash of "HavePlayedEvent.<name>".
   0 when the file is not a table this reader can follow (the header, a table or the array does not hold together). A row that
   does not hold together is lost, not the table. */
static int table_events(const uint8_t *b, size_t n, List *played) {
    if (n < 16 || ((b[0] != 'Y' || b[1] != 'B') && (b[0] != 'B' || b[1] != 'Y'))) return 0;
    Byml y = {b, n, b[0] == 'B'};
    const uint32_t keys = u32(&y, 4), strings = u32(&y, 8), root = u32(&y, 12);
    const int64_t key = row_id_key(&y, keys);
    if (key < 0 || root > n || n - root < 4 || node_kind(&y, root) != 0xc0) return 0;
    const uint32_t rows = node_count(&y, root);
    const uint64_t values = (uint64_t)root + 4 + (((uint64_t)rows + 3) & ~3ull);
    if (values + 4ull * rows > n) return 0;
    for (uint32_t r = 0; r < rows; r++) {
        if (b[root + 4 + r] != 0xc1) continue;
        const uint32_t at = u32(&y, (size_t)(values + 4ull * r));
        if (at > n || n - at < 4 || node_kind(&y, at) != 0xc1) continue;
        const uint32_t entries = node_count(&y, at);
        if ((uint64_t)entries * 8 > n - at - 4) continue;
        for (uint32_t e = 0; e < entries; e++) {
            const size_t p = (size_t)at + 4 + 8ull * e;
            const uint32_t word = u32(&y, p), id = y.be ? word >> 8 : word & 0xffffff, kind = y.be ? word & 0xff : word >> 24;
            if (id != (uint32_t)key) continue;
            const uint8_t *s;
            size_t len;
            if (kind == 0xa0 && table_string(&y, strings, u32(&y, p + 4), &s, &len) && len >= 1 && len <= COOP_SCENES_NAME_MAX) {
                size_t k = 0;
                while (k < len && name_char(s[k])) k++;
                if (k == len) {
                    char flag[PLAYED_PREFIX_LEN + COOP_SCENES_NAME_MAX];
                    memcpy(flag, PLAYED_PREFIX, PLAYED_PREFIX_LEN), memcpy(flag + PLAYED_PREFIX_LEN, s, len);
                    if (!push(played, murmur((const uint8_t *)flag, PLAYED_PREFIX_LEN + len))) return 0;
                }
            }
            break;   /* (one id to a row) */
        }
    }
    return 1;
}

/* ---- the list */

static void say(char *why, size_t cap, const char *text) {
    if (why && cap) snprintf(why, cap, "%s", text);
}

void coop_scenes_free(CoopScenes *s) {
    if (!s) return;
    free(s->hash);
    free(s->named);
    memset(s, 0, sizeof *s);
}

int coop_scenes_make(const CoopSceneFiles *files, CoopScenes *out, char *why, size_t cap) {
    if (why && cap) why[0] = 0;
    if (!out) return 0;
    coop_scenes_free(out);
    Tree t;
    if (!tree_make(files, &t)) {
        say(why, cap, "the game's RomFS cannot be listed (its folders are not all there or not all readable)");
        return 0;
    }
    char table[MAX_PATH_LEN] = "";
    for (size_t i = 0; i < t.n; i++) {
        const char *name = t.f[i].path + sizeof TABLE_FOLDER;   /* (past "RSDB/") */
        if (!strncmp(t.f[i].path, TABLE_FOLDER "/", sizeof TABLE_FOLDER) && !strchr(name, '/') && !strncmp(name, TABLE_START, sizeof TABLE_START - 1) &&
            ends_with(name, TABLE_END)) {
            snprintf(table, sizeof table, "%s", t.f[i].path);
            break;
        }
    }
    if (!table[0]) {
        tree_free(&t);
        say(why, cap, "the game's EventSetting table is not in its RSDB folder");
        return 0;
    }
    List played = {0}, gates = {0}, named = {0};
    List64 flowed = {0};
    uint32_t files_read = 0, skipped = 0;
    int table_ok = 0, fail = 0;
    for (size_t i = 0; i < t.n && !fail; i++) {
        uint8_t *data = NULL;
        size_t n = 0;
        const int is_table = !strcmp(t.f[i].path, table);
        if (!content(files, t.f[i].path, &data, &n)) {
            skipped++;
            continue;
        }
        files_read++;
        if (!scan_names(data, n, &gates) || !scan_kinds(data, n, files->kinds, files->nkinds, !strncmp(t.f[i].path, FLOW_FOLDER, sizeof FLOW_FOLDER - 1), (uint32_t)i + 1, &named, &flowed)) fail = 1;
        if (is_table) table_ok = table_events(data, n, &played);
        free(data);
    }
    tree_free(&t);
    if (fail) {
        free(played.v), free(gates.v), free(named.v), free(flowed.v);
        say(why, cap, "the lists of names are too large or memory ran out");
        return 0;
    }
    if (!table_ok) {
        free(played.v), free(gates.v), free(named.v), free(flowed.v);
        say(why, cap, "the game's EventSetting table cannot be read, decoded or followed");
        return 0;
    }
    /* a member that the files of two flows or more name, or that a flow and another file name, is read by something else; one that a single flow names is its own flow's */
    List own = {0};   /* the members a single flow names (so far) */
    if (flowed.n) qsort(flowed.v, flowed.n, sizeof *flowed.v, cmp64);
    for (size_t i = 0; i < flowed.n;) {
        size_t j = i;
        unsigned files_of = 0;
        while (j < flowed.n && flowed.v[j] >> 32 == flowed.v[i] >> 32) files_of += j == i || flowed.v[j] != flowed.v[j - 1], j++;
        if (files_of >= 2) {
            if (!push(&named, (uint32_t)(flowed.v[i] >> 32))) {
                free(played.v), free(gates.v), free(named.v), free(flowed.v), free(own.v);
                say(why, cap, "the lists of names are too large or memory ran out");
                return 0;
            }
        } else if (!push(&own, (uint32_t)(flowed.v[i] >> 32))) {
            free(played.v), free(gates.v), free(named.v), free(flowed.v), free(own.v);
            say(why, cap, "the lists of names are too large or memory ran out");
            return 0;
        }
        i = j;
    }
    free(flowed.v), flowed.v = NULL;
    sort_unique(&played), sort_unique(&gates), sort_unique(&named);
    uint32_t flow_only = 0;   /* (one that another file also names is named, not its flow's own) */
    for (size_t i = 0; i < own.n; i++)
        if (!named.n || !bsearch(&own.v[i], named.v, named.n, sizeof *named.v, cmp32)) flow_only++;
    free(own.v);
    if (!played.n) {
        free(played.v), free(gates.v), free(named.v), free(flowed.v);
        say(why, cap, "the game's EventSetting table names no event");
        return 0;
    }
    /* the events less the ones other data names */
    size_t kept = 0, g = 0;
    uint32_t gated = 0;
    for (size_t i = 0; i < played.n; i++) {
        while (g < gates.n && gates.v[g] < played.v[i]) g++;
        if (g < gates.n && gates.v[g] == played.v[i]) gated++;
        else played.v[kept++] = played.v[i];
    }
    free(gates.v);
    out->events = (uint32_t)played.n, out->gated = gated, out->n = kept;
    out->files = files_read, out->skipped = skipped;
    out->hash = played.v;
    if (!kept) free(out->hash), out->hash = NULL;
    out->named = named.v, out->nnamed = named.n;
    out->flow_only = flow_only;
    if (!named.n) free(out->named), out->named = NULL;
    out->stamp = coop_scenes_stamp(out->hash, out->n);
    return 1;
}

/* ---- the cache file: LSCN, version, key, events, gated, count, named count, flow-only count, the list, the named list, a sum of all before (little endian) */

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

int coop_scenes_pack(const CoopScenes *s, uint32_t key, uint8_t **out, size_t *n) {
    if (!s || !s->hash || !s->n || s->n > MAX_LIST || s->nnamed > MAX_LIST || (s->nnamed && !s->named) || !out || !n) return 0;
    const size_t size = 36 + 4 * (s->n + s->nnamed);
    uint8_t *b = malloc(size);
    if (!b) return 0;
    put32(b, CACHE_MAGIC), put32(b + 4, COOP_SCENES_VERSION), put32(b + 8, key), put32(b + 12, s->events), put32(b + 16, s->gated), put32(b + 20, (uint32_t)s->n);
    put32(b + 24, (uint32_t)s->nnamed), put32(b + 28, s->flow_only);
    for (size_t i = 0; i < s->n; i++) put32(b + 32 + 4 * i, s->hash[i]);
    for (size_t i = 0; i < s->nnamed; i++) put32(b + 32 + 4 * (s->n + i), s->named[i]);
    put32(b + size - 4, fnv32(FNV_START, b, size - 4));
    *out = b, *n = size;
    return 1;
}

/* a sorted list of count hashes at b, without repeat and without zero: a malloc'd copy, NULL when it is not one (or count is 0) */
static uint32_t *unpack_list(const uint8_t *b, uint32_t count) {
    uint32_t *hash = malloc((count ? count : 1) * sizeof *hash);
    if (!hash) return NULL;
    for (uint32_t i = 0; i < count; i++) {
        hash[i] = get32(b + 4ull * i);
        if (!hash[i] || (i && hash[i - 1] >= hash[i])) {   /* (a list that is not sorted and without repeat is not one this module made) */
            free(hash);
            return NULL;
        }
    }
    return hash;
}

int coop_scenes_unpack(const uint8_t *b, size_t n, uint32_t key, CoopScenes *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!b || n < 36 || get32(b) != CACHE_MAGIC || get32(b + 4) != COOP_SCENES_VERSION || get32(b + 8) != key) return 0;
    const uint32_t count = get32(b + 20), named = get32(b + 24);
    if (!count || count > MAX_LIST || named > MAX_LIST || n != 36 + 4ull * count + 4ull * named || get32(b + n - 4) != fnv32(FNV_START, b, n - 4)) return 0;
    uint32_t *hash = unpack_list(b + 32, count), *names = named ? unpack_list(b + 32 + 4ull * count, named) : NULL;
    if (!hash || (named && !names)) {
        free(hash), free(names);
        return 0;
    }
    out->hash = hash, out->n = count, out->events = get32(b + 12), out->gated = get32(b + 16);
    out->named = names, out->nnamed = named, out->flow_only = get32(b + 28);
    out->stamp = coop_scenes_stamp(hash, count);
    return 1;
}
