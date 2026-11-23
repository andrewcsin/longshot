/* One QuickJS-ng runtime per script mod (Modding API spec 7.3), with the budgets and faults of 7.5: what the limits are, and
   how QuickJS-ng holds each, is host/modapi/modrt_internal.h. Every runtime lives on the game's main thread and is entered
   only at the acquire phase, one callback at a time (spec 7.4); JS_UpdateStackTop anchors its stack check at each entry,
   so the thread it was made on does not matter. */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE   /* (RUSAGE_THREAD: the thread's own major page faults) */
#endif
#include "modrt_internal.h"
#include "together.h"
#include "ui.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#if defined(__x86_64__) || defined(_M_X64)
#include <intrin.h>
#define MODRT_TSC 1
#endif
#else
#include <sys/resource.h>
#include <time.h>
#endif

ModRt **modrt_running;
int modrt_nrunning;
int64_t modrt_frame_no;
static int cap_running;

/* ---- the heap: every allocation of the runtime, charged to the mod's one counter ---- */

typedef struct {
    size_t size;
    size_t pad;   /* (16 bytes: what malloc aligns to stays aligned) */
} Head;

/* What one allocation costs the counter beyond its size: our header and an estimate of the C library's own (so many small
   allocations cannot hold far more than the limit) */
#define HEAD_COST (sizeof(Head) + 16)

static int charge(ModRtHeap *h, size_t n) {
    ModRtHeap *c = h->shared ? h->shared : h;   /* (a worker's allocations count against its mod's limit) */
    if (n > (size_t)-1 / 2) return 0;
    const size_t now = __atomic_add_fetch(&c->used, n, __ATOMIC_RELAXED);
    if (now >= n && now <= c->limit) return 1;
    __atomic_sub_fetch(&c->used, n, __ATOMIC_RELAXED);
    __atomic_store_n(&h->refused, 1, __ATOMIC_RELAXED);
    return 0;
}
static void uncharge(ModRtHeap *h, size_t n) { __atomic_sub_fetch(h->shared ? &h->shared->used : &h->used, n, __ATOMIC_RELAXED); }

/* (together.c, worker.c) what the host keeps for a mod outside its interpreter, charged to the same counter: 1, or 0 when
   the mod's heap has no room for it (the refusal is not marked: the caller throws LimitError itself) */
int modrt_heap_charge(ModRtHeap *h, size_t n) {
    ModRtHeap *c = h->shared ? h->shared : h;
    if (n > (size_t)-1 / 2) return 0;
    const size_t now = __atomic_add_fetch(&c->used, n, __ATOMIC_RELAXED);
    if (now >= n && now <= c->limit) return 1;
    __atomic_sub_fetch(&c->used, n, __ATOMIC_RELAXED);
    return 0;
}
void modrt_heap_uncharge(ModRtHeap *h, size_t n) { uncharge(h, n); }

static void *heap_malloc(void *opaque, size_t size) {
    ModRtHeap *h = (ModRtHeap *)opaque;
    if (size > (size_t)-1 - sizeof(Head) || !charge(h, size + HEAD_COST)) return NULL;
    Head *b = (Head *)malloc(sizeof(Head) + size);
    if (!b) {
        uncharge(h, size + HEAD_COST);
        return NULL;
    }
    b->size = size;
    return b + 1;
}
static void *heap_calloc(void *opaque, size_t count, size_t size) {
    ModRtHeap *h = (ModRtHeap *)opaque;
    if (size && count > ((size_t)-1 - sizeof(Head)) / size) return NULL;
    const size_t n = count * size;
    if (n > (size_t)-1 - sizeof(Head) || !charge(h, n + HEAD_COST)) return NULL;
    Head *b = (Head *)calloc(1, sizeof(Head) + n);
    if (!b) {
        uncharge(h, n + HEAD_COST);
        return NULL;
    }
    b->size = n;
    return b + 1;
}
static void heap_free(void *opaque, void *ptr) {
    if (!ptr) return;
    Head *b = (Head *)ptr - 1;
    uncharge((ModRtHeap *)opaque, b->size + HEAD_COST);
    free(b);
}
static void *heap_realloc(void *opaque, void *ptr, size_t size) {
    ModRtHeap *h = (ModRtHeap *)opaque;
    if (!ptr) return heap_malloc(opaque, size);
    if (!size) {
        heap_free(opaque, ptr);
        return NULL;
    }
    Head *b = (Head *)ptr - 1;
    const size_t old = b->size;
    if (size > (size_t)-1 - sizeof(Head) || (size > old && !charge(h, size - old))) return NULL;
    Head *n = (Head *)realloc(b, sizeof(Head) + size);
    if (!n) {
        if (size > old) uncharge(h, size - old);
        return NULL;
    }
    if (size < old) uncharge(h, old - size);
    n->size = size;
    return n + 1;
}
static size_t heap_usable(const void *ptr) { return ptr ? ((const Head *)ptr - 1)->size : 0; }

static const JSMallocFunctions heap_functions = {heap_calloc, heap_malloc, heap_free, heap_realloc, heap_usable};

/* ---- the clocks the budgets count (modrt_internal.h "time") ---- */

#ifdef _WIN32
#ifdef MODRT_TSC
/* QueryThreadCycleTime counts the time stamp counter's ticks while the thread runs. Their rate is the counter's (constant on
   every x86-64 CPU Windows 10 runs on), measured once against the wall clock: 2 ms of spinning, at the first call */
static uint64_t ns_per_tick_q32;   /* (__atomic) ns a tick, times 2^32; 0 until measured */
static char rate_lock;
static uint64_t tsc_rate(void) {
    uint64_t q = __atomic_load_n(&ns_per_tick_q32, __ATOMIC_ACQUIRE);
    if (q) return q;
    while (__atomic_test_and_set(&rate_lock, __ATOMIC_ACQUIRE)) {}
    q = __atomic_load_n(&ns_per_tick_q32, __ATOMIC_RELAXED);
    if (!q) {
        const int64_t w0 = hos_now_ns();
        const uint64_t t0 = __rdtsc();
        int64_t w = w0;
        while ((w = hos_now_ns()) - w0 < 2000000) {}
        const uint64_t t = __rdtsc();
        q = t > t0 ? (uint64_t)(((unsigned __int128)(uint64_t)(w - w0) << 32) / (t - t0)) : 0;
        if (!q) q = 1;   /* (a counter that did not move: never measured again, the wall clock below instead) */
        __atomic_store_n(&ns_per_tick_q32, q, __ATOMIC_RELEASE);
    }
    __atomic_clear(&rate_lock, __ATOMIC_RELEASE);
    return q;
}
#endif
int64_t modrt_cpu_ns(void) {
#ifdef MODRT_TSC
    ULONG64 cycles = 0;
    const uint64_t q = tsc_rate();
    if (q > 1 && QueryThreadCycleTime(GetCurrentThread(), &cycles)) return (int64_t)(((unsigned __int128)cycles * q) >> 32);
#endif
    return hos_now_ns();   /* (no cycle count to go by: the wall clock, as before) */
}
int64_t modrt_major_faults(void) { return -1; }
#else
int64_t modrt_cpu_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts)) return hos_now_ns();
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}
int64_t modrt_major_faults(void) {
#ifdef RUSAGE_THREAD
    struct rusage r;
    if (!getrusage(RUSAGE_THREAD, &r)) return (int64_t)r.ru_majflt;
#endif
    return -1;
}
#endif

/* (the watchdog's time for the deadline set now: its budget of CPU from now on the wall clock, which the CPU cannot pass
   sooner; 0 with none) */
static void watch_from(ModRt *m, int64_t now) {
    int64_t at = 0;
    if (m->deadline) {
        const int64_t left = m->deadline - modrt_cpu_ns();
        at = now + (left > 0 ? left : 0);
        if (!at) at = 1;
    }
    __atomic_store_n(&m->watch_at, at, __ATOMIC_RELAXED);
}

void modrt_deadline_in(ModRt *m, int64_t budget_ns, int64_t saved[2]) {
    if (saved) saved[0] = m->deadline, saved[1] = m->wall_deadline;
    m->stray_polls = 0;
    int64_t wall = budget_ns > INT64_MAX / MODRT_WALL_FACTOR ? INT64_MAX / 2 : budget_ns * MODRT_WALL_FACTOR;
    if (wall < MODRT_WALL_MIN_NS) wall = MODRT_WALL_MIN_NS;
    const int64_t now = hos_now_ns();
    m->deadline = modrt_cpu_ns() + budget_ns;
    m->wall_deadline = now + wall;
    watch_from(m, now);
}
void modrt_deadline_restore(ModRt *m, const int64_t saved[2]) {
    m->deadline = saved[0], m->wall_deadline = saved[1];
    watch_from(m, hos_now_ns());
}
/* (no call runs: no deadline, and nothing for the watchdog) */
static void deadline_off(ModRt *m) {
    m->deadline = 0;
    __atomic_store_n(&m->watch_at, 0, __ATOMIC_RELAXED);
}

/* 0 within the running call's deadline; 1 past its CPU budget, 2 past the wall clock's hard cap */
static int past_deadline(const ModRt *m) {
    if (!m->deadline) return 0;
    if (modrt_cpu_ns() > m->deadline) return 1;
    return hos_now_ns() > m->wall_deadline ? 2 : 0;
}

/* ---- where a mod's time went (ModRtCost) ---- */

