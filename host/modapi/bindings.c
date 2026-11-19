/* The runtime adapter between QuickJS-ng and the modding API (Modding API spec 7.1): `longshot` built on a mod's context
   from the generated tables of host/modapi/longshot_api.h (this file holds their one copy: LSAPI_IMPLEMENTATION), every
   value converted to the API's value model and back, the hooks the generated thunks call (lsapi_host_*), the event
   subscriptions, and the prelude that takes the language cuts of spec 7.2 and 12.3 before a mod's code runs.

   It does what the fake game does (modapi/packages/mod-tools/lib/prelude.js and fake-game.js), so a mod behaves the same in
   both: the same members on the same objects, the same order of checks (where it runs, the permission, the feature, then
   the arguments: the generated thunks do them), errors whose `name` is the API's, a fresh payload object for each listener,
   log parts shown as the fake game shows them (one display function, in the prelude), and records whose fields a build
   lacks read as their zero. */
#define LSAPI_IMPLEMENTATION
#include "modrt_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int modrt_utf8(const char *s, size_t n) {
    const lsapi_str str = {s, n};
    return lsapi_str_ok(str);
}

void modrt_message(lsapi_ctx *ctx, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(ctx->mod->message, sizeof ctx->mod->message, fmt, a);
    va_end(a);
}

/* ---- the hooks the generated thunks call ---- */

lsapi_context lsapi_host_context(const lsapi_ctx *ctx) { return ctx->where; }

bool lsapi_host_granted(const lsapi_ctx *ctx, lsapi_permission permission) {
    return permission == LSAPI_PERM_NONE ||
           ((unsigned)permission < LSAPI_PERM_COUNT && (ctx->mod->granted >> permission & 1u));
}

bool lsapi_host_feature(lsapi_feature feature) {
    if (feature == LSAPI_FEATURE_NONE) return true;
    if ((unsigned)feature >= LSAPI_FEATURE_COUNT || !modrt_service_has(feature)) return false;
    /* a member's feature is false whenever its namespace's is: "game.flags.get" needs "game" and "game.flags" */
    const char *name = lsapi_feature_names[feature];
    for (const char *dot = strchr(name, '.'); dot; dot = strchr(dot + 1, '.')) {
        const lsapi_str prefix = {name, (size_t)(dot - name)};
        const lsapi_feature above = lsapi_feature_find(prefix);
        if (above != LSAPI_FEATURE_NONE && !modrt_service_has(above)) return false;
    }
    return true;
}

/* ---- values: script to API ---- */

typedef struct {
    const char *cstr;   /* a C string of the context's, freed after the call */
    uint8_t *bytes;     /* a copy of a Uint8Array's bytes (malloc'd), freed after the call */
} Held;

static void release(JSContext *cx, Held *held, int n) {
    for (int i = 0; i < n; i++) {
        if (held[i].cstr) JS_FreeCString(cx, held[i].cstr), held[i].cstr = NULL;
        free(held[i].bytes), held[i].bytes = NULL;
    }
}

/* A value as text, as log shows it: the prelude's display() (strings as they are, the rest as the fake game prints them) */
static int as_text(ModRt *m, JSValueConst v, lsapi_value *out, Held *held) {
    free(held->bytes), held->bytes = NULL;   /* (offered again as text: the bytes' copy is no longer needed) */
    JSValue t = JS_Call(m->cx, m->display, JS_UNDEFINED, 1, &v);
    if (JS_IsException(t)) return 0;
    size_t len = 0;
    const char *s = JS_ToCStringLen(m->cx, &len, t);
    JS_FreeValue(m->cx, t);
    if (!s) return 0;
    held->cstr = s;
    out->kind = LSAPI_V_TEXT;
    out->as.s.ptr = s, out->as.s.len = len;
    return 1;
}

/* One argument in the value model. Strings are UTF-8 (a lone surrogate comes out as bytes the thunks refuse: BadArgument),
   a number the engine holds as a whole int32 is an int and any other a number, a Uint8Array is bytes, a handle object a
   handle; anything else (undefined, objects, functions, symbols, BigInts) is its text, which only a `value` parameter
   takes. 0 with the script's exception pending */
