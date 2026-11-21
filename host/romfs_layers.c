/* (longshot) The RomFS as layers: romfs_layers.h has the rules. This replaces host/mods.c's own index of the mods' files and
   its lookup (hos_mods_romfs, hos_mods_file, hos_mods_dir_extras), with the same answers: a refactor, the first piece of the
   Modding API spec's file layers (section 4). With no mods nothing is added, and every open is the game's own file. */
#include "hos.h"
#include "romfs_layers.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap);   /* prompts.c: the button prompts */
int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap);     /* texts.c: the texts' PC wording */

/* ---- the layers: an open-addressed table of paths, by their key.

   Two tables, which are one outside a dev-mode rebuild: the builder's (`build`, written by hos_mods_init and by a rebuild,
   host/mods.c hos_mods_hot, on one thread) and the readers' (`live`: nn_fs.c's opens, on the game's threads), which is
   never written once it is live. A rebuild makes a new table (romfs_build_begin), and publishes it in the old one's place
   with one atomic exchange (romfs_build_publish); the old one is retired and freed once no reader can hold it. A reader
   counts itself in and out (live_readers), and a retired table is freed once that count has been seen at 0 after the
   exchange: every reader that could have loaded the old pointer has left by then, and every later one loads the new one
   (the argument of host/game/sites.h's hos_table_publish, docs/dev/reference/hooks.md#when-a-replaced-table-is-freed).
   Without dev mode no table is ever replaced, and a reader counts nothing: `counted` stays 0 (parity gate 5) */
typedef struct {
    RomfsPath *slots;
    size_t cap, used;
} RomfsTable;
static RomfsTable first;                    /* (the start's) */
static RomfsTable *build = &first;
static RomfsTable *live = &first;           /* (exchanged with __atomic once counted) */
static volatile uint32_t live_readers;
static int counted;                         /* (set before the game's first open, never cleared: romfs_counted; or
                                               later over an empty table, romfs_counted_late. __atomic) */
#define RETIRED_MAX 16
static RomfsTable *retired[RETIRED_MAX];    /* (the builder's thread's alone: publish and reclaim) */
static int nretired;

/* the live table, counted in (the count first, then the pointer, both sequentially consistent, as the exchange and the
   reclaim's look at the count are) */
static const RomfsTable *enter(int *c) {
    *c = __atomic_load_n(&counted, __ATOMIC_SEQ_CST);
    if (!*c) return __atomic_load_n(&live, __ATOMIC_ACQUIRE);
    __atomic_add_fetch(&live_readers, 1, __ATOMIC_SEQ_CST);
    return __atomic_load_n(&live, __ATOMIC_SEQ_CST);
}
/* (a reader leaves as it entered: one that came in before romfs_counted_late counts nothing out) */
static void leave(int c) {
    if (c) __atomic_sub_fetch(&live_readers, 1, __ATOMIC_RELEASE);
}