void modrt_cost_host(ModRt *m, const char *name, int64_t ns) {
    ModRtCost *c = &m->cost;
    c->host_ns += ns, c->host_calls++;
    for (int i = 0; i < c->nnames; i++)
        if (c->names[i].name == name) {
            c->names[i].ns += ns, c->names[i].calls++;
            return;
        }
    if (c->nnames < MODRT_COST_NAMES) c->names[c->nnames].name = name, c->names[c->nnames].ns = ns, c->names[c->nnames++].calls = 1;
}

void modrt_cost_say(const ModRtCost *now, const ModRtCost *before, char *out, size_t cap) {
    static const ModRtCost zero;
    if (!before) before = &zero;
    const int64_t cpu = now->cpu_ns - before->cpu_ns, wall = now->wall_ns - before->wall_ns;
    const int64_t host = now->host_ns - before->host_ns, gc = now->gc_ns - before->gc_ns;
    const int calls = now->host_calls - before->host_calls, gcs = now->gcs - before->gcs;
    const int autos = now->auto_gcs - before->auto_gcs;
    /* the costliest call by name, over the span */
    const char *top = NULL;
    int64_t top_ns = 0;
    int top_calls = 0;
    for (int i = 0; i < now->nnames; i++) {
        int64_t ns = now->names[i].ns;
        int n = now->names[i].calls;
        for (int k = 0; k < before->nnames; k++)
            if (before->names[k].name == now->names[i].name) ns -= before->names[k].ns, n -= before->names[k].calls;
        if (n > 0 && (!top || ns > top_ns)) top = now->names[i].name, top_ns = ns, top_calls = n;
    }
    int64_t own = wall - host - gc;
    if (own < 0) own = 0;
    char tops[96] = "", gcs_s[64] = "", faults[64];
    if (top) snprintf(tops, sizeof tops, ", the most %s %.1f ms in %d", top, (double)top_ns / 1e6, top_calls);
    if (autos > 0) snprintf(gcs_s, sizeof gcs_s, " and %d of QuickJS-ng's own inside it, not timed", autos);
    if (now->major_faults < 0) snprintf(faults, sizeof faults, "major page faults not counted here");
    else snprintf(faults, sizeof faults, "%lld major page faults", (long long)(now->major_faults - before->major_faults));
    snprintf(out, cap, "%.1f ms of CPU, %.1f ms on the wall clock: the API's calls %.1f ms (%d%s), the garbage collector "
             "%.1f ms (%d run%s%s), its own JavaScript ~%.1f ms; %s", (double)cpu / 1e6, (double)wall / 1e6,
             (double)host / 1e6, calls, tops, (double)gc / 1e6, gcs, gcs == 1 ? "" : "s", gcs_s, (double)own / 1e6, faults);
}

void modrt_slow_keep(ModRtSlow *out, const ModRtCost *c, int64_t frame, int faulted) {
    memset(out, 0, sizeof *out);
    out->frame = frame, out->faulted = faulted;
    out->cpu_ns = c->cpu_ns, out->wall_ns = c->wall_ns, out->host_ns = c->host_ns, out->gc_ns = c->gc_ns;
    out->own_ns = c->wall_ns - c->host_ns - c->gc_ns;
    if (out->own_ns < 0) out->own_ns = 0;
    out->major_faults = c->major_faults;
    out->gcs = c->gcs, out->host_calls = c->host_calls;
    /* (the costliest MODRT_SLOW_CALLS by name, most first: an insertion into a short list) */
    for (int i = 0; i < c->nnames; i++) {
        int at = out->ncalls < MODRT_SLOW_CALLS ? out->ncalls : MODRT_SLOW_CALLS;
        while (at > 0 && out->calls[at - 1].ns < c->names[i].ns) at--;
        if (at >= MODRT_SLOW_CALLS) continue;
        const int last = out->ncalls < MODRT_SLOW_CALLS ? out->ncalls : MODRT_SLOW_CALLS - 1;
        memmove(&out->calls[at + 1], &out->calls[at], (size_t)(last - at) * sizeof out->calls[0]);
        out->calls[at].name = c->names[i].name, out->calls[at].ns = c->names[i].ns, out->calls[at].calls = c->names[i].calls;
        if (out->ncalls < MODRT_SLOW_CALLS) out->ncalls++;
    }
}

/* ---- the interrupt handler and the promise tracker ---- */

static int on_interrupt(JSContext *cx, void *opaque) {
    (void)cx;
    ModRt *m = (ModRt *)opaque;
    if (__atomic_load_n(&m->cancel, __ATOMIC_RELAXED)) {   /* (a worker stopped by its mod, from the main thread) */
        m->interrupted = 1;
        return 1;
    }
    if (!m->deadline) {   /* (a mod's code with no deadline set: a path that forgot one. Failed closed, by the work done: a few
                             polls are a getter's, MODRT_STRAY_POLLS (about 10^6 of its steps) a loop's) */
        if (++m->stray_polls <= MODRT_STRAY_POLLS) return 0;
        m->interrupted = 1;
        return 1;
    }
    const int past = past_deadline(m);
    if (past) {
        m->interrupted = past;
        return 1;
    }
    return 0;
}

static void on_rejection(JSContext *cx, JSValueConst promise, JSValueConst reason, bool handled, void *opaque) {
    ModRt *m = (ModRt *)opaque;
    if (handled) {   /* (a handler came after all: not a fault) */
        for (int i = 0; i < m->nrejected; i += 2)
            if (JS_IsStrictEqual(cx, m->rejected[i], promise)) {
                JS_FreeValue(cx, m->rejected[i]);
                JS_FreeValue(cx, m->rejected[i + 1]);
                memmove(&m->rejected[i], &m->rejected[i + 2], sizeof *m->rejected * (size_t)(m->nrejected - i - 2));
                m->nrejected -= 2;
                return;
            }
        return;
    }
    if (m->nrejected >= 2 * MODRT_REJECTIONS_KEPT) {   /* (counted, not kept: the list is libc memory the heap does not count) */
        m->rejected_more++;
        return;
    }
    if (m->nrejected + 2 > m->caprejected) {
        const int cap = m->caprejected ? m->caprejected * 2 : 8;
        JSValue *grown = (JSValue *)realloc(m->rejected, sizeof *grown * (size_t)cap);
        if (!grown) return;   /* (not tracked: at worst a rejection goes uncounted) */
        m->rejected = grown, m->caprejected = cap;
    }
    m->rejected[m->nrejected++] = JS_DupValue(cx, promise);
    m->rejected[m->nrejected++] = JS_DupValue(cx, reason);
}

static void drop_rejections(ModRt *m) {
    for (int i = 0; i < m->nrejected; i++) JS_FreeValue(m->cx, m->rejected[i]);
    m->nrejected = 0;
    m->rejected_more = 0;
}

/* import(): refused, always. A mod's modules are its static imports (spec 7.2), read before its entry runs; the fake
   game's realm refuses import() too. (A dynamic import would read and compile a file in a job, in native code that no
   budget interrupts) */
static void refuse_import(JSContext *cx, const char *base, const char *name, JSValue token, JSValueConst attributes,
                          void *opaque) {
    (void)attributes, (void)opaque;
    JS_ThrowTypeError(cx, "import(\"%s\") in %s: a mod's modules are its static imports; import() is not available",
                      name, base);
    JS_FinishDynamicImport(cx, token, JS_EXCEPTION, JS_GetException(cx));
}

/* ---- modules: the API's by name, and the mod's own files by relative path, as source (spec 7.2) ---- */

/* What a worker may import of the API (spec 7.4): no game, only the version and errors, the log and its messages */
static int worker_module(const char *name) {
    return !strcmp(name, "longshot") || !strcmp(name, "longshot/log") || !strcmp(name, "longshot/worker")
        || !strcmp(name, "longshot/files");   /* (the mod's own files, read at the call: files.c) */
}
/* What the content module may (spec 6.2): no game, no frames, the version and errors, the log and longshot/content */
static int content_module(const char *name) {
    return !strcmp(name, "longshot") || !strcmp(name, "longshot/log") || !strcmp(name, "longshot/content")
        || !strcmp(name, "longshot/settings")    /* (its get only: the schema's contexts refuse the rest) */
        || !strcmp(name, "longshot/files");      /* (the mod's own files, read at the call: files.c) */
}

