/* The module longshot/files (modapi/schema/files.toml): a mod's own files, read-only, with no permission. The JSON modules
   of host/modapi/runtime.c (`import t from "./t.json" with { type: "json" }`) read through the same rules.
   assets/modding/docs/data-files.md is the guide.

   The paths. Relative to the mod's folder (its unpacked folder for a package: host/mod_archive.c unpacks it whole before
   the mod starts, so a package's files are read as its modules are), '/' between folders, UTF-8, 1 to 511 bytes: no empty,
   "." or ".." part, no '\\', no ':' (a drive letter, a stream), no leading '/', and no name loader.c's modrt_part_ok
   refuses (a device, a control character, a name ending with '.' or a space), on every OS. Never through a link: every folder on the way and the file itself are looked at
   without following one (an openat walk with O_NOFOLLOW, or the reparse point attribute on Windows). A name's case is
   the disk's: on Windows each part is compared with the name the folder holds, so a path that works there works on Linux.
   Not read, and not listed: a part that starts with '.' (.git, .env: an author's, which longshot-mod pack never ships)
   or is node_modules (the author's tools, never shipped either). Everything else of the folder is the mod's own.

   The reads. text, bytes and json are the mod's script's (the game's main thread at the acquire phase): the call checks
   the path, looks at the file (a stat: a missing file or one over MODRT_FILES_MAX settles its Promise refused at once),
   reserves its size against the mod's MODRT_FILES_PENDING and queues it; the reader thread ("lsmod-files", made at the
   first read) reads it, checks it (UTF-8, or JSON) and settles the Promise, which the script sees at the next acquire
   phase. textSync and bytesSync are a worker's and the content module's, which run off the game's thread: read at the
   call. list, exists and size look at the folder at the call, in every context. Nothing is kept: each read is the file
   as it is on disk now, so in dev mode a changed file is read fresh (and a change in a script mod's folder reloads it,
   host/modapi/watch.c, JSON modules included).

   With no call, nothing here runs: no thread, no table (gate 5). */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "modrt_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>   /* (Windows' own, or host/posix's on Linux: SRWLOCK, CONDITION_VARIABLE, CreateThread) */
#ifndef _WIN32
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#endif

#define PATH_MAX_BYTES 511     /* a path's bytes, at most */
#define QUEUE 256              /* reads waiting, every mod's together */
#define OWNERS 64              /* mods with reads waiting at once */
#define LIST_DEPTH 12          /* folders list() walks into, at most */

#ifdef _MSC_VER
#define THREAD_LOCAL __declspec(thread)
#else
#define THREAD_LOCAL _Thread_local
#endif

static int say(char *why, size_t cap, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(why, cap, fmt, a);
    va_end(a);
    return 0;
}

/* ---- the paths ---- */

static int hidden(const char *p, size_t n) {
    static const char nm[] = "node_modules";
    if (n && p[0] == '.') return 1;
    if (n != sizeof nm - 1) return 0;
    for (size_t i = 0; i < n; i++)
        if ((p[i] >= 'A' && p[i] <= 'Z' ? p[i] + 32 : p[i]) != nm[i]) return 0;
    return 1;
}

