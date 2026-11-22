/* longshot/hooks: a mod's own hook sites, the unsafe tier (Modding API spec 8.2, 8.3; plan M11; assets/modding/docs/unsafe.md).

   A mod declares its sites in its sites.toml; the build resolves them like the engine's and gives each built one a slot of
   the host's (nx2/mod_sites.py, host/game/modsites.h), and says what it did in mod_sites.txt in the game folder: a line a
   site (mod, hash, site, slot, thread, shape, at, can_return, rule, args, note), and a line "*" for a mod left out whole.
   modrt_sites_read reads that list once at the start (host/mods.c, only when a manifest mod has a sites.toml), bounded: a
   line that does not follow the format is left out, and so is its mod. A mod's sites count as built only when every one of
   them has a slot and the list's hash is the mod's code hash now (the sites.toml the player accepted is the one built in):
   host/mods.c holds a mod back whole otherwise ("waits for a build", or "not available for your game version").

   Who may run where (docs/dev/reference/hooks.md, who may change the outcome; the decision of 2026-11-19), kept by the one
   handler every slot calls (visit, on the thread that reached the site):

     a serial site reached on the game's main thread: its listener runs there and then, inside the game's code, under the
       callback budget, unless a mod's script is running already (a host call of a script's that reached the site: the visit
       is counted as missed, the site answers 0). An event gets a frozen object of the site's named arguments; a filter a
       sealed draft, whose fields are read back after it returns (a value of the wrong type is a fault, and nothing is
       written) and written back into the registers, and whose answer (true or false) is the site's, for the forms that ask;
     a worker site, or a serial one reached on any other thread: the visit's arguments are recorded (at most HOOKS_RING a
       frame, the rest counted and dropped) and told to the listener at the next frame's serial point (modrt_hooks_frame,
       after the actors' events), frozen; the site answers 0 and changes nothing;
     a data rule (mul_f32, scale_f32): no listener; setValue stores the factor its slot's value holds, which the game's C
       reads on any thread. 0 is off, and the mod's stop sets it back.

   A slot is on only while its mod listens (a byte the hook loads), so a built site nobody listens to costs what a dormant
   engine site does. 64-bit integers cross as BigInt, pointers as numbers (guest addresses are below 2^39). */
#include "modrt_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/modsites.h"
#include "game/phases.h"

#define HOOKS_ROWS 320          /* the list's site lines kept (the slots are 256; a few more for the refused) */
#define HOOKS_LIST_MAX (1u << 20)
#define HOOKS_RING 256          /* visits recorded a frame */
#define HOOKS_NAME 64

enum { SHAPE_EVENT, SHAPE_FILTER, SHAPE_DATA };

typedef struct {
    char mod[160];
    char hash[80];   /* (the code's hash: "sha256:<64 hex>", host/mods.c code_hash) */
    char name[HOOKS_NAME];      /* "*": the whole mod left out */
    int slot;                   /* -1: not built */
    int worker;
    int shape;
    int answers;                /* its form reads the answer: can_return, branch, allow */
    int nargs;
    HosModsiteArg args[HOS_MODSITE_ARGS];
    char argname[HOS_MODSITE_ARGS][32];
    char note[240];
} Row;

static Row *rows;
static int nrows, read_done;
static int16_t row_at[HOS_MODSITES];   /* (each slot's row + 1, 0 none: the visits look it up on the game's threads) */

typedef struct {
    ModRt *mod;
    uint32_t cb;
} Listener;
static Listener listeners[HOS_MODSITES];
static int nlisteners, handler_set;
static uint32_t missed[HOS_MODSITES];   /* (main thread) a serial visit made while a script ran */

static HosModsiteVisit ring[HOOKS_RING];
static int nring;
static uint32_t dropped;
static char ring_lock;   /* (any thread: the game's) */

static void lock(void) {
    while (__atomic_test_and_set(&ring_lock, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&ring_lock, __ATOMIC_RELAXED)) {
        }
}
static void unlock(void) { __atomic_clear(&ring_lock, __ATOMIC_RELEASE); }

/* ---- the list ---- */

