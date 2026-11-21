/* (longshot) The game's files against its resource size table, said in the log (#1499, #1761).
   The game sizes the buffer it loads a file into from the file's entry in System/Resource/ResourceSizeTable.*.rsizetable.zs
   (host/restbl.h): a file bigger than its entry is dropped, and an actor that needs it fails to be created, which aborts the
   game, as a file that is missing does. Nothing said which file. Now, when the game opens a content: file, its size (the
   size its zstd frame states, from the file's first 18 bytes; a file that is not .zs: its own size) is held to its entry in
   the table the game was served (the RomFS's own, the prompts' with the font's entry raised, or the mods' merged one:
   whatever the game opened), and a file bigger than its entry is named once. The first 20 files the game asks for that
   are not there, and that its table lists, are named too, and one line says when there are more: normal play asks for
   many files that are not there (textures and settings it looks for in turn), none of them listed .zs files on a good
   dump (nx2/nup.py size_table_check is the builder's check over every file). A file that is there but cannot be opened
   (held by another program, or not readable) is not called missing.
   The table is read once. A .zs file is checked from the game's own reads of its start (no read of ours): the bytes of
   its first 18 the game read are kept on its handle, and the frame's stated size is checked once they are held from the
   first byte on, whichever reads brought them. Files opened before the table, or whose headers are never read in full,
   are not checked. */
#include "hos.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define ZSTD_STATIC_LINKING_ONLY
#include "zstd.h"
#include "restbl.h"

uint8_t *hos_zs_decode(const uint8_t *z, size_t zn, size_t *n, size_t limit);   /* zs.c */

#define SIZES_DIR "System/Resource/ResourceSizeTable."
#define SIZES_END ".rsizetable.zs"
#define MOST_MISSING 20   /* (files not found that are named: a dump short of thousands would fill the log) */
#define MOST_BIGGER 64    /* (files bigger than their entries that are named, each once) */

static Restbl *table;
static volatile LONG table_state;   /* 0 not opened, 1 being read, 2 read, 3 could not be read */
static SRWLOCK said_lock = SRWLOCK_INIT;
static uint64_t said[MOST_BIGGER];   /* (the files named bigger than their entries, by their keys' hashes: each once) */
static int nsaid;
static uint64_t missing[MOST_MISSING];
static int nmissing, more_said;

static int ends_with(const char *s, const char *end) {
    const size_t n = strlen(s), k = strlen(end);
    return n >= k && !strcmp(s + n - k, end);
}

/* rel's path in the content: mount ("content:/a/b" -> "a/b"), or NULL for another mount */
static const char *content_rel(const char *guest) {
    if (strncmp(guest, "content:", 8)) return NULL;
    const char *rel = guest + 8;
    while (*rel == '/') rel++;
    return rel;
}

/* the served table, read once from the handle the game opened */
static void read_table(const char *rel, HANDLE h) {
    if (InterlockedCompareExchange(&table_state, 1, 0) != 0) return;   /* (opened twice, or a second table: the first) */
    size_t n = 0;
    LARGE_INTEGER size;
    uint8_t *z = NULL, *raw = NULL;
    if (GetFileSizeEx(h, &size) && size.QuadPart >= 0 && size.QuadPart < (1ll << 30)) {
        size_t zn = (size_t)size.QuadPart;
        z = (uint8_t *)malloc(zn + 1);
        OVERLAPPED ov = {0};
        DWORD got = 0;
        if (z && ReadFile(h, z, (DWORD)zn, &got, &ov) && got == zn)
            raw = hos_zs_decode(z, zn, &n, 64u << 20);
        free(z);
    }
    Restbl *t = raw ? restbl_parse(raw, n) : NULL;
    free(raw);
    table = t;
    if (!t) hos_log_at(HOS_LOG_WARN, "fs: %s cannot be read as a resource size table: the game's files are not held to it", rel);
    InterlockedExchange(&table_state, t ? 2 : 3);
}

/* 1 once the table is read (table then set: read_table publishes it before its state) */
static int table_read(void) { return __atomic_load_n(&table_state, __ATOMIC_ACQUIRE) == 2; }

/* the size the game reads of a file it opened (h): a .zs file's as its frame states (0: it states none, or it is not a
   frame: left to nup.py's damaged check and host/oot_damaged_files.c), any other its own */
static uint64_t stated_size(const char *rel, HANDLE h, const void *head, size_t head_len) {
    if (!ends_with(rel, ".zs")) {
        LARGE_INTEGER s;
        return GetFileSizeEx(h, &s) && s.QuadPart > 0 ? (uint64_t)s.QuadPart : 0;
    }
    const unsigned long long c = ZSTD_getFrameContentSize(head, head_len);
    return c == ZSTD_CONTENTSIZE_ERROR || c == ZSTD_CONTENTSIZE_UNKNOWN ? 0 : (uint64_t)c;
}

