/* (longshot) `longshot mod <command>`, `longshot --version [--json]` and `longshot --help`: the game's own command line
   (assets/modding/docs/tools.md), dispatched by host/hos_main.c before anything of the game starts, as --broker is.

   `mod` runs mod-tools' JavaScript, shipped in the game folder's sdk/tools/ (nx2/sdk.py), in QuickJS-ng: lib/game-cli.js's
   main(argv): the commands that need the game (where, doctor, new, run, attach, status, reload, log, stop) and those on a
   mod's folder (check, lint, pack, types, dev, test --game, add, publish, anim, skeleton). Its node:* imports are
   shim.js's (embedded here) over natives.c; "longshot:host" is the game's own parts (its compiler, the link check). The
   two are also globalThis.__longshotNatives, which mod-tools' lib/host-game.js reads (no import of them, so Node loads
   it too: no top-level await, which QuickJS-ng does not settle for a module imported after an async one ran). LONGSHOT_SDK=<folder>
   runs another sdk/ (a checkout's assets/modding/packages/mod-tools: tests, and a developer of the tools).

   Windows: the release game is a GUI-subsystem program, so it has no console. For these commands its output goes where
   the caller pointed it: a handle it was given (a pipe, a file: redirection, as an agent's tool reads it) is kept;
   else the parent's console is attached (a terminal), else one is made. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "modtool.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

const char *hos_version(void);   /* (host/version.c) */

static const char shim_js[] = {
#embed "shim.js"
    , 0
};

#define MODS_API "0.1"   /* (host/modapi/longshot_api.h LSAPI_VERSION: nx2/sdk.py checks the two agree) */

static const char usage[] =
    "usage: longshot [--romfs <dir>] [--user <dir>] [--mod-dev] ...    start the game\n"
    "       longshot --version [--json]                                which Longshot this is\n"
    "       longshot --help                                            this\n"
    "       longshot mod <command> [options]                           tools for making mods (docs/modding/tools.md)\n"
    "\n"
    "  longshot mod where [--json]      the game folder, its mods, saves, logs, SDK and the running game\n"
    "  longshot mod doctor              what is there and what is missing, with what to do\n"
    "  longshot mod new <name>          a new mod in mods/<owner>/<name>/ (--owner NAME)\n"
    "  longshot mod run                 the game in its Dev profile, dev mode, the control bridge on\n"
    "  longshot mod attach              the running game's status, when it was started by run\n"
    "  longshot mod status [--json]     the running game and its mods\n"
    "  longshot mod reload [id]         a folder mod loaded again (the mod of this folder by default)\n"
    "  longshot mod log [id] [--follow] a mod's last lines, and then the new ones\n"
    "  longshot mod stop                the running game closed\n"
    "  longshot mod check [folder]      the mod checked as the game loads it (compile, link; types with a tsc)\n"
    "  longshot mod lint [folder]       what the game, the launcher and the portal would say\n"
    "  longshot mod pack [folder]       its .lsmod\n"
    "  longshot mod types [folder]      longshot-env.d.ts (--game DIR: your game's component types too)\n"
    "  longshot mod dev [folder]        each change checked, and the running game reloads it\n"
    "  longshot mod test --game         the mod's tests in this game\n"
    "  longshot mod add, publish --dry-run, anim, skeleton\n"
    "\n"
    "  longshot mod help                every command and option\n";

