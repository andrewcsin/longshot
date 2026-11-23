/* (longshot) The game's RomFS as the host's own code reads it: romfs.h says what and why. */
#include "romfs.h"
#include "romfs_index.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#endif

extern const char *hos_romfs_dir;        /* nn_fs.c: the romfs folder (set by hos_main.c) */
extern HosRomfsIndex *hos_romfs_index;   /* nn_fs.c: the .nup's index, when the game reads it (set by hos_main.c) */
/* one zstd frame (src, n) decoded into dst (cap bytes): the bytes it holds, or (size_t)-1 (zs.c: the host's libzstd) */
size_t hos_zs_frame(void *dst, size_t cap, const void *src, size_t n);

#define CAP 1024
#ifdef _WIN32
#define SEP '\\'
#else
#define SEP '/'
#endif

/* A zstd-stored file of the .nup, decoded: shared by every open of it, freed with its last close */
typedef struct Decoded {
    struct Decoded *next;
    uint64_t offset;   /* (its frame's, in the .nup: the key) */
    uint8_t *data;
    int opens;
} Decoded;

struct HosRomfsFile {
    RomfsFile os;       /* (a file of the folder) */
    HosRomfsEntry e;    /* (a file of the .nup: e.offset in it) */
    int in_nup;
    Decoded *decoded;   /* (a zstd-stored one, decoded at its open) */
    uint64_t size;
};

/* (the decoded files' list: taken at an open and a close of a zstd-stored file only, never by a read) */
static Decoded *decoded;
#ifdef _WIN32
static SRWLOCK decoded_lock = SRWLOCK_INIT;
#define LOCK() AcquireSRWLockExclusive(&decoded_lock)
#define UNLOCK() ReleaseSRWLockExclusive(&decoded_lock)
#else
static pthread_mutex_t decoded_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK() pthread_mutex_lock(&decoded_lock)
#define UNLOCK() pthread_mutex_unlock(&decoded_lock)
#endif

/* e's file decoded, or the copy another open made; NULL when it cannot be read or decoded. Decoded outside the lock:
   two first opens at once may both decode, and the first to finish is kept */
static Decoded *decode(const HosRomfsEntry *e) {
    LOCK();
    for (Decoded *d = decoded; d; d = d->next)
        if (d->offset == e->offset) { d->opens++; UNLOCK(); return d; }
    UNLOCK();
    uint8_t *frame = (uint8_t *)malloc(e->stored ? (size_t)e->stored : 1), *data = (uint8_t *)malloc((size_t)e->size + 1);
    const int ok = frame && data && hos_romfs_index_read_stored(hos_romfs_index, e, frame) &&
                   hos_zs_frame(data, (size_t)e->size, frame, (size_t)e->stored) == (size_t)e->size;
    free(frame);
    Decoded *mine = ok ? (Decoded *)malloc(sizeof *mine) : NULL;
    if (!mine) { free(data); return NULL; }
    *mine = (Decoded){NULL, e->offset, data, 1};
    LOCK();
    for (Decoded *d = decoded; d; d = d->next)
        if (d->offset == e->offset) { d->opens++; UNLOCK(); free(data); free(mine); return d; }
    mine->next = decoded, decoded = mine;
    UNLOCK();
    return mine;
}

static void release(Decoded *d) {
    LOCK();
    if (--d->opens) { UNLOCK(); return; }
    for (Decoded **p = &decoded; *p; p = &(*p)->next)
        if (*p == d) { *p = d->next; break; }
    UNLOCK();
    free(d->data);
    free(d);
}

int hos_romfs_ready(void) { return hos_romfs_index || hos_romfs_dir; }

/* the folder's path for rel: the folder, then each part of rel after the system's separator; 0 when too long */
static int folder_path(const char *rel, char *out, size_t cap) {
    if (!hos_romfs_dir) return 0;
    size_t n = (size_t)snprintf(out, cap, "%s", hos_romfs_dir);
    for (const char *p = rel; n < cap && *p;) {
        while (*p == '/' || *p == '\\') p++;
        const char *end = p;
        while (*end && *end != '/' && *end != '\\') end++;
        if (end > p) n += (size_t)snprintf(out + n, cap - n, "%c%.*s", SEP, (int)(end - p), p);
        p = end;
    }
    return n < cap;
}

