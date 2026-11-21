/* longshot/mods' members for system mods (docs/modding/system-mods.md): inspect(), logs(), and the switches of other mods,
   restart(), setEnabled() and reload(). The together source (modapi/together/runtime.js) exports them; their native
   parts are here, defined on the same native object as together.c's (modinspect_define).

     inspect()            (mods.inspect) every mod the loader has a row of, in the rows' order (the system mods first): its
                          state, its script's time (the last frame, its average over a second, the most, the budget used, the
                          last MODRT_HISTORY frames), faults and warnings with the last fault and where its time went (and
                          lastSlow: its last frame over the warning as numbers, runtime.c modrt_slow_keep), its
                          heap and the collector, its subscriptions, its UI's nodes and ops, the claims it holds, and
                          its native code's time when it is a native mod (native.c: its main-thread callbacks' CPU time
                          in the last frame, over a second and the most, its site callbacks' time and count). One
                          snapshot a frame: made at the first call of a frame (from the counters the frame's end keeps
                          anyway: runtime.c modrt_frame_end, ModRt.hist_*), then the same frozen object for the rest of it.
     logs(id)             (mods.inspect) the mod's last MODINSPECT_LOG_LINES lines: its own log, its faults and its stop
     restart(id)          (mods.control) a mod stopped by its faults, or whose entry failed, started again (its page's Start
                          again)
     setEnabled(id, on)   (mods.control) the Mods tab's switch of a mod, kept in mods.json (host/mods.c, modrt_control_hook)
     reload(id)           (mods.control) a dev-mode reload of a folder mod (HOS_MODS_DEV=1; host/modapi/dev.c)

   Each checks its permission here, in C, and a permission only a system mod holds (lsapi_permissions[].system): a mod that
   is not one never has it, whatever it asks (the loader refuses such a mod before it starts). Nothing here runs unless a
   system mod calls it; the log lines are kept as they are written (a copy of each, at most 100 a second a mod). */
#include "modrt_internal.h"
#include "modrt.h"
#include "ui.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_BYTES 240   /* a kept line, cut at a character's start */

int (*modrt_native_stats)(const char *id, ModRtNativeStats *out);
const char *(*modrt_native_at)(int k);
#define RINGS 64         /* mods whose lines are kept */

/* ---- the mods' last lines (any thread: a worker's lines are its mod's) ---- */

typedef struct {
    int64_t frame;
    int level;
    char text[LINE_BYTES];
} Line;
typedef struct {
    char id[136];
    Line *lines;         /* MODINSPECT_LOG_LINES, a ring: made at the mod's first line */
    int at, n;
} Ring;
static Ring rings[RINGS];
/* (the lines a ring keeps: MODINSPECT_LOG_LINES, and in the game's test mode MODINSPECT_TEST_LINES, so a test reads its mod's
   log from the start as the fake game's game.logs does: host/modapi/testing.c) */
static int ring_lines(void) { return modrt_tests_on() ? MODINSPECT_TEST_LINES : MODINSPECT_LOG_LINES; }
static int nrings;
static char ring_lock;

static void take(void) { while (__atomic_test_and_set(&ring_lock, __ATOMIC_ACQUIRE)) {} }
static void give(void) { __atomic_clear(&ring_lock, __ATOMIC_RELEASE); }

static Ring *ring_of(const char *id, int make) {
    for (int i = 0; i < nrings; i++)
        if (!strcmp(rings[i].id, id)) return &rings[i];
    if (!make || nrings == RINGS || strlen(id) >= sizeof rings[0].id) return NULL;
    Ring *r = &rings[nrings];
    if (!(r->lines = (Line *)calloc((size_t)ring_lines(), sizeof *r->lines))) return NULL;
    snprintf(r->id, sizeof r->id, "%s", id);
    nrings++;
    return r;
}

void (*modinspect_line_hook)(const char *id, int level, const char *line);

