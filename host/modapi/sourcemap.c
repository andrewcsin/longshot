/* Source maps for a script mod's stack traces (Modding API spec 7.2): a mod built from TypeScript (tsc, esbuild,
   longshot-mod build) ships <file>.js.map beside each <file>.js, or names its map with a last line
   "//# sourceMappingURL=<file>" (a path relative to the module, or a data:application/json;base64 URL). A fault's line
   (modrt_describe's first frame), a warning or error the mod logs with a stack in it (services.c log_line), and so the
   mod inspector's logs (inspect.c keeps those lines) then name the original place first:

     TypeError: x is undefined (at tick (src/main.ts:12:5 (main.js:40:3)))

   Cheap: nothing is read for a mod until a line of it holds a frame of one of its own modules ("/<path>.js:<line>:<col>",
   QuickJS's form). Then that module's map is read once, with the loader's own reader (modrt_read_file: inside the mod's
   folder, no link, at most MODRT_SRCMAP_MAX bytes), and only its "sources", "sourceRoot" and "mappings" are kept (the
   rest, sourcesContent above all, is skipped as it is read); the mappings' VLQ are decoded at the first look-up into one
   array, then searched. Kept for the mod's life (modrt_srcmap_free at its destroy). A map that cannot be read as one is
   left out with one log line a mod; a module without one costs a failed read once.

   A TypeScript module the game compiles itself (ts.c, spec 7.2) gives its map here as it is compiled (modrt_srcmap_put),
   from memory, and its frames ("/src/main.ts:40:3", the compiled module's line and column) are named by the source alone:
   "src/main.ts:12:5".

   Version 3 maps only (no index maps with "sections"). Lines and columns: QuickJS's are 1-based, a map's 0-based. */
#include "modrt_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SRCMAP_FILES 64          /* modules of a mod looked up (more: not mapped) */
#define SRCMAP_SOURCES 4096      /* sources of one map */
#define SRCMAP_SEGS (1 << 21)    /* decoded segments of one map */

typedef struct { int32_t gl, gc, src, sl, sc; } Seg;

typedef struct {
    char *js;          /* the module's path in the mod's folder ("dist/main.js", "src/main.ts") */
    int state;         /* 1 a map, -1 none */
    int game;          /* compiled by the game (ts.c): its frames name the source alone */
    char **sources;    /* each source's path, relative to the mod's folder ("src/main.ts", "../lib/x.ts") */
    int nsources;
    char *mappings;
    Seg *segs;
    int nsegs, decoded;
} SrcFile;

struct ModRtSrcMaps {
    SrcFile f[SRCMAP_FILES];
    int n, told;
};

static void file_free(SrcFile *f) {
    free(f->js);
    for (int i = 0; i < f->nsources; i++) free(f->sources[i]);
    free(f->sources), free(f->mappings), free(f->segs);
    memset(f, 0, sizeof *f);
}

void modrt_srcmap_free(ModRt *m) {
    if (!m->srcmaps) return;
    for (int i = 0; i < m->srcmaps->n; i++) file_free(&m->srcmaps->f[i]);
    free(m->srcmaps);
    m->srcmaps = NULL;
}

/* ---- the map's JSON: its top-level object, the three members kept, every other value skipped ---- */

typedef struct { const char *p, *e; } Rd;

static void ws(Rd *r) {
    while (r->p < r->e && (*r->p == ' ' || *r->p == '\t' || *r->p == '\n' || *r->p == '\r')) r->p++;
}

static int hex4(const char *p, unsigned *v) {
    *v = 0;
    for (int i = 0; i < 4; i++) {
        const char c = p[i];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return 0;
        *v = *v << 4 | (unsigned)d;
    }
    return 1;
}

