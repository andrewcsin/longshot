/* mod.json read and checked: the rules are in docs/modding/manifest.md, the types in host/mod_manifest.h. */
#include "mod_manifest.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mod_json.h"
#include "ipc_endpoint.h"   /* (longshot) "ipc"'s patterns */

static int say(char *why, size_t cap, const char *fmt, ...) {
    if (why && cap) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(why, cap, fmt, ap);
        va_end(ap);
    }
    return 0;
}

static char *dup(const char *s) {
    const size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

static int lower_or_digit(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }

/* ---- versions ---- */

/* One whole number from 0 to 65535 at *p, no leading zero: 1 and *p past it, or 0 */
static int number(const char **p, uint32_t *out) {
    const char *s = *p;
    if (*s < '0' || *s > '9') return 0;
    if (*s == '0' && s[1] >= '0' && s[1] <= '9') return 0;
    uint32_t v = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (uint32_t)(*s++ - '0');
        if (v > MOD_VERSION_PART_MAX) return 0;
    }
    *out = v, *p = s;
    return 1;
}

int mod_version_parse(const char *s, ModVersion *v, int allow_short) {
    uint32_t part[3] = {0, 0, 0};
    int n = 0;
    for (;;) {
        if (!number(&s, &part[n++])) return 0;
        if (!*s) break;
        if (*s != '.' || n == 3) return 0;
        s++;
    }
    if (n < 3 && !allow_short) return 0;
    v->major = part[0], v->minor = part[1], v->patch = part[2];
    return 1;
}

int mod_version_cmp(ModVersion a, ModVersion b) {
    if (a.major != b.major) return a.major < b.major ? -1 : 1;
    if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
    if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
    return 0;
}

int mod_version_satisfies(ModVersion v, int op, ModVersion want) {
    const int c = mod_version_cmp(v, want);
    switch (op) {
    case MOD_OP_LT: return c < 0;
    case MOD_OP_LE: return c <= 0;
    case MOD_OP_EQ: return c == 0;
    case MOD_OP_GE: return c >= 0;
    case MOD_OP_GT: return c > 0;
    default: return 1;
    }
}

/* ---- ids ---- */

static int id_part(const char *s, size_t n) {
    if (!n || n > MOD_ID_PART || !lower_or_digit(s[0]) || !lower_or_digit(s[n - 1])) return 0;
    for (size_t i = 0; i < n; i++) {
        const char c = s[i];
        if (lower_or_digit(c)) continue;
        if (c != '-' && c != '_' && c != '.') return 0;
        if (!lower_or_digit(s[i + 1])) return 0;   /* (no two separators together; the last is a letter or a digit) */
    }
    return 1;
}

int mod_id_valid(const char *id) {
    const char *slash = strchr(id, '/');
    return slash && id_part(id, (size_t)(slash - id)) && id_part(slash + 1, strlen(slash + 1));
}

/* ---- dependencies ---- */

int mod_dep_parse(const char *s, ModDep *dep, char *why, size_t cap) {
    memset(dep, 0, sizeof *dep);
    const char *p = s;
    while (*p == ' ') p++;
    dep->kind = MOD_DEP_REQUIRED;
    if (!strncmp(p, "(?)", 3)) dep->kind = MOD_DEP_HIDDEN, p += 3;
    else if (*p == '?') dep->kind = MOD_DEP_OPTIONAL, p++;
    else if (*p == '!') dep->kind = MOD_DEP_INCOMPATIBLE, p++;
    else if (*p == '~') dep->kind = MOD_DEP_UNORDERED, p++;
    while (*p == ' ') p++;
    const char *id = p;
    while (*p && *p != ' ' && *p != '<' && *p != '>' && *p != '=') p++;
    const size_t idn = (size_t)(p - id);
    if (!idn) return say(why, cap, "\"%s\": no mod named", s);
    if (!(dep->id = (char *)malloc(idn + 1))) return say(why, cap, "out of memory");
    memcpy(dep->id, id, idn);
    dep->id[idn] = 0;
    const int longshot = !strcmp(dep->id, "longshot");
    if (!longshot && !mod_id_valid(dep->id)) return say(why, cap, "\"%s\": \"%s\" is not a mod's id (owner/name)", s, dep->id);
    if (longshot && dep->kind != MOD_DEP_REQUIRED) return say(why, cap, "\"%s\": longshot takes no prefix", s);
    while (*p == ' ') p++;
    if (*p) {
        if (p[0] == '<' && p[1] == '=') dep->op = MOD_OP_LE, p += 2;
        else if (p[0] == '>' && p[1] == '=') dep->op = MOD_OP_GE, p += 2;
        else if (p[0] == '<') dep->op = MOD_OP_LT, p++;
        else if (p[0] == '>') dep->op = MOD_OP_GT, p++;
        else if (p[0] == '=' && p[1] != '=') dep->op = MOD_OP_EQ, p++;
        else return say(why, cap, "\"%s\": not an operator (<, <=, =, >=, >)", s);
        while (*p == ' ') p++;
        const char *ver = p;
        while (*p && *p != ' ') p++;
        char tmp[32];
        if ((size_t)(p - ver) >= sizeof tmp) return say(why, cap, "\"%s\": not a version", s);
        memcpy(tmp, ver, (size_t)(p - ver));
        tmp[p - ver] = 0;
        if (!mod_version_parse(tmp, &dep->version, 1)) return say(why, cap, "\"%s\": \"%s\" is not a version", s, tmp);
        while (*p == ' ') p++;
        if (*p) return say(why, cap, "\"%s\": something after the version", s);
        if (dep->kind == MOD_DEP_INCOMPATIBLE) return say(why, cap, "\"%s\": an incompatible mod takes no version", s);
    }
    return 1;
}

/* ---- permissions ---- */

static const char *const PERMISSIONS[] = {
    "state.read", "actors.read", "items.read", "input.read", "content.read",
    "gfx.world", "gfx.textures", "audio", "storage", "content.patch", "content.add", "session",
    "state.write", "actors.write", "actors.spawn", "items.grant", "input.write", "camera.write", "gfx.shader",
    "romfs.read", "save.flags", "net:*", "net.lan", "romfs.provide",
    "memory.read", "memory.write", "hooks.unsafe", "exefs", "native",
    "discord.status",
    /* (longshot) system-only: a manifest may name them, and the loader refuses every mod but Longshot's own system mods that
       does (docs/modding/system-mods.md) */
    "mods.inspect", "mods.control", "ipc"};

/* net:<scheme>://<host>[:<port>] with scheme https or wss (the network is encrypted or not used: spec 9.4), a lower-case
   host name, and nothing after it */
static int net_origin(const char *s) {
    static const char *const schemes[] = {"https://", "wss://"};
    const char *p = NULL;
    for (int i = 0; i < 2 && !p; i++)
        if (!strncmp(s, schemes[i], strlen(schemes[i]))) p = s + strlen(schemes[i]);
    if (!p) return 0;
    const char *host = p;
    while (lower_or_digit(*p) || *p == '-' || *p == '.') p++;
    if (p == host || p - host > 253 || *host == '.' || *host == '-' || p[-1] == '.' || p[-1] == '-') return 0;
    for (const char *q = host; q + 1 < p; q++)
        if (q[0] == '.' && q[1] == '.') return 0;
    if (*p == ':') {
        p++;
        uint32_t port;
        if (!number(&p, &port) || !port) return 0;
    }
    return !*p;
}

