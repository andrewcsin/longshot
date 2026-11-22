/* The script runtime's own interface, between runtime.c, bindings.c, services.c and loader.c (host/modapi/modrt.h is the
   part host/mods.c sees). Not for the rest of the host: everything here runs on the game's main thread, at the acquire
   phase, except the loader's start-up half (host/mods.c's thread, before the game's frames).

   The limits are the Modding API spec's 7.5 and 12.6, as S6 (the Modding API Plan) found QuickJS-ng can hold them:

     heap         64 MB a mod, counted by an allocator of ours over every allocation of the mod's runtime (and of its
                  workers, when there are workers: they will charge the same counter). Past it the allocation fails
                  and the script gets an out-of-memory error it cannot catch (QuickJS-ng 0.18): the callback faults.
     time         Every budget below is of the thread's CPU time (modrt_cpu_ns: CLOCK_THREAD_CPUTIME_ID on Linux,
                  QueryThreadCycleTime on Windows), not of the clock on the wall: a PC that is loaded or swapping takes
                  the thread off its core, and that time is not the mod's. The wall clock is only a hard cap, for a
                  real hang: MODRT_WALL_FACTOR times the budget, at least MODRT_WALL_MIN_NS (50 ms a callback).
     callback     5 ms. The interpreter asks the interrupt handler every 10,000 ticks (regular expressions are checked
                  too), and a tick is a call or a jump back, however long a builtin it calls runs; so a watchdog thread
                  (worker.c) looks at every running call each MODRT_WATCH_TICK_MS and, once one's budget has passed on
                  the wall clock, has the interpreter ask at its next tick (longshot_qjs_poll_soon). A callback is so
                  stopped within its budget, a tick of the watchdog and the rest of the one builtin it was in. Time in
                  that builtin, or in other native code (the API's own C), is not interrupted, and a callback that ran
                  past 5 ms there is counted as a fault when it returns. The builtins whose C is quadratic (string
                  searches of a long needle, an array's default sort, its search for a long string) are done in the
                  prelude's steps past a size (bindings.c), so the one builtin a callback is in is linear in the heap. Two kinds of builtin could run on for ever, or for seconds, without
                  allocating: Array.prototype's methods over a huge length (the prelude refuses lengths above 2^22) and
                  maths on BigInts of up to a million bits (not capped: a fault when it returns; the guide says so).
                  Promise jobs run in the same budget, and the deadline is looked at between them.
     mod a frame  2 ms of one mod's script in a game frame is warned about (in the log, at most every 10 s), 8 ms faults.
     why          A warning or a fault for time says where it went (ModRtCost, counted while the mod's callbacks run,
                  logged only then): its CPU and wall time, the API's calls (their sum and the costliest by name),
                  the garbage collector, its own JavaScript (the rest) and, on Linux, the major page faults (swapping).
     gc           The garbage collector of a mod's runtime runs at the frame's end (modrt_frame_end), timed and charged to
                  the mod's frame, when its heap grew by half since the last (at least 256 KB); QuickJS-ng's own, inside
                  an allocation, is left only as a net much further up (counted, not timed). A worker's runtime keeps
                  QuickJS-ng's own.
     all a frame  4 ms of every mod's script together in a frame is warned about. (Spec 7.5 defers what can wait to the next
                  frame: API 0.1's events are frame and update, whose point is this frame, so nothing is deferred yet.)
     faults       3 in a minute (real time) stop the mod for the session; the log and the Mods tab name it. One call that
                  ran more than MODRT_OVERRUN_STOP_NS of CPU past its budget (in a builtin or the API's C, where nothing
                  interrupts it) stops the mod at once: freezes of seconds each would never make 3 in a minute.
     entry        the entry module, its imports included, may run for 1 s before the mod counts as not started.
     log          100 lines a second a mod; more are dropped and counted, never thrown (the log says how many once the
                  second is over).
     stack        1 MB of the main thread's stack (64 MB host stacks: host/hos_thread.c), re-anchored at every entry. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "quickjs.h"
#include "longshot_api.h"
#include "mod_manifest.h"

#define MODRT_HEAP_LIMIT ((size_t)64 << 20)
#define MODRT_CALLBACK_NS 5000000LL
#define MODRT_MOD_FRAME_WARN_NS 2000000LL
#define MODRT_MOD_FRAME_FAULT_NS 8000000LL
#define MODRT_ALL_FRAME_WARN_NS 4000000LL
#define MODRT_WARN_EVERY_NS 10000000000LL
#define MODRT_FAULTS 3
#define MODRT_WALL_FACTOR 10
#define MODRT_WALL_MIN_NS 50000000LL
#define MODRT_GC_STEP ((size_t)256 << 10)
#define MODRT_COST_NAMES 12   /* the API's calls a frame's cost tells apart by name; the rest are counted as one */
#define MODRT_FAULT_WINDOW_NS 60000000000LL
#define MODRT_OVERRUN_STOP_NS 500000000LL   /* CPU time past one call's budget that stops its mod at once */
#define MODRT_ENTRY_NS 1000000000LL
#define MODRT_STRAY_POLLS 100   /* polls of the interrupt (each about 10^4 of QuickJS-ng's steps) a mod's code may run with no
                                   deadline set before it is interrupted: a backstop for a path that runs it without one */
#define MODRT_LOG_LINES 100
#define MODRT_STACK ((size_t)1 << 20)
#define MODRT_SUBSCRIPTIONS 1024   /* a mod's subscriptions (their slots), all events together */
#define MODRT_MODULE_MAX ((size_t)8 << 20)   /* bytes of one module's source */
#define MODRT_SRCMAP_MAX ((size_t)8 << 20)   /* bytes of one module's source map (sourcemap.c) */
#define MODRT_MANIFEST_MAX ((size_t)1 << 20)   /* mod.json (MOD_JSON_MAX) */
#define MODRT_REJECTIONS_KEPT 32   /* unhandled rejections a call keeps to describe; more are counted */
#define MODRT_ARGS 64   /* arguments of one API call (log's parts) */
#define MODRT_HISTORY 120   /* (longshot/mods inspect()) the frames of a mod's script time kept: about 2 s at 60 fps */
#define MODRT_KEYED 8   /* results numbered by their service a mod keeps a frame (actors.list's answers) */
#define MODRT_PROMISES 256   /* the API's Promises a mod has waiting at once (permissions.request's) */

/* ---- the host's, declared here so the runtime's files need nothing else of host/ (and its tests stub just these) ---- */
enum { MODRT_LOG_ERROR, MODRT_LOG_WARN, MODRT_LOG_INFO, MODRT_LOG_DEBUG };   /* hos.h's HOS_LOG_* */
void hos_log_at(int level, const char *fmt, ...);
int64_t hos_now_ns(void);
const char *hos_version(void);          /* host/hos_main.c: "<release> (source <fingerprint>)" */
extern const char hos_main_build_id[];  /* gen/hos_image.c: the game's main build id, hex */
/* (the unsafe tier: memory.c, hooks.c) the game's memory by parts (host/hos_mem.c), the RomFS the game is served
   (host/romfs_layers.c, host/nn_fs.c), and the mods' site slots (host/game/modsites.c, through host/game/modsites.h) */
#include "hos_mem_part.h"
#include "game/modsites.h"
extern const char *hos_romfs_dir;
int hos_romfs_resolve(const char *rel, char *out, size_t cap);

/* The calling thread's CPU time in ns (what the budgets count: Linux CLOCK_THREAD_CPUTIME_ID; Windows QueryThreadCycleTime,
   scaled by the time stamp counter's rate, which runtime.c measures against the wall clock in the first 100 ms; until
   then, and where neither is had, the wall clock) */
int64_t modrt_cpu_ns(void);
/* The calling thread's major page faults so far (a page read back from the disk: swapping), or -1 where it is not had
   (Windows: no count per thread) */
int64_t modrt_major_faults(void);

/* ---- one mod's runtime (runtime.c) ---- */

typedef struct ModRt ModRt;

/* The API's view of a runtime: generated thunks get this (longshot_api.h's opaque lsapi_ctx) */
struct lsapi_ctx {
    ModRt *mod;
    lsapi_context where;
    /* set by a service whose result is the same, for the rest of the frame, for every call that gets this number (0 by
       the adapter before each call): the adapter keeps the script value it made of it, and gives it again (actors.list) */
    uint64_t result_key;
};

/* The heap a mod's runtime and its workers share: one counter, charged by every allocation. A worker's runtime has a heap
   of its own whose `shared` is its mod's: every allocation is charged to the mod's counter, against the mod's limit, and
   a refusal is marked on the runtime that asked */
typedef struct ModRtHeap {
    size_t used, limit;   /* (__atomic: workers charge it from their threads) */
    int refused;          /* an allocation was refused since the last look */
    struct ModRtHeap *shared;   /* (a worker's) the mod's heap, which is charged instead; NULL for a mod's own */
} ModRtHeap;

typedef struct {
    int event;            /* lsapi_event_id, -1 for a filter's, or MODRT_CALLBACK: a callback argument the host keeps (a
                             timer's) */
    uint32_t id;          /* the subscription's number, for off(); a callback's lsapi_callback */
    JSValue fn;           /* JS_UNDEFINED once off: the slot is free for the next on() */
    uint64_t round;       /* the round of lsapi_host_fire it was made in (it waits for the next) */
    int filter;           /* lsapi_filter_id of a filter's subscription (input.pad.intercept), or -1 */
    int exclusive;        /* a filter's that took its claim (lsapi_filters[filter].claim): given back with off() */
    int has_handle;       /* an event of one handle (an Action's pressed): only that handle's fire reaches it */
    lsapi_handle handle;
    void *match;          /* a filtered event's filter (its struct, lsapi_event_info.filter_size, strings copied after
                             it: one malloc), NULL for none; freed with the slot (modrt_sub_clear) */
} ModRtSub;
#define MODRT_CALLBACK (-2)   /* (not -1: a filter's subscription has event -1) */