/* a string at r->p: decoded into *out (malloc'd) when out, else skipped; 0 when it is none */
static int str(Rd *r, char **out) {
    if (r->p >= r->e || *r->p != '"') return 0;
    const char *s = ++r->p;
    size_t cap = 0, n = 0;
    char *b = NULL;
    if (out) {
        const char *q = s;
        while (q < r->e && *q != '"') q += *q == '\\' ? 2 : 1;
        cap = (size_t)(q - s) + 1;
        if (!(b = (char *)malloc(cap))) return 0;
    }
    while (r->p < r->e && *r->p != '"') {
        char c = *r->p++;
        if (c == '\\') {
            if (r->p >= r->e) break;
            c = *r->p++;
            unsigned u = 0;
            switch (c) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'u':
                if (r->e - r->p < 4 || !hex4(r->p, &u)) goto bad;
                r->p += 4;
                if (b) {   /* (UTF-8 of the BMP's code point; a surrogate pair's halves each as their own: a name, not text) */
                    if (u < 0x80) b[n++] = (char)u;
                    else if (u < 0x800 && n + 2 <= cap) b[n++] = (char)(0xC0 | u >> 6), b[n++] = (char)(0x80 | (u & 63));
                    else if (n + 3 <= cap) b[n++] = (char)(0xE0 | u >> 12), b[n++] = (char)(0x80 | (u >> 6 & 63)), b[n++] = (char)(0x80 | (u & 63));
                }
                continue;
            default: break;   /* (\" \\ \/) */
            }
        }
        if (b && n + 1 < cap) b[n++] = c;
    }
    if (r->p >= r->e) goto bad;
    r->p++;
    if (b) b[n] = 0, *out = b;
    return 1;
bad:
    free(b);
    return 0;
}

static int skip(Rd *r, int depth) {
    ws(r);
    if (r->p >= r->e || depth > 64) return 0;
    const char c = *r->p;
    if (c == '"') return str(r, NULL);
    if (c == '{' || c == '[') {
        const char close = c == '{' ? '}' : ']';
        r->p++;
        ws(r);
        if (r->p < r->e && *r->p == close) return r->p++, 1;
        for (;;) {
            if (c == '{') {
                ws(r);
                if (!str(r, NULL)) return 0;
                ws(r);
                if (r->p >= r->e || *r->p++ != ':') return 0;
            }
            if (!skip(r, depth + 1)) return 0;
            ws(r);
            if (r->p >= r->e) return 0;
            if (*r->p == ',') { r->p++; continue; }
            if (*r->p == close) return r->p++, 1;
            return 0;
        }
    }
    const char *s = r->p;   /* (a number, true, false, null) */
    while (r->p < r->e && (strchr("+-.eE", *r->p) || (*r->p >= '0' && *r->p <= '9') || (*r->p >= 'a' && *r->p <= 'z'))) r->p++;
    return r->p > s;
}

/* "a/b/../c" made "a/c" in place, "./" parts dropped; ".." kept where it climbs past the start ("../src/x.ts") */
static void normalize(char *p) {
    char *parts[256];
    int n = 0, up = 0;   /* (up: the leading ".." parts, kept) */
    for (char *s = p; *s && n < 256;) {
        char *e = strchr(s, '/');
        if (e) *e = 0;
        if (!strcmp(s, "..")) {
            if (n > up) n--;
            else parts[n++] = s, up++;
        } else if (*s && strcmp(s, ".")) parts[n++] = s;
        if (!e) break;
        s = e + 1;
    }
    char buf[2048];
    size_t o = 0;
    for (int i = 0; i < n && o < sizeof buf - 1; i++) o += (size_t)snprintf(buf + o, sizeof buf - o, "%s%s", i ? "/" : "", parts[i]);
    if (o >= sizeof buf) o = sizeof buf - 1;
    memcpy(p, buf, o + 1);
}

