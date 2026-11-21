/* (longshot) AINB behaviour trees read, shown and changed in place: host/mod_ainb.h has the format and the rules. */
#include "mod_ainb.h"
#include "mod_ainb_add.h"
#include "mod_json.h"
#include "restbl.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int say(char *why, size_t cap, const char *fmt, ...) {
    if (why && cap) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(why, cap, fmt, ap);
        va_end(ap);
    }
    return 0;
}

enum { HEADER = 0x74, COMMAND = 0x18, NODE = 0x3C, BODY = 0xA4, TYPES = 6, LINK_TYPES = 10, SLOTS = 7 };
static const char *const ptype[TYPES] = {"int", "bool", "float", "string", "vec3", "userdefined"};
static const unsigned imm_size[TYPES] = {12, 12, 12, 12, 20, 12}, in_size[TYPES] = {16, 16, 16, 16, 24, 20},
                      out_size[TYPES] = {4, 4, 4, 4, 4, 8};
static const char *const slot_name[SLOTS] = {"string", "int", "", "float", "bool", "vec3", "userdefined"};
static const unsigned slot_size[SLOTS] = {4, 4, 4, 4, 4, 12, 0};

struct ModAinb {
    uint8_t *b;
    size_t n, cap;
    uint32_t pool, nodes_at, ncmd, nnodes;
    size_t grown;
    uint16_t *roots;       /* each command's root as read: what {"command": n} names */
    uint8_t *touched;      /* the nodes a change named (a tree that gained nodes checks the others are as they were) */
    int bb_changed;
    const char (*ids)[32]; /* (a tree that gained nodes) their ids, nodes id_base + k */
    int nids;
    uint32_t id_base;
};

static int fits(const ModAinb *a, size_t o, size_t len) { return o <= a->n && len <= a->n - o; }
static uint32_t u32(const ModAinb *a, size_t o) {
    if (!fits(a, o, 4)) return 0;
    return (uint32_t)a->b[o] | (uint32_t)a->b[o + 1] << 8 | (uint32_t)a->b[o + 2] << 16 | (uint32_t)a->b[o + 3] << 24;
}
static uint16_t u16(const ModAinb *a, size_t o) { return fits(a, o, 2) ? (uint16_t)(a->b[o] | a->b[o + 1] << 8) : 0; }
static void put32(ModAinb *a, size_t o, uint32_t v) {
    if (!fits(a, o, 4)) return;
    for (int i = 0; i < 4; i++) a->b[o + (size_t)i] = (uint8_t)(v >> (8 * i));
}
/* the string at pool offset off, NULL when it is not one */
static const char *str_at(const ModAinb *a, uint32_t off) {
    const size_t at = (size_t)a->pool + off;
    if (at >= a->n) return NULL;
    return memchr(a->b + at, 0, a->n - at) ? (const char *)a->b + at : NULL;
}

static size_t node_at(const ModAinb *a, uint32_t i) { return (size_t)a->nodes_at + (size_t)NODE * i; }
static size_t body_of(const ModAinb *a, uint32_t i) {
    const uint32_t b = u32(a, node_at(a, i) + 0x14);
    return fits(a, b, BODY) ? b : 0;
}

