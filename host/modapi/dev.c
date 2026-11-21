/* Dev mode (Modding API spec 7.6, 13): the module "longshot/dev" (keep, enabled, reloading) and the dev overlay.
   HOS_MODS_DEV=1 turns it on (gpu/vk/switches.def). Hot reload itself is every player's, dev mode or not
   (host/modapi/watch.c: the folders watched, the reloads, the files rebuilt); dev mode adds only its extras: the overlay on
   F8, Shift+F8's reload of every folder mod, the inspector's Reload, dev.enabled() true and the mods' debug lines in the
   log (host/modapi/services.c). With it off nothing here runs past one load of the switch.

   dev.keep works for every reload, dev mode or not: the values a mod gave it are taken as JSON as it is stopped for a
   reload (modrt_dev_take_kept, from watch.c), and handed back to its next instance's dev.keep. */
#include "modrt_internal.h"
#include "modrt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KEEP_KEYS 256            /* dev.keep's keys a mod may hold */
#define KEEP_KEY_BYTES 256

static int dev_flag;   /* (--mod-dev: modrt_dev_args) */

void modrt_dev_args(int argc, char **argv) {
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--mod-dev")) dev_flag = 1;
}

int modrt_dev_mode(void) {
    static int mode = -1;
    if (mode < 0) {
        const char *v = getenv("HOS_MODS_DEV");
        mode = dev_flag || (v && !strcmp(v, "1"));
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
void modrt_dev_take_kept(ModRt *m) {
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

/* ---- the acquire phase after the frame's events (main thread, loader.c on_update): the reloads due (every player's:
   host/modapi/watch.c), and dev mode's look at the inspector's keybind ---- */

static void inspector_look(void);

void modrt_dev_frame(void) {
    if (modrt_dev_mode()) inspector_look();
    modrt_watch_reloads();
}

/* A reload asked for (the dev overlay, the inspector's Reload): 1 when the mod is a watched folder mod */
int modrt_dev_request(const char *id) {
    if (!modrt_dev_mode() || !modrt_watch_has(id)) return 0;
    modrt_watch_request(id);
    return 1;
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
        modrt_watch_all();
        return;
    }
    char id[136];
    ModRtStats st;
    int folder = 0;
    if (modrt_stats(k, id, sizeof id, &st, &folder)) modrt_dev_request(id);
}
