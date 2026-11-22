/* A strict JSON reader: the rules are in host/mod_json.h. */
#include "mod_json.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const unsigned char *p, *start, *end;
    char *why;
    size_t cap;
    int failed;
    int members;   /* the most values in one array or object (MOD_JSON_MEMBERS, or the caller's: mod_json_parse_members) */
} Scan;

static ModJson *fail(Scan *s, const char *fmt, ...) {
    if (!s->failed && s->why && s->cap) {
        char msg[160];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(msg, sizeof msg, fmt, ap);
        va_end(ap);
        /* (where: the line and the column, counted in bytes) */
        int line = 1, col = 1;
        for (const unsigned char *q = s->start; q < s->p && q < s->end; q++) {
            if (*q == '\n') line++, col = 1;
            else col++;
        }
        snprintf(s->why, s->cap, "%s at line %d, column %d", msg, line, col);
    }
    s->failed = 1;
    return NULL;
}

static void space(Scan *s) {
    while (s->p < s->end && (*s->p == ' ' || *s->p == '\t' || *s->p == '\r' || *s->p == '\n')) s->p++;
}

/* A UTF-8 sequence's length at p, or 0 when it is not one (overlong, a surrogate, past U+10FFFF) */
static int utf8_len(const unsigned char *p, size_t left) {
    const unsigned c = p[0];
    if (c < 0x80) return 1;
    int n;
    unsigned v, min;
    if ((c & 0xE0) == 0xC0) n = 2, v = c & 0x1F, min = 0x80;
    else if ((c & 0xF0) == 0xE0) n = 3, v = c & 0x0F, min = 0x800;
    else if ((c & 0xF8) == 0xF0) n = 4, v = c & 0x07, min = 0x10000;
    else return 0;
    if ((size_t)n > left) return 0;
    for (int i = 1; i < n; i++) {
        if ((p[i] & 0xC0) != 0x80) return 0;
        v = v << 6 | (p[i] & 0x3F);
    }
    return v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF) ? 0 : n;
}

static int hex4(Scan *s, unsigned *v) {
    if (s->end - s->p < 4) return 0;
    *v = 0;
    for (int i = 0; i < 4; i++) {
        const unsigned char h = *s->p++;
        unsigned d;
        if (h >= '0' && h <= '9') d = h - '0';
        else if (h >= 'a' && h <= 'f') d = h - 'a' + 10u;
        else if (h >= 'A' && h <= 'F') d = h - 'A' + 10u;
        else return 0;
        *v = *v * 16 + d;
    }
    return 1;
}

/* At the opening quote: the decoded string (malloc'd), past its closing quote */
static char *string(Scan *s) {
    const unsigned char *q = ++s->p;
    while (q < s->end && *q != '"') q += *q == '\\' && q + 1 < s->end ? 2 : 1;
    char *out = (char *)malloc((size_t)(q - s->p) + 1), *o = out;   /* (never longer than its text) */
    if (!out) return (char *)fail(s, "out of memory");
    while (s->p < s->end && *s->p != '"') {
        const unsigned char c = *s->p;
        if (c < 0x20) return free(out), (char *)fail(s, "a control character in a string");
        if (c != '\\') {
            const int n = utf8_len(s->p, (size_t)(s->end - s->p));
            if (!n) return free(out), (char *)fail(s, "text that is not UTF-8");
            memcpy(o, s->p, (size_t)n);
            o += n, s->p += n;
            continue;
        }
        if (++s->p >= s->end) break;
        const unsigned char e = *s->p++;
        switch (e) {
        case '"': case '\\': case '/': *o++ = (char)e; break;
        case 'b': *o++ = '\b'; break;
        case 'f': *o++ = '\f'; break;
        case 'n': *o++ = '\n'; break;
        case 'r': *o++ = '\r'; break;
        case 't': *o++ = '\t'; break;
        case 'u': {
            unsigned v, lo;
            if (!hex4(s, &v)) return free(out), (char *)fail(s, "a bad \\u escape");
            if (v >= 0xDC00 && v <= 0xDFFF) return free(out), (char *)fail(s, "a lone surrogate");
            if (v >= 0xD800 && v <= 0xDBFF) {
                if (s->end - s->p < 6 || s->p[0] != '\\' || s->p[1] != 'u') return free(out), (char *)fail(s, "a lone surrogate");
                s->p += 2;
                if (!hex4(s, &lo) || lo < 0xDC00 || lo > 0xDFFF) return free(out), (char *)fail(s, "a lone surrogate");
                v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
            }
            if (!v) return free(out), (char *)fail(s, "\\u0000 in a string");
            if (v < 0x80) *o++ = (char)v;
            else if (v < 0x800) *o++ = (char)(0xC0 | v >> 6), *o++ = (char)(0x80 | (v & 0x3F));
            else if (v < 0x10000)
                *o++ = (char)(0xE0 | v >> 12), *o++ = (char)(0x80 | (v >> 6 & 0x3F)), *o++ = (char)(0x80 | (v & 0x3F));
            else
                *o++ = (char)(0xF0 | v >> 18), *o++ = (char)(0x80 | (v >> 12 & 0x3F)), *o++ = (char)(0x80 | (v >> 6 & 0x3F)),
                *o++ = (char)(0x80 | (v & 0x3F));
            break;
        }
        default: return free(out), (char *)fail(s, "a bad escape in a string");
        }
    }
    if (s->p >= s->end) return free(out), (char *)fail(s, "a string without its end");
    s->p++;
    *o = 0;
    return out;
}

