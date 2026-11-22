/* TypeScript in the game (Modding API spec 7.2): a script mod ships its sources, and each .ts, .tsx or .mts module is
   compiled to JavaScript here as runtime.c loads it, so a mod needs no build step. The compiler is longshot_ts
   (host/ts: oxc's transformer, a static library linked into the game when nx2/build.py finds it, LONGSHOT_TS): types
   stripped, JSX for longshot/ui/jsx-runtime, what is newer than ES2023 lowered, and a source map, which sourcemap.c is
   given for the module's stack lines. The fake game compiles with oxc-transform, the same oxc release with the same
   options (assets/modding/packages/mod-tools/lib/compile.js), so a mod's tests run the JavaScript the game runs.

   Cached in the game folder's modcache/js/<key>, the key the SHA-256 of the compiler's version line (lsts_version: oxc's
   release and the options), the module's path in the mod's folder (the map names it) and its source: a start whose
   modules did not change compiles nothing, and a changed file (a hot reload) is compiled again, alone. A record is
   "LSTS2 <key> <code bytes> <map bytes> <sha256 of the code and the map>\n", the code and the map; one that does not
   read as one, names another key or whose bytes are not that hash is compiled again and written over.

   A system mod's modules never come from the cache (trusted): the game trusts a system mod by the hash of its shipped
   files, src/ among them (system.c), so what it runs is compiled from those files at each start (milliseconds); a
   record in modcache/js/, which anything that writes the game folder can change, never runs with its trust. So that
   the frame that starts one (Discord's, at every start) compiles nothing on the game's thread, the loader has its
   modules compiled ahead, on a thread of its own at the start (modrt_ts_prepare, from system.c's modrt_system_prepare:
   only from files that hash to the build's table), into memory, never the disk: its start finds each by the same key as
   the cache's (the compiler, the path, the source's bytes), so a source that is not the one verified and prepared misses
   and is compiled as before. A player's
   mod's record, at worst changed by hand into other code that passes the checks, runs as that mod: with what the
   player granted it, as an edit to its source would. A player's build fills the cache for the mods installed then (nx2/mod_ts.py), with the same library and
   key. Written beside itself and moved in place, so two threads (the main thread and a worker) never see half a record.
   Nothing here runs for a mod without TypeScript (gate 5).

   An error is the module's: "src/main.ts:3:7: <message>", which runtime.c throws as a SyntaxError, so the mod's fault
   names the file, line and column. Thread-safe: the main thread, the mods' thread (content modules) and the workers'
   threads each call it for their own runtime.

   Paths are UTF-8 (the W functions on Windows). */
#include "modrt_internal.h"
#include "mod_archive.h"
#include "modcache.h"
#ifdef LONGSHOT_TS
#include "../ts/longshot_ts.h"
#endif

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#define TS_RECORD "LSTS2 "

/* The runtime helpers a compiled module may import (host/ts/src/lib.rs HELPERS; third_party/oxc-runtime): what oxc lowers
   ES2023's successors with, `using` above all. Embedded, so no file of the game folder is read for them */
static const char helper_using_ctx[] = {
#embed "../../third_party/oxc-runtime/src/helpers/esm/usingCtx.js"
    , 0   /* (QuickJS reads a source up to its NUL) */
};
static const struct { const char *name; const char *src; size_t len; } helpers[] = {
    {"@oxc-project/runtime/helpers/usingCtx", helper_using_ctx, sizeof helper_using_ctx - 1},
};

const char *modrt_ts_helper(const char *name, size_t *len) {
    for (size_t i = 0; i < sizeof helpers / sizeof *helpers; i++)
        if (!strcmp(name, helpers[i].name)) {
            *len = helpers[i].len;
            return helpers[i].src;
        }
    return NULL;
}
#define TS_CACHE_MAX ((size_t)64 << 20)   /* (a record's bytes at most: a module and its map) */

