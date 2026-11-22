/* (longshot) Hot reload, on for every player (Modding API spec 7.6): the mods folder and mods.json watched while the game
   runs, and what changed applied without a restart where it can be. HOS_MODS_WATCH=0 turns it off (an A/B switch,
   gpu/vk/switches.def), =poll walks instead of asking the system. The mod inspector's Reload asks for a folder mod's reload
   (modrt_watch_request) and Shift+F8 for every one's (modrt_watch_all), with the watching off too; dev mode
   (host/modapi/dev.c) is dev.enabled() alone.

   One thread, "lsmod-watch", started at the end of host/mods.c's start, with no mods too (hot_begin_empty: a mod the
   launcher adds later is found; gate 5 allows this one thread, idle: scripts/parity_gates.py IDLE_THREAD), waits on the
   system's change notices (host/mod_watch.h: inotify, or ReadDirectoryChangesW) for the mods folder and mods.json's
   folder, and sleeps while nothing changes: no wake-ups, no walks. A notice is placed by its path:
     - in a folder whose script runs (modrt_watch_script): that mod's reload, once the folder has been quiet QUIET_NS and a
       walk of its files (not node_modules, test or '.' names at its top, nor src unless it holds the entry) finds them
       changed: an editor's or a build's several writes make one reload;
     - in the romfs/ or patches/ of a folder whose files the start serves (modrt_watch_content), or anywhere in one with a
       content module: the file layers rebuilt (host/mods.c hos_mods_hot), applied from the next load of a file;
     - anything else (a mod folder made, moved in or deleted, a package dropped or changed, a mod's mod.json, exefs/,
       native/, sites.toml or cheats/): the mods folder looked at again (host/mods.c's rescan), which lists a new mod,
       starts it when it can, stops and marks a removed one, and says "restart needed" for what a start makes;
     - mods.json (the launcher's switches): read again, its switches applied where they take effect at once.
   Lost notices (MOD_WATCH_OVERFLOW) are a look at everything once. Where notices cannot be had, every POLL_MS the thread
   walks what it would have been told of instead (the folders' hashes, host/mods.c's shape of the mods folder, the list's
   size and time).

   All of it is applied on the main thread at the acquire phase: the files, the rescan and the list at order 30 (files_frame,
   added at the start), a script's reload after the frame's events (modrt_watch_reloads, from the loader's update phase).
   Nothing changes while the co-op room holds the mods (modrt_hot_hold): what came waits, and is applied when it lets go.

   A reload: the mod gets dev.reloading, the values it gave dev.keep are taken as JSON (a value that cannot be is logged
   and keeps its last copy), and it is stopped for a reload: everything it made ends (subscriptions, callbacks, timers, its
   UI), its runtime is freed at the reap, and the loader starts it again at the next frame, its entry module run afresh in
   a new interpreter, whose dev.keep hands back those values. Storage and settings are on the disk and in memory,
   untouched. The log says "script runtime: <id>: reloading (...)" and then "script runtime: started ...". */
#include "modrt_internal.h"
#include "modrt.h"
#include "game/phases.h"
#include "../mod_watch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FOLDERS 256              /* folders watched at once (script mods and mods whose files the start serves) */
#define WALK_FILES 4096          /* files hashed in a script mod's folder, at most */
#define CONTENT_FILES (1 << 17)  /* (a content folder, walked only where notices cannot be had: a texture mod's has thousands) */
#define QUIET_NS 300000000LL     /* a change is applied once its folder has been quiet this long */
#define POLL_MS 2000             /* the walk where notices cannot be had */
#define MAX_DIRS 8192            /* folders inotify watches one by one, past which the mods folder is walked */
#define ASKED 32

int modrt_watch_mode(void) {
    static int mode = -1;
    if (mode < 0) {
        const char *v = getenv("HOS_MODS_WATCH");
        mode = v && !strcmp(v, "0") ? 0 : v && !strcmp(v, "poll") ? 2 : 1;
    }
    return mode;
}
int modrt_watch_on(void) { return modrt_watch_mode() != 0; }