/* A Promise of an asynchronous call (lsapi_host_promise), until the host settles it (lsapi_host_settle) */
typedef struct {
    uint64_t id;
    JSValue resolve, reject;
    JSValue parts;        /* the members of its answer's parts so far (modrt_settle_part), JS_UNDEFINED before the first */
} ModRtPromise;

/* A timer (host/modapi/timers.c): its callback's slot, when it is due, and its period */
typedef struct {
    uint32_t cb;          /* the callback (a ModRtSub of event MODRT_CALLBACK) */
    int game;             /* 1: game time (game.after), 0: real time (time.after, time.every) */
    double due;           /* seconds on its clock */
    double period;        /* every's; 0 once */
    uint64_t round;       /* the frame it was made in: it waits for the next */
} ModRtTimer;

/* A value of dev.keep's this instance holds (host/modapi/dev.c): taken as JSON when it stops for a reload */
typedef struct {
    char *key;
    JSValue value;
} ModRtKept;

/* What a mod's time went to (wall ns), counted while its callbacks run: a frame's (ModRt.cost, from modrt_frame_begin)
   and, by the difference, one callback's. Only counters: the log line is written when a budget is warned about or
   faulted (modrt_cost_say) */
typedef struct {
    int64_t cpu_ns, wall_ns;      /* its callbacks' */
    int64_t host_ns;              /* in the API's calls (bindings.c api_call_core, ui.c commit) */
    int64_t gc_ns;                /* in the garbage collector the runtime ran (modrt_frame_end) */
    int64_t major_faults;         /* major page faults while its callbacks ran (-1: not had here) */
    int gcs, auto_gcs;            /* runs of the collector: timed ones, and QuickJS-ng's own inside a callback (untimed) */
    int host_calls, nnames;
    struct { const char *name; int64_t ns; int calls; } names[MODRT_COST_NAMES];   /* by name (pointer compared) */
} ModRtCost;
/* An API call of the mod's took ns (wall) inside one of its callbacks: name a string that lives on ("actors.list") */
void modrt_cost_host(ModRt *m, const char *name, int64_t ns);
/* "6.1 ms of CPU, 14.8 ms wall: the API 9.8 ms (actors.list 9.8 ms in 1 call), GC 0.0 ms, its own JS ~5.0 ms; 3 major
   page faults" for the cost now less before (before NULL: from zero), into out */
void modrt_cost_say(const ModRtCost *now, const ModRtCost *before, char *out, size_t cap);
/* A slow frame's cost as numbers, for inspect()'s lastSlow (assets/modding/docs/system-mods.md): the frame's ModRtCost when its
   script ran past the warning (2 ms), kept by modrt_frame_end (a struct copy, on a slow frame only) */
#define MODRT_SLOW_CALLS 8    /* the API's calls by name it keeps, the costliest first */
typedef struct {
    int64_t frame;            /* the game frame (modrt_frame_no) it was; 0: none yet */
    int faulted;              /* that frame was a fault for time (a callback's, or the frame's 8 ms), else only warned */
    int64_t cpu_ns, wall_ns, host_ns, gc_ns, own_ns;
    int64_t major_faults;     /* -1: not counted here */
    int gcs, host_calls, ncalls;
    struct { const char *name; int64_t ns; int calls; } calls[MODRT_SLOW_CALLS];
} ModRtSlow;
void modrt_slow_keep(ModRtSlow *out, const ModRtCost *cost, int64_t frame, int faulted);

/* What the Mods tab and the mod inspector show of a running mod, published at each frame's end (modrt_frame_end) for the
   menu's thread (host/modapi/loader.c reads it under its lock) */
typedef struct {
    int64_t frame_ns, frame_avg_ns, frame_max_ns;   /* its script's time in the last frame, a running average, the most */
    size_t heap;          /* bytes of its heap in use */
    int subs, faults;     /* live subscriptions (callbacks included), faults since it started */
    char last_error[200]; /* its last fault, "" none */
} ModRtStats;

struct ModRt {
    char *id;             /* the manifest's id */
    char *root;           /* the mod's folder: modules are read from it only */
    struct ModRtSrcMaps *srcmaps;   /* its modules' source maps, read at the first stack line that needs one (sourcemap.c) */
    lsapi_ctx api;
    lsapi_perm_bits granted;   /* LSAPI_PERM_BIT(lsapi_permission), for each permission the player granted and the manifest declares */
    ModRtHeap heap;
    JSRuntime *rt;
    JSContext *cx;
    JSClassID handle_class;
    JSValue handle_proto[LSAPI_HANDLE_COUNT + 1];   /* each handle type's prototype: its methods (bindings.c) */
    JSValue display;      /* the prelude's display(): a value as log prints it */
    JSValue make_error;   /* the prelude's makeError(name, message, ...fields): an instance of the mod's own error class */
    JSAtom atom_dispose;  /* Symbol.dispose, for a subscription's [Symbol.dispose] */
    /* the API's objects, by lsapi_namespaces index: a module's own namespace object is its default export */
    JSValue ns[LSAPI_NS_COUNT];
    /* the modules the host ships as JavaScript, by specifier (ui_module.c): JS_UNDEFINED until the first is imported */
    JSValue js_modules;
    /* the results of the functions cached per frame (lsapi_function.cache_frame): the frame they were made in */
    struct { int64_t frame; int valid; JSValue value; } cache[LSAPI_FN_COUNT];
    /* the results a service numbered (lsapi_ctx.result_key) this frame: the script value made of each, given again for a
       call that gets the same number in the same frame (round robin over MODRT_KEYED) */
    struct { uint64_t key; int64_t frame; JSValue value; } keyed[MODRT_KEYED];
    int next_keyed;
    /* the subscriptions, in the order they were made */
    ModRtSub *subs;
    int nsubs, capsubs, livesubs;
    uint32_t next_sub;
    /* the running callback */
    int64_t deadline;     /* the interrupt's, in the thread's CPU time (modrt_cpu_ns), 0 when nothing runs */
    int stray_polls;      /* the interrupt's polls with no deadline set since the last one was (on_interrupt) */
    int64_t wall_deadline;   /* the hard cap's, on the wall clock (hos_now_ns), with deadline */
    int64_t watch_at;     /* (__atomic) the wall clock's time from which the watchdog (worker.c) has the interpreter look at
                             the deadline at its next step, 0 when nothing runs: the deadline's budget from its start, which
                             no CPU time can pass sooner */
    int64_t budget_ns;    /* the running call's budget, for its message */
    int64_t ts_ns;        /* CPU time its TypeScript modules took to compile (ts.c), which no budget counts */
    int interrupted, depth;
    /* promises rejected with nothing to handle them, since the callback began */
    JSValue *rejected;    /* pairs: the promise, the reason */
    int nrejected, caprejected, rejected_more;   /* (at most MODRT_REJECTIONS_KEPT kept; the rest counted) */
    /* faults: the times of the last MODRT_FAULTS */
    int64_t fault_at[MODRT_FAULTS];
    int nfaults, faults_total;
    int frame_faulted;    /* a fault this frame already (modrt_fault): the frame's own budget then counts none more */
    int stopped;          /* stopped for the session: subscriptions are no longer called; destroyed at the phase's end */
    char stop_why[256];
    /* time: frame_ns is its script's CPU time this frame; cost where its time went (ModRtCost) */
    int64_t frame_ns, warned_at, last_frame_ns;
    ModRtCost cost;
    size_t gc_next;       /* the heap's size at which the frame's end runs the collector (0: at the next frame's end) */
    size_t gc_auto;       /* QuickJS-ng's own threshold as last set: another value means it ran its own */
    int64_t log_window;
    int log_lines, log_dropped;   /* this second's lines, and those dropped past MODRT_LOG_LINES */
    /* what a service says with its error (modrt_message) */
    char message[256];
    /* the fields of a service's own error (QuotaError's scope...), in lsapi_status_fields' order (modrt_error_fields) */
    char fields[2][128];
    int writes;           /* writes the game took from this mod (writes.c): the first is logged at info, the rest at debug */
    int64_t spawn_asked[8];   /* the frames of its last actors.spawn calls (spawn.c: its rate), a ring */
    int spawn_next;
    /* its UI (host/modapi/ui.h): made at its first commit, given back with it; NULL none */
    struct ModUi *ui;
    /* asynchronous calls (bindings.c): the Promises not settled yet, and the running call's (lsapi_host_promise) */
    ModRtPromise *promises;
    int npromises, cappromises;
    JSValue call_promise;
    uint64_t call_promise_id;
    /* the callback argument of the running call, for lsapi_host_callback_call (0 none), and its result's JSON text */
    uint32_t call_callback;
    char *callback_json;
    /* timers (timers.c), in the order they were made */
    ModRtTimer *timers;
    int ntimers, captimers;
    /* dev.keep's values (dev.c) */
    ModRtKept *kept;
    int nkept;
    int reloading;        /* stopped for a reload (dev.c): its row starts it again rather than staying stopped */
    /* the Mods tab's view of it (published at each frame's end) and its last fault, for it */
    ModRtStats stats;
    char last_error[200];
    int64_t frame_max_ns;
    int filter_cancel;    /* (lsapi_host_filter) the running filter's own draft's cancel() was called */
    uint32_t filter_draft;   /* (lsapi_host_filter) the running draft's number: an older draft's cancel() does nothing */
    /* ---- working with others (host/modapi/together.h: longshot/mods, longshot/net, longshot/worker) ---- */
    const ModManifest *man; /* its manifest, the loader's (deps, exports, claims, permissions); NULL for a worker, or in tests */
    struct ModRt *parent;   /* a worker's runtime: the mod that started it (api.where is LSAPI_CONTEXT_WORKER); else NULL */
    int worker_id;          /* (a worker's) its number for the mod */
    JSValue exports_ns;     /* the entry module's namespace (what dependents call), JS_UNDEFINED until the entry ran */
    JSValue js_together;    /* the together source's modules by specifier (ui_module.c), JS_UNDEFINED until imported */
    JSValue js_behaviour;   /* longshot/behaviour's (ui_module.c), JS_UNDEFINED until imported */
    JSValue deliver;        /* the function the together source gave native.onDeliver, JS_UNDEFINED none */
    const char *caller;     /* the mod whose call into an export runs now (its id), NULL outside one */
    struct ModTogether *tg; /* its listens, promises, workers and sockets (together.c), NULL until the first */
    char **origins;         /* the net origins the player granted it (normalized: no default port), and their count */
    int norigins;
    int raw_data;           /* its manifest holds romfs.read or memory.read: no value of it reaches a mod with the net */
    int cancel;             /* (__atomic) set from another thread: the running callback is interrupted (a worker stopped) */
    int workers_left;       /* (worker.c, under its lock) its workers left to end their turn on their own threads when it was
                               destroyed (modworker_gone): they still charge its heap, so its struct waits for the last */
    int free_later;         /* (worker.c, under its lock) destroyed with workers left: the last of them frees it */
    char last_fault[256];   /* what its last fault was (worker.c tells the mod) */
    struct ModRt *fault_to; /* while one of its exports is called: the caller, which its faults are charged to */
    /* ---- (longshot) system mods and what inspect() reads (host/modapi/inspect.c, assets/modding/docs/system-mods.md) ---- */
    int system;             /* a system mod the build's table trusts (host/modapi/system.c): its faults are logged as errors */
    /* counters the frame's end keeps anyway: its time in each of the last MODRT_HISTORY frames (us, a ring, and when each
       frame ended), the frames over the 2 ms warning, the collector's time in the last frame and its runs since it started,
       and where the time of its last fault for time went (modrt_cost_say's line) */
    int32_t hist_us[MODRT_HISTORY];
    int64_t hist_t[MODRT_HISTORY];
    int hist_at, hist_n;
    int warnings_total, gcs_total;
    int64_t gc_last_ns;
    char last_cost[400];
    ModRtSlow slow;         /* its last frame over the warning, as numbers (modrt_slow_keep) */
    int64_t inspect_frame;  /* the frame its inspect() snapshot was made in, and the snapshot (frozen), JS_UNDEFINED none */
    JSValue inspect_value;
    /* ---- (longshot) the game's test mode (host/modapi/testing.c, assets/modding/docs/testing.md) ---- */
    int tests;              /* a mod's test runner: it imports "longshot/testing", and reads the mod's log (mods.logs) */
    char *tests_entry;      /* its entry's source, made by testing.c (compiled in place of a file: runtime.c), or NULL */
    /* ---- (longshot) the control bridge's mod_eval (host/modapi/control_mods.c, runtime.c modrt_eval_start) ---- */
    int eval_serial;        /* the last eval's (0 none): its module is /longshot-eval-<serial>.ts (.js) in the mod's folder */
    char eval_name[48];     /* that name, while it compiles */
    char *eval_src;         /* its source, while it compiles (in place of a file), or NULL */
    JSValue eval_promise;   /* its evaluation (a module's: a promise), JS_UNDEFINED none */
    JSModuleDef *eval_def;  /* its module, for its namespace's default */
};