int modrt_ts_is(const char *name) {
    const size_t n = strlen(name);
    return (n > 3 && !strcmp(name + n - 3, ".ts") && !(n > 5 && !strcmp(name + n - 5, ".d.ts"))) ||
           (n > 4 && !strcmp(name + n - 4, ".tsx")) || (n > 4 && !strcmp(name + n - 4, ".mts") &&
                                                         !(n > 6 && !strcmp(name + n - 6, ".d.mts")));
}

const char *modrt_ts_version(void) {
#ifdef LONGSHOT_TS
    return lsts_version();
#else
    return NULL;
#endif
}

static int say(char *why, size_t cap, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(why, cap, fmt, a);
    va_end(a);
    return 0;
}

#ifdef LONGSHOT_TS   /* (the cache: only a game with the compiler has one) */
/* the cache's key: nx2/mod_ts.py cache_key makes the same */
static void key_of(const char *version, const char *rel, int tsx, const char *src, size_t len, char hex[65]) {
    const size_t vl = strlen(version), rl = strlen(rel), head = 12 + vl + 1 + rl + 1 + 2;
    char *buf = (char *)malloc(head + len);
    if (!buf) {
        hex[0] = 0;
        return;
    }
    size_t at = 0;
    memcpy(buf, "longshot-ts", 12), at = 12;   /* (its NUL too) */
    memcpy(buf + at, version, vl + 1), at += vl + 1;
    memcpy(buf + at, rel, rl + 1), at += rl + 1;
    buf[at++] = tsx ? '1' : '0', buf[at++] = 0;
    memcpy(buf + at, src, len);
    mod_sha256(buf, at + len, hex);
    free(buf);
}

#ifdef _WIN32
static wchar_t *wide(const char *s) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? (wchar_t *)malloc(sizeof *w * (size_t)n) : NULL;
    if (w && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n)) free(w), w = NULL;
    return w;
}
#endif

static FILE *open_file(const char *path, const char *mode) {
#ifdef _WIN32
    wchar_t *w = wide(path), wm[8];
    int i = 0;
    for (; mode[i] && i < 7; i++) wm[i] = (wchar_t)mode[i];
    wm[i] = 0;
    FILE *f = w ? _wfopen(w, wm) : NULL;
    free(w);
    return f;
#else
    return fopen(path, mode);
#endif
}

/* the record at path read back: 1 with the code and the map (malloc'd, NUL after each) when it is one */
/* the sha256 of the code and its map, one after the other */
static void body_hash(const char *code, size_t cl, const char *map, size_t ml, char hex[65]) {
    char *both = (char *)malloc(cl + ml + 1);
    if (!both) {
        hex[0] = 0;
        return;
    }
    memcpy(both, code, cl), memcpy(both + cl, map, ml);
    mod_sha256(both, cl + ml, hex);
    free(both);
}

#endif

#ifdef LONGSHOT_TS
/* (longshot) A system mod's modules compiled ahead of its start (modrt_ts_prepare), in memory for the run: each by its key
   (key_of), its code and map. Filled by the loader's thread at the start, looked in by a trusted compile on any thread */
#define PREPARED_MAX 512
typedef struct { char key[65]; char *code, *map; size_t cl, ml; } Prepared;
static Prepared prepared[PREPARED_MAX];
static int nprepared;
static char prepared_lock;
/* (under prepared_lock) the module prepared under key, NULL none */
static Prepared *prepared_find(const char *key) {
    for (int i = 0; i < nprepared; i++)
        if (!strcmp(prepared[i].key, key)) return &prepared[i];
    return NULL;
}
/* a copy of the module prepared under key: its code (a NUL after it), and its map in *map (malloc'd); NULL none */
static char *prepared_take(const char *key, size_t *code_len, char **map, size_t *map_len) {
    char *code = NULL, *m = NULL;
    while (__atomic_test_and_set(&prepared_lock, __ATOMIC_ACQUIRE)) {}
    const Prepared *p = prepared_find(key);
    if (p) {
        code = (char *)malloc(p->cl + 1), m = (char *)malloc(p->ml + 1);
        if (code && m) {
            memcpy(code, p->code, p->cl + 1), memcpy(m, p->map, p->ml + 1);
            *code_len = p->cl, *map = m, *map_len = p->ml;
        } else {
            free(code), free(m);
            code = NULL;
        }
    }
    __atomic_clear(&prepared_lock, __ATOMIC_RELEASE);
    return code;
}
#endif   /* (the modules prepared) */

