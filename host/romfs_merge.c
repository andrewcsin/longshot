/* (longshot) The merged-file step: romfs_merge.h has the rules. Longshot's own (Modding API spec 6.1, "archives: an override
   of a member path, applied to every pack that carries the member; packs rebuilt locally", and "parameter files: patch
   operations on keys, folded over the base in load order"). */
#include "hos.h"
#include "byml.h"
#include "mod_ainb_add.h"
#include "mod_content.h"
#include "mod_evfl.h"
#include "mod_patch.h"
#include "mod_text.h"
#include "modcache.h"
#include "restbl.h"
#include "romfs_layers.h"
#include "romfs_merge.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

uint8_t *hos_zs_read(const char *path, size_t *n, size_t limit);   /* zs.c */

/* ---- the parts the mods ship */
#define PART_MAX (256u << 20)          /* (an archive read, or a member file: the game's largest pack is 24 MiB) */
#define CARRIERS_RECORD "longshot pack members 1"
#define PUT_RECORD "longshot pack put 3"
#define CLASH_LINES 16

typedef struct {
    char *archive_key, *archive_rel, *member, *host;
    uint64_t size, mtime, hash;
    int layer, hashed;
    int used, lost, nowhere;   /* (went into a pack; taken somewhere by a lower mod; went nowhere) */
} Member;
static Member *parts;
static int nparts, cap_parts;
static RomfsMergeCount *layer_counts;
static int nlayer_counts;
static const char *const *layer_names;
static int nlayer_names;

static char *copy_str(const char *s) {
    const size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}
static const char *name_of(int layer) { return layer >= 0 && layer < nlayer_names ? layer_names[layer] : "?"; }

static RomfsMergeCount *count_of(int layer) {
    if (layer < 0) return NULL;
    if (layer >= nlayer_counts) {
        const int n = layer + 1;
        RomfsMergeCount *grown = (RomfsMergeCount *)realloc(layer_counts, sizeof *grown * (size_t)n);
        if (!grown) return NULL;
        memset(grown + nlayer_counts, 0, sizeof *grown * (size_t)(n - nlayer_counts));
        layer_counts = grown, nlayer_counts = n;
    }
    return &layer_counts[layer];
}
static void count_note(int layer, const char *fmt, const char *a, const char *b, const char *c) {
    RomfsMergeCount *k = count_of(layer);
    if (k && !k->note[0]) snprintf(k->note, sizeof k->note, fmt, a, b, c);
}

const RomfsMergeCount *romfs_merge_count(int layer) {
    static const RomfsMergeCount none;
    return layer >= 0 && layer < nlayer_counts ? &layer_counts[layer] : &none;
}

void romfs_member(const char *archive_key, const char *archive_rel, const char *member, const char *host, uint64_t size,
                  uint64_t mtime, int layer) {
    RomfsMergeCount *k = count_of(layer);
    if (!k) return;
    k->members++;
    for (const char *p = member; *p; p++)   /* (a member's name is a line of the record and of the log: no control characters) */
        if ((unsigned char)*p < 0x20 || *p == 0x7f) {
            k->unused++;
            count_note(layer, "A member file's name holds a control character: not used%s%s%s", "", "", "");
            return;
        }
    if (nparts == cap_parts) {
        const int cap = cap_parts ? cap_parts * 2 : 32;
        Member *grown = (Member *)realloc(parts, sizeof *grown * (size_t)cap);
        if (!grown) return;
        parts = grown, cap_parts = cap;
    }
    Member *m = &parts[nparts];
    memset(m, 0, sizeof *m);
    m->archive_key = copy_str(archive_key), m->archive_rel = copy_str(archive_rel), m->member = copy_str(member);
    m->host = copy_str(host);
    if (!m->archive_key || !m->archive_rel || !m->member || !m->host) return;
    for (char *p = m->host; *p; p++) if (*p == '\\') *p = '/';
    m->size = size, m->mtime = mtime, m->layer = layer;
    nparts++;
}

/* ---- the game's packs that carry a member of a path (Pack/ and below: *.pack.zs) */
typedef struct { char *rel; uint64_t size, mtime; } GamePack;
typedef struct { GamePack *v; int n, cap; } GamePacks;
typedef struct { int pack, name; } Carrier;   /* (a pack of the game's, and the member path it carries: names[]) */

static int tail_ci(const char *s, const char *tail) {
    const size_t n = strlen(s), k = strlen(tail);
    return n >= k && !_stricmp(s + n - k, tail);
}

static void walk_packs(const char *dir, const char *rel, int depth, GamePacks *out) {
    if (depth > 8) return;
    char pat[MAX_PATH];
    if ((size_t)snprintf(pat, sizeof pat, "%s/*", dir) >= sizeof pat) return;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        char sub[MAX_PATH], sub_rel[MAX_PATH];
        if ((size_t)snprintf(sub, sizeof sub, "%s/%s", dir, fd.cFileName) >= sizeof sub ||
            (size_t)snprintf(sub_rel, sizeof sub_rel, "%s/%s", rel, fd.cFileName) >= sizeof sub_rel)
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) walk_packs(sub, sub_rel, depth + 1, out);
            continue;
        }
        if (!tail_ci(fd.cFileName, ".pack.zs")) continue;
        if (out->n == out->cap) {
            const int cap = out->cap ? out->cap * 2 : 1024;
            GamePack *grown = (GamePack *)realloc(out->v, sizeof *grown * (size_t)cap);
            if (!grown) break;
            out->v = grown, out->cap = cap;
        }
        char *r = copy_str(sub_rel);
        if (r) out->v[out->n++] = (GamePack){r, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow,
                                             ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime};
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static int str_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int pack_cmp(const void *a, const void *b) {
    const GamePack *x = (const GamePack *)a, *y = (const GamePack *)b;
    return strcmp(x->rel ? x->rel : "", y->rel ? y->rel : "");
}

typedef struct { const char *const *names; int nnames; int pack; Carrier **out; int *n, *cap; } Scan;
static void scan_member(const char *name, const uint8_t *data, size_t size, void *ctx) {
    (void)data, (void)size;
    Scan *s = (Scan *)ctx;
    const char *const *hit = (const char *const *)bsearch(&name, s->names, (size_t)s->nnames, sizeof *s->names, str_cmp);
    if (!hit) return;
    if (*s->n == *s->cap) {
        const int cap = *s->cap ? *s->cap * 2 : 256;
        Carrier *grown = (Carrier *)realloc(*s->out, sizeof *grown * (size_t)cap);
        if (!grown) return;
        *s->out = grown, *s->cap = cap;
    }
    (*s->out)[(*s->n)++] = (Carrier){s->pack, (int)(hit - s->names)};
}

/* the carriers of names[0..nnames) (sorted, unique) among the game's packs: from modcache/members.txt when it is of the
   same packs (their paths, sizes and last writes) and names, else each pack read; *nc of them */
static Carrier *carriers(const char *romfs_dir, const GamePacks *packs, const char *const *names, int nnames, int *nc) {
    uint64_t key = modcache_mix(MODCACHE_HASH0, CARRIERS_RECORD, sizeof CARRIERS_RECORD);
    for (int i = 0; i < packs->n; i++) {
        key = modcache_mix(key, packs->v[i].rel, strlen(packs->v[i].rel) + 1);
        key = modcache_mix64(modcache_mix64(key, packs->v[i].size), packs->v[i].mtime);
    }
    for (int i = 0; i < nnames; i++) key = modcache_mix(key, names[i], strlen(names[i]) + 1);
    Carrier *out = NULL;
    int n = 0, cap = 0;
    *nc = 0;
    char record[MAX_PATH], tmp[MAX_PATH + 8];
    if (!modcache_path("members.txt", record, sizeof record, 0)) return NULL;
    FILE *f = fopen(record, "rb");
    if (f) {   /* "<record head>\nkey <key>\n", then "<pack index> <name index>" a line */
        char line[128];
        unsigned long long k = 0;
        int ok = fgets(line, sizeof line, f) && !strncmp(line, CARRIERS_RECORD "\n", sizeof CARRIERS_RECORD) &&
                 fgets(line, sizeof line, f) && sscanf(line, "key %llx", &k) == 1 && k == key;
        while (ok && fgets(line, sizeof line, f)) {
            int p = -1, m = -1;
            if (!strcmp(line, "end\n")) {
                fclose(f);
                *nc = n;
                return out ? out : (Carrier *)calloc(1, sizeof *out);
            }
            if (sscanf(line, "%d %d", &p, &m) != 2 || p < 0 || p >= packs->n || m < 0 || m >= nnames) break;
            if (n == cap) {
                Carrier *grown = (Carrier *)realloc(out, sizeof *grown * (size_t)(cap = cap ? cap * 2 : 256));
                if (!grown) break;
                out = grown;
            }
            out[n++] = (Carrier){p, m};
        }
        fclose(f);
        n = 0;   /* (not whole, or of other packs or names: read them again) */
    }
    const int64_t t0 = hos_now_ns();
    int read = 0, bad = 0;
    for (int i = 0; i < packs->n; i++) {
        char path[MAX_PATH];
        size_t len = 0;
        snprintf(path, sizeof path, "%s%s", romfs_dir, packs->v[i].rel);
        uint8_t *pack = hos_zs_read(path, &len, PART_MAX);
        Scan s = {names, nnames, i, &out, &n, &cap};
        if (!pack || !restbl_sarc_each(pack, len, scan_member, &s)) bad++;
        else read++;
        free(pack);
    }
    hos_log("mods: pack members: the game's %d packs looked into for %d member paths (%d cannot be read), %.0f ms", read + bad,
            nnames, bad, (hos_now_ns() - t0) / 1e6);
    snprintf(tmp, sizeof tmp, "%s.new", record);
    if (modcache_path("members.txt", record, sizeof record, 1) && (f = fopen(tmp, "wb")) != NULL) {
        fprintf(f, CARRIERS_RECORD "\nkey %016llx\n", (unsigned long long)key);
        for (int i = 0; i < n; i++) fprintf(f, "%d %d\n", out[i].pack, out[i].name);
        fprintf(f, "end\n");
        const int failed = ferror(f);
        if (fclose(f) || failed || !MoveFileExA(tmp, record, MOVEFILE_REPLACE_EXISTING)) remove(tmp);
    }
    *nc = n;
    return out ? out : (Carrier *)calloc(1, sizeof *out);
}