/* (longshot) The control bridge's mod_eval (host/modapi/control_mods.c; docs/dev/reference/control-bridge.md#mod_eval), the
   main thread, outside the mod's callbacks. modrt_eval_start: code compiled as a module of the mod's own folder
   (/longshot-eval-<n>.ts, by the game's TypeScript compiler when it has one, else as JavaScript), so its imports resolve as
   the mod's (its entry's module is the one that runs: import * as main from "./src/main.ts"), and evaluated in the mod's
   own context as one of its callbacks: its grants, the callback's budget and what is left of the frame's (a loop past it is
   a fault of the mod's, as any callback's). Its promise is handled, so a throw is the eval's error, never a fault: the
   serial (> 0), or 0 with why (it did not compile or link, or the mod faulted). modrt_eval_poll: 0 while it has not
   settled, 1 settled with its default export as JSON (malloc'd, at most max bytes: undefined is null), -1 with err (its
   name, message and first frame) and stack (the whole); the mod's context keeps the module. modrt_eval_drop: let go of it */
int modrt_eval_start(ModRt *m, const char *code, size_t len, char *why, size_t why_cap);
int modrt_eval_poll(ModRt *m, int serial, size_t max, char **json, size_t *len, char *err, size_t err_cap, char *stack,
                    size_t stack_cap);
void modrt_eval_drop(ModRt *m);

/* (third_party/quickjs-ng/longshot_quickjs.c) The interpreter asks its interrupt handler at its next step, not after the rest
   of its 10,000: any thread (a store into the context's step count) */
void longshot_qjs_poll_soon(JSContext *ctx);
/* (host/modapi/worker.c) The watchdog: m's calls looked at from its thread, every MODRT_WATCH_TICK_MS, from its context's
   making (on 1) until before it is freed (on 0); the thread starts with the first. A call whose watch_at has passed, or a
   worker whose cancel is set, gets longshot_qjs_poll_soon at each tick */
#define MODRT_WATCH_TICK_MS 2
void modrt_watch(ModRt *m, int on);

/* What modrt_destroy leaves of m while workers it left to end on their threads still charge its heap and read its root
   and flags (worker.c): its id, root and struct, freed here */
void modrt_free_shell(ModRt *m);

/* A runtime for the mod: its context with the language cuts, the API's modules, and the frozen built-ins. NULL with why */
ModRt *modrt_create(const char *id, const char *root, lsapi_perm_bits granted, size_t heap_limit, char *why, size_t why_cap);
/* What the host keeps for a mod outside its interpreter (queued calls and events, worker messages), charged to its heap's
   counter: 1, or 0 when there is no room (nothing charged) */
int modrt_heap_charge(ModRtHeap *h, size_t n);
void modrt_heap_uncharge(ModRtHeap *h, size_t n);
/* The same for a worker of parent (host/modapi/worker.c): context LSAPI_CONTEXT_WORKER, no grants, its allocations
   charged to the parent's heap. Made on the worker's thread; the parent outlives it */
ModRt *modrt_create_worker(ModRt *parent, const char *id, char *why, size_t why_cap);
/* The same for a mod's content module (host/modapi/content.c): context LSAPI_CONTEXT_CONTENT, its grants (content.add), run
   once while the game starts and destroyed */
ModRt *modrt_create_content(const char *id, const char *root, lsapi_perm_bits granted, char *why, size_t why_cap);
/* (host/modapi/content_read.c) 1 when no read of longshot/content's read waits or runs (tests/modrt_test.c readwait) */
int modrt_content_read_idle(void);
/* (host/modapi/content.c) The i-th [type, scripted component] pair of a mod's content declarations (content.actor's
   scripts: the new actor's game name, the component's name): 1, 0 past the last */
int modrt_content_scripts(const char *mod, int i, const char **type, const char **script);
/* The entry module (a path inside the mod's folder) run within MODRT_ENTRY_NS: 1, or 0 with why */
int modrt_run_entry(ModRt *m, const char *entry, char *why, size_t why_cap);
/* Everything the mod made, its subscriptions with it, and the runtime itself, given back */
void modrt_destroy(ModRt *m);
/* Every value of the script's the runtime holds outside its heap's objects (subscriptions, callbacks, promises, kept values,
   the API's objects, the caches) given back to its context, which stays: modrt_destroy's first half (and a test's, to read
   what is left on the heap) */
void modrt_free_values(ModRt *m);

/* A callback of the mod's run under budget_ns, then the jobs it queued (promise reactions). A throw, an interrupt, an
   allocation refused, a promise rejected with nothing to handle it or a run past the budget is a fault, counted (at most one
   a call). 1 when it returned without one */
int modrt_call(ModRt *m, JSValueConst fn, int argc, JSValueConst *argv, const char *where, int64_t budget_ns);
/* The interrupt's deadline set budget_ns of CPU time from now, and the wall clock's hard cap with it (MODRT_WALL_FACTOR
   times it, at least MODRT_WALL_MIN_NS); the old pair in *saved (2), for modrt_deadline_restore */
void modrt_deadline_in(ModRt *m, int64_t budget_ns, int64_t saved[2]);
/* (loader.c) whether one part of a path in a mod's folder, n bytes, is a name every system holds as a file's: not empty,
   "." or "..", no control character or < > : " | ? * \\, not ending with '.' or a space, not a Windows device (CON, NUL,
   COM1...); a mod's own file reads and longshot/files hold every part to it */
int modrt_part_ok(const char *p, size_t n);
void modrt_deadline_restore(ModRt *m, const int64_t saved[2]);
/* The same, with the function's own result and throw handed back rather than counted: *result (a new value, or
   JS_UNDEFINED) when it returned, *thrown (a new value) when the function itself threw, which is then not a fault (another
   mod's export that throws rejects its caller's promise). An interrupt, an allocation refused, a rejection nothing handled
   in its jobs or a run past the budget is still a fault. 1 when it returned */
