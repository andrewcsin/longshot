/* The runtime adapter between QuickJS-ng and the modding API (Modding API spec 7.1): the API's objects built on a mod's
   context from the generated tables of host/modapi/longshot_api.h (this file holds their one copy: LSAPI_IMPLEMENTATION),
   the modules a script imports made from them ("longshot", "longshot/game"...: there is no global), every value
   converted to the API's value model and back, the hooks the generated thunks call (lsapi_host_*), the events and their
   subscriptions, and the prelude that takes the language cuts of spec 7.2 and 12.3 before a mod's code runs.

   It does what the fake game does (assets/modding/packages/mod-tools/lib/prelude.js and fake-game.js), so a mod behaves the same in
   both: the same exports on the same modules, the same order of checks (where it runs, the permission, the feature, then
   the arguments: the generated thunks do them), errors that are the mod's own instances of the API's classes, a fresh
   payload object for each listener, the state records frozen and the same within a frame, log parts shown as the fake
   game shows them (one display function, in the prelude), and records whose fields a build lacks read as null. */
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

void modrt_error_fields(lsapi_ctx *ctx, const char *first, const char *second) {
    snprintf(ctx->mod->fields[0], sizeof ctx->mod->fields[0], "%s", first ? first : "");
    snprintf(ctx->mod->fields[1], sizeof ctx->mod->fields[1], "%s", second ? second : "");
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
    struct RecArg *rec; /* a record argument's fields (malloc'd), freed after the call */
} Held;

/* A record argument (an options record's: player.set's changes) as LSAPI_V_FIELDS: its fields by name, each converted as
   an argument is. The thunk checks them (longshot_api.h's lsapi_arg_rec_*): each known, given once, of its type */
#define MODRT_RECORD_FIELDS 16
typedef struct RecArg {
    lsapi_str names[MODRT_RECORD_FIELDS];
    const char *keys[MODRT_RECORD_FIELDS];   /* (the names' C strings, the context's) */
    lsapi_value vals[MODRT_RECORD_FIELDS];
    Held held[MODRT_RECORD_FIELDS];
    int n;
} RecArg;

