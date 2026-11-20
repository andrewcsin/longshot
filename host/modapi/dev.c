/* Dev mode (Modding API spec 7.6, 13): the module "longshot/dev" (keep, enabled, reloading), the folders of script mods
   watched for changes, hot reload, and what the dev overlay shows. HOS_MODS_DEV=1 turns it on (gpu/vk/switches.def); with
   it off nothing here runs past one load of the switch, and no thread is made.

   A reload, at the acquire phase after the frame's events (modrt_dev_frame, host/modapi/loader.c on_update): the mod gets
   dev.reloading, the values it gave dev.keep are taken as JSON (a value that cannot be is logged and keeps its last copy),
   and it is stopped for a reload: everything it made ends (subscriptions, callbacks, timers, its UI), its runtime is freed
   at the reap, and the loader starts it again at the next frame, its entry module run afresh in a new interpreter, whose
   dev.keep hands back those values. Storage and settings are on the disk and in memory, untouched. The log says
   "script runtime: <id>: reloading (...)" and then "script runtime: started ...".

   A folder mod is watched while it runs in dev mode (a package is not: it is unpacked once). One thread, "lsmod-dev",
   walks each watched folder every half second (not node_modules, src, test or names starting with '.': the game loads
   what is built) and keeps a hash of every file's path, size and time of writing; a change is reloaded once the folder has
   been quiet for 300 ms, so an editor's or a build's several writes make one reload.

   (longshot) The same thread walks the folders of the mods whose files the start serves (host/mods.c: a folder mod's
   romfs/ and patches/, a content module's scripts), all of each folder, up to CONTENT_FILES files. Once one has changed
   and been quiet as above, the acquire phase (order 30, added with the first such folder) hands the changed folders to
   host/mods.c's rebuild (hos_mods_hot), on the main thread, which rebuilds the RomFS layers while the game runs: the next
   open of a changed file gets its new bytes. Without dev mode none is watched, no phase is added. */
#include <windows.h>   /* (host/posix's on Linux: the thread, the folder walk) */

#include "modrt_internal.h"
#include "modrt.h"
#include "game/phases.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KEEP_KEYS 256            /* dev.keep's keys a mod may hold */
#define KEEP_KEY_BYTES 256
#define WATCHED 64               /* folders watched at once */
#define WALK_FILES 4096          /* files hashed in one folder, at most (a folder with more is hashed this far) */
#define WALK_DEPTH 12
#define QUIET_NS 300000000LL     /* a change is reloaded once its folder has been quiet this long */
#define POLL_MS 500
#define CONTENT_FILES (1 << 17)  /* (a content folder: a texture mod's romfs holds thousands) */

int modrt_dev_mode(void) {
    static int mode = -1;
    if (mode < 0) {
        const char *v = getenv("HOS_MODS_DEV");
        mode = v && !strcmp(v, "1");
    }
    return mode;
}

/* ---- dev.keep: the values kept for the session, by mod and key, as JSON (main thread) ---- */

typedef struct {
    char *mod, *key, *json;
} Kept;
static Kept *kept;
static int nkept, capkept;
static char *keep_key;           /* the key of the dev.keep call that runs (modrt_dev_kept takes it) */

static Kept *kept_find(const char *mod, const char *key) {
    for (int i = 0; i < nkept; i++)
        if (!strcmp(kept[i].mod, mod) && !strcmp(kept[i].key, key)) return &kept[i];
    return NULL;
}

static void kept_put(const char *mod, const char *key, char *json) {
    Kept *k = kept_find(mod, key);
    if (k) {
        free(k->json);
        k->json = json;
        return;
    }
    if (nkept == capkept) {
        const int cap = capkept ? capkept * 2 : 16;
        Kept *g = (Kept *)realloc(kept, sizeof *g * (size_t)cap);
        if (!g) {
            free(json);
            return;
        }
        kept = g, capkept = cap;
    }
    kept[nkept].mod = strdup(mod), kept[nkept].key = strdup(key), kept[nkept].json = json;
    if (!kept[nkept].mod || !kept[nkept].key) {
        free(kept[nkept].mod), free(kept[nkept].key), free(json);
        return;
    }
    nkept++;
}