void modinspect_log(const char *id, int level, const char *line) {
    if (!id || !line) return;
    void (*const hook)(const char *, int, const char *) = __atomic_load_n(&modinspect_line_hook, __ATOMIC_ACQUIRE);
    if (hook) hook(id, level, line);   /* (the control bridge's subscribe mod_log: host/modapi/control_mods.c) */
    take();
    Ring *r = ring_of(id, 1);
    if (r) {
        Line *l = &r->lines[r->at];
        l->frame = __atomic_load_n(&modrt_frame_no, __ATOMIC_RELAXED);
        l->level = level;
        size_t n = strlen(line);
        if (n >= sizeof l->text) {
            n = sizeof l->text - 1;
            while (n && ((unsigned char)line[n] & 0xC0) == 0x80) n--;   /* (not inside a character) */
        }
        memcpy(l->text, line, n);
        l->text[n] = 0;
        r->at = (r->at + 1) % ring_lines();
        if (r->n < ring_lines()) r->n++;
    }
    give();
}

/* ---- JSON text, made here and parsed in the calling mod's context ---- */

typedef struct {
    char *p;
    size_t n, cap;
    int bad;
} Buf;

static void put(Buf *b, const char *fmt, ...) {
    if (b->bad) return;
    for (;;) {
        va_list a;
        va_start(a, fmt);
        const int k = vsnprintf(b->p + b->n, b->cap - b->n, fmt, a);
        va_end(a);
        if (k < 0) {
            b->bad = 1;
            return;
        }
        if ((size_t)k < b->cap - b->n) {
            b->n += (size_t)k;
            return;
        }
        const size_t cap = (b->cap + (size_t)k + 1) * 2;
        char *g = (char *)realloc(b->p, cap);
        if (!g) {
            b->bad = 1;
            return;
        }
        b->p = g, b->cap = cap;
    }
}

static void put_str(Buf *b, const char *s) {
    put(b, "\"");
    for (const unsigned char *c = (const unsigned char *)(s ? s : ""); *c && !b->bad; c++) {
        if (*c == '"' || *c == '\\') put(b, "\\%c", *c);
        else if (*c < 0x20 || *c == 0x7f) put(b, "\\u%04x", *c);
        else put(b, "%c", *c);
    }
    put(b, "\"");
}

static void put_ms(Buf *b, int64_t ns) { put(b, "%.3f", (double)ns / 1e6); }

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
    switch (level) {
    case MODRT_LOG_ERROR: return "error";
    case MODRT_LOG_WARN: return "warn";
    case MODRT_LOG_DEBUG: return "debug";
    default: return "info";
    }
}

/* ,"lastSlow": where the time of the mod's last frame over the warning went, from the counters the budget keeps
   (runtime.c modrt_slow_keep), or null before one */
static void put_slow(Buf *b, const ModRtSlow *s) {
    if (!s || !s->frame) {
        put(b, ",\"lastSlow\":null");
        return;
    }
    put(b, ",\"lastSlow\":{\"frame\":%lld,\"faulted\":%s,\"cpuMs\":", (long long)s->frame, s->faulted ? "true" : "false");
    put_ms(b, s->cpu_ns);
    put(b, ",\"wallMs\":");
    put_ms(b, s->wall_ns);
    put(b, ",\"apiMs\":");
    put_ms(b, s->host_ns);
    put(b, ",\"apiCalls\":%d,\"calls\":[", s->host_calls);
    for (int i = 0; i < s->ncalls; i++) {
        put(b, "%s{\"name\":", i ? "," : "");
        put_str(b, s->calls[i].name);
        put(b, ",\"ms\":");
        put_ms(b, s->calls[i].ns);
        put(b, ",\"count\":%d}", s->calls[i].calls);
    }
    put(b, "],\"gcMs\":");
    put_ms(b, s->gc_ns);
    put(b, ",\"gcRuns\":%d,\"ownMs\":", s->gcs);
    put_ms(b, s->own_ns);
    if (s->major_faults < 0) put(b, ",\"pageFaults\":null}");
    else put(b, ",\"pageFaults\":%lld}", (long long)s->major_faults);
}