int modrt_call_ex(ModRt *m, JSValueConst fn, JSValueConst this_val, int argc, JSValueConst *argv, const char *where,
                  int64_t budget_ns, JSValue *result, JSValue *thrown);
/* A fault: logged and counted; the mod is stopped at MODRT_FAULTS in a minute */
void modrt_fault(ModRt *m, const char *where, const char *what);
/* Stops the mod for the session (once; logged). It is destroyed by modrt_reap, outside its own callbacks */
void modrt_stop(ModRt *m, const char *why);
/* The exception as one line of text (its name, message and where), into out */
void modrt_describe(ModRt *m, JSValueConst exc, char *out, size_t cap);
/* (sourcemap.c) text[0..len) with each frame of the mod's own modules ("/dist/main.js:40:3") named by its source map first
   ("src/main.ts:12:5 (dist/main.js:40:3)"), into out (NUL-terminated, cut at cap): its length, or 0 when no frame was
   mapped (out then untouched). Reads a module's map at its first frame, once; main thread or the mod's worker */
size_t modrt_srcmap_text(ModRt *m, const char *text, size_t len, char *out, size_t cap);
/* the maps read for m freed (its destroy) */
void modrt_srcmap_free(ModRt *m);
/* (sourcemap.c) the map of a module compiled in the game (ts.c): rel its path in the mod's folder ("src/main.ts"), which
   its frames name ("/src/main.ts:40:3"); map[0..len) the map's JSON, read now (and not kept). Its frames are then named
   by the source alone ("src/main.ts:12:5") */
void modrt_srcmap_put(ModRt *m, const char *rel, const char *map, size_t len);

/* (ts.c) a module the game compiles from TypeScript: .ts, .tsx or .mts (not a .d.ts) */
int modrt_ts_is(const char *name);
/* a runtime helper's module source (not NUL-terminated, *len bytes) by its specifier
   ("@oxc-project/runtime/helpers/usingCtx"), or NULL: the ones a compiled module may import */
const char *modrt_ts_helper(const char *name, size_t *len);
/* the compiler's version line, NULL in a game built without it */
const char *modrt_ts_version(void);
/* The module rel (its path in the mod's folder) compiled from src[0..len), from modcache/js/ when it was before (never
   for trusted, a system mod's: compiled from its hashed source each time, or found as modrt_ts_prepare compiled it): the
   JavaScript (malloc'd, NUL after it, *code_len bytes) and its source map's JSON in *map (malloc'd); *compile_ns the CPU
   time a compile took (0 from the cache). NULL with why ("src/main.ts:3:7: <message>") */
char *modrt_ts_compile(const char *rel, const char *src, size_t len, int trusted, size_t *code_len, char **map,
                       size_t *map_len, int64_t *compile_ns, char *why, size_t why_cap);
/* (longshot) A system mod's module rel compiled now from src[0..len), bytes its folder's verified hash covers
   (modrt_system_prepare), kept in memory for the run: a trusted modrt_ts_compile of the same rel and bytes finds it and
   compiles nothing. Any thread; nothing for a file that is not TypeScript, or in a game without the compiler */
void modrt_ts_prepare(const char *rel, const char *src, size_t len);

/* The running mods, in load order: lsapi_host_fire calls them in this order */
extern ModRt **modrt_running;
extern int modrt_nrunning;
int modrt_run_add(ModRt *m);
/* Each frame: begun at the frame phase with the game frame's number, ended after update (the budgets of a frame; the
   log's dropped lines told) */
void modrt_frame_begin(int64_t frame);
void modrt_frame_end(void);
/* The game frame modrt_frame_begin was last given: what the per-frame cache and a record's `frame` field say */
extern int64_t modrt_frame_no;
/* The stopped mods destroyed; on_gone(id, why) told of each. Never from inside a mod's callback */
void modrt_reap(void (*on_gone)(const ModRt *m));

/* ---- the adapter (bindings.c) ---- */
/* A subscription's slot emptied: its listener and its filter given back (off(), and the runtime's end) */
void modrt_sub_clear(ModRt *m, ModRtSub *s);

/* The API's objects (one per namespace, from the generated tables), kept on the ModRt: the modules a script imports
   ("longshot", "longshot/game"...) are made from them when it first imports one. Nothing goes on the global */
int modrt_bind(ModRt *m);
/* The module loader's part for the API: the specifier "longshot..." checked (an unknown or reserved one refused, with
   the script's exception pending: NULL), or a copy of it (js_malloc'd) */
char *modrt_api_normalize(JSContext *cx, const char *name);
/* The host module of that specifier (a normalized one), its exports set from the frozen API object: NULL with the
   exception pending */
JSModuleDef *modrt_api_module(JSContext *cx, ModRt *m, const char *name);
/* (ui_module.c) The object of a module the host ships as JavaScript (lsapi_module.js: "longshot/ui", its jsx-runtime), its
   source evaluated in the mod's context at the first of them imported: a new reference, or JS_EXCEPTION */
JSValue modrt_js_module(ModRt *m, const char *name);
/* A script's value in the value model (the conversion of every API call's arguments): 1, or 0 with the script's
   exception pending. A string's or a text's bytes are the context's until modrt_value_release */
int modrt_value_from_js(ModRt *m, JSValueConst v, lsapi_value *out);
void modrt_value_release(ModRt *m, lsapi_value *v);
/* A value of the value model as the script's (results and payloads): a new value, or JS_EXCEPTION */
JSValue modrt_value_to_js(ModRt *m, const lsapi_value *v);
/* A structured value (api.toml [value]: JSON's data) as JSON text, refusing what JSON cannot hold as it is, of at most
   limit bytes (and LSAPI_VALUE_DEPTH deep): 1 with *text (malloc'd) and *len; 0 refused, why says where and why; -1 the
   script's exception is pending. what names the value in why ("value", "argument 2") */
int modrt_json_of(ModRt *m, JSValueConst v, const char *what, size_t limit, char **text, size_t *len, char *why, size_t why_cap);
/* JSON text made by modrt_json_of (in any runtime) as a value of this one: a new value, or JS_EXCEPTION */
JSValue modrt_json_parse(ModRt *m, const char *text, size_t len);
/* An instance of one of the API's error classes in this runtime (the prelude's makeError), with its fields in the order
   lsapi_status_fields lists them (NULL for none): a new value, or JS_EXCEPTION */
JSValue modrt_make_error(ModRt *m, lsapi_status st, const char *field0, const char *field1, const char *fmt, ...);
/* The same, thrown: JS_EXCEPTION */
JSValue modrt_throw(ModRt *m, lsapi_status st, const char *field0, const char *field1, const char *fmt, ...);
/* The prelude (the language cuts, the error classes, the freeze of the built-ins and the API), run before any of the
   mod's code: 1, or 0 with why */
int modrt_prelude(ModRt *m, char *why, size_t why_cap);
/* A value of the script's as the JSON text of a structured value (reference.md#values), the checks of a `value` argument:
   1 with *text (malloc'd) and *len; 0 with why when it is not one (nothing pending); -1 with the script's exception pending */
int modrt_value_json(ModRt *m, JSValueConst v, char **text, size_t *len, char *why, size_t why_cap);

/* Callbacks (a `callback` argument the adapter keeps: bindings.c). Called later, at the acquire phase, under the callback
   budget: 1 when it was called (whatever it did: a throw is a fault), 0 when it is gone (off(), the mod stopped) */
int modrt_callback_fire(ModRt *m, uint32_t cb, const char *where);
/* Whether the callback is still kept (no off() yet) */
int modrt_callback_live(const ModRt *m, uint32_t cb);
/* Let go: it is never called again, and its Subscription's off() does nothing */
void modrt_callback_release(ModRt *m, uint32_t cb);
/* The Promises settled since the last time (lsapi_host_settle, any thread), handed to their mods' scripts: at the acquire
   phase, before the frame event, each under the callback budget */
void modrt_promises_settle(void);
/* A part of an asynchronous call's answer, from any thread (host/modapi/content_read.c's placements): json (malloc'd, a NUL at
   json[len], taken over) is a JSON array whose members follow the parts before it; the Promise settles with an array of
   every part's members at the last part, each part parsed as a settlement of its own within the frame's settlement budget (64 a frame or 2 ms), so
   no one answer is parsed whole on the game's thread. A refusal (lsapi_host_settle with an error) after parts drops them.
   1, or 0 out of memory (json freed, the Promise still pending: the caller refuses it) */
int modrt_settle_part(lsapi_promise promise, char *json, size_t len, int last);
/* The bytes of the answers settled (every call's) and not yet handed to the mods: a thread that settles many waits past
   a bound of its own (content_read.c MODREAD_PENDING) */
size_t modrt_settled_bytes(void);
/* A host thread that answers Promises told, on the main thread: gone(id) when a Promise is let go unsettled (its mod
   stopped, or the call refused), so the work for it stops; taken() after each settling, when answers were taken (a
   reader waiting on modrt_settled_bytes goes on). One pair (host/modapi/content_read.c's) */
void modrt_promise_hooks(void (*gone)(uint64_t id), void (*taken)(void));
void modrt_promise_gone(uint64_t id);
/* A running mod by its id, NULL when none runs */
ModRt *modrt_running_find(const char *id);
/* What a service's error says, for the exception's message (set by an lsapi_impl_* before it returns its status) */
void modrt_message(lsapi_ctx *ctx, const char *fmt, ...);
/* The fields of a service's own error, in the order lsapi_status_fields lists them (NULL: none, or ""); set with its message */
void modrt_error_fields(lsapi_ctx *ctx, const char *first, const char *second);
/* 1 when s is well-formed UTF-8, by the API's own rule (longshot_api.h's lsapi_utf8_ok) */
int modrt_utf8(const char *s, size_t n);

