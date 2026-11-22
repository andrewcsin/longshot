/* longshot/mods (Modding API spec 9.8): a mod's exports called by other mods, mods' own events, registries several mods
   add to, and claims; and the native object of modapi/together/runtime.js, which worker.c and net.c add their members to.
   The guide is assets/modding/docs/mods-together.md; host/modapi/together.h is the interface.

   Everything between two mods goes through the host, which copies the values (the API's structured values: JSON's data,
   api.toml [value]) and knows who is calling. A call to another mod's export is queued and made at the together step of
   the acquire phase (loader.c's on_update, after update and items), in the callee's runtime, with the caller's id as
   longshot/mods caller(); its answer settles the caller's promise in the same step (a few rounds, so a call made while
   answering is answered too), and its time is charged to the caller's frame. Events and registries' changes are heard at
   the same step, in the mods' load order. Nothing crosses from a mod holding raw game data (romfs.read, memory.read) to
   one holding the network (spec 12.5).

   All of it runs on the game's main thread, at the acquire phase; a worker's runtime (worker.c) gets the native object
   too, and every mods member refuses it (ContextError). */
#include "together.h"
#include "broker_net.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- per mod ---- */

typedef struct {
    uint32_t id;
    JSValue resolve, reject;
} Pending;

typedef struct ModTogether {
    Pending *pending;
    int npending, cappending;
    uint32_t next_promise;
    char **listens;           /* full event names it listens to */
    int nlistens;
    int64_t emit_frame;       /* the frame its emits are counted in */
    int emits;
} ModTogether;

static ModTogether *tg_of(ModRt *m) {
    if (!m->tg) m->tg = (ModTogether *)calloc(1, sizeof *m->tg);
    return m->tg;
}

static char *dupstr(const char *s) {
    if (!s) return NULL;
    const size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

ModRt *modtogether_running(const char *id) {
    for (int i = 0; i < modrt_nrunning; i++)
        if (!modrt_running[i]->stopped && !strcmp(modrt_running[i]->id, id)) return modrt_running[i];
    return NULL;
}

/* The mod's place in the load order (modrt_running's order), or a large number when it is not running */
static int order_of(const char *id) {
    for (int i = 0; i < modrt_nrunning; i++)
        if (!strcmp(modrt_running[i]->id, id)) return i;
    return 1 << 30;
}

/* A way off the PC (spec 12.5): the network, and also ipc (another program on this PC, such as Discord, sends what it is
   given on) and discord.status (system/discord shows what a mod sets on the player's Discord profile) */
int modtogether_has_net(const ModRt *m) {
    if (m->parent) m = m->parent;
    return m->norigins > 0 || (m->granted >> LSAPI_PERM_NET_ORIGIN & 1u) || (m->granted >> LSAPI_PERM_NET_ANY & 1u) ||
           (m->granted >> LSAPI_PERM_NET_LAN & 1u) || (m->granted >> LSAPI_PERM_IPC & 1u) ||
           (m->granted >> LSAPI_PERM_DISCORD_STATUS & 1u);
}

int modtogether_flow_ok(const ModRt *from, const ModRt *to) {
    if (from->parent) from = from->parent;
    return !(from->raw_data && modtogether_has_net(to));
}

/* ---- promises ---- */

JSValue modtogether_promise(ModRt *m, uint32_t *id) {
    ModTogether *t = tg_of(m);
    if (!t) return JS_ThrowOutOfMemory(m->cx);
    if (t->npending >= MODTG_PENDING)
        return modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "a mod may have %d calls, loads and connections waiting for an "
                           "answer at once", MODTG_PENDING);
    if (t->npending == t->cappending) {
        const int cap = t->cappending ? t->cappending * 2 : 16;
        Pending *grown = (Pending *)realloc(t->pending, sizeof *grown * (size_t)cap);
        if (!grown) return JS_ThrowOutOfMemory(m->cx);
        t->pending = grown, t->cappending = cap;
    }
    JSValue fns[2];
    JSValue p = JS_NewPromiseCapability(m->cx, fns);
    if (JS_IsException(p)) return p;
    do t->next_promise++;
    while (!t->next_promise);
    t->pending[t->npending++] = (Pending){t->next_promise, fns[0], fns[1]};
    *id = t->next_promise;
    return p;
}

static int take_pending(ModRt *m, uint32_t id, Pending *out) {
    ModTogether *t = m->tg;
    for (int i = 0; t && i < t->npending; i++)
        if (t->pending[i].id == id) {
            *out = t->pending[i];
            memmove(&t->pending[i], &t->pending[i + 1], sizeof *t->pending * (size_t)(t->npending - i - 1));
            t->npending--;
            return 1;
        }
    return 0;
}

int modtogether_settle(ModRt *m, uint32_t id, int ok, JSValue value) {
    Pending p;
    if (!take_pending(m, id, &p)) {
        JS_FreeValue(m->cx, value);
        return 0;
    }
    /* (the reactions run now, as one callback of the mod's: its budget, its faults) */
    modrt_call(m, ok ? p.resolve : p.reject, 1, (JSValueConst *)&value, ok ? "a promise's answer" : "a promise's refusal",
               m->parent ? MODWORKER_CALL_NS : MODRT_CALLBACK_NS);
    JS_FreeValue(m->cx, value);
    JS_FreeValue(m->cx, p.resolve);
    JS_FreeValue(m->cx, p.reject);
    return 1;
}

void modtogether_reject_now(ModRt *m, uint32_t id, JSValue err) {
    Pending p;
    if (take_pending(m, id, &p)) {
        JSValue r = JS_Call(m->cx, p.reject, JS_UNDEFINED, 1, (JSValueConst *)&err);
        JS_FreeValue(m->cx, r);
        JS_FreeValue(m->cx, p.resolve);
        JS_FreeValue(m->cx, p.reject);
    }
    JS_FreeValue(m->cx, err);
}

/* Rejected before the call returns (inside a native function): the reactions are jobs, run when the mod's callback ends */
static JSValue rejected_now(ModRt *m, JSValue promise, uint32_t id, JSValue err) {
    if (JS_IsException(err)) err = JS_GetException(m->cx);
    modtogether_reject_now(m, id, err);
    return promise;
}

void modtogether_deliver(ModRt *m, const char *kind, int argc, JSValue *argv) {
    if (m->stopped || JS_IsUndefined(m->deliver) || argc > 6) {
        for (int i = 0; i < argc; i++) JS_FreeValue(m->cx, argv[i]);
        return;
    }
    JSValue args[7];
    args[0] = JS_NewString(m->cx, kind);
    for (int i = 0; i < argc; i++) args[1 + i] = argv[i];
    JSValue fn = JS_DupValue(m->cx, m->deliver);
    char where[64];
    snprintf(where, sizeof where, "a %s listener", kind);
    JS_UpdateStackTop(m->rt);
    modrt_call(m, fn, argc + 1, args, where, m->parent ? MODWORKER_CALL_NS : MODRT_CALLBACK_NS);
    JS_FreeValue(m->cx, fn);
    for (int i = 0; i < argc + 1; i++) JS_FreeValue(m->cx, args[i]);
}

/* ---- names ---- */