/* ---- Windows: the console of these commands ---- */
#ifdef _WIN32
static void console_up(void) {
    const DWORD which[3] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    int given[3];
    for (int i = 0; i < 3; i++) {
        HANDLE h = GetStdHandle(which[i]);
        given[i] = h && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
    }
    if (!given[1] || !given[2]) {
        if (!AttachConsole(ATTACH_PARENT_PROCESS)) AllocConsole();
        SetConsoleOutputCP(CP_UTF8);
    }
    FILE *ignored;
    if (!given[1]) freopen_s(&ignored, "CONOUT$", "w", stdout);
    else if (_fileno(stdout) < 0) {   /* (a GUI program's CRT may not have opened the handle it was given) */
        const int fd = _open_osfhandle((intptr_t)GetStdHandle(STD_OUTPUT_HANDLE), _O_BINARY);
        if (fd >= 0) _dup2(fd, 1), freopen_s(&ignored, "NUL", "w", stdout), _dup2(fd, _fileno(stdout));
    }
    if (!given[2]) freopen_s(&ignored, "CONOUT$", "w", stderr);
    else if (_fileno(stderr) < 0) {
        const int fd = _open_osfhandle((intptr_t)GetStdHandle(STD_ERROR_HANDLE), _O_BINARY);
        if (fd >= 0) _dup2(fd, 2), freopen_s(&ignored, "NUL", "w", stderr), _dup2(fd, _fileno(stderr));
    }
    if (!given[0]) freopen_s(&ignored, "CONIN$", "r", stdin);
    _setmode(_fileno(stdout), _O_BINARY), _setmode(_fileno(stderr), _O_BINARY);
}
#else
static void console_up(void) {}
#endif

/* ---- the modules: node:* (shim.js's), longshot:native and longshot:host (natives.c), and files ---- */

static int run_argc;
static char **run_argv;

static char *read_text(const char *path, size_t *len) {
    FILE *f = NULL;
#ifdef _WIN32
    const int wn = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    wchar_t *w = wn > 0 ? (wchar_t *)malloc(sizeof *w * (size_t)wn) : NULL;
    if (w) MultiByteToWideChar(CP_UTF8, 0, path, -1, w, wn), f = _wfopen(w, L"rb");
    free(w);
#else
    f = fopen(path, "rb");
#endif
    if (!f) return NULL;
    size_t cap = 1 << 16, n = 0;
    char *buf = (char *)malloc(cap + 1);
    for (size_t got; buf && (got = fread(buf + n, 1, cap - n, f)) > 0;) {
        n += got;
        if (n == cap) {
            char *g = (char *)realloc(buf, cap * 2 + 1);
            if (!g) free(buf), buf = NULL;
            else buf = g, cap *= 2;
        }
    }
    fclose(f);
    if (buf) buf[n] = 0, *len = n;
    return buf;
}

static int is_sep(char c) { return c == '/' || c == '\\'; }

/* a specifier made a module's name: node:* and longshot:* as they are (a bare fs, path... as node:'s), a relative one
   against the importer's folder, an absolute one as it is */
static char *normalize(JSContext *cx, const char *base, const char *name, void *opaque) {
    (void)opaque;
    static const char *const bare[] = {"fs", "path", "os", "zlib", "crypto", "child_process", "process", "buffer", "url",
                                       "util", "fs/promises", "path/posix", "path/win32", "module"};
    if (!strncmp(name, "node:", 5) || !strncmp(name, "longshot:", 9)) return js_strdup(cx, name);
    for (size_t i = 0; i < sizeof bare / sizeof *bare; i++)
        if (!strcmp(name, bare[i])) {
            char *s = (char *)js_malloc(cx, strlen(name) + 6);
            if (s) strcpy(s, "node:"), strcat(s, name);
            return s;
        }
    if (strncmp(name, "./", 2) && strncmp(name, "../", 3)) return js_strdup(cx, name);
    const char *slash = NULL;
    for (const char *p = base; *p; p++)
        if (is_sep(*p)) slash = p;
    const size_t dir = slash ? (size_t)(slash - base) : 0;
    char *out = (char *)js_malloc(cx, dir + strlen(name) + 2);
    if (!out) return NULL;
    memcpy(out, base, dir);
    out[dir] = 0;
    for (const char *p = name; *p;) {   /* (./ and ../ taken off the front, each against the folder) */
        if (!strncmp(p, "./", 2)) {
            p += 2;
        } else if (!strncmp(p, "../", 3)) {
            char *up = NULL;
            for (char *q = out; *q; q++)
                if (is_sep(*q)) up = q;
            if (up) *up = 0;
            p += 3;
        } else {
            const size_t n = strlen(out);
            out[n] = '/';
            strcpy(out + n + 1, p);
            break;
        }
    }
    return out;
}