/* ---- the services (services.c) ---- */

/* The log's second: when it has passed, the lines dropped in it are told (once) and the count starts again */
void modrt_log_tick(ModRt *m, int64_t now);

/* Whether this game has the feature itself (its service exists), before its namespaces are looked at:
   lsapi_host_feature asks this for the feature and each namespace above it */
bool modrt_service_has(lsapi_feature f);
/* The same for the features of the services that read the game (services_game.c: M3's) */
bool modrt_game_has(lsapi_feature f);
/* The Longshot release, as a version for the resolver ("v0.9.0-3-g1234567 (source ...)" is 0.9.0); 0 when the build's
   release is not a version (a build from an untagged checkout: "unknown") */
int modrt_release(uint32_t *major, uint32_t *minor, uint32_t *patch);

/* ---- writes (writes.c): game.flags.set and player.set, checked at the call and made after update ----

   writes.c holds the rules (the deny list, the kinds and the ranges: longshot_api.h's lsapi_flag_*, from
   modapi/schema/game.flags.toml) and the trace; the game's half below is services_game.c's (M3's flags service) or, in
   the game-free tests, tests/modrt_test.c's scripted game. Called on the game's main thread at the acquire phase only. */

/* The hash a flag is named by (host/game/flags.h game_flag_hash): the deny list is compared by it, not by spelling */
uint32_t modrt_game_flag_hash(const char *name, size_t len);
/* The flag of that hash: 1 with its kind ("bool", "int", or another kind's name: "enum", "uint", "float", "text") and,
   for a bool or an int, its value now; 0 when the game has none; -1 when the game's flags are not made yet */
int modrt_game_flag_find(uint32_t hash, const char **kind, int64_t *value);
/* Writes a value writes.c checked to a "bool" or "int" flag: 1 when the game took it, 0 when not */
int modrt_game_flag_write(uint32_t hash, const char *kind, int64_t value);

/* One write a mod tried, kept for dev mode (the spec's `longshot-mod dev` shows them; until it exists, the log's debug
   level has each, and the tests read them) */
typedef struct {
    int64_t at_ns;        /* hos_now_ns() */
    char mod[136];        /* the mod's id (whole: an id is at most 129 bytes; writes.c finds its mod by it) */
    char call[24];        /* "game.flags.set" or "player.set" */
    char flag[64];        /* the flag's name (cut to fit) */
    int64_t before;       /* its value before (0 when the write was refused before it was read) */
    int64_t value;        /* the value asked for */
    lsapi_status status;  /* LSAPI_OK: the game took it (after update); MODRT_WRITE_LATER: not now; else the error */
} ModRtWrite;
#define MODRT_WRITE_TRACE 64   /* writes kept, the newest first */
/* A write's status in the trace when it was not made for now (the game not in play): the call returned false */
#define MODRT_WRITE_LATER ((lsapi_status)(LSAPI_STATUS_COUNT + 1))
#define MODRT_WRITES_A_FRAME 256   /* writes queued in one frame, all mods together; past it a call is LimitError */
/* The frame's queued writes made, in the order they were asked for: after update, at the acquire phase (the loader) */
void modrt_writes_apply(void);
/* At the start of the acquire phase, before any script runs: for a few frames after a write of Link's life, the flag
   kept to his life component once the component's write is made (the game copies the component into the flag before his
   update, where that write is made: writes.c), each frame logged. Nothing without such a write */
void modrt_writes_frame(void);
/* The i-th newest write (0 the last): 1, or 0 when fewer were made */
int modrt_write_trace(int i, ModRtWrite *out);

/* ---- items (items.c) ---- */

/* After `update` at the acquire phase: the item service watched while a running mod holds items.read or items.grant, its
   checks and adds fired as items.checked and items.granted, then one queued grant given when the game can take it */
void modrt_items_frame(void);
/* The grants' file (longshot_mod_items.txt): one line read into the queue (1, or 0 when it is not a line the file holds), and
   the queue as the file's text (malloc'd, *len its length; NULL when out of memory). For items.c and its test */
int modrt_items_parse_line(const char *line);
char *modrt_items_format(size_t *len);

/* ---- timers (timers.c): time.after, time.every and game.after ---- */

/* At the acquire phase, after frame and storage.save.loaded and before update: the game clock moved on by dt when the game
   is in play, and the timers that are due called, mods in load order */
void modrt_timers_frame(double dt);
/* The game's mode now (lsapi_game_mode), or -1 when this build cannot say (services_game.c; the tests' scripted game) */
int modrt_game_mode(void);

/* ---- settings (settings.c): the declared settings of mod.json, their values, settings.changed ---- */

/* The value of the switch that is system mod id's setting this run (its manifest's "system"."settingSwitches", the
   build's table: host/modapi/system.c), NULL when it names none or the switch is not set */
const char *modrt_system_setting_switch(const char *id, const char *setting);
/* A mod that starts: its declared settings' store (host/modapi/storage.c, a store of its own beside the mod's data) opened */
void modrt_settings_attach(const char *id, const ModManifest *man);
/* A system mod's settings that name a "legacyOption", with nothing stored yet: the options file's line taken once as the
   first value (host/modapi/settings.c). After modrt_settings_attach, before the mod's entry runs */
void modrt_settings_migrate(const char *id, const ModManifest *man);
/* At the acquire phase after update and the items' events: settings.changed for each running mod's settings that changed
   (the player's, the mod's own, a save's), once a setting */
void modrt_settings_fire(void);
/* A keybind setting's value now (the player's, the mod's own, else its default): 1 with its key and its one button ("" for
   null), 0 when the mod declares no such setting, -1 when it is of another type. Main thread */
int modrt_setting_keybind(const char *mod, const char *setting, char *key, size_t key_cap, char *pad, size_t pad_cap);
/* The rows of the mod's page in the Mods tab: its declared settings, and the host's Sound volume after them when its
   manifest asks for `audio` (modrt_setting's k past its declared ones). Any thread */
int modrt_setting_rows(const char *id);
/* The mod's Sound volume (that row) as a gain, 0 to 1, on the Audio tab's Volume curve: 1 until the player moves it */
double modrt_sound_volume(const char *id);

/* ---- audio (audio.c over audio_mix.c): longshot/audio, the mod's own sounds (docs/dev/reference/mods-audio.md) ---- */

/* After update (loader.c on_update): each placed voice's volume and side from the camera, and where its actor is now */
void modrt_audio_frame(void);
/* A runtime goes (runtime.c modrt_destroy): its voices stop at once, its sounds' memory is given back */
void modrt_audio_gone(ModRt *m);
/* The player moved the mod's Sound volume (the menu's thread): its voices follow from the next audio frame */
void modrt_audio_volume(const char *id);

/* ---- permissions (perms.c): permissions.has and request, the prompt, permissions.changed ---- */

/* At the acquire phase, before the frame event: the player's answers and switches since the last frame applied to the
   running mods' grants (and the rows that waited for them started), and the requests' Promises settled */
void modrt_perms_frame(void);
/* At the acquire phase after settings.changed: permissions.changed for each grant that changed */
void modrt_perms_fire(void);
/* A mod that stopped: its prompts no longer wait for it */
void modrt_perms_gone(const ModRt *m);
/* The loader's: a mod's "granted" list as mods.json has it (NULL none), at modrt_listed */
void modrt_perms_listed(const char *id, const char *granted_json);
/* What the player granted the mod (bits of lsapi_permission): mods.json's, and the answers since */
lsapi_perm_bits modrt_perms_granted(const char *id);
/* Whether the player granted the mod this net:<origin> permission (compared as origins, host/broker_net.h bnet_origin_of):
   mods.json's "granted" list, and the prompt's and the Mods tab's answers since. Any thread */
int modrt_perms_origin(const char *id, const char *perm);
/* The loader's: a mod that is on waits for these permissions (its start, or an update that asks for more): the prompt asks */
void modrt_prompt_start(const char *id, lsapi_perm_bits missing, int update);
/* The loader's: a mod that waited for its grants is off now (the Mods tab's switch): the prompts that ask for its start
   (START, UPDATE, ENABLE) that wait for an answer are withdrawn */
void modrt_perms_withdraw(const char *id);
/* (loader.c) the player granted a waiting mod these: it starts at the next frame when it waits for nothing more */
void modrt_rows_granted(const char *id, lsapi_perm_bits bits);
/* (loader.c) whether the mod's script runs now: any thread */
int modrt_runs(const char *id);
/* (loader.c) the running mod k (load order) as the last frame's end published it, for the menu's thread: 1 with its id, its
   numbers and whether it is a folder, 0 past the end */
int modrt_stats(int k, char *id, size_t id_cap, ModRtStats *out, int *folder);

/* ---- (longshot) system mods (host/modapi/system.c) and inspect() (host/modapi/inspect.c): assets/modding/docs/system-mods.md ---- */

/* (loader.c, from system.c's scan) A system mod's folder found: refused NULL when the build's table trusts its files, else why
   not (it is then a row that never loads, the log saying why, loudly). Its mod.json is read with MOD_MANIFEST_SYSTEM; its
   id must be "system/<name>". Returns the loader's copy of the id, "system/<name>" */