/* The snapshot's text: every row, its runtime's counters as the last frame's end left them */
static int snapshot(Buf *b) {
    int64_t total = 0, average = 0, native_total = 0;
    int (*const nstats)(const char *, ModRtNativeStats *) = __atomic_load_n(&modrt_native_stats, __ATOMIC_ACQUIRE);
    int faults = 0, running = 0;
    put(b, "{\"frame\":%lld,\"budget\":{\"callbackMs\":%g,\"frameWarnMs\":%g,\"frameFaultMs\":%g,\"allWarnMs\":%g,"
        "\"heapBytes\":%zu},\"mods\":[", (long long)modrt_frame_no, MODRT_CALLBACK_NS / 1e6, MODRT_MOD_FRAME_WARN_NS / 1e6,
        MODRT_MOD_FRAME_FAULT_NS / 1e6, MODRT_ALL_FRAME_WARN_NS / 1e6, MODRT_HEAP_LIMIT);
    char version[24], note[400];
    ModRtInspectRow r;
    for (int k = 0; modrt_inspect_row(k, &r, version, sizeof version, note, sizeof note); k++) {
        const ModRt *m = r.rt;
        put(b, "%s{\"id\":", k ? "," : "");
        put_str(b, r.id);
        put(b, ",\"name\":");
        put_str(b, r.name);
        put(b, ",\"version\":");
        put_str(b, r.version);
        put(b, ",\"system\":%s,\"required\":%s,\"state\":\"%s\",\"why\":", r.system ? "true" : "false",
            r.required ? "true" : "false", state_name(r.status));
        put_str(b, r.why);
        put(b, ",\"live\":%s,\"canRestart\":%s,\"canReload\":%s", r.live ? "true" : "false", r.can_restart ? "true" : "false",
            r.can_reload ? "true" : "false");
        /* its time: the last frame's (the frame's end published it), its average over the last second of frames, the most */
        int64_t last = 0, sum = 0, most = 0;
        int nsec = 0;
        if (m && m->hist_n) {
            const int newest = (m->hist_at + MODRT_HISTORY - 1) % MODRT_HISTORY;
            last = (int64_t)m->hist_us[newest] * 1000;
            for (int i = 0; i < m->hist_n; i++) {
                const int at = (newest - i + MODRT_HISTORY) % MODRT_HISTORY;
                if (m->hist_t[newest] - m->hist_t[at] >= 1000000000LL) break;
                sum += (int64_t)m->hist_us[at] * 1000, nsec++;
            }
            most = m->stats.frame_max_ns;
        }
        const int64_t avg = nsec ? sum / nsec : 0;
        put(b, ",\"frameMs\":");
        put_ms(b, last);
        put(b, ",\"averageMs\":");
        put_ms(b, avg);
        put(b, ",\"maxMs\":");
        put_ms(b, most);
        put(b, ",\"budgetUsed\":%.4f,\"history\":[", (double)last / (double)MODRT_MOD_FRAME_FAULT_NS);
        for (int i = 0; m && i < m->hist_n; i++) {   /* (oldest first) */
            const int at = (m->hist_at - m->hist_n + i + 2 * MODRT_HISTORY) % MODRT_HISTORY;
            put(b, "%s%.3f", i ? "," : "", m->hist_us[at] / 1000.0);
        }
        put(b, "],\"faults\":%d,\"warnings\":%d,\"lastFault\":", r.faults, m ? m->warnings_total : 0);
        put_str(b, r.last_fault);
        put(b, ",\"lastBreakdown\":");
        put_str(b, r.last_cost);
        put_slow(b, r.slow);
        ModUiCost uc;
        const int ops = m && modui_cost(m, &uc) ? (int)uc.ops : 0;
        put(b, ",\"heapBytes\":%zu,\"heapLimit\":%zu,\"gcMs\":", m ? __atomic_load_n(&m->heap.used, __ATOMIC_RELAXED) : (size_t)0,
            m ? m->heap.limit : (size_t)0);
        put_ms(b, m ? m->gc_last_ns : 0);
        put(b, ",\"gcRuns\":%d,\"subscriptions\":%d,\"ui\":{\"nodes\":%d,\"ops\":%d},\"claims\":[", m ? m->gcs_total : 0,
            m ? m->livesubs : 0, modui_nodes(m), ops);
        const char *held[16];
        const int nheld = m ? modrt_claims_held(m, held, 16) : 0;
        for (int i = 0; i < nheld; i++) {
            if (i) put(b, ",");
            put_str(b, held[i]);
        }
        /* (its native code's time: null for a mod without native code, or whose library did not start) */
        ModRtNativeStats ns;
        if (nstats && nstats(r.id, &ns)) {
            put(b, "],\"native\":{\"frameMs\":");
            put_ms(b, ns.frame_ns);
            put(b, ",\"averageMs\":");
            put_ms(b, ns.average_ns);
            put(b, ",\"maxMs\":");
            put_ms(b, ns.max_ns);
            put(b, ",\"sitesMs\":");
            put_ms(b, ns.sites_ns);
            put(b, ",\"siteCalls\":%u,\"totalMs\":", ns.site_calls);
            put_ms(b, ns.total_ns);
            put(b, ",\"on\":%s}}", ns.on ? "true" : "false");
            native_total += ns.frame_ns + ns.sites_ns;
        } else {
            put(b, "],\"native\":null}");
        }
        if (m) total += last, average += avg, running++;
        faults += r.faults;
    }
    put(b, "],\"totalMs\":");
    put_ms(b, total);
    put(b, ",\"averageMs\":");
    put_ms(b, average);
    put(b, ",\"nativeMs\":");
    put_ms(b, native_total);
    put(b, ",\"faults\":%d,\"running\":%d}", faults, running);
    return !b->bad;
}