static char *module_normalize(JSContext *cx, const char *base, const char *name, void *opaque) {
    ModRt *m = (ModRt *)opaque;
    /* the API's modules: exactly the specifiers of the tables (a reserved one refused, naming why). Their normalized
       names have no leading '/', so no file of the mod's can be one */
    if (m->tests && !strcmp(name, "longshot/testing")) {   /* (the test runner's own module: testing.c) */
        char *copy = (char *)js_malloc(cx, sizeof "longshot/testing");
        if (copy) memcpy(copy, "longshot/testing", sizeof "longshot/testing");
        return copy;
    }
    if (!strcmp(name, "longshot") || !strncmp(name, "longshot/", 9)) {
        if (m->api.where == LSAPI_CONTEXT_WORKER && !worker_module(name)) {
            JS_ThrowReferenceError(cx, "import \"%s\" in a worker: a worker has no game API; it imports \"longshot\", "
                                   "\"longshot/log\", \"longshot/worker\", \"longshot/files\" and its mod's own files (spec 7.4)", name);
            return NULL;
        }
        if (m->api.where == LSAPI_CONTEXT_CONTENT && !content_module(name)) {
            JS_ThrowReferenceError(cx, "import \"%s\" in the content module: it runs before the game, with no game API; it "
                                   "imports \"longshot\", \"longshot/log\", \"longshot/content\", \"longshot/settings\", \"longshot/files\" and its "
                                   "mod's own files "
                                   "(spec 6.2)", name);
            return NULL;
        }
        /* (longshot/content in a mod's entry too: its read, the game's data, content.read; its declarations are the
           content module's alone, ContextError elsewhere: the schema's contexts) */
        return modrt_api_normalize(cx, name);
    }
    /* a runtime helper a compiled TypeScript module imports (ts.c: `using`'s): its name, which has no leading '/' */
    size_t hl;
    if (!strncmp(name, "@oxc-project/runtime/", 21) && modrt_ts_helper(name, &hl)) {
        const size_t n = strlen(name);
        char *copy = (char *)js_malloc(cx, n + 1);
        if (copy) memcpy(copy, name, n + 1);
        return copy;
    }
    /* another mod's exports (spec 9.8): a dependency of this mod's manifest. "mod:<id>" has no leading '/' either */
    if (!strncmp(name, "mod:", 4) && m->api.where == LSAPI_CONTEXT_CONTENT) {
        JS_ThrowReferenceError(cx, "import \"%s\" in the content module: no other mod runs yet (spec 6.2)", name);
        return NULL;
    }
    if (!strncmp(name, "mod:", 4)) {
        if (!modtogether_import_ok(cx, m, name + 4)) return NULL;
        const size_t n = strlen(name);
        char *copy = (char *)js_malloc(cx, n + 1);
        if (copy) memcpy(copy, name, n + 1);
        return copy;
    }
    if (strncmp(name, "./", 2) && strncmp(name, "../", 3)) {
        JS_ThrowReferenceError(cx, "import \"%s\" in %s: a mod imports the API's modules (\"longshot/game\"), its own "
                               "files by relative path (\"./x.js\"), and nothing else (spec 7.2). Bundle npm packages "
                               "into the mod first", name, base);
        return NULL;
    }
    const size_t bl = strlen(base), nl = strlen(name);
    char *path = (char *)js_malloc(cx, bl + nl + 4);
    if (!path) return NULL;
    /* the base's folder ("/" at least: module names start with one), then the name's parts on it */
    size_t n = bl;
    while (n && base[n - 1] != '/') n--;
    memcpy(path, base, n);
    if (!n) path[n++] = '/';
    path[n] = 0;
    for (const char *p = name; *p;) {
        const char *e = strchr(p, '/');
        const size_t k = e ? (size_t)(e - p) : strlen(p);
        if (k == 2 && !memcmp(p, "..", 2)) {
            if (n <= 1) {
                js_free(cx, path);
                JS_ThrowReferenceError(cx, "import \"%s\" in %s: outside the mod's folder", name, base);
                return NULL;
            }
            n--;   /* (past the folder's own '/', back to the one before it) */
            while (n && path[n - 1] != '/') n--;
        } else if (k && !(k == 1 && *p == '.')) {
            memcpy(path + n, p, k);
            n += k;
            if (e) path[n++] = '/';
        }
        p += k + (e ? 1 : 0);
    }
    path[n] = 0;
    if (n <= 1 || path[n - 1] == '/') {
        js_free(cx, path);
        JS_ThrowReferenceError(cx, "import \"%s\" in %s: names a folder, not a file", name, base);
        return NULL;
    }
    /* (spec 7.2) a TypeScript source imports a module by its JavaScript name, as tsc's resolution wants it: "./format.js" is
       ./format.js when the mod has that file, else ./format.ts, else ./format.tsx (".mjs": ./format.mts). The longer name
       fits: path has room for the name and two more bytes */
    const int js = n > 3 && !strcmp(path + n - 3, ".js"), mjs = n > 4 && !strcmp(path + n - 4, ".mjs");
    if ((js || mjs) && m->root && !modrt_file_is(m->root, path + 1)) {
        char *stem = path + n - (js ? 3 : 4);
        strcpy(stem, js ? ".ts" : ".mts");
        if (!modrt_file_is(m->root, path + 1) && js) {
            strcpy(stem, ".tsx");
            if (!modrt_file_is(m->root, path + 1)) strcpy(stem, ".js");   /* (none: the read says the .js is not there) */
        } else if (!modrt_file_is(m->root, path + 1))
            strcpy(stem, ".mjs");
    }
    return path;
}

/* A module of the mod's folder, compiled from its source (its imports read and compiled with it): the module's value, or
   JS_EXCEPTION. Never bytecode: the text must be UTF-8 and is parsed as JavaScript */