ModAinb *mod_ainb_read(const uint8_t *data, size_t n, char *why, size_t why_cap) {
    if (n < HEADER || memcmp(data, "AIB ", 4)) return say(why, why_cap, "not an AINB file"), NULL;
    ModAinb *a = (ModAinb *)calloc(1, sizeof *a);
    if (!a || n > MOD_AINB_MAX || !(a->b = (uint8_t *)malloc(n))) {
        free(a);
        return say(why, why_cap, "too large, or out of memory"), NULL;
    }
    memcpy(a->b, data, n);
    a->n = a->cap = n;
    const char *bad = NULL;
    if (u32(a, 4) != MOD_AINB_VERSION) bad = "a version this does not read (0x408 only)";
    a->ncmd = u32(a, 0x0C), a->nnodes = u32(a, 0x10), a->pool = u32(a, 0x24);
    a->nodes_at = HEADER + COMMAND * a->ncmd;
    if (!bad && (a->ncmd > 4096 || a->nnodes > 65535 || !fits(a, a->nodes_at, (size_t)NODE * a->nnodes)))
        bad = "its commands or nodes run past its end";
    if (!bad && (a->pool >= n || a->b[n - 1] != 0)) bad = "its string pool is not at its end";
    for (uint32_t i = 0; !bad && i < a->nnodes; i++) {
        if (u16(a, node_at(a, i) + 2) != i) bad = "a node's index is not its place";
        else if (!body_of(a, i)) bad = "a node's body is outside the file";
        else if (!str_at(a, u32(a, node_at(a, i) + 8))) bad = "a node's name is not a string of the pool";
    }
    if (!bad && !str_at(a, u32(a, 8))) bad = "its name is not a string of the pool";
    if (!bad && (!(a->roots = (uint16_t *)calloc(a->ncmd + 1, sizeof *a->roots)) || !(a->touched = (uint8_t *)calloc(a->nnodes + 1, 1))))
        bad = "out of memory";
    for (uint32_t c = 0; !bad && c < a->ncmd; c++) a->roots[c] = u16(a, HEADER + (size_t)COMMAND * c + 0x14);
    if (bad) {
        mod_ainb_free(a);
        return say(why, why_cap, "%s", bad), NULL;
    }
    return a;
}

void mod_ainb_free(ModAinb *a) {
    if (!a) return;
    free(a->roots), free(a->touched);
    free(a->b);
    free(a);
}

int mod_ainb_node_count(const ModAinb *a) { return a ? (int)a->nnodes : 0; }
const char *mod_ainb_node_name(const ModAinb *a, int i) {
    return a && i >= 0 && (uint32_t)i < a->nnodes ? str_at(a, u32(a, node_at(a, (uint32_t)i) + 8)) : NULL;
}
int mod_ainb_node_type(const ModAinb *a, int i) {
    return a && i >= 0 && (uint32_t)i < a->nnodes ? u16(a, node_at(a, (uint32_t)i)) : -1;
}
const uint8_t *mod_ainb_bytes(const ModAinb *a, size_t *n) {
    *n = a->n;
    return a->b;
}

/* ---- strings: one found in the pool, or appended to it (the pool is the file's last section) */
static int64_t string_of(ModAinb *a, const char *s) {
    const size_t sl = strlen(s);
    for (size_t at = a->pool; at < a->n;) {
        const size_t len = strlen((const char *)a->b + at);
        if (len == sl && !memcmp(a->b + at, s, sl)) return (int64_t)(at - a->pool);
        at += len + 1;
    }
    if (a->grown + sl + 1 > MOD_AINB_GROW) return -1;
    if (a->n + sl + 1 > a->cap) {
        const size_t cap = (a->n + sl + 1) * 2;
        uint8_t *g = (uint8_t *)realloc(a->b, cap);
        if (!g) return -1;
        a->b = g, a->cap = cap;
    }
    const size_t at = a->n;
    memcpy(a->b + at, s, sl + 1);
    a->n += sl + 1, a->grown += sl + 1;
    return (int64_t)(at - a->pool);
}

int mod_ainb_rename(ModAinb *a, const char *name) {
    const int64_t s = string_of(a, name);
    if (s < 0) return 0;
    put32(a, 8, (uint32_t)s);
    return 1;
}