typedef struct {
    char root[1024];      /* as given, '/' between */
    char rel[1024];       /* under the mods folder ('/' between); "" with outside set */
    int outside;          /* not under the mods folder: no notices, walked every POLL_MS */
    char id[136];         /* the script mod that runs from it, "" none */
    char entry_top[64];   /* its entry's top folder ("src" for "src/main.ts"): watched even when it is src or test */
    int content;          /* host/mods.c serves files of it (its romfs, patches, content module) */
    int content_module;   /* (content) a content module's: any file of it may be its scripts' */
    uint64_t sig, csig;   /* its script files' hash at the last reload or start; (walked) its files' */
    int has_sig, has_csig;
    uint64_t seen, cseen; /* (walked) the last walk's, when it differs: a change is due when two walks agree */
    int64_t script_at, content_at;   /* the last notice for it (hos_now_ns), 0 none waiting */
    int script_due, content_due;
} Folder;

static Folder folders[FOLDERS];
static int nfolders;
static char wlock;
static char mods_root[1024], list_path[1024];
static ModWatch *watch;
static int started;
static int64_t root_at, list_at;
static int root_due, list_due;
static int files_due, scripts_due;   /* (__atomic: the frames' one load) */
static char asked[ASKED][136];       /* reloads asked for by id (the inspector's Reload, Shift+F8, a package that changed) */
static int nasked;
static int held;                     /* (__atomic) modrt_hot_hold */
static ModRtWatchChanged *changed_fn;
static ModRtWatchShape *shape_fn;
static uint64_t list_sig, shape_sig;
static int has_list_sig, has_shape_sig;

static void wtake(void) { while (__atomic_test_and_set(&wlock, __ATOMIC_ACQUIRE)) {} }
static void wgive(void) { __atomic_clear(&wlock, __ATOMIC_RELEASE); }

static void slashes(char *s) {
    for (; *s; s++)
        if (*s == '\\') *s = '/';
}

/* (under the lock) the due flags the frames look at, from the folders' */
static void publish(void) {
    int files = root_due || list_due, scripts = nasked > 0;
    for (int i = 0; i < nfolders; i++) files |= folders[i].content_due, scripts |= folders[i].script_due;
    __atomic_store_n(&files_due, files, __ATOMIC_RELEASE);
    __atomic_store_n(&scripts_due, scripts, __ATOMIC_RELEASE);
}

/* ---- the walk (host/mod_watch.c: UTF-8 paths, the W functions on Windows) ---- */

static uint64_t folder_hash(const char *root, const char *entry_top, int limit) {
    return mod_watch_hash(root, entry_top, limit);
}

/* ---- the notices, on the thread ---- */

static int same_char(char a, char b) {
#ifdef _WIN32
    if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
#endif
    return a == b;
}
/* rel under prefix (a folder's rel): what follows it ("" the folder itself), NULL not under it */
static const char *under(const char *rel, const char *prefix) {
    size_t i = 0;
    for (; prefix[i]; i++)
        if (!same_char(rel[i], prefix[i])) return NULL;
    if (rel[i] == 0) return rel + i;
    return rel[i] == '/' ? rel + i + 1 : NULL;
}
static int first_is(const char *sub, const char *name) {
    const size_t n = strlen(name);
    for (size_t i = 0; i < n; i++)
        if (!same_char(sub[i], name[i])) return 0;
    return sub[n] == 0 || sub[n] == '/';
}
/* what a start makes of a mod folder: a change there is the rescan's (mod.json, code, cheats) */
static int start_part(const char *sub) {
    return first_is(sub, "mod.json") || first_is(sub, "exefs") || first_is(sub, "native") || first_is(sub, "sites.toml") ||
           first_is(sub, "cheats");
}

