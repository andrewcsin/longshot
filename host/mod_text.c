/* (longshot) Message files and the texts patches: host/mod_text.h has the format and the rules. */
#include "mod_text.h"
#include "restbl.h"
#include <stdlib.h>
#include <string.h>

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }
static void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }

uint32_t msbt_slot(const char *label, uint32_t slots) {
    uint32_t h = 0;
    for (const unsigned char *p = (const unsigned char *)label; *p; p++) h = h * 0x492 + *p;
    return slots ? h % slots : 0;
}

void msbt_free(Msbt *m) {
    for (int i = 0; i < m->n; i++) free(m->v[i].label), free(m->v[i].text);
    free(m->v);
    memset(m, 0, sizeof *m);
}

static int push(Msbt *m, uint8_t *text, size_t len) {
    if (m->n == m->cap) {
        const int cap = m->cap ? m->cap * 2 : 64;
        MsbtEntry *g = (MsbtEntry *)realloc(m->v, sizeof *g * (size_t)cap);
        if (!g) return 0;
        m->v = g, m->cap = cap;
    }
    m->v[m->n++] = (MsbtEntry){NULL, text, len};
    return 1;
}

int msbt_read(const uint8_t *d, size_t n, Msbt *m, const char **why) {
    memset(m, 0, sizeof *m);
    *why = NULL;
    if (n < 0x20 || n > MSBT_MAX || memcmp(d, "MsgStdBn", 8)) return *why = "not a message file (MsgStdBn)", 0;
    if (d[8] != 0xFF || d[9] != 0xFE) return *why = "a big-endian message file (only little-endian ones are read)", 0;
    if (d[12] > 1) return *why = "a message file in an encoding other than UTF-8 or UTF-16", 0;
    m->encoding = d[12], m->version = d[13];
    const unsigned sections = (unsigned)d[14] | (unsigned)d[15] << 8;
    size_t at = 0x20, lbl = 0, lbl_n = 0, txt = 0, txt_n = 0;
    for (unsigned s = 0; s < sections; s++) {
        if (at + 16 > n) return *why = "a section past the file's end", 0;
        const size_t size = rd32(d + at + 4);
        if (size > n - at - 16) return *why = "a section past the file's end", 0;
        if (!memcmp(d + at, "LBL1", 4)) lbl = at + 16, lbl_n = size;
        else if (!memcmp(d + at, "TXT2", 4)) txt = at + 16, txt_n = size;
        else m->other = 1;
        at = (at + 16 + size + 15) & ~(size_t)15;
    }
    if (!txt || txt_n < 4) return *why = "a message file without its texts (TXT2)", 0;
    const uint32_t count = rd32(d + txt);
    if (count > MSBT_LABELS || 4 + (size_t)count * 4 > txt_n) return *why = "its texts' table does not fit", 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t a = rd32(d + txt + 4 + 4 * i), b = i + 1 < count ? rd32(d + txt + 8 + 4 * i) : (uint32_t)txt_n;
        if (a < 4 + count * 4 || b < a || b > txt_n) {
            msbt_free(m);
            return *why = "a text's offset is outside its section", 0;
        }
        uint8_t *t = (uint8_t *)malloc(b - a + 1);
        if (!t) return msbt_free(m), *why = "out of memory", 0;
        memcpy(t, d + txt + a, b - a);
        if (!push(m, t, b - a)) return free(t), msbt_free(m), *why = "out of memory", 0;
    }
    if (lbl) {
        if (lbl_n < 4) return msbt_free(m), *why = "its labels' section is cut short", 0;
        m->slots = rd32(d + lbl);
        if (!m->slots || m->slots > MSBT_SLOTS_MAX || 4 + (size_t)m->slots * 8 > lbl_n)
            return msbt_free(m), *why = "its labels' table does not fit", 0;
        size_t total = 0;
        for (uint32_t s = 0; s < m->slots; s++) {
            uint32_t k = rd32(d + lbl + 4 + 8 * s);
            size_t p = rd32(d + lbl + 8 + 8 * s);
            if ((total += k) > MSBT_LABELS) return msbt_free(m), *why = "too many labels", 0;
            while (k--) {
                if (p >= lbl_n) return msbt_free(m), *why = "a label outside its section", 0;
                const size_t len = d[lbl + p];
                if (!len || p + 1 + len + 4 > lbl_n) return msbt_free(m), *why = "a label outside its section", 0;
                const uint32_t idx = rd32(d + lbl + p + 1 + len);
                if (idx >= (uint32_t)m->n || m->v[idx].label) return msbt_free(m), *why = "a label names no text, or one named already", 0;
                char *name = (char *)malloc(len + 1);
                if (!name) return msbt_free(m), *why = "out of memory", 0;
                memcpy(name, d + lbl + p + 1, len), name[len] = 0;
                if (strlen(name) != len) return free(name), msbt_free(m), *why = "a label with a NUL", 0;
                m->v[idx].label = name;
                p += 1 + len + 4;
            }
        }
    } else {
        m->slots = 101;
    }
    return 1;
}

