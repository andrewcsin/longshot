/* longshot/worker (Modding API spec 7.4): a mod's workers. A worker is another interpreter of the same mod, made on a
   thread of a small pool of the host's (low priority, MODWORKER_THREADS threads whatever the mods ask), with no game API:
   it imports "longshot", "longshot/log", "longshot/worker" and its mod's own files (runtime.c's module_normalize). It
   talks to its mod by messages, copied as the API's structured values (JSON's data, at most MODWORKER_MESSAGE_BYTES,
   MODWORKER_QUEUE waiting each way). Its allocations count against its mod's heap (runtime.c's charge).

   A worker runs in turns: its entry module first, then one message at a time, each a callback of its own runtime under
   MODWORKER_CALL_NS (its entry under MODRT_ENTRY_NS, as a mod's). A pool thread takes a worker that has a turn to run,
   and no two threads run one worker at once, so each runtime is entered by one thread at a time (JS_UpdateStackTop
   anchors its stack check at each entry). Faults are counted as a mod's are; at MODRT_FAULTS in a minute the worker is
   stopped, and its mod hears both (its `error` event). What a worker posts reaches its mod at the together step of the
   acquire phase (modworker_frame, on the main thread).

   The guide is assets/modding/docs/workers.md.

   Also here, as the runtime's other thread: the watchdog (modrt_watch, modrt_internal.h "time"). */
#include "together.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif
#include <windows.h>   /* (Windows' own, or host/posix's on Linux: SRWLOCK, CONDITION_VARIABLE, CreateThread) */

#define MODWORKER_THREADS 2           /* the pool: the CPU saturates first in this game (docs/dev/reference/architecture.md) */
#define MODWORKER_STACK ((SIZE_T)4 << 20)   /* (MODRT_STACK of it is the interpreter's, with room under it) */

typedef struct Msg {
    struct Msg *next;
    char *json;
    size_t len;
    ModRtHeap *heap;   /* the mod's heap, which pays for it while it waits (its workers go before it does) */
} Msg;

#define MODWORKER_QUEUE_BYTES ((size_t)8 << 20)   /* JSON waiting each way, a worker */

typedef struct Note {   /* a fault the mod hears about */
    struct Note *next;
    char *text;
    int stopped;
} Note;

typedef struct Worker {
    struct Worker *next;
    ModRt *mod;              /* the mod (main thread's); a pool thread reads only its heap, root and id through rt */
    int id;
    char *path, *label;
    ModRt *rt;               /* made, entered and destroyed by a pool thread while busy; by the main thread once stopped */
    Msg *in, **in_tail;      /* mod -> worker */
    int nin;
    Msg *out, **out_tail;    /* worker -> mod */
    int nout;
    size_t in_bytes, out_bytes;   /* JSON waiting each way (MODWORKER_QUEUE_BYTES) */
    uint64_t last_turn;      /* when it last had a turn: the pool takes the one that waited longest */
    Note *notes, **notes_tail;
    int started, busy, stop, done;   /* done: it will run no more (stopped, failed or finished): reaped by the main thread */
    int abandoned;           /* its mod was destroyed during a turn: the pool thread destroys it when the turn ends; mod is
                                then only the struct modrt_destroy left (its heap, root and flags), freed by the last */
    int told_done;
} Worker;

static SRWLOCK lock = SRWLOCK_INIT;
static CONDITION_VARIABLE work = CONDITION_VARIABLE_INIT, idle = CONDITION_VARIABLE_INIT;
static Worker *workers;
static int threads;
static uint64_t turns;