static int permission_known(const char *s) {
    for (size_t i = 0; i < sizeof PERMISSIONS / sizeof PERMISSIONS[0]; i++)
        if (!strcmp(s, PERMISSIONS[i])) return 1;
    if (!strncmp(s, "ui.", 3)) {   /* ui.hud, ui.settings, ... */
        const char *p = s + 3;
        if (*p < 'a' || *p > 'z') return 0;
        while (lower_or_digit(*p) || *p == '_') p++;
        return !*p;
    }
    if (!strncmp(s, "net:", 4)) return net_origin(s + 4);
    return 0;
}

/* ---- the file ---- */

typedef struct {
    char *why;
    size_t cap;
    const char **field;
} Err;

static int bad(Err *e, const char *field, const char *fmt, ...) {
    *e->field = field;
    if (e->why && e->cap) {
        char msg[200];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(msg, sizeof msg, fmt, ap);
        va_end(ap);
        snprintf(e->why, e->cap, "%s: %s", field, msg);
    }
    return 0;
}

static int text_ok(const char *s, size_t max) {
    const size_t n = strlen(s);
    if (!n || n > max) return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p < 0x20 || *p == 0x7F) return 0;
    return 1;
}

/* A relative path inside the mod: parts of 1 to 255 bytes between '/', none "." or "..", no backslash, ':' or control */
static int path_ok(const char *s) {
    if (!*s || *s == '/' || strlen(s) > 1024) return 0;
    const char *part = s;
    for (const char *p = s;; p++) {
        if (*p == '/' || !*p) {
            const size_t n = (size_t)(p - part);
            if (!n || n > 255 || (n == 1 && part[0] == '.') || (n == 2 && part[0] == '.' && part[1] == '.')) return 0;
            if (!*p) return 1;
            part = p + 1;
        } else if (*p == '\\' || *p == ':' || (unsigned char)*p < 0x20 || *p == 0x7F) return 0;
    }
}

static void free_list(char **l, int n);

static int by_text(const void *x, const void *y) { return strcmp(*(const char *const *)x, *(const char *const *)y); }
static const char DUP_NOMEM[] = "";
/* A string n records (size bytes apart, the string's pointer at offset in each) hold twice, found by sorting, or NULL;
   DUP_NOMEM when out of memory. (Not each with every earlier one: lists can hold thousands) */
static const char *duplicate(const void *records, int n, size_t size, size_t offset) {
    if (n < 2) return NULL;
    const char **all = (const char **)malloc((size_t)n * sizeof *all);
    if (!all) return DUP_NOMEM;
    for (int i = 0; i < n; i++) memcpy(&all[i], (const char *)records + (size_t)i * size + offset, sizeof all[i]);
    qsort(all, (size_t)n, sizeof *all, by_text);
    const char *twice = NULL;
    for (int i = 1; i < n && !twice; i++)
        if (!strcmp(all[i - 1], all[i])) twice = all[i];
    free(all);
    return twice;
}

/* An array of distinct strings, each taken by ok (NULL: any non-empty text): its copies in *out, *n */
static int strings(Err *e, const char *field, const ModJson *v, int (*ok)(const char *), const char *what, char ***out, int *n) {
    if (v->type != MOD_JSON_ARRAY) return bad(e, field, "not an array");
    *out = (char **)calloc((size_t)v->count + 1, sizeof **out);
    if (!*out) return bad(e, field, "out of memory");
    for (const ModJson *s = v->child; s; s = s->next) {
        if (s->type != MOD_JSON_STRING) return bad(e, field, "an entry that is not a string");
        if (ok ? !ok(s->str) : !text_ok(s->str, 256)) return bad(e, field, "\"%.80s\" is not %s", s->str, what);
        if (!((*out)[(*n)++] = dup(s->str))) return bad(e, field, "out of memory");
    }
    const char *twice = duplicate((const char *const *)*out, *n, sizeof **out, 0);
    if (twice == DUP_NOMEM) return bad(e, field, "out of memory");
    if (twice) return bad(e, field, "\"%.80s\" twice", twice);
    return 1;
}

static int build_ok(const char *s) {
    if (!strcmp(s, "*")) return 1;
    const size_t n = strlen(s);
    if (n < 8 || n > 64) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    return 1;
}
/* An API feature's name: dotted parts, each starting with a lower-case letter, then letters (either case), digits and _
   ("player.state.maxLife": a field's feature is its record's path, in the API's lowerCamelCase) */
static int feature_ok(const char *s) {
    if (strlen(s) > 128) return 0;
    for (int start = 1; ; s++) {
        if (start && (*s < 'a' || *s > 'z')) return 0;
        start = 0;
        if (!*s) return 1;
        if (*s == '.') start = 1;
        else if (!lower_or_digit(*s) && !(*s >= 'A' && *s <= 'Z') && *s != '_') return 0;
    }
}
static int claim_ok(const char *s) {
    if (!lower_or_digit(*s) || strlen(s) > 128) return 0;
    for (; *s; s++)
        if (!lower_or_digit(*s) && !strchr("_.:/-", *s)) return 0;
    return 1;
}

/* An export's name: a JavaScript identifier of ASCII letters, digits, _ and $, not starting with a digit, at most 64
   bytes, and not "default" (a module's default export is never another mod's to call) */
static int export_ok(const char *s) {
    const size_t n = strlen(s);
    if (!n || n > 64 || (*s >= '0' && *s <= '9') || !strcmp(s, "default")) return 0;
    for (; *s; s++)
        if (!lower_or_digit(*s) && !(*s >= 'A' && *s <= 'Z') && *s != '_' && *s != '$') return 0;
    return 1;
}
/* An entry of "ipc": an endpoint pattern (host/ipc_endpoint.h) */
static int ipc_decl_ok(const char *s) { return ipc_pattern_ok(s, NULL, 0); }

/* An entry of "net": "*" (any server: the permission net:*), or an origin a mod may reach, wss: or https: only (spec 9.4) */
static int net_decl_ok(const char *s) {
    if (!strcmp(s, "*")) return 1;
    return net_origin(s);
}

static const char *str_of(Err *e, const ModJson *root, const char *field, int required, int *ok) {
    const ModJson *v = mod_json_get(root, field);
    *ok = 1;
    if (!v) {
        if (required) *ok = bad(e, field, "missing");
        return NULL;
    }
    if (v->type != MOD_JSON_STRING) return *ok = bad(e, field, "not a string"), NULL;
    return v->str;
}

static int has(char **list, int n, const char *s) {
    for (int i = 0; i < n; i++)
        if (!strcmp(list[i], s)) return 1;
    return 0;
}

/* ---- declared settings (spec 11.5; docs/modding/settings.md) ---- */

static const char *const SETTING_TYPES[MOD_SETTING_TYPES] = {"toggle", "choice", "slider", "number", "text", "keybind",
                                                              "color"};
static const char *const SETTING_SCOPES[] = {"global", "profile", "save"};

int mod_setting_type_of(const char *name) {
    for (int i = 0; i < MOD_SETTING_TYPES; i++)
        if (!strcmp(name, SETTING_TYPES[i])) return i;
    return -1;
}
const char *mod_setting_type_name(int type) { return type >= 0 && type < MOD_SETTING_TYPES ? SETTING_TYPES[type] : "?"; }
const char *mod_setting_scope_name(int scope) { return scope >= 0 && scope <= MOD_SCOPE_SAVE ? SETTING_SCOPES[scope] : "?"; }

/* A key's name, as the menu's keybind rows and longshot/ui's Keybind name keys (gpu/vk/vk_modui.cpp key_name): A to Z, 0 to
   9, F1 to F24, Num0 to Num9, and the named ones below */
