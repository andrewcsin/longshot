/* (longshot) The RomFS index's reader: romfs_index.h says what it is, rust/crates/game-files/src/romfs.rs has the
   format and writes it. */
#include "romfs_index.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef HANDLE RomfsFile;
#define ROMFS_NO_FILE INVALID_HANDLE_VALUE
#else
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
typedef int RomfsFile;
#define ROMFS_NO_FILE (-1)
#endif

#define HEADER 0x40
#define ENTRY 32
#define PATH_CAP 1024

struct HosRomfsIndex {
    uint8_t *raw;
    const uint8_t *table;
    const char *names;
    uint32_t count, names_n;
    char nup[PATH_CAP], dir[PATH_CAP];
    RomfsFile file;
};

static uint64_t rd64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | p[i];
    return v;
}
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* ---- files: opened read-only, read at an offset (no shared cursor: any thread may read) */
#ifdef _WIN32
static RomfsFile file_open(const char *path) {
    wchar_t w[PATH_CAP + 8];
    size_t at = 0;
    const size_t n = strlen(path);
    if (n >= 240 && path[1] == ':') wcscpy(w, L"\\\\?\\"), at = 4;   /* (a long path: its extended form, as nn_fs.c's) */
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w + at, PATH_CAP) <= 0) return ROMFS_NO_FILE;
    if (at) for (wchar_t *p = w + at; *p; p++) if (*p == L'/') *p = L'\\';
    return CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
}
static int64_t file_read(RomfsFile f, uint64_t off, void *buf, uint64_t n) {
    uint64_t done = 0;
    while (done < n) {
        OVERLAPPED ov = {0};
        const uint64_t o = off + done;
        ov.Offset = (DWORD)o, ov.OffsetHigh = (DWORD)(o >> 32);
        DWORD got = 0, want = (DWORD)(n - done > 0x40000000 ? 0x40000000 : n - done);
        if (!ReadFile(f, (uint8_t *)buf + done, want, &got, &ov)) return GetLastError() == ERROR_HANDLE_EOF ? (int64_t)done : -1;
        if (!got) break;
        done += got;
    }
    return (int64_t)done;
}
static int64_t file_size(RomfsFile f) {
    LARGE_INTEGER s;
    return GetFileSizeEx(f, &s) ? (int64_t)s.QuadPart : -1;
}
static void file_close(RomfsFile f) { CloseHandle(f); }
#else
static RomfsFile file_open(const char *path) { return open(path, O_RDONLY | O_CLOEXEC); }
static int64_t file_read(RomfsFile f, uint64_t off, void *buf, uint64_t n) {
    uint64_t done = 0;
    while (done < n) {
        const ssize_t got = pread(f, (uint8_t *)buf + done, (size_t)(n - done > 0x40000000 ? 0x40000000 : n - done), (off_t)(off + done));
        if (got < 0) return -1;
        if (!got) break;
        done += (uint64_t)got;
    }
    return (int64_t)done;
}
static int64_t file_size(RomfsFile f) {
    struct stat st;
    return fstat(f, &st) ? -1 : (int64_t)st.st_size;
}
static void file_close(RomfsFile f) { close(f); }
#endif

static int fail(char *why, size_t cap, const char *text, const char *path) {
    if (why && cap) snprintf(why, cap, text, path);
    return 0;
}