/* An event's or a registry's own part: a lower-case letter, then letters and digits, at most 64 */
static int local_ok(const char *s) {
    const size_t n = strlen(s);
    if (!n || n > 64 || s[0] < 'a' || s[0] > 'z') return 0;
    for (size_t i = 1; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9'))) return 0;
    return 1;
}
/* "owner/name:local": 1 with the mod's id's length in *idlen */
static int full_ok(const char *s, size_t *idlen) {
    const char *colon = strrchr(s, ':');
    if (!colon || colon == s || (size_t)(colon - s) > 129 || !local_ok(colon + 1)) return 0;
    char id[130];
    memcpy(id, s, (size_t)(colon - s));
    id[colon - s] = 0;
    if (!mod_id_valid(id)) return 0;
    if (idlen) *idlen = (size_t)(colon - s);
    return 1;
}
static const char *const BUILT_IN_REGISTRIES[] = {"keybinds", "hud", "markers", "commands", "items", "locations", "actors"};
static int registry_ok(const char *s) {
    for (size_t i = 0; i < sizeof BUILT_IN_REGISTRIES / sizeof *BUILT_IN_REGISTRIES; i++)
        if (!strcmp(s, BUILT_IN_REGISTRIES[i])) return 1;
    return full_ok(s, NULL);
}

/* The dependency of m's manifest on id: its kind (MOD_DEP_*), or -1 */
static int dep_kind(const ModRt *m, const char *id) {
    if (!m->man) return -1;
    for (int i = 0; i < m->man->ndeps; i++)
        if (!strcmp(m->man->deps[i].id, id)) return m->man->deps[i].kind;
    return -1;
}

/* (longshot) What an import or a call of id links against: the manifest the resolver loads; else, for a system mod of the
   build's table switched off this run, its own (its exports known, its calls refused not-running: an optional dependency
   on it imports them) */
static const ModManifest *exports_of(const char *id) {
    const ModManifest *man = modrt_loaded_manifest(id);
    return man ? man : modrt_system_manifest(id);
}

static int exports_has(const ModManifest *man, const char *name) {
    for (int i = 0; man && i < man->nexports; i++)
        if (!strcmp(man->exports[i], name)) return 1;
    return 0;
}

/* A string argument as a C string of the context's (free with JS_FreeCString), or NULL with ArgumentError pending */
static const char *arg_str(ModRt *m, int argc, JSValueConst *argv, int i, const char *what) {
    if (i >= argc || !JS_IsString(argv[i])) {
        modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "%s: argument %d must be a string", what, i + 1);
        return NULL;
    }
    return JS_ToCString(m->cx, argv[i]);
}

static ModRt *mod_of(JSContext *cx) { return (ModRt *)JS_GetContextOpaque(cx); }

static JSValue not_in_worker(ModRt *m, const char *what) {
    return modrt_throw(m, LSAPI_E_CONTEXT, NULL, NULL, "longshot/mods %s: a worker has no mods API", what);
}

/* ---- calls between mods ---- */

enum { Q_CALL, Q_ANSWER, Q_LOAD };

typedef struct Queued {
    struct Queued *next;
    int kind;
    char *caller, *callee, *name;   /* ids, and the export (Q_CALL, Q_ANSWER) */
    char *json;                     /* Q_CALL: the arguments, a JSON array; Q_ANSWER: the result (ok) or NULL */
    size_t len;
    uint32_t promise;               /* the caller's */
    int ok;                         /* (Q_ANSWER) resolved, or rejected with a ModCallError */
    char reason[16];                /* (Q_ANSWER, not ok) ModCallError's reason */
    char *message;                  /* (Q_ANSWER, not ok) its message */
    int status;                     /* (Q_ANSWER, not ok) the API's error the callee threw (its class kept: a guard's
                                       PermissionError stays one), or 0 for a ModCallError */
    char *f0, *f1;                  /* (status) that error's fields */
    int raw;                        /* the value came from a mod with raw game data */
    ModRt *owner;                   /* the mod whose heap pays for json (the caller: its arguments, or its answer), or NULL;
                                       every queued item of a caller goes before the caller does (modtogether_gone) */
    size_t charged;
} Queued;

static Queued *q_head, **q_tail = &q_head;

static void q_free(Queued *q) {
    if (q->owner && q->charged) modrt_heap_uncharge(&q->owner->heap, q->charged);
    free(q->caller), free(q->callee), free(q->name), free(q->json), free(q->message), free(q->f0), free(q->f1);
    free(q);
}
/* q's text charged to the caller's heap (spec 7.5: what a mod keeps waiting counts as its memory): 1, or 0 (no room) */
static int q_charge(Queued *q, ModRt *caller) {
    if (!caller || !q->len) return 1;
    if (!modrt_heap_charge(&caller->heap, q->len + sizeof *q)) return 0;
    q->owner = caller, q->charged = q->len + sizeof *q;
    return 1;
}

static void q_push(Queued *q) {
    q->next = NULL;
    *q_tail = q;
    q_tail = &q->next;
}

/* An answer to the caller, rejected with a ModCallError (reason, and the message) */
static void answer_error(const char *caller, const char *callee, uint32_t promise, const char *reason, const char *fmt, ...) {
    Queued *q = (Queued *)calloc(1, sizeof *q);
    if (!q) return;
    char msg[400];
    va_list a;
    va_start(a, fmt);
    vsnprintf(msg, sizeof msg, fmt, a);
    va_end(a);
    q->kind = Q_ANSWER;
    q->caller = dupstr(caller), q->callee = dupstr(callee), q->message = dupstr(msg);
    q->promise = promise;
    snprintf(q->reason, sizeof q->reason, "%s", reason);
    /* (an error's text and fields are the callee's data too: spec 12.5 holds for them, run_answer) */
    const ModRt *from = modtogether_running(callee);
    q->raw = from ? from->raw_data : 0;
    if (!q->caller || !q->callee || !q->message) {
        q_free(q);
        return;
    }
    q_push(q);
}

/* What an export threw, as the caller's rejection: one of the API's errors keeps its class and fields (the callee's guard
   throws PermissionError, its own checks ArgumentError); anything else is a ModCallError saying what was thrown */
static void answer_thrown(ModRt *callee, const char *caller, const char *name, uint32_t promise, JSValueConst exc) {
    char what[300];
    modrt_describe(callee, exc, what, sizeof what);
    int st = 0;
    if (JS_IsError(exc)) {
        JSValue n = JS_GetPropertyStr(callee->cx, exc, "name");
        const char *ns = JS_IsString(n) ? JS_ToCString(callee->cx, n) : NULL;
        for (int i = 1; ns && i < LSAPI_STATUS_COUNT && !st; i++)
            if (i != LSAPI_E_HOST && !strcmp(ns, lsapi_status_names[i])) st = i;
        JS_FreeCString(callee->cx, ns);
        JS_FreeValue(callee->cx, n);
        if (JS_HasException(callee->cx)) JS_FreeValue(callee->cx, JS_GetException(callee->cx));
    }
    if (!st || st == LSAPI_E_MOD_CALL) {
        answer_error(caller, callee->id, promise, "threw", "%s's %s threw: %s", callee->id, name, what);
        return;
    }
    char fields[2][128] = {"", ""};
    const char *list = lsapi_status_fields[st];
    for (int k = 0; k < 2 && list && *list; k++) {
        const char *comma = strchr(list, ',');
        char key[64];
        const size_t kl = comma ? (size_t)(comma - list) : strlen(list);
        snprintf(key, sizeof key, "%.*s", (int)kl, list);
        JSValue v = JS_GetPropertyStr(callee->cx, exc, key);
        const char *vs = JS_IsString(v) ? JS_ToCString(callee->cx, v) : NULL;
        snprintf(fields[k], sizeof fields[k], "%s", vs ? vs : "");
        JS_FreeCString(callee->cx, vs);
        JS_FreeValue(callee->cx, v);
        if (JS_HasException(callee->cx)) JS_FreeValue(callee->cx, JS_GetException(callee->cx));
        list = comma ? comma + 1 : "";
    }
    answer_error(caller, callee->id, promise, "threw", "%s's %s: %s", callee->id, name, what);
    Queued *q = q_head;   /* (the one just queued: the last) */
    while (q && q->next) q = q->next;
    if (q && q->kind == Q_ANSWER && q->promise == promise) {
        q->status = st;
        q->f0 = strdup(fields[0]), q->f1 = strdup(fields[1]);
    }
}

