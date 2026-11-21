/* (longshot) longshot/content's read (Modding API spec 9.3, content.read; modapi/schema/content.read.toml): rows of the
   game's tables, texts by label and actors' names, from the game's data as the mods left it.

   Where it reads: the file the RomFS layers serve for the path (hos_romfs_resolve: a mod's whole file, a merged or patched
   one in modcache/, a content stage's rows), else the game's own (hos_romfs_dir). The layers are made once at the start, so
   what is read is what the game reads in this session.

   Threads. A call runs on the game's main thread at the acquire phase, as every API call: it checks its arguments, names
   the file (the tables and the text archives are listed once, the first time: RSDB/ and Mals/ of the game's RomFS, a few
   dozen names), puts the request in a queue and returns; the Promise is settled by the reader thread ("lsmod-read", made
   at the first call), which decompresses and indexes the file the first time it is asked for (host/mod_read.h: a table is
   indexed by key, an archive's message files are read as they are asked for) and keeps it. A table is some 2 MB, a
   language's archive some 2.5 MB: nothing of that runs inside a mod's callback, where its CPU budget would count it.

   The cache: every file read is kept for the session, MODREAD_CACHE bytes at most (the oldest used let go past it, read
   again when asked), and goes with the process. With no call (no mod granted content.read uses it), nothing here runs:
   no thread, no listing, no read (gate 5). docs/dev/reference/content.md#reading-the-merged-data. */
#include "modrt.h"
#include "modrt_internal.h"
#include "mod_read.h"
#include "mod_content.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>   /* (Windows' own, or host/posix's on Linux: SRWLOCK, CONDITION_VARIABLE, CreateThread) */
#ifndef _WIN32
#include <dirent.h>
#endif

extern const char *hos_romfs_dir;                                  /* nn_fs.c */
int hos_romfs_resolve(const char *rel, char *out, size_t cap);     /* nn_fs.c */
uint8_t *hos_zs_read(const char *path, size_t *n, size_t limit);   /* zs.c */
const char *hos_game_language(void);                               /* nn_applet.c */

#define MODREAD_CACHE ((size_t)64 << 20)    /* the files kept read, together */
#define MODREAD_FILE ((size_t)64 << 20)     /* one file, decompressed, at most */
#define MODREAD_QUEUE 1024                  /* requests waiting, every mod's together */
#define MODREAD_NAMES 64                    /* tables and archives listed */
#define LABEL_MAX 255

enum { JOB_ROW, JOB_TEXT, JOB_NAME, JOB_COMPONENT, JOB_PLACEMENTS };

typedef struct {
    int kind;
    char rel[160];          /* the file: RSDB/<table>... or Mals/<code>... */
    char file[204];         /* a text's message file; a component's reference; placements' param */
    char actor[64];         /* placements: only this actor's, "" any */
    char *key;              /* the row's key, the text's label, the actor's name (malloc'd) */
    lsapi_promise promise;
} Job;

static SRWLOCK lock = SRWLOCK_INIT;
static CONDITION_VARIABLE work = CONDITION_VARIABLE_INIT;
static Job queue[MODREAD_QUEUE];
static int qhead, qcount, thread_made, running;   /* (running: a request taken and not settled yet) */

/* ---- the names (main thread, listed once) ---- */

static char tables[MODREAD_NAMES][160], archives[MODREAD_NAMES][160], bancs[MODREAD_NAMES][160];
static int ntables, narchives, nbancs, listed;

static int ends(const char *s, const char *tail) {
    const size_t a = strlen(s), b = strlen(tail);
    return a >= b && !strcmp(s + a - b, tail);
}

static void add_name(const char *dir, const char *name, const char *tail, char (*out)[160], int *n) {
    if (*n < MODREAD_NAMES && ends(name, tail) && strlen(name) + strlen(dir) + 2 < 160)
        snprintf(out[(*n)++], 160, "%s/%.150s", dir, name);
}