HosRomfsIndex *hos_romfs_index_open(const char *index_path, char *why, size_t cap) {
    HosRomfsIndex *ix = (HosRomfsIndex *)calloc(1, sizeof *ix);
    if (!ix) return NULL;
    ix->file = ROMFS_NO_FILE;
    RomfsFile f = file_open(index_path);
    const int64_t n = f == ROMFS_NO_FILE ? -1 : file_size(f);
    ix->raw = n >= HEADER && n < (1ll << 31) ? (uint8_t *)malloc((size_t)n) : NULL;
    const int whole = ix->raw && file_read(f, 0, ix->raw, (uint64_t)n) == n;
    if (f != ROMFS_NO_FILE) file_close(f);
    const uint8_t *r = ix->raw;
    if (!whole || memcmp(r, "LSRI", 4) || rd32(r + 4) != 1) {
        fail(why, cap, "romfs_index_bad: %s is not a game files index of this version: build the game again", index_path);
        goto bad;
    }
    ix->count = rd32(r + 8);
    const uint32_t path_n = rd32(r + 0x38);
    ix->names_n = rd32(r + 0x3c);
    const uint64_t table_at = (HEADER + (uint64_t)path_n + 7) / 8 * 8, names_at = table_at + (uint64_t)ix->count * ENTRY;
    if (path_n >= PATH_CAP || names_at + ix->names_n != (uint64_t)n) {
        fail(why, cap, "romfs_index_bad: %s is damaged: build the game again", index_path);
        goto bad;
    }
    memcpy(ix->nup, r + HEADER, path_n);
    ix->nup[path_n] = 0;
    ix->table = r + table_at;
    ix->names = (const char *)r + names_at;
    for (uint32_t k = 0; k < ix->count; k++) {
        const uint8_t *e = ix->table + (size_t)k * ENTRY;
        if ((uint64_t)rd32(e + 24) + (e[28] | e[29] << 8) > ix->names_n) {
            fail(why, cap, "romfs_index_bad: %s is damaged: build the game again", index_path);
            goto bad;
        }
    }
    snprintf(ix->dir, sizeof ix->dir, "%s", index_path);
    char *slash = strrchr(ix->dir, '/'), *back = strrchr(ix->dir, '\\');
    if (back > slash) slash = back;
    if (slash) *slash = 0; else snprintf(ix->dir, sizeof ix->dir, ".");
    /* (the .nup it was made from: its size and its TOC's SHA-256, which its header holds at +0x18) */
    ix->file = file_open(ix->nup);
    if (ix->file == ROMFS_NO_FILE) {
        fail(why, cap, "nup_moved: the game reads its files from your .nup %s, which is not there: build the game again from the .nup where it is now", ix->nup);
        goto bad;
    }
    uint8_t head[0x80];
    if (file_size(ix->file) != (int64_t)rd64(r + 0x10) || file_read(ix->file, 0, head, sizeof head) != (int64_t)sizeof head ||
        memcmp(head, "NUP\x01", 4) || memcmp(head + 0x18, r + 0x18, 32)) {
        fail(why, cap, "nup_moved: the game reads its files from your .nup %s, which is not the one it was built from: build the game again from your .nup", ix->nup);
        goto bad;
    }
    return ix;
bad:
    hos_romfs_index_close(ix);
    return NULL;
}

void hos_romfs_index_close(HosRomfsIndex *ix) {
    if (!ix) return;
    if (ix->file != ROMFS_NO_FILE) file_close(ix->file);
    free(ix->raw);
    free(ix);
}

const char *hos_romfs_index_nup(const HosRomfsIndex *ix) { return ix->nup; }
uint32_t hos_romfs_index_count(const HosRomfsIndex *ix) { return ix->count; }

/* rel as the index spells it: '/' between parts, no leading, trailing or doubled separator. Its length, or -1 */
static int normal(const char *rel, char *out) {
    size_t n = 0;
    for (const char *p = rel; *p; p++) {
        const char c = *p == '\\' ? '/' : *p;
        if (c == '/' && (n == 0 || out[n - 1] == '/')) continue;
        if (n + 1 >= PATH_CAP) return -1;
        out[n++] = c;
    }
    while (n && out[n - 1] == '/') n--;
    out[n] = 0;
    return (int)n;
}

static const char *name_of(const HosRomfsIndex *ix, uint32_t k, size_t *len) {
    const uint8_t *e = ix->table + (size_t)k * ENTRY;
    *len = (size_t)(e[28] | e[29] << 8);
    return ix->names + rd32(e + 24);
}

static int compare(const char *a, size_t an, const char *b, size_t bn) {
    const int c = memcmp(a, b, an < bn ? an : bn);
    return c ? c : (an > bn) - (an < bn);
}