/* A call of one of id's exports by m: queued, its promise returned (rejected at once when it cannot be made) */
static JSValue call_export(ModRt *m, const char *id, const char *name, int argc, JSValueConst *argv) {
    uint32_t pid = 0;
    JSValue promise = modtogether_promise(m, &pid);
    if (JS_IsException(promise)) return promise;
    const int kind = dep_kind(m, id);
    if (kind < 0 || kind == MOD_DEP_INCOMPATIBLE)
        return rejected_now(m, promise, pid, modrt_make_error(m, LSAPI_E_MOD_CALL, id, "refused", "%s is not one of %s's "
                            "dependencies: a mod calls only the mods its manifest names", id, m->id));
    const ModManifest *man = exports_of(id);
    if (!exports_has(man, name))
        return rejected_now(m, promise, pid, modrt_make_error(m, LSAPI_E_MOD_CALL, id, "no-export", "%s exports no "
                            "\"%s\" (its manifest's exports)", id, name));
    /* the arguments, each a value; a trailing undefined is left out (an optional parameter not given) */
    while (argc > 0 && JS_IsUndefined(argv[argc - 1])) argc--;
    char *buf = NULL;
    size_t len = 0, cap = 0;
    char why[240] = "";
    int r = 1;
    for (int i = 0; r > 0 && i <= argc; i++) {
        char *t = NULL;
        size_t tl = 0;
        char what[32];
        if (i < argc) {
            snprintf(what, sizeof what, "argument %d", i + 1);
            r = modrt_json_of(m, argv[i], what, MODTG_CALL_BYTES, &t, &tl, why, sizeof why);
            if (r <= 0) break;
        }
        const size_t need = len + tl + 2;
        if (need > MODTG_CALL_BYTES + 2) {
            free(t);
            snprintf(why, sizeof why, "the arguments are more than %zu bytes as JSON", (size_t)MODTG_CALL_BYTES);
            r = 0;
            break;
        }
        if (need + 1 > cap) {
            char *g = (char *)realloc(buf, need + 64);
            if (!g) {
                free(t);
                snprintf(why, sizeof why, "out of memory");
                r = 0;
                break;
            }
            buf = g, cap = need + 64;
        }
        buf[len++] = i == 0 ? '[' : ',';
        if (i == argc) {
            if (i == 0) buf[len++] = ']';
            else buf[len - 1] = ']';
        } else {
            memcpy(buf + len, t, tl);
            len += tl;
        }
        free(t);
    }
    if (r < 0) {   /* (the script's own exception, from a getter: it rejects the call) */
        free(buf);
        JSValue exc = JS_GetException(m->cx);
        return rejected_now(m, promise, pid, exc);
    }
    if (!r) {
        free(buf);
        return rejected_now(m, promise, pid, modrt_make_error(m, LSAPI_E_MOD_CALL, id, "value", "a call to %s's %s: %s "
                            "(values only cross between mods: no functions, no class instances)", id, name, why));
    }
    buf[len] = 0;
    Queued *q = (Queued *)calloc(1, sizeof *q);
    if (q) {
        q->kind = Q_CALL;
        q->caller = dupstr(m->id), q->callee = dupstr(id), q->name = dupstr(name);
        q->json = buf, q->len = len;
        q->promise = pid;
        q->raw = m->raw_data;
        if (!q_charge(q, m)) {
            q_free(q);
            return rejected_now(m, promise, pid, modrt_make_error(m, LSAPI_E_LIMIT, NULL, NULL, "a call to %s's %s: its "
                                "arguments do not fit in the mod's heap (%zu MB)", id, name, m->heap.limit >> 20));
        }
    }
    if (!q || !q->caller || !q->callee || !q->name) {
        if (q) q_free(q);
        else free(buf);
        return rejected_now(m, promise, pid, modrt_make_error(m, LSAPI_E_MOD_CALL, id, "value", "a call to %s's %s: out of "
                            "memory", id, name));
    }
    q_push(q);
    return promise;
}

/* What an export's promise waits on: a number the reactions carry, so a callee gone leaves nothing pointing at it */
typedef struct Awaiting {
    struct Awaiting *next;
    uint32_t key;
    char *caller, *callee, *name;
    uint32_t promise;
} Awaiting;
static Awaiting *awaiting;
static uint32_t next_awaiting;

/* The answer of a call as a value of the callee's runtime: queued for the caller */
static void answer_value(ModRt *callee, const char *caller, const char *name, uint32_t promise, JSValueConst v) {
    char *t = NULL;
    size_t tl = 0;
    char why[240] = "";
    const int r = JS_IsUndefined(v) ? (t = dupstr("null"), tl = 4, t != NULL)
                                    : modrt_json_of(callee, v, "the result", MODTG_CALL_BYTES, &t, &tl, why, sizeof why);
    if (r <= 0) {
        if (r < 0) JS_FreeValue(callee->cx, JS_GetException(callee->cx));
        answer_error(caller, callee->id, promise, "value", "%s's %s answered with what cannot cross to another mod: %s",
                     callee->id, name, r < 0 ? "its getter threw" : why);
        return;
    }
    Queued *q = (Queued *)calloc(1, sizeof *q);
    if (!q || !(q->caller = dupstr(caller)) || !(q->callee = dupstr(callee->id)) || !(q->name = dupstr(name))) {
        if (q) q_free(q);
        free(t);
        return;
    }
    q->kind = Q_ANSWER, q->ok = 1, q->json = t, q->len = tl, q->promise = promise, q->raw = callee->raw_data;
    if (!q_charge(q, modtogether_running(caller))) {
        q_free(q);
        answer_error(caller, callee->id, promise, "value", "%s's %s answered with more than the caller's heap has room for",
                     callee->id, name);
        return;
    }
    q_push(q);
}

/* The reaction of an export's promise (magic 1 fulfilled, 0 rejected), run in the callee's runtime as a job */
static JSValue on_export_settled(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic,
                                 JSValueConst *data) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    uint32_t key = 0;
    JS_ToUint32(cx, &key, data[0]);
    Awaiting **pp = &awaiting, *a = NULL;
    for (; *pp; pp = &(*pp)->next)
        if ((*pp)->key == key) {
            a = *pp;
            *pp = a->next;
            break;
        }
    if (!a) return JS_UNDEFINED;
    JSValueConst v = argc > 0 ? argv[0] : JS_UNDEFINED;
    if (magic) answer_value(m, a->caller, a->name, a->promise, v);
    else answer_thrown(m, a->caller, a->name, a->promise, v);
    free(a->caller), free(a->callee), free(a->name);
    free(a);
    return JS_UNDEFINED;
}

/* A queued call made: the callee's export run, its answer queued (now, or when its promise settles) */
static void answer_call(ModRt *callee, const Queued *q, int ok, JSValue result, JSValue thrown);

/* (the caller's budget for what it asks of other mods: what is left of its MODRT_MOD_FRAME_FAULT_NS this frame, at most
   MODTG_EXPORT_NS; 0 when it is spent, and its calls and answers wait for its next frame) */
static int64_t caller_left(const ModRt *caller) {
    const int64_t left = MODRT_MOD_FRAME_FAULT_NS - caller->frame_ns;
    return left <= 0 ? 0 : left < MODTG_EXPORT_NS ? left : MODTG_EXPORT_NS;
}