int mod_setting_key_ok(const char *k) {
    static const char *const named[] = {"Backspace", "Tab", "Enter", "Shift", "Ctrl", "Alt", "Space", "PageUp", "PageDown",
        "End", "Home", "Left", "Up", "Right", "Down", "Delete", "Num*", "Num+", "Num-", "Num.", "Num/", "LShift", "RShift",
        "LCtrl", "RCtrl", "LAlt", "RAlt", ";", "=", ",", "-", ".", "/", "`", "[", "\\", "]", "'"};
    const size_t n = strlen(k);
    if (n == 1 && ((k[0] >= 'A' && k[0] <= 'Z') || (k[0] >= '0' && k[0] <= '9'))) return 1;
    if (n == 4 && !strncmp(k, "Num", 3) && k[3] >= '0' && k[3] <= '9') return 1;
    if ((n == 2 || n == 3) && k[0] == 'F' && k[1] >= '1' && k[1] <= '9') {
        const int f = n == 2 ? k[1] - '0' : (k[2] >= '0' && k[2] <= '9' ? (k[1] - '0') * 10 + k[2] - '0' : 0);
        return f >= 1 && f <= 24;
    }
    for (size_t i = 0; i < sizeof named / sizeof *named; i++)
        if (!strcmp(k, named[i])) return 1;
    return 0;
}

/* A controller button's name, by the Switch's own labels (the game's controller: the player's own pad is mapped onto them) */
int mod_setting_pad_ok(const char *p) {
    static const char *const names[] = {"A", "B", "X", "Y", "L", "R", "ZL", "ZR", "Plus", "Minus", "Up", "Down", "Left",
                                        "Right", "LStick", "RStick"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(p, names[i])) return 1;
    return 0;
}

static int color_ok(const char *c) {
    if (strlen(c) != 7 || c[0] != '#') return 0;
    for (int i = 1; i < 7; i++)
        if (!((c[i] >= '0' && c[i] <= '9') || (c[i] >= 'a' && c[i] <= 'f') || (c[i] >= 'A' && c[i] <= 'F'))) return 0;
    return 1;
}

/* v on a step of `step` from `from` (within a millionth of a step: decimal steps such as 0.1 are not exact in binary) */
static int on_step(double v, double from, double step) {
    const double k = (v - from) / step;
    if (!(k < 1e15 && k > -1e15)) return 0;   /* (past where a double holds every step) */
    const double r = k < 0 ? -(double)(long long)(-k + 0.5) : (double)(long long)(k + 0.5);
    const double d = k - r;
    return d < 1e-6 && d > -1e-6;
}

static int whole_in(const ModJson *v, double lo, double hi) {
    return v->type == MOD_JSON_NUMBER && v->num >= lo && v->num <= hi && v->num == (double)(long long)v->num;
}

static int setting_text_ok(const char *s, size_t max) {
    if (strlen(s) > max) return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (*p < 0x20 || *p == 0x7F) return 0;
    return 1;
}

int mod_setting_value_ok(const ModSetting *s, const ModJson *v, char *why, size_t cap) {
    switch (s->type) {
    case MOD_SETTING_TOGGLE:
        if (v->type == MOD_JSON_TRUE || v->type == MOD_JSON_FALSE) return 1;
        return say(why, cap, "a toggle is true or false");
    case MOD_SETTING_CHOICE:
        if (whole_in(v, 0, s->noptions - 1)) return 1;
        return say(why, cap, "a choice is the index of one of its %d options, 0 to %d", s->noptions, s->noptions - 1);
    case MOD_SETTING_SLIDER:
        if (v->type != MOD_JSON_NUMBER || v->num < s->min || v->num > s->max)
            return say(why, cap, "a number from %g to %g", s->min, s->max);
        if (!on_step(v->num, s->min, s->step)) return say(why, cap, "%g is not on a step of %g from %g", v->num, s->step, s->min);
        return 1;
    case MOD_SETTING_NUMBER:
        if (v->type != MOD_JSON_NUMBER) return say(why, cap, "a number");
        if ((s->has_min && v->num < s->min) || (s->has_max && v->num > s->max)) {
            if (s->has_min && s->has_max) return say(why, cap, "a number from %g to %g", s->min, s->max);
            return say(why, cap, s->has_min ? "a number of at least %g" : "a number of at most %g", s->has_min ? s->min : s->max);
        }
        if (s->step > 0 && !on_step(v->num, s->has_min ? s->min : 0, s->step))
            return say(why, cap, "%g is not on a step of %g from %g", v->num, s->step, s->has_min ? s->min : 0);
        return 1;
    case MOD_SETTING_TEXT:
        if (v->type != MOD_JSON_STRING) return say(why, cap, "a text is a string");
        if (!setting_text_ok(v->str, (size_t)s->max_length))
            return say(why, cap, "a text of at most %d bytes, with no control character (no line break)", s->max_length);
        return 1;
    case MOD_SETTING_KEYBIND: {
        if (v->type != MOD_JSON_OBJECT) return say(why, cap, "a keybind is {\"key\": a key's name or null, \"pad\": a button's "
                                                              "name or null}");
        for (const ModJson *f = v->child; f; f = f->next) {
            const int key = !strcmp(f->key, "key"), pad = !strcmp(f->key, "pad");
            if (!key && !pad) return say(why, cap, "a keybind has \"key\" and \"pad\", not \"%.32s\"", f->key);
            if (f->type == MOD_JSON_NULL) continue;
            if (f->type != MOD_JSON_STRING || !(key ? mod_setting_key_ok(f->str) : mod_setting_pad_ok(f->str)))
                return say(why, cap, key ? "\"key\" is a key's name, such as \"F6\", \"K\" or \"Space\", or null"
                                         : "\"pad\" is a button's name, such as \"L\", \"ZR\" or \"Minus\", or null");
        }
        return 1;
    }
    case MOD_SETTING_COLOR:
        if (v->type == MOD_JSON_STRING && color_ok(v->str)) return 1;
        return say(why, cap, "a color is \"#rrggbb\"");
    }
    return say(why, cap, "an unknown type of setting");
}

/* ---- a value as JSON text ---- */

typedef struct { char *p; size_t n, cap; int oom; } Text;

static void tput(Text *t, const char *s, size_t n) {
    if (t->oom) return;
    if (t->n + n + 1 > t->cap) {
        size_t cap = t->cap ? t->cap * 2 : 64;
        while (cap < t->n + n + 1) cap *= 2;
        char *g = (char *)realloc(t->p, cap);
        if (!g) {
            t->oom = 1;
            return;
        }
        t->p = g, t->cap = cap;
    }
    memcpy(t->p + t->n, s, n);
    t->n += n;
    t->p[t->n] = 0;
}
static void tputs(Text *t, const char *s) { tput(t, s, strlen(s)); }
static void tstring(Text *t, const char *s) {
    tput(t, "\"", 1);
    for (; *s; s++) {
        char esc[8];
        if (*s == '"' || *s == '\\') esc[0] = '\\', esc[1] = *s, tput(t, esc, 2);
        else if ((unsigned char)*s < 0x20) snprintf(esc, sizeof esc, "\\u%04x", (unsigned char)*s), tput(t, esc, 6);
        else tput(t, s, 1);
    }
    tput(t, "\"", 1);
}
static void tnumber(Text *t, double v) {
    char b[40];
    if (v == 0) v = 0;   /* (-0 is 0) */
    if (v == (double)(long long)v && v < 9007199254740992.0 && v > -9007199254740992.0) snprintf(b, sizeof b, "%lld", (long long)v);
    else snprintf(b, sizeof b, "%.17g", v);
    tputs(t, b);
}
static char *tdone(Text *t) {
    if (t->oom) {
        free(t->p);
        return NULL;
    }
    return t->p ? t->p : dup("null");
}