/* ---- the natives ---- */

static ModRt *mod_of(JSContext *cx) { return (ModRt *)JS_GetContextOpaque(cx); }

/* NULL when m may make the call, else the exception (pending) */
static int allowed(ModRt *m, int permission, const char *what) {
    if (m->parent) {
        modrt_throw(m, LSAPI_E_CONTEXT, NULL, NULL, "longshot/mods %s: a worker has no mods API", what);
        return 0;
    }
    const char *name = lsapi_permissions[permission].name;
    /* (a test runner, host/modapi/testing.c, reads the log of the mod it tests: the game's test mode alone makes one) */
    if (!(m->system || m->tests) || !(m->granted >> permission & 1u)) {
        modrt_throw(m, LSAPI_E_PERMISSION, name, NULL, "longshot/mods %s needs %s, which only Longshot's built-in mods may "
                    "hold%s", what, name, m->system ? " (its manifest does not list it)" : "");
        return 0;
    }
    return 1;
}

static JSValue parsed(ModRt *m, Buf *b) {
    if (b->bad || !b->p) {
        free(b->p);
        return modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "longshot/mods: out of memory for the snapshot");
    }
    JSValue v = JS_ParseJSON(m->cx, b->p, b->n, "<longshot/mods>");
    free(b->p);
    return v;
}

static JSValue n_inspect(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    ModRt *m = mod_of(cx);
    if (!allowed(m, LSAPI_PERM_MODS_INSPECT, "inspect()")) return JS_EXCEPTION;
    /* (one a frame: the counters move only at the frame's end) */
    if (!JS_IsUndefined(m->inspect_value) && m->inspect_frame == modrt_frame_no) return JS_DupValue(cx, m->inspect_value);
    Buf b = {0};
    snapshot(&b);
    JSValue v = parsed(m, &b);
    if (JS_IsException(v)) return v;
    JS_FreeValue(cx, m->inspect_value);
    m->inspect_value = JS_DupValue(cx, v);
    m->inspect_frame = modrt_frame_no;
    return v;
}

static const char *row_arg(ModRt *m, int argc, JSValueConst *argv, const char *what, ModRtInspectRow *row);

static JSValue n_logs(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (!allowed(m, LSAPI_PERM_MODS_INSPECT, "logs()")) return JS_EXCEPTION;
    ModRtInspectRow row;
    const char *id = row_arg(m, argc, argv, "logs()", &row);
    if (!id) return JS_EXCEPTION;
    Buf b = {0};
    put(&b, "[");
    take();
    const Ring *r = ring_of(id, 0);
    for (int i = 0; r && i < r->n; i++) {   /* (oldest first) */
        const Line *l = &r->lines[(r->at - r->n + i + 2 * ring_lines()) % ring_lines()];
        put(&b, "%s{\"frame\":%lld,\"level\":\"%s\",\"text\":", i ? "," : "", (long long)l->frame, level_name(l->level));
        put_str(&b, l->text);
        put(&b, "}");
    }
    give();
    put(&b, "]");
    JS_FreeCString(cx, id);
    return parsed(m, &b);
}

/* (the control bridge's mod_logs, host/modapi/control_mods.c: any thread) mod id's last max lines (at most what its ring
   keeps), oldest first, as JSON (malloc'd; "[]" for a mod with none); NULL out of memory */