static char *dupstr(const char *s) {
    const size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

static void msgs_free(Msg *m) {
    while (m) {
        Msg *n = m->next;
        if (m->heap) modrt_heap_uncharge(m->heap, m->len + sizeof *m);
        free(m->json);
        free(m);
        m = n;
    }
}

/* (under the lock) a note for the mod */
static void note(Worker *w, const char *text, int stopped) {
    Note *n = (Note *)calloc(1, sizeof *n);
    if (!n || !(n->text = dupstr(text))) {
        free(n);
        return;
    }
    n->stopped = stopped;
    *w->notes_tail = n;
    w->notes_tail = &n->next;
}

/* One turn of a worker, on a pool thread, outside the lock: its entry, or one message. msg is taken */
static void turn(Worker *w, Msg *msg) {
    char why[320] = "";
    if (!w->rt) {
        ModRt *rt = modrt_create_worker(w->mod, w->label, why, sizeof why);
        /* (its runtime is the worker's before its entry runs: the entry may post to its mod, and its mod may stop it) */
        AcquireSRWLockExclusive(&lock);
        w->rt = rt;
        if (rt && w->stop) __atomic_store_n(&rt->cancel, 1, __ATOMIC_RELAXED), longshot_qjs_poll_soon(rt->cx);
        ReleaseSRWLockExclusive(&lock);
        if (rt && !modrt_run_entry(rt, w->path, why, sizeof why)) {
            AcquireSRWLockExclusive(&lock);
            w->rt = NULL;
            ReleaseSRWLockExclusive(&lock);
            modrt_destroy(rt);
            rt = NULL;
        }
        AcquireSRWLockExclusive(&lock);
        if (!rt) {
            char text[400];
            snprintf(text, sizeof text, "the worker %s did not start: %s", w->path, why);
            note(w, text, 1);
            w->done = 1;
        }
        ReleaseSRWLockExclusive(&lock);
        if (!rt) hos_log_at(MODRT_LOG_WARN, "script runtime: %s did not start: %s", w->label, why);
        msgs_free(msg);
        return;
    }
    if (!msg) return;
    JS_UpdateStackTop(w->rt->rt);
    const int faults = w->rt->faults_total;
    JSValue v = modrt_json_parse(w->rt, msg->json, msg->len);
    msgs_free(msg);
    if (JS_IsException(v)) {
        JS_FreeValue(w->rt->cx, JS_GetException(w->rt->cx));
        modrt_fault(w->rt, "a message", "it could not be read (out of memory)");
    } else {
        modtogether_deliver(w->rt, "parent-message", 1, &v);
    }
    if (w->rt->faults_total != faults || w->rt->stopped) {
        AcquireSRWLockExclusive(&lock);
        note(w, w->rt->stopped ? w->rt->stop_why : w->rt->last_fault, w->rt->stopped);
        if (w->rt->stopped) w->done = 1;
        ReleaseSRWLockExclusive(&lock);
    }
}

static void worker_free(Worker *w);

/* (under the lock, on a pool thread) an abandoned worker whose turn ended: off the list and destroyed, and its mod's struct
   freed with its last */
static void reap_abandoned(Worker *w) {
    for (Worker **pp = &workers; *pp; pp = &(*pp)->next)
        if (*pp == w) {
            *pp = w->next;
            break;
        }
    ModRt *rt = w->rt, *mod = w->mod;
    w->rt = NULL;
    ReleaseSRWLockExclusive(&lock);
    if (rt) {
        JS_UpdateStackTop(rt->rt);
        modrt_destroy(rt);
    }
    hos_log_at(MODRT_LOG_INFO, "script runtime: %s ended its turn after its mod had gone", w->label);
    AcquireSRWLockExclusive(&lock);
    worker_free(w);
    if (!--mod->workers_left && mod->free_later) modrt_free_shell(mod);
}

static DWORD WINAPI pool_main(void *arg) {
    (void)arg;
    AcquireSRWLockExclusive(&lock);
    for (;;) {
        /* (round robin: of the workers with a turn to run, the one whose last turn is oldest, so a mod's busy worker
           cannot starve another's) */
        Worker *w = NULL;
        for (Worker *x = workers; x; x = x->next)
            if (!x->busy && !x->done && !x->stop && (!x->started || x->nin) && (!w || x->last_turn < w->last_turn)) w = x;
        if (!w) {
            SleepConditionVariableSRW(&work, &lock, INFINITE, 0);
            continue;
        }
        w->busy = 1;
        w->last_turn = ++turns;
        Msg *msg = NULL;
        if (w->started && w->in) {
            msg = w->in;
            w->in = msg->next;
            if (!w->in) w->in_tail = &w->in;
            w->nin--;
            w->in_bytes -= msg->len;
            msg->next = NULL;
        }
        w->started = 1;
        ReleaseSRWLockExclusive(&lock);
        turn(w, msg);
        AcquireSRWLockExclusive(&lock);
        w->busy = 0;
        if (w->abandoned) reap_abandoned(w);
        WakeAllConditionVariable(&idle);
    }
    return 0;
}

/* (under the lock) the pool started, once: 1 when it has a thread */
static int pool_start(void) {
    while (threads < MODWORKER_THREADS) {
        HANDLE t = CreateThread(NULL, MODWORKER_STACK, pool_main, NULL, 0, NULL);
        if (!t) break;
        SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
        CloseHandle(t);
        threads++;
    }
    return threads > 0;
}

/* Stops w and waits for a turn that runs now to end (interrupted at its next check), then gives back its runtime. On the
   main thread. Under the lock on entry and on return */
static void stop_and_wait(Worker *w) {
    w->stop = 1;
    if (w->rt) __atomic_store_n(&w->rt->cancel, 1, __ATOMIC_RELAXED), longshot_qjs_poll_soon(w->rt->cx);
    while (w->busy) SleepConditionVariableSRW(&idle, &lock, INFINITE, 0);
    w->done = 1;
    ModRt *rt = w->rt;
    w->rt = NULL;
    if (rt) {
        ReleaseSRWLockExclusive(&lock);
        JS_UpdateStackTop(rt->rt);
        modrt_destroy(rt);
        AcquireSRWLockExclusive(&lock);
    }
}

static void worker_free(Worker *w) {
    msgs_free(w->in);
    msgs_free(w->out);
    for (Note *n = w->notes; n;) {
        Note *next = n->next;
        free(n->text);
        free(n);
        n = next;
    }
    free(w->path), free(w->label);
    free(w);
}

/* (under the lock) the mod's worker of that id, not done, or NULL */
static Worker *find(ModRt *m, int id) {
    for (Worker *w = workers; w; w = w->next)
        if (w->mod == m && w->id == id) return w;
    return NULL;
}

/* ---- the watchdog ----

   One thread for every runtime (a mod's, a worker's, a content module's), started with the first: each MODRT_WATCH_TICK_MS it
   looks at each runtime's watch_at and cancel, and has the interpreter of one whose call is past its budget, or of a
   worker being stopped, ask its interrupt handler at its next step (longshot_qjs_poll_soon). The handler decides
   (runtime.c on_interrupt). With no runtime it sleeps until one is made. The list is taken shared by the thread and
   exclusive by modrt_watch, so a runtime is off it before its context is freed. */

static SRWLOCK watch_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE watch_some = CONDITION_VARIABLE_INIT;
static ModRt **watched;
static int nwatched, capwatched, watch_started;

static DWORD WINAPI watch_main(void *arg) {
    (void)arg;
    for (;;) {
        AcquireSRWLockShared(&watch_lock);
        while (!nwatched) SleepConditionVariableSRW(&watch_some, &watch_lock, INFINITE, CONDITION_VARIABLE_LOCKMODE_SHARED);
        const int64_t now = hos_now_ns();
        for (int i = 0; i < nwatched; i++) {
            ModRt *m = watched[i];
            const int64_t at = __atomic_load_n(&m->watch_at, __ATOMIC_RELAXED);
            if ((at && now >= at) || __atomic_load_n(&m->cancel, __ATOMIC_RELAXED)) longshot_qjs_poll_soon(m->cx);
        }
        ReleaseSRWLockShared(&watch_lock);
        Sleep(MODRT_WATCH_TICK_MS);
    }
    return 0;
}

void modrt_watch(ModRt *m, int on) {
    AcquireSRWLockExclusive(&watch_lock);
    int at = -1;
    for (int i = 0; i < nwatched && at < 0; i++)
        if (watched[i] == m) at = i;
    if (!on && at >= 0) {
        watched[at] = watched[--nwatched];
    } else if (on && at < 0) {
        if (nwatched == capwatched) {
            const int cap = capwatched ? capwatched * 2 : 16;
            ModRt **grown = (ModRt **)realloc(watched, sizeof *grown * (size_t)cap);
            if (grown) watched = grown, capwatched = cap;
        }
        if (nwatched < capwatched) {   /* (no room: not watched, as before there was a watchdog; its budgets still hold) */
            watched[nwatched++] = m;
            if (!watch_started) {
                HANDLE t = CreateThread(NULL, 64 << 10, watch_main, NULL, 0, NULL);
                if (t) {
                    SetThreadPriority(t, THREAD_PRIORITY_ABOVE_NORMAL);   /* (it must run while the main thread is busy) */
                    CloseHandle(t);
                    watch_started = 1;
                }
            }
            WakeAllConditionVariable(&watch_some);
        }
    }
    ReleaseSRWLockExclusive(&watch_lock);
}

/* ---- the native members ---- */

static ModRt *mod_of(JSContext *cx) { return (ModRt *)JS_GetContextOpaque(cx); }

/* A message refused for its size (bindings.c's json_put says "more than N bytes as JSON"): a limit of workers, LimitError;
   any other refusal is the value's, ArgumentError (as the fake game says) */
static int too_big(const char *why) { return strstr(why, "bytes as JSON") != NULL; }

static JSValue n_start(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return modrt_throw(m, LSAPI_E_CONTEXT, NULL, NULL, "longshot/worker start(): a worker starts no workers");
    if (argc < 1 || !JS_IsString(argv[0]))
        return modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/worker start(): the module's path is a string");
    const char *path = JS_ToCString(cx, argv[0]);
    if (!path) return JS_EXCEPTION;
    /* the module, by its path in the mod's folder ("./gen.js" or "src/gen.ts"); runtime.c reads it inside the folder and
       compiles a TypeScript one (ts.c) */
    const char *rel = !strncmp(path, "./", 2) ? path + 2 : path;
    const size_t n = strlen(rel);
    JSValue r = JS_UNDEFINED;
    if (!n || rel[0] == '/' || rel[0] == '\\' || strstr(rel, "..") || strchr(rel, '\\') || n > 512 ||
        (!(n > 3 && !strcmp(rel + n - 3, ".js")) && !(n > 4 && !strcmp(rel + n - 4, ".mjs")) && !modrt_ts_is(rel))) {
        r = modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/worker start(\"%s\"): a .js, .mjs, .ts, .tsx or .mts "
                        "file of the mod's own folder, by its path there", path);
        JS_FreeCString(cx, path);
        return r;
    }
    AcquireSRWLockExclusive(&lock);
    int running = 0, top = 0;
    for (Worker *w = workers; w; w = w->next)
        if (w->mod == m) {
            running += !w->done && !w->stop;
            if (w->id > top) top = w->id;
        }
    Worker *w = NULL;
    if (running >= MODWORKER_MAX) {
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "longshot/worker start(): a mod runs %d workers at once",
                        MODWORKER_MAX);
    } else if (!pool_start()) {
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "longshot/worker start(): the workers' threads could not start");
    } else if (!(w = (Worker *)calloc(1, sizeof *w))) {
        r = JS_ThrowOutOfMemory(cx);
    } else {
        char label[200];
        w->mod = m;
        w->id = top + 1;
        snprintf(label, sizeof label, "%s (worker %d, %s)", m->id, w->id, rel);
        w->path = dupstr(rel);
        w->label = dupstr(label);
        w->in_tail = &w->in, w->out_tail = &w->out, w->notes_tail = &w->notes;
        if (!w->path || !w->label) {
            worker_free(w);
            r = JS_ThrowOutOfMemory(cx);
        } else {
            w->next = workers;
            workers = w;
            WakeAllConditionVariable(&work);
            r = JS_NewInt32(cx, w->id);
        }
    }
    ReleaseSRWLockExclusive(&lock);
    if (w && !JS_IsException(r))
        hos_log_at(MODRT_LOG_INFO, "script runtime: %s starts", w->label);
    JS_FreeCString(cx, path);
    return r;
}

