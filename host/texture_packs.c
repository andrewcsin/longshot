/* (longshot) Texture packs: which of the game's textures the mods that are on replace, and with which image (the Modding API
   spec's 6.3; texture_packs.h; a pack's author reads docs/modding/textures.md, the renderer's side is
   docs/dev/reference/architecture.md#texture-packs-replace-at-upload).

   A pack is a manifest mod that lists "gfx.textures" and has a textures/ folder of PNG images, each named for one of the
   game's textures:
     textures/<name>.png                       the texture of that name, when only one file of the game has one so named
     textures/<file>/<name>.png                texture <name> of the game's <file>.bntx.zs (<file>: its RomFS path)
   The names come from the player's own texture index (texture_index.txt in the game folder, made by the build from the
   player's RomFS: nx2/texture_index.py), never from the pack: a pack holds its own images and nothing of the game's.

   At the start, for each texture a pack replaces, the file the game is served for it (the game's, or a mod's: hos_mods_romfs)
   is decompressed, the texture's data found by its name, and its size, signature and full hash taken (gpu/vk/texture_pack.h's,
   the same numbers in C below), kept in modcache/texture_hashes.txt by the file's size and time so a later start reads only
   what changed. The renderer looks each first upload up by them (MkwVkHost's texture_replacement) and asks for an image the
   first time its texture is seen (texture_replacement_image): the PNG is decoded here (host/png_decode.c), on the renderer's
   decode thread, never by the game.

   With no pack this reads nothing: not the index, not a file of the game. */
#include "hos_paths.h"   /* (first: windows.h, host/posix's on Linux) */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "../gpu/vk/vk_api.h"
#include "modapi/modrt.h"
#include "png_decode.h"
#include "texture_packs.h"

/* (hos.h's; declared here so tests/test_texture_packs_host.py builds this file without the game's headers) */
void hos_log(const char *fmt, ...);
void hos_log_at(int level, const char *fmt, ...);
enum { HOS_LOG_WARN = 1 };   /* (hos.h's HOS_LOG_WARN) */
uint8_t *hos_zs_read(const char *path, size_t *n, size_t limit);   /* zs.c */
int hos_mods_romfs(const char *rel, char *out, size_t cap);   /* mods.c */
extern const char *hos_romfs_dir;   /* nn_fs.c */

#define PERMISSION "gfx.textures"
#define INDEX_NAME "texture_index.txt"
#define INDEX_HEAD "# longshot texture index 1 "
#define CACHE_NAME "texture_hashes.txt"
#define MAX_IMAGES 100000   /* (a pack's PNG files looked at, all packs together) */
#define MAX_DEPTH 16
#define CHUNK (64ull << 20)  /* (astc_reuse::Hasher's pieces) */

/* ---- the numbers: gpu/vk/astc_reuse.h's XXH64 and Hasher, gpu/vk/texture_pack.h's signature ---- */

static const uint64_t P1 = 0x9E3779B185EBCA87ull, P2 = 0xC2B2AE3D27D4EB4Full, P3 = 0x165667B19E3779F9ull,
                      P4 = 0x85EBCA77C2B2AE63ull, P5 = 0x27D4EB2F165667C5ull;
static uint64_t rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint64_t xround(uint64_t acc, uint64_t in) { return rotl(acc + in * P2, 31) * P1; }
static uint64_t merge(uint64_t acc, uint64_t v) { return (acc ^ xround(0, v)) * P1 + P4; }