/* 1 when the call waits for the caller's next frame (its frame's budget is spent: spec 9.8, the caller pays), else 0 */
static int run_call(Queued *q) {
    ModRt *callee = modtogether_running(q->callee);
    ModRt *caller = modtogether_running(q->caller);
    if (!caller) return 0;   /* (the caller has gone: no one waits) */
    const int64_t budget = caller_left(caller);
    if (!budget) return 1;
    if (!callee) {
        answer_error(q->caller, q->callee, q->promise, "not-running", "%s is not running (not installed, off, failed or "
                     "stopped)", q->callee);
        return 0;
    }
    if (q->raw && modtogether_has_net(callee)) {
        answer_error(q->caller, q->callee, q->promise, "refused", "%s holds raw game data and %s the network: no value "
                     "crosses between them (spec 12.5)", q->caller, q->callee);
        return 0;
    }
    JSValue fn = JS_IsObject(callee->exports_ns) ? JS_GetPropertyStr(callee->cx, callee->exports_ns, q->name) : JS_UNDEFINED;
    if (JS_IsException(fn)) {   /* (an export read before it was initialised: a module still evaluating) */
        JS_FreeValue(callee->cx, JS_GetException(callee->cx));
        fn = JS_UNDEFINED;
    }
    if (!JS_IsFunction(callee->cx, fn)) {
        JS_FreeValue(callee->cx, fn);
        answer_error(q->caller, q->callee, q->promise, "no-export", "%s's entry module exports no function \"%s\"%s",
                     q->callee, q->name, JS_IsObject(callee->exports_ns) ? "" : " (its entry module has not finished)");
        return 0;
    }
    JS_UpdateStackTop(callee->rt);
    JSValue args = modrt_json_parse(callee, q->json, q->len);
    if (JS_IsException(args)) {
        JS_FreeValue(callee->cx, JS_GetException(callee->cx));
        JS_FreeValue(callee->cx, fn);
        answer_error(q->caller, q->callee, q->promise, "value", "the arguments could not be read in %s (out of memory)",
                     q->callee);
        return 0;
    }
    int64_t n = 0;
    JS_GetLength(callee->cx, args, &n);
    JSValue argv[16];
    if (n > 16) n = 16;   /* (more arguments than an export takes in practice; the rest are dropped) */
    for (int64_t i = 0; i < n; i++) argv[i] = JS_GetPropertyUint32(callee->cx, args, (uint32_t)i);
    JS_FreeValue(callee->cx, args);
    char where[200];
    snprintf(where, sizeof where, "its export %.64s, called by %.129s", q->name, q->caller);
    const char *saved = callee->caller;
    callee->caller = q->caller;
    callee->fault_to = caller;   /* (a fault of the call, out of time or memory, is the caller's: modrt_fault) */
    JSValue result = JS_UNDEFINED, thrown = JS_UNDEFINED;
    const int64_t t0 = modrt_cpu_ns();   /* (CPU time, as the budgets count it) */
    const int ok = modrt_call_ex(callee, fn, JS_UNDEFINED, (int)n, argv, where, budget, &result, &thrown);
    const int64_t took = modrt_cpu_ns() - t0;
    callee->caller = saved;
    callee->fault_to = NULL;
    /* (the caller's budget pays for it: spec 9.8) */
    callee->frame_ns -= took;
    caller->frame_ns += took;
    for (int64_t i = 0; i < n; i++) JS_FreeValue(callee->cx, argv[i]);
    JS_FreeValue(callee->cx, fn);
    /* (the callee's code can run here too, after its call: a getter of its answer, the own then of the promise it answers
       with, the name or a field of what it threw. It is the call's: under what is left of the call's budget (at least
       1 ms, so a call that used it all still answers), charged to the caller's frame, and an interrupt or an overrun
       there is the caller's fault, as the call's own would be) */
    int64_t deadline[2], conv = budget - took;
    if (conv < 1000000) conv = 1000000;
    const int64_t t1 = modrt_cpu_ns();
    modrt_deadline_in(callee, conv, deadline);
    callee->interrupted = 0;
    callee->fault_to = caller;   /* (a fault that modrt_describe's own reading reports is the caller's too) */
    answer_call(callee, q, ok, result, thrown);
    callee->fault_to = NULL;
    const int interrupted = callee->interrupted;
    modrt_deadline_restore(callee, deadline);
    callee->interrupted = 0;
    const int64_t conv_took = modrt_cpu_ns() - t1;
    caller->frame_ns += conv_took;
    if (interrupted || conv_took > conv) {
        char what[200];
        snprintf(what, sizeof what, "the answer of %.64s's %.64s ran %.1f ms of CPU in %s's code (a getter, a then), over "
                 "the %.1f ms left of the call", q->callee, q->name, (double)conv_took / 1e6, q->callee, (double)conv / 1e6);
        modrt_fault(caller, "a call of another mod's export", what);
    }
    return 0;
}

/* What an export's call came to, answered to its caller (result and thrown are let go here) */
static void answer_call(ModRt *callee, const Queued *q, int ok, JSValue result, JSValue thrown) {
    if (!JS_IsUndefined(thrown)) {
        answer_thrown(callee, q->caller, q->name, q->promise, thrown);
        JS_FreeValue(callee->cx, thrown);
        JS_FreeValue(callee->cx, result);
        return;
    }
    if (!ok) {   /* (a fault of the callee's: out of time, out of memory) */
        answer_error(q->caller, q->callee, q->promise, "threw", "%s's %s did not finish: %s", q->callee, q->name,
                     callee->stopped ? callee->stop_why : "it ran out of its budget or its memory");
        return;
    }
    if (JS_IsPromise(result)) {
        const JSPromiseStateEnum st = JS_PromiseState(callee->cx, result);
        if (st == JS_PROMISE_FULFILLED || st == JS_PROMISE_REJECTED) {
            JSValue v = JS_PromiseResult(callee->cx, result);
            if (st == JS_PROMISE_FULFILLED) answer_value(callee, q->caller, q->name, q->promise, v);
            else answer_thrown(callee, q->caller, q->name, q->promise, v);
            JS_FreeValue(callee->cx, v);
        } else {   /* (it waits: its reactions answer, whenever the callee's promise settles) */
            Awaiting *a = (Awaiting *)calloc(1, sizeof *a);
            if (a) {
                do a->key = ++next_awaiting;
                while (!a->key);
                a->caller = dupstr(q->caller), a->callee = dupstr(q->callee), a->name = dupstr(q->name);
                a->promise = q->promise;
                a->next = awaiting;
                awaiting = a;
                JSValue key = JS_NewUint32(callee->cx, a->key);
                JSValue fns[2] = {JS_NewCFunctionData(callee->cx, on_export_settled, 1, 1, 1, &key),
                                  JS_NewCFunctionData(callee->cx, on_export_settled, 1, 0, 1, &key)};
                JSAtom then = JS_NewAtom(callee->cx, "then");
                JSValue r = JS_Invoke(callee->cx, result, then, 2, fns);
                JS_FreeAtom(callee->cx, then);
                if (JS_IsException(r)) {   /* (its own then threw, or ran out of time: the caller is told, not left waiting) */
                    JS_FreeValue(callee->cx, JS_GetException(callee->cx));
                    answer_error(q->caller, q->callee, q->promise, "threw", "%s's %s answered with a promise whose then did not "
                                 "finish", q->callee, q->name);
                }
                JS_FreeValue(callee->cx, r);
                JS_FreeValue(callee->cx, fns[0]);
                JS_FreeValue(callee->cx, fns[1]);
            }
        }
    } else {
        answer_value(callee, q->caller, q->name, q->promise, result);
    }
    JS_FreeValue(callee->cx, result);
}

/* A queued answer: the caller's promise settled with a value of its own runtime. 1 when it waits for the caller's next
   frame (its frame's budget is spent: its reactions would not run, and its promise would never settle) */
static int run_answer(Queued *q) {
    ModRt *caller = modtogether_running(q->caller);
    if (!caller) return 0;
    if (!caller_left(caller)) return 1;
    if (q->raw && modtogether_has_net(caller)) {   /* (an answer or an error: nothing of the callee's crosses) */
        q->ok = 0;
        q->status = 0;
        snprintf(q->reason, sizeof q->reason, "refused");
        free(q->message);
        q->message = dupstr("the answer came from a mod with raw game data, and this mod holds the network: nothing of it "
                            "crosses (spec 12.5)");
    }
    JS_UpdateStackTop(caller->rt);
    JSValue v;
    if (q->ok) {
        v = modrt_json_parse(caller, q->json, q->len);
    } else {
        v = q->status ? modrt_make_error(caller, (lsapi_status)q->status, q->f0, q->f1, "%s", q->message ? q->message : "")
                      : modrt_make_error(caller, LSAPI_E_MOD_CALL, q->callee, q->reason, "%s",
                                         q->message ? q->message : q->reason);
    }
    if (JS_IsException(v)) {
        JS_FreeValue(caller->cx, JS_GetException(caller->cx));
        return 0;
    }
    modtogether_settle(caller, q->promise, q->ok, v);
    return 0;
}

static void run_load(Queued *q) {
    ModRt *caller = modtogether_running(q->caller);
    if (!caller) return;
    ModRt *target = modtogether_running(q->callee);
    const ModManifest *man = target ? modrt_loaded_manifest(q->callee) : NULL;
    JSValue v;
    if (!target || !man) {
        v = JS_NULL;
    } else {
        v = JS_NewArray(caller->cx);
        for (int i = 0; !JS_IsException(v) && i < man->nexports; i++)
            JS_SetPropertyUint32(caller->cx, v, (uint32_t)i, JS_NewString(caller->cx, man->exports[i]));
        if (JS_IsException(v)) {
            JS_FreeValue(caller->cx, JS_GetException(caller->cx));
            return;
        }
    }
    modtogether_settle(caller, q->promise, 1, v);
}

/* ---- events ---- */

typedef struct Emit {
    struct Emit *next;
    char *from, *name;   /* the emitter, the full name */
    char *json;
    size_t len;
    int raw;
    ModRt *owner;        /* the emitter, whose heap pays for json until it is heard (its emits go before it does) */
    size_t charged;
} Emit;

static void emit_free(Emit *e) {
    if (e->owner && e->charged) modrt_heap_uncharge(&e->owner->heap, e->charged);
    free(e->from), free(e->name), free(e->json);
    free(e);
}
static Emit *e_head, **e_tail = &e_head;