/* dir (with its '/', or "") + root + name, normalized: malloc'd */
static char *join(const char *dir, const char *root, const char *name) {
    const int abs = name[0] == '/';
    const size_t dl = abs ? 0 : strlen(dir), rl = abs || !root ? 0 : strlen(root), nl = strlen(name);
    char *p = (char *)malloc(dl + rl + nl + 3);
    if (!p) return NULL;
    size_t n = 0;
    memcpy(p + n, dir, dl), n += dl;
    if (rl) {
        memcpy(p + n, root, rl), n += rl;
        if (p[n - 1] != '/') p[n++] = '/';
    }
    memcpy(p + n, name + abs, nl - (size_t)abs + 1);
    normalize(p);
    return p;
}

/* A map's text read into f (its sources made relative to the mod's folder through dir, the map's own folder): 1, or 0
   with why */
static int parse_into(const char *text, size_t len, const char *dir, SrcFile *f, char *why, size_t cap) {
    Rd r = {text, text + len};
    char *root = NULL;
    char **srcs = NULL;
    int nsrcs = 0, version = 0, sections = 0;
    ws(&r);
    if (r.p < r.e && (unsigned char)*r.p == 0xEF) r.p += 3;   /* (a byte order mark) */
    ws(&r);
    if (r.p >= r.e || *r.p++ != '{') goto bad;
    ws(&r);
    if (r.p < r.e && *r.p == '}') r.p++;
    else
        for (;;) {
            char *key = NULL;
            ws(&r);
            if (!str(&r, &key)) goto bad;
            ws(&r);
            if (r.p >= r.e || *r.p++ != ':') { free(key); goto bad; }
            ws(&r);
            int ok;
            if (!strcmp(key, "mappings")) free(f->mappings), f->mappings = NULL, ok = str(&r, &f->mappings);
            else if (!strcmp(key, "sourceRoot")) {
                free(root), root = NULL;
                ok = r.p < r.e && *r.p == '"' ? str(&r, &root) : skip(&r, 0);
            } else if (!strcmp(key, "version")) {
                version = r.p < r.e ? atoi(r.p) : 0;
                ok = skip(&r, 0);
            } else if (!strcmp(key, "sections")) sections = 1, ok = skip(&r, 0);
            else if (!strcmp(key, "sources") && !srcs) {
                ok = r.p < r.e && *r.p == '[';
                if (ok) r.p++;
                ws(&r);
                if (ok && r.p < r.e && *r.p == ']') r.p++;
                else
                    while (ok) {
                        ws(&r);
                        char *s = NULL;
                        if (r.p < r.e && *r.p == '"') ok = str(&r, &s);
                        else ok = skip(&r, 0);   /* (null: a source with no name) */
                        if (!ok || nsrcs >= SRCMAP_SOURCES) { free(s); ok = 0; break; }
                        char **g = (char **)realloc(srcs, sizeof *srcs * (size_t)(nsrcs + 1));
                        if (!g) { free(s); ok = 0; break; }
                        srcs = g, srcs[nsrcs++] = s;
                        ws(&r);
                        if (r.p < r.e && *r.p == ',') { r.p++; continue; }
                        ok = r.p < r.e && *r.p++ == ']';
                        break;
                    }
            } else ok = skip(&r, 0);
            free(key);
            if (!ok) goto bad;
            ws(&r);
            if (r.p < r.e && *r.p == ',') { r.p++; continue; }
            if (r.p < r.e && *r.p == '}') break;
            goto bad;
        }
    if (sections) {
        snprintf(why, cap, "an index map (\"sections\"), which is not read");
        goto fail;
    }
    if (version != 3 || !f->mappings || !nsrcs) {
        snprintf(why, cap, "not a version 3 map with sources and mappings");
        goto fail;
    }
    f->sources = (char **)calloc((size_t)nsrcs, sizeof *f->sources);
    if (!f->sources) goto oom;
    f->nsources = nsrcs;
    for (int i = 0; i < nsrcs; i++) {
        if (srcs[i] && !(f->sources[i] = join(dir, root, srcs[i]))) goto oom;
        /* (a name is shown in the log: no control character of the mod's may make a line of its own there) */
        for (char *c = f->sources[i]; c && *c; c++)
            if ((unsigned char)*c < 0x20 || *c == 0x7f) *c = '?';
    }
    for (int i = 0; i < nsrcs; i++) free(srcs[i]);
    free(srcs), free(root);
    return 1;
bad:
    snprintf(why, cap, "not JSON text of a source map (at byte %zu)", (size_t)(r.p - text));
    goto fail;
oom:
    snprintf(why, cap, "out of memory");
fail:
    for (int i = 0; i < nsrcs; i++) free(srcs[i]);
    free(srcs), free(root);
    return 0;
}

