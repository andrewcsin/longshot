/* (longshot) The control bridge's mod commands (host/control.c; docs/dev/reference/control-bridge.md#mods): what `longshot
   mod status`, `reload` and `log` ask a running game. Additive: the bridge advertises them as its "mods" capability.

     modrt_control_start(sink)  the bridge is on (control.c hos_control_start): each mod's log line from now on is given to
                                sink (id, level, text) for `subscribe mod_log`, from any thread (inspect.c's line hook)
     modrt_control_frame        (the main thread, the frame phase GAME_PHASE_ACQUIRE at order 40, added by control.c) the
                                reloads asked for are made, and the mods' list is made again a few times a second
     modrt_control_mods         the last list, as JSON (malloc'd): each mod's id, name, version, state, why, whether it is a
                                system mod, whether it can be reloaded (a watched folder mod), its faults and last fault,
                                and the permission prompt that waits, if any (its mod and kind: never its answer)
     modrt_control_reload(id)   a reload of a folder mod asked for, made at the next frame (the inspector's Reload's)
     modrt_control_logs(id, n)  the mod's last n lines (at most what the inspector keeps), as JSON (malloc'd)

   Nothing here answers a prompt, grants a permission or accepts code: those are the player's alone, in the game's own menu
   (tests/test_control_prompts.py). The bridge's thread calls the last three: they read only what the main thread published
   here under a lock, or the inspector's rings (thread-safe). */
#include "modrt_internal.h"
#include "modrt.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RELOADS 16
#define LIST_EVERY 15   /* frames between two lists */

static char lock;
static void take(void) { while (__atomic_test_and_set(&lock, __ATOMIC_ACQUIRE)) {} }
static void give(void) { __atomic_clear(&lock, __ATOMIC_RELEASE); }

static char *list_json;              /* (lock) the last list */
static char reloads[RELOADS][136];   /* (lock) asked for, not made yet */
static int nreloads;
static void (*sink)(const char *id, const char *level, const char *text);

typedef struct {
    char *p;
    size_t n, cap;
    int bad;
} Text;
static void put(Text *t, const char *fmt, ...) {
    if (t->bad) return;
    for (;;) {
        va_list a;
        va_start(a, fmt);
        const int k = vsnprintf(t->p ? t->p + t->n : NULL, t->p ? t->cap - t->n : 0, fmt, a);
        va_end(a);
        if (k < 0) {
            t->bad = 1;
            return;
        }
        if (t->p && (size_t)k < t->cap - t->n) {
            t->n += (size_t)k;
            return;
        }
        const size_t cap = (t->cap + (size_t)k + 1) * 2;
        char *g = (char *)realloc(t->p, cap);
        if (!g) {
            t->bad = 1;
            return;
        }
        t->p = g, t->cap = cap;
    }
}
static void put_str(Text *t, const char *s) {
    put(t, "\"");
    for (const unsigned char *c = (const unsigned char *)(s ? s : ""); *c && !t->bad; c++) {
        if (*c == '"' || *c == '\\') put(t, "\\%c", *c);
        else if (*c < 0x20 || *c == 0x7f) put(t, "\\u%04x", *c);
        else put(t, "%c", *c);
    }
    put(t, "\"");
}

static const char *state_name(int status) {
    switch (status) {
    case MKWVK_MOD_STATUS_STARTING: return "starting";
    case MKWVK_MOD_STATUS_RUNNING: return "running";
    case MKWVK_MOD_STATUS_WAITING: return "waiting";
    case MKWVK_MOD_STATUS_STOPPED: return "stopped";
    case MKWVK_MOD_STATUS_FAILED: return "failed";
    case MKWVK_MOD_STATUS_NOT_LOADED: return "not-loaded";
    case MKWVK_MOD_STATUS_CANNOT: return "cannot";
    case MKWVK_MOD_STATUS_FILES: return "files";
    default: return "off";
    }
}
static const char *level_name(int level) {
    return level == MODRT_LOG_ERROR ? "error" : level == MODRT_LOG_WARN ? "warn" : level == MODRT_LOG_DEBUG ? "debug" : "info";
}
static const char *kind_name(int kind) {
    return kind == MKWVK_PROMPT_ENABLE ? "enable" : kind == MKWVK_PROMPT_START ? "start" : kind == MKWVK_PROMPT_UPDATE ? "update"
                                                                                                                   : "request";
}

static void on_line(const char *id, int level, const char *text) {
    void (*const s)(const char *, const char *, const char *) = __atomic_load_n(&sink, __ATOMIC_ACQUIRE);
    if (s) s(id, level_name(level), text);
}