/* ---- typed patches (mod_patch.h): a mod's patches/<any path>.json */
typedef struct {
    char *file, *host;       /* (its path under the mod's folder, for the log; on this PC) */
    uint64_t size, mtime, hash;
    int layer, hashed, ok;   /* (ok: read as a patch file) */
    ModPatch patch;
    char *target_key;        /* (the target in lower case: a file of the layers or the game's) */
    int loose;               /* (its target is a file of the RomFS, not a member of the packs) */
    int applied, partly, lost, taken, nowhere;
    char result;             /* (what it came to last: 'a', 'p', 'f', 'w') */
    const char *taken_by;    /* ('w': the mod whose whole file or member is used) */
    char *op_failed;         /* (each op that did not apply, when it was applied at this start) */
} Patch;
static Patch *patches;
static int npatches, cap_patches;

void romfs_patch(const char *file, const char *host, uint64_t size, uint64_t mtime, int layer) {
    RomfsMergeCount *k = count_of(layer);
    if (!k) return;
    k->patch_files++;
    if (npatches == cap_patches) {
        const int cap = cap_patches ? cap_patches * 2 : 16;
        Patch *grown = (Patch *)realloc(patches, sizeof *grown * (size_t)cap);
        if (!grown) return;
        patches = grown, cap_patches = cap;
    }
    Patch *pt = &patches[npatches];
    memset(pt, 0, sizeof *pt);
    if (!(pt->file = copy_str(file)) || !(pt->host = copy_str(host))) return;
    for (char *q = pt->host; *q; q++) if (*q == '\\') *q = '/';
    pt->size = size, pt->mtime = mtime, pt->layer = layer;
    npatches++;
}

static void patch_hash(Patch *pt) {
    if (!pt->hashed) pt->hashed = modcache_hash(pt->host, pt->size, pt->mtime, &pt->hash) ? 1 : -1;
}

/* ---- (longshot) new packs of the content stage (romfs_content_pack) */
typedef struct { char *spec, *dir; int layer, done; } NewPack;
static NewPack *new_packs;
static int nnew_packs;

void romfs_content_pack(const char *spec_host, const char *dir, int layer) {
    NewPack *g = (NewPack *)realloc(new_packs, sizeof *g * (size_t)(nnew_packs + 1));
    if (!g) return;
    new_packs = g;
    NewPack *np = &new_packs[nnew_packs];
    memset(np, 0, sizeof *np);
    if (!(np->spec = copy_str(spec_host)) || !(np->dir = copy_str(dir))) {
        free(np->spec), free(np->dir);
        return;
    }
    for (char *q = np->spec; *q; q++) if (*q == '\\') *q = '/';
    for (char *q = np->dir; *q; q++) if (*q == '\\') *q = '/';
    np->layer = layer;
    nnew_packs++;
}

/* ---- the archives members and patches go into */
typedef struct {
    const char *key, *rel;   /* (the archive's RomFS path in lower case, and as spelled) */
    Member *m;               /* a member file, or */
    Patch *pt;               /* a patch of a member */
    int carried;             /* (it goes in as a pack of the game's carries the member: replaced, never added) */
} App;

static const char *app_name(const App *a) { return a->m ? a->m->member : a->pt->patch.target; }
static int app_layer(const App *a) { return a->m ? a->m->layer : a->pt->layer; }

static int app_cmp(const void *a, const void *b) {
    const App *x = (const App *)a, *y = (const App *)b;
    int c = strcmp(x->key, y->key);
    if (!c) c = strcmp(app_name(x), app_name(y));
    if (!c) c = (x->m == NULL) - (y->m == NULL);   /* (a name's member files, then its patches) */
    if (!c) c = (app_layer(x) > app_layer(y)) - (app_layer(x) < app_layer(y));
    if (!c && x->pt) c = strcmp(x->pt->file, y->pt->file);
    if (!c) c = (x->carried < y->carried) - (x->carried > y->carried);   /* (its own archive's last: the one kept) */
    if (!c && x->m) c = strcmp(x->m->archive_key, y->m->archive_key);   /* (one mod's two folders with it: by their paths) */
    if (!c && x->m) c = strcmp(x->m->host, y->m->host);
    return c;
}

static uint8_t *read_whole(const char *path, size_t *n, size_t limit) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long long size = _ftelli64(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = size >= 0 && size <= (long long)limit ? (uint8_t *)malloc((size_t)size + 1) : NULL;
    if (b && fread(b, 1, (size_t)size, f) != (size_t)size) free(b), b = NULL;
    fclose(f);
    if (b) *n = (size_t)size, b[size] = 0;   /* (NUL after it: a text file read so is a C string) */
    return b;
}

typedef struct { const char *name; const uint8_t *data; size_t size; int found; } Find;
static void find_member(const char *name, const uint8_t *data, size_t size, void *ctx) {
    Find *f = (Find *)ctx;
    if (strcmp(name, f->name)) return;
    f->data = data, f->size = size, f->found++;
}
/* the member's bytes in the archive p (the one node of that name): 1 with them, 0 none or several */
static int member_in(const uint8_t *p, size_t n, const char *name, const uint8_t **data, size_t *size) {
    Find f = {name, NULL, 0, 0};
    if (!p || !restbl_sarc_each(p, n, find_member, &f) || f.found != 1) return 0;
    *data = f.data, *size = f.size;
    return 1;
}

typedef struct { int made, cached, files, clashes, failures; } PutCount;

/* the op of a patch that does not apply, in the log (the first FAIL_LINES of them) */
#define FAIL_LINES 16
typedef struct { Patch **pats; const char *rel; PutCount *pc; } FailCtx;
static void op_failed(int use, int op, const char *why, void *ctx) {
    FailCtx *f = (FailCtx *)ctx;
    Patch *pt = f->pats[use];
    if (!pt->op_failed) pt->op_failed = (char *)calloc((size_t)pt->patch.nops + 1, 1);
    if (pt->op_failed) pt->op_failed[op] = 1;
    if (f->pc->failures++ < FAIL_LINES)
        hos_log("mods: %s (%s): op %d (%s %s) does not apply to %s: %s", pt->file, name_of(pt->layer), op + 1,
                pt->patch.ops[op].op == MOD_PATCH_SET ? "set" : pt->patch.ops[op].op == MOD_PATCH_ADD ? "add" : "remove",
                pt->patch.ops[op].path, f->rel, why);
}

/* bytes (a BYML document) with the patches pats[0..n) applied in their order: the document written again (malloc'd),
   NULL when nothing of them applied or it cannot be read; res[i] each patch's: 'a' all its ops, 'p' some, 'f' none */
static uint8_t *text_patched(const uint8_t *bytes, size_t len, Patch **pats, int n, const char *rel, PutCount *pc, char *res,
                             size_t *out_n);
static uint8_t *flow_patched(const uint8_t *bytes, size_t len, Patch **pats, int n, const char *rel, PutCount *pc, char *res,
                             size_t *out_n);
static uint8_t *patched(const uint8_t *bytes, size_t len, Patch **pats, int n, const char *rel, PutCount *pc, char *res,
                        size_t *out_n) {
    if (n && pats[0]->patch.kind == MOD_PATCH_TEXTS) return text_patched(bytes, len, pats, n, rel, pc, res, out_n);
    if (n && pats[0]->patch.kind == MOD_PATCH_FLOW) return flow_patched(bytes, len, pats, n, rel, pc, res, out_n);
    Byml doc;
    const char *why = NULL;
    memset(res, 'f', (size_t)n);
    if (!byml_read(bytes, len, &doc, &why)) {
        if (pc->failures++ < FAIL_LINES) hos_log("mods: %s cannot be read as BYML (%s): its patches do not apply", rel, why);
        return NULL;
    }
    ModPatchUse *uses = (ModPatchUse *)calloc((size_t)n + 1, sizeof *uses);
    uint8_t *out = NULL;
    int total = 0;
    if (uses) {
        for (int i = 0; i < n; i++) uses[i] = (ModPatchUse){&pats[i]->patch, pats[i]->layer};
        for (int i = 0; i < n; i++) {   /* (each patch on its own, in order, so each one's result is known) */
            Patch *one[1] = {pats[i]};
            FailCtx f1 = {one, rel, pc};
            const int done = mod_patch_apply(&doc, &uses[i], 1, op_failed, &f1);
            res[i] = done == pats[i]->patch.nops ? 'a' : done ? 'p' : 'f';
            total += done;
        }
        if (total) out = byml_write(&doc, out_n);
        if (total && !out && pc->failures++ < FAIL_LINES) hos_log("mods: %s with its patches would be too large: they do not apply", rel);
        if (!out) memset(res, 'f', (size_t)n);
    }
    free(uses);
    byml_free(&doc);
    return out;
}

/* the same for a text archive (bytes: a decompressed SARC) and its texts patches (mod_text.h), each applied on what the ones
   before it made; a patch of another kind in the group does not apply to it */
static uint8_t *text_patched(const uint8_t *bytes, size_t len, Patch **pats, int n, const char *rel, PutCount *pc, char *res,
                             size_t *out_n) {
    uint8_t *cur = NULL;
    size_t cur_n = len;
    memset(res, 'f', (size_t)n);
    for (int i = 0; i < n; i++) {
        if (pats[i]->patch.kind != MOD_PATCH_TEXTS) {
            if (pc->failures++ < FAIL_LINES) hos_log("mods: %s (%s): %s is a text archive: only texts patches apply to it", pats[i]->file,
                                                     name_of(pats[i]->layer), rel);
            continue;
        }
        const ModPatchUse use = {&pats[i]->patch, pats[i]->layer};
        Patch *one[1] = {pats[i]};
        FailCtx f1 = {one, rel, pc};
        int done = 0;
        size_t made_n = 0;
        uint8_t *made = mod_text_apply(cur ? cur : bytes, cur ? cur_n : len, &use, 1, op_failed, &f1, &done, &made_n);
        res[i] = done == pats[i]->patch.nops ? 'a' : done ? 'p' : 'f';
        if (made) free(cur), cur = made, cur_n = made_n;
        else res[i] = 'f';
    }
    *out_n = cur_n;
    return cur;
}

/* the same for an event flow (bytes: a decompressed BFEVFL) and its flow patches (host/mod_evfl.h), each applied on what the
   ones before it made, its new events named after its mod; a patch of another kind in the group does not apply to it */