/* ---- the mappings: base64 VLQ, ';' between generated lines, ',' between segments ---- */

static int b64(char c) {
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
         : c == '+' ? 62 : c == '/' ? 63 : -1;
}

static int vlq(const char **p, int32_t *out) {
    int64_t v = 0;
    int shift = 0, d;
    do {
        if ((d = b64(**p)) < 0 || shift > 30) return 0;
        (*p)++;
        v |= (int64_t)(d & 31) << shift;
        shift += 5;
    } while (d & 32);
    *out = (int32_t)(v & 1 ? -(v >> 1) : v >> 1);
    return 1;
}

static void decode(SrcFile *f) {
    f->decoded = 1;
    const char *p = f->mappings;
    int cap = 0;
    int32_t gl = 0, gc = 0, src = 0, sl = 0, sc = 0;   /* (a segment's fifth field, its name, is not used)*/
    while (*p) {
        if (*p == ';') { gl++, gc = 0, p++; continue; }
        if (*p == ',') { p++; continue; }
        int32_t v[5];
        int k = 0;
        while (k < 5 && *p && *p != ',' && *p != ';' && vlq(&p, &v[k])) k++;
        if (*p && *p != ',' && *p != ';') break;   /* (not VLQ: what came before is kept) */
        gc += v[0];
        if (k < 4) continue;   /* (a segment with no source) */
        src += v[1], sl += v[2], sc += v[3];
        if (src < 0 || src >= f->nsources || sl < 0 || sc < 0 || gc < 0) continue;
        if (f->nsegs == cap) {
            if (cap >= SRCMAP_SEGS) break;
            cap = cap ? cap * 2 : 1024;
            Seg *g = (Seg *)realloc(f->segs, sizeof *g * (size_t)cap);
            if (!g) break;
            f->segs = g;
        }
        f->segs[f->nsegs++] = (Seg){gl, gc, src, sl, sc};
    }
    free(f->mappings);
    f->mappings = NULL;
}

/* the segment at generated line gl and column gc (0-based): the last of its line at or before gc; NULL none */
static const Seg *lookup(SrcFile *f, int32_t gl, int32_t gc) {
    if (!f->decoded) decode(f);
    int lo = 0, hi = f->nsegs;   /* (sorted by line, then column, as a map lists them) */
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        const Seg *s = &f->segs[mid];
        if (s->gl < gl || (s->gl == gl && s->gc <= gc)) lo = mid + 1;
        else hi = mid;
    }
    if (!lo || f->segs[lo - 1].gl != gl || !f->sources[f->segs[lo - 1].src]) return NULL;
    return &f->segs[lo - 1];
}

/* ---- a module's map, found and read once ---- */

static char *b64_decode(const char *s, size_t n, size_t *out_n) {
    char *b = (char *)malloc(n / 4 * 3 + 4);
    if (!b) return NULL;
    size_t o = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < n && s[i] != '='; i++) {
        const int d = b64(s[i]);
        if (d < 0) { free(b); return NULL; }
        acc = acc << 6 | (uint32_t)d, bits += 6;
        if (bits >= 8) bits -= 8, b[o++] = (char)(acc >> bits & 0xFF);
    }
    b[o] = 0;
    *out_n = o;
    return b;
}

static void bad_map(ModRt *m, const char *rel, const char *why) {
    if (m->srcmaps->told++) return;
    hos_log_at(MODRT_LOG_WARN, "script runtime: %s: the source map of %s is left out: %s (its stack lines name the built "
               "file)", m->id, rel, why);
}