char *modinspect_lines_json(const char *id, int max) {
    Buf b = {0};
    put(&b, "[");
    take();
    const Ring *r = id ? ring_of(id, 0) : NULL;
    const int n = r ? (max > 0 && max < r->n ? max : r->n) : 0;
    for (int i = 0; i < n; i++) {
        const Line *l = &r->lines[(r->at - n + i + 2 * ring_lines()) % ring_lines()];
        put(&b, "%s{\"frame\":%lld,\"level\":\"%s\",\"text\":", i ? "," : "", (long long)l->frame, level_name(l->level));
        put_str(&b, l->text);
        put(&b, "}");
    }
    give();
    put(&b, "]");
    if (b.bad) {
        free(b.p);
        return NULL;
    }
    return b.p;
}

/* The row of the id argument: 1 with its id (to JS_FreeCString), or 0 with ArgumentError pending */
static const char *row_arg(ModRt *m, int argc, JSValueConst *argv, const char *what, ModRtInspectRow *row) {
    const char *id = argc > 0 && JS_IsString(argv[0]) ? JS_ToCString(m->cx, argv[0]) : NULL;
    if (!id) {
        modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/mods %s: argument 1 must be a mod's id", what);
        return NULL;
    }
    char version[24], note[400];
    for (int k = 0; modrt_inspect_row(k, row, version, sizeof version, note, sizeof note); k++)
        if (!strcmp(row->id, id)) return id;
    modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/mods %s: \"%s\" is no mod of this game's", what, id);
    JS_FreeCString(m->cx, id);
    return NULL;
}

static JSValue n_restart(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (!allowed(m, LSAPI_PERM_MODS_CONTROL, "restart()")) return JS_EXCEPTION;
    ModRtInspectRow row;
    const char *id = row_arg(m, argc, argv, "restart()", &row);
    if (!id) return JS_EXCEPTION;
    const int ok = row.can_restart && modrt_restart(id);
    if (ok) hos_log_at(MODRT_LOG_INFO, "script runtime: %s: starting again (asked by %s)", id, m->id);
    JS_FreeCString(cx, id);
    return JS_NewBool(cx, ok);
}

static JSValue n_set_enabled(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (!allowed(m, LSAPI_PERM_MODS_CONTROL, "setEnabled()")) return JS_EXCEPTION;
    if (argc < 2 || !JS_IsBool(argv[1]))
        return modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/mods setEnabled(): argument 2 must be true or false");
    ModRtInspectRow row;
    const char *id = row_arg(m, argc, argv, "setEnabled()", &row);
    if (!id) return JS_EXCEPTION;
    const int on = JS_ToBool(cx, argv[1]);
    int ok = 0;
    if (!on && row.required) hos_log_at(MODRT_LOG_INFO, "mods: %s asked to switch %s off: it is required", m->id, id);
    else ok = modrt_control_set(id, on) == 1;   /* (host/mods.c: as the Mods tab's switch, kept in mods.json) */
    if (ok) hos_log_at(MODRT_LOG_INFO, "mods: %s switched %s %s", m->id, id, on ? "on" : "off");
    JS_FreeCString(cx, id);
    return JS_NewBool(cx, ok);
}

static JSValue n_reload(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (!allowed(m, LSAPI_PERM_MODS_CONTROL, "reload()")) return JS_EXCEPTION;
    ModRtInspectRow row;
    const char *id = row_arg(m, argc, argv, "reload()", &row);
    if (!id) return JS_EXCEPTION;
    const int ok = row.can_reload && modrt_dev_request(id);   /* (dev mode, a folder mod: host/modapi/dev.c) */
    JS_FreeCString(cx, id);
    return JS_NewBool(cx, ok);
}

int modinspect_define(ModRt *m, JSValueConst native) {
    static const struct {
        const char *name;
        JSCFunction *fn;
        int length;
    } fns[] = {
        {"inspect", n_inspect, 0}, {"logs", n_logs, 1}, {"restart", n_restart, 1}, {"setEnabled", n_set_enabled, 2},
        {"reload", n_reload, 1},
    };
    for (size_t i = 0; i < sizeof fns / sizeof *fns; i++)
        if (JS_DefinePropertyValueStr(m->cx, native, fns[i].name, JS_NewCFunction(m->cx, fns[i].fn, fns[i].name, fns[i].length),
                                      JS_PROP_ENUMERABLE) < 0)
            return 0;
    return 1;
}