static JSValue n_post(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return modrt_throw(m, LSAPI_E_CONTEXT, NULL, NULL, "worker post(): a worker posts to its parent");
    int32_t id = 0;
    if (argc < 1 || JS_ToInt32(cx, &id, argv[0])) return JS_EXCEPTION;
    char *text = NULL;
    size_t len = 0;
    char why[240] = "";
    const int ok = modrt_json_of(m, argc > 1 ? argv[1] : JS_NULL, "the message", MODWORKER_MESSAGE_BYTES, &text, &len, why,
                                 sizeof why);
    if (ok < 0) return JS_EXCEPTION;
    if (!ok) return modrt_throw(m, too_big(why) ? LSAPI_E_LIMIT : LSAPI_E_ARGUMENT, NULL, NULL, "worker post(): %s (a "
                                "message is a value)", why);
    Msg *msg = (Msg *)calloc(1, sizeof *msg);
    if (!msg) {
        free(text);
        return JS_ThrowOutOfMemory(cx);
    }
    msg->json = text, msg->len = len;
    JSValue r = JS_UNDEFINED;
    AcquireSRWLockExclusive(&lock);
    Worker *w = find(m, id);
    if (!w || w->done || w->stop) {
        r = modrt_throw(m, LSAPI_E_CONTEXT, NULL, NULL, "worker post(): the worker has stopped");
    } else if (w->nin >= MODWORKER_QUEUE) {
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "worker post(): %d messages wait for the worker already",
                        MODWORKER_QUEUE);
    } else if (w->in_bytes + len > MODWORKER_QUEUE_BYTES) {
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "worker post(): the messages waiting for the worker would pass %zu "
                        "bytes", MODWORKER_QUEUE_BYTES);
    } else if (!modrt_heap_charge(&m->heap, len + sizeof *msg)) {
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "worker post(): the message does not fit in the mod's heap");
    } else {
        msg->heap = &m->heap;
        *w->in_tail = msg;
        w->in_tail = &msg->next;
        w->nin++;
        w->in_bytes += len;
        msg = NULL;
        WakeAllConditionVariable(&work);
    }
    ReleaseSRWLockExclusive(&lock);
    msgs_free(msg);
    return r;
}

