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
#ifndef _WIN32
#include <sys/stat.h>
#endif

int hos_zs_write(const char *path, const uint8_t *data, size_t n);   /* zs.c */

/* ---- the cache's folder */
#define HASHES_HEAD "longshot hashes 1"
#define HASHES_KEEP 400000   /* (records kept that this start did not ask for: past this many, only this start's) */
#define READ_CHUNK (1u << 20)

static char modcache_dir[MAX_PATH];

void modcache_open(const char *dir) { snprintf(modcache_dir, sizeof modcache_dir, "%s", dir); }

int modcache_path(const char *name, char *path, size_t cap, int make) {
    if (!modcache_dir[0] || (size_t)snprintf(path, cap, "%s%s", modcache_dir, name) + 8 >= cap) return 0;
    if (make) CreateDirectoryA(modcache_dir, NULL);
    return 1;
}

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
#ifndef _WIN32
    /* (the exact path: host/posix's FindFirstFileA folds case, so a file whose name differs by case alone could give its
       stamp, and it reads the whole folder for one file) */
    char path[MAX_PATH];
    if ((size_t)snprintf(path, sizeof path, "%s", host) >= sizeof path) return 0;
    for (char *p = path; *p; p++) if (*p == '\\') *p = '/';
    struct stat st;
    if (stat(path, &st) || !S_ISREG(st.st_mode)) return 0;
    *size = (uint64_t)st.st_size;
    *mtime = ((uint64_t)st.st_mtim.tv_sec + 11644473600ull) * 10000000ull + (uint64_t)st.st_mtim.tv_nsec / 100;   /* (as Windows) */
    return 1;
#else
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
#endif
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

/* ---- made files: files/<key>-<name> and its record <file>.txt */
#define MADE_HEAD "longshot made file 1"
#define MADE_NAME 80
static char **used;
static int nused, cap_used;

static void mark_used(const char *file) {
    for (int i = 0; i < nused; i++)
        if (!strcmp(used[i], file)) return;
    if (nused == cap_used) {
        const int cap = cap_used ? cap_used * 2 : 32;
        char **grown = (char **)realloc(used, sizeof *grown * (size_t)cap);
        if (!grown) return;
        used = grown, cap_used = cap;
    }
    const size_t n = strlen(file) + 1;
    if ((used[nused] = (char *)malloc(n)) != NULL) memcpy(used[nused++], file, n);
}

/* files/<key>-<name> into path, the name cut to MADE_NAME bytes of letters, digits, '.', '-' and '_' (a RomFS name is
   anybody's text): 0 when it does not fit; file gets the part after files/ */
static int made_path(uint64_t key, const char *name, char *path, size_t cap, char *file, size_t file_cap) {
    char safe[MADE_NAME + 1];
    size_t k = 0;
    for (const char *p = name; *p && k < MADE_NAME; p++) {
        const char c = *p;
        safe[k++] = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_'
                        ? c : '_';
    }
    safe[k] = 0;
    if ((size_t)snprintf(file, file_cap, "%016llx-%s", (unsigned long long)key, safe) >= file_cap) return 0;
    return (size_t)snprintf(path, cap, "%sfiles/%s", modcache_dir, file) < cap - 16;   /* (room for ".txt.new") */
}

static int made_record_read(const char *record, uint64_t key, uint64_t *bytes, uint64_t *hash, char *note, size_t note_cap) {
    FILE *f = fopen(record, "rb");
    if (!f) return 0;
    char text[MODCACHE_NOTE + 256];
    const size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    unsigned long long k = 0, b = 0, h = 0;
    int at = 0;
    if (strncmp(text, MADE_HEAD "\n", sizeof MADE_HEAD) ||
        sscanf(text + sizeof MADE_HEAD, "key %llx\nbytes %llu\nhash %llx\n%n", &k, &b, &h, &at) != 3 || !at || k != key)
        return 0;
    *bytes = b, *hash = h;
    if (note && note_cap) {
        const char *line = text + sizeof MADE_HEAD + at;
        note[0] = 0;
        if (!strncmp(line, "note ", 5)) snprintf(note, note_cap, "%.*s", (int)strcspn(line + 5, "\r\n"), line + 5);
    }
    return 1;
}

int modcache_made(uint64_t key, const char *name, char *path, size_t cap, char *note, size_t note_cap) {
    char file[MADE_NAME + 24], record[MAX_PATH + 8];
    uint64_t bytes = 0, hash = 0, has = 0, size = 0;
    if (!modcache_dir[0] || !made_path(key, name, path, cap, file, sizeof file)) return 0;
    snprintf(record, sizeof record, "%s.txt", path);
    if (!made_record_read(record, key, &bytes, &hash, note, note_cap) || !modcache_hash_path(path, &has, &size) || has != hash ||
        size != bytes)
        return 0;
    mark_used(file);
    return 1;
}

