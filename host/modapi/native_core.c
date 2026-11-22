/* Native source mods' loader and registry: native_core.h says what is here. */
#include "native_core.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../hos_mem_part.h"
#include "../mod_json.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

typedef struct {
    LsnFrameFn fn;
    void *user;
} FrameCb;
typedef struct {
    LsnShutdownFn fn;
    void *user;
} ShutdownCb;
typedef struct {
    char name[LSN_CORE_NAME];
    LsnFn fn;
    void *user;
} Fn;

struct LsnMod {
    char id[136];
    char dir[1024];
    void *lib;
    LsnMainFn main;
    uint32_t built_for;      /* the LSN_API_VERSION its entry answered */
    int registering, started;
    int enabled;             /* (__atomic) its switch: callbacks are called only while it is on */
    FrameCb points[2][LSN_CORE_CALLBACKS];
    int npoints[2];
    ShutdownCb shutdowns[LSN_CORE_CALLBACKS];
    int nshutdowns;
    Fn fns[LSN_CORE_FNS];
    int nfns;
    int64_t frame_ns, warned_at;   /* (__atomic warned_at: site callbacks warn from the game's threads) */
    int64_t log_window;
    int log_lines, log_dropped;
    int storage;                   /* its manifest asks for storage (lsn_core_allow_storage) */
    /* its time: the frame's main-thread CPU time is frame_ns; the sites' (__atomic, any thread) since the last frame point */
    int64_t sites_acc;
    uint32_t site_calls_acc;
    int64_t hist_ns[LSN_CORE_HISTORY], hist_t[LSN_CORE_HISTORY];
    int hist_at, hist_n;
    LsnCoreStats stats;            /* (under stats_lock: published at each frame point, read by any thread) */
};

static LsnMod *mods[LSN_CORE_MODS];
static int nmods, shut_down;
static char stats_lock;
static LsnCoreStorage store;

/* ---- the library ---- */

static int say(char *why, size_t cap, const char *fmt, ...) {
    if (why && cap) {
        va_list a;
        va_start(a, fmt);
        vsnprintf(why, cap, fmt, a);
        va_end(a);
    }
    return 0;
}

static void *lib_open(const char *path, char *err, size_t cap) {
#ifdef _WIN32
    /* (a UTF-8 path made wide: never the ANSI code page, docs/dev/standards.md) */
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    wchar_t *w = n > 0 ? (wchar_t *)malloc(sizeof *w * (size_t)n) : NULL;
    if (!w || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, w, n)) {
        free(w);
        say(err, cap, "its path is not UTF-8 text");
        return NULL;
    }
    for (wchar_t *c = w; *c; c++)
        if (*c == L'/') *c = L'\\';   /* (LoadLibraryExW takes no '/' with LOAD_WITH_ALTERED_SEARCH_PATH) */
    HMODULE h = LoadLibraryExW(w, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    free(w);
    if (!h) say(err, cap, "Windows error %lu", (unsigned long)GetLastError());
    return (void *)h;
#else
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) say(err, cap, "%s", dlerror());
    return h;
#endif
}

static void *lib_sym(void *lib, const char *name) {
#ifdef _WIN32
    return (void *)GetProcAddress((HMODULE)lib, name);
#else
    return dlsym(lib, name);
#endif
}

static void lib_close(void *lib) {
#ifdef _WIN32
    FreeLibrary((HMODULE)lib);
#else
    dlclose(lib);
#endif
}