static JSValue n_stop(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return modrt_throw(m, LSAPI_E_CONTEXT, NULL, NULL, "worker terminate(): only its mod stops a worker");
    int32_t id = 0;
    if (argc < 1 || JS_ToInt32(cx, &id, argv[0])) return JS_EXCEPTION;
    AcquireSRWLockExclusive(&lock);
    Worker *w = find(m, id);
    if (w) {   /* (not waited for here: the mod's callback goes on; the main thread reaps it at the together step) */
        w->stop = 1;
        w->told_done = 1;   /* (the mod asked: its script forgot the worker already) */
        if (w->rt) __atomic_store_n(&w->rt->cancel, 1, __ATOMIC_RELAXED), longshot_qjs_poll_soon(w->rt->cx);
    }
    ReleaseSRWLockExclusive(&lock);
    return JS_UNDEFINED;
}

static JSValue n_parent_post(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (!m->parent)
        return modrt_throw(m, LSAPI_E_CONTEXT, NULL, NULL, "parent.post(): only a worker has a parent");
    char *text = NULL;
    size_t len = 0;
    char why[240] = "";
    const int ok = modrt_json_of(m, argc > 0 ? argv[0] : JS_NULL, "the message", MODWORKER_MESSAGE_BYTES, &text, &len, why,
                                 sizeof why);
    if (ok < 0) return JS_EXCEPTION;
    if (!ok) return modrt_throw(m, too_big(why) ? LSAPI_E_LIMIT : LSAPI_E_ARGUMENT, NULL, NULL, "parent.post(): %s (a "
                                "message is a value)", why);
    Msg *msg = (Msg *)calloc(1, sizeof *msg);
    if (!msg) {
        free(text);
        return JS_ThrowOutOfMemory(cx);
    }
    msg->json = text, msg->len = len;
    JSValue r = JS_UNDEFINED;
    AcquireSRWLockExclusive(&lock);
    Worker *w = NULL;
    for (Worker *x = workers; x && !w; x = x->next)
        if (x->rt == m) w = x;
    if (!w || w->stop) {
        r = modrt_throw(m, LSAPI_E_CONTEXT, NULL, NULL, "parent.post(): the worker is stopping");
    } else if (w->nout >= MODWORKER_QUEUE) {
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "parent.post(): %d messages wait for the mod already (it hears "
                        "them once a frame)", MODWORKER_QUEUE);
    } else if (w->out_bytes + len > MODWORKER_QUEUE_BYTES) {
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "longshot/worker parent.post(): the messages waiting for the mod would "
                        "pass %zu bytes", MODWORKER_QUEUE_BYTES);
    } else if (!modrt_heap_charge(&w->mod->heap, len + sizeof *msg)) {
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "parent.post(): the message does not fit in the mod's heap");
    } else {
        msg->heap = &w->mod->heap;
        *w->out_tail = msg;
        w->out_tail = &msg->next;
        w->nout++;
        w->out_bytes += len;
        msg = NULL;
    }
    ReleaseSRWLockExclusive(&lock);
    msgs_free(msg);
    return r;
}