/* the game opened guest (read only) from host, handle h (OpenFile), or read the first head_len bytes of a .zs file (head; read_at) */
static void check_opened(const char *guest, HANDLE h, const void *head, size_t head_len) {
    const char *rel = content_rel(guest);
    if (!rel) return;
    if (!strncmp(rel, SIZES_DIR, sizeof SIZES_DIR - 1) && ends_with(rel, SIZES_END)) {
        read_table(rel, h);
        return;
    }
    if (!table_read() || ends_with(rel, ".mc")) return;   /* (.mc: another compression, whose size its start does not say) */
    char key[4096];
    uint32_t entry;
    if (strlen(rel) >= sizeof key) return;
    if (!restbl_get(table, restbl_key(rel, key, sizeof key), &entry)) return;   /* (not listed: the game sizes it itself) */
    const uint64_t size = stated_size(rel, h, head, head_len);
    if (size <= entry) return;
    uint64_t hash = 0xcbf29ce484222325ull;   /* (FNV-1a of the key) */
    for (const char *p = key; *p; p++) hash = (hash ^ (uint8_t)*p) * 0x100000001b3ull;
    int first = 1;
    AcquireSRWLockExclusive(&said_lock);
    for (int i = 0; i < nsaid && first; i++) first = said[i] != hash;
    if (first && nsaid < MOST_BIGGER) said[nsaid++] = hash;
    else first = 0;
    ReleaseSRWLockExclusive(&said_lock);
    if (first)
        hos_log_at(HOS_LOG_WARN, "fs: %s is %llu bytes, its size-table entry %u: the game drops it (a damaged or mismatched dump?)",
                   rel, (unsigned long long)size, entry);
}

void hos_fs_sizes_opened(const char *guest, const char *host, HANDLE h) {
    (void)host;
    const char *rel = content_rel(guest);
    if (rel && (!ends_with(rel, ".zs") ||
                (!strncmp(rel, SIZES_DIR, sizeof SIZES_DIR - 1) && ends_with(rel, SIZES_END))))
        check_opened(guest, h, NULL, 0);
}

#define HEAD_MOST 18   /* (a zstd frame header's most: magic, descriptor, window, dictionary id, size) */
static SRWLOCK head_lock = SRWLOCK_INIT;   /* (a handle's held bytes: two threads may read one file at once) */

/* the bytes from 0 held (mask: which of the first HEAD_MOST are) */
static size_t held_from_start(uint32_t mask) {
    size_t n = 0;
    while (n < HEAD_MOST && (mask & 1u << n)) n++;
    return n;
}

/* nn_fs.c read_at: the game read n bytes at off (bytes) of guest, a file it opened to read. held and mask are its
   handle's (zeroed at the open): the bytes of the file's first HEAD_MOST the game has read so far, and which they are.
   A .zs file's frame is checked when a read makes the bytes held from the first one on longer (a frame header is at
   least 6 bytes; a whole file shorter than HEAD_MOST holds all of its header): reads in any order and size, each byte
   counted once, and no read of ours */
void hos_fs_sizes_read(const char *guest, uint8_t held[HEAD_MOST], uint32_t *mask, int64_t off, const void *bytes, size_t n) {
    const char *rel = content_rel(guest);
    if (!rel || !ends_with(rel, ".zs") || off < 0 || off >= HEAD_MOST || !n) return;
    const size_t count = n < (size_t)(HEAD_MOST - off) ? n : (size_t)(HEAD_MOST - off);
    uint8_t head[HEAD_MOST];
    AcquireSRWLockExclusive(&head_lock);
    const size_t before = held_from_start(*mask);
    memcpy(held + off, bytes, count);
    *mask |= ((1u << count) - 1) << off;
    const size_t have = held_from_start(*mask);
    memcpy(head, held, have);
    ReleaseSRWLockExclusive(&head_lock);
    if (have > before && have >= 6) check_opened(guest, NULL, head, have);
}

/* nn_fs.c OpenFile: guest is not there (read only; not called for a file there that could not be opened) */
void hos_fs_sizes_missing(const char *guest) {
    const char *rel = content_rel(guest);
    char key[4096];
    uint32_t entry;
    if (!rel || strlen(rel) >= sizeof key || !table_read() || !ends_with(rel, ".zs") || !restbl_get(table, restbl_key(rel, key, sizeof key), &entry))
        return;
    uint64_t hash = 0xcbf29ce484222325ull;
    for (const char *p = key; *p; p++) hash = (hash ^ (uint8_t)*p) * 0x100000001b3ull;
    int first = 1, more = 0;
    AcquireSRWLockExclusive(&said_lock);
    for (int i = 0; i < nmissing && first; i++) first = missing[i] != hash;
    if (first && nmissing < MOST_MISSING) missing[nmissing++] = hash;
    else {   /* (named before, or past the first MOST_MISSING: the first of those says there are more, once) */
        if (first && !more_said) more = more_said = 1;
        first = 0;
    }
    ReleaseSRWLockExclusive(&said_lock);
    if (first)
        hos_log_at(HOS_LOG_WARN, "fs: %s not found, and the size table lists it: the game drops it (an incomplete dump?)", rel);
    else if (more)
        hos_log_at(HOS_LOG_WARN, "fs: more files the size table lists are not found: only the first %d are named", MOST_MISSING);
}