/* a path as a file: URL (malloc'd): / for \\, a / before a drive letter, and what is not a URL's own character
   percent-encoded (as Node's pathToFileURL) */
static char *file_url(const char *path) {
    const size_t n = strlen(path);
    char *out = (char *)malloc(n * 3 + 16), *o = out;
    if (!out) return NULL;
    o += sprintf(o, "file://%s", is_sep(path[0]) ? "" : "/");
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
        const unsigned char c = *p == '\\' ? '/' : *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("/-._~!$&'()*+,;=:@", c))
            *o++ = (char)c;
        else
            o += sprintf(o, "%%%02X", c);
    }
    *o = 0;
    return out;
}

static JSModuleDef *compile(JSContext *cx, const char *name, const char *src, size_t len) {
    JSValue v = JS_Eval(cx, src, len, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(v)) return NULL;
    JSModuleDef *m = (JSModuleDef *)JS_VALUE_GET_PTR(v);
    JS_FreeValue(cx, v);
    return m;
}

static JSModuleDef *load(JSContext *cx, const char *name, void *opaque) {
    (void)opaque;
    if (!strcmp(name, "longshot:native")) return modtool_native_module(cx, run_argc, run_argv);
    if (!strcmp(name, "longshot:host")) return modtool_host_module(cx);
    if (!strcmp(name, "longshot:shim")) return compile(cx, name, shim_js, sizeof shim_js - 1);
    if (!strncmp(name, "node:", 5)) {
        /* (made of the shim's object: its keys as named exports, the object as the default) */
        JSValue global = JS_GetGlobalObject(cx), fn = JS_GetPropertyStr(cx, global, "__modtoolExports");
        JSValue arg = JS_NewString(cx, name + 5), keys = JS_Call(cx, fn, global, 1, &arg);
        JS_FreeValue(cx, arg), JS_FreeValue(cx, fn), JS_FreeValue(cx, global);
        if (JS_IsException(keys)) return NULL;
        if (!JS_IsArray(keys)) {
            JS_FreeValue(cx, keys);
            JS_ThrowReferenceError(cx, "%s: longshot mod has no such module (its node:* are a listed subset: "
                                   "docs/dev/reference/modtool.md)", name);
            return NULL;
        }
        int64_t n = 0;
        JS_GetLength(cx, keys, &n);
        size_t cap = 512, k = 0;
        char *src = (char *)malloc(cap);
        k += (size_t)snprintf(src, cap, "const m = globalThis.__modtoolModule(%s);\nexport default m;\nexport const {",
                              !strcmp(name + 5, "fs/promises") ? "\"fs/promises\"" : !strcmp(name + 5, "path/posix") ? "\"path/posix\""
                              : !strcmp(name + 5, "path/win32") ? "\"path/win32\"" : "undefined");
        for (int64_t i = 0; src && i < n; i++) {
            JSValue key = JS_GetPropertyUint32(cx, keys, (uint32_t)i);
            const char *s = JS_ToCString(cx, key);
            JS_FreeValue(cx, key);
            if (!s) continue;
            const size_t need = k + strlen(s) + 64;
            if (need > cap) {
                char *g = (char *)realloc(src, cap = need * 2);
                if (!g) free(src), src = NULL;
                else src = g;
            }
            if (src) k += (size_t)snprintf(src + k, cap - k, "%s%s", i ? ", " : " ", s);
            JS_FreeCString(cx, s);
        }
        JS_FreeValue(cx, keys);
        if (!src) return NULL;
        snprintf(src + k, cap - k, " } = m;\n");
        /* (the module's name in the shim's table, when the source above did not name it) */
        char *fixed = src;
        if (strstr(src, "(undefined)")) {
            fixed = (char *)malloc(strlen(src) + strlen(name) + 8);
            if (fixed) {
                const char *at = strstr(src, "(undefined)");
                sprintf(fixed, "%.*s(\"%s\")%s", (int)(at - src), src, name + 5, at + strlen("(undefined)"));
            }
            free(src);
        }
        if (!fixed) return NULL;
        JSModuleDef *m = compile(cx, name, fixed, strlen(fixed));
        free(fixed);
        return m;
    }
    size_t len = 0;
    char *src = read_text(name, &len);
    if (!src) {
        JS_ThrowReferenceError(cx, "cannot find module '%s'", name);
        return NULL;
    }
    /* (a #! line at the top, as a bin script's: commented out, the lines kept) */
    if (len > 1 && src[0] == '#' && src[1] == '!') src[0] = '/', src[1] = '/';
    JSModuleDef *m = compile(cx, name, src, len);
    free(src);
    if (m) {   /* (import.meta.url: the module's file: URL, as Node's, which the tools read their own folder from) */
        char *url = file_url(name);
        JSValue meta = JS_GetImportMeta(cx, m);
        if (!JS_IsException(meta)) JS_SetPropertyStr(cx, meta, "url", JS_NewString(cx, url ? url : name));
        JS_FreeValue(cx, meta);
        free(url);
    }
    return m;
}