/* (under the lock) one notice: placed by its path */
static void notice(void *user, int what, const char *rel) {
    (void)user;
    const int64_t now = hos_now_ns();
    if (what == MOD_WATCH_LIST) {
        list_at = now;
        return;
    }
    if (what == MOD_WATCH_OVERFLOW) {   /* (lost notices: everything looked at again) */
        root_at = list_at = now;
        for (int i = 0; i < nfolders; i++) {
            if (folders[i].id[0]) folders[i].script_at = now;
            if (folders[i].content) folders[i].content_at = now;
        }
        return;
    }
    Folder *f = NULL;
    const char *sub = NULL;
    for (int i = 0; i < nfolders; i++) {   /* (the deepest folder it is under: a mod in a mod's folder is its own) */
        if (folders[i].outside) continue;
        const char *s = under(rel, folders[i].rel);
        if (s && (!f || strlen(folders[i].rel) > strlen(f->rel))) f = &folders[i], sub = s;
    }
    if (!f || !*sub || start_part(sub)) root_at = now;   /* (a folder made, moved or gone, or what a start makes) */
    if (!f) return;
    if (f->id[0] && (!*sub || !start_part(sub))) f->script_at = now;
    if (f->content && (!*sub || first_is(sub, "romfs") || first_is(sub, "patches") || (f->content_module && !start_part(sub))))
        f->content_at = now;
}
/* (the notices are placed under the lock: the folders' list is the main thread's too) */
static void notice_locked(void *user, int what, const char *rel) {
    wtake();
    notice(user, what, rel);
    wgive();
}

/* (the thread, the lock not held) what has been quiet long enough, made due: a script folder walked to see that its files
   changed; where notices cannot be had, everything walked every POLL_MS. Returns the ms to the next look, -1 none */
static int settle(int walk_all) {
    const int64_t now = hos_now_ns();
    int64_t next = -1;
    ModWatchStats st;
    mod_watch_stats(watch, &st);
    const int walk_root = walk_all && !st.root_notify, walk_list = walk_all && !st.list_notify;
    for (int i = 0;; i++) {
        char root[1024], top[64];
        int script = 0, content = 0, outside = 0, polled_content = 0;
        wtake();
        const int have = i < nfolders;
        if (have) {
            Folder *f = &folders[i];
            outside = f->outside;
            const int walked = (walk_root || (walk_all && outside));
            if (walked && f->id[0]) f->script_at = f->script_at ? f->script_at : now - QUIET_NS;
            script = f->id[0] && ((f->script_at && now - f->script_at >= QUIET_NS) || !f->has_sig);
            content = f->content && f->content_at && now - f->content_at >= QUIET_NS;
            polled_content = f->content && walked;
            if (f->id[0] && f->script_at && !script) {
                const int64_t at = f->script_at + QUIET_NS;
                next = next < 0 || at < next ? at : next;
            }
            if (f->content && f->content_at && !content) {
                const int64_t at = f->content_at + QUIET_NS;
                next = next < 0 || at < next ? at : next;
            }
            if (content) f->content_at = 0, f->content_due = 1;
            memcpy(root, f->root, sizeof root), memcpy(top, f->entry_top, sizeof top);
        }
        wgive();
        if (!have) break;
        if (script) {   /* (walked outside the lock; the folder found again by its root: the list may have changed) */
            const uint64_t h = folder_hash(root, top, WALK_FILES);
            wtake();
            for (int k = 0; k < nfolders; k++) {
                Folder *f = &folders[k];
                if (strcmp(f->root, root) || !f->id[0]) continue;
                f->script_at = 0;
                if (!f->has_sig) f->sig = h, f->has_sig = 1;   /* (its first walk: what it started with) */
                else if (h != f->sig) {
                    if (walk_root || f->outside) {   /* (walked: two walks alike, or a build still writing reloads twice) */
                        if (h == f->seen) f->sig = h, f->script_due = 1;
                        else f->seen = h;
                    } else {
                        f->sig = h, f->script_due = 1;
                    }
                }
            }
            wgive();
        }
        if (polled_content) {
            const uint64_t h = folder_hash(root, NULL, CONTENT_FILES);
            wtake();
            for (int k = 0; k < nfolders; k++) {
                Folder *f = &folders[k];
                if (strcmp(f->root, root) || !f->content) continue;
                if (!f->has_csig) f->csig = h, f->has_csig = 1;
                else if (h != f->csig) {
                    if (h == f->cseen) f->csig = h, f->content_due = 1;
                    else f->cseen = h;
                }
            }
            wgive();
        }
    }
    if (walk_root && shape_fn) {   /* (the mods folder's shape: its mods, their manifests, code and packages) */
        const uint64_t h = shape_fn(mods_root);
        wtake();
        if (has_shape_sig && h != shape_sig) root_due = 1;
        shape_sig = h, has_shape_sig = 1;
        wgive();
    }
    if (walk_list) {
        const uint64_t h = list_path[0] ? mod_watch_file_sig(list_path) : 0;
        wtake();
        if (has_list_sig && h != list_sig) list_due = 1;
        list_sig = h, has_list_sig = 1;
        wgive();
    }
    wtake();
    if (root_at && now - root_at >= QUIET_NS) root_at = 0, root_due = 1;
    if (list_at && now - list_at >= QUIET_NS) list_at = 0, list_due = 1;
    if (root_at) next = next < 0 || root_at + QUIET_NS < next ? root_at + QUIET_NS : next;
    if (list_at) next = next < 0 || list_at + QUIET_NS < next ? list_at + QUIET_NS : next;
    publish();
    wgive();
    if (next < 0) return -1;
    const int64_t ms = (next - now) / 1000000 + 1;
    return ms < 1 ? 1 : ms > 60000 ? 60000 : (int)ms;
}