/* the files of the game's RomFS folder dir ending in tail, by their names (UTF-8: the W calls on Windows) */
static void list_dir(const char *dir, const char *tail, char (*out)[160], int *n) {
    char pat[1100];
    if (snprintf(pat, sizeof pat, "%s/%s", hos_romfs_dir, dir) >= (int)sizeof pat - 2) return;
#ifdef _WIN32
    strcat(pat, "\\*");
    for (char *p = pat; *p; p++)
        if (*p == '/') *p = '\\';
    const int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pat, -1, NULL, 0);
    wchar_t *w = wn > 0 ? (wchar_t *)malloc(sizeof *w * (size_t)wn) : NULL;
    if (!w || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pat, -1, w, wn)) {
        free(w);
        return;
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(w, &fd);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        char name[300];
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, fd.cFileName, -1, name, sizeof name, NULL, NULL))
            add_name(dir, name, tail, out, n);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(pat);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) add_name(dir, e->d_name, tail, out, n);
    closedir(d);
#endif
}

static void list_names(void) {
    if (listed) return;
    listed = 1;
    if (!hos_romfs_dir) return;
    list_dir("RSDB", ".rstbl.byml.zs", tables, &ntables);
    list_dir("Mals", ".sarc.zs", archives, &narchives);
    list_dir("Banc", "", bancs, &nbancs);   /* (the maps' folders: Banc/KokiriForest, Banc/DreamWorld...; "." and ".." too) */
}

/* the file of a name (a table's, "ActorInfo", or an archive's code, "USen"): "<dir>/<name>.Product.<n>...", the last by
   its name where there are several (the highest version); NULL none */
static const char *file_of(char (*list)[160], int n, const char *name, size_t len) {
    const char *best = NULL;
    for (int i = 0; i < n; i++) {
        const char *base = strchr(list[i], '/') + 1;
        if (!strncmp(base, name, len) && !strncmp(base + len, ".Product.", 9) && (!best || strcmp(list[i], best) > 0))
            best = list[i];
    }
    return best;
}

/* ---- the cache (the reader thread's alone) ---- */

typedef struct {
    char rel[160];
    ModReadTable *table;
    ModReadTexts *texts;
    uint8_t *pack;          /* (an actor's pack, decompressed: a component's read) */
    size_t pack_n;
    size_t bytes;
    uint64_t used;
    int failed;   /* (it could not be read: told once, null after) */
} Cached;

static Cached cache[2 * MODREAD_NAMES];
static int ncache;
static uint64_t tick;

static void cache_trim(const Cached *keep) {
    for (;;) {
        size_t total = 0;
        Cached *old = NULL;
        for (int i = 0; i < ncache; i++) {
            total += cache[i].bytes;
            if (&cache[i] != keep && cache[i].bytes && (!old || cache[i].used < old->used)) old = &cache[i];
        }
        if (total <= MODREAD_CACHE || !old) return;
        mod_read_table_free(old->table), mod_read_texts_free(old->texts), free(old->pack);
        old->table = NULL, old->texts = NULL, old->pack = NULL, old->bytes = 0;
    }
}