void modtool_set_loader(JSRuntime *rt) { JS_SetModuleLoaderFunc(rt, normalize, load, NULL); }

static void report(JSContext *cx, JSValue exc) {
    const char *s = JS_ToCString(cx, exc);
    JSValue stack = JS_IsError(exc) ? JS_GetPropertyStr(cx, exc, "stack") : JS_UNDEFINED;
    const char *st = JS_IsString(stack) ? JS_ToCString(cx, stack) : NULL;
    fprintf(stderr, "longshot mod: %s\n%s", s ? s : "an error", st ? st : "");
    if (s) JS_FreeCString(cx, s);
    if (st) JS_FreeCString(cx, st);
    JS_FreeValue(cx, stack);
}

static void sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

/* Runs the module named entry (its main(argv) with argv after argv[first]) to its end: its exit code */
static int run_entry(const char *entry, int argc, char **argv, int first) {
    run_argc = argc, run_argv = argv;
    JSRuntime *rt = JS_NewRuntime();
    JSContext *cx = rt ? JS_NewContext(rt) : NULL;
    if (!cx) return fprintf(stderr, "longshot mod: out of memory\n"), 1;
    modtool_set_loader(rt);
    /* (the entry's main, given the arguments; its promise's value is the exit code) */
    char boot[4600];
    char quoted[4200];
    size_t k = 0;
    for (const char *p = entry; *p && k + 3 < sizeof quoted; p++) {
        if (*p == '\\' || *p == '"') quoted[k++] = '\\';
        quoted[k++] = *p;
    }
    quoted[k] = 0;
    snprintf(boot, sizeof boot,
             "import \"longshot:shim\";\n"
             "import * as native from \"longshot:native\";\n"
             "import * as host from \"longshot:host\";\n"
             "globalThis.__longshotNatives = { native, host };\n"
             "const { main } = await import(\"%s\");\n"
             "globalThis.__modtoolCode = await main(process.argv.slice(%d));\n", quoted, first);
    JSValue v = JS_Eval(cx, boot, strlen(boot), "<longshot mod>", JS_EVAL_TYPE_MODULE);
    int code = 0;
    if (JS_IsException(v)) {
        JSValue exc = JS_GetException(cx);
        report(cx, exc);
        JS_FreeValue(cx, exc);
        return 1;
    }
    for (;;) {
        JSContext *jc;
        int r;
        while ((r = JS_ExecutePendingJob(rt, &jc)) > 0) {}
        if (r < 0) {
            JSValue exc = JS_GetException(jc);
            report(jc, exc);
            JS_FreeValue(jc, exc);
            return 1;
        }
        JSValue global = JS_GetGlobalObject(cx), tick = JS_GetPropertyStr(cx, global, "__modtoolTimers");
        JSValue next = JS_IsFunction(cx, tick) ? JS_Call(cx, tick, global, 0, NULL) : JS_NewInt32(cx, -1);
        JS_FreeValue(cx, tick), JS_FreeValue(cx, global);
        if (JS_IsException(next)) {
            JSValue exc = JS_GetException(cx);
            report(cx, exc);
            JS_FreeValue(cx, exc);
            return 1;
        }
        int32_t ms = -1;
        JS_ToInt32(cx, &ms, next);
        JS_FreeValue(cx, next);
        if (JS_IsJobPending(rt)) continue;
        if (ms < 0) break;
        sleep_ms(ms > 50 ? 50 : ms);
    }
    if (JS_IsPromise(v) && JS_PromiseState(cx, v) == JS_PROMISE_REJECTED) {
        JSValue exc = JS_PromiseResult(cx, v);
        report(cx, exc);
        JS_FreeValue(cx, exc);
        code = 1;
    } else if (JS_IsPromise(v) && JS_PromiseState(cx, v) == JS_PROMISE_PENDING) {
        fprintf(stderr, "longshot mod: the command never finished (a promise nothing settles)\n");
        code = 1;
    } else {
        JSValue global = JS_GetGlobalObject(cx), c = JS_GetPropertyStr(cx, global, "__modtoolCode");
        int32_t n = 0;
        if (JS_IsNumber(c)) JS_ToInt32(cx, &n, c);
        code = n;
        JS_FreeValue(cx, c), JS_FreeValue(cx, global);
    }
    JS_FreeValue(cx, v);
    fflush(stdout), fflush(stderr);
    /* (no JS_FreeContext/JS_FreeRuntime: the process ends here, and a module a command left half-run is not freed) */
    return code;
}

