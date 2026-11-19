/* (longshot) Typed patches on parameter keys: mod_patch.h has the format and the rules. Longshot's own. A patch file is a
   mod's text, so it is read strictly and with limits: one JSON object of UTF-8 text, MOD_PATCH_DEPTH arrays and objects
   inside each other, MOD_PATCH_OPS ops, MOD_PATCH_PARTS parts a path. Numbers are read in the C locale (strtod), which
   Longshot never changes. */
#include "mod_patch.h"
#include <float.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- JSON */
enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ };
struct ModJson {
    int kind;
    int b;                  /* a bool's value */
    double num;             /* a number's value */
    int is_int, neg;        /* written without a fraction or exponent; and with a '-' */
    uint64_t mag;           /* an integer's magnitude, when it fits (mag_ok) */
    int mag_ok;
    char *s;                /* a string (NUL-terminated: no NUL inside, the reader refuses \u0000) */
    size_t len;
    int n, cap;
    ModJson **items;
    char **keys;            /* an object's keys */
};

typedef struct {
    const char *p;
    size_t n, at;
    int depth;
    char *why;
    size_t why_cap;
    int op;                 /* (reading the ops: the op's number says where, not a line) */
} Scan;

static int fail(Scan *s, const char *fmt, ...) {
    if (s->why && s->why_cap && !s->why[0]) {
        int line = 1;
        for (size_t i = 0; i < s->at && i < s->n; i++) line += s->p[i] == '\n';
        const int k = s->op ? snprintf(s->why, s->why_cap, "op %d: ", s->op) : snprintf(s->why, s->why_cap, "line %d: ", line);
        va_list ap;
        va_start(ap, fmt);
        if (k >= 0 && (size_t)k < s->why_cap) vsnprintf(s->why + k, s->why_cap - (size_t)k, fmt, ap);
        va_end(ap);
    }
    return 0;
}

static void json_free(ModJson *j) {
    if (!j) return;
    for (int i = 0; i < j->n; i++) {
        json_free(j->items[i]);
        if (j->keys) free(j->keys[i]);
    }
    free(j->items), free(j->keys), free(j->s);
    free(j);
}

static void space(Scan *s) {
    while (s->at < s->n && (s->p[s->at] == ' ' || s->p[s->at] == '\t' || s->p[s->at] == '\n' || s->p[s->at] == '\r')) s->at++;
}

/* the length of a UTF-8 sequence at p (RFC 3629: no overlong forms, no surrogates, at most U+10FFFF), 0 when it is not one */
static int utf8_len(const unsigned char *p, size_t left) {
    if (p[0] < 0x80) return 1;
    int len;
    unsigned cp;
    if ((p[0] & 0xE0) == 0xC0) len = 2, cp = p[0] & 0x1F;
    else if ((p[0] & 0xF0) == 0xE0) len = 3, cp = p[0] & 0x0F;
    else if ((p[0] & 0xF8) == 0xF0) len = 4, cp = p[0] & 0x07;
    else return 0;
    if ((size_t)len > left) return 0;
    for (int i = 1; i < len; i++) {
        if ((p[i] & 0xC0) != 0x80) return 0;
        cp = cp << 6 | (p[i] & 0x3F);
    }
    if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) || cp > 0x10FFFF ||
        (cp >= 0xD800 && cp <= 0xDFFF))
        return 0;
    return len;
}

static int hex4(Scan *s, unsigned *v) {
    if (s->at + 4 > s->n) return fail(s, "a \\u escape is cut short");
    *v = 0;
    for (int i = 0; i < 4; i++) {
        const char c = s->p[s->at++];
        *v = *v << 4 | (unsigned)(c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 99);
        if (*v >> 16) return fail(s, "a \\u escape that is not four hex digits");
    }
    return 1;
}

static int put_utf8(char *out, size_t *k, unsigned cp) {
    if (cp < 0x80) out[(*k)++] = (char)cp;
    else if (cp < 0x800) out[(*k)++] = (char)(0xC0 | cp >> 6), out[(*k)++] = (char)(0x80 | (cp & 0x3F));
    else if (cp < 0x10000)
        out[(*k)++] = (char)(0xE0 | cp >> 12), out[(*k)++] = (char)(0x80 | (cp >> 6 & 0x3F)), out[(*k)++] = (char)(0x80 | (cp & 0x3F));
    else
        out[(*k)++] = (char)(0xF0 | cp >> 18), out[(*k)++] = (char)(0x80 | (cp >> 12 & 0x3F)),
        out[(*k)++] = (char)(0x80 | (cp >> 6 & 0x3F)), out[(*k)++] = (char)(0x80 | (cp & 0x3F));
    return 1;
}