static SrcFile *file_of(ModRt *m, const char *js, size_t jl) {
    const char *root = m->root ? m->root : m->parent ? m->parent->root : NULL;
    if (!root) return NULL;
    if (!m->srcmaps && !(m->srcmaps = (struct ModRtSrcMaps *)calloc(1, sizeof *m->srcmaps))) return NULL;
    struct ModRtSrcMaps *s = m->srcmaps;
    for (int i = 0; i < s->n; i++)
        if (strlen(s->f[i].js) == jl && !memcmp(s->f[i].js, js, jl)) return s->f[i].state > 0 ? &s->f[i] : NULL;
    if (s->n == SRCMAP_FILES) return NULL;
    SrcFile *f = &s->f[s->n];
    memset(f, 0, sizeof *f);
    if (!(f->js = (char *)malloc(jl + 1))) return NULL;
    memcpy(f->js, js, jl), f->js[jl] = 0;
    s->n++;
    f->state = -1;
    /* the module's folder ("dist/"), for the map's path and the sources' */
    size_t dl = jl;
    while (dl && js[dl - 1] != '/') dl--;
    char dir[512], why[200] = "outside the mod's folder";
    if (dl >= sizeof dir) return NULL;
    memcpy(dir, js, dl), dir[dl] = 0;
    /* its last sourceMappingURL comment, else <module>.map */
    char *map = NULL, *path = NULL;
    size_t mn = 0;
    size_t sn = 0;
    char *src = modrt_read_file(root, f->js, MODRT_MODULE_MAX, &sn, why, sizeof why);
    const char *url = NULL;
    size_t ul = 0;
    for (const char *p = src; p && (p = strstr(p, "sourceMappingURL=")); p += 17) {
        if (p - src < 4 || (memcmp(p - 4, "//# ", 4) && memcmp(p - 4, "//@ ", 4))) continue;
        url = p + 17, ul = strcspn(url, " \t\r\n");
    }
    if (url && ul > 5 && !memcmp(url, "data:", 5)) {
        const char *comma = memchr(url, ',', ul);
        if (comma && comma - url >= 7 && !memcmp(comma - 7, ";base64", 7)) map = b64_decode(comma + 1, ul - (size_t)(comma + 1 - url), &mn);
        if (!map) bad_map(m, f->js, "its data: URL is not base64 JSON");
    } else {
        if (url && ul && ul < 400 && !memchr(url, ':', ul)) {
            char rel[420];
            snprintf(rel, sizeof rel, "%.*s", (int)ul, url);
            path = join(dir, NULL, rel);
        } else {
            path = (char *)malloc(jl + 5);
            if (path) snprintf(path, jl + 5, "%s.map", f->js);
        }
        if (path && path[0] && strncmp(path, "../", 3))
            map = modrt_read_file(root, path, MODRT_SRCMAP_MAX, &mn, why, sizeof why);
        if (!map && url) bad_map(m, f->js, why);   /* (named and not there: said; none named and none beside: quiet) */
    }
    free(src);
    if (map) {
        /* the sources are relative to the map's own folder */
        char mdir[512] = "";
        if (path) {
            size_t pl = strlen(path);
            while (pl && path[pl - 1] != '/') pl--;
            if (pl < sizeof mdir) memcpy(mdir, path, pl), mdir[pl] = 0;
        } else snprintf(mdir, sizeof mdir, "%s", dir);
        char said[160];
        if (parse_into(map, mn, mdir, f, said, sizeof said)) f->state = 1;
        else {
            snprintf(why, sizeof why, "%s: %s", path ? path : "its data: URL", said);
            bad_map(m, f->js, why);
            char *keep = f->js;
            f->js = NULL;
            file_free(f);
            f->js = keep, f->state = -1;
        }
    }
    free(map), free(path);
    return f->state > 0 ? f : NULL;
}