static int held_index(const ModRt *m, const char *key) {
    for (int i = 0; i < m->nkept; i++)
        if (!strcmp(m->kept[i].key, key)) return i;
    return -1;
}

lsapi_status lsapi_impl_dev_keep(lsapi_ctx *ctx, lsapi_str key, lsapi_callback init, lsapi_json *out) {
    ModRt *m = ctx->mod;
    static char *copy;   /* (the kept JSON handed out: valid until the next call) */
    *out = (lsapi_json){"null", 4};
    if (key.len < 1 || key.len > KEEP_KEY_BYTES || memchr(key.ptr, 0, key.len)) {
        modrt_message(ctx, "a key is 1 to %d bytes of text (this one is %zu)", KEEP_KEY_BYTES, key.len);
        return LSAPI_E_ARGUMENT;
    }
    char *k = (char *)malloc(key.len + 1);
    if (!k) {
        modrt_message(ctx, "out of memory");
        return LSAPI_E_LIMIT;
    }
    memcpy(k, key.ptr, key.len);
    k[key.len] = 0;
    /* (keep_key is set only as the call returns, just before the bindings take it (modrt_dev_kept): an init that calls
       dev.keep itself takes its own key in between, and this one is not lost) */
#define DONE(status) (free(keep_key), keep_key = k, (status))
    if (held_index(m, k) >= 0) return DONE(LSAPI_OK);   /* (this instance's own: modrt_dev_kept hands back the same object) */
    if (m->nkept >= KEEP_KEYS) {
        free(k);
        modrt_message(ctx, "a mod may keep %d values", KEEP_KEYS);
        return LSAPI_E_LIMIT;
    }
    const Kept *was = kept_find(m->id, k);
    if (was) {   /* (a reload's: the value as the last instance held it) */
        free(copy);
        copy = strdup(was->json);
        if (!copy) {
            free(k);
            modrt_message(ctx, "out of memory");
            return LSAPI_E_LIMIT;
        }
        *out = (lsapi_json){copy, strlen(copy)};
        return DONE(LSAPI_OK);
    }
    lsapi_str made;
    const lsapi_status st = lsapi_host_callback_call(ctx, init, &made);
    if (st != LSAPI_OK) {   /* (init threw, or gave what is not a value) */
        free(k);
        return st;
    }
    *out = made;
    return DONE(LSAPI_OK);
#undef DONE
}

JSValue modrt_dev_kept(ModRt *m, JSValue out) {
    char *key = keep_key;
    keep_key = NULL;
    if (!key) return out;
    const int at = held_index(m, key);
    if (at >= 0) {
        free(key);
        JS_FreeValue(m->cx, out);
        return JS_DupValue(m->cx, m->kept[at].value);
    }
    ModRtKept *grown = (ModRtKept *)realloc(m->kept, sizeof *grown * (size_t)(m->nkept + 1));
    if (!grown) {   /* (not kept for a reload: it is still handed out) */
        free(key);
        return out;
    }
    m->kept = grown;
    m->kept[m->nkept++] = (ModRtKept){key, JS_DupValue(m->cx, out)};
    return out;
}

lsapi_status lsapi_impl_dev_enabled(lsapi_ctx *ctx, bool *out) {
    (void)ctx;
    *out = modrt_dev_mode() != 0;
    return LSAPI_OK;
}

/* The values the mod holds taken as JSON for its next instance (main thread; under a short deadline: a getter is the mod's
   code) */