static int needs_walk(void) {
    ModWatchStats st;
    mod_watch_stats(watch, &st);
    int outside = 0;
    wtake();
    for (int i = 0; i < nfolders; i++) outside |= folders[i].outside;
    wgive();
    return !st.root_notify || !st.list_notify || outside;
}

static void watch_main(void *arg) {
    (void)arg;
    int64_t last_walk = hos_now_ns();
    settle(1);
    for (int timeout = -1;;) {
        const int walks = needs_walk();
        if (walks) {   /* (no notices for some of it: walked every POLL_MS) */
            const int64_t due = last_walk + POLL_MS * 1000000LL - hos_now_ns();
            const int ms = due <= 0 ? 0 : (int)(due / 1000000) + 1;
            timeout = timeout < 0 || ms < timeout ? ms : timeout;
        }
        mod_watch_wait(watch, timeout, notice_locked, NULL);
        const int walk_all = walks && hos_now_ns() - last_walk >= POLL_MS * 1000000LL;
        if (walk_all) last_walk = hos_now_ns();
        timeout = settle(walk_all);
    }
}

/* ---- the main thread ---- */

/* the acquire phase (order 30): what host/mods.c rebuilds, looks at again or reads again, once a frame at most */
static void files_frame(void *user, uint64_t frame) {
    (void)user, (void)frame;
    if (!__atomic_load_n(&files_due, __ATOMIC_ACQUIRE)) return;
    if (__atomic_load_n(&held, __ATOMIC_ACQUIRE) > 0) return;   /* (the co-op room's: applied when it lets go) */
    static char due[FOLDERS][1024];
    const char *roots[FOLDERS];
    int n = 0;
    wtake();
    const int list = list_due, root = root_due;
    list_due = root_due = 0;
    for (int i = 0; i < nfolders; i++) {
        Folder *f = &folders[i];
        if (!f->content_due) continue;
        f->content_due = 0;
        memcpy(due[n], f->root, sizeof due[n]);
        roots[n] = due[n], n++;
    }
    publish();
    ModRtWatchChanged *fn = changed_fn;
    wgive();
    if (fn && (list || root || n)) fn(list, root, roots, n);
}