typedef struct { Patch *pt; FailCtx *f; } FlowFail;
static void flow_op_failed(int op, const char *why, void *ctx) {
    FlowFail *x = (FlowFail *)ctx;
    op_failed(0, op, why, x->f);
}
static uint8_t *flow_patched(const uint8_t *bytes, size_t len, Patch **pats, int n, const char *rel, PutCount *pc, char *res,
                             size_t *out_n) {
    uint8_t *cur = NULL;
    size_t cur_n = len;
    memset(res, 'f', (size_t)n);
    for (int i = 0; i < n; i++) {
        if (pats[i]->patch.kind != MOD_PATCH_FLOW) {
            if (pc->failures++ < FAIL_LINES) hos_log("mods: %s (%s): %s is an event flow: only flow patches apply to it", pats[i]->file,
                                                     name_of(pats[i]->layer), rel);
            continue;
        }
        const ModJson **ops = (const ModJson **)calloc((size_t)pats[i]->patch.nops + 1, sizeof *ops);
        if (!ops) continue;
        for (int k = 0; k < pats[i]->patch.nops; k++) ops[k] = pats[i]->patch.ops[k].value;
        Patch *one[1] = {pats[i]};
        FailCtx f1 = {one, rel, pc};
        FlowFail ff = {pats[i], &f1};
        int done = 0;
        size_t made_n = 0;
        char why[200] = "";
        uint8_t *made = mod_evfl_apply(cur ? cur : bytes, cur ? cur_n : len, ops, pats[i]->patch.nops, name_of(pats[i]->layer),
                                       flow_op_failed, &ff, &done, &made_n, why, sizeof why);
        free(ops);
        res[i] = done == pats[i]->patch.nops ? 'a' : done ? 'p' : 'f';
        if (made) free(cur), cur = made, cur_n = made_n;
        else {
            res[i] = 'f';
            if (why[0] && pc->failures++ < FAIL_LINES) hos_log("mods: %s (%s) does not apply to %s: %s", pats[i]->file, name_of(pats[i]->layer), rel, why);
        }
    }
    *out_n = cur_n;
    return cur;
}

/* what one patch came to ('a', 'p', 'f', 'w': a lower mod's whole file), in its counts */
static void patch_result(Patch *pt, char r, const char *rel, const char *whole_by) {
    pt->result = r;
    if (r == 'w') pt->taken_by = whole_by;
    if (r == 'a' || r == 'p') pt->applied = 1;
    if (r == 'p' || r == 'f') {
        pt->partly = 1;
        count_note(pt->layer, "%s: some of its ops do not apply to %s%s", pt->file, rel, "");
    }
    if (r == 'w') {
        pt->taken = 1;
        count_note(pt->layer, "%s: %s's whole file of %s is used (lower in the list)", pt->file, whole_by, rel);
    }
}

/* A made file's note: a character for each part (member file, then patch) and, after a ';', the layer each 'w' gave way
   to, ',' between them: "rw;2". 1 when note is that of n parts, with the layers in wl[] (each part's, -1 none) */
static int note_read(const char *note, int n, int *wl) {
    if ((int)strcspn(note, ";") != n) return 0;
    const char *at = note[n] == ';' ? note + n + 1 : "";
    for (int i = 0; i < n; i++) {
        wl[i] = -1;
        if (note[i] != 'w') continue;
        char *end = NULL;
        const long l = strtol(at, &end, 10);
        if (end == at || l < 0 || l >= nlayer_names) return 0;
        wl[i] = (int)l;
        at = *end == ',' ? end + 1 : end;
    }
    return 1;
}
static void note_write(char *note, size_t cap, int n, const int *wl) {
    size_t k = (size_t)n;
    int first = 1;
    for (int i = 0; i < n && k + 12 < cap; i++)
        if (note[i] == 'w') k += (size_t)snprintf(note + k, cap - k, "%s%d", first ? ";" : ",", wl[i]), first = 0;
    note[k] = 0;
}

/* the layer whose copy changed the member `name` of the archive the layers serve (its bytes are not the game's: orig, NULL
   when the game's copy was not read or there is none, has_game whether there is), -1 none. A mod's whole copy: its layer
   when it changed the member. The archive made of several mods' copies (p->made): the lowest copy in the list that changed
   it, not the lowest copy (which may have left the member as the game has it). copy[] the copies read so far */
static int changer_of(const RomfsPath *p, int whole, const uint8_t *base, size_t bn, const uint8_t *orig, size_t gn, int has_game,
                      const char *name, uint8_t **copy, size_t *copy_n) {
    const uint8_t *was = NULL, *game_was = NULL;
    size_t was_n = 0, game_n = 0;
    const int in_game = orig && member_in(orig, gn, name, &game_was, &game_n);
    if (whole < 0) return -1;
    if (!(p && p->made)) {
        if (!member_in(base, bn, name, &was, &was_n)) return -1;
        return has_game && in_game && game_n == was_n && !memcmp(was, game_was, was_n) ? -1 : whole;
    }
    for (int i = p->ncopies - 1; i >= 0; i--) {
        if (!copy[i]) {
            char host[MAX_PATH];
            snprintf(host, sizeof host, "%s", p->copies[i].host);
            for (char *q = host; *q; q++) if (*q == '\\') *q = '/';
            if (!(copy[i] = hos_zs_read(host, &copy_n[i], PART_MAX))) continue;
        }
        if (!member_in(copy[i], copy_n[i], name, &was, &was_n)) continue;
        if (!(has_game && in_game && game_n == was_n && !memcmp(was, game_was, was_n))) return p->copies[i].layer;
    }
    return -1;
}

/* the archive key/rel with the member files pick[0..n) (one a member, the last layer's) and the patches of its members
   pats[0..np) (in each member's layers' order) put in: made or found made, served */
