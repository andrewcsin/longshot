/* The modules the host ships as JavaScript ("longshot/ui" and "longshot/ui/jsx-runtime", lsapi_modules' js): Longshot's
   own reconciler for mods' UI (modapi/ui/runtime.js, made into host/modapi/ui_js.h by modapi/generate.py), evaluated in the
   mod's own context the first time the mod imports one of them, so a mod with no UI never pays for it.

   The source is one function expression. It is called with the native part of the UI channel (modui_js_define, the UI's
   host side: commit, onEvents and requestFlush) and the mod's own frozen objects of "longshot/game" (its frame and update events, which
   the hooks subscribe to only while they need them) and "longshot" (the error classes), and returns the modules' objects by
   specifier, frozen; bindings.c makes each a C module as it does the schema's. The fake game evaluates the same source
   (assets/modding/packages/mod-tools/lib/ui-runtime.js) the same way. assets/modding/docs/ui.md is the guide. */
#include <string.h>

#include "modrt_internal.h"
#include "together.h"
#include "ui.h"
#include "ui_js.h"
#include "together_js.h"
#include "behaviour_js.h"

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

/* The function a hide of the game's HUD gives back (data: its id and generation): shows it again, once */
static JSValue hud_show(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv, int magic, JSValueConst *data) {
    (void)this_val, (void)argc, (void)argv, (void)magic;
    uint32_t id = 0, gen = 0;
    if (JS_ToUint32(cx, &id, data[0]) < 0 || JS_ToUint32(cx, &gen, data[1]) < 0) return JS_EXCEPTION;
    modrt_hud_show((ModRt *)JS_GetContextOpaque(cx), id, gen);
    return JS_UNDEFINED;
}

/* native.hideGameHud(): longshot/ui's hideGameHud (modapi/ui/runtime.js) hides the game's HUD through it, counted with
   every mod's (camera.c modrt_hud_hide), and keeps the function it returns to show it again. Needs camera.write, in a
   mod (a worker has no game) */
static JSValue hud_hide(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    if (m->parent)
        return modrt_throw(m, LSAPI_E_CONTEXT, NULL, NULL, "longshot/ui hideGameHud(): a worker has no game HUD");
    if (m->stopped) return modrt_throw(m, LSAPI_E_CONTEXT, NULL, NULL, "longshot/ui hideGameHud(): the mod is stopped");
    if (!(m->granted >> LSAPI_PERM_CAMERA_WRITE & 1u))
        return modrt_throw(m, LSAPI_E_PERMISSION, "camera.write", NULL,
                           "longshot/ui hideGameHud() needs the permission \"camera.write\": the mod's mod.json must ask "
                           "for it in \"permissions\", and the player must grant it");
    char why[160];
    uint32_t gen = 0;
    const int id = modrt_hud_hide(m, &gen, why, sizeof why);
    if (id < 0) return modrt_throw(m, (lsapi_status)-id, NULL, NULL, "longshot/ui hideGameHud(): %s", why);
    JSValue data[2] = {JS_NewUint32(cx, (uint32_t)id), JS_NewUint32(cx, gen)};
    JSValue show = JS_NewCFunctionData(cx, hud_show, 0, 0, 2, data);
    if (JS_IsException(show)) modrt_hud_show(m, (uint32_t)id, gen);   /* (nothing to show it with: given back now) */
    return show;
}

/* native.hideGameHud, where this build can hide the game's HUD: without it, longshot/ui's hideGameHud says the build cannot */
static int define_hud(ModRt *m, JSValueConst native) {
    if (!modrt_game_hud_hidable()) return 1;
    JSValue f = JS_NewCFunction(m->cx, hud_hide, "hideGameHud", 0);
    return !JS_IsException(f) && JS_DefinePropertyValueStr(m->cx, native, "hideGameHud", f, JS_PROP_ENUMERABLE) >= 0;
}

/* native.attached(): the [type, component] pairs of the mod's content declarations (content.actor's scripts), each new
   actor's game name and a scripted component it names (host/modapi/content.c modrt_content_scripts) */