static void take_kept(ModRt *m) {
    for (int i = 0; i < m->nkept; i++) {
        char *text = NULL, why[200] = "";
        size_t len = 0;
        JS_UpdateStackTop(m->rt);
        int64_t saved[2];
        modrt_deadline_in(m, MODRT_CALLBACK_NS, saved);
        m->depth++;
        const int ok = modrt_value_json(m, m->kept[i].value, &text, &len, why, sizeof why);
        m->depth--;
        modrt_deadline_restore(m, saved);
        m->interrupted = 0;
        if (ok < 0) {
            JS_FreeValue(m->cx, JS_GetException(m->cx));
            snprintf(why, sizeof why, "it threw or ran out of time while it was read");
        }
        if (ok > 0) kept_put(m->id, m->kept[i].key, text);
        else hos_log_at(MODRT_LOG_WARN, "script runtime: %s: dev.keep(\"%s\") is not kept across the reload (%s): the next "
                        "instance gets its last copy, or init's", m->id, m->kept[i].key, why);
    }
}

/* ---- the watched folders ---- */

typedef struct {
    char id[136];
    char root[1024];
    char entry_top[64];   /* the entry's top folder ("src" for "src/main.js"): watched even when it is src or test */
    uint64_t sig;         /* the hash of its files the last walk found */
    int has_sig;
    int64_t changed_at;   /* the walk that found a change (hos_now_ns), 0 none waiting */
    int stable;           /* a walk after that change found the same files again: the build is done writing */
    int asked;            /* a reload asked for (the overlay's key) */
} Watched;
static Watched watched[WATCHED];
static int nwatched;
static char wlock;
static int thread_started;
static Watched content_watched[WATCHED];   /* (longshot) the folders of mods whose files the start serves: id unused */
static int ncontent_watched;
static ModRtFilesChanged *content_changed;  /* host/mods.c hos_mods_hot */
static int content_phase;

static void wtake(void) { while (__atomic_test_and_set(&wlock, __ATOMIC_ACQUIRE)) {} }
static void wgive(void) { __atomic_clear(&wlock, __ATOMIC_RELEASE); }

static void mix(uint64_t *h, const void *p, size_t n) {
    for (size_t i = 0; i < n; i++) *h = (*h ^ ((const unsigned char *)p)[i]) * 0x100000001b3ULL;
}

/* The folder's files hashed into h, in the order the system lists them (each folder's sorted by the hash being order-free:
   every entry's own hash is added, not mixed in turn) */
static void walk(const char *dir, const char *rel, int depth, uint64_t *h, int *files, const char *entry_top, int limit) {
    if (depth > WALK_DEPTH || *files >= limit) return;
    char pattern[1100];
    if (snprintf(pattern, sizeof pattern, "%s/*", dir) >= (int)sizeof pattern) return;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pattern, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        const char *n = fd.cFileName;
        if (n[0] == '.' || (!depth && strcmp(n, entry_top) &&
                            (!strcmp(n, "node_modules") || !strcmp(n, "src") || !strcmp(n, "test"))))
            continue;
        char path[1100], sub[600];
        if (snprintf(path, sizeof path, "%s/%s", dir, n) >= (int)sizeof path ||
            snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "/" : "", n) >= (int)sizeof sub)
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) walk(path, sub, depth + 1, h, files, entry_top, limit);
            continue;
        }
        uint64_t e = 0xcbf29ce484222325ULL;
        mix(&e, sub, strlen(sub) + 1);
        mix(&e, &fd.nFileSizeLow, sizeof fd.nFileSizeLow);
        mix(&e, &fd.nFileSizeHigh, sizeof fd.nFileSizeHigh);
        mix(&e, &fd.ftLastWriteTime, sizeof fd.ftLastWriteTime);
        *h += e;
        ++*files;
    } while (*files < limit && FindNextFileA(f, &fd));
    FindClose(f);
}

/* (under the lock) a walk's hash: a change starts the wait, and the wait is over only when a later walk finds the same files
   again (two walks alike: a build still writing changes the hash each walk) and the folder has been quiet QUIET_NS */
static void watch_saw(Watched *w, uint64_t h, int64_t now) {
    if (w->has_sig && w->sig != h) w->changed_at = now, w->stable = 0;
    else if (w->changed_at && w->has_sig) w->stable = 1;
    w->sig = h, w->has_sig = 1;
}
static int watch_due(const Watched *w, int64_t now) { return w->changed_at && w->stable && now - w->changed_at >= QUIET_NS; }