static int digit(unsigned char c) { return c >= '0' && c <= '9'; }

static ModJson *value(Scan *s, int depth);

static int by_key(const void *x, const void *y) { return strcmp(*(const char *const *)x, *(const char *const *)y); }
/* A key an object has twice, found by sorting its keys (not by comparing each with every earlier one: a file of a hundred
   thousand keys took seconds that way), or NULL; (const char *)obj when out of memory */
static const char *duplicate_key(const ModJson *obj) {
    if (obj->count < 2) return NULL;
    const char **keys = (const char **)malloc((size_t)obj->count * sizeof *keys);
    if (!keys) return (const char *)obj;
    int n = 0;
    for (const ModJson *k = obj->child; k; k = k->next) keys[n++] = k->key;
    qsort(keys, (size_t)n, sizeof *keys, by_key);
    const char *twice = NULL;
    for (int i = 1; i < n && !twice; i++)
        if (!strcmp(keys[i - 1], keys[i])) twice = keys[i];
    free(keys);
    return twice;
}

static ModJson *node(Scan *s, ModJsonType type) {
    ModJson *v = (ModJson *)calloc(1, sizeof *v);
    if (!v) return fail(s, "out of memory");
    v->type = type;
    v->start = (size_t)(s->p - s->start);
    return v;
}

static ModJson *container(Scan *s, int depth) {
    const int object = *s->p == '{';
    const unsigned char close = object ? '}' : ']';
    if (depth >= MOD_JSON_DEPTH) return fail(s, "nested deeper than %d", MOD_JSON_DEPTH);
    ModJson *v = node(s, object ? MOD_JSON_OBJECT : MOD_JSON_ARRAY), **tail;
    if (!v) return NULL;
    tail = &v->child;
    s->p++;
    space(s);
    if (s->p < s->end && *s->p == close) {
        s->p++;
        v->end = (size_t)(s->p - s->start);
        return v;
    }
    for (;;) {
        char *key = NULL;
        if (object) {
            space(s);
            if (s->p >= s->end || *s->p != '"') return mod_json_free(v), fail(s, "an object's key that is not a string");
            if (!(key = string(s))) return mod_json_free(v), NULL;
            space(s);
            if (s->p >= s->end || *s->p != ':') return free(key), mod_json_free(v), fail(s, "no ':' after a key");
            s->p++;
        }
        ModJson *item = value(s, depth + 1);
        if (!item) return free(key), mod_json_free(v), NULL;
        item->key = key;
        *tail = item, tail = &item->next;
        if (++v->count > s->members) return mod_json_free(v), fail(s, "more than %d values in one %s", s->members, object ? "object" : "array");
        space(s);
        if (s->p < s->end && *s->p == ',') {
            s->p++;
            continue;
        }
        if (s->p < s->end && *s->p == close) {
            s->p++;
            v->end = (size_t)(s->p - s->start);
            const char *twice = object ? duplicate_key(v) : NULL;
            if (twice == (const char *)v) return mod_json_free(v), fail(s, "out of memory");
            if (twice) {
                fail(s, "the key \"%.60s\" twice in one object", twice);
                return mod_json_free(v), NULL;
            }
            return v;
        }
        return mod_json_free(v), fail(s, object ? "no ',' or '}' in an object" : "no ',' or ']' in an array");
    }
}