const char *modrt_found_system(const char *path, const char *name, const char *refused);
/* (system.c) The folder's files hash to the build's entry for name: 1, or 0 with why. Checked again at each start */
int modrt_system_verify(const char *folder, const char *name, char *why, size_t why_cap);
/* (system.c) The folder's files read once and hashed: when they are the build's entry for name, each TypeScript module of
   them compiled ahead of the mod's start from the bytes hashed (modrt_ts_prepare). How many; 0 when the files are not the
   build's (nothing is compiled). Any thread: the loader runs it on its own at the start (modrt_start) */
int modrt_system_prepare(const char *folder, const char *name);

/* One of the loader's rows as inspect() shows it (main thread; the strings the row's, valid until the next frame) */
typedef struct {
    const char *id, *name, *version;
    int system, required;
    int status;             /* MKWVK_MOD_STATUS_* (gpu/vk/modpage.h), as the Mods tab's page says it */
    const char *why;        /* what keeps it off, or why it stopped ("" none) */
    int live, can_restart, can_reload;
    ModRt *rt;              /* its runtime while it runs, else NULL */
    int faults;             /* its faults since it last started, or before it stopped (kept by the row) */
    const char *last_fault, *last_cost;
    const ModRtSlow *slow;  /* its last frame over the warning (frame 0: none), its runtime's or kept by the row */
} ModRtInspectRow;
/* Row k (the rows' order: the system mods first, then mods.json's): 1, 0 past the end */
int modrt_inspect_row(int k, ModRtInspectRow *out, char *version, size_t version_cap, char *note, size_t note_cap);
/* (loader.c) What the control bridge's mod commands (control_mods.c) look at of a mod's row, on the main thread: its folder
   (root), whether it is a folder mod of the mods folder (no package, no system mod), a system mod, live (switched while the
   game runs), running (with its runtime), stopped or failed, waiting for the player's answer, off, its switch, and every
   permission it holds (mods.json's and the trust file's grants, its start's, its runtime's). 1, 0 no such mod */
typedef struct {
    const char *id, *root;
    int chosen, folder, system, live, running, stopped, waiting, off, switch_on;
    lsapi_perm_bits granted;
    ModRt *rt;
} ModRtControlRow;
int modrt_control_row(const char *id, ModRtControlRow *out);
/* (loader.c) the switch host/mods.c gave modrt_control_hook: 1 when switched, 0 not (-1: no hook) */
int modrt_control_set(const char *id, int on);
/* (inspect.c) native.inspect, native.logs, native.restart, native.setEnabled and native.reload of the together source
   (modapi/together/runtime.js): 1, or 0 with the exception pending */
int modinspect_define(ModRt *m, JSValueConst native);
/* (inspect.c) A line of a mod's own log, a fault or a stop: kept in its last lines (MODINSPECT_LOG_LINES) for logs(). Any
   thread (a worker's lines are its mod's) */
void modinspect_log(const char *id, int level, const char *line);
/* (inspect.c) given every line modinspect_log keeps, as it keeps it, when set (host/modapi/control_mods.c: the control
   bridge's subscribe mod_log). Any thread */
extern void (*modinspect_line_hook)(const char *id, int level, const char *line);
/* (inspect.c) mod id's last max lines (max <= 0: all it keeps), oldest first, as JSON [{frame, level, text}] (malloc'd).
   Any thread */
char *modinspect_lines_json(const char *id, int max);
/* (perms.c) the permission prompt that waits, if any: 1 with its mod's id and its kind (MKWVK_PROMPT_*). Any thread; the
   answer is the menu's alone (modrt_prompt_answer) */
int modrt_prompt_waiting(char *id, size_t cap, int *kind);
#define MODINSPECT_LOG_LINES 50
#define MODINSPECT_TEST_LINES 4000   /* (the game's test mode: a tested mod's whole log, as a test reads it) */

/* ---- the game's test mode (testing.c) ---- */

/* At the acquire phase before the mods' frame (loader.c on_frame): the next mod's runner started once the mods did, a
   runner that reported ended, the results written and the game quit at the end. Nothing without HOS_MOD_TESTS */
void modrt_tests_frame(void);
/* (testing.c) A live run of one mod's tests (the control bridge's mod_test, control_mods.c; main thread): its runner
   started now (filter: the text a test's name holds to run, NULL every test): 1, or 0 with why. _frame: a runner that
   reported, stopped. _poll: 0 running, 1 done with the results in results.json's shape (malloc'd), -1 with why. _gone: the
   reap's (loader.c on_gone). _cancel: the runner stopped, its results not wanted */
int modrt_tests_live_start(const char *id, const char *root, const char *filter, char *why, size_t cap);
void modrt_tests_live_frame(void);
int modrt_tests_live_poll(char **json, char *why, size_t cap);
void modrt_tests_live_gone(const ModRt *m);
void modrt_tests_live_cancel(void);
/* (loader.c) The k-th row that is no system mod: its id and folder, and 1 running, 0 still starting, -1 never started (why:
   its state's words), -2 past the last row */
int modrt_tests_row(int k, const char **id, const char **root, const char **why);
/* (runtime.c) "longshot/testing", for a runner (m->tests) alone: the runner of modapi/testing/runner.js over testing.c's
   native part. NULL with the exception pending */
JSModuleDef *modrt_tests_module(JSContext *cx, ModRt *m);

/* ---- dev mode (dev.c): dev.keep and dev.enabled(); hot reload (watch.c): the watched folders, the reloads ---- */

/* Dev mode: --mod-dev, or a test run (modrt.h) */
int modrt_dev_mode(void);
/* What dev.keep returns: the value this instance holds under key when it has one (out freed and replaced), else out kept
   as this instance's (a new reference either way) */
JSValue modrt_dev_kept(ModRt *m, JSValue out);
/* The values a mod gave dev.keep taken as JSON for its next instance, as it is stopped for a reload (watch.c) */
void modrt_dev_take_kept(ModRt *m);
/* At the acquire phase after the frame's events: Shift+F8's reload of every folder mod, and the reloads due
   (modrt_watch_reloads) */
void modrt_dev_frame(void);
/* A reload asked for (the mod inspector's Reload; dev mode or not): 1 when the mod is watched */
int modrt_dev_request(const char *id);
/* (watch.c) Each mod due for a reload (its folder changed, or asked) gets dev.reloading, its kept values are taken, and it
   is stopped for a reload (m->reloading); the loader starts it again. One that does not run (it failed or stopped) is
   started again (modrt_rows_restart) */
void modrt_watch_reloads(void);
/* (watch.c) A script mod's folder watched (a folder mod, from its first start), and its entry (a top-level src/ or test/
   that holds the entry is watched too); NULL root: no longer. A mod stays watched after it stops or faults, so its next
   change starts it again. Registered with the watching off too (HOS_MODS_WATCH=0: the inspector's Reload and Shift+F8 still reload) */
void modrt_watch_script(const char *id, const char *root, const char *entry);
/* (watch.c) A reload of this mod at the next frame (a package that changed, the inspector's Reload) */
void modrt_watch_request(const char *id);
/* (watch.c) 1 when the mod's folder is watched; every watched script mod's reload asked (Shift+F8: dev.c) */
int modrt_watch_has(const char *id);
void modrt_watch_all(void);
/* ---- the loader's side of a reload: a watched mod that does not run (it failed or stopped) set to start again at the next
   frame, its row back to pending: 1 when it was one (loader.c) */
int modrt_rows_restart(const char *id);
/* The writes a mod queued that are not made yet, dropped as at its stop (a dev.reloading listener's: writes.c) */
void modrt_writes_drop(const char *id);

/* ---- claims (claims.c): what one mod at a time may own (spec 9.8), at run time ---- */

#define MODRT_CLAIM_MAX 128   /* a claim's name, with its NUL (a manifest's claims are up to 128 bytes) */
/* Takes the claim for m: 1, or 0 with holder set to the id of the mod that holds it or declares it in its manifest's
   claims (another running one), or why there is no room. Taking one m holds already counts it again */
int modrt_claim_take(ModRt *m, const char *claim, char *holder, size_t holder_cap);
/* Gives one take of the claim back (the claim is free after the last). Nothing when m does not hold it */
void modrt_claim_release(ModRt *m, const char *claim);
/* The id of the mod that holds the claim, or NULL */
const char *modrt_claim_holder(const char *claim);
/* (longshot, inspect()) The claims m holds now, at most cap of them, into out (claims.c's strings, valid until one is given
   back): how many. Main thread */
int modrt_claims_held(const ModRt *m, const char **out, int cap);
/* Every claim m holds given back (its stop: runtime.c modrt_destroy) */
void modrt_claims_gone(ModRt *m);
/* The Mods tab's words for a mod's claims: what it holds, and the last it was refused and who held it ("" for none). Any
   thread */
void modrt_claims_note(const char *id, char *out, size_t cap);
/* (loader.c) The id of a running or starting mod other than except_id whose manifest declares the claim, or NULL */
const char *modrt_claim_declarer(const char *claim, const char *except_id);

/* ---- input and camera (input.c, camera.c): longshot/input, longshot/camera and game.pause (docs/dev/reference/mods-input.md, camera.md) ----

   The API's halves; the game's halves below are services_input.c's over host/game/pad.h and camera.h (in the game-free
   tests, tests/modrt_test.c's scripted game). Called on the game's main thread at the acquire phase. With no mod that uses
   them, nothing here runs and the game's hooks cost one relaxed load each. */

/* After update (loader.c on_update): the actions' events, the pointer capture's movement, then the pad's filters, and what
   the game reads until the next frame handed to it */
