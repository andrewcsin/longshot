/* (longshot) modcache/: modcache.h has what is kept there. The content hashes are what the size table (host/mods.c fit_sizes)
   and the archives several mods have (merge_archives) are cached by: the files' bytes, not their names or dates, so a mod
   that is copied again unchanged keeps what was made of it, and one edited in place does not. */
#include "hos.h"
#include "modcache.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

/* ---- the cache's folder */
#define HASHES_HEAD "longshot hashes 1"
#define HASHES_KEEP 400000   /* (records kept that this start did not ask for: past this many, only this start's) */
#define READ_CHUNK (1u << 20)

static char modcache_dir[MAX_PATH];

void modcache_open(const char *dir) { snprintf(modcache_dir, sizeof modcache_dir, "%s", dir); }

uint64_t modcache_mix(uint64_t h, const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data;
    for (; n >= 8; p += 8, n -= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        h = (h ^ w) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    for (; n; p++, n--) h = (h ^ *p) * 0x100000001b3ull;
    return h;
}

/* ---- the record of hashes: a table by path */
typedef struct { char *path; uint64_t size, mtime, hash; int asked; } Known;
static Known *known;
static size_t known_cap, known_n;
static int known_read, known_new;

static uint64_t path_hash(const char *s) { return modcache_mix(MODCACHE_HASH0, s, strlen(s)); }

static Known *known_slot(const char *path, int add) {
    if (add && (known_n + 1) * 2 > known_cap) {
        const size_t cap = known_cap ? known_cap * 2 : 1024;
        Known *grown = (Known *)calloc(cap, sizeof *grown);
        if (!grown) return NULL;
        for (size_t i = 0; i < known_cap; i++)
            if (known[i].path) {
                size_t j = path_hash(known[i].path) & (cap - 1);
                while (grown[j].path) j = (j + 1) & (cap - 1);
                grown[j] = known[i];
            }
        free(known);
        known = grown, known_cap = cap;
    }
    if (!known_cap) return NULL;
    size_t i = path_hash(path) & (known_cap - 1);
    while (known[i].path && strcmp(known[i].path, path)) i = (i + 1) & (known_cap - 1);
    if (!known[i].path) {
        if (!add) return NULL;
        const size_t n = strlen(path) + 1;
        if (!(known[i].path = (char *)malloc(n))) return NULL;
        memcpy(known[i].path, path, n);
        known_n++;
    }
    return &known[i];
}

/* hashes.txt: its first line HASHES_HEAD, then "<hash> <size> <mtime> <path>" a line. A line that is not of that shape is
   left out (the file is anybody's to change: it only ever saves a read) */
static void known_load(void) {
    if (known_read) return;
    known_read = 1;
    char path[MAX_PATH + 16];
    snprintf(path, sizeof path, "%shashes.txt", modcache_dir);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char line[MAX_PATH + 80];
    if (fgets(line, sizeof line, f) && !strncmp(line, HASHES_HEAD "\n", sizeof HASHES_HEAD)) {
        while (fgets(line, sizeof line, f)) {
            unsigned long long h, s, t;
            int at = 0;
            const size_t n = strlen(line);
            if (!n || line[n - 1] != '\n') break;   /* (cut short, or longer than a path can be) */
            line[n - 1] = 0;
            if (sscanf(line, "%16llx %llu %llu %n", &h, &s, &t, &at) != 3 || !at || !line[at] || !t) continue;
            Known *k = known_slot(line + at, 1);
            if (k) k->hash = h, k->size = s, k->mtime = t;
        }
    }
    fclose(f);
}

int modcache_stamp(const char *host, uint64_t *size, uint64_t *mtime) {
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(host, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    FindClose(h);
    /* (the file itself, not another its name matched as a pattern: host/posix matches names as fnmatch patterns) */
    const char *b = strrchr(host, '\\'), *f = strrchr(host, '/');
    const char *name = b > f ? b + 1 : f ? f + 1 : host;
    if (_stricmp(fd.cFileName, name) || (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    *size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    *mtime = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
    return 1;
}

/* the file read whole into the hash: 1 with it, *bytes what was read */
static int hash_file(const char *host, uint64_t *hash, uint64_t *bytes) {
    FILE *f = fopen(host, "rb");
    if (!f) return 0;
    uint8_t *buf = (uint8_t *)malloc(READ_CHUNK);
    uint64_t h = MODCACHE_HASH0, n = 0;
    size_t got = 0;
    while (buf && (got = fread(buf, 1, READ_CHUNK, f)) > 0) h = modcache_mix(h, buf, got), n += got;
    const int ok = buf && !ferror(f);
    free(buf);
    fclose(f);
    if (ok) *hash = modcache_mix64(h, n), *bytes = n;
    return ok;
}

int modcache_hash(const char *host_path, uint64_t size, uint64_t mtime, uint64_t *hash) {
    char host[MAX_PATH];   /* ('/' between its parts: a mod's path from a folder's walk has '\\', which only Windows opens) */
    if ((size_t)snprintf(host, sizeof host, "%s", host_path) >= sizeof host) return 0;
    for (char *p = host; *p; p++) if (*p == '\\') *p = '/';
    known_load();
    Known *k = mtime ? known_slot(host, 0) : NULL;
    if (k && k->size == size && k->mtime == mtime) {
        k->asked = 1;
        *hash = k->hash;
        return 1;
    }
    uint64_t bytes = 0;
    if (!hash_file(host, hash, &bytes)) return 0;
    if (mtime && bytes == size && (k = known_slot(host, 1)) != NULL) {   /* (unknown last write, or changed while read: not kept) */
        k->hash = *hash, k->size = size, k->mtime = mtime, k->asked = 1;
        known_new = 1;
    }
    return 1;
}

int modcache_hash_path(const char *host, uint64_t *hash, uint64_t *size) {
    uint64_t s = 0, t = 0;
    if (!modcache_stamp(host, &s, &t)) t = 0;   /* (not known: read whole) */
    if (!modcache_hash(host, s, t, hash)) return 0;
    if (size) *size = s;
    return 1;
}

void modcache_save(void) {
    if (!known_new || !modcache_dir[0]) return;
    char path[MAX_PATH + 16], tmp[MAX_PATH + 32];
    CreateDirectoryA(modcache_dir, NULL);
    snprintf(path, sizeof path, "%shashes.txt", modcache_dir);
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    fprintf(f, HASHES_HEAD "\n");
    const int all = known_n <= HASHES_KEEP;
    for (size_t i = 0; i < known_cap; i++) {
        const Known *k = &known[i];
        if (k->path && (all || k->asked) && !strpbrk(k->path, "\r\n"))
            fprintf(f, "%016llx %llu %llu %s\n", (unsigned long long)k->hash, (unsigned long long)k->size,
                    (unsigned long long)k->mtime, k->path);
    }
    const int failed = ferror(f);
    if (fclose(f) || failed || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) {
        remove(tmp);
        return;
    }
    known_new = 0;
}