static JSValue n_limits(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    JSValue o = JS_NewObject(cx);
    if (JS_IsException(o)) return o;
    JS_DefinePropertyValueStr(cx, o, "workers", JS_NewInt32(cx, MODWORKER_MAX), JS_PROP_ENUMERABLE);
    JS_DefinePropertyValueStr(cx, o, "messageBytes", JS_NewInt64(cx, (int64_t)MODWORKER_MESSAGE_BYTES), JS_PROP_ENUMERABLE);
    JS_DefinePropertyValueStr(cx, o, "queue", JS_NewInt32(cx, MODWORKER_QUEUE), JS_PROP_ENUMERABLE);
    JS_DefinePropertyValueStr(cx, o, "callMs", JS_NewInt64(cx, MODWORKER_CALL_NS / 1000000), JS_PROP_ENUMERABLE);
    return o;
}

int modworker_define(ModRt *m, JSValueConst native) {
    JSContext *cx = m->cx;
    return JS_DefinePropertyValueStr(cx, native, "workerStart", JS_NewCFunction(cx, n_start, "workerStart", 1),
                                     JS_PROP_ENUMERABLE) >= 0 &&
           JS_DefinePropertyValueStr(cx, native, "workerPost", JS_NewCFunction(cx, n_post, "workerPost", 2),
                                     JS_PROP_ENUMERABLE) >= 0 &&
           JS_DefinePropertyValueStr(cx, native, "workerStop", JS_NewCFunction(cx, n_stop, "workerStop", 1),
                                     JS_PROP_ENUMERABLE) >= 0 &&
           JS_DefinePropertyValueStr(cx, native, "parentPost", JS_NewCFunction(cx, n_parent_post, "parentPost", 1),
                                     JS_PROP_ENUMERABLE) >= 0 &&
           JS_DefinePropertyValueStr(cx, native, "workerLimits", JS_NewCFunction(cx, n_limits, "workerLimits", 0),
                                     JS_PROP_ENUMERABLE) >= 0;
}