static int to_value(ModRt *m, JSValueConst v, lsapi_value *out, Held *held) {
    memset(out, 0, sizeof *out);
    held->cstr = NULL, held->bytes = NULL;
    if (JS_IsString(v)) {
        size_t len = 0;
        const char *s = JS_ToCStringLen(m->cx, &len, v);
        if (!s) return 0;
        held->cstr = s;
        out->kind = LSAPI_V_STRING;
        out->as.s.ptr = s, out->as.s.len = len;
        return 1;
    }
    if (JS_VALUE_GET_TAG(v) == JS_TAG_INT) {
        out->kind = LSAPI_V_INT;
        out->as.i = JS_VALUE_GET_INT(v);
        return 1;
    }
    if (JS_IsNumber(v)) {
        double d = 0;
        if (JS_ToFloat64(m->cx, &d, v)) return 0;
        out->kind = LSAPI_V_NUMBER;
        out->as.n = d;
        return 1;
    }
    if (JS_IsBool(v)) {
        out->kind = LSAPI_V_BOOL;
        out->as.b = JS_ToBool(m->cx, v) > 0;
        return 1;
    }
    if (JS_IsNull(v)) {
        out->kind = LSAPI_V_NULL;
        return 1;
    }
    if (JS_IsObject(v)) {
        const lsapi_handle *h = (const lsapi_handle *)JS_GetOpaque(v, m->handle_class);
        if (h) {
            out->kind = LSAPI_V_HANDLE;
            out->as.handle = *h;
            return 1;
        }
        if (JS_GetTypedArrayType(v) == JS_TYPED_ARRAY_UINT8) {
            size_t size = 0;
            uint8_t *p = JS_GetUint8Array(m->cx, &size, v);
            if (!p && JS_HasException(m->cx)) return 0;   /* (a detached buffer) */
            /* copied now: converting a later argument runs the script's code (display()), which could detach or shrink
               this buffer before the call reads it */
            if (p && size && !(held->bytes = (uint8_t *)malloc(size))) {
                JS_ThrowOutOfMemory(m->cx);
                return 0;
            }
            if (p && size) memcpy(held->bytes, p, size);
            out->kind = LSAPI_V_BYTES;
            out->as.bytes.ptr = held->bytes, out->as.bytes.len = held->bytes ? size : 0;
            return 1;
        }
    }
    return as_text(m, v, out, held);
}

/* ---- values: API to script ---- */

static JSValue new_handle(ModRt *m, lsapi_handle h) {
    JSValue obj = JS_NewObjectClass(m->cx, (int)m->handle_class);
    if (JS_IsException(obj)) return obj;
    lsapi_handle *copy = (lsapi_handle *)js_malloc(m->cx, sizeof *copy);
    if (!copy) {
        JS_FreeValue(m->cx, obj);
        return JS_EXCEPTION;
    }
    *copy = h;
    JS_SetOpaque(obj, copy);
    JS_PreventExtensions(m->cx, obj);
    return obj;
}

static void handle_finalizer(JSRuntime *rt, JSValueConst obj) {
    ModRt *m = (ModRt *)JS_GetRuntimeOpaque(rt);
    js_free_rt(rt, JS_GetOpaque(obj, m->handle_class));
}

static JSValue record_to_js(ModRt *m, const lsapi_record_desc *desc, const void *data, int zero);

/* A field of a record: null for an optional field that has no value (or, zero, any optional field); its type's zero
   when this build lacks its feature (spec: "a field whose feature this build lacks reads 0") */
static JSValue field_to_js(ModRt *m, const lsapi_field_desc *f, const char *data, int zero) {
    if (!zero && f->feature != LSAPI_FEATURE_NONE && !lsapi_host_feature(f->feature)) zero = 1;
    if (f->has_offset != LSAPI_NO_HAS && (zero || !*(const bool *)(data + f->has_offset))) return JS_NULL;
    const char *p = data + f->offset;
    switch (f->kind) {
    case LSAPI_T_BOOL: return JS_NewBool(m->cx, !zero && *(const bool *)p);
    case LSAPI_T_INT: return JS_NewInt64(m->cx, zero ? 0 : *(const int64_t *)p);
    case LSAPI_T_NUMBER: return JS_NewFloat64(m->cx, zero ? 0 : *(const double *)p);
    case LSAPI_T_STRING: {
        const lsapi_str *s = (const lsapi_str *)p;
        return zero ? JS_NewStringLen(m->cx, "", 0) : JS_NewStringLen(m->cx, s->ptr ? s->ptr : "", s->len);
    }
    case LSAPI_T_ENUM: {
        int v = zero ? 0 : *(const int *)p;
        if (v < 0 || (size_t)v >= f->enum_desc->count) v = 0;   /* (checked by the thunk's validation already) */
        return JS_NewString(m->cx, f->enum_desc->values[v]);
    }
    case LSAPI_T_RECORD: return record_to_js(m, f->record_desc, p, zero);
    }
    return JS_UNDEFINED;
}