void modrt_input_frame(void);
/* What the game's hooks watch and what it reads, settled to the running mods: the pad watched while a running mod holds
   input.read or input.write, the camera while one holds state.read, camera.write, ui.hud (World roots are placed through
   it) or audio (placed sounds are heard from it); the game's own read back, and the
   mouse back to its mouse look, when nothing of a mod is left. Called when a mod starts (runtime.c modrt_run_add), after
   the reap (loader.c on_update, also when no mod is left), and by modrt_input_frame */
void modrt_input_settle(void);
/* A mod's handles and claims of input, camera and pause given back (runtime.c modrt_destroy) */
void modrt_input_gone(ModRt *m);
void modrt_camera_gone(ModRt *m);
/* (camera.c) 1 while a mod holds the game still (game.pause): game.state() reads paused for play meanwhile */
int modrt_pause_held(void);
/* (camera.c, for ui_module.c's native.hideGameHud) The game's HUD hidden for m: its hide's id (> 0) and *gen, or minus an
   lsapi_status (LSAPI_E_LIMIT, LSAPI_E_CONTEXT) with why; modrt_hud_show gives that hide back (a second time does
   nothing). Shown again when the last hide is given back, or its mod stops */
int modrt_hud_hide(ModRt *m, uint32_t *gen, char *why, size_t why_cap);
void modrt_hud_show(ModRt *m, uint32_t id, uint32_t gen);
/* After update (modrt_input_frame): while a hide is held, the game's HUD kept hidden */
void modrt_hud_frame(void);
/* (gfx.c) A mod's screen effects off the renderer's list (runtime.c modrt_destroy) */
void modrt_gfx_gone(ModRt *m);
/* longshot/gfx's world layer (gfx_world.c): a mod's shapes gone; the frame's list made and published, main thread, after
   modui_frame_end (its images settled); a colour "#rrggbb[aa]" as 0xRRGGBBAA (1, or 0); the list published (tests) */
void modrt_world_gone(ModRt *m);
void modrt_world_frame_end(void);
int modrt_world_color(const char *s, size_t n, uint32_t *out);
const struct MkwVkWorldList *modrt_world_peek(void);
/* (loader.c) The keybind setting of a mod's manifest: 1 with its key (the setting's value: the default until a settings
   service keeps the player's) and its controller buttons ("pad", "" none); 0 when the manifest has no such setting; -1 when
   it has one of another type */
int modrt_keybind_setting(const char *id, const char *setting, char *key, size_t key_cap, char *pad, size_t pad_cap);
/* (ui.c) 1 while one of the mod's windows is mounted and open */
int modui_window_open(ModRt *m);
/* (bindings.c) How many live subscriptions a filter has, all mods together */
int modrt_filter_subscribed(int filter);

/* (services_input.c) The features of longshot/input, longshot/camera and game.pause in this game build */
bool modrt_input_game_has(lsapi_feature f);
/* The game's halves. The pad: buttons are bits by lsapi_pad_button (a = 0 ... dpadDown = 15), sticks -1 to 1 */
typedef struct {
    int connected;
    uint32_t buttons;
    float stick[4];       /* left x, left y, right x, right y */
} ModRtPad;
/* Starts (1) or stops (0) recording what the player holds each time the game reads the controller */
void modrt_game_pad_watch(int on);
/* The player's controller as the game last read it (before any mod): 1; 0 when it has not been read since watching; -1
   when the copy was torn by the game's reads (keep the last one) */
int modrt_game_pad_read(ModRtPad *out);
/* What the game reads until the next call: replace (the filters' draft; a cancelled one no button and the sticks at rest,
   still connected) when replace, and the buttons in consume kept from it either way; replace 0 and consume 0 restore the
   game's own read */
void modrt_game_pad_publish(int replace, const ModRtPad *pad, uint32_t consume);
/* A button held for the game until until_ns (hos_now_ns): added to what it reads (the later end of this and what it had).
   _set: exactly until then (0: not held), when a mod's presses are taken back */
void modrt_game_pad_press(int button, int64_t until_ns);
void modrt_game_pad_press_set(int button, int64_t until_ns);
/* A mod's pointer capture has the mouse: the game's mouse look leaves it (1), or has it back (0) */
void modrt_game_pointer_hold(int on);
/* Whether a key, by the name a Keybind gives ("F6", "A", "Num1", "Space"), is down for the game's window now (never while
   the Insert menu has the keyboard): 1 down, 0 up, -1 a name the host does not know */
int modrt_game_key_down(const char *name);
/* Whether the player's input is not the game's now: the Insert menu or a mod's window has it, or the game's window is not
   in front (modrt_game_key_down reads every key up then) */
int modrt_game_input_taken(void);
/* A rumble on the player's controller: strength 0..1 (before their Vibration setting), for ms; ms 0 ends one */
void modrt_game_rumble(double strength, int ms);
/* The mouse's movement since the last call (taken from the game's mouse look): 1 when the mouse is captured */
int modrt_game_pointer_take(double *dx, double *dy);
/* Starts (1) or stops (0) recording the views the game builds */
void modrt_game_camera_watch(int on);
/* The camera: 1 with the gameplay view's eye, target and vertical field of view (degrees; *has_fov 0 when unknown) as it
   was last built; 0 when there is none now (the title screen, loading, or not watched); -1 when the copy was torn */
int modrt_game_camera_read(double eye[3], double target[3], double *fov, int *has_fov);
/* The view the game builds from now on: on, with eye, target and fov (degrees; 0: the game's); off restores the game's */
void modrt_game_camera_override(int on, const double eye[3], const double target[3], double fov);
/* The view a frame is drawn with, for projecting (World roots, ui.project: camera.c modrt_camera_project) */
typedef struct {
    int has_matrix;           /* rows: the game's view matrix as recorded (host/game/camera.h GameCamera.matrix); 0: none */
    double rows[3][4];        /* world to view, rows right, up, back; column 3 -dot(row, eye) */
    double eye[3], target[3]; /* metres */
    double fov;               /* the projection's vertical angle, radians; 0 unknown */
    double aspect;            /* the picture's width over its height (the cameras' ratio: the game's 16:9, or the widescreen
                                 picture's) */
} ModRtView;
/* 1 with it; 0 when there is no gameplay view now (or none watched); -1 when every copy was torn */
int modrt_game_camera_view(ModRtView *out);

/* (camera.c) A world position (metres, the game's axes) on the screen of this frame's view: in the picture as fractions
   (fx 0 left to 1 right, fy 0 top to 1 bottom), in the 1920x1080 virtual UI space a picture of the game's shape filling
   the window has (assets/modding/docs/ui-channel.md "Sizes": its height 1080 on a screen 16:9 or wider), its depth along the
   view and its distance from the eye. The view is read once a frame (the first call's). 0 when there is no view */
typedef struct {
    double fx, fy;            /* (in the picture: 0 to 1 each way; past it, off the screen) */
    double x, y;              /* virtual px */
    double depth;             /* metres in front of the eye along the view; <= 0 behind it */
    double distance;          /* metres from the eye */
    int in_front;             /* depth past the near plane (MODRT_PROJECT_NEAR) */
    int on_screen;            /* in front, and within the picture */
    double px_per_metre;      /* virtual px a metre across the view measures at depth (in front: the picture's lines over
                                 its height in metres there; a World root's metres: ui.c world_resolve) */
} ModRtProjected;
#define MODRT_PROJECT_NEAR 0.05
int modrt_camera_project(const double world[3], ModRtProjected *out);
/* (camera.c) What the last view modrt_camera_project used was made from ("the game's matrix", "the eye and target ..."),
   or why there was none: for the World roots' line once a second (ui.c world_resolve) */
const char *modrt_camera_view_said(void);
/* (actors.c) Where the actor of a handle is now (its slot and generation): 1 with its position, 0 when it is gone or its
   position unknown */
int modrt_actor_position(uint32_t id, uint32_t generation, double out[3]);
/* The game held still (1) or let go (0), at the first pause and after the last: 1 done, 0 when the game cannot now */
int modrt_game_pause(int on);
/* (services_input.c, for ui.c's HUD roots that hide with the game's: hideWithGame) Whether the game shows its own HUD now,
   as the game itself has it (a mod's hideGameHud aside): 0 while an event or a movie plays (state.h's movie mode: a
   cutscene) or the game hid its 2D layer (host/game/pause.h game_hud_shown), else 1 (and on a build that cannot tell) */
int modrt_game_hud_shown(void);
/* Whether this build can hide the game's HUD (longshot/ui's native.hideGameHud is given then) */
int modrt_game_hud_hidable(void);
/* The game's HUD hidden (1) or put back as it was (0), at the first hide and after the last: 1 done, 0 when it cannot now */
int modrt_game_hud(int on);
/* Each frame while hidden: hidden again if the game showed it */
void modrt_game_hud_frame(void);

/* ---- data rules (rules.c) ---- */

/* After `update` (and the writes) at the acquire phase: when a mod added or removed a rule this frame, or a mod with rules
   stopped, the running mods' rules are made into one table, in load order, and handed to the game (host/game/rules.h).
   Nothing is published while no mod ever set a rule */
void modrt_rules_frame(void);
/* A runtime goes (runtime.c modrt_destroy): its rules with it, from the next table on */
void modrt_rules_mod_gone(ModRt *m);

/* ---- the unsafe tier: longshot/memory, longshot/romfs (memory.c) and longshot/hooks (hooks.c) ---- */

/* After update and the flags' writes, at the acquire phase: the frame's memory writes, in the order of the calls, each
   checked again (a range unmapped since is dropped and logged) */