void modrt_control_start(void (*line_sink)(const char *id, const char *level, const char *text)) {
    __atomic_store_n(&sink, line_sink, __ATOMIC_RELEASE);
    __atomic_store_n(&modinspect_line_hook, line_sink ? on_line : NULL, __ATOMIC_RELEASE);
}

static char *make_list(void) {
    Text t = {0};
    put(&t, "{\"dev\":%s,\"mods\":[", modrt_dev_mode() ? "true" : "false");
    char version[24], note[400];
    ModRtInspectRow r;
    for (int k = 0; modrt_inspect_row(k, &r, version, sizeof version, note, sizeof note); k++) {
        put(&t, "%s{\"id\":", k ? "," : "");
        put_str(&t, r.id);
        put(&t, ",\"name\":");
        put_str(&t, r.name);
        put(&t, ",\"version\":");
        put_str(&t, r.version);
        put(&t, ",\"state\":\"%s\",\"why\":", state_name(r.status));
        put_str(&t, r.why);
        put(&t, ",\"system\":%s,\"canReload\":%s,\"canRestart\":%s,\"faults\":%d,\"lastFault\":", r.system ? "true" : "false",
            r.can_reload ? "true" : "false", r.can_restart ? "true" : "false", r.faults);
        put_str(&t, r.last_fault);
        put(&t, "}");
    }
    char id[136];
    int kind = 0;
    if (modrt_prompt_waiting(id, sizeof id, &kind)) {
        put(&t, "],\"prompt\":{\"mod\":");
        put_str(&t, id);
        put(&t, ",\"kind\":\"%s\",\"answer\":\"the player's, in the game's menu\"}}", kind_name(kind));
    } else {
        put(&t, "],\"prompt\":null}");
    }
    if (t.bad) {
        free(t.p);
        return NULL;
    }
    return t.p;
}

void modrt_control_frame(void *user, uint64_t frame) {
    (void)user;
    char asked[RELOADS][136];
    take();
    const int n = nreloads;
    memcpy(asked, reloads, sizeof asked);
    nreloads = 0;
    give();
    for (int i = 0; i < n; i++) {
        char version[24], note[400];
        ModRtInspectRow r;
        int done = 0;
        for (int k = 0; !done && modrt_inspect_row(k, &r, version, sizeof version, note, sizeof note); k++)
            if (!strcmp(r.id, asked[i])) done = 1 + (r.can_reload && modrt_dev_request(asked[i]));
        hos_log_at(MODRT_LOG_INFO, "control: %s: %s", asked[i],
                   done == 2 ? "reload asked for" : done ? "not reloaded: it is no folder mod that runs" : "not reloaded: no such mod");
    }
    if (n || frame % LIST_EVERY == 0) {
        char *made = make_list();
        if (made) {
            take();
            free(list_json);
            list_json = made;
            give();
        }
    }
}

static char *copy_of(const char *s) {
    char *c = s ? (char *)malloc(strlen(s) + 1) : NULL;
    if (c) strcpy(c, s);
    return c;
}

char *modrt_control_mods(void) {
    take();
    char *c = copy_of(list_json);
    give();
    return c;
}

int modrt_control_reload(const char *id, char *why, size_t why_cap) {
    if (!id || !id[0] || strlen(id) >= sizeof reloads[0]) return snprintf(why, why_cap, "not a mod's id"), 0;
    take();
    /* (checked against the last list: a mod it does not name, or one it says cannot be reloaded, is refused at once) */
    const char *at = list_json ? strstr(list_json, "{\"id\":\"") : NULL;
    int known = 0, can = 0;
    char key[160];
    snprintf(key, sizeof key, "{\"id\":\"%s\",", id);
    if (at && (at = strstr(list_json, key))) {
        known = 1;
        const char *end = strchr(at + 1, '}');
        const char *flag = strstr(at, "\"canReload\":true");
        can = flag && end && flag < end;
    }
    int queued = 0;
    if (known && can && nreloads < RELOADS) snprintf(reloads[nreloads++], sizeof reloads[0], "%s", id), queued = 1;
    give();
    if (!list_json && !known) return snprintf(why, why_cap, "the mods have not been listed yet"), 0;
    if (!known) return snprintf(why, why_cap, "no mod %s in this game", id), 0;
    if (!can) return snprintf(why, why_cap, "%s cannot be reloaded: only a folder mod that is not a system mod can", id), 0;
    if (!queued) return snprintf(why, why_cap, "too many reloads waiting"), 0;
    return 1;
}

char *modrt_control_logs(const char *id, int max) {
    return modinspect_lines_json(id, max);
}