static void put_one(const char *key, const char *rel, App *pick, int n, App *pats, int np,
                    int (*game_file)(const char *, char *, size_t), PutCount *pc) {
    RomfsPath *p = romfs_find(key);
    const RomfsCopy *top = p ? romfs_top(p) : NULL;
    char base_host[MAX_PATH], game[MAX_PATH], path[MAX_PATH], note[MODCACHE_NOTE];
    int whole = -1;   /* (the layer that serves the archive whole, -1 the game's own) */
    const int has_game = game_file(rel, game, sizeof game);
    if (n + np >= MODCACHE_NOTE / 4) {
        hos_log("mods: pack members: %s: %d member files and patches of the mods go into it, more than %d: none of them is put in",
                rel, n + np, MODCACHE_NOTE / 4 - 1);
        return;
    }
    if (p && p->made) {
        snprintf(base_host, sizeof base_host, "%s", p->made);
        for (int i = 0; i < p->ncopies; i++) whole = p->copies[i].layer > whole ? p->copies[i].layer : whole;
    } else if (top && !p->is_dir) {
        snprintf(base_host, sizeof base_host, "%s", top->host);
        whole = top->layer;
    } else if (has_game) {
        snprintf(base_host, sizeof base_host, "%s", game);
    } else {
        for (int i = 0; i < n; i++)
            if (!pick[i].carried) {
                pick[i].m->nowhere = 1;
                count_note(pick[i].m->layer, "Its members for %s go nowhere: no mod and not the game has that archive%s%s", rel, "", "");
            }
        return;
    }
    for (char *q = base_host; *q; q++) if (*q == '\\') *q = '/';
    for (char *q = game; *q; q++) if (*q == '\\') *q = '/';
    /* (the key: what is made of what, by content; the member and patch files' hashes are kept by their size and last write) */
    uint64_t h = 0, sz = 0, k = modcache_mix(MODCACHE_HASH0, PUT_RECORD, sizeof PUT_RECORD);
    k = modcache_mix(k, key, strlen(key) + 1);
    if (!modcache_hash_path(base_host, &h, &sz)) {
        hos_log("mods: pack members: %s cannot be read: its members and patches from the mods are not put in", rel);
        return;
    }
    k = modcache_mix64(modcache_mix64(k, h), (uint64_t)(int64_t)whole);
    int below = 0;   /* (a part from a layer above the one that serves the archive whole: the game's copy tells who changed it) */
    for (int i = 0; i < n; i++) below |= pick[i].m->layer < whole;
    for (int i = 0; i < np; i++) below |= pats[i].pt->layer < whole;
    k = modcache_mix64(k, below && has_game && modcache_hash_path(game, &h, &sz) ? h : 0);
    if (below && p && p->made)   /* (which copy changed a member: each copy's content and layer) */
        for (int i = 0; i < p->ncopies; i++)
            k = modcache_mix64(modcache_mix64(k, modcache_hash(p->copies[i].host, p->copies[i].size, p->copies[i].mtime, &h) ? h : 0),
                               (uint64_t)p->copies[i].layer);
    for (int i = 0; i < n; i++) {
        Member *m = pick[i].m;
        if (!m->hashed) m->hashed = modcache_hash(m->host, m->size, m->mtime, &m->hash) ? 1 : -1;
        k = modcache_mix(k, m->member, strlen(m->member) + 1);
        k = modcache_mix64(modcache_mix64(modcache_mix64(k, m->hashed > 0 ? m->hash : 0), (uint64_t)m->layer), (uint64_t)pick[i].carried);
    }
    for (int i = 0; i < np; i++) {
        Patch *pt = pats[i].pt;
        patch_hash(pt);
        k = modcache_mix(k, pt->patch.target, strlen(pt->patch.target) + 1);
        k = modcache_mix64(modcache_mix64(k, pt->hashed > 0 ? pt->hash : 0), (uint64_t)pt->layer);
    }
    const char *leaf = strrchr(rel, '/') ? strrchr(rel, '/') + 1 : rel;
    char none[MAX_PATH];
    snprintf(none, sizeof none, "%s.none", leaf);   /* (a record that nothing needed making) */
    int wl[MODCACHE_NOTE / 4];
    note[0] = 0;
    int cached = modcache_made(k, leaf, path, sizeof path, note, sizeof note) && note_read(note, n + np, wl);
    if (!cached && modcache_made(k, none, path, sizeof path, note, sizeof note) && note_read(note, n + np, wl)) cached = 2, path[0] = 0;
    if (!cached) {   /* (made now: the archive, the game's copy where it tells, the member files, the patches) */
        size_t bn = 0, gn = 0, out_n = 0;
        uint8_t *base = hos_zs_read(base_host, &bn, PART_MAX), *orig = NULL, *out = NULL;
        if (base && below && has_game) orig = hos_zs_read(game, &gn, PART_MAX);
        uint8_t **bytes = (uint8_t **)calloc((size_t)(n + np) + 1, sizeof *bytes);   /* (what is put: a file's, or patched) */
        RestblPut *puts = (RestblPut *)calloc((size_t)(n + np) + 1, sizeof *puts);
        Patch **group = (Patch **)calloc((size_t)np + 1, sizeof *group);
        int *at = (int *)calloc((size_t)n + 1, sizeof *at);   /* (each pick's put, -1 none) */
        uint8_t **copy = (uint8_t **)calloc((size_t)(p ? p->ncopies : 0) + 1, sizeof *copy);
        size_t *copy_n = (size_t *)calloc((size_t)(p ? p->ncopies : 0) + 1, sizeof *copy_n);
        int nputs = 0, r = RESTBL_UNREADABLE;
        memset(note, 'n', (size_t)(n + np));
        note[n + np] = 0;
        for (int i = 0; i < n + np; i++) wl[i] = -1;
        if (base && bytes && puts && group && at && copy && copy_n) {
            for (int i = 0; i < n; i++) at[i] = -1;
            /* each member name, in order: its file (pick), then its patches */
            int pi = 0, qi = 0;
            while (pi < n || qi < np) {
                const char *name = pi < n && (qi >= np || strcmp(pick[pi].m->member, pats[qi].pt->patch.target) <= 0)
                                       ? pick[pi].m->member : pats[qi].pt->patch.target;
                const int has_pick = pi < n && !strcmp(pick[pi].m->member, name);
                int q_end = qi;
                while (q_end < np && !strcmp(pats[q_end].pt->patch.target, name)) q_end++;
                const uint8_t *was = NULL;
                size_t was_n = 0;
                const int in_base = member_in(base, bn, name, &was, &was_n);
                /* (the layer that changed the member in the archive the layers serve: last layer wins over a part above it) */
                const int changer = below ? changer_of(p, whole, base, bn, orig, gn, has_game, name, copy, copy_n) : -1;   /* (else every part is lower) */
                const uint8_t *src = in_base ? was : NULL;
                size_t src_n = in_base ? was_n : 0;
                int src_layer = changer, carried = 1;
                uint8_t *file = NULL;
                if (has_pick) {
                    Member *m = pick[pi].m;
                    if (m->layer < changer) {
                        note[pi] = 'w', wl[pi] = changer;
                    } else if (m->hashed > 0 && (file = read_whole(m->host, &src_n, PART_MAX)) != NULL) {
                        src = file, src_layer = m->layer, carried = pick[pi].carried;
                        note[pi] = 's';   /* (put below: 'r' once it is in) */
                    }
                }
                int ng = 0;
                for (int q = qi; q < q_end; q++) {
                    Patch *pt = pats[q].pt;
                    if (pt->layer < src_layer) note[n + q] = 'w', wl[n + q] = src_layer;   /* (a lower mod's whole member, or pack) */
                    else group[ng++] = pt;
                }
                uint8_t *made = NULL;
                size_t made_n = 0;
                char res[MODCACHE_NOTE];
                if (ng && !src) {
                    for (int q = qi; q < q_end; q++)
                        if (note[n + q] != 'w') note[n + q] = 'f';
                } else if (ng && tail_ci(name, ".zs")) {   /* (a compressed member: the BYML inside it is not read here) */
                    for (int q = qi; q < q_end; q++)
                        if (note[n + q] != 'w') note[n + q] = 'f';
                    if (pc->failures++ < FAIL_LINES) hos_log("mods: %s in %s is compressed: patches of it do not apply", name, rel);
                } else if (ng && (made = patched(src, src_n, group, ng, name, pc, res, &made_n)) != NULL) {
                    for (int q = qi, g = 0; q < q_end; q++)
                        if (note[n + q] != 'w') note[n + q] = res[g++];
                } else if (ng) {
                    for (int q = qi, g = 0; q < q_end; q++)
                        if (note[n + q] != 'w') note[n + q] = res[g++];
                }
                if (made) {
                    free(file);
                    file = made, src = made, src_n = made_n;
                }
                if (file) {   /* (a member file, patched or not, or the archive's member patched) */
                    bytes[nputs] = file;
                    if (has_pick) at[pi] = nputs;
                    puts[nputs++] = (RestblPut){name, src, src_n, carried, 0};
                }
                if (has_pick) pi++;
                qi = q_end;
            }
            r = nputs ? restbl_sarc_put(base, bn, puts, nputs, PART_MAX, &out, &out_n) : RESTBL_NOTHING;
            for (int i = 0; i < n; i++)
                if (at[i] >= 0) {
                    const int st = puts[at[i]].status;
                    note[i] = st == RESTBL_PUT_REPLACED || st == RESTBL_PUT_ADDED ? 'r' : st == RESTBL_PUT_SAME ? 's' : 'n';
                } else if (note[i] == 's') {
                    note[i] = 'n';
                }
        }
        if (r == RESTBL_UNREADABLE)
            hos_log("mods: pack members: %s cannot be read as an archive (%s): its members and patches from the mods are not put "
                    "in", rel, p && p->made ? "made of several mods' copies" : whole >= 0 ? name_of(whole) : "the game's");
        else if (r == RESTBL_TOO_LARGE)
            hos_log("mods: pack members: %s with its members from the mods would be too large: they are not put in", rel);
        for (int i = 0; p && copy && i < p->ncopies; i++) free(copy[i]);
        free(copy), free(copy_n);
        if (r != RESTBL_MERGED)   /* (nothing made: what needed no change, or a lower whole copy, stands; the rest did not go in) */
            for (int i = 0; i < n + np; i++)
                if (!(note[i] == 'w' || (r == RESTBL_NOTHING && (note[i] == 's' || i >= n)))) note[i] = 'n';
        char kept[MODCACHE_NOTE];
        snprintf(kept, sizeof kept, "%s", note);
        note_write(kept, sizeof kept, n + np, wl);
        const int ok = r == RESTBL_MERGED && modcache_put(k, leaf, out, out_n, kept, path, sizeof path);
        if (r == RESTBL_NOTHING) {   /* (kept too: the next start with the same files reads nothing) */
            char ignored[MAX_PATH];
            modcache_put(k, none, (const uint8_t *)"", 0, kept, ignored, sizeof ignored);
        }
        if (r == RESTBL_MERGED && !ok) hos_log("mods: pack members: cannot write %s's made copy: its members are not put in", rel);
        if (r == RESTBL_MERGED && !ok)
            for (int i = 0; i < n + np; i++) note[i] = note[i] == 'w' ? 'w' : 'n';
        for (int i = 0; i < n + np; i++) free(bytes ? bytes[i] : NULL);
        free(bytes), free(puts), free(group), free(at), free(base), free(orig), free(out);
        if (!ok) path[0] = 0;
        pc->made += ok;
    } else if (cached == 1) {
        pc->cached++;
    }
    if (path[0]) {
        RomfsPath *served = p ? p : romfs_path(key, rel);
        if (served) romfs_made(served, path);
        pc->files++;
    }
    for (int i = 0; i < n; i++) {   /* (what each member file came to: the record's note on a start that made nothing) */
        Member *m = pick[i].m;
        RomfsMergeCount *c = count_of(m->layer);
        if (note[i] == 'r' && path[0]) {
            m->used = 1;
            int again = 0;   /* (its layer's pack counted once) */
            for (int j = 0; j < i && !again; j++) again = note[j] == 'r' && pick[j].m->layer == m->layer;
            if (c && !again) c->packs++;
        } else if (note[i] == 's') {
            m->used = 1;   /* (as the archive has it already) */
        } else if (note[i] == 'w') {
            if (!m->lost && pc->clashes++ < CLASH_LINES)
                hos_log("mods: %s in %s: %s changes it in its whole copy of the archive, lower in the list: %s's member file is not used",
                        m->member, rel, name_of(wl[i]), name_of(m->layer));
            m->lost = 1;
            count_note(m->layer, "Its member %s of %s is taken by %s's whole copy of the archive", m->member, rel, name_of(wl[i]));
        } else if (!pick[i].carried) {
            m->nowhere = 1;
            count_note(m->layer, "Its member %s cannot go into %s (its name, or the archive's)%s", m->member, rel, "");
        }
    }
    for (int i = 0; i < np; i++) {
        const char r = note[n + i];
        patch_result(pats[i].pt, r == 'n' ? 'f' : r, rel, name_of(wl[n + i]));
    }
}

/* the loose file key/rel (a file of the layers or the game's) with the patches pats[0..n) (in the layers' order) applied:
   made or found made, served */
#define PATCH_RECORD "longshot patched file 1"
static void put_loose(const char *key, const char *rel, Patch **pats, int n, int (*game_file)(const char *, char *, size_t),
                      PutCount *pc) {
    RomfsPath *p = romfs_find(key);
    const RomfsCopy *top = p ? romfs_top(p) : NULL;
    char base_host[MAX_PATH], path[MAX_PATH], note[MODCACHE_NOTE];
    int whole = -1;
    if (n >= MODCACHE_NOTE) {
        hos_log("mods: %s: %d patches of the mods change it, more than %d: none of them applies", rel, n, MODCACHE_NOTE - 1);
        return;
    }
    if (p && p->made) {
        snprintf(base_host, sizeof base_host, "%s", p->made);
        for (int i = 0; i < p->ncopies; i++) whole = p->copies[i].layer > whole ? p->copies[i].layer : whole;
    } else if (top && !p->is_dir) {
        snprintf(base_host, sizeof base_host, "%s", top->host);
        whole = top->layer;
    } else if (!game_file(rel, base_host, sizeof base_host)) {
        for (int i = 0; i < n; i++) pats[i]->nowhere = 1;
        return;
    }
    for (char *q = base_host; *q; q++) if (*q == '\\') *q = '/';
    uint64_t h = 0, sz = 0, k = modcache_mix(MODCACHE_HASH0, PATCH_RECORD, sizeof PATCH_RECORD);
    k = modcache_mix(k, key, strlen(key) + 1);
    if (!modcache_hash_path(base_host, &h, &sz)) {
        hos_log("mods: %s cannot be read: its patches do not apply", rel);
        for (int i = 0; i < n; i++) patch_result(pats[i], 'f', rel, "");
        return;
    }
    k = modcache_mix64(modcache_mix64(k, h), (uint64_t)(int64_t)whole);
    for (int i = 0; i < n; i++) {
        patch_hash(pats[i]);
        k = modcache_mix64(modcache_mix64(k, pats[i]->hashed > 0 ? pats[i]->hash : 0), (uint64_t)pats[i]->layer);
    }
    const char *leaf = strrchr(rel, '/') ? strrchr(rel, '/') + 1 : rel;
    char none[MAX_PATH];
    snprintf(none, sizeof none, "%s.none", leaf);   /* (a record that nothing needed making) */
    note[0] = 0;
    int cached = modcache_made(k, leaf, path, sizeof path, note, sizeof note) && (int)strlen(note) == n;
    if (!cached && modcache_made(k, none, path, sizeof path, note, sizeof note) && (int)strlen(note) == n) cached = 2, path[0] = 0;
    if (!cached) {
        memset(note, 'f', (size_t)n);
        note[n] = 0;
        Patch **group = (Patch **)calloc((size_t)n + 1, sizeof *group);
        int ng = 0, ok = 0;
        for (int i = 0; group && i < n; i++) {   /* (a mod lower in the list serves the whole file: its patches above it give way) */
            if (pats[i]->layer < whole) note[i] = 'w';
            else group[ng++] = pats[i];
        }
        size_t bn = 0, out_n = 0;
        uint8_t *base = !ng ? NULL : tail_ci(rel, ".zs") ? hos_zs_read(base_host, &bn, PART_MAX) : read_whole(base_host, &bn, PART_MAX);
        uint8_t *out = NULL;
        char res[MODCACHE_NOTE];
        if (ng && !base && pc->failures++ < FAIL_LINES) hos_log("mods: %s cannot be read: its patches do not apply", rel);
        if (base && (out = patched(base, bn, group, ng, rel, pc, res, &out_n)) != NULL) {
            for (int i = 0, g = 0; i < n; i++)
                if (note[i] != 'w') note[i] = res[g++];
            ok = modcache_put(k, leaf, out, out_n, note, path, sizeof path);
            if (!ok) hos_log("mods: cannot write the patched %s: its patches do not apply", rel);
        } else if (base) {
            for (int i = 0, g = 0; i < n; i++)
                if (note[i] != 'w') note[i] = res[g++];
        }
        if (!ok)
            for (int i = 0; i < n; i++) note[i] = note[i] == 'w' ? 'w' : 'f';
        if (!out && (!ng || base)) {   /* (nothing to make from the same files: kept, so the next start reads nothing) */
            char ignored[MAX_PATH];
            modcache_put(k, none, (const uint8_t *)"", 0, note, ignored, sizeof ignored);
        }
        free(base), free(out), free(group);
        if (!ok) path[0] = 0;
        pc->made += ok;
    } else if (cached == 1) {
        pc->cached++;
    }
    if (path[0]) {
        RomfsPath *served = p ? p : romfs_path(key, rel);
        if (served) romfs_made(served, path);
        pc->files++;
    }
    for (int i = 0; i < n; i++) patch_result(pats[i], note[i], rel, whole >= 0 ? name_of(whole) : "a mod");
}