/* ---- the main thread's side ---- */

void modworker_frame(void) {
    if (!workers) return;
    AcquireSRWLockExclusive(&lock);
    for (Worker **pp = &workers; *pp;) {
        Worker *w = *pp;
        if (w->abandoned) {   /* (its mod is gone: its pool thread ends it) */
            pp = &w->next;
            continue;
        }
        /* what it posted and what went wrong, taken now and delivered outside the lock */
        Msg *out = w->out;
        w->out = NULL, w->out_tail = &w->out, w->nout = 0, w->out_bytes = 0;
        Note *notes = w->notes;
        w->notes = NULL, w->notes_tail = &w->notes;
        const int done = (w->done || w->stop) && !w->busy;
        if (done) {
            *pp = w->next;
            stop_and_wait(w);   /* (not busy: gives its runtime back at once) */
        } else {
            pp = &w->next;
        }
        ModRt *m = w->mod;
        const int id = w->id, tell = done && !w->told_done;
        ReleaseSRWLockExclusive(&lock);
        for (Msg *msg = out; msg && !m->stopped && !w->told_done; msg = msg->next) {
            JSValue args[2] = {JS_NewInt32(m->cx, id), modrt_json_parse(m, msg->json, msg->len)};
            if (JS_IsException(args[1])) {
                JS_FreeValue(m->cx, JS_GetException(m->cx));
                continue;
            }
            modtogether_deliver(m, "worker-message", 2, args);
        }
        msgs_free(out);
        for (Note *n = notes; n;) {
            Note *next = n->next;
            if (!m->stopped && !w->told_done) {
                JSValue args[3] = {JS_NewInt32(m->cx, id), JS_NewString(m->cx, n->text), JS_NewBool(m->cx, n->stopped)};
                modtogether_deliver(m, "worker-error", 3, args);
            }
            free(n->text);
            free(n);
            n = next;
        }
        if (tell && !m->stopped) {
            JSValue arg = JS_NewInt32(m->cx, id);
            modtogether_deliver(m, "worker-exit", 1, &arg);
        }
        if (done) worker_free(w);
        AcquireSRWLockExclusive(&lock);
    }
    ReleaseSRWLockExclusive(&lock);
}