static JSValue behaviour_attached(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    JSValue list = JS_NewArray(cx);
    if (JS_IsException(list)) return list;
    const char *type, *script;
    uint32_t n = 0;
    for (int i = 0; modrt_content_scripts(m->id, i, &type, &script); i++) {
        JSValue pair = JS_NewArray(cx);
        if (JS_IsException(pair) || JS_SetPropertyUint32(cx, pair, 0, JS_NewString(cx, type)) < 0 ||
            JS_SetPropertyUint32(cx, pair, 1, JS_NewString(cx, script)) < 0 || JS_SetPropertyUint32(cx, list, n++, pair) < 0) {
            JS_FreeValue(cx, list);
            return JS_EXCEPTION;
        }
    }
    return list;
}

/* longshot/behaviour: modapi/behaviour/runtime.js (host/modapi/behaviour_js.h), made at the mod's first import of it, called
   with native { attached } and { longshot, actors, game, log }: everything it does goes through those modules' own calls,
   with their own checks and permissions */
static JSValue behaviour_module(ModRt *m, const char *name) {
    JSContext *cx = m->cx;
    if (JS_IsUndefined(m->js_behaviour)) {
        JSValue fn = JS_Eval(cx, modbehaviour_js_source, sizeof modbehaviour_js_source - 1, "<longshot/behaviour>",
                             JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_STRICT);
        if (JS_IsException(fn)) return fn;
        JSValue native = JS_NewObjectProto(cx, JS_NULL), api = JS_NewObject(cx), r = JS_EXCEPTION;
        static const struct { const char *key; int module; } mods[] = {
            {"longshot", LSAPI_MODULE_LONGSHOT}, {"actors", LSAPI_MODULE_LONGSHOT_ACTORS},
            {"game", LSAPI_MODULE_LONGSHOT_GAME}, {"log", LSAPI_MODULE_LONGSHOT_LOG}};
        int ok = JS_IsFunction(cx, fn) && !JS_IsException(native) && !JS_IsException(api) &&
                 JS_DefinePropertyValueStr(cx, native, "attached", JS_NewCFunction(cx, behaviour_attached, "attached", 0),
                                           JS_PROP_ENUMERABLE) >= 0;
        for (size_t i = 0; ok && i < sizeof mods / sizeof *mods; i++)
            ok = JS_DefinePropertyValueStr(cx, api, mods[i].key, JS_DupValue(cx, m->ns[lsapi_modules[mods[i].module].ns]),
                                           JS_PROP_ENUMERABLE) >= 0;
        if (ok) {
            JSValue args[2] = {native, api};
            r = JS_Call(cx, fn, JS_UNDEFINED, 2, args);
        } else if (!JS_HasException(cx)) {
            r = JS_ThrowInternalError(cx, "longshot/behaviour could not be made (out of memory)");
        }
        JS_FreeValue(cx, native);
        JS_FreeValue(cx, api);
        JS_FreeValue(cx, fn);
        if (JS_IsException(r)) return r;
        m->js_behaviour = r;
    }
    JSValue obj = JS_GetPropertyStr(cx, m->js_behaviour, name);
    if (JS_IsException(obj) || JS_IsObject(obj)) return obj;
    JS_FreeValue(cx, obj);
    return JS_ThrowReferenceError(cx, "import \"%s\": Longshot's JavaScript for it does not make it (a bug in Longshot)", name);
}

JSValue modrt_js_module(ModRt *m, const char *name) {
    JSContext *cx = m->cx;
    if (!strcmp(name, "longshot/behaviour")) return behaviour_module(m, name);
    if (strncmp(name, "longshot/ui", 11)) return together_module(m, name);
    if (JS_IsUndefined(m->js_modules)) {
        JSValue fn = JS_Eval(cx, modui_js_source, sizeof modui_js_source - 1, "<longshot/ui>",
                             JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_STRICT);
        if (JS_IsException(fn)) return fn;
        /* (native with no prototype: what the reconciler asks of it, settings and requestFlush, is its own or nothing,
           never a name a mod put on Object.prototype before its first import) */
        JSValue native = JS_NewObjectProto(cx, JS_NULL), api = JS_NewObject(cx), r = JS_EXCEPTION;
        const int ok = JS_IsFunction(cx, fn) && !JS_IsException(native) && !JS_IsException(api) &&
                       modui_js_define(m, native) && define_settings(m, native) && define_hud(m, native) &&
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
