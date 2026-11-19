/* The modules the host ships as JavaScript ("longshot/ui" and "longshot/ui/jsx-runtime", lsapi_modules' js): Longshot's
   own reconciler for mods' UI (modapi/ui/runtime.js, made into host/modapi/ui_js.h by modapi/generate.py), evaluated in the
   mod's own context the first time the mod imports one of them, so a mod with no UI never pays for it.

   The source is one function expression. It is called with the native part of the UI channel (modui_js_define, the UI's
   host side: commit, onEvents and requestFlush) and the mod's own frozen objects of "longshot/game" (its frame and update events, which
   the hooks subscribe to only while they need them) and "longshot" (the error classes), and returns the modules' objects by
   specifier, frozen; bindings.c makes each a C module as it does the schema's. The fake game evaluates the same source
   (modapi/packages/mod-tools/lib/ui-runtime.js) the same way. docs/modding/ui.md is the guide. */
#include <string.h>

#include "modrt_internal.h"
#include "together.h"
#include "ui.h"
#include "ui_js.h"
#include "together_js.h"

/* longshot/mods, longshot/net and longshot/worker: modapi/together/runtime.js (host/modapi/together_js.h), made the same
   way at the first import of one of them, in a mod's runtime or a worker's. It is called with the native part
   (host/modapi/together.c modtogether_js_define) and { longshot } */
static JSValue together_module(ModRt *m, const char *name) {
    JSContext *cx = m->cx;
    if (JS_IsUndefined(m->js_together)) {
        JSValue fn = JS_Eval(cx, modtogether_js_source, sizeof modtogether_js_source - 1, "<longshot/mods>",
                             JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_STRICT);
        if (JS_IsException(fn)) return fn;
        JSValue native = JS_NewObjectProto(cx, JS_NULL), api = JS_NewObject(cx), r = JS_EXCEPTION;
        const int ok = JS_IsFunction(cx, fn) && !JS_IsException(native) && !JS_IsException(api) &&
                       modtogether_js_define(m, native) &&
                       JS_DefinePropertyValueStr(cx, api, "longshot",
                                                 JS_DupValue(cx, m->ns[lsapi_modules[LSAPI_MODULE_LONGSHOT].ns]),
                                                 JS_PROP_ENUMERABLE) >= 0;
        if (ok) {
            JSValue args[2] = {native, api};
            r = JS_Call(cx, fn, JS_UNDEFINED, 2, args);
        } else if (!JS_HasException(cx)) {
            r = JS_ThrowInternalError(cx, "longshot/mods could not be made (out of memory)");
        }
        JS_FreeValue(cx, native);
        JS_FreeValue(cx, api);
        JS_FreeValue(cx, fn);
        if (JS_IsException(r)) return r;
        m->js_together = r;
    }
    JSValue obj = JS_GetPropertyStr(cx, m->js_together, name);
    if (JS_IsException(obj) || JS_IsObject(obj)) return obj;
    JS_FreeValue(cx, obj);
    return JS_ThrowReferenceError(cx, "import \"%s\": Longshot's JavaScript for it does not make it (a bug in Longshot)", name);
}

/* native.settings.onChange(fn): fn subscribed to longshot/settings' changed (data[0], the event's object), its payload
   { id, by }; the Subscription is the mod's, ended with it */
static JSValue settings_on_change(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic,
                                  JSValueConst *data) {
    (void)this_val, (void)magic;
    JSValue on = JS_GetPropertyStr(cx, data[0], "on");
    if (JS_IsException(on)) return on;
    JSValue r = JS_Call(cx, on, data[0], argc > 0 ? 1 : 0, argv);
    JS_FreeValue(cx, on);
    return r;
}

