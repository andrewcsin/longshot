// What co-op says of this game's RomFS mods to the other players (docs/coop.md, "Mods"): a digest of their names and content hashes, never their files
// or their paths. host/mods.c finds the mods (hos_mods_list); this file hashes each one on a thread of its own, so that the game does not wait for it, and
// hands the digest to the co-op session (coop_set_mods), which says it in BUILD. Until it has, this game's mods are not known to the other players and
// nothing crosses (host/hos_main.c marks the digest pending before co-op starts).
//
// A mod's hash covers every file below its romfs folder, by path (lower case, '/') in order: the path, the size and a hash of the bytes. A folder that
// is a link is not followed (host/mods.c does not), a link to a file is read. A file that cannot be read counts as a file of a size no file has, so that a
// player whose mod is not whole is not taken for one whose mod is. Names and hashes are BLAKE2b (Monocypher, already in co-op's wire format).
//
// The idea of comparing each player's mods by a list of names and hashes is daurosk's ("Mods in co-op", oot-remake-multiplayer v0.11.2,
// lichii/hook/coop_mod_share.*); no code is taken from it: this digest is one number each game must have the same, not a list compared mod by mod.
#include "coop_net.h"   // (first: winsock2.h before windows.h)

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop.h"
#include "../third_party/monocypher/monocypher.h"

#include <windows.h>

void hos_log(const char *fmt, ...);
int hos_mods_list(int index, char *name, size_t name_cap, char *romfs_dir, size_t dir_cap);   // host/mods.c

enum { MAX_MODS = 255, MAX_DEPTH = 32, READ_BYTES = 256 * 1024 };

typedef struct {
    char *key;     // the path below the romfs folder, lower case, '/'
    char *path;    // the host path
} FileRec;
typedef struct {
    FileRec *v;
    size_t n, cap;
} FileList;

typedef struct {
    int n;
    char (*name)[256];        // the mods' names and the host paths of their romfs folders, n of each (the thread frees them when it is done)
    char (*dir)[MAX_PATH];
    CoopThread thread;
} Job;

static void list_free(FileList *l) {
    for (size_t i = 0; i < l->n; i++) free(l->v[i].key), free(l->v[i].path);
    free(l->v);
    memset(l, 0, sizeof *l);
}
static int list_add(FileList *l, const char *key, const char *path) {
    if (l->n == l->cap) {
        FileRec *v = (FileRec *)realloc(l->v, sizeof *v * (l->cap ? l->cap * 2 : 256));
        if (!v) return 0;
        l->v = v, l->cap = l->cap ? l->cap * 2 : 256;
    }
    l->v[l->n].key = _strdup(key), l->v[l->n].path = _strdup(path);
    if (!l->v[l->n].key || !l->v[l->n].path) return 0;
    l->n++;
    return 1;
}
static int rec_cmp(const void *a, const void *b) {
    const FileRec *x = (const FileRec *)a, *y = (const FileRec *)b;
    const int c = strcmp(x->key, y->key);
    return c ? c : strcmp(x->path, y->path);
}

// What a file manager leaves in a folder and no game asks for (Windows' Thumbs.db and desktop.ini, macOS's .DS_Store, files whose name starts with ._ and a __MACOSX
// folder): a mod made on one system would differ from the same mod on another by these alone, so they are left out of the digest.
static int junk(const char *name, int is_dir) {
    if (is_dir) return !_stricmp(name, "__macosx");
    return !_stricmp(name, "thumbs.db") || !_stricmp(name, "ehthumbs.db") || !_stricmp(name, "desktop.ini") || !_stricmp(name, ".ds_store") || (name[0] == '.' && name[1] == '_');
}

// The files below dir (as host/mods.c's index_romfs walks them: folders that are links are left out), key = rel + '/' + name in lower case.
static void walk(const char *dir, const char *rel, int depth, FileList *out) {
    if (depth > MAX_DEPTH) return;
    char pat[MAX_PATH];
    if (snprintf(pat, sizeof pat, "%s/*", dir) >= (int)sizeof pat) return;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        const int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (is_dir && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (junk(fd.cFileName, is_dir)) continue;
        char path[MAX_PATH], key[MAX_PATH];
        if (snprintf(path, sizeof path, "%s/%s", dir, fd.cFileName) >= (int)sizeof path) continue;   // (a path no file system gives)
        if (snprintf(key, sizeof key, "%s%s%s", rel, *rel ? "/" : "", fd.cFileName) >= (int)sizeof key) continue;
        for (char *q = key; *q; q++) *q = *q == '\\' ? '/' : (*q >= 'A' && *q <= 'Z') ? (char)(*q - 'A' + 'a') : *q;
        if (is_dir) walk(path, key, depth + 1, out);
        else if (!list_add(out, key, path)) break;
    } while (FindNextFileA(f, &fd));
    FindClose(f);
}