static JSValue record_to_js(ModRt *m, const lsapi_record_desc *desc, const void *data, int zero) {
    JSValue obj = JS_NewObject(m->cx);
    if (JS_IsException(obj)) return obj;
    for (size_t i = 0; i < desc->field_count; i++) {
        JSValue v = field_to_js(m, &desc->fields[i], (const char *)data, zero);
        if (JS_IsException(v) || JS_DefinePropertyValueStr(m->cx, obj, desc->fields[i].name, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(m->cx, obj);
            return JS_EXCEPTION;
        }
    }
    return obj;
}

static JSValue from_value(ModRt *m, const lsapi_value *v) {
    switch (v->kind) {
    case LSAPI_V_NULL: return JS_NULL;
    case LSAPI_V_BOOL: return JS_NewBool(m->cx, v->as.b);
    case LSAPI_V_INT: return JS_NewInt64(m->cx, v->as.i);
    case LSAPI_V_NUMBER: return JS_NewFloat64(m->cx, v->as.n);
    case LSAPI_V_STRING:
    case LSAPI_V_TEXT: return JS_NewStringLen(m->cx, v->as.s.ptr ? v->as.s.ptr : "", v->as.s.len);
    case LSAPI_V_BYTES: return JS_NewUint8ArrayCopy(m->cx, v->as.bytes.ptr, v->as.bytes.len);
    case LSAPI_V_HANDLE: return new_handle(m, v->as.handle);
    case LSAPI_V_RECORD: return record_to_js(m, v->as.record.desc, v->as.record.data, 0);
    }
    return JS_UNDEFINED;
}

/* A record the host hands over (an event's payload) checked as the thunks check a result: a host bug is never a script's
   problem. 1 when it holds */
static int record_ok(const lsapi_record_desc *desc, const void *data) {
    for (size_t i = 0; i < desc->field_count; i++) {
        const lsapi_field_desc *f = &desc->fields[i];
        const char *p = (const char *)data + f->offset;
        if (f->has_offset != LSAPI_NO_HAS && !*(const bool *)((const char *)data + f->has_offset)) continue;
        switch (f->kind) {
        case LSAPI_T_BOOL: break;
        case LSAPI_T_INT:
            if (!lsapi_int_ok(*(const int64_t *)p)) return 0;
            break;
        case LSAPI_T_NUMBER:
            if (!isfinite(*(const double *)p)) return 0;
            break;
        case LSAPI_T_STRING:
            if (!lsapi_str_ok(*(const lsapi_str *)p)) return 0;
            break;
        case LSAPI_T_ENUM:
            if ((unsigned)*(const int *)p >= f->enum_desc->count) return 0;
            break;
        case LSAPI_T_RECORD:
            if (!record_ok(f->record_desc, p)) return 0;
            break;
        }
    }
    return 1;
}

/* ---- errors ---- */

/* Throws an Error whose name is the API's (PermissionDenied, NotAvailable...), as the fake game's are made */
static JSValue throw_api(ModRt *m, lsapi_status st, const char *fmt, ...) {
    char msg[512];
    va_list a;
    va_start(a, fmt);
    vsnprintf(msg, sizeof msg, fmt, a);
    va_end(a);
    JSValue err = JS_NewError(m->cx);
    if (JS_IsException(err)) return err;
    JS_DefinePropertyValueStr(m->cx, err, "message", JS_NewString(m->cx, msg), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_DefinePropertyValueStr(m->cx, err, "name", JS_NewString(m->cx, lsapi_status_names[st]),
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    return JS_Throw(m->cx, err);
}

/* The error of a call that was refused: what names the call ("longshot.game.state") */
static JSValue throw_status(ModRt *m, const char *what, lsapi_status st, const lsapi_result *res, int argc) {
    const char *said = m->message[0] ? m->message : NULL;
    switch (st) {
    case LSAPI_E_PERMISSION_DENIED:
        return throw_api(m, st, "%s needs the permission \"%s\": the mod's mod.json must ask for it in \"permissions\", and "
                         "the player must grant it", what, lsapi_permissions[res->permission].name);
    case LSAPI_E_NOT_AVAILABLE:
        return throw_api(m, st, "%s: this game build has no \"%s\" (longshot.has)", what,
                         lsapi_feature_names[res->feature]);
    case LSAPI_E_WRONG_CONTEXT:
        return throw_api(m, st, "%s cannot be called from here", what);
    case LSAPI_E_BAD_ARGUMENT:
        if (said) return throw_api(m, st, "%s: %s", what, said);
        if (res->arg >= argc) return throw_api(m, st, "%s: argument %d is missing", what, res->arg + 1);
        return throw_api(m, st, "%s: argument %d is of the wrong type or out of range, or one too many", what, res->arg + 1);
    case LSAPI_E_UNKNOWN_NAME:
        return throw_api(m, st, "%s: %s", what, said ? said : "no such name in this game build's name list");
    case LSAPI_E_LIMIT_EXCEEDED:
        return throw_api(m, st, "%s: %s", what, said ? said : "a limit of the sandbox was hit (spec 12.6)");
    default:
        return throw_api(m, LSAPI_E_INTERNAL_ERROR, "%s: Longshot broke its own promise%s%s (a bug in Longshot, worth "
                         "reporting)", what, said ? ": " : "", said ? said : "");
    }
}

/* ---- the API's functions ---- */

static JSValue api_call(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic) {
    (void)this_val;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    const lsapi_function *f = &lsapi_functions[magic];
    char what[96];
    snprintf(what, sizeof what, "longshot.%s", f->path);
    m->message[0] = 0;
    if (argc > MODRT_ARGS) {
        const lsapi_result res = {{LSAPI_V_NULL, {0}}, MODRT_ARGS, LSAPI_PERM_NONE, LSAPI_FEATURE_NONE};
        modrt_message(&m->api, "more than %d arguments", MODRT_ARGS);
        return throw_status(m, what, LSAPI_E_BAD_ARGUMENT, &res, argc);
    }
    lsapi_value vals[MODRT_ARGS];
    Held held[MODRT_ARGS];
    for (int i = 0; i < argc; i++)
        if (!to_value(m, argv[i], &vals[i], &held[i])) {
            release(cx, held, i);
            return JS_EXCEPTION;
        }
    lsapi_result res;
    lsapi_scratch scratch;
    memset(&res, 0, sizeof res);
    res.arg = -1;
    lsapi_status st = f->call(&m->api, vals, (size_t)argc, &res, &scratch);
    /* Bytes and handles are offered to a `value` parameter (log's parts) as their text, which is what such a parameter
       takes (longshot_api.h's lsapi_arg_value): the thunk checked every argument before it called the service, so asking
       again is safe */
    for (int tries = 0; st == LSAPI_E_BAD_ARGUMENT && tries < argc && res.arg >= 0 && res.arg < argc &&
                        (vals[res.arg].kind == LSAPI_V_BYTES || vals[res.arg].kind == LSAPI_V_HANDLE); tries++) {
        const int k = res.arg;
        if (!as_text(m, argv[k], &vals[k], &held[k])) {
            release(cx, held, argc);
            return JS_EXCEPTION;
        }
        m->message[0] = 0;
        st = f->call(&m->api, vals, (size_t)argc, &res, &scratch);
    }
    JSValue out = st == LSAPI_OK ? from_value(m, &res.value) : throw_status(m, what, st, &res, argc);
    release(cx, held, argc);
    return out;
}

/* ---- events: on() and off() ---- */

/* The namespaces, in the order the tables first name them: "longshot" (the global) first */
static const char *ns_names[LSAPI_FN_COUNT + LSAPI_EVENT_COUNT + 1];
static int nns;

static int ns_index(const char *ns) {
    for (int i = 0; i < nns; i++)
        if (!strcmp(ns_names[i], ns)) return i;
    ns_names[nns] = ns;
    return nns++;
}

/* Each round of lsapi_host_fire has a number; a subscription made during a round waits for the next one (its slot may be
   one the round has not reached yet) */
static uint64_t fire_round;

static JSValue api_off(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic, JSValueConst *data) {
    (void)this_val, (void)argc, (void)argv, (void)magic;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    int32_t id = 0, slot = -1;
    JS_ToInt32(cx, &id, data[0]);
    JS_ToInt32(cx, &slot, data[1]);
    for (int i = slot >= 0 && slot < m->nsubs ? slot : m->nsubs; i < m->nsubs && i == slot; i++)
        if (m->subs[i].id == (uint32_t)id) {
            if (!JS_IsUndefined(m->subs[i].fn)) {   /* (a listener running now holds its own reference: lsapi_host_fire) */
                JS_FreeValue(cx, m->subs[i].fn);
                m->subs[i].fn = JS_UNDEFINED;
                m->livesubs--;
            }
            break;
        }
    return JS_UNDEFINED;
}

static JSValue api_on(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic) {
    (void)this_val;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    const char *ns = ns_names[magic];
    char list[256] = "", what[128];
    size_t k = 0;
    int e = -1;
    const char *name = argc > 0 && JS_IsString(argv[0]) ? JS_ToCString(cx, argv[0]) : NULL;
    for (int i = 0; i < LSAPI_EVENT_COUNT; i++) {
        if (strcmp(lsapi_events[i].ns, ns)) continue;
        if (name && !strcmp(lsapi_events[i].name, name)) e = i;
        k += (size_t)snprintf(list + k, k < sizeof list ? sizeof list - k : 0, "%s\"%s\"", k ? ", " : "", lsapi_events[i].name);
        if (k >= sizeof list) k = sizeof list - 1;
    }
    if (e < 0) {
        JSValue r = throw_api(m, LSAPI_E_BAD_ARGUMENT, "longshot.%s has no event %s%s%s (it has %s)", ns, name ? "\"" : "",
                              name ? name : "of that name", name ? "\"" : "", list);
        JS_FreeCString(cx, name);
        return r;
    }
    JS_FreeCString(cx, name);
    const lsapi_event_info *ev = &lsapi_events[e];
    snprintf(what, sizeof what, "longshot.%s.on(\"%s\")", ns, ev->name);
    /* the order of the thunks: where it runs, the permission and the feature, then the arguments */
    lsapi_result res = {{LSAPI_V_NULL, {0}}, -1, LSAPI_PERM_NONE, LSAPI_FEATURE_NONE};
    m->message[0] = 0;
    if (m->api.where != LSAPI_CONTEXT_MOD) return throw_status(m, what, LSAPI_E_WRONG_CONTEXT, &res, argc);
    if (!lsapi_host_granted(&m->api, ev->permission)) {
        res.permission = ev->permission;
        return throw_status(m, what, LSAPI_E_PERMISSION_DENIED, &res, argc);
    }
    if (!lsapi_host_feature(ev->feature)) {
        res.feature = ev->feature;
        return throw_status(m, what, LSAPI_E_NOT_AVAILABLE, &res, argc);
    }
    if (argc < 2 || !JS_IsFunction(cx, argv[1]))
        return throw_api(m, LSAPI_E_BAD_ARGUMENT, "%s needs a function as its second argument", what);
    /* a free slot (one taken off), else a new one: the slots stored are bounded, not only the live ones */
    int slot = 0;
    while (slot < m->nsubs && !JS_IsUndefined(m->subs[slot].fn)) slot++;
    if (slot == m->nsubs && m->nsubs >= MODRT_SUBSCRIPTIONS)
        return throw_api(m, LSAPI_E_LIMIT_EXCEEDED, "%s: a mod may have %d subscriptions at once", what, MODRT_SUBSCRIPTIONS);
    if (slot == m->nsubs && m->nsubs == m->capsubs) {
        const int cap = m->capsubs ? m->capsubs * 2 : 8;
        ModRtSub *grown = (ModRtSub *)realloc(m->subs, sizeof *grown * (size_t)cap);
        if (!grown) return JS_ThrowOutOfMemory(cx);
        m->subs = grown, m->capsubs = cap;
    }
    /* an id from 1 to 2^31 - 1 that no live subscription has (so a stale off() never takes another one off) */
    uint32_t id;
    for (;;) {
        id = ++m->next_sub & 0x7fffffffu;
        if (!id) continue;
        int taken = 0;
        for (int i = 0; i < m->nsubs && !taken; i++) taken = !JS_IsUndefined(m->subs[i].fn) && m->subs[i].id == id;
        if (!taken) break;
    }
    JSValue data[2] = {JS_NewInt32(cx, (int32_t)id), JS_NewInt32(cx, slot)};
    JSValue sub = JS_NewObject(cx), off = JS_NewCFunctionData(cx, api_off, 0, 0, 2, data);
    if (JS_IsException(sub) || JS_IsException(off) ||
        JS_DefinePropertyValueStr(cx, sub, "off", off, JS_PROP_ENUMERABLE) < 0 || JS_FreezeObject(cx, sub) < 0) {
        if (!JS_IsException(off) && JS_IsException(sub)) JS_FreeValue(cx, off);
        JS_FreeValue(cx, sub);
        return JS_EXCEPTION;
    }
    m->subs[slot] = (ModRtSub){e, id, JS_DupValue(cx, argv[1]), fire_round};
    if (slot == m->nsubs) m->nsubs++;
    m->livesubs++;
    return sub;
}

/* Each subscriber of the event, mod by mod in load order, each mod's in the order it subscribed, one callback at a time
   with its own copy of the payload and its own budget. A listener added during the round waits for the next one; one
   taken off is not called. Called by the game services at the event's phase (lsapi_fire_*), on the game's main thread */
void lsapi_host_fire(int event, const void *payload) {
    if (event < 0 || event >= LSAPI_EVENT_COUNT) return;
    const lsapi_event_info *ev = &lsapi_events[event];
    if (!lsapi_host_feature(ev->feature)) return;
    static int told;
    if (!payload || !record_ok(ev->payload, payload)) {
        if (!told++) hos_log_at(MODRT_LOG_ERROR, "script runtime: the host gave %s a payload that fails the API's checks: "
                                "not delivered (a bug in Longshot)", ev->path);
        return;
    }
    char where[96];
    snprintf(where, sizeof where, "longshot.%s.on(\"%s\")", ev->ns, ev->name);
    const uint64_t round = ++fire_round;
    for (int k = 0; k < modrt_nrunning; k++) {
        ModRt *m = modrt_running[k];
        if (m->stopped || !lsapi_host_granted(&m->api, ev->permission)) continue;
        const int n = m->nsubs;
        for (int i = 0; i < n && !m->stopped; i++) {
            if (m->subs[i].event != event || JS_IsUndefined(m->subs[i].fn) || m->subs[i].round == round) continue;
            JSValue fn = JS_DupValue(m->cx, m->subs[i].fn);
            JS_UpdateStackTop(m->rt);
            JSValue arg = record_to_js(m, ev->payload, payload, 0);
            if (JS_IsException(arg)) {
                JS_FreeValue(m->cx, JS_GetException(m->cx));
                modrt_fault(m, where, "its payload could not be made: out of memory");
            } else {
                modrt_call(m, fn, 1, &arg, where, MODRT_CALLBACK_NS);
            }
            JS_FreeValue(m->cx, arg);
            JS_FreeValue(m->cx, fn);
        }
    }
}

/* ---- `longshot` ---- */

/* The object of a namespace ("game.flags"), made with its parents on root when it is not there yet */
static JSValue ns_object(JSContext *cx, JSValueConst root, const char *ns) {
    if (!strcmp(ns, "longshot")) return JS_DupValue(cx, root);
    JSValue obj = JS_DupValue(cx, root);
    for (const char *p = ns; *p;) {
        const char *dot = strchr(p, '.');
        char part[64];
        const size_t n = dot ? (size_t)(dot - p) : strlen(p);
        snprintf(part, sizeof part, "%.*s", (int)n, p);
        JSValue next = JS_GetPropertyStr(cx, obj, part);
        if (JS_IsUndefined(next)) {
            next = JS_NewObject(cx);
            if (JS_IsException(next) ||
                JS_DefinePropertyValueStr(cx, obj, part, JS_DupValue(cx, next), JS_PROP_ENUMERABLE) < 0) {
                JS_FreeValue(cx, next);
                JS_FreeValue(cx, obj);
                return JS_EXCEPTION;
            }
        }
        JS_FreeValue(cx, obj);
        if (JS_IsException(next)) return next;
        obj = next;
        p += n + (dot ? 1 : 0);
    }
    return obj;
}

int modrt_bind(ModRt *m) {
    JSContext *cx = m->cx;
    static const JSClassDef handle_def = {"Handle", handle_finalizer, NULL, NULL, NULL};
    if (!JS_NewClassID(m->rt, &m->handle_class) || JS_NewClass(m->rt, m->handle_class, &handle_def) < 0) return 0;
    JSValue proto = JS_NewObjectProto(cx, JS_NULL);
    if (JS_IsException(proto)) return 0;
    JS_FreezeObject(cx, proto);
    JS_SetClassProto(cx, m->handle_class, proto);
    if (!nns) {   /* (the namespaces' table: the same for every mod) */
        ns_index("longshot");
        for (int i = 0; i < LSAPI_FN_COUNT; i++) ns_index(lsapi_functions[i].ns);
        for (int i = 0; i < LSAPI_EVENT_COUNT; i++) ns_index(lsapi_events[i].ns);
    }
    JSValue root = JS_NewObject(cx);
    if (JS_IsException(root)) return 0;
    int ok = 1;
    for (int i = 0; ok && i < LSAPI_CONSTANT_COUNT; i++) {
        JSValue obj = ns_object(cx, root, lsapi_constants[i].ns);
        ok = !JS_IsException(obj) &&
             JS_DefinePropertyValueStr(cx, obj, lsapi_constants[i].name, JS_NewString(cx, lsapi_constants[i].value),
                                       JS_PROP_ENUMERABLE) >= 0;
        JS_FreeValue(cx, obj);
    }
    for (int i = 0; ok && i < LSAPI_FN_COUNT; i++) {
        JSValue obj = ns_object(cx, root, lsapi_functions[i].ns);
        JSValue fn = JS_NewCFunctionMagic(cx, api_call, lsapi_functions[i].name, 0, JS_CFUNC_generic_magic, i);
        ok = !JS_IsException(obj) && !JS_IsException(fn) &&
             JS_DefinePropertyValueStr(cx, obj, lsapi_functions[i].name, fn, JS_PROP_ENUMERABLE) >= 0;
        JS_FreeValue(cx, obj);
    }
    for (int i = 0; ok && i < nns; i++) {
        int has_events = 0;
        for (int e = 0; e < LSAPI_EVENT_COUNT; e++) has_events |= !strcmp(lsapi_events[e].ns, ns_names[i]);
        if (!has_events) continue;
        JSValue obj = ns_object(cx, root, ns_names[i]);
        JSValue fn = JS_NewCFunctionMagic(cx, api_on, "on", 2, JS_CFUNC_generic_magic, i);
        ok = !JS_IsException(obj) && !JS_IsException(fn) && JS_DefinePropertyValueStr(cx, obj, "on", fn, JS_PROP_ENUMERABLE) >= 0;
        JS_FreeValue(cx, obj);
    }
    JSValue global = JS_GetGlobalObject(cx);
    /* (as the fake game's: not writable, not enumerable, not configurable; the prelude freezes it deeply) */
    ok = ok && JS_DefinePropertyValueStr(cx, global, "longshot", JS_DupValue(cx, root), 0) >= 0;
    JS_FreeValue(cx, global);
    JS_FreeValue(cx, root);
    if (!ok && JS_HasException(cx)) JS_FreeValue(cx, JS_GetException(cx));
    return ok;
}

/* ---- the prelude ---- */

/* Run once on each mod's context before its code (Modding API spec 7.2, 12.3; the fake game's lib/prelude.js does the
   same in its realm). It returns display(), which the adapter keeps for log's parts and for describing what a script threw.

   The cuts, SES-lockdown style: eval is removed from the global; Function, AsyncFunction, GeneratorFunction and
   AsyncGeneratorFunction can no longer be reached as constructors (each prototype's `constructor`, and the global
   Function, is a function that throws, whose `prototype` is still the real one, so instanceof keeps working);
   SharedArrayBuffer and Atomics are removed (WebAssembly is not in QuickJS). Then every built-in reachable from the global,
   and `longshot`, is frozen, with the prototypes no global names (iterators, generators, async functions). globalThis
   itself stays open for the mod's own names. */
static const char prelude_src[] =
    "(function (g) {\n"
    "  'use strict';\n"
    "  const define = Object.defineProperty, freezeOne = Object.freeze, getProto = Object.getPrototypeOf,\n"
    "    ownKeys = Reflect.ownKeys, describeOwn = Object.getOwnPropertyDescriptor, stringify = JSON.stringify,\n"
    "    toTag = Object.prototype.toString, Str = String, ErrorC = Error, TypeErrorC = TypeError;\n"
    "  function tame(proto, name) {\n"
    "    const stub = function () {\n"
    "      throw new TypeErrorC(name + ' cannot make code from text in a mod (Longshot\\'s sandbox has no eval)');\n"
    "    };\n"
    "    define(stub, 'prototype', { value: proto, writable: false, enumerable: false, configurable: false });\n"
    "    define(proto, 'constructor', { value: stub, writable: false, enumerable: false, configurable: false });\n"
    "    return stub;\n"
    "  }\n"
    "  const FunctionStub = tame(Function.prototype, 'Function');\n"
    "  tame(getProto(async function () {}), 'AsyncFunction');\n"
    "  tame(getProto(function* () {}), 'GeneratorFunction');\n"
    "  tame(getProto(async function* () {}), 'AsyncGeneratorFunction');\n"
    "  for (const name of ['eval', 'SharedArrayBuffer', 'Atomics', 'WebAssembly'])\n"
    "    delete g[name];\n"
    "  define(g, 'Function', { value: FunctionStub, writable: true, enumerable: false, configurable: true });\n"
    /* Error's V8 hooks are accessors in QuickJS-ng (prepareStackTrace runs a mod's function inside the engine's own error
       paths and hands it the frames' functions); freezing Error leaves accessors working, so they become fixed values */
    "  define(ErrorC, 'prepareStackTrace', { value: undefined, writable: false, enumerable: false, configurable: false });\n"
    "  define(ErrorC, 'stackTraceLimit', { value: 10, writable: false, enumerable: false, configurable: false });\n"
    /* QuickJS-ng's Array methods loop over ToLength(this.length) in C without asking the interrupt handler (join,
       reverse, copyWithin, splice, shift, unshift, slice, concat, flat, toString...), so `join.call({length: 2**53 - 1})`
       would hold the main thread for ever without allocating. Each method refuses a length above ARRAY_CAP (no array a
       mod's heap can hold is longer); a length the method would read a second time (an accessor, an inherited one, an
       object's valueOf) is read once here, and the method is given a stand-in with that length (mutating methods refuse
       such objects instead). The iterators (values, keys, entries) are left as they are: each step is a call */
    "  const ARRAY_CAP = 4194304, ArrayProto = Array.prototype, isArray = Array.isArray, create = Object.create,\n"
    "    apply = Reflect.apply, RangeErrorC = RangeError;\n"
    "  const mutating = ['copyWithin', 'fill', 'pop', 'push', 'reverse', 'shift', 'sort', 'splice', 'unshift'];\n"
    "  function tooLong(name, n) {\n"
    "    return new RangeErrorC('Array.prototype.' + name + ': a length of ' + n + ' is over the ' + ARRAY_CAP +\n"
    "      ' a mod\\'s array methods take (Longshot\\'s sandbox)');\n"
    "  }\n"
    "  function receiver(o, name, mutates) {\n"
    "    if (o === null || o === undefined || (typeof o !== 'object' && typeof o !== 'function')) return o;\n"
    "    if (isArray(o)) {\n"
    "      const n = o.length;\n"
    "      if (n > ARRAY_CAP) throw tooLong(name, n);\n"
    "      return o;\n"
    "    }\n"
    "    const d = describeOwn(o, 'length');\n"
    "    if (d && 'value' in d && typeof d.value === 'number') {\n"
    "      if (d.value > ARRAY_CAP) throw tooLong(name, d.value);\n"
    "      return o;\n"
    "    }\n"
    "    if (mutates) throw new TypeErrorC('Array.prototype.' + name + ' takes arrays, and objects with a plain number as ' +\n"
    "      'their own length, in a mod');\n"
    "    let n = +o.length;\n"
    "    n = n > 0 ? Math.floor(n) : 0;\n"
    "    if (n > ARRAY_CAP) throw tooLong(name, n);\n"
    "    return create(o, { length: { value: n } });\n"
    "  }\n"
    /* flat and flatMap descend into nested arrays, any of which may be a sparse array of length 2^32 - 1: they are
       written here in JavaScript, whose loops the interrupt sees (no array species, as for every array a mod makes) */
    "  const ObjectC = Object, TypeErrorF = TypeErrorC;\n"
    "  function flatInto(out, src, depth, mapper, thisArg) {\n"
    "    let len = +src.length;\n"
    "    len = len > 0 ? Math.min(Math.floor(len), 2 ** 53 - 1) : 0;\n"
    "    for (let i = 0; i < len; i++) {\n"
    "      if (!(i in src)) continue;\n"
    "      let v = src[i];\n"
    "      if (mapper) v = apply(mapper, thisArg, [v, i, src]);\n"
    "      if (depth > 0 && isArray(v)) flatInto(out, v, depth - 1);\n"
    "      else define(out, out.length, { value: v, writable: true, enumerable: true, configurable: true });\n"
    "    }\n"
    "    return out;\n"
    "  }\n"
    "  const flat = { flat(depth) {\n"
    "    if (this === null || this === undefined) throw new TypeErrorF('Array.prototype.flat called on ' + this);\n"
    "    let d = depth === undefined ? 1 : +depth;\n"
    "    d = d !== d ? 0 : d;\n"
    "    return flatInto([], ObjectC(this), d);\n"
    "  } }.flat;\n"
    "  const flatMap = { flatMap(mapper, thisArg) {\n"
    "    if (this === null || this === undefined) throw new TypeErrorF('Array.prototype.flatMap called on ' + this);\n"
    "    if (typeof mapper !== 'function') throw new TypeErrorF('Array.prototype.flatMap: the mapper is not a function');\n"
    "    return flatInto([], ObjectC(this), 1, mapper, thisArg);\n"
    "  } }.flatMap;\n"
    "  for (const k of ownKeys(ArrayProto)) {\n"
    "    const d = describeOwn(ArrayProto, k);\n"
    "    if (typeof k !== 'string' || k === 'constructor' || k === 'values' || k === 'keys' || k === 'entries' ||\n"
    "        !d || typeof d.value !== 'function') continue;\n"
    "    const original = d.value, mutates = mutating.includes(k);\n"
    "    const guarded = k === 'flat' ? flat : k === 'flatMap' ? flatMap : k === 'concat' ?\n"
    "      { [k](...args) {\n"
    "        for (let i = 0; i < args.length; i++)\n"
    "          if (args[i] !== null && typeof args[i] === 'object' && (isArray(args[i]) || args[i][Symbol.isConcatSpreadable]))\n"
    "            args[i] = receiver(args[i], k, false);\n"
    "        return apply(original, receiver(this, k, false), args);\n"
    "      } }[k] :\n"
    "      { [k](...args) { return apply(original, receiver(this, k, mutates), args); } }[k];\n"
    "    define(guarded, 'length', { value: original.length, configurable: true });\n"
    "    define(ArrayProto, k, { value: guarded, writable: d.writable, enumerable: d.enumerable, configurable: d.configurable });\n"
    "  }\n"
    "  function display(v) {\n"
    "    if (typeof v === 'string') return v;\n"
    "    if (v === undefined) return 'undefined';\n"
    "    if (typeof v === 'function') return '[function ' + (v.name || 'anonymous') + ']';\n"
    "    if (v === null || typeof v !== 'object') return Str(v);\n"
    "    if (v instanceof ErrorC) {\n"
    "      const head = Str(v.name) + ': ' + Str(v.message), stack = v.stack;\n"
    "      return typeof stack === 'string' && stack ? (stack.startsWith(head) ? stack : head + '\\n' + stack) : head;\n"
    "    }\n"
    "    try { return stringify(v); } catch (e) { return toTag.call(v); }\n"
    "  }\n"
    "  const seen = new Set();\n"
    "  function freeze(o) {\n"
    "    if (o === null || (typeof o !== 'object' && typeof o !== 'function') || o === g || seen.has(o)) return;\n"
    "    seen.add(o);\n"
    "    freezeOne(o);\n"
    "    for (const k of ownKeys(o)) {\n"
    "      const d = describeOwn(o, k);\n"
    "      if (!d) continue;\n"
    "      if ('value' in d) freeze(d.value); else { freeze(d.get); freeze(d.set); }\n"
    "    }\n"
    "    freeze(getProto(o));\n"
    "  }\n"
    "  for (const k of ownKeys(g)) {\n"
    "    const d = describeOwn(g, k);\n"
    "    if (d && 'value' in d) freeze(d.value);\n"
    "  }\n"
    "  freeze(getProto([][Symbol.iterator]()));\n"
    "  freeze(getProto(function* () {}));\n"
    "  freeze(getProto(async function () {}));\n"
    "  freeze(getProto(async function* () {}));\n"
    "  freeze(getProto(new Map().entries()));\n"
    "  freeze(getProto(new Set().values()));\n"
    "  freeze(getProto(''[Symbol.iterator]()));\n"
    "  freeze(getProto(/x/[Symbol.matchAll]('')));\n"
    "  freeze(getProto(Uint8Array));\n"
    "  freeze(display);\n"
    "  return display;\n"
    "})(globalThis)\n";

int modrt_prelude(ModRt *m, char *why, size_t why_cap) {
    JS_UpdateStackTop(m->rt);
    JSValue r = JS_Eval(m->cx, prelude_src, sizeof prelude_src - 1, "<longshot prelude>",
                        JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_STRICT);
    if (JS_IsException(r) || !JS_IsFunction(m->cx, r)) {
        JSValue exc = JS_IsException(r) ? JS_GetException(m->cx) : JS_UNDEFINED;
        const char *s = JS_IsException(r) ? JS_ToCString(m->cx, exc) : NULL;
        snprintf(why, why_cap, "the prelude failed: %s", s ? s : "it gave no display function");
        JS_FreeCString(m->cx, s);
        JS_FreeValue(m->cx, exc);
        JS_FreeValue(m->cx, r);
        return 0;
    }
    m->display = r;
    return 1;
}

/* ---- the conversions, for the rest of the runtime (and its tests) ---- */

int modrt_value_from_js(ModRt *m, JSValueConst v, lsapi_value *out) {
    Held held;
    return to_value(m, v, out, &held);   /* (what it holds is out's own: modrt_value_release frees it) */
}

void modrt_value_release(ModRt *m, lsapi_value *v) {
    if ((v->kind == LSAPI_V_STRING || v->kind == LSAPI_V_TEXT) && v->as.s.ptr) JS_FreeCString(m->cx, v->as.s.ptr);
    if (v->kind == LSAPI_V_BYTES) free((void *)v->as.bytes.ptr);
    v->kind = LSAPI_V_NULL;
}

JSValue modrt_value_to_js(ModRt *m, const lsapi_value *v) { return from_value(m, v); }
