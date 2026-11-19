/* (longshot) A strict JSON check that also says what a document's top-level object holds: each key as it means (escapes
   decoded, so "cmd" is "cmd"), and its value's kind and text. For the checks that must not be fooled by a second key
   or another spelling of one: the broker's Discord frames (host/broker_frame.h) and the sandbox's look at a mod's mod.json
   (host/sandbox_plan.h). Plain C, no allocation: tests/test_broker_frame.py gives it hostile documents.

   json_top(text, n, keys, cap): the number of top-level keys (keys[] the first cap of them), or -1 when the text is not one
   JSON object (RFC 8259: anything after it but white space, a control character in a string, a bad escape, a lone
   surrogate, nesting deeper than JSON_KEYS_DEPTH, a number with a leading zero...). A key longer than JSON_KEY_MAX bytes
   decoded is kept cut, with its long flag set, so it never equals a short one. */
#pragma once

#include <stddef.h>
#include <string.h>

#define JSON_KEY_MAX 64
#define JSON_KEYS_DEPTH 32

enum { JSON_STRING = 1, JSON_NUMBER, JSON_OBJECT, JSON_ARRAY, JSON_TRUE, JSON_FALSE, JSON_NULL };
typedef struct {
    char key[JSON_KEY_MAX + 1];
    int long_key;
    int kind;                  /* JSON_* of the value */
    const char *value;         /* the value's text in the document (a string with its quotes) */
    size_t value_len;
    char text[JSON_KEY_MAX + 1];   /* a string value decoded (cut at JSON_KEY_MAX; text_long set then) */
    int text_long;
} JsonKey;

typedef struct { const char *p, *end; } JsonScan;

static inline void json_ws(JsonScan *s) {
    while (s->p < s->end && (*s->p == ' ' || *s->p == '\t' || *s->p == '\n' || *s->p == '\r')) s->p++;
}
static inline int json_hex4(const char *p, unsigned *v) {
    *v = 0;
    for (int i = 0; i < 4; i++) {
        const char c = p[i];
        *v <<= 4;
        if (c >= '0' && c <= '9') *v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') *v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') *v |= (unsigned)(c - 'A' + 10);
        else return 0;
    }
    return 1;
}
/* a string at s->p (its opening quote), decoded into out (cap bytes and a NUL; *cut when longer): 1, or 0 not a string */
static inline int json_string(JsonScan *s, char *out, size_t cap, int *cut) {
    size_t n = 0;
    if (cut) *cut = 0;
    if (s->p >= s->end || *s->p != '"') return 0;
    s->p++;
    for (;;) {
        if (s->p >= s->end) return 0;
        unsigned char c = (unsigned char)*s->p++;
        unsigned cp;
        if (c == '"') break;
        if (c < 0x20) return 0;
        if (c != '\\') {   /* (a UTF-8 byte, copied as it is) */
            if (out && n < cap) out[n] = (char)c;
            n++;
            continue;
        }
        if (s->p >= s->end) return 0;
        c = (unsigned char)*s->p++;
        switch (c) {
        case '"': case '\\': case '/': cp = c; break;
        case 'b': cp = 8; break;
        case 'f': cp = 12; break;
        case 'n': cp = 10; break;
        case 'r': cp = 13; break;
        case 't': cp = 9; break;
        case 'u':
            if (s->end - s->p < 4 || !json_hex4(s->p, &cp)) return 0;
            s->p += 4;
            if (cp >= 0xDC00 && cp <= 0xDFFF) return 0;   /* (a low surrogate first) */
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                unsigned lo;
                if (s->end - s->p < 6 || s->p[0] != '\\' || s->p[1] != 'u' || !json_hex4(s->p + 2, &lo) || lo < 0xDC00 || lo > 0xDFFF)
                    return 0;
                s->p += 6;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            }
            break;
        default: return 0;
        }
        char u[4];
        int k = 0;
        if (cp < 0x80) u[k++] = (char)cp;
        else if (cp < 0x800) u[k++] = (char)(0xC0 | cp >> 6), u[k++] = (char)(0x80 | (cp & 63));
        else if (cp < 0x10000) u[k++] = (char)(0xE0 | cp >> 12), u[k++] = (char)(0x80 | ((cp >> 6) & 63)), u[k++] = (char)(0x80 | (cp & 63));
        else u[k++] = (char)(0xF0 | cp >> 18), u[k++] = (char)(0x80 | ((cp >> 12) & 63)), u[k++] = (char)(0x80 | ((cp >> 6) & 63)), u[k++] = (char)(0x80 | (cp & 63));
        for (int i = 0; i < k; i++, n++)
            if (out && n < cap) out[n] = u[i];
    }
    if (out) out[n < cap ? n : cap] = 0;
    if (cut) *cut = n > cap;
    return 1;
}
static inline int json_value(JsonScan *s, int depth, int *kind);
static inline int json_number(JsonScan *s) {
    const char *p = s->p;
    if (p < s->end && *p == '-') p++;
    if (p >= s->end) return 0;
    if (*p == '0') p++;
    else if (*p >= '1' && *p <= '9') while (p < s->end && *p >= '0' && *p <= '9') p++;
    else return 0;
    if (p < s->end && *p == '.') {
        p++;
        if (p >= s->end || *p < '0' || *p > '9') return 0;
        while (p < s->end && *p >= '0' && *p <= '9') p++;
    }
    if (p < s->end && (*p == 'e' || *p == 'E')) {
        p++;
        if (p < s->end && (*p == '+' || *p == '-')) p++;
        if (p >= s->end || *p < '0' || *p > '9') return 0;
        while (p < s->end && *p >= '0' && *p <= '9') p++;
    }
    s->p = p;
    return 1;
}
static inline int json_word(JsonScan *s, const char *w) {
    const size_t n = strlen(w);
    if ((size_t)(s->end - s->p) < n || memcmp(s->p, w, n)) return 0;
    s->p += n;
    return 1;
}
static inline int json_value(JsonScan *s, int depth, int *kind) {
    json_ws(s);
    if (s->p >= s->end || depth > JSON_KEYS_DEPTH) return 0;
    const char c = *s->p;
    if (c == '"') return *kind = JSON_STRING, json_string(s, NULL, 0, NULL);
    if (c == 't') return *kind = JSON_TRUE, json_word(s, "true");
    if (c == 'f') return *kind = JSON_FALSE, json_word(s, "false");
    if (c == 'n') return *kind = JSON_NULL, json_word(s, "null");
    if (c == '[' || c == '{') {
        const int object = c == '{';
        *kind = object ? JSON_OBJECT : JSON_ARRAY;
        s->p++;
        json_ws(s);
        if (s->p < s->end && *s->p == (object ? '}' : ']')) return s->p++, 1;
        for (;;) {
            int k;
            if (object) {
                json_ws(s);
                if (!json_string(s, NULL, 0, NULL)) return 0;
                json_ws(s);
                if (s->p >= s->end || *s->p != ':') return 0;
                s->p++;
            }
            if (!json_value(s, depth + 1, &k)) return 0;
            json_ws(s);
            if (s->p >= s->end) return 0;
            if (*s->p == ',') { s->p++; continue; }
            if (*s->p == (object ? '}' : ']')) return s->p++, 1;
            return 0;
        }
    }
    return *kind = JSON_NUMBER, json_number(s);
}