static int listens(const ModRt *m, const char *full) {
    const ModTogether *t = m->tg;
    for (int i = 0; t && i < t->nlistens; i++)
        if (!strcmp(t->listens[i], full)) return 1;
    return 0;
}

static void deliver_emit(const Emit *e) {
    ModRt *from = modtogether_running(e->from);
    for (int k = 0; k < modrt_nrunning; k++) {
        ModRt *m = modrt_running[k];
        if (m->stopped || !listens(m, e->name)) continue;
        if (e->raw && modtogether_has_net(m)) continue;   /* (spec 12.5: not delivered) */
        JS_UpdateStackTop(m->rt);
        const int64_t t0 = modrt_cpu_ns();
        JSValue args[3] = {JS_NewString(m->cx, e->name), modrt_json_parse(m, e->json, e->len), JS_NewString(m->cx, e->from)};
        if (from) from->frame_ns += modrt_cpu_ns() - t0;   /* (copying it to each listener is the emitter's cost) */
        if (JS_IsException(args[1])) {
            JS_FreeValue(m->cx, JS_GetException(m->cx));
            JS_FreeValue(m->cx, args[0]);
            JS_FreeValue(m->cx, args[2]);
            continue;
        }
        modtogether_deliver(m, "event", 3, args);
    }
}

/* ---- registries ---- */

typedef struct {
    char *mod;
    uint32_t id;
    char *json;
    size_t len;
    int raw;
} Entry;

typedef struct {
    char *name;
    Entry *entries;
    int n, cap;
    char **watchers;   /* mods' ids */
    int nwatchers;
    uint32_t next_id;
    int dirty;
    char owner[136];   /* the mod that made it ("" for Longshot's own): only a mod makes its own registries */
} Registry;

static Registry *registries;
static int nregistries;

static int built_in_registry(const char *name) {
    for (size_t i = 0; i < sizeof BUILT_IN_REGISTRIES / sizeof *BUILT_IN_REGISTRIES; i++)
        if (!strcmp(name, BUILT_IN_REGISTRIES[i])) return 1;
    return 0;
}

static Registry *registry_of(const char *name, int make) {
    for (int i = 0; i < nregistries; i++)
        if (!strcmp(registries[i].name, name)) return &registries[i];
    if (!make || nregistries >= MODTG_REGISTRIES) return NULL;
    Registry *grown = (Registry *)realloc(registries, sizeof *grown * (size_t)(nregistries + 1));
    if (!grown) return NULL;
    registries = grown;
    Registry *r = &registries[nregistries];
    memset(r, 0, sizeof *r);
    if (!(r->name = dupstr(name))) return NULL;
    nregistries++;
    return r;
}

/* The registry m adds to or watches: an existing one, one of Longshot's, or one of m's own made now ("<m>:<name>"); a
   registry of another mod exists once that mod made it. NULL with the exception thrown */
static Registry *registry_for(ModRt *m, const char *name) {
    Registry *r = registry_of(name, 0);
    if (r) return r;
    if (!built_in_registry(name)) {
        /* (its owner: the part before the last ':', registry_ok checked it is "owner/name:reg") */
        const char *colon = strrchr(name, ':');
        const size_t idl = colon ? (size_t)(colon - name) : 0;
        const int own = colon && idl == strlen(m->id) && !memcmp(name, m->id, idl);
        if (!own) {
            modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "registry \"%s\": no such registry (%.*s has not made it: a mod's "
                        "registry exists once that mod adds to it or watches it)", name, (int)idl, name);
            return NULL;
        }
        int made = 0;
        for (int i = 0; i < nregistries; i++) made += !strcmp(registries[i].owner, m->id);
        if (made >= MODTG_REGS_A_MOD) {
            modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "registry \"%s\": a mod may create %d registries", name,
                        MODTG_REGS_A_MOD);
            return NULL;
        }
    }
    if (!(r = registry_of(name, 1))) {
        modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "registry \"%s\": there may be %d registries in all", name,
                    MODTG_REGISTRIES);
        return NULL;
    }
    if (!built_in_registry(name)) snprintf(r->owner, sizeof r->owner, "%s", m->id);
    return r;
}

static void registry_drop_mod(const char *mod) {
    for (int i = 0; i < nregistries; i++) {
        Registry *r = &registries[i];
        int k = 0;
        for (int j = 0; j < r->n; j++) {
            if (!strcmp(r->entries[j].mod, mod)) {
                free(r->entries[j].mod), free(r->entries[j].json);
                r->dirty = 1;
                continue;
            }
            r->entries[k++] = r->entries[j];
        }
        r->n = k;
        k = 0;
        for (int j = 0; j < r->nwatchers; j++) {
            if (!strcmp(r->watchers[j], mod)) {
                free(r->watchers[j]);
                continue;
            }
            r->watchers[k++] = r->watchers[j];
        }
        r->nwatchers = k;
    }
}

static int by_load_order(const void *a, const void *b) {
    const Entry *x = (const Entry *)a, *y = (const Entry *)b;
    const int ox = order_of(x->mod), oy = order_of(y->mod);
    if (ox != oy) return ox < oy ? -1 : 1;
    return x->id < y->id ? -1 : x->id > y->id;
}

/* ---- the native object: longshot/mods's members ---- */

static JSValue n_on_deliver(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (argc < 1 || !JS_IsFunction(cx, argv[0]))
        return modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "onDeliver needs a function");
    JS_FreeValue(cx, m->deliver);
    m->deliver = JS_DupValue(cx, argv[0]);
    return JS_UNDEFINED;
}

static JSValue n_running(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return not_in_worker(m, "running()");
    const char *id = arg_str(m, argc, argv, 0, "longshot/mods running()");
    if (!id) return JS_EXCEPTION;
    const int r = modtogether_running(id) != NULL;
    JS_FreeCString(cx, id);
    return JS_NewBool(cx, r);
}

static JSValue n_caller(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    ModRt *m = mod_of(cx);
    if (m->parent) return not_in_worker(m, "caller()");
    return m->caller ? JS_NewString(cx, m->caller) : JS_NULL;
}

/* Whether a mod holds a permission, by its manifest's name ("items.grant", "net:wss://x.org", "net:*") */
static int holds(const ModRt *m, const char *perm) {
    if (!strncmp(perm, "net:", 4)) {
        if (m->granted >> LSAPI_PERM_NET_ANY & 1u) return 1;
        if (!strcmp(perm, "net:*")) return 0;
        char origin[300];
        const char *rest = NULL;
        if (!bnet_origin_of(perm + 4, origin, sizeof origin, &rest) || *rest) return 0;
        for (int i = 0; i < m->norigins; i++)
            if (!strcmp(m->origins[i], origin)) return 1;
        return 0;
    }
    for (int p = 1; p < LSAPI_PERM_COUNT; p++)
        if (!strcmp(lsapi_permissions[p].name, perm) && !strchr(perm, '<')) return (int)(m->granted >> p & 1u);
    return 0;
}

static JSValue n_caller_has(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return not_in_worker(m, "guard()");
    const char *perm = arg_str(m, argc, argv, 0, "longshot/mods guard()");
    if (!perm) return JS_EXCEPTION;
    const ModRt *c = m->caller ? modtogether_running(m->caller) : NULL;
    const int r = c ? holds(c, perm) : 1;
    JS_FreeCString(cx, perm);
    return JS_NewBool(cx, r);
}

static JSValue n_check_permission(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    const char *perm = arg_str(m, argc, argv, 0, "longshot/mods guard()");
    if (!perm) return JS_EXCEPTION;
    int ok = !strcmp(perm, "net:*");
    if (!ok && !strncmp(perm, "net:", 4)) {
        char origin[300];
        const char *rest = NULL;
        ok = bnet_origin_of(perm + 4, origin, sizeof origin, &rest) && !*rest;
    }
    for (int p = 1; !ok && p < LSAPI_PERM_COUNT; p++) ok = !strchr(lsapi_permissions[p].name, '<') && !strcmp(lsapi_permissions[p].name, perm);
    JSValue r = ok ? JS_UNDEFINED : modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/mods guard(): \"%s\" is not a "
                                                "permission of API %s", perm, LSAPI_VERSION);
    JS_FreeCString(cx, perm);
    return r;
}

