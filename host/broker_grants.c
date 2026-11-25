/* (longshot) What a mod may be granted of mods' network, from its own mod.json, read by the broker: host/broker_grants.h.
   The manifests and the packages are read by the game side's readers (game/game.h game_manifest_net,
   game_package_manifest: the loader's own), the folders walked here. */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>   /* (the W functions, over UTF-8 paths converted here: never the ANSI code page) */
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

#include "broker_grants.h"
#include "longshot_profile.h"   /* (LONGSHOT_PROFILE, LONGSHOT_DEV_MODS: the profile's mods/ and the development mods) */
#include "../game/game.h"   /* (game_mod_id_valid, game_manifest_net, game_package_manifest: the loader's readers) */
/* (bnet_origin_of: an origin as the grant holds it; host/broker_net.c comes with mods' network, and without it there is no
   grant to bound and no origin is taken) */
#if defined(__has_include)
#if __has_include("broker_net.h")
#include "broker_net.h"
#define BROKER_HAS_NET 1
#endif
#endif
#ifndef BROKER_HAS_NET
#define BROKER_HAS_NET 0
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MANIFEST_MAX ((size_t)1 << 20)   /* mod.json's bytes, as the loader reads it (game/crates/api, the loader) */
#define DEPTH 4                           /* a mod sits one to four folders below the root (the loader's walk) */
#define PATH_CAP 4096

static char mods_root[PATH_CAP], system_root[PATH_CAP];
static char dev_mods[PATH_CAP * 4];   /* (LONGSHOT_DEV_MODS: each a mod's folder, joined by the system's separator) */

void bgr_roots(const char *mods, const char *system) {
    snprintf(mods_root, sizeof mods_root, "%s", mods ? mods : "");
    snprintf(system_root, sizeof system_root, "%s", system ? system : "");
}

void bgr_dev_mods(const char *list) { snprintf(dev_mods, sizeof dev_mods, "%s", list ? list : ""); }

void bgr_roots_of_game(const char *game_dir) {
    char mods[PATH_CAP] = "", system[PATH_CAP];
    const char *profile = getenv(LONGSHOT_PROFILE);
    const char *game = game_dir && *game_dir ? game_dir : ".";
    if (!longshot_profile_path(profile, '/', "mods", mods, sizeof mods)) mods[0] = 0;
    snprintf(system, sizeof system, "%s/system_mods", game);
    bgr_roots(mods[0] ? mods : NULL, system);
    bgr_dev_mods(getenv(LONGSHOT_DEV_MODS));
}

int bgr_have_roots(void) { return mods_root[0] || system_root[0]; }

void bgr_bound_free(BgrBound *b) {
    for (int i = 0; i < b->n; i++) free(b->origins[i]);
    for (int i = 0; i < b->nipc; i++) free(b->ipc[i]);
    free(b->origins), free(b->ipc);
    memset(b, 0, sizeof *b);
}

static int has(char **list, int n, const char *s) {
    for (int i = 0; i < n; i++)
        if (!strcmp(list[i], s)) return 1;
    return 0;
}
static int add(char ***list, int *n, const char *s) {
    if (has(*list, *n, s)) return 1;
    char **grown = (char **)realloc(*list, sizeof *grown * (size_t)(*n + 1));
    if (!grown) return 0;
    *list = grown;
    const size_t k = strlen(s) + 1;
    if (!(grown[*n] = (char *)malloc(k))) return 0;
    memcpy(grown[(*n)++], s, k);
    return 1;
}

/* one of what a manifest declares (game_manifest_net's call back): a required network permission, or a system mod's ipc
   pattern (the game side gives those only for a system mod that requires ipc) */
static void take_one(void *ctx, int kind, const char *p) {
    BgrBound *b = (BgrBound *)ctx;
    if (kind == GAME_NET_IPC) {
        add(&b->ipc, &b->nipc, p);
        return;
    }
    if (!strcmp(p, "net:*")) b->any = 1;
    else if (!strcmp(p, "net.lan")) b->lan = 1;
#if BROKER_HAS_NET
    else if (!strncmp(p, "net:", 4)) {
        char norm[300];
        const char *rest = NULL;
        if (bnet_origin_of(p + 4, norm, sizeof norm, &rest) && !*rest) add(&b->origins, &b->n, norm);
    }
#endif
}
/* one manifest's text, for id: what it declares added to b (nothing when it does not parse or is another id's). Its required
   permissions alone: the player is asked those when the mod is switched on. An optional one is asked only when the mod
   asks, and the yes is the profile's profile.json's, which a confined game taken over writes: the broker cannot tell it from one made up,
   so it is not in the bound (audit N6) */