/* ---- conflicts among the patches of one target: found from their ops alone, said once the patches are applied (which
   one's value is used in the end: an op of the lower mod may not apply, a lower mod's whole file may take the file) */
typedef struct { Patch **group; int ngroup; char *path; int loser, winner; } Conflict;
static Conflict *conflicts;
static int nconflicts, cap_conflicts;
typedef struct { Patch **pats; int n; } ConflictCtx;
static void conflict_found(const char *path, int loser, int winner, void *ctx) {
    ConflictCtx *c = (ConflictCtx *)ctx;
    if (nconflicts == cap_conflicts) {
        const int cap = cap_conflicts ? cap_conflicts * 2 : 16;
        Conflict *grown = (Conflict *)realloc(conflicts, sizeof *grown * (size_t)cap);
        if (!grown) return;
        conflicts = grown, cap_conflicts = cap;
    }
    char *copy = copy_str(path);
    if (copy) conflicts[nconflicts++] = (Conflict){c->pats, c->n, copy, loser, winner};
}

/* the conflict said: the value used is of the last patch whose op on its path applied; none of them, the mod whose whole
   file took their place, if one did */
static void conflict_said(const Conflict *cf, int *lines) {
    Patch *lo = cf->group[cf->loser], *win = cf->group[cf->winner];
    const char *used = NULL;
    for (int i = cf->ngroup - 1; i >= 0 && !used; i--) {
        const Patch *pt = cf->group[i];
        const int op = mod_patch_touches(&pt->patch, cf->path);
        if (op >= 0 && (pt->result == 'a' || pt->result == 'p') && !(pt->op_failed && pt->op_failed[op])) used = name_of(pt->layer);
    }
    char who[96], said[200];
    mod_patch_short(win->patch.target, who, sizeof who);
    if (used) snprintf(said, sizeof said, "Both %s and %s set %s's %s: %s's is used", name_of(lo->layer), name_of(win->layer), who, cf->path, used);
    else if (win->result == 'w' || lo->result == 'w')
        snprintf(said, sizeof said, "Both %s and %s set %s's %s: %s's whole file is used", name_of(lo->layer), name_of(win->layer), who,
                 cf->path, win->taken_by ? win->taken_by : lo->taken_by ? lo->taken_by : "a mod's");
    else snprintf(said, sizeof said, "Both %s and %s set %s's %s: neither applies", name_of(lo->layer), name_of(win->layer), who, cf->path);
    if ((*lines)++ < CLASH_LINES) hos_log("mods: %s (%s, %s)", said, lo->file, win->file);
    for (int k = 0; k < 2; k++) {   /* (the one whose value is not used counts it lost) */
        Patch *pt = k ? win : lo;
        RomfsMergeCount *c = count_of(pt->layer);
        if (!used || strcmp(used, name_of(pt->layer))) {
            if (!pt->lost && c) c->patch_lost++;
            pt->lost = 1;
        }
        if (c && !c->conflict[0]) snprintf(c->conflict, sizeof c->conflict, "%s", said);
    }
}

static int patch_cmp(const void *a, const void *b) {   /* (by target, then the layers' order, then the file's path) */
    const Patch *x = *(Patch *const *)a, *y = *(Patch *const *)b;
    int c = x->loose != y->loose ? x->loose - y->loose : strcmp(x->loose ? x->target_key : x->patch.target, y->loose ? y->target_key : y->patch.target);
    if (!c) c = (x->layer > y->layer) - (x->layer < y->layer);
    if (!c) c = strcmp(x->file, y->file);
    return c;
}

/* every patch file read; a loose target told from a member's (a file the layers serve or the game has) */
static void read_patches(int (*game_file)(const char *, char *, size_t), int *bad_lines) {
    for (int i = 0; i < npatches; i++) {
        Patch *pt = &patches[i];
        size_t len = 0;
        char why[256] = "";
        char *text = (char *)read_whole(pt->host, &len, MOD_PATCH_MAX);
        if (!text) snprintf(why, sizeof why, "it cannot be read, or is over %d bytes", MOD_PATCH_MAX);
        else pt->ok = mod_patch_parse(text, len, &pt->patch, why, sizeof why);
        free(text);
        if (!pt->ok) {
            if ((*bad_lines)++ < CLASH_LINES) hos_log("mods: %s (%s) is not a patch file: %s", pt->file, name_of(pt->layer), why);
            RomfsMergeCount *k = count_of(pt->layer);
            if (k) {
                k->patch_bad++;
                if (!k->patch_note[0]) snprintf(k->patch_note, sizeof k->patch_note, "%s: %s", pt->file, why);
            }
            continue;
        }
        char key[MAX_PATH], game[MAX_PATH];
        romfs_key(pt->patch.target, key, sizeof key);
        pt->target_key = copy_str(key);
        const RomfsPath *p = romfs_find(key);
        pt->loose = (p && !p->is_dir && (romfs_top(p) || p->made)) || game_file(pt->patch.target, game, sizeof game);
    }
}

/* the file an actor's pack is served from (a pack made before this one, a layer's, the game's): 1 with its path */
static int (*pack_game_file)(const char *, char *, size_t);   /* (content_pack_one's, while it runs) */
static int actor_pack_host(const char *actor, char *out, size_t cap) {
    char rel[MAX_PATH], key[MAX_PATH];
    if ((size_t)snprintf(rel, sizeof rel, "Pack/Actor/%s.pack.zs", actor) >= sizeof rel) return 0;
    romfs_key(rel, key, sizeof key);
    const RomfsPath *p = romfs_find(key);
    const RomfsCopy *top = p ? romfs_top(p) : NULL;
    if (p && p->made) snprintf(out, cap, "%s", p->made);
    else if (top && !p->is_dir) snprintf(out, cap, "%s", top->host);
    else if (!pack_game_file || !pack_game_file(rel, out, cap)) return 0;
    for (char *q = out; *q; q++) if (*q == '\\') *q = '/';
    return 1;
}

/* a content pack's component patch, by its path in the stage's folder (mod_content_pack's read); "pack:<actor>" that
   actor's pack, decompressed (a component copied from it); "schema:ainb" the game's tree schema the content stage made in
   modcache/ (host/mod_ainb_add.h: what a tree's new nodes are checked by) */
static char *pack_part(const char *rel, size_t *n, void *ctx) {
    char path[MAX_PATH];
    if (!strncmp(rel, "pack:", 5)) {
        if (!actor_pack_host(rel + 5, path, sizeof path)) return NULL;
        return (char *)hos_zs_read(path, n, PART_MAX);
    }
    if (!strcmp(rel, "schema:ainb"))
        return modcache_path(MOD_AINB_SCHEMA_FILE, path, sizeof path, 0) ? (char *)read_whole(path, n, (size_t)64 << 20) : NULL;
    if (strstr(rel, "..") || (size_t)snprintf(path, sizeof path, "%s/%s", (const char *)ctx, rel) >= sizeof path) return NULL;
    return (char *)read_whole(path, n, MOD_PATCH_MAX);
}

/* the file a path is served from (a file made before, a layer's, the game's): 1 with its path */
static int served_host(const char *rel, char *out, size_t cap) {
    char key[MAX_PATH];
    romfs_key(rel, key, sizeof key);
    const RomfsPath *p = romfs_find(key);
    const RomfsCopy *top = p ? romfs_top(p) : NULL;
    if (p && p->made) snprintf(out, cap, "%s", p->made);
    else if (top && !p->is_dir) snprintf(out, cap, "%s", top->host);
    else if (!pack_game_file || !pack_game_file(rel, out, cap)) return 0;
    for (char *q = out; *q; q++) if (*q == '\\') *q = '/';
    return 1;
}