static void release(JSContext *cx, Held *held, int n) {
    for (int i = 0; i < n; i++) {
        if (held[i].cstr) JS_FreeCString(cx, held[i].cstr), held[i].cstr = NULL;
        free(held[i].bytes), held[i].bytes = NULL;
        RecArg *r = held[i].rec;
        if (r) {
            for (int k = 0; k < r->n; k++)
                if (r->keys[k]) JS_FreeCString(cx, r->keys[k]);
            release(cx, r->held, r->n);
            free(r);
            held[i].rec = NULL;
        }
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

/* One argument in the value model. Strings are UTF-8 (a lone surrogate comes out as bytes the thunks refuse: ArgumentError),
   a number the engine holds as a whole int32 is an int and any other a number, a Uint8Array or ArrayBuffer is bytes, a handle object a
   handle; anything else (undefined, objects, functions, symbols, BigInts) is its text, which only a `value` parameter
   takes. 0 with the script's exception pending */
static int to_value(ModRt *m, JSValueConst v, lsapi_value *out, Held *held) {
    memset(out, 0, sizeof *out);
    held->cstr = NULL, held->bytes = NULL, held->rec = NULL;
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
        /* (a bytes argument: a Uint8Array, or an ArrayBuffer whole; longshot/memory's write) */
        const int whole = JS_IsArrayBuffer(v);
        if (whole || JS_GetTypedArrayType(v) == JS_TYPED_ARRAY_UINT8) {
            size_t size = 0;
            uint8_t *p = whole ? JS_GetArrayBuffer(m->cx, &size, v) : JS_GetUint8Array(m->cx, &size, v);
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

/* ---- structured values: script to JSON text ---- */

/* A structured value (a `value` parameter that is not log's parts: api.toml [value], assets/modding/docs/reference.md#values) as
   the JSON text the generated thunks check (lsapi_arg_json) and the services keep. Nothing is changed on the way: what JSON
   cannot hold as it is (undefined, functions, symbols, BigInts, NaN and the infinities, lone surrogates, holes, objects
   that are not plain, handles, proxies) is refused with where it is, as the fake game's values.js refuses it. Getters run
   (the mod's own code, in its callback's budget); the depth and the size are bounded as the text is made. */
typedef struct {
    char *buf;
    size_t len, cap;
    char why[200];
    size_t limit;   /* bytes the text may have; 0: LSAPI_VALUE_BYTES (modrt_json_of gives others: a worker's message) */
} Json;

static int json_put(Json *j, const char *s, size_t n) {
    const size_t limit = j->limit ? j->limit : (size_t)LSAPI_VALUE_BYTES;
    if (j->len + n > limit) {
        snprintf(j->why, sizeof j->why, "the value is more than %zu bytes as JSON", limit);
        return 0;
    }
    if (j->len + n > j->cap) {
        size_t cap = j->cap ? j->cap * 2 : 256;
        while (cap < j->len + n) cap *= 2;
        char *grown = (char *)realloc(j->buf, cap);
        if (!grown) {
            snprintf(j->why, sizeof j->why, "out of memory");
            return 0;
        }
        j->buf = grown, j->cap = cap;
    }
    memcpy(j->buf + j->len, s, n);
    j->len += n;
    return 1;
}

/* A JSON string of UTF-8 text: 1, or 0 (the text is not well-formed: a lone surrogate) */
/* A string as JSON: 1, 0 when it has a lone surrogate (why not set), -2 when the value would pass its bytes (json_put set
   why): a refusal both, never an exception */
static int json_string(Json *j, const char *s, size_t n) {
    if (!modrt_utf8(s, n)) return 0;
    if (!json_put(j, "\"", 1)) return -2;
    size_t run = 0;
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)s[i];
        if (c >= 0x20 && c != '"' && c != '\\') continue;
        char esc[8];
        const char *e = c == '"' ? "\\\"" : c == '\\' ? "\\\\" : c == '\n' ? "\\n" : c == '\r' ? "\\r" : c == '\t' ? "\\t"
                      : c == '\b' ? "\\b" : c == '\f' ? "\\f" : NULL;
        if (!e) snprintf(esc, sizeof esc, "\\u%04x", c), e = esc;
        if (!json_put(j, s + run, i - run) || !json_put(j, e, strlen(e))) return -2;
        run = i + 1;
    }
    return json_put(j, s + run, n - run) && json_put(j, "\"", 1) ? 1 : -2;
}

/* A path past 100 bytes as its first 40 and its last 50, "..." between (each cut at a character's start): a refusal deep
   in a value still says what is wrong within its message's 200 bytes */
static void path_shorten(char *out) {
    const size_t len = strlen(out);
    if (len <= 100) return;
    size_t head = 40, tail = len - 50;
    while (head && ((unsigned char)out[head] & 0xC0) == 0x80) head--;
    while (tail < len && ((unsigned char)out[tail] & 0xC0) == 0x80) tail++;
    memmove(out + head + 3, out + tail, len - tail + 1);
    memcpy(out + head, "...", 3);
}

/* path: where in the value v is ("value.a[2]"), for the message */
static void json_at(char *out, size_t cap, const char *path, const char *key, size_t klen, int64_t index) {
    if (!key) {
        snprintf(out, cap, "%s[%lld]", path, (long long)index);
        path_shorten(out);
        return;
    }
    int ident = klen > 0 && klen < 64 && !(key[0] >= '0' && key[0] <= '9');
    for (size_t i = 0; i < klen && ident; i++)
        ident = (key[i] >= 'a' && key[i] <= 'z') || (key[i] >= 'A' && key[i] <= 'Z') || (key[i] >= '0' && key[i] <= '9') ||
                key[i] == '_' || key[i] == '$';
    if (ident) {
        snprintf(out, cap, "%s.%.*s", path, (int)klen, key);
        path_shorten(out);
        return;
    }
    /* (at most 40 bytes of the key, never cut inside a character, and a lone surrogate, which QuickJS gives as its 3
       bytes of WTF-8 and which no message may hold (a mod's log refuses it), written as its escape, \udc00) */
    char shown[40 * 2 + 8];
    size_t n = 0, i = 0;
    while (i < klen && i < 40) {
        const unsigned char b0 = (unsigned char)key[i];
        const size_t len = b0 < 0x80 ? 1 : b0 >= 0xF0 ? 4 : b0 >= 0xE0 ? 3 : b0 >= 0xC0 ? 2 : 1;
        if (i + len > klen || i + len > 40) break;
        if (len == 3 && b0 == 0xED && (unsigned char)key[i + 1] >= 0xA0) {
            const unsigned u = ((b0 & 0x0Fu) << 12) | (((unsigned char)key[i + 1] & 0x3Fu) << 6) | ((unsigned char)key[i + 2] & 0x3Fu);
            n += (size_t)snprintf(shown + n, sizeof shown - n, "\\u%04x", u);
        } else {
            memcpy(shown + n, key + i, len);
            n += len;
        }
        i += len;
    }
    shown[n] = 0;
    snprintf(out, cap, "%s[\"%s%s\"]", path, shown, i < klen ? "..." : "");
    path_shorten(out);
}

/* 1 done; 0 refused (j->why says why); -1 the script's exception is pending */
static int json_value(ModRt *m, JSValueConst v, Json *j, JSValueConst plain, const char *path, unsigned depth) {
    JSContext *cx = m->cx;
#define REFUSE(...) return snprintf(j->why, sizeof j->why, __VA_ARGS__), 0
    if (JS_IsNull(v)) return json_put(j, "null", 4);
    if (JS_IsBool(v)) return JS_ToBool(cx, v) > 0 ? json_put(j, "true", 4) : json_put(j, "false", 5);
    if (JS_IsNumber(v)) {
        double d = 0;
        if (JS_ToFloat64(cx, &d, v)) return -1;
        if (!isfinite(d)) REFUSE("%s is %s: a value's numbers are finite", path, isnan(d) ? "NaN" : d < 0 ? "-Infinity" : "Infinity");
        size_t len = 0;
        const char *t = JS_ToCStringLen(cx, &len, v);   /* (JavaScript's own String(n), as JSON.stringify writes it: -0 is "0") */
        if (!t) return -1;
        const int ok = json_put(j, t, len);
        JS_FreeCString(cx, t);
        return ok;
    }
    if (JS_IsString(v)) {
        size_t len = 0;
        const char *t = JS_ToCStringLen(cx, &len, v);
        if (!t) return -1;
        const int r = json_string(j, t, len);
        JS_FreeCString(cx, t);
        if (r == 0) REFUSE("%s is a string with a lone surrogate (it has no UTF-8 form)", path);
        return r > 0;
    }
    if (JS_IsUndefined(v)) REFUSE("%s is undefined: leave it out, or use null", path);
    if (!JS_IsObject(v))
        REFUSE("%s is a %s: a value is data (null, booleans, numbers, strings, lists, objects)", path,
               JS_IsSymbol(v) ? "symbol" : JS_IsBigInt(v) ? "bigint" : "value of another kind");
    if (JS_IsFunction(cx, v)) REFUSE("%s is a function: a value is data (null, booleans, numbers, strings, lists, objects)", path);
    if (JS_GetOpaque(v, m->handle_class)) REFUSE("%s is a handle: a handle is not data and cannot be kept", path);
    if (JS_IsProxy(v)) REFUSE("%s is a Proxy: a value's objects are plain ones, {...}", path);
    if (depth >= (unsigned)LSAPI_VALUE_DEPTH) REFUSE("%s is nested deeper than %d lists and objects", path, LSAPI_VALUE_DEPTH);
    char at[256];
    if (JS_IsArray(v)) {
        int64_t n = 0;
        if (JS_GetLength(cx, v, &n) < 0) return -1;
        if (!json_put(j, "[", 1)) return 0;
        for (int64_t i = 0; i < n; i++) {
            json_at(at, sizeof at, path, NULL, 0, i);
            const JSAtom a = JS_NewAtomUInt32(cx, (uint32_t)i);   /* (an array's length is below 2^32) */
            if (a == JS_ATOM_NULL) return -1;
            const int has = JS_HasProperty(cx, v, a);
            JSValue e = has > 0 ? JS_GetProperty(cx, v, a) : JS_UNDEFINED;
            JS_FreeAtom(cx, a);
            if (has < 0 || JS_IsException(e)) return -1;
            if (!has) REFUSE("%s is a hole: use null", at);
            const int r = (i ? json_put(j, ",", 1) : 1) > 0 ? json_value(m, e, j, plain, at, depth + 1) : 0;
            JS_FreeValue(cx, e);
            if (r <= 0) return r;
        }
        return json_put(j, "]", 1);
    }
    JSValue proto = JS_GetPrototype(cx, v);
    if (JS_IsException(proto)) return -1;
    const int is_plain = JS_IsNull(proto) || JS_VALUE_GET_PTR(proto) == JS_VALUE_GET_PTR(plain);
    JS_FreeValue(cx, proto);
    if (!is_plain) REFUSE("%s is not a plain object (a class's instance, a Map, a Date...): a value's objects are plain ones, {...}", path);
    JSPropertyEnum *tab = NULL;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(cx, &tab, &count, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) return -1;
    int r = json_put(j, "{", 1);
    for (uint32_t i = 0; r > 0 && i < count; i++) {
        size_t klen = 0;
        const char *k = JS_AtomToCStringLen(cx, &klen, tab[i].atom);
        if (!k) {
            r = -1;
            break;
        }
        json_at(at, sizeof at, path, k, klen, 0);
        r = i ? json_put(j, ",", 1) : 1;
        if (r > 0) {
            r = json_string(j, k, klen);
            if (!r) snprintf(j->why, sizeof j->why, "%s's key has a lone surrogate (it has no UTF-8 form)", at);
            if (r < 0) r = 0;   /* (a key past the value's bytes: refused, why says so; no exception is pending) */
        }
        JS_FreeCString(cx, k);
        if (r > 0) r = json_put(j, ":", 1);
        if (r > 0) {
            JSValue e = JS_GetProperty(cx, v, tab[i].atom);
            r = JS_IsException(e) ? -1 : json_value(m, e, j, plain, at, depth + 1);
            JS_FreeValue(cx, e);
        }
    }
    JS_FreePropertyEnum(cx, tab, count);
    return r > 0 ? json_put(j, "}", 1) : r;
#undef REFUSE
}

/* A structured argument as LSAPI_V_JSON (its text in held->bytes); refused: LSAPI_V_NULL, which lsapi_arg_json refuses, and
   why. 0 with the script's exception pending */
static int to_json(ModRt *m, JSValueConst v, lsapi_value *out, Held *held, char *why, size_t why_cap) {
    memset(out, 0, sizeof *out);
    held->cstr = NULL, held->bytes = NULL, held->rec = NULL;
    JSValue probe = JS_NewObject(m->cx);   /* (the realm's Object.prototype, which a mod cannot replace: it is frozen) */
    if (JS_IsException(probe)) return 0;
    JSValue plain = JS_GetPrototype(m->cx, probe);
    JS_FreeValue(m->cx, probe);
    if (JS_IsException(plain)) return 0;
    Json j = {NULL, 0, 0, ""};
    const int r = json_value(m, v, &j, plain, "the value", 0);
    JS_FreeValue(m->cx, plain);
    if (r < 0) {
        free(j.buf);
        return 0;
    }
    if (!r) {
        free(j.buf);
        snprintf(why, why_cap, "%s", j.why);
        out->kind = LSAPI_V_NULL;
        return 1;
    }
    held->bytes = (uint8_t *)j.buf;
    out->kind = LSAPI_V_JSON;
    out->as.s.ptr = j.buf, out->as.s.len = j.len;
    return 1;
}

int modrt_value_json(ModRt *m, JSValueConst v, char **text, size_t *len, char *why, size_t why_cap) {
    *text = NULL, *len = 0;
    JSValue probe = JS_NewObject(m->cx);
    if (JS_IsException(probe)) return -1;
    JSValue plain = JS_GetPrototype(m->cx, probe);
    JS_FreeValue(m->cx, probe);
    if (JS_IsException(plain)) return -1;
    Json j = {NULL, 0, 0, ""};
    const int r = json_value(m, v, &j, plain, "the value", 0);
    JS_FreeValue(m->cx, plain);
    if (r <= 0 || !json_put(&j, "", 0)) {
        if (!r) snprintf(why, why_cap, "%s", j.why);
        free(j.buf);
        return r < 0 ? -1 : 0;
    }
    char *t = (char *)realloc(j.buf, j.len + 1);   /* (NUL-terminated for the services that keep it as a C string) */
    if (!t) {
        free(j.buf);
        snprintf(why, why_cap, "out of memory");
        return 0;
    }
    t[j.len] = 0;
    *text = t, *len = j.len;
    return 1;
}

/* A record argument as LSAPI_V_FIELDS: a plain object's own enumerable string keys, a field holding undefined left out
   (as TypeScript's optional fields are), a field that is itself such an object (an options record inside one: a rule's
   `where`) as LSAPI_V_FIELDS too, at most MODRT_RECORD_DEPTH deep. Anything that is not such an object goes as any
   argument does, and the thunk refuses it. Refused here (LSAPI_V_NULL, with why): more than MODRT_RECORD_FIELDS fields,
   or records deeper than that. 0 with the script's exception pending */
#define MODRT_RECORD_DEPTH 4
static int fields_at(ModRt *m, JSValueConst v, lsapi_value *out, Held *held, char *why, size_t why_cap, int depth);
static int is_fields(ModRt *m, JSValueConst v) {
    return JS_IsObject(v) && !JS_IsArray(v) && !JS_IsFunction(m->cx, v) && !JS_GetOpaque(v, m->handle_class) &&
           JS_GetTypedArrayType(v) < 0;
}
static int to_fields(ModRt *m, JSValueConst v, lsapi_value *out, Held *held, char *why, size_t why_cap) {
    return fields_at(m, v, out, held, why, why_cap, 0);
}
static int fields_at(ModRt *m, JSValueConst v, lsapi_value *out, Held *held, char *why, size_t why_cap, int depth) {
    if (!is_fields(m, v))
        return to_value(m, v, out, held);
    if (depth >= MODRT_RECORD_DEPTH) {
        memset(out, 0, sizeof *out);
        held->cstr = NULL, held->bytes = NULL, held->rec = NULL;
        snprintf(why, why_cap, "has records inside records more than %d deep", MODRT_RECORD_DEPTH);
        out->kind = LSAPI_V_NULL;
        return 1;
    }
    memset(out, 0, sizeof *out);
    held->cstr = NULL, held->bytes = NULL, held->rec = NULL;
    RecArg *r = (RecArg *)calloc(1, sizeof *r);
    if (!r) {
        JS_ThrowOutOfMemory(m->cx);
        return 0;
    }
    held->rec = r;
    JSPropertyEnum *tab = NULL;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(m->cx, &tab, &count, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) return 0;
    int ok = 1, over = 0;
    for (uint32_t i = 0; ok && !over && i < count; i++) {
        JSValue e = JS_GetProperty(m->cx, v, tab[i].atom);   /* (a getter is the mod's own code, in its budget) */
        if (JS_IsException(e)) {
            ok = 0;
            break;
        }
        if (JS_IsUndefined(e)) continue;   /* (left out) */
        if (r->n == MODRT_RECORD_FIELDS) {
            JS_FreeValue(m->cx, e);
            over = 1;
            break;
        }
        size_t klen = 0;
        const char *k = JS_AtomToCStringLen(m->cx, &klen, tab[i].atom);
        if (!k) {
            JS_FreeValue(m->cx, e);
            ok = 0;
            break;
        }
        r->keys[r->n] = k;
        r->names[r->n] = (lsapi_str){k, klen};
        const int converted = is_fields(m, e) ? fields_at(m, e, &r->vals[r->n], &r->held[r->n], why, why_cap, depth + 1)
                                              : to_value(m, e, &r->vals[r->n], &r->held[r->n]);
        JS_FreeValue(m->cx, e);
        r->n++;   /* (counted either way: release frees what it holds) */
        if (!converted) ok = 0;
    }
    JS_FreePropertyEnum(m->cx, tab, count);
    if (!ok) return 0;
    if (!over && why[0]) {   /* (a record inside was refused: this one is, with its reason) */
        out->kind = LSAPI_V_NULL;
        return 1;
    }
    if (over) {
        snprintf(why, why_cap, "has more than %d fields", MODRT_RECORD_FIELDS);
        out->kind = LSAPI_V_NULL;
        return 1;
    }
    out->kind = LSAPI_V_FIELDS;
    out->as.fields.names = r->names, out->as.fields.values = r->vals, out->as.fields.count = (size_t)r->n;
    return 1;
}

/* ---- values: API to script ---- */

/* A handle as the script's: handle_object (below), by its type */
static JSValue handle_object(ModRt *m, int type, lsapi_handle h);
static JSValue new_handle(ModRt *m, lsapi_handle h) { return handle_object(m, (int)h.type, h); }

static void handle_finalizer(JSRuntime *rt, JSValueConst obj) {
    ModRt *m = (ModRt *)JS_GetRuntimeOpaque(rt);
    js_free_rt(rt, JS_GetOpaque(obj, m->handle_class));
}

static JSValue record_to_js(ModRt *m, const lsapi_record_desc *desc, const void *data, int frozen);

/* A field of a record: null for an optional field that has no value, and null when this build lacks the field's
   feature (never a made-up zero: the schema's types.toml) */
static JSValue field_to_js(ModRt *m, const lsapi_field_desc *f, const char *data, int frozen) {
    if (f->feature != LSAPI_FEATURE_NONE && !lsapi_host_feature(f->feature)) return JS_NULL;
    if (f->has_offset != LSAPI_NO_HAS && !*(const bool *)(data + f->has_offset)) return JS_NULL;
    const char *p = data + f->offset;
    switch (f->kind) {
    case LSAPI_T_BOOL: return JS_NewBool(m->cx, *(const bool *)p);
    case LSAPI_T_INT: return JS_NewInt64(m->cx, *(const int64_t *)p);
    case LSAPI_T_NUMBER: return JS_NewFloat64(m->cx, *(const double *)p);
    case LSAPI_T_STRING: {
        const lsapi_str *s = (const lsapi_str *)p;
        return JS_NewStringLen(m->cx, s->ptr ? s->ptr : "", s->len);
    }
    case LSAPI_T_ENUM: {
        int v = *(const int *)p;
        if (v < 0 || (size_t)v >= f->enum_desc->count) v = 0;   /* (checked by the thunk's validation already) */
        return JS_NewString(m->cx, f->enum_desc->values[v]);
    }
    case LSAPI_T_RECORD: return record_to_js(m, f->record_desc, p, frozen);
    case LSAPI_T_HANDLE: {
        lsapi_handle h = *(const lsapi_handle *)p;
        h.type = (uint32_t)f->handle_type;   /* (the field's type, whatever the service left there) */
        return new_handle(m, h);
    }
    }
    return JS_UNDEFINED;
}

/* A record as a new object, its fields in the schema's order; frozen (and its records with it) when asked */
static JSValue record_to_js(ModRt *m, const lsapi_record_desc *desc, const void *data, int frozen) {
    JSValue obj = JS_NewObject(m->cx);
    if (JS_IsException(obj)) return obj;
    for (size_t i = 0; i < desc->field_count; i++) {
        JSValue v = field_to_js(m, &desc->fields[i], (const char *)data, frozen);
        if (JS_IsException(v) || JS_DefinePropertyValueStr(m->cx, obj, desc->fields[i].name, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(m->cx, obj);
            return JS_EXCEPTION;
        }
    }
    if (frozen && JS_FreezeObject(m->cx, obj) < 0) {
        JS_FreeValue(m->cx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static JSValue from_value(ModRt *m, const lsapi_value *v, int frozen) {
    switch (v->kind) {
    case LSAPI_V_NULL: return JS_NULL;
    case LSAPI_V_BOOL: return JS_NewBool(m->cx, v->as.b);
    case LSAPI_V_INT: return JS_NewInt64(m->cx, v->as.i);
    case LSAPI_V_NUMBER: return JS_NewFloat64(m->cx, v->as.n);
    case LSAPI_V_STRING:
    case LSAPI_V_TEXT: return JS_NewStringLen(m->cx, v->as.s.ptr ? v->as.s.ptr : "", v->as.s.len);
    case LSAPI_V_BYTES: {   /* (a bytes result: a fresh ArrayBuffer of the mod's, frozen; a view of it reads it) */
        JSValue b = JS_NewArrayBufferCopy(m->cx, v->as.bytes.ptr ? v->as.bytes.ptr : (const uint8_t *)"", v->as.bytes.len);
        if (!JS_IsException(b) && JS_FreezeObject(m->cx, b) < 0) {
            JS_FreeValue(m->cx, b);
            return JS_EXCEPTION;
        }
        return b;
    }
    case LSAPI_V_HANDLE: return new_handle(m, v->as.handle);
    case LSAPI_V_RECORD: return record_to_js(m, v->as.record.desc, v->as.record.data, frozen);
    case LSAPI_V_JSON: {   /* (a fresh copy, as JSON.parse makes it; the text was checked by the thunk) */
        char *text = (char *)js_malloc(m->cx, v->as.s.len + 1);   /* (JS_ParseJSON reads up to a NUL) */
        if (!text) return JS_EXCEPTION;
        memcpy(text, v->as.s.ptr, v->as.s.len);
        text[v->as.s.len] = 0;
        JSValue r = JS_ParseJSON(m->cx, text, v->as.s.len, "<value>");
        js_free(m->cx, text);
        return r;
    }
    case LSAPI_V_FIELDS:
    case LSAPI_V_CALLBACK: return JS_UNDEFINED;   /* (an argument's kinds only: no result is one) */
    case LSAPI_V_LIST: {
        JSValue arr = JS_NewArray(m->cx);
        for (size_t i = 0; !JS_IsException(arr) && i < v->as.list.count; i++) {
            JSValue e = JS_UNDEFINED;
            switch (v->as.list.item) {
            case LSAPI_T_BOOL: e = JS_NewBool(m->cx, ((const bool *)v->as.list.items)[i]); break;
            case LSAPI_T_INT: e = JS_NewInt64(m->cx, ((const int64_t *)v->as.list.items)[i]); break;
            case LSAPI_T_NUMBER: e = JS_NewFloat64(m->cx, ((const double *)v->as.list.items)[i]); break;
            case LSAPI_T_STRING: {
                const lsapi_str *s = &((const lsapi_str *)v->as.list.items)[i];
                e = JS_NewStringLen(m->cx, s->ptr ? s->ptr : "", s->len);
                break;
            }
            case LSAPI_T_RECORD:   /* (a list of records is snapshots: each frozen, and the list too, below) */
                e = v->as.list.desc ? record_to_js(m, v->as.list.desc,
                                                   (const char *)v->as.list.items + i * v->as.list.desc->size, 1)
                                    : JS_UNDEFINED;
                break;
            default: break;   /* (the generator makes lists of these and of records only) */
            }
            if (JS_IsException(e) || JS_DefinePropertyValueUint32(m->cx, arr, (uint32_t)i, e, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(m->cx, arr);
                arr = JS_EXCEPTION;
            }
        }
        if (v->as.list.item == LSAPI_T_RECORD && !JS_IsException(arr) && JS_FreezeObject(m->cx, arr) < 0) {
            JS_FreeValue(m->cx, arr);
            arr = JS_EXCEPTION;
        }
        return arr;
    }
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
        case LSAPI_T_HANDLE:
            if (!((const lsapi_handle *)p)->id) return 0;
            break;
        }
    }
    return 1;
}

/* ---- errors: instances of the mod's own classes (the prelude's), thrown ---- */

/* Throws the error of status st: an instance of the API's class of that name, made in the mod's realm by the prelude's
   makeError, with its fields (as lsapi_status_fields lists them) */
static JSValue make_error(ModRt *m, lsapi_status st, int nfields, JSValueConst *fields, const char *msg) {
    if ((unsigned)st >= LSAPI_STATUS_COUNT || st == LSAPI_OK) st = LSAPI_E_HOST;
    JSValue err;
    if (JS_IsFunction(m->cx, m->make_error)) {
        JSValue args[4] = {JS_NewString(m->cx, lsapi_status_names[st]), JS_NewString(m->cx, msg), JS_UNDEFINED,
                           JS_UNDEFINED};
        for (int i = 0; i < nfields && i < 2; i++) args[2 + i] = JS_DupValue(m->cx, fields[i]);
        err = JS_Call(m->cx, m->make_error, JS_UNDEFINED, 4, args);
        for (int i = 0; i < 4; i++) JS_FreeValue(m->cx, args[i]);
        if (JS_IsException(err)) return err;   /* (out of memory, or out of time: that exception stands) */
    } else {   /* (before the prelude has run: no mod code can see it) */
        err = JS_NewError(m->cx);
        if (JS_IsException(err)) return err;
        JS_DefinePropertyValueStr(m->cx, err, "message", JS_NewString(m->cx, msg), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        JS_DefinePropertyValueStr(m->cx, err, "name", JS_NewString(m->cx, lsapi_status_names[st]),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    }
    return err;
}

static JSValue throw_error(ModRt *m, lsapi_status st, int nfields, JSValueConst *fields, const char *fmt, ...) {
    char msg[512];
    va_list a;
    va_start(a, fmt);
    vsnprintf(msg, sizeof msg, fmt, a);
    va_end(a);
    JSValue err = make_error(m, st, nfields, fields, msg);
    return JS_IsException(err) ? err : JS_Throw(m->cx, err);
}

/* (for together.c, worker.c and net.c: the API's errors with up to two string fields) */
static JSValue make_error_va(ModRt *m, lsapi_status st, const char *f0, const char *f1, const char *fmt, va_list a) {
    char msg[512];
    vsnprintf(msg, sizeof msg, fmt, a);
    JSValue fields[2] = {f0 ? JS_NewString(m->cx, f0) : JS_UNDEFINED, f1 ? JS_NewString(m->cx, f1) : JS_UNDEFINED};
    JSValue err = make_error(m, st, 2, fields, msg);
    JS_FreeValue(m->cx, fields[0]);
    JS_FreeValue(m->cx, fields[1]);
    return err;
}

JSValue modrt_make_error(ModRt *m, lsapi_status st, const char *field0, const char *field1, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    JSValue err = make_error_va(m, st, field0, field1, fmt, a);
    va_end(a);
    return err;
}

JSValue modrt_throw(ModRt *m, lsapi_status st, const char *field0, const char *field1, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    JSValue err = make_error_va(m, st, field0, field1, fmt, a);
    va_end(a);
    return JS_IsException(err) ? err : JS_Throw(m->cx, err);
}

/* The error of a call that was refused: what names the call ("longshot/game flags.get()") */
static JSValue throw_status(ModRt *m, const char *what, lsapi_status st, const lsapi_result *res, int argc,
                            JSValueConst *argv) {
    const char *said = m->message[0] ? m->message : NULL;
    switch (st) {
    case LSAPI_E_PERMISSION: {
        if (res->permission == LSAPI_PERM_NONE && said && m->fields[0][0]) {   /* (a service's own: an option needs it) */
            JSValue f = JS_NewString(m->cx, m->fields[0]);
            JSValue r = throw_error(m, st, 1, &f, "%s: %s", what, said);
            JS_FreeValue(m->cx, f);
            return r;
        }
        const char *name = lsapi_permissions[(unsigned)res->permission < LSAPI_PERM_COUNT ? res->permission : 0].name;
        JSValue f = JS_NewString(m->cx, name);
        JSValue r = throw_error(m, st, 1, &f, "%s needs the permission \"%s\": the mod's mod.json must ask for it in "
                                "\"permissions\", and the player must grant it", what, name);
        JS_FreeValue(m->cx, f);
        return r;
    }
    case LSAPI_E_NOT_AVAILABLE: {
        if (res->feature == LSAPI_FEATURE_NONE && said && m->fields[0][0]) {   /* (a service's own: not here for now, as
                                                                                  actors.spawn in a co-op room) */
            JSValue f = JS_NewString(m->cx, m->fields[0]);
            JSValue r = throw_error(m, st, 1, &f, "%s: %s", what, said);
            JS_FreeValue(m->cx, f);
            return r;
        }
        const char *name = lsapi_feature_names[(unsigned)res->feature < LSAPI_FEATURE_COUNT ? res->feature : 0];
        JSValue f = JS_NewString(m->cx, name);
        JSValue r = throw_error(m, st, 1, &f, "%s: this game build has no \"%s\" (has() says false)", what, name);
        JS_FreeValue(m->cx, f);
        return r;
    }
    case LSAPI_E_CONTEXT:
        return throw_error(m, st, 0, NULL, "%s cannot be called from here", what);
    case LSAPI_E_ARGUMENT:
        if (said) return throw_error(m, st, 0, NULL, "%s: %s", what, said);
        if (res->arg >= argc) return throw_error(m, st, 0, NULL, "%s: argument %d is missing", what, res->arg + 1);
        if (res->why) return throw_error(m, st, 0, NULL, "%s: argument %d %s", what, res->arg + 1, res->why);
        return throw_error(m, st, 0, NULL, "%s: argument %d is of the wrong type or out of range, or one too many", what,
                           res->arg + 1);
    case LSAPI_E_UNKNOWN_NAME: {
        JSValue f[2] = {JS_NewString(m->cx, res->list ? res->list : ""),
                        res->name_arg >= 0 && res->name_arg < argc ? JS_DupValue(m->cx, argv[res->name_arg])
                                                                   : JS_NewString(m->cx, "")};
        JSValue r = throw_error(m, st, 2, f, "%s: %s", what, said ? said : "no such name in this game build's name list");
        JS_FreeValue(m->cx, f[0]);
        JS_FreeValue(m->cx, f[1]);
        return r;
    }
    case LSAPI_E_LIMIT:
        return throw_error(m, st, 0, NULL, "%s: %s", what, said ? said : "a limit of the sandbox was hit (spec 12.6)");
    default:
        /* (an error of a service's own, such as QuotaError: its name, what the service said, and the fields it set) */
        if (st > LSAPI_OK && st < LSAPI_STATUS_COUNT && st != LSAPI_E_HOST && said) {
            const char *names = lsapi_status_fields[st];
            const int n = !names[0] ? 0 : strchr(names, ',') ? 2 : 1;
            JSValue f[2] = {JS_NewString(m->cx, m->fields[0]), JS_NewString(m->cx, m->fields[1])};
            JSValue r = throw_error(m, st, n, f, "%s: %s", what, said);
            JS_FreeValue(m->cx, f[0]);
            JS_FreeValue(m->cx, f[1]);
            return r;
        }
        return throw_error(m, LSAPI_E_HOST, 0, NULL, "%s: Longshot broke its own promise%s%s (a bug in Longshot, worth "
                           "reporting)", what, said ? ": " : "", said ? said : "");
    }
}

/* What names a member in a message: "longshot/game flags.get()" */
static void member_what(char *out, size_t cap, int ns, const char *name, const char *suffix) {
    if (ns < 0) {   /* (a handle's member: what_handle names it) */
        snprintf(out, cap, "%s%s", name, suffix);
        return;
    }
    const lsapi_namespace *n = &lsapi_namespaces[ns];
    snprintf(out, cap, "%s %s%s%s%s", lsapi_modules[n->module].name, n->parent >= 0 ? n->member : "",
             n->parent >= 0 ? "." : "", name, suffix);
}

/* ---- the API's functions ---- */

/* (below, with the events: a callback argument is kept as a slot of the mod's subscriptions) */
static int sub_slot(ModRt *m, int event, JSValueConst fn, uint32_t *id_out, const char *what);
static void slot_free(ModRt *m, uint32_t id);
static JSValue subscription(ModRt *m, uint32_t id, int slot);
static void promise_drop(ModRt *m, uint64_t id);
static JSValue handle_object(ModRt *m, int type, lsapi_handle h);

/* One call of the API's function `magic`: a namespace's (self NULL), or a handle's method (self its handle, which the thunk
   takes first, ahead of the script's arguments) */
static JSValue api_call_core(ModRt *m, int magic, const lsapi_handle *self, int argc, JSValueConst *argv) {
    JSContext *cx = m->cx;
    const lsapi_function *f = &lsapi_functions[magic];
    const int off = self ? 1 : 0;
    /* a result cached for this frame: what the call would give again (its checks hold for the whole frame: grants and
       features do not change while a mod runs) */
    if (f->cache_frame && !argc && m->cache[magic].valid && m->cache[magic].frame == modrt_frame_no)
        return JS_DupValue(cx, m->cache[magic].value);
    char what[96];
    if (f->handle >= 0) {
        char name[80];
        snprintf(name, sizeof name, "%s.%s", lsapi_handle_types[f->handle].name, f->name);
        member_what(what, sizeof what, -1, name, "()");
    } else {
        member_what(what, sizeof what, f->ns, f->name, "()");
    }
    m->message[0] = 0, m->fields[0][0] = 0, m->fields[1][0] = 0;
    if (argc > MODRT_ARGS) {
        lsapi_result res;
        memset(&res, 0, sizeof res);
        res.arg = MODRT_ARGS, res.name_arg = -1;
        modrt_message(&m->api, "more than %d arguments", MODRT_ARGS);
        return throw_status(m, what, LSAPI_E_ARGUMENT, &res, argc, argv);
    }
    /* a trailing options record given as undefined is left out (grant(item, undefined) is grant(item)): the thunk says
       whether that one may be (a parameter with optional = true), as for a call that did not pass it */
    if (argc > 0 && argc <= 32 && (f->record_args >> (argc - 1) & 1u) && JS_IsUndefined(argv[argc - 1])) argc--;
    /* (vals[0] is a method's handle; the script's argument i is vals[off + i]: the thunk counts the script's, so res.arg
       names the script's argument) */
    lsapi_value vals[MODRT_ARGS + 1];
    Held held[MODRT_ARGS + 1];
    if (self) {
        memset(&vals[0], 0, sizeof vals[0]);
        vals[0].kind = LSAPI_V_HANDLE, vals[0].as.handle = *self;
        held[0].cstr = NULL, held[0].bytes = NULL, held[0].rec = NULL;
    }
    /* a structured argument the adapter refused: which, and why (its message, when the thunk refuses that argument) */
    int refused = -1;
    char refused_why[200] = "";
    /* the callback argument, kept as a slot of the mod's subscriptions while the call runs (and after it, as the
       Subscription the call returns, when it returns one) */
    uint32_t cb = 0;
    int cb_slot = -1;
    for (int i = 0; i < argc; i++) {
        if (i == f->callback_arg) {
            memset(&vals[off + i], 0, sizeof vals[off + i]);
            memset(&held[off + i], 0, sizeof held[off + i]);
            if (!JS_IsFunction(cx, argv[i])) {   /* (LSAPI_V_NULL: the thunk refuses it, with this) */
                if (refused < 0) refused = i, snprintf(refused_why, sizeof refused_why, "is not a function");
                continue;
            }
            cb_slot = sub_slot(m, MODRT_CALLBACK, argv[i], &cb, what);
            if (cb_slot < 0) {
                release(cx, held, off + i);
                return JS_EXCEPTION;
            }
            vals[off + i].kind = LSAPI_V_CALLBACK;
            vals[off + i].as.callback = cb;
            continue;
        }
        const int structured = i < 32 && (f->json_args >> i & 1u), record = i < 32 && (f->record_args >> i & 1u);
        char why[200] = "";
        if (structured ? !to_json(m, argv[i], &vals[off + i], &held[off + i], why, sizeof why)
            : record ? !to_fields(m, argv[i], &vals[off + i], &held[off + i], why, sizeof why)
                     : !to_value(m, argv[i], &vals[off + i], &held[off + i])) {
            release(cx, held, off + i + 1);   /* (this one's too: each converter set its Held first) */
            if (cb) slot_free(m, cb);
            return JS_EXCEPTION;
        }
        if (why[0] && refused < 0) refused = i, snprintf(refused_why, sizeof refused_why, "%s", why);
    }
    lsapi_result res;
    lsapi_scratch scratch;
    memset(&res, 0, sizeof res);
    res.arg = -1, res.name_arg = -1;
    /* (a callback the service calls at once can call the API again: what this call holds is put back after it) */
    const uint32_t outer_cb = m->call_callback;
    JSValue outer_promise = m->call_promise;
    const uint64_t outer_promise_id = m->call_promise_id;
    m->call_callback = cb;
    m->call_promise = JS_UNDEFINED, m->call_promise_id = 0;
    /* (its time, for the cost a slow callback's warning tells: ModRtCost) */
    const int64_t call_t0 = hos_now_ns();
    m->api.result_key = 0;
    lsapi_status st = f->call(&m->api, vals, (size_t)(argc + off), &res, &scratch);
    if (st == LSAPI_E_ARGUMENT && res.arg == refused && !m->message[0]) modrt_message(&m->api, "%s", refused_why);
    /* Bytes and handles are offered to a `value` parameter (log's parts) as their text, which is what such a parameter
       takes (longshot_api.h's lsapi_arg_value): the thunk checked every argument before it called the service, so asking
       again is safe */
    for (int tries = 0; st == LSAPI_E_ARGUMENT && tries < argc && res.arg >= 0 && res.arg < argc &&
                        (vals[off + res.arg].kind == LSAPI_V_BYTES || vals[off + res.arg].kind == LSAPI_V_HANDLE);
         tries++) {
        const int k = res.arg;
        if (!as_text(m, argv[k], &vals[off + k], &held[off + k])) {
            release(cx, held, argc + off);
            return JS_EXCEPTION;
        }
        m->message[0] = 0, m->fields[0][0] = 0, m->fields[1][0] = 0;
        st = f->call(&m->api, vals, (size_t)(argc + off), &res, &scratch);
    }
    m->call_callback = outer_cb;
    JSValue promise = m->call_promise;
    const uint64_t promise_id = m->call_promise_id;
    m->call_promise = outer_promise, m->call_promise_id = outer_promise_id;
    /* a handle released: its events' subscriptions go with it (they would never fire again) */
    if (st == LSAPI_OK && self && f->handle >= 0 && magic == lsapi_handle_types[f->handle].release)
        for (int i = 0; i < m->nsubs; i++) {
            ModRtSub *sub = &m->subs[i];
            if (!sub->has_handle || JS_IsUndefined(sub->fn) || sub->event < 0 || lsapi_events[sub->event].handle != f->handle ||
                sub->handle.id != self->id || sub->handle.generation != self->generation)
                continue;
            modrt_sub_clear(m, sub);   /* (a listener running now holds its own reference: fire) */
            m->livesubs--;
        }
    JSValue out;
    if (st == LSAPI_THREW) out = JS_EXCEPTION;   /* (a callback the service called threw: its exception is pending) */
    else if (st != LSAPI_OK) out = throw_status(m, what, st, &res, argc, argv);
    else if (f->async && !JS_IsUndefined(promise)) out = JS_DupValue(cx, promise);
    else if (f->async) out = throw_error(m, LSAPI_E_HOST, 0, NULL, "%s: no Promise was made for it (a bug in Longshot)", what);
    else if (f->subscribes) out = cb_slot >= 0 ? subscription(m, cb, cb_slot)
                                                : throw_error(m, LSAPI_E_HOST, 0, NULL, "%s: no callback (a bug in Longshot)", what);
    else if (res.value.kind == LSAPI_V_HANDLE && f->result_handle >= 0)
        out = handle_object(m, f->result_handle, res.value.as.handle);
    else if (st == LSAPI_OK && m->api.result_key && res.value.kind == LSAPI_V_LIST) {
        /* a result its service numbered: the frozen value made of it this frame, or made now and kept (lsapi_ctx) */
        const uint64_t key = m->api.result_key;
        int k = 0;
        while (k < MODRT_KEYED && !(m->keyed[k].key == key && m->keyed[k].frame == modrt_frame_no)) k++;
        if (k < MODRT_KEYED) {
            out = JS_DupValue(cx, m->keyed[k].value);
        } else {
            out = from_value(m, &res.value, 1);
            if (!JS_IsException(out)) {
                k = m->next_keyed;
                m->next_keyed = (m->next_keyed + 1) % MODRT_KEYED;
                JS_FreeValue(cx, m->keyed[k].value);
                m->keyed[k].value = JS_DupValue(cx, out);
                m->keyed[k].key = key, m->keyed[k].frame = modrt_frame_no;
            }
        }
    }
    else out = from_value(m, &res.value, f->cache_frame);
    if (promise_id && (st != LSAPI_OK || JS_IsException(out))) promise_drop(m, promise_id);   /* (never handed out) */
    JS_FreeValue(cx, promise);
    if (cb && (!f->subscribes || st != LSAPI_OK || JS_IsException(out))) slot_free(m, cb);   /* (let go: the call is over) */
    if (magic == LSAPI_FN_DEV_KEEP && !JS_IsException(out)) out = modrt_dev_kept(m, out);
    release(cx, held, argc + off);
    modrt_cost_host(m, f->path, hos_now_ns() - call_t0);   /* (the service and the script's value made of its result) */
    if (f->cache_frame && !JS_IsException(out)) {
        JS_FreeValue(cx, m->cache[magic].value);
        m->cache[magic].value = JS_DupValue(cx, out);
        m->cache[magic].frame = modrt_frame_no;
        m->cache[magic].valid = 1;
    }
    return out;
}

static JSValue api_call(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic) {
    (void)this_val;
    return api_call_core((ModRt *)JS_GetContextOpaque(cx), magic, NULL, argc, argv);
}

/* A namespace function's method on its handle's prototype (lsapi_function.method): the function with the handle first.
   On anything that is not a handle of its type (a method taken off its object and called alone, or on another kind of
   handle) it is the function called with that as its first argument, which the thunk refuses as it refuses any argument */
static JSValue api_proto_method(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic) {
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    if (argc >= MODRT_ARGS) return api_call_core(m, magic, NULL, argc, argv);   /* (refused there: too many arguments) */
    JSValueConst args[MODRT_ARGS];
    args[0] = this_val;
    for (int i = 0; i < argc; i++) args[i + 1] = argv[i];
    return api_call_core(m, magic, NULL, argc + 1, args);
}

/* ---- handles: objects a call gives the mod (types.toml [[handle]]), each its lsapi_handle and its own members ---- */

/* A handle's method: data is [the function's index, the handle's id, its generation] */
static JSValue api_method(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic,
                          JSValueConst *data) {
    (void)this_val, (void)magic;
    int32_t fn = 0, id = 0, gen = 0;
    JS_ToInt32(cx, &fn, data[0]);
    JS_ToInt32(cx, &id, data[1]);
    JS_ToInt32(cx, &gen, data[2]);
    const lsapi_handle h = {(uint32_t)id, (uint32_t)gen, (uint32_t)lsapi_functions[fn].handle};
    return api_call_core((ModRt *)JS_GetContextOpaque(cx), fn, &h, argc, argv);
}

static JSValue api_on_handle(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic,
                             JSValueConst *data);

/* The object of a handle: of the handle class (so it crosses back as LSAPI_V_HANDLE, its id, generation and type kept
   inside where no script reaches them), with its type's prototype (the namespace's methods that take it first, frozen),
   its own methods, its events (each an object with on()), and [Symbol.dispose] the same function as its release; frozen */
static JSValue handle_object(ModRt *m, int type, lsapi_handle h) {
    JSContext *cx = m->cx;
    /* (a handle of no schema type, a value a service gave as LSAPI_V_HANDLE: the class's object alone, no members) */
    const int typed = type >= 0 && type < LSAPI_HANDLE_COUNT;
    if (typed) h.type = (uint32_t)type;
    JSValue obj = typed && !JS_IsUndefined(m->handle_proto[type])
                      ? JS_NewObjectProtoClass(cx, m->handle_proto[type], m->handle_class)
                      : JS_NewObjectClass(cx, (int)m->handle_class);
    if (JS_IsException(obj)) return obj;
    lsapi_handle *copy = (lsapi_handle *)js_malloc(cx, sizeof *copy);
    if (!copy) {
        JS_FreeValue(cx, obj);
        return JS_EXCEPTION;
    }
    *copy = h;
    JS_SetOpaque(obj, copy);
    int ok = 1;
    for (int i = 0; ok && i < LSAPI_FN_COUNT; i++) {
        if (lsapi_functions[i].handle != type) continue;
        JSValue data[3] = {JS_NewInt32(cx, i), JS_NewInt32(cx, (int32_t)h.id), JS_NewInt32(cx, (int32_t)h.generation)};
        JSValue fn = JS_NewCFunctionData(cx, api_method, 0, 0, 3, data);
        ok = !JS_IsException(fn) &&
             JS_DefinePropertyValueStr(cx, obj, lsapi_functions[i].name, JS_DupValue(cx, fn), JS_PROP_ENUMERABLE) >= 0 &&
             (i != lsapi_handle_types[type].release ||
              JS_DefinePropertyValue(cx, obj, m->atom_dispose, JS_DupValue(cx, fn), 0) >= 0);
        JS_FreeValue(cx, fn);
    }
    for (int i = 0; ok && i < LSAPI_EVENT_COUNT; i++) {
        if (lsapi_events[i].handle != type) continue;
        JSValue ev = JS_NewObject(cx);
        JSValue data[3] = {JS_NewInt32(cx, i), JS_NewInt32(cx, (int32_t)h.id), JS_NewInt32(cx, (int32_t)h.generation)};
        JSValue on = JS_IsException(ev) ? JS_EXCEPTION : JS_NewCFunctionData(cx, api_on_handle, 1, 0, 3, data);
        ok = !JS_IsException(on) && JS_DefinePropertyValueStr(cx, ev, "on", on, JS_PROP_ENUMERABLE) >= 0 &&
             JS_FreezeObject(cx, ev) >= 0 &&
             JS_DefinePropertyValueStr(cx, obj, lsapi_events[i].name, JS_DupValue(cx, ev), JS_PROP_ENUMERABLE) >= 0;
        JS_FreeValue(cx, ev);
    }
    if (!ok || JS_FreezeObject(cx, obj) < 0) {
        JS_FreeValue(cx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

/* ---- events: each an object whose on(listener, options) subscribes; a subscription's off() ---- */

/* Each round of lsapi_host_fire has a number; a subscription made during a round waits for the next one (its slot may be
   one the round has not reached yet) */
static uint64_t fire_round;

/* A slot of the mod's subscriptions for sub (an event's listener, a handle's, a filter's, or a callback: event
   MODRT_CALLBACK; sub's fn is duplicated here, its id and round set), its id in *id: the
   slot's index, or -1 with the script's exception pending (LimitError past MODRT_SUBSCRIPTIONS, out of memory). A free slot
   (one taken off) first, else a new one: the slots stored are bounded, not only the live ones */
static int sub_take(ModRt *m, ModRtSub sub, uint32_t *id_out, const char *what) {
    JSContext *cx = m->cx;
    int slot = 0;
    while (slot < m->nsubs && !JS_IsUndefined(m->subs[slot].fn)) slot++;
    if (slot == m->nsubs && m->nsubs >= MODRT_SUBSCRIPTIONS) {
        throw_error(m, LSAPI_E_LIMIT, 0, NULL, "%s: a mod may have %d subscriptions and callbacks at once", what,
                    MODRT_SUBSCRIPTIONS);
        return -1;
    }
    if (slot == m->nsubs && m->nsubs == m->capsubs) {
        const int cap = m->capsubs ? m->capsubs * 2 : 8;
        ModRtSub *grown = (ModRtSub *)realloc(m->subs, sizeof *grown * (size_t)cap);
        if (!grown) {
            JS_ThrowOutOfMemory(cx);
            return -1;
        }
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
    sub.id = id, sub.round = fire_round, sub.fn = JS_DupValue(cx, sub.fn);
    m->subs[slot] = sub;
    if (slot == m->nsubs) m->nsubs++;
    m->livesubs++;
    *id_out = id;
    return slot;
}

/* A callback's or a plain event's slot (sub_take): no filter, no handle */
static int sub_slot(ModRt *m, int event, JSValueConst fn, uint32_t *id_out, const char *what) {
    ModRtSub sub;
    memset(&sub, 0, sizeof sub);
    sub.event = event, sub.filter = -1, sub.fn = fn;
    return sub_take(m, sub, id_out, what);
}

/* The slot of a live callback, or -1 */
static int callback_slot(const ModRt *m, uint32_t cb) {
    for (int i = 0; cb && i < m->nsubs; i++)
        if (m->subs[i].id == cb && m->subs[i].event == MODRT_CALLBACK && !JS_IsUndefined(m->subs[i].fn)) return i;
    return -1;
}

/* A slot let go (its id no longer live) */
static void slot_free(ModRt *m, uint32_t id) {
    for (int i = 0; i < m->nsubs; i++)
        if (m->subs[i].id == id && !JS_IsUndefined(m->subs[i].fn)) {
            modrt_sub_clear(m, &m->subs[i]);
            m->livesubs--;
            return;
        }
}

int modrt_callback_live(const ModRt *m, uint32_t cb) { return callback_slot(m, cb) >= 0; }

JSValue modrt_callback_fn(ModRt *m, uint32_t cb) {
    const int slot = callback_slot(m, cb);
    return slot < 0 || m->stopped ? JS_UNDEFINED : JS_DupValue(m->cx, m->subs[slot].fn);
}

void modrt_callback_release(ModRt *m, uint32_t cb) {
    if (callback_slot(m, cb) >= 0) slot_free(m, cb);
}

int modrt_callback_fire(ModRt *m, uint32_t cb, const char *where) {
    const int slot = callback_slot(m, cb);
    if (slot < 0 || m->stopped) return 0;
    JSValue fn = JS_DupValue(m->cx, m->subs[slot].fn);   /* (it may take itself off while it runs) */
    JS_UpdateStackTop(m->rt);
    modrt_call(m, fn, 0, NULL, where, MODRT_CALLBACK_NS);
    JS_FreeValue(m->cx, fn);
    return 1;
}

lsapi_status lsapi_host_callback_call(lsapi_ctx *ctx, lsapi_callback cb, lsapi_str *result) {
    ModRt *m = ctx->mod;
    const int slot = callback_slot(m, cb);
    *result = (lsapi_str){"null", 4};
    if (slot < 0 || cb != m->call_callback) {
        modrt_message(ctx, "the callback is not this call's");
        return LSAPI_E_HOST;
    }
    JSValue fn = JS_DupValue(m->cx, m->subs[slot].fn);
    JSValue r = JS_Call(m->cx, fn, JS_UNDEFINED, 0, NULL);   /* (inside the mod's call: under its budget and its deadline) */
    JS_FreeValue(m->cx, fn);
    if (JS_IsException(r)) return LSAPI_THREW;
    char *text = NULL, why[200] = "";
    size_t len = 0;
    const int ok = modrt_value_json(m, r, &text, &len, why, sizeof why);
    JS_FreeValue(m->cx, r);
    if (ok < 0) return LSAPI_THREW;
    if (!ok) {
        modrt_message(ctx, "the callback's result is not a value (reference.md#values): %s", why);
        return LSAPI_E_ARGUMENT;
    }
    free(m->callback_json);
    m->callback_json = text;
    *result = (lsapi_str){text, len};
    return LSAPI_OK;
}

/* A slot's function and event filter let go (its other fields kept: a filter's claim is given back by its caller) */
void modrt_sub_clear(ModRt *m, ModRtSub *s) {
    if (m->cx) JS_FreeValue(m->cx, s->fn);
    s->fn = JS_UNDEFINED;
    free(s->match);
    s->match = NULL;
}

/* off(), and [Symbol.dispose], of one subscription: the same function. Taking it off twice does nothing. A filter's
   exclusive subscription gives its claim back */
static JSValue api_off(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic, JSValueConst *data) {
    (void)this_val, (void)argc, (void)argv, (void)magic;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    int32_t id = 0, slot = -1;
    JS_ToInt32(cx, &id, data[0]);
    JS_ToInt32(cx, &slot, data[1]);
    if (slot >= 0 && slot < m->nsubs && m->subs[slot].id == (uint32_t)id && !JS_IsUndefined(m->subs[slot].fn)) {
        /* (a listener running now holds its own reference: lsapi_host_fire) */
        modrt_sub_clear(m, &m->subs[slot]);
        m->livesubs--;
        if (m->subs[slot].exclusive && m->subs[slot].filter >= 0)
            modrt_claim_release(m, lsapi_filters[m->subs[slot].filter].claim);
        m->subs[slot].exclusive = 0;
    }
    return JS_UNDEFINED;
}

/* The Subscription of slot (id): a frozen object whose off() and [Symbol.dispose] are one function */
static JSValue subscription(ModRt *m, uint32_t id, int slot) {
    JSContext *cx = m->cx;
    JSValue data[2] = {JS_NewInt32(cx, (int32_t)id), JS_NewInt32(cx, slot)};
    JSValue sub = JS_NewObject(cx), off = JS_NewCFunctionData(cx, api_off, 0, 0, 2, data);
    if (JS_IsException(sub) || JS_IsException(off) ||
        JS_DefinePropertyValueStr(cx, sub, "off", JS_DupValue(cx, off), JS_PROP_ENUMERABLE) < 0 ||
        JS_DefinePropertyValue(cx, sub, m->atom_dispose, JS_DupValue(cx, off), 0) < 0 || JS_FreezeObject(cx, sub) < 0) {
        JS_FreeValue(cx, off);
        JS_FreeValue(cx, sub);
        return JS_EXCEPTION;
    }
    JS_FreeValue(cx, off);
    return sub;
}

/* The checks every subscribe makes, in the thunks' order: where it runs, the permission and the feature. 1, or 0 with the
   error thrown */
static int sub_enter(ModRt *m, const char *what, lsapi_permission permission, lsapi_feature feature, int argc,
                     JSValueConst *argv) {
    lsapi_result res;
    memset(&res, 0, sizeof res);
    res.arg = -1, res.name_arg = -1;
    m->message[0] = 0, m->fields[0][0] = 0, m->fields[1][0] = 0;
    if (m->api.where != LSAPI_CONTEXT_MOD) return throw_status(m, what, LSAPI_E_CONTEXT, &res, argc, argv), 0;
    if (!lsapi_host_granted(&m->api, permission)) {
        res.permission = permission;
        return throw_status(m, what, LSAPI_E_PERMISSION, &res, argc, argv), 0;
    }
    if (!lsapi_host_feature(feature)) {
        res.feature = feature;
        return throw_status(m, what, LSAPI_E_NOT_AVAILABLE, &res, argc, argv), 0;
    }
    return 1;
}

/* An event's options (SubscribeOptions): none yet, so an object with no field of its own, or nothing. 1, or 0 thrown */
static int no_options(ModRt *m, const char *what, int argc, JSValueConst *argv) {
    JSContext *cx = m->cx;
    if (argc < 1 || !JS_IsFunction(cx, argv[0]))
        return throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s needs a function as its first argument", what), 0;
    if (argc > 2)
        return throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s takes a listener and its options, given %d arguments", what,
                           argc), 0;
    if (argc == 2 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsObject(argv[1]) || JS_IsFunction(cx, argv[1]))
            return throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s: its options are an object (SubscribeOptions)", what), 0;
        JSPropertyEnum *tab = NULL;
        uint32_t n = 0;
        if (JS_GetOwnPropertyNames(cx, &tab, &n, argv[1], JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) return 0;
        const char *first = n ? JS_AtomToCString(cx, tab[0].atom) : NULL;
        JS_FreePropertyEnum(cx, tab, n);
        if (n) {
            throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s: its options have no field \"%s\" in API %s", what,
                        first ? first : "?", LSAPI_VERSION);
            JS_FreeCString(cx, first);
            return 0;
        }
    }
    return 1;
}

/* A subscription made (sub_take) and its object with off() and [Symbol.dispose]. sub's event filter (match) is the
   slot's from here, or freed when there is none */
static JSValue subscribe(ModRt *m, const char *what, ModRtSub sub) {
    uint32_t id;
    const int slot = sub_take(m, sub, &id, what);
    if (slot < 0) {
        free(sub.match);
        return JS_EXCEPTION;
    }
    JSValue obj = subscription(m, id, slot);
    if (JS_IsException(obj)) slot_free(m, id);
    return obj;
}

/* A filtered event's filter (lsapi_event_info.filter), from on()'s second argument: checked by the event's parse, then
   kept as one block: the filter's struct, its strings copied after it (the struct's lsapi_str pointing there). NULL with
   the script's exception pending, or with *refused set (its message in m->message) when the filter is not one */
static void *make_filter(ModRt *m, const lsapi_event_info *ev, JSValueConst v, int *refused) {
    *refused = 0;
    lsapi_value val;
    Held held;
    char why[200] = "";
    if (!to_fields(m, v, &val, &held, why, sizeof why)) {
        release(m->cx, &held, 1);
        return NULL;
    }
    void *parsed = calloc(1, ev->filter_size ? ev->filter_size : 1);
    const char *bad = NULL;
    if (!parsed) {
        release(m->cx, &held, 1);
        JS_ThrowOutOfMemory(m->cx);
        return NULL;
    }
    if (why[0] || !ev->parse_filter(&val, parsed, &bad)) {
        modrt_message(&m->api, "its filter (%s) %s", ev->filter, why[0] ? why : bad ? bad : "is not one");
        free(parsed);
        release(m->cx, &held, 1);
        *refused = 1;
        return NULL;
    }
    size_t extra = 0;
    for (size_t i = 0; i < ev->filter_count; i++) {
        const lsapi_filter_field *f = &ev->filter_fields[i];
        if (f->kind == LSAPI_T_STRING && *(const bool *)((const char *)parsed + f->has_offset))
            extra += ((const lsapi_str *)((const char *)parsed + f->offset))->len + 1;
    }
    char *block = (char *)malloc(ev->filter_size + extra);
    if (!block) {
        free(parsed);
        release(m->cx, &held, 1);
        JS_ThrowOutOfMemory(m->cx);
        return NULL;
    }
    memcpy(block, parsed, ev->filter_size);
    char *text = block + ev->filter_size;
    for (size_t i = 0; i < ev->filter_count; i++) {
        const lsapi_filter_field *f = &ev->filter_fields[i];
        if (f->kind != LSAPI_T_STRING || !*(const bool *)(block + f->has_offset)) continue;
        lsapi_str *s = (lsapi_str *)(block + f->offset);
        if (s->len) memcpy(text, s->ptr, s->len);
        text[s->len] = 0;
        s->ptr = text;
        text += s->len + 1;
    }
    free(parsed);
    release(m->cx, &held, 1);
    return block;
}

/* Whether a payload is one the filter takes: each field the filter gave equals the payload's, and a payload without
   that field (an optional one absent) never matches it (NULL: every payload) */
static int filter_takes(const lsapi_event_info *ev, const void *filter, const void *payload) {
    if (!filter) return 1;
    for (size_t i = 0; i < ev->filter_count; i++) {
        const lsapi_filter_field *f = &ev->filter_fields[i];
        const char *a = (const char *)filter + f->offset, *b = (const char *)payload + f->payload_offset;
        if (!*(const bool *)((const char *)filter + f->has_offset)) continue;
        if (f->payload_has_offset != LSAPI_NO_HAS && !*(const bool *)((const char *)payload + f->payload_has_offset))
            return 0;
        switch (f->kind) {
        case LSAPI_T_BOOL:
            if (*(const bool *)a != *(const bool *)b) return 0;
            break;
        case LSAPI_T_INT:
            if (*(const int64_t *)a != *(const int64_t *)b) return 0;
            break;
        case LSAPI_T_ENUM:
            if (*(const int *)a != *(const int *)b) return 0;
            break;
        case LSAPI_T_STRING: {
            const lsapi_str *x = (const lsapi_str *)a, *y = (const lsapi_str *)b;
            if (x->len != y->len || (x->len && memcmp(x->ptr, y->ptr, x->len))) return 0;
            break;
        }
        default: return 0;
        }
    }
    return 1;
}

/* An event's on(listener, options): magic is the event's index in lsapi_events */
static JSValue api_on(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic) {
    (void)this_val;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    const lsapi_event_info *ev = &lsapi_events[magic];
    char what[128];
    member_what(what, sizeof what, ev->ns, ev->name, ".on()");
    if (!sub_enter(m, what, ev->permission, ev->feature, argc, argv)) return JS_EXCEPTION;
    /* a filtered event's filter (its record, checked as an argument is), or the options (SubscribeOptions) */
    void *match = NULL;
    if (ev->filter && argc == 2 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsFunction(cx, argv[0]))
            return throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s needs a function as its first argument", what);
        int refused = 0;
        match = make_filter(m, ev, argv[1], &refused);
        if (!match && refused) return throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s: %s", what, m->message);
        if (!match) return JS_EXCEPTION;
    } else if (ev->filter_required) {   /* (a watched event: what the listener is to be told of, named) */
        if (!JS_IsFunction(cx, argv[0]))
            return throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s needs a function as its first argument", what);
        return throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s needs its filter (%s) as its second argument", what,
                           ev->filter);
    } else if (!no_options(m, what, argc, argv)) {
        return JS_EXCEPTION;
    }
    if (ev->filter_required) {
        int given = 0;
        for (size_t i = 0; i < ev->filter_count && !given; i++)
            given = *(const bool *)((const char *)match + ev->filter_fields[i].has_offset);
        if (!given) {
            free(match);
            return throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s: its filter (%s) names nothing: give one of its fields",
                               what, ev->filter);
        }
        if (modrt_watch_refused(m, magic, &match)) {   /* (the service's own refusal: host/modapi/game_events.c) */
            free(match);
            return JS_EXCEPTION;
        }
    }
    ModRtSub sub;
    memset(&sub, 0, sizeof sub);
    sub.event = magic, sub.filter = -1, sub.fn = argv[0], sub.match = match;
    return subscribe(m, what, sub);
}

/* A handle's event's on(listener, options): data is [the event's index, the handle's id, its generation]. Only that
   handle's fire reaches it (lsapi_host_fire_handle); a released handle's events never fire again */
static JSValue api_on_handle(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic,
                             JSValueConst *data) {
    (void)this_val, (void)magic;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    int32_t event = 0, id = 0, gen = 0;
    JS_ToInt32(cx, &event, data[0]);
    JS_ToInt32(cx, &id, data[1]);
    JS_ToInt32(cx, &gen, data[2]);
    const lsapi_event_info *ev = &lsapi_events[event];
    char what[128];
    snprintf(what, sizeof what, "%s.%s.on()", ev->handle >= 0 ? lsapi_handle_types[ev->handle].name : "?", ev->name);
    if (!sub_enter(m, what, ev->permission, ev->feature, argc, argv) || !no_options(m, what, argc, argv))
        return JS_EXCEPTION;
    ModRtSub sub;
    memset(&sub, 0, sizeof sub);
    sub.event = event, sub.filter = -1, sub.fn = argv[0], sub.has_handle = 1;
    sub.handle = (lsapi_handle){(uint32_t)id, (uint32_t)gen};
    return subscribe(m, what, sub);
}

/* A filter's subscribe, `name(filter, options?)`: magic is the filter's index in lsapi_filters. options is FilterOptions:
   `exclusive` (a boolean) takes the filter's claim, refused with ClaimError when another mod holds or declares it */
static JSValue api_filter(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic) {
    (void)this_val;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    const lsapi_filter_info *fi = &lsapi_filters[magic];
    char what[128];
    member_what(what, sizeof what, fi->ns, fi->name, "()");
    if (!sub_enter(m, what, fi->permission, fi->feature, argc, argv)) return JS_EXCEPTION;
    if (argc < 1 || !JS_IsFunction(cx, argv[0]))
        return throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s needs a function as its first argument", what);
    if (argc > 2)
        return throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s takes a filter and its options, given %d arguments", what,
                           argc);
    int exclusive = 0;
    if (argc == 2 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsObject(argv[1]) || JS_IsFunction(cx, argv[1]) || JS_IsArray(argv[1]))
            return throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s: its options are an object (FilterOptions)", what);
        JSPropertyEnum *tab = NULL;
        uint32_t n = 0;
        if (JS_GetOwnPropertyNames(cx, &tab, &n, argv[1], JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) return JS_EXCEPTION;
        int bad = 0;
        for (uint32_t i = 0; i < n && !bad; i++) {
            const char *key = JS_AtomToCString(cx, tab[i].atom);
            JSValue v = key ? JS_GetProperty(cx, argv[1], tab[i].atom) : JS_EXCEPTION;
            if (JS_IsException(v)) bad = 2;
            else if (strcmp(key, "exclusive")) bad = 1;
            else if (JS_IsBool(v)) exclusive = JS_ToBool(cx, v) > 0;
            else if (!JS_IsUndefined(v)) bad = 3;
            if (bad == 1) throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s: its options have no field \"%s\" in API %s", what,
                                      key, LSAPI_VERSION);
            if (bad == 3) throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s: its options' exclusive is a boolean", what);
            JS_FreeValue(cx, v);
            JS_FreeCString(cx, key);
        }
        JS_FreePropertyEnum(cx, tab, n);
        if (bad) return JS_EXCEPTION;
    }
    if (exclusive && !fi->claim)
        return throw_error(m, LSAPI_E_ARGUMENT, 0, NULL, "%s: no filter here may be exclusive", what);
    if (exclusive) {
        char holder[160];
        if (!modrt_claim_take(m, fi->claim, holder, sizeof holder)) {
            JSValue f[2] = {JS_NewString(cx, fi->claim), JS_NewString(cx, holder)};
            JSValue r = throw_error(m, LSAPI_E_CLAIM, 2, f, "%s: the claim \"%s\" is %s's: another mod's filter takes the "
                                    "controller", what, fi->claim, holder);
            JS_FreeValue(cx, f[0]);
            JS_FreeValue(cx, f[1]);
            return r;
        }
    }
    ModRtSub sub;
    memset(&sub, 0, sizeof sub);
    sub.event = -1, sub.filter = magic, sub.fn = argv[0], sub.exclusive = exclusive;
    JSValue r = subscribe(m, what, sub);
    if (JS_IsException(r) && exclusive) modrt_claim_release(m, fi->claim);
    return r;
}

int modrt_filter_subscribed(int filter) {
    int n = 0;
    for (int k = 0; k < modrt_nrunning; k++) {
        const ModRt *m = modrt_running[k];
        if (m->stopped) continue;
        for (int i = 0; i < m->nsubs; i++) n += m->subs[i].filter == filter && !JS_IsUndefined(m->subs[i].fn);
    }
    return n;
}

/* The event's payload checked (a host bug is never delivered): 1 when it may go out */
static int payload_ok(const lsapi_event_info *ev, const void *payload) {
    static int told;
    if (payload && record_ok(ev->payload, payload)) return 1;
    if (!told++) hos_log_at(MODRT_LOG_ERROR, "script runtime: the host gave %s a payload that fails the API's checks: "
                            "not delivered (a bug in Longshot)", ev->path);
    return 0;
}

/* One mod's subscribers of the event (of the one handle, when h is given), in the order it subscribed, each with its own
   copy of the payload and its own budget */
static void fire_mod(ModRt *m, int event, const lsapi_handle *h, const void *payload, uint64_t round, const char *where) {
    const lsapi_event_info *ev = &lsapi_events[event];
    if (m->stopped || !lsapi_host_granted(&m->api, ev->permission)) return;
    const int n = m->nsubs;
    for (int i = 0; i < n && !m->stopped; i++) {
        const ModRtSub *s = &m->subs[i];
        if (s->event != event || JS_IsUndefined(s->fn) || s->round == round) continue;
        if (h && (!s->has_handle || s->handle.id != h->id || s->handle.generation != h->generation)) continue;
        if (!filter_takes(ev, s->match, payload)) continue;
        JSValue fn = JS_DupValue(m->cx, s->fn);   /* (s may move: a listener can subscribe) */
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

/* The listener's name in a fault: "Action.pressed listener", or the namespace's event's */
static void listener_where(char *where, size_t cap, const lsapi_event_info *ev) {
    if (ev->handle >= 0) snprintf(where, cap, "%s.%s listener", lsapi_handle_types[ev->handle].name, ev->name);
    else member_what(where, cap, ev->ns, ev->name, " listener");
}

/* Each subscriber of the event (of the one handle, when h is given), mod by mod in load order, each mod's in the order it
   subscribed, one callback at a time with its own copy of the payload and its own budget. A listener added during the round
   waits for the next one; one taken off is not called. Called by the game services at the event's phase (lsapi_fire_*), on
   the game's main thread */
static void fire(int event, const lsapi_handle *h, const void *payload) {
    if (event < 0 || event >= LSAPI_EVENT_COUNT) return;
    const lsapi_event_info *ev = &lsapi_events[event];
    if (!lsapi_host_feature(ev->feature) || (ev->handle >= 0) != (h != NULL) || !payload_ok(ev, payload)) return;
    char where[96];
    listener_where(where, sizeof where, ev);
    const uint64_t round = ++fire_round;
    for (int k = 0; k < modrt_nrunning; k++) fire_mod(modrt_running[k], event, h, payload, round, where);
}

void lsapi_host_fire(int event, const void *payload) { fire(event, NULL, payload); }

void lsapi_host_fire_handle(int event, lsapi_handle handle, const void *payload) { fire(event, &handle, payload); }

/* An event of scope "mod": one mod's own subscribers (settings.changed, permissions.changed, dev.reloading) */
void lsapi_host_fire_to(lsapi_ctx *ctx, int event, const void *payload) {
    if (!ctx || event < 0 || event >= LSAPI_EVENT_COUNT) return;
    const lsapi_event_info *ev = &lsapi_events[event];
    if (!lsapi_host_feature(ev->feature) || ev->handle >= 0 || !payload_ok(ev, payload)) return;
    char where[96];
    listener_where(where, sizeof where, ev);
    fire_mod(ctx->mod, event, NULL, payload, ++fire_round, where);
}

ModRt *modrt_running_find(const char *id) {
    for (int k = 0; k < modrt_nrunning; k++)
        if (!strcmp(modrt_running[k]->id, id)) return modrt_running[k];
    return NULL;
}

/* ---- asynchronous calls: their Promises, and their settling at the acquire phase ---- */

static uint64_t promise_serial;   /* (main thread: the ids lsapi_host_promise gives, never 0) */

lsapi_promise lsapi_host_promise(lsapi_ctx *ctx) {
    ModRt *m = ctx->mod;
    if (!JS_IsUndefined(m->call_promise)) return 0;   /* (one a call) */
    if (m->npromises >= MODRT_PROMISES) {
        modrt_message(ctx, "a mod may have %d of the API's Promises waiting at once", MODRT_PROMISES);
        return 0;
    }
    if (m->npromises == m->cappromises) {
        const int cap = m->cappromises ? m->cappromises * 2 : 4;
        ModRtPromise *grown = (ModRtPromise *)realloc(m->promises, sizeof *grown * (size_t)cap);
        if (!grown) {
            modrt_message(ctx, "out of memory");
            return 0;
        }
        m->promises = grown, m->cappromises = cap;
    }
    JSValue funcs[2];
    JSValue p = JS_NewPromiseCapability(m->cx, funcs);
    if (JS_IsException(p)) {
        JS_FreeValue(m->cx, JS_GetException(m->cx));
        modrt_message(ctx, "out of memory");
        return 0;
    }
    const uint64_t id = ++promise_serial;
    m->promises[m->npromises++] = (ModRtPromise){id, funcs[0], funcs[1], JS_UNDEFINED};
    m->call_promise = p, m->call_promise_id = id;
    return id;
}

/* A Promise taken out of its mod's table: 1 with its functions in *out (the caller's to free), 0 when it is not there */
static int promise_take(ModRt *m, uint64_t id, ModRtPromise *out) {
    for (int i = 0; i < m->npromises; i++)
        if (m->promises[i].id == id) {
            *out = m->promises[i];
            memmove(&m->promises[i], &m->promises[i + 1], sizeof *m->promises * (size_t)(m->npromises - i - 1));
            m->npromises--;
            return 1;
        }
    return 0;
}

static void promise_free(ModRt *m, ModRtPromise *p) {
    JS_FreeValue(m->cx, p->resolve);
    JS_FreeValue(m->cx, p->reject);
    JS_FreeValue(m->cx, p->parts);
}

/* (the host's readers told of a Promise let go unsettled, and of the settled answers taken: modrt_promise_hooks) */
static void (*promise_gone_fn)(uint64_t id);
static void (*settled_taken_fn)(void);
void modrt_promise_hooks(void (*gone)(uint64_t id), void (*taken)(void)) { promise_gone_fn = gone, settled_taken_fn = taken; }
void modrt_promise_gone(uint64_t id) {
    if (promise_gone_fn) promise_gone_fn(id);
}

static void promise_drop(ModRt *m, uint64_t id) {
    ModRtPromise p;
    if (promise_take(m, id, &p)) promise_free(m, &p), modrt_promise_gone(id);
}

/* The settlements waiting for the next acquire phase: from any thread, under a short spin lock */
typedef struct Settled {
    uint64_t id;
    int status;
    lsapi_value_kind kind;
    bool b;
    int64_t i;
    double n;
    char *text;           /* a string's or a JSON value's text, or an error's message (malloc'd, a NUL at text[len]) */
    size_t len;
    int part;             /* 0 a whole answer; 1 a part of one (a JSON array), 2 its last part (modrt_settle_part) */
    struct Settled *next;
} Settled;
static Settled *settled_first, **settled_last = &settled_first;
static char settled_lock;
static size_t settled_bytes;   /* (the texts queued and not yet handed over: modrt_settled_bytes) */

static void settled_put(Settled *s) {
    __atomic_add_fetch(&settled_bytes, s->len, __ATOMIC_RELAXED);
    while (__atomic_test_and_set(&settled_lock, __ATOMIC_ACQUIRE)) {}
    *settled_last = s;
    settled_last = &s->next;
    __atomic_clear(&settled_lock, __ATOMIC_RELEASE);
}

size_t modrt_settled_bytes(void) { return __atomic_load_n(&settled_bytes, __ATOMIC_RELAXED); }

int modrt_settle_part(lsapi_promise promise, char *json, size_t len, int last) {
    Settled *s = promise && json ? (Settled *)calloc(1, sizeof *s) : NULL;
    if (!s) {
        free(json);
        return 0;
    }
    s->id = promise, s->status = LSAPI_OK, s->kind = LSAPI_V_JSON, s->text = json, s->len = len, s->part = last ? 2 : 1;
    settled_put(s);
    return 1;
}

void lsapi_host_settle(lsapi_promise promise, int status, const lsapi_value *value, const char *message) {
    if (!promise) return;
    Settled *s = (Settled *)calloc(1, sizeof *s);
    if (!s) return;   /* (out of memory: the Promise stays pending, as a stopped mod's does) */
    s->id = promise, s->status = status, s->kind = value ? value->kind : LSAPI_V_NULL;
    const char *text = NULL;
    size_t len = 0;
    if (status != LSAPI_OK) text = message ? message : "", len = strlen(text);
    else if (value && (value->kind == LSAPI_V_STRING || value->kind == LSAPI_V_JSON))
        text = value->as.s.ptr ? value->as.s.ptr : "", len = value->as.s.len;
    else if (value && value->kind == LSAPI_V_BYTES)   /* (files.bytes: copied, as a string's text is) */
        text = value->as.bytes.ptr ? (const char *)value->as.bytes.ptr : "", len = value->as.bytes.len;
    else if (value) s->b = value->as.b, s->i = value->as.i, s->n = value->as.n;
    if (text && !(s->text = (char *)malloc(len + 1))) {
        free(s);
        return;
    }
    if (text) memcpy(s->text, text, len), s->text[len] = 0, s->len = len;
    settled_put(s);
}

/* A part of an answer handed over: its members appended to the Promise's (p->parts), the Promise resolved with them all at
   the last part. 0 when its value could not be made (the mod faulted, the Promise dropped) */
static int settle_part(ModRt *m, ModRtPromise *p, const Settled *s) {
    JSValue got = JS_ParseJSON(m->cx, s->text, s->len, "<value>");   /* (parsed where it is: its text ends with a NUL) */
    int ok = !JS_IsException(got) && JS_IsArray(got);
    if (ok && JS_IsUndefined(p->parts)) {
        p->parts = got;
        got = JS_UNDEFINED;
    } else if (ok) {
        int64_t have = 0, more = 0;
        ok = JS_GetLength(m->cx, p->parts, &have) >= 0 && JS_GetLength(m->cx, got, &more) >= 0;
        for (int64_t i = 0; ok && i < more; i++)
            ok = have + i < 0xFFFFFFFFll && JS_DefinePropertyValueUint32(m->cx, p->parts, (uint32_t)(have + i),
                                                                       JS_GetPropertyInt64(m->cx, got, i), JS_PROP_C_W_E | JS_PROP_THROW) >= 0;
            /* (defined, not set: no setter of a mod's on the way runs) */
    }
    if (JS_IsException(got) || !ok) JS_FreeValue(m->cx, JS_GetException(m->cx));
    JS_FreeValue(m->cx, got);
    if (!ok) return 0;
    if (s->part == 2) {
        ModRtPromise whole;
        promise_take(m, s->id, &whole);
        modrt_call(m, whole.resolve, 1, &whole.parts, "a Promise's continuation", MODRT_CALLBACK_NS);
        promise_free(m, &whole);
    }
    return 1;
}

/* (spec 7.5: what the settlements of one frame may cost, all mods together; the rest wait for the next frame, in order) */
#define MODRT_SETTLE_A_FRAME 64
#define MODRT_SETTLE_NS 2000000LL

void modrt_promises_settle(void) {
    while (__atomic_test_and_set(&settled_lock, __ATOMIC_ACQUIRE)) {}
    Settled *list = settled_first;
    settled_first = NULL, settled_last = &settled_first;
    __atomic_clear(&settled_lock, __ATOMIC_RELEASE);
    const int64_t t0 = hos_now_ns();
    for (int done = 0; list; done++) {
        if (done >= MODRT_SETTLE_A_FRAME || hos_now_ns() - t0 >= MODRT_SETTLE_NS) {   /* (deferred: ahead of what came since) */
            Settled *tail = list;
            while (tail->next) tail = tail->next;
            while (__atomic_test_and_set(&settled_lock, __ATOMIC_ACQUIRE)) {}
            tail->next = settled_first;
            if (!settled_first) settled_last = &tail->next;
            settled_first = list;
            __atomic_clear(&settled_lock, __ATOMIC_RELEASE);
            if (settled_taken_fn) settled_taken_fn();
            return;
        }
        Settled *s = list;
        list = s->next;
        ModRtPromise p;
        ModRt *m = NULL;
        if (s->part) {   /* (a part: the Promise kept until its last; a refusal after parts comes whole, and drops them) */
            for (int k = 0; k < modrt_nrunning && !m; k++) {
                ModRt *r = modrt_running[k];
                for (int i = 0; !r->stopped && !m && i < r->npromises; i++)
                    if (r->promises[i].id == s->id) m = r;
            }
            ModRtPromise *pp = NULL;
            for (int i = 0; m && !pp && i < m->npromises; i++)
                if (m->promises[i].id == s->id) pp = &m->promises[i];
            if (m) JS_UpdateStackTop(m->rt);
            if (pp && !settle_part(m, pp, s) && promise_take(m, s->id, &p)) {   /* (refused: LimitError, its parts let go) */
                JS_FreeValue(m->cx, p.parts);
                p.parts = JS_UNDEFINED;
                JS_RunGC(m->rt);
                throw_error(m, LSAPI_E_LIMIT, 0, NULL, "the answer does not fit in the mod's heap (%zu MB): ask for less",
                            m->heap.limit >> 20);
                JSValue err = JS_GetException(m->cx);
                modrt_call(m, p.reject, 1, &err, "a Promise's continuation", MODRT_CALLBACK_NS);
                JS_FreeValue(m->cx, err);
                promise_free(m, &p);
                modrt_promise_gone(s->id);
            }
            m = NULL;
        }
        for (int k = 0; k < modrt_nrunning && !m && !s->part; k++)
            if (!modrt_running[k]->stopped && promise_take(modrt_running[k], s->id, &p)) m = modrt_running[k];
        if (m) {
            JSValue arg;
            JS_UpdateStackTop(m->rt);
            if (s->status != LSAPI_OK) {   /* (an instance of the mod's own error class, as a refused call throws) */
                throw_error(m, (lsapi_status)s->status, 0, NULL, "%s", s->text ? s->text : "");
                arg = JS_GetException(m->cx);
            } else if (s->kind == LSAPI_V_JSON) {   /* (parsed where it is, as from_value would a copy: its text ends with a NUL) */
                arg = JS_ParseJSON(m->cx, s->text, s->len, "<value>");
            } else if (s->kind == LSAPI_V_STRING) {
                const lsapi_value v = {s->kind, {.s = {s->text, s->len}}};
                arg = from_value(m, &v, 0);
            } else if (s->kind == LSAPI_V_BYTES) {   /* (a frozen ArrayBuffer of the mod's, as a bytes result is) */
                const lsapi_value v = {s->kind, {.bytes = {(const uint8_t *)s->text, s->len}}};
                arg = from_value(m, &v, 0);
            } else {
                lsapi_value v = {s->kind, {0}};
                if (s->kind == LSAPI_V_BOOL) v.as.b = s->b;
                else if (s->kind == LSAPI_V_INT) v.as.i = s->i;
                else if (s->kind == LSAPI_V_NUMBER) v.as.n = s->n;
                arg = from_value(m, &v, 0);
            }
            if (JS_IsException(arg)) {
                JS_FreeValue(m->cx, JS_GetException(m->cx));
                modrt_fault(m, "a Promise's settlement", "its value could not be made: out of memory");
            } else {
                modrt_call(m, s->status == LSAPI_OK ? p.resolve : p.reject, 1, &arg, "a Promise's continuation",
                           MODRT_CALLBACK_NS);
            }
            JS_FreeValue(m->cx, arg);
            promise_free(m, &p);
        }
        __atomic_sub_fetch(&settled_bytes, s->len, __ATOMIC_RELAXED);
        free(s->text);
        free(s);
    }
    if (settled_taken_fn) settled_taken_fn();
}

/* ---- filters (spec 8.2): a draft of a record handed to each filter in turn, and read back ---- */

/* draft.cancel(): the running filter's draft gives the game nothing, and no later filter runs. data is the draft's number:
   a cancel() of an older draft (one a mod kept) does nothing */
static JSValue api_cancel(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic, JSValueConst *data) {
    (void)this_val, (void)argc, (void)argv, (void)magic;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    uint32_t serial = 0;
    JS_ToUint32(cx, &serial, data[0]);
    if (serial == m->filter_draft) m->filter_cancel = 1;
    return JS_UNDEFINED;
}

/* The draft's objects sealed (no field added or removed; nested records too), its fixed fields not writable */
static int seal_draft(ModRt *m, const lsapi_record_desc *desc, JSValueConst obj, uint32_t readonly) {
    for (size_t i = 0; i < desc->field_count; i++) {
        const lsapi_field_desc *f = &desc->fields[i];
        if (i < 32 && (readonly >> i & 1u)) {
            JSValue v = JS_GetPropertyStr(m->cx, obj, f->name);
            if (JS_IsException(v) || JS_DefinePropertyValueStr(m->cx, obj, f->name, v, JS_PROP_ENUMERABLE) < 0) return 0;
            continue;
        }
        if (f->kind == LSAPI_T_RECORD) {
            JSValue v = JS_GetPropertyStr(m->cx, obj, f->name);
            const int ok = !JS_IsObject(v) || seal_draft(m, f->record_desc, v, 0);
            JS_FreeValue(m->cx, v);
            if (!ok) return 0;
        }
    }
    return JS_SealObject(m->cx, obj) >= 0;
}

/* What a filter left in its draft, read back into data (a copy of the record it was given): each field of its type, or why
   not (path names it: "left.x"). 1 when it holds */
static int draft_from_js(ModRt *m, const lsapi_record_desc *desc, JSValueConst obj, char *data, uint32_t readonly,
                         const char *path, char *why, size_t why_cap) {
    JSContext *cx = m->cx;
    for (size_t i = 0; i < desc->field_count; i++) {
        const lsapi_field_desc *f = &desc->fields[i];
        if (i < 32 && (readonly >> i & 1u)) continue;
        char at[96];
        snprintf(at, sizeof at, "%s%s%s", path, path[0] ? "." : "", f->name);
        /* (only a plain object's own data property: a getter, a Proxy or an array is the mod's code or not a record) */
        if (JS_IsProxy(obj) || JS_IsArray(obj)) {
            snprintf(why, why_cap, "its draft's %s is not a plain object", path[0] ? path : "draft");
            return 0;
        }
        JSPropertyDescriptor d;
        const JSAtom atom = JS_NewAtom(cx, f->name);
        const int own = atom == JS_ATOM_NULL ? -1 : JS_GetOwnProperty(cx, &d, obj, atom);
        JS_FreeAtom(cx, atom);
        if (own <= 0) {
            if (JS_HasException(cx)) JS_FreeValue(cx, JS_GetException(cx));
            snprintf(why, why_cap, "its draft's %s %s", at, own < 0 ? "could not be read" : "is missing");
            return 0;
        }
        if (d.flags & JS_PROP_GETSET) {
            JS_FreeValue(cx, d.getter), JS_FreeValue(cx, d.setter), JS_FreeValue(cx, d.value);
            snprintf(why, why_cap, "its draft's %s is a getter or setter, not a value", at);
            return 0;
        }
        JS_FreeValue(cx, d.getter), JS_FreeValue(cx, d.setter);
        JSValue v = d.value;
        char *p = data + f->offset;
        int ok = 1;
        if (f->has_offset != LSAPI_NO_HAS && JS_IsNull(v)) {
            *(bool *)(data + f->has_offset) = false;
        } else {
            if (f->has_offset != LSAPI_NO_HAS) *(bool *)(data + f->has_offset) = true;
            double d = 0;
            switch (f->kind) {
            case LSAPI_T_BOOL:
                ok = JS_IsBool(v);
                if (ok) *(bool *)p = JS_ToBool(cx, v) > 0;
                break;
            case LSAPI_T_NUMBER:
                ok = JS_IsNumber(v) && !JS_ToFloat64(cx, &d, v) && isfinite(d);
                if (ok) *(double *)p = d;
                break;
            case LSAPI_T_INT:
                ok = JS_IsNumber(v) && !JS_ToFloat64(cx, &d, v) && d == (double)(int64_t)d &&
                     d >= -(double)LSAPI_INT_MAX && d <= (double)LSAPI_INT_MAX;
                if (ok) *(int64_t *)p = (int64_t)d;
                break;
            case LSAPI_T_ENUM: {
                ok = 0;
                const char *s = JS_IsString(v) ? JS_ToCString(cx, v) : NULL;
                for (size_t k = 0; s && k < f->enum_desc->count && !ok; k++)
                    if (!strcmp(s, f->enum_desc->values[k])) *(int *)p = (int)k, ok = 1;
                JS_FreeCString(cx, s);
                break;
            }
            case LSAPI_T_RECORD:
                if (!JS_IsObject(v)) {
                    ok = 0;
                    break;
                }
                if (!draft_from_js(m, f->record_desc, v, p, 0, at, why, why_cap)) {
                    JS_FreeValue(cx, v);
                    return 0;
                }
                break;
            case LSAPI_T_STRING:   /* (no draft has a string: its bytes would have to outlive the call) */
            default: ok = 0; break;
            }
        }
        JS_FreeValue(cx, v);
        if (!ok) {
            snprintf(why, why_cap, "its draft's %s was given a value of another type (or not finite)", at);
            return 0;
        }
    }
    return 1;
}

/* One filter run on the draft: 1 to go on, 0 when it cancelled */
static int run_filter(ModRt *m, const lsapi_filter_info *fi, JSValueConst fn, void *draft, const char *where) {
    JSContext *cx = m->cx;
    JS_UpdateStackTop(m->rt);
    JSValue obj = record_to_js(m, fi->draft, draft, 0);
    JSValue serial = JS_NewUint32(cx, ++m->filter_draft ? m->filter_draft : ++m->filter_draft);
    JSValue cancel = JS_IsException(obj) ? JS_EXCEPTION : JS_NewCFunctionData(cx, api_cancel, 0, 0, 1, &serial);
    if (JS_IsException(cancel) || JS_DefinePropertyValueStr(cx, obj, "cancel", cancel, 0) < 0 ||
        !seal_draft(m, fi->draft, obj, fi->readonly)) {
        JS_FreeValue(cx, JS_GetException(cx));
        JS_FreeValue(cx, obj);
        modrt_fault(m, where, "its draft could not be made: out of memory");
        return 1;
    }
    m->filter_cancel = 0;
    const int ok = modrt_call(m, fn, 1, &obj, where, MODRT_CALLBACK_NS);
    int go_on = 1;
    if (ok && m->filter_cancel) {
        go_on = 0;
    } else if (ok) {
        char *copy = (char *)malloc(fi->draft->size), why[200];
        if (!copy) {
            modrt_fault(m, where, "its draft could not be read back: out of memory");
        } else {
            memcpy(copy, draft, fi->draft->size);
            /* (own data properties only, so no code of the mod's runs here; a deadline of its own all the same, as
               modrt_describe's) */
            int64_t saved[2];
            modrt_deadline_in(m, 1000000, saved);
            const int read = draft_from_js(m, fi->draft, obj, copy, fi->readonly, "", why, sizeof why);
            modrt_deadline_restore(m, saved);
            m->interrupted = 0;
            if (JS_HasException(cx)) JS_FreeValue(cx, JS_GetException(cx));
            if (read) memcpy(draft, copy, fi->draft->size);
            else modrt_fault(m, where, why);   /* (the draft as the filter before it left it) */
            free(copy);
        }
    }
    m->filter_cancel = 0;
    m->filter_draft++;   /* (this draft's cancel() is an old one's from now) */
    JS_FreeValue(cx, obj);
    return go_on;
}

/* Each mod's filters in load order, each mod's in the order it subscribed, then the exclusive one (the claim's holder's):
   each sees what the one before left. False when one cancelled */
bool lsapi_host_filter(int filter, void *draft) {
    if (filter < 0 || filter >= LSAPI_FILTER_COUNT || !draft) return true;
    const lsapi_filter_info *fi = &lsapi_filters[filter];
    if (!lsapi_host_feature(fi->feature)) return true;
    char where[96];
    member_what(where, sizeof where, fi->ns, fi->name, " filter");
    const uint64_t round = ++fire_round;
    for (int pass = 0; pass < 2; pass++)
        for (int k = 0; k < modrt_nrunning; k++) {
            ModRt *m = modrt_running[k];
            if (m->stopped || !lsapi_host_granted(&m->api, fi->permission)) continue;
            const int n = m->nsubs;
            for (int i = 0; i < n && !m->stopped; i++) {
                const ModRtSub *s = &m->subs[i];
                if (s->filter != filter || JS_IsUndefined(s->fn) || s->round == round || s->exclusive != pass) continue;
                JSValue fn = JS_DupValue(m->cx, s->fn);
                const int go_on = run_filter(m, fi, fn, draft, where);
                JS_FreeValue(m->cx, fn);
                if (!go_on) return false;
            }
        }
    return true;
}

/* ---- the API's objects, and the modules made of them ---- */

/* A value on an API object: enumerable (it is an export), not writable, not configurable (the prelude freezes it all) */
static int put(JSContext *cx, JSValueConst obj, const char *name, JSValue v) {
    return !JS_IsException(v) && JS_DefinePropertyValueStr(cx, obj, name, v, JS_PROP_ENUMERABLE) >= 0;
}

int modrt_bind(ModRt *m) {
    JSContext *cx = m->cx;
    static const JSClassDef handle_def = {"Handle", handle_finalizer, NULL, NULL, NULL};
    for (int i = 0; i < LSAPI_NS_COUNT; i++) m->ns[i] = JS_UNDEFINED;
    for (int i = 0; i < LSAPI_FN_COUNT; i++) m->cache[i].value = JS_UNDEFINED;
    for (int i = 0; i < MODRT_KEYED; i++) m->keyed[i].value = JS_UNDEFINED, m->keyed[i].key = 0;
    if (!JS_NewClassID(m->rt, &m->handle_class) || JS_NewClass(m->rt, m->handle_class, &handle_def) < 0) return 0;
    JSValue proto = JS_NewObjectProto(cx, JS_NULL);
    if (JS_IsException(proto)) return 0;
    JS_FreezeObject(cx, proto);
    JS_SetClassProto(cx, m->handle_class, proto);
    /* each handle type's prototype: no prototype of its own (as the class's), its methods, its [Symbol.dispose]; frozen
       by the prelude with the API (it reaches them through the namespace objects' handles only, so freeze them here) */
    for (int t = 0; t < LSAPI_HANDLE_COUNT; t++) {
        m->handle_proto[t] = JS_NewObjectProto(cx, JS_NULL);
        if (JS_IsException(m->handle_proto[t])) return 0;
    }
    /* Symbol.dispose, read before any of the mod's code runs */
    JSValue global = JS_GetGlobalObject(cx), sym = JS_GetPropertyStr(cx, global, "Symbol");
    JSValue dispose = JS_GetPropertyStr(cx, sym, "dispose");
    m->atom_dispose = JS_IsSymbol(dispose) ? JS_ValueToAtom(cx, dispose) : JS_ATOM_NULL;
    JS_FreeValue(cx, dispose), JS_FreeValue(cx, sym), JS_FreeValue(cx, global);
    int ok = m->atom_dispose != JS_ATOM_NULL;
    /* one object a namespace, a nested one on its parent (the tables list a parent before its children) */
    for (int i = 0; ok && i < LSAPI_NS_COUNT; i++) {
        m->ns[i] = JS_NewObject(cx);
        ok = !JS_IsException(m->ns[i]);
        if (ok && lsapi_namespaces[i].parent >= 0)
            ok = put(cx, m->ns[lsapi_namespaces[i].parent], lsapi_namespaces[i].member, JS_DupValue(cx, m->ns[i]));
    }
    for (int i = 0; ok && i < LSAPI_CONSTANT_COUNT; i++) {
        const lsapi_constant *c = &lsapi_constants[i];
        JSValue v;
        if (c->value) {
            v = JS_NewString(cx, c->value);
        } else {   /* a record of the host's (the version): read once, checked as a result is, frozen */
            lsapi_result res;
            lsapi_scratch scratch;
            memset(&res, 0, sizeof res);
            const lsapi_status st = c->get(&m->api, &res, &scratch);
            v = st == LSAPI_OK ? from_value(m, &res.value, 1) : JS_EXCEPTION;
            if (st != LSAPI_OK)
                hos_log_at(MODRT_LOG_ERROR, "script runtime: the constant %s could not be read (%s: a bug in Longshot)",
                           c->name, lsapi_status_names[st]);
        }
        ok = put(cx, m->ns[c->ns], c->name, v);
    }
    for (int i = 0; ok && i < LSAPI_FN_COUNT; i++) {
        const lsapi_function *f = &lsapi_functions[i];
        if (f->ns < 0) continue;   /* (a handle's method: on each handle's object, handle_object) */
        ok = put(cx, m->ns[f->ns], f->name, JS_NewCFunctionMagic(cx, api_call, f->name, 0, JS_CFUNC_generic_magic, i));
        if (ok && f->method >= 0 && f->method < LSAPI_HANDLE_COUNT) {
            JSValue fn = JS_NewCFunctionMagic(cx, api_proto_method, f->name, 0, JS_CFUNC_generic_magic, i);
            ok = put(cx, m->handle_proto[f->method], f->name, JS_DupValue(cx, fn));
            if (ok && f->dispose)
                ok = JS_DefinePropertyValue(cx, m->handle_proto[f->method], m->atom_dispose, JS_DupValue(cx, fn), 0) >= 0;
            JS_FreeValue(cx, fn);
        }
    }
    for (int i = 0; ok && i < LSAPI_FILTER_COUNT; i++) {
        const lsapi_filter_info *fi = &lsapi_filters[i];
        ok = put(cx, m->ns[fi->ns], fi->name, JS_NewCFunctionMagic(cx, api_filter, fi->name, 1, JS_CFUNC_generic_magic, i));
    }
    for (int t = 0; ok && t < LSAPI_HANDLE_COUNT; t++) ok = JS_FreezeObject(cx, m->handle_proto[t]) >= 0;
    for (int i = 0; ok && i < LSAPI_EVENT_COUNT; i++) {
        const lsapi_event_info *ev = &lsapi_events[i];
        if (ev->ns < 0) continue;   /* (a handle's event: on each handle's object) */
        JSValue obj = JS_NewObject(cx);
        ok = !JS_IsException(obj) &&
             put(cx, obj, "on", JS_NewCFunctionMagic(cx, api_on, "on", 1, JS_CFUNC_generic_magic, i)) &&
             put(cx, m->ns[ev->ns], ev->name, JS_DupValue(cx, obj));
        JS_FreeValue(cx, obj);
    }
    if (!ok && JS_HasException(cx)) JS_FreeValue(cx, JS_GetException(cx));
    return ok;
}

char *modrt_api_normalize(JSContext *cx, const char *name) {
    for (int i = 0; i < LSAPI_MODULE_COUNT; i++) {
        if (strcmp(lsapi_modules[i].name, name)) continue;
        if (lsapi_modules[i].reserved) {
            JS_ThrowReferenceError(cx, "import \"%s\": reserved for a later API version; API %s does not have it%s", name,
                                   LSAPI_VERSION, i == LSAPI_MODULE_LONGSHOT_WORKER ? " (and a mod has no workers yet)" : "");
            return NULL;
        }
        const size_t n = strlen(name);
        char *copy = (char *)js_malloc(cx, n + 1);
        if (copy) memcpy(copy, name, n + 1);
        return copy;
    }
    char list[256] = "";
    size_t k = 0;
    for (int i = 0; i < LSAPI_MODULE_COUNT; i++)
        if (!lsapi_modules[i].reserved && k < sizeof list)
            k += (size_t)snprintf(list + k, sizeof list - k, "%s\"%s\"", k ? ", " : "", lsapi_modules[i].name);
    JS_ThrowReferenceError(cx, "import \"%s\": API %s has no such module (it has %s)", name, LSAPI_VERSION, list);
    return NULL;
}

/* A host module's exports, at its evaluation: the frozen API object's own members, and the object as `default` */
static int api_module_init(JSContext *cx, JSModuleDef *def) {
    JSValue obj = JS_GetModulePrivateValue(cx, def);
    JSPropertyEnum *tab = NULL;
    uint32_t n = 0;
    int ok = JS_GetOwnPropertyNames(cx, &tab, &n, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) >= 0;
    for (uint32_t i = 0; ok && i < n; i++) {
        const char *key = JS_AtomToCString(cx, tab[i].atom);
        ok = key && JS_SetModuleExport(cx, def, key, JS_GetProperty(cx, obj, tab[i].atom)) >= 0;
        JS_FreeCString(cx, key);
    }
    if (tab) JS_FreePropertyEnum(cx, tab, n);
    ok = ok && JS_SetModuleExport(cx, def, "default", JS_DupValue(cx, obj)) >= 0;
    JS_FreeValue(cx, obj);
    return ok ? 0 : -1;
}

JSModuleDef *modrt_api_module(JSContext *cx, ModRt *m, const char *name) {
    int mi = -1;
    for (int i = 0; i < LSAPI_MODULE_COUNT && mi < 0; i++)
        if (!strcmp(lsapi_modules[i].name, name) && !lsapi_modules[i].reserved) mi = i;
    if (mi < 0 || (lsapi_modules[mi].ns < 0 && !lsapi_modules[mi].js)) {   /* (the normalizer let it through: it cannot be) */
        JS_ThrowReferenceError(cx, "import \"%s\": no such module", name);
        return NULL;
    }
    /* a module the host ships as JavaScript: its object made by its source, at the first import (ui_module.c) */
    JSValue js = lsapi_modules[mi].js ? modrt_js_module(m, name) : JS_UNDEFINED;
    if (JS_IsException(js)) return NULL;
    JSValueConst obj = lsapi_modules[mi].js ? js : m->ns[lsapi_modules[mi].ns];
    JSModuleDef *def = JS_NewCModule(cx, name, api_module_init);
    if (!def) {
        JS_FreeValue(cx, js);
        return NULL;
    }
    /* the exports, named before the mod's modules link against them: fixed for the API version (every member is there
       on every build), so an import names what the types name */
    JSPropertyEnum *tab = NULL;
    uint32_t n = 0;
    int ok = JS_GetOwnPropertyNames(cx, &tab, &n, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) >= 0;
    for (uint32_t i = 0; ok && i < n; i++) {
        const char *key = JS_AtomToCString(cx, tab[i].atom);
        ok = key && JS_AddModuleExport(cx, def, key) >= 0;
        JS_FreeCString(cx, key);
    }
    if (tab) JS_FreePropertyEnum(cx, tab, n);
    ok = ok && JS_AddModuleExport(cx, def, "default") >= 0 && JS_SetModulePrivateValue(cx, def, JS_DupValue(cx, obj)) >= 0;
    JS_FreeValue(cx, js);
    return ok ? def : NULL;
}

/* ---- the prelude ---- */

/* Run once on each mod's context before its code (Modding API spec 7.2, 12.3; the fake game's lib/prelude.js does the
   same in its realm), called with the global, the API's module objects (the module "longshot"'s first) and the error
   classes to make. It returns [display, makeError]: display() is what the adapter uses for log's parts and for describing
   what a script threw, makeError(name, message, ...fields) an instance of one of the mod's error classes.

   The cuts, SES-lockdown style: eval is removed from the global; Function, AsyncFunction, GeneratorFunction and
   AsyncGeneratorFunction can no longer be reached as constructors (each prototype's `constructor`, and the global
   Function, is a function that throws, whose `prototype` is still the real one, so instanceof keeps working);
   SharedArrayBuffer and Atomics are removed (WebAssembly is not in QuickJS). The error classes are made in this realm
   (LongshotError extends Error, and the others extend it; each's `name` is its own on its prototype) and put on the
   module "longshot". Then every built-in reachable from the global, and every API object, is frozen, with the
   prototypes no global names (iterators, generators, async functions). globalThis itself stays open for the mod's own
   names; the API is never on it. */
static const char prelude_src[] =
    "(function (g, mods, errorSpec) {\n"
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
    /* QuickJS-ng's string searches compare at each place in C (string_indexof): a needle of 2^20 characters in a string of
       2^21 is some 10^12 steps no interrupt sees. Past SEARCH_CAP places times characters, indexOf, lastIndexOf, includes,
       split, replace and replaceAll search here instead, in steps of a single character's search and a startsWith, each
       a call the interrupt sees; under it, the builtin with its arguments converted once (as the spec converts them) */
    "  const StrProto = String.prototype, SEARCH_CAP = 16777216, applyF = Reflect.apply, trunc = Math.trunc, mini = Math.min;\n"
    "  const sIndexOf = StrProto.indexOf, sLastIndexOf = StrProto.lastIndexOf, sIncludes = StrProto.includes,\n"
    "    sStartsWith = StrProto.startsWith, sSlice = StrProto.slice, sSplit = StrProto.split, sReplace = StrProto.replace,\n"
    "    sReplaceAll = StrProto.replaceAll, aJoin = Array.prototype.join, symMatch = Symbol.match,\n"
    "    symReplace = Symbol.replace, symSplit = Symbol.split, reSource = describeOwn(RegExp.prototype, 'source').get;\n"
    "  function toStr(v) {\n"
    "    if (typeof v === 'symbol') throw new TypeErrorC('Cannot convert a Symbol value to a string');\n"
    "    return Str(v);\n"
    "  }\n"
    "  function selfStr(o, name) {\n"
    "    if (o === null || o === undefined) throw new TypeErrorC('String.prototype.' + name + ' called on null or undefined');\n"
    "    return toStr(o);\n"
    "  }\n"
    "  function toInt(v) {\n"
    "    const n = +v;\n"
    "    return n !== n ? 0 : trunc(n);\n"
    "  }\n"
    "  function clampPos(pos, len) { return pos < 0 ? 0 : pos > len ? len : pos; }\n"
    "  function isRegExp(v) {\n"
    "    if (v === null || (typeof v !== 'object' && typeof v !== 'function')) return false;\n"
    "    const m = v[symMatch];\n"
    "    if (m !== undefined) return !!m;\n"
    "    try { applyF(reSource, v, []); return true; } catch (e) { return false; }\n"
    "  }\n"
    "  function slice(s, a, b) { return applyF(sSlice, s, b === undefined ? [a] : [a, b]); }\n"
    "  function slow(s, p) { const m = p.length; return m > 1 && (s.length - m + 1) * m > SEARCH_CAP; }\n"
    "  function find(s, p, from) {\n"
    "    const c = p[0], last = s.length - p.length;\n"
    "    for (let i = from; i <= last; i++) {\n"
    "      i = applyF(sIndexOf, s, [c, i]);\n"
    "      if (i < 0 || i > last) return -1;\n"
    "      if (applyF(sStartsWith, s, [p, i])) return i;\n"
    "    }\n"
    "    return -1;\n"
    "  }\n"
    "  function findLast(s, p, from) {\n"
    "    const c = p[0];\n"
    "    for (let i = mini(from, s.length - p.length); i >= 0; i--) {\n"
    "      i = applyF(sLastIndexOf, s, [c, i]);\n"
    "      if (i < 0) return -1;\n"
    "      if (applyF(sStartsWith, s, [p, i])) return i;\n"
    "    }\n"
    "    return -1;\n"
    "  }\n"
    "  function substitute(s, p, at, rv) {\n"
    "    const n = rv.length, parts = [];\n"
    "    let k = 0, last = 0, i = applyF(sIndexOf, rv, ['$', 0]);\n"
    "    while (i >= 0 && i + 1 < n) {\n"
    "      const c = rv[i + 1];\n"
    "      const piece = c === '$' ? '$' : c === '&' ? p : c === '`' ? slice(s, 0, at) : c === \"'\" ? slice(s, at + p.length) : null;\n"
    "      if (piece === null) {\n"
    "        i = applyF(sIndexOf, rv, ['$', i + 1]);\n"
    "        continue;\n"
    "      }\n"
    "      parts[k++] = slice(rv, last, i);\n"
    "      parts[k++] = piece;\n"
    "      last = i + 2;\n"
    "      i = applyF(sIndexOf, rv, ['$', i + 2]);\n"
    "    }\n"
    "    parts[k++] = slice(rv, last);\n"
    "    return applyF(aJoin, parts, ['']);\n"
    "  }\n"
    "  function method(o, name) {\n"
    "    const f = o[name];\n"
    "    if (f !== undefined && f !== null && typeof f !== 'function') throw new TypeErrorC(Str(name.description) + ' is not a function');\n"
    "    return f === null ? undefined : f;\n"
    "  }\n"
    "  const strGuards = {\n"
    "    indexOf(searchString, position) {\n"
    "      const s = selfStr(this, 'indexOf'), p = toStr(searchString), start = clampPos(toInt(position), s.length);\n"
    "      return slow(s, p) ? find(s, p, start) : applyF(sIndexOf, s, [p, start]);\n"
    "    },\n"
    "    lastIndexOf(searchString, position) {\n"
    "      const s = selfStr(this, 'lastIndexOf'), p = toStr(searchString), num = +position;\n"
    "      const start = num !== num ? s.length : clampPos(trunc(num), s.length);\n"
    "      return slow(s, p) ? findLast(s, p, start) : applyF(sLastIndexOf, s, [p, start]);\n"
    "    },\n"
    "    includes(searchString, position) {\n"
    "      const s = selfStr(this, 'includes');\n"
    "      if (isRegExp(searchString)) throw new TypeErrorC('String.prototype.includes: the search is a regular expression');\n"
    "      const p = toStr(searchString), start = clampPos(toInt(position), s.length);\n"
    "      return slow(s, p) ? find(s, p, start) >= 0 : applyF(sIncludes, s, [p, start]);\n"
    "    },\n"
    "    split(separator, limit) {\n"
    "      if (this === null || this === undefined) throw new TypeErrorC('String.prototype.split called on null or undefined');\n"
    "      if (separator !== undefined && separator !== null) {\n"
    "        const f = method(separator, symSplit);\n"
    "        if (f !== undefined) return applyF(f, separator, [this, limit]);\n"
    "      }\n"
    "      const s = toStr(this), lim = limit === undefined ? 4294967295 : limit >>> 0, r = toStr(separator);\n"
    "      if (separator === undefined || !slow(s, r)) return applyF(sSplit, s, [separator === undefined ? undefined : r, lim]);\n"
    "      const out = [];\n"
    "      let n = 0;\n"
    "      if (lim === 0) return out;\n"
    "      let i = 0, j = find(s, r, 0);\n"
    "      while (j >= 0) {\n"
    "        out[n++] = slice(s, i, j);\n"
    "        if (n === lim) return out;\n"
    "        i = j + r.length;\n"
    "        j = find(s, r, i);\n"
    "      }\n"
    "      out[n++] = slice(s, i);\n"
    "      return out;\n"
    "    },\n"
    "    replace(searchValue, replaceValue) {\n"
    "      if (this === null || this === undefined) throw new TypeErrorC('String.prototype.replace called on null or undefined');\n"
    "      if (searchValue !== undefined && searchValue !== null) {\n"
    "        const f = method(searchValue, symReplace);\n"
    "        if (f !== undefined) return applyF(f, searchValue, [this, replaceValue]);\n"
    "      }\n"
    "      const s = toStr(this), p = toStr(searchValue), fn = typeof replaceValue === 'function';\n"
    "      const rv = fn ? replaceValue : toStr(replaceValue);\n"
    "      if (!slow(s, p)) return applyF(sReplace, s, [p, rv]);\n"
    "      const at = find(s, p, 0);\n"
    "      if (at < 0) return s;\n"
    "      const rep = fn ? toStr(applyF(rv, undefined, [p, at, s])) : substitute(s, p, at, rv);\n"
    "      return applyF(aJoin, [slice(s, 0, at), rep, slice(s, at + p.length)], ['']);\n"
    "    },\n"
    "    replaceAll(searchValue, replaceValue) {\n"
    "      if (this === null || this === undefined) throw new TypeErrorC('String.prototype.replaceAll called on null or undefined');\n"
    "      if (searchValue !== undefined && searchValue !== null) {\n"
    "        if (isRegExp(searchValue)) {\n"
    "          const flags = searchValue.flags;\n"
    "          if (flags === undefined || flags === null) throw new TypeErrorC('String.prototype.replaceAll: the flags are ' + flags);\n"
    "          if (!applyF(sIncludes, toStr(flags), ['g']))\n"
    "            throw new TypeErrorC('String.prototype.replaceAll takes a regular expression with the g flag');\n"
    "        }\n"
    "        const f = method(searchValue, symReplace);\n"
    "        if (f !== undefined) return applyF(f, searchValue, [this, replaceValue]);\n"
    "      }\n"
    "      const s = toStr(this), p = toStr(searchValue), fn = typeof replaceValue === 'function';\n"
    "      const rv = fn ? replaceValue : toStr(replaceValue);\n"
    "      if (!slow(s, p)) return applyF(sReplaceAll, s, [p, rv]);\n"
    "      const at = [];\n"
    "      let n = 0;\n"
    "      for (let k = find(s, p, 0); k >= 0; k = find(s, p, k + p.length)) at[n++] = k;\n"
    "      const parts = [];\n"
    "      let k = 0, end = 0;\n"
    "      for (let i = 0; i < n; i++) {\n"
    "        parts[k++] = slice(s, end, at[i]);\n"
    "        parts[k++] = fn ? toStr(applyF(rv, undefined, [p, at[i], s])) : substitute(s, p, at[i], rv);\n"
    "        end = at[i] + p.length;\n"
    "      }\n"
    "      parts[k++] = slice(s, end);\n"
    "      return applyF(aJoin, parts, ['']);\n"
    "    },\n"
    "  };\n"
    "  for (const k of ownKeys(strGuards)) {\n"
    "    const d = describeOwn(StrProto, k), guarded = strGuards[k];\n"
    "    define(guarded, 'length', { value: d.value.length, configurable: true });\n"
    "    define(StrProto, k, { value: guarded, writable: d.writable, enumerable: d.enumerable, configurable: d.configurable });\n"
    "  }\n"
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
    /* (and the methods whose C is quadratic on long strings: the default sort compares two strings' text at each step, and
       indexOf, lastIndexOf and includes compare a long string with each element: the sort is given the spec's default
       comparison as a function, and a search for a string longer than LONG_STRING loops here, each step a call or a turn
       the interrupt sees) */
    "  function defaultCmp(x, y) {\n"
    "    const a = toStr(x), b = toStr(y);\n"
    "    return a < b ? -1 : b < a ? 1 : 0;\n"
    "  }\n"
    "  const LONG_STRING = 4096;\n"
    "  function arrFrom(o, len, n, last) {\n"
    "    const k = toInt(n);\n"
    "    if (last) return k >= 0 ? mini(k, len - 1) : len + k;\n"
    "    return k >= 0 ? k : len + k < 0 ? 0 : len + k;\n"
    "  }\n"
    "  const arraySearch = {\n"
    "    indexOf(o, v, args) {\n"
    "      const len = +o.length;\n"
    "      for (let k = args.length > 1 ? arrFrom(o, len, args[1], 0) : 0; k < len; k++) if (k in o && o[k] === v) return k;\n"
    "      return -1;\n"
    "    },\n"
    "    lastIndexOf(o, v, args) {\n"
    "      const len = +o.length;\n"
    "      for (let k = args.length > 1 ? arrFrom(o, len, args[1], 1) : len - 1; k >= 0; k--) if (k in o && o[k] === v) return k;\n"
    "      return -1;\n"
    "    },\n"
    "    includes(o, v, args) {\n"
    "      const len = +o.length;\n"
    "      for (let k = args.length > 1 ? arrFrom(o, len, args[1], 0) : 0; k < len; k++) if (o[k] === v) return true;\n"
    "      return false;\n"
    "    },\n"
    "  };\n"
    "  for (const k of ownKeys(ArrayProto)) {\n"
    "    const d = describeOwn(ArrayProto, k);\n"
    "    if (typeof k !== 'string' || k === 'constructor' || k === 'values' || k === 'keys' || k === 'entries' ||\n"
    "        !d || typeof d.value !== 'function') continue;\n"
    "    const original = d.value, mutates = mutating.includes(k);\n"
    "    const guarded = k === 'flat' ? flat : k === 'flatMap' ? flatMap : k === 'sort' || k === 'toSorted' ?\n"
    "      { [k](cmp) { return apply(original, receiver(this, k, mutates), [cmp === undefined ? defaultCmp : cmp]); } }[k] :\n"
    "      k in arraySearch ?\n"
    "      { [k](...args) {\n"
    "        const o = receiver(this, k, false), v = args[0];\n"
    "        return typeof v === 'string' && v.length > LONG_STRING && o !== null && o !== undefined ?\n"
    "          arraySearch[k](ObjectC(o), v, args) : apply(original, o, args);\n"
    "      } }[k] : k === 'concat' ?\n"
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
    /* A TypedArray's default sort is n log n comparisons in C (2^25 elements of a Uint8Array, seconds): past TA_SORT
       elements it is given the spec's numeric order as a function (-0 before +0, NaN last), each comparison a call */
    "  const TAProto = getProto(Uint8Array.prototype), taLength = describeOwn(TAProto, 'length').get, TA_SORT = 65536;\n"
    "  function taCmp(a, b) {\n"
    "    if (a < b) return -1;\n"
    "    if (a > b) return 1;\n"
    "    if (a !== a) return b !== b ? 0 : 1;\n"
    "    if (b !== b) return -1;\n"
    "    if (typeof a === 'number' && a === 0 && b === 0) {\n"
    "      const ia = 1 / a, ib = 1 / b;\n"
    "      return ia < ib ? -1 : ia > ib ? 1 : 0;\n"
    "    }\n"
    "    return 0;\n"
    "  }\n"
    "  for (const k of ['sort', 'toSorted']) {\n"
    "    const d = describeOwn(TAProto, k), original = d.value;\n"
    "    const guarded = { [k](cmp) {\n"
    "      return apply(original, this, [cmp === undefined && apply(taLength, this, []) > TA_SORT ? taCmp : cmp]);\n"
    "    } }[k];\n"
    "    define(guarded, 'length', { value: original.length, configurable: true });\n"
    "    define(TAProto, k, { value: guarded, writable: d.writable, enumerable: d.enumerable, configurable: d.configurable });\n"
    "  }\n"
    /* the API's error classes ("LongshotError|ArgumentError:|PermissionError:permission|UnknownNameError:list,value") */
    "  const captureStack = ErrorC.captureStackTrace, classes = create(null), fieldsOf = create(null);\n"
    "  const specs = errorSpec.split('|'), baseName = specs[0];\n"
    "  const Base = { [baseName]: class extends ErrorC {\n"
    "    constructor(message, options) {\n"
    "      super(message, options !== null && typeof options === 'object' && 'cause' in options ?\n"
    "        { cause: options.cause } : undefined);\n"
    "    }\n"
    "  } }[baseName];\n"
    "  define(Base.prototype, 'name', { value: baseName, writable: true, enumerable: false, configurable: true });\n"
    "  classes[baseName] = Base;\n"
    "  fieldsOf[baseName] = [];\n"
    "  for (let i = 1; i < specs.length; i++) {\n"
    "    const colon = specs[i].indexOf(':'), name = specs[i].slice(0, colon), list = specs[i].slice(colon + 1);\n"
    "    const fields = list ? list.split(',') : [];\n"
    "    const C = { [name]: class extends Base {\n"
    "      constructor(message, options) {\n"
    "        super(message, options);\n"
    "        for (let k = 0; k < fields.length; k++) {\n"
    "          const v = options !== null && typeof options === 'object' ? options[fields[k]] : undefined;\n"
    "          define(this, fields[k], { value: v === undefined ? '' : Str(v), writable: false, enumerable: true,\n"
    "            configurable: false });\n"
    "        }\n"
    "      }\n"
    "    } }[name];\n"
    "    define(C.prototype, 'name', { value: name, writable: true, enumerable: false, configurable: true });\n"
    "    classes[name] = C;\n"
    "    fieldsOf[name] = fields;\n"
    "  }\n"
    "  for (const name of ownKeys(classes))\n"
    "    define(mods[0], name, { value: classes[name], writable: false, enumerable: true, configurable: false });\n"
    "  function makeError(name, message, ...values) {\n"
    "    const C = classes[name] || Base, fields = fieldsOf[name] || [], options = create(null);\n"
    "    for (let k = 0; k < fields.length; k++) options[fields[k]] = values[k];\n"
    "    const e = new C(message, options);\n"
    "    if (typeof captureStack === 'function') captureStack(e, makeError);\n"
    "    return e;\n"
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
    "  for (let i = 0; i < mods.length; i++)\n"
    "    freeze(mods[i]);\n"
    "  freeze(display);\n"
    "  freeze(makeError);\n"
    "  return [display, makeError];\n"
    "})\n";   /* (a bare function expression: modrt_prelude calls it with the global, the modules and the errors) */

int modrt_prelude(ModRt *m, char *why, size_t why_cap) {
    JSContext *cx = m->cx;
    JS_UpdateStackTop(m->rt);
    /* what the prelude is given: the global, the modules' objects, and the error classes as a line of text */
    char spec[512];
    size_t k = (size_t)snprintf(spec, sizeof spec, "%s", LSAPI_ERROR_BASE);
    for (int i = 1; i < LSAPI_STATUS_COUNT && k < sizeof spec; i++)
        k += (size_t)snprintf(spec + k, sizeof spec - k, "|%s:%s", lsapi_status_names[i], lsapi_status_fields[i]);
    JSValue fn = JS_Eval(cx, prelude_src, sizeof prelude_src - 1, "<longshot prelude>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_STRICT);
    JSValue mods = JS_NewArray(cx), r = JS_EXCEPTION;
    uint32_t n = 0;
    int ok = k < sizeof spec && !JS_IsException(fn) && !JS_IsException(mods);
    for (int i = 0; ok && i < LSAPI_MODULE_COUNT; i++)
        if (!lsapi_modules[i].reserved && !lsapi_modules[i].js)   /* (the JavaScript ones freeze themselves) */
            ok = JS_SetPropertyUint32(cx, mods, n++, JS_DupValue(cx, m->ns[lsapi_modules[i].ns])) >= 0;
    if (ok) {
        JSValue args[3] = {JS_GetGlobalObject(cx), mods, JS_NewString(cx, spec)};
        r = JS_Call(cx, fn, JS_UNDEFINED, 3, args);
        JS_FreeValue(cx, args[0]);
        JS_FreeValue(cx, args[2]);
    }
    JS_FreeValue(cx, mods);
    JS_FreeValue(cx, fn);
    if (!JS_IsException(r)) {
        m->display = JS_GetPropertyUint32(cx, r, 0);
        m->make_error = JS_GetPropertyUint32(cx, r, 1);
    }
    JS_FreeValue(cx, r);
    if (!JS_IsFunction(cx, m->display) || !JS_IsFunction(cx, m->make_error)) {
        JSValue exc = JS_HasException(cx) ? JS_GetException(cx) : JS_UNDEFINED;
        const char *s = JS_IsUndefined(exc) ? NULL : JS_ToCString(cx, exc);
        snprintf(why, why_cap, "the prelude failed: %s", s ? s : "it gave no display and makeError functions");
        JS_FreeCString(cx, s);
        JS_FreeValue(cx, exc);
        return 0;
    }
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

JSValue modrt_value_to_js(ModRt *m, const lsapi_value *v) { return from_value(m, v, 0); }

int modrt_json_of(ModRt *m, JSValueConst v, const char *what, size_t limit, char **text, size_t *len, char *why,
                  size_t why_cap) {
    *text = NULL, *len = 0;
    if (why_cap) why[0] = 0;
    JSValue probe = JS_NewObject(m->cx);   /* (the realm's Object.prototype: frozen, as in to_json) */
    if (JS_IsException(probe)) return -1;
    JSValue plain = JS_GetPrototype(m->cx, probe);
    JS_FreeValue(m->cx, probe);
    if (JS_IsException(plain)) return -1;
    Json j = {NULL, 0, 0, "", limit};
    const int r = json_value(m, v, &j, plain, what, 0);
    JS_FreeValue(m->cx, plain);
    if (r <= 0) {
        free(j.buf);
        if (!r) snprintf(why, why_cap, "%s", j.why);
        return r;
    }
    if (!json_put(&j, "", 0) || !(*text = (char *)realloc(j.buf, j.len + 1))) {   /* (room for the NUL) */
        free(j.buf);
        snprintf(why, why_cap, "out of memory");
        return 0;
    }
    (*text)[j.len] = 0;
    *len = j.len;
    return 1;
}

JSValue modrt_json_parse(ModRt *m, const char *text, size_t len) {
    /* (JS_ParseJSON wants the text NUL-terminated; modrt_json_of's is) */
    return JS_ParseJSON(m->cx, text, len, "<value>");
}
