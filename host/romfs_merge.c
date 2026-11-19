/* (longshot) The merged-file step: romfs_merge.h has the rules. Longshot's own (Modding API spec 6.1, "archives: an override
   of a member path, applied to every pack that carries the member; packs rebuilt locally"). */
#include "hos.h"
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
#define PUT_RECORD "longshot pack put 1"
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

/* ---- the archives members go into */
typedef struct {
    const char *key, *rel;   /* (the archive's RomFS path in lower case, and as spelled) */
    Member *m;
    int carried;             /* (it goes in as a pack of the game's carries the member: replaced, never added) */
} App;

static int app_cmp(const void *a, const void *b) {
    const App *x = (const App *)a, *y = (const App *)b;
    int c = strcmp(x->key, y->key);
    if (!c) c = strcmp(x->m->member, y->m->member);
    if (!c) c = (x->m->layer > y->m->layer) - (x->m->layer < y->m->layer);
    if (!c) c = (x->carried < y->carried) - (x->carried > y->carried);   /* (its own archive's last: the one kept) */
    return c;
}

static uint8_t *read_whole(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long long size = _ftelli64(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = size >= 0 && size <= (long long)PART_MAX ? (uint8_t *)malloc((size_t)size + 1) : NULL;
    if (b && fread(b, 1, (size_t)size, f) != (size_t)size) free(b), b = NULL;
    fclose(f);
    if (b) *n = (size_t)size;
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

typedef struct { int made, cached, packs, clashes; } PutCount;

/* the archive key/rel with the picks pick[0..n) (one a member, the last layer's) put in: made or found made, served */
static void put_one(const char *key, const char *rel, App *pick, int n, int (*game_file)(const char *, char *, size_t),
                    PutCount *pc) {
    RomfsPath *p = romfs_find(key);
    const RomfsCopy *top = p ? romfs_top(p) : NULL;
    char base_host[MAX_PATH], game[MAX_PATH], path[MAX_PATH], note[MODCACHE_NOTE];
    int whole = -1;   /* (the layer that serves the archive whole, -1 the game's own) */
    const int has_game = game_file(rel, game, sizeof game);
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
    /* (the key: what is made of what, by content; the member files' hashes are kept by their size and last write) */
    uint64_t h = 0, sz = 0, k = modcache_mix(MODCACHE_HASH0, PUT_RECORD, sizeof PUT_RECORD);
    k = modcache_mix(k, key, strlen(key) + 1);
    if (!modcache_hash_path(base_host, &h, &sz)) {
        hos_log("mods: pack members: %s cannot be read: its members from the mods are not put in", rel);
        return;
    }
    k = modcache_mix64(modcache_mix64(k, h), (uint64_t)(int64_t)whole);
    int below = 0;   /* (a pick from a layer above the one that serves the archive whole: the game's copy tells who changed it) */
    for (int i = 0; i < n; i++) below |= pick[i].m->layer < whole;
    k = modcache_mix64(k, below && has_game && modcache_hash_path(game, &h, &sz) ? h : 0);
    for (int i = 0; i < n; i++) {
        Member *m = pick[i].m;
        if (!m->hashed && !modcache_hash(m->host, m->size, m->mtime, &m->hash)) m->hashed = -1;
        else if (!m->hashed) m->hashed = 1;
        k = modcache_mix(k, m->member, strlen(m->member) + 1);
        k = modcache_mix64(modcache_mix64(modcache_mix64(k, m->hashed > 0 ? m->hash : 0), (uint64_t)m->layer), (uint64_t)pick[i].carried);
    }
    const char *leaf = strrchr(rel, '/') ? strrchr(rel, '/') + 1 : rel;
    note[0] = 0;
    int cached = modcache_made(k, leaf, path, sizeof path, note, sizeof note) && (int)strlen(note) == n;
    if (!cached) {   /* (made now: the archive, the game's copy where it tells, the member files) */
        size_t bn = 0, gn = 0, out_n = 0;
        uint8_t *base = hos_zs_read(base_host, &bn, PART_MAX), *orig = NULL, *out = NULL;
        if (base && below && has_game) orig = hos_zs_read(game, &gn, PART_MAX);
        uint8_t **bytes = (uint8_t **)calloc((size_t)n + 1, sizeof *bytes);
        RestblPut *puts = (RestblPut *)calloc((size_t)n + 1, sizeof *puts);
        int nputs = 0, r = RESTBL_UNREADABLE;
        int *at = (int *)calloc((size_t)n + 1, sizeof *at);   /* (each pick's put, -1 none) */
        if (base && bytes && puts && at) {
            for (int i = 0; i < n; i++) {
                Member *m = pick[i].m;
                const uint8_t *was = NULL, *game_was = NULL;
                size_t was_n = 0, game_n = 0;
                at[i] = -1;
                note[i] = 'n';
                /* (a layer below this member's serves the archive whole and changed the member there: last layer wins) */
                if (m->layer < whole && member_in(base, bn, m->member, &was, &was_n) &&
                    !(orig && member_in(orig, gn, m->member, &game_was, &game_n) && game_n == was_n && !memcmp(was, game_was, was_n))) {
                    note[i] = 'w';
                    continue;
                }
                size_t len = 0;
                if (m->hashed < 0 || !(bytes[i] = read_whole(m->host, &len))) continue;
                at[i] = nputs;
                puts[nputs++] = (RestblPut){m->member, bytes[i], len, pick[i].carried, 0};
            }
            note[n] = 0;
            r = nputs ? restbl_sarc_put(base, bn, puts, nputs, PART_MAX, &out, &out_n) : RESTBL_NOTHING;
            for (int i = 0; i < n; i++)
                if (at[i] >= 0) {
                    const int st = puts[at[i]].status;
                    note[i] = st == RESTBL_PUT_REPLACED || st == RESTBL_PUT_ADDED ? 'r' : st == RESTBL_PUT_SAME ? 's' : 'n';
                }
        }
        if (r == RESTBL_UNREADABLE)
            hos_log("mods: pack members: %s cannot be read as an archive (%s): its members from the mods are not put in", rel,
                    p && p->made ? "made of several mods' copies" : whole >= 0 ? name_of(whole) : "the game's");
        else if (r == RESTBL_TOO_LARGE)
            hos_log("mods: pack members: %s with its members from the mods would be too large: they are not put in", rel);
        const int ok = r == RESTBL_MERGED && modcache_put(k, leaf, out, out_n, note, path, sizeof path);
        if (r == RESTBL_MERGED && !ok) hos_log("mods: pack members: cannot write %s's made copy: its members are not put in", rel);
        if (r != RESTBL_MERGED || !ok) {
            for (int i = 0; i < n; i++) note[i] = note[i] == 'w' || note[i] == 's' ? note[i] : 'n';
            if (r != RESTBL_NOTHING) memset(note, 'n', (size_t)n);
        }
        for (int i = 0; i < n; i++) free(bytes ? bytes[i] : NULL);
        free(bytes), free(puts), free(at), free(base), free(orig), free(out);
        if (!ok) path[0] = 0;
        pc->made += ok;
    } else {
        pc->cached++;
    }
    if (path[0]) {
        RomfsPath *served = p ? p : romfs_path(key, rel);
        if (served) romfs_made(served, path);
        pc->packs++;
    }
    for (int i = 0; i < n; i++) {   /* (what each pick came to: the record's note on a start that made nothing) */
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
                        m->member, rel, name_of(whole), name_of(m->layer));
            m->lost = 1;
            count_note(m->layer, "Its member %s of %s is taken by %s's whole copy of the archive", m->member, rel, name_of(whole));
        } else if (!pick[i].carried) {
            m->nowhere = 1;
            count_note(m->layer, "Its member %s cannot go into %s (its name, or the archive's)%s", m->member, rel, "");
        }
    }
}