/* ---- (longshot) a skin's files (host/mod_assets.h): the copied model with the skin's textures, made in modcache/files */
#define SKIN_RECORD "longshot content skin 1"
static RomfsAssets assets;
void romfs_merge_assets(const RomfsAssets *makers) { assets = makers ? *makers : (RomfsAssets){0}; }
typedef struct { const char *dir; uint64_t key; int failed; char made[MOD_CONTENT_SKINS + 1][MAX_PATH], rel[MOD_CONTENT_SKINS + 1][MAX_PATH]; int n; } SkinCtx;
/* "Tex/<name>.bntx": the game's texture as served, decompressed; else the stage's own file (the skin's image) */
static uint8_t *skin_read(const char *rel, size_t *n, void *ctx) {
    char path[MAX_PATH];
    if (!strncmp(rel, "Tex/", 4)) {
        char zs[MAX_PATH];
        snprintf(zs, sizeof zs, "%s.zs", rel);
        return served_host(zs, path, sizeof path) ? hos_zs_read(path, n, PART_MAX) : NULL;
    }
    if (strstr(rel, "..") || (size_t)snprintf(path, sizeof path, "%s/%s", ((SkinCtx *)ctx)->dir, rel) >= sizeof path) return NULL;
    return read_whole(path, n, PART_MAX);
}
static int skin_put(const char *rel, const uint8_t *data, size_t n, void *ctx) {
    SkinCtx *k = (SkinCtx *)ctx;
    char leaf[MAX_PATH];
    if (k->n > MOD_CONTENT_SKINS) return 0;
    snprintf(leaf, sizeof leaf, "%s.zs", strrchr(rel, '/') + 1);
    snprintf(k->rel[k->n], MAX_PATH, "%s.zs", rel);
    return modcache_put(k->key, leaf, data, n, NULL, k->made[k->n++], MAX_PATH);
}
/* a new actor's skin, once its pack is served: the copied actor's model (its ModelInfo's names, in base, the decompressed
   pack it copies) made again with the skin's textures and served under the skin's project. 1 served (or nothing to do), 0
   failed (said: the actor then shows the copied model's textures, its ModelInfo naming a model that is not there) */
static int content_skin(NewPack *np, const char *spec, size_t sn, const char *name, const char *from, const char *base_host,
                        PutCount *pc) {
    char project[MOD_CONTENT_NAME], why[300], model_rel[MAX_PATH], model_host[MAX_PATH];
    ModContentSkin *sk = (ModContentSkin *)malloc(sizeof *sk * MOD_CONTENT_SKINS);
    const int count = sk ? mod_content_pack_skin(spec, sn, project, sizeof project, sk, MOD_CONTENT_SKINS) : -1;
    if (count <= 0 || !assets.skin) {
        if (count < 0) hos_log("mods: %s: content: %s's skin is not a pack spec's", name_of(np->layer), name);
        else if (count) hos_log("mods: %s: content: %s's skin is not made: this build makes no skins", name_of(np->layer), name);
        free(sk);
        return count == 0;
    }
    size_t bn = 0;
    uint8_t *base = hos_zs_read(base_host, &bn, PART_MAX);
    Byml mi;
    char file[300], proj[160] = "", fmdb[160] = "";
    if (base && mod_content_component(base, bn, from, "ModelInfo", &mi, file, sizeof file, why, sizeof why)) {
        const BymlNode *r = mi.root;
        const int a = r && r->type == BYML_DICT ? byml_dict_find(r, "ModelProjectName") : -1, b = r && r->type == BYML_DICT ? byml_dict_find(r, "FmdbName") : -1;
        if (a >= 0 && r->items[a]->type == BYML_STRING) snprintf(proj, sizeof proj, "%s", r->items[a]->str);
        if (b >= 0 && r->items[b]->type == BYML_STRING) snprintf(fmdb, sizeof fmdb, "%s", r->items[b]->str);
        byml_free(&mi);
    } else if (base) {
        snprintf(why, sizeof why, "%s", "its ModelInfo cannot be read");
    }
    free(base);
    int ok = proj[0] && fmdb[0];
    if (!ok) hos_log("mods: %s: content: %s's skin: %s has no model to skin (%s)", name_of(np->layer), name, from, why[0] ? why : "no ModelProjectName and FmdbName");
    snprintf(model_rel, sizeof model_rel, "Model/%s.%s.bfres.zs", proj, fmdb);
    if (ok && !(ok = served_host(model_rel, model_host, sizeof model_host)))
        hos_log("mods: %s: content: %s's skin: the model %s is not a file of the game's", name_of(np->layer), name, model_rel);
    /* the key: the record, the spec, the model's bytes, each image's and each game texture's */
    SkinCtx k = {np->dir, 0, 0, {{0}}, {{0}}, 0};
    uint64_t h = 0, sz = 0;
    k.key = modcache_mix(MODCACHE_HASH0, SKIN_RECORD, sizeof SKIN_RECORD);
    k.key = modcache_mix(modcache_mix(k.key, spec, sn), fmdb, strlen(fmdb) + 1);
    if (ok) k.key = modcache_hash_path(model_host, &h, &sz) ? modcache_mix64(k.key, h) : modcache_mix64(k.key, 0);
    for (int i = 0; ok && i < count; i++) {
        char path[MAX_PATH], tex[MAX_PATH];
        snprintf(path, sizeof path, "%s/%s", np->dir, sk[i].file);
        k.key = modcache_hash_path(path, &h, &sz) ? modcache_mix64(k.key, h) : modcache_mix64(k.key, 0);
        snprintf(tex, sizeof tex, "Tex/%s.bntx.zs", sk[i].texture);
        k.key = served_host(tex, path, sizeof path) && modcache_hash_path(path, &h, &sz) ? modcache_mix64(k.key, h) : modcache_mix64(k.key, 1);
    }
    /* made before: every file there; else made now */
    int made = ok;
    for (int i = 0; made && i <= count; i++) {
        char leaf[MAX_PATH];
        if (i < count) snprintf(leaf, sizeof leaf, "%s_%d.bntx.zs", project, i), snprintf(k.rel[i], MAX_PATH, "Tex/%s", leaf);
        else snprintf(leaf, sizeof leaf, "%s.%s.bfres.zs", project, fmdb), snprintf(k.rel[i], MAX_PATH, "Model/%s", leaf);
        made = modcache_made(k.key, leaf, k.made[i], MAX_PATH, NULL, 0);
    }
    if (made) {
        k.n = count + 1;
        pc->cached++;
    } else if (ok) {
        size_t mn = 0;
        uint8_t *model = hos_zs_read(model_host, &mn, PART_MAX);
        const int64_t t0 = hos_now_ns();
        ok = model && assets.skin(model, mn, project, fmdb, sk, count, skin_read, &k, skin_put, &k, why, sizeof why);
        if (!model) snprintf(why, sizeof why, "%s cannot be decompressed", model_rel);
        if (!ok) hos_log("mods: %s: content: %s's skin is not made: %s", name_of(np->layer), name, why);
        else hos_log("mods: %s: content: %s's skin made: %d textures and the model %s.%s, %.0f ms", name_of(np->layer), name, count,
                     project, fmdb, (hos_now_ns() - t0) / 1e6);
        pc->made += ok;
        free(model);
    }
    for (int i = 0; ok && i < k.n; i++) {
        char key[MAX_PATH];
        romfs_key(k.rel[i], key, sizeof key);
        RomfsPath *served = romfs_path(key, k.rel[i]);
        if (served) romfs_made(served, k.made[i]);
        pc->files++;
    }
    free(sk);
    return ok;
}

/* a pack spec's model of the mod's ("model <project> <fmdb>"): 1 with its path, Model/<project>.<fmdb>.bfres.zs */
static int model_of(const char *spec, size_t sn, char *rel, size_t cap) {
    for (const char *l = spec; l && l < spec + sn; l = memchr(l, '\n', (size_t)(spec + sn - l)), l = l ? l + 1 : NULL) {
        if (strncmp(l, "model ", 6)) continue;
        const char *e = memchr(l, '\n', (size_t)(spec + sn - l)), *sp = memchr(l + 6, ' ', (size_t)((e ? e : spec + sn) - l - 6));
        if (!sp) return 0;
        return snprintf(rel, cap, "Model/%.*s.%.*s.bfres.zs", (int)(sp - l - 6), l + 6, (int)((e ? e : spec + sn) - sp - 1), sp + 1) < (int)cap;
    }
    return 0;
}
static int texture_served(const char *name, void *ctx) {
    (void)ctx;
    char rel[MAX_PATH], host[MAX_PATH];
    snprintf(rel, sizeof rel, "Tex/%s.bntx.zs", name);
    return served_host(rel, host, sizeof host);
}
/* a new actor's model of the mod's, checked against the new pack (host/mod_assets.h mod_assets_model_check): 1 when it
   can be used (note: "model <what is missing>" for the log, or empty), 0 with why. No check (the makers not set): 1 */
static int content_model_check(const char *rel, const char *host, const uint8_t *pack, size_t pack_n, char *note, size_t note_cap,
                               char *why, size_t why_cap) {
    if (!assets.model_check) return 1;
    if (!host[0]) return snprintf(why, why_cap, "its model %s is not a file of the mod's", rel), 0;
    size_t n = 0;
    uint8_t *b = hos_zs_read(host, &n, PART_MAX);
    char missing[400] = "", cwhy[300] = "", fmdb[MAX_PATH];
    const char *dot = strrchr(rel, '/') ? strchr(strrchr(rel, '/'), '.') : NULL;
    snprintf(fmdb, sizeof fmdb, "%s", dot ? dot + 1 : "");
    if (strlen(fmdb) > 9) fmdb[strlen(fmdb) - 9] = 0;   /* (".bfres.zs" left out) */
    const int ok = b && assets.model_check(b, n, fmdb, texture_served, NULL, pack, pack_n, missing, sizeof missing, cwhy, sizeof cwhy);
    free(b);
    if (!ok) return snprintf(why, why_cap, "its model %s: %s", rel, b ? cwhy : "cannot be decompressed"), 0;
    if (missing[0]) snprintf(note, note_cap, "model its model lacks bones its components name (they find none): %s", missing);
    return 1;
}

/* a new actor's animation files of the mod's ("anim <path>" lines), checked against the model its new pack names (pack:
   decompressed): what they hold and the bones they move that the model lacks, said (note, for the log and the record).
   Never refused: the game binds an animation's bones by name, and leaves out those it does not find */