static uint64_t xxh64(const uint8_t *p, uint64_t n, uint64_t seed) {
    const uint8_t *const end = p + n;
    uint64_t h;
    if (n >= 32) {
        uint64_t v1 = seed + P1 + P2, v2 = seed + P2, v3 = seed, v4 = seed - P1;
        const uint8_t *const limit = end - 32;
        do {
            v1 = xround(v1, rd64(p)), v2 = xround(v2, rd64(p + 8));
            v3 = xround(v3, rd64(p + 16)), v4 = xround(v4, rd64(p + 24));
            p += 32;
        } while (p <= limit);
        h = rotl(v1, 1) + rotl(v2, 7) + rotl(v3, 12) + rotl(v4, 18);
        h = merge(merge(merge(merge(h, v1), v2), v3), v4);
    } else {
        h = seed + P5;
    }
    h += n;
    for (; p + 8 <= end; p += 8) h = rotl(h ^ xround(0, rd64(p)), 27) * P1 + P4;
    if (p + 4 <= end) h = rotl(h ^ (uint64_t)rd32(p) * P1, 23) * P2 + P3, p += 4;
    for (; p < end; p++) h = rotl(h ^ *p * P5, 11) * P1;
    h ^= h >> 33, h *= P2, h ^= h >> 29, h *= P3, h ^= h >> 32;
    return h;
}

uint64_t texture_pack_full_hash(const uint8_t *p, uint64_t n) {
    uint64_t h = 0;
    for (uint64_t at = 0; at < n; at += CHUNK) {
        const uint64_t k = n - at < CHUNK ? n - at : CHUNK;
        h = xxh64(p + at, k, h ^ k);
    }
    return h | 1;
}

uint64_t texture_pack_signature(const uint8_t *p, uint64_t n) {
    uint64_t h = 1469598103934665603ull;
#define MIX(v) (h = (h ^ (uint64_t)(v)) * 1099511628211ull)
    MIX(0), MIX(0), MIX(0), MIX(0), MIX(0), MIX(n);
    if (n >= 64)
        for (int k = 0; k < 8; k++)
            for (int i = 0; i < 64; i += 8) MIX(rd64(p + (n - 64) / 7 * (uint64_t)k + (uint64_t)i));
#undef MIX
    return h ? h : 1;
}

/* (as nx2/texture_index.py's brti_entries reads a Switch 2 BNTX) */
int texture_pack_bntx_find(const uint8_t *b, size_t n, const char *name, uint64_t *offset, uint64_t *size, int *plain_2d) {
    if (!b || n < 0x30 || memcmp(b, "BNTX", 4)) return 0;
    const uint32_t count = rd32(b + 0x24);
    const uint64_t info = rd64(b + 0x28);
    const size_t len = strlen(name);
    for (uint32_t i = 0; i < count && i < 4096; i++) {
        if (info > n || (n - info) / 8 <= i) break;
        const uint64_t p = rd64(b + info + 8ull * i);
        if (p > n || n - p < 0x78 || memcmp(b + p, "BRTI", 4)) continue;
        const uint64_t no = rd64(b + p + 0x60), mips = rd64(b + p + 0x70);
        if (no > n - 2 || mips > n - 8) continue;
        const uint32_t nl = rd16(b + no);
        if (nl != len || nl > n - no - 2 || memcmp(b + no + 2, name, len)) continue;
        const uint64_t data = rd64(b + mips);
        const uint32_t sz = rd32(b + p + 0x50);
        if (!sz || data > n || sz > n - data) return 0;
        *offset = data, *size = sz;
        *plain_2d = b[p + 0x5C] == 1 && rd32(b + p + 0x2C) <= 1 && rd32(b + p + 0x30) <= 1;
        return 1;
    }
    return 0;
}

/* ---- the index: every texture of the game, by name ---- */

typedef struct { const char *file, *name; int plain; } Ix;   /* (file: its RomFS path; into ix_text) */
static Ix *ix;
static int nix;
static char *ix_text;

static int ci_cmp(const char *a, const char *b) {
    for (;; a++, b++) {
        const int x = tolower((unsigned char)*a), y = tolower((unsigned char)*b);
        if (x != y || !x) return x - y;
    }
}
static int ix_order(const void *a, const void *b) {
    const Ix *x = (const Ix *)a, *y = (const Ix *)b;
    const int c = ci_cmp(x->name, y->name);
    return c ? c : ci_cmp(x->file, y->file);
}