/* ---- the parameter arrays */
/* node i's (first, count) of a body pair at body + at */
static void pair(const ModAinb *a, uint32_t i, size_t at, uint32_t *first, uint32_t *count) {
    const size_t b = body_of(a, i);
    *first = u32(a, b + at), *count = u32(a, b + at + 4);
    if (*count > 65535) *count = 0;
}
static size_t imm_entry(const ModAinb *a, int t, uint32_t k) {
    const size_t at = (size_t)u32(a, u32(a, 0x2C) + 4 * (size_t)t) + (size_t)imm_size[t] * k;
    return fits(a, at, imm_size[t]) ? at : 0;
}
static size_t io_entry(const ModAinb *a, int j, uint32_t k) {   /* (j: 2t an input, 2t + 1 an output) */
    const unsigned sz = j & 1 ? out_size[j / 2] : in_size[j / 2];
    const size_t at = (size_t)u32(a, u32(a, 0x34) + 4 * (size_t)j) + (size_t)sz * k;
    return fits(a, at, sz) ? at : 0;
}

/* ---- JSON out */
typedef struct { char *p; size_t n, cap; int bad; } Buf;
static void put(Buf *b, const char *s, size_t n) {
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 8192;
        while (cap < b->n + n + 1) cap *= 2;
        char *g = (char *)realloc(b->p, cap);
        if (!g) {
            b->bad = 1;
            return;
        }
        b->p = g, b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void puts_(Buf *b, const char *s) { put(b, s, strlen(s)); }
static void putf(Buf *b, const char *fmt, ...) {
    char t[256];
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    if (k > 0) put(b, t, (size_t)k < sizeof t ? (size_t)k : sizeof t - 1);
}
static void put_str(Buf *b, const char *s) {
    puts_(b, "\"");
    for (; s && *s; s++) {
        const unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') putf(b, "\\%c", c);
        else if (c < 0x20) putf(b, "\\u%04x", c);
        else put(b, s, 1);
    }
    puts_(b, "\"");
}
static float f32_at(const ModAinb *a, size_t o) {
    const uint32_t v = u32(a, o);
    float f;
    memcpy(&f, &v, 4);
    return f;
}
static void put_float(Buf *b, float f) {   /* (9 digits: the same float read back; NaN and the infinities null) */
    if (isfinite(f)) putf(b, "%.9g", (double)f);
    else puts_(b, "null");
}
static void put_value(Buf *b, const ModAinb *a, int t, size_t at) {
    switch (t) {
    case 0: putf(b, "%d", (int32_t)u32(a, at)); break;
    case 1: puts_(b, u32(a, at) ? "true" : "false"); break;
    case 2: put_float(b, f32_at(a, at)); break;
    case 3: put_str(b, str_at(a, u32(a, at))); break;
    case 4:
        puts_(b, "[");
        for (int i = 0; i < 3; i++) puts_(b, i ? ", " : ""), put_float(b, f32_at(a, at + 4 * (size_t)i));
        puts_(b, "]");
        break;
    default: puts_(b, "null");
    }
}

char *mod_ainb_json(const ModAinb *a, size_t *len) {
    Buf b = {0};
    putf(&b, "{\"version\": %u, \"name\": ", (unsigned)u32(a, 4));
    put_str(&b, str_at(a, u32(a, 8)));
    puts_(&b, ", \"category\": ");
    put_str(&b, str_at(a, u32(a, 0x60)));
    puts_(&b, ", \"commands\": [");
    for (uint32_t c = 0; c < a->ncmd; c++) {
        const size_t at = HEADER + (size_t)COMMAND * c;
        puts_(&b, c ? ", {\"name\": " : "{\"name\": ");
        put_str(&b, str_at(a, u32(a, at)));
        putf(&b, ", \"root\": %u}", (unsigned)u16(a, at + 0x14));
    }
    puts_(&b, "],\n \"nodes\": [");
    for (uint32_t i = 0; i < a->nnodes; i++) {
        const size_t nd = node_at(a, i), body = body_of(a, i);
        putf(&b, "%s\n  {\"index\": %u, \"type\": %u, \"name\": ", i ? "," : "", (unsigned)i, (unsigned)u16(a, nd));
        put_str(&b, str_at(a, u32(a, nd + 8)));
        putf(&b, ", \"flags\": %u, \"params\": [", (unsigned)a->b[nd + 6]);
        int any = 0;
        for (int t = 0; t < TYPES; t++) {
            uint32_t first, count;
            pair(a, i, 8 * (size_t)t, &first, &count);
            for (uint32_t k = 0; k < count; k++) {
                const size_t e = imm_entry(a, t, first + k);
                if (!e) continue;
                putf(&b, "%s{\"type\": \"%s\", \"name\": ", any++ ? ", " : "", ptype[t]);
                put_str(&b, str_at(a, u32(a, e)));
                if (t == 5) {
                    puts_(&b, ", \"class\": "), put_str(&b, str_at(a, u32(a, e + 4)));
                    putf(&b, ", \"flags\": %u}", (unsigned)u32(a, e + 8));
                } else {
                    putf(&b, ", \"flags\": %u, \"value\": ", (unsigned)u32(a, e + 4));
                    put_value(&b, a, t, e + 8);
                    puts_(&b, "}");
                }
            }
        }
        puts_(&b, "], \"inputs\": [");
        any = 0;
        for (int t = 0; t < TYPES; t++) {
            uint32_t first, count;
            pair(a, i, 0x30 + 16 * (size_t)t, &first, &count);
            for (uint32_t k = 0; k < count; k++) {
                const size_t e = io_entry(a, 2 * t, first + k);
                if (!e) continue;
                const size_t src = t == 5 ? e + 8 : e + 4;
                putf(&b, "%s{\"type\": \"%s\", \"name\": ", any++ ? ", " : "", ptype[t]);
                put_str(&b, str_at(a, u32(a, e)));
                putf(&b, ", \"from\": %d, \"output\": %d, \"flags\": %u", (int16_t)u16(a, src), (int16_t)u16(a, src + 2),
                     (unsigned)u32(a, src + 4));
                if (t != 5) puts_(&b, ", \"value\": "), put_value(&b, a, t, e + 12);
                puts_(&b, "}");
            }
        }
        puts_(&b, "], \"outputs\": [");
        any = 0;
        for (int t = 0; t < TYPES; t++) {
            uint32_t first, count;
            pair(a, i, 0x30 + 16 * (size_t)t + 8, &first, &count);
            for (uint32_t k = 0; k < count; k++) {
                const size_t e = io_entry(a, 2 * t + 1, first + k);
                if (!e) continue;
                putf(&b, "%s{\"type\": \"%s\", \"name\": ", any++ ? ", " : "", ptype[t]);
                put_str(&b, str_at(a, u32(a, e) & 0x7FFFFFFFu));
                puts_(&b, "}");
            }
        }
        puts_(&b, "], \"links\": [");
        any = 0;
        for (int lt = 0; lt < LINK_TYPES && body; lt++) {
            const unsigned count = a->b[body + 0x90 + 2 * (size_t)lt], first = a->b[body + 0x91 + 2 * (size_t)lt];
            for (unsigned k = 0; k < count; k++) {
                const size_t e = u32(a, body + BODY + 4 * (size_t)(first + k));
                if (!fits(a, e, 8)) continue;
                putf(&b, "%s{\"type\": %d, \"to\": %u", any++ ? ", " : "", lt, (unsigned)u32(a, e));
                if (lt != 3) puts_(&b, ", \"name\": "), put_str(&b, str_at(a, u32(a, e + 4)));
                puts_(&b, "}");
            }
        }
        puts_(&b, "]}");
    }
    puts_(&b, "],\n \"blackboard\": [");
    const size_t g = u32(a, 0x20);
    uint32_t total = 0;
    for (int s = 0; s < SLOTS; s++) total += u16(a, g + 8 * (size_t)s);
    int any = 0;
    for (int s = 0; s < SLOTS; s++) {
        const uint32_t count = u16(a, g + 8 * (size_t)s), first = u16(a, g + 8 * (size_t)s + 2), voff = u16(a, g + 8 * (size_t)s + 4);
        for (uint32_t k = 0; k < count; k++) {
            putf(&b, "%s\n  {\"type\": \"%s\", \"name\": ", any++ ? "," : "", slot_name[s]);
            put_str(&b, str_at(a, u32(a, g + 0x38 + 8 * (size_t)(first + k)) & 0x3FFFFFu));
            if (slot_size[s]) {
                static const int as_type[SLOTS] = {3, 0, -1, 2, 1, 4, -1};
                puts_(&b, ", \"value\": ");
                put_value(&b, a, as_type[s], g + 0x38 + 8 * (size_t)total + voff + (size_t)slot_size[s] * k);
            }
            puts_(&b, "}");
        }
    }
    puts_(&b, "]}\n");
    if (b.bad) return free(b.p), NULL;
    if (len) *len = b.n;
    return b.p;
}

/* ---- changes */
static const char *jstr(const ModJson *o, const char *k) {
    const ModJson *v = mod_json_get(o, k);
    return v && v->type == MOD_JSON_STRING ? v->str : NULL;
}

static int64_t command_ref(const ModAinb *a, const ModJson *v);
/* a node by its index or its name (one node of that name), a new node's id (a tree that gained nodes), or {"command": n}
   (the node command n, its index or its name, starts at in the file read): its index, or -1 with why */
static int64_t node_ref(const ModAinb *a, const ModJson *v, const char *what, char *why, size_t cap) {
    if (v && v->type == MOD_JSON_NUMBER) {
        if (v->num >= 0 && v->num < a->nnodes && v->num == (double)(uint32_t)v->num) return (int64_t)v->num;
        return say(why, cap, "%s: the tree has no node %.0f (it has %u)", what, v->num, (unsigned)a->nnodes), -1;
    }
    if (v && v->type == MOD_JSON_OBJECT) {
        const int64_t c = command_ref(a, mod_json_get(v, "command"));
        if (c < 0 || v->count != 1)
            return say(why, cap, "%s: {\"command\": ...} names one of the tree's %u commands, by its index or name", what, (unsigned)a->ncmd), -1;
        if (a->roots[c] >= a->nnodes) return say(why, cap, "%s: command %d starts at no node", what, (int)c), -1;
        return a->roots[c];
    }
    if (!v || v->type != MOD_JSON_STRING || !*v->str) return say(why, cap, "%s: a node is its index or its name", what), -1;
    for (int k = 0; k < a->nids; k++)
        if (!strcmp(a->ids[k], v->str)) return (int64_t)a->id_base + k;
    int64_t at = -1;
    for (uint32_t i = 0; i < a->nnodes; i++) {
        const char *nm = mod_ainb_node_name(a, (int)i);
        if (!nm || strcmp(nm, v->str)) continue;
        if (at >= 0) return say(why, cap, "%s: the tree has several nodes %s: name one by its index", what, v->str), -1;
        at = i;
    }
    if (at < 0) say(why, cap, "%s: the tree has no node %.80s", what, v->str);
    return at;
}

/* a command by its index or its name: its index, -1 none */
static int64_t command_ref(const ModAinb *a, const ModJson *v) {
    if (v && v->type == MOD_JSON_NUMBER) return v->num >= 0 && v->num < a->ncmd && v->num == (double)(uint32_t)v->num ? (int64_t)v->num : -1;
    for (uint32_t c = 0; v && v->type == MOD_JSON_STRING && c < a->ncmd; c++) {
        const char *nm = str_at(a, u32(a, HEADER + (size_t)COMMAND * c));
        if (nm && !strcmp(nm, v->str)) return c;
    }
    return -1;
}

/* value v written at o as type t (0 int ... 4 vec3): 1, or 0 with why */
static int write_value(ModAinb *a, int t, size_t o, const ModJson *v, const char *what, char *why, size_t cap) {
    if (!v) return say(why, cap, "%s has no \"value\"", what);
    if (t == 0) {
        if (v->type != MOD_JSON_NUMBER || v->num != (double)(int32_t)v->num) return say(why, cap, "%s is an int: a whole number of 32 bits", what);
        put32(a, o, (uint32_t)(int32_t)v->num);
    } else if (t == 1) {
        if (v->type != MOD_JSON_TRUE && v->type != MOD_JSON_FALSE) return say(why, cap, "%s is a bool: true or false", what);
        put32(a, o, v->type == MOD_JSON_TRUE);
    } else if (t == 2) {
        if (v->type != MOD_JSON_NUMBER || v->num > 3.4e38 || v->num < -3.4e38) return say(why, cap, "%s is a float: a number", what);
        const float f = (float)v->num;
        uint32_t w;
        memcpy(&w, &f, 4);
        put32(a, o, w);
    } else if (t == 3) {
        if (v->type != MOD_JSON_STRING || strlen(v->str) > 1023) return say(why, cap, "%s is a string (at most 1023 bytes)", what);
        const int64_t s = string_of(a, v->str);
        if (s < 0) return say(why, cap, "%s: the file would grow too much", what);
        put32(a, o, (uint32_t)s);
    } else if (t == 4) {
        if (v->type != MOD_JSON_ARRAY || v->count != 3) return say(why, cap, "%s is a vec3: [x, y, z]", what);
        size_t at = o;
        for (const ModJson *m = v->child; m; m = m->next, at += 4) {
            if (m->type != MOD_JSON_NUMBER) return say(why, cap, "%s is a vec3: [x, y, z] of numbers", what);
            const float f = (float)m->num;
            uint32_t w;
            memcpy(&w, &f, 4);
            put32(a, at, w);
        }
    } else {
        return say(why, cap, "%s is a user-defined value (a pointer): its value is not data", what);
    }
    return 1;
}

static int change_param(ModAinb *a, const ModJson *o, int input, char *why, size_t cap) {
    const char *what = input ? "input" : "param";
    const int64_t i = node_ref(a, mod_json_get(o, "node"), what, why, cap);
    const char *name = jstr(o, "name");
    if (i < 0) return 0;
    if (!name) return say(why, cap, "%s: \"name\" is the parameter's name", what);
    for (int t = 0; t < TYPES; t++) {
        uint32_t first, count;
        pair(a, (uint32_t)i, input ? 0x30 + 16 * (size_t)t : 8 * (size_t)t, &first, &count);
        for (uint32_t k = 0; k < count; k++) {
            const size_t e = input ? io_entry(a, 2 * t, first + k) : imm_entry(a, t, first + k);
            const char *nm = e ? str_at(a, u32(a, e)) : NULL;
            if (!nm || strcmp(nm, name)) continue;
            char w[200];
            snprintf(w, sizeof w, "node %u's %s %s", (unsigned)i, what, name);
            if (t == 5) return say(why, cap, "%s is a user-defined value (a pointer): its value is not data", w);
            const uint32_t flags = u32(a, input ? e + 8 : e + 4);
            if (flags & 0x80000000u)
                return say(why, cap, "%s is %s: change its source, not its value", w,
                           (flags >> 24) == 0xC2 ? "an expression's result" : "bound to the blackboard");
            if (input && (int16_t)u16(a, e + 4) != -1)
                return say(why, cap, "%s is fed by another node (%d): its value is not used", w, (int16_t)u16(a, e + 4));
            a->touched[i] = 1;
            return write_value(a, t, input ? e + 12 : e + 8, mod_json_get(o, "value"), w, why, cap);
        }
    }
    return say(why, cap, "%s: node %u has no %s %.80s", what, (unsigned)i, input ? "input" : "parameter", name);
}

static int change_blackboard(ModAinb *a, const ModJson *o, char *why, size_t cap) {
    const char *name = jstr(o, "name");
    if (!name) return say(why, cap, "blackboard: \"name\" is the entry's name");
    const size_t g = u32(a, 0x20);
    uint32_t total = 0;
    for (int s = 0; s < SLOTS; s++) total += u16(a, g + 8 * (size_t)s);
    static const int as_type[SLOTS] = {3, 0, -1, 2, 1, 4, -1};
    for (int s = 0; s < SLOTS; s++) {
        const uint32_t count = u16(a, g + 8 * (size_t)s), first = u16(a, g + 8 * (size_t)s + 2), voff = u16(a, g + 8 * (size_t)s + 4);
        for (uint32_t k = 0; k < count; k++) {
            const char *nm = str_at(a, u32(a, g + 0x38 + 8 * (size_t)(first + k)) & 0x3FFFFFu);
            if (!nm || strcmp(nm, name)) continue;
            char w[200];
            snprintf(w, sizeof w, "the blackboard's %s", name);
            if (as_type[s] < 0) return say(why, cap, "%s has no default (a pointer)", w);
            const size_t at = g + 0x38 + 8 * (size_t)total + voff + (size_t)slot_size[s] * k;
            if (!fits(a, at, slot_size[s]) || at >= a->pool) return say(why, cap, "%s's default is outside the file", w);
            a->bb_changed = 1;
            return write_value(a, as_type[s], at, mod_json_get(o, "value"), w, why, cap);
        }
    }
    return say(why, cap, "blackboard: the tree has no entry %.80s", name);
}

static int change_link(ModAinb *a, const ModJson *o, char *why, size_t cap) {
    const int64_t i = node_ref(a, mod_json_get(o, "node"), "link", why, cap);
    if (i < 0) return 0;
    const int64_t to = node_ref(a, mod_json_get(o, "to"), "link's \"to\"", why, cap);
    if (to < 0) return 0;
    if (to == i) return say(why, cap, "link: node %u would lead to itself", (unsigned)i);
    const ModJson *l = mod_json_get(o, "link");
    const size_t body = body_of(a, (uint32_t)i);
    const unsigned count = a->b[body + 0x90 + 4], first = a->b[body + 0x91 + 4];   /* (link type 2: its children) */
    if (!l || l->type != MOD_JSON_NUMBER || l->num < 0 || l->num >= count || l->num != (double)(unsigned)l->num)
        return say(why, cap, "link: node %u has %u children: \"link\" is 0 to %d", (unsigned)i, count, (int)count - 1);
    const size_t e = u32(a, body + BODY + 4 * (size_t)(first + (unsigned)l->num));
    if (!fits(a, e, 8) || e >= a->pool) return say(why, cap, "link: node %u's link is outside the file", (unsigned)i);
    put32(a, e, (uint32_t)to);
    a->touched[i] = 1;
    return 1;
}

static int change_root(ModAinb *a, const ModJson *o, char *why, size_t cap) {
    const int64_t c = command_ref(a, mod_json_get(o, "command"));
    if (c < 0) return say(why, cap, "root: \"command\" is one of the tree's %u commands, by its index or name", (unsigned)a->ncmd);
    const int64_t to = node_ref(a, mod_json_get(o, "to"), "root's \"to\"", why, cap);
    if (to < 0) return 0;
    const size_t at = HEADER + (size_t)COMMAND * (size_t)c + 0x14;
    a->b[at] = (uint8_t)to, a->b[at + 1] = (uint8_t)(to >> 8);
    return 1;
}

int mod_ainb_change(ModAinb *a, const char *text, size_t len, char *why, size_t why_cap) {
    char jw[160];
    ModJson *o = mod_json_parse(text, len, jw, sizeof jw);
    if (!o) return say(why, why_cap, "not JSON: %s", jw);
    const char *op = o->type == MOD_JSON_OBJECT ? jstr(o, "op") : NULL;
    int ok;
    if (op && (!strcmp(op, "param") || !strcmp(op, "input"))) ok = change_param(a, o, op[0] == 'i', why, why_cap);
    else if (op && !strcmp(op, "blackboard")) ok = change_blackboard(a, o, why, why_cap);
    else if (op && !strcmp(op, "link")) ok = change_link(a, o, why, why_cap);
    else if (op && !strcmp(op, "root")) ok = change_root(a, o, why, why_cap);
    else ok = say(why, why_cap, "a change's \"op\" is param, input, blackboard, link or root");
    mod_json_free(o);
    return ok;
}

/* ---- a content stage's tree */
typedef struct { const char *name; const uint8_t *data; size_t size; int found; } Find;
static void find_one(const char *name, const uint8_t *data, size_t size, void *ctx) {
    Find *f = (Find *)ctx;
    if (!strcmp(name, f->name)) f->data = data, f->size = size, f->found++;
}

int mod_ainb_tree(const uint8_t *pack, size_t pack_n, const char *spec, size_t spec_n, const char *schema, size_t schema_n,
                  uint8_t **out, size_t *out_n, char *why, size_t why_cap) {
    *out = NULL, *out_n = 0;
    char jw[160];
    ModJson *s = mod_json_parse(spec, spec_n, jw, sizeof jw);
    if (!s) return say(why, why_cap, "its changes are not JSON: %s", jw);
    const char *from = jstr(s, "from"), *name = jstr(s, "name");
    const ModJson *patch = mod_json_get(s, "patch"), *add = mod_json_get(s, "add");
    int ok = 1;
    Find f = {from ? from : "", NULL, 0, 0};
    if (!from || !name || (patch && patch->type != MOD_JSON_ARRAY) || (add && add->type != MOD_JSON_ARRAY))
        ok = say(why, why_cap, "not a tree's changes");
    else if (!restbl_sarc_each(pack, pack_n, find_one, &f) || f.found != 1)
        ok = say(why, why_cap, "the pack has no %s to copy", from);
    /* new nodes first (appended: no node of the tree moves), then the changes, which may name them by their ids */
    uint8_t *grown = NULL;
    size_t gn = 0;
    const int adding = ok && add && add->count;
    if (adding) ok = mod_ainb_add(f.data, f.size, add, schema, schema_n, &grown, &gn, why, why_cap);
    ModAinb *a = ok ? mod_ainb_read(adding ? grown : f.data, adding ? gn : f.size, why, why_cap) : NULL;
    if (ok && !a) ok = 0;
    char (*ids)[32] = NULL;
    if (ok && adding) {
        ids = (char(*)[32])calloc((size_t)add->count, sizeof *ids);
        int k = 0;
        for (const ModJson *d = add->child; ids && d; d = d->next, k++) snprintf(ids[k], sizeof ids[0], "%s", jstr(d, "id"));
        if (!ids) ok = say(why, why_cap, "out of memory");
        a->ids = (const char(*)[32])ids, a->nids = add->count, a->id_base = a->nnodes - (uint32_t)add->count;
    }
    if (ok && !mod_ainb_rename(a, name)) ok = say(why, why_cap, "out of memory");
    int i = 0;
    for (const ModJson *c = patch ? patch->child : NULL; ok && c; c = c->next, i++) {
        char w[220];
        if (!mod_ainb_change(a, spec + c->start, c->end - c->start, w, sizeof w)) ok = say(why, why_cap, "patch[%d]: %s", i, w);
    }
    if (ok && adding && !mod_ainb_add_check(f.data, f.size, a->b, a->n, add->count, a->touched, a->bb_changed, why, why_cap)) ok = 0;
    free(ids), free(grown);
    if (ok) {
        if ((*out = (uint8_t *)malloc(a->n)) != NULL) memcpy(*out, a->b, a->n), *out_n = a->n;
        else ok = say(why, why_cap, "out of memory");
    }
    mod_ainb_free(a);
    mod_json_free(s);
    return ok;
}
