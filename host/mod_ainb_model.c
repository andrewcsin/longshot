/* (longshot) AINB 0x408 read whole into a model and written back with every offset computed: host/mod_ainb_model.h has
   the layout and the rules. */
#include "mod_ainb_model.h"
#include "mod_ainb.h"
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

static const unsigned imm_size[6] = {12, 12, 12, 12, 20, 12}, in_size[6] = {16, 16, 16, 16, 24, 20}, out_size[6] = {4, 4, 4, 4, 4, 8};
static const unsigned slot_size[7] = {4, 4, 4, 4, 4, 12, 0};

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void wr32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

/* ---- reading: each part taken once */
typedef struct {
    const uint8_t *b;
    size_t n;
    uint8_t *seen;
    const char *bad;
    size_t bad_at;
} Rd;

static int fits(const Rd *r, size_t o, size_t len) { return o <= r->n && len <= r->n - o; }
static uint32_t u32(const Rd *r, size_t o) { return fits(r, o, 4) ? rd32(r->b + o) : 0; }
static uint16_t u16(const Rd *r, size_t o) { return fits(r, o, 2) ? rd16(r->b + o) : 0; }
/* bytes [o, o + len) taken for what: 0 when outside the file or taken before */
static int take(Rd *r, size_t o, size_t len, const char *what) {
    if (r->bad) return 0;
    if (!fits(r, o, len)) {
        r->bad = what, r->bad_at = o;
        return 0;
    }
    for (size_t i = o; i < o + len; i++)
        if (r->seen[i]) {
            r->bad = what, r->bad_at = i;
            return 0;
        }
    memset(r->seen + o, 1, len);
    return 1;
}
static int blob(Rd *r, ModAinbBlob *out, size_t o, size_t len, const char *what) {
    if (!take(r, o, len, what)) return 0;
    out->p = (uint8_t *)malloc(len ? len : 1);
    if (!out->p) {
        r->bad = "out of memory";
        return 0;
    }
    memcpy(out->p, r->b + o, len);
    out->n = len;
    return 1;
}

static void blob_free(ModAinbBlob *b) {
    free(b->p);
    b->p = NULL, b->n = 0;
}

void mod_ainb_model_free(ModAinbModel *m) {
    if (!m) return;
    ModAinbBlob *all[] = {&m->cmds, &m->bb, &m->attidx, &m->multi, &m->resident, &m->query, &m->exb, &m->module,
                          &m->action, &m->hash, &m->repl, &m->x6c, &m->enumr, &m->pool};
    for (size_t i = 0; i < sizeof all / sizeof *all; i++) blob_free(all[i]);
    for (int t = 0; t < 6; t++) blob_free(&m->imm[t]);
    for (int j = 0; j < 12; j++) blob_free(&m->io[j]);
    for (uint32_t i = 0; i < m->nnodes; i++) blob_free(&m->nodes[i].body);
    free(m->nodes);
    free(m->atts);
    free(m);
}

