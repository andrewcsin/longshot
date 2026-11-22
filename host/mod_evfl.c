/* (longshot) Event flow patches (mod_evfl.h has the ops and how the file is written). Longshot's own. The layouts read here
   are the BFEVFL's (versions 0x300 and 0x400), as the evfl library (github.com/leoetlino/evfl) documents them; the
   dictionary's tree is Nintendo's DIC, built as that library builds it, so the game's lookup of a param by its name finds
   it. Every read is bounded by the file's size: a malformed file is refused whole, never read past. */
#include "mod_evfl.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the file's layout (BFEVFL) */
#define HDR_VERSION 0x08
#define HDR_RELT 0x18          /* u32: the relocation table's offset */
#define HDR_SIZE 0x1c          /* u32: the file's size */
#define HDR_FLOWCHARTS 0x20    /* u16: 0 or 1 */
#define HDR_FLOWCHART_PTR 0x28 /* u64: where the flowchart's pointer is */
#define FC_COUNTS 0x10         /* u16 x5: actors, actions, queries, events, entry points */
#define FC_EVENTS_N 0x16
#define FC_ACTORS 0x28
#define FC_EVENTS 0x30
#define FC_ENTRIES 0x40
#define ACTOR_SIZE 0x38        /* name, sub name, argument name, actions, queries, params, 4 u16 */
#define ACTOR_ACTIONS 0x18
#define ACTOR_QUERIES 0x20
#define ACTOR_NACTIONS 0x30
#define ACTOR_NQUERIES 0x32
#define ENTRY_SIZE 0x20
#define ENTRY_MAIN 0x1c        /* u16: the entry point's first event */
/* an event: its name (a pointer), its type (u8 at +8), then its type's fields from +0xa */
enum { EV_ACTION, EV_SWITCH, EV_FORK, EV_JOIN, EV_SUBFLOW, EV_SUBFLOW_SWITCH, EV_RETURN };
#define EV_TYPE 0x08
#define EV_A 0x0a              /* u16: next (action, join, subflow), the cases' count (switches), the forks' (fork) */
#define EV_B 0x0c              /* u16: the actor (action, switch), the join (fork) */
#define EV_C 0x0e              /* u16: the action or the query */
#define EV_PARAMS 0x10         /* u64: params (action, switch, subflow, subflow switch), the forks' array (fork) */
#define EV_CASES 0x18          /* u64: the cases (switch, subflow switch) */
#define NONE 0xffff
/* a container item's types (ContainerDataType) */
enum { CT_CONTAINER = 1, CT_INT = 2, CT_BOOL = 3, CT_FLOAT = 4, CT_STRING = 5 };

static uint16_t r16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t r32(const uint8_t *p) { return (uint32_t)r16(p) | (uint32_t)r16(p + 2) << 16; }
static uint64_t r64(const uint8_t *p) { return (uint64_t)r32(p) | (uint64_t)r32(p + 4) << 32; }
static void w16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *p, uint32_t v) { w16(p, v & 0xffff), w16(p + 2, v >> 16); }
static void w64(uint8_t *p, uint64_t v) { w32(p, (uint32_t)v), w32(p + 4, (uint32_t)(v >> 32)); }

static int say(char *why, size_t cap, const char *fmt, ...) {
    if (why && cap) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(why, cap, fmt, ap);
        va_end(ap);
    }
    return 0;
}

/* ---- a growing output, and the pointers it holds (the relocation table's) */
typedef struct {
    uint8_t *p;
    size_t n, cap;
    int bad;
} Buf;

static size_t room(Buf *b, size_t n) {   /* n zero bytes at the end: their offset */
    if (b->bad) return 0;
    if (n > MOD_EVFL_MAX || b->n + n > MOD_EVFL_MAX) return b->bad = 1, 0;   /* (before realloc: it may move the block) */
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->n + n) cap *= 2;
        uint8_t *g = (uint8_t *)realloc(b->p, cap);
        if (!g) return b->bad = 1, 0;
        b->p = g, b->cap = cap;
    }
    memset(b->p + b->n, 0, n);
    const size_t at = b->n;
    b->n += n;
    return at;
}
static void align(Buf *b, size_t a) {
    if (b->n % a) room(b, a - b->n % a);
}
static size_t put(Buf *b, const void *d, size_t n) {
    const size_t at = room(b, n);
    if (!b->bad) memcpy(b->p + at, d, n);
    return at;
}