/* native.settings: longshot/settings' get and set, and onChange over its changed event (useSetting's) */
static int define_settings(ModRt *m, JSValueConst native) {
    JSContext *cx = m->cx;
    JSValueConst ns = m->ns[lsapi_modules[LSAPI_MODULE_LONGSHOT_SETTINGS].ns];
    JSValue s = JS_NewObjectProto(cx, JS_NULL);
    if (JS_IsException(s)) return 0;
    JSValue changed = JS_GetPropertyStr(cx, ns, "changed");
    JSValue on_change = JS_IsException(changed) ? JS_EXCEPTION
                                                : JS_NewCFunctionData(cx, settings_on_change, 1, 0, 1, &changed);
    JS_FreeValue(cx, changed);
    /* (each define takes its value, also when it fails: onChange first, so nothing is left unfreed) */
    const int ok = !JS_IsException(on_change) &&
                   JS_DefinePropertyValueStr(cx, s, "onChange", on_change, JS_PROP_ENUMERABLE) >= 0 &&
                   JS_DefinePropertyValueStr(cx, s, "get", JS_GetPropertyStr(cx, ns, "get"), JS_PROP_ENUMERABLE) >= 0 &&
                   JS_DefinePropertyValueStr(cx, s, "set", JS_GetPropertyStr(cx, ns, "set"), JS_PROP_ENUMERABLE) >= 0 &&
                   JS_FreezeObject(cx, s) >= 0 &&
                   JS_DefinePropertyValueStr(cx, native, "settings", JS_DupValue(cx, s), JS_PROP_ENUMERABLE) >= 0;
    JS_FreeValue(cx, s);
    return ok;
}

JSValue modrt_js_module(ModRt *m, const char *name) {
    JSContext *cx = m->cx;
    if (strncmp(name, "longshot/ui", 11)) return together_module(m, name);
    if (JS_IsUndefined(m->js_modules)) {
        JSValue fn = JS_Eval(cx, modui_js_source, sizeof modui_js_source - 1, "<longshot/ui>",
                             JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_STRICT);
        if (JS_IsException(fn)) return fn;
        /* (native with no prototype: what the reconciler asks of it, settings and requestFlush, is its own or nothing,
           never a name a mod put on Object.prototype before its first import) */
        JSValue native = JS_NewObjectProto(cx, JS_NULL), api = JS_NewObject(cx), r = JS_EXCEPTION;
        const int ok = JS_IsFunction(cx, fn) && !JS_IsException(native) && !JS_IsException(api) &&
                       modui_js_define(m, native) && define_settings(m, native) &&
                       JS_DefinePropertyValueStr(cx, api, "permissions",
                                                 JS_DupValue(cx, m->ns[lsapi_modules[LSAPI_MODULE_LONGSHOT_PERMISSIONS].ns]),
                                                 JS_PROP_ENUMERABLE) >= 0 &&
                       JS_DefinePropertyValueStr(cx, api, "game",
                                                 JS_DupValue(cx, m->ns[lsapi_modules[LSAPI_MODULE_LONGSHOT_GAME].ns]),
                                                 JS_PROP_ENUMERABLE) >= 0 &&
                       JS_DefinePropertyValueStr(cx, api, "longshot",
                                                 JS_DupValue(cx, m->ns[lsapi_modules[LSAPI_MODULE_LONGSHOT].ns]),
                                                 JS_PROP_ENUMERABLE) >= 0;
        if (ok) {
            JSValue args[2] = {native, api};
            r = JS_Call(cx, fn, JS_UNDEFINED, 2, args);
        } else if (!JS_HasException(cx)) {
            r = JS_ThrowInternalError(cx, "longshot/ui could not be made (out of memory)");
        }
        JS_FreeValue(cx, native);
        JS_FreeValue(cx, api);
        JS_FreeValue(cx, fn);
        if (JS_IsException(r)) return r;
        m->js_modules = r;
    }
    JSValue obj = JS_GetPropertyStr(cx, m->js_modules, name);
    if (JS_IsException(obj) || JS_IsObject(obj)) return obj;
    JS_FreeValue(cx, obj);
    return JS_ThrowReferenceError(cx, "import \"%s\": Longshot's JavaScript for it does not make it (a bug in Longshot)", name);
}