LsnMod *lsn_core_open(const char *id, const char *dir, const char *lib, char *why, size_t cap) {
    if (!id || !*id || strlen(id) >= sizeof mods[0]->id || !lib) return say(why, cap, "no id or library"), NULL;
    if (nmods >= LSN_CORE_MODS) return say(why, cap, "more than %d native mods", LSN_CORE_MODS), NULL;
    if (lsn_core_find(id)) return say(why, cap, "a native mod of this id is loaded already"), NULL;
    char err[300];
    void *h = lib_open(lib, err, sizeof err);
    if (!h) return say(why, cap, "its library %s cannot be loaded: %s", lib, err), NULL;
    LsnMainFn main_fn;
    void *sym = lib_sym(h, LSN_ENTRY_NAME);
    memcpy(&main_fn, &sym, sizeof main_fn);
    if (!sym) {
        lib_close(h);
        return say(why, cap, "its library has no %s (LSN_MOD_MAIN defines it)", LSN_ENTRY_NAME), NULL;
    }
    /* (the entry asked first, with nothing: LSN_MOD_MAIN answers the version it was built against before any of the mod's
       own code runs. A mod of another major, or a newer minor, is refused here: its code expects a table this game has not) */
    const int v = main_fn(NULL, NULL);
    const uint32_t major = (uint32_t)v >> 16, minor = (uint32_t)v & 0xffffu;
    if (v <= 0 || major != LSN_API_VERSION_MAJOR || minor > LSN_API_VERSION_MINOR) {
        lib_close(h);
        if (v <= 0) return say(why, cap, "its entry does not say which native API it was built for (LSN_MOD_MAIN does)"), NULL;
        return say(why, cap, "it was built for native API %u.%u, and this Longshot has %u.%u%s", major, minor,
                   LSN_API_VERSION_MAJOR, LSN_API_VERSION_MINOR, major > LSN_API_VERSION_MAJOR || minor > LSN_API_VERSION_MINOR
                   ? ": it needs a newer Longshot" : ": it needs rebuilding against this one's header"), NULL;
    }
    LsnMod *m = (LsnMod *)calloc(1, sizeof *m);
    if (!m) {
        lib_close(h);
        return say(why, cap, "out of memory"), NULL;
    }
    snprintf(m->id, sizeof m->id, "%s", id);
    snprintf(m->dir, sizeof m->dir, "%s", dir ? dir : "");
    m->lib = h, m->main = main_fn, m->built_for = (uint32_t)v;
    m->enabled = 1;
    mods[nmods++] = m;
    return m;
}

int lsn_core_start(LsnMod *m, const LsnApi *api, char *why, size_t cap) {
    if (!m || !api || m->started) return say(why, cap, "started already");
    m->registering = 1;
    const int64_t t0 = modrt_cpu_ns();
    const int r = m->main(api, m);
    m->registering = 0;
    const int64_t ns = modrt_cpu_ns() - t0;
    m->frame_ns += ns;   /* (counted into its first frame) */
    lsn_core_timed(m, ns, "its entry");
    if (r != LSN_OK) {   /* (what it registered is dropped: a mod whose entry failed is never called) */
        m->npoints[0] = m->npoints[1] = m->nshutdowns = m->nfns = 0;
        return say(why, cap, r == LSN_E_VERSION ? "its entry refused this Longshot's table (built against a newer header)"
                                                : "its entry returned %d", r);
    }
    m->started = 1;
    return 1;
}

int lsn_core_count(void) { return nmods; }
LsnMod *lsn_core_at(int i) { return i >= 0 && i < nmods ? mods[i] : NULL; }
LsnMod *lsn_core_find(const char *id) {
    for (int i = 0; id && i < nmods; i++)
        if (!strcmp(mods[i]->id, id)) return mods[i];
    return NULL;
}
const char *lsn_core_id(const LsnMod *m) { return m ? m->id : ""; }
int lsn_core_started(const LsnMod *m) { return m && m->started; }
int lsn_core_enabled(const LsnMod *m) { return m && m->started && __atomic_load_n(&m->enabled, __ATOMIC_ACQUIRE); }
void lsn_core_set_enabled(LsnMod *m, int on) {
    if (m) __atomic_store_n(&m->enabled, on != 0, __ATOMIC_RELEASE);
}
int lsn_core_registering(const LsnMod *m) { return m && m->registering; }

/* ---- time ---- */