/* at a '"': the string, unescaped (malloc'd, *len its length), past it */
static char *string(Scan *s, size_t *len) {
    s->at++;
    size_t raw = 0;   /* (its text up to the closing quote: the string is never longer, so it is sized to that alone) */
    while (s->at + raw < s->n && s->p[s->at + raw] != '"') raw += s->p[s->at + raw] == '\\' ? 2 : 1;
    if (s->at + raw > s->n) raw = s->n - s->at;
    char *out = (char *)malloc(raw + 1);
    size_t k = 0;
    if (!out) return fail(s, "out of memory"), NULL;
    while (s->at < s->n) {
        const unsigned char c = (unsigned char)s->p[s->at];
        if (c == '"') {
            s->at++;
            out[k] = 0;
            *len = k;
            return out;
        }
        if (c < 0x20) break;
        if (c == '\\') {
            if (++s->at >= s->n) break;
            const char e = s->p[s->at++];
            unsigned cp;
            switch (e) {
            case '"': out[k++] = '"'; break;
            case '\\': out[k++] = '\\'; break;
            case '/': out[k++] = '/'; break;
            case 'b': out[k++] = '\b'; break;
            case 'f': out[k++] = '\f'; break;
            case 'n': out[k++] = '\n'; break;
            case 'r': out[k++] = '\r'; break;
            case 't': out[k++] = '\t'; break;
            case 'u':
                if (!hex4(s, &cp)) goto bad;
                if (cp >= 0xD800 && cp <= 0xDBFF) {   /* (a surrogate pair: the low half must follow) */
                    unsigned lo;
                    if (s->at + 2 > s->n || s->p[s->at] != '\\' || s->p[s->at + 1] != 'u') {
                        fail(s, "half a surrogate pair");
                        goto bad;
                    }
                    s->at += 2;
                    if (!hex4(s, &lo)) goto bad;
                    if (lo < 0xDC00 || lo > 0xDFFF) {
                        fail(s, "half a surrogate pair");
                        goto bad;
                    }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else if ((cp >= 0xDC00 && cp <= 0xDFFF) || !cp) {
                    fail(s, cp ? "half a surrogate pair" : "a NUL in a string");
                    goto bad;
                }
                put_utf8(out, &k, cp);
                break;
            default:
                fail(s, "an escape JSON does not have");
                goto bad;
            }
            continue;
        }
        const int u = utf8_len((const unsigned char *)s->p + s->at, s->n - s->at);
        if (!u) {
            fail(s, "a string that is not UTF-8 text");
            goto bad;
        }
        memcpy(out + k, s->p + s->at, (size_t)u);
        k += (size_t)u, s->at += (size_t)u;
    }
    fail(s, "a string without its end");
bad:
    free(out);
    return NULL;
}

static int number(Scan *s, ModJson *j) {
    const size_t start = s->at;
    if (s->at < s->n && s->p[s->at] == '-') j->neg = 1, s->at++;
    if (s->at >= s->n || s->p[s->at] < '0' || s->p[s->at] > '9') return fail(s, "a number without digits");
    if (s->p[s->at] == '0' && s->at + 1 < s->n && s->p[s->at + 1] >= '0' && s->p[s->at + 1] <= '9')
        return fail(s, "a number with a leading 0");
    j->is_int = 1, j->mag_ok = 1;
    while (s->at < s->n && s->p[s->at] >= '0' && s->p[s->at] <= '9') {
        const unsigned d = (unsigned)(s->p[s->at++] - '0');
        if (j->mag > (UINT64_MAX - d) / 10) j->mag_ok = 0;
        else j->mag = j->mag * 10 + d;
    }
    if (s->at < s->n && s->p[s->at] == '.') {
        j->is_int = 0, s->at++;
        if (s->at >= s->n || s->p[s->at] < '0' || s->p[s->at] > '9') return fail(s, "a number with no digit after its '.'");
        while (s->at < s->n && s->p[s->at] >= '0' && s->p[s->at] <= '9') s->at++;
    }
    if (s->at < s->n && (s->p[s->at] == 'e' || s->p[s->at] == 'E')) {
        j->is_int = 0, s->at++;
        if (s->at < s->n && (s->p[s->at] == '+' || s->p[s->at] == '-')) s->at++;
        if (s->at >= s->n || s->p[s->at] < '0' || s->p[s->at] > '9') return fail(s, "a number with no digit in its exponent");
        while (s->at < s->n && s->p[s->at] >= '0' && s->p[s->at] <= '9') s->at++;
    }
    char text[512];
    const size_t len = s->at - start;
    if (len >= sizeof text) return fail(s, "a number too long");
    memcpy(text, s->p + start, len);
    text[len] = 0;
    j->num = strtod(text, NULL);
    if (!(j->num - j->num == 0)) return fail(s, "a number too large");   /* (not finite: inf - inf is NaN; no libm needed) */
    return 1;
}

static ModJson *value(Scan *s);

static int add_item(Scan *s, ModJson *c, char *key, ModJson *item) {
    if (c->n == c->cap) {
        const int cap = c->cap ? c->cap * 2 : 4;
        ModJson **items = (ModJson **)realloc(c->items, sizeof *items * (size_t)cap);
        if (!items) return fail(s, "out of memory");
        c->items = items;
        if (c->kind == J_OBJ) {
            char **keys = (char **)realloc(c->keys, sizeof *keys * (size_t)cap);
            if (!keys) return fail(s, "out of memory");
            c->keys = keys;
        }
        c->cap = cap;
    }
    if (c->keys) c->keys[c->n] = key;
    c->items[c->n++] = item;
    return 1;
}

static ModJson *container(Scan *s, int kind) {
    if (++s->depth > MOD_PATCH_DEPTH) return fail(s, "arrays and objects too deep inside each other"), NULL;
    ModJson *c = (ModJson *)calloc(1, sizeof *c);
    if (!c) return fail(s, "out of memory"), NULL;
    c->kind = kind;
    const char close = kind == J_ARR ? ']' : '}';
    s->at++;
    space(s);
    if (s->at < s->n && s->p[s->at] == close) {
        s->at++, s->depth--;
        return c;
    }
    for (;;) {
        char *key = NULL;
        size_t klen = 0;
        space(s);
        if (kind == J_OBJ) {
            if (s->at >= s->n || s->p[s->at] != '"') {
                fail(s, "an object's key is not a string");
                goto bad;
            }
            if (!(key = string(s, &klen))) goto bad;
            for (int i = 0; i < c->n; i++)
                if (!strcmp(c->keys[i], key)) {
                    fail(s, "the key \"%.60s\" twice in one object", key);
                    free(key);
                    goto bad;
                }
            space(s);
            if (s->at >= s->n || s->p[s->at] != ':') {
                fail(s, "no ':' after an object's key");
                free(key);
                goto bad;
            }
            s->at++;
        }
        ModJson *item = value(s);
        if (!item || !add_item(s, c, key, item)) {
            json_free(item);
            free(key);
            goto bad;
        }
        space(s);
        if (s->at < s->n && s->p[s->at] == ',') {
            s->at++;
            continue;
        }
        if (s->at < s->n && s->p[s->at] == close) {
            s->at++, s->depth--;
            return c;
        }
        fail(s, kind == J_ARR ? "no ',' or ']' after an array's element" : "no ',' or '}' after an object's value");
        goto bad;
    }
bad:
    json_free(c);
    return NULL;
}

static ModJson *value(Scan *s) {
    space(s);
    if (s->at >= s->n) return fail(s, "the text ends where a value should be"), NULL;
    const char c = s->p[s->at];
    if (c == '{') return container(s, J_OBJ);
    if (c == '[') return container(s, J_ARR);
    ModJson *j = (ModJson *)calloc(1, sizeof *j);
    if (!j) return fail(s, "out of memory"), NULL;
    if (c == '"') {
        j->kind = J_STR;
        if ((j->s = string(s, &j->len)) != NULL) return j;
    } else if (c == '-' || (c >= '0' && c <= '9')) {
        j->kind = J_NUM;
        if (number(s, j)) return j;
    } else if (s->n - s->at >= 4 && !memcmp(s->p + s->at, "true", 4)) {
        j->kind = J_BOOL, j->b = 1, s->at += 4;
        return j;
    } else if (s->n - s->at >= 5 && !memcmp(s->p + s->at, "false", 5)) {
        j->kind = J_BOOL, s->at += 5;
        return j;
    } else if (s->n - s->at >= 4 && !memcmp(s->p + s->at, "null", 4)) {
        j->kind = J_NULL, s->at += 4;
        return j;
    } else {
        fail(s, "not a JSON value");
    }
    json_free(j);
    return NULL;
}

static int json_equal(const ModJson *a, const ModJson *b) {
    if (!a || !b) return a == b;
    if (a->kind != b->kind || a->n != b->n) return 0;
    switch (a->kind) {
    case J_BOOL: return a->b == b->b;
    case J_NUM: return a->is_int == b->is_int && a->num == b->num && a->mag == b->mag && a->neg == b->neg;
    case J_STR: return a->len == b->len && !memcmp(a->s, b->s, a->len);
    case J_ARR: case J_OBJ:
        for (int i = 0; i < a->n; i++)
            if ((a->keys && strcmp(a->keys[i], b->keys[i])) || !json_equal(a->items[i], b->items[i])) return 0;
        return 1;
    default: return 1;
    }
}

/* ---- patch files */
static const ModJson *member(const ModJson *obj, const char *key) {
    for (int i = 0; i < obj->n; i++)
        if (!strcmp(obj->keys[i], key)) return obj->items[i];
    return NULL;
}
static int allowed(const char *key, const char *const *known) {
    if (key[0] == '$' || !strcmp(key, "description")) return 1;
    for (; *known; known++)
        if (!strcmp(key, *known)) return 1;
    return 0;
}

static const struct { const char *name; int type; } types[] = {
    {"bool", BYML_BOOL}, {"int", BYML_INT}, {"uint", BYML_UINT}, {"float", BYML_FLOAT}, {"int64", BYML_INT64},
    {"uint64", BYML_UINT64}, {"double", BYML_DOUBLE}, {"string", BYML_STRING}, {"null", BYML_NULL},
};

/* path's parts, unescaped as a JSON pointer's: 1, or 0 with why */
static int split_path(Scan *s, const char *path, ModPatchOp *op) {
    const char *p = path[0] == '/' ? path + 1 : path;
    if (!*p) return fail(s, "an op's path is empty (the document's root cannot be set, added or removed)");
    op->parts = (char **)calloc(MOD_PATCH_PARTS, sizeof *op->parts);
    if (!op->parts) return fail(s, "out of memory");
    while (*p) {
        const char *end = strchr(p, '/');
        const size_t len = end ? (size_t)(end - p) : strlen(p);
        if (!len) return fail(s, "the path \"%.80s\" has an empty part", path);
        if (op->nparts == MOD_PATCH_PARTS) return fail(s, "the path \"%.80s\" has more than %d parts", path, MOD_PATCH_PARTS);
        char *part = (char *)malloc(len + 1);
        if (!part) return fail(s, "out of memory");
        size_t k = 0;
        for (size_t i = 0; i < len; i++) {
            if (p[i] != '~') {
                part[k++] = p[i];
                continue;
            }
            if (i + 1 < len && (p[i + 1] == '0' || p[i + 1] == '1')) {
                part[k++] = p[i + 1] == '0' ? '~' : '/';
                i++;
                continue;
            }
            free(part);
            return fail(s, "the path \"%.80s\" has a '~' that is not ~0 or ~1", path);
        }
        part[k] = 0;
        op->parts[op->nparts++] = part;
        p += len;
        if (*p == '/') p++;
        if (*p == 0 && end) return fail(s, "the path \"%.80s\" ends with '/'", path);
    }
    return 1;
}

static int read_op(Scan *s, const ModJson *o, ModPatchOp *op) {
    static const char *const known[] = {"op", "path", "value", "type", NULL};
    if (o->kind != J_OBJ) return fail(s, "an op is not an object");
    for (int i = 0; i < o->n; i++)
        if (!allowed(o->keys[i], known)) return fail(s, "an op has the key \"%.60s\", which is not one of op, path, value, type", o->keys[i]);
    const ModJson *name = member(o, "op"), *path = member(o, "path"), *val = member(o, "value"), *type = member(o, "type");
    if (!name || name->kind != J_STR) return fail(s, "an op without \"op\" (set, add or remove)");
    op->op = !strcmp(name->s, "set") ? MOD_PATCH_SET : !strcmp(name->s, "add") ? MOD_PATCH_ADD : !strcmp(name->s, "remove") ? MOD_PATCH_REMOVE : 0;
    if (!op->op) return fail(s, "the op \"%.40s\" is not set, add or remove", name->s);
    if (!path || path->kind != J_STR) return fail(s, "an op without \"path\" (a string)");
    if (!(op->path = (char *)malloc(path->len + 1))) return fail(s, "out of memory");
    memcpy(op->path, path->s, path->len + 1);
    if (!split_path(s, path->s, op)) return 0;
    if (op->op == MOD_PATCH_REMOVE ? val != NULL : val == NULL)
        return fail(s, op->op == MOD_PATCH_REMOVE ? "a remove op with a value" : "a %s op without a value", name->s);
    op->value = (ModJson *)val;
    if (type) {
        if (type->kind != J_STR) return fail(s, "an op's type is not a string");
        for (size_t i = 0; i < sizeof types / sizeof *types && !op->type; i++)
            if (!strcmp(types[i].name, type->s)) op->type = types[i].type;
        if (!op->type) return fail(s, "the type \"%.40s\" is not one of bool, int, uint, float, int64, uint64, double, string, null", type->s);
        if (op->op == MOD_PATCH_REMOVE) return fail(s, "a remove op with a type");
    }
    return 1;
}

/* a target stays inside the RomFS, by host/nn_fs.c guest_path_ok's rule: parts between '/', none empty, "." or "..", no
   '\\', ':' or control character; no leading '/' */
static int target_ok(const char *t) {
    if (!*t || *t == '/') return 0;
    for (const char *p = t; *p;) {
        const size_t n = strcspn(p, "/");
        if (!n || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) return 0;
        for (size_t i = 0; i < n; i++)
            if ((unsigned char)p[i] < 0x20 || p[i] == 0x7f || p[i] == '\\' || p[i] == ':') return 0;
        p += n;
        if (*p == '/' && !*++p) return 0;   /* (a trailing '/') */
    }
    return 1;
}

int mod_patch_parse(const char *text, size_t n, ModPatch *p, char *why, size_t cap) {
    memset(p, 0, sizeof *p);
    Scan s = {text, n, 0, 0, why, cap, 0};
    if (why && cap) why[0] = 0;
    if (n >= MOD_PATCH_MAX) return fail(&s, "the file is over %d bytes", MOD_PATCH_MAX);
    if (n >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3)) s.at = 3;   /* (a byte order mark) */
    ModJson *root = value(&s);
    if (!root) return 0;
    p->json = root;
    space(&s);
    if (s.at != n) {
        fail(&s, "more after the object");
        goto bad;
    }
    static const char *const known[] = {"target", "ops", NULL};
    if (root->kind != J_OBJ) {
        fail(&s, "the file is not one JSON object");
        goto bad;
    }
    for (int i = 0; i < root->n; i++)
        if (!allowed(root->keys[i], known)) {
            fail(&s, "the key \"%.60s\" is not target or ops", root->keys[i]);
            goto bad;
        }
    const ModJson *target = member(root, "target"), *ops = member(root, "ops");
    if (!target || target->kind != J_STR || !target->len) {
        fail(&s, "no \"target\" (the file's path, a string)");
        goto bad;
    }
    if (!target_ok(target->s)) {
        fail(&s, "the target \"%.80s\" is not a path inside the RomFS (no leading '/', '\\', ':', empty, \".\" or \"..\" part)", target->s);
        goto bad;
    }
    if (!ops || ops->kind != J_ARR || !ops->n) {
        fail(&s, "no \"ops\" (an array of one op or more)");
        goto bad;
    }
    if (ops->n > MOD_PATCH_OPS) {
        fail(&s, "more than %d ops", MOD_PATCH_OPS);
        goto bad;
    }
    if (!(p->target = (char *)malloc(target->len + 1)) || !(p->ops = (ModPatchOp *)calloc((size_t)ops->n, sizeof *p->ops))) {
        fail(&s, "out of memory");
        goto bad;
    }
    memcpy(p->target, target->s, target->len + 1);
    for (int i = 0; i < ops->n; i++) {
        p->nops++;
        s.op = i + 1;   /* (the values are all read by now: an op's error says which op) */
        if (!read_op(&s, ops->items[i], &p->ops[i])) goto bad;
    }
    return 1;
bad:
    mod_patch_free(p);
    return 0;
}