static DWORD WINAPI watch_main(void *arg) {
    (void)arg;
    SetThreadDescription(GetCurrentThread(), L"lsmod-dev");
    for (;;) {
        Sleep(POLL_MS);
        for (int i = 0;; i++) {
            char id[136], root[1024], top[64];
            wtake();
            const int have = i < nwatched;
            if (have)
                snprintf(id, sizeof id, "%s", watched[i].id), snprintf(root, sizeof root, "%s", watched[i].root),
                    snprintf(top, sizeof top, "%s", watched[i].entry_top);
            wgive();
            if (!have) break;
            uint64_t h = 0;
            int files = 0;
            walk(root, "", 0, &h, &files, top, WALK_FILES);
            wtake();
            for (int k = 0; k < nwatched; k++)   /* (found again by id: the list may have changed during the walk) */
                if (!strcmp(watched[k].id, id)) watch_saw(&watched[k], h, hos_now_ns());
            wgive();
        }
        for (int i = 0;; i++) {   /* (longshot) the content folders: the list only grows, at the start */
            char root[1024];
            wtake();
            const int have = i < ncontent_watched;
            if (have) snprintf(root, sizeof root, "%s", content_watched[i].root);
            wgive();
            if (!have) break;
            uint64_t h = 0;
            int files = 0;
            walk(root, "", 0, &h, &files, "", CONTENT_FILES);
            wtake();
            watch_saw(&content_watched[i], h, hos_now_ns());
            wgive();
        }
    }
    return 0;
}

static void start_thread(void) {
    HANDLE t = CreateThread(NULL, 256u << 10, watch_main, NULL, 0, NULL);
    if (t) CloseHandle(t);
    else hos_log_at(MODRT_LOG_WARN, "script runtime: dev mode: the thread that watches the mods' folders could not be "
                    "made: no mod reloads by itself");
}

/* (longshot) the acquire phase, main thread: the content folders due handed to host/mods.c, once a frame at most */
static void content_frame(void *user, uint64_t frame) {
    (void)user, (void)frame;
    const int64_t now = hos_now_ns();
    static char due[WATCHED][1024];
    const char *roots[WATCHED];
    int n = 0;
    wtake();
    for (int i = 0; i < ncontent_watched; i++) {
        Watched *w = &content_watched[i];
        if (!watch_due(w, now)) continue;
        snprintf(due[n], sizeof due[n], "%s", w->root);
        roots[n] = due[n], n++;
        w->changed_at = 0, w->stable = 0;
    }
    ModRtFilesChanged *fn = content_changed;
    wgive();
    if (n && fn) fn(roots, n);
}

void modrt_dev_content(const char *root, ModRtFilesChanged *changed) {
    if (!modrt_dev_mode() || !root || !changed) return;
    wtake();
    int at = -1;
    for (int i = 0; i < ncontent_watched && at < 0; i++)
        if (!strcmp(content_watched[i].root, root)) at = i;
    if (at < 0 && ncontent_watched < WATCHED) {
        Watched *w = &content_watched[ncontent_watched++];
        memset(w, 0, sizeof *w);
        snprintf(w->root, sizeof w->root, "%s", root);
        for (char *c = w->root; *c; c++)
            if (*c == '\\') *c = '/';
    }
    content_changed = changed;
    const int start = !thread_started, phase = !content_phase;
    thread_started = 1, content_phase = 1;
    wgive();
    if (start) start_thread();
    /* (order 30: the engine's range, host/game/phases.h; 0 when the phase's table is full: no rebuild, said) */
    if (phase && !game_phase_add(GAME_PHASE_ACQUIRE, 30, content_frame, NULL))
        hos_log_at(MODRT_LOG_WARN, "mods: dev mode: no frame phase for the rebuild of changed files: they apply at the next start");
    if (phase) hos_log_at(MODRT_LOG_INFO, "mods: dev mode: a changed file of a mod's romfs, patches or content module is "
                          "rebuilt while the game runs, and served from its next load");
}