int modrt_watch_start(const char *root, const char *list_file, ModRtWatchChanged *changed, ModRtWatchShape *shape) {
    if (!modrt_watch_on() || started) return 0;
    snprintf(mods_root, sizeof mods_root, "%s", root ? root : "");
    snprintf(list_path, sizeof list_path, "%s", list_file ? list_file : "");
    slashes(mods_root), slashes(list_path);
    size_t n = strlen(mods_root);
    while (n > 1 && mods_root[n - 1] == '/') mods_root[--n] = 0;
    watch = mod_watch_open(mods_root, list_path[0] ? list_path : NULL, MAX_DIRS, modrt_watch_mode() == 2);
    if (!watch) return 0;
    ModWatchStats st;
    mod_watch_stats(watch, &st);
    wtake();
    changed_fn = changed, shape_fn = shape;
    for (int i = 0; i < nfolders; i++) {   /* (folders given before the start: placed now) */
        const char *s = under(folders[i].root, mods_root);
        folders[i].outside = !s || !*s;
        snprintf(folders[i].rel, sizeof folders[i].rel, "%s", s && *s ? s : "");
    }
    started = 1;
    wgive();
    /* (the phase first, order 30: the engine's range, host/game/phases.h; 0 when the phase's table is full. Then the
       thread. Watching is on only with both: a thread with no phase finds changes nothing applies, a phase with no thread
       is never told one. Either missing: what was made is undone (the phase taken off, the watch and its handles closed,
       the folders placed as before a start), the start says no, and a later one may try again) */
    const int phase = game_phase_add(GAME_PHASE_ACQUIRE, 30, files_frame, NULL);
    if (!phase || !mod_watch_thread(watch_main, NULL, "lsmod-watch")) {
        if (phase) game_phase_remove(phase);
        hos_log_at(MODRT_LOG_WARN, phase ? "mods: the thread that watches the mods folder could not be made: what changes "
                   "there waits for the next start" : "mods: no frame phase for what changes in the mods folder: it applies "
                   "at the next start");
        wtake();
        ModWatch *w = watch;
        watch = NULL, started = 0, changed_fn = NULL, shape_fn = NULL;
        for (int i = 0; i < nfolders; i++) folders[i].outside = 0, folders[i].rel[0] = 0;
        wgive();
        mod_watch_close(w);
        return 0;
    }
    hos_log_at(MODRT_LOG_INFO, "mods: watching %s%s%s for changes while the game runs (%s%s)", mods_root,
               list_path[0] ? " and " : "", list_path,
               st.root_notify ? "the system's notices" : "walked every 2 s: the system gives no notices for it",
               st.root_notify && !st.list_notify && list_path[0] ? "; the list walked every 2 s" : "");
    return 1;
}

/* (main thread) the folder of a script mod that runs (root) or none (NULL); and of one whose files the start serves */
static Folder *folder_of(const char *root) {
    char r[1024];
    snprintf(r, sizeof r, "%s", root);
    slashes(r);
    for (int i = 0; i < nfolders; i++)
        if (!strcmp(folders[i].root, r)) return &folders[i];
    if (nfolders == FOLDERS) return NULL;
    Folder *f = &folders[nfolders++];
    memset(f, 0, sizeof *f);
    snprintf(f->root, sizeof f->root, "%s", r);
    const char *s = started ? under(f->root, mods_root) : NULL;
    f->outside = started && (!s || !*s);
    snprintf(f->rel, sizeof f->rel, "%s", s && *s ? s : "");
    return f;
}
static void folder_trim(void) {   /* (folders with nothing watched in them dropped) */
    for (int i = nfolders - 1; i >= 0; i--)
        if (!folders[i].id[0] && !folders[i].content && !folders[i].content_due)
            memmove(&folders[i], &folders[i + 1], sizeof *folders * (size_t)(nfolders-- - i - 1));
}

void modrt_watch_script(const char *id, const char *root, const char *entry) {
    wtake();
    if (!root) {
        for (int i = 0; i < nfolders; i++)
            if (!strcmp(folders[i].id, id)) folders[i].id[0] = 0, folders[i].script_due = 0, folders[i].has_sig = 0;
        folder_trim();
    } else {
        Folder *f = folder_of(root);
        if (f && strcmp(f->id, id)) {
            snprintf(f->id, sizeof f->id, "%s", id);
            f->has_sig = 0, f->script_at = 0, f->script_due = 0;
            const char *slash = entry ? strpbrk(entry, "/\\") : NULL;
            f->entry_top[0] = 0;
            if (slash && (size_t)(slash - entry) < sizeof f->entry_top)
                memcpy(f->entry_top, entry, (size_t)(slash - entry)), f->entry_top[slash - entry] = 0;
        }
    }
    publish();
    ModWatch *w = watch;
    wgive();
    if (w && root) mod_watch_wake(w);   /* (its first walk: what it started with) */
}

void modrt_watch_content(const char *root, int content_module) {
    if (!modrt_watch_on() || !root) return;
    wtake();
    Folder *f = folder_of(root);
    if (f) f->content = 1, f->content_module |= content_module != 0;
    wgive();
}