static void keybind_json(Text *t, const char *key, const char *pad) {
    tputs(t, "{\"key\":");
    if (key) tstring(t, key);
    else tputs(t, "null");
    tputs(t, ",\"pad\":");
    if (pad) tstring(t, pad);
    else tputs(t, "null");
    tputs(t, "}");
}

char *mod_setting_json_of(const ModSetting *s, const ModJson *v) {
    Text t = {NULL, 0, 0, 0};
    switch (s->type) {
    case MOD_SETTING_TOGGLE: tputs(&t, v->type == MOD_JSON_TRUE ? "true" : "false"); break;
    case MOD_SETTING_CHOICE:
    case MOD_SETTING_SLIDER:
    case MOD_SETTING_NUMBER: tnumber(&t, v->num); break;
    case MOD_SETTING_TEXT: tstring(&t, v->str); break;
    case MOD_SETTING_COLOR: {
        char c[8];
        for (int i = 0; i < 7; i++) c[i] = (char)(v->str[i] >= 'A' && v->str[i] <= 'F' ? v->str[i] + 32 : v->str[i]);
        c[7] = 0;
        tstring(&t, c);
        break;
    }
    case MOD_SETTING_KEYBIND: {
        const ModJson *k = mod_json_get(v, "key"), *p = mod_json_get(v, "pad");
        keybind_json(&t, k && k->type == MOD_JSON_STRING ? k->str : NULL, p && p->type == MOD_JSON_STRING ? p->str : NULL);
        break;
    }
    default: tputs(&t, "null");
    }
    return tdone(&t);
}

char *mod_setting_default_json(const ModSetting *s) {
    Text t = {NULL, 0, 0, 0};
    switch (s->type) {
    case MOD_SETTING_TOGGLE: tputs(&t, s->def_bool ? "true" : "false"); break;
    case MOD_SETTING_CHOICE:
    case MOD_SETTING_SLIDER:
    case MOD_SETTING_NUMBER: tnumber(&t, s->def_num); break;
    case MOD_SETTING_TEXT:
    case MOD_SETTING_COLOR: tstring(&t, s->def_text ? s->def_text : ""); break;
    case MOD_SETTING_KEYBIND: keybind_json(&t, s->def_key, s->def_pad); break;
    default: tputs(&t, "null");
    }
    return tdone(&t);
}

static void setting_free(ModSetting *s) {
    free(s->id), free(s->label), free(s->help), free(s->unit), free(s->def_text), free(s->def_key), free(s->def_pad);
    free(s->legacy_option);
    free_list(s->options, s->noptions);
    memset(s, 0, sizeof *s);
}

/* A setting's id: a lower-case letter, then letters, digits and _ (a property name in every language the API has) */
static int setting_id_ok(const char *s) {
    const size_t n = strlen(s);
    if (!n || n > MOD_SETTING_ID || s[0] < 'a' || s[0] > 'z') return 0;
    for (size_t i = 1; i < n; i++)
        if (!lower_or_digit(s[i]) && !(s[i] >= 'A' && s[i] <= 'Z') && s[i] != '_') return 0;
    return 1;
}

static int finite_number(const ModJson *v) { return v && v->type == MOD_JSON_NUMBER && v->num == v->num && v->num - v->num == 0; }