static JSValue n_load(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return not_in_worker(m, "load()");
    const char *id = arg_str(m, argc, argv, 0, "longshot/mods load()");
    if (!id) return JS_EXCEPTION;
    const int kind = dep_kind(m, id);
    if (kind < 0 || kind == MOD_DEP_INCOMPATIBLE) {
        JSValue r = modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/mods load(\"%s\"): not one of %s's "
                                "dependencies (a mod loads only what its manifest names; \"? %s\" for an optional one)",
                                id, m->id, id);
        JS_FreeCString(cx, id);
        return r;
    }
    uint32_t pid = 0;
    JSValue promise = modtogether_promise(m, &pid);
    if (JS_IsException(promise)) {
        JS_FreeCString(cx, id);
        return promise;
    }
    Queued *q = (Queued *)calloc(1, sizeof *q);
    if (q && (q->caller = dupstr(m->id)) && (q->callee = dupstr(id))) {
        q->kind = Q_LOAD;
        q->promise = pid;
        q_push(q);
    } else if (q) {
        q_free(q);
    }
    JS_FreeCString(cx, id);
    return promise;
}

static JSValue n_call(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return not_in_worker(m, "a call to another mod");
    const char *id = arg_str(m, argc, argv, 0, "a call to another mod");
    if (!id) return JS_EXCEPTION;
    const char *name = arg_str(m, argc, argv, 1, "a call to another mod");
    if (!name) {
        JS_FreeCString(cx, id);
        return JS_EXCEPTION;
    }
    JSValue r;
    int64_t n = 0;
    if (argc < 3 || !JS_IsArray(argv[2]) || JS_GetLength(cx, argv[2], &n) < 0 || n > 16) {
        r = modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "a call to %s's %s: at most 16 arguments", id, name);
    } else {
        JSValue args[16];
        for (int64_t i = 0; i < n; i++) args[i] = JS_GetPropertyUint32(cx, argv[2], (uint32_t)i);
        r = call_export(m, id, name, (int)n, args);
        for (int64_t i = 0; i < n; i++) JS_FreeValue(cx, args[i]);
    }
    JS_FreeCString(cx, id);
    JS_FreeCString(cx, name);
    return r;
}

/* An import's function: data[0] the callee's id, data[1] the export's name */
static JSValue n_import_fn(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic, JSValueConst *data) {
    (void)this_val, (void)magic;
    ModRt *m = mod_of(cx);
    const char *id = JS_ToCString(cx, data[0]), *name = JS_ToCString(cx, data[1]);
    JSValue r = id && name ? (argc > 16 ? modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "a call to %s's %s: at most 16 "
                                                      "arguments", id, name)
                                        : call_export(m, id, name, argc, argv))
                           : JS_EXCEPTION;
    JS_FreeCString(cx, id);
    JS_FreeCString(cx, name);
    return r;
}

static JSValue n_listen(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return not_in_worker(m, "event()");
    const char *full = arg_str(m, argc, argv, 0, "longshot/mods event()");
    if (!full) return JS_EXCEPTION;
    const int on = argc > 1 && JS_ToBool(cx, argv[1]) > 0;
    JSValue r = JS_UNDEFINED;
    ModTogether *t = tg_of(m);
    if (!full_ok(full, NULL)) {
        r = modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/mods event(): \"%s\" is not an event's name", full);
    } else if (!t) {
        r = JS_ThrowOutOfMemory(cx);
    } else if (on && !listens(m, full)) {
        if (t->nlistens >= MODTG_LISTENS) {
            r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "a mod may listen to %d mods' events at once", MODTG_LISTENS);
        } else {
            char **grown = (char **)realloc(t->listens, sizeof *grown * (size_t)(t->nlistens + 1));
            if (grown) t->listens = grown;
            if (!grown || !(grown[t->nlistens] = dupstr(full))) r = JS_ThrowOutOfMemory(cx);
            else t->nlistens++;
        }
    } else if (!on) {
        for (int i = 0; i < t->nlistens; i++)
            if (!strcmp(t->listens[i], full)) {
                free(t->listens[i]);
                t->listens[i] = t->listens[--t->nlistens];
                break;
            }
    }
    JS_FreeCString(cx, full);
    return r;
}

static JSValue n_emit(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return not_in_worker(m, "emit()");
    const char *local = arg_str(m, argc, argv, 0, "longshot/mods emit()");
    if (!local) return JS_EXCEPTION;
    JSValue r = JS_UNDEFINED;
    ModTogether *t = tg_of(m);
    char full[200];
    if (!local_ok(local)) {
        r = modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/mods emit(): \"%s\" is not an event's short name", local);
    } else if (!t) {
        r = JS_ThrowOutOfMemory(cx);
    } else {
        if (t->emit_frame != modrt_frame_no) t->emit_frame = modrt_frame_no, t->emits = 0;
        snprintf(full, sizeof full, "%s:%s", m->id, local);
        char *text = NULL;
        size_t len = 0;
        char why[240] = "";
        const int ok = t->emits >= MODTG_EMITS_A_FRAME ? 2
                       : modrt_json_of(m, argc > 1 ? argv[1] : JS_NULL, "the data", MODTG_EVENT_BYTES, &text, &len, why,
                                       sizeof why);
        Emit *e = ok == 1 ? (Emit *)calloc(1, sizeof *e) : NULL;
        if (ok == 2)
            r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "a mod may emit %d events a frame", MODTG_EMITS_A_FRAME);
        else if (ok < 0)
            r = JS_EXCEPTION;
        else if (!ok)
            r = modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "event \"%s\" emit(): %s (an event's data is a value)", full, why);
        else if (!e || !(e->from = dupstr(m->id)) || !(e->name = dupstr(full))) {
            if (e) free(e->from), free(e->name);
            free(e), free(text);
            e = NULL;
            r = JS_ThrowOutOfMemory(cx);
        }
        if (e && !modrt_heap_charge(&m->heap, len + sizeof *e)) {
            free(e->from), free(e->name), free(e), free(text);
            e = NULL;
            r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "event \"%s\" emit(): its data does not fit in the mod's heap", full);
        } else if (e) {
            e->owner = m, e->charged = len + sizeof *e;
        }
        if (e) {
            e->json = text, e->len = len, e->raw = m->raw_data;
            *e_tail = e;
            e_tail = &e->next;
            t->emits++;
        }
    }
    JS_FreeCString(cx, local);
    return r;
}

static JSValue n_reg_add(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return not_in_worker(m, "registry()");
    const char *name = arg_str(m, argc, argv, 0, "registry add()");
    if (!name) return JS_EXCEPTION;
    JSValue r = JS_EXCEPTION;
    char *text = NULL;
    size_t len = 0;
    char why[240] = "";
    Registry *reg = NULL;
    int mine = 0;
    if (!registry_ok(name)) {
        r = modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "\"%s\" is not a registry's name", name);
        goto out;
    }
    const int ok = modrt_json_of(m, argc > 1 ? argv[1] : JS_NULL, "the entry", (size_t)LSAPI_VALUE_BYTES, &text, &len, why,
                                 sizeof why);
    if (ok < 0) goto out;
    if (!ok) {
        r = modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "registry \"%s\" add(): %s (an entry is a value)", name, why);
        goto out;
    }
    if (len > MODTG_ENTRY_BYTES) {   /* (a value, but past a registry's own limit: a limit, as the fake game says) */
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "registry \"%s\" add(): an entry is at most %zu bytes as JSON", name,
                        (size_t)MODTG_ENTRY_BYTES);
        goto out;
    }
    size_t all = len;   /* (every entry of this mod's, in every registry: host memory, capped per mod) */
    for (int i = 0; i < nregistries; i++)
        for (int j = 0; j < registries[i].n; j++)
            if (!strcmp(registries[i].entries[j].mod, m->id)) all += registries[i].entries[j].len;
    if (all > MODTG_REG_BYTES) {
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "registry \"%s\" add(): a mod's entries are at most %zu bytes in all",
                        name, (size_t)MODTG_REG_BYTES);
        goto out;
    }
    if (!(reg = registry_for(m, name))) goto out;
    for (int i = 0; i < reg->n; i++) mine += !strcmp(reg->entries[i].mod, m->id);
    if (mine >= MODTG_REG_ENTRIES) {
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "a mod may have %d entries in one registry", MODTG_REG_ENTRIES);
        goto out;
    }
    if (reg->n == reg->cap) {
        const int cap = reg->cap ? reg->cap * 2 : 8;
        Entry *grown = (Entry *)realloc(reg->entries, sizeof *grown * (size_t)cap);
        if (!grown) {
            r = JS_ThrowOutOfMemory(cx);
            goto out;
        }
        reg->entries = grown, reg->cap = cap;
    }
    Entry e = {dupstr(m->id), ++reg->next_id, text, len, m->raw_data};
    if (!e.mod) {
        r = JS_ThrowOutOfMemory(cx);
        goto out;
    }
    text = NULL;
    reg->entries[reg->n++] = e;
    reg->dirty = 1;
    r = JS_NewUint32(cx, e.id);