void mod_patch_free(ModPatch *p) {
    for (int i = 0; i < p->nops; i++) {
        for (int k = 0; p->ops[i].parts && k < p->ops[i].nparts; k++) free(p->ops[i].parts[k]);
        free(p->ops[i].parts), free(p->ops[i].path);
    }
    free(p->ops), free(p->target);
    json_free(p->json);
    memset(p, 0, sizeof *p);
}

const char *mod_patch_short(const char *target, char *out, size_t cap) {
    const char *leaf = strrchr(target, '/') ? strrchr(target, '/') + 1 : target;
    const size_t n = strcspn(leaf, ".");
    snprintf(out, cap, "%.*s", (int)(n ? n : strlen(leaf)), leaf);
    return out;
}

static int path_over(const char *a, const char *b) {   /* a is b, or b's parent */
    while (*a == '/') a++;
    while (*b == '/') b++;
    const size_t n = strlen(a);
    return !strncmp(a, b, n) && (b[n] == 0 || b[n] == '/');
}
int mod_patch_touches(const ModPatch *p, const char *path) {
    for (int i = p->nops - 1; i >= 0; i--)
        if (path_over(p->ops[i].path, path) || path_over(path, p->ops[i].path)) return i;
    return -1;
}

/* ---- conflicts */
static int prefix_of(const ModPatchOp *a, const ModPatchOp *b) {   /* a's path is b's or one of its parents */
    if (a->nparts > b->nparts) return 0;
    for (int i = 0; i < a->nparts; i++)
        if (strcmp(a->parts[i], b->parts[i])) return 0;
    return 1;
}
static int same_effect(const ModPatchOp *a, const ModPatchOp *b) {
    if (a->nparts != b->nparts || !prefix_of(a, b) || a->op != b->op) return 0;
    if (a->op == MOD_PATCH_REMOVE) return 1;
    if (a->op == MOD_PATCH_ADD && !strcmp(a->parts[a->nparts - 1], "-")) return 1;   /* (two appends: both apply) */
    return a->type == b->type && json_equal(a->value, b->value);
}