int modworker_idle(void) {
    AcquireSRWLockExclusive(&lock);
    int idle_now = 1;
    for (Worker *w = workers; w && idle_now; w = w->next)
        idle_now = w->busy ? 0 : w->done || w->stop || (w->started && !w->nin);
    ReleaseSRWLockExclusive(&lock);
    return idle_now;
}

void modworker_gone(ModRt *m) {
    if (!workers) return;
    AcquireSRWLockExclusive(&lock);
    for (Worker **pp = &workers; *pp;) {
        Worker *w = *pp;
        if (w->mod != m || w->abandoned) {
            pp = &w->next;
            continue;
        }
        if (w->busy) {   /* (in a turn: cancelled and left to its thread, never waited for here, audit N2) */
            w->stop = 1, w->abandoned = 1;
            m->workers_left++;
            if (w->rt) __atomic_store_n(&w->rt->cancel, 1, __ATOMIC_RELAXED), longshot_qjs_poll_soon(w->rt->cx);
            msgs_free(w->in), msgs_free(w->out);   /* (charged to m's heap: given back now) */
            w->in = w->out = NULL, w->in_tail = &w->in, w->out_tail = &w->out, w->nin = w->nout = 0;
            w->in_bytes = w->out_bytes = 0;
            hos_log_at(MODRT_LOG_INFO, "script runtime: %s is left to end its turn on its own thread", w->label);
            pp = &w->next;
            continue;
        }
        *pp = w->next;
        stop_and_wait(w);
        worker_free(w);
    }
    ReleaseSRWLockExclusive(&lock);
}

int modworker_hold(ModRt *m) {
    AcquireSRWLockExclusive(&lock);
    const int hold = m->workers_left > 0;
    if (hold) m->free_later = 1;
    ReleaseSRWLockExclusive(&lock);
    return hold;
}