/* (texts: 0 a table, 1 a text archive, 2 a pack kept as its bytes) */
static Cached *cached(const char *rel, int texts) {
    Cached *c = NULL;
    for (int i = 0; i < ncache && !c; i++)
        if (!strcmp(cache[i].rel, rel)) c = &cache[i];
    if (!c) {
        if (ncache == (int)(sizeof cache / sizeof *cache)) {   /* (full: the least recently used entry goes, read or not) */
            for (int i = 0; i < ncache; i++)
                if (!c || cache[i].used < c->used) c = &cache[i];
            mod_read_table_free(c->table), mod_read_texts_free(c->texts), free(c->pack);
        } else {
            c = &cache[ncache++];
        }
        memset(c, 0, sizeof *c);
        snprintf(c->rel, sizeof c->rel, "%s", rel);
    }
    c->used = ++tick;
    if (c->failed || c->table || c->texts || c->pack) return c->failed ? NULL : c;
    char path[1100];
    if (!hos_romfs_resolve(rel, path, sizeof path)) snprintf(path, sizeof path, "%s/%s", hos_romfs_dir ? hos_romfs_dir : ".", rel);
    const int64_t t0 = hos_now_ns();
    size_t n = 0;
    uint8_t *data = hos_zs_read(path, &n, MODREAD_FILE);
    const char *why = "it cannot be read or decompressed";
    if (data) {
        if (texts == 2) c->pack = data, c->pack_n = n;
        else if (texts) c->texts = mod_read_texts(data, n, &why);
        else c->table = mod_read_table(data, n, &why);
    }
    if (!c->table && !c->texts && !c->pack) {
        c->failed = 1;
        hos_log_at(MODRT_LOG_WARN, "mods: content.read: %s: %s (its reads are null this session)", rel, why);
        return NULL;
    }
    c->bytes = texts == 2 ? c->pack_n : texts ? mod_read_texts_bytes(c->texts) : mod_read_table_bytes(c->table);
    hos_log_at(MODRT_LOG_INFO, "mods: content.read: %s read (%zu KiB%s, %.1f ms)", rel, c->bytes >> 10,
               texts ? "" : ", its rows indexed", (double)(hos_now_ns() - t0) / 1e6);
    cache_trim(c);
    return c;
}

/* ---- the reader ---- */

static void settle_json(lsapi_promise p, char *json, size_t len) {
    lsapi_value v;
    v.kind = LSAPI_V_JSON;
    v.as.s = json ? (lsapi_str){json, len} : (lsapi_str){"null", 4};
    lsapi_host_settle(p, LSAPI_OK, &v, NULL);
    free(json);
}

static void settle_text(lsapi_promise p, char *text, size_t len) {
    size_t jl = 0;
    char *json = text ? mod_read_json_string(text, len, &jl) : NULL;
    free(text);
    settle_json(p, json, jl);
}

static void run(Job *j) {
    const char *why = NULL;
    if (j->kind == JOB_COMPONENT) {   /* (an actor's pack: the component found and made a document, then JSON) */
        Cached *c = cached(j->rel, 2);
        Byml doc;
        char w[200] = "", *json = NULL;
        size_t len = 0;
        if (c && mod_content_component(c->pack, c->pack_n, j->key, j->file, &doc, NULL, 0, w, sizeof w)) {
            size_t n = 0;
            uint8_t *bytes = byml_write(&doc, &n);
            byml_free(&doc);
            if (!bytes || mod_read_doc_json(bytes, n, &json, &len, &why) < 0)
                hos_log_at(MODRT_LOG_WARN, "mods: content.read: %s's %s: %s", j->key, j->file, bytes ? why : "out of memory");
            free(bytes);
        }
        settle_json(j->promise, json, len);
        return;
    }
    if (j->kind == JOB_PLACEMENTS) {   /* (a map's two files, read now and let go: each call reads them again) */
        char *json = NULL;
        size_t len = 0;
        int count = 0, files = 0;
        static const char *const layers[] = {"Dynamic", "Static"}, *const names[] = {"dynamic", "static"};
        for (int l = 0; l < 2; l++)
            for (int b = 0; b < nbancs; b++) {
                const char *base = strrchr(bancs[b], '/') + 1;
                if (!strcmp(base, ".") || !strcmp(base, "..")) continue;
                char rel[300], path[1100];
                snprintf(rel, sizeof rel, "%.150s/%.63s_%s.bcett.byml.zs", bancs[b], j->key, layers[l]);
                if (!hos_romfs_resolve(rel, path, sizeof path)) {
                    snprintf(path, sizeof path, "%s/%s", hos_romfs_dir ? hos_romfs_dir : ".", rel);
                    FILE *f = fopen(path, "rb");
                    if (!f) continue;
                    fclose(f);
                }
                size_t n = 0;
                uint8_t *data = hos_zs_read(path, &n, MODREAD_FILE);
                files++;
                if (!data || mod_read_placements_json(data, n, names[l], rel, j->file[0] ? j->file : NULL, j->actor[0] ? j->actor : NULL, &json, &len, &count, &why) < 0)
                    hos_log_at(MODRT_LOG_WARN, "mods: content.read: %s: %s", rel, data ? why : "it cannot be read or decompressed");
                free(data);
                break;   /* (a map's file is in one folder) */
            }
        if (!files) {
            free(json);
            settle_json(j->promise, NULL, 0);
            return;
        }
        size_t total = len + 3;
        char *out = (char *)malloc(total);
        if (out) {
            out[0] = '[';
            if (len) memcpy(out + 1, json, len);
            out[len + 1] = ']', out[len + 2] = 0;
        }
        free(json);
        hos_log_at(MODRT_LOG_INFO, "mods: content.read: map %s: %d placements", j->key, count);
        settle_json(j->promise, out, out ? len + 2 : 0);
        return;
    }
    if (j->kind == JOB_ROW) {
        Cached *c = cached(j->rel, 0);
        char *json = NULL;
        size_t len = 0;
        if (c && mod_read_table_row(c->table, j->key, strlen(j->key), &json, &len, &why) < 0)
            hos_log_at(MODRT_LOG_WARN, "mods: content.read: %s's row %.80s: %s", j->rel, j->key, why);
        settle_json(j->promise, json, len);
        return;
    }
    Cached *c = cached(j->rel, 1);
    static const char *const names[] = {"ActorMsg/PouchContent.msbt", "ActorMsg/Enemy.msbt", "ActorMsg/Npc.msbt"};
    char label[LABEL_MAX + 8];
    char *text = NULL;
    size_t len = 0;
    for (int i = 0; c && i < (j->kind == JOB_NAME ? 3 : 1) && !text; i++) {
        const char *file = j->kind == JOB_NAME ? names[i] : j->file;
        snprintf(label, sizeof label, j->kind == JOB_NAME ? "%s_Name" : "%s", j->key);
        if (mod_read_text(c->texts, file, label, &text, &len, &why) < 0)
            hos_log_at(MODRT_LOG_WARN, "mods: content.read: %s's %s: %s", j->rel, file, why);
    }
    settle_text(j->promise, text, len);
}