typedef struct { const char *path; int loser, winner; } Said;

int mod_patch_conflicts(const ModPatchUse *uses, int n, ModPatchConflict *conflict, void *ctx) {
    Said said[64];
    int nsaid = 0, count = 0;
    long checks = 0;
    for (int j = 1; j < n; j++)
        for (int i = 0; i < j; i++) {
            if (uses[i].layer == uses[j].layer) continue;
            const ModPatch *a = uses[i].patch, *b = uses[j].patch;
            for (int x = 0; x < a->nops; x++)
                for (int y = 0; y < b->nops; y++) {
                    if (++checks > 4000000) return count;   /* (patches this large: the rest are not compared) */
                    const ModPatchOp *oa = &a->ops[x], *ob = &b->ops[y];
                    if (!prefix_of(oa, ob) && !prefix_of(ob, oa)) continue;
                    /* (two appends to one array, or adds of an array's elements before an index: both apply) */
                    if (oa->op == MOD_PATCH_ADD && ob->op == MOD_PATCH_ADD && oa->nparts == ob->nparts && prefix_of(oa, ob) &&
                        !strcmp(oa->parts[oa->nparts - 1], "-"))
                        continue;
                    if (same_effect(oa, ob)) continue;
                    const char *path = oa->nparts <= ob->nparts ? oa->path : ob->path;
                    int dup = 0;
                    for (int k = 0; k < nsaid && !dup; k++)
                        dup = said[k].loser == i && said[k].winner == j && !strcmp(said[k].path, path);
                    if (dup) continue;
                    if (nsaid < (int)(sizeof said / sizeof *said)) said[nsaid++] = (Said){path, i, j};
                    count++;
                    if (conflict) conflict(path, i, j, ctx);
                }
        }
    return count;
}