static ModJson *value(Scan *s, int depth) {
    space(s);
    if (s->p >= s->end) return fail(s, "the text ends early");
    const unsigned char c = *s->p;
    if (c == '{' || c == '[') return container(s, depth);
    if (c == '"') {
        ModJson *v = node(s, MOD_JSON_STRING);
        if (!v) return NULL;
        if (!(v->str = string(s))) return free(v), NULL;
        v->end = (size_t)(s->p - s->start);
        return v;
    }
    if (c == '-' || digit(c)) {
        /* -? (0 | [1-9][0-9]*) (. [0-9]+)? ([eE] [+-]? [0-9]+)? */
        const unsigned char *q = s->p;
        if (*q == '-') q++;
        if (q >= s->end || !digit(*q)) return fail(s, "a bad number");
        if (*q == '0') q++;
        else
            while (q < s->end && digit(*q)) q++;
        if (q < s->end && *q == '.') {
            if (++q >= s->end || !digit(*q)) return fail(s, "a bad number");
            while (q < s->end && digit(*q)) q++;
        }
        if (q < s->end && (*q == 'e' || *q == 'E')) {
            q++;
            if (q < s->end && (*q == '+' || *q == '-')) q++;
            if (q >= s->end || !digit(*q)) return fail(s, "a bad number");
            while (q < s->end && digit(*q)) q++;
        }
        char tmp[64];
        if ((size_t)(q - s->p) >= sizeof tmp) return fail(s, "a number too long");
        memcpy(tmp, s->p, (size_t)(q - s->p));
        tmp[q - s->p] = 0;
        ModJson *v = node(s, MOD_JSON_NUMBER);
        if (!v) return NULL;
        v->num = strtod(tmp, NULL);
        if (!isfinite(v->num)) return free(v), fail(s, "a number too large");
        s->p = q;
        v->end = (size_t)(s->p - s->start);
        return v;
    }
    static const struct { const char *word; ModJsonType type; } words[] = {
        {"true", MOD_JSON_TRUE}, {"false", MOD_JSON_FALSE}, {"null", MOD_JSON_NULL}};
    for (int i = 0; i < 3; i++) {
        const size_t n = strlen(words[i].word);
        if ((size_t)(s->end - s->p) >= n && !memcmp(s->p, words[i].word, n)) {
            ModJson *v = node(s, words[i].type);
            if (!v) return NULL;
            s->p += n;
            v->end = (size_t)(s->p - s->start);
            return v;
        }
    }
    return fail(s, "not JSON");
}

ModJson *mod_json_parse(const char *text, size_t len, char *why, size_t cap) {
    return mod_json_parse_members(text, len, MOD_JSON_MEMBERS, why, cap);
}

ModJson *mod_json_parse_members(const char *text, size_t len, int members, char *why, size_t cap) {
    Scan s = {(const unsigned char *)text, (const unsigned char *)text, (const unsigned char *)text + len, why, cap, 0,
              members > 0 ? members : MOD_JSON_MEMBERS};
    if (len > MOD_JSON_MAX) return fail(&s, "a file larger than %d bytes", MOD_JSON_MAX);
    if (len >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3)) s.p += 3;
    ModJson *root = value(&s, 0);
    if (!root) return NULL;
    space(&s);
    if (s.p != s.end) {
        mod_json_free(root);
        return fail(&s, "text after the value");
    }
    return root;
}

void mod_json_free(ModJson *v) {
    while (v) {
        ModJson *next = v->next;
        mod_json_free(v->child);
        free(v->key);
        free(v->str);
        free(v);
        v = next;
    }
}

const ModJson *mod_json_get(const ModJson *obj, const char *key) {
    if (!obj || obj->type != MOD_JSON_OBJECT) return NULL;
    for (const ModJson *v = obj->child; v; v = v->next)
        if (!strcmp(v->key, key)) return v;
    return NULL;
}