/* One entry of "settings": its fields checked as docs/modding/settings.md says. 0 with the error set (field "settings") */
static int read_setting(ModSetting *st, const ModJson *x, unsigned flags, Err *e) {
    char what[MOD_SETTING_ID + 16] = "a setting";
    const ModJson *f;
#define SBAD(...) bad(e, "settings", __VA_ARGS__)
    if (x->type != MOD_JSON_OBJECT) return SBAD("an entry that is not an object");
    if (!(f = mod_json_get(x, "id")) || f->type != MOD_JSON_STRING) return SBAD("a setting without an \"id\" (a string)");
    if (!setting_id_ok(f->str))
        return SBAD("\"%.80s\" is not a setting's id (a lower-case letter, then letters, digits and _, at most %d)", f->str,
                    MOD_SETTING_ID);
    if (!(st->id = dup(f->str))) return SBAD("out of memory");
    snprintf(what, sizeof what, "\"%s\"", st->id);
    if (!(f = mod_json_get(x, "type")) || f->type != MOD_JSON_STRING || (st->type = mod_setting_type_of(f->str)) < 0)
        return SBAD("%s: \"type\" is one of toggle, choice, slider, number, text, keybind, color", what);
    if (!(f = mod_json_get(x, "label")) || f->type != MOD_JSON_STRING || !text_ok(f->str, MOD_SETTING_LABEL))
        return SBAD("%s: \"label\" is text of 1 to %d bytes, with no control character", what, MOD_SETTING_LABEL);
    if (!(st->label = dup(f->str))) return SBAD("out of memory");
    if ((f = mod_json_get(x, "help"))) {
        if (f->type != MOD_JSON_STRING || !text_ok(f->str, MOD_SETTING_HELP))
            return SBAD("%s: \"help\" is text of 1 to %d bytes, with no control character", what, MOD_SETTING_HELP);
        if (!(st->help = dup(f->str))) return SBAD("out of memory");
    }
    st->scope = MOD_SCOPE_PROFILE;
    if ((f = mod_json_get(x, "scope"))) {
        int sc = -1;
        for (int i = 0; f->type == MOD_JSON_STRING && i < 3; i++)
            if (!strcmp(f->str, SETTING_SCOPES[i])) sc = i;
        if (sc < 0) return SBAD("%s: \"scope\" is \"global\", \"profile\" or \"save\"", what);
        st->scope = sc;
    }
    if ((f = mod_json_get(x, "restart"))) {
        if (f->type != MOD_JSON_TRUE && f->type != MOD_JSON_FALSE) return SBAD("%s: \"restart\" is true or false", what);
        st->restart = f->type == MOD_JSON_TRUE;
    }
    if ((f = mod_json_get(x, "secret"))) {
        if (f->type != MOD_JSON_TRUE && f->type != MOD_JSON_FALSE) return SBAD("%s: \"secret\" is true or false", what);
        if (st->type != MOD_SETTING_TEXT) return SBAD("%s: \"secret\" is for a text", what);
        st->secret = f->type == MOD_JSON_TRUE;
    }
    /* (longshot) legacyOption: a system mod's setting that was a line of longshot_options.ini before it was the mod's
       (docs/modding/system-mods.md#settings-that-were-the-engines): its key, taken once as its first value. Only Longshot's
       own settings ever had a line there: a player's mod naming one is refused */
    if ((f = mod_json_get(x, "legacyOption"))) {
        if (!(flags & MOD_MANIFEST_SYSTEM)) return SBAD("%s: \"legacyOption\" is for Longshot's own built-in mods", what);
        int key_ok = f->type == MOD_JSON_STRING && f->str[0] && strlen(f->str) <= 64;
        for (const char *c = key_ok ? f->str : ""; *c; c++)
            if (!lower_or_digit(*c) && *c != '_') key_ok = 0;
        if (!key_ok) return SBAD("%s: \"legacyOption\" is an options file key (a-z, 0-9 and _, at most 64)", what);
        if (st->type != MOD_SETTING_TOGGLE && st->type != MOD_SETTING_TEXT && st->type != MOD_SETTING_NUMBER)
            return SBAD("%s: \"legacyOption\" is for a toggle, a text or a number", what);
        if (!(st->legacy_option = dup(f->str))) return SBAD("out of memory");
    }
    /* (a field of another type's is refused, so a mistyped setting is found here and not by a player) */
    static const struct { const char *field; unsigned types; } own[] = {
        {"options", 1u << MOD_SETTING_CHOICE},
        {"min", 1u << MOD_SETTING_SLIDER | 1u << MOD_SETTING_NUMBER},
        {"max", 1u << MOD_SETTING_SLIDER | 1u << MOD_SETTING_NUMBER},
        {"step", 1u << MOD_SETTING_SLIDER | 1u << MOD_SETTING_NUMBER},
        {"unit", 1u << MOD_SETTING_SLIDER | 1u << MOD_SETTING_NUMBER},
        {"maxLength", 1u << MOD_SETTING_TEXT}};
    for (size_t i = 0; i < sizeof own / sizeof *own; i++)
        if (mod_json_get(x, own[i].field) && !(own[i].types >> st->type & 1u))
            return SBAD("%s: \"%s\" is not a field of a %s", what, own[i].field, SETTING_TYPES[st->type]);
    if ((f = mod_json_get(x, "unit"))) {
        if (f->type != MOD_JSON_STRING || !text_ok(f->str, MOD_SETTING_UNIT))
            return SBAD("%s: \"unit\" is text of 1 to %d bytes", what, MOD_SETTING_UNIT);
        if (!(st->unit = dup(f->str))) return SBAD("out of memory");
    }
    const ModJson *def = mod_json_get(x, "default");
    switch (st->type) {
    case MOD_SETTING_TOGGLE:
        if (def && def->type != MOD_JSON_TRUE && def->type != MOD_JSON_FALSE) return SBAD("%s: its default is true or false", what);
        st->def_bool = def && def->type == MOD_JSON_TRUE;
        break;
    case MOD_SETTING_CHOICE: {
        if (!(f = mod_json_get(x, "options")) || f->type != MOD_JSON_ARRAY || f->count < 1 || f->count > MOD_SETTING_OPTIONS)
            return SBAD("%s: \"options\" is a list of 1 to %d labels", what, MOD_SETTING_OPTIONS);
        if (!(st->options = (char **)calloc((size_t)f->count + 1, sizeof *st->options))) return SBAD("out of memory");
        for (const ModJson *o = f->child; o; o = o->next) {
            if (o->type != MOD_JSON_STRING || !text_ok(o->str, MOD_SETTING_LABEL))
                return SBAD("%s: an option is text of 1 to %d bytes, with no control character", what, MOD_SETTING_LABEL);
            if (!(st->options[st->noptions++] = dup(o->str))) return SBAD("out of memory");
        }
        const char *twice = duplicate((const char *const *)st->options, st->noptions, sizeof *st->options, 0);
        if (twice == DUP_NOMEM) return SBAD("out of memory");
        if (twice) return SBAD("%s: the option \"%.80s\" twice", what, twice);
        if (def && !whole_in(def, 0, st->noptions - 1))
            return SBAD("%s: its default is an option's index, 0 to %d", what, st->noptions - 1);
        st->def_num = def ? def->num : 0;
        break;
    }
    case MOD_SETTING_SLIDER:
    case MOD_SETTING_NUMBER: {
        const ModJson *lo = mod_json_get(x, "min"), *hi = mod_json_get(x, "max"), *step = mod_json_get(x, "step");
        if ((lo && !finite_number(lo)) || (hi && !finite_number(hi)) || (step && !finite_number(step)))
            return SBAD("%s: \"min\", \"max\" and \"step\" are numbers", what);
        if (st->type == MOD_SETTING_SLIDER && (!lo || !hi)) return SBAD("%s: a slider has \"min\" and \"max\"", what);
        st->has_min = lo != NULL, st->has_max = hi != NULL;
        st->min = lo ? lo->num : 0, st->max = hi ? hi->num : 0;
        if (lo && hi && !(st->min < st->max || (st->type == MOD_SETTING_NUMBER && st->min == st->max)))
            return SBAD("%s: \"min\" is less than \"max\"", what);
        if (step && !(step->num > 0)) return SBAD("%s: \"step\" is more than 0", what);
        st->step = step ? step->num : st->type == MOD_SETTING_SLIDER ? 1 : 0;
        if (st->type == MOD_SETTING_SLIDER && (st->max - st->min) / st->step > MOD_SETTING_STEPS)
            return SBAD("%s: more than %d steps from \"min\" to \"max\"", what, MOD_SETTING_STEPS);
        if (def && !finite_number(def)) return SBAD("%s: its default is a number", what);
        st->def_num = def ? def->num : st->has_min ? st->min : 0;
        ModJson d;
        memset(&d, 0, sizeof d);
        d.type = MOD_JSON_NUMBER, d.num = st->def_num;
        char why[160];
        if (!mod_setting_value_ok(st, &d, why, sizeof why))
            return SBAD("%s: its default%s is not one of its values: %s", what, def ? "" : " (none given: min, or 0)", why);
        break;
    }
    case MOD_SETTING_TEXT:
        st->max_length = MOD_SETTING_TEXT_DEFAULT;
        if ((f = mod_json_get(x, "maxLength"))) {
            if (!whole_in(f, 1, MOD_SETTING_TEXT_MAX)) return SBAD("%s: \"maxLength\" is 1 to %d (bytes)", what, MOD_SETTING_TEXT_MAX);
            st->max_length = (int)f->num;
        }
        if (def && (def->type != MOD_JSON_STRING || !setting_text_ok(def->str, (size_t)st->max_length)))
            return SBAD("%s: its default is text of at most %d bytes, with no control character", what, st->max_length);
        if (!(st->def_text = dup(def ? def->str : ""))) return SBAD("out of memory");
        break;
    case MOD_SETTING_KEYBIND: {
        const char *key = NULL, *pad = NULL;
        if (def && def->type == MOD_JSON_STRING) {   /* ("F6": the key alone) */
            key = def->str;
            if (!mod_setting_key_ok(key)) return SBAD("%s: its default \"%.32s\" is not a key's name", what, key);
        } else if (def) {
            char why[160];
            if (!mod_setting_value_ok(st, def, why, sizeof why)) return SBAD("%s: its default: %s", what, why);
            const ModJson *k = mod_json_get(def, "key"), *p = mod_json_get(def, "pad");
            key = k && k->type == MOD_JSON_STRING ? k->str : NULL;
            pad = p && p->type == MOD_JSON_STRING ? p->str : NULL;
        }
        if ((key && !(st->def_key = dup(key))) || (pad && !(st->def_pad = dup(pad)))) return SBAD("out of memory");
        break;
    }
    case MOD_SETTING_COLOR:
        if (def && (def->type != MOD_JSON_STRING || !color_ok(def->str))) return SBAD("%s: its default is \"#rrggbb\"", what);
        if (!(st->def_text = dup(def ? def->str : "#ffffff"))) return SBAD("out of memory");
        for (char *c = st->def_text; *c; c++) *c = (char)(*c >= 'A' && *c <= 'F' ? *c + 32 : *c);
        break;
    }
#undef SBAD
    return 1;
}

/* A save flag's id: 1 to MOD_SAVE_FLAG_ID of letters, digits, . _ - (a key of the stored object, no escape needed) */
static int save_flag_id_ok(const char *s) {
    const size_t n = strlen(s);
    if (!n || n > MOD_SAVE_FLAG_ID) return 0;
    for (size_t i = 0; i < n; i++)
        if (!lower_or_digit(s[i]) && !(s[i] >= 'A' && s[i] <= 'Z') && s[i] != '.' && s[i] != '_' && s[i] != '-') return 0;
    return 1;
}