/* ---- applying */
static int index_of(const char *part, int n, int *at) {   /* an array's index: digits, at most n (n: its end) */
    if (!*part || strlen(part) > 9) return 0;
    long v = 0;
    for (const char *q = part; *q; q++) {
        if (*q < '0' || *q > '9' || (q == part && *q == '0' && q[1])) return 0;
        v = v * 10 + (*q - '0');
    }
    if (v > n) return 0;
    *at = (int)v;
    return 1;
}
static int hash_of(const char *part, uint64_t *h) {   /* a hash map's key: 0x and hex digits, or decimal digits */
    char *end = NULL;
    if (!*part || *part == '-' || *part == '+' || *part == ' ') return 0;
    *h = strtoull(part, &end, part[0] == '0' && (part[1] == 'x' || part[1] == 'X') ? 16 : 10);
    return end && !*end;
}

/* the child of c at part: its place, -1 none */
static int child_at(const BymlNode *c, const char *part) {
    int at;
    uint64_t h;
    switch (c->type) {
    case BYML_DICT: return byml_dict_find(c, part);
    case BYML_ARRAY: return index_of(part, c->n - 1, &at) ? at : -1;
    case BYML_HASH32: case BYML_HASH64: return hash_of(part, &h) ? byml_hash_find(c, h) : -1;
    default: return -1;
    }
}