out:
    free(text);
    JS_FreeCString(cx, name);
    return r;
}

static JSValue n_reg_remove(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return not_in_worker(m, "registry()");
    const char *name = arg_str(m, argc, argv, 0, "registry remove()");
    if (!name) return JS_EXCEPTION;
    uint32_t id = 0;
    if (argc > 1) JS_ToUint32(cx, &id, argv[1]);
    Registry *reg = registry_of(name, 0);
    for (int i = 0; reg && i < reg->n; i++)
        if (reg->entries[i].id == id && !strcmp(reg->entries[i].mod, m->id)) {
            free(reg->entries[i].mod), free(reg->entries[i].json);
            memmove(&reg->entries[i], &reg->entries[i + 1], sizeof *reg->entries * (size_t)(reg->n - i - 1));
            reg->n--;
            reg->dirty = 1;
            break;
        }
    JS_FreeCString(cx, name);
    return JS_UNDEFINED;
}

static JSValue n_reg_list(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return not_in_worker(m, "registry()");
    const char *name = arg_str(m, argc, argv, 0, "registry list()");
    if (!name) return JS_EXCEPTION;
    Registry *reg = registry_of(name, 0);
    JS_FreeCString(cx, name);
    JSValue out = JS_NewArray(cx);
    if (JS_IsException(out) || !reg || !reg->n) return out;
    Entry *sorted = (Entry *)malloc(sizeof *sorted * (size_t)reg->n);
    if (!sorted) {
        JS_FreeValue(cx, out);
        return JS_ThrowOutOfMemory(cx);
    }
    memcpy(sorted, reg->entries, sizeof *sorted * (size_t)reg->n);
    qsort(sorted, (size_t)reg->n, sizeof *sorted, by_load_order);
    const int net = modtogether_has_net(m);
    uint32_t k = 0;
    for (int i = 0; i < reg->n; i++) {
        if (sorted[i].raw && net) continue;   /* (spec 12.5) */
        JSValue o = JS_NewObject(cx), v = modrt_json_parse(m, sorted[i].json, sorted[i].len);
        if (JS_IsException(o) || JS_IsException(v) ||
            JS_DefinePropertyValueStr(cx, o, "mod", JS_NewString(cx, sorted[i].mod), JS_PROP_ENUMERABLE) < 0 ||
            JS_DefinePropertyValueStr(cx, o, "entry", v, JS_PROP_ENUMERABLE) < 0) {
            JS_FreeValue(cx, o);
            if (!JS_IsException(v)) JS_FreeValue(cx, v);   /* (not taken when o failed first) */
            free(sorted);
            JS_FreeValue(cx, out);
            return JS_EXCEPTION;
        }
        JS_SetPropertyUint32(cx, out, k++, o);
    }
    free(sorted);
    return out;
}

static JSValue n_reg_watch(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return not_in_worker(m, "registry()");
    const char *name = arg_str(m, argc, argv, 0, "registry changed.on()");
    if (!name) return JS_EXCEPTION;
    const int on = argc > 1 && JS_ToBool(cx, argv[1]) > 0;
    JSValue r = JS_UNDEFINED;
    Registry *reg = !registry_ok(name) ? NULL : on ? registry_for(m, name) : registry_of(name, 0);
    if (on && !reg) {
        JS_FreeCString(cx, name);
        return JS_EXCEPTION;
    }
    if (reg) {
        int at = -1;
        for (int i = 0; i < reg->nwatchers; i++)
            if (!strcmp(reg->watchers[i], m->id)) at = i;
        if (on && at < 0) {
            char **grown = (char **)realloc(reg->watchers, sizeof *grown * (size_t)(reg->nwatchers + 1));
            if (grown && (grown[reg->nwatchers] = dupstr(m->id))) reg->nwatchers++;
            if (grown) reg->watchers = grown;
        } else if (!on && at >= 0) {
            free(reg->watchers[at]);
            reg->watchers[at] = reg->watchers[--reg->nwatchers];
        }
    } else if (on) {
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "registry \"%s\": there may be %d registries in all", name,
                        MODTG_REGISTRIES);
    }
    JS_FreeCString(cx, name);
    return r;
}

static JSValue n_claimant(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return not_in_worker(m, "claimant()");
    const char *claim = arg_str(m, argc, argv, 0, "longshot/mods claimant()");
    if (!claim) return JS_EXCEPTION;
    /* (the mod that holds it now, else the running mod whose manifest declares it: claims.c keeps it for that one) */
    const char *h = modrt_claim_holder(claim);
    if (!h) h = modrt_claim_declarer(claim, NULL);
    JSValue r = h && modtogether_running(h) ? JS_NewString(cx, h) : JS_NULL;
    JS_FreeCString(cx, claim);
    return r;
}

static JSValue n_claims(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    ModRt *m = mod_of(cx);
    if (m->parent) return not_in_worker(m, "claims()");
    /* (its manifest's claims, which the resolver gave it alone: claims.c keeps them for it) */
    JSValue a = JS_NewArray(cx);
    for (int i = 0; m->man && !JS_IsException(a) && i < m->man->nclaims; i++)
        JS_SetPropertyUint32(cx, a, (uint32_t)i, JS_NewString(cx, m->man->claims[i]));
    return a;
}

int modtogether_js_define(ModRt *m, JSValueConst native) {
    JSContext *cx = m->cx;
    static const struct {
        const char *name;
        JSCFunction *fn;
        int length;
    } fns[] = {
        {"onDeliver", n_on_deliver, 1}, {"running", n_running, 1}, {"caller", n_caller, 0},
        {"callerHas", n_caller_has, 1}, {"checkPermission", n_check_permission, 1}, {"load", n_load, 1},
        {"call", n_call, 3}, {"listen", n_listen, 2}, {"emit", n_emit, 2}, {"regAdd", n_reg_add, 2},
        {"regRemove", n_reg_remove, 2}, {"regList", n_reg_list, 1}, {"regWatch", n_reg_watch, 2},
        {"claimant", n_claimant, 1}, {"claims", n_claims, 0},
    };
    int ok = JS_DefinePropertyValueStr(cx, native, "context",
                                       JS_NewString(cx, m->parent ? "worker" : "mod"), JS_PROP_ENUMERABLE) >= 0 &&
             JS_DefinePropertyValueStr(cx, native, "self", JS_NewString(cx, m->parent ? m->parent->id : m->id),
                                       JS_PROP_ENUMERABLE) >= 0;
    for (size_t i = 0; ok && i < sizeof fns / sizeof *fns; i++)
        ok = JS_DefinePropertyValueStr(cx, native, fns[i].name, JS_NewCFunction(cx, fns[i].fn, fns[i].name, fns[i].length),
                                       JS_PROP_ENUMERABLE) >= 0;
    /* (longshot) inspect(), logs() and the switches of other mods: a system mod's only (host/modapi/inspect.c) */
    return ok && modworker_define(m, native) && modnet_define(m, native) && modinspect_define(m, native);
}

/* ---- imports: "mod:<id>" ---- */