static uint64_t key_hash(const char *s) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 0x100000001b3ull;
    return h;
}
static char *dup_str(const char *s) {
    const size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

void romfs_key(const char *rel, char *out, size_t cap) {
    snprintf(out, cap, "%s", rel);
    for (char *s = out; *s; s++) *s = *s == '\\' ? '/' : (char)tolower((unsigned char)*s);
}

static RomfsPath *find_in(const RomfsTable *t, const char *key) {
    if (!t->cap) return NULL;
    for (size_t i = key_hash(key) & (t->cap - 1);; i = (i + 1) & (t->cap - 1)) {
        if (!t->slots[i].key) return NULL;
        if (!strcmp(t->slots[i].key, key)) return &t->slots[i];
    }
}
RomfsPath *romfs_find(const char *key) { return find_in(build, key); }

/* key's slot in the builder's table, added (with no copy) when it has none; NULL out of memory */
static RomfsPath *slot_of(const char *key) {
    RomfsTable *t = build;
    if ((t->used + 1) * 2 > t->cap) {   /* (grow: rehash) */
        const size_t cap = t->cap ? t->cap * 2 : 1024;
        RomfsPath *grown = (RomfsPath *)calloc(cap, sizeof *grown);
        if (!grown) return NULL;
        for (size_t i = 0; i < t->cap; i++)
            if (t->slots[i].key) {
                size_t j = key_hash(t->slots[i].key) & (cap - 1);
                while (grown[j].key) j = (j + 1) & (cap - 1);
                grown[j] = t->slots[i];
            }
        free(t->slots);
        t->slots = grown, t->cap = cap;
    }
    size_t i = key_hash(key) & (t->cap - 1);
    while (t->slots[i].key && strcmp(t->slots[i].key, key)) i = (i + 1) & (t->cap - 1);
    if (!t->slots[i].key) {
        if (!(t->slots[i].key = dup_str(key))) return NULL;
        t->used++;
    }
    return &t->slots[i];
}

static void copy_free(RomfsCopy *c) {
    free(c->host);
    c->host = NULL;
}

int romfs_add(const char *key, const char *host, const char *rel, uint64_t size, uint64_t mtime, int is_dir, int layer) {
    RomfsPath *p = slot_of(key);
    if (!p) return -1;
    int taken = -1;
    if (p->ncopies) {
        RomfsCopy *top = &p->copies[p->ncopies - 1];
        if (top->layer == layer) {   /* (the same layer's other spelling of the path: its last, as the walk found it) */
            copy_free(top);
            p->ncopies--;
        } else if (is_dir || p->is_dir) {   /* (a folder and a file of one path, or two folders: the last layer's alone) */
            for (int i = 0; i < p->ncopies; i++) copy_free(&p->copies[i]);
            p->ncopies = 0;
        } else {
            taken = top->layer;   /* (kept under the new one: host/mods.c merge_archives) */
        }
    }
    if (p->ncopies == p->cap) {
        const int cap = p->cap ? p->cap * 2 : 2;
        RomfsCopy *grown = (RomfsCopy *)realloc(p->copies, sizeof *grown * (size_t)cap);
        if (!grown) {   /* (no memory for one more copy: the new one takes the top's place) */
            if (!p->ncopies) return -1;
            copy_free(&p->copies[--p->ncopies]);
        } else {
            p->copies = grown, p->cap = cap;
        }
    }
    p->copies[p->ncopies++] = (RomfsCopy){layer, dup_str(host), size, mtime};
    p->is_dir = is_dir;
    free(p->rel);
    p->rel = dup_str(rel);
    return taken;
}

RomfsPath *romfs_path(const char *key, const char *rel) {
    RomfsPath *p = slot_of(key);
    if (p && !p->rel) p->rel = dup_str(rel);
    return p;
}

size_t romfs_slots(void) { return build->cap; }
RomfsPath *romfs_slot(size_t i) { return i < build->cap && build->slots[i].key ? &build->slots[i] : NULL; }
size_t romfs_count(void) { return build->used; }

void romfs_made(RomfsPath *p, const char *host) {
    free(p->made);
    p->made = host ? dup_str(host) : NULL;
}

void romfs_swap(int a, int b) {
    RomfsTable *t = build;   /* (the live one: host/mods.c rebuilds nothing while the list's order is not the start's) */
    for (size_t i = 0; i < t->cap; i++)
        for (int k = 0; t->slots[i].key && k < t->slots[i].ncopies; k++) {
            int *l = &t->slots[i].copies[k].layer;
            *l = *l == a ? b : *l == b ? a : *l;
        }
}

/* ---- (longshot) a dev-mode rebuild (romfs_layers.h): a new table built, compared with the live one, and published */

static void path_free(RomfsPath *p) {
    for (int k = 0; k < p->ncopies; k++) copy_free(&p->copies[k]);
    free(p->copies), free(p->key), free(p->rel), free(p->made);
    memset(p, 0, sizeof *p);
}
static void table_free(RomfsTable *t) {
    for (size_t i = 0; i < t->cap; i++)
        if (t->slots[i].key) path_free(&t->slots[i]);
    free(t->slots);
    t->slots = NULL, t->cap = t->used = 0;
    if (t != &first) free(t);
}

void romfs_counted(void) { __atomic_store_n(&counted, 1, __ATOMIC_SEQ_CST); }
int romfs_counted_late(void) {
    /* (a reader that entered uncounted may still hold the start's table: that is safe only while it has nothing in it, so
       freeing it frees nothing a reader reads: a game that started with no mods) */
    if (first.used || first.cap || live != &first) return __atomic_load_n(&counted, __ATOMIC_SEQ_CST);
    __atomic_store_n(&counted, 1, __ATOMIC_SEQ_CST);
    return 1;
}

int romfs_build_begin(void) {
    if (!__atomic_load_n(&counted, __ATOMIC_SEQ_CST) || build != live) return 0;   /* (without dev mode no table is replaced: readers do not count) */
    RomfsTable *t = (RomfsTable *)calloc(1, sizeof *t);
    if (!t) return 0;
    build = t;
    return 1;
}

void romfs_build_abort(void) {
    if (build == live) return;
    table_free(build);
    build = live;
}

/* what a path serves: the host file (NULL: the game's own), and for a mod's own copy its listing's size and last write (an
   edit in place keeps the name) */
typedef struct { const char *host; int is_dir; uint64_t size, mtime; } Served;
static Served served_of(const RomfsPath *p) {
    const RomfsCopy *top = p ? romfs_top(p) : NULL;
    if (!p || (!top && !p->made)) return (Served){NULL, 0, 0, 0};
    if (p->made) return (Served){p->made, p->is_dir, 0, 0};
    return (Served){top->host, p->is_dir, top->size, top->mtime};
}
static int served_same(Served a, Served b) {
    if (!a.host || !b.host) return a.host == b.host;
    return a.is_dir == b.is_dir && !strcmp(a.host, b.host) && a.size == b.size && a.mtime == b.mtime;
}

int romfs_build_changes(RomfsChange *fn, void *ctx) {
    if (build == live) return 0;
    int n = 0;
    for (size_t i = 0; i < build->cap; i++) {   /* (every path of the new table: changed, or new) */
        const RomfsPath *p = &build->slots[i];
        if (!p->key) continue;
        const RomfsPath *was = find_in(live, p->key);
        const Served a = served_of(was), b = served_of(p);
        if (served_same(a, b) || (a.is_dir && b.is_dir)) continue;
        n++;
        if (fn) fn(p->key, p->rel ? p->rel : p->key, a.host, b.host, b.is_dir, ctx);
    }
    for (size_t i = 0; i < live->cap; i++) {   /* (every path only the old table has: the game's file again) */
        const RomfsPath *p = &live->slots[i];
        if (!p->key || find_in(build, p->key)) continue;
        const Served a = served_of(p);
        if (!a.host) continue;
        n++;
        if (fn) fn(p->key, p->rel ? p->rel : p->key, a.host, NULL, 0, ctx);
    }
    return n;
}

void romfs_build_keep(const char *key) {
    if (build == live) return;
    const RomfsPath *was = find_in(live, key);
    RomfsPath *p = slot_of(key);
    if (!p) return;
    for (int k = 0; k < p->ncopies; k++) copy_free(&p->copies[k]);
    p->ncopies = 0;
    romfs_made(p, NULL);
    p->is_dir = 0;
    if (!was) return;   /* (none before: the game's own file, as a path with no copy and nothing made is) */
    for (int k = 0; k < was->ncopies; k++) {   /* (the old entry's copies, in their order) */
        if (p->ncopies == p->cap) {
            const int cap = p->cap ? p->cap * 2 : 2;
            RomfsCopy *grown = (RomfsCopy *)realloc(p->copies, sizeof *grown * (size_t)cap);
            if (!grown) break;
            p->copies = grown, p->cap = cap;
        }
        p->copies[p->ncopies++] = (RomfsCopy){was->copies[k].layer, dup_str(was->copies[k].host), was->copies[k].size,
                                              was->copies[k].mtime};
    }
    romfs_made(p, was->made);
    p->is_dir = was->is_dir;
    if (was->rel) {
        free(p->rel);
        p->rel = dup_str(was->rel);
    }
}

void romfs_reclaim(void) {
    int kept = 0;
    for (int i = 0; i < nretired; i++) {
        /* (seq_cst, as the readers' enter and the publisher's exchange, which come before it on this thread) */
        if (__atomic_load_n(&live_readers, __ATOMIC_SEQ_CST)) retired[kept++] = retired[i];
        else table_free(retired[i]);
    }
    nretired = kept;
}

void romfs_build_publish(void) {
    if (build == live) return;
    RomfsTable *old = __atomic_exchange_n(&live, build, __ATOMIC_SEQ_CST);
    if (nretired < RETIRED_MAX) retired[nretired++] = old;   /* (past that the old table stays allocated: never freed early) */
    romfs_reclaim();
}

int romfs_retired(void) { return nretired; }

/* ---- paths served a host file whatever the layers have: the size table */
#define SERVED_MAX 4
static struct { char key[MAX_PATH], host[MAX_PATH]; int whole; volatile LONG told; } serve_as[SERVED_MAX];
static int nserved;

void romfs_serve(const char *key, const char *host, int whole) {
    int i = 0;
    while (i < nserved && strcmp(serve_as[i].key, key)) i++;
    if (i == SERVED_MAX) return;
    if (i == nserved) nserved++;
    snprintf(serve_as[i].key, sizeof serve_as[i].key, "%s", key);
    snprintf(serve_as[i].host, sizeof serve_as[i].host, "%s", host);
    serve_as[i].whole = whole;
}

/* the path's served file whatever the layers have, or -1 */
static int served_at(const char *key) {
    for (int i = 0; i < nserved; i++)
        if (!strcmp(serve_as[i].key, key)) return i;
    return -1;
}

/* ---- what nn_fs.c and prompts.c ask */
static int resolve_in(const RomfsTable *t, const char *rel, char *out, size_t cap) {
    char key[MAX_PATH];
    romfs_key(rel, key, sizeof key);
    const int s = served_at(key);
    if (s >= 0 && serve_as[s].whole) {   /* (the size table made from the final files: the prompts' entries are in it) */
        snprintf(out, cap, "%s", serve_as[s].host);
        if (InterlockedIncrement(&serve_as[s].told) == 1) hos_log("mods: %s <- %s (merged)", rel, serve_as[s].host);
        return 1;
    }
    if (s >= 0) {   /* (none made: the last mod's own table, the prompts' merged in) */
        const int merged = hos_prompts_romfs(key, serve_as[s].host, out, cap);
        if (!merged) snprintf(out, cap, "%s", serve_as[s].host);
        if (InterlockedIncrement(&serve_as[s].told) == 1)
            hos_log("mods: %s <- %s%s", rel, serve_as[s].host, merged ? " (with the button prompts' sizes merged in)" : "");
        return 1;
    }
    RomfsPath *p = t->used ? find_in(t, key) : NULL;
    const RomfsCopy *top = p ? romfs_top(p) : NULL;
    if (!p || p->is_dir || (!top && !p->made))
        return hos_prompts_romfs(key, NULL, out, cap) || hos_texts_romfs(key, NULL, out, cap);
    const char *host = p->made ? p->made : top->host;   /* (a file made of the layers' copies: host/mods.c merge_archives) */
    const int merged = hos_prompts_romfs(key, host, out, cap);   /* (the size table: the prompts' entries merged in) */
    if (!merged) snprintf(out, cap, "%s", host);
    static volatile LONG logged;
    /* (claimed before it is written: the game's threads and content.read's reader open the same paths at once) */
    if (!__atomic_exchange_n(&p->logged, 1, __ATOMIC_RELAXED) && InterlockedIncrement(&logged) <= 200)
        hos_log("mods: %s <- %s%s", rel, host, merged ? " (with the button prompts' sizes merged in)"
                : p->made ? " (made of the mods' copies)" : "");
    return 1;
}

int hos_romfs_resolve(const char *rel, char *out, size_t cap) {
    int c;
    const RomfsTable *t = enter(&c);
    const int r = resolve_in(t, rel, out, cap);
    leave(c);
    return r;
}

static _Thread_local int hold_counted;   /* (one hold at a time per thread) */
const void *romfs_hold(void) { return enter(&hold_counted); }
int romfs_hold_resolve(const void *held, const char *rel, char *out, size_t cap) {
    return resolve_in((const RomfsTable *)held, rel, out, cap);
}
void romfs_release(void) { leave(hold_counted); }

int hos_romfs_file(const char *rel, char *out, size_t cap) {
    char key[MAX_PATH];
    romfs_key(rel, key, sizeof key);
    const int s = served_at(key);
    if (s >= 0) {
        if (serve_as[s].whole) return 0;
        snprintf(out, cap, "%s", serve_as[s].host);
        return 1;
    }
    int c;
    const RomfsTable *t = enter(&c);
    const RomfsPath *p = t->used ? find_in(t, key) : NULL;
    const RomfsCopy *top = p ? romfs_top(p) : NULL;
    int r = 0;
    if (p && !p->is_dir && (top || p->made)) {
        snprintf(out, cap, "%s", p->made ? p->made : top->host);
        r = 1;
    }
    leave(c);
    return r;
}

int hos_romfs_dir_extras(const char *rel, const char *base_dir, void (*fn)(void *, const char *, int, uint64_t), void *arg) {
    int c;
    const RomfsTable *t = enter(&c);
    if (!t->used) {
        leave(c);
        return 0;
    }
    char prefix[MAX_PATH];
    romfs_key(rel, prefix, sizeof prefix);
    size_t pn = strlen(prefix);
    while (pn && prefix[pn - 1] == '/') prefix[--pn] = 0;
    int n = 0;
    for (size_t i = 0; i < t->cap; i++) {
        const RomfsPath *p = &t->slots[i];
        const RomfsCopy *top = p->key ? romfs_top(p) : NULL;
        if (!top) continue;   /* (none, or a game file made over: the game's folder lists it) */
        const char *k = p->key;
        if (pn && (strncmp(k, prefix, pn) || k[pn] != '/')) continue;
        const char *name = pn ? k + pn + 1 : k;
        if (!*name || strchr(name, '/')) continue;   /* (deeper) */
        const char *b = strrchr(top->host, '\\'), *f = strrchr(top->host, '/');   /* (the name as the mod spells it) */
        const char *real = b > f ? b + 1 : f ? f + 1 : top->host;
        char base[MAX_PATH];
        snprintf(base, sizeof base, "%s\\%s", base_dir, real);
        if (GetFileAttributesA(base) != INVALID_FILE_ATTRIBUTES) continue;
        fn(arg, real, p->is_dir, top->size);   /* (fn copies what it keeps: the table may be replaced once this returns) */
        n++;
    }
    leave(c);
    return n;
}