static int infer(const ModJson *j) {
    switch (j->kind) {
    case J_NULL: return BYML_NULL;
    case J_BOOL: return BYML_BOOL;
    case J_STR: return BYML_STRING;
    case J_ARR: return BYML_ARRAY;
    case J_OBJ: return BYML_DICT;
    default:
        if (!j->is_int) return BYML_FLOAT;
        if (j->mag_ok && (j->neg ? j->mag <= 0x80000000ull : j->mag <= 0x7FFFFFFFull)) return BYML_INT;
        if (j->mag_ok && (j->neg ? j->mag <= 0x8000000000000000ull : j->mag <= 0x7FFFFFFFFFFFFFFFull)) return BYML_INT64;
        return BYML_UINT64;
    }
}

/* an integer value of j within [-neg_max, pos_max]: 1 with it as two's complement bits */
static int integer(const ModJson *j, uint64_t neg_max, uint64_t pos_max, uint64_t *bits) {
    uint64_t mag;
    int neg = j->neg;
    if (j->is_int && j->mag_ok) {
        mag = j->mag;
    } else {   /* (12.0, 1e3: an integral value written as a fraction) */
        const double d = j->num, a = d < 0 ? -d : d;
        if (a >= 18446744073709551616.0 || (double)(uint64_t)a != a) return 0;
        neg = d < 0, mag = (uint64_t)a;
    }
    if (neg ? mag > neg_max : mag > pos_max) return 0;
    *bits = neg ? (uint64_t)0 - mag : mag;
    return 1;
}