void modrt_memory_apply(void);
/* A runtime goes: its queued writes with it */
void modrt_memory_gone(ModRt *m);
/* At the acquire phase, after the actors' events: what the worker sites recorded since the last frame, told to their
   listeners in the order the visits came, and the listeners whose subscription ended let go (their slots off) */
void modrt_hooks_frame(void);
/* A runtime goes: its listeners and its data rules' values with it (their slots off, the values 0) */
void modrt_hooks_gone(ModRt *m);
/* (bindings.c) A kept callback's function: a new reference, or JS_UNDEFINED when it is gone */
JSValue modrt_callback_fn(ModRt *m, uint32_t cb);

/* ---- native source mods (native.c, native_core.c): what the script runtime's files reach of them ---- */

/* (hooks.c) a native listener's slot of a mod's own site: native.c's visit, set when the first native mod listens */
extern int (*modrt_native_visit)(HosModsiteVisit *v, int *write_back);
extern uint8_t modrt_native_slot[HOS_MODSITES];
/* (hooks.c) the mod's own site of that name taken for its native code: 1 with its slot and shape, 0 with why */
int modrt_sites_take_native(const char *id, const char *name, int *slot, int *worker, int *answers, int *nargs, char *why,
                            size_t cap);
/* (settings.c) a declared setting's value now as JSON text (malloc'd): 1, 0 no such setting, -1 out of memory */
int modrt_setting_value(const char *mod, const char *setting, char **json);
/* (services.c) longshot/native's call, native.c's when a native mod loads (NULL: none does, every call is a ModCallError) */
extern lsapi_status (*modrt_native_call)(lsapi_ctx *ctx, lsapi_str name, lsapi_json args, lsapi_json *out);
/* (inspect.c) a native mod's time, native.c's once a native mod starts (NULL: none did), for longshot/mods inspect(): the
   last frame's main-thread callbacks (CPU time), their average over a second, the most, the last
   frame's site callbacks on every thread (wall clock) and how many, all of it since the start; on: its switch. Any thread */
typedef struct {
    int64_t frame_ns, average_ns, max_ns, sites_ns, total_ns;
    uint32_t site_calls;
    int on;
} ModRtNativeStats;
extern int (*modrt_native_stats)(const char *id, ModRtNativeStats *out);
/* (inspect.c) the k-th native mod loaded: its id ("" when its entry failed), NULL past the last; native.c's, as above */
extern const char *(*modrt_native_at)(int k);

/* ---- actors (actors.c) ---- */

/* At the acquire phase, after items: the actor service watched while a running mod holds actors.read; its poll's
   removed, spawned and died fired as actors.removed, actors.spawned and actors.died, and its list kept for list() */
void modrt_actors_frame(void);
/* After every update listener and the frame's writes: the frame's setLife and setPosition (each checked and queued at
   the call) handed to the actor service, which publishes them for the actors' next updates (host/game/actors.h); with
   none queued and none pending, nothing */
void modrt_actor_writes_flush(void);
/* (writes.c) a write of Link's life made to the flag: the same value queued for his life component (actors.c) */
void modrt_actor_player_life(ModRt *mod, int64_t life);
/* A runtime goes (runtime.c modrt_destroy): its writes not handed over yet go with it */
void modrt_actor_writes_mod_gone(ModRt *m);

/* ---- attaching and answers (attach.c): actors.attach, detach, attached and answer over host/game/attach.h and
   host/game/queries.h ---- */
/* Once a frame, after the writes to actors: the hooks asked about the listed actors and their answers to the game's
   tables, the attachments that ended freed, and the asks and clears handed to the game. A few loads with neither */
void modrt_attach_frame(void);
/* Whether the actor service must be watched: something is attached (it ends with its actors), or a hook is asked about
   the listed actors */
int modrt_attach_listing(void);
int modrt_answer_listing(void);
/* The actor service's poll: an actor (its handle) went (died 0) or died (1). Its attachments, as child or parent, end */
void modrt_attach_actor_gone(uint32_t id, uint32_t generation, int died);
/* A runtime goes (runtime.c modrt_destroy): its binds undone, its hooks gone */
void modrt_attach_mod_gone(ModRt *m);
void modrt_answers_mod_gone(ModRt *m);

/* ---- spawning (spawn.c): actors.spawn and actors.remove over host/game/spawn.h ---- */

/* At the acquire phase, after the actors' poll: what the game made of each spawn (its Promise settled with the key once
   the actor service lists it, or null), what went away, and the removals of the mods that are gone. With nothing
   spawned, one load */
void modrt_spawn_frame(void);
/* (host/modapi/travel.c) world.travel's and player.setAge's Promises, from the host's queue of map changes: after update,
   at the acquire phase; one load while none waits */
void modrt_travel_frame(void);
/* Whether the actor service must be watched for the spawns (a made actor's key is the list's): modrt_actors_frame */
int modrt_spawn_listing(void);
/* A runtime goes (runtime.c modrt_destroy): everything it spawned or asked for is removed from the game */
void modrt_spawn_mod_gone(ModRt *m);
/* Whether this game is in a co-op room (services_game.c: 0 until co-op lands, #68). The one place spawning learns it */
int modrt_coop_room(void);

/* ---- the game's moments (game_events.c): longshot/game mapLoading, mapLoaded, saveWriting, flagChanged and paused ---- */

/* After dev.reloading and lifecycle.stopping at the acquire phase (orders 19 to 23): the map loads, save requests and the flags the running mods'
   flagChanged listeners name, watched (host/game/watch.h) only while some running mod granted state.read listens to
   them, polled and fired; then the game's pause (host/game/pause.h game_pause_types) and the mods', while one listens to
   paused. With none, every watch off: nothing read (parity gate 5) */
void modrt_game_events_frame(void);
/* on() of a watched event (lsapi_event_info.filter_required), its filter made (*match, a malloc'd block): 1 when it is
   refused, the script's exception thrown (flagChanged: a name too long, one this build's flags do not have once they
   exist, or one flag more than the game watches at once). flagChanged's flag named ":id" (the mod's own content flag) is
   kept as its game name: *match is then another block, the one given freed, so the event's flag matches it */
int modrt_watch_refused(ModRt *m, int event, void **match);
/* A flag's name as a mod gives it to game.flags and flagChanged: a game name as it is, or a content flag by its id as the
   runtime takes a mod's content (":Sung" the mod's own, "<mod>:Sung" another mod's: host/mod_content.h
   mod_content_flag_ref), its game name written into buf. 1 with *out the name to read; 0 when a name with a ":" names no
   content flag (no id after it, an id that is not a declaration's) */
int modrt_flag_name(const ModRt *m, lsapi_str name, char *buf, size_t cap, lsapi_str *out);

/* ---- the loader (loader.c) ---- */

/* The manifest of a mod the loader found (its chosen version when it loads), NULL when none: what the services read of it
   (its settings, its optional permissions). Valid for the run; read-only */
const ModManifest *modrt_manifest(const char *id);

/* The manifest of a mod the resolver loads (the version it chose), or NULL: what an import "mod:<id>" links against */
const ModManifest *modrt_loaded_manifest(const char *id);

/* (longshot) The manifest of a system mod the build's table trusts (host/modapi/system.c), whether it loads this run or not
   (switched off): its exports are known, so a mod's optional dependency on it imports them, and its calls are refused
   (not-running) while it is off. NULL for any other id */
const ModManifest *modrt_system_manifest(const char *id);

/* A file of the mod's folder, read whole: rel is '/'-separated, inside root, and no part of it may be a link. NUL-terminated
   (malloc'd); NULL with why */
char *modrt_read_file(const char *root, const char *rel, size_t max, size_t *len, char *why, size_t why_cap);
/* 1 when rel (as modrt_read_file takes it) is a file in root: a cheap look, for an import's resolution; the read says
   the rest */
int modrt_file_is(const char *root, const char *rel);

/* ---- longshot/files and JSON modules: a mod's own files by the API's path rules (host/modapi/files.c) ---- */

#define MODRT_FILES_MAX ((size_t)4 << 20)        /* one file read (text, bytes, json and a JSON module), at most */
#define MODRT_FILES_PENDING ((size_t)16 << 20)   /* the bytes of one mod's reads waiting or being read at once */
#define MODRT_FILES_LIST 4096                    /* the files list() gives, at most */
#define MODRT_FILES_DEPTH 255                    /* arrays and objects a JSON file nests, at most */
/* path (len bytes) as a path of the mod's files into out (cap bytes): relative, '/' between, UTF-8, no empty, "." or ".."
   part, no '\\' or ':' (a drive, a stream), no part that starts with '.' or is node_modules (folder: "" is the mod's own
   folder). 1, or 0 with why */
int modrt_files_path(const char *path, size_t len, int folder, char *out, size_t cap, char *why, size_t why_cap);
/* The file rel (modrt_files_path's) of root read whole, at most max bytes, NUL-terminated (malloc'd): never through a link,
   its name's case as on disk. NULL with *status LSAPI_E_NOT_FOUND (no such file), LSAPI_E_LIMIT (over max) or
   LSAPI_E_HOST (out of memory, unreadable), and why. Any thread */
char *modrt_files_load(const char *root, const char *rel, size_t max, size_t *len, int *status, char *why, size_t why_cap);
/* The one JSON value of text (RFC 8259; white space around it, nothing else; no byte order mark), at most
   MODRT_FILES_DEPTH deep: 1 with its bytes at *at, *n, or 0 with why. Any thread */
int modrt_files_json(const char *text, size_t len, size_t *at, size_t *n, char *why, size_t why_cap);
/* 1 when no read of longshot/files waits or runs (tests/modrt_test.c fileswait) */
int modrt_files_idle(void);