static DWORD WINAPI reader_main(LPVOID arg) {
    (void)arg;
    for (;;) {
        AcquireSRWLockExclusive(&lock);
        while (!qcount) SleepConditionVariableSRW(&work, &lock, INFINITE, 0);
        Job j = queue[qhead];
        qhead = (qhead + 1) % MODREAD_QUEUE, qcount--;
        running = 1;
        ReleaseSRWLockExclusive(&lock);
        run(&j);
        free(j.key);
        AcquireSRWLockExclusive(&lock);
        running = 0;
        ReleaseSRWLockExclusive(&lock);
    }
    return 0;
}

int modrt_content_read_idle(void) {
    AcquireSRWLockExclusive(&lock);
    const int idle = !qcount && !running;
    ReleaseSRWLockExclusive(&lock);
    return idle;
}

/* the request queued (the main thread's): LSAPI_OK, or a status with ctx's message */
static lsapi_status enqueue(lsapi_ctx *ctx, Job *j, const char *key, size_t klen) {
    if (!(j->key = (char *)malloc(klen + 1))) {
        modrt_message(ctx, "out of memory");
        return LSAPI_E_HOST;
    }
    memcpy(j->key, key, klen), j->key[klen] = 0;
    AcquireSRWLockExclusive(&lock);
    lsapi_status st = LSAPI_OK;
    if (qcount >= MODREAD_QUEUE) {
        modrt_message(ctx, "%d reads wait already, every mod's together: ask again at a later frame", MODREAD_QUEUE);
        st = LSAPI_E_LIMIT;
    } else if (!thread_made) {
        HANDLE t = CreateThread(NULL, (SIZE_T)1 << 20, reader_main, NULL, 0, NULL);
        if (t) CloseHandle(t), thread_made = 1;
        else modrt_message(ctx, "the reader thread could not be started"), st = LSAPI_E_HOST;
    }
    if (st == LSAPI_OK) {
        queue[(qhead + qcount) % MODREAD_QUEUE] = *j;
        qcount++;
        WakeConditionVariable(&work);
    }
    ReleaseSRWLockExclusive(&lock);
    if (st != LSAPI_OK) free(j->key);
    return st;
}