void modrt_dev_watch(const char *id, const char *root, const char *entry) {
    if (!modrt_dev_mode()) return;
    wtake();
    int at = -1;
    for (int i = 0; i < nwatched && at < 0; i++)
        if (!strcmp(watched[i].id, id)) at = i;
    if (!root) {
        if (at >= 0) memmove(&watched[at], &watched[at + 1], sizeof *watched * (size_t)(nwatched-- - at - 1));
    } else if (at < 0 && nwatched < WATCHED) {
        Watched *w = &watched[nwatched++];
        memset(w, 0, sizeof *w);
        snprintf(w->id, sizeof w->id, "%s", id);
        snprintf(w->root, sizeof w->root, "%s", root);
        const char *slash = entry ? strpbrk(entry, "/\\") : NULL;
        if (slash && (size_t)(slash - entry) < sizeof w->entry_top)
            memcpy(w->entry_top, entry, (size_t)(slash - entry)), w->entry_top[slash - entry] = 0;
        for (char *c = w->root; *c; c++)
            if (*c == '\\') *c = '/';
    }
    const int start = root && !thread_started;
    if (start) thread_started = 1;
    wgive();
    if (start) start_thread();
    if (root) {
        static int said;
        if (!said) said = 1, hos_log_at(MODRT_LOG_INFO, "script runtime: dev mode: a script mod that is a folder reloads when its files change");
    }
}

int modrt_dev_request(const char *id) {
    if (!modrt_dev_mode()) return 0;
    wtake();
    int found = 0;
    for (int i = 0; i < nwatched; i++)
        if (!strcmp(watched[i].id, id)) watched[i].asked = 1, found = 1;
    wgive();
    return found;
}

/* ---- reloading (main thread, at the acquire phase) ---- */

static void inspector_look(void);

void modrt_dev_frame(void) {
    if (modrt_dev_mode()) inspector_look();
    if (!modrt_dev_mode() || !__atomic_load_n(&nwatched, __ATOMIC_RELAXED)) return;   /* (the list itself is read under its lock) */
    const int64_t now = hos_now_ns();
    char due[WATCHED][136];
    int reasons[WATCHED], ndue = 0;
    wtake();
    for (int i = 0; i < nwatched; i++) {
        Watched *w = &watched[i];
        const int files = watch_due(w, now);
        if (!files && !w->asked) continue;
        snprintf(due[ndue], sizeof due[ndue], "%s", w->id);
        reasons[ndue++] = files ? LSAPI_RELOAD_REASON_FILES : LSAPI_RELOAD_REASON_REQUEST;
        w->changed_at = 0, w->asked = 0, w->stable = 0;
    }
    wgive();
    for (int i = 0; i < ndue; i++) {
        ModRt *m = modrt_running_find(due[i]);
        if (!m || m->stopped) {   /* (no instance runs: its entry failed, or it stopped or faulted out; it starts again) */
            if (!m && modrt_rows_restart(due[i]))
                hos_log_at(MODRT_LOG_INFO, "script runtime: %s: starting again (%s)", due[i],
                           reasons[i] == LSAPI_RELOAD_REASON_FILES ? "its files changed" : "asked for");
            continue;
        }
        const lsapi_reloading e = {(lsapi_reload_reason)reasons[i]};
        lsapi_fire_dev_reloading(&m->api, &e);   /* (the old instance's last callback) */
        modrt_writes_drop(m->id);   /* (what that listener asked to write goes with it, as at a stop) */
        if (m->stopped) continue;   /* (it faulted its way out: it stays stopped, and starts again at its next change) */
        take_kept(m);
        m->reloading = 1;
        snprintf(m->stop_why, sizeof m->stop_why, "reloading (%s)", reasons[i] == LSAPI_RELOAD_REASON_FILES
                                                                       ? "its files changed" : "asked for");
        __atomic_store_n(&m->stopped, 1, __ATOMIC_RELEASE);
        hos_log_at(MODRT_LOG_INFO, "script runtime: %s: %s", m->id, m->stop_why);
    }
}

/* ---- the dev overlay (the menu's thread: what the loader published at the last frame's end) ---- */