/* sdk/tools/lib/game-cli.js of the game folder, or of LONGSHOT_SDK */
static int entry_path(char *out, size_t cap) {
    const char *sdk = getenv("LONGSHOT_SDK");
    if (sdk && *sdk) snprintf(out, cap, "%s/tools/lib/game-cli.js", sdk);
    else snprintf(out, cap, "%s/sdk/tools/lib/game-cli.js", modtool_game_dir());
    FILE *f = fopen(out, "rb");
    if (f) fclose(f);
    return f != NULL;
}

int hos_modtool_main(int argc, char **argv) {
    if (argc < 2) return -1;
    const char *a = argv[1];
    if (strcmp(a, "mod") && strcmp(a, "--version") && strcmp(a, "--help") && strcmp(a, "-h")) return -1;
    console_up();
    if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
        fputs(usage, stdout);
        return 0;
    }
    char entry[4200];
    const int sdk = entry_path(entry, sizeof entry);
    if (!strcmp(a, "--version")) {
        const char *dir = modtool_game_dir();
        if (argc > 2 && !strcmp(argv[2], "--json")) {
            printf("{\"version\":\"");
            for (const char *p = hos_version(); *p; p++) printf(*p == '"' || *p == '\\' ? "\\%c" : "%c", *p);
            printf("\",\"modsApi\":\"%s\",\"gameDir\":\"", MODS_API);
            for (const char *p = dir; *p; p++) printf(*p == '"' || *p == '\\' ? "\\%c" : "%c", *p);
            printf("\",\"sdk\":%s}\n", sdk ? "true" : "false");
        } else {
            printf("Longshot %s (mods API %s)\n", hos_version(), MODS_API);
        }
        return 0;
    }
    if (!sdk) {
        fprintf(stderr, "longshot mod: this game has no SDK (%s is missing): build it again with a Longshot that ships "
                        "sdk/ (or set LONGSHOT_SDK)\n", entry);
        return 2;
    }
    return run_entry(entry, argc, argv, 2);
}