static inline int json_top(const char *text, size_t n, JsonKey *keys, int cap) {
    JsonScan s = {text, text + n};
    if (n >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) s.p += 3;
    json_ws(&s);
    if (s.p >= s.end || *s.p != '{') return -1;
    s.p++;
    int count = 0;
    json_ws(&s);
    if (s.p < s.end && *s.p == '}') {
        s.p++;
    } else {
        for (;;) {
            JsonKey tmp, *k = count < cap ? &keys[count] : &tmp;
            memset(k, 0, sizeof *k);
            json_ws(&s);
            if (!json_string(&s, k->key, JSON_KEY_MAX, &k->long_key)) return -1;
            json_ws(&s);
            if (s.p >= s.end || *s.p != ':') return -1;
            s.p++;
            json_ws(&s);
            k->value = s.p;
            if (s.p < s.end && *s.p == '"') {
                JsonScan v = s;
                if (!json_string(&v, k->text, JSON_KEY_MAX, &k->text_long)) return -1;
            }
            if (!json_value(&s, 1, &k->kind)) return -1;
            k->value_len = (size_t)(s.p - k->value);
            count++;
            json_ws(&s);
            if (s.p >= s.end) return -1;
            if (*s.p == ',') { s.p++; continue; }
            if (*s.p == '}') { s.p++; break; }
            return -1;
        }
    }
    json_ws(&s);
    return s.p == s.end ? count : -1;
}
/* how many top-level keys are key (decoded): -1 not a JSON object */
static inline int json_key_count(const char *text, size_t n, const char *key, JsonKey *keys, int cap, int *first) {
    const int k = json_top(text, n, keys, cap);
    if (k < 0) return -1;
    int c = 0;
    if (first) *first = -1;
    for (int i = 0; i < k && i < cap; i++)
        if (!keys[i].long_key && !strcmp(keys[i].key, key)) {
            if (first && *first < 0) *first = i;
            c++;
        }
    return k > cap ? -1 : c;   /* (more keys than looked at: a hidden one could be anywhere) */
}