int msbt_find(const Msbt *m, const char *label) {
    for (int i = 0; i < m->n; i++)
        if (m->v[i].label && !strcmp(m->v[i].label, label)) return i;
    return -1;
}

/* the UTF-8 text in the file's encoding with its terminator (malloc'd) */
static uint8_t *encode(int encoding, const char *s, size_t len, size_t *out_n) {
    if (!encoding) {
        uint8_t *o = (uint8_t *)malloc(len + 1);
        if (!o) return NULL;
        memcpy(o, s, len), o[len] = 0;
        *out_n = len + 1;
        return o;
    }
    uint8_t *o = (uint8_t *)malloc(2 * len + 4), *w = o;   /* (UTF-16: at most two units a byte's worth; the text is checked UTF-8) */
    if (!o) return NULL;
    for (size_t i = 0; i < len;) {
        const unsigned char c = (unsigned char)s[i];
        uint32_t cp;
        int k = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
        cp = k == 1 ? c : k == 2 ? c & 0x1Fu : k == 3 ? c & 0x0Fu : c & 0x07u;
        for (int j = 1; j < k && i + (size_t)j < len; j++) cp = cp << 6 | ((unsigned char)s[i + (size_t)j] & 0x3Fu);
        i += (size_t)k;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            wr16(w, 0xD800 | cp >> 10), w += 2;
            wr16(w, 0xDC00 | (cp & 0x3FF)), w += 2;
        } else {
            wr16(w, cp), w += 2;
        }
    }
    wr16(w, 0), w += 2;
    *out_n = (size_t)(w - o);
    return o;
}

int msbt_set(Msbt *m, const char *label, const char *text, size_t len, const char **why) {
    size_t n = 0;
    uint8_t *t = encode(m->encoding, text, len, &n);
    if (!t) return *why = "out of memory", 0;
    const int at = msbt_find(m, label);
    if (at >= 0) {
        free(m->v[at].text);
        m->v[at].text = t, m->v[at].len = n;
        return 1;
    }
    if (m->n >= MSBT_LABELS) return free(t), *why = "the file has the most labels it can", 0;
    char *name = (char *)malloc(strlen(label) + 1);
    if (!name || !push(m, t, n)) return free(name), free(t), *why = "out of memory", 0;
    memcpy(name, label, strlen(label) + 1);
    m->v[m->n - 1].label = name;
    return 1;
}

static size_t pad16(size_t n) { return (n + 15) & ~(size_t)15; }

uint8_t *msbt_write(const Msbt *m, size_t *out_n) {
    if (m->other || !m->slots || m->slots > MSBT_SLOTS_MAX) return NULL;
    size_t labels = 4 + 8 * (size_t)m->slots, texts = 4 + 4 * (size_t)m->n;
    for (int i = 0; i < m->n; i++) {
        if (m->v[i].label) {
            const size_t l = strlen(m->v[i].label);
            if (!l || l > 255) return NULL;
            labels += 1 + l + 4;
        }
        texts += m->v[i].len;
    }
    const size_t total = 0x20 + 16 + pad16(labels) + 16 + pad16(texts);
    if (total > MSBT_MAX) return NULL;
    uint8_t *o = (uint8_t *)malloc(total);
    if (!o) return NULL;
    memset(o, 0, total);
    memcpy(o, "MsgStdBn", 8);
    o[8] = 0xFF, o[9] = 0xFE, o[12] = (uint8_t)m->encoding, o[13] = (uint8_t)(m->version ? m->version : 3);
    wr16(o + 14, 2);
    wr32(o + 18, (uint32_t)total);
    uint8_t *l = o + 0x20;
    memcpy(l, "LBL1", 4), wr32(l + 4, (uint32_t)labels);
    uint8_t *ld = l + 16;
    wr32(ld, m->slots);
    size_t p = 4 + 8 * (size_t)m->slots;
    for (uint32_t s = 0; s < m->slots; s++) {   /* (each slot's labels in their texts' order) */
        uint32_t k = 0;
        wr32(ld + 8 + 8 * s, (uint32_t)p);
        for (int i = 0; i < m->n; i++) {
            if (!m->v[i].label || msbt_slot(m->v[i].label, m->slots) != s) continue;
            const size_t len = strlen(m->v[i].label);
            ld[p] = (uint8_t)len;
            memcpy(ld + p + 1, m->v[i].label, len);
            wr32(ld + p + 1 + len, (uint32_t)i);
            p += 1 + len + 4, k++;
        }
        wr32(ld + 4 + 8 * s, k);
    }
    memset(ld + labels, 0xAB, pad16(labels) - labels);
    uint8_t *t = ld + pad16(labels);
    memcpy(t, "TXT2", 4), wr32(t + 4, (uint32_t)texts);
    uint8_t *td = t + 16;
    wr32(td, (uint32_t)m->n);
    size_t q = 4 + 4 * (size_t)m->n;
    for (int i = 0; i < m->n; i++) {
        wr32(td + 4 + 4 * i, (uint32_t)q);
        memcpy(td + q, m->v[i].text, m->v[i].len);
        q += m->v[i].len;
    }
    memset(td + texts, 0xAB, pad16(texts) - texts);
    *out_n = total;
    return o;
}