/* "saveFlags": the mod's own flags kept with the save slot (spec 9.6; docs/modding/storage.md#save-flags) */
static int read_save_flags(ModManifest *m, const ModJson *v, Err *e) {
#define FBAD(...) bad(e, "saveFlags", __VA_ARGS__)
    if (v->type != MOD_JSON_ARRAY) return FBAD("not an array");
    if (v->count > MOD_SAVE_FLAGS_MAX) return FBAD("more than %d flags", MOD_SAVE_FLAGS_MAX);
    if (!(m->save_flags = (ModSaveFlag *)calloc((size_t)v->count + 1, sizeof *m->save_flags))) return FBAD("out of memory");
    for (const ModJson *x = v->child; x; x = x->next) {
        ModSaveFlag *f = &m->save_flags[m->nsave_flags++];
        const ModJson *g;
        if (x->type != MOD_JSON_OBJECT) return FBAD("an entry that is not an object");
        if (!(g = mod_json_get(x, "id")) || g->type != MOD_JSON_STRING) return FBAD("a flag without an \"id\" (a string)");
        if (!save_flag_id_ok(g->str))
            return FBAD("\"%.80s\" is not a flag's id (1 to %d of letters, digits, . _ -)", g->str, MOD_SAVE_FLAG_ID);
        if (!(f->id = dup(g->str))) return FBAD("out of memory");
        if (!(g = mod_json_get(x, "kind")) || g->type != MOD_JSON_STRING ||
            (strcmp(g->str, "switch") && strcmp(g->str, "counter")))
            return FBAD("\"%s\": \"kind\" is \"switch\" or \"counter\"", f->id);
        f->kind = strcmp(g->str, "switch") ? MOD_FLAG_COUNTER : MOD_FLAG_SWITCH;
        const ModJson *lo = mod_json_get(x, "min"), *hi = mod_json_get(x, "max"), *def = mod_json_get(x, "default");
        if (f->kind == MOD_FLAG_SWITCH && (lo || hi)) return FBAD("\"%s\": a switch has no \"min\" or \"max\" (it is 0 or 1)", f->id);
        if ((lo && !whole_in(lo, -2147483648.0, 2147483647.0)) || (hi && !whole_in(hi, -2147483648.0, 2147483647.0)))
            return FBAD("\"%s\": \"min\" and \"max\" are whole numbers of 32 bits", f->id);
        f->min = f->kind == MOD_FLAG_SWITCH ? 0 : lo ? (int64_t)lo->num : 0;
        f->max = f->kind == MOD_FLAG_SWITCH ? 1 : hi ? (int64_t)hi->num : 2147483647;
        if (f->min > f->max) return FBAD("\"%s\": \"min\" is more than \"max\"", f->id);
        if (def && !whole_in(def, (double)f->min, (double)f->max))
            return FBAD("\"%s\": its default is a whole number from %lld to %lld", f->id, (long long)f->min, (long long)f->max);
        f->def = def ? (int64_t)def->num : f->min > 0 ? f->min : f->max < 0 ? f->max : 0;
    }
    const char *twice = duplicate(m->save_flags, m->nsave_flags, sizeof *m->save_flags, offsetof(ModSaveFlag, id));
    if (twice == DUP_NOMEM) return FBAD("out of memory");
    if (twice) return FBAD("the id \"%.80s\" twice", twice);
    if (m->nsave_flags && !has(m->permissions, m->npermissions, "storage") &&
        !has(m->optional_permissions, m->noptional_permissions, "storage"))
        return FBAD("save flags need \"storage\" in \"permissions\" (they are kept in storage.save)");
    return 1;
#undef FBAD
}

static int read_settings(ModManifest *m, const ModJson *v, unsigned flags, Err *e) {
    if (v->type != MOD_JSON_ARRAY) return bad(e, "settings", "not an array");
    if (v->count > MOD_SETTINGS_MAX) return bad(e, "settings", "more than %d settings", MOD_SETTINGS_MAX);
    if (!(m->settings = (ModSetting *)calloc((size_t)v->count + 1, sizeof *m->settings))) return bad(e, "settings", "out of memory");
    for (const ModJson *x = v->child; x; x = x->next)
        if (!read_setting(&m->settings[m->nsettings++], x, flags, e)) return 0;
    const char *twice = duplicate(m->settings, m->nsettings, sizeof *m->settings, offsetof(ModSetting, id));
    if (twice == DUP_NOMEM) return bad(e, "settings", "out of memory");
    if (twice) return bad(e, "settings", "the id \"%.80s\" twice", twice);
    return 1;
}

