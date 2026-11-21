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
     modrt_control_ask(...)     mod_restart, mod_test or mod_eval asked for: a job the main thread does over the frames
     modrt_control_job(t, ...)  that job's reply once it is done; modrt_control_drop(t) its client went
     modrt_control_eval_on()    eval's switches: dev mode and HOS_CONTROL_EVAL=1 in the game's environment

   The jobs (at most JOBS at once), at modrt_control_frame on the main thread:
     mod_restart  a folder mod started again from its entry in a new runtime, its dev.keep values not carried: a running one
                  stopped and started as the Mods tab's switch off and on does it (lifecycle.stopping first; it must be
                  live, a script mod with nothing a start makes), a stopped or failed one as its page's Start again. Done
                  once it runs again, or waits for the player's answer to a permission
     mod_test     the mod's test/ run live by the test mode's runner (testing.c modrt_tests_live_*), in dev mode, without
                  quitting: the results in results.json's shape
     mod_eval     code run in the mod's own runtime (runtime.c modrt_eval_start: its grants, its budgets), only when every
                  gate holds, each refusal naming the one that refused: dev mode (--mod-dev); HOS_CONTROL_EVAL=1 in the
                  game's real environment (host/hos_main.c refuses every HOS_CONTROL* name from longshot_env.txt); a folder
                  mod of the mods folder (no package); not a system mod; no permission of the unsafe tier granted it (the
                  trust file's). The reply: its default export as JSON (at most EVAL_MAX bytes), the mod's log lines while it
                  ran, and its error with the stack

   Nothing here answers a prompt, grants a permission or accepts code: those are the player's alone, in the game's own menu
   (tests/test_control_prompts.py). The bridge's thread calls modrt_control_mods, _reload, _logs, _ask, _job, _drop and
   _eval_on: they read only what the main thread published here under a lock, or the inspector's rings (thread-safe). */
#include "modrt_internal.h"
#include "modrt.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RELOADS 16
#define LIST_EVERY 15   /* frames between two lists */
#define JOBS 8
#define EVAL_MAX 65536          /* an eval's default export, as JSON, at most */
#define EVAL_LINES 200          /* the log lines an eval's reply holds, at most */
#define EVAL_LINES_BYTES 32768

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

static void eval_line(const char *id, int level, const char *text);
static void jobs_frame(void);

static void on_line(const char *id, int level, const char *text) {
    void (*const s)(const char *, const char *, const char *) = __atomic_load_n(&sink, __ATOMIC_ACQUIRE);
    if (s) s(id, level_name(level), text);
    eval_line(id, level, text);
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
    jobs_frame();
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

/* ---- the jobs: mod_restart, mod_test and mod_eval ---- */

enum { J_RESTART = 1, J_TEST, J_EVAL };
enum { S_FREE, S_ASKED, S_RUNNING, S_DONE, S_DROPPED };
typedef struct {
    int state, kind, ticket, phase, serial;   /* (state: the lock's; the rest the main thread's while S_RUNNING) */
    char id[136];
    char *arg;                                /* mod_test's filter, mod_eval's code (malloc'd), or NULL */
    Text reply;                               /* (S_DONE) the reply's fields, or code and why */
    int failed;
    char code[24], why[400];
    Text lines;                               /* (the lock's) mod_eval: the mod's lines while it ran */
    int nlines, lines_cut, capture;
    int waited;                               /* (mod_restart) frames since it was asked to start */
    int64_t t0;
} Job;
static Job jobs[JOBS];
static int next_ticket;

static void job_free(Job *j) {
    free(j->arg), free(j->reply.p), free(j->lines.p);
    memset(j, 0, sizeof *j);
}

int modrt_control_eval_on(void) {
    const char *v = getenv("HOS_CONTROL_EVAL");
    return modrt_dev_mode() && v && !strcmp(v, "1");
}

int modrt_control_ask(const char *cmd, const char *id, const char *arg, size_t arg_len, char *code, size_t code_cap, char *why,
                      size_t why_cap) {
    const int kind = !strcmp(cmd, "mod_restart") ? J_RESTART : !strcmp(cmd, "mod_test") ? J_TEST : !strcmp(cmd, "mod_eval") ? J_EVAL : 0;
    snprintf(code, code_cap, "refused");
    if (!kind) return snprintf(code, code_cap, "bad_request"), snprintf(why, why_cap, "no such mod command"), 0;
    if (!id || !id[0] || strlen(id) >= sizeof jobs[0].id) return snprintf(code, code_cap, "bad_request"), snprintf(why, why_cap, "mod: a mod's id"), 0;
    /* (eval's first two gates, at once: the switches of the game's start) */
    if (kind == J_EVAL && !modrt_dev_mode())
        return snprintf(why, why_cap, "eval refused by the gate \"dev mode\": the game was not started in dev mode (--mod-dev: "
                        "longshot mod run starts it so)"), 0;
    if (kind == J_EVAL && !modrt_control_eval_on())
        return snprintf(why, why_cap, "eval refused by the gate \"HOS_CONTROL_EVAL\": the game's environment does not set "
                        "HOS_CONTROL_EVAL=1 (longshot mod run --eval sets it; longshot_env.txt cannot)"), 0;
    if (kind == J_TEST && !modrt_dev_mode())
        return snprintf(why, why_cap, "a live test run is refused: the game was not started in dev mode (--mod-dev: longshot "
                        "mod run starts it so)"), 0;
    char *copy = NULL;
    if (arg && (copy = (char *)malloc(arg_len + 1))) memcpy(copy, arg, arg_len), copy[arg_len] = 0;
    if (arg && !copy) return snprintf(code, code_cap, "busy"), snprintf(why, why_cap, "out of memory"), 0;
    take();
    Job *j = NULL;
    for (int i = 0; i < JOBS && !j; i++)
        if (jobs[i].state == S_FREE) j = &jobs[i];
    int busy = 0;   /* (one live test run at a time, and one eval a mod) */
    for (int i = 0; i < JOBS; i++)
        if (jobs[i].state == S_ASKED || jobs[i].state == S_RUNNING)
            busy |= (kind == J_TEST && jobs[i].kind == J_TEST) || (kind == J_EVAL && jobs[i].kind == J_EVAL && !strcmp(jobs[i].id, id));
    int ticket = 0;
    if (j && !busy) {
        memset(j, 0, sizeof *j);
        j->state = S_ASKED, j->kind = kind, j->arg = copy, copy = NULL;
        snprintf(j->id, sizeof j->id, "%s", id);
        if (++next_ticket <= 0) next_ticket = 1;
        ticket = j->ticket = next_ticket;
    }
    give();
    free(copy);
    if (!ticket) {
        snprintf(code, code_cap, "busy");
        snprintf(why, why_cap, busy ? (kind == J_TEST ? "a live test run is running: one at a time" : "an eval of this mod "
                 "runs: one at a time") : "too many mod commands waiting");
    }
    return ticket;
}

int modrt_control_job(int ticket, char **json, char *code, size_t code_cap, char *why, size_t why_cap) {
    *json = NULL;
    int r = -1;
    take();
    Job *j = NULL;
    for (int i = 0; i < JOBS && !j; i++)
        if (jobs[i].state != S_FREE && jobs[i].ticket == ticket) j = &jobs[i];
    if (!j) snprintf(code, code_cap, "failed"), snprintf(why, why_cap, "the job was let go");
    else if (j->state != S_DONE) r = 0;
    else if (j->failed) {
        snprintf(code, code_cap, "%s", j->code), snprintf(why, why_cap, "%s", j->why);
        job_free(j);
    } else {
        *json = j->reply.p, j->reply.p = NULL;
        r = 1;
        job_free(j);
    }
    give();
    return r;
}

void modrt_control_drop(int ticket) {
    take();
    for (int i = 0; i < JOBS; i++)
        if (jobs[i].state != S_FREE && jobs[i].ticket == ticket) {
            if (jobs[i].state == S_ASKED || jobs[i].state == S_DONE) job_free(&jobs[i]);
            else jobs[i].state = S_DROPPED;   /* (the main thread lets go of what it holds, then frees it) */
        }
    give();
}

/* (on_line, any thread) a line of a mod an eval runs in */
static void eval_line(const char *id, int level, const char *text) {
    take();
    for (int i = 0; i < JOBS; i++) {
        Job *j = &jobs[i];
        if (j->state != S_RUNNING || j->kind != J_EVAL || !j->capture || strcmp(j->id, id)) continue;
        if (j->nlines >= EVAL_LINES || j->lines.n >= EVAL_LINES_BYTES) {
            j->lines_cut++;
            continue;
        }
        put(&j->lines, "%s{\"level\":\"%s\",\"text\":", j->nlines ? "," : "", level_name(level));
        put_str(&j->lines, text);
        put(&j->lines, "}");
        j->nlines++;
    }
    give();
}

/* (main thread) a job ended: its reply's fields, or its error */
static void job_done(Job *j, const char *code, const char *fmt, ...) {
    take();
    if (code) {
        j->failed = 1;
        snprintf(j->code, sizeof j->code, "%s", code);
        va_list a;
        va_start(a, fmt);
        vsnprintf(j->why, sizeof j->why, fmt, a);
        va_end(a);
    }
    if (j->state == S_DROPPED) job_free(j);
    else j->state = S_DONE;
    give();
}

/* (main thread) the reply of an eval: its value or its error, and the mod's lines meanwhile */
static void eval_done(Job *j, const char *value, const char *err, const char *stack) {
    Text t = {0};
    put(&t, "\"mod\":");
    put_str(&t, j->id);
    put(&t, ",\"value\":%s,\"error\":", value ? value : "null");
    if (err) {
        put(&t, "{\"message\":");
        put_str(&t, err);
        put(&t, ",\"stack\":");
        put_str(&t, stack ? stack : "");
        put(&t, "}");
    } else {
        put(&t, "null");
    }
    take();
    j->capture = 0;
    put(&t, ",\"lines\":[%s],\"linesCut\":%d", j->lines.p ? j->lines.p : "", j->lines_cut);
    give();
    put(&t, ",\"ms\":%.1f", (double)(hos_now_ns() - j->t0) / 1e6);
    if (t.bad) {
        free(t.p);
        return job_done(j, "failed", "out of memory");
    }
    j->reply = t;
    job_done(j, NULL, NULL);
}

/* the gates of mod_eval past the switches, and what mod_restart and mod_test need: NULL when they hold, else the refusal */
static const char *row_gate(int kind, const char *id, const ModRtControlRow *r, char *why, size_t cap) {
    const char *what = kind == J_EVAL ? "eval" : kind == J_TEST ? "a live test run" : "a restart";
    if (!r->chosen) return snprintf(why, cap, "%s refused: no mod %s in this game", what, id), why;
    if (!r->folder || r->system) {
        if (r->system)
            return snprintf(why, cap, "%s refused by the gate \"not a system mod\": %s ships with Longshot", what, id), why;
        return snprintf(why, cap, "%s refused by the gate \"a folder mod\": %s is not a folder of the game's mods folder (a "
                        "package, .lsmod or .zip, is never changed in place)", what, id), why;
    }
    if (kind != J_EVAL) return NULL;
    for (int p = 1; p < LSAPI_PERM_COUNT; p++)
        if ((r->granted >> p & 1u) && lsapi_permissions[p].risk == LSAPI_RISK_UNSAFE)
            return snprintf(why, cap, "eval refused by the gate \"no unsafe grant\": %s is granted %s, of the unsafe tier (the "
                            "trust file's)", id, lsapi_permissions[p].name), why;
    return NULL;
}

static const char *row_state(const ModRtControlRow *r) {
    return r->running ? "running" : r->waiting ? "waiting" : r->stopped ? "stopped" : r->off ? "off" : "starting";
}

static void job_frame(Job *j) {
    ModRtControlRow r;
    char why[400];
    const int known = modrt_control_row(j->id, &r);
    if (!known) return job_done(j, "refused", "no mod %s in this game", j->id);
    if (j->phase == 0) {   /* (its start) */
        const char *refused = row_gate(j->kind, j->id, &r, why, sizeof why);
        if (refused) return job_done(j, "refused", "%s", refused);
        j->t0 = hos_now_ns();
        if (j->kind == J_RESTART) {
            if (r.stopped) {
                if (!modrt_restart(j->id)) return job_done(j, "failed", "%s could not be started again", j->id);
                j->phase = 2;
                hos_log_at(MODRT_LOG_INFO, "control: %s: started again (mod_restart)", j->id);
            } else if (r.running) {
                if (!r.live)
                    return job_done(j, "refused", "a restart refused: %s starts only with the game (it has files the start "
                                    "serves, or a texture pack, or a mod that has them needs it): restart the game", j->id);
                modrt_switch(j->id, 0);
                j->phase = 1;
                hos_log_at(MODRT_LOG_INFO, "control: %s: stopped to start again (mod_restart)", j->id);
            } else {
                return job_done(j, "refused", "a restart refused: %s is %s, not running, stopped or failed", j->id,
                                row_state(&r));
            }
            return;
        }
        if (!r.running) return job_done(j, "refused", "%s refused: %s is %s, not running", j->kind == J_EVAL ? "eval" :
                                        "a live test run", j->id, row_state(&r));
        if (j->kind == J_TEST) {
            if (!modrt_tests_live_start(j->id, r.root, j->arg, why, sizeof why)) return job_done(j, "failed", "%s", why);
            j->phase = 1;
            return;
        }
        take();
        j->capture = 1;
        give();
        const int serial = modrt_eval_start(r.rt, j->arg ? j->arg : "", j->arg ? strlen(j->arg) : 0, why, sizeof why);
        if (!serial) return eval_done(j, NULL, why, NULL);
        j->serial = serial, j->phase = 1;
        /* (falls through: one that settled at once is answered at this frame) */
    }
    if (j->kind == J_RESTART) {
        if (j->phase == 1) {   /* (its old runtime gone: on again) */
            if (r.running || r.rt) return;
            modrt_switch(j->id, 1);
            j->phase = 2;
            return;
        }
        if (r.running || r.waiting) {
            Text t = {0};
            put(&t, "\"mod\":");
            put_str(&t, j->id);
            put(&t, ",\"state\":\"%s\"", r.running ? "running" : "waiting");
            if (r.waiting) put(&t, ",\"prompt\":\"it waits for the player's answer to its permissions, in the game\"");
            if (t.bad) return free(t.p), job_done(j, "failed", "out of memory");
            j->reply = t;
            return job_done(j, NULL, NULL);
        }
        if (r.stopped && j->phase == 2 && ++j->waited > 3) {   /* (Start again is taken at the next switch frame) */
            char version[24], note[400];
            ModRtInspectRow row;
            const char *said = "";
            for (int k = 0; modrt_inspect_row(k, &row, version, sizeof version, note, sizeof note); k++)
                if (!strcmp(row.id, j->id)) said = row.why;
            return job_done(j, "failed", "%s did not start again: %s", j->id, said);
        }
        return;
    }
    if (j->kind == J_TEST) {
        modrt_tests_live_frame();
        char *json = NULL;
        const int st = modrt_tests_live_poll(&json, why, sizeof why);
        if (!st) return;
        if (st < 0) return job_done(j, "failed", "%s", why);
        Text t = {0};
        put(&t, "\"mod\":");
        put_str(&t, j->id);
        put(&t, ",\"results\":%s", json);
        free(json);
        if (t.bad) return free(t.p), job_done(j, "failed", "out of memory");
        j->reply = t;
        return job_done(j, NULL, NULL);
    }
    /* (mod_eval: its promise looked at each frame) */
    ModRt *m = modrt_running_find(j->id);
    if (!m || m->stopped || m->eval_serial != j->serial)
        return eval_done(j, NULL, "the mod stopped (or reloaded) before the eval settled", NULL);
    char *json = NULL, stack[2000];
    size_t len = 0;
    const int st = modrt_eval_poll(m, j->serial, EVAL_MAX, &json, &len, why, sizeof why, stack, sizeof stack);
    if (!st) return;
    eval_done(j, st > 0 ? json : NULL, st > 0 ? NULL : why, st > 0 ? NULL : stack);
    free(json);
}

/* (modrt_control_frame) the jobs asked for started, those running looked at, those dropped let go */
static void jobs_frame(void) {
    for (int i = 0; i < JOBS; i++) {
        Job *j = &jobs[i];
        take();
        const int st = j->state;
        if (st == S_ASKED) j->state = S_RUNNING;
        give();
        if (st == S_DROPPED) {   /* (its client went: what it holds let go) */
            if (j->kind == J_TEST && j->phase == 1) modrt_tests_live_cancel();
            if (j->kind == J_RESTART && j->phase == 1) modrt_switch(j->id, 1);   /* (never left off) */
            if (j->kind == J_EVAL && j->phase == 1) {
                ModRt *m = modrt_running_find(j->id);
                if (m && m->eval_serial == j->serial) modrt_eval_drop(m);
            }
            take();
            job_free(j);
            give();
            continue;
        }
        if (st == S_ASKED || st == S_RUNNING) job_frame(j);
    }
}