/* a mod's own name ("owner/name:id", ":id") as its game name into buf; any other as it is */
static lsapi_str named(lsapi_ctx *ctx, lsapi_str s, char *buf, size_t cap) {
    if (memchr(s.ptr, ':', s.len) && modrt_content_resolve(ctx->mod->id, s.ptr, s.len, buf, cap))
        return (lsapi_str){buf, strlen(buf)};
    return s;
}

/* the archive of the options' language (or the game's): its file, NULL with ctx's message */
static const char *archive_of(lsapi_ctx *ctx, const lsapi_read_text_options *o) {
    const char *lang = o && o->has_language ? o->language.ptr : hos_game_language();
    const size_t len = o && o->has_language ? o->language.len : strlen(lang);
    const char *code = mod_read_archive_code(lang, len);
    const char *file = code ? file_of(archives, narchives, code, 4) : NULL;
    if (!file) modrt_message(ctx, "no text archive of the language \"%.*s\" in this game (an archive's code such as USen, or a "
                             "language such as en-GB)", (int)(len > 40 ? 40 : len), lang);
    return file;
}

lsapi_status lsapi_impl_content_read_row(lsapi_ctx *ctx, lsapi_str table, lsapi_str key, lsapi_promise promise) {
    if (!mod_read_name_ok(table.ptr, table.len, 0)) {
        modrt_message(ctx, "a table's name is 1 to 64 letters and digits, as ActorInfo");
        return LSAPI_E_ARGUMENT;
    }
    if (key.len < 1 || key.len > LABEL_MAX || memchr(key.ptr, 0, key.len)) {
        modrt_message(ctx, "a row's key is 1 to %d bytes of text", LABEL_MAX);
        return LSAPI_E_ARGUMENT;
    }
    list_names();
    const char *rel = file_of(tables, ntables, table.ptr, table.len);
    if (!rel) {
        modrt_message(ctx, "no table \"%.*s\" in this game (RSDB/)", (int)table.len, table.ptr);
        return LSAPI_E_UNKNOWN_NAME;
    }
    char buf[160];
    key = named(ctx, key, buf, sizeof buf);
    Job j;
    memset(&j, 0, sizeof j);
    j.kind = JOB_ROW, j.promise = promise;
    snprintf(j.rel, sizeof j.rel, "%s", rel);
    return enqueue(ctx, &j, key.ptr, key.len);
}

lsapi_status lsapi_impl_content_read_text(lsapi_ctx *ctx, lsapi_str file, lsapi_str label,
                                          const lsapi_read_text_options *options, lsapi_promise promise) {
    if (!mod_read_name_ok(file.ptr, file.len, 1)) {
        modrt_message(ctx, "a message file is its path in the text archive, as ActorMsg/Enemy.msbt (letters, digits, "
                      "_ - . and /)");
        return LSAPI_E_ARGUMENT;
    }
    if (label.len < 1 || label.len > LABEL_MAX || memchr(label.ptr, 0, label.len)) {
        modrt_message(ctx, "a label is 1 to %d bytes of text", LABEL_MAX);
        return LSAPI_E_ARGUMENT;
    }
    list_names();
    const char *rel = archive_of(ctx, options);
    if (!rel) return LSAPI_E_ARGUMENT;
    Job j;
    memset(&j, 0, sizeof j);
    j.kind = JOB_TEXT, j.promise = promise;
    snprintf(j.rel, sizeof j.rel, "%s", rel);
    snprintf(j.file, sizeof j.file, "%.*s", (int)file.len, file.ptr);
    return enqueue(ctx, &j, label.ptr, label.len);
}