void modrt_watch_request(const char *id) {
    wtake();
    int at = 0;
    while (at < nasked && strcmp(asked[at], id)) at++;
    if (at == nasked && nasked < ASKED) snprintf(asked[nasked++], sizeof asked[0], "%s", id);
    publish();
    wgive();
}

int modrt_watch_has(const char *id) {
    int found = 0;
    wtake();
    for (int i = 0; i < nfolders && !found; i++) found = !strcmp(folders[i].id, id);
    wgive();
    return found;
}

void modrt_watch_all(void) {
    wtake();
    for (int i = 0; i < nfolders; i++)
        if (folders[i].id[0]) {
            int at = 0;
            while (at < nasked && strcmp(asked[at], folders[i].id)) at++;
            if (at == nasked && nasked < ASKED) snprintf(asked[nasked++], sizeof asked[0], "%s", folders[i].id);
        }
    publish();
    wgive();
}

void modrt_hot_hold(int on) {
    const int now = __atomic_add_fetch(&held, on ? 1 : -1, __ATOMIC_ACQ_REL);
    if (now < 0) __atomic_store_n(&held, 0, __ATOMIC_RELEASE);
    hos_log_at(MODRT_LOG_INFO, "mods: %s", on ? "the co-op room holds the mods: what changes in the mods folder waits until "
               "it lets go" : now <= 0 ? "the co-op room let the mods go: what changed in the mods folder applies now" :
               "the co-op room let go of one hold");
}
int modrt_hot_held(void) { return __atomic_load_n(&held, __ATOMIC_ACQUIRE) > 0; }

void modrt_watch_stats(ModWatchStats *out, int *nfolders_out) {
    mod_watch_stats(watch, out);
    if (nfolders_out) *nfolders_out = nfolders;
}

/* ---- reloading (main thread, at the acquire phase after the frame's events) ---- */

void modrt_watch_reloads(void) {
    if (!__atomic_load_n(&scripts_due, __ATOMIC_ACQUIRE) || modrt_hot_held()) return;
    char due[FOLDERS + ASKED][136];
    int reasons[FOLDERS + ASKED], ndue = 0;
    wtake();
    for (int i = 0; i < nfolders; i++) {
        Folder *f = &folders[i];
        if (!f->script_due || !f->id[0]) continue;
        memcpy(due[ndue], f->id, sizeof due[ndue]);
        reasons[ndue++] = LSAPI_RELOAD_REASON_FILES;
        f->script_due = 0;
    }
    for (int i = 0; i < nasked; i++) {
        int dup = 0;
        for (int k = 0; k < ndue && !dup; k++) dup = !strcmp(due[k], asked[i]);
        if (dup) continue;
        memcpy(due[ndue], asked[i], sizeof due[ndue]);
        reasons[ndue++] = LSAPI_RELOAD_REASON_REQUEST;
    }
    nasked = 0;
    publish();
    wgive();
    for (int i = 0; i < ndue; i++) {
        const char *why = reasons[i] == LSAPI_RELOAD_REASON_FILES ? "its files changed" : "asked for";
        ModRt *m = modrt_running_find(due[i]);
        if (!m || m->stopped) {   /* (no instance runs: its entry failed, or it stopped or faulted out; it starts again) */
            if (!m && modrt_rows_restart(due[i])) hos_log_at(MODRT_LOG_INFO, "script runtime: %s: starting again (%s)", due[i], why);
            continue;
        }
        const lsapi_reloading e = {(lsapi_reload_reason)reasons[i]};
        lsapi_fire_dev_reloading(&m->api, &e);   /* (the old instance's last callback) */
        modrt_writes_drop(m->id);   /* (what that listener asked to write goes with it, as at a stop) */
        if (m->stopped) continue;   /* (it faulted its way out: it stays stopped, and starts again at its next change) */
        modrt_dev_take_kept(m);
        m->reloading = 1;
        snprintf(m->stop_why, sizeof m->stop_why, "reloading (%s)", why);
        __atomic_store_n(&m->stopped, 1, __ATOMIC_RELEASE);
        hos_log_at(MODRT_LOG_INFO, "script runtime: %s: %s", m->id, m->stop_why);
    }
}