/* ---- the folder: what its file system says */
#ifdef _WIN32
static int os_stat(const char *path, uint64_t *size) {
    wchar_t w[CAP + 8];
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!romfs_os_wide(path, w, CAP + 8) || !GetFileAttributesExW(w, GetFileExInfoStandard, &a)) return 0;
    if (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return 2;
    if (size) *size = (uint64_t)a.nFileSizeHigh << 32 | a.nFileSizeLow;
    return 1;
}
static int os_list(const char *dir, HosRomfsVisit fn, void *arg) {
    char pattern[CAP + 4];
    wchar_t w[CAP + 16];
    if ((size_t)snprintf(pattern, sizeof pattern, "%s\\*", dir) >= sizeof pattern || !romfs_os_wide(pattern, w, CAP + 16)) return -1;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(w, &fd);
    if (f == INVALID_HANDLE_VALUE) return -1;
    int n = 0;
    do {
        char name[CAP];
        if (!WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof name, NULL, NULL) || !strcmp(name, ".") || !strcmp(name, ".."))
            continue;
        fn(arg, name, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, (uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow);
        n++;
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    return n;
}
#else
static int os_stat(const char *path, uint64_t *size) {
    struct stat st;
    if (stat(path, &st)) return 0;
    if (S_ISDIR(st.st_mode)) return 2;
    if (!S_ISREG(st.st_mode)) return 0;
    if (size) *size = (uint64_t)st.st_size;
    return 1;
}
static int os_list(const char *dir, HosRomfsVisit fn, void *arg) {
    DIR *d = opendir(dir);
    if (!d) return -1;
    int n = 0;
    for (struct dirent *e; (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        struct stat st;
        if (fstatat(dirfd(d), e->d_name, &st, 0)) continue;
        fn(arg, e->d_name, S_ISDIR(st.st_mode), S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size);
        n++;
    }
    closedir(d);
    return n;
}
#endif

int hos_romfs_stat(const char *rel, uint64_t *size) {
    if (hos_romfs_index) {
        HosRomfsEntry e;
        const int kind = hos_romfs_index_find(hos_romfs_index, rel, &e);
        if (kind == 1 && size) *size = e.size;
        return kind;
    }
    char path[CAP];
    return folder_path(rel, path, sizeof path) ? os_stat(path, size) : 0;
}

/* ---- any case, in a folder: each part the folder's own entry of that name, its letters folded (ASCII) */
static int same_folded(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const int x = a[i] >= 'A' && a[i] <= 'Z' ? a[i] + 32 : a[i], y = b[i] >= 'A' && b[i] <= 'Z' ? b[i] + 32 : b[i];
        if (x != y || !a[i]) return 0;
    }
    return !a[n];
}
typedef struct { const char *part; size_t n; char found[CAP]; int exact; } CaseHunt;
static void hunt(void *arg, const char *name, int is_dir, uint64_t size) {
    (void)is_dir, (void)size;
    CaseHunt *h = (CaseHunt *)arg;
    if (h->exact || !same_folded(name, h->part, h->n)) return;
    snprintf(h->found, sizeof h->found, "%s", name);
    h->exact = strlen(name) == h->n && !memcmp(name, h->part, h->n);   /* (the very spelling wins over another case) */
}

int hos_romfs_case(const char *rel, char *out, size_t cap) {
    snprintf(out, cap, "%s", rel);
    if (hos_romfs_index) return hos_romfs_index_case(hos_romfs_index, rel, out, cap) || (snprintf(out, cap, "%s", rel), 0);
    char dir[CAP], spelled[CAP] = "";
    if (!folder_path("", dir, sizeof dir)) return 0;
    for (const char *p = rel; *p;) {
        while (*p == '/' || *p == '\\') p++;
        if (!*p) break;
        const char *end = p;
        while (*end && *end != '/' && *end != '\\') end++;
        CaseHunt h = {p, (size_t)(end - p), "", 0};
        if (os_list(dir, hunt, &h) < 0 || !h.found[0]) return 0;
        size_t dn = strlen(dir), sn = strlen(spelled);
        const size_t fn = strlen(h.found);
        if (dn + 1 + fn >= sizeof dir || sn + 1 + fn >= sizeof spelled) return 0;
        dir[dn++] = SEP;
        memcpy(dir + dn, h.found, fn + 1);
        if (sn) spelled[sn++] = '/';
        memcpy(spelled + sn, h.found, fn + 1);
        p = end;
    }
    if (os_stat(dir, NULL) != 1 || strlen(spelled) >= cap) return 0;
    snprintf(out, cap, "%s", spelled);
    return 1;
}

int hos_romfs_list(const char *rel, HosRomfsVisit fn, void *arg) {
    if (hos_romfs_index) return hos_romfs_index_list(hos_romfs_index, rel, fn, arg);
    char path[CAP];
    return folder_path(rel, path, sizeof path) ? os_list(path, fn, arg) : -1;
}

HosRomfsFile *hos_romfs_open(const char *rel) {
    HosRomfsFile f = {ROMFS_NO_FILE, {0, 0, 0, 0}, 0, NULL, 0};
    char path[CAP];
    if (hos_romfs_index) {
        if (hos_romfs_index_find(hos_romfs_index, rel, &f.e) != 1) return NULL;
        f.size = f.e.size, f.in_nup = 1;
        if (f.e.zstd && !(f.decoded = decode(&f.e))) return NULL;
    } else {
        if (!folder_path(rel, path, sizeof path) || os_stat(path, &f.size) != 1 || (f.os = romfs_os_open(path)) == ROMFS_NO_FILE)
            return NULL;
    }
    HosRomfsFile *out = (HosRomfsFile *)malloc(sizeof *out);
    if (out) *out = f;
    else if (f.os != ROMFS_NO_FILE) romfs_os_close(f.os);
    else if (f.decoded) release(f.decoded);
    return out;
}

uint64_t hos_romfs_file_size(const HosRomfsFile *f) { return f->size; }

int64_t hos_romfs_file_read(HosRomfsFile *f, uint64_t off, void *buf, uint64_t n) {
    if (off >= f->size) return 0;
    if (f->decoded) {
        if (n > f->size - off) n = f->size - off;
        memcpy(buf, f->decoded->data + off, (size_t)n);
        return (int64_t)n;
    }
    if (f->in_nup) return hos_romfs_index_read(hos_romfs_index, &f->e, off, buf, n);
    return romfs_os_read(f->os, off, buf, n > f->size - off ? f->size - off : n);
}

void hos_romfs_file_close(HosRomfsFile *f) {
    if (!f) return;
    if (f->os != ROMFS_NO_FILE) romfs_os_close(f->os);
    if (f->decoded) release(f->decoded);
    free(f);
}

uint8_t *hos_romfs_read(const char *rel, size_t *n, size_t limit) {
    HosRomfsFile *f = hos_romfs_open(rel);
    if (!f) return NULL;
    uint8_t *b = f->size <= limit ? (uint8_t *)malloc((size_t)f->size + 1) : NULL;
    if (b && hos_romfs_file_read(f, 0, b, f->size) != (int64_t)f->size) free(b), b = NULL;
    if (b) b[f->size] = 0, *n = (size_t)f->size;
    hos_romfs_file_close(f);
    return b;
}

int64_t hos_romfs_head(const char *rel, void *buf, size_t n, uint64_t *size) {
    HosRomfsFile *f = hos_romfs_open(rel);
    if (!f) return -1;
    if (size) *size = f->size;
    const int64_t got = n ? hos_romfs_file_read(f, 0, buf, n) : 0;
    hos_romfs_file_close(f);
    return got < 0 ? 0 : got;
}