typedef struct {
    uint32_t *v;
    int n, cap, bad;
} Ptrs;

static void ptr_add(Ptrs *s, size_t at) {
    if (s->bad) return;
    if (s->n == s->cap) {
        const int cap = s->cap ? s->cap * 2 : 1024;
        uint32_t *g = (uint32_t *)realloc(s->v, sizeof *g * (size_t)cap);
        if (!g) {
            s->bad = 1;
            return;
        }
        s->v = g, s->cap = cap;
    }
    s->v[s->n++] = (uint32_t)at;
}
static int ptr_has(const Ptrs *s, uint32_t at) {   /* (s sorted) */
    int lo = 0, hi = s->n - 1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (s->v[mid] == at) return 1;
        if (s->v[mid] < at) lo = mid + 1;
        else hi = mid - 1;
    }
    return 0;
}
static int u32_cmp(const void *a, const void *b) {
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

/* ---- texts written after the new data: each slot that points to one, filled in at the end */
typedef struct {
    size_t slot;         /* the u64 to point at it */
    char *s;
} Text;
typedef struct {
    Text *v;
    int n, cap, bad;
} Texts;

static void text_at(Texts *t, Ptrs *ptrs, size_t slot, const char *s, size_t len) {
    if (t->bad) return;
    if (t->n == t->cap) {
        const int cap = t->cap ? t->cap * 2 : 64;
        Text *g = (Text *)realloc(t->v, sizeof *g * (size_t)cap);
        if (!g) {
            t->bad = 1;
            return;
        }
        t->v = g, t->cap = cap;
    }
    char *c = (char *)malloc(len + 1);
    if (!c) {
        t->bad = 1;
        return;
    }
    memcpy(c, s, len), c[len] = 0;
    t->v[t->n].slot = slot, t->v[t->n++].s = c;
    ptr_add(ptrs, slot);
}

/* ---- the DIC: Nintendo's radix tree over the names (as evfl/dic.py builds it), each name a big-endian number */
typedef struct {
    const char *s;
    size_t len;
    int bit, child[2], parent;
} Node;

static int bit_of(const char *s, size_t len, int b) {   /* (bit b counted from the lowest; none below 0: python's b & 0xffffffff) */
    if (b < 0 || (size_t)(b / 8) >= len) return 0;
    return ((unsigned char)s[len - 1 - (size_t)(b / 8)] >> (b % 8)) & 1;
}
static int bit_length(const char *s, size_t len) {
    for (size_t i = 0; i < len; i++)
        if (s[i])
            for (int k = 7; k >= 0; k--)
                if ((unsigned char)s[i] >> k & 1) return (int)((len - 1 - i) * 8) + k + 1;
    return 0;
}
static int mismatch(const Node *a, const Node *b) {
    const int la = bit_length(a->s, a->len), lb = bit_length(b->s, b->len), n = la > lb ? la : lb;
    for (int i = 0; i < n; i++)
        if (bit_of(a->s, a->len, i) != bit_of(b->s, b->len, i)) return i;
    return -1;
}
static int first_1bit(const char *s, size_t len) {
    const int n = bit_length(s, len);
    for (int i = 0; i < n; i++)
        if (bit_of(s, len, i)) return i;
    return 0;
}

typedef struct {
    Node v[64];
    int n;
} Tree;

static void tree_init(Tree *t) {
    memset(t, 0, sizeof *t);
    t->v[0] = (Node){"", 0, -1, {0, 0}, 0};
    t->n = 1;
}
/* (Tree.search) */
static int tree_search(const Tree *t, const Node *d, int prev) {
    if (t->v[0].child[0] == 0) return 0;
    int node = t->v[0].child[0], p = node;
    for (;;) {
        p = node;
        node = t->v[node].child[bit_of(d->s, d->len, t->v[node].bit)];
        if (t->v[node].bit <= t->v[p].bit) break;
    }
    return prev ? p : node;
}
/* (Tree.insert: the three cases as the library has them) */
static int tree_insert(Tree *t, const char *s, size_t len) {
    if (t->n >= (int)(sizeof t->v / sizeof t->v[0])) return 0;
    Node *d = &t->v[t->n];
    *d = (Node){s, len, 0, {0, 0}, 0};
    int cur = tree_search(t, d, 1);
    const int bit = mismatch(&t->v[cur], d);
    if (bit < 0) return 0;   /* (a name twice) */
    while (bit < t->v[t->v[cur].parent].bit) cur = t->v[cur].parent;
    const int me = t->n;
    if (bit < t->v[cur].bit) {
        d->bit = bit, d->parent = t->v[cur].parent;
        d->child[0] = d->child[1] = me;
        d->child[bit_of(s, len, bit) ^ 1] = cur;
        Node *par = &t->v[t->v[cur].parent];
        par->child[bit_of(s, len, par->bit)] = me;
        t->v[cur].parent = me;
    } else if (bit > t->v[cur].bit) {
        d->bit = bit, d->parent = cur;
        d->child[0] = d->child[1] = me;
        d->child[bit_of(s, len, bit) ^ 1] = bit_of(t->v[cur].s, t->v[cur].len, bit) == (bit_of(s, len, bit) ^ 1) ? cur : 0;
        t->v[cur].child[bit_of(s, len, t->v[cur].bit)] = me;
    } else {
        int nb = first_1bit(s, len);
        const int other = t->v[cur].child[bit_of(s, len, bit)];
        if (other != 0) nb = mismatch(&t->v[other], d);
        d->bit = nb, d->parent = cur;
        d->child[0] = d->child[1] = me;
        d->child[bit_of(s, len, nb) ^ 1] = other;
        t->v[cur].child[bit_of(s, len, bit)] = me;
    }
    t->n++;
    return 1;
}

/* ---- the flow as read */
typedef struct {
    const uint8_t *b;
    size_t n;
    size_t es;              /* an event's size */
    uint64_t fc, events, actors, entries;
    int nevents, nactors, nentries;
    uint32_t relt;
} Flow;

static int in(const Flow *f, uint64_t at, uint64_t n) { return at <= f->n && n <= f->n - at; }

/* a pascal string at a pointer: its text and length, NULL when it is not one inside the file */
static const char *pstr(const Flow *f, uint64_t at, size_t *len) {
    if (!in(f, at, 3)) return NULL;
    const size_t l = r16(f->b + at);
    if (!in(f, at + 2, l + 1) || f->b[at + 2 + l]) return NULL;
    *len = l;
    return (const char *)f->b + at + 2;
}

static int flow_read(Flow *f, const uint8_t *b, size_t n, char *why, size_t cap) {
    memset(f, 0, sizeof *f);
    f->b = b, f->n = n;
    if (n < 0x48 || memcmp(b, "BFEVFL\0\0", 8)) return say(why, cap, "not an event flow (BFEVFL)");
    const uint16_t version = r16(b + HDR_VERSION);
    if (version != 0x300 && version != 0x400) return say(why, cap, "an event flow of version 0x%x (0x300 and 0x400 are read)", version);
    if (r16(b + 0xc) != 0xfeff) return say(why, cap, "an event flow of the other byte order");
    f->es = version >= 0x400 ? 0x30 : 0x28;
    f->relt = r32(b + HDR_RELT);
    if (r16(b + HDR_FLOWCHARTS) != 1 || !in(f, r64(b + HDR_FLOWCHART_PTR), 8)) return say(why, cap, "an event flow with no flowchart");
    f->fc = r64(b + r64(b + HDR_FLOWCHART_PTR));
    if (!in(f, f->fc, 0x48) || memcmp(b + f->fc, "EVFL", 4)) return say(why, cap, "an event flow whose flowchart is not one");
    f->nactors = r16(b + f->fc + FC_COUNTS), f->nevents = r16(b + f->fc + FC_EVENTS_N), f->nentries = r16(b + f->fc + 0x18);
    f->actors = r64(b + f->fc + FC_ACTORS), f->events = r64(b + f->fc + FC_EVENTS), f->entries = r64(b + f->fc + FC_ENTRIES);
    if ((f->nactors && !in(f, f->actors, (uint64_t)f->nactors * ACTOR_SIZE)) || !in(f, f->events, (uint64_t)f->nevents * f->es) ||
        (f->nentries && !in(f, f->entries, (uint64_t)f->nentries * ENTRY_SIZE)))
        return say(why, cap, "an event flow whose actors, events or entry points are not inside it");
    if (f->relt % 8 || !in(f, f->relt, 16) || memcmp(b + f->relt, "RELT", 4) || f->relt < f->entries)
        return say(why, cap, "an event flow whose relocation table is not one");
    return 1;
}

/* the relocation table's pointers, sorted: 1, or 0 when it is not one */
static int relt_read(const Flow *f, Ptrs *out) {
    const uint8_t *t = f->b + f->relt;
    const uint32_t nsections = r32(t + 8);
    if (nsections > 64 || !in(f, f->relt + 16, (uint64_t)nsections * 24)) return 0;
    const uint64_t entries = f->relt + 16 + (uint64_t)nsections * 24;
    for (uint32_t k = 0; k < nsections; k++) {
        const uint8_t *s = t + 16 + k * 24;
        const uint32_t base = r32(s + 8), first = r32(s + 16), count = r32(s + 20);
        if (!in(f, entries + (uint64_t)first * 8, (uint64_t)count * 8)) return 0;
        for (uint32_t e = 0; e < count; e++) {
            const uint8_t *x = f->b + entries + (uint64_t)(first + e) * 8;
            const uint32_t at = r32(x), bits = r32(x + 4);
            for (int i = 0; i < 32; i++)
                if (bits >> i & 1) ptr_add(out, (uint64_t)base + at + 8u * (uint32_t)i);
        }
    }
    if (out->bad) return 0;
    qsort(out->v, (size_t)out->n, sizeof *out->v, u32_cmp);
    return 1;
}

/* ---- the ops */
typedef struct {
    char name[160];       /* "<mod>.<id>" */
    char id[32];
    int type;             /* EV_ACTION or EV_SWITCH */
    int actor, verb;      /* the actor, its action or query */
    int next;             /* (action) the next event, NONE */
    int cases[2];         /* (branch) flag clear, flag set */
    const ModJson *params;   /* (action) the op's params object, NULL none */
    char flag[256];       /* (branch) the flag's name */
} New;

typedef struct {
    Flow f;
    uint8_t *ev;          /* the events, the new ones after the game's: (nevents + nnew) * es bytes, the game's copied */
    uint8_t *file;        /* a copy of the game's file up to its relocation table: the old switches' cases, the forks,
                             the entry points are changed in it */
    New *nw;
    int nnew, nbranch;
    const char *prefix;
} Work;

static int actor_find(const Work *w, const char *name) {
    for (int i = 0; i < w->f.nactors; i++) {
        size_t len;
        const char *s = pstr(&w->f, r64(w->f.b + w->f.actors + (uint64_t)i * ACTOR_SIZE), &len);
        if (s && strlen(name) == len && !memcmp(s, name, len)) return i;
    }
    return -1;
}
/* the index of name in the actor's actions (queries: 1) list, -1 none */
static int verb_find(const Work *w, int actor, int queries, const char *name) {
    const uint8_t *a = w->f.b + w->f.actors + (uint64_t)actor * ACTOR_SIZE;
    const uint64_t list = r64(a + (queries ? ACTOR_QUERIES : ACTOR_ACTIONS));
    const int n = r16(a + (queries ? ACTOR_NQUERIES : ACTOR_NACTIONS));
    if (n && !in(&w->f, list, (uint64_t)n * 8)) return -1;
    for (int i = 0; i < n; i++) {
        size_t len;
        const char *s = pstr(&w->f, r64(w->f.b + list + (uint64_t)i * 8), &len);
        if (s && strlen(name) == len && !memcmp(s, name, len)) return i;
    }
    return -1;
}
/* an event by an id of this patch's ops (first) or its name in the flow: its index, -1 none */
static int event_find(const Work *w, const char *name) {
    for (int i = 0; i < w->nnew; i++)
        if (!strcmp(w->nw[i].id, name)) return w->f.nevents + i;
    for (int i = 0; i < w->f.nevents; i++) {
        size_t len;
        const char *s = pstr(&w->f, r64(w->ev + (uint64_t)i * w->f.es), &len);
        if (s && strlen(name) == len && !memcmp(s, name, len)) return i;
    }
    return -1;
}

static void index_swap(uint8_t *p, int from, int to) {
    if (r16(p) == (uint16_t)from) w16(p, (uint32_t)to);
}
/* every reference to event from now names to: the events' nexts, the switches' cases, the forks' branches (never a
   fork's join) and the entry points' first events; skip: the event that must keep its own (the new check) */
static void redirect(Work *w, int from, int to, int skip) {
    const Flow *f = &w->f;
    for (int i = 0; i < f->nevents; i++) {
        uint8_t *e = w->ev + (uint64_t)i * f->es;
        const int type = e[EV_TYPE];
        if (type == EV_ACTION || type == EV_JOIN || type == EV_SUBFLOW) index_swap(e + EV_A, from, to);
        else if (type == EV_SWITCH || type == EV_SUBFLOW_SWITCH) {
            const uint64_t cases = r64(e + EV_CASES);
            const int n = r16(e + EV_A);
            if (cases + (uint64_t)n * 8 <= f->relt)
                for (int k = 0; k < n; k++) index_swap(w->file + cases + (uint64_t)k * 8 + 4, from, to);
        } else if (type == EV_FORK) {
            const uint64_t forks = r64(e + EV_PARAMS);
            const int n = r16(e + EV_A);
            if (forks + (uint64_t)n * 2 <= f->relt)
                for (int k = 0; k < n; k++) index_swap(w->file + forks + (uint64_t)k * 2, from, to);
        }
    }
    for (int i = 0; i < w->nnew; i++) {
        if (f->nevents + i == skip) continue;
        New *x = &w->nw[i];
        if (x->type == EV_ACTION && x->next == from) x->next = to;
        for (int k = 0; x->type == EV_SWITCH && k < 2; k++)
            if (x->cases[k] == from) x->cases[k] = to;
    }
    for (int i = 0; i < f->nentries; i++) index_swap(w->file + f->entries + (uint64_t)i * ENTRY_SIZE + ENTRY_MAIN, from, to);
}

static const char *op_str(const ModJson *op, const char *key) {
    return mod_json_string(mod_patch_json_get(op, key), NULL);
}

/* one op on the work: 1, or 0 with why */
static int apply_one(Work *w, const ModJson *op, char *why, size_t cap) {
    const char *kind = op_str(op, "op"), *id = op_str(op, "id");
    if (!kind || !id) return say(why, cap, "an op is checked as the file is read: this one was not");
    if (w->nnew >= MOD_EVFL_NEW || w->f.nevents + w->nnew >= NONE - 1) return say(why, cap, "the flow has as many events as it can");
    for (int i = 0; i < w->nnew; i++)
        if (!strcmp(w->nw[i].id, id)) return say(why, cap, "the id \"%.40s\" is this patch's already", id);
    New x;
    memset(&x, 0, sizeof x);
    snprintf(x.id, sizeof x.id, "%s", id);
    if ((size_t)snprintf(x.name, sizeof x.name, "%s.%s", w->prefix, id) >= sizeof x.name)
        return say(why, cap, "the new event's name would be over %d bytes", (int)sizeof x.name - 1);
    if (event_find(w, x.name) >= 0) return say(why, cap, "the flow has an event named \"%.80s\" already", x.name);
    if (!strcmp(kind, "action")) {
        const char *actor = op_str(op, "actor"), *action = op_str(op, "action"), *next = op_str(op, "next");
        x.type = EV_ACTION;
        if ((x.actor = actor_find(w, actor)) < 0) return say(why, cap, "the flow has no actor \"%.60s\"", actor);
        if ((x.verb = verb_find(w, x.actor, 0, action)) < 0)
            return say(why, cap, "the flow's %.60s has no action \"%.80s\"", actor, action);
        x.next = NONE;
        if (next && (x.next = event_find(w, next)) < 0) return say(why, cap, "the flow has no event \"%.80s\" (next)", next);
        x.params = mod_patch_json_get(op, "params");
        if (x.params && !mod_patch_json_count(x.params)) x.params = NULL;
    } else {
        const char *before = op_str(op, "before"), *then = op_str(op, "then"), *flag = op_str(op, "flag");
        x.type = EV_SWITCH;
        if ((x.actor = actor_find(w, "GameDataActor")) < 0 || (x.verb = verb_find(w, x.actor, 1, "EventQueryIsGameDataBool")) < 0)
            return say(why, cap, "the flow's actors do not check a flag (no GameDataActor with EventQueryIsGameDataBool)");
        const int b = event_find(w, before), t = event_find(w, then);
        if (b < 0) return say(why, cap, "the flow has no event \"%.80s\" (before)", before);
        if (t < 0) return say(why, cap, "the flow has no event \"%.80s\" (then)", then);
        snprintf(x.flag, sizeof x.flag, "%s", flag);
        const int me = w->f.nevents + w->nnew;
        x.cases[0] = b, x.cases[1] = t;
        w->nw[w->nnew++] = x;
        redirect(w, b, me, me);
        return 1;
    }
    w->nw[w->nnew++] = x;
    return 1;
}

/* ---- writing: a container of params (Container._do_write), its pointers and texts registered */
static void write_container(Buf *o, Ptrs *ptrs, Texts *texts, const ModJson *params, int extra_index, const char *flag) {
    /* (a branch's: GameDataName, Index; an action's: its params in their order) */
    const int n = params ? mod_patch_json_count(params) : 2;
    align(o, 8);
    const size_t at = room(o, 8 + 8 + (size_t)n * 8);
    if (o->bad) return;
    o->p[at] = CT_CONTAINER;
    w16(o->p + at + 2, (uint32_t)n);
    ptr_add(ptrs, at + 8);
    for (int i = 0; i < n; i++) ptr_add(ptrs, at + 16 + (size_t)i * 8);
    /* the DIC */
    Tree tree;
    tree_init(&tree);
    const char *keys[64];
    for (int i = 0; i < n && i < 64; i++) {
        keys[i] = params ? mod_patch_json_key(params, i) : i == 0 ? "GameDataName" : "Index";
        tree_insert(&tree, keys[i], strlen(keys[i]));
    }
    const size_t dic = put(o, "DIC ", 4);
    room(o, 4);
    if (o->bad) return;
    w32(o->p + dic + 4, (uint32_t)(tree.n - 1));
    w64(o->p + at + 8, dic);
    for (int i = 0; i < tree.n; i++) {
        const Node *d = &tree.v[i];
        const size_t e = room(o, 16);
        if (o->bad) return;
        w32(o->p + e, (uint32_t)d->bit);
        w16(o->p + e + 4, (uint32_t)d->child[0]);
        w16(o->p + e + 6, (uint32_t)d->child[1]);
        text_at(texts, ptrs, e + 8, d->s, d->len);
    }
    /* the items */
    for (int i = 0; i < n; i++) {
        align(o, 8);
        const size_t item = room(o, 16);
        if (o->bad) return;
        w64(o->p + at + 16 + (size_t)i * 8, item);
        w16(o->p + item + 2, 1);
        const ModJson *v = params ? mod_patch_json_at(params, i) : NULL;
        const int kind = v ? mod_patch_json_kind(v) : i == 0 ? MOD_PATCH_J_STR : MOD_PATCH_J_NUM;
        if (kind == MOD_PATCH_J_BOOL) {
            o->p[item] = CT_BOOL;
            const size_t x = room(o, 4);
            if (!o->bad) w32(o->p + x, mod_patch_json_bool(v) ? 0x80000001u : 0);
        } else if (kind == MOD_PATCH_J_NUM) {
            int is_int = 1;
            const double d = v ? mod_patch_json_number(v, &is_int) : (double)extra_index;
            const size_t x = room(o, 4);
            if (o->bad) return;
            if (is_int) {
                o->p[item] = CT_INT;
                w32(o->p + x, (uint32_t)(int32_t)d);
            } else {
                o->p[item] = CT_FLOAT;
                float fl = (float)d;
                uint32_t bits;
                memcpy(&bits, &fl, 4);
                w32(o->p + x, bits);
            }
        } else {
            o->p[item] = CT_STRING;
            size_t len = 0;
            const char *s = v ? mod_json_string(v, &len) : flag;
            if (!v) len = strlen(flag);
            /* (a container's string follows its pointer, not in the string pool: Container._write_item) */
            const size_t slot = room(o, 8);
            const size_t str = room(o, 2 + len + 1);
            if (o->bad) return;
            w64(o->p + slot, str);
            ptr_add(ptrs, slot);
            w16(o->p + str, (uint32_t)len);
            memcpy(o->p + str + 2, s, len);
        }
    }
}

uint8_t *mod_evfl_apply(const uint8_t *bytes, size_t len, const ModJson *const *ops, int nops, const char *prefix,
                        ModEvflFailed failed, void *ctx, int *done, size_t *out_n, char *why, size_t why_cap) {
    *done = 0;
    if (why && why_cap) why[0] = 0;
    Work w;
    memset(&w, 0, sizeof w);
    w.prefix = prefix;
    if (len > MOD_EVFL_MAX) return say(why, why_cap, "an event flow over %d bytes", MOD_EVFL_MAX), NULL;
    if (!flow_read(&w.f, bytes, len, why, why_cap)) return NULL;
    Ptrs old = {0};
    if (!relt_read(&w.f, &old)) {
        free(old.v);
        return say(why, why_cap, "an event flow whose relocation table cannot be read"), NULL;
    }
    const Flow *f = &w.f;
    w.ev = (uint8_t *)calloc((size_t)f->nevents + MOD_EVFL_NEW, f->es);
    w.file = (uint8_t *)malloc(f->relt ? f->relt : 1);
    w.nw = (New *)calloc(MOD_EVFL_NEW, sizeof *w.nw);
    uint8_t *result = NULL;
    Buf o = {0};
    Ptrs ptrs = {0};
    Texts texts = {0};
    if (!w.ev || !w.file || !w.nw) {
        say(why, why_cap, "out of memory");
        goto out;
    }
    memcpy(w.ev, bytes + f->events, (size_t)f->nevents * f->es);
    memcpy(w.file, bytes, f->relt);

    for (int i = 0; i < nops; i++) {
        char owhy[256] = "";
        if (apply_one(&w, ops[i], owhy, sizeof owhy)) (*done)++;
        else if (failed) failed(i, owhy, ctx);
    }
    if (!*done) {
        say(why, why_cap, "no op applies");
        goto out;
    }

    /* the game's bytes up to the relocation table, then the events' longer array */
    put(&o, w.file, f->relt);
    align(&o, 8);
    const size_t events = o.n, total = (size_t)f->nevents + (size_t)w.nnew;
    room(&o, total * f->es);
    if (o.bad) goto oom;
    memcpy(o.p + events, w.ev, (size_t)f->nevents * f->es);
    w64(o.p + f->fc + FC_EVENTS, events);
    w16(o.p + f->fc + FC_EVENTS_N, (uint32_t)total);
    /* every pointer of the old table, and each of the moved events' that it named, at its new place */
    for (int i = 0; i < old.n; i++) ptr_add(&ptrs, old.v[i]);
    for (int i = 0; i < f->nevents; i++)
        for (size_t s = 0; s + 8 <= f->es; s += 8)
            if (ptr_has(&old, (uint32_t)(f->events + (size_t)i * f->es + s))) ptr_add(&ptrs, events + (size_t)i * f->es + s);
    /* the new events, and their params, cases and names */
    for (int i = 0; i < w.nnew; i++) {
        const New *x = &w.nw[i];
        const size_t e = events + (size_t)(f->nevents + i) * f->es;
        text_at(&texts, &ptrs, e, x->name, strlen(x->name));
        o.p[e + EV_TYPE] = (uint8_t)x->type;
        w16(o.p + e + EV_B, (uint32_t)x->actor);
        w16(o.p + e + EV_C, (uint32_t)x->verb);
        if (x->type == EV_ACTION) {
            w16(o.p + e + EV_A, (uint32_t)x->next);
            if (x->params) {
                align(&o, 8);
                const size_t c = o.n;
                write_container(&o, &ptrs, &texts, x->params, 0, NULL);
                if (o.bad) goto oom;
                w64(o.p + e + EV_PARAMS, c);
                ptr_add(&ptrs, e + EV_PARAMS);
            }
        } else {
            w16(o.p + e + EV_A, 2);
            align(&o, 8);
            const size_t c = o.n;
            write_container(&o, &ptrs, &texts, NULL, -1, x->flag);
            if (o.bad) goto oom;
            w64(o.p + e + EV_PARAMS, c);
            ptr_add(&ptrs, e + EV_PARAMS);
            align(&o, 8);
            const size_t cases = room(&o, 16);
            if (o.bad) goto oom;
            /* (EventQueryIsGameDataBool answers 0 for a flag that is set and 1 for one that is clear: the game's own checks
               say so, IsGet.Item_Melody_* sending case 0 to the lines for a song Link has) */
            w32(o.p + cases, 0), w16(o.p + cases + 4, (uint32_t)x->cases[1]);
            w32(o.p + cases + 8, 1), w16(o.p + cases + 12, (uint32_t)x->cases[0]);
            w64(o.p + e + EV_CASES, cases);
            ptr_add(&ptrs, e + EV_CASES);
        }
    }
    /* the texts, as pascal strings (each pointer at its length) */
    for (int i = 0; i < texts.n; i++) {
        align(&o, 2);
        const size_t l = strlen(texts.v[i].s);
        const size_t at = room(&o, 2 + l + 1);
        if (o.bad) goto oom;
        w16(o.p + at, (uint32_t)l);
        memcpy(o.p + at + 2, texts.v[i].s, l);
        w64(o.p + texts.v[i].slot, at);
    }
    if (texts.bad || ptrs.bad) goto oom;
    /* the relocation table: one section over the data, each entry up to 32 pointers in a row (WriteStream's) */
    align(&o, 8);
    const size_t data_end = o.n, relt = o.n;
    qsort(ptrs.v, (size_t)ptrs.n, sizeof *ptrs.v, u32_cmp);
    put(&o, "RELT", 4);
    room(&o, 12 + 24);
    if (o.bad) goto oom;
    w32(o.p + relt + 4, (uint32_t)relt);
    w32(o.p + relt + 8, 1);
    w32(o.p + relt + 16 + 12, (uint32_t)data_end);
    /* (each pointer not taken yet starts an entry, which takes the ones of the next 32 slots of 8 bytes) */
    int entries = 0, nuniq = 0;
    for (int i = 0; i < ptrs.n; i++)
        if (!nuniq || ptrs.v[nuniq - 1] != ptrs.v[i]) ptrs.v[nuniq++] = ptrs.v[i];   /* (a pointer named twice: once) */
    uint8_t *taken = (uint8_t *)calloc((size_t)nuniq + 1, 1);
    if (!taken) goto oom;
    for (int i = 0; i < nuniq; i++) {
        if (taken[i]) continue;
        const uint32_t base = ptrs.v[i];
        uint32_t bits = 0;
        for (int j = i; j < nuniq && ptrs.v[j] < base + 32 * 8; j++)
            if (!taken[j] && (ptrs.v[j] - base) % 8 == 0) bits |= 1u << ((ptrs.v[j] - base) / 8), taken[j] = 1;
        const size_t x = room(&o, 8);
        if (o.bad) {
            free(taken);
            goto oom;
        }
        w32(o.p + x, base), w32(o.p + x + 4, bits);
        entries++;
    }
    free(taken);
    w32(o.p + relt + 16 + 20, (uint32_t)entries);
    w32(o.p + HDR_RELT, (uint32_t)relt);
    w32(o.p + HDR_SIZE, (uint32_t)o.n);
    if (o.bad) goto oom;
    result = o.p, *out_n = o.n, o.p = NULL;
    goto out;
oom:
    say(why, why_cap, "out of memory, or the flow would be over %d bytes", MOD_EVFL_MAX);
out:
    for (int i = 0; i < texts.n; i++) free(texts.v[i].s);
    free(texts.v), free(ptrs.v), free(old.v), free(o.p), free(w.ev), free(w.file), free(w.nw);
    if (!result) *done = 0;
    return result;
}