lsapi_status lsapi_impl_content_read_component(lsapi_ctx *ctx, lsapi_str actor, lsapi_str name, lsapi_promise promise) {
    char buf[160];
    actor = named(ctx, actor, buf, sizeof buf);
    int ok = actor.len >= 1 && actor.len <= 63;
    for (size_t i = 0; ok && i < actor.len; i++) {
        const char ch = actor.ptr[i];
        ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
    }
    if (!ok) {
        modrt_message(ctx, "an actor's name is 1 to 63 letters, digits and _, as Enemy_Octorok");
        return LSAPI_E_ARGUMENT;
    }
    ok = name.len >= 1 && name.len <= 71;
    for (size_t i = 0; ok && i < name.len; i++) {
        const char ch = name.ptr[i];
        ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
    }
    if (!ok) {
        modrt_message(ctx, "a component is named by its reference, letters and digits: Life, DropRef");
        return LSAPI_E_ARGUMENT;
    }
    Job j;
    memset(&j, 0, sizeof j);
    j.kind = JOB_COMPONENT, j.promise = promise;
    snprintf(j.rel, sizeof j.rel, "Pack/Actor/%.*s.pack.zs", (int)actor.len, actor.ptr);
    snprintf(j.file, sizeof j.file, "%.*s", (int)name.len, name.ptr);
    return enqueue(ctx, &j, actor.ptr, actor.len);
}

lsapi_status lsapi_impl_content_read_actor_name(lsapi_ctx *ctx, lsapi_str actor, const lsapi_read_text_options *options,
                                                lsapi_promise promise) {
    char buf[160];
    actor = named(ctx, actor, buf, sizeof buf);
    if (actor.len < 1 || actor.len > 63 || memchr(actor.ptr, 0, actor.len)) {
        modrt_message(ctx, "an actor's name is 1 to 63 bytes, as Enemy_Octorok");
        return LSAPI_E_ARGUMENT;
    }
    list_names();
    const char *rel = archive_of(ctx, options);
    if (!rel) return LSAPI_E_ARGUMENT;
    Job j;
    memset(&j, 0, sizeof j);
    j.kind = JOB_NAME, j.promise = promise;
    snprintf(j.rel, sizeof j.rel, "%s", rel);
    return enqueue(ctx, &j, actor.ptr, actor.len);
}

lsapi_status lsapi_impl_content_read_placements(lsapi_ctx *ctx, lsapi_str map, const lsapi_placements_options *options,
                                                lsapi_promise promise) {
    int ok = map.len >= 1 && map.len <= 63;
    for (size_t i = 0; ok && i < map.len; i++) {
        const char ch = map.ptr[i];
        ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
    }
    if (!ok) {
        modrt_message(ctx, "a map's name is 1 to 63 letters, digits and _, as state().map names it: KokiriForest_Child");
        return LSAPI_E_ARGUMENT;
    }
    Job j;
    memset(&j, 0, sizeof j);
    j.kind = JOB_PLACEMENTS, j.promise = promise;
    if (options && options->has_param) {
        ok = options->param.len >= 1 && options->param.len <= 64;
        for (size_t i = 0; ok && i < options->param.len; i++) {
            const char ch = options->param.ptr[i];
            ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
        }
        if (!ok) {
            modrt_message(ctx, "a parameter's key is 1 to 64 letters, digits and _, as Drop__DropActor");
            return LSAPI_E_ARGUMENT;
        }
        snprintf(j.file, sizeof j.file, "%.*s", (int)options->param.len, options->param.ptr);
    }
    if (options && options->has_actor) {
        ok = options->actor.len >= 1 && options->actor.len <= 63;
        for (size_t i = 0; ok && i < options->actor.len; i++) {
            const char ch = options->actor.ptr[i];
            ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
        }
        if (!ok) {
            modrt_message(ctx, "an actor's name is 1 to 63 letters, digits and _, as Obj_TreasureBox");
            return LSAPI_E_ARGUMENT;
        }
        snprintf(j.actor, sizeof j.actor, "%.*s", (int)options->actor.len, options->actor.ptr);
    }
    list_names();
    snprintf(j.rel, sizeof j.rel, "Banc");
    return enqueue(ctx, &j, map.ptr, map.len);
}
