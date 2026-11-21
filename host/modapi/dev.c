/* Dev mode (Modding API spec 7.6, 13): the module "longshot/dev" (keep, enabled, reloading). Dev mode is the game started
   with --mod-dev (`longshot mod run` passes it: modrt_dev_args) or a test run (host/modapi/testing.c); all it changes is
   dev.enabled(). Hot reload is every player's, dev mode or not (host/modapi/watch.c: the folders watched, the reloads, the
   files rebuilt), and so are the mod inspector's Reload of a folder mod (modrt_dev_request), Shift+F8's of every folder
   mod (reload_key) and the mods' debug lines in the log (host/modapi/services.c).

   dev.keep works for every reload, dev mode or not: the values a mod gave it are taken as JSON as it is stopped for a
   reload (modrt_dev_take_kept, from watch.c), and handed back to its next instance's dev.keep. */
#include "modrt_internal.h"
#include "modrt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KEEP_KEYS 256            /* dev.keep's keys a mod may hold */
#define KEEP_KEY_BYTES 256

static int dev_flag;   /* --mod-dev (modrt_dev_args, before any thread), or modrt_dev_set */

void modrt_dev_args(int argc, char **argv) {
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--mod-dev")) dev_flag = 1;
}
void modrt_dev_set(int on) { dev_flag = on != 0; }
int modrt_dev_mode(void) { return dev_flag || modrt_tests_on(); }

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

/* ---- the acquire phase after the frame's events (main thread, loader.c on_update): Shift+F8, and the reloads due (every
   player's: host/modapi/watch.c) ---- */

/* Shift+F8, every player's: a reload of every watched folder mod (running, failed or stopped), on the press. An action on
   F8 is not held while Shift is (host/modapi/input.c), so the mod inspector on F8 does not open with it */
static void reload_key(void) {
    static int was;
    const int down = modrt_game_key_down("F8") > 0 && modrt_game_key_down("Shift") > 0;
    if (down && !was) modrt_watch_all();
    was = down;
}

void modrt_dev_frame(void) {
    reload_key();
    modrt_watch_reloads();
}

/* A reload asked for (the mod inspector's Reload): 1 when the mod is a watched folder mod, dev mode or not */
int modrt_dev_request(const char *id) {
    if (!modrt_watch_has(id)) return 0;
    modrt_watch_request(id);
    return 1;
}