static void take(const char *text, size_t len, const char *id, int system, BgrBound *b) {
    if (game_manifest_net(text, len, id, system, take_one, b)) b->copies++;
}

/* a file's bytes, at most cap: malloc'd and NUL-ended, NULL when it cannot be read or is larger */
static char *read_file(const char *path, size_t cap, size_t *len) {
#ifdef _WIN32
    wchar_t w[PATH_CAP];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, w, PATH_CAP)) return NULL;
    FILE *f = _wfopen(w, L"rb");
#else
    FILE *f = fopen(path, "rb");
#endif
    if (!f) return NULL;
    char *t = (char *)malloc(cap + 1);
    const size_t n = t ? fread(t, 1, cap + 1, f) : 0;
    fclose(f);
    if (!t || n > cap) return free(t), NULL;
    t[n] = 0;
    *len = n;
    return t;
}

/* a package's mod.json, for id */
static void take_package(const char *path, const char *id, BgrBound *b) {
    char *text = game_package_manifest(path);
    if (text) take(text, strlen(text), id, 0, b);
    game_free(text);
}

static int package_name(const char *name) {
    const size_t n = strlen(name);
    static const char *const ends[] = {".lsmod", ".zip"};
    for (int e = 0; e < 2; e++) {
        const size_t k = strlen(ends[e]);
        int same = n > k;
        for (size_t i = 0; same && i < k; i++) {
            const char c = name[n - k + i];
            same = (c >= 'A' && c <= 'Z' ? c + 32 : c) == ends[e][i];
        }
        if (same) return 1;
    }
    return 0;
}

/* a folder at rel (under the mods folder) with mod.json may hold id: directly in the mods folder, any; in an owner's
   folder, at <owner>/<name> of it (game/crates/api/src/loader folder_matches) */
static int folder_matches(const char *rel, const char *id) {
    if (!strchr(rel, '/')) return 1;
    const size_t rl = strlen(rel), il = strlen(id);
    return rl >= il && !memcmp(rel + rl - il, id, il) && (rl == il || rel[rl - il - 1] == '/');
}

/* One entry of a folder: its name (UTF-8) and whether it is a folder; 0 at the end */
typedef struct {
#ifdef _WIN32
    HANDLE h;
    WIN32_FIND_DATAW fd;
    int first;
#else
    DIR *d;
    const char *dir;
#endif
} Lister;
static int list_open(Lister *l, const char *dir) {
    memset(l, 0, sizeof *l);
#ifdef _WIN32
    char pattern[PATH_CAP];
    wchar_t w[PATH_CAP];
    if (snprintf(pattern, sizeof pattern, "%s\\*", dir) >= (int)sizeof pattern ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pattern, -1, w, PATH_CAP))
        return 0;
    l->h = FindFirstFileW(w, &l->fd);
    l->first = 1;
    return l->h != INVALID_HANDLE_VALUE;
#else
    l->dir = dir;
    return (l->d = opendir(dir)) != NULL;
#endif
}
static int list_next(Lister *l, char *name, size_t cap, int *folder) {
#ifdef _WIN32
    for (;;) {
        if (!l->first && !FindNextFileW(l->h, &l->fd)) return 0;
        l->first = 0;
        if (l->fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;   /* (no link is followed) */
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, l->fd.cFileName, -1, name, (int)cap, NULL, NULL)) continue;
        *folder = (l->fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        return 1;
    }
#else
    for (struct dirent *e; (e = readdir(l->d));) {
        char path[PATH_CAP];
        struct stat st;
        if (snprintf(path, sizeof path, "%s/%s", l->dir, e->d_name) >= (int)sizeof path || stat(path, &st)) continue;
        if (snprintf(name, cap, "%s", e->d_name) >= (int)cap) continue;
        *folder = S_ISDIR(st.st_mode);
        return 1;
    }
    return 0;
#endif
}
static void list_close(Lister *l) {
#ifdef _WIN32
    if (l->h != INVALID_HANDLE_VALUE) FindClose(l->h);
#else
    if (l->d) closedir(l->d);
#endif
}