int modcache_put(uint64_t key, const char *name, const uint8_t *data, size_t n, const char *note, char *path, size_t cap) {
    char file[MADE_NAME + 24], record[MAX_PATH + 8], tmp[MAX_PATH + 16], dir[MAX_PATH];
    if (!modcache_dir[0] || !made_path(key, name, path, cap, file, sizeof file)) return 0;
    CreateDirectoryA(modcache_dir, NULL);
    snprintf(dir, sizeof dir, "%sfiles", modcache_dir);
    CreateDirectoryA(dir, NULL);
    snprintf(record, sizeof record, "%s.txt", path);
    remove(record);   /* (no record that says another file is here while it is written) */
    const size_t len = strlen(name);
    int ok;
    if (len >= 3 && !_stricmp(name + len - 3, ".zs")) {
        ok = hos_zs_write(path, data, n);
    } else {
        snprintf(tmp, sizeof tmp, "%s.new", path);
        FILE *f = fopen(tmp, "wb");
        ok = f && fwrite(data, 1, n, f) == n;
        if (f && fclose(f)) ok = 0;
        ok = ok && MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING);
        if (!ok) remove(tmp);
    }
    uint64_t hash = 0, size = 0;
    if (!ok || !modcache_hash_path(path, &hash, &size)) return 0;
    snprintf(tmp, sizeof tmp, "%s.new", record);
    FILE *f = fopen(tmp, "wb");
    if (!f) return 0;
    fprintf(f, MADE_HEAD "\nkey %016llx\nbytes %llu\nhash %016llx\n", (unsigned long long)key, (unsigned long long)size,
            (unsigned long long)hash);
    if (note && note[0]) fprintf(f, "note %.*s\n", (int)strcspn(note, "\r\n") < MODCACHE_NOTE ? (int)strcspn(note, "\r\n") : MODCACHE_NOTE, note);
    const int failed = ferror(f);
    if (fclose(f) || failed || !MoveFileExA(tmp, record, MOVEFILE_REPLACE_EXISTING)) {
        remove(tmp);
        return 0;
    }
    mark_used(file);
    return 1;
}

typedef struct { char name[MAX_PATH]; uint64_t size, mtime; } Stale;
static int stale_older(const void *a, const void *b) {
    const Stale *x = (const Stale *)a, *y = (const Stale *)b;
    return x->mtime < y->mtime ? -1 : x->mtime > y->mtime;
}

void modcache_trim(uint64_t cap) {
    char pat[MAX_PATH + 8], path[MAX_PATH * 2];
    if (!modcache_dir[0]) return;
    snprintf(pat, sizeof pat, "%sfiles/*", modcache_dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    Stale *stale = NULL;
    size_t nstale = 0, cap_stale = 0;
    uint64_t total = 0;
    do {
        const char *nm = fd.cFileName;
        const size_t len = strlen(nm);
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || nm[0] == '.') continue;
        snprintf(path, sizeof path, "%sfiles/%s", modcache_dir, nm);
        if (len > 4 && !strcmp(nm + len - 4, ".new")) {   /* (half written: a start that stopped) */
            remove(path);
            continue;
        }
        const uint64_t size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        total += size;
        if (len > 4 && !strcmp(nm + len - 4, ".txt")) {   /* (a record: goes with its file; alone, now) */
            char file[MAX_PATH * 2];
            snprintf(file, sizeof file, "%.*s", (int)(strlen(path) - 4), path);   /* (the path less its ".txt") */
            if (GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES) remove(path), total -= size;
            continue;
        }
        int in_use = 0;
        for (int i = 0; i < nused && !in_use; i++) in_use = !strcmp(used[i], nm);
        if (in_use || len >= MAX_PATH) continue;
        if (nstale == cap_stale) {
            const size_t c = cap_stale ? cap_stale * 2 : 64;
            Stale *grown = (Stale *)realloc(stale, sizeof *grown * c);
            if (!grown) continue;
            stale = grown, cap_stale = c;
        }
        snprintf(stale[nstale].name, sizeof stale[nstale].name, "%s", nm);
        stale[nstale].size = size;
        stale[nstale].mtime = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        nstale++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (nstale) qsort(stale, nstale, sizeof *stale, stale_older);
    int removed = 0;
    for (size_t i = 0; i < nstale && total > cap; i++) {
        snprintf(path, sizeof path, "%sfiles/%s", modcache_dir, stale[i].name);
        if (remove(path)) continue;
        total -= stale[i].size, removed++;
        char record[MAX_PATH * 2 + 8];
        snprintf(record, sizeof record, "%s.txt", path);
        uint64_t rs = 0, rt = 0;
        if (modcache_stamp(record, &rs, &rt) && !remove(record)) total -= rs;
    }
    if (removed) hos_log("mods: modcache: %d made files no mod that is on uses now removed (the folder is kept under %llu MiB)", removed,
                         (unsigned long long)(cap >> 20));
    free(stale);
}