static void put64le(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

// The hash of one file's bytes, and how many there were; 0 when the file cannot be read.
static int hash_file(const char *path, uint8_t *buf, uint8_t out[16], uint64_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    crypto_blake2b_ctx ctx;
    crypto_blake2b_init(&ctx, 16);
    uint64_t total = 0;
    for (;;) {
        const size_t got = fread(buf, 1, READ_BYTES, f);
        if (got) crypto_blake2b_update(&ctx, buf, got), total += got;
        if (got < READ_BYTES) break;
    }
    const int ok = !ferror(f);
    fclose(f);
    crypto_blake2b_final(&ctx, out);
    *size = total;
    return ok;
}

// The hash of one mod: for each file, the path, the size and the hash of its bytes. Counts files and bytes; the number of files that could not be read.
static void hash_mod(const char *dir, uint8_t out[16], uint8_t *buf, uint64_t *files, uint64_t *bytes, unsigned *unreadable) {
    const DWORD at = GetFileAttributesA(dir);   // (as host/mods.c's index_romfs: a romfs folder that is a link is left out, or the walk would cover the link's whole target)
    if (at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_REPARSE_POINT)) return;
    FileList list = {0};
    walk(dir, "", 0, &list);
    if (list.n > 1) qsort(list.v, list.n, sizeof *list.v, rec_cmp);
    crypto_blake2b_ctx ctx;
    crypto_blake2b_init(&ctx, 16);
    for (size_t i = 0; i < list.n; i++) {
        uint8_t h[16], size[8];
        uint64_t n = 0;
        const int ok = hash_file(list.v[i].path, buf, h, &n);
        if (!ok) {
            n = UINT64_MAX, memset(h, 0, sizeof h);
            if (!(*unreadable)++) hos_log("mods: co-op digest: %s cannot be read; its mod counts as another than a whole one", list.v[i].path);
        }
        const size_t kl = strlen(list.v[i].key);
        uint8_t klen[2] = {(uint8_t)kl, (uint8_t)(kl >> 8)};
        crypto_blake2b_update(&ctx, klen, 2);
        crypto_blake2b_update(&ctx, (const uint8_t *)list.v[i].key, kl);
        put64le(size, n);
        crypto_blake2b_update(&ctx, size, 8);
        crypto_blake2b_update(&ctx, h, 16);
        *files += 1;
        if (ok) *bytes += n;
    }
    crypto_blake2b_final(&ctx, out);
    list_free(&list);
}

static void digest_run(void *arg) {
    Job *j = (Job *)arg;
    const uint64_t begin = coop_now_ms();
    uint8_t *buf = (uint8_t *)malloc(READ_BYTES);
    CoopModSum *sums = (CoopModSum *)calloc((size_t)j->n, sizeof *sums);
    if (!buf || !sums) {
        hos_log("mods: co-op digest: out of memory: this game's mods stay unknown to the other players");
        free(buf), free(sums), free(j->name), free(j->dir);
        j->name = NULL, j->dir = NULL;
        return;
    }
    uint64_t files = 0, bytes = 0;
    unsigned unreadable = 0;
    size_t n = 0;
    for (int i = 0; i < j->n; i++) {
        uint64_t before = files;
        hash_mod(j->dir[i], sums[n].hash, buf, &files, &bytes, &unreadable);
        if (files == before) continue;   // (a mod with no RomFS files loads nothing: it is not one of the mods)
        memcpy(sums[n].name, j->name[i], strlen(j->name[i]) + 1);   // (both 256 bytes, the name ended)
        n++;
    }
    CoopMods digest;
    coop_mods_finish(&digest, sums, n);
    coop_set_mods(&digest);
    free(j->name), free(j->dir);
    j->name = NULL, j->dir = NULL;
    const uint64_t ms = coop_now_ms() - begin;
    hos_log("mods: co-op digest: %zu mods, %llu files, %llu bytes hashed in %llu.%03llu s, whole %016llx", n, (unsigned long long)files, (unsigned long long)bytes,
            (unsigned long long)(ms / 1000), (unsigned long long)(ms % 1000), (unsigned long long)digest.whole);
    free(buf);
    free(sums);
}

// host/hos_main.c, once host/mods.c has found the mods: no mods is a digest at once; else a thread hashes them (the thread's own handle stays in the job,
// which is never freed: this runs once).
void hos_coop_mods_start(void) {
    char name[256], dir[MAX_PATH];
    int n = 0;
    while (n < MAX_MODS && hos_mods_list(n, name, sizeof name, dir, sizeof dir)) n++;
    if (!n) {
        CoopMods none;
        coop_mods_empty(&none);
        coop_set_mods(&none);
        hos_log("mods: co-op digest: 0 mods, whole %016llx", (unsigned long long)none.whole);
        return;
    }
    Job *j = (Job *)calloc(1, sizeof *j);
    if (j) j->name = (char (*)[256])calloc((size_t)n, sizeof *j->name), j->dir = (char (*)[MAX_PATH])calloc((size_t)n, sizeof *j->dir);
    if (!j || !j->name || !j->dir) {
        hos_log("mods: co-op digest: out of memory: this game's mods stay unknown to the other players");
        if (j) free(j->name), free(j->dir), free(j);
        return;
    }
    for (; j->n < n && hos_mods_list(j->n, name, sizeof name, dir, sizeof dir); j->n++) {
        memcpy(j->name[j->n], name, strlen(name) + 1);   // (hos_mods_list ends what it copies, in buffers of these sizes)
        memcpy(j->dir[j->n], dir, strlen(dir) + 1);
        for (char *q = j->dir[j->n]; *q; q++)   // (the loader's paths have '\\'; both systems take '/', which fopen needs on Linux)
            if (*q == '\\') *q = '/';
    }
    if (!coop_thread_start(&j->thread, digest_run, j)) {
        hos_log("mods: co-op digest: no thread to hash on: hashing before the game goes on");
        digest_run(j);
    }
}