int modtogether_import_ok(JSContext *cx, ModRt *m, const char *id) {
    if (m->parent) {
        JS_ThrowReferenceError(cx, "import \"mod:%s\" in a worker: a worker calls no other mod (its mod does)", id);
        return 0;
    }
    if (!mod_id_valid(id)) {
        JS_ThrowReferenceError(cx, "import \"mod:%s\": not a mod's id (owner/name)", id);
        return 0;
    }
    const int kind = dep_kind(m, id);
    /* (longshot) an optional dependency on a system mod is imported: it is always there (the build's), so its exports are
       known even while it is off, and a call is refused (not-running) then. Any other optional one may not be there */
    const int system_optional = (kind == MOD_DEP_OPTIONAL || kind == MOD_DEP_HIDDEN) && modrt_system_manifest(id);
    if ((kind == MOD_DEP_OPTIONAL || kind == MOD_DEP_HIDDEN) && !system_optional) {
        JS_ThrowReferenceError(cx, "import \"mod:%s\": an optional dependency is not imported (it may not be there): "
                               "use `await load(\"%s\")` of \"longshot/mods\", which gives its exports or null", id, id);
        return 0;
    }
    if (kind != MOD_DEP_REQUIRED && kind != MOD_DEP_UNORDERED && !system_optional) {
        JS_ThrowReferenceError(cx, "import \"mod:%s\": %s is not one of %s's dependencies (its manifest's "
                               "\"dependencies\" names the mods it imports)", id, id, m->id);
        return 0;
    }
    if (!(system_optional ? modrt_system_manifest(id) : modrt_loaded_manifest(id))) {
        JS_ThrowReferenceError(cx, "import \"mod:%s\": %s does not load", id, id);
        return 0;
    }
    return 1;
}

static int import_init(JSContext *cx, JSModuleDef *def) {
    JSValue idv = JS_GetModulePrivateValue(cx, def);
    const char *id = JS_ToCString(cx, idv);
    const ModManifest *man = id ? exports_of(id) : NULL;
    int ok = id != NULL;
    for (int i = 0; ok && man && i < man->nexports; i++) {
        JSValue data[2] = {JS_DupValue(cx, idv), JS_NewString(cx, man->exports[i])};
        JSValue fn = JS_NewCFunctionData(cx, n_import_fn, 0, 0, 2, data);
        JS_FreeValue(cx, data[0]);
        JS_FreeValue(cx, data[1]);
        ok = !JS_IsException(fn) && JS_SetModuleExport(cx, def, man->exports[i], fn) >= 0;
    }
    JS_FreeCString(cx, id);
    JS_FreeValue(cx, idv);
    return ok ? 0 : -1;
}

JSModuleDef *modtogether_module(JSContext *cx, ModRt *m, const char *name) {
    (void)m;
    const char *id = name + 4;
    const ModManifest *man = exports_of(id);   /* (modtogether_import_ok said which is taken: a system mod's only as optional) */
    if (!man) {
        JS_ThrowReferenceError(cx, "import \"%s\": %s does not load", name, id);
        return NULL;
    }
    JSModuleDef *def = JS_NewCModule(cx, name, import_init);
    if (!def) return NULL;
    for (int i = 0; i < man->nexports; i++)
        if (JS_AddModuleExport(cx, def, man->exports[i]) < 0) return NULL;
    if (JS_SetModulePrivateValue(cx, def, JS_NewString(cx, id)) < 0) return NULL;
    return def;
}

/* ---- the mods' lives ---- */

void modtogether_started(ModRt *m) {
    (void)m;   /* (its declared claims are its own from the resolver on: claims.c asks the loader, modrt_claim_declarer) */
}

void modtogether_gone(ModRt *m) {
    if (m->parent) {   /* (a worker's runtime: it has no promises, listens or entries of the mods API) */
        if (m->tg) {
            for (int i = 0; i < m->tg->npending; i++)
                JS_FreeValue(m->cx, m->tg->pending[i].resolve), JS_FreeValue(m->cx, m->tg->pending[i].reject);
            free(m->tg->pending);
            free(m->tg);
            m->tg = NULL;
        }
        return;
    }
    /* what was queued: calls to it are answered (not running), anything of its own dropped */
    Queued *keep = NULL, **kt = &keep, *answers = NULL;
    for (Queued *q = q_head, *next; q; q = next) {
        next = q->next;
        q->next = NULL;
        if (!strcmp(q->caller, m->id)) {   /* (no one waits for it now) */
            q_free(q);
        } else if (q->kind == Q_CALL && !strcmp(q->callee, m->id)) {
            q->next = answers;
            answers = q;
        } else {
            *kt = q, kt = &q->next;
        }
    }
    q_head = keep, q_tail = keep ? kt : &q_head;   /* (kt is &keep when nothing was kept: a local's address) */
    for (Queued *q = answers, *next; q; q = next) {
        next = q->next;
        answer_error(q->caller, q->callee, q->promise, "not-running", "%s stopped before it answered", q->callee);
        q_free(q);
    }
    for (Awaiting **pp = &awaiting; *pp;) {
        Awaiting *a = *pp;
        if (!strcmp(a->callee, m->id) || !strcmp(a->caller, m->id)) {
            *pp = a->next;
            if (strcmp(a->caller, m->id))
                answer_error(a->caller, a->callee, a->promise, "not-running", "%s stopped before it answered", a->callee);
            free(a->caller), free(a->callee), free(a->name);
            free(a);
        } else {
            pp = &a->next;
        }
    }
    Emit *ekeep = NULL, **et = &ekeep;
    for (Emit *e = e_head, *next; e; e = next) {
        next = e->next;
        e->next = NULL;
        if (!strcmp(e->from, m->id)) {
            emit_free(e);
        } else {
            *et = e, et = &e->next;
        }
    }
    e_head = ekeep, e_tail = ekeep ? et : &e_head;   /* (the same: et is &ekeep when nothing was kept) */
    registry_drop_mod(m->id);
    modworker_gone(m);
    modnet_gone(m);
    if (m->tg) {
        for (int i = 0; i < m->tg->npending; i++)
            JS_FreeValue(m->cx, m->tg->pending[i].resolve), JS_FreeValue(m->cx, m->tg->pending[i].reject);
        free(m->tg->pending);
        for (int i = 0; i < m->tg->nlistens; i++) free(m->tg->listens[i]);
        free(m->tg->listens);
        free(m->tg);
        m->tg = NULL;
    }
}

/* ---- the step ---- */

static int registries_dirty(void) {
    for (int i = 0; i < nregistries; i++)
        if (registries[i].dirty) return 1;
    return 0;
}

void modtogether_frame(void) {
    /* what came from outside first: the network and the workers (their listeners may call other mods, answered below) */
    modnet_frame();
    modworker_frame();
    /* then rounds, as long as something is waiting (at most MODTG_ROUNDS; the rest waits for the next frame): the events
       emitted, in their order; the registries that changed; the calls between mods and their answers. What a round's
       callbacks emit, change or call is the next round's, so an event emitted in an export's call is heard in this step */
    Queued *later = NULL, **later_tail = &later;   /* (calls and answers whose caller's frame budget is spent) */
    for (int round = 0; round < MODTG_ROUNDS && (e_head || q_head || registries_dirty()); round++) {
        Emit *list = e_head;
        e_head = NULL, e_tail = &e_head;
        for (Emit *e = list, *next; e; e = next) {
            next = e->next;
            deliver_emit(e);
            emit_free(e);
        }
        for (int i = 0; i < nregistries; i++) {
            if (!registries[i].dirty) continue;
            registries[i].dirty = 0;
            for (int k = 0; k < modrt_nrunning; k++) {
                /* (taken again for each mod: a listener may make a registry, which moves the table (registry_of's realloc),
                   or watch one, which moves its watchers) */
                const Registry *r = &registries[i];
                ModRt *m = modrt_running[k];
                int watches = 0;
                for (int j = 0; j < r->nwatchers && !watches; j++) watches = !strcmp(r->watchers[j], m->id);
                if (!watches || m->stopped) continue;
                JSValue arg = JS_NewString(m->cx, r->name);
                modtogether_deliver(m, "registry", 1, &arg);
            }
        }
        Queued *batch = q_head;
        q_head = NULL, q_tail = &q_head;
        for (Queued *q = batch, *next; q; q = next) {
            next = q->next;
            const int wait = q->kind == Q_CALL ? run_call(q) : q->kind == Q_ANSWER ? run_answer(q) : (run_load(q), 0);
            if (wait) {
                q->next = NULL;
                *later_tail = q;
                later_tail = &q->next;
            } else {
                q_free(q);
            }
        }
    }
    if (later) {   /* (first in the next frame's step, in their order) */
        *later_tail = q_head;
        if (!q_head) q_tail = later_tail;
        q_head = later;
    }
}
