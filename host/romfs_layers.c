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

/* ---- the layers: an open-addressed table of paths, by their key */
static RomfsPath *slots;
static size_t slots_cap, slots_used;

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

RomfsPath *romfs_find(const char *key) {
    if (!slots_cap) return NULL;
    for (size_t i = key_hash(key) & (slots_cap - 1);; i = (i + 1) & (slots_cap - 1)) {
        if (!slots[i].key) return NULL;
        if (!strcmp(slots[i].key, key)) return &slots[i];
    }
}

/* key's slot, added (with no copy) when it has none; NULL out of memory */
static RomfsPath *slot_of(const char *key) {
    if ((slots_used + 1) * 2 > slots_cap) {   /* (grow: rehash) */
        const size_t cap = slots_cap ? slots_cap * 2 : 1024;
        RomfsPath *grown = (RomfsPath *)calloc(cap, sizeof *grown);
        if (!grown) return NULL;
        for (size_t i = 0; i < slots_cap; i++)
            if (slots[i].key) {
                size_t j = key_hash(slots[i].key) & (cap - 1);
                while (grown[j].key) j = (j + 1) & (cap - 1);
                grown[j] = slots[i];
            }
        free(slots);
        slots = grown, slots_cap = cap;
    }
    size_t i = key_hash(key) & (slots_cap - 1);
    while (slots[i].key && strcmp(slots[i].key, key)) i = (i + 1) & (slots_cap - 1);
    if (!slots[i].key) {
        if (!(slots[i].key = dup_str(key))) return NULL;
        slots_used++;
    }
    return &slots[i];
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

size_t romfs_slots(void) { return slots_cap; }
RomfsPath *romfs_slot(size_t i) { return i < slots_cap && slots[i].key ? &slots[i] : NULL; }
size_t romfs_count(void) { return slots_used; }

void romfs_made(RomfsPath *p, const char *host) {
    free(p->made);
    p->made = host ? dup_str(host) : NULL;
}

void romfs_swap(int a, int b) {
    for (size_t i = 0; i < slots_cap; i++)
        for (int k = 0; slots[i].key && k < slots[i].ncopies; k++) {
            int *l = &slots[i].copies[k].layer;
            *l = *l == a ? b : *l == b ? a : *l;
        }
}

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
int hos_romfs_resolve(const char *rel, char *out, size_t cap) {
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
    RomfsPath *p = slots_used ? romfs_find(key) : NULL;
    const RomfsCopy *top = p ? romfs_top(p) : NULL;
    if (!p || p->is_dir || (!top && !p->made))
        return hos_prompts_romfs(key, NULL, out, cap) || hos_texts_romfs(key, NULL, out, cap);
    const char *host = p->made ? p->made : top->host;   /* (a file made of the layers' copies: host/mods.c merge_archives) */
    const int merged = hos_prompts_romfs(key, host, out, cap);   /* (the size table: the prompts' entries merged in) */
    if (!merged) snprintf(out, cap, "%s", host);
    static volatile LONG logged;
    if (!p->logged && InterlockedIncrement(&logged) <= 200)
        hos_log("mods: %s <- %s%s", rel, host, merged ? " (with the button prompts' sizes merged in)"
                : p->made ? " (made of the mods' copies)" : "");
    p->logged = 1;
    return 1;
}

int hos_romfs_file(const char *rel, char *out, size_t cap) {
    char key[MAX_PATH];
    romfs_key(rel, key, sizeof key);
    const int s = served_at(key);
    if (s >= 0) {
        if (serve_as[s].whole) return 0;
        snprintf(out, cap, "%s", serve_as[s].host);
        return 1;
    }
    const RomfsPath *p = slots_used ? romfs_find(key) : NULL;
    const RomfsCopy *top = p ? romfs_top(p) : NULL;
    if (!p || p->is_dir || (!top && !p->made)) return 0;
    snprintf(out, cap, "%s", p->made ? p->made : top->host);
    return 1;
}

int hos_romfs_dir_extras(const char *rel, const char *base_dir, void (*fn)(void *, const char *, int, uint64_t), void *arg) {
    if (!slots_used) return 0;
    char prefix[MAX_PATH];
    romfs_key(rel, prefix, sizeof prefix);
    size_t pn = strlen(prefix);
    while (pn && prefix[pn - 1] == '/') prefix[--pn] = 0;
    int n = 0;
    for (size_t i = 0; i < slots_cap; i++) {
        const RomfsPath *p = &slots[i];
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
        fn(arg, real, p->is_dir, top->size);
        n++;
    }
    return n;
}