static char *read_all(const char *path, size_t limit, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    _fseeki64(f, 0, SEEK_END);
    const long long size = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
    char *b = size >= 0 && (unsigned long long)size <= limit ? (char *)malloc((size_t)size + 1) : NULL;
    if (b && fread(b, 1, (size_t)size, f) != (size_t)size) free(b), b = NULL;
    fclose(f);
    if (!b) return NULL;
    b[size] = 0;
    if (n) *n = (size_t)size;
    return b;
}

/* game_dir's texture_index.txt read: 1, or 0 with the reason logged */
static int read_index(const char *game_dir) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s" INDEX_NAME, game_dir);
    size_t n = 0;
    ix_text = read_all(path, 256u << 20, &n);
    if (!ix_text) {
        hos_log_at(HOS_LOG_WARN, "texture packs: no %s in the game folder: the game's build makes it from your game (build the "
                   "game again with this Longshot); no texture is replaced", INDEX_NAME);
        return 0;
    }
    if (strncmp(ix_text, INDEX_HEAD, sizeof INDEX_HEAD - 1)) {
        hos_log_at(HOS_LOG_WARN, "texture packs: %s is not one this Longshot reads (build the game again); no texture is replaced",
                   INDEX_NAME);
        return 0;
    }
    int cap = 0;
    for (char *line = ix_text; line && *line;) {
        char *next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (*line != '#') {
            char *col[10];
            int k = 0;
            for (char *c = line; k < 10; k++) {
                col[k] = c;
                c = strchr(c, '\t');
                if (!c) {
                    k++;
                    break;
                }
                *c++ = 0;
            }
            if (k == 10 && *col[0] && *col[1]) {
                if (nix == cap) {
                    cap = cap ? cap * 2 : 32768;
                    Ix *more = (Ix *)realloc(ix, sizeof *ix * (size_t)cap);
                    if (!more) break;
                    ix = more;
                }
                ix[nix++] = (Ix){col[0], col[1], !strcmp(col[6], "2d")};
            }
        }
        line = next;
    }
    qsort(ix, (size_t)nix, sizeof *ix, ix_order);
    return nix > 0;
}

/* The index's entries named `name` (any case): the first, and how many */
static int named(const char *name, int *first) {
    int lo = 0, hi = nix;
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (ci_cmp(ix[mid].name, name) < 0) lo = mid + 1;
        else hi = mid;
    }
    int k = lo;
    while (k < nix && !ci_cmp(ix[k].name, name)) k++;
    *first = lo;
    return k - lo;
}

/* A pack's image's path under textures/ ('/' between folders, ".png" taken off): the index entry it replaces, or -1 with
   why. "a/b/name": texture name of a/b.bntx.zs; "name": the one texture of that name */
static int resolve(const char *stem, char *why, size_t cap) {
    const char *slash = strrchr(stem, '/');
    const char *name = slash ? slash + 1 : stem;
    int first = 0;
    const int count = named(name, &first);
    int found = -1;
    if (!slash) {
        if (count > 1) {
            snprintf(why, cap, "%d of the game's files have a texture named %s: name the file (textures/<file>/%s.png; "
                     "nx2/texture_index.py --list shows them)", count, name, name);
            return -1;
        }
        if (count == 1) found = first;
    } else {
        const size_t dir = (size_t)(slash - stem);
        for (int k = first; k < first + count && found < 0; k++) {
            const char *f = ix[k].file;
            const size_t fl = strlen(f);
            if (fl == dir + 8 && !_strnicmp(f, stem, dir) && !ci_cmp(f + dir, ".bntx.zs")) found = k;
        }
    }
    if (found < 0) {
        snprintf(why, cap, "the game has no such texture (nx2/texture_index.py --list shows the names)");
        return -1;
    }
    if (!ix[found].plain) {
        snprintf(why, cap, "%s is an array, cube or 3D texture: only a plain 2D texture can be replaced", ix[found].name);
        return -1;
    }
    return found;
}