void lsn_core_timed(LsnMod *m, int64_t ns, const char *what) {
    if (!m || ns <= LSN_CORE_CALLBACK_WARN_NS) return;
    const int64_t now = hos_now_ns(), was = __atomic_load_n(&m->warned_at, __ATOMIC_RELAXED);
    if (was && now - was < LSN_CORE_WARN_EVERY_NS) return;
    if (!__atomic_compare_exchange_n(&m->warned_at, (int64_t *)&was, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
    hos_log_at(LSN_LOG_WARN, "mod runtime: %s: native code ran %.1f ms in %s, past the %.0f ms a script callback may (native "
               "code cannot be stopped: the game waited)", m->id, (double)ns / 1e6, what, LSN_CORE_CALLBACK_WARN_NS / 1e6);
}

void lsn_core_site_timed(LsnMod *m, int64_t ns, const char *what) {
    if (!m) return;
    __atomic_add_fetch(&m->sites_acc, ns > 0 ? ns : 0, __ATOMIC_RELAXED);
    __atomic_add_fetch(&m->site_calls_acc, 1u, __ATOMIC_RELAXED);
    lsn_core_timed(m, ns, what);
}

/* The frame that ended (the frame point that starts the next): its main-thread time and its sites' published. Main thread */
static void publish(LsnMod *m) {
    const int64_t now = hos_now_ns(), sites = __atomic_exchange_n(&m->sites_acc, 0, __ATOMIC_RELAXED);
    const uint32_t calls = __atomic_exchange_n(&m->site_calls_acc, 0u, __ATOMIC_RELAXED);
    m->hist_ns[m->hist_at] = m->frame_ns, m->hist_t[m->hist_at] = now;
    m->hist_at = (m->hist_at + 1) % LSN_CORE_HISTORY;
    if (m->hist_n < LSN_CORE_HISTORY) m->hist_n++;
    int64_t sum = 0;
    int k = 0;
    for (; k < m->hist_n; k++) {
        const int at = (m->hist_at - 1 - k + 2 * LSN_CORE_HISTORY) % LSN_CORE_HISTORY;
        if (now - m->hist_t[at] >= 1000000000LL) break;
        sum += m->hist_ns[at];
    }
    while (__atomic_test_and_set(&stats_lock, __ATOMIC_ACQUIRE)) {}
    LsnCoreStats *st = &m->stats;
    st->frame_ns = m->frame_ns, st->average_ns = k ? sum / k : 0;
    if (m->frame_ns > st->max_ns) st->max_ns = m->frame_ns;
    st->sites_ns = sites, st->site_calls = calls;
    st->total_ns += m->frame_ns + sites;
    st->frames++;
    __atomic_clear(&stats_lock, __ATOMIC_RELEASE);
}

int lsn_core_stats(const LsnMod *m, LsnCoreStats *out) {
    if (!m || !out) return 0;
    while (__atomic_test_and_set(&stats_lock, __ATOMIC_ACQUIRE)) {}
    *out = m->stats;
    __atomic_clear(&stats_lock, __ATOMIC_RELEASE);
    return 1;
}

/* ---- the table's own members ---- */

static const char *api_mod_id(LsnMod *self) { return self ? self->id : ""; }
static const char *api_mod_dir(LsnMod *self) { return self ? self->dir : ""; }

static void api_log(LsnMod *self, int level, const char *fmt, ...) {
    if (!self || !fmt) return;
    if (level < LSN_LOG_ERROR || level > LSN_LOG_DEBUG) level = LSN_LOG_INFO;
    /* (100 lines a second, the rest dropped and counted, as a script's log: the count is told when the second is over) */
    const int64_t now = hos_now_ns();
    if (now - self->log_window >= 1000000000LL) {
        if (self->log_dropped)
            hos_log_at(LSN_LOG_WARN, "mod runtime: %s: %d log lines dropped in a second (at most %d)", self->id,
                       self->log_dropped, LSN_CORE_LOG_LINES);
        self->log_window = now, self->log_lines = 0, self->log_dropped = 0;
    }
    if (++self->log_lines > LSN_CORE_LOG_LINES) {
        self->log_dropped++;
        return;
    }
    char line[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    for (char *p = line; *p; p++)
        if (*p == '\n' || *p == '\r') *p = ' ';   /* (one line a call: a mod cannot forge another's) */
    hos_log_at(level, "mod runtime: %s: %s", self->id, line);
}

static LsnStatus add_point(LsnMod *self, int point, LsnFrameFn fn, void *user) {
    if (!self || !fn) return LSN_E_ARGUMENT;
    if (!self->registering) return LSN_E_STATE;
    if (self->npoints[point] >= LSN_CORE_CALLBACKS) return LSN_E_LIMIT;
    self->points[point][self->npoints[point]++] = (FrameCb){fn, user};
    return LSN_OK;
}
static LsnStatus api_on_frame(LsnMod *self, LsnFrameFn fn, void *user) { return add_point(self, LSN_POINT_FRAME, fn, user); }
static LsnStatus api_on_update(LsnMod *self, LsnFrameFn fn, void *user) { return add_point(self, LSN_POINT_UPDATE, fn, user); }
static LsnStatus api_on_shutdown(LsnMod *self, LsnShutdownFn fn, void *user) {
    if (!self || !fn) return LSN_E_ARGUMENT;
    if (!self->registering) return LSN_E_STATE;
    if (self->nshutdowns >= LSN_CORE_CALLBACKS) return LSN_E_LIMIT;
    self->shutdowns[self->nshutdowns++] = (ShutdownCb){fn, user};
    return LSN_OK;
}

static int fn_name_ok(const char *s) {
    size_t n = 0;
    for (; s[n]; n++)
        if (!((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= 'A' && s[n] <= 'Z') || (s[n] >= '0' && s[n] <= '9') || s[n] == '_' ||
              s[n] == '.') || n + 1 >= LSN_CORE_NAME)
            return 0;
    return n > 0;
}

static Fn *fn_of(LsnMod *m, const char *name, size_t len) {
    for (int i = 0; i < m->nfns; i++)
        if (strlen(m->fns[i].name) == len && !memcmp(m->fns[i].name, name, len)) return &m->fns[i];
    return NULL;
}

static LsnStatus api_export_fn(LsnMod *self, const char *name, LsnFn fn, void *user) {
    if (!self || !name || !fn || !fn_name_ok(name)) return LSN_E_ARGUMENT;
    if (!self->registering) return LSN_E_STATE;
    if (fn_of(self, name, strlen(name))) return LSN_E_TAKEN;
    if (self->nfns >= LSN_CORE_FNS) return LSN_E_LIMIT;
    Fn *f = &self->fns[self->nfns++];
    snprintf(f->name, sizeof f->name, "%s", name);
    f->fn = fn, f->user = user;
    return LSN_OK;
}

/* ---- guest memory ---- */

LsnStatus lsn_core_mem_check(uint64_t addr, uint64_t len, int write) {
    uint64_t end;
    if (!len || __builtin_add_overflow(addr, len, &end)) return LSN_E_RANGE;   /* (empty, or wrapping past 2^64) */
    const int part = hos_mem_part(addr, len);
    if (part == HOS_MEM_PART_NONE || part == HOS_MEM_PART_SYSTEM) return LSN_E_RANGE;
    if (write && (part == HOS_MEM_PART_CODE || part == HOS_MEM_PART_READ_ONLY)) return LSN_E_RANGE;
    return LSN_OK;
}

static LsnStatus api_mem_read(LsnMod *self, uint64_t addr, void *dst, uint64_t len) {
    if (!self || !dst) return LSN_E_ARGUMENT;
    const LsnStatus st = lsn_core_mem_check(addr, len, 0);
    if (st == LSN_OK && !hos_mem_copy_out(addr, dst, len)) return LSN_E_RANGE;   /* (a page with no memory behind it now) */
    return st;
}

static LsnStatus api_mem_write(LsnMod *self, uint64_t addr, const void *src, uint64_t len) {
    if (!self || !src) return LSN_E_ARGUMENT;
    const LsnStatus st = lsn_core_mem_check(addr, len, 1);
    if (st == LSN_OK && !hos_mem_copy_in(addr, src, len)) return LSN_E_RANGE;
    return st;
}

/* ---- storage (1.1) ---- */

void lsn_core_storage(const LsnCoreStorage *s) {
    if (s) store = *s;
    else memset(&store, 0, sizeof store);
}
void lsn_core_allow_storage(LsnMod *m, int on) {
    if (m) m->storage = on != 0;
}

static int utf8_ok(const unsigned char *s, size_t n);

/* The checks of both calls: LSN_OK, or why not */
static LsnStatus storage_args(LsnMod *self, int scope, const char *key) {
    if (!self || !key) return LSN_E_ARGUMENT;
    const size_t n = strlen(key);
    if (scope < LSN_STORAGE_GLOBAL || scope > LSN_STORAGE_SAVE || !n || n > LSN_STORAGE_KEY_MAX ||
        !utf8_ok((const unsigned char *)key, n))
        return LSN_E_ARGUMENT;
    if (!self->storage) return LSN_E_DENIED;
    if (!store.get || !store.set) return LSN_E_STATE;
    return LSN_OK;
}

static LsnStatus api_storage_get(LsnMod *self, int scope, const char *key, char *out, size_t cap, size_t *need) {
    LsnStatus st = storage_args(self, scope, key);
    if (st != LSN_OK) return st;
    char *json = NULL;
    st = store.get(self->id, scope, key, &json);
    if (st != LSN_OK) {
        free(json);
        return st;
    }
    const size_t n = json ? strlen(json) : 0;
    if (need) *need = n + 1;
    if (!json || !out || cap < n + 1) {
        free(json);
        return json ? LSN_E_LIMIT : LSN_E_UNKNOWN;
    }
    memcpy(out, json, n + 1);
    free(json);
    return LSN_OK;
}

static LsnStatus api_storage_set(LsnMod *self, int scope, const char *key, const char *json) {
    LsnStatus st = storage_args(self, scope, key);
    if (st != LSN_OK) return st;
    if (json) {   /* (JSON text, one value: what the script's store would hold. "null" takes the key out, as there) */
        const size_t n = strlen(json);
        char why[120];
        if (n > LSN_STORAGE_VALUE_MAX) return LSN_E_LIMIT;
        ModJson *v = mod_json_parse_members(json, n, LSN_ITEMS_MAX, why, sizeof why);
        if (!v) return LSN_E_ARGUMENT;
        const int is_null = v->type == MOD_JSON_NULL;
        mod_json_free(v);
        if (is_null) json = NULL;
    }
    return store.set(self->id, scope, key, json);
}

/* (1.2) the script mod whose call runs now (lsn_core_call), NULL outside one: main thread */
static const char *calling;
static const char *api_call_caller(LsnMod *self) {
    (void)self;
    return calling;
}

void lsn_core_api_base(LsnApi *t) {
    t->version = LSN_API_VERSION;
    t->size = (uint32_t)sizeof *t;
    t->mod_id = api_mod_id;
    t->mod_dir = api_mod_dir;
    t->log = api_log;
    t->on_frame = api_on_frame;
    t->on_update = api_on_update;
    t->on_shutdown = api_on_shutdown;
    t->export_fn = api_export_fn;
    t->mem_read = api_mem_read;
    t->mem_write = api_mem_write;
    t->storage_get = api_storage_get;
    t->storage_set = api_storage_set;
    t->call_caller = api_call_caller;
}

/* ---- calling ---- */

void lsn_core_tick(int point, int64_t frame, double dt) {
    if (point != LSN_POINT_FRAME && point != LSN_POINT_UPDATE) return;
    const LsnFrame f = {frame, dt};
    for (int i = 0; i < nmods; i++) {
        LsnMod *m = mods[i];
        if (point == LSN_POINT_FRAME) {
            if (m->started) publish(m);   /* (the frame before: its frame, update and calls, its sites) */
            m->frame_ns = 0;
        }
        if (!lsn_core_enabled(m)) continue;
        for (int k = 0; k < m->npoints[point]; k++) {
            const int64_t t0 = modrt_cpu_ns();
            m->points[point][k].fn(m->points[point][k].user, &f);
            const int64_t ns = modrt_cpu_ns() - t0;
            m->frame_ns += ns;
            lsn_core_timed(m, ns, point == LSN_POINT_FRAME ? "its frame callback" : "its update callback");
        }
        if (point == LSN_POINT_UPDATE && m->frame_ns > LSN_CORE_FRAME_WARN_NS) {
            const int64_t now = hos_now_ns();
            if (!m->warned_at || now - m->warned_at >= LSN_CORE_WARN_EVERY_NS) {
                m->warned_at = now;
                hos_log_at(LSN_LOG_WARN, "mod runtime: %s: native code ran %.1f ms in a frame, past the %.0f ms a mod's "
                           "scripts may", m->id, (double)m->frame_ns / 1e6, LSN_CORE_FRAME_WARN_NS / 1e6);
            }
        }
    }
}

void lsn_core_shutdown(void) {
    if (shut_down++) return;
    for (int i = 0; i < nmods; i++) {   /* (a mod turned off in the game is told too: it may have files to close) */
        LsnMod *m = mods[i];
        if (!m->started) continue;
        for (int k = 0; k < m->nshutdowns; k++) m->shutdowns[k].fn(m->shutdowns[k].user);
    }
}

/* ---- values ---- */

static int utf8_ok(const unsigned char *s, size_t n) {
    for (size_t i = 0; i < n;) {
        const unsigned c = s[i];
        size_t k;
        uint32_t cp;
        if (c < 0x80) {
            if (!c) return 0;   /* (a NUL: strings are C strings on the mod's side) */
            i++;
            continue;
        }
        if (c >= 0xc2 && c <= 0xdf) k = 1, cp = c & 0x1f;
        else if (c >= 0xe0 && c <= 0xef) k = 2, cp = c & 0x0f;
        else if (c >= 0xf0 && c <= 0xf4) k = 3, cp = c & 0x07;
        else return 0;
        if (n - i <= k) return 0;
        for (size_t j = 1; j <= k; j++) {
            if ((s[i + j] & 0xc0) != 0x80) return 0;
            cp = cp << 6 | (s[i + j] & 0x3f);
        }
        if ((k == 2 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) || (k == 3 && (cp < 0x10000 || cp > 0x10ffff)))
            return 0;
        i += k + 1;
    }
    return 1;
}

typedef struct {
    char *p;
    size_t n, cap, limit;
    long items;
    char *why;
    size_t why_cap;
} Out;

static int put(Out *o, const char *s, size_t n) {
    if (o->n + n > o->limit) return say(o->why, o->why_cap, "its result is over %zu bytes as JSON", o->limit);
    if (o->n + n + 1 > o->cap) {
        size_t c = o->cap ? o->cap : 256;
        while (c < o->n + n + 1) c *= 2;
        char *g = (char *)realloc(o->p, c);
        if (!g) return say(o->why, o->why_cap, "out of memory");
        o->p = g, o->cap = c;
    }
    memcpy(o->p + o->n, s, n);
    o->n += n;
    o->p[o->n] = 0;
    return 1;
}

static int put_value(Out *o, const LsnValue *v, int depth) {
    char num[40];
    switch (v->type) {
    case LSN_NULL: return put(o, "null", 4);
    case LSN_BOOL: return v->u.b ? put(o, "true", 4) : put(o, "false", 5);
    case LSN_NUMBER:
        if (!isfinite(v->u.n)) return say(o->why, o->why_cap, "a number that is not finite (JSON has none)");
        snprintf(num, sizeof num, "%.17g", v->u.n == 0 ? 0.0 : v->u.n);
        return put(o, num, strlen(num));
    case LSN_STRING: {
        if (v->len > LSN_STRING_MAX || (v->len && !v->u.s))
            return say(o->why, o->why_cap, "a string of %u bytes (at most %u)", v->len, LSN_STRING_MAX);
        const unsigned char *s = (const unsigned char *)v->u.s;
        if (v->len && !utf8_ok(s, v->len)) return say(o->why, o->why_cap, "a string that is not UTF-8 text (or holds a NUL)");
        if (!put(o, "\"", 1)) return 0;
        for (uint32_t i = 0; i < v->len; i++) {
            char esc[8];
            if (s[i] == '"' || s[i] == '\\') esc[0] = '\\', esc[1] = (char)s[i], esc[2] = 0;
            else if (s[i] < 0x20) snprintf(esc, sizeof esc, "\\u%04x", s[i]);
            else esc[0] = (char)s[i], esc[1] = 0;
            if (!put(o, esc, strlen(esc))) return 0;
        }
        return put(o, "\"", 1);
    }
    case LSN_ARRAY:
        if (depth >= LSN_VALUE_DEPTH) return say(o->why, o->why_cap, "arrays more than %d deep", LSN_VALUE_DEPTH);
        if ((o->items += v->len) > LSN_ITEMS_MAX) return say(o->why, o->why_cap, "more than %d items", LSN_ITEMS_MAX);
        if (v->len && !v->u.items) return say(o->why, o->why_cap, "an array of %u items with none given", v->len);
        if (!put(o, "[", 1)) return 0;
        for (uint32_t i = 0; i < v->len; i++)
            if ((i && !put(o, ",", 1)) || !put_value(o, &v->u.items[i], depth + 1)) return 0;
        return put(o, "]", 1);
    }
    return say(o->why, o->why_cap, "a value of type %d (LsnType has 0 to 4)", (int)v->type);
}

int lsn_value_json(const LsnValue *v, char **out, size_t *len, size_t limit, char *why, size_t cap) {
    Out o = {NULL, 0, 0, limit, 0, why, cap};
    if (!put_value(&o, v, 0)) {
        free(o.p);
        return 0;
    }
    *out = o.p, *len = o.n;
    return 1;
}

/* A JSON tree as values (strings point into the tree): items from the pool. 1, or 0 with why */
typedef struct {
    LsnValue *pool;
    size_t used, cap;
} Pool;

static int from_json(const ModJson *j, LsnValue *v, Pool *p, int depth, char *why, size_t cap) {
    memset(v, 0, sizeof *v);
    switch (j->type) {
    case MOD_JSON_NULL: v->type = LSN_NULL; return 1;
    case MOD_JSON_FALSE: case MOD_JSON_TRUE: v->type = LSN_BOOL, v->u.b = j->type == MOD_JSON_TRUE; return 1;
    case MOD_JSON_NUMBER: v->type = LSN_NUMBER, v->u.n = j->num; return 1;
    case MOD_JSON_STRING: {
        const size_t n = strlen(j->str);
        if (n > LSN_STRING_MAX) return say(why, cap, "a string of %zu bytes (at most %u)", n, LSN_STRING_MAX);
        v->type = LSN_STRING, v->len = (uint32_t)n, v->u.s = j->str;
        return 1;
    }
    case MOD_JSON_ARRAY: {
        if (depth >= LSN_VALUE_DEPTH) return say(why, cap, "arrays more than %d deep", LSN_VALUE_DEPTH);
        if (p->used + (size_t)j->count > p->cap) return say(why, cap, "more than %d items", LSN_ITEMS_MAX);
        LsnValue *items = p->pool + p->used;
        p->used += (size_t)j->count;
        int i = 0;
        for (const ModJson *c = j->child; c; c = c->next, i++)
            if (!from_json(c, &items[i], p, depth + 1, why, cap)) return 0;
        v->type = LSN_ARRAY, v->len = (uint32_t)j->count, v->u.items = items;
        return 1;
    }
    case MOD_JSON_OBJECT: return say(why, cap, "an object (native functions take null, booleans, numbers, strings and arrays)");
    }
    return say(why, cap, "not a value");
}

static size_t items_of(const ModJson *j) {
    size_t n = 0;
    if (j->type == MOD_JSON_ARRAY)
        for (const ModJson *c = j->child; c; c = c->next) n += 1 + items_of(c);
    return n;
}

LsnStatus lsn_core_call(const char *mod_id, const char *name, const char *args_json, size_t args_len, char **result_json,
                        size_t *result_len, char *why, size_t cap, const char *caller) {
    *result_json = NULL, *result_len = 0;
    LsnMod *m = lsn_core_find(mod_id);
    if (!m || !m->started) return say(why, cap, "no native mod %s runs", mod_id), LSN_E_UNKNOWN;
    if (!lsn_core_enabled(m)) return say(why, cap, "the native mod %s is turned off", mod_id), LSN_E_UNKNOWN;
    Fn *f = name ? fn_of(m, name, strlen(name)) : NULL;
    if (!f) return say(why, cap, "%s exports no native function \"%.64s\"", mod_id, name ? name : ""), LSN_E_UNKNOWN;
    char jwhy[160];
    ModJson *root = mod_json_parse(args_json, args_len, jwhy, sizeof jwhy);
    if (!root || root->type != MOD_JSON_ARRAY || root->count > LSN_ARGS_MAX) {
        mod_json_free(root);
        if (root) return say(why, cap, "the arguments are an array of at most %d values", LSN_ARGS_MAX), LSN_E_ARGUMENT;
        return say(why, cap, "the arguments are not JSON: %s", jwhy), LSN_E_ARGUMENT;
    }
    const size_t nitems = items_of(root);
    if (nitems > LSN_ITEMS_MAX) {
        mod_json_free(root);
        return say(why, cap, "the arguments hold more than %d items", LSN_ITEMS_MAX), LSN_E_ARGUMENT;
    }
    Pool p = {(LsnValue *)calloc(nitems + 1, sizeof(LsnValue)), 0, nitems};
    LsnValue args;
    if (!p.pool || !from_json(root, &args, &p, 0, jwhy, sizeof jwhy)) {
        free(p.pool);
        mod_json_free(root);
        return say(why, cap, "%s", p.pool ? jwhy : "out of memory"), p.pool ? LSN_E_ARGUMENT : LSN_E_LIMIT;
    }
    LsnValue result;
    memset(&result, 0, sizeof result);
    const int64_t t0 = modrt_cpu_ns();
    const char *outer = calling;   /* (a call inside a call: a native function's own script run again cannot happen yet) */
    calling = caller;
    const LsnStatus st = f->fn(f->user, args.u.items, args.len, &result);
    calling = outer;
    const int64_t ns = modrt_cpu_ns() - t0;
    m->frame_ns += ns;
    char what[LSN_CORE_NAME + 32];
    snprintf(what, sizeof what, "its function %s", f->name);
    lsn_core_timed(m, ns, what);
    /* (the result copied now, before anything else of the mod's runs: it may point into the mod's own memory) */
    char rwhy[200];
    char *text = NULL;
    size_t len = 0;
    const int ok = lsn_value_json(&result, &text, &len, LSN_CORE_RESULT_MAX, rwhy, sizeof rwhy);
    free(p.pool);
    mod_json_free(root);
    if (st != LSN_OK) {
        if (ok && result.type == LSN_STRING && result.len)
            say(why, cap, "%s's %s failed: %.*s", mod_id, f->name, (int)(result.len > 200 ? 200 : result.len), result.u.s);
        else say(why, cap, "%s's %s failed (%d)", mod_id, f->name, (int)st);
        free(text);
        return LSN_E_FAILED;
    }
    if (!ok) {
        say(why, cap, "%s's %s returned what is not a value: %s", mod_id, f->name, rwhy);
        return strstr(rwhy, "bytes as JSON") ? LSN_E_LIMIT : LSN_E_FAILED;
    }
    *result_json = text, *result_len = len;
    return LSN_OK;
}
