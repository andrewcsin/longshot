/* mod.json read and checked: the rules are in docs/modding/manifest.md, the types in host/mod_manifest.h. */
#include "mod_manifest.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mod_json.h"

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
    "gfx.world", "gfx.textures", "audio", "storage", "content.patch", "session",
    "state.write", "actors.write", "items.grant", "input.write", "camera.control", "gfx.shader",
    "romfs.read", "save.flags", "net:*", "net.lan", "romfs.provide",
    "memory.read", "memory.write", "hooks.unsafe", "exefs"};

/* net:<scheme>://<host>[:<port>] with scheme http, https, ws or wss, a lower-case host name, and nothing after it */
static int net_origin(const char *s) {
    static const char *const schemes[] = {"http://", "https://", "ws://", "wss://"};
    const char *p = NULL;
    for (int i = 0; i < 4 && !p; i++)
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

static int read_manifest(ModManifest *m, const ModJson *root, unsigned flags, Err *e) {
    if (root->type != MOD_JSON_OBJECT) return bad(e, "", "the file is not a JSON object");
    int ok;
    const char *s;

    /* id, name, version: required */
    if (!(s = str_of(e, root, "id", 1, &ok))) return 0;
    if (!mod_id_valid(s)) return bad(e, "id", "\"%.80s\" is not owner/name (a-z, 0-9, . _ -)", s);
    if (!strncmp(s, "longshot/", 9) && !(flags & MOD_MANIFEST_BUILTIN)) return bad(e, "id", "longshot/ is the engine's own");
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

    if ((s = str_of(e, root, "runtime", 0, &ok))) {
        if (strcmp(s, "js")) return bad(e, "runtime", "\"%.40s\" is not a runtime (\"js\")", s);
        if (!(m->runtime = dup(s))) return bad(e, "runtime", "out of memory");
    } else if (!ok) return 0;

    if ((s = str_of(e, root, "entry", 0, &ok))) {
        if (!m->runtime) return bad(e, "entry", "an entry without a runtime");
        if (!path_ok(s)) return bad(e, "entry", "\"%.80s\" is not a path inside the mod", s);
        if (!(m->entry = dup(s))) return bad(e, "entry", "out of memory");
    } else if (!ok) return 0;
    else if (m->runtime) return bad(e, "entry", "missing (a mod with a runtime needs one)");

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

    m->multiplayer = MOD_MP_LOCAL;
    if ((s = str_of(e, root, "multiplayer", 0, &ok))) {
        if (!strcmp(s, "local")) m->multiplayer = MOD_MP_LOCAL;
        else if (!strcmp(s, "all")) m->multiplayer = MOD_MP_ALL;
        else if (!strcmp(s, "host")) m->multiplayer = MOD_MP_HOST;
        else return bad(e, "multiplayer", "\"%.40s\" is not \"local\", \"all\" or \"host\"", s);
    } else if (!ok) return 0;
    if (m->multiplayer == MOD_MP_LOCAL) {
        static const char *const shared[] = {"state.write", "items.grant"};
        for (int i = 0; i < 2; i++)
            if (has(m->permissions, m->npermissions, shared[i]) || has(m->optional_permissions, m->noptional_permissions, shared[i]))
                return bad(e, "multiplayer", "a mod with %s cannot be \"local\" (say \"all\" or \"host\")", shared[i]);
    }

    m->saves = MOD_SAVES_SHARED;
    if ((s = str_of(e, root, "saves", 0, &ok))) {
        if (!strcmp(s, "shared")) m->saves = MOD_SAVES_SHARED;
        else if (!strcmp(s, "separate")) m->saves = MOD_SAVES_SEPARATE;
        else return bad(e, "saves", "\"%.40s\" is not \"shared\" or \"separate\"", s);
    } else if (!ok) return 0;

    if ((v = mod_json_get(root, "settings"))) {
        if (v->type != MOD_JSON_ARRAY) return bad(e, "settings", "not an array");
        for (const ModJson *x = v->child; x; x = x->next)
            if (x->type != MOD_JSON_OBJECT) return bad(e, "settings", "an entry that is not an object");
        m->nsettings = v->count;
    }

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
    free(m->id), free(m->name), free(m->license), free(m->runtime), free(m->entry), free(m->default_language);
    free_list(m->builds, m->nbuilds);
    free_list(m->permissions, m->npermissions);
    free_list(m->optional_permissions, m->noptional_permissions);
    if (m->deps)
        for (int i = 0; i < m->ndeps; i++) free(m->deps[i].id);
    free(m->deps);
    free_list(m->requires, m->nrequires);
    free_list(m->claims, m->nclaims);
    free_list(m->replaces, m->nreplaces);
    memset(m, 0, sizeof *m);
}