/* ---- the packs ---- */

typedef struct { char *png; const char *mod; } Pick;   /* (per index entry: the image the last pack gives it) */
static Pick *picks;
static int npngs;

typedef struct {
    uint64_t hash, sig, size;
    char *image, *name;   /* (the PNG; "<file>:<name>") */
    const char *mod;
} Replacement;
static Replacement *repl;
static int nrepl;

static void fwd(char *p) {
    for (; *p; p++)
        if (*p == '\\') *p = '/';
}

static void walk(const char *dir, const char *rel, int depth, const char *mod, int *pngs, int *used, int *refused) {
    if (depth > MAX_DEPTH) return;
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s/*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.' || npngs >= MAX_IMAGES) continue;   /* (., .., and hidden files) */
        char host[MAX_PATH], sub[MAX_PATH];
        if (snprintf(host, sizeof host, "%s/%s", dir, fd.cFileName) >= (int)sizeof host ||
            snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "/" : "", fd.cFileName) >= (int)sizeof sub)
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) walk(host, sub, depth + 1, mod, pngs, used, refused);
            continue;
        }
        const size_t sl = strlen(sub);
        if (sl < 5 || ci_cmp(sub + sl - 4, ".png")) continue;
        npngs++, (*pngs)++;
        sub[sl - 4] = 0;
        char why[300];
        const int k = resolve(sub, why, sizeof why);
        if (k < 0) {
            if ((*refused)++ < 40) hos_log_at(HOS_LOG_WARN, "texture packs: %s: textures/%s.png is not used: %s", mod, sub, why);
            continue;
        }
        if (picks[k].png && strcmp(picks[k].mod, mod))
            hos_log("texture packs: %s's %s:%s takes the place of %s's", mod, ix[k].file, ix[k].name, picks[k].mod);
        free(picks[k].png);
        picks[k] = (Pick){_strdup(host), mod};
        (*used)++;
    } while (FindNextFileA(f, &fd));
    FindClose(f);
}

/* ---- what the hashes of a file's textures were: modcache/texture_hashes.txt, by the served file's path, size and time ---- */

typedef struct { uint64_t fsize, sig, hash, size; long long mtime; char *name, *path; int used; } Known;
static Known *known;
static int nknown, cap_known;

static int file_stat(const char *path, uint64_t *size, long long *mtime) {
#ifdef _WIN32
    struct _stat64 st;
    if (_stat64(path, &st)) return 0;
#else
    struct stat st;
    if (stat(path, &st)) return 0;
#endif
    *size = (uint64_t)st.st_size, *mtime = (long long)st.st_mtime;
    return 1;
}

static void known_add(Known k) {
    if (nknown == cap_known) {
        cap_known = cap_known ? cap_known * 2 : 256;
        Known *more = (Known *)realloc(known, sizeof *known * (size_t)cap_known);
        if (!more) return;
        known = more;
    }
    known[nknown++] = k;
}

static void read_known(const char *path) {
    char *text = read_all(path, 64u << 20, NULL);
    if (!text) return;
    for (char *line = text; line && *line;) {
        char *next = strchr(line, '\n');
        if (next) *next++ = 0;
        unsigned long long fsize, sig, hash, size;
        long long mtime;
        int at = 0;
        if (sscanf(line, "%llu\t%lld\t%llx\t%llx\t%llu\t%n", &fsize, &mtime, &sig, &hash, &size, &at) == 5 && at) {
            char *name = line + at, *tab = strchr(name, '\t');
            if (tab) {
                *tab = 0;
                known_add((Known){fsize, sig, hash, size, mtime, _strdup(name), _strdup(tab + 1), 0});
            }
        }
        line = next;
    }
    free(text);
}

static Known *known_find(const char *path, const char *name, uint64_t fsize, long long mtime) {
    for (int i = 0; i < nknown; i++)
        if (known[i].fsize == fsize && known[i].mtime == mtime && !strcmp(known[i].name, name) && !strcmp(known[i].path, path))
            return &known[i];
    return NULL;
}