/* the mods under dir (rel: its path under the mods folder, "" the root), as the loader finds them */
static void walk(const char *dir, const char *rel, int depth, const char *id, BgrBound *b) {
    char manifest[PATH_CAP];
    if (snprintf(manifest, sizeof manifest, "%s/mod.json", dir) >= (int)sizeof manifest) return;
    size_t len = 0;
    char *text = read_file(manifest, MANIFEST_MAX, &len);
    if (text) {   /* (a mod: nothing below it is one) */
        if (*rel && folder_matches(rel, id)) take(text, len, id, 0, b);
        free(text);
        return;
    }
    if (depth >= DEPTH) return;
    Lister l;
    if (!list_open(&l, dir)) return;
    char name[1024];
    int folder = 0;
    while (list_next(&l, name, sizeof name, &folder)) {
        if (name[0] == '.' || name[0] == '-' || name[0] == '_' || (!folder && !package_name(name))) continue;
        char sub[PATH_CAP], sub_rel[PATH_CAP];
        if (snprintf(sub, sizeof sub, "%s/%s", dir, name) >= (int)sizeof sub ||
            snprintf(sub_rel, sizeof sub_rel, "%s%s%s", rel, *rel ? "/" : "", name) >= (int)sizeof sub_rel)
            continue;
        if (folder) walk(sub, sub_rel, depth + 1, id, b);
        else take_package(sub, id, b);
    }
    list_close(&l);
}

int bgr_bound_of(const char *id, BgrBound *b) {
    memset(b, 0, sizeof *b);
    if (!id || !game_mod_id_valid(id)) return 0;
    if (!strncmp(id, "system/", 7)) {   /* (a system mod: the game folder's system_mods/<name>/ only, as the loader reads it) */
        char path[PATH_CAP];
        size_t len = 0;
        char *text = system_root[0] && snprintf(path, sizeof path, "%s/%s/mod.json", system_root, id + 7) < (int)sizeof path
                         ? read_file(path, MANIFEST_MAX, &len) : NULL;
        if (text) take(text, len, id, 1, b);
        free(text);
    } else if (strncmp(id, "local/", 6)) {
        if (mods_root[0]) walk(mods_root, "", 0, id, b);
#ifdef _WIN32
        const char sep = ';';
#else
        const char sep = ':';
#endif
        /* (each development mod's folder, as the loader reads it: the folder itself is the mod, by its own name) */
        for (const char *p = dev_mods; *p;) {
            const char *end = strchr(p, sep);
            const size_t n = end ? (size_t)(end - p) : strlen(p);
            char dir[PATH_CAP];
            if (n && n < sizeof dir) {
                memcpy(dir, p, n);
                dir[n] = 0;
                const char *base = dir + n;
                while (base > dir && base[-1] != '/' && base[-1] != '\\') base--;
                if (*base) walk(dir, base, 1, id, b);
            }
            p += n + (end ? 1 : 0);
        }
    }
    if (!b->copies) bgr_bound_free(b);
    return b->copies > 0;
}

static int refuse(char *why, size_t cap, const char *fmt, ...) {
    if (why && cap) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(why, cap, fmt, ap);
        va_end(ap);
    }
    return 0;
}

int bgr_within(const BgrBound *b, int any, int lan, const char *const *origins, int n, const char *const *ipc, int nipc,
               char *why, size_t cap) {
    if (why && cap) why[0] = 0;
    if (any && !b->any) return refuse(why, cap, "net:* is not among its mod.json's required permissions");
    if (lan && !b->lan) return refuse(why, cap, "net.lan is not among its mod.json's required permissions");
    for (int i = 0; i < n && !b->any; i++)
        if (!has(b->origins, b->n, origins[i]))
            return refuse(why, cap, "net:%.200s is not among its mod.json's required permissions", origins[i]);
    for (int i = 0; i < nipc; i++)
        if (!has(b->ipc, b->nipc, ipc[i]))
            return refuse(why, cap, "the local endpoint %.200s is not in its mod.json's \"ipc\"", ipc[i]);
    return 1;
}