static JSValue compile_module(JSContext *cx, ModRt *m, const char *name) {
    char why[512] = "";
    size_t len = 0;
    const size_t nl = strlen(name);
    const int ts = modrt_ts_is(name);
    if (!ts && (nl < 4 || (strcmp(name + nl - 3, ".js") && (nl < 5 || strcmp(name + nl - 4, ".mjs")))))
        return JS_ThrowReferenceError(cx, "import \"%s\": a module is a .js, .mjs, .ts, .tsx or .mts file (or a .json "
                                   "one, imported with { type: \"json\" })", name + 1);
    /* (a test runner's entry is made by testing.c, never read: no file of the mod's can stand in for it) */
    char *src = NULL;
    if (m->tests_entry && !strcmp(name, "/longshot-tests-entry.js")) {
        len = strlen(m->tests_entry);
        if ((src = (char *)malloc(len + 1))) memcpy(src, m->tests_entry, len + 1);
    } else if (m->eval_src && !strcmp(name, m->eval_name)) {   /* (the control bridge's mod_eval: modrt_eval_start) */
        len = strlen(m->eval_src);
        if ((src = (char *)malloc(len + 1))) memcpy(src, m->eval_src, len + 1);
    } else {
        src = modrt_read_file(m->root, name + 1, MODRT_MODULE_MAX, &len, why, sizeof why);
    }
    if (!src) return JS_ThrowReferenceError(cx, "%s: %s", name + 1, why[0] ? why : "out of memory");
    if (!modrt_utf8(src, len) || memchr(src, 0, len)) {
        free(src);
        return JS_ThrowSyntaxError(cx, "%s: not UTF-8 text (a module is JavaScript or TypeScript source; compiled bytecode "
                                   "is never loaded)", name + 1);
    }
    if (ts) {   /* (spec 7.2: the game compiles a mod's TypeScript itself, ts.c; the time it takes counts in no budget) */
        size_t cl = 0, ml = 0;
        char *map = NULL;
        int64_t took = 0;
        const int64_t w0 = hos_now_ns();
        /* (a system mod's, its worker's or its content module's: compiled from its hashed files, never the cache) */
        const int trusted = m->system || (m->parent && m->parent->system) || (m->id && !strncmp(m->id, "system/", 7));
        char *code = modrt_ts_compile(name + 1, src, len, trusted, &cl, &map, &ml, &took, why, sizeof why);
        free(src);
        if (!code) return JS_ThrowSyntaxError(cx, "%s", why);
        if (took > 0) {
            m->ts_ns += took;
            if (m->deadline) {
                const int64_t waited = hos_now_ns() - w0;
                m->deadline += took, m->wall_deadline += waited;
                __atomic_add_fetch(&m->watch_at, waited, __ATOMIC_RELAXED);
            }
        }
        if (map && ml) modrt_srcmap_put(m, name + 1, map, ml);
        free(map);
        JSValue v = JS_Eval(cx, code, cl, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
        free(code);
        return v;
    }
    JSValue v = JS_Eval(cx, src, len, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    free(src);
    return v;
}

/* ---- JSON modules: `import t from "./t.json" with { type: "json" }`, its default export the file's value ---- */

static int json_module_init(JSContext *cx, JSModuleDef *def) {
    return JS_SetModuleExport(cx, def, "default", JS_GetModulePrivateValue(cx, def));
}

/* The JSON file of the mod's (name: "/<path>"), by longshot/files' rules (files.c: never through a link, no '.' name, at
   most MODRT_FILES_MAX, RFC 8259): a module whose default export is its value, parsed now (a fresh value, as JSON.parse
   makes it; each importer of the module gets the same one). NULL with the exception thrown */
static JSModuleDef *json_module(JSContext *cx, ModRt *m, const char *name) {
    char rel[512], why[400];
    size_t len = 0, at = 0, n = 0;
    int status = LSAPI_E_HOST;
    if (!modrt_files_path(name + 1, strlen(name + 1), 0, rel, sizeof rel, why, sizeof why)) {
        JS_ThrowReferenceError(cx, "import \"%s\": %s", name + 1, why);
        return NULL;
    }
    char *text = m->root ? modrt_files_load(m->root, rel, MODRT_FILES_MAX, &len, &status, why, sizeof why) : NULL;
    if (!text) {
        JS_ThrowReferenceError(cx, "import \"%s\": %s", name + 1, m->root ? why : "the mod has no folder");
        return NULL;
    }
    if (!modrt_utf8(text, len) || !modrt_files_json(text, len, &at, &n, why, sizeof why)) {
        if (!modrt_utf8(text, len)) snprintf(why, sizeof why, "not UTF-8 text");
        free(text);
        JS_ThrowSyntaxError(cx, "%s: %s", name + 1, why);
        return NULL;
    }
    text[at + n] = 0;   /* (JS_ParseJSON reads up to a NUL: only white space followed) */
    JSValue v = JS_ParseJSON(cx, text + at, n, name + 1);
    free(text);
    if (JS_IsException(v)) return NULL;
    JSModuleDef *def = JS_NewCModule(cx, name, json_module_init);
    if (!def || JS_AddModuleExport(cx, def, "default") < 0) {
        JS_FreeValue(cx, v);
        return NULL;
    }
    JS_SetModulePrivateValue(cx, def, v);
    return def;
}

/* An import's `with { type: "..." }`: 1 with *json set (type "json"), or 0 with a SyntaxError thrown for any other
   attribute (spec 7.2: JSON is the one kind of module besides JavaScript and TypeScript) */
static int import_type(JSContext *cx, const char *name, JSValueConst attributes, int *json) {
    *json = 0;
    if (!JS_IsObject(attributes)) return 1;
    JSPropertyEnum *props = NULL;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(cx, &props, &count, attributes, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) return 0;
    int ok = 1;
    for (uint32_t i = 0; ok && i < count; i++) {
        const char *key = JS_AtomToCString(cx, props[i].atom);
        JSValue val = key && !strcmp(key, "type") ? JS_GetProperty(cx, attributes, props[i].atom) : JS_UNDEFINED;
        const char *type = JS_IsString(val) ? JS_ToCString(cx, val) : NULL;
        if (type && !strcmp(type, "json")) *json = 1;
        else {
            JS_ThrowSyntaxError(cx, "import \"%s\" with { %s%s%s%s }: the game's imports take only { type: \"json\" }",
                                name[0] == '/' ? name + 1 : name, key ? key : "?", type ? ": \"" : "", type ? type : "",
                                type ? "\"" : "");
            ok = 0;
        }
        JS_FreeCString(cx, type);
        JS_FreeValue(cx, val);
        JS_FreeCString(cx, key);
    }
    JS_FreePropertyEnum(cx, props, count);
    return ok;
}

static JSModuleDef *module_load_js(JSContext *cx, const char *name, void *opaque);

static JSModuleDef *module_load(JSContext *cx, const char *name, void *opaque, JSValueConst attributes) {
    int json = 0;
    if (!import_type(cx, name, attributes, &json)) return NULL;
    const size_t nl = strlen(name);
    const int dot_json = name[0] == '/' && nl > 5 && !strcmp(name + nl - 5, ".json");
    if (json && !dot_json) {
        JS_ThrowSyntaxError(cx, "import \"%s\" with { type: \"json\" }: a JSON module is a .json file of the mod's",
                            name[0] == '/' ? name + 1 : name);
        return NULL;
    }
    if (dot_json && !json) {
        JS_ThrowSyntaxError(cx, "import \"%s\": a JSON file is imported with { type: \"json\" } (import t from "
                            "\"./%s\" with { type: \"json\" })", name + 1, strrchr(name, '/') + 1);
        return NULL;
    }
    if (json) return json_module(cx, (ModRt *)opaque, name);
    return module_load_js(cx, name, opaque);
}

static JSModuleDef *module_load_js(JSContext *cx, const char *name, void *opaque) {
    if (!strncmp(name, "mod:", 4)) return modtogether_module(cx, (ModRt *)opaque, name);   /* (another mod's exports) */
    if (!strcmp(name, "longshot/testing")) return modrt_tests_module(cx, (ModRt *)opaque);   /* (a runner's: testing.c) */
    size_t hl;
    const char *helper = name[0] == '@' ? modrt_ts_helper(name, &hl) : NULL;
    if (helper) {   /* (a runtime helper, ts.c: plain JavaScript of oxc's) */
        JSValue h = JS_Eval(cx, helper, hl, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
        if (JS_IsException(h)) return NULL;
        JSModuleDef *def = (JSModuleDef *)JS_VALUE_GET_PTR(h);
        JS_FreeValue(cx, h);
        return def;
    }
    if (name[0] != '/') return modrt_api_module(cx, (ModRt *)opaque, name);   /* (the normalizer's API module) */
    JSValue v = compile_module(cx, (ModRt *)opaque, name);
    if (JS_IsException(v)) return NULL;
    JSModuleDef *def = (JSModuleDef *)JS_VALUE_GET_PTR(v);
    JS_FreeValue(cx, v);   /* (the context keeps the module) */
    return def;
}

/* ---- a runtime ---- */

static int say(char *why, size_t cap, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(why, cap, fmt, a);
    va_end(a);
    return 0;
}

static ModRt *create(const char *id, const char *root, lsapi_perm_bits granted, size_t heap_limit, ModRt *parent, int content,
                     char *why, size_t why_cap) {
    if (why_cap) why[0] = 0;
    ModRt *m = (ModRt *)calloc(1, sizeof *m);
    if (!m || !(m->id = strdup(id)) || !(m->root = strdup(root))) {
        if (m) free(m->id), free(m->root);
        free(m);
        say(why, why_cap, "out of memory");
        return NULL;
    }
    m->api.mod = m;
    m->api.where = parent ? LSAPI_CONTEXT_WORKER : content ? LSAPI_CONTEXT_CONTENT : LSAPI_CONTEXT_MOD;
    m->granted = parent ? 0 : granted;
    m->parent = parent;
    m->heap.limit = heap_limit ? heap_limit : MODRT_HEAP_LIMIT;
    if (parent) m->heap.shared = &parent->heap, m->heap.limit = parent->heap.limit;
    m->exports_ns = JS_UNDEFINED;
    m->js_together = JS_UNDEFINED;
    m->js_behaviour = JS_UNDEFINED;
    m->deliver = JS_UNDEFINED;
    m->display = JS_UNDEFINED;
    m->make_error = JS_UNDEFINED;
    for (int i = 0; i < LSAPI_NS_COUNT; i++) m->ns[i] = JS_UNDEFINED;
    for (int i = 0; i < LSAPI_FN_COUNT; i++) m->cache[i].value = JS_UNDEFINED;
    for (int i = 0; i < MODRT_KEYED; i++) m->keyed[i].value = JS_UNDEFINED, m->keyed[i].key = 0;
    for (int i = 0; i <= LSAPI_HANDLE_COUNT; i++) m->handle_proto[i] = JS_UNDEFINED;
    m->js_modules = JS_UNDEFINED;
    m->call_promise = JS_UNDEFINED;
    m->eval_promise = JS_UNDEFINED;
    m->inspect_value = JS_UNDEFINED;
    m->rt = JS_NewRuntime2(&heap_functions, &m->heap);
    if (!m->rt) {
        say(why, why_cap, "its runtime could not be made (out of memory)");
        modrt_destroy(m);
        return NULL;
    }
    JS_SetRuntimeOpaque(m->rt, m);
    JS_SetMaxStackSize(m->rt, MODRT_STACK);
    JS_UpdateStackTop(m->rt);
    JS_SetInterruptHandler(m->rt, on_interrupt, m);
    JS_SetHostPromiseRejectionTracker(m->rt, on_rejection, m);
    JS_SetModuleLoaderFunc2(m->rt, module_normalize, module_load, NULL, m);   /* (with its import attributes: JSON) */
    JS_SetDynamicImportFunc(m->rt, refuse_import, m);
    JS_SetCanBlock(m->rt, false);
    /* The intrinsics of JS_NewContext but `performance`, atob/btoa and DOMException: the language and nothing of a host.
       Eval stays as an intrinsic, since modules are compiled through it; the prelude takes eval and the Function
       constructors away from the script */
    m->cx = JS_NewContextRaw(m->rt);
    if (!m->cx || JS_AddIntrinsicBaseObjects(m->cx) || JS_AddIntrinsicDate(m->cx) || JS_AddIntrinsicEval(m->cx) ||
        JS_AddIntrinsicRegExp(m->cx) || JS_AddIntrinsicJSON(m->cx) || JS_AddIntrinsicProxy(m->cx) ||
        JS_AddIntrinsicMapSet(m->cx) || JS_AddIntrinsicTypedArrays(m->cx) || JS_AddIntrinsicPromise(m->cx) ||
        JS_AddIntrinsicWeakRef(m->cx)) {
        say(why, why_cap, "its context could not be made (out of memory)");
        modrt_destroy(m);
        return NULL;
    }
    JS_SetContextOpaque(m->cx, m);
    modrt_watch(m, 1);   /* (its calls looked at from the watchdog's thread, until modrt_destroy) */
    modrt_deadline_in(m, MODRT_ENTRY_NS, NULL);   /* (the prelude runs under the entry's budget too) */
    const int ok = modrt_bind(m) && modrt_prelude(m, why, why_cap);
    deadline_off(m);
    if (!ok) {
        if (!why[0]) say(why, why_cap, "the API could not be set up in its context");
        modrt_destroy(m);
        return NULL;
    }
    return m;
}

ModRt *modrt_create(const char *id, const char *root, lsapi_perm_bits granted, size_t heap_limit, char *why, size_t why_cap) {
    return create(id, root, granted, heap_limit, NULL, 0, why, why_cap);
}

ModRt *modrt_create_worker(ModRt *parent, const char *id, char *why, size_t why_cap) {
    return create(id, parent->root, 0, 0, parent, 0, why, why_cap);
}

ModRt *modrt_create_content(const char *id, const char *root, lsapi_perm_bits granted, char *why, size_t why_cap) {
    return create(id, root, granted, 0, NULL, 1, why, why_cap);
}

/* The jobs queued (promise reactions, module evaluation), until none is left or the call is out of time. 0 with what when
   one threw */
static int run_jobs(ModRt *m, char *what, size_t cap) {
    for (;;) {
        /* (a job can be native work the interrupt never sees: the deadline is looked at between jobs too. What is left
           stays queued for the mod's next callback) */
        int past = 0;
        if (m->deadline && JS_IsJobPending(m->rt) && (past = past_deadline(m))) {
            if (past == 2) snprintf(what, cap, "it ran past its hard cap on the wall clock with promise jobs still queued");
            else snprintf(what, cap, "it ran out of its %.0f ms of CPU time with promise jobs still queued",
                          (double)m->budget_ns / 1e6);
            return 0;
        }
        JSContext *jc = NULL;
        const int r = JS_ExecutePendingJob(m->rt, &jc);
        if (r > 0) continue;
        if (!r) return 1;
        JSValue exc = JS_GetException(jc ? jc : m->cx);
        modrt_describe(m, exc, what, cap);
        JS_FreeValue(m->cx, exc);
        return 0;
    }
}

int modrt_run_entry(ModRt *m, const char *entry, char *why, size_t why_cap) {
    JS_UpdateStackTop(m->rt);
    const int64_t t0 = modrt_cpu_ns(), w0 = hos_now_ns(), ts0 = m->ts_ns;
    modrt_deadline_in(m, MODRT_ENTRY_NS, NULL);
    m->budget_ns = MODRT_ENTRY_NS;
    m->interrupted = 0;
    m->depth++;
    /* "/<entry>": the entry's module name, every import resolved against it inside the mod's folder */
    char name[1024];
    int ok = 1;
    if (snprintf(name, sizeof name, "/%s", entry) >= (int)sizeof name) ok = say(why, why_cap, "the entry's path is too long");
    JSValue promise = JS_UNDEFINED;
    JSModuleDef *def = NULL;
    if (ok) {
        JSValue mod = compile_module(m->cx, m, name);
        if (!JS_IsException(mod)) def = (JSModuleDef *)JS_VALUE_GET_PTR(mod);
        promise = JS_IsException(mod) ? JS_EXCEPTION : JS_EvalFunction(m->cx, mod);
        if (JS_IsException(promise)) {
            JSValue exc = JS_GetException(m->cx);
            modrt_describe(m, exc, why, why_cap);
            JS_FreeValue(m->cx, exc);
            promise = JS_UNDEFINED;
            ok = 0;
        }
    }
    if (ok) ok = run_jobs(m, why, why_cap);
    if (ok && JS_IsPromise(promise) && JS_PromiseState(m->cx, promise) == JS_PROMISE_REJECTED) {
        JSValue r = JS_PromiseResult(m->cx, promise);
        modrt_describe(m, r, why, why_cap);
        JS_FreeValue(m->cx, r);
        ok = 0;
    }
    JS_FreeValue(m->cx, promise);
    /* its namespace: what another mod calls (its exports, spec 9.8), read by name at each call */
    if (ok && def) {
        JS_FreeValue(m->cx, m->exports_ns);
        m->exports_ns = JS_GetModuleNamespace(m->cx, def);
        if (JS_IsException(m->exports_ns)) {
            JS_FreeValue(m->cx, JS_GetException(m->cx));
            m->exports_ns = JS_UNDEFINED;
        }
    }
    m->depth--;
    const int64_t took = modrt_cpu_ns() - t0 - (m->ts_ns - ts0), wall = hos_now_ns() - w0;   /* (compiling aside) */
    deadline_off(m);
    if (ok && took > MODRT_ENTRY_NS) ok = say(why, why_cap, "its entry module ran %.0f ms of CPU (%.0f ms on the wall clock), "
                                             "over the %lld ms it may", (double)took / 1e6, (double)wall / 1e6,
                                             MODRT_ENTRY_NS / 1000000);
    if (ok && m->rejected_more && !m->nrejected) ok = say(why, why_cap, "%d promises were rejected and nothing handled them",
                                                          m->rejected_more);
    if (ok && m->nrejected) {
        char r[200];
        modrt_describe(m, m->rejected[1], r, sizeof r);
        ok = say(why, why_cap, "a promise was rejected and nothing handled it: %s", r);
    }
    drop_rejections(m);
    if (__atomic_exchange_n(&m->heap.refused, 0, __ATOMIC_RELAXED) && !ok)
        say(why, why_cap, "out of memory: its heap is at the %zu MB a mod may use", m->heap.limit >> 20);
    return ok;
}

void modrt_free_values(ModRt *m) {
    if (!m->cx) return;
    JS_FreeValue(m->cx, m->exports_ns);   /* (together.c's: what dependents call, its modules, its deliver function) */
    JS_FreeValue(m->cx, m->js_together);
    JS_FreeValue(m->cx, m->deliver);
    m->exports_ns = m->js_together = m->deliver = JS_UNDEFINED;
    for (int i = 0; i < m->nsubs; i++) modrt_sub_clear(m, &m->subs[i]);
    m->nsubs = 0, m->livesubs = 0;
    drop_rejections(m);
    JS_FreeValue(m->cx, m->display);
    JS_FreeValue(m->cx, m->make_error);
    m->display = m->make_error = JS_UNDEFINED;
    for (int i = 0; i < LSAPI_NS_COUNT; i++) JS_FreeValue(m->cx, m->ns[i]), m->ns[i] = JS_UNDEFINED;
    for (int i = 0; i <= LSAPI_HANDLE_COUNT; i++)
        JS_FreeValue(m->cx, m->handle_proto[i]), m->handle_proto[i] = JS_UNDEFINED;
    JS_FreeValue(m->cx, m->js_modules);
    JS_FreeValue(m->cx, m->js_behaviour);
    m->js_modules = m->js_behaviour = JS_UNDEFINED;
    for (int i = 0; i < LSAPI_FN_COUNT; i++) JS_FreeValue(m->cx, m->cache[i].value), m->cache[i].value = JS_UNDEFINED;
    for (int i = 0; i < MODRT_KEYED; i++) JS_FreeValue(m->cx, m->keyed[i].value), m->keyed[i].value = JS_UNDEFINED;
    /* (a Promise never settled stays pending: nothing of the mod's runs after its stop) */
    for (int i = 0; i < m->npromises; i++)
        JS_FreeValue(m->cx, m->promises[i].resolve), JS_FreeValue(m->cx, m->promises[i].reject),
            JS_FreeValue(m->cx, m->promises[i].parts), modrt_promise_gone(m->promises[i].id);   /* (a reader lets its go) */
    m->npromises = 0;
    JS_FreeValue(m->cx, m->call_promise);
    m->call_promise = JS_UNDEFINED;
    JS_FreeValue(m->cx, m->eval_promise);   /* (the control bridge's last eval: modrt_eval_start) */
    m->eval_promise = JS_UNDEFINED, m->eval_def = NULL;
    JS_FreeValue(m->cx, m->inspect_value);   /* (its last inspect() snapshot: inspect.c) */
    m->inspect_value = JS_UNDEFINED;
    for (int i = 0; i < m->nkept; i++) JS_FreeValue(m->cx, m->kept[i].value), free(m->kept[i].key);
    m->nkept = 0;
    if (m->atom_dispose != JS_ATOM_NULL) JS_FreeAtom(m->cx, m->atom_dispose);
    m->atom_dispose = JS_ATOM_NULL;
}

void modrt_destroy(ModRt *m) {
    if (!m) return;
    if (!m->parent) {   /* (a worker holds none of these; and it may be destroyed on a pool thread) */
        modui_mod_gone(m);     /* (its UI first: the function it registered for its events is the context's) */
        modrt_perms_gone(m);   /* (its prompts: a request's answer finds no mod) */
        modrt_input_gone(m);   /* (its actions, filters' claims and pointer capture: input.c) */
        modrt_equipment_gone(m);
        modrt_camera_gone(m);  /* (its camera override and pause: the game's view back at once; camera.c) */
        modrt_gfx_gone(m);     /* (its screen effects: off the renderer's list from the next frame; gfx.c) */
        modrt_world_gone(m);   /* (its world shapes: out of the next frame's list; gfx_world.c) */
        modrt_claims_gone(m);
        modrt_rules_mod_gone(m);   /* (its data rules: out of the game's table at the next frame, rules.c) */
        modrt_actor_writes_mod_gone(m);   /* (its writes to actors not handed over yet: actors.c) */
        modrt_spawn_mod_gone(m);   /* (what it spawned or asked for: removed from the game at Link's next update, spawn.c) */
        modrt_attach_mod_gone(m);    /* (its attachments: undone at each child's next update, attach.c) */
        modrt_answers_mod_gone(m);   /* (its answer hooks: the game's own answers from the next frame) */
        modrt_memory_gone(m);      /* (its memory writes not made yet: memory.c) */
        modrt_hooks_gone(m);       /* (its sites' listeners and values: hooks.c) */
        modrt_audio_gone(m);   /* (its voices stop at once, its sounds' memory is given back: audio.c) */
    }
    modtogether_gone(m);   /* (its listens, entries, calls, workers and sockets: they hold the context's values) */
    if (m->cx) {
        modrt_watch(m, 0);   /* (before the context goes: the watchdog pokes it) */
        modrt_free_values(m);
        JS_FreeContext(m->cx);
    }
    if (m->rt) {
        JS_RunGC(m->rt);
        JS_FreeRuntime(m->rt);
    }
    free(m->subs);
    free(m->rejected);
    free(m->promises);
    free(m->timers);
    free(m->kept);
    free(m->callback_json);
    modrt_srcmap_free(m);
    for (int i = 0; i < m->norigins; i++) free(m->origins[i]);
    free(m->origins);
    m->origins = NULL, m->norigins = 0;
    free(m->tests_entry);
    free(m->eval_src);
    if (!m->parent && modworker_hold(m)) return;   /* (workers still on their threads: the last frees the rest) */
    modrt_free_shell(m);
}

void modrt_free_shell(ModRt *m) {
    free(m->id);
    free(m->root);
    free(m);
}

/* ---- calls, faults and stops ---- */

void modrt_describe(ModRt *m, JSValueConst exc, char *out, size_t cap) {
    if (!cap) return;
    out[0] = 0;
    if (m->interrupted == 2) {
        snprintf(out, cap, "interrupted: it ran past the hard cap on the wall clock (%.0f ms of CPU it may; the wall "
                 "clock's cap is %d times that, at least %lld ms)", (double)m->budget_ns / 1e6, MODRT_WALL_FACTOR,
                 MODRT_WALL_MIN_NS / 1000000);
        return;
    }
    if (m->interrupted) {
        snprintf(out, cap, "interrupted: it ran past the %.0f ms of CPU it may", (double)m->budget_ns / 1e6);
        return;
    }
    if (__atomic_load_n(&m->heap.refused, __ATOMIC_RELAXED)) {
        snprintf(out, cap, "out of memory: its heap is at the %zu MB a mod may use", m->heap.limit >> 20);
        return;
    }
    /* Reading the exception can run the mod's code (getters, toString): under a short deadline of its own */
    int64_t saved[2];
    modrt_deadline_in(m, 1000000, saved);
    if (JS_IsError(exc)) {
        JSValue name = JS_GetPropertyStr(m->cx, exc, "name"), msg = JS_GetPropertyStr(m->cx, exc, "message"),
                stack = JS_GetPropertyStr(m->cx, exc, "stack");
        const char *n = JS_IsString(name) ? JS_ToCString(m->cx, name) : NULL;
        const char *s = JS_IsString(msg) ? JS_ToCString(m->cx, msg) : NULL;
        const char *st = JS_IsString(stack) ? JS_ToCString(m->cx, stack) : NULL;
        /* the stack's first frame: "    at f (/main.js:3:9)", named by the module's source map when it has one
           ("at f (src/main.ts:2:5 (main.js:3:9))": sourcemap.c) */
        const char *at = st ? strstr(st, "at ") : NULL;
        size_t at_len = at ? strcspn(at, "\n") : 0;
        char mapped[480];
        const size_t ml = at ? modrt_srcmap_text(m, at, at_len, mapped, sizeof mapped) : 0;
        if (ml) at = mapped, at_len = ml;
        snprintf(out, cap, "%s: %s%s%.*s%s", n ? n : "Error", s ? s : "", at ? " (" : "", (int)at_len, at ? at : "",
                 at ? ")" : "");
        JS_FreeCString(m->cx, n), JS_FreeCString(m->cx, s), JS_FreeCString(m->cx, st);
        JS_FreeValue(m->cx, name), JS_FreeValue(m->cx, msg), JS_FreeValue(m->cx, stack);
    } else if (JS_IsFunction(m->cx, m->display)) {
        JSValue t = JS_Call(m->cx, m->display, JS_UNDEFINED, 1, &exc);
        const char *s = JS_IsString(t) ? JS_ToCString(m->cx, t) : NULL;
        snprintf(out, cap, "a thrown value: %s", s ? s : "(it could not be shown)");
        JS_FreeCString(m->cx, s);
        JS_FreeValue(m->cx, t);
    }
    if (JS_HasException(m->cx)) JS_FreeValue(m->cx, JS_GetException(m->cx));
    if (!out[0]) snprintf(out, cap, "an exception that could not be shown");
    modrt_deadline_restore(m, saved);
    m->interrupted = 0;   /* (the description's own deadline: the call was not interrupted, or the line above said so) */
}

int modrt_call(ModRt *m, JSValueConst fn, int argc, JSValueConst *argv, const char *where, int64_t budget_ns) {
    return modrt_call_ex(m, fn, JS_UNDEFINED, argc, argv, where, budget_ns, NULL, NULL);
}

int modrt_call_ex(ModRt *m, JSValueConst fn, JSValueConst this_val, int argc, JSValueConst *argv, const char *where,
                  int64_t budget_ns, JSValue *result, JSValue *thrown) {
    if (result) *result = JS_UNDEFINED;
    if (thrown) *thrown = JS_UNDEFINED;
    if (m->stopped) return 0;
    /* (the frame's budget, kept during the frame: a mod's outermost call gets no more than what is left of its
       MODRT_MOD_FRAME_FAULT_NS, so the interrupt cuts the call that crosses it; once it is spent, the mod's callbacks are
       not run until the next frame, with one fault for the frame. Not a worker's (a pool thread's, with budgets of its
       own) nor an export's (its time is its caller's, together.c)) */
    int frame_cut = 0;
    if (!m->depth && !m->parent && !m->fault_to) {
        const int64_t left = MODRT_MOD_FRAME_FAULT_NS - m->frame_ns;
        if (left <= 0) {
            if (!m->frame_faulted) {
                char what[200];
                snprintf(what, sizeof what, "its script ran %.1f ms in one frame, over %lld ms of CPU: its callbacks wait for "
                         "the next frame", (double)m->frame_ns / 1e6, MODRT_MOD_FRAME_FAULT_NS / 1000000);
                modrt_fault(m, where, what);
            }
            return 0;
        }
        if (left < budget_ns) budget_ns = left, frame_cut = 1;
    }
    JS_UpdateStackTop(m->rt);
    /* (what the call costs is counted for the outermost call of the mod's only: a call inside one is in its time) */
    const int outer = !m->depth;
    ModRtCost before;
    if (outer) before = m->cost;
    const int64_t faults0 = outer ? modrt_major_faults() : -1;
    const size_t gc_auto0 = JS_GetGCThreshold(m->rt);
    int64_t saved[2];
    const int64_t saved_budget = m->budget_ns;
    const int64_t t0 = modrt_cpu_ns(), w0 = hos_now_ns();
    modrt_deadline_in(m, budget_ns, saved);
    m->budget_ns = budget_ns;
    m->interrupted = 0;
    m->depth++;
    drop_rejections(m);   /* (a rejection is the fault of the call it happened in) */
    char what[640] = "";
    int ok = 1;
    JSValue r = JS_Call(m->cx, fn, this_val, argc, argv);
    int own_throw = 0;
    if (JS_IsException(r)) {
        JSValue exc = JS_GetException(m->cx);
        /* (the function's own throw, handed back: not when it was the interrupt or out of memory, which are faults) */
        if (thrown && !m->interrupted && !__atomic_load_n(&m->heap.refused, __ATOMIC_RELAXED)) {
            *thrown = exc;
            own_throw = 1;
        } else {
            modrt_describe(m, exc, what, sizeof what);
            JS_FreeValue(m->cx, exc);
        }
        ok = 0;
    } else if (result) {
        *result = r;
    } else {
        JS_FreeValue(m->cx, r);
    }
    if (own_throw) ok = 1;   /* (its jobs and budget are still looked at below) */
    /* (longshot/mods caller() is an export's synchronous part's, assets/modding/docs/mods-together.md: what runs after its first
       await is a job, outside the call, even when it runs before this returns) */
    const char *caller = m->caller;
    m->caller = NULL;
    if (ok && !m->interrupted) ok = run_jobs(m, what, sizeof what);
    m->caller = caller;
    if (ok && m->rejected_more && !m->nrejected) {
        snprintf(what, sizeof what, "%d promises were rejected and nothing handled them", m->rejected_more);
        ok = 0;
    }
    if (ok && m->nrejected) {
        char reason[240];
        modrt_describe(m, m->rejected[1], reason, sizeof reason);
        snprintf(what, sizeof what, "a promise was rejected and nothing handled it: %s", reason);
        ok = 0;
    }
    drop_rejections(m);
    const int64_t took = modrt_cpu_ns() - t0, wall = hos_now_ns() - w0;
    const int64_t wall_cap = m->wall_deadline - w0;
    m->depth--;
    const int timed_out = m->interrupted == 1 || m->interrupted == 2;
    modrt_deadline_restore(m, saved);
    m->budget_ns = saved_budget;
    if (outer) {
        m->frame_ns += took;
        m->cost.cpu_ns += took, m->cost.wall_ns += wall;
        const int64_t faults1 = faults0 >= 0 ? modrt_major_faults() : -1;
        if (faults1 >= 0 && m->cost.major_faults >= 0) m->cost.major_faults += faults1 - faults0;
        else m->cost.major_faults = -1;
        if (JS_GetGCThreshold(m->rt) != gc_auto0) m->cost.auto_gcs++;   /* (QuickJS-ng ran its own, inside an allocation) */
    }
    int over = 0;
    if (ok && took > budget_ns) {   /* (in native code, where the interrupt is not asked: counted when it returns) */
        snprintf(what, sizeof what, "it ran %.1f ms of CPU, over the %.0f ms a callback may", (double)took / 1e6,
                 (double)budget_ns / 1e6);
        ok = 0, over = 1;
    } else if (ok && wall > wall_cap) {   /* (a wait in native code past the hard cap: a hang, whatever the CPU did) */
        snprintf(what, sizeof what, "it ran %.1f ms on the wall clock, over its %.0f ms hard cap", (double)wall / 1e6,
                 (double)wall_cap / 1e6);
        ok = 0, over = 1;
    }
    if (frame_cut && (over || timed_out))   /* (cut by what was left of the frame's budget, not by the callback's own) */
        snprintf(what, sizeof what, "its script ran %.1f ms in one frame, over %lld ms of CPU",
                 (double)(m->frame_ns + (outer ? 0 : took)) / 1e6, MODRT_MOD_FRAME_FAULT_NS / 1000000);
    if ((over || timed_out) && outer) {   /* (where the time went: only now, as it is told) */
        modrt_cost_say(&m->cost, &before, m->last_cost, sizeof m->last_cost);   /* (kept for inspect(): its breakdown) */
        const size_t n = strlen(what);
        if (n + 8 < sizeof what) snprintf(what + n, sizeof what - n, " (%s)", m->last_cost);
    }
    __atomic_store_n(&m->heap.refused, 0, __ATOMIC_RELAXED);
    m->interrupted = 0;
    if (!ok) {
        if (result) JS_FreeValue(m->cx, *result), *result = JS_UNDEFINED;
        if (thrown) JS_FreeValue(m->cx, *thrown), *thrown = JS_UNDEFINED;
        /* (held far past its budget, in one builtin or the API's C, where no interrupt reaches: stopped at once, as a
           freeze of seconds a callback would never make MODRT_FAULTS in a minute. The mod that pays for the call: an
           export's caller) */
        ModRt *pays = m->fault_to ? m->fault_to : m;
        const int held = (over || timed_out) && took > budget_ns + MODRT_OVERRUN_STOP_NS;
        modrt_fault(m, where, what);
        if (held) {
            char why[sizeof m->stop_why];
            snprintf(why, sizeof why, "stopped at once: one call (%s) held the game for %.0f ms of CPU, more than %lld ms "
                     "past its budget", where, (double)took / 1e6, MODRT_OVERRUN_STOP_NS / 1000000);
            modrt_stop(pays, why);
        }
        return 0;
    }
    return !own_throw;
}

/* ---- (longshot) the control bridge's mod_eval (modrt_internal.h; host/modapi/control_mods.c) ---- */

static JSValue eval_module = {0};   /* (the module modrt_eval_start compiled, for eval_go: main thread) */
static int eval_had;
static JSValue eval_noop(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)cx, (void)this_val, (void)argc, (void)argv;
    return JS_UNDEFINED;
}
/* (called as the mod's callback, under its budgets) the module evaluated, and its promise handled at once: a throw of the
   code is the eval's to say, not an unhandled rejection that faults the mod */
static JSValue eval_go(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    if (!eval_had) return JS_ThrowInternalError(cx, "no module to evaluate");
    eval_had = 0;
    JSValue promise = JS_EvalFunction(cx, eval_module);
    if (JS_IsException(promise)) return promise;
    if (JS_IsPromise(promise)) {
        JSValue then = JS_GetPropertyStr(cx, promise, "then");
        JSValue fns[2] = {JS_NewCFunction(cx, eval_noop, "settled", 1), JS_NewCFunction(cx, eval_noop, "settled", 1)};
        JSValue r = JS_IsFunction(cx, then) ? JS_Call(cx, then, promise, 2, (JSValueConst *)fns) : JS_UNDEFINED;
        JS_FreeValue(cx, fns[0]), JS_FreeValue(cx, fns[1]), JS_FreeValue(cx, then);
        if (JS_IsException(r)) {
            JS_FreeValue(cx, promise);
            return r;
        }
        JS_FreeValue(cx, r);
    }
    return promise;
}

int modrt_eval_start(ModRt *m, const char *code, size_t len, char *why, size_t why_cap) {
    if (why_cap) why[0] = 0;
    if (m->stopped || m->parent) return say(why, why_cap, "the mod is not running");
    if (!modrt_utf8(code, len) || memchr(code, 0, len)) return say(why, why_cap, "the code is not UTF-8 text");
    modrt_eval_drop(m);
    const int serial = ++m->eval_serial;
    snprintf(m->eval_name, sizeof m->eval_name, "/longshot-eval-%d.%s", serial, modrt_ts_version() ? "ts" : "js");
    free(m->eval_src);
    if (!(m->eval_src = (char *)malloc(len + 1))) return say(why, why_cap, "out of memory");
    memcpy(m->eval_src, code, len), m->eval_src[len] = 0;
    JS_UpdateStackTop(m->rt);
    JSValue mod = compile_module(m->cx, m, m->eval_name);
    free(m->eval_src), m->eval_src = NULL;
    if (JS_IsException(mod)) {
        JSValue exc = JS_GetException(m->cx);
        modrt_describe(m, exc, why, why_cap);
        JS_FreeValue(m->cx, exc);
        return 0;
    }
    JSModuleDef *def = (JSModuleDef *)JS_VALUE_GET_PTR(mod);
    eval_module = mod, eval_had = 1;
    JSValue go = JS_NewCFunction(m->cx, eval_go, "eval", 0);
    JSValue promise = JS_UNDEFINED, thrown = JS_UNDEFINED;
    const int faults = m->faults_total;
    const int ok = !JS_IsException(go) && modrt_call_ex(m, go, JS_UNDEFINED, 0, NULL, "eval", MODRT_CALLBACK_NS, &promise,
                                                       &thrown);
    JS_FreeValue(m->cx, go);
    if (eval_had) eval_had = 0, JS_FreeValue(m->cx, eval_module);   /* (not run: the frame's budget was spent) */
    if (!ok) {
        if (!JS_IsUndefined(thrown)) modrt_describe(m, thrown, why, why_cap), JS_FreeValue(m->cx, thrown);
        else if (m->faults_total != faults) say(why, why_cap, "a fault of the mod's: %s", m->last_error);
        else say(why, why_cap, "it did not run: the mod's frame budget is spent, or it stopped");
        JS_FreeValue(m->cx, promise);
        return 0;
    }
    m->eval_promise = promise, m->eval_def = def;
    return serial;
}

/* (under a short deadline of its own: what reads a value can run the mod's code, a getter or a toJSON) */
static void eval_deadline(ModRt *m, int64_t saved[2], int on) {
    if (on) {
        JS_UpdateStackTop(m->rt);
        modrt_deadline_in(m, MODRT_CALLBACK_NS, saved);
        m->depth++;
    } else {
        m->depth--;
        modrt_deadline_restore(m, saved);
        m->interrupted = 0;
    }
}

int modrt_eval_poll(ModRt *m, int serial, size_t max, char **json, size_t *len, char *err, size_t err_cap, char *stack,
                    size_t stack_cap) {
    *json = NULL, *len = 0;
    if (err_cap) err[0] = 0;
    if (stack_cap) stack[0] = 0;
    if (serial != m->eval_serial || !m->eval_def) return say(err, err_cap, "the eval was let go"), -1;
    const int st = JS_IsPromise(m->eval_promise) ? JS_PromiseState(m->cx, m->eval_promise) : JS_PROMISE_FULFILLED;
    if (st == JS_PROMISE_PENDING) return 0;
    int64_t saved[2];
    int r = 1;
    if (st == JS_PROMISE_REJECTED) {
        JSValue reason = JS_PromiseResult(m->cx, m->eval_promise);
        modrt_describe(m, reason, err, err_cap);
        eval_deadline(m, saved, 1);
        JSValue s = JS_IsError(reason) ? JS_GetPropertyStr(m->cx, reason, "stack") : JS_UNDEFINED;
        const char *t = JS_IsString(s) ? JS_ToCString(m->cx, s) : NULL;
        if (t && stack_cap) snprintf(stack, stack_cap, "%s", t);
        JS_FreeCString(m->cx, t);
        JS_FreeValue(m->cx, s);
        if (JS_HasException(m->cx)) JS_FreeValue(m->cx, JS_GetException(m->cx));
        eval_deadline(m, saved, 0);
        JS_FreeValue(m->cx, reason);
        r = -1;
    } else {
        eval_deadline(m, saved, 1);
        JSValue ns = JS_GetModuleNamespace(m->cx, m->eval_def);
        JSValue v = JS_IsException(ns) ? JS_EXCEPTION : JS_GetPropertyStr(m->cx, ns, "default");
        JSValue text = JS_IsException(v) ? JS_EXCEPTION : JS_JSONStringify(m->cx, v, JS_UNDEFINED, JS_UNDEFINED);
        size_t n = 0;
        const char *t = JS_IsString(text) ? JS_ToCStringLen(m->cx, &n, text) : NULL;
        if (JS_IsException(text)) {
            JSValue exc = JS_GetException(m->cx);
            eval_deadline(m, saved, 0);
            char what[400];
            modrt_describe(m, exc, what, sizeof what);
            JS_FreeValue(m->cx, exc);
            say(err, err_cap, "its default export is not JSON: %s", what);
            r = -1;
        } else {
            eval_deadline(m, saved, 0);
            /* (undefined, a function, a symbol: no JSON, said as null) */
            const char *out = t ? t : "null";
            const size_t ol = t ? n : 4;
            if (ol > max) say(err, err_cap, "its default export is %zu bytes of JSON, over the %zu a reply may hold", ol, max), r = -1;
            else if (!(*json = (char *)malloc(ol + 1))) say(err, err_cap, "out of memory"), r = -1;
            else memcpy(*json, out, ol), (*json)[ol] = 0, *len = ol;
        }
        JS_FreeCString(m->cx, t);
        JS_FreeValue(m->cx, text), JS_FreeValue(m->cx, v), JS_FreeValue(m->cx, ns);
    }
    modrt_eval_drop(m);
    return r;
}

void modrt_eval_drop(ModRt *m) {
    if (!m->cx) return;
    JS_FreeValue(m->cx, m->eval_promise);
    m->eval_promise = JS_UNDEFINED, m->eval_def = NULL;
}

void modrt_fault(ModRt *m, const char *where, const char *what) {
    if (m->fault_to) {   /* (an export's call: its fault is the caller's, who made the call and pays for its time) */
        ModRt *to = m->fault_to;
        m->fault_to = NULL;
        char w[200];
        snprintf(w, sizeof w, "a call to %.129s: %s", m->id, where);
        modrt_fault(to, w, what);
        snprintf(m->last_fault, sizeof m->last_fault, "fault in %s: %s (charged to its caller)", where, what);
        return;
    }
    const int64_t now = hos_now_ns();
    m->frame_faulted = 1;
    m->faults_total++;
    memmove(&m->fault_at[1], &m->fault_at[0], sizeof m->fault_at[0] * (MODRT_FAULTS - 1));
    m->fault_at[0] = now;
    if (m->nfaults < MODRT_FAULTS) m->nfaults++;
    snprintf(m->last_error, sizeof m->last_error, "%s: %s", where, what);
    snprintf(m->last_fault, sizeof m->last_fault, "fault in %s: %s", where, what);
    modinspect_log(m->id, MODRT_LOG_WARN, m->last_fault);   /* (its last lines, for inspect's logs(): inspect.c) */
    if (m->system)   /* (a system mod ships with Longshot: its fault is Longshot's bug, said as one) */
        hos_log_at(MODRT_LOG_ERROR, "script runtime: the built-in mod %s faulted, a bug in Longshot (please report it with "
                   "this log): fault in %s: %s", m->id, where, what);
    else hos_log_at(MODRT_LOG_WARN, "script runtime: %s: fault in %s: %s", m->id, where, what);
    if (m->nfaults == MODRT_FAULTS && now - m->fault_at[MODRT_FAULTS - 1] < MODRT_FAULT_WINDOW_NS) {
        char why[sizeof m->stop_why];
        snprintf(why, sizeof why, "stopped after %d faults in a minute; the last, in %s: %s", MODRT_FAULTS, where, what);
        modrt_stop(m, why);
    }
}

void modrt_stop(ModRt *m, const char *why) {
    if (m->stopped) return;
    snprintf(m->stop_why, sizeof m->stop_why, "%s", why);
    __atomic_store_n(&m->stopped, 1, __ATOMIC_RELEASE);
    modinspect_log(m->id, MODRT_LOG_WARN, m->stop_why);
    if (m->system)
        hos_log_at(MODRT_LOG_ERROR, "script runtime: the built-in mod %s stopped, a bug in Longshot (please report it with this "
                   "log): %s", m->id, why);
    else hos_log_at(MODRT_LOG_WARN, "script runtime: %s %s", m->id, why);
}

/* ---- the running mods and the frame's budgets ---- */

int modrt_run_add(ModRt *m) {
    if (modrt_nrunning == cap_running) {
        const int cap = cap_running ? cap_running * 2 : 8;
        ModRt **grown = (ModRt **)realloc(modrt_running, sizeof *grown * (size_t)cap);
        if (!grown) return 0;
        modrt_running = grown, cap_running = cap;
    }
    modrt_running[modrt_nrunning++] = m;
    modrt_input_settle();   /* (its input and camera permissions: the game's reads watched from now, input.c) */
    return 1;
}

void modrt_frame_begin(int64_t frame) {
    modrt_frame_no = frame;
    for (int i = 0; i < modrt_nrunning; i++) {
        ModRt *m = modrt_running[i];
        m->frame_ns = 0;
        m->frame_faulted = 0;
        m->stray_polls = 0;
        memset(&m->cost, 0, sizeof m->cost);
    }
}

/* The collector of a mod's runtime, run here when its heap grew by half since the last run (at least MODRT_GC_STEP):
   timed, and told apart in its frame's cost. QuickJS-ng's own (inside an allocation, in a callback, untimed) is moved up
   to a net: past the heap's size by as much again, at least 4 MB, and at most half of what is left to the limit.
   Its time is the mod's frame's, as its warnings say; not counted for the 8 ms fault, which is of the mod's script */
static int64_t frame_gc(ModRt *m) {
    if (m->parent || !m->rt || m->depth || m->stopped) return 0;
    if (__atomic_load_n(&m->heap.used, __ATOMIC_RELAXED) < m->gc_next) return 0;
    JS_UpdateStackTop(m->rt);
    const int64_t c0 = modrt_cpu_ns(), w0 = hos_now_ns();
    JS_RunGC(m->rt);
    const int64_t cpu = modrt_cpu_ns() - c0, wall = hos_now_ns() - w0;
    m->cost.gc_ns += wall, m->cost.gcs++;
    m->gcs_total++;
    m->cost.cpu_ns += cpu, m->cost.wall_ns += wall;
    const size_t live = __atomic_load_n(&m->heap.used, __ATOMIC_RELAXED);
    m->gc_next = live + (live / 2 > MODRT_GC_STEP ? live / 2 : MODRT_GC_STEP);
    size_t net = live + (live > ((size_t)4 << 20) ? live : ((size_t)4 << 20));
    if (m->heap.limit > live && net > live + (m->heap.limit - live) / 2) net = live + (m->heap.limit - live) / 2;
    if (net < m->gc_next) net = m->gc_next;
    JS_SetGCThreshold(m->rt, net);
    m->gc_auto = net;
    return cpu;
}

void modrt_frame_end(void) {
    static int64_t all_warned;
    int64_t all = 0;
    const int64_t now = hos_now_ns();
    for (int i = 0; i < modrt_nrunning; i++) {
        ModRt *m = modrt_running[i];
        const int64_t gc = frame_gc(m);
        all += m->frame_ns + gc;
        m->last_frame_ns = m->frame_ns + gc;
        /* (what the Mods tab and the mod inspector show: the loader hands it to the menu's thread) */
        const int64_t spent = m->frame_ns + gc;
        if (spent > m->frame_max_ns) m->frame_max_ns = spent;
        m->stats.frame_ns = spent;
        m->stats.frame_avg_ns = m->stats.frame_avg_ns ? (m->stats.frame_avg_ns * 31 + spent) / 32 : spent;
        m->stats.frame_max_ns = m->frame_max_ns;
        m->stats.heap = __atomic_load_n(&m->heap.used, __ATOMIC_RELAXED);
        m->stats.subs = m->livesubs;
        m->stats.faults = m->faults_total;
        snprintf(m->stats.last_error, sizeof m->stats.last_error, "%s", m->last_error);
        /* (inspect()'s counters, kept anyway: a few stores a frame. The ring of its last frames' time, the frames over the
           warning, the collector's time; inspect.c reads them only when a system mod asks) */
        m->hist_us[m->hist_at] = (int32_t)(spent / 1000 > INT32_MAX ? INT32_MAX : spent / 1000);
        m->hist_t[m->hist_at] = now;
        m->hist_at = (m->hist_at + 1) % MODRT_HISTORY;
        if (m->hist_n < MODRT_HISTORY) m->hist_n++;
        if (spent > MODRT_MOD_FRAME_WARN_NS) {   /* (a slow frame: where its time went, kept as numbers for inspect()) */
            m->warnings_total++;
            modrt_slow_keep(&m->slow, &m->cost, (int64_t)modrt_frame_no, m->frame_faulted || m->frame_ns > MODRT_MOD_FRAME_FAULT_NS);
        }
        m->gc_last_ns = m->cost.gc_ns;
        modrt_log_tick(m, now);
        if (m->stopped) continue;
        char cost[400];
        /* (one slow moment is one fault: a callback that faulted for it already is not counted again for the frame) */
        if (m->frame_ns > MODRT_MOD_FRAME_FAULT_NS && !m->frame_faulted) {
            char what[512];
            modrt_cost_say(&m->cost, NULL, cost, sizeof cost);
            snprintf(m->last_cost, sizeof m->last_cost, "%s", cost);
            snprintf(what, sizeof what, "its script ran %.1f ms in one frame, over %lld ms of CPU (%s)", (double)m->frame_ns / 1e6,
                     MODRT_MOD_FRAME_FAULT_NS / 1000000, cost);
            modrt_fault(m, "the frame", what);
        } else if (spent > MODRT_MOD_FRAME_WARN_NS && now - m->warned_at > MODRT_WARN_EVERY_NS) {
            m->warned_at = now;
            modrt_cost_say(&m->cost, NULL, cost, sizeof cost);
            hos_log_at(MODRT_LOG_WARN, "script runtime: %s: its script ran %.1f ms of CPU in one frame (more than %lld ms is "
                       "warned about, more than %lld ms is a fault): %s", m->id, (double)spent / 1e6,
                       MODRT_MOD_FRAME_WARN_NS / 1000000, MODRT_MOD_FRAME_FAULT_NS / 1000000, cost);
        }
    }
    if (all > MODRT_ALL_FRAME_WARN_NS && now - all_warned > MODRT_WARN_EVERY_NS) {
        all_warned = now;
        hos_log_at(MODRT_LOG_WARN, "script runtime: the mods' scripts ran %.1f ms of CPU together in one frame (more than "
                   "%lld ms is warned about)", (double)all / 1e6, MODRT_ALL_FRAME_WARN_NS / 1000000);
    }
}

void modrt_reap(void (*on_gone)(const ModRt *m)) {
    int k = 0;
    for (int i = 0; i < modrt_nrunning; i++) {
        ModRt *m = modrt_running[i];
        if (!m->stopped || m->depth) {
            modrt_running[k++] = m;
            continue;
        }
        if (on_gone) on_gone(m);
        modrt_destroy(m);
    }
    modrt_nrunning = k;
}