static void content_anim_check(const char *spec, size_t sn, const char *actor, const uint8_t *pack, size_t pack_n, char *note,
                               size_t note_cap) {
    if (!assets.anim_check) return;
    uint8_t *model = NULL;
    size_t mn = 0;
    Byml mi;
    char file[300], why[300], rel[MAX_PATH], host[MAX_PATH];
    if (mod_content_component(pack, pack_n, actor, "ModelInfo", &mi, file, sizeof file, why, sizeof why)) {
        const BymlNode *r = mi.root;
        const int a = r && r->type == BYML_DICT ? byml_dict_find(r, "ModelProjectName") : -1, b = r && r->type == BYML_DICT ? byml_dict_find(r, "FmdbName") : -1;
        if (a >= 0 && b >= 0 && r->items[a]->type == BYML_STRING && r->items[b]->type == BYML_STRING &&
            snprintf(rel, sizeof rel, "Model/%s.%s.bfres.zs", r->items[a]->str, r->items[b]->str) < (int)sizeof rel && served_host(rel, host, sizeof host))
            model = hos_zs_read(host, &mn, PART_MAX);
        byml_free(&mi);
    }
    for (const char *l = spec; l && l < spec + sn; l = memchr(l, '\n', (size_t)(spec + sn - l)), l = l ? l + 1 : NULL) {
        if (strncmp(l, "anim ", 5)) continue;
        const char *e = memchr(l, '\n', (size_t)(spec + sn - l));
        snprintf(rel, sizeof rel, "%.*s", (int)((e ? e : spec + sn) - l - 5), l + 5);
        size_t n = 0;
        uint8_t *b = served_host(rel, host, sizeof host) ? hos_zs_read(host, &n, PART_MAX) : NULL;
        int anims = 0;
        char names[300], missing[300], said[700];
        if (!b) snprintf(said, sizeof said, "%s is not there", rel);
        else if (!assets.anim_check(b, n, model, mn, &anims, names, sizeof names, missing, sizeof missing, why, sizeof why))
            snprintf(said, sizeof said, "%s is no animation file the game reads: %s", rel, why);
        else
            snprintf(said, sizeof said, "%s: %d animations (%s)%s%s%s", rel, anims, names, missing[0] ? "; it moves bones the model lacks: " : "",
                     missing, model ? "" : "; the model's bones not known");
        const size_t used = strlen(note);
        snprintf(note + used, note_cap - used, "%s%s", used ? "; " : "model ", said);
        free(b);
    }
    free(model);
}

#define CONTENT_PACK_RECORD "longshot content pack 1"
/* one new pack made (or found made) and served: 1, 0 when its copied actor's pack is not served yet (another new pack's,
   made later) or it failed (said) */
static int content_pack_one(NewPack *np, int (*game_file)(const char *, char *, size_t), PutCount *pc, int last_round) {
    size_t sn = 0;
    char *spec = (char *)read_whole(np->spec, &sn, 1 << 20), name[MOD_CONTENT_NAME], from[MOD_CONTENT_NAME];
    if (!spec || !mod_content_pack_names(spec, sn, name, sizeof name, from, sizeof from)) {
        hos_log("mods: %s: content: %s is not a pack spec", name_of(np->layer), np->spec);
        free(spec);
        return np->done = 1, 0;
    }
    char rel[MAX_PATH], key[MAX_PATH], from_rel[MAX_PATH], from_key[MAX_PATH], base_host[MAX_PATH], path[MAX_PATH], why[300];
    snprintf(rel, sizeof rel, "Pack/Actor/%s.pack.zs", name);
    snprintf(from_rel, sizeof from_rel, "Pack/Actor/%s.pack.zs", from);
    romfs_key(rel, key, sizeof key), romfs_key(from_rel, from_key, sizeof from_key);
    const RomfsPath *p = romfs_find(from_key);
    const RomfsCopy *top = p ? romfs_top(p) : NULL;
    if (p && p->made) snprintf(base_host, sizeof base_host, "%s", p->made);
    else if (top && !p->is_dir) snprintf(base_host, sizeof base_host, "%s", top->host);
    else if (!game_file(from_rel, base_host, sizeof base_host)) {
        if (last_round || !strstr(from, "_M")) {
            hos_log("mods: %s: content: %s copies %s, which has no pack (Pack/Actor/%s.pack.zs): it is not added",
                    name_of(np->layer), name, from, from);
            np->done = 1;
        }
        free(spec);
        return 0;
    }
    for (char *q = base_host; *q; q++) if (*q == '\\') *q = '/';
    uint64_t h = 0, sz = 0, k = modcache_mix(MODCACHE_HASH0, CONTENT_PACK_RECORD, sizeof CONTENT_PACK_RECORD);
    k = modcache_mix64(k, MOD_CONTENT_VERSION);
    k = modcache_mix(modcache_mix(k, key, strlen(key) + 1), spec, sn);
    if (!modcache_hash_path(base_host, &h, &sz)) {
        hos_log("mods: %s: content: %s cannot be read: %s is not added", name_of(np->layer), from_rel, name);
        free(spec);
        return np->done = 1, 0;
    }
    k = modcache_mix64(k, h);
    pack_game_file = game_file;
    for (const char *line = spec; line && *line;) {   /* (each component's patch and each tree's changes, by their bytes) */
        const char *end = strchr(line, '\n');
        const size_t ll = (size_t)((end ? end : line + strlen(line)) - line);
        const int comp = ll > 10 && !strncmp(line, "component ", 10), tree = ll > 5 && !strncmp(line, "tree ", 5);
        if (comp || tree) {
            const char *a = memchr(line + (comp ? 10 : 5), ' ', ll - (comp ? 10 : 5));
            const char *b = a ? memchr(a + 1, ' ', (size_t)(line + ll - a - 1)) : NULL;
            char part[MAX_PATH];
            if (a) {
                const char *stop = comp || !b ? line + ll : b;
                snprintf(part, sizeof part, "%.*s", (int)(stop - a - 1), a + 1);
                size_t pn = 0;
                char *bytes = pack_part(part, &pn, np->dir);
                k = bytes ? modcache_mix(k, bytes, pn) : modcache_mix64(k, 0);
                if (tree && bytes && strstr(bytes, "\"add\"")) {   /* (a tree that adds nodes: by the schema it is checked by) */
                    size_t sn = 0;
                    char *schema = pack_part("schema:ainb", &sn, np->dir);
                    k = schema ? modcache_mix(k, schema, sn) : modcache_mix64(k, 1);
                    free(schema);
                }
                free(bytes);
            }
        }
        line = end ? end + 1 : NULL;
    }
    char donors[16][MOD_CONTENT_NAME];   /* (each pack a component is copied from, by its bytes' hash) */
    const int nd = mod_content_pack_donors(spec, sn, donors, 16);
    for (int d = 0; d < nd; d++) {
        char host[MAX_PATH];
        uint64_t dh = 0, dsz = 0;
        k = actor_pack_host(donors[d], host, sizeof host) && modcache_hash_path(host, &dh, &dsz) ? modcache_mix64(k, dh)
                                                                                                 : modcache_mix64(k, 0);
    }
    char model_rel[MAX_PATH] = "", model_host[MAX_PATH] = "", note[MODCACHE_NOTE] = "";
    if (model_of(spec, sn, model_rel, sizeof model_rel)) {   /* (a model of the mod's: its bytes are the pack's too, for its check) */
        uint64_t mh = 0, ms = 0;
        k = served_host(model_rel, model_host, sizeof model_host) && modcache_hash_path(model_host, &mh, &ms) ? modcache_mix64(k, mh)
                                                                                                        : modcache_mix64(k, 0);
    }
    for (const char *l = spec; l && l < spec + sn; l = memchr(l, '\n', (size_t)(spec + sn - l)), l = l ? l + 1 : NULL) {
        char arel[MAX_PATH], ahost[MAX_PATH];   /* (each animation file's bytes, for its check) */
        uint64_t ah = 0, as = 0;
        const char *e = memchr(l, '\n', (size_t)(spec + sn - l));
        if (strncmp(l, "anim ", 5)) continue;
        snprintf(arel, sizeof arel, "%.*s", (int)((e ? e : spec + sn) - l - 5), l + 5);
        k = served_host(arel, ahost, sizeof ahost) && modcache_hash_path(ahost, &ah, &as) ? modcache_mix64(k, ah) : modcache_mix64(k, 0);
    }
    const char *leaf = strrchr(rel, '/') + 1;
    int ok = modcache_made(k, leaf, path, sizeof path, note, sizeof note);
    if (ok) {
        pc->cached++;
        if (!strncmp(note, "model ", 6)) hos_log("mods: %s: content: %s: %s", name_of(np->layer), name, note + 6);
    } else {
        size_t bn = 0, out_n = 0;
        uint8_t *base = hos_zs_read(base_host, &bn, PART_MAX), *out = NULL;
        if (!base) snprintf(why, sizeof why, "%s cannot be decompressed", from_rel);
        else ok = mod_content_pack(base, bn, spec, sn, pack_part, np->dir, &out, &out_n, why, sizeof why);
        if (ok && model_rel[0]) ok = content_model_check(model_rel, model_host, out, out_n, note, sizeof note, why, sizeof why);
        if (ok) content_anim_check(spec, sn, name, out, out_n, note, sizeof note);
        if (!strncmp(note, "model ", 6)) hos_log("mods: %s: content: %s: %s", name_of(np->layer), name, note + 6);
        if (ok && !(ok = modcache_put(k, leaf, out, out_n, note[0] ? note : NULL, path, sizeof path))) snprintf(why, sizeof why, "it cannot be written");
        if (!ok) hos_log("mods: %s: content: %s (a copy of %s) is not added: %s", name_of(np->layer), name, from, why);
        pc->made += ok;
        free(base), free(out);
    }
    np->done = 1;
    if (!ok) return free(spec), 0;
    RomfsPath *served = romfs_path(key, rel);
    if (served) romfs_made(served, path);
    pc->files++;
    content_skin(np, spec, sn, name, from, base_host, pc);   /* (its skin, when it has one: after the pack, with its model) */
    free(spec);
    return 1;
}

void romfs_merge_reset(void) {
    for (int i = 0; i < nparts; i++)
        free(parts[i].archive_key), free(parts[i].archive_rel), free(parts[i].member), free(parts[i].host);
    for (int i = 0; i < npatches; i++) {
        Patch *pt = &patches[i];
        if (pt->ok) mod_patch_free(&pt->patch);
        free(pt->file), free(pt->host), free(pt->target_key), free(pt->op_failed);
    }
    for (int i = 0; i < nnew_packs; i++) free(new_packs[i].spec), free(new_packs[i].dir);
    for (int i = 0; i < nconflicts; i++) free(conflicts[i].path);
    free(parts), free(patches), free(new_packs), free(layer_counts), free(conflicts);
    parts = NULL, patches = NULL, new_packs = NULL, layer_counts = NULL, conflicts = NULL;
    nparts = cap_parts = npatches = cap_patches = nnew_packs = nlayer_counts = nconflicts = cap_conflicts = 0;
}