int modrt_files_path(const char *path, size_t len, int folder, char *out, size_t cap, char *why, size_t why_cap) {
    if (!path) path = "";
    if ((!len && !folder) || len > PATH_MAX_BYTES || len >= cap)
        return say(why, why_cap, "a path is a file of the mod's folder, 1 to %d bytes, '/' between folders: \"data/table.json\"",
                   PATH_MAX_BYTES);
    if (memchr(path, 0, len) || !modrt_utf8(path, len)) return say(why, why_cap, "the path is not UTF-8 text");
    memcpy(out, path, len);
    out[len] = 0;
    if (!len) return 1;   /* (a folder: the mod's own) */
    if (out[0] == '/' || strchr(out, '\\') || strchr(out, ':'))
        return say(why, why_cap, "\"%s\" is not relative to the mod's folder with '/' between folders (no leading '/', "
                   "'\\', drive or ':')", out);
    for (size_t i = 0; i < len; i++)   /* (what no system holds in a name: loader.c's part_ok refuses them too) */
        if ((unsigned char)out[i] < 0x20 || out[i] == 0x7f || strchr("<>\"|?*", out[i]))
            return say(why, why_cap, "\"%s\" has a character no file name of a mod's may have (a control character or "
                       "< > \" | ? *)", out);
    for (const char *p = out; *p;) {
        const char *e = strchr(p, '/');
        const size_t n = e ? (size_t)(e - p) : strlen(p);
        if (!n || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.'))
            return say(why, why_cap, "\"%s\" has an empty, \".\" or \"..\" part: name a file inside the mod's folder", out);
        if (hidden(p, n))
            return say(why, why_cap, "\"%s\": a name that starts with '.' and node_modules are never read (the author's, "
                       "which a package never holds)", out);
        if (!modrt_part_ok(p, n))
            return say(why, why_cap, "\"%s\" has a part no file of a mod's may have on every system (a Windows device such "
                       "as CON or COM1, or a name that ends with '.' or a space)", out);
        p += n + (e ? 1 : 0);
    }
    return 1;
}

/* ---- the disk: a file looked at, never through a link, its case the disk's ---- */

#ifdef _WIN32
static wchar_t *wide(const char *s) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? (wchar_t *)malloc(sizeof *w * (size_t)n) : NULL;
    if (w && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n)) {
        free(w);
        return NULL;
    }
    return w;
}
/* root and rel joined with '\\' (rel's '/' made '\\'), wide; *base: where rel starts in it */
static wchar_t *joined(const char *root, const char *rel, size_t *base) {
    const size_t rl = strlen(root), fl = strlen(rel);
    char *full = (char *)malloc(rl + fl + 2);
    if (!full) return NULL;
    memcpy(full, root, rl);
    size_t at = rl;
    if (at && full[at - 1] != '\\' && full[at - 1] != '/') full[at++] = '\\';
    const size_t b = at;
    for (const char *p = rel; *p; p++) full[at++] = *p == '/' ? '\\' : *p;
    full[at] = 0;
    wchar_t *w = wide(full);
    *base = w ? (size_t)MultiByteToWideChar(CP_UTF8, 0, full, (int)b, NULL, 0) : 0;
    free(full);
    return w;
}
/* The part of w that ends at end (w[end] is '\\' or the end): 1 when the folder holds it under that very name, not a
   link; *attr its attributes, *size its size */
static int part_here(wchar_t *w, size_t start, size_t end, DWORD *attr, uint64_t *size) {
    const wchar_t keep = w[end];
    w[end] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(w, &fd);
    int ok = h != INVALID_HANDLE_VALUE;
    if (ok) {
        FindClose(h);
        ok = !wcscmp(fd.cFileName, w + start) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
        *attr = fd.dwFileAttributes;
        *size = (uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow;
    }
    w[end] = keep;
    return ok;
}
#endif

/* rel (modrt_files_path's, not "") in root: 1 a file (its size in *size), 2 a folder, 0 neither (why says what) */
static int look(const char *root, const char *rel, uint64_t *size, char *why, size_t why_cap) {
#ifdef _WIN32
    size_t base = 0;
    wchar_t *w = joined(root, rel, &base);
    if (!w) return say(why, why_cap, "%s: the path cannot be made", rel);
    int r = 1;
    for (size_t i = base, start = base;; i++) {
        if (w[i] && w[i] != L'\\') continue;
        DWORD attr = 0;
        uint64_t sz = 0;
        if (!part_here(w, start, i, &attr, &sz)) {
            r = say(why, why_cap, "%s: no such file in the mod's folder (names are matched with their case, and never "
                    "through a link)", rel);
            break;
        }
        const int dir = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (!w[i]) {
            r = dir ? 2 : 1;
            *size = sz;
            break;
        }
        if (!dir) {
            r = say(why, why_cap, "%s: no such file in the mod's folder", rel);
            break;
        }
        start = i + 1;
    }
    free(w);
    return r;
#else
    int dir = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) return say(why, why_cap, "the mod's folder cannot be opened (%s)", strerror(errno));
    char *path = strdup(rel);
    int r = path ? 1 : say(why, why_cap, "out of memory");
    for (char *p = path; r;) {
        char *slash = strchr(p, '/');
        if (slash) *slash = 0;
        struct stat st;
        if (fstatat(dir, p, &st, AT_SYMLINK_NOFOLLOW)) {
            r = say(why, why_cap, "%s: no such file in the mod's folder", rel);
            break;
        }
        if (S_ISLNK(st.st_mode)) {
            r = say(why, why_cap, "%s: a link (a mod's files are read from its own folder only)", rel);
            break;
        }
        if (!slash) {
            r = S_ISREG(st.st_mode) ? 1 : S_ISDIR(st.st_mode) ? 2 : say(why, why_cap, "%s: not a file", rel);
            *size = (uint64_t)st.st_size;
            break;
        }
        if (!S_ISDIR(st.st_mode)) {
            r = say(why, why_cap, "%s: no such file in the mod's folder", rel);
            break;
        }
        const int next = openat(dir, p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0) {
            r = say(why, why_cap, "%s: no such file in the mod's folder", rel);
            break;
        }
        close(dir);
        dir = next;
        p = slash + 1;
    }
    close(dir);
    free(path);
    return r;
#endif
}