#ifdef LONGSHOT_TS
static int cache_read(const char *path, const char *key, char **code, size_t *code_len, char **map, size_t *map_len) {
    FILE *f = open_file(path, "rb");
    if (!f) return 0;
    char head[200], k[65], sum[65], have[65];
    size_t cl = 0, ml = 0;
    int ok = fgets(head, sizeof head, f) && !strncmp(head, TS_RECORD, 6) &&
             sscanf(head + 6, "%64s %zu %zu %64s", k, &cl, &ml, sum) == 4 && !strcmp(k, key) && cl <= TS_CACHE_MAX &&
             ml <= TS_CACHE_MAX;
    char *c = ok ? (char *)malloc(cl + 1) : NULL, *mp = ok ? (char *)malloc(ml + 1) : NULL;
    ok = ok && c && mp && fread(c, 1, cl, f) == cl && fread(mp, 1, ml, f) == ml && fgetc(f) == EOF;
    fclose(f);
    if (ok) body_hash(c, cl, mp, ml, have);
    if (!ok || strcmp(have, sum)) {
        free(c), free(mp);
        return 0;
    }
    c[cl] = 0, mp[ml] = 0;
    *code = c, *code_len = cl, *map = mp, *map_len = ml;
    return 1;
}

/* the record written beside itself (<path>.<process>-<n>.new) and moved over path: a reader sees the old one or this one */
static void cache_write(const char *dir, const char *path, const char *key, const char *code, size_t cl, const char *map,
                        size_t ml) {
    char sum[65];
    body_hash(code, cl, map, ml, sum);
    if (!sum[0]) return;
#ifdef _WIN32
    wchar_t *wd = wide(dir);
    if (wd) CreateDirectoryW(wd, NULL);
    free(wd);
    const unsigned long pid = (unsigned long)GetCurrentProcessId();
#else
    mkdir(dir, 0755);
    const unsigned long pid = (unsigned long)getpid();
#endif
    static unsigned seq;   /* (each write's own name: two threads, or two games, never write one file) */
    char tmp[1200];
    if ((size_t)snprintf(tmp, sizeof tmp, "%s.%lx-%x.new", path, pid, __atomic_add_fetch(&seq, 1, __ATOMIC_RELAXED)) >=
        sizeof tmp)
        return;
    FILE *f = open_file(tmp, "wb");
    if (!f) return;
    int ok = fprintf(f, TS_RECORD "%s %zu %zu %s\n", key, cl, ml, sum) > 0 && fwrite(code, 1, cl, f) == cl && fwrite(map, 1, ml, f) == ml;
    ok = !fclose(f) && ok;
#ifdef _WIN32
    wchar_t *wt = wide(tmp), *wp = wide(path);
    ok = ok && wt && wp && MoveFileExW(wt, wp, MOVEFILE_REPLACE_EXISTING);
    if (!ok && wt) DeleteFileW(wt);
    free(wt), free(wp);
#else
    ok = ok && !rename(tmp, path);
    if (!ok) remove(tmp);
#endif
}

#endif