static int arg_type(const char *t) {
    static const char *const names[] = {"ptr", "u64", "i64", "u32", "i32", "u16", "i16", "u8", "i8", "bool", "f32", "f64"};
    for (int i = 0; i < (int)(sizeof names / sizeof *names); i++)
        if (!strcmp(t, names[i])) return i;
    return -1;
}

/* "x19:ptr:anim": its register, number, type and name; 0 when it is not one nx2/hooks.py allows */
static int parse_arg(const char *s, size_t n, HosModsiteArg *a, char *name, size_t name_cap) {
    char buf[64];
    if (n == 0 || n >= sizeof buf) return 0;
    memcpy(buf, s, n);
    buf[n] = 0;
    char *c1 = strchr(buf, ':'), *c2 = c1 ? strchr(c1 + 1, ':') : NULL;
    if (!c1 || !c2 || strchr(c2 + 1, ':')) return 0;
    *c1 = *c2 = 0;
    const char reg = buf[0];
    if (!strchr("xwsd", reg) || !buf[1] || strlen(buf + 1) > 2) return 0;
    for (const char *p = buf + 1; *p; p++)
        if (*p < '0' || *p > '9') return 0;
    const int num = atoi(buf + 1), t = arg_type(c1 + 1);
    static const char *const allowed[] = {"ptr u64 i64", "u32 i32 u16 i16 u8 i8 bool", "f32", "f64"};
    const char *ok = allowed[reg == 'x' ? 0 : reg == 'w' ? 1 : reg == 's' ? 2 : 3];
    const size_t tl = strlen(c1 + 1);
    const char *hit = t >= 0 ? strstr(ok, c1 + 1) : NULL;
    if (!hit || (hit[tl] && hit[tl] != ' ') || (hit != ok && hit[-1] != ' ')) return 0;
    if (num > (reg == 'x' || reg == 'w' ? 30 : 31) || !c2[1] || strlen(c2 + 1) >= name_cap) return 0;
    for (const char *p = c2 + 1; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9'))) return 0;
    if (!(c2[1] >= 'a' && c2[1] <= 'z')) return 0;
    a->reg = reg, a->n = (uint8_t)num, a->type = (uint8_t)t;
    snprintf(name, name_cap, "%s", c2 + 1);
    return 1;
}

/* One line's fields (tab-separated) into a row: 1, or 0 when it does not follow the format */
static int parse_line(char *line, Row *r) {
    char *f[11];
    int n = 0;
    for (char *p = line; n < 11; n++) {
        f[n] = p;
        char *t = strchr(p, '\t');
        if (!t) {
            n++;
            break;
        }
        *t = 0;
        p = t + 1;
    }
    if (n != 11) return 0;
    memset(r, 0, sizeof *r);
    if (!f[0][0] || strlen(f[0]) >= sizeof r->mod || strlen(f[1]) >= sizeof r->hash || !f[2][0] ||
        strlen(f[2]) >= sizeof r->name)
        return 0;
    snprintf(r->mod, sizeof r->mod, "%s", f[0]);
    snprintf(r->hash, sizeof r->hash, "%s", f[1]);
    snprintf(r->name, sizeof r->name, "%s", f[2]);
    snprintf(r->note, sizeof r->note, "%s", f[10]);
    r->slot = -1;
    if (!strcmp(r->name, "*")) return 1;
    if (strcmp(f[3], "-")) {
        char *end = NULL;
        const long s = strtol(f[3], &end, 10);
        if (!end || *end || s < 0 || s >= HOS_MODSITES) return 0;
        r->slot = (int)s;
    }
    if (strcmp(f[4], "serial") && strcmp(f[4], "worker")) return 0;
    r->worker = !strcmp(f[4], "worker");
    r->shape = !strcmp(f[5], "event") ? SHAPE_EVENT : !strcmp(f[5], "filter") ? SHAPE_FILTER : !strcmp(f[5], "data") ? SHAPE_DATA : -1;
    if (r->shape < 0) return 0;
    r->answers = !strcmp(f[7], "1") || !strcmp(f[6], "branch") || !strcmp(f[6], "allow");
    if (r->shape == SHAPE_DATA && strcmp(f[8], "mul_f32") && strcmp(f[8], "scale_f32")) return 0;
    if (r->shape != SHAPE_DATA && strcmp(f[8], "-")) return 0;
    if (r->worker && (r->shape == SHAPE_FILTER || (r->shape == SHAPE_EVENT && r->answers))) return 0;   /* (the rule, again) */
    if (strcmp(f[9], "-")) {
        for (const char *p = f[9]; *p;) {
            const char *e = strchr(p, ',');
            const size_t len = e ? (size_t)(e - p) : strlen(p);
            if (r->nargs >= HOS_MODSITE_ARGS ||
                !parse_arg(p, len, &r->args[r->nargs], r->argname[r->nargs], sizeof r->argname[0]))
                return 0;
            r->nargs++;
            p += len + (e ? 1 : 0);
        }
    }
    return 1;
}

int modrt_sites_read(const char *path) {
    if (read_done) return nrows;
    read_done = 1;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char *text = (char *)malloc(HOOKS_LIST_MAX + 1);
    const size_t len = text ? fread(text, 1, HOOKS_LIST_MAX + 1, f) : 0;
    fclose(f);
    if (!text || len > HOOKS_LIST_MAX) {
        free(text);
        hos_log_at(MODRT_LOG_WARN, "mods: %s is not read (over 1 MB, or out of memory): no mod's own sites are used", path);
        return 0;
    }
    text[len] = 0;
    if (strncmp(text, "# mod_sites.txt 1:", 18)) {
        free(text);
        hos_log_at(MODRT_LOG_WARN, "mods: %s is not a list this Longshot reads: no mod's own sites are used", path);
        return 0;
    }
    rows = (Row *)calloc(HOOKS_ROWS, sizeof *rows);
    int bad = 0;
    uint8_t taken[HOS_MODSITES] = {0};
    for (char *line = strchr(text, '\n'); rows && line && *++line;) {
        char *next = strchr(line, '\n');
        if (next) *next = 0;
        if (*line && *line != '#') {
            Row r;
            if (nrows < HOOKS_ROWS && parse_line(line, &r) && (r.slot < 0 || !taken[r.slot])) {
                if (r.slot >= 0) taken[r.slot] = 1;
                rows[nrows++] = r;
            } else {
                bad++;
            }
        }
        if (!next) break;
        line = next;
    }
    free(text);
    if (bad) hos_log_at(MODRT_LOG_WARN, "mods: %s: %d line(s) left out (not the build's format)", path, bad);
    for (int i = 0; i < nrows; i++)
        if (rows[i].slot >= 0) {
            hos_modsite_define((uint32_t)rows[i].slot, rows[i].nargs, rows[i].args);
            row_at[rows[i].slot] = (int16_t)(i + 1);
        }
    return nrows;
}

int modrt_sites_built(const char *id, const char *hash, char *why, size_t cap) {
    int any = 0, built = 1, old = 0;
    const char *note = NULL, *left = NULL;
    for (int i = 0; i < nrows; i++) {
        const Row *r = &rows[i];
        if (strcmp(r->mod, id)) continue;
        any = 1;
        if (strcmp(r->hash, hash)) old = 1;
        if (!strcmp(r->name, "*")) left = r->note;   /* (the build did not take the mod: not accepted then, no hooks.unsafe) */
        else if (r->slot < 0) built = 0, note = note ? note : r->note;
    }
    if (left && !old) {
        snprintf(why, cap, "waits for a build: the last build left its sites out (%s)", *left ? left : "not taken");
        return 0;
    }
    if (!any || old) {
        snprintf(why, cap, "waits for a build: the game is not built with %s sites yet (Rebuild for mods, in Longshot Builder)",
                 any ? "its new" : "its");
        return 0;
    }
    if (!built) {
        snprintf(why, cap, "not available for your game version: %s", note && *note ? note : "its sites were not found");
        return 0;
    }
    if (cap) why[0] = 0;
    return 1;
}

static const Row *row_of(const ModRt *m, lsapi_str site) {
    for (int i = 0; i < nrows; i++)
        if (!strcmp(rows[i].mod, m->id) && strlen(rows[i].name) == site.len && !memcmp(rows[i].name, site.ptr, site.len))
            return &rows[i];
    return NULL;
}

/* ---- values between the registers and the script ---- */

static JSValue arg_js(JSContext *cx, uint8_t type, uint64_t v) {
    float f;
    double d;
    switch (type) {
    case HOS_MODARG_PTR: return JS_NewInt64(cx, (int64_t)(v & ((1ULL << 53) - 1)));
    case HOS_MODARG_U64: return JS_NewBigUint64(cx, v);
    case HOS_MODARG_I64: return JS_NewBigInt64(cx, (int64_t)v);
    case HOS_MODARG_U32: return JS_NewInt64(cx, (int64_t)(uint32_t)v);
    case HOS_MODARG_BOOL: return JS_NewBool(cx, v != 0);
    case HOS_MODARG_F32: {
        const uint32_t b = (uint32_t)v;
        memcpy(&f, &b, 4);
        return JS_NewFloat64(cx, (double)f);
    }
    case HOS_MODARG_F64: memcpy(&d, &v, 8); return JS_NewFloat64(cx, d);
    default: return JS_NewInt64(cx, (int64_t)v);   /* (i32, u16, i16, u8, i8: read sign- or zero-extended) */
    }
}

/* A script's value back as the type's register bits: 1, or 0 when it is not of the type (nothing pending) */
static int arg_back(JSContext *cx, uint8_t type, JSValueConst val, uint64_t *out) {
    static const int64_t lo[] = {0, 0, 0, 0, INT32_MIN, 0, INT16_MIN, 0, INT8_MIN},
                         hi[] = {(1LL << 53) - 1, 0, 0, UINT32_MAX, INT32_MAX, UINT16_MAX, INT16_MAX, UINT8_MAX, INT8_MAX};
    if (type == HOS_MODARG_BOOL) {
        if (!JS_IsBool(val)) return 0;
        *out = JS_ToBool(cx, val) > 0;
        return 1;
    }
    if (type == HOS_MODARG_U64 || type == HOS_MODARG_I64) {
        if (!JS_IsBigInt(val)) return 0;
        if (type == HOS_MODARG_U64) return !JS_ToBigUint64(cx, out, val);
        int64_t s;
        if (JS_ToBigInt64(cx, &s, val)) return 0;
        *out = (uint64_t)s;
        return 1;
    }
    if (!JS_IsNumber(val)) return 0;
    double d;
    if (JS_ToFloat64(cx, &d, val)) return 0;
    if (type == HOS_MODARG_F32 || type == HOS_MODARG_F64) {
        if (!(d == d) || d > 1.7976931348623157e308 || d < -1.7976931348623157e308) return 0;   /* (finite) */
        if (type == HOS_MODARG_F64) return memcpy(out, &d, 8), 1;
        const float f = (float)d;
        uint32_t b;
        memcpy(&b, &f, 4);
        *out = b;
        return 1;
    }
    if (d != (double)(int64_t)d || d < (double)lo[type] || d > (double)hi[type]) return 0;
    *out = (uint64_t)(int64_t)d;
    return 1;
}

/* The visit's arguments as an object of the row's names: frozen (an event's, a worker visit's) or sealed (a filter's draft) */
static JSValue args_object(ModRt *m, const Row *r, const HosModsiteVisit *v, int draft) {
    JSValue o = JS_NewObject(m->cx);
    if (JS_IsException(o)) return o;
    for (int i = 0; i < r->nargs && i < v->nargs; i++) {
        JSValue x = arg_js(m->cx, r->args[i].type, v->v[i]);
        if (JS_IsException(x) || JS_DefinePropertyValueStr(m->cx, o, r->argname[i], x, JS_PROP_ENUMERABLE |
                                                           (draft ? JS_PROP_WRITABLE : 0)) < 0) {
            JS_FreeValue(m->cx, o);
            return JS_EXCEPTION;
        }
    }
    if ((draft ? JS_SealObject(m->cx, o) : JS_FreezeObject(m->cx, o)) < 0) {
        JS_FreeValue(m->cx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static int script_running(void) {
    for (int i = 0; i < modrt_nrunning; i++)
        if (modrt_running[i]->depth > 0) return 1;
    return 0;
}

/* A serial visit's listener run now, on the main thread: the site's answer, *write_back when a filter's draft came back whole */
static int call_now(const Row *r, Listener *l, HosModsiteVisit *v, int *write_back) {
    ModRt *m = l->mod;
    if (m->stopped || script_running()) {
        missed[v->slot]++;
        return 0;
    }
    JSValue fn = modrt_callback_fn(m, l->cb);
    if (JS_IsUndefined(fn)) return 0;
    JS_UpdateStackTop(m->rt);   /* (deep in the game's code: the stack check anchored here) */
    const int draft = r->shape == SHAPE_FILTER;
    JSValue args = args_object(m, r, v, draft);
    if (JS_IsException(args)) {
        JS_FreeValue(m->cx, JS_GetException(m->cx));
        JS_FreeValue(m->cx, fn);
        return 0;
    }
    char where[HOOKS_NAME + 48];
    snprintf(where, sizeof where, "longshot/hooks listener of site %s", r->name);
    JSValue result = JS_UNDEFINED, thrown = JS_UNDEFINED;
    int answer = 0;
    const int ok = modrt_call_ex(m, fn, JS_UNDEFINED, 1, (JSValueConst *)&args, where, MODRT_CALLBACK_NS, &result, &thrown);
    if (!JS_IsUndefined(thrown)) {   /* (its own throw: a fault, as any listener's) */
        char what[200];
        modrt_describe(m, thrown, what, sizeof what);
        modrt_fault(m, where, what);
    } else if (ok && draft) {
        HosModsiteVisit back = *v;
        int whole = 1;
        for (int i = 0; i < r->nargs && whole; i++) {
            JSValue x = JS_GetPropertyStr(m->cx, args, r->argname[i]);
            whole = !JS_IsException(x) && arg_back(m->cx, r->args[i].type, x, &back.v[i]);
            JS_FreeValue(m->cx, x);
        }
        if (JS_HasException(m->cx)) JS_FreeValue(m->cx, JS_GetException(m->cx));
        if (!whole) {
            modrt_fault(m, where, "its draft came back with a field of another type (or not finite): nothing is written back");
        } else {
            *v = back;
            *write_back = 1;
            answer = r->answers && JS_ToBool(m->cx, result) > 0;
        }
    }
    JS_FreeValue(m->cx, result);
    JS_FreeValue(m->cx, thrown);
    JS_FreeValue(m->cx, args);
    JS_FreeValue(m->cx, fn);
    return answer;
}

/* (native source mods: host/modapi/native.c sets these when a native mod listens to one of its own sites; NULL and 0 else) */
int (*modrt_native_visit)(HosModsiteVisit *v, int *write_back);
uint8_t modrt_native_slot[HOS_MODSITES];

/* (host/game/modsites.c, on the thread that reached a site of a slot that is on) */
static int on_visit(HosModsiteVisit *v, int *write_back) {
    *write_back = 0;
    if (v->slot >= HOS_MODSITES) return 0;
    if (modrt_native_slot[v->slot]) {   /* (a native listener's slot: native code, told there and then on any thread) */
        int (*const nv)(HosModsiteVisit *, int *) = __atomic_load_n(&modrt_native_visit, __ATOMIC_ACQUIRE);
        return nv ? nv(v, write_back) : 0;
    }
    const Row *r = row_at[v->slot] ? &rows[row_at[v->slot] - 1] : NULL;
    if (!r || r->shape == SHAPE_DATA) return 0;
    if (!r->worker && game_phase_on_thread(GAME_PHASE_ACQUIRE)) {
        Listener *l = &listeners[v->slot];
        return l->mod ? call_now(r, l, v, write_back) : 0;
    }
    lock();
    if (nring < HOOKS_RING) ring[nring++] = *v;
    else dropped++;
    unlock();
    return 0;
}

/* ---- the services ---- */

static void slot_on(int slot, int on) {
    if (!handler_set && on) hos_modsite_handler(on_visit), handler_set = 1;
    hos_modsite_enable((uint32_t)slot, on);
}

static lsapi_status unknown(lsapi_ctx *ctx, lsapi_str site, const Row *r) {
    if (r && r->slot < 0)
        modrt_message(ctx, "the game was not built with site \"%.*s\": %s", (int)site.len, site.ptr,
                      r->note[0] ? r->note : "it did not resolve");
    else
        modrt_message(ctx, "no site \"%.*s\" in this game's build of the mod's sites.toml", (int)(site.len > 64 ? 64 : site.len),
                      site.ptr);
    return LSAPI_E_UNKNOWN_NAME;
}

lsapi_status lsapi_impl_hooks_listen(lsapi_ctx *ctx, lsapi_str site, lsapi_callback fn) {
    ModRt *m = ctx->mod;
    const Row *r = row_of(m, site);
    if (!r || r->slot < 0) return unknown(ctx, site, r);
    if (r->shape == SHAPE_DATA) {
        modrt_message(ctx, "site \"%s\" is a data rule: it has no listener (setValue sets what it applies)", r->name);
        return LSAPI_E_ARGUMENT;
    }
    Listener *l = &listeners[r->slot];
    if (modrt_native_slot[r->slot]) {
        modrt_message(ctx, "site \"%s\" has a listener already: the mod's native code listens to it", r->name);
        return LSAPI_E_ARGUMENT;
    }
    if (l->mod && modrt_callback_live(l->mod, l->cb)) {
        modrt_message(ctx, "site \"%s\" has a listener already: one a site (off() it first)", r->name);
        return LSAPI_E_ARGUMENT;
    }
    if (!l->mod) nlisteners++;
    l->mod = m, l->cb = fn;
    slot_on(r->slot, 1);
    return LSAPI_OK;
}

static lsapi_site_info infos[HOOKS_ROWS];

lsapi_status lsapi_impl_hooks_sites(lsapi_ctx *ctx, lsapi_site_info_list *out) {
    size_t n = 0;
    for (int i = 0; i < nrows; i++) {
        const Row *r = &rows[i];
        if (strcmp(r->mod, ctx->mod->id) || !strcmp(r->name, "*")) continue;
        infos[n++] = (lsapi_site_info){{r->name, strlen(r->name)}, r->worker ? LSAPI_SITE_THREAD_WORKER : LSAPI_SITE_THREAD_SERIAL,
                                       r->shape == SHAPE_FILTER ? LSAPI_SITE_SHAPE_FILTER
                                       : r->shape == SHAPE_DATA ? LSAPI_SITE_SHAPE_DATA : LSAPI_SITE_SHAPE_EVENT,
                                       r->slot >= 0, {r->slot >= 0 ? "" : r->note, r->slot >= 0 ? 0 : strlen(r->note)}};
    }
    out->ptr = infos, out->len = n;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_hooks_set_value(lsapi_ctx *ctx, lsapi_str site, double value) {
    const Row *r = row_of(ctx->mod, site);
    if (!r || r->slot < 0) return unknown(ctx, site, r);
    if (r->shape != SHAPE_DATA) {
        modrt_message(ctx, "site \"%s\" is not a data rule (its sites.toml gives it no rule): listen() to it instead", r->name);
        return LSAPI_E_ARGUMENT;
    }
    if (!(value > -3.4e38 && value < 3.4e38)) {
        modrt_message(ctx, "the factor is a finite number a float holds, not %g", value);
        return LSAPI_E_ARGUMENT;
    }
    hos_modsite_value_set((uint32_t)r->slot, (float)value);
    return LSAPI_OK;
}

/* (native source mods: host/modapi/native.c) The mod's own site of that name, as the game was built with it: 1 with its
   slot, whether it is a worker site, whether its form asks an answer and its arguments' count; 0 with why (not built, a
   data rule: it has no listener, or a script listens to it already). The slot is the native code's from then on, on */
int modrt_sites_take_native(const char *id, const char *name, int *slot, int *worker, int *answers, int *nargs, char *why,
                            size_t cap) {
    const Row *r = NULL;
    for (int i = 0; i < nrows && !r; i++)
        if (!strcmp(rows[i].mod, id) && !strcmp(rows[i].name, name)) r = &rows[i];
    if (!r || r->slot < 0) {
        snprintf(why, cap, "%s", !r ? "no such site in this game's build of the mod's sites.toml"
                                     : r->note[0] ? r->note : "the game was not built with it");
        return 0;
    }
    if (r->shape == SHAPE_DATA) {
        snprintf(why, cap, "it is a data rule: it has no listener");
        return 0;
    }
    if (listeners[r->slot].mod || modrt_native_slot[r->slot]) {
        snprintf(why, cap, "it has a listener already: one a site");
        return 0;
    }
    *slot = r->slot, *worker = r->worker, *answers = r->answers, *nargs = r->nargs;
    modrt_native_slot[r->slot] = 1;
    slot_on(r->slot, 1);
    return 1;
}

/* ---- the frame ---- */

void modrt_hooks_frame(void) {
    if (!nlisteners) {   /* (visits recorded before the last listener went: never told) */
        if (__atomic_load_n(&nring, __ATOMIC_RELAXED)) {
            lock();
            nring = 0, dropped = 0;
            unlock();
        }
        return;
    }
    static HosModsiteVisit got[HOOKS_RING];
    lock();
    const int n = nring;
    memcpy(got, ring, sizeof *got * (size_t)n);
    const uint32_t lost = dropped;
    nring = 0, dropped = 0;
    unlock();
    for (int i = 0; i < n; i++) {
        Listener *l = &listeners[got[i].slot];
        const Row *r = got[i].slot < HOS_MODSITES && row_at[got[i].slot] ? &rows[row_at[got[i].slot] - 1] : NULL;
        if (!l->mod || !r || l->mod->stopped) continue;
        JSValue fn = modrt_callback_fn(l->mod, l->cb);
        if (JS_IsUndefined(fn)) continue;
        JSValue args = args_object(l->mod, r, &got[i], 0);
        char where[HOOKS_NAME + 48];
        snprintf(where, sizeof where, "longshot/hooks listener of site %s", r->name);
        if (!JS_IsException(args)) modrt_call(l->mod, fn, 1, (JSValueConst *)&args, where, MODRT_CALLBACK_NS);
        else JS_FreeValue(l->mod->cx, JS_GetException(l->mod->cx));
        JS_FreeValue(l->mod->cx, args);
        JS_FreeValue(l->mod->cx, fn);
    }
    static int64_t told;
    const int64_t now = hos_now_ns();
    if (lost && now - told > 10000000000LL) {
        told = now;
        hos_log_at(MODRT_LOG_WARN, "mod runtime: the mods' worker sites were reached more than %d times in a frame: %u visits "
                   "were not told", HOOKS_RING, lost);
    }
    /* (a listener whose subscription ended: its slot off) */
    for (int s = 0; s < HOS_MODSITES; s++) {
        Listener *l = &listeners[s];
        if (l->mod && !modrt_callback_live(l->mod, l->cb)) {
            l->mod = NULL, nlisteners--;
            slot_on(s, 0);
        }
        if (missed[s]) {
            hos_log_at(MODRT_LOG_DEBUG, "mod runtime: a mod's serial site (slot %d) was reached %u times while a script ran: "
                       "not told", s, missed[s]);
            missed[s] = 0;
        }
    }
}

void modrt_hooks_gone(ModRt *m) {
    for (int s = 0; s < HOS_MODSITES; s++)
        if (listeners[s].mod == m) {
            listeners[s].mod = NULL, nlisteners--;
            slot_on(s, 0);
        }
    for (int i = 0; i < nrows; i++)
        if (rows[i].slot >= 0 && rows[i].shape == SHAPE_DATA && !strcmp(rows[i].mod, m->id))
            hos_modsite_value_set((uint32_t)rows[i].slot, 0.0f);
}