/* the first entry whose name is not below key */
static uint32_t lower_bound(const HosRomfsIndex *ix, const char *key, size_t kn) {
    uint32_t lo = 0, hi = ix->count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        size_t n;
        const char *name = name_of(ix, mid, &n);
        if (compare(name, n, key, kn) < 0) lo = mid + 1; else hi = mid;
    }
    return lo;
}

static int starts(const HosRomfsIndex *ix, uint32_t k, const char *prefix, size_t pn) {
    size_t n;
    const char *name = k < ix->count ? name_of(ix, k, &n) : NULL;
    return name && n >= pn && !memcmp(name, prefix, pn);
}

int hos_romfs_index_find(const HosRomfsIndex *ix, const char *rel, HosRomfsEntry *out) {
    char key[PATH_CAP + 1];
    const int kn = normal(rel, key);
    if (kn < 0) return 0;
    if (kn == 0) return 2;
    const uint32_t k = lower_bound(ix, key, (size_t)kn);
    size_t n = 0;
    const char *name = k < ix->count ? name_of(ix, k, &n) : NULL;   /* (n set before it is read) */
    if (name && compare(name, n, key, (size_t)kn) == 0) {
        const uint8_t *e = ix->table + (size_t)k * ENTRY;
        if (out) out->offset = rd64(e), out->size = rd64(e + 8), out->unpacked = e[30] == 1;
        return 1;
    }
    key[kn] = '/';
    return starts(ix, lower_bound(ix, key, (size_t)kn + 1), key, (size_t)kn + 1) ? 2 : 0;
}

int64_t hos_romfs_index_read(const HosRomfsIndex *ix, const HosRomfsEntry *e, uint64_t off, void *buf, uint64_t n) {
    if (e->unpacked) return -1;
    if (off >= e->size) return 0;
    if (n > e->size - off) n = e->size - off;
    return file_read(ix->file, e->offset + off, buf, n);
}

int hos_romfs_index_unpacked_path(const HosRomfsIndex *ix, const char *rel, char *out, size_t cap) {
    char key[PATH_CAP + 1];
    if (normal(rel, key) < 0) return 0;
#ifdef _WIN32
    for (char *p = key; *p; p++) if (*p == '/') *p = '\\';
    const int w = snprintf(out, cap, "%s\\longshot_romfs_unpacked\\%s", ix->dir, key);
#else
    const int w = snprintf(out, cap, "%s/longshot_romfs_unpacked/%s", ix->dir, key);
#endif
    return w > 0 && (size_t)w < cap;
}

int hos_romfs_index_list(const HosRomfsIndex *ix, const char *rel, void (*fn)(void *arg, const char *name, int is_dir, uint64_t size),
                         void *arg) {
    char prefix[PATH_CAP + 1];
    int pn = normal(rel, prefix);
    if (pn < 0) return -1;
    if (pn) prefix[pn++] = '/';
    uint32_t k = lower_bound(ix, prefix, (size_t)pn);
    if (pn && !starts(ix, k, prefix, (size_t)pn)) return hos_romfs_index_find(ix, rel, NULL) == 2 ? 0 : -1;
    int count = 0;
    char last[PATH_CAP + 1] = "", name[PATH_CAP + 1];
    for (; starts(ix, k, prefix, (size_t)pn); k++) {
        size_t n;
        const char *full = name_of(ix, k, &n);
        const char *rest = full + pn;
        const size_t rn = n - (size_t)pn;
        const char *slash = (const char *)memchr(rest, '/', rn);
        const size_t len = slash ? (size_t)(slash - rest) : rn;
        if (len >= sizeof name) continue;
        memcpy(name, rest, len);
        name[len] = 0;
        if (slash) {   /* (a folder: its files are together, sorted; said once) */
            if (!strcmp(name, last)) continue;
            snprintf(last, sizeof last, "%s", name);
            fn(arg, name, 1, 0);
        } else {
            fn(arg, name, 0, rd64(ix->table + (size_t)k * ENTRY + 8));
        }
        count++;
    }
    return count;
}
