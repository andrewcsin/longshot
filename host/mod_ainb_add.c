/* (longshot) New nodes in a behaviour tree, checked against the player's own game's schema: host/mod_ainb_add.h has the
   schema's lines and the rules; host/mod_ainb_model.h the layout the file is written back in. */
#include "mod_ainb_add.h"
#include "mod_ainb.h"
#include "mod_ainb_model.h"
#include "byml.h"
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

enum { T_INT, T_BOOL, T_FLOAT, T_STRING, T_VEC3, T_PTR, TYPES };
static const char *const tname[TYPES] = {"int", "bool", "float", "string", "vec3", "ptr"};
static const unsigned imm_size[TYPES] = {12, 12, 12, 12, 20, 12}, in_size[TYPES] = {16, 16, 16, 16, 24, 20},
                      out_size[TYPES] = {4, 4, 4, 4, 4, 8};
#define F_DEFAULT 0x01800000u   /* (an unconnected input's flags at its default; 0x00800000 a value given) */
#define F_GIVEN 0x00800000u

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void wr32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }

static uint32_t murmur3(const char *name) {   /* (MurmurHash3 x86 32, seed 0: what a node's +0x0C holds of its name) */
    const unsigned char *s = (const unsigned char *)name;
    const size_t n = strlen(name);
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

/* ---- text */
typedef struct { char *p; size_t n, cap; int bad; } Buf;
static void put(Buf *b, const char *s, size_t n) {
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 65536;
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
    char t[512];
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    if (k > 0) put(b, t, (size_t)k < sizeof t ? (size_t)k : sizeof t - 1);
}
/* s as JSON (as JSON.stringify writes it: \b \f \n \r \t, \u00xx for the other controls, bytes from 0x80 as they are) */
static void put_json(Buf *b, const char *s) {
    puts_(b, "\"");
    for (; *s; s++) {
        const unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') putf(b, "\\%c", c);
        else if (c == '\b') puts_(b, "\\b");
        else if (c == '\f') puts_(b, "\\f");
        else if (c == '\n') puts_(b, "\\n");
        else if (c == '\r') puts_(b, "\\r");
        else if (c == '\t') puts_(b, "\\t");
        else if (c < 0x20) putf(b, "\\u%04x", c);
        else put(b, s, 1);
    }
    puts_(b, "\"");
}
static char *json_str(const char *s) {
    Buf b = {0};
    put_json(&b, s);
    if (b.bad) return free(b.p), NULL;
    return b.p;
}
static uint32_t fbits(float f) {
    uint32_t w;
    memcpy(&w, &f, 4);
    return w;
}
static float bitsf(uint32_t w) {
    float f;
    memcpy(&f, &w, 4);
    return f;
}

/* ================================================================ the schema made ===================================== */
typedef struct { char *tok; uint32_t count; } Val;
typedef struct { Val *v; int n, cap; } Hist;
typedef struct { int t; char *name, *cls; } Param;
typedef struct {
    char *cat, *name;   /* (name "#<type>" for a built-in) */
    int type;
    uint32_t uses, flags[256];
    int multi, attach, odd_child;
    char *sig;
    Param *p[3];        /* immediates, inputs, outputs (the first use's shape) */
    int np[3];
    Hist *hp, *hin, *hall;   /* per immediate (unbound uses); per input (unconnected at their default; unconnected) */
    char **slots;
    int nslots;
} Cls;
typedef struct { char *member, *cat; int repl; } Tree;

struct ModAinbSchemaBuild {
    Cls **cls;
    size_t ncls, cap;   /* (an open-addressed table of cap slots) */
    Tree **trees;
    size_t ntrees, tcap;
    struct { char cat[32]; Byml doc; } def[8];
    int ndef, read, unread, oom;
};

static uint64_t fnv(const char *a, const char *b) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (const char *s = a; *s; s++) h = (h ^ (unsigned char)*s) * 0x100000001b3ull;
    h = (h ^ 0xFF) * 0x100000001b3ull;
    for (const char *s = b; *s; s++) h = (h ^ (unsigned char)*s) * 0x100000001b3ull;
    return h;
}
static char *dup_(const char *s) {
    const size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

ModAinbSchemaBuild *mod_ainb_schema_begin(void) {
    ModAinbSchemaBuild *b = (ModAinbSchemaBuild *)calloc(1, sizeof *b);
    if (!b) return NULL;
    b->cap = 1 << 15, b->tcap = 1 << 14;
    b->cls = (Cls **)calloc(b->cap, sizeof *b->cls);
    b->trees = (Tree **)calloc(b->tcap, sizeof *b->trees);
    if (!b->cls || !b->trees) {
        free(b->cls), free(b->trees), free(b);
        return NULL;
    }
    return b;
}

int mod_ainb_schema_definitions(ModAinbSchemaBuild *b, const char *category, const uint8_t *byml, size_t n) {
    if (b->ndef >= 8 || strlen(category) >= sizeof b->def[0].cat) return 0;
    const char *bad = NULL;
    Byml *d = &b->def[b->ndef].doc;
    if (!byml_read(byml, n, d, &bad)) return 0;
    if (!d->root || d->root->type != BYML_DICT) {
        byml_free(d);
        return 0;
    }
    snprintf(b->def[b->ndef].cat, sizeof b->def[0].cat, "%s", category);
    b->ndef++;
    return 1;
}

static Cls *cls_of(ModAinbSchemaBuild *b, const char *cat, const char *name, int type) {
    size_t i = (size_t)fnv(cat, name) & (b->cap - 1);
    for (; b->cls[i]; i = (i + 1) & (b->cap - 1))
        if (!strcmp(b->cls[i]->cat, cat) && !strcmp(b->cls[i]->name, name)) return b->cls[i];
    if (b->ncls * 2 >= b->cap) return NULL;   /* (32768 slots: the game's trees use about 6,100 classes) */
    Cls *c = (Cls *)calloc(1, sizeof *c);
    if (!c || !(c->cat = dup_(cat)) || !(c->name = dup_(name))) {
        if (c) free(c->cat), free(c);
        return NULL;
    }
    c->type = type;
    b->cls[i] = c, b->ncls++;
    return c;
}

static void hist_add(Hist *h, const char *tok) {
    for (int i = 0; i < h->n; i++)
        if (!strcmp(h->v[i].tok, tok)) {
            h->v[i].count++;
            return;
        }
    if (h->n == h->cap) {
        const int cap = h->cap ? h->cap * 2 : 4;
        Val *g = (Val *)realloc(h->v, sizeof *g * (size_t)cap);
        if (!g) return;
        h->v = g, h->cap = cap;
    }
    if ((h->v[h->n].tok = dup_(tok)) != NULL) h->v[h->n++].count = 1;
}
/* the value its uses have most (ties: the first by its text), NULL none */
static const char *hist_mode(const Hist *h) {
    const Val *best = NULL;
    for (int i = 0; i < h->n; i++)
        if (!best || h->v[i].count > best->count || (h->v[i].count == best->count && strcmp(h->v[i].tok, best->tok) < 0))
            best = &h->v[i];
    return best ? best->tok : NULL;
}

/* a value of type t at p (its entry's value field) as the schema writes it, into tok */
static void token(const ModAinbModel *m, int t, const uint8_t *p, char *tok, size_t cap) {
    switch (t) {
    case T_INT: snprintf(tok, cap, "%d", (int32_t)rd32(p)); break;
    case T_BOOL: snprintf(tok, cap, "%s", rd32(p) ? "true" : "false"); break;
    case T_FLOAT: snprintf(tok, cap, "0x%08x", (unsigned)rd32(p)); break;
    case T_STRING: {
        const char *s = mod_ainb_model_str(m, rd32(p));
        char *j = json_str(s ? s : "");
        snprintf(tok, cap, "%s", j ? j : "\"\"");
        free(j);
        break;
    }
    case T_VEC3: snprintf(tok, cap, "0x%08x,0x%08x,0x%08x", (unsigned)rd32(p), (unsigned)rd32(p + 4), (unsigned)rd32(p + 8)); break;
    default: snprintf(tok, cap, "-");
    }
}

static int pair_of(const ModAinbModel *m, uint32_t i, size_t at, uint32_t *first, uint32_t *count, const ModAinbBlob *arr,
                   unsigned sz) {
    const uint8_t *p = m->nodes[i].body.p + at;
    *first = rd32(p), *count = rd32(p + 4);
    return *count <= 4096 && (uint64_t)(*first + (uint64_t)*count) * sz <= arr->n;
}

void mod_ainb_schema_tree(ModAinbSchemaBuild *b, const char *member, const uint8_t *data, size_t n) {
    ModAinbModel *m = mod_ainb_model_read(data, n, NULL, 0);
    if (!m) {
        b->unread++;
        return;
    }
    b->read++;
    const char *cat = mod_ainb_model_str(m, m->h[MOD_AINB_H_CAT]);
    if (!cat) cat = "";
    if (member) {   /* the pack's tree, by its member's path */
        size_t i = (size_t)fnv("tree", member) & (b->tcap - 1);
        for (; b->trees[i] && strcmp(b->trees[i]->member, member); i = (i + 1) & (b->tcap - 1)) {
        }
        const int repl = m->repl.n >= 4 && rd16(m->repl.p + 2) > 0;
        if (b->trees[i]) b->trees[i]->repl |= repl;
        else if (b->ntrees * 2 < b->tcap) {
            Tree *t = (Tree *)calloc(1, sizeof *t);
            if (t && (t->member = dup_(member)) && (t->cat = dup_(cat))) {
                t->repl = repl;
                b->trees[i] = t, b->ntrees++;
            } else if (t) {
                free(t->member), free(t);
            }
        }
    }
    char tok[1100], nm[16];
    for (uint32_t i = 0; i < m->nnodes; i++) {
        const uint8_t *rec = m->nodes[i].rec;
        const int type = rd16(rec);
        const char *name;
        if (type == 0) name = mod_ainb_model_str(m, rd32(rec + 8));
        else if (type == 1 || type == 2 || type == 3 || type == 6 || type == 7) snprintf(nm, sizeof nm, "#%d", type), name = nm;
        else continue;
        if (!name || !*name) continue;
        Cls *c = cls_of(b, cat, name, type);
        if (!c) {
            b->oom = 1;
            break;
        }
        c->uses++;
        c->flags[rec[6]]++;
        if (rd16(rec + 4)) c->attach = 1;
        /* its shape */
        Buf sig = {0};
        for (int w = 0; w < 18; w++) {
            const int t = w < 6 ? w : (w - 6) / 2, out = w >= 6 && ((w - 6) & 1);
            const ModAinbBlob *arr = w < 6 ? &m->imm[w] : &m->io[w - 6];
            const unsigned sz = w < 6 ? imm_size[t] : out ? out_size[t] : in_size[t];
            uint32_t first, count;
            if (!pair_of(m, i, w < 6 ? 8 * (size_t)w : 0x30 + 8 * (size_t)(w - 6), &first, &count, arr, sz)) {
                sig.bad = 1;
                break;
            }
            for (uint32_t k = 0; k < count; k++) {
                const uint8_t *e = arr->p + (size_t)(first + k) * sz;
                const char *pn = mod_ainb_model_str(m, rd32(e) & (out ? 0x7FFFFFFFu : 0xFFFFFFFFu));
                const char *pc = (t == T_PTR && (w < 6 || out)) ? mod_ainb_model_str(m, rd32(e + 4)) : NULL;
                putf(&sig, "%c%d %s %s\n", w < 6 ? 'p' : out ? 'o' : 'i', t, pn ? pn : "?", pc ? pc : "-");
            }
        }
        if (!sig.bad && !sig.p && !(sig.p = dup_(""))) sig.bad = 1;   /* (a node with no parameters) */
        if (sig.bad) {
            free(sig.p);
            continue;
        }
        if (!c->sig) {   /* (the first use: its parameters, by kind) */
            c->sig = sig.p, sig.p = NULL;
            for (int w = 0; w < 18; w++) {
                const int t = w < 6 ? w : (w - 6) / 2, out = w >= 6 && ((w - 6) & 1), kind = w < 6 ? 0 : out ? 2 : 1;
                const ModAinbBlob *arr = w < 6 ? &m->imm[w] : &m->io[w - 6];
                const unsigned sz = w < 6 ? imm_size[t] : out ? out_size[t] : in_size[t];
                uint32_t first, count;
                pair_of(m, i, w < 6 ? 8 * (size_t)w : 0x30 + 8 * (size_t)(w - 6), &first, &count, arr, sz);
                for (uint32_t k = 0; k < count; k++) {
                    Param *g = (Param *)realloc(c->p[kind], sizeof *g * (size_t)(c->np[kind] + 1));
                    if (!g) break;
                    c->p[kind] = g;
                    const uint8_t *e = arr->p + (size_t)(first + k) * sz;
                    const char *pn = mod_ainb_model_str(m, rd32(e) & (out ? 0x7FFFFFFFu : 0xFFFFFFFFu));
                    const char *pc = (t == T_PTR && (w < 6 || out)) ? mod_ainb_model_str(m, rd32(e + 4)) : NULL;
                    g[c->np[kind]].t = t, g[c->np[kind]].name = dup_(pn ? pn : "?"), g[c->np[kind]].cls = pc ? dup_(pc) : NULL;
                    c->np[kind]++;
                }
            }
            c->hp = (Hist *)calloc((size_t)c->np[0] + 1, sizeof *c->hp);
            c->hin = (Hist *)calloc((size_t)c->np[1] + 1, sizeof *c->hin);
            c->hall = (Hist *)calloc((size_t)c->np[1] + 1, sizeof *c->hall);
        } else if (strcmp(c->sig, sig.p)) {
            c->multi = 1;
            free(sig.p);
            continue;
        }
        free(sig.p);
        /* its values: an immediate not bound (to the blackboard or an expression); an input not connected nor bound */
        int ki = 0, kin = 0;
        for (int w = 0; w < 18; w++) {
            const int t = w < 6 ? w : (w - 6) / 2, out = w >= 6 && ((w - 6) & 1);
            if (out) continue;
            const ModAinbBlob *arr = w < 6 ? &m->imm[w] : &m->io[w - 6];
            const unsigned sz = w < 6 ? imm_size[t] : in_size[t];
            uint32_t first, count;
            pair_of(m, i, w < 6 ? 8 * (size_t)w : 0x30 + 8 * (size_t)(w - 6), &first, &count, arr, sz);
            for (uint32_t k = 0; k < count; k++) {
                const uint8_t *e = arr->p + (size_t)(first + k) * sz;
                if (w < 6) {
                    if (t != T_PTR && !(rd32(e + 4) & 0x80000000u) && c->hp) token(m, t, e + 8, tok, sizeof tok), hist_add(&c->hp[ki], tok);
                    ki++;
                } else {
                    const uint8_t *src = t == T_PTR ? e + 8 : e + 4;
                    const uint32_t fl = rd32(src + 4);
                    if (t != T_PTR && (int16_t)rd16(src) == -1 && !(fl & 0x80000000u) && c->hin) {
                        token(m, t, e + 12, tok, sizeof tok);
                        if (fl & 0x01000000u) hist_add(&c->hin[kin], tok);
                        hist_add(&c->hall[kin], tok);
                    }
                    kin++;
                }
            }
        }
        /* its children: by slot name (a class of the game's code) */
        const int nk = mod_ainb_model_links(m, i, 2, -1, NULL, NULL);
        for (int k = 0; type == 0 && k < nk; k++) {
            const uint8_t *e = NULL;
            size_t sz = 0;
            if (mod_ainb_model_links(m, i, 2, k, &e, &sz) != nk || !e) break;
            if (sz != 8) c->odd_child = 1;
            const char *sn = mod_ainb_model_str(m, rd32(e + 4));
            if (!sn) continue;
            int seen = 0;
            for (int q = 0; q < c->nslots && !seen; q++) seen = !strcmp(c->slots[q], sn);
            if (seen) continue;
            char **g = (char **)realloc(c->slots, sizeof *g * (size_t)(c->nslots + 1));
            if (!g) continue;
            c->slots = g;
            if ((g[c->nslots] = dup_(sn)) != NULL) c->nslots++;
        }
    }
    mod_ainb_model_free(m);
}

void mod_ainb_schema_counts(const ModAinbSchemaBuild *b, int *trees, int *unread) {
    if (trees) *trees = b->read;
    if (unread) *unread = b->unread;
}

static int cls_cmp(const void *x, const void *y) {
    const Cls *a = *(Cls *const *)x, *b = *(Cls *const *)y;
    const int c = strcmp(a->cat, b->cat);
    return c ? c : strcmp(a->name, b->name);
}
static int tree_cmp(const void *x, const void *y) { return strcmp((*(Tree *const *)x)->member, (*(Tree *const *)y)->member); }
static int str_cmp(const void *x, const void *y) { return strcmp(*(char *const *)x, *(char *const *)y); }

/* a NodeDefinition type's file type (Bool, Int, Float, String, Vector3), -1 another (an enum's or a pointer's) */
static int def_type(const char *t) {
    static const char *const n[] = {"Int", "Bool", "Float", "String", "Vector3"};
    for (int i = 0; i < 5; i++)
        if (!strcmp(t, n[i])) return i;
    return -1;
}
/* 1 when s is a number as JSON writes one (with an optional + sign): what a default's text is taken as */
static int numeric(const char *s, int whole) {
    const char *p = s;
    if (*p == '-' || *p == '+') p++;
    int digits = 0;
    while (*p >= '0' && *p <= '9') p++, digits++;
    if (!whole && *p == '.') {
        p++;
        while (*p >= '0' && *p <= '9') p++, digits++;
    }
    if (!digits) return 0;
    if (!whole && (*p == 'e' || *p == 'E')) {
        p++;
        if (*p == '-' || *p == '+') p++;
        if (!(*p >= '0' && *p <= '9')) return 0;
        while (*p >= '0' && *p <= '9') p++;
    }
    return !*p;
}
static int num_of(const BymlNode *v, double *out) {
    if (!v) return 0;
    if (v->type == BYML_FLOAT) return *out = (double)bitsf((uint32_t)v->bits), 1;
    if (v->type == BYML_DOUBLE) {
        double d;
        memcpy(&d, &v->bits, 8);
        return *out = d, 1;
    }
    if (v->type == BYML_INT) return *out = (double)(int32_t)(uint32_t)v->bits, 1;
    if (v->type == BYML_UINT) return *out = (double)(uint32_t)v->bits, 1;
    if (v->type == BYML_STRING && v->str && numeric(v->str, 0)) return *out = strtod(v->str, NULL), 1;
    return 0;
}
/* a NodeDefinition default (v) of file type t as a token: 1, 0 when it is not one of that type */
static int def_token(const BymlNode *v, int t, char *tok, size_t cap) {
    double d;
    switch (t) {
    case T_BOOL:
        if (v->type != BYML_BOOL) return 0;
        snprintf(tok, cap, "%s", v->bits ? "true" : "false");
        return 1;
    case T_INT:
        if (v->type == BYML_INT) return snprintf(tok, cap, "%d", (int32_t)(uint32_t)v->bits), 1;
        if (v->type == BYML_STRING && v->str && numeric(v->str, 1)) {
            const long long x = strtoll(v->str, NULL, 10);
            if (x < -2147483647LL - 1 || x > 2147483647LL) return 0;
            return snprintf(tok, cap, "%d", (int)x), 1;
        }
        return 0;
    case T_FLOAT:
        if (!num_of(v, &d)) return 0;
        snprintf(tok, cap, "0x%08x", (unsigned)fbits((float)d));
        return 1;
    case T_STRING: {
        if (v->type != BYML_STRING || !v->str) return 0;
        char *j = json_str(v->str);
        if (!j) return 0;
        snprintf(tok, cap, "%s", j);
        free(j);
        return 1;
    }
    case T_VEC3: {
        if (v->type != BYML_ARRAY || v->n != 3) return 0;
        uint32_t w[3];
        for (int i = 0; i < 3; i++) {
            if (!num_of(v->items[i], &d)) return 0;
            w[i] = fbits((float)d);
        }
        snprintf(tok, cap, "0x%08x,0x%08x,0x%08x", (unsigned)w[0], (unsigned)w[1], (unsigned)w[2]);
        return 1;
    }
    }
    return 0;
}
static const char *const zero_tok[TYPES] = {"0", "false", "0x00000000", "\"\"", "0x00000000,0x00000000,0x00000000", "-"};

/* a class's NodeDefinition entry in its category, NULL none */
static const BymlNode *def_of(const ModAinbSchemaBuild *b, const Cls *c) {
    for (int d = 0; d < b->ndef; d++)
        if (!strcmp(b->def[d].cat, c->cat)) {
            const int at = byml_dict_find(b->def[d].doc.root, c->name);
            return at >= 0 ? b->def[d].doc.root->items[at] : NULL;
        }
    return NULL;
}
static const BymlNode *child(const BymlNode *d, const char *key) {
    if (!d || d->type != BYML_DICT) return NULL;
    const int at = byml_dict_find(d, key);
    return at >= 0 ? d->items[at] : NULL;
}
/* the definition's input name: its type's name (into ty) and its default node */
static const BymlNode *def_input(const BymlNode *def, const char *name, const char **ty) {
    const BymlNode *ins = child(def, "Inputs");
    for (int i = 0; ins && ins->type == BYML_DICT && i < ins->n; i++) {
        const BymlNode *of = ins->items[i];
        const BymlNode *e = child(of, name);
        if (e) {
            *ty = ins->keys[i];
            return e;
        }
    }
    return NULL;
}

/* why the class may not be a new node's, NULL when it may (tags into tags) */
static const char *deny_why(const ModAinbSchemaBuild *b, const Cls *c, char *tags, size_t cap, char *why, size_t why_cap) {
    snprintf(tags, cap, "-");
    const BymlNode *def = c->type == 0 ? def_of(b, c) : NULL;
    const BymlNode *tg = child(def, "Tags");
    size_t tl = 0;
    int one_shot = 0, execute = 0, generic = 0;
    const char *bad_tag = NULL;
    for (int i = 0; tg && tg->type == BYML_ARRAY && i < tg->n; i++) {
        const BymlNode *t = tg->items[i];
        if (t->type != BYML_STRING || !t->str) continue;
        tl += (size_t)snprintf(tags + tl, tl < cap ? cap - tl : 0, "%s%s", i ? "," : "", t->str);
        if (tl >= cap) tl = cap - 1;
        if (!strcmp(t->str, "OneShot")) one_shot = 1;
        else if (!strcmp(t->str, "Execute")) execute = 1;
        else if (!strcmp(t->str, "Generic") || !strcmp(t->str, "Blackboard")) generic = 1;
        if (!bad_tag && (!strncmp(t->str, "Event", 5) || !strcmp(t->str, "Flowchart") || !strcmp(t->str, "Debug") ||
                         !strcmp(t->str, "Query")))
            bad_tag = t->str;
    }
    if (!tl) snprintf(tags, cap, "-");
    if (c->multi) return "its parameters differ between the game's trees";
    if (!c->sig) return "no use of it could be read";
    if (c->type != 0) return NULL;
    if (!def) return "its category's NodeDefinition has no such class";
    if (bad_tag) {
        snprintf(why, why_cap, "tagged %s%s", bad_tag, !strcmp(bad_tag, "Query") ? " (a condition: it needs data links)" : "");
        return why;
    }
    if (!one_shot && !(execute && generic)) return "not tagged OneShot, nor Execute with Generic or Blackboard";
    int mode = 0;
    for (int f = 0; f < 256; f++)
        if (c->flags[f] > c->flags[mode]) mode = f;
    if (mode) {
        snprintf(why, why_cap, "its nodes' flags are 0x%x", mode);
        return why;
    }
    if (c->attach) return "its nodes have attachments";
    if (c->odd_child) return "its children are of a kind this does not write";
    for (int k = 0; k < c->np[0]; k++)
        if (c->p[0][k].t == T_PTR) return "a parameter of it is a pointer";
    for (int k = 0; k < c->np[1]; k++) {
        if (c->p[1][k].t == T_PTR) return "an input of it is a pointer (it needs a node or the blackboard to give it)";
        const char *ty = NULL;
        if (!def_input(def, c->p[1][k].name, &ty)) return "its NodeDefinition and its trees' inputs differ";
        const int ft = def_type(ty);
        if (ft >= 0 && ft != c->p[1][k].t) return "its NodeDefinition and its trees' inputs differ";
    }
    return NULL;
}

char *mod_ainb_schema_end(ModAinbSchemaBuild *b, const char *key, size_t *n) {
    Buf o = {0};
    putf(&o, "longshot ainb schema 1\nkey %s\n", key ? key : "-");
    Cls **all = (Cls **)malloc(sizeof *all * (b->ncls + 1));
    Tree **trees = (Tree **)malloc(sizeof *trees * (b->ntrees + 1));
    size_t nc = 0, nt = 0;
    for (size_t i = 0; all && i < b->cap; i++)
        if (b->cls[i]) all[nc++] = b->cls[i];
    for (size_t i = 0; trees && i < b->tcap; i++)
        if (b->trees[i]) trees[nt++] = b->trees[i];
    if (!all || !trees || b->oom) o.bad = 1;
    else qsort(all, nc, sizeof *all, cls_cmp), qsort(trees, nt, sizeof *trees, tree_cmp);
    char tags[2048], why[200], tok[1100];
    for (size_t i = 0; !o.bad && i < nc; i++) {
        const Cls *c = all[i];
        const char *no = deny_why(b, c, tags, sizeof tags, why, sizeof why);
        if (no) {
            putf(&o, "deny %s %s %u %s %s\n", c->cat, c->name, (unsigned)c->uses, tags, no);
            continue;
        }
        putf(&o, "class %s %s %u 0 %s\n", c->cat, c->name, (unsigned)c->uses, tags);
        const BymlNode *def = c->type == 0 ? def_of(b, c) : NULL;
        for (int k = 0; k < c->np[0]; k++) {
            const char *m = hist_mode(&c->hp[k]);
            putf(&o, "param %s %s %s\n", tname[c->p[0][k].t], c->p[0][k].name, m ? m : zero_tok[c->p[0][k].t]);
        }
        for (int k = 0; k < c->np[1]; k++) {
            const Param *p = &c->p[1][k];
            const char *ty = NULL, *v = NULL;
            const BymlNode *e = def ? def_input(def, p->name, &ty) : NULL;
            const BymlNode *dv = child(e, "default");
            if (dv && ty && def_type(ty) == p->t && def_token(dv, p->t, tok, sizeof tok)) v = tok;
            if (!v) v = hist_mode(&c->hin[k]);
            if (!v) v = hist_mode(&c->hall[k]);
            putf(&o, "input %s %s %s\n", tname[p->t], p->name, v ? v : "-");
        }
        for (int k = 0; k < c->np[2]; k++)
            putf(&o, "output %s %s %s\n", tname[c->p[2][k].t], c->p[2][k].name, c->p[2][k].cls ? c->p[2][k].cls : "-");
        if (c->nslots) {
            char **s = (char **)malloc(sizeof *s * (size_t)c->nslots);
            if (!s) {
                o.bad = 1;
                break;
            }
            memcpy(s, c->slots, sizeof *s * (size_t)c->nslots);
            qsort(s, (size_t)c->nslots, sizeof *s, str_cmp);
            for (int k = 0; k < c->nslots; k++) putf(&o, "slot %s\n", s[k]);
            free(s);
        }
    }
    for (size_t i = 0; !o.bad && i < nt; i++) putf(&o, "tree %s %s %d\n", trees[i]->member, trees[i]->cat, trees[i]->repl);
    free(all), free(trees);
    /* (b freed) */
    for (size_t i = 0; i < b->cap; i++) {
        Cls *c = b->cls[i];
        if (!c) continue;
        for (int k = 0; k < 3; k++) {
            for (int q = 0; q < c->np[k]; q++) free(c->p[k][q].name), free(c->p[k][q].cls);
            free(c->p[k]);
        }
        Hist *hs[3] = {c->hp, c->hin, c->hall};
        const int hn[3] = {c->np[0], c->np[1], c->np[1]};
        for (int k = 0; k < 3; k++) {
            for (int q = 0; hs[k] && q < hn[k]; q++) {
                for (int v = 0; v < hs[k][q].n; v++) free(hs[k][q].v[v].tok);
                free(hs[k][q].v);
            }
            free(hs[k]);
        }
        for (int q = 0; q < c->nslots; q++) free(c->slots[q]);
        free(c->slots), free(c->sig), free(c->cat), free(c->name), free(c);
    }
    for (size_t i = 0; i < b->tcap; i++)
        if (b->trees[i]) free(b->trees[i]->member), free(b->trees[i]->cat), free(b->trees[i]);
    for (int d = 0; d < b->ndef; d++) byml_free(&b->def[d].doc);
    free(b->cls), free(b->trees), free(b);
    if (o.bad) return free(o.p), NULL;
    *n = o.n;
    return o.p;
}

/* ================================================================ the schema read ===================================== */
/* A class's lines, found in the schema's text */
typedef struct {
    int t;
    char name[128];
    const char *val;   /* its default's token (to the line's end), NULL none ("-") */
    size_t val_n;
    char cls[128];     /* (an output's pointer class) */
} SParam;
typedef struct {
    int found, denied, type;
    char why[200], tags[512];
    SParam p[3][64];   /* immediates, inputs, outputs */
    int np[3];
    char slot[16][64];
    int nslots;
} SClass;

static const char *line_end(const char *s, const char *end) {
    const char *e = memchr(s, '\n', (size_t)(end - s));
    return e ? e : end;
}
static int word(const char **s, const char *end, char *out, size_t cap) {   /* the next word of a line, into out */
    while (*s < end && **s == ' ') (*s)++;
    size_t k = 0;
    while (*s < end && **s != ' ' && **s != '\n') {
        if (k + 1 < cap) out[k++] = **s;
        (*s)++;
    }
    out[k] = 0;
    return k > 0;
}
static int type_of(const char *w) {
    for (int t = 0; t < TYPES; t++)
        if (!strcmp(w, tname[t])) return t;
    return -1;
}

/* the class (cat, name) of the schema, into c: c->found 0 when it has none */
static void schema_class(const char *s, size_t n, const char *cat, const char *name, SClass *c) {
    memset(c, 0, sizeof *c);
    const char *end = s + n;
    char w[256];
    for (const char *l = s; l < end;) {
        const char *le = line_end(l, end), *p = l;
        const int is_class = le - l > 6 && !strncmp(l, "class ", 6), is_deny = le - l > 5 && !strncmp(l, "deny ", 5);
        if (c->found) {
            if (is_class || is_deny || (le - l > 5 && !strncmp(l, "tree ", 5))) break;
            word(&p, le, w, sizeof w);
            const int kind = !strcmp(w, "param") ? 0 : !strcmp(w, "input") ? 1 : !strcmp(w, "output") ? 2 : !strcmp(w, "slot") ? 3 : -1;
            if (kind == 3) {
                if (c->nslots < 16 && word(&p, le, c->slot[c->nslots], sizeof c->slot[0])) c->nslots++;
            } else if (kind >= 0 && c->np[kind] < 64) {
                SParam *q = &c->p[kind][c->np[kind]];
                word(&p, le, w, sizeof w);
                q->t = type_of(w);
                word(&p, le, q->name, sizeof q->name);
                while (p < le && *p == ' ') p++;
                if (kind == 2) word(&p, le, q->cls, sizeof q->cls);
                else if (!(le - p == 1 && *p == '-')) q->val = p, q->val_n = (size_t)(le - p);
                if (q->t >= 0) c->np[kind]++;
            }
        } else if (is_class || is_deny) {
            p += is_class ? 6 : 5;
            char lc[64], ln[256], uses[32];
            if (word(&p, le, lc, sizeof lc) && word(&p, le, ln, sizeof ln) && !strcmp(lc, cat) && !strcmp(ln, name)) {
                c->found = 1, c->denied = is_deny;
                word(&p, le, uses, sizeof uses);
                if (is_class) word(&p, le, w, sizeof w);   /* (its flags: 0) */
                word(&p, le, c->tags, sizeof c->tags);
                while (p < le && *p == ' ') p++;
                if (is_deny) snprintf(c->why, sizeof c->why, "%.*s", (int)(le - p), p);
            }
        }
        l = le + (le < end);
    }
}

/* up to three classes of the category a new node may be, closest to name (the longest start in common), into out */
static void schema_near(const char *s, size_t n, const char *cat, const char *name, char *out, size_t cap) {
    const char *end = s + n;
    char best[3][128] = {"", "", ""};
    int score[3] = {-1, -1, -1};
    for (const char *l = s; l < end;) {
        const char *le = line_end(l, end), *p = l + 6;
        char lc[64], ln[128];
        if (le - l > 6 && !strncmp(l, "class ", 6) && word(&p, le, lc, sizeof lc) && word(&p, le, ln, sizeof ln) &&
            !strcmp(lc, cat) && ln[0] != '#') {
            int k = 0;
            while (ln[k] && ln[k] == name[k]) k++;
            for (int q = 0; q < 3; q++)
                if (k > score[q]) {
                    for (int r = 2; r > q; r--) score[r] = score[r - 1], memcpy(best[r], best[r - 1], sizeof best[0]);
                    score[q] = k, snprintf(best[q], sizeof best[q], "%s", ln);
                    break;
                }
        }
        l = le + (le < end);
    }
    snprintf(out, cap, "%s%s%s%s%s", best[0], best[1][0] ? ", " : "", best[1], best[2][0] ? ", " : "", best[2]);
}

/* ================================================================ nodes added ========================================= */
static const struct { const char *kind; int type; } kinds[] = {
    {"sequence", 2}, {"simultaneous", 3}, {"selector.bool", 7}, {"selector.int", 1}, {"selector.random", 6}};

static const char *jstr(const ModJson *o, const char *k) {
    const ModJson *v = mod_json_get(o, k);
    return v && v->type == MOD_JSON_STRING ? v->str : NULL;
}

typedef struct {
    ModAinbModel *m;
    const ModJson *add;
    uint32_t nold;
    char ids[MOD_AINB_ADD_MAX][32];
    int nadd;
    char *why;
    size_t cap;
} Adding;

/* a child: an existing node (index, or its one node's name), a new one (its id), or {"command": n}: its index, -1 with why */
static int64_t ref_of(Adding *g, const ModJson *v, const char *what) {
    const ModAinbModel *m = g->m;
    if (v && v->type == MOD_JSON_NUMBER) {
        if (v->num >= 0 && v->num < g->nold && v->num == (double)(uint32_t)v->num) return (int64_t)v->num;
        return say(g->why, g->cap, "%s: the tree has no node %.0f (it has %u; a new node is named by its id)", what, v->num,
                   (unsigned)g->nold), -1;
    }
    if (v && v->type == MOD_JSON_OBJECT) {
        const ModJson *c = mod_json_get(v, "command");
        const uint32_t ncmd = m->h[MOD_AINB_H_NCMD];
        int64_t at = -1;
        if (c && c->type == MOD_JSON_NUMBER && c->num >= 0 && c->num < ncmd && c->num == (double)(uint32_t)c->num) at = (int64_t)c->num;
        for (uint32_t k = 0; at < 0 && c && c->type == MOD_JSON_STRING && k < ncmd; k++) {
            const char *cn = mod_ainb_model_str(m, rd32(m->cmds.p + MOD_AINB_COMMAND * (size_t)k));
            if (cn && !strcmp(cn, c->str)) at = k;
        }
        if (at < 0 || v->count != 1)
            return say(g->why, g->cap, "%s: {\"command\": ...} names one of the tree's %u commands, by its index or name", what,
                       (unsigned)ncmd), -1;
        const uint16_t root = rd16(m->cmds.p + MOD_AINB_COMMAND * (size_t)at + 0x14);
        if (root >= g->nold) return say(g->why, g->cap, "%s: command %d starts at no node", what, (int)at), -1;
        return root;
    }
    if (!v || v->type != MOD_JSON_STRING || !*v->str)
        return say(g->why, g->cap, "%s: a node is its index, its name, a new node's id or {\"command\": n}", what), -1;
    for (int k = 0; k < g->nadd; k++)
        if (!strcmp(g->ids[k], v->str)) return (int64_t)g->nold + k;
    int64_t at = -1;
    for (uint32_t i = 0; i < g->nold; i++) {
        const char *nm = mod_ainb_model_str(m, rd32(m->nodes[i].rec + 8));
        if (!nm || strcmp(nm, v->str)) continue;
        if (at >= 0) return say(g->why, g->cap, "%s: the tree has several nodes %s: name one by its index", what, v->str), -1;
        at = i;
    }
    if (at < 0) say(g->why, g->cap, "%s: no new node has the id %.80s, and the tree has no node of that name", what, v->str);
    return at;
}

/* a token's bytes (len of type t's value field) into out: 1, 0 not a token of t */
static int tok_bytes(ModAinbModel *m, int t, const char *tok, size_t n, uint8_t *out) {
    char b[1100];
    if (n >= sizeof b) return 0;
    memcpy(b, tok, n), b[n] = 0;
    switch (t) {
    case T_INT: wr32(out, (uint32_t)(int32_t)strtol(b, NULL, 10)); return 1;
    case T_BOOL: wr32(out, !strcmp(b, "true")); return 1;
    case T_FLOAT: wr32(out, (uint32_t)strtoul(b, NULL, 16)); return 1;
    case T_STRING: {
        char jw[80];
        ModJson *j = mod_json_parse(b, n, jw, sizeof jw);
        const int64_t s = j && j->type == MOD_JSON_STRING ? mod_ainb_model_string(m, j->str) : -1;
        mod_json_free(j);
        if (s < 0) return 0;
        wr32(out, (uint32_t)s);
        return 1;
    }
    case T_VEC3: {
        char *p = b;
        for (int i = 0; i < 3; i++) {
            wr32(out + 4 * i, (uint32_t)strtoul(p, &p, 16));
            if (i < 2 && *p++ != ',') return 0;
        }
        return 1;
    }
    }
    return 0;
}
/* a mod's value v of type t into out: 1, or 0 with why */
static int val_bytes(Adding *g, int t, const ModJson *v, uint8_t *out, const char *what) {
    switch (t) {
    case T_INT:
        if (!v || v->type != MOD_JSON_NUMBER || v->num != (double)(int32_t)v->num) return say(g->why, g->cap, "%s is an int: a whole number of 32 bits", what);
        wr32(out, (uint32_t)(int32_t)v->num);
        return 1;
    case T_BOOL:
        if (!v || (v->type != MOD_JSON_TRUE && v->type != MOD_JSON_FALSE)) return say(g->why, g->cap, "%s is a bool: true or false", what);
        wr32(out, v->type == MOD_JSON_TRUE);
        return 1;
    case T_FLOAT:
        if (!v || v->type != MOD_JSON_NUMBER || v->num > 3.4e38 || v->num < -3.4e38) return say(g->why, g->cap, "%s is a float: a number", what);
        wr32(out, fbits((float)v->num));
        return 1;
    case T_STRING: {
        if (!v || v->type != MOD_JSON_STRING || strlen(v->str) > 1023) return say(g->why, g->cap, "%s is a string (at most 1023 bytes)", what);
        const int64_t s = mod_ainb_model_string(g->m, v->str);
        if (s < 0) return say(g->why, g->cap, "out of memory");
        wr32(out, (uint32_t)s);
        return 1;
    }
    case T_VEC3: {
        if (!v || v->type != MOD_JSON_ARRAY || v->count != 3) return say(g->why, g->cap, "%s is a vec3: [x, y, z]", what);
        int i = 0;
        for (const ModJson *e = v->child; e; e = e->next, i++) {
            if (e->type != MOD_JSON_NUMBER) return say(g->why, g->cap, "%s is a vec3: [x, y, z] of numbers", what);
            wr32(out + 4 * i, fbits((float)e->num));
        }
        return 1;
    }
    }
    return say(g->why, g->cap, "%s is a pointer: it has no value", what);
}

static int blob_add(ModAinbBlob *b, const uint8_t *p, size_t n) {
    uint8_t *g = (uint8_t *)realloc(b->p, b->n + n + 1);
    if (!g) return 0;
    b->p = g;
    memcpy(g + b->n, p, n);
    b->n += n;
    return 1;
}

/* the names of a class's parameters of kind k (0 immediate, 1 input), "int Count, float Speed", into out */
static void names_of(const SClass *c, int k, char *out, size_t cap) {
    size_t l = 0;
    out[0] = 0;
    for (int q = 0; q < c->np[k] && l + 1 < cap; q++)
        l += (size_t)snprintf(out + l, cap - l, "%s%s %s", q ? ", " : "", tname[c->p[k][q].t], c->p[k][q].name);
    if (!c->np[k]) snprintf(out, cap, "none");
}

/* one new node, add[k] (its index nold + k) */
static int add_one(Adding *g, int k, const ModJson *d, const char *schema, size_t schema_n, const char *cat) {
    ModAinbModel *m = g->m;
    char what[200];
    snprintf(what, sizeof what, "add[%d] (%s)", k, g->ids[k]);
    const char *kind = jstr(d, "kind"), *cls = jstr(d, "class");
    int type = 0;
    char name[160];
    if (kind && cls) return say(g->why, g->cap, "%s: a new node has a \"kind\" or a \"class\", not both", what);
    if (kind) {
        type = -1;
        for (size_t q = 0; q < sizeof kinds / sizeof *kinds; q++)
            if (!strcmp(kinds[q].kind, kind)) type = kinds[q].type;
        if (type < 0) return say(g->why, g->cap, "%s: \"kind\" is sequence, simultaneous, selector.bool, selector.int or selector.random", what);
        snprintf(name, sizeof name, "#%d", type);
    } else if (cls) {
        snprintf(name, sizeof name, "%s", cls);
    } else {
        return say(g->why, g->cap, "%s: a new node has a \"kind\" (a built-in) or a \"class\" (one of the game's)", what);
    }
    SClass *c = (SClass *)malloc(sizeof *c);
    if (!c) return say(g->why, g->cap, "out of memory");
    schema_class(schema, schema_n, cat, name, c);
    int ok = 1;
    if (!c->found) {
        char near[420];
        schema_near(schema, schema_n, cat, name, near, sizeof near);
        ok = say(g->why, g->cap, "%s: %s is no class the game's %s trees use (the game may not have it there)%s%s%s", what, name,
                 cat, near[0] ? "; near it: " : "", near, near[0] ? "" : "");
    } else if (c->denied) {
        ok = say(g->why, g->cap, "%s: %s may not be a new node: %s", what, kind ? kind : name, c->why);
    }
    /* its parameters and inputs: each named one its class's, of its type */
    const ModJson *params = mod_json_get(d, "params"), *inputs = mod_json_get(d, "inputs");
    for (int pk = 0; ok && pk < 2; pk++) {
        const ModJson *given = pk ? inputs : params;
        if (!given) continue;
        if (given->type != MOD_JSON_OBJECT) {
            ok = say(g->why, g->cap, "%s: \"%s\" is an object of names and values", what, pk ? "inputs" : "params");
            break;
        }
        for (const ModJson *v = given->child; ok && v; v = v->next) {
            int at = -1, other = -1;
            for (int q = 0; q < c->np[pk]; q++)
                if (!strcmp(c->p[pk][q].name, v->key)) at = q;
            for (int q = 0; q < c->np[!pk]; q++)
                if (!strcmp(c->p[!pk][q].name, v->key)) other = q;
            if (at < 0) {
                char list[600];
                names_of(c, pk, list, sizeof list);
                ok = say(g->why, g->cap, "%s: %s has no %s \"%.80s\"%s (its %s: %s)", what, kind ? kind : name, pk ? "input" : "parameter",
                         v->key, other >= 0 ? (pk ? ": it is a parameter, in \"params\"" : ": it is an input, in \"inputs\"") : "",
                         pk ? "inputs" : "parameters", list);
            }
        }
    }
    /* the node's body: its parameters (each of its class's, in its order), inputs, outputs; then its children */
    uint8_t body[MOD_AINB_BODY + 4 * 255 + 40 * 255];
    memset(body, 0, MOD_AINB_BODY);
    for (int pk = 0; ok && pk < 3; pk++) {
        const ModJson *given = pk == 0 ? params : pk == 1 ? inputs : NULL;
        for (int t = 0; ok && t < TYPES; t++) {
            ModAinbBlob *arr = pk == 0 ? &m->imm[t] : &m->io[2 * t + (pk == 2)];
            const unsigned sz = pk == 0 ? imm_size[t] : pk == 1 ? in_size[t] : out_size[t];
            const uint32_t first = (uint32_t)(arr->n / sz);
            uint32_t count = 0;
            for (int q = 0; ok && q < c->np[pk]; q++) {
                const SParam *p = &c->p[pk][q];
                if (p->t != t) continue;
                uint8_t e[24] = {0};
                char w[520];
                snprintf(w, sizeof w, "%s: %s's %s %s", what, kind ? kind : name, pk == 0 ? "parameter" : pk == 1 ? "input" : "output", p->name);
                const int64_t s = mod_ainb_model_string(m, p->name);
                if (s < 0) {
                    ok = say(g->why, g->cap, "out of memory");
                    break;
                }
                wr32(e, (uint32_t)s);
                if (pk == 2) {
                    if (t == T_PTR) {
                        const int64_t pc = mod_ainb_model_string(m, p->cls);
                        if (pc < 0) {
                            ok = say(g->why, g->cap, "out of memory");
                            break;
                        }
                        wr32(e + 4, (uint32_t)pc);
                    }
                } else {
                    if (t == T_PTR) {
                        ok = say(g->why, g->cap, "%s is a pointer: a new node cannot have one yet", w);
                        break;
                    }
                    const ModJson *v = given ? mod_json_get(given, p->name) : NULL;
                    uint8_t *val = pk == 0 ? e + 8 : e + 12;
                    if (pk == 1) wr16(e + 4, 0xFFFF), wr16(e + 6, 0), wr32(e + 8, v ? F_GIVEN : F_DEFAULT);
                    if (v) ok = val_bytes(g, t, v, val, w);
                    else if (!p->val) ok = say(g->why, g->cap, "%s has no default: give it a value", w);
                    else if (!tok_bytes(m, t, p->val, p->val_n, val)) ok = say(g->why, g->cap, "%s: the schema's default is not one", w);
                }
                if (ok && !blob_add(arr, e, sz)) ok = say(g->why, g->cap, "out of memory");
                count++;
            }
            const size_t at = pk == 0 ? 8 * (size_t)t : 0x30 + 8 * (size_t)(2 * t + (pk == 2));
            wr32(body + at, first), wr32(body + at + 4, count);
        }
    }
    /* its children: by its kind's rules, each entry (node, name, extra words) */
    uint8_t ents[255][16];
    unsigned esz = 8;
    int nk = 0;
    const ModJson *children = mod_json_get(d, "children");
    char w[260];
    if (ok && (type == 2 || type == 3)) {
        if (!children || children->type != MOD_JSON_ARRAY || children->count < 1 || children->count > 255)
            ok = say(g->why, g->cap, "%s: a %s's \"children\" is a list of 1 to 255 nodes", what, kind);
        int q = 0;
        for (const ModJson *ch = ok ? children->child : NULL; ok && ch; ch = ch->next, q++) {
            snprintf(w, sizeof w, "%s: children[%d]", what, q);
            const int64_t to = ref_of(g, ch, w);
            if (to < 0) ok = 0;
            else wr32(ents[nk], (uint32_t)to), wr32(ents[nk] + 4, (uint32_t)mod_ainb_model_string(m, "")), nk++;
        }
    } else if (ok && type == 7) {
        static const char *const side[2] = {"true", "false"}, *const label[2] = {"True", "False"};
        if (!children || children->type != MOD_JSON_OBJECT || children->count != 2 || !mod_json_get(children, "true") ||
            !mod_json_get(children, "false"))
            ok = say(g->why, g->cap, "%s: a selector.bool's \"children\" is { true: <node>, false: <node> }", what);
        for (int s = 0; ok && s < 2; s++) {
            snprintf(w, sizeof w, "%s: children.%s", what, side[s]);
            const int64_t to = ref_of(g, mod_json_get(children, side[s]), w), lab = mod_ainb_model_string(m, label[s]);
            if (to < 0 || lab < 0) ok = 0;
            else wr32(ents[nk], (uint32_t)to), wr32(ents[nk] + 4, (uint32_t)lab), nk++;
        }
    } else if (ok && type == 1) {
        const ModJson *cases = mod_json_get(d, "cases"), *def = mod_json_get(d, "default");
        esz = 16;
        if (!cases || cases->type != MOD_JSON_ARRAY || cases->count < 1 || cases->count > 254 || !def)
            ok = say(g->why, g->cap, "%s: a selector.int has \"cases\" (1 to 254 of { is: <int>, child: <node> }) and \"default\": <node>", what);
        int q = 0;
        for (const ModJson *cs = ok ? cases->child : NULL; ok && cs; cs = cs->next, q++) {
            const ModJson *is = cs->type == MOD_JSON_OBJECT ? mod_json_get(cs, "is") : NULL;
            snprintf(w, sizeof w, "%s: cases[%d]", what, q);
            if (!is || is->type != MOD_JSON_NUMBER || is->num != (double)(int32_t)is->num || cs->count != 2) {
                ok = say(g->why, g->cap, "%s is { is: <a whole number>, child: <node> }", w);
                break;
            }
            for (int r = 0; r < nk; r++)
                if ((int32_t)rd32(ents[r] + 12) == (int32_t)is->num) ok = say(g->why, g->cap, "%s: case %d is there twice", w, (int)is->num);
            const int64_t to = ok ? ref_of(g, mod_json_get(cs, "child"), w) : -1;
            if (to < 0) ok = 0;
            else {
                memset(ents[nk], 0, 16);
                wr32(ents[nk], (uint32_t)to), wr32(ents[nk] + 4, (uint32_t)mod_ainb_model_string(m, "")), wr32(ents[nk] + 12, (uint32_t)(int32_t)is->num);
                nk++;
            }
        }
        snprintf(w, sizeof w, "%s: default", what);
        const int64_t to = ok ? ref_of(g, def, w) : -1;
        if (ok && to < 0) ok = 0;
        else if (ok) memset(ents[nk], 0, 16), wr32(ents[nk], (uint32_t)to), wr32(ents[nk] + 4, (uint32_t)mod_ainb_model_string(m, "")), nk++;
    } else if (ok && type == 6) {
        const ModJson *weights = mod_json_get(d, "weights");
        esz = 16;
        if (!children || children->type != MOD_JSON_ARRAY || children->count < 1 || children->count > 255 ||
            (weights && (weights->type != MOD_JSON_ARRAY || weights->count != children->count)))
            ok = say(g->why, g->cap, "%s: a selector.random's \"children\" is a list of 1 to 255 nodes, \"weights\" (each 1 when left out) one number a child", what);
        const ModJson *wt = ok && weights ? weights->child : NULL;
        int q = 0;
        for (const ModJson *ch = ok ? children->child : NULL; ok && ch; ch = ch->next, q++) {
            snprintf(w, sizeof w, "%s: children[%d]", what, q);
            const double weight = wt ? wt->num : 1.0;
            if (wt && (wt->type != MOD_JSON_NUMBER || !(wt->num > 0) || wt->num > 3.4e38)) {
                ok = say(g->why, g->cap, "%s: weights[%d] is a number above 0", what, q);
                break;
            }
            const int64_t to = ref_of(g, ch, w);
            if (to < 0) ok = 0;
            else {
                memset(ents[nk], 0, 16);
                wr32(ents[nk], (uint32_t)to), wr32(ents[nk] + 4, (uint32_t)mod_ainb_model_string(m, "")), wr32(ents[nk] + 12, fbits((float)weight));
                nk++;
            }
            if (wt) wt = wt->next;
        }
    } else if (ok && type == 0) {
        if (children && (children->type != MOD_JSON_OBJECT || children->count > c->nslots)) {
            char list[400] = "";
            for (int s = 0, l = 0; s < c->nslots; s++) l += snprintf(list + l, sizeof list - (size_t)l, "%s%s", s ? ", " : "", c->slot[s]);
            ok = say(g->why, g->cap, "%s: %s's \"children\" is an object by its slots (%s)", what, name, c->nslots ? list : "it has none");
        }
        for (const ModJson *ch = ok && children ? children->child : NULL; ok && ch; ch = ch->next) {
            int s = -1;
            for (int q = 0; q < c->nslots; q++)
                if (!strcmp(c->slot[q], ch->key)) s = q;
            snprintf(w, sizeof w, "%s: children.%s", what, ch->key);
            if (s < 0) {
                ok = say(g->why, g->cap, "%s: %s has no child slot %.60s", w, name, ch->key);
                break;
            }
            const int64_t to = ref_of(g, ch, w), lab = mod_ainb_model_string(m, ch->key);
            if (to < 0 || lab < 0) ok = 0;
            else wr32(ents[nk], (uint32_t)to), wr32(ents[nk] + 4, (uint32_t)lab), nk++;
        }
    }
    if (ok && type != 0 && type != 1 && type != 6 && mod_json_get(d, "cases")) ok = say(g->why, g->cap, "%s: \"cases\" is a selector.int's", what);
    /* the record and body: the links of type 2 its children, their entries after the offset table */
    if (ok) {
        body[0x90 + 4] = (uint8_t)nk;
        for (int t = 3; t < 10; t++) body[0x91 + 2 * t] = (uint8_t)nk;
        size_t bn = MOD_AINB_BODY + 4 * (size_t)nk;
        for (int q = 0; q < nk; q++) {
            wr32(body + MOD_AINB_BODY + 4 * q, (uint32_t)bn);
            memcpy(body + bn, ents[q], esz);
            bn += esz;
        }
        uint8_t rec[MOD_AINB_NODE] = {0};
        const int64_t nm = mod_ainb_model_string(m, type ? "" : name);
        wr16(rec, (uint16_t)type);
        wr32(rec + 8, (uint32_t)(nm < 0 ? 0 : nm));
        wr32(rec + 0xC, type ? 0 : murmur3(name));
        wr32(rec + 0x20, (uint32_t)(m->attidx.n / 4));
        /* a GUID of its own: of the tree's name, its id and its place, none of the file's */
        const char *file = mod_ainb_model_str(m, m->h[MOD_AINB_H_FILE]);
        for (uint32_t salt = 0;; salt++) {
            char seed[300];
            for (int q = 0; q < 4; q++) {
                snprintf(seed, sizeof seed, "%s/%s/%d/%u/%d", file ? file : "", g->ids[k], k, (unsigned)salt, q);
                wr32(rec + 0x2C + 4 * q, murmur3(seed));
            }
            int dup = 0;
            for (uint32_t i = 0; i < m->nnodes && !dup; i++) dup = !memcmp(m->nodes[i].rec + 0x2C, rec + 0x2C, 16);
            if (!dup) break;
        }
        if (nm < 0 || mod_ainb_model_append(m, rec, body, bn, nk) < 0) ok = say(g->why, g->cap, "%s: out of memory, or too many nodes", what);
    }
    free(c);
    return ok;
}

int mod_ainb_add(const uint8_t *src, size_t n, const ModJson *add, const char *schema, size_t schema_n, uint8_t **out,
                 size_t *out_n, char *why, size_t why_cap) {
    *out = NULL, *out_n = 0;
    if (!add || add->type != MOD_JSON_ARRAY || add->count < 1 || add->count > MOD_AINB_ADD_MAX)
        return say(why, why_cap, "\"add\" is a list of 1 to %d new nodes", MOD_AINB_ADD_MAX);
    if (!schema || schema_n < 23 || memcmp(schema, "longshot ainb schema 1\n", 23))
        return say(why, why_cap, "the game's tree schema (modcache/%s) is not there: the tree's new nodes cannot be checked", MOD_AINB_SCHEMA_FILE);
    char mw[200];
    ModAinbModel *m = mod_ainb_model_read(src, n, mw, sizeof mw);
    if (!m) return say(why, why_cap, "the tree is not one nodes can be added to: %s", mw);
    if (m->repl.n >= 4 && rd16(m->repl.p + 2))
        return mod_ainb_model_free(m), say(why, why_cap, "the tree has a child-replacement table: nodes cannot be added to it yet");
    const char *cat = mod_ainb_model_str(m, m->h[MOD_AINB_H_CAT]);
    char catb[64];
    snprintf(catb, sizeof catb, "%s", cat ? cat : "");
    Adding *g = (Adding *)calloc(1, sizeof *g);
    if (!g) return mod_ainb_model_free(m), say(why, why_cap, "out of memory");
    g->m = m, g->add = add, g->nold = m->nnodes, g->why = why, g->cap = why_cap;
    int ok = 1;
    if (m->nnodes + (uint32_t)add->count > MOD_AINB_NODES_MAX) ok = say(why, why_cap, "the tree would have too many nodes");
    for (const ModJson *d = add->child; ok && d; d = d->next, g->nadd++) {
        const char *id = d->type == MOD_JSON_OBJECT ? jstr(d, "id") : NULL;
        if (!id || !*id || strlen(id) >= sizeof g->ids[0]) {
            ok = say(why, why_cap, "add[%d]: a new node has an \"id\" (1 to 31 bytes)", g->nadd);
            break;
        }
        for (int q = 0; q < g->nadd; q++)
            if (!strcmp(g->ids[q], id)) ok = say(why, why_cap, "add[%d]: the id %s is there twice", g->nadd, id);
        snprintf(g->ids[g->nadd], sizeof g->ids[0], "%s", id);
    }
    int k = 0;
    for (const ModJson *d = ok ? add->child : NULL; ok && d; d = d->next, k++) ok = add_one(g, k, d, schema, schema_n, catb);
    if (ok && !(*out = mod_ainb_model_write(m, out_n))) ok = say(why, why_cap, "the tree would be too large");
    free(g);
    mod_ainb_model_free(m);
    return ok;
}

/* ================================================================ the check =========================================== */
static int same_blob(const ModAinbBlob *a, const ModAinbBlob *b) { return a->n == b->n && (!a->n || !memcmp(a->p, b->p, a->n)); }

int mod_ainb_add_check(const uint8_t *src, size_t n, const uint8_t *made, size_t made_n, int nadd, const uint8_t *touched,
                       int bb_changed, char *why, size_t why_cap) {
    char w[200];
    ModAinbModel *a = mod_ainb_model_read(src, n, w, sizeof w), *b = a ? mod_ainb_model_read(made, made_n, w, sizeof w) : NULL;
    uint8_t *state = NULL;
    uint32_t *stack = NULL;
    int ok = 1;
    if (!b) ok = say(why, why_cap, "the tree made is not one the strict reader takes back: %s", w);
    else if (b->nnodes != a->nnodes + (uint32_t)nadd) ok = say(why, why_cap, "the tree made has %u nodes, not %u", (unsigned)b->nnodes, (unsigned)(a->nnodes + (uint32_t)nadd));
    for (uint32_t i = 0; ok && i < a->nnodes; i++)
        if (!touched[i] && !mod_ainb_model_same_node(a, i, b, i)) ok = say(why, why_cap, "node %u changed, which nothing named", (unsigned)i);
    if (ok) {   /* the sections that hold no node: the same */
        const ModAinbBlob *x[] = {&a->attidx, &a->multi, &a->resident, &a->query, &a->exb, &a->module, &a->action, &a->hash, &a->repl, &a->x6c, &a->enumr},
                          *y[] = {&b->attidx, &b->multi, &b->resident, &b->query, &b->exb, &b->module, &b->action, &b->hash, &b->repl, &b->x6c, &b->enumr};
        for (size_t s = 0; ok && s < sizeof x / sizeof *x; s++)
            if (!same_blob(x[s], y[s])) ok = say(why, why_cap, "a section of the tree changed that nothing named");
        if (ok && a->natts != b->natts) ok = say(why, why_cap, "the tree's attachments changed");
        for (uint32_t k = 0; ok && k < a->natts; k++)   /* (an entry's +4, its body's offset, moves with the file) */
            if (memcmp(a->atts[k], b->atts[k], 4) || memcmp(a->atts[k] + 8, b->atts[k] + 8, sizeof *a->atts - 8))
                ok = say(why, why_cap, "the tree's attachments changed");
        if (ok && (a->bb.n != b->bb.n || (!bb_changed && !same_blob(&a->bb, &b->bb)))) ok = say(why, why_cap, "the tree's blackboard changed");
        if (ok && (b->pool.n < a->pool.n || memcmp(a->pool.p, b->pool.p, a->pool.n))) ok = say(why, why_cap, "the tree's strings moved");
        if (ok && a->cmds.n != b->cmds.n) ok = say(why, why_cap, "the tree's commands changed");
        for (size_t c = 0; ok && c < a->cmds.n / MOD_AINB_COMMAND; c++) {
            const uint8_t *p = a->cmds.p + MOD_AINB_COMMAND * c, *q = b->cmds.p + MOD_AINB_COMMAND * c;
            if (memcmp(p, q, 0x14) || rd16(p + 0x16) != rd16(q + 0x16)) ok = say(why, why_cap, "command %zu changed", c);
        }
        static const int keep[] = {MOD_AINB_H_NCMD, MOD_AINB_H_NOUT, MOD_AINB_H_CAT, MOD_AINB_H_CATNUM, MOD_AINB_H_X54, MOD_AINB_H_X58};
        for (size_t k = 0; ok && k < sizeof keep / sizeof *keep; k++)
            if (a->h[keep[k]] != b->h[keep[k]]) ok = say(why, why_cap, "the tree's header changed");
    }
    /* every link a node of it; the child links with no cycle; every new node reached from a command */
    for (uint32_t i = 0; ok && i < b->nnodes; i++) {
        for (int lt = 0; ok && lt < 10; lt++) {
            if (lt == 3) continue;   /* (a resident update's entry: an index of its section) */
            const int nk = mod_ainb_model_links(b, i, lt, -1, NULL, NULL);
            for (int k = 0; ok && k < nk; k++) {
                const uint8_t *e = NULL;
                size_t sz = 0;
                if (mod_ainb_model_links(b, i, lt, k, &e, &sz) != nk || !e) ok = say(why, why_cap, "node %u's links are out of place", (unsigned)i);
                else if (rd32(e) >= b->nnodes && !(lt == 2 && rd32(e) == 0x7FFF)) ok = say(why, why_cap, "node %u links to no node (%u)", (unsigned)i, (unsigned)rd32(e));
            }
        }
        for (int t = 0; ok && t < TYPES; t++) {
            const uint8_t *pp = b->nodes[i].body.p + 0x30 + 16 * (size_t)t;
            const uint32_t first = rd32(pp), count = rd32(pp + 4);
            if ((uint64_t)(first + (uint64_t)count) * in_size[t] > b->io[2 * t].n) {
                ok = say(why, why_cap, "node %u's inputs are outside their array", (unsigned)i);
                break;
            }
            for (uint32_t k = 0; ok && k < count; k++) {
                const uint8_t *e = b->io[2 * t].p + (size_t)(first + k) * in_size[t] + (t == T_PTR ? 8 : 4);
                const int src_node = (int16_t)rd16(e);
                if (src_node >= 0 && (uint32_t)src_node >= b->nnodes) ok = say(why, why_cap, "node %u's input comes from no node", (unsigned)i);
            }
        }
    }
    for (size_t c = 0; ok && c < b->cmds.n / MOD_AINB_COMMAND; c++)
        if (rd16(b->cmds.p + MOD_AINB_COMMAND * c + 0x14) >= b->nnodes) ok = say(why, why_cap, "command %zu starts at no node", c);
    if (ok && (!(state = (uint8_t *)calloc(b->nnodes + 1, 1)) || !(stack = (uint32_t *)malloc(sizeof *stack * 2 * (b->nnodes + 1)))))
        ok = say(why, why_cap, "out of memory");
    /* (a walk of the child links from each node: 1 on the path, 2 done; a node met again on the path is a cycle) */
    for (uint32_t r = 0; ok && r < b->nnodes; r++) {
        if (state[r]) continue;
        uint32_t sp = 0;
        stack[sp++] = r, stack[sp++] = 0, state[r] = 1;
        while (ok && sp) {
            const uint32_t i = stack[sp - 2], k = stack[sp - 1];
            const int nk = mod_ainb_model_links(b, i, 2, -1, NULL, NULL);
            if ((int)k >= nk) {
                state[i] = 2, sp -= 2;
                continue;
            }
            stack[sp - 1]++;
            const uint8_t *e = NULL;
            if (mod_ainb_model_links(b, i, 2, (int)k, &e, NULL) != nk || !e) continue;
            const uint32_t to = rd32(e);
            if (to == 0x7FFF) continue;
            if (state[to] == 1) ok = say(why, why_cap, "node %u leads back to itself through its children", (unsigned)to);
            else if (!state[to]) state[to] = 1, stack[sp++] = to, stack[sp++] = 0;
        }
    }
    if (ok) {   /* reached from a command */
        memset(state, 0, b->nnodes);
        uint32_t sp = 0;
        for (size_t c = 0; c < b->cmds.n / MOD_AINB_COMMAND; c++) {
            const uint16_t root = rd16(b->cmds.p + MOD_AINB_COMMAND * c + 0x14);
            if (!state[root]) state[root] = 1, stack[sp++] = root;
        }
        while (sp) {
            const uint32_t i = stack[--sp];
            const int nk = mod_ainb_model_links(b, i, 2, -1, NULL, NULL);
            for (int k = 0; k < nk; k++) {
                const uint8_t *e = NULL;
                if (mod_ainb_model_links(b, i, 2, k, &e, NULL) != nk || !e) continue;
                const uint32_t to = rd32(e);
                if (to < b->nnodes && !state[to]) state[to] = 1, stack[sp++] = to;
            }
        }
        for (uint32_t i = a->nnodes; ok && i < b->nnodes; i++)
            if (!state[i]) ok = say(why, why_cap, "add[%u]: no command reaches it (link it from a node of the tree, or make it a command's root)", (unsigned)(i - a->nnodes));
    }
    free(state), free(stack);
    mod_ainb_model_free(a), mod_ainb_model_free(b);
    return ok;
}