static int by_file(const void *a, const void *b) {
    return strcmp(ix[*(const int *)a].file, ix[*(const int *)b].file);
}

void hos_texture_packs_start(const char *game_dir, const char *cache_dir, const char *const *ids, int n) {
    enum { MOST = 64 };
    char (*roots)[MAX_PATH] = n > 0 ? (char (*)[MAX_PATH])malloc(sizeof *roots * MOST) : NULL;
    const char *mods[MOST];
    int npacks = 0;
    for (int i = 0; roots && i < n && npacks < MOST; i++) {
        char root[MAX_PATH], tex[MAX_PATH];
        if (!ids[i] || !modrt_content_root(ids[i], PERMISSION, root, sizeof root)) continue;
        fwd(root);
        snprintf(tex, sizeof tex, "%s/textures", root);
        const DWORD at = GetFileAttributesA(tex);
        if (at == INVALID_FILE_ATTRIBUTES || !(at & FILE_ATTRIBUTE_DIRECTORY)) {
            hos_log("texture packs: %s asks for " PERMISSION " but has no textures folder", ids[i]);
            continue;
        }
        snprintf(roots[npacks], MAX_PATH, "%s", tex);
        mods[npacks++] = ids[i];
    }
    if (!npacks || !read_index(game_dir) || !(picks = (Pick *)calloc((size_t)nix, sizeof *picks))) {   /* (no pack: nothing read) */
        free(roots);
        free(ix), ix = NULL, nix = 0;
        free(ix_text), ix_text = NULL;
        return;
    }
    for (int p = 0; p < npacks; p++) {
        int pngs = 0, used = 0, refused = 0;
        walk(roots[p], "", 0, mods[p], &pngs, &used, &refused);
        hos_log("texture packs: %s: %d images, %d name a texture of the game%s", mods[p], pngs, used,
                refused ? " (the others are not used: the lines above say why)" : "");
    }
    free(roots);
    /* each picked texture's numbers, from the file the game is served for it: a file at a time */
    int *order = (int *)malloc(sizeof *order * (size_t)(nix ? nix : 1));
    int norder = 0;
    for (int k = 0; order && k < nix; k++)
        if (picks[k].png) order[norder++] = k;
    if (norder) repl = (Replacement *)calloc((size_t)norder, sizeof *repl);
    if (!repl) norder = 0;
    qsort(order, (size_t)norder, sizeof *order, by_file);
    char cache[MAX_PATH];
    snprintf(cache, sizeof cache, "%s" CACHE_NAME, cache_dir);
    fwd(cache);
    read_known(cache);
    const int nknown_read = nknown;
    uint8_t *b = NULL;
    size_t bn = 0;
    char b_path[MAX_PATH] = "";
    int from_cache = 0, missing = 0;
    for (int o = 0; o < norder; o++) {
        const Ix *e = &ix[order[o]];
        char path[MAX_PATH];
        if (!hos_mods_romfs(e->file, path, sizeof path)) snprintf(path, sizeof path, "%s/%s", hos_romfs_dir ? hos_romfs_dir : ".", e->file);
        fwd(path);
        uint64_t fsize = 0;
        long long mtime = 0;
        if (!file_stat(path, &fsize, &mtime)) {
            if (missing++ < 8) hos_log_at(HOS_LOG_WARN, "texture packs: %s cannot be read: %s:%s is not replaced", path, e->file, e->name);
            continue;
        }
        Known k = {0};
        Known *was = known_find(path, e->name, fsize, mtime);
        if (was) {
            was->used = 1;
            k = *was, from_cache++;
        } else {
            if (strcmp(path, b_path)) {
                free(b), b = NULL, bn = 0;
                snprintf(b_path, sizeof b_path, "%s", path);
                b = hos_zs_read(path, &bn, 1u << 30);
            }
            uint64_t off = 0, size = 0;
            int plain = 0;
            if (!b || !texture_pack_bntx_find(b, bn, e->name, &off, &size, &plain) || !plain) {
                hos_log_at(HOS_LOG_WARN, "texture packs: %s has no plain 2D texture %s (a mod's file in the game's place?): not "
                           "replaced", path, e->name);
                continue;
            }
            k = (Known){fsize, texture_pack_signature(b + off, size), texture_pack_full_hash(b + off, size), size, mtime,
                        _strdup(e->name), _strdup(path), 1};
            known_add(k);
        }
        char label[MAX_PATH];
        snprintf(label, sizeof label, "%s:%s", e->file, e->name);
        repl[nrepl++] = (Replacement){k.hash, k.sig, k.size, picks[order[o]].png, _strdup(label), picks[order[o]].mod};
        picks[order[o]].png = NULL;   /* (the replacement has it now) */
    }
    free(b);
    free(order);
    int stale = 0;
    for (int i = 0; i < nknown; i++) stale += !known[i].used;
    if (nknown > nknown_read || stale) {   /* (what was worked out, kept for the next start: this run's alone) */
        char dir[MAX_PATH], tmp[MAX_PATH];
        snprintf(dir, sizeof dir, "%s", cache_dir);
        const size_t dl = strlen(dir);
        if (dl && (dir[dl - 1] == '/' || dir[dl - 1] == '\\')) dir[dl - 1] = 0;
        CreateDirectoryA(dir, NULL);
        snprintf(tmp, sizeof tmp, "%s.new", cache);
        FILE *f = fopen(tmp, "wb");
        int ok = f != NULL;
        for (int i = 0; f && i < nknown; i++)
            if (known[i].used)
                ok &= fprintf(f, "%llu\t%lld\t%016llx\t%016llx\t%llu\t%s\t%s\n", (unsigned long long)known[i].fsize, known[i].mtime,
                          (unsigned long long)known[i].sig, (unsigned long long)known[i].hash,
                          (unsigned long long)known[i].size, known[i].name, known[i].path) > 0;
        if (f) ok &= fclose(f) == 0;
        if (ok) {
            remove(cache);
            ok = rename(tmp, cache) == 0;
        }
        if (!ok) remove(tmp);
    }
    for (int i = 0; i < nknown; i++) free(known[i].name), free(known[i].path);
    free(known), known = NULL, nknown = cap_known = 0;
    for (int k = 0; k < nix; k++) free(picks[k].png);
    free(picks), picks = NULL;
    free(ix), ix = NULL, nix = 0;
    free(ix_text), ix_text = NULL;
    hos_log("texture packs: %d textures replaced (%d known from the last start)", nrepl, from_cache);
}

int hos_texture_replacement(int i, MkwVkTextureReplacement *out) {
    if (i < 0 || i >= nrepl || !out) return 0;
    out->hash = repl[i].hash, out->signature = repl[i].sig, out->size = repl[i].size;
    out->name = repl[i].name, out->mod = repl[i].mod;
    return 1;
}

void *hos_texture_replacement_image(int i, uint32_t max_side, uint32_t *w, uint32_t *h) {
    if (i < 0 || i >= nrepl || !w || !h) return NULL;
    if (!max_side || max_side > TEXTURE_PACK_MAX_SIDE) max_side = TEXTURE_PACK_MAX_SIDE;
    size_t n = 0;
    char *file = read_all(repl[i].image, TEXTURE_PACK_MAX_FILE, &n);
    char why[200] = "it cannot be read, or is over 64 MB";
    uint8_t *px = file ? png_decode_rgba((const uint8_t *)file, n, max_side, w, h, why, sizeof why) : NULL;
    free(file);
    if (!px) hos_log_at(HOS_LOG_WARN, "texture packs: %s: %s: %s (the game's own texture is drawn)", repl[i].mod, repl[i].image, why);
    return px;
}

void hos_texture_replacement_free(void *pixels) { free(pixels); }