static BymlNode *convert(const ModJson *j, int type, const char **why) {
    BymlNode *node = byml_new((uint8_t)type);
    if (!node) return *why = "out of memory", NULL;
    uint64_t bits = 0;
    switch (type) {
    case BYML_NULL:
        if (j->kind != J_NULL) goto wrong;
        break;
    case BYML_BOOL:
        if (j->kind != J_BOOL) goto wrong;
        node->bits = (uint64_t)j->b;
        break;
    case BYML_INT: case BYML_UINT: case BYML_INT64: case BYML_UINT64: {
        const uint64_t neg_max = type == BYML_INT ? 0x80000000ull : type == BYML_INT64 ? 0x8000000000000000ull : 0;
        const uint64_t pos_max = type == BYML_INT ? 0x7FFFFFFFull : type == BYML_UINT ? 0xFFFFFFFFull
                                 : type == BYML_INT64 ? 0x7FFFFFFFFFFFFFFFull : UINT64_MAX;
        if (j->kind != J_NUM) goto wrong;
        if (!integer(j, neg_max, pos_max, &bits)) {
            *why = "the number does not fit the value's type";
            byml_node_free(node);
            return NULL;
        }
        node->bits = type == BYML_INT || type == BYML_UINT ? (uint32_t)bits : bits;
        break;
    }
    case BYML_FLOAT: {
        if (j->kind != J_NUM) goto wrong;
        if ((j->num < 0 ? -j->num : j->num) > FLT_MAX) {
            *why = "the number does not fit a float";
            byml_node_free(node);
            return NULL;
        }
        const float f = (float)j->num;
        uint32_t u;
        memcpy(&u, &f, 4);
        node->bits = u;
        break;
    }
    case BYML_DOUBLE: {
        if (j->kind != J_NUM) goto wrong;
        memcpy(&bits, &j->num, 8);
        node->bits = bits;
        break;
    }
    case BYML_STRING:
        if (j->kind != J_STR) goto wrong;
        if (!(node->str = (char *)malloc(j->len + 1))) goto oom;
        memcpy(node->str, j->s, j->len + 1);
        node->len = j->len;
        break;
    case BYML_ARRAY: case BYML_DICT:
        if (j->kind != (type == BYML_ARRAY ? J_ARR : J_OBJ)) goto wrong;
        for (int i = 0; i < j->n; i++) {
            BymlNode *child = convert(j->items[i], infer(j->items[i]), why);
            if (!child) {
                byml_node_free(node);
                return NULL;
            }
            if (!byml_insert(node, -1, j->keys ? j->keys[i] : NULL, 0, child)) {
                byml_node_free(child);
                goto oom;
            }
        }
        break;
    default:
        goto wrong;
    }
    return node;
wrong:
    *why = "the value is not of the node's type (or the one \"type\" names)";
    byml_node_free(node);
    return NULL;
oom:
    *why = "out of memory";
    byml_node_free(node);
    return NULL;
}