/* ---- the patches */
typedef struct { const char *name; const uint8_t *data; size_t size; int found; } Find;
static void find_one(const char *name, const uint8_t *data, size_t size, void *ctx) {
    Find *f = (Find *)ctx;
    if (strcmp(name, f->name)) return;
    f->data = data, f->size = size, f->found++;
}

uint8_t *mod_text_apply(const uint8_t *sarc, size_t n, const ModPatchUse *uses, int nuses, ModPatchFailed *failed, void *ctx,
                        int *applied, size_t *out_n) {
    *applied = 0;
    /* each message file the patches name, once, in the order they first name it */
    const char **files = (const char **)calloc((size_t)nuses + 1, sizeof *files);
    RestblPut *puts = (RestblPut *)calloc((size_t)nuses + 1, sizeof *puts);
    uint8_t **made = (uint8_t **)calloc((size_t)nuses + 1, sizeof *made);
    int nfiles = 0;
    uint8_t *out = NULL;
    if (!files || !puts || !made) goto done;
    for (int u = 0; u < nuses; u++) {
        const char *f = uses[u].patch->file;
        int seen = 0;
        for (int k = 0; k < nfiles && !seen; k++) seen = !strcmp(files[k], f);
        if (f && !seen) files[nfiles++] = f;
    }
    int nputs = 0;
    for (int k = 0; k < nfiles; k++) {
        Find fd = {files[k], NULL, 0, 0};
        Msbt m;
        const char *why = NULL;
        const int there = restbl_sarc_each(sarc, n, find_one, &fd) && fd.found == 1;
        const int ok = there && msbt_read(fd.data, fd.size, &m, &why);
        if (!there) why = fd.found > 1 ? "the archive has that message file twice" : "the archive has no such message file";
        else if (ok && m.other) why = "its message file has a section this does not write";
        int done = 0;
        for (int u = 0; u < nuses; u++) {
            const ModPatch *p = uses[u].patch;
            if (!p->file || strcmp(p->file, files[k])) continue;
            for (int o = 0; o < p->nops; o++) {
                const ModPatchOp *op = &p->ops[o];
                const char *bad = !ok || m.other ? why : NULL;
                if (!bad && op->op == MOD_PATCH_REMOVE) {
                    const int at = msbt_find(&m, op->key);
                    if (at < 0) bad = "the file has no such label";
                    else free(m.v[at].label), m.v[at].label = NULL;   /* (its text stays, unnamed: no other index moves) */
                } else if (!bad) {
                    size_t len = 0;
                    const char *text = mod_json_string(op->value, &len);
                    if (!text || !msbt_set(&m, op->key, text, len, &bad)) bad = bad ? bad : "not a text";
                }
                if (bad && failed) failed(u, o, bad, ctx);
                if (!bad) done++;
            }
        }
        if (ok && done) {
            size_t mn = 0;
            if ((made[nputs] = msbt_write(&m, &mn)) != NULL) {
                puts[nputs] = (RestblPut){files[k], made[nputs], mn, 1, 0};
                nputs++;
                *applied += done;
            }
        }
        if (ok) msbt_free(&m);
    }
    if (nputs && restbl_sarc_put(sarc, n, puts, nputs, (size_t)256 << 20, &out, out_n) != RESTBL_MERGED) out = NULL;
    if (!out) *applied = 0;
done:
    for (int i = 0; made && i < nuses; i++) free(made[i]);
    free(files), free(puts), free(made);
    return out;
}