void romfs_merge(const char *romfs_dir, const char *const *names, int nlayers, int (*game_file)(const char *rel, char *out, size_t cap)) {
    layer_names = names, nlayer_names = nlayers;
    if (!nparts && !npatches && !nnew_packs) return;
    const int64_t t0 = hos_now_ns();
    int bad_lines = 0;
    read_patches(game_file, &bad_lines);
    char root[MAX_PATH];
    snprintf(root, sizeof root, "%s/", romfs_dir ? romfs_dir : ".");
    for (char *q = root; *q; q++) if (*q == '\\') *q = '/';
    /* the member paths (of member files and of patches whose target is a member), each once, and the game's packs that
       carry them */
    const char **wanted = (const char **)malloc(sizeof *wanted * (size_t)(nparts + npatches + 1));
    int nwanted = 0;
    for (int i = 0; wanted && i < nparts; i++) wanted[nwanted++] = parts[i].member;
    for (int i = 0; wanted && i < npatches; i++)
        if (patches[i].ok && !patches[i].loose) wanted[nwanted++] = patches[i].patch.target;
    if (wanted && nwanted) qsort(wanted, (size_t)nwanted, sizeof *wanted, str_cmp);
    int u = 0;
    for (int i = 0; i < nwanted; i++)
        if (!u || strcmp(wanted[u - 1], wanted[i])) wanted[u++] = wanted[i];
    nwanted = u;
    GamePacks packs = {0};
    char pack_dir[MAX_PATH];
    snprintf(pack_dir, sizeof pack_dir, "%sPack", root);
    if (romfs_dir && nwanted) walk_packs(pack_dir, "Pack", 0, &packs);
    if (packs.n) qsort(packs.v, (size_t)packs.n, sizeof *packs.v, pack_cmp);
    int nc = 0;
    Carrier *carry = wanted && nwanted && packs.n ? carriers(root, &packs, wanted, nwanted, &nc) : NULL;
    /* the patches' conflicts, target by target, from their ops alone (so a start that makes nothing says them too) */
    Patch **sorted = (Patch **)malloc(sizeof *sorted * (size_t)(npatches + 1));
    int nsorted = 0;
    for (int i = 0; sorted && i < npatches; i++)
        if (patches[i].ok) sorted[nsorted++] = &patches[i];
    if (nsorted) qsort(sorted, (size_t)nsorted, sizeof *sorted, patch_cmp);
    PutCount pc = {0};
    int conflict_lines = 0, nconflict = 0;
    for (int i = 0, j; sorted && i < nsorted; i = j) {
        for (j = i + 1; j < nsorted && sorted[j]->loose == sorted[i]->loose &&
                        !strcmp(sorted[j]->loose ? sorted[j]->target_key : sorted[j]->patch.target,
                                sorted[i]->loose ? sorted[i]->target_key : sorted[i]->patch.target); j++) {}
        if (j - i < 2) continue;
        ModPatchUse *uses = (ModPatchUse *)malloc(sizeof *uses * (size_t)(j - i));
        if (!uses) continue;
        for (int k = i; k < j; k++) uses[k - i] = (ModPatchUse){&sorted[k]->patch, sorted[k]->layer};
        ConflictCtx cc = {sorted + i, j - i};
        nconflict += mod_patch_conflicts(uses, j - i, conflict_found, &cc);
        free(uses);
    }
    /* the loose files the patches change */
    for (int i = 0, j; sorted && i < nsorted; i = j) {
        for (j = i + 1; j < nsorted && sorted[j]->loose == sorted[i]->loose &&
                        !strcmp(sorted[j]->loose ? sorted[j]->target_key : sorted[j]->patch.target,
                                sorted[i]->loose ? sorted[i]->target_key : sorted[i]->patch.target); j++) {}
        if (sorted[i]->loose) put_loose(sorted[i]->target_key, sorted[i]->patch.target, sorted + i, j - i, game_file, &pc);
    }
    /* every archive a member or a member's patch goes into: a member file's own archive, and each pack of the game's that
       carries the member */
    App *apps = NULL;
    int napps = 0, cap_apps = 0;
    char **keys = (char **)calloc((size_t)packs.n + 1, sizeof *keys);   /* (the game's packs' paths in lower case) */
    for (int i = 0; keys && i < packs.n; i++)
        if ((keys[i] = copy_str(packs.v[i].rel)) != NULL)
            for (char *q = keys[i]; *q; q++) *q = (char)(*q >= 'A' && *q <= 'Z' ? *q + 32 : *q);
    for (int i = 0; i < nparts + npatches; i++) {
        Member *m = i < nparts ? &parts[i] : NULL;
        Patch *pt = i < nparts ? NULL : &patches[i - nparts];
        if (pt && (!pt->ok || pt->loose)) continue;
        const char *name = m ? m->member : pt->patch.target;
        const char **w = wanted ? (const char **)bsearch(&name, wanted, (size_t)nwanted, sizeof *wanted, str_cmp) : NULL;
        const int which = w ? (int)(w - wanted) : -1;
        int more = 1, went = 0;
        for (int c = m ? -1 : 0; c < nc; c++) {
            if (c >= 0 && (carry[c].name != which || !keys || !keys[carry[c].pack] || (m && !strcmp(keys[carry[c].pack], m->archive_key))))
                continue;
            if (napps == cap_apps) {
                const int cap = cap_apps ? cap_apps * 2 : 64;
                App *grown = (App *)realloc(apps, sizeof *grown * (size_t)cap);
                if (!grown) {
                    more = 0;
                    break;
                }
                apps = grown, cap_apps = cap;
            }
            apps[napps++] = c < 0 ? (App){m->archive_key, m->archive_rel, m, NULL, 0}
                                  : (App){keys[carry[c].pack], packs.v[carry[c].pack].rel, m, pt, 1};
            went++;
        }
        if (pt && !went) {
            pt->nowhere = 1;
            count_note(pt->layer, "%s: its target %s is no file of the game's or the mods', and in no pack%s", pt->file, pt->patch.target, "");
        }
        if (!more) break;
    }
    if (napps) qsort(apps, (size_t)napps, sizeof *apps, app_cmp);
    /* each archive: of each member path the last layer's file (the lower ones taken), its patches, then put in */
    App *pick = (App *)malloc(sizeof *pick * (size_t)(napps + 1)), *pats = (App *)malloc(sizeof *pats * (size_t)(napps + 1));
    for (int i = 0, j; pick && pats && i < napps; i = j) {
        for (j = i + 1; j < napps && !strcmp(apps[j].key, apps[i].key); j++) {}
        int n = 0, np = 0;
        for (int a = i, b; a < j; a = b) {
            for (b = a + 1; b < j && apps[b].m && apps[a].m && !strcmp(apps[b].m->member, apps[a].m->member); b++) {}
            if (!apps[a].m) {   /* (a patch: each of them, in their order) */
                pats[np++] = apps[a];
                b = a + 1;
                continue;
            }
            App *win = &apps[b - 1];   /* (the last layer's; of one layer, its own archive's file) */
            for (int l = a; l < b - 1; l++) {
                Member *lost = apps[l].m;
                if (lost->layer == win->m->layer) continue;   /* (one mod's two folders with it: its own archive's) */
                if (!lost->lost && pc.clashes++ < CLASH_LINES)
                    hos_log("mods: %s in %s: put in by both %s and %s: %s's is used (lower in the list)", lost->member, apps[i].rel,
                            name_of(lost->layer), name_of(win->m->layer), name_of(win->m->layer));
                lost->lost = 1;
                count_note(lost->layer, "Its member %s is taken by %s, lower in the list%s", lost->member, name_of(win->m->layer), "");
            }
            pick[n++] = *win;
        }
        put_one(apps[i].key, apps[i].rel, pick, n, pats, np, game_file, &pc);
    }
    if (pc.clashes > CLASH_LINES) hos_log("mods: pack members: and %d more members several mods put in", pc.clashes - CLASH_LINES);
    {   /* (longshot) the content stage's new packs, once every member and patch is in their copied packs. One copying another
           new pack's actor waits for it: a round each, until a round makes none */
        int made_packs = 0;
        for (int round = 0, progress = 1; progress && round <= nnew_packs; round++) {
            progress = 0;
            for (int i = 0; i < nnew_packs; i++)
                if (!new_packs[i].done) {
                    const int r = content_pack_one(&new_packs[i], game_file, &pc, round == nnew_packs);
                    made_packs += r, progress |= new_packs[i].done;
                }
        }
        for (int i = 0; i < nnew_packs; i++)   /* (what waited on a pack never made) */
            if (!new_packs[i].done) content_pack_one(&new_packs[i], game_file, &pc, 1);
        if (nnew_packs) hos_log("mods: content: %d new actors' packs of %d served", made_packs, nnew_packs);
    }
    for (int i = 0; i < nconflicts; i++) {   /* (now that each patch's result is known) */
        conflict_said(&conflicts[i], &conflict_lines);
        free(conflicts[i].path);
    }
    nconflicts = 0;
    if (conflict_lines > CLASH_LINES) hos_log("mods: and %d more keys several mods set", conflict_lines - CLASH_LINES);
    int used = 0, lost = 0, nowhere = 0;
    for (int i = 0; i < nparts; i++) {
        Member *m = &parts[i];
        RomfsMergeCount *c = count_of(m->layer);
        if (!c) continue;
        if (m->used) c->applied++, used++;
        if (m->lost) c->taken++, lost++;
        if (!m->used && !m->lost) {
            c->unused++, nowhere++;
            if (!m->nowhere) count_note(m->layer, "Its member %s of %s goes into no archive%s", m->member, m->archive_rel, "");
        }
    }
    int applied = 0, partly = 0, taken = 0, nowhere_patches = 0;
    for (int i = 0; i < npatches; i++) {
        Patch *pt = &patches[i];
        RomfsMergeCount *c = count_of(pt->layer);
        if (!c || !pt->ok) continue;
        if (pt->applied) c->patched++, applied++;
        if (pt->partly) c->patch_failed++, partly++;
        if (pt->taken) c->patch_taken++, taken++;
        if (pt->nowhere && !pt->applied) {
            c->patch_failed++, nowhere_patches++;
            if (!c->patch_note[0]) snprintf(c->patch_note, sizeof c->patch_note, "%s: its target %s is in no file", pt->file, pt->patch.target);
        }
        if (pt->partly && !c->patch_note[0]) snprintf(c->patch_note, sizeof c->patch_note, "%s: some of its ops do not apply", pt->file);
    }
    if (nparts)
        hos_log("mods: pack members: %d member files went into archives; %d taken by a mod lower in the list, %d went nowhere",
                used, lost, nowhere);
    if (npatches)
        hos_log("mods: typed patches: %d patch files, %d applied (%d with ops that do not apply), %d not read, %d whose target a "
                "mod lower in the list serves whole, %d with no target; %d keys several mods set",
                npatches, applied, partly, bad_lines, taken, nowhere_patches, nconflict);
    hos_log("mods: merged files: %d served from modcache/files (%d made now, %d as made before), %.0f ms", pc.files, pc.made,
            pc.cached, (hos_now_ns() - t0) / 1e6);
    for (int i = 0; keys && i < packs.n; i++) free(keys[i]);
    for (int i = 0; i < packs.n; i++) free(packs.v[i].rel);
    free(keys), free(packs.v), free(carry), free(apps), free(pick), free(pats), free(wanted), free(sorted);
}
