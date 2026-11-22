/* (longshot) Typed patches on parameter keys, table rows, map placements and the game's flag list (the texts' ops are read
   here and applied by host/mod_text.c): mod_patch.h has the format and the rules. Longshot's own. A patch file is a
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

/* four hex digits, past them: any other character refuses the escape (one taken as a digit could be the string's closing
   quote, and the string would then run on past the end its block was sized to) */
static int hex4(Scan *s, unsigned *v) {
    if (s->at + 4 > s->n) return fail(s, "a \\u escape is cut short");
    *v = 0;
    for (int i = 0; i < 4; i++) {
        const char c = s->p[s->at];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return fail(s, "a \\u escape that is not four hex digits");
        *v = *v << 4 | (unsigned)d;
        s->at++;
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

/* at a '"': the string, unescaped (malloc'd, *len its length), past it. Its block is sized to its text up to the first
   quote that is not escaped; every write is checked against it all the same (ROOM), so no reading of an escape can write past
   it */
static char *string(Scan *s, size_t *len) {
    s->at++;
    size_t raw = 0;   /* (its text up to the closing quote: the string is never longer, so it is sized to that alone) */
    while (s->at + raw < s->n && s->p[s->at + raw] != '"') raw += s->p[s->at + raw] == '\\' ? 2 : 1;
    if (s->at + raw > s->n) raw = s->n - s->at;
    char *out = (char *)malloc(raw + 1);
    size_t k = 0;
    if (!out) return fail(s, "out of memory"), NULL;
#define ROOM(u) do { if (k + (u) > raw) { fail(s, "a string longer than its text"); goto bad; } } while (0)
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
            if (e != 'u') ROOM(1);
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
                ROOM(cp < 0x80 ? 1u : cp < 0x800 ? 2u : cp < 0x10000 ? 3u : 4u);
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
        ROOM((size_t)u);
        memcpy(out + k, s->p + s->at, (size_t)u);
        k += (size_t)u, s->at += (size_t)u;
    }
    fail(s, "a string without its end");
bad:
#undef ROOM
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

/* ---- rows, placements, texts: an op by its key */
static int op_name(Scan *s, const ModJson *name, int with_add, int with_set) {
    if (!name || name->kind != J_STR) return fail(s, "an op without \"op\" (%s)", with_add ? "add, set or remove" : "set or remove");
    if (with_add && !strcmp(name->s, "add")) return MOD_PATCH_ADD;
    if (with_set && !strcmp(name->s, "set")) return MOD_PATCH_SET;
    if (!strcmp(name->s, "remove")) return MOD_PATCH_REMOVE;
    return fail(s, "the op \"%.40s\" is not %s", name->s, with_add ? "add, set or remove" : "set or remove");
}

int mod_patch_name_ok(const char *t, size_t n, size_t cap) {
    if (!t || !n || n >= cap) return 0;
    for (size_t i = 0; i < n;) {
        if ((unsigned char)t[i] < 0x20 || t[i] == 0x7f) return 0;
        const int u = utf8_len((const unsigned char *)t + i, n - i);
        if (!u) return 0;
        i += (size_t)u;
    }
    return 1;
}

/* op->parts and op->path: the key (one part, unescaped), then sub's parts (NULL: none); the path's text the key escaped as
   a JSON pointer's part, then "/" and sub as written */
static int key_path(Scan *s, ModPatchOp *op, const char *key, const char *sub) {
    ModPatchOp inner;
    memset(&inner, 0, sizeof inner);
    if (sub && !split_path(s, sub, &inner)) {
        for (int k = 0; k < inner.nparts; k++) free(inner.parts[k]);
        free(inner.parts);
        return 0;
    }
    const size_t kl = strlen(key), sl = sub ? strlen(sub) + 1 : 0;
    op->parts = (char **)calloc((size_t)inner.nparts + 1, sizeof *op->parts);
    op->path = (char *)malloc(2 * kl + sl + 1);
    op->key = (char *)malloc(kl + 1);
    if (!op->parts || !op->path || !op->key || !(op->parts[0] = (char *)malloc(kl + 1))) {
        for (int k = 0; k < inner.nparts; k++) free(inner.parts[k]);
        free(inner.parts);
        return fail(s, "out of memory");
    }
    memcpy(op->parts[0], key, kl + 1);
    memcpy(op->key, key, kl + 1);
    for (int k = 0; k < inner.nparts; k++) op->parts[k + 1] = inner.parts[k];
    op->nparts = inner.nparts + 1;
    free(inner.parts);
    size_t at = 0;
    for (size_t i = 0; i < kl; i++) {
        if (key[i] == '~' || key[i] == '/') op->path[at++] = '~', op->path[at++] = key[i] == '~' ? '0' : '1';
        else op->path[at++] = key[i];
    }
    if (sub) op->path[at++] = '/', memcpy(op->path + at, sub[0] == '/' ? sub + 1 : sub, strlen(sub[0] == '/' ? sub + 1 : sub) + 1);
    else op->path[at] = 0;
    return 1;
}

static int keys_only(Scan *s, const ModJson *o, const char *const *known, const char *list) {
    if (o->kind != J_OBJ) return fail(s, "an op is not an object");
    for (int i = 0; i < o->n; i++)
        if (!allowed(o->keys[i], known)) return fail(s, "an op has the key \"%.60s\", which is not one of %s", o->keys[i], list);
    return 1;
}

static int op_type(Scan *s, const ModJson *type, ModPatchOp *op) {
    if (!type) return 1;
    if (type->kind != J_STR) return fail(s, "an op's type is not a string");
    for (size_t i = 0; i < sizeof types / sizeof *types && !op->type; i++)
        if (!strcmp(types[i].name, type->s)) op->type = types[i].type;
    if (!op->type) return fail(s, "the type \"%.40s\" is not one of bool, int, uint, float, int64, uint64, double, string, null", type->s);
    if (op->op != MOD_PATCH_SET) return fail(s, "only a set op has a type");
    return 1;
}

static int read_row_op(Scan *s, const ModJson *o, ModPatchOp *op) {
    static const char *const known[] = {"op", "key", "path", "value", "from", "set", "type", NULL};
    if (!keys_only(s, o, known, "op, key, path, value, from, set, type")) return 0;
    const ModJson *key = member(o, "key"), *path = member(o, "path"), *val = member(o, "value"), *from = member(o, "from"),
                  *set = member(o, "set");
    if (!(op->op = op_name(s, member(o, "op"), 1, 1))) return 0;
    if (!key || key->kind != J_STR || !mod_patch_name_ok(key->s, key->len, MOD_PATCH_KEY_MAX))
        return fail(s, "an op without \"key\" (the row's key: 1 to %d bytes of text)", MOD_PATCH_KEY_MAX - 1);
    if (op->op == MOD_PATCH_ADD) {
        if (path) return fail(s, "an add op puts a whole row: no path");
        if (!!val == !!from) return fail(s, "an add op has \"value\" (the row) or \"from\" (the key of the row it copies), one of them");
        if (val && val->kind != J_OBJ) return fail(s, "an add op's value is the row, an object");
        if (set && !from) return fail(s, "\"set\" goes with \"from\"");
        if (from && (from->kind != J_STR || !mod_patch_name_ok(from->s, from->len, MOD_PATCH_KEY_MAX)))
            return fail(s, "\"from\" is the key of a row (text)");
        if (set && set->kind != J_OBJ) return fail(s, "\"set\" is an object of paths inside the row and their values");
        for (int i = 0; set && i < set->n; i++) {
            ModPatchOp probe;
            memset(&probe, 0, sizeof probe);
            const int ok = split_path(s, set->keys[i], &probe);
            for (int k = 0; k < probe.nparts; k++) free(probe.parts[k]);
            free(probe.parts);
            if (!ok) return 0;
        }
        if (from) {
            if (!(op->from = (char *)malloc(from->len + 1))) return fail(s, "out of memory");
            memcpy(op->from, from->s, from->len + 1);
        }
        op->value = (ModJson *)(val ? val : set);
        if (!key_path(s, op, key->s, NULL)) return 0;
    } else if (op->op == MOD_PATCH_SET) {
        if (!path || path->kind != J_STR || !val) return fail(s, "a set op has \"path\" inside the row and \"value\"");
        if (from || set) return fail(s, "only an add op copies a row");
        op->value = (ModJson *)val;
        if (!key_path(s, op, key->s, path->s)) return 0;
    } else {
        if (path || val || from || set) return fail(s, "a remove op has only its key");
        if (!key_path(s, op, key->s, NULL)) return 0;
    }
    return op_type(s, member(o, "type"), op);
}

/* a placement's hash as written: "0x" and 1 to 16 hex digits */
static int hash_text(const ModJson *j, uint64_t *h) {
    if (!j || j->kind != J_STR || j->len < 3 || j->len > 18 || j->s[0] != '0' || (j->s[1] != 'x' && j->s[1] != 'X')) return 0;
    uint64_t v = 0;
    for (size_t i = 2; i < j->len; i++) {
        const char c = j->s[i];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return 0;
        v = v << 4 | (uint64_t)d;
    }
    *h = v;
    return 1;
}

static int read_place_op(Scan *s, const ModJson *o, ModPatchOp *op) {
    static const char *const known[] = {"op", "hash", "path", "value", "type", NULL};
    if (!keys_only(s, o, known, "op, hash, path, value, type")) return 0;
    const ModJson *hash = member(o, "hash"), *path = member(o, "path"), *val = member(o, "value");
    if (!(op->op = op_name(s, member(o, "op"), 1, 1))) return 0;
    if (!hash_text(hash, &op->hash)) return fail(s, "an op without \"hash\" (the placement's: \"0x\" and up to 16 hex digits)");
    char key[24];
    snprintf(key, sizeof key, "0x%016llx", (unsigned long long)op->hash);
    if (op->op == MOD_PATCH_ADD) {
        if (path || !val || val->kind != J_OBJ) return fail(s, "an add op has \"value\", the placement (an object), and no path");
        op->value = (ModJson *)val;
        if (!key_path(s, op, key, NULL)) return 0;
    } else if (op->op == MOD_PATCH_SET) {
        if (!path || path->kind != J_STR || !val) return fail(s, "a set op has \"path\" inside the placement and \"value\"");
        op->value = (ModJson *)val;
        if (!key_path(s, op, key, path->s)) return 0;
    } else {
        if (path || val) return fail(s, "a remove op has only its hash");
        if (!key_path(s, op, key, NULL)) return 0;
    }
    return op_type(s, member(o, "type"), op);
}

static int read_text_op(Scan *s, const ModJson *o, ModPatchOp *op) {
    static const char *const known[] = {"op", "label", "text", NULL};
    if (!keys_only(s, o, known, "op, label, text")) return 0;
    const ModJson *label = member(o, "label"), *text = member(o, "text");
    if (!(op->op = op_name(s, member(o, "op"), 0, 1))) return 0;
    if (!label || label->kind != J_STR || !mod_patch_name_ok(label->s, label->len, MOD_PATCH_KEY_MAX) || label->len > 255)
        return fail(s, "an op without \"label\" (1 to 255 bytes of text)");
    if (op->op == MOD_PATCH_SET) {
        if (!text || text->kind != J_STR) return fail(s, "a set op has \"text\", a string");
        if (text->len > 16384) return fail(s, "a text is at most 16384 bytes");
        for (size_t i = 0; i < text->len; i++)   /* (control characters but the line break: the game's tags are not written here) */
            if (((unsigned char)text->s[i] < 0x20 && text->s[i] != '\n') || text->s[i] == 0x7f)
                return fail(s, "a text holds a control character (only line breaks)");
        op->value = (ModJson *)text;
    } else if (text) {
        return fail(s, "a remove op has only its label");
    }
    return key_path(s, op, label->s, NULL);
}

/* ---- flags: new entries of the game's flag list */
uint32_t mod_patch_flag_hash(const char *name, size_t n) {   /* (MurmurHash3 x86 32, seed 0: host/game/flags.c's) */
    const unsigned char *s = (const unsigned char *)name;
    uint32_t h = 0, k;
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        k = (uint32_t)s[i] | (uint32_t)s[i + 1] << 8 | (uint32_t)s[i + 2] << 16 | (uint32_t)s[i + 3] << 24;
        k *= 0xcc9e2d51u, k = k << 15 | k >> 17, k *= 0x1b873593u;
        h ^= k, h = h << 13 | h >> 19, h = h * 5 + 0xe6546b64u;
    }
    k = 0;
    switch (n & 3) {
    case 3: k ^= (uint32_t)s[i + 2] << 16; /* fall through */
    case 2: k ^= (uint32_t)s[i + 1] << 8; /* fall through */
    case 1: k ^= (uint32_t)s[i]; k *= 0xcc9e2d51u, k = k << 15 | k >> 17, k *= 0x1b873593u, h ^= k;
    }
    h ^= (uint32_t)n;
    h ^= h >> 16, h *= 0x85ebca6bu, h ^= h >> 13, h *= 0xc2b2ae35u, h ^= h >> 16;
    return h;
}

static const char *const flag_kinds[] = {NULL, "bool", "int", "float", "uint", "enum", "string"};
static const char *const flag_lists[] = {NULL, "Bool", "Int", "Float", "UInt", "Enum", "String64"};
const char *mod_patch_flag_list(int kind) { return kind >= MOD_FLAG_BOOL && kind <= MOD_FLAG_STRING ? flag_lists[kind] : NULL; }
int mod_patch_flag_kind(const char *name) {
    for (int k = MOD_FLAG_BOOL; name && k <= MOD_FLAG_STRING; k++)
        if (!strcmp(name, flag_kinds[k])) return k;
    return 0;
}

/* a flag's value of its kind (default: a value its kind has): 1, or 0 with why */
static int flag_value_ok(Scan *s, int kind, const ModJson *v, const ModJson *values) {
    switch (kind) {
    case MOD_FLAG_BOOL: return v->kind == J_BOOL ? 1 : fail(s, "a bool flag's default is true or false");
    case MOD_FLAG_INT:   /* (by its value, as a script's number is: 2.0 is the whole number 2) */
        return v->kind == J_NUM && v->num >= -2147483648.0 && v->num <= 2147483647.0 && v->num == (double)(int64_t)v->num
                   ? 1 : fail(s, "an int flag's default is a whole number of 32 bits (-2147483648 to 2147483647)");
    case MOD_FLAG_UINT:
        return v->kind == J_NUM && v->num >= 0 && v->num <= 4294967295.0 && v->num == (double)(int64_t)v->num
                   ? 1 : fail(s, "a uint flag's default is a whole number from 0 to 4294967295");
    case MOD_FLAG_FLOAT:
        return v->kind == J_NUM && (v->num < 0 ? -v->num : v->num) <= FLT_MAX ? 1 : fail(s, "a float flag's default is a number a float holds");
    case MOD_FLAG_STRING:
        if (v->kind != J_STR || v->len >= MOD_FLAG_TEXT) return fail(s, "a string flag's default is text of at most %d bytes", MOD_FLAG_TEXT - 1);
        for (size_t i = 0; i < v->len; i++)
            if ((unsigned char)v->s[i] < 0x20 || v->s[i] == 0x7f) return fail(s, "a string flag's default holds a control character");
        return 1;
    default:
        if (v->kind == J_STR)
            for (int i = 0; values && i < values->n; i++)
                if (values->items[i]->len == v->len && !memcmp(values->items[i]->s, v->s, v->len)) return 1;
        return fail(s, "an enum flag's default is one of its \"values\"");
    }
}

static int read_flag_op(Scan *s, const ModJson *o, ModPatchOp *op) {
    static const char *const known[] = {"op", "name", "kind", "default", "values", "reset", NULL};
    if (!keys_only(s, o, known, "op, name, kind, default, values, reset")) return 0;
    const ModJson *name = member(o, "name"), *kind = member(o, "kind"), *dflt = member(o, "default"),
                  *values = member(o, "values"), *reset = member(o, "reset");
    const ModJson *opn = member(o, "op");
    if (!opn || opn->kind != J_STR || strcmp(opn->s, "add")) return fail(s, "a flag is only added (\"op\": \"add\"; the game's own are not changed or removed)");
    op->op = MOD_PATCH_ADD;
    if (!name || name->kind != J_STR || !mod_patch_name_ok(name->s, name->len, MOD_PATCH_KEY_MAX))
        return fail(s, "an op without \"name\" (the flag's name: 1 to %d bytes of text)", MOD_PATCH_KEY_MAX - 1);
    if (!kind || kind->kind != J_STR || !(op->type = mod_patch_flag_kind(kind->s)))
        return fail(s, "an op without \"kind\" (bool, int, float, uint, enum or string)");
    if (op->type == MOD_FLAG_ENUM) {
        if (!values || values->kind != J_ARR || !values->n || values->n > MOD_FLAG_VALUES)
            return fail(s, "an enum flag has \"values\", a list of 1 to %d names", MOD_FLAG_VALUES);
        for (int i = 0; i < values->n; i++) {
            const ModJson *v = values->items[i];
            if (v->kind != J_STR || !mod_patch_name_ok(v->s, v->len, MOD_PATCH_KEY_MAX))
                return fail(s, "an enum flag's values are names of 1 to %d bytes of text", MOD_PATCH_KEY_MAX - 1);
            for (int k = 0; k < i; k++)
                if (mod_patch_flag_hash(values->items[k]->s, values->items[k]->len) == mod_patch_flag_hash(v->s, v->len))
                    return fail(s, "an enum flag's values are named twice (\"%.60s\")", v->s);
        }
    } else if (values) {
        return fail(s, "only an enum flag has \"values\"");
    }
    if (dflt && !flag_value_ok(s, op->type, dflt, values)) return 0;
    if (reset && !(reset->kind == J_NUM && reset->num >= 0 && reset->num <= 2147483647.0 && reset->num == (double)(int64_t)reset->num))
        return fail(s, "\"reset\" is the game's ResetTypeValue bits, a whole number from 0 to 2147483647");
    op->hash = mod_patch_flag_hash(name->s, name->len);
    op->value = (ModJson *)o;
    return key_path(s, op, name->s, NULL);
}

/* a flow op (mod_evfl.h): its keys, and each one's type and text, checked; its id is its path. What the flow has (its
   events, actors, actions) is checked as it is applied (host/mod_evfl.c) */
static int flow_name_ok(const ModJson *j) { return j && j->kind == J_STR && mod_patch_name_ok(j->s, j->len, MOD_PATCH_KEY_MAX); }
static int letter(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
static int read_flow_op(Scan *s, const ModJson *o, ModPatchOp *op) {
    static const char *const known[] = {"op", "id", "actor", "action", "params", "next", "before", "flag", "then", NULL};
    if (!keys_only(s, o, known, "op, id, actor, action, params, next, before, flag, then")) return 0;
    const ModJson *opn = member(o, "op"), *id = member(o, "id");
    const int action = opn && opn->kind == J_STR && !strcmp(opn->s, "action");
    if (!action && !(opn && opn->kind == J_STR && !strcmp(opn->s, "branch")))
        return fail(s, "a flow op is \"action\" (a new action event) or \"branch\" (a flag checked before an event)");
    int id_ok = id && id->kind == J_STR && id->len >= 1 && id->len <= 24 && letter(id->s[0]);
    for (size_t i = 0; id_ok && i < id->len; i++) id_ok = letter(id->s[i]) || (id->s[i] >= '0' && id->s[i] <= '9');
    if (!id_ok) return fail(s, "a flow op's \"id\" is the mod's own name for its event: a letter, then letters and digits, at most 24");
    static const char *const action_only[] = {"actor", "action", "params", "next"}, *const branch_only[] = {"before", "flag", "then"};
    for (int k = 0; k < (action ? 3 : 4); k++) {
        const char *other = action ? branch_only[k] : action_only[k];
        if (member(o, other)) return fail(s, "a%s op has no \"%s\"", action ? "n action" : " branch", other);
    }
    if (action) {
        if (!flow_name_ok(member(o, "actor")) || !flow_name_ok(member(o, "action")))
            return fail(s, "an action op names its \"actor\" and its \"action\", as the flow names them (text)");
        if (member(o, "next") && !flow_name_ok(member(o, "next")))
            return fail(s, "an action op's \"next\" is an event's name or an id (text)");
        const ModJson *params = member(o, "params");
        if (params) {
            if (params->kind != J_OBJ || params->n > 32) return fail(s, "an action op's \"params\" is an object of at most 32 values");
            for (int i = 0; i < params->n; i++) {
                const ModJson *v = params->items[i];
                const int fits = v->kind == J_BOOL || v->kind == J_STR ||
                                 (v->kind == J_NUM && (!v->is_int || (v->num >= -2147483648.0 && v->num <= 2147483647.0)));
                if (!mod_patch_name_ok(params->keys[i], strlen(params->keys[i]), MOD_PATCH_KEY_MAX) || !fits)
                    return fail(s, "an action op's params are named, each a bool, a number (a whole one fits 32 bits) or text: "
                                   "\"%.60s\" is not", params->keys[i]);
            }
        }
    } else if (!flow_name_ok(member(o, "before")) || !flow_name_ok(member(o, "then")) || !flow_name_ok(member(o, "flag"))) {
        return fail(s, "a branch op names \"before\" and \"then\" (events' names or ids) and its \"flag\" (a bool flag's name)");
    }
    op->op = MOD_PATCH_ADD;
    op->value = (ModJson *)o;
    return key_path(s, op, id->s, NULL);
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
    static const char *const known[] = {"target", "ops", "rows", "placements", "texts", "flags", "flow", "column", "file", NULL};
    static const char *const kinds[] = {"ops", "rows", "placements", "texts", "flags", "flow"};
    if (root->kind != J_OBJ) {
        fail(&s, "the file is not one JSON object");
        goto bad;
    }
    for (int i = 0; i < root->n; i++)
        if (!allowed(root->keys[i], known)) {
            fail(&s, "the key \"%.60s\" is not target, ops, rows, placements, texts, flags, flow, column or file", root->keys[i]);
            goto bad;
        }
    const ModJson *target = member(root, "target"), *ops = NULL, *column = member(root, "column"), *file = member(root, "file");
    int nkinds = 0;
    for (int k = 0; k < 6; k++)
        if (member(root, kinds[k])) ops = member(root, kinds[k]), p->kind = k, nkinds++;
    if (nkinds > 1) {
        fail(&s, "one kind of ops a file: ops, rows, placements, texts, flags or flow");
        goto bad;
    }
    if (column && (p->kind != MOD_PATCH_ROWS || column->kind != J_STR || !mod_patch_name_ok(column->s, column->len, MOD_PATCH_KEY_MAX))) {
        fail(&s, "\"column\" is the key column of \"rows\" (text)");
        goto bad;
    }
    if (p->kind == MOD_PATCH_TEXTS ? !file || file->kind != J_STR || !target_ok(file->s) : file != NULL) {
        fail(&s, "\"file\" names the message file inside the text archive of \"texts\" (and only of texts)");
        goto bad;
    }
    if (!target || target->kind != J_STR || !target->len) {
        fail(&s, "no \"target\" (the file's path, a string)");
        goto bad;
    }
    if (!target_ok(target->s)) {
        fail(&s, "the target \"%.80s\" is not a path inside the RomFS (no leading '/', '\\', ':', empty, \".\" or \"..\" part)", target->s);
        goto bad;
    }
    if (!ops || ops->kind != J_ARR || !ops->n) {
        fail(&s, "no \"%s\" (an array of one op or more)", kinds[p->kind]);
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
    {
        const char *col = column ? column->s : p->kind == MOD_PATCH_ROWS ? "__RowId" : NULL;
        if (col && !(p->column = (char *)malloc(strlen(col) + 1))) goto oom;
        if (col) memcpy(p->column, col, strlen(col) + 1);
        if (file && !(p->file = (char *)malloc(file->len + 1))) goto oom;
        if (file) memcpy(p->file, file->s, file->len + 1);
    }
    for (int i = 0; i < ops->n; i++) {
        p->nops++;
        s.op = i + 1;   /* (the values are all read by now: an op's error says which op) */
        const int ok = p->kind == MOD_PATCH_ROWS ? read_row_op(&s, ops->items[i], &p->ops[i])
                       : p->kind == MOD_PATCH_PLACEMENTS ? read_place_op(&s, ops->items[i], &p->ops[i])
                       : p->kind == MOD_PATCH_TEXTS ? read_text_op(&s, ops->items[i], &p->ops[i])
                       : p->kind == MOD_PATCH_FLAGS ? read_flag_op(&s, ops->items[i], &p->ops[i])
                       : p->kind == MOD_PATCH_FLOW ? read_flow_op(&s, ops->items[i], &p->ops[i])
                       : read_op(&s, ops->items[i], &p->ops[i]);
        if (!ok) goto bad;
    }
    return 1;
oom:
    fail(&s, "out of memory");
bad:
    mod_patch_free(p);
    return 0;
}

int mod_patch_check(const char *text, size_t n, char *why, size_t cap) {
    ModPatch p;
    if (!mod_patch_parse(text, n, &p, why, cap)) return 0;
    mod_patch_free(&p);
    return 1;
}

void mod_patch_free(ModPatch *p) {
    for (int i = 0; i < p->nops; i++) {
        for (int k = 0; p->ops[i].parts && k < p->ops[i].nparts; k++) free(p->ops[i].parts[k]);
        free(p->ops[i].parts), free(p->ops[i].path), free(p->ops[i].key), free(p->ops[i].from);
    }
    free(p->ops), free(p->target), free(p->column), free(p->file);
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
    if (a->op == MOD_PATCH_ADD && !a->key && !strcmp(a->parts[a->nparts - 1], "-")) return 1;   /* (two appends: both apply) */
    if (!a->from != !b->from || (a->from && strcmp(a->from, b->from))) return 0;   /* (a row copied from another) */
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
            if (a->kind != b->kind || (a->file && b->file && strcmp(a->file, b->file))) continue;
            /* (flow ops: each mod's events are its own, named after it, and two mods' checks before one event chain) */
            if (a->kind == MOD_PATCH_FLOW) continue;
            for (int x = 0; x < a->nops; x++)
                for (int y = 0; y < b->nops; y++) {
                    if (++checks > 4000000) return count;   /* (patches this large: the rest are not compared) */
                    const ModPatchOp *oa = &a->ops[x], *ob = &b->ops[y];
                    if (!prefix_of(oa, ob) && !prefix_of(ob, oa)) continue;
                    /* (two appends to one array, or adds of an array's elements before an index: both apply) */
                    if (oa->op == MOD_PATCH_ADD && ob->op == MOD_PATCH_ADD && oa->nparts == ob->nparts && prefix_of(oa, ob) &&
                        !oa->key && !strcmp(oa->parts[oa->nparts - 1], "-"))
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

/* an op of the keys' kind at root: kind (set, add, remove) of parts[0..nparts) with value (type: as "type" says, 0 none) */
static const char *apply_at(BymlNode *root, int kind, char *const *parts, int nparts, const ModJson *value, int type) {
    BymlNode *parent = root;
    for (int i = 0; i + 1 < nparts; i++) {
        const int at = child_at(parent, parts[i]);
        if (at < 0) return "its path is not in the document";
        parent = parent->items[at];
        if (is_scalar(parent->type)) return "its path goes through a value that is not a container";
    }
    if (is_scalar(parent->type)) return "its path goes through a value that is not a container";
    const ModPatchOp o = {kind, NULL, NULL, 0, (ModJson *)value, type, NULL, 0, NULL};
    const ModPatchOp *op = &o;
    const char *last = parts[nparts - 1], *why = NULL;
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

/* ---- rows: the root an array of dictionaries, sorted by the column; a row by its key */
static const char *row_key(const BymlNode *row, const char *column) {
    if (!row || row->type != BYML_DICT) return NULL;
    const int at = byml_dict_find(row, column);
    return at >= 0 && row->items[at]->type == BYML_STRING ? row->items[at]->str : NULL;
}
static int row_find(const BymlNode *table, const char *column, const char *key) {
    for (int i = 0; i < table->n; i++) {
        const char *k = row_key(table->items[i], column);
        if (k && !strcmp(k, key)) return i;
    }
    return -1;
}

static const char *apply_row(Byml *doc, const ModPatch *p, const ModPatchOp *op) {
    BymlNode *table = doc->root;
    if (!table || table->type != BYML_ARRAY) return "the file is not a table (an array of rows)";
    const int at = row_find(table, p->column, op->key);
    if (op->op == MOD_PATCH_REMOVE) {
        if (at < 0) return "the table has no row of that key";
        byml_remove(table, at);
        return NULL;
    }
    if (op->op == MOD_PATCH_SET) {
        if (at < 0) return "the table has no row of that key";
        if (op->nparts == 2 && !strcmp(op->parts[1], p->column)) return "a row's key is not set (add a row of the new key)";
        return apply_at(table->items[at], MOD_PATCH_SET, op->parts + 1, op->nparts - 1, op->value, op->type);
    }
    if (at >= 0) return "the table has a row of that key already (set changes it)";
    const char *why = NULL;
    BymlNode *row = NULL;
    if (op->from) {
        const int src = row_find(table, p->column, op->from);
        if (src < 0) return "the table has no row of the key it copies";
        if (!(row = byml_copy(table->items[src]))) return "out of memory";
        const int an = byml_dict_find(row, "ActorName");   /* (a copied row's ActorName that names the row it copies names the new one) */
        if (an >= 0 && row->items[an]->type == BYML_STRING && !strcmp(row->items[an]->str, op->from)) {
            char *name = (char *)malloc(strlen(op->key) + 1);
            if (!name) return byml_node_free(row), "out of memory";
            memcpy(name, op->key, strlen(op->key) + 1);
            free(row->items[an]->str);
            row->items[an]->str = name, row->items[an]->len = strlen(name);
        }
        /* (each path of "set": set where the row has it, else added. No "set": the copy as it is; a copy with no set has
           no value, and was read past (NULL + n) by every start that applied it: the game's crash at its start) */
        for (int i = 0; op->value && i < op->value->n; i++) {
            ModPatchOp parts;
            memset(&parts, 0, sizeof parts);
            Scan sc = {NULL, 0, 0, 0, NULL, 0, 0};
            if (!split_path(&sc, op->value->keys[i], &parts)) why = "out of memory";
            if (!why) {
                why = apply_at(row, MOD_PATCH_SET, parts.parts, parts.nparts, op->value->items[i], 0);
                if (why) why = apply_at(row, MOD_PATCH_ADD, parts.parts, parts.nparts, op->value->items[i], 0);
            }
            for (int k = 0; k < parts.nparts; k++) free(parts.parts[k]);
            free(parts.parts);
            if (why) break;
        }
    } else if (!(row = convert(op->value, BYML_DICT, &why))) {
        return why;
    }
    if (!why) {   /* (its key column: the op's key) */
        BymlNode *key = byml_new(BYML_STRING);
        const size_t kl = strlen(op->key);
        if (!key || !(key->str = (char *)malloc(kl + 1))) {
            byml_node_free(key);
            why = "out of memory";
        } else {
            memcpy(key->str, op->key, kl + 1), key->len = kl;
            const int kat = byml_dict_find(row, p->column);
            if (kat >= 0) byml_node_free(row->items[kat]), row->items[kat] = key;
            else if (!byml_insert(row, -1, p->column, 0, key)) byml_node_free(key), why = "out of memory";
        }
    }
    if (why) {
        byml_node_free(row);
        return why;
    }
    int place = table->n;   /* (its sorted place: after the last row whose key is before it) */
    for (int i = 0; i < table->n; i++) {
        const char *k = row_key(table->items[i], p->column);
        if (k && strcmp(k, op->key) > 0) {
            place = i;
            break;
        }
    }
    if (!byml_insert(table, place, NULL, 0, row)) {
        byml_node_free(row);
        return "out of memory";
    }
    return NULL;
}

/* ---- placements: the root a dictionary whose Actors is an array of dictionaries, each with its Hash */
static int place_hash(const BymlNode *a, uint64_t *h) {
    if (!a || a->type != BYML_DICT) return 0;
    const int at = byml_dict_find(a, "Hash");
    if (at < 0) return 0;
    const BymlNode *n = a->items[at];
    if (n->type != BYML_UINT64 && n->type != BYML_INT64 && n->type != BYML_UINT && n->type != BYML_INT) return 0;
    *h = n->bits;
    return 1;
}
static void floats(BymlNode *a, const char *key) {   /* (a JSON integer in Translate, Rotate or Scale is still a float) */
    const int at = byml_dict_find(a, key);
    if (at < 0 || a->items[at]->type != BYML_ARRAY) return;
    BymlNode *v = a->items[at];
    for (int i = 0; i < v->n; i++)
        if (v->items[i]->type == BYML_INT || v->items[i]->type == BYML_INT64) {
            const float f = (float)(v->items[i]->type == BYML_INT ? (double)(int32_t)(uint32_t)v->items[i]->bits
                                                                    : (double)(int64_t)v->items[i]->bits);
            uint32_t u;
            memcpy(&u, &f, 4);
            v->items[i]->type = BYML_FLOAT, v->items[i]->bits = u;
        }
}
static const char *put_hash(BymlNode *dict, const char *key, uint64_t h) {   /* dict[key] = h as a uint64 */
    BymlNode *n = byml_new(BYML_UINT64);
    if (!n) return "out of memory";
    n->bits = h;
    const int at = byml_dict_find(dict, key);
    if (at >= 0) {
        byml_node_free(dict->items[at]);
        dict->items[at] = n;
        return NULL;
    }
    if (!byml_insert(dict, -1, key, 0, n)) {
        byml_node_free(n);
        return "out of memory";
    }
    return NULL;
}

static const char *apply_place(Byml *doc, const ModPatchOp *op) {
    BymlNode *root = doc->root;
    if (!root || root->type != BYML_DICT) return "the file is not a map's placements (a dictionary of Actors)";
    int at = byml_dict_find(root, "Actors");
    if (at < 0 && op->op == MOD_PATCH_ADD) {   /* (a file with no actors yet) */
        BymlNode *arr = byml_new(BYML_ARRAY);
        if (!arr || !byml_insert(root, -1, "Actors", 0, arr)) {
            byml_node_free(arr);
            return "out of memory";
        }
        at = byml_dict_find(root, "Actors");
    }
    if (at < 0 || root->items[at]->type != BYML_ARRAY) return "the file has no Actors array";
    BymlNode *actors = root->items[at];
    int found = -1;
    for (int i = 0; i < actors->n && found < 0; i++) {
        uint64_t h;
        if (place_hash(actors->items[i], &h) && h == op->hash) found = i;
    }
    if (op->op == MOD_PATCH_REMOVE) {
        if (found < 0) return "the file has no placement of that hash";
        byml_remove(actors, found);
        return NULL;
    }
    if (op->op == MOD_PATCH_SET) {
        if (found < 0) return "the file has no placement of that hash";
        if (!strcmp(op->parts[1], "Hash")) return "a placement's hash is not set (add one of the new hash)";
        const char *why = apply_at(actors->items[found], MOD_PATCH_SET, op->parts + 1, op->nparts - 1, op->value, op->type);
        if (!why && op->nparts == 2) floats(actors->items[found], op->parts[1]);
        return why;
    }
    if (found >= 0) return "the file has a placement of that hash already";
    const char *why = NULL;
    BymlNode *a = convert(op->value, BYML_DICT, &why);
    if (!a) return why;
    floats(a, "Translate"), floats(a, "Rotate"), floats(a, "Scale");
    const int srt = byml_dict_find(a, "SRTHash");   /* (the game's is a uint: a JSON integer is read as an int) */
    if (srt >= 0 && a->items[srt]->type == BYML_INT) a->items[srt]->type = BYML_UINT;
    why = put_hash(a, "Hash", op->hash);
    if (!why) {   /* Phive/Placement/ID: the same hash */
        int ph = byml_dict_find(a, "Phive");
        if (ph < 0) {
            BymlNode *d = byml_new(BYML_DICT);
            if (!d || !byml_insert(a, -1, "Phive", 0, d)) byml_node_free(d), why = "out of memory";
            else ph = byml_dict_find(a, "Phive");
        }
        if (!why && a->items[ph]->type != BYML_DICT) why = "its Phive is not a dictionary";
        BymlNode *phive = !why ? a->items[ph] : NULL;
        int pl = phive ? byml_dict_find(phive, "Placement") : -1;
        if (phive && pl < 0) {
            BymlNode *d = byml_new(BYML_DICT);
            if (!d || !byml_insert(phive, -1, "Placement", 0, d)) byml_node_free(d), why = "out of memory";
            else pl = byml_dict_find(phive, "Placement");
        }
        if (!why && phive->items[pl]->type != BYML_DICT) why = "its Phive/Placement is not a dictionary";
        if (!why) why = put_hash(phive->items[pl], "ID", op->hash);
    }
    if (!why && !byml_insert(actors, -1, NULL, 0, a)) why = "out of memory";
    else if (!why) a = NULL;
    byml_node_free(a);
    return why;
}

/* ---- flags: the root a dictionary of Data (a list of entries for each kind, each a dictionary with its Hash) and
   MetaData */
static int entry_hash(const BymlNode *e, uint32_t *h) {
    const int at = e && e->type == BYML_DICT ? byml_dict_find(e, "Hash") : -1;
    if (at < 0 || (e->items[at]->type != BYML_UINT && e->items[at]->type != BYML_INT)) return 0;   /* (Bool64bitKey's: 64 bits) */
    *h = (uint32_t)e->items[at]->bits;
    return 1;
}
static BymlNode *scalar(uint8_t type, uint64_t bits) {
    BymlNode *n = byml_new(type);
    if (n) n->bits = bits;
    return n;
}
static BymlNode *text_node(const char *s, size_t len) {
    BymlNode *n = byml_new(BYML_STRING);
    if (n && !(n->str = (char *)malloc(len + 1))) byml_node_free(n), n = NULL;
    if (n) memcpy(n->str, s, len), n->str[len] = 0, n->len = len;
    return n;
}
/* MetaData's key grown by add (an int, as the game's file has it; absent or of another type: left) */
static void grow(BymlNode *meta, const char *key, uint32_t add) {
    const int at = meta && meta->type == BYML_DICT ? byml_dict_find(meta, key) : -1;
    if (at >= 0 && (meta->items[at]->type == BYML_INT || meta->items[at]->type == BYML_UINT))
        meta->items[at]->bits = (uint32_t)(meta->items[at]->bits + add);
}

static const char *apply_flag(Byml *doc, const ModPatchOp *op) {
    BymlNode *root = doc->root;
    const int dat = root && root->type == BYML_DICT ? byml_dict_find(root, "Data") : -1;
    if (dat < 0 || root->items[dat]->type != BYML_DICT) return "the file is not a flag list (a dictionary whose Data has the lists)";
    BymlNode *data = root->items[dat];
    if (!op->hash) return "its name's hash is 0, which the game takes for no flag";
    for (int l = 0; l < data->n; l++) {   /* (every list's: the game looks an unknown hash of a save up in the next list too) */
        const BymlNode *list = data->items[l];
        if (list->type != BYML_ARRAY) continue;
        for (int i = 0; i < list->n; i++) {
            uint32_t h;
            if (entry_hash(list->items[i], &h) && h == (uint32_t)op->hash)
                return !strcmp(data->keys[l], mod_patch_flag_list(op->type)) ? "the list has a flag of that name's hash already"
                                                                              : "the list has a flag of another kind of that name's hash";
        }
    }
    int at = byml_dict_find(data, mod_patch_flag_list(op->type));
    if (at < 0) {   /* (a list the file does not have yet) */
        BymlNode *arr = byml_new(BYML_ARRAY);
        if (!arr || !byml_insert(data, -1, mod_patch_flag_list(op->type), 0, arr)) return byml_node_free(arr), "out of memory";
        at = byml_dict_find(data, mod_patch_flag_list(op->type));
    }
    if (data->items[at]->type != BYML_ARRAY) return "the file's list of that kind is not an array";
    const ModJson *o = op->value, *dflt = member(o, "default"), *values = member(o, "values"), *reset = member(o, "reset");
    BymlNode *e = byml_new(BYML_DICT), *def = NULL;
    const char *why = NULL;
    if (!e) return "out of memory";
    switch (op->type) {
    case MOD_FLAG_BOOL: def = scalar(BYML_BOOL, dflt ? (uint64_t)dflt->b : 0); break;
    case MOD_FLAG_INT: case MOD_FLAG_UINT: case MOD_FLAG_FLOAT: case MOD_FLAG_STRING:
        if (!dflt) {
            def = op->type == MOD_FLAG_STRING ? text_node("", 0)
                  : scalar(op->type == MOD_FLAG_INT ? BYML_INT : op->type == MOD_FLAG_UINT ? BYML_UINT : BYML_FLOAT, 0);
        } else {
            def = convert(dflt, op->type == MOD_FLAG_INT ? BYML_INT : op->type == MOD_FLAG_UINT ? BYML_UINT
                                : op->type == MOD_FLAG_FLOAT ? BYML_FLOAT : BYML_STRING, &why);
        }
        break;
    default: {   /* enum: RawValues the names, Values their hashes (uint64), DefaultValue the default's hash (uint) */
        const ModJson *d = dflt ? dflt : values->items[0];
        def = scalar(BYML_UINT, mod_patch_flag_hash(d->s, d->len));
        BymlNode *raw = byml_new(BYML_ARRAY), *hashes = byml_new(BYML_ARRAY);
        int ok = raw && hashes;
        for (int i = 0; ok && i < values->n; i++) {
            const ModJson *v = values->items[i];
            BymlNode *t = text_node(v->s, v->len), *h = scalar(BYML_UINT64, mod_patch_flag_hash(v->s, v->len));
            if (!t || !h || !byml_insert(raw, -1, NULL, 0, t)) byml_node_free(t), byml_node_free(h), ok = 0;
            else if (!byml_insert(hashes, -1, NULL, 0, h)) byml_node_free(h), ok = 0;
        }
        if (ok && byml_insert(e, -1, "RawValues", 0, raw)) raw = NULL;
        else ok = 0;
        if (ok && byml_insert(e, -1, "Values", 0, hashes)) hashes = NULL;
        else ok = 0;
        byml_node_free(raw), byml_node_free(hashes);
        if (!ok) why = "out of memory";
    }
    }
    if (!why && !def) why = "out of memory";
    if (!why && !byml_insert(e, -1, "DefaultValue", 0, def)) why = "out of memory";
    else if (!why) def = NULL;
    BymlNode *fields[3] = {scalar(BYML_UINT, (uint32_t)op->hash), scalar(BYML_INT, reset ? (uint32_t)(int64_t)reset->num : 0),
                           scalar(BYML_INT, (uint32_t)-1)};
    static const char *const names[3] = {"Hash", "ResetTypeValue", "SaveFileIndex"};
    for (int i = 0; i < 3; i++) {
        if (!why && (!fields[i] || !byml_insert(e, -1, names[i], 0, fields[i]))) why = "out of memory";
        else if (!why) fields[i] = NULL;
        byml_node_free(fields[i]);
    }
    if (!why && !byml_insert(data->items[at], -1, NULL, 0, e)) why = "out of memory";
    byml_node_free(def);
    if (why) return byml_node_free(e), why;
    /* MetaData: every entry of these kinds has an 8-byte pair in the all-data layout, a string its 64 bytes beside it */
    const int mat = byml_dict_find(root, "MetaData");
    BymlNode *meta = mat >= 0 ? root->items[mat] : NULL;
    grow(meta, "AllDataSaveOffset", 8);
    grow(meta, "AllDataSaveSize", op->type == MOD_FLAG_STRING ? 8 + MOD_FLAG_TEXT : 8);
    return NULL;
}

int mod_patch_relative(const ModJson *v, int *mul, double *x) {
    if (!v || v->kind != J_OBJ || v->n != 1 || v->items[0]->kind != J_NUM) return 0;
    if (!strcmp(v->keys[0], "$add")) *mul = 0;
    else if (!strcmp(v->keys[0], "$mul")) *mul = 1;
    else return 0;
    *x = v->items[0]->num;
    return 1;
}

const char *mod_json_string(const ModJson *j, size_t *len) {
    if (!j || j->kind != J_STR) return NULL;
    if (len) *len = j->len;
    return j->s;
}

int mod_patch_json_kind(const ModJson *j) {
    if (!j) return MOD_PATCH_J_NULL;
    switch (j->kind) {
    case J_BOOL: return MOD_PATCH_J_BOOL;
    case J_NUM: return MOD_PATCH_J_NUM;
    case J_STR: return MOD_PATCH_J_STR;
    case J_ARR: return MOD_PATCH_J_ARR;
    case J_OBJ: return MOD_PATCH_J_OBJ;
    default: return MOD_PATCH_J_NULL;
    }
}
const ModJson *mod_patch_json_get(const ModJson *obj, const char *key) { return obj && obj->kind == J_OBJ ? member(obj, key) : NULL; }
int mod_patch_json_count(const ModJson *j) { return j && (j->kind == J_ARR || j->kind == J_OBJ) ? j->n : 0; }
const ModJson *mod_patch_json_at(const ModJson *j, int i) {
    return j && (j->kind == J_ARR || j->kind == J_OBJ) && i >= 0 && i < j->n ? j->items[i] : NULL;
}
const char *mod_patch_json_key(const ModJson *obj, int i) {
    return obj && obj->kind == J_OBJ && i >= 0 && i < obj->n ? obj->keys[i] : NULL;
}
int mod_patch_json_bool(const ModJson *j) { return j && j->kind == J_BOOL && j->b; }
double mod_patch_json_number(const ModJson *j, int *is_int) {
    if (is_int) *is_int = j && j->kind == J_NUM && j->is_int;
    return j && j->kind == J_NUM ? j->num : 0.0;
}

static const char *apply_op(Byml *doc, const ModPatch *p, const ModPatchOp *op) {
    switch (p->kind) {
    case MOD_PATCH_ROWS: return apply_row(doc, p, op);
    case MOD_PATCH_PLACEMENTS: return apply_place(doc, op);
    case MOD_PATCH_TEXTS: return "a text's op applies to a text archive, not to BYML";
    case MOD_PATCH_FLOW: return "a flow op applies to an event flow (BFEVFL), not to BYML";
    case MOD_PATCH_FLAGS: return apply_flag(doc, op);
    default: break;
    }
    if (!doc->root) return "the document is empty";
    return apply_at(doc->root, op->op, op->parts, op->nparts, op->value, op->type);
}

int mod_patch_apply(Byml *doc, const ModPatchUse *uses, int n, ModPatchFailed *failed, void *ctx) {
    int applied = 0;
    for (int u = 0; u < n; u++)
        for (int k = 0; k < uses[u].patch->nops; k++) {
            const char *why = apply_op(doc, uses[u].patch, &uses[u].patch->ops[k]);
            if (!why) applied++;
            else if (failed) failed(u, k, why, ctx);
        }
    return applied;
}