void modrt_ts_prepare(const char *rel, const char *src, size_t len) {
#ifndef LONGSHOT_TS
    (void)rel, (void)src, (void)len;
#else
    if (!modrt_ts_is(rel)) return;
    const size_t rl = strlen(rel);
    const int tsx = rl > 4 && !strcmp(rel + rl - 4, ".tsx");
    char hex[65];
    key_of(lsts_version(), rel, tsx, src, len, hex);
    if (!hex[0]) return;
    while (__atomic_test_and_set(&prepared_lock, __ATOMIC_ACQUIRE)) {}
    const int have = prepared_find(hex) || nprepared == PREPARED_MAX;
    __atomic_clear(&prepared_lock, __ATOMIC_RELEASE);
    if (have) return;
    char *out = NULL, *m = NULL, *err = NULL;
    size_t ol = 0, ml = 0;
    if (!lsts_transform(src, len, rel, tsx, &out, &ol, &m, &ml, &err)) {   /* (its start compiles it again, and says why) */
        lsts_free(out), lsts_free(m), lsts_free(err);
        return;
    }
    Prepared p;
    memset(&p, 0, sizeof p);
    memcpy(p.key, hex, sizeof p.key);
    p.code = (char *)malloc(ol + 1), p.map = (char *)malloc(ml + 1);
    if (p.code && p.map) {
        memcpy(p.code, out, ol), p.code[ol] = 0;
        memcpy(p.map, m ? m : "", ml), p.map[ml] = 0;
        p.cl = ol, p.ml = ml;
    }
    lsts_free(out), lsts_free(m);
    while (__atomic_test_and_set(&prepared_lock, __ATOMIC_ACQUIRE)) {}
    const int keep = p.code && p.map && !prepared_find(hex) && nprepared < PREPARED_MAX;
    if (keep) prepared[nprepared++] = p;
    __atomic_clear(&prepared_lock, __ATOMIC_RELEASE);
    if (!keep) free(p.code), free(p.map);
#endif
}

char *modrt_ts_compile(const char *rel, const char *src, size_t len, int trusted, size_t *code_len, char **map,
                       size_t *map_len, int64_t *compile_ns, char *why, size_t why_cap) {
    *map = NULL, *map_len = 0, *code_len = 0;
    if (compile_ns) *compile_ns = 0;
#ifndef LONGSHOT_TS
    (void)src, (void)len, (void)trusted;
    say(why, why_cap, "%s: this game was built without its TypeScript compiler (host/ts: python -I scripts/longshot_ts.py "
        "build, then build the game again), so a mod's .ts files cannot run in it", rel);
    return NULL;
#else
    const size_t rl = strlen(rel);
    const int tsx = rl > 4 && !strcmp(rel + rl - 4, ".tsx");
    char hex[65], dir[1024], path[1100];
    key_of(lsts_version(), rel, tsx, src, len, hex);
    if (trusted && hex[0]) {   /* (compiled ahead of its start from its verified files, modrt_ts_prepare: nothing to do now) */
        char *ready = prepared_take(hex, code_len, map, map_len);
        if (ready) return ready;
    }
    const int cached = !trusted && hex[0] && modcache_path("js", dir, sizeof dir, 1) &&
                       (size_t)snprintf(path, sizeof path, "%s/%s", dir, hex) < sizeof path;
    char *code = NULL;
    if (cached && cache_read(path, hex, &code, code_len, map, map_len)) return code;
    const int64_t t0 = modrt_cpu_ns();
    char *out = NULL, *m = NULL, *err = NULL;
    size_t ol = 0, ml = 0;
    const int ok = lsts_transform(src, len, rel, tsx, &out, &ol, &m, &ml, &err);
    if (compile_ns) *compile_ns = modrt_cpu_ns() - t0;
    if (!ok) {
        say(why, why_cap, "%s", err ? err : "the compiler failed on it");
        lsts_free(out), lsts_free(m), lsts_free(err);
        return NULL;
    }
    /* (copies of our own: the library's are freed by the library) */
    code = (char *)malloc(ol + 1);
    char *mine = (char *)malloc(ml + 1);
    if (!code || !mine) {
        free(code), free(mine);
        lsts_free(out), lsts_free(m);
        say(why, why_cap, "out of memory");
        return NULL;
    }
    memcpy(code, out, ol), code[ol] = 0;
    memcpy(mine, m ? m : "", ml), mine[ml] = 0;
    lsts_free(out), lsts_free(m);
    if (cached) cache_write(dir, path, hex, code, ol, mine, ml);
    *code_len = ol, *map = mine, *map_len = ml;
    return code;
#endif
}