char *modrt_files_load(const char *root, const char *rel, size_t max, size_t *len, int *status, char *why, size_t why_cap) {
    uint64_t size = 0;
    const int r = look(root, rel, &size, why, why_cap);
    if (r != 1) {
        if (r == 2) say(why, why_cap, "%s is a folder, not a file", rel);
        *status = LSAPI_E_NOT_FOUND;
        return NULL;
    }
    if (size > max) {
        say(why, why_cap, "%s is %llu bytes, more than the %zu a read of a mod's file takes", rel, (unsigned long long)size, max);
        *status = LSAPI_E_LIMIT;
        return NULL;
    }
    char *data = modrt_read_file(root, rel, max, len, why, why_cap);   /* (its own walk again: changed since, it says so) */
    if (!data) *status = strstr(why, "larger than") ? LSAPI_E_LIMIT : strstr(why, "out of memory") ? LSAPI_E_HOST
                                                                                                     : LSAPI_E_NOT_FOUND;
    return data;
}

int modrt_files_json(const char *text, size_t len, size_t *at, size_t *n, char *why, size_t why_cap) {
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        return say(why, why_cap, "it starts with a byte order mark, which JSON does not have: save it as UTF-8 without one");
    size_t i = 0, e = len;
    while (i < len && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r')) i++;
    while (e > i && (text[e - 1] == ' ' || text[e - 1] == '\t' || text[e - 1] == '\n' || text[e - 1] == '\r')) e--;
    if (i == e) return say(why, why_cap, "it is empty: a JSON file holds one value");
    const size_t k = lsapi_json_scan(text + i, e - i, MODRT_FILES_DEPTH);
    if (!k || k != e - i)
        return say(why, why_cap, "it is not JSON (RFC 8259: one value; no comments, trailing commas, single quotes or lone "
                   "surrogates; at most %d arrays and objects deep)%s", MODRT_FILES_DEPTH,
                   k ? ": something follows the value" : "");
    *at = i, *n = k;
    return 1;
}

/* ---- the reader thread ---- */

enum { JOB_TEXT, JOB_BYTES, JOB_JSON };

typedef struct {
    int kind;
    char *root, *rel;
    char owner[136];      /* the mod's id: its reserved bytes */
    size_t reserved;
    lsapi_promise promise;
} Job;

static SRWLOCK lock = SRWLOCK_INIT;
static CONDITION_VARIABLE work = CONDITION_VARIABLE_INIT;
static Job queue[QUEUE];
static int qhead, qcount, thread_made, running;
static struct { char id[136]; size_t bytes; } owners[OWNERS];   /* (under the lock) the bytes each mod's reads reserve */

static const char *const names[] = {"text()", "bytes()", "json()"};

/* (under the lock) the reservation of a mod: n more bytes, 1; or 0 when they pass the cap or no entry is free */
static int reserve(const char *id, size_t n) {
    int at = -1;
    for (int i = 0; i < OWNERS; i++) {
        if (!strcmp(owners[i].id, id)) {
            at = i;
            break;
        }
        if (at < 0 && !owners[i].id[0]) at = i;
    }
    if (at < 0) return 0;
    if (owners[at].bytes + n > MODRT_FILES_PENDING) return 0;
    if (!owners[at].id[0]) snprintf(owners[at].id, sizeof owners[at].id, "%s", id);
    owners[at].bytes += n;
    return 1;
}
static void unreserve(const char *id, size_t n) {
    for (int i = 0; i < OWNERS; i++)
        if (!strcmp(owners[i].id, id)) {
            owners[i].bytes = owners[i].bytes > n ? owners[i].bytes - n : 0;
            if (!owners[i].bytes) owners[i].id[0] = 0;
            return;
        }
}

static void refuse(lsapi_promise p, int status, int kind, const char *why) {
    char msg[600];
    snprintf(msg, sizeof msg, "longshot/files %s: %s", names[kind], why);
    lsapi_host_settle(p, status, NULL, msg);
}

static void run(const Job *j) {
    char why[400] = "";
    size_t len = 0;
    int status = LSAPI_E_HOST;
    char *data = modrt_files_load(j->root, j->rel, MODRT_FILES_MAX, &len, &status, why, sizeof why);
    if (!data) {
        refuse(j->promise, status, j->kind, why);
        return;
    }
    lsapi_value v;
    if (j->kind == JOB_BYTES) {
        v.kind = LSAPI_V_BYTES;
        v.as.bytes = (lsapi_bytes){(const uint8_t *)data, len};
        lsapi_host_settle(j->promise, LSAPI_OK, &v, NULL);
    } else if (!modrt_utf8(data, len)) {
        snprintf(why, sizeof why, "%s is not UTF-8 text", j->rel);
        refuse(j->promise, LSAPI_E_ARGUMENT, j->kind, why);
    } else if (j->kind == JOB_TEXT) {
        v.kind = LSAPI_V_STRING;
        v.as.s = (lsapi_str){data, len};
        lsapi_host_settle(j->promise, LSAPI_OK, &v, NULL);
    } else {
        size_t at = 0, n = 0;
        char jwhy[300];
        if (!modrt_files_json(data, len, &at, &n, jwhy, sizeof jwhy)) {
            snprintf(why, sizeof why, "%s: %s", j->rel, jwhy);
            refuse(j->promise, LSAPI_E_ARGUMENT, j->kind, why);
        } else {
            v.kind = LSAPI_V_JSON;
            v.as.s = (lsapi_str){data + at, n};
            lsapi_host_settle(j->promise, LSAPI_OK, &v, NULL);
        }
    }
    free(data);
}

static DWORD WINAPI reader_main(LPVOID arg) {
    (void)arg;
    for (;;) {
        AcquireSRWLockExclusive(&lock);
        while (!qcount) SleepConditionVariableSRW(&work, &lock, INFINITE, 0);
        Job j = queue[qhead];
        qhead = (qhead + 1) % QUEUE, qcount--;
        running = 1;
        ReleaseSRWLockExclusive(&lock);
        run(&j);
        free(j.root), free(j.rel);
        AcquireSRWLockExclusive(&lock);
        unreserve(j.owner, j.reserved);
        running = 0;
        ReleaseSRWLockExclusive(&lock);
    }
    return 0;
}

int modrt_files_idle(void) {
    AcquireSRWLockExclusive(&lock);
    const int idle = !qcount && !running;
    ReleaseSRWLockExclusive(&lock);
    return idle;
}

/* A read of the mod's script: checked and queued, or refused now (LSAPI_OK with its Promise settled refused: the file is
   missing or too large), or a status with ctx's message */
static lsapi_status enqueue(lsapi_ctx *ctx, int kind, lsapi_str path, lsapi_promise promise) {
    ModRt *m = ctx->mod;
    char rel[PATH_MAX_BYTES + 1], why[400];
    if (!modrt_files_path(path.ptr, path.len, 0, rel, sizeof rel, why, sizeof why)) {
        modrt_message(ctx, "%s", why);
        return LSAPI_E_ARGUMENT;
    }
    if (!m->root) {
        modrt_message(ctx, "the mod has no folder");
        return LSAPI_E_CONTEXT;
    }
    uint64_t size = 0;
    const int r = look(m->root, rel, &size, why, sizeof why);
    if (r != 1 || size > MODRT_FILES_MAX) {   /* (the file's own facts: the Promise refused, at the next frame) */
        if (r == 2) snprintf(why, sizeof why, "%s is a folder, not a file", rel);
        else if (r == 1) snprintf(why, sizeof why, "%s is %llu bytes, more than the %zu a read of a mod's file takes", rel,
                                  (unsigned long long)size, MODRT_FILES_MAX);
        refuse(promise, r == 1 ? LSAPI_E_LIMIT : LSAPI_E_NOT_FOUND, kind, why);
        return LSAPI_OK;
    }
    Job j;
    memset(&j, 0, sizeof j);
    j.kind = kind, j.promise = promise, j.reserved = (size_t)size;
    snprintf(j.owner, sizeof j.owner, "%s", m->id ? m->id : "");
    if (!(j.root = strdup(m->root)) || !(j.rel = strdup(rel))) {
        free(j.root), free(j.rel);
        modrt_message(ctx, "out of memory");
        return LSAPI_E_HOST;
    }
    lsapi_status st = LSAPI_OK;
    AcquireSRWLockExclusive(&lock);
    if (qcount >= QUEUE) {
        modrt_message(ctx, "%d reads of mods' files wait already, every mod's together: await some first", QUEUE);
        st = LSAPI_E_LIMIT;
    } else if (!reserve(j.owner, j.reserved)) {
        modrt_message(ctx, "the mod's reads waiting would pass %zu MB with %s's %zu bytes: await some first",
                      MODRT_FILES_PENDING >> 20, rel, j.reserved);
        st = LSAPI_E_LIMIT;
    } else if (!thread_made) {
        HANDLE t = CreateThread(NULL, (SIZE_T)1 << 20, reader_main, NULL, 0, NULL);
        if (t) CloseHandle(t), thread_made = 1;
        else modrt_message(ctx, "the reader thread could not be started"), st = LSAPI_E_HOST;
        if (st != LSAPI_OK) unreserve(j.owner, j.reserved);
    }
    if (st == LSAPI_OK) {
        queue[(qhead + qcount) % QUEUE] = j;
        qcount++;
        WakeConditionVariable(&work);
    }
    ReleaseSRWLockExclusive(&lock);
    if (st != LSAPI_OK) free(j.root), free(j.rel);
    return st;
}

lsapi_status lsapi_impl_files_text(lsapi_ctx *ctx, lsapi_str path, lsapi_promise promise) {
    return enqueue(ctx, JOB_TEXT, path, promise);
}
lsapi_status lsapi_impl_files_bytes(lsapi_ctx *ctx, lsapi_str path, lsapi_promise promise) {
    return enqueue(ctx, JOB_BYTES, path, promise);
}
lsapi_status lsapi_impl_files_json(lsapi_ctx *ctx, lsapi_str path, lsapi_promise promise) {
    return enqueue(ctx, JOB_JSON, path, promise);
}

/* ---- at the call: the sync reads (a worker's thread, the content stage's), list, exists, size ---- */

static THREAD_LOCAL char *held;              /* (the thread's last result, valid until its next call) */
static THREAD_LOCAL lsapi_str *held_list;

static char *read_now(lsapi_ctx *ctx, lsapi_str path, size_t *len, lsapi_status *st) {
    char rel[PATH_MAX_BYTES + 1], why[400];
    free(held), held = NULL;
    if (!modrt_files_path(path.ptr, path.len, 0, rel, sizeof rel, why, sizeof why)) {
        modrt_message(ctx, "%s", why);
        *st = LSAPI_E_ARGUMENT;
        return NULL;
    }
    int status = LSAPI_E_HOST;
    char *data = ctx->mod->root ? modrt_files_load(ctx->mod->root, rel, MODRT_FILES_MAX, len, &status, why, sizeof why) : NULL;
    if (!data) {
        modrt_message(ctx, "%s", ctx->mod->root ? why : "the mod has no folder");
        *st = (lsapi_status)status;
        return NULL;
    }
    held = data;
    *st = LSAPI_OK;
    return data;
}

lsapi_status lsapi_impl_files_text_sync(lsapi_ctx *ctx, lsapi_str path, lsapi_str *out) {
    size_t len = 0;
    lsapi_status st;
    char *data = read_now(ctx, path, &len, &st);
    if (!data) return st;
    if (!modrt_utf8(data, len)) {
        modrt_message(ctx, "%.*s is not UTF-8 text", (int)(path.len > 200 ? 200 : path.len), path.ptr);
        return LSAPI_E_ARGUMENT;
    }
    *out = (lsapi_str){data, len};
    return LSAPI_OK;
}

lsapi_status lsapi_impl_files_bytes_sync(lsapi_ctx *ctx, lsapi_str path, lsapi_bytes *out) {
    size_t len = 0;
    lsapi_status st;
    char *data = read_now(ctx, path, &len, &st);
    if (!data) return st;
    *out = (lsapi_bytes){(const uint8_t *)data, len};
    return LSAPI_OK;
}

lsapi_status lsapi_impl_files_exists(lsapi_ctx *ctx, lsapi_str path, bool *out) {
    char rel[PATH_MAX_BYTES + 1], why[400];
    uint64_t size = 0;
    if (!modrt_files_path(path.ptr, path.len, 0, rel, sizeof rel, why, sizeof why)) {
        modrt_message(ctx, "%s", why);
        return LSAPI_E_ARGUMENT;
    }
    *out = ctx->mod->root && look(ctx->mod->root, rel, &size, why, sizeof why) == 1;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_files_size(lsapi_ctx *ctx, lsapi_str path, bool *present, int64_t *out) {
    char rel[PATH_MAX_BYTES + 1], why[400];
    uint64_t size = 0;
    if (!modrt_files_path(path.ptr, path.len, 0, rel, sizeof rel, why, sizeof why)) {
        modrt_message(ctx, "%s", why);
        return LSAPI_E_ARGUMENT;
    }
    *present = ctx->mod->root && look(ctx->mod->root, rel, &size, why, sizeof why) == 1;
    *out = *present ? (int64_t)size : 0;
    return LSAPI_OK;
}

/* ---- list ---- */

typedef struct {
    char **v;
    int n, cap, over;
} Names;

static int add_name(Names *l, const char *rel, const char *name) {
    if (l->n >= MODRT_FILES_LIST) return l->over = 1, 0;
    if (l->n == l->cap) {
        const int cap = l->cap ? l->cap * 2 : 64;
        char **g = (char **)realloc(l->v, sizeof *g * (size_t)cap);
        if (!g) return 0;
        l->v = g, l->cap = cap;
    }
    const size_t a = strlen(rel), b = strlen(name);
    char *s = (char *)malloc(a + b + 2);
    if (!s) return 0;
    memcpy(s, rel, a);
    if (a) s[a] = '/';
    memcpy(s + a + (a ? 1 : 0), name, b + 1);
    l->v[l->n++] = s;
    return 1;
}

static int keep_name(const char *name) {
    const size_t n = strlen(name);
    return n && !hidden(name, n) && modrt_utf8(name, n) && strlen(name) <= PATH_MAX_BYTES;
}

#ifdef _WIN32
static void walk(const char *root, const char *rel, int depth, Names *l) {
    if (depth > LIST_DEPTH || l->over) return;
    char pat[1400];
    if (snprintf(pat, sizeof pat, "%s%s%s\\*", root, *rel ? "\\" : "", rel) >= (int)sizeof pat) return;
    for (char *p = pat; *p; p++)
        if (*p == '/') *p = '\\';
    wchar_t *w = wide(pat);
    if (!w) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(w, &fd);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        char name[1024];
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, fd.cFileName, -1, name, sizeof name, NULL, NULL)) continue;
        if (!keep_name(name) || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            char sub[1100];
            if (snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "/" : "", name) < (int)sizeof sub) walk(root, sub, depth + 1, l);
        } else if (!add_name(l, rel, name)) {
            break;
        }
    } while (!l->over && FindNextFileW(h, &fd));
    FindClose(h);
}
#else
static void walk_fd(int dir, const char *rel, int depth, Names *l) {
    DIR *d = fdopendir(dir);
    if (!d) {
        close(dir);
        return;
    }
    for (struct dirent *e; !l->over && (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || !keep_name(e->d_name)) continue;
        struct stat st;
        if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW)) continue;
        if (S_ISDIR(st.st_mode)) {
            char sub[1100];
            if (depth >= LIST_DEPTH || snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "/" : "", e->d_name) >= (int)sizeof sub)
                continue;
            const int next = openat(dirfd(d), e->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (next >= 0) walk_fd(next, sub, depth + 1, l);
        } else if (S_ISREG(st.st_mode) && !add_name(l, rel, e->d_name)) {
            break;
        }
    }
    closedir(d);
}
static void walk(const char *root, const char *rel, int depth, Names *l) {
    int dir = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) return;
    if (*rel) {   /* (look() said the folder is there, through no link) */
        const int next = openat(dir, rel, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        close(dir);
        if (next < 0) return;
        dir = next;
    }
    walk_fd(dir, rel, depth, l);
}
#endif