typedef struct { uint32_t at, node; } Start;
static int start_cmp(const void *a, const void *b) {
    const Start *x = (const Start *)a, *y = (const Start *)b;
    return x->at < y->at ? -1 : x->at > y->at;
}
static int u32_cmp(const void *a, const void *b) {
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* (the start after o: the next section's) */
static uint32_t end_of(const uint32_t *starts, int ns, uint32_t o) {
    for (int k = 0; k < ns; k++)
        if (starts[k] > o) return starts[k];
    return o;
}

ModAinbModel *mod_ainb_model_read(const uint8_t *data, size_t n, char *why, size_t why_cap) {
    if (n < MOD_AINB_HEADER || memcmp(data, "AIB ", 4) || rd32(data + 4) != MOD_AINB_VERSION)
        return say(why, why_cap, "not an AINB 0x408 file"), NULL;
    if (n > MOD_AINB_MAX) return say(why, why_cap, "too large"), NULL;
    ModAinbModel *m = (ModAinbModel *)calloc(1, sizeof *m);
    Rd r = {data, n, (uint8_t *)calloc(n, 1), NULL, 0};
    Start *bodies = NULL;
    if (!m || !r.seen) {
        free(r.seen), free(m);
        return say(why, why_cap, "out of memory"), NULL;
    }
    take(&r, 0, MOD_AINB_HEADER, "the header");
    for (int k = 0; k < 27; k++) m->h[k] = rd32(data + 8 + 4 * k);
    const uint32_t *h = m->h;
    /* the sections' starts: each runs to the next one (the format's order) */
    uint32_t starts[24];
    int ns = 0;
    static const int sect[] = {MOD_AINB_H_BB, MOD_AINB_H_POOL, MOD_AINB_H_ENUM, MOD_AINB_H_IMM, MOD_AINB_H_RESIDENT,
                               MOD_AINB_H_IO, MOD_AINB_H_MULTI, MOD_AINB_H_ATTACH, MOD_AINB_H_ATTIDX, MOD_AINB_H_EXB,
                               MOD_AINB_H_REPL, MOD_AINB_H_QUERY, MOD_AINB_H_X50, MOD_AINB_H_MODULE, MOD_AINB_H_ACTION,
                               MOD_AINB_H_X6C, MOD_AINB_H_HASH};
    for (size_t k = 0; k < sizeof sect / sizeof *sect; k++)
        if (h[sect[k]]) starts[ns++] = h[sect[k]];
    starts[ns++] = (uint32_t)n;
    qsort(starts, (size_t)ns, sizeof *starts, u32_cmp);
#define END_OF(o) end_of(starts, ns, (o))
    if (h[MOD_AINB_H_NCMD] > 4096 || h[MOD_AINB_H_NNODE] > MOD_AINB_NODES_MAX || h[MOD_AINB_H_NATTACH] > 65535)
        r.bad = "its counts are past the format's", r.bad_at = 0x0C;
    if (!r.bad && h[MOD_AINB_H_X50] != h[MOD_AINB_H_RESIDENT]) r.bad = "its +0x50 is not its resident section's", r.bad_at = 0x58;
    /* commands, nodes */
    blob(&r, &m->cmds, MOD_AINB_HEADER, (size_t)MOD_AINB_COMMAND * h[MOD_AINB_H_NCMD], "the commands");
    const size_t nodes_at = MOD_AINB_HEADER + (size_t)MOD_AINB_COMMAND * h[MOD_AINB_H_NCMD];
    m->nnodes = m->cap_nodes = r.bad ? 0 : h[MOD_AINB_H_NNODE];
    if (!r.bad && take(&r, nodes_at, (size_t)MOD_AINB_NODE * m->nnodes, "the nodes")) {
        m->nodes = (ModAinbNode *)calloc(m->nnodes ? m->nnodes : 1, sizeof *m->nodes);
        bodies = (Start *)calloc(m->nnodes ? m->nnodes : 1, sizeof *bodies);
        if (!m->nodes || !bodies) r.bad = "out of memory";
    }
    uint32_t nquery = 0, natt_idx = 0;
    for (uint32_t i = 0; !r.bad && i < m->nnodes; i++) {
        const uint8_t *e = data + nodes_at + (size_t)MOD_AINB_NODE * i;
        memcpy(m->nodes[i].rec, e, MOD_AINB_NODE);
        if (rd16(e + 2) != i) r.bad = "a node's index is not its place", r.bad_at = nodes_at + (size_t)MOD_AINB_NODE * i;
        nquery += e[6] & 1;
        natt_idx += rd16(e + 4);
        bodies[i].at = rd32(e + 0x14), bodies[i].node = i;
    }
    if (!r.bad && nquery != h[MOD_AINB_H_NQUERY]) r.bad = "its query count is not its nodes with flag bit 0", r.bad_at = 0x14;
    /* the blackboard */
    if (!r.bad) {
        const uint32_t g = h[MOD_AINB_H_BB];
        size_t total = 0, values = 0, files = 0;
        for (int s = 0; s < 7; s++) {
            const size_t c = u16(&r, (size_t)g + 8 * (size_t)s);
            total += c, values += c * slot_size[s];
        }
        for (size_t k = 0; k < total; k++) {
            const uint32_t nm = u32(&r, (size_t)g + 0x38 + 8 * k);
            if ((nm & 0x80000000u) && ((nm >> 24) & 0x7F) + 1 > files) files = ((nm >> 24) & 0x7F) + 1;
        }
        blob(&r, &m->bb, g, 0x38 + 8 * total + values + 16 * files, "the blackboard");
    }
    /* the bodies: each to the next one, the last to the section after them */
    uint32_t after = 0;
    {
        const uint32_t c[3] = {h[MOD_AINB_H_ATTIDX], h[MOD_AINB_H_ATTACH], h[MOD_AINB_H_IMM]};
        for (int k = 0; k < 3; k++)
            if (c[k] && (!after || c[k] < after)) after = c[k];
    }
    if (!r.bad && m->nnodes) qsort(bodies, m->nnodes, sizeof *bodies, start_cmp);
    for (uint32_t s = 0; !r.bad && s < m->nnodes; s++) {
        const uint32_t st = bodies[s].at, en = s + 1 < m->nnodes ? bodies[s + 1].at : after;
        ModAinbNode *nd = &m->nodes[bodies[s].node];
        if (en < st + MOD_AINB_BODY || !blob(&r, &nd->body, st, en - st, "a node's body")) {
            if (!r.bad) r.bad = "a node's body is too short", r.bad_at = st;
            break;
        }
        int tot = 0;
        for (int t = 0; t < 10; t++) tot += nd->body.p[0x90 + 2 * t];
        nd->nlinks = tot;
        size_t prev = MOD_AINB_BODY + 4 * (size_t)tot;
        if (prev > nd->body.n) r.bad = "a node's link table runs past its body", r.bad_at = st;
        for (int k = 0; !r.bad && k < tot; k++) {
            const uint32_t at = rd32(nd->body.p + MOD_AINB_BODY + 4 * k);
            if (at < st || at - st != prev || at - st + 8 > nd->body.n) {
                r.bad = "a node's link entries are not in order inside its body", r.bad_at = st;
                break;
            }
            const size_t next = k + 1 < tot ? rd32(nd->body.p + MOD_AINB_BODY + 4 * (k + 1)) - st : nd->body.n;
            if (next < prev + 8 || next > nd->body.n) {
                r.bad = "a node's link entries are not in order inside its body", r.bad_at = st;
                break;
            }
            wr32(nd->body.p + MOD_AINB_BODY + 4 * k, at - st);
            prev = next;
        }
        if (!r.bad && prev != nd->body.n) r.bad = "a node's body has bytes after its links", r.bad_at = st;
        if (nd->body.p[0x90 + 6]) m->nres += nd->body.p[0x90 + 6];   /* (links of type 3) */
    }
    /* attachments */
    blob(&r, &m->attidx, h[MOD_AINB_H_ATTIDX], 4 * (size_t)natt_idx, "the attachment index");
    m->natts = h[MOD_AINB_H_NATTACH];
    if (!r.bad && !(m->atts = (uint8_t(*)[116])calloc(m->natts ? m->natts : 1, sizeof *m->atts))) r.bad = "out of memory";
    for (uint32_t k = 0; !r.bad && k < m->natts; k++) {
        const size_t e = (size_t)h[MOD_AINB_H_ATTACH] + 16 * (size_t)k;
        if (!take(&r, e, 16, "an attachment")) break;
        memcpy(m->atts[k], data + e, 16);
        const uint32_t p = rd32(data + e + 4);
        if (!take(&r, p, 100, "an attachment's body")) break;
        memcpy(m->atts[k] + 16, data + p, 100);
    }
    /* immediate parameters, inputs and outputs */
    if (!r.bad && take(&r, h[MOD_AINB_H_IMM], 24, "the immediate table")) {
        for (int t = 0; !r.bad && t < 6; t++) {
            const uint32_t a = u32(&r, (size_t)h[MOD_AINB_H_IMM] + 4 * (size_t)t),
                           e = t < 5 ? u32(&r, (size_t)h[MOD_AINB_H_IMM] + 4 * (size_t)(t + 1)) : h[MOD_AINB_H_IO];
            if (e < a || (e - a) % imm_size[t]) r.bad = "an immediate array is not whole entries", r.bad_at = a;
            else blob(&r, &m->imm[t], a, e - a, "an immediate array");
        }
    }
    if (!r.bad && take(&r, h[MOD_AINB_H_IO], 48, "the io table")) {
        for (int j = 0; !r.bad && j < 12; j++) {
            const uint32_t a = u32(&r, (size_t)h[MOD_AINB_H_IO] + 4 * (size_t)j),
                           e = j < 11 ? u32(&r, (size_t)h[MOD_AINB_H_IO] + 4 * (size_t)(j + 1)) : h[MOD_AINB_H_MULTI];
            const unsigned sz = j & 1 ? out_size[j / 2] : in_size[j / 2];
            if (e < a || (e - a) % sz) r.bad = "an io array is not whole entries", r.bad_at = a;
            else blob(&r, &m->io[j], a, e - a, "an io array");
        }
    }
    /* the sections after them */
    if (!r.bad) {
        const uint32_t mu = h[MOD_AINB_H_MULTI], re = h[MOD_AINB_H_RESIDENT], qu = h[MOD_AINB_H_QUERY];
        const uint32_t mend = mu != re ? END_OF(mu) : mu;
        if (mend >= mu) blob(&r, &m->multi, mu, mend - mu, "the multi-inputs");
        const uint32_t rend = re < qu ? qu : re;
        blob(&r, &m->resident, re, rend - re, "the resident updates");
        if (!r.bad && 4 * (size_t)m->nres > m->resident.n) r.bad = "its resident pointers run past their section", r.bad_at = re;
        for (uint32_t k = 0; !r.bad && k < m->nres; k++) {
            const uint32_t p = rd32(m->resident.p + 4 * k);
            if (p < re || p >= rend) r.bad = "a resident pointer is outside its section", r.bad_at = re + 4 * k;
            else wr32(m->resident.p + 4 * k, p - re);
        }
        const uint32_t ex = h[MOD_AINB_H_EXB], mo = h[MOD_AINB_H_MODULE];
        const uint32_t qend = ex ? ex : mo;
        if (!r.bad && (qend < qu || (qend - qu) % 4)) r.bad = "its preconditions are not whole entries", r.bad_at = qu;
        blob(&r, &m->query, qu, qend - qu, "the preconditions");
        if (ex) {
            m->has_exb = 1;
            if (!r.bad && mo < ex) r.bad = "its expressions are not before its modules", r.bad_at = ex;
            blob(&r, &m->exb, ex, mo - ex, "the expressions");
        }
        blob(&r, &m->module, mo, 4 + 12 * (size_t)(u32(&r, mo) & 0xFFFF), "the module list");
        const uint32_t ac = h[MOD_AINB_H_ACTION];
        blob(&r, &m->action, ac, 4 + 12 * (size_t)(u32(&r, ac) & 0xFFFF), "the entry strings");
        blob(&r, &m->hash, h[MOD_AINB_H_HASH], 8, "the file hash");
        const uint32_t rp = h[MOD_AINB_H_REPL], x6 = h[MOD_AINB_H_X6C], en = h[MOD_AINB_H_ENUM];
        if (!r.bad && (x6 < rp || en < x6)) r.bad = "its child replacement is not before its enum resolve", r.bad_at = rp;
        blob(&r, &m->repl, rp, x6 - rp, "the child replacement");
        blob(&r, &m->x6c, x6, en - x6, "the word at +0x6C");
        blob(&r, &m->enumr, en, 4 + 12 * (size_t)(u32(&r, en) & 0xFFFF), "the enum resolve");
        const uint32_t po = h[MOD_AINB_H_POOL];
        if (!r.bad && (po >= n || data[n - 1])) r.bad = "its string pool is not at its end", r.bad_at = po;
        blob(&r, &m->pool, po, n - po, "the string pool");
    }
    for (size_t i = 0; !r.bad && i < n; i++)
        if (!r.seen[i]) r.bad = "a part the format has no place for", r.bad_at = i;
    for (uint32_t i = 0; !r.bad && i < m->nnodes; i++)
        if (!mod_ainb_model_str(m, rd32(m->nodes[i].rec + 8))) r.bad = "a node's name is not a string of the pool";
    free(bodies);
    free(r.seen);
    if (r.bad) {
        say(why, why_cap, "%s (at 0x%zx)", r.bad, r.bad_at);
        mod_ainb_model_free(m);
        return NULL;
    }
    return m;
#undef END_OF
}


/* ---- writing */
typedef struct { uint8_t *p; size_t n, cap; int bad; } Out;
static size_t grow(Out *o, size_t len) {   /* len bytes (zeros) at the end: their offset */
    if (o->bad) return 0;
    if (o->n + len > MOD_AINB_MAX) {
        o->bad = 1;
        return 0;
    }
    if (o->n + len > o->cap) {
        size_t cap = o->cap ? o->cap : 4096;
        while (cap < o->n + len) cap *= 2;
        uint8_t *g = (uint8_t *)realloc(o->p, cap);
        if (!g) {
            o->bad = 1;
            return 0;
        }
        o->p = g, o->cap = cap;
    }
    const size_t at = o->n;
    memset(o->p + at, 0, len);
    o->n += len;
    return at;
}
static size_t put(Out *o, const ModAinbBlob *b) {
    const size_t at = grow(o, b->n);
    if (!o->bad && b->n) memcpy(o->p + at, b->p, b->n);
    return at;
}

uint8_t *mod_ainb_model_write(const ModAinbModel *m, size_t *n) {
    Out o = {0};
    uint32_t h[27];
    memcpy(h, m->h, sizeof h);
    grow(&o, MOD_AINB_HEADER);
    put(&o, &m->cmds);
    const size_t nodes_at = grow(&o, (size_t)MOD_AINB_NODE * m->nnodes);
    h[MOD_AINB_H_BB] = (uint32_t)put(&o, &m->bb);
    uint32_t nquery = 0;
    for (uint32_t i = 0; i < m->nnodes && !o.bad; i++) {
        const ModAinbNode *nd = &m->nodes[i];
        const size_t st = put(&o, &nd->body);
        if (o.bad) break;
        for (int k = 0; k < nd->nlinks; k++) wr32(o.p + st + MOD_AINB_BODY + 4 * k, (uint32_t)st + rd32(nd->body.p + MOD_AINB_BODY + 4 * k));
        uint8_t *rec = o.p + nodes_at + (size_t)MOD_AINB_NODE * i;
        memcpy(rec, nd->rec, MOD_AINB_NODE);
        wr32(rec + 0x14, (uint32_t)st);
        nquery += rec[6] & 1;
    }
    h[MOD_AINB_H_NNODE] = m->nnodes, h[MOD_AINB_H_NQUERY] = nquery, h[MOD_AINB_H_NATTACH] = m->natts;
    h[MOD_AINB_H_ATTIDX] = (uint32_t)put(&o, &m->attidx);
    h[MOD_AINB_H_ATTACH] = (uint32_t)grow(&o, 16 * (size_t)m->natts);
    for (uint32_t k = 0; k < m->natts && !o.bad; k++) {
        const size_t b = grow(&o, 100);
        if (o.bad) break;
        memcpy(o.p + b, m->atts[k] + 16, 100);
        uint8_t *e = o.p + h[MOD_AINB_H_ATTACH] + 16 * (size_t)k;
        memcpy(e, m->atts[k], 16);
        wr32(e + 4, (uint32_t)b);
    }
    h[MOD_AINB_H_IMM] = (uint32_t)grow(&o, 24);
    for (int t = 0; t < 6; t++) {
        const size_t a = put(&o, &m->imm[t]);
        if (!o.bad) wr32(o.p + h[MOD_AINB_H_IMM] + 4 * t, (uint32_t)a);
    }
    h[MOD_AINB_H_IO] = (uint32_t)grow(&o, 48);
    for (int j = 0; j < 12; j++) {
        const size_t a = put(&o, &m->io[j]);
        if (!o.bad) wr32(o.p + h[MOD_AINB_H_IO] + 4 * j, (uint32_t)a);
    }
    h[MOD_AINB_H_MULTI] = (uint32_t)put(&o, &m->multi);
    h[MOD_AINB_H_RESIDENT] = h[MOD_AINB_H_X50] = (uint32_t)put(&o, &m->resident);
    for (uint32_t k = 0; k < m->nres && !o.bad; k++) {
        uint8_t *p = o.p + h[MOD_AINB_H_RESIDENT] + 4 * k;
        wr32(p, rd32(p) + h[MOD_AINB_H_RESIDENT]);
    }
    h[MOD_AINB_H_QUERY] = (uint32_t)put(&o, &m->query);
    h[MOD_AINB_H_EXB] = m->has_exb ? (uint32_t)put(&o, &m->exb) : 0;
    h[MOD_AINB_H_MODULE] = (uint32_t)put(&o, &m->module);
    h[MOD_AINB_H_ACTION] = (uint32_t)put(&o, &m->action);
    h[MOD_AINB_H_HASH] = (uint32_t)put(&o, &m->hash);
    h[MOD_AINB_H_REPL] = (uint32_t)put(&o, &m->repl);
    h[MOD_AINB_H_X6C] = (uint32_t)put(&o, &m->x6c);
    h[MOD_AINB_H_ENUM] = (uint32_t)put(&o, &m->enumr);
    h[MOD_AINB_H_POOL] = (uint32_t)put(&o, &m->pool);
    if (o.bad) {
        free(o.p);
        return NULL;
    }
    memcpy(o.p, "AIB ", 4);
    wr32(o.p + 4, MOD_AINB_VERSION);
    for (int k = 0; k < 27; k++) wr32(o.p + 8 + 4 * k, h[k]);
    *n = o.n;
    return o.p;
}

/* ---- what a change of the model uses */
const char *mod_ainb_model_str(const ModAinbModel *m, uint32_t off) {
    if (off >= m->pool.n) return NULL;
    return memchr(m->pool.p + off, 0, m->pool.n - off) ? (const char *)m->pool.p + off : NULL;
}

int64_t mod_ainb_model_string(ModAinbModel *m, const char *s) {
    const size_t sl = strlen(s);
    for (size_t at = 0; at < m->pool.n;) {
        const size_t len = strlen((const char *)m->pool.p + at);
        if (len == sl && !memcmp(m->pool.p + at, s, sl)) return (int64_t)at;
        at += len + 1;
    }
    uint8_t *g = (uint8_t *)realloc(m->pool.p, m->pool.n + sl + 1);
    if (!g) return -1;
    m->pool.p = g;
    memcpy(g + m->pool.n, s, sl + 1);
    m->pool.n += sl + 1;
    return (int64_t)(m->pool.n - sl - 1);
}

int64_t mod_ainb_model_append(ModAinbModel *m, const uint8_t rec[MOD_AINB_NODE], const uint8_t *body, size_t body_n, int nlinks) {
    if (m->nnodes >= MOD_AINB_NODES_MAX) return -1;
    uint8_t r[MOD_AINB_NODE], *b = (uint8_t *)malloc(body_n ? body_n : 1);   /* (copied first: either may be the model's own) */
    if (!b) return -1;
    memcpy(r, rec, MOD_AINB_NODE);
    memcpy(b, body, body_n);
    if (m->nnodes == m->cap_nodes) {
        const uint32_t cap = m->cap_nodes ? m->cap_nodes * 2 : 16;
        ModAinbNode *g = (ModAinbNode *)realloc(m->nodes, sizeof *g * cap);
        if (!g) return free(b), -1;
        m->nodes = g, m->cap_nodes = cap;
    }
    ModAinbNode *nd = &m->nodes[m->nnodes];
    memset(nd, 0, sizeof *nd);
    nd->body.p = b;
    memcpy(nd->rec, r, MOD_AINB_NODE);
    nd->rec[2] = (uint8_t)m->nnodes, nd->rec[3] = (uint8_t)(m->nnodes >> 8);
    nd->body.n = body_n, nd->nlinks = nlinks;
    return m->nnodes++;
}

int mod_ainb_model_links(const ModAinbModel *m, uint32_t node, int lt, int k, const uint8_t **entry, size_t *size) {
    if (node >= m->nnodes || lt < 0 || lt >= 10) return 0;
    const ModAinbNode *nd = &m->nodes[node];
    const int count = nd->body.p[0x90 + 2 * lt];
    if (k < 0 || k >= count) return count;
    const int at = nd->body.p[0x91 + 2 * lt] + k;   /* (the group's first entry, as the file gives it) */
    if (at >= nd->nlinks) return 0;
    const size_t o = rd32(nd->body.p + MOD_AINB_BODY + 4 * at),
                 e = at + 1 < nd->nlinks ? rd32(nd->body.p + MOD_AINB_BODY + 4 * (at + 1)) : nd->body.n;
    if (entry) *entry = nd->body.p + o;
    if (size) *size = e - o;
    return count;
}

/* node i's immediate (j < 6: type j) or io (6 + j: array j) entries: [first, first + count) of the array, 0 when outside */
static int range_of(const ModAinbModel *m, uint32_t i, int which, size_t *at, size_t *len) {
    const ModAinbNode *nd = &m->nodes[i];
    const uint8_t *pair = nd->body.p + (which < 6 ? 8 * which : 0x30 + 8 * (which - 6));
    const uint32_t first = rd32(pair), count = rd32(pair + 4);
    const unsigned sz = which < 6 ? imm_size[which] : ((which - 6) & 1 ? out_size[(which - 6) / 2] : in_size[(which - 6) / 2]);
    const ModAinbBlob *b = which < 6 ? &m->imm[which] : &m->io[which - 6];
    if (count > 65535 || (size_t)first * sz > b->n || (size_t)count * sz > b->n - (size_t)first * sz) return 0;
    *at = (size_t)first * sz, *len = (size_t)count * sz;
    return 1;
}

int mod_ainb_model_same_node(const ModAinbModel *x, uint32_t a, const ModAinbModel *y, uint32_t b) {
    if (a >= x->nnodes || b >= y->nnodes) return 0;
    const ModAinbNode *p = &x->nodes[a], *q = &y->nodes[b];
    if (memcmp(p->rec, q->rec, 0x14) || memcmp(p->rec + 0x18, q->rec + 0x18, MOD_AINB_NODE - 0x18)) return 0;
    if (p->body.n != q->body.n || memcmp(p->body.p, q->body.p, p->body.n)) return 0;
    for (int w = 0; w < 18; w++) {
        size_t pa, pl, qa, ql;
        const int okp = range_of(x, a, w, &pa, &pl), okq = range_of(y, b, w, &qa, &ql);
        if (okp != okq) return 0;
        if (!okp) continue;
        const ModAinbBlob *xb = w < 6 ? &x->imm[w] : &x->io[w - 6], *yb = w < 6 ? &y->imm[w] : &y->io[w - 6];
        if (pl != ql || memcmp(xb->p + pa, yb->p + qa, pl)) return 0;
    }
    return 1;
}