void modrt_srcmap_put(ModRt *m, const char *rel, const char *map, size_t len) {
    if (!m->srcmaps && !(m->srcmaps = (struct ModRtSrcMaps *)calloc(1, sizeof *m->srcmaps))) return;
    struct ModRtSrcMaps *s = m->srcmaps;
    char *name = strdup(rel);
    if (!name) return;
    SrcFile *f = NULL;
    for (int i = 0; i < s->n && !f; i++)
        if (!strcmp(s->f[i].js, rel)) f = &s->f[i];   /* (compiled again: a module of the same name, a reload's) */
    if (f) file_free(f);
    else if (s->n == SRCMAP_FILES) {
        free(name);
        return;
    } else f = &s->f[s->n++];
    memset(f, 0, sizeof *f);
    f->js = name, f->state = -1, f->game = 1;
    char why[160];
    if (parse_into(map, len, "", f, why, sizeof why)) f->state = 1;
    else {
        bad_map(m, rel, why);
        char *keep = f->js;
        f->js = NULL;
        file_free(f);
        f->js = keep, f->state = -1, f->game = 1;
    }
}

/* ---- a line's frames rewritten ---- */

static int digits(const char *p, const char *e, int32_t *v, const char **end) {
    int64_t n = 0;
    const char *s = p;
    while (p < e && *p >= '0' && *p <= '9' && p - s < 9) n = n * 10 + (*p++ - '0');
    *v = (int32_t)n, *end = p;
    return p > s;
}

size_t modrt_srcmap_text(ModRt *m, const char *in, size_t len, char *out, size_t cap) {
    if (!cap) return 0;
    size_t o = 0;
    int mapped = 0;
    const char *e = in + len, *copied = in;
    for (const char *p = in; p < e; p++) {
        /* a frame of the mod's own: "/<path>.js:<line>:<col>" after "(" or "at " (QuickJS's module names start with '/') */
        if (*p != '/' || p == in || (p[-1] != '(' && p[-1] != ' ')) continue;
        const char *q = p + 1;
        while (q < e && *q != ':' && *q != ')' && *q != ' ' && *q != '(') q++;
        if (q >= e || *q != ':' || q - p < 4) continue;
        const size_t pl = (size_t)(q - p - 1);
        if (!((pl > 3 && (!memcmp(q - 3, ".js", 3) || !memcmp(q - 3, ".ts", 3))) ||
              (pl > 4 && (!memcmp(q - 4, ".mjs", 4) || !memcmp(q - 4, ".tsx", 4) || !memcmp(q - 4, ".mts", 4)))))
            continue;
        int32_t line, col;
        const char *after;
        if (!digits(q + 1, e, &line, &after) || after >= e || *after != ':' || !digits(after + 1, e, &col, &after)) continue;
        SrcFile *f = line > 0 && col > 0 ? file_of(m, p + 1, pl) : NULL;
        const Seg *s = f ? lookup(f, line - 1, col - 1) : NULL;
        if (!s) continue;
        char frame[700];
        const int n = f->game ? snprintf(frame, sizeof frame, "%.400s:%d:%d", f->sources[s->src], s->sl + 1, s->sc + 1)
                              : snprintf(frame, sizeof frame, "%.400s:%d:%d (%.*s:%d:%d)", f->sources[s->src], s->sl + 1,
                                         s->sc + 1, (int)(pl > 200 ? 200 : pl), p + 1, line, col);
        const size_t before = (size_t)(p - copied);
        if (o + before + (size_t)n >= cap) break;
        memcpy(out + o, copied, before), o += before;
        memcpy(out + o, frame, (size_t)n), o += (size_t)n;
        copied = after, p = after - 1;
        mapped = 1;
    }
    if (!mapped) return 0;
    size_t rest = (size_t)(e - copied);
    if (o + rest >= cap) {   /* (cut at a character's start) */
        rest = cap - 1 - o;
        while (rest && ((unsigned char)copied[rest] & 0xC0) == 0x80) rest--;
    }
    memcpy(out + o, copied, rest), o += rest;
    out[o] = 0;
    return o;
}