static int is_scalar(uint8_t t) { return t != BYML_ARRAY && t != BYML_DICT && t != BYML_HASH32 && t != BYML_HASH64; }

static const char *apply_op(Byml *doc, const ModPatchOp *op) {
    if (!doc->root) return "the document is empty";
    BymlNode *parent = doc->root;
    for (int i = 0; i + 1 < op->nparts; i++) {
        const int at = child_at(parent, op->parts[i]);
        if (at < 0) return "its path is not in the document";
        parent = parent->items[at];
        if (is_scalar(parent->type)) return "its path goes through a value that is not a container";
    }
    const char *last = op->parts[op->nparts - 1], *why = NULL;
    const int at = child_at(parent, last);
    if (op->op == MOD_PATCH_REMOVE) {
        if (at < 0) return "its path is not in the document";
        byml_remove(parent, at);
        return NULL;
    }
    if (op->op == MOD_PATCH_SET) {
        if (at < 0) return "its path is not in the document (add makes a new key)";
        const BymlNode *was = parent->items[at];
        const int type = op->type ? op->type : is_scalar(was->type) && op->value->kind != J_ARR && op->value->kind != J_OBJ
                                                   ? was->type : infer(op->value);
        BymlNode *now = convert(op->value, type, &why);
        if (!now) return why;
        byml_node_free(parent->items[at]);
        parent->items[at] = now;
        return NULL;
    }
    /* add */
    int place = -1;
    uint64_t h = 0;
    if (parent->type == BYML_DICT) {
        if (at >= 0) return "its key is in the document already (set changes it)";
    } else if (parent->type == BYML_ARRAY) {
        if (strcmp(last, "-") && !index_of(last, parent->n, &place)) return "its index is not one of the array's, nor \"-\"";
    } else if (parent->type == BYML_HASH32 || parent->type == BYML_HASH64) {
        if (!hash_of(last, &h) || (parent->type == BYML_HASH32 && h > 0xFFFFFFFFull)) return "its key is not a hash this map takes";
        if (at >= 0) return "its key is in the document already (set changes it)";
    } else {
        return "its parent is not a container";
    }
    BymlNode *now = convert(op->value, op->type ? op->type : infer(op->value), &why);
    if (!now) return why;
    if (!byml_insert(parent, place, last, h, now)) {
        byml_node_free(now);
        return "out of memory";
    }
    return NULL;
}

int mod_patch_apply(Byml *doc, const ModPatchUse *uses, int n, ModPatchFailed *failed, void *ctx) {
    int applied = 0;
    for (int u = 0; u < n; u++)
        for (int k = 0; k < uses[u].patch->nops; k++) {
            const char *why = apply_op(doc, &uses[u].patch->ops[k]);
            if (!why) applied++;
            else if (failed) failed(u, k, why, ctx);
        }
    return applied;
}