void romfs_merge(const char *romfs_dir, const char *const *names, int nlayers, int (*game_file)(const char *rel, char *out, size_t cap)) {
    layer_names = names, nlayer_names = nlayers;
    if (!nparts) return;
    const int64_t t0 = hos_now_ns();
    char root[MAX_PATH];
    snprintf(root, sizeof root, "%s/", romfs_dir ? romfs_dir : ".");
    for (char *q = root; *q; q++) if (*q == '\\') *q = '/';
    /* the member paths, each once, and the game's packs that carry them */
    const char **wanted = (const char **)malloc(sizeof *wanted * (size_t)nparts);
    int nwanted = 0;
    for (int i = 0; wanted && i < nparts; i++) wanted[nwanted++] = parts[i].member;
    if (wanted) qsort(wanted, (size_t)nwanted, sizeof *wanted, str_cmp);
    int u = 0;
    for (int i = 0; i < nwanted; i++)
        if (!u || strcmp(wanted[u - 1], wanted[i])) wanted[u++] = wanted[i];
    nwanted = u;
    GamePacks packs = {0};
    char pack_dir[MAX_PATH];
    snprintf(pack_dir, sizeof pack_dir, "%sPack", root);
    if (romfs_dir) walk_packs(pack_dir, "Pack", 0, &packs);
    if (packs.n) qsort(packs.v, (size_t)packs.n, sizeof *packs.v, pack_cmp);
    int nc = 0;
    Carrier *carry = wanted && packs.n ? carriers(root, &packs, wanted, nwanted, &nc) : NULL;
    /* every archive a member goes into: its own, and each pack of the game's that carries it */
    App *apps = NULL;
    int napps = 0, cap_apps = 0;
    char **keys = (char **)calloc((size_t)packs.n + 1, sizeof *keys);   /* (the game's packs' paths in lower case) */
    for (int i = 0; keys && i < packs.n; i++)
        if ((keys[i] = copy_str(packs.v[i].rel)) != NULL)
            for (char *q = keys[i]; *q; q++) *q = (char)(*q >= 'A' && *q <= 'Z' ? *q + 32 : *q);
    for (int i = 0; i < nparts; i++) {
        Member *m = &parts[i];
        const char **w = (const char **)bsearch(&m->member, wanted, (size_t)nwanted, sizeof *wanted, str_cmp);
        const int name = w ? (int)(w - wanted) : -1;
        int more = 1;
        for (int c = -1; c < nc; c++) {
            if (c >= 0 && (carry[c].name != name || !keys || !keys[carry[c].pack] || !strcmp(keys[carry[c].pack], m->archive_key)))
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
            apps[napps++] = c < 0 ? (App){m->archive_key, m->archive_rel, m, 0}
                                  : (App){keys[carry[c].pack], packs.v[carry[c].pack].rel, m, 1};
        }
        if (!more) break;
    }
    if (napps) qsort(apps, (size_t)napps, sizeof *apps, app_cmp);
    /* each archive: of each member path the last layer's (the lower ones taken), then put in */
    PutCount pc = {0};
    App *pick = (App *)malloc(sizeof *pick * (size_t)(napps + 1));
    for (int i = 0, j; pick && i < napps; i = j) {
        for (j = i + 1; j < napps && !strcmp(apps[j].key, apps[i].key); j++) {}
        int n = 0;
        for (int a = i, b; a < j; a = b) {
            for (b = a + 1; b < j && !strcmp(apps[b].m->member, apps[a].m->member); b++) {}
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
        put_one(apps[i].key, apps[i].rel, pick, n, game_file, &pc);
    }
    if (pc.clashes > CLASH_LINES) hos_log("mods: pack members: and %d more members several mods put in", pc.clashes - CLASH_LINES);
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
    hos_log("mods: pack members: %d member files went into %d archives (%d made now, %d as made before); %d taken by a mod lower "
            "in the list, %d went nowhere; %.0f ms", used, pc.packs, pc.made, pc.cached, lost, nowhere, (hos_now_ns() - t0) / 1e6);
    for (int i = 0; keys && i < packs.n; i++) free(keys[i]);
    for (int i = 0; i < packs.n; i++) free(packs.v[i].rel);
    free(keys), free(packs.v), free(carry), free(apps), free(pick), free(wanted);
}