/* (longshot) the built-in mod inspector (modapi/system/mod-inspector) runs, its window on F8: it shows what the overlay
   shows and more, so the overlay gives plain F8 up (with its "open" keybind elsewhere the overlay keeps F8). Shift+F8 stays
   the overlay's, reloading every folder mod (an action on F8 is not held while Shift is: input.c). Looked at on the main
   thread, twice a second in dev mode (the keybind's value is the settings' and its manifest's), read by the menu's: modrt_dev
   with k -1 */
static int inspector_f8;   /* (__atomic) */
static void inspector_look(void) {
    static int countdown;
    if (--countdown > 0) return;
    countdown = 30;
    static const char *const id = "system/mod-inspector";
    char key[64], pad[64];
    const int has = modrt_runs(id) && modrt_keybind_setting(id, "open", key, sizeof key, pad, sizeof pad) == 1 &&
                    !strcmp(key, "F8");
    __atomic_store_n(&inspector_f8, has, __ATOMIC_RELAXED);
}

/* (longshot) a native mod's time on its row (native.c's, through inspect.c's modrt_native_stats): 1 when it has native code */
static int dev_native(const char *id, MkwVkModDev *out) {
    int (*const nstats)(const char *, ModRtNativeStats *) = __atomic_load_n(&modrt_native_stats, __ATOMIC_ACQUIRE);
    ModRtNativeStats ns;
    if (!nstats || !nstats(id, &ns)) return 0;
    out->native = 1;
    out->native_ms = (double)ns.frame_ns / 1e6, out->native_avg_ms = (double)ns.average_ns / 1e6;
    out->native_max_ms = (double)ns.max_ns / 1e6, out->native_sites_ms = (double)ns.sites_ns / 1e6;
    return 1;
}

int modrt_dev(int k, MkwVkModDev *out) {
    if (!modrt_dev_mode()) return -1;
    if (k < 0) return __atomic_load_n(&inspector_f8, __ATOMIC_RELAXED) ? 1 : 0;   /* (plain F8 is the inspector's) */
    static char id[136], err[200];
    ModRtStats st;
    int folder = 0;
    if (!modrt_stats(k, id, sizeof id, &st, &folder)) {
        /* (past the running scripts: the native mods that run no script, in their order; their time alone) */
        int scripts = 0;
        while (modrt_stats(scripts, id, sizeof id, &st, &folder)) scripts++;
        const char *(*const at)(int) = __atomic_load_n(&modrt_native_at, __ATOMIC_ACQUIRE);
        for (int i = 0, seen = scripts; at && at(i); i++) {
            const char *nid = at(i);
            int has_script = 0;
            for (int j = 0; nid[0] && j < scripts && !has_script; j++)
                has_script = modrt_stats(j, id, sizeof id, &st, &folder) && !strcmp(id, nid);
            if (!nid[0] || has_script || seen++ != k) continue;
            memset(out, 0, sizeof *out);
            snprintf(id, sizeof id, "%s", nid);
            err[0] = 0;
            out->id = id, out->last_error = err;
            return dev_native(id, out);
        }
        return 0;
    }
    snprintf(err, sizeof err, "%s", st.last_error);
    memset(out, 0, sizeof *out);
    out->id = id;
    out->script = 1;
    out->frame_ms = (double)st.frame_ns / 1e6, out->frame_avg_ms = (double)st.frame_avg_ns / 1e6;
    out->frame_max_ms = (double)st.frame_max_ns / 1e6;
    out->heap_kb = (double)st.heap / 1024.0;
    out->subs = st.subs, out->faults = st.faults;
    out->last_error = err;
    out->folder = folder;
    dev_native(id, out);
    return 1;
}

void modrt_reload(int k) {
    if (!modrt_dev_mode()) return;
    if (k < 0) {   /* (every watched folder mod: running, failed or stopped) */
        wtake();
        for (int i = 0; i < nwatched; i++) watched[i].asked = 1;
        wgive();
        return;
    }
    char id[136];
    ModRtStats st;
    int folder = 0;
    if (modrt_stats(k, id, sizeof id, &st, &folder)) modrt_dev_request(id);
}