static int by_bytes(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

lsapi_status lsapi_impl_files_list(lsapi_ctx *ctx, lsapi_str folder, lsapi_str_list *out) {
    char rel[PATH_MAX_BYTES + 1], why[400];
    if (!modrt_files_path(folder.ptr, folder.len, 1, rel, sizeof rel, why, sizeof why)) {
        modrt_message(ctx, "%s", why);
        return LSAPI_E_ARGUMENT;
    }
    if (!ctx->mod->root) {
        modrt_message(ctx, "the mod has no folder");
        return LSAPI_E_CONTEXT;
    }
    uint64_t size = 0;
    if (rel[0] && look(ctx->mod->root, rel, &size, why, sizeof why) != 2) {
        modrt_message(ctx, "%s: no such folder in the mod's folder", rel);
        return LSAPI_E_NOT_FOUND;
    }
    Names l = {NULL, 0, 0, 0};
    walk(ctx->mod->root, rel, 0, &l);
    free(held_list), held_list = NULL;
    free(held), held = NULL;
    lsapi_status st = LSAPI_OK;
    if (l.over) {
        modrt_message(ctx, "%s holds more than %d files: list a folder inside it", rel[0] ? rel : "the mod's folder",
                      MODRT_FILES_LIST);
        st = LSAPI_E_LIMIT;
    }
    size_t total = 0;
    for (int i = 0; i < l.n; i++) total += strlen(l.v[i]) + 1;
    if (st == LSAPI_OK && l.n) {
        qsort(l.v, (size_t)l.n, sizeof *l.v, by_bytes);
        held_list = (lsapi_str *)malloc(sizeof *held_list * (size_t)l.n);
        held = (char *)malloc(total);
        if (!held_list || !held) {
            free(held_list), free(held);
            held_list = NULL, held = NULL;
            modrt_message(ctx, "out of memory");
            st = LSAPI_E_HOST;
        } else {
            size_t at = 0;
            for (int i = 0; i < l.n; i++) {
                const size_t n = strlen(l.v[i]);
                memcpy(held + at, l.v[i], n + 1);
                held_list[i] = (lsapi_str){held + at, n};
                at += n + 1;
            }
        }
    }
    for (int i = 0; i < l.n; i++) free(l.v[i]);
    free(l.v);
    if (st != LSAPI_OK) return st;
    *out = (lsapi_str_list){held_list, held_list ? (size_t)l.n : 0};
    return LSAPI_OK;
}