static int read_manifest(ModManifest *m, const ModJson *root, unsigned flags, Err *e) {
    if (root->type != MOD_JSON_OBJECT) return bad(e, "", "the file is not a JSON object");
    int ok;
    const char *s;

    /* id, name, version: required */
    if (!(s = str_of(e, root, "id", 1, &ok))) return 0;
    if (!mod_id_valid(s)) return bad(e, "id", "\"%.80s\" is not owner/name (a-z, 0-9, . _ -)", s);
    if (!strncmp(s, "longshot/", 9) && !(flags & MOD_MANIFEST_BUILTIN)) return bad(e, "id", "longshot/ is the engine's own");
    /* (system/: the mods that ship with Longshot, trusted by where they are installed and the build's hash of their files,
       never by this id: one the player installs that names it is refused here, as a longshot/ one is) */
    if (!strncmp(s, "system/", 7) && !(flags & MOD_MANIFEST_SYSTEM))
        return bad(e, "id", "system/ is Longshot's own built-in mods");
    if (!(m->id = dup(s))) return bad(e, "id", "out of memory");
    if (!(s = str_of(e, root, "name", 1, &ok))) return 0;
    if (!text_ok(s, 128)) return bad(e, "name", "empty, longer than 128 bytes, or with a control character");
    if (!(m->name = dup(s))) return bad(e, "name", "out of memory");
    if (!(s = str_of(e, root, "version", 1, &ok))) return 0;
    if (!mod_version_parse(s, &m->version, 0)) return bad(e, "version", "\"%.40s\" is not major.minor.patch", s);

    if ((s = str_of(e, root, "license", 0, &ok))) {
        if (!text_ok(s, 128)) return bad(e, "license", "empty, longer than 128 bytes, or with a control character");
        if (!(m->license = dup(s))) return bad(e, "license", "out of memory");
    } else if (!ok) return 0;

    if ((s = str_of(e, root, "author", 0, &ok))) {
        if (!text_ok(s, 128)) return bad(e, "author", "empty, longer than 128 bytes, or with a control character");
        if (!(m->author = dup(s))) return bad(e, "author", "out of memory");
    } else if (!ok) return 0;

    if ((s = str_of(e, root, "runtime", 0, &ok))) {
        if (strcmp(s, "js")) return bad(e, "runtime", "\"%.40s\" is not a runtime (\"js\")", s);
        if (!(m->runtime = dup(s))) return bad(e, "runtime", "out of memory");
    } else if (!ok) return 0;

    /* (longshot) the content module: run once at the start, before the game's first file (spec 6.2) */
    if ((s = str_of(e, root, "content", 0, &ok))) {
        if (!m->runtime) return bad(e, "content", "a content module without a runtime (it is JavaScript: \"runtime\": \"js\")");
        const size_t n = strlen(s);
        /* (a TypeScript one the game compiles: host/modapi/ts.c) */
        if (!path_ok(s) || !((n > 3 && (!strcmp(s + n - 3, ".js") || !strcmp(s + n - 3, ".ts"))) ||
                             (n > 4 && (!strcmp(s + n - 4, ".mjs") || !strcmp(s + n - 4, ".tsx") || !strcmp(s + n - 4, ".mts")))))
            return bad(e, "content", "\"%.80s\" is not a .js, .mjs, .ts, .tsx or .mts file inside the mod", s);
        if (!(m->content = dup(s))) return bad(e, "content", "out of memory");
    } else if (!ok) return 0;

    if ((s = str_of(e, root, "entry", 0, &ok))) {
        if (!m->runtime) return bad(e, "entry", "an entry without a runtime");
        if (!path_ok(s)) return bad(e, "entry", "\"%.80s\" is not a path inside the mod", s);
        if (!(m->entry = dup(s))) return bad(e, "entry", "out of memory");
    } else if (!ok) return 0;
    else if (m->runtime && !m->content) return bad(e, "entry", "missing (a mod with a runtime needs one, or a content module)");

    const ModJson *v = mod_json_get(root, "sites");
    if (v) {
        if (v->type != MOD_JSON_ARRAY) return bad(e, "sites", "not an array");
        m->nsites = v->count;
    }

    if ((s = str_of(e, root, "api", 0, &ok))) {
        const char *p = s;
        if (!number(&p, &m->api_major) || *p++ != '.' || !number(&p, &m->api_minor) || *p)
            return bad(e, "api", "\"%.40s\" is not major.minor", s);
        m->has_api = 1;
    } else if (!ok) return 0;
    else if (m->runtime || m->nsites) return bad(e, "api", "missing (a mod with a runtime or sites needs one)");

    if ((v = mod_json_get(root, "game"))) {
        if (v->type != MOD_JSON_OBJECT) return bad(e, "game", "not an object");
        const ModJson *b = mod_json_get(v, "builds");
        if (b) {
            if (!strings(e, "game", b, build_ok, "\"*\" or a build id (8 to 64 lower-case hex digits)", &m->builds, &m->nbuilds))
                return 0;
            if (!m->nbuilds) return bad(e, "game", "builds is empty");
            if (m->nbuilds > 1 && has(m->builds, m->nbuilds, "*")) return bad(e, "game", "\"*\" and build ids together");
        }
    }
    if (!m->builds) {
        if (!(m->builds = (char **)calloc(2, sizeof *m->builds)) || !(m->builds[0] = dup("*"))) return bad(e, "game", "out of memory");
        m->nbuilds = 1;
    }

    if ((v = mod_json_get(root, "permissions")) &&
        !strings(e, "permissions", v, permission_known, "a permission", &m->permissions, &m->npermissions))
        return 0;
    if ((v = mod_json_get(root, "optionalPermissions")) &&
        !strings(e, "optionalPermissions", v, permission_known, "a permission", &m->optional_permissions, &m->noptional_permissions))
        return 0;
    if (m->npermissions && m->noptional_permissions) {   /* (each list has no string twice: one twice in both is in both) */
        char **both = (char **)malloc((size_t)(m->npermissions + m->noptional_permissions) * sizeof *both);
        if (!both) return bad(e, "optionalPermissions", "out of memory");
        memcpy(both, m->permissions, (size_t)m->npermissions * sizeof *both);
        memcpy(both + m->npermissions, m->optional_permissions, (size_t)m->noptional_permissions * sizeof *both);
        const char *twice = duplicate(both, m->npermissions + m->noptional_permissions, sizeof *both, 0);
        free(both);
        if (twice == DUP_NOMEM) return bad(e, "optionalPermissions", "out of memory");
        if (twice) return bad(e, "optionalPermissions", "\"%.80s\" is in permissions too", twice);
    }

    if ((v = mod_json_get(root, "dependencies"))) {
        if (v->type != MOD_JSON_ARRAY) return bad(e, "dependencies", "not an array");
        if (!(m->deps = (ModDep *)calloc((size_t)v->count + 1, sizeof *m->deps))) return bad(e, "dependencies", "out of memory");
        for (const ModJson *d = v->child; d; d = d->next) {
            if (d->type != MOD_JSON_STRING) return bad(e, "dependencies", "an entry that is not a string");
            char why[200];
            ModDep *dep = &m->deps[m->ndeps++];
            if (!mod_dep_parse(d->str, dep, why, sizeof why)) return bad(e, "dependencies", "%s", why);
            if (!strcmp(dep->id, m->id)) return bad(e, "dependencies", "the mod names itself");
        }
        const char *twice = duplicate(m->deps, m->ndeps, sizeof *m->deps, offsetof(ModDep, id));
        if (twice == DUP_NOMEM) return bad(e, "dependencies", "out of memory");
        if (twice) return bad(e, "dependencies", "\"%.80s\" twice", twice);
    }

    if ((v = mod_json_get(root, "requires")) &&
        !strings(e, "requires", v, feature_ok, "an API feature's name", &m->requires, &m->nrequires))
        return 0;
    if ((v = mod_json_get(root, "claims")) && !strings(e, "claims", v, claim_ok, "a claim's name", &m->claims, &m->nclaims))
        return 0;

    if ((v = mod_json_get(root, "exports"))) {
        if (!strings(e, "exports", v, export_ok, "an export's name (a JavaScript name, not \"default\")", &m->exports,
                     &m->nexports))
            return 0;
        if (m->nexports > MOD_EXPORTS_MAX) return bad(e, "exports", "more than %d names", MOD_EXPORTS_MAX);
        if (m->nexports && !m->runtime) return bad(e, "exports", "exports without a runtime (only a script exports)");
    }

    /* net: the origins it may reach. Each is a permission too, net:<origin> (net:* for "*"): required, unless the manifest
       lists it in optionalPermissions; added to permissions here, so the grant, the Mods tab and the resolver see one list.
       A net: permission listed without a "net" entry declares its origin as well (manifests written before "net") */
    if ((v = mod_json_get(root, "net"))) {
        if (!strings(e, "net", v, net_decl_ok, "\"*\" or an origin, \"wss://host[:port]\" or \"https://host[:port]\"",
                     &m->net, &m->nnet))
            return 0;
        if (m->nnet > MOD_NET_MAX) return bad(e, "net", "more than %d origins", MOD_NET_MAX);
        if (m->nnet && !m->runtime) return bad(e, "net", "net without a runtime (only a script talks to a server)");
        for (int i = 0; i < m->nnet; i++) {
            char perm[300];
            snprintf(perm, sizeof perm, "net:%s", m->net[i]);
            if (has(m->permissions, m->npermissions, perm) || has(m->optional_permissions, m->noptional_permissions, perm))
                continue;
            char **grown = (char **)realloc(m->permissions, (size_t)(m->npermissions + 2) * sizeof *grown);
            if (!grown) return bad(e, "net", "out of memory");
            m->permissions = grown;
            m->permissions[m->npermissions + 1] = NULL;
            if (!(m->permissions[m->npermissions] = dup(perm))) return bad(e, "net", "out of memory");
            m->npermissions++;
        }
    }

    /* (longshot) ipc: the local endpoints it may connect to (longshot/ipc, docs/modding/ipc.md), patterns of
       host/ipc_endpoint.h. System mods only for now, with the permission "ipc" (and "ipc" needs them) */
    if ((v = mod_json_get(root, "ipc"))) {
        if (!(flags & MOD_MANIFEST_SYSTEM)) return bad(e, "ipc", "local IPC is for Longshot's own built-in mods, for now");
        if (!strings(e, "ipc", v, ipc_decl_ok, "an endpoint pattern, \"unix:<path>\" or \"pipe:<name>\"", &m->ipc,
                     &m->nipc))
            return 0;
        if (!m->nipc || m->nipc > MOD_IPC_MAX) return bad(e, "ipc", "1 to %d endpoint patterns", MOD_IPC_MAX);
        if (!m->runtime) return bad(e, "ipc", "ipc without a runtime (only a script talks to another program)");
        if (!has(m->permissions, m->npermissions, "ipc")) return bad(e, "ipc", "\"ipc\" needs the permission \"ipc\"");
    }
    if ((has(m->permissions, m->npermissions, "ipc") || has(m->optional_permissions, m->noptional_permissions, "ipc")) &&
        !m->nipc)
        return bad(e, "permissions", "the permission \"ipc\" needs the endpoints in \"ipc\"");

    if (m->content && !has(m->permissions, m->npermissions, "content.add"))   /* (what it adds is asked for when it is enabled) */
        return bad(e, "content", "a content module needs \"content.add\" in \"permissions\"");
    /* every origin together (net, net: permissions and optional ones) fits the network's grant of one mod */
    int origins = 0;
    for (int i = 0; i < m->npermissions; i++) origins += !strncmp(m->permissions[i], "net:", 4);
    for (int i = 0; i < m->noptional_permissions; i++) origins += !strncmp(m->optional_permissions[i], "net:", 4);
    if (origins > MOD_NET_MAX) return bad(e, "net", "more than %d origins with the net: permissions", MOD_NET_MAX);

    /* game data stays on the PC (spec 12.5): raw game data and a way off the PC are never held together */
    {
        static const char *const raw[] = {"romfs.read", "memory.read"};
        const char *held_raw = NULL, *held_out = NULL;
        for (int list = 0; list < 2; list++) {
            char **l = list ? m->optional_permissions : m->permissions;
            const int n = list ? m->noptional_permissions : m->npermissions;
            for (int i = 0; i < n; i++) {
                for (int k = 0; k < 2; k++)
                    if (!strcmp(l[i], raw[k])) held_raw = l[i];
                /* (ipc: another program on this PC, such as Discord, can send what it is given on; discord.status: what it
                   sets shows on the player's Discord profile) */
                if (!strncmp(l[i], "net:", 4) || !strcmp(l[i], "net.lan") || !strcmp(l[i], "session") ||
                    !strcmp(l[i], "ipc") || !strcmp(l[i], "discord.status"))
                    held_out = l[i];
            }
        }
        if (held_raw && held_out)
            return bad(e, "permissions", "%s cannot be held together with %s (game data stays on the PC, spec 12.5)",
                       held_raw, held_out);
    }

    m->multiplayer = MOD_MP_LOCAL;
    if ((s = str_of(e, root, "multiplayer", 0, &ok))) {
        if (!strcmp(s, "local")) m->multiplayer = MOD_MP_LOCAL;
        else if (!strcmp(s, "all")) m->multiplayer = MOD_MP_ALL;
        else if (!strcmp(s, "host")) m->multiplayer = MOD_MP_HOST;
        else return bad(e, "multiplayer", "\"%.40s\" is not \"local\", \"all\" or \"host\"", s);
    } else if (!ok) return 0;
    if (m->multiplayer == MOD_MP_LOCAL) {
        /* (content.add: its world is not another's; actors.spawn: what it makes is in everyone's world) */
        static const char *const shared[] = {"state.write", "items.grant", "content.add", "actors.spawn"};
        for (int i = 0; i < 4; i++)
            if (has(m->permissions, m->npermissions, shared[i]) || has(m->optional_permissions, m->noptional_permissions, shared[i]))
                return bad(e, "multiplayer", "a mod with %s cannot be \"local\" (say \"all\" or \"host\")", shared[i]);
    }

    m->saves = MOD_SAVES_SHARED;
    if ((s = str_of(e, root, "saves", 0, &ok))) {
        if (!strcmp(s, "shared")) m->saves = MOD_SAVES_SHARED;
        else if (!strcmp(s, "separate")) m->saves = MOD_SAVES_SEPARATE;
        else return bad(e, "saves", "\"%.40s\" is not \"shared\" or \"separate\"", s);
    } else if (!ok) return 0;

    if ((v = mod_json_get(root, "settings")) && !read_settings(m, v, flags, e)) return 0;
    if ((v = mod_json_get(root, "saveFlags")) && !read_save_flags(m, v, e)) return 0;

    if ((s = str_of(e, root, "defaultLanguage", 0, &ok))) {
        if (strlen(s) != 4 || s[0] < 'A' || s[0] > 'Z' || s[1] < 'A' || s[1] > 'Z' || s[2] < 'a' || s[2] > 'z' || s[3] < 'a' || s[3] > 'z')
            return bad(e, "defaultLanguage", "\"%.40s\" is not a language code like \"USen\"", s);
        if (!(m->default_language = dup(s))) return bad(e, "defaultLanguage", "out of memory");
    } else if (!ok) return 0;

    if ((v = mod_json_get(root, "replaces"))) {
        if (v->type == MOD_JSON_STRING) {
            if (!(m->replaces = (char **)calloc(2, sizeof *m->replaces)) || !(m->replaces[0] = dup(v->str)))
                return bad(e, "replaces", "out of memory");
            m->nreplaces = 1;
            if (!mod_id_valid(v->str)) return bad(e, "replaces", "\"%.80s\" is not a mod's id", v->str);
        } else if (!strings(e, "replaces", v, mod_id_valid, "a mod's id", &m->replaces, &m->nreplaces)) return 0;
        if (has(m->replaces, m->nreplaces, m->id)) return bad(e, "replaces", "the mod names itself");
    }
    return 1;
}

int mod_manifest_parse(ModManifest *m, const char *text, size_t len, unsigned flags, char *why, size_t cap, const char **field) {
    static const char *none;
    memset(m, 0, sizeof *m);
    if (!field) field = &none;
    *field = "";
    ModJson *root = mod_json_parse(text, len, why, cap);
    if (!root) return 0;
    Err e = {why, cap, field};
    const int ok = read_manifest(m, root, flags, &e);
    mod_json_free(root);
    return ok;
}

static void free_list(char **l, int n) {
    if (!l) return;
    for (int i = 0; i < n; i++) free(l[i]);
    free(l);
}

void mod_manifest_free(ModManifest *m) {
    free(m->id), free(m->name), free(m->license), free(m->runtime), free(m->entry), free(m->default_language), free(m->content);
    free_list(m->builds, m->nbuilds);
    free_list(m->permissions, m->npermissions);
    free_list(m->optional_permissions, m->noptional_permissions);
    if (m->deps)
        for (int i = 0; i < m->ndeps; i++) free(m->deps[i].id);
    free(m->deps);
    free_list(m->requires, m->nrequires);
    free_list(m->claims, m->nclaims);
    free_list(m->replaces, m->nreplaces);
    free(m->author);
    if (m->settings)
        for (int i = 0; i < m->nsettings; i++) setting_free(&m->settings[i]);
    free(m->settings);
    if (m->save_flags)
        for (int i = 0; i < m->nsave_flags; i++) free(m->save_flags[i].id);
    free(m->save_flags);
    free_list(m->exports, m->nexports);
    free_list(m->net, m->nnet);
    free_list(m->ipc, m->nipc);
    memset(m, 0, sizeof *m);
}
