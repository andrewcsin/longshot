/* (longshot) Texture packs: which of the game's textures the mods that are on replace, and with which image (the Modding API
   spec's 6.3; texture_packs.h; a pack's author reads assets/modding/docs/textures.md, the renderer's side is
   docs/dev/reference/architecture.md#texture-packs-replace-at-upload).

   A pack is a manifest mod that lists "gfx.textures" and has a textures/ folder of PNG images, each named for one of the
   game's textures:
     textures/<name>.png                       the texture of that name, when only one file of the game has one so named
     textures/<file>/<name>.png                texture <name> of the game's <file>.bntx.zs (<file>: its RomFS path)
   The names come from the player's own texture index (modcache/texture_index.txt in the game folder, made from the player's
   RomFS: by this file at the first start with a pack, or by nx2/texture_index.py --list), never from the pack: a pack holds
   its own images and nothing of the game's. Making it reads each .bntx.zs file's first few KB only (its header), once: the
   index holds each folder's time, and is made again when one changed. No index is made without a pack.

   At the start, for each texture a pack replaces, the file the game is served for it (the game's, or a mod's: hos_romfs_resolve)
   is decompressed, the texture's data found by its name, and its size, signature and full hash taken (gpu/vk/texture_pack.h's,
   the same numbers in C below), kept in modcache/texture_hashes.txt by the file's size and time so a later start reads only
   what changed. The renderer looks each first upload up by them (MkwVkHost's texture_replacement) and asks for an image the
   first time its texture is seen (texture_replacement_image): the PNG is decoded here (host/png_decode.c), on the renderer's
   decode thread, never by the game.

   An upscale recipe (host/modapi/recipes.c) whose job is not done yet: the textures it names are collected at the start, and
   a thread of their own (upscale_main, below normal priority) writes the game's own picture of each, level 0 of the texture
   in the file the game is served for it, decoded by the renderer (gpu/vk/texture_decode.cpp), as
   modcache/upscale/<mod>/<job>/in/<file>/<name>.png, then the runner's job.json naming them, last. A picture made before
   from the same file is kept (in/sources.txt). That thread asks the layers for each file as nn_fs.c's opens do, one
   hos_romfs_resolve a file (in dev mode counted in and out of the live table, host/romfs_layers.c: started after
   romfs_counted, so a dev-mode rebuild while it runs frees no table it holds), never holding the table between them.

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
#include "ktx2_decode.h"   /* (a pack's KTX2 images, beside PNG) */
#include "miniz.h"         /* (an upscale recipe's input pictures written as PNG: tdefl) */
#include "texture_packs.h"

/* (hos.h's; declared here so tests/test_texture_packs_host.py builds this file without the game's headers) */
void hos_log(const char *fmt, ...);
void hos_log_at(int level, const char *fmt, ...);
enum { HOS_LOG_WARN = 1 };   /* (hos.h's HOS_LOG_WARN) */
uint8_t *hos_zs_read(const char *path, size_t *n, size_t limit);   /* zs.c */
uint8_t *hos_zs_read_prefix(const char *path, size_t want, size_t *n, uint64_t *total);
int hos_romfs_resolve(const char *rel, char *out, size_t cap);   /* romfs_layers.c */
extern const char *hos_romfs_dir;   /* nn_fs.c */

#define PERMISSION "gfx.textures"
#define INDEX_NAME "texture_index.txt"   /* (in the mods' cache folder, modcache/) */
#define INDEX_HEAD "# longshot texture index 2"
#define CACHE_NAME "texture_hashes.txt"
#define MAX_IMAGES 100000   /* (a pack's PNG files looked at, all packs together) */
#define MAX_DEPTH 16
#define MAX_DIRS 100000     /* (folders walked, the RomFS's or a pack's: a link loop or a huge tree stops there) */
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

/* Each BRTI of a Switch 2 BNTX, as nx2/texture_index.py's brti_entries reads them: b[0, have) is the start of the file, total
   its whole size. each() is called for every texture whose fields fit (kind: "2d" for one 2D layer, else "array", "3d",
   "cube" or "other"; gobs: log2 of its block-linear blocks' height in GOBs); a nonzero return stops the walk. Returns 1, or -1 when a header field lies past `have` but within the
   file (read more of it and ask again) */
typedef int (*BrtiEach)(void *user, const char *name, size_t len, uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels,
                        const char *kind, uint64_t data, uint32_t size, uint32_t gobs);
static int bntx_each(const uint8_t *b, size_t have, uint64_t total, BrtiEach each, void *user) {
    if (!b || have < 0x30 || memcmp(b, "BNTX", 4)) return have < 0x30 && total > have ? -1 : 1;
    const uint32_t count = rd32(b + 0x24);
    const uint64_t info = rd64(b + 0x28);
#define NEED(at, n) if ((at) > have || have - (at) < (n)) { if ((at) <= total && total - (at) >= (n)) return -1; continue; }
    for (uint32_t i = 0; i < count && i < 4096; i++) {
        const uint64_t ptr = info + 8ull * i;
        if (ptr > total || total - ptr < 8) break;
        NEED(ptr, 8)
        const uint64_t p = rd64(b + ptr);
        NEED(p, 0x78)
        if (memcmp(b + p, "BRTI", 4)) continue;
        const uint64_t no = rd64(b + p + 0x60), mips = rd64(b + p + 0x70);
        NEED(no, 2)
        const uint32_t nl = rd16(b + no);
        NEED(no + 2, nl)
        NEED(mips, 8)
        const uint64_t data = rd64(b + mips);
        const uint32_t sz = rd32(b + p + 0x50);
        if (!sz || !nl || data > total || sz > total - data) continue;
        const uint8_t view = b[p + 0x5C];
        const uint32_t depth = rd32(b + p + 0x2C), layers = rd32(b + p + 0x30);
        const char *kind = view == 1 && depth <= 1 && layers <= 1 ? "2d" : view == 4 || view == 5 ? "array" : view == 2 ? "3d"
                         : view == 3 || view == 8 ? "cube" : "other";
        if (each(user, (const char *)b + no + 2, nl, rd32(b + p + 0x1C), rd32(b + p + 0x24), rd32(b + p + 0x28),
                 rd16(b + p + 0x16), kind, data, sz, rd32(b + p + 0x34)))
            break;
    }
#undef NEED
    return 1;
}

typedef struct { const char *name; uint64_t offset, size; int plain, found; } Find;
static int find_one(void *user, const char *name, size_t len, uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels,
                    const char *kind, uint64_t data, uint32_t size, uint32_t gobs) {
    (void)fmt, (void)w, (void)h, (void)levels, (void)gobs;
    Find *f = (Find *)user;
    if (len != strlen(f->name) || memcmp(name, f->name, len)) return 0;
    f->offset = data, f->size = size, f->plain = !strcmp(kind, "2d"), f->found = 1;
    return 1;
}
int texture_pack_bntx_find(const uint8_t *b, size_t n, const char *name, uint64_t *offset, uint64_t *size, int *plain_2d) {
    Find f = {name, 0, 0, 0, 0};
    bntx_each(b, n, n, find_one, &f);
    if (!f.found) return 0;
    *offset = f.offset, *size = f.size, *plain_2d = f.plain;
    return 1;
}

/* ---- the index: every texture of the game, by name ---- */

typedef struct { const char *file, *name, *format; int plain; uint32_t w, h; } Ix;   /* (file: its RomFS path; into ix_text) */
static Ix *ix;
static int nix;
static char *ix_text;

static void fwd(char *p);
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

static long long mtime_of(const char *path) {
#ifdef _WIN32
    struct _stat64 st;
    return _stat64(path, &st) ? -1 : (long long)st.st_mtime;
#else
    struct stat st;
    return stat(path, &st) ? -1 : (long long)st.st_mtime;
#endif
}

/* ---- making the index: the RomFS's .bntx.zs files, each file's header only ---- */

typedef struct { char *rel; } RomFile;
typedef struct {
    RomFile *files;
    int nfiles, cap_files, ndirs_walked;
    char **dirs;   /* (the folders holding one, with the RomFS's own: their times say when the index is old) */
    int ndirs, cap_dirs;
} RomWalk;

static void rom_walk(RomWalk *w, const char *host, const char *rel, int depth) {
    if (depth > 32 || ++w->ndirs_walked > MAX_DIRS) return;
    char pat[MAX_PATH];
    if (snprintf(pat, sizeof pat, "%s/*", host) >= (int)sizeof pat) return;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    int here = 0;
    do {
        if (fd.cFileName[0] == '.') continue;
        char sub_host[MAX_PATH], sub_rel[MAX_PATH];
        if (snprintf(sub_host, sizeof sub_host, "%s/%s", host, fd.cFileName) >= (int)sizeof sub_host ||
            snprintf(sub_rel, sizeof sub_rel, "%s%s%s", rel, *rel ? "/" : "", fd.cFileName) >= (int)sizeof sub_rel)
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) rom_walk(w, sub_host, sub_rel, depth + 1);
            continue;
        }
        const size_t l = strlen(sub_rel);
        if (l < 9 || ci_cmp(sub_rel + l - 8, ".bntx.zs")) continue;
        if (w->nfiles == w->cap_files) {
            w->cap_files = w->cap_files ? w->cap_files * 2 : 4096;
            RomFile *more = (RomFile *)realloc(w->files, sizeof *more * (size_t)w->cap_files);
            if (!more) break;
            w->files = more;
        }
        w->files[w->nfiles++] = (RomFile){_strdup(sub_rel)};
        here = 1;
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    if ((here || !depth) && w->ndirs < 100000) {
        if (w->ndirs == w->cap_dirs) {
            w->cap_dirs = w->cap_dirs ? w->cap_dirs * 2 : 64;
            char **more = (char **)realloc(w->dirs, sizeof *more * (size_t)w->cap_dirs);
            if (!more) return;
            w->dirs = more;
        }
        w->dirs[w->ndirs++] = _strdup(rel);
    }
}
static int rel_order(const void *a, const void *b) { return strcmp(((const RomFile *)a)->rel, ((const RomFile *)b)->rel); }
static int str_order(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

typedef struct { FILE *f; const char *rel; int n; } IndexOut;
static int index_line(void *user, const char *name, size_t len, uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels,
                      const char *kind, uint64_t data, uint32_t size, uint32_t gobs) {
    (void)gobs;
    IndexOut *o = (IndexOut *)user;
    for (size_t i = 0; i < len; i++)   /* (a name a line cannot hold, or a path cannot: left out, as the index's writer does) */
        if ((unsigned char)name[i] < ' ' || name[i] == '/' || name[i] == '\\') return 0;
    fprintf(o->f, "%s\t%.*s\t%x\t%u\t%u\t%u\t%s\t%llu\t%u\n", o->rel, (int)len, name, fmt, w, h, levels, kind,
            (unsigned long long)data, size);
    o->n++;
    return 0;
}

/* The index of the RomFS's textures written to path (nx2/texture_index.py writes the same): 1, or 0 */
static int make_index(const char *romfs, const char *path) {
    const long long t0 = (long long)GetTickCount64();
    RomWalk w;
    memset(&w, 0, sizeof w);
    rom_walk(&w, romfs, "", 0);
    if (w.ndirs_walked > MAX_DIRS) hos_log_at(HOS_LOG_WARN, "texture packs: the RomFS has over %d folders: the rest are not indexed", MAX_DIRS);
    qsort(w.files, (size_t)w.nfiles, sizeof *w.files, rel_order);
    qsort(w.dirs, (size_t)w.ndirs, sizeof *w.dirs, str_order);
    char tmp[MAX_PATH];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "wb");
    int ok = f != NULL;
    IndexOut o = {f, NULL, 0};
    if (f) {
        fprintf(f, INDEX_HEAD "\n# made from this game folder's own RomFS by host/texture_packs.c: it stays on this PC, never share it\n");
        for (int i = 0; i < w.ndirs; i++) {
            char dir[MAX_PATH];
            snprintf(dir, sizeof dir, "%s%s%s", romfs, *w.dirs[i] ? "/" : "", w.dirs[i]);
            fprintf(f, "# dir\t%s\t%lld\n", w.dirs[i], mtime_of(dir));
        }
        fprintf(f, "# file\tname\tformat\twidth\theight\tlevels\tkind\toffset\tsize\n");
    }
    for (int i = 0; ok && i < w.nfiles; i++) {
        char file[MAX_PATH];
        snprintf(file, sizeof file, "%s/%s", romfs, w.files[i].rel);
        o.rel = w.files[i].rel;
        for (size_t want = 16384; want <= (64u << 20); want *= 4) {   /* (a header past the bytes read: more of it) */
            size_t n = 0;
            uint64_t total = 0;
            uint8_t *b = hos_zs_read_prefix(file, want, &n, &total);
            if (!b) break;
            if (!total) total = n;   /* (a frame that does not say its size: what was read) */
            const int r = n < want && n < total ? 1 : bntx_each(b, n, total, index_line, &o);
            free(b);
            if (r >= 0 || n < want) break;
        }
    }
    if (f) ok &= fclose(f) == 0;
    if (ok) {
        remove(path);
        ok = rename(tmp, path) == 0;
    }
    if (!ok) remove(tmp);
    hos_log("texture packs: the texture index made from your game: %d textures in %d files, %.1f s%s", o.n, w.nfiles,
            ((long long)GetTickCount64() - t0) / 1000.0, ok ? "" : " (it could not be written)");
    for (int i = 0; i < w.nfiles; i++) free(w.files[i].rel);
    for (int i = 0; i < w.ndirs; i++) free(w.dirs[i]);
    free(w.files), free(w.dirs);
    return ok;
}

/* The index read (cache_dir's texture_index.txt), made first when there is none or the RomFS's folders changed since: 1,
   or 0 with the reason logged */
static int read_index(const char *cache_dir) {
    char path[MAX_PATH], dir[MAX_PATH];
    snprintf(path, sizeof path, "%s" INDEX_NAME, cache_dir);
    fwd(path);
    const char *romfs = hos_romfs_dir ? hos_romfs_dir : ".";
    for (int attempt = 0; attempt < 2; attempt++) {
        free(ix_text), ix_text = NULL, nix = 0;
        size_t n = 0;
        ix_text = read_all(path, 256u << 20, &n);
        int current = ix_text && !strncmp(ix_text, INDEX_HEAD "\n", sizeof INDEX_HEAD);
        int dirs = 0;
        for (char *line = ix_text; current && line && *line == '#';) {   /* (the folders' times: one changed, the index is old) */
            char *next = strchr(line, '\n');
            if (!strncmp(line, "# dir\t", 6)) {
                char *tab = strchr(line + 6, '\t');
                if (!tab || (next && tab > next)) break;
                snprintf(dir, sizeof dir, "%s%s%.*s", romfs, tab > line + 6 ? "/" : "", (int)(tab - line - 6), line + 6);
                current &= mtime_of(dir) == atoll(tab + 1), dirs++;
            }
            line = next ? next + 1 : NULL;
        }
        if (current && dirs) break;
        if (attempt) {
            hos_log_at(HOS_LOG_WARN, "texture packs: no texture index could be made from the game's RomFS (%s): no texture is "
                       "replaced", romfs);
            return 0;
        }
        snprintf(dir, sizeof dir, "%s", cache_dir);
        const size_t dl = strlen(dir);
        if (dl && (dir[dl - 1] == '/' || dir[dl - 1] == '\\')) dir[dl - 1] = 0;
        CreateDirectoryA(dir, NULL);
        hos_log("texture packs: %s: making the texture index from your game, once (each texture file's header)",
                ix_text ? "the game's files changed" : "a texture pack is on for the first time");
        if (!make_index(romfs, path)) return 0;
    }
    int cap = 0;
    for (char *line = ix_text; line && *line;) {
        char *next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (*line != '#') {
            char *col[9];
            int k = 0;
            for (char *c = line; k < 9; k++) {
                col[k] = c;
                c = strchr(c, '\t');
                if (!c) {
                    k++;
                    break;
                }
                *c++ = 0;
            }
            if (k == 9 && *col[0] && *col[1]) {
                if (nix == cap) {
                    cap = cap ? cap * 2 : 32768;
                    Ix *more = (Ix *)realloc(ix, sizeof *ix * (size_t)cap);
                    if (!more) break;
                    ix = more;
                }
                ix[nix++] = (Ix){col[0], col[1], col[2], !strcmp(col[6], "2d"), (uint32_t)strtoul(col[3], NULL, 10),
                                 (uint32_t)strtoul(col[4], NULL, 10)};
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

static int pack_dirs;   /* (the packs' folders walked: MAX_DIRS) */
static void walk(const char *dir, const char *rel, int depth, const char *mod, int *pngs, int *used, int *refused) {
    if (depth > MAX_DEPTH || ++pack_dirs > MAX_DIRS) return;
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s/*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.' || npngs >= MAX_IMAGES) continue;   /* (., .., and hidden files) */
        char host[MAX_PATH], sub[MAX_PATH];
        if (snprintf(host, sizeof host, "%s/%s", dir, fd.cFileName) >= (int)sizeof host ||
            snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "/" : "", fd.cFileName) >= (int)sizeof sub) {
            if ((*refused)++ < 40)
                hos_log_at(HOS_LOG_WARN, "texture packs: %s: textures/%s/%s is not used: its path is too long", mod, rel, fd.cFileName);
            continue;
        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) walk(host, sub, depth + 1, mod, pngs, used, refused);
            continue;
        }
        const size_t sl = strlen(sub);
        /* (a PNG, or a KTX2 file: host/ktx2_decode.h) */
        const int ktx2 = sl >= 6 && !ci_cmp(sub + sl - 5, ".ktx2");
        if (!ktx2 && (sl < 5 || ci_cmp(sub + sl - 4, ".png"))) continue;
        npngs++, (*pngs)++;
        const char *const ext = ktx2 ? ".ktx2" : ".png";
        sub[sl - (ktx2 ? 5 : 4)] = 0;
        char why[300];
        const int k = resolve(sub, why, sizeof why);
        if (k < 0) {
            if ((*refused)++ < 40) hos_log_at(HOS_LOG_WARN, "texture packs: %s: textures/%s%s is not used: %s", mod, sub, ext, why);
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

static int nknown_sorted;   /* (the ones read, sorted by path and name; those added after are not looked for again) */
static int known_order(const void *a, const void *b) {
    const Known *x = (const Known *)a, *y = (const Known *)b;
    const int c = strcmp(x->path, y->path);
    return c ? c : strcmp(x->name, y->name);
}
static Known *known_find(const char *path, const char *name, uint64_t fsize, long long mtime) {
    Known key = {0};
    key.path = (char *)path, key.name = (char *)name;
    Known *k = (Known *)bsearch(&key, known, (size_t)nknown_sorted, sizeof *known, known_order);
    return k && k->fsize == fsize && k->mtime == mtime ? k : NULL;
}

static int by_file(const void *a, const void *b) {
    return strcmp(ix[*(const int *)a].file, ix[*(const int *)b].file);
}

/* ---- upscale recipes (host/modapi/recipes.c, ModRtUpscale): the runner's job, and its results as the mod's textures ---- */

#define UPSCALE_DIR "upscale"
#define UPSCALE_JOB "job.json"
#define UPSCALE_DONE "done.json"
#define UPSCALE_IN "in/"                 /* (the game's own pictures of the job's textures, for the runner to read) */
#define UPSCALE_SOURCES "in/sources.txt"  /* (which file each was made from: one made before is not made again) */
/* The most input pixels one job is given (its textures together: 2^28, 1 GB as RGBA8, 4 Gpx made at 4x): what the patterns
   match past it is left out, the log saying how many */
#define UPSCALE_MOST_PIXELS (1ull << 28)
#define UPSCALE_WAIT_MS (10u * 60u * 1000u)   /* (the renderer's decoder waited for at most, from the start) */

/* The renderer's CPU texture decoder (gpu/vk/vk_api.h mkwvk_texture_decode): host/rx_backend.c */
mkwvk_texture_decode_fn rx_texture_decoder(int *later);

/* The folder of a mod's upscale job: <cache_dir>upscale/<owner>__<name>/<key>/ (forward slashes, with the last) */
static void upscale_dir(const char *cache_dir, const char *id, uint64_t key, char *out, size_t cap) {
    char flat[160];   /* (an id is <owner>/<name> of a-z 0-9 . _ -: one folder) */
    const char *slash = strchr(id, '/');
    if (slash) snprintf(flat, sizeof flat, "%.*s__%s", (int)(slash - id), id, slash + 1);
    else snprintf(flat, sizeof flat, "%s", id);
    snprintf(out, cap, "%s" UPSCALE_DIR "/%s/%016llx/", cache_dir, flat, (unsigned long long)key);
    fwd(out);
}

/* Every folder of path made (path's last part a folder too when it ends in '/') */
static void make_dirs(const char *path) {
    char p[MAX_PATH];
    snprintf(p, sizeof p, "%s", path);
    for (char *c = p + 1; *c; c++)
        if (*c == '/') {
            *c = 0;
            CreateDirectoryA(p, NULL);
            *c = '/';
        }
}

/* The runner said its job of this key is done: done.json holds "key": "<key>" */
static int upscale_done(const char *dir, uint64_t key) {
    char path[MAX_PATH], want[64];
    snprintf(path, sizeof path, "%s" UPSCALE_DONE, dir);
    char *text = read_all(path, 1 << 16, NULL);
    snprintf(want, sizeof want, "\"%016llx\"", (unsigned long long)key);
    const int ok = text && strstr(text, "\"key\"") && strstr(text, want);
    free(text);
    return ok;
}

static void json_str(FILE *f, const char *s) {
    fputc('"', f);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') fputc('\\', f);
        if ((unsigned char)*s < ' ') fprintf(f, "\\u%04x", (unsigned char)*s);
        else fputc(*s, f);
    }
    fputc('"', f);
}

/* path written whole (path.new, then renamed over it) or not at all: 1, or 0 */
static int write_whole(const char *path, const void *b, size_t n) {
    char tmp[MAX_PATH];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return 0;
    int ok = fwrite(b, 1, n, f) == n;
    ok &= fclose(f) == 0;
    if (ok) {
        remove(path);
        ok = rename(tmp, path) == 0;
    }
    if (!ok) remove(tmp);
    return ok;
}

/* One texture of a job: the index's file, name, format and size; the file the game is served for it (its path, size and time:
   its line of in/sources.txt); and whether its picture is in in/ (1), or the decoder does not take its format (-1) */
typedef struct {
    char *file, *name, *format;
    uint32_t w, h;
    char path[MAX_PATH];
    uint64_t fsize;
    long long mtime;
    int in;
} UpTex;
/* A job, collected at the start (the index is let go then) and written by the upscale thread */
typedef struct {
    char dir[MAX_PATH];
    char *id, *url, *sha256, *format, *alpha;
    uint64_t key;
    int scale, tile, overlap;
    UpTex *t;
    int n, over_side, over_most;   /* (and the textures left out: made over 8192 a side, past UPSCALE_MOST_PIXELS) */
} UpJob;
static UpJob *up_jobs;
static int nup_jobs;
static HANDLE up_thread;

/* Mod id's recipe u: the textures of the player's index its patterns name (plain 2D only), in the index's order, kept for the
   upscale thread with the recipe. Those whose image would be over TEXTURE_PACK_MAX_SIDE a side (the game would not use it,
   so the runner does not make it) or past UPSCALE_MOST_PIXELS are left out. The job, or NULL */
static UpJob *upscale_collect(const char *dir, const char *id, const ModRtUpscale *u) {
    UpJob *more = (UpJob *)realloc(up_jobs, sizeof *up_jobs * (size_t)(nup_jobs + 1));
    if (!more) return NULL;
    up_jobs = more;
    UpJob *j = &up_jobs[nup_jobs];
    memset(j, 0, sizeof *j);
    snprintf(j->dir, sizeof j->dir, "%s", dir);
    j->id = _strdup(id), j->url = _strdup(u->url), j->sha256 = _strdup(u->sha256), j->format = _strdup(u->format);
    j->alpha = _strdup(u->alpha), j->key = u->key, j->scale = u->scale, j->tile = u->tile, j->overlap = u->overlap;
    unsigned long long px = 0;
    int cap = 0;
    for (int k = 0; k < nix; k++) {
        if (!ix[k].plain || !modrt_upscale_match(u, ix[k].file, ix[k].name)) continue;
        const unsigned long long n = (unsigned long long)ix[k].w * ix[k].h;
        if ((unsigned long long)ix[k].w * (unsigned)u->scale > TEXTURE_PACK_MAX_SIDE ||
            (unsigned long long)ix[k].h * (unsigned)u->scale > TEXTURE_PACK_MAX_SIDE) {
            j->over_side++;
            continue;
        }
        if (px + n > UPSCALE_MOST_PIXELS) {
            j->over_most++;
            continue;
        }
        if (j->n == cap) {
            cap = cap ? cap * 2 : 64;
            UpTex *t = (UpTex *)realloc(j->t, sizeof *t * (size_t)cap);
            if (!t) break;
            j->t = t;
        }
        UpTex *t = &j->t[j->n++];
        memset(t, 0, sizeof *t);
        t->file = _strdup(ix[k].file), t->name = _strdup(ix[k].name), t->format = _strdup(ix[k].format);
        t->w = ix[k].w, t->h = ix[k].h;
        px += n;
    }
    nup_jobs++;
    return j;
}

/* A texture's picture, under the job's folder: in/<file without .bntx.zs>/<name>.png */
static void upscale_in_rel(const UpTex *t, char *out, size_t cap) {
    const size_t fl = strlen(t->file);
    snprintf(out, cap, UPSCALE_IN "%.*s/%s.png", (int)(fl >= 8 ? fl - 8 : fl), t->file, t->name);
}
/* Its line of in/sources.txt: what its picture was made from */
static void upscale_source_line(const UpTex *t, char *out, size_t cap) {
    snprintf(out, cap, "%s\t%s\t%llu\t%lld\t%s", t->file, t->name, (unsigned long long)t->fsize, t->mtime, t->path);
}
static int str_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int up_by_file(const void *a, const void *b) {
    const UpTex *x = *(UpTex *const *)a, *y = *(UpTex *const *)b;
    return strcmp(x->path, y->path);
}

/* A BNTX's texture `name` as the decoder takes it: its format, size, blocks' height and data */
typedef struct { const char *name; uint32_t fmt, w, h, gobs; uint64_t data, size; int plain, found; } Level0;
static int find_level0(void *user, const char *name, size_t len, uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels,
                       const char *kind, uint64_t data, uint32_t size, uint32_t gobs) {
    (void)levels;
    Level0 *l = (Level0 *)user;
    if (len != strlen(l->name) || memcmp(name, l->name, len)) return 0;
    l->fmt = fmt, l->w = w, l->h = h, l->gobs = gobs, l->data = data, l->size = size, l->plain = !strcmp(kind, "2d"), l->found = 1;
    return 1;
}

/* The runner's job (the launcher's, assets/modding/docs/textures.md#upscale-recipes): the model, scale and settings, and each texture
   whose picture is in in/, with its format and size, the image to write for it under textures/ as a pack names it, its
   picture to read, and what it all comes to. Written whole or not at all, after the pictures: 1, or 0 */
static int upscale_job(const UpJob *j) {
    char path[MAX_PATH], tmp[MAX_PATH];
    snprintf(path, sizeof path, "%s" UPSCALE_JOB, j->dir);
    snprintf(tmp, sizeof tmp, "%s.new", path);
    make_dirs(j->dir);
    FILE *f = fopen(tmp, "wb");
    if (!f) return 0;
    int n = 0;
    unsigned long long in_px = 0;
    fprintf(f, "{\n  \"version\": 1,\n  \"key\": \"%016llx\",\n  \"mod\": ", (unsigned long long)j->key);
    json_str(f, j->id);
    fprintf(f, ",\n  \"model\": { \"url\": ");
    json_str(f, j->url);
    fprintf(f, ", \"sha256\": \"%s\", \"format\": \"%s\" },\n", j->sha256, j->format);
    fprintf(f, "  \"scale\": %d,\n  \"settings\": { \"tile\": %d, \"overlap\": %d, \"alpha\": \"%s\" },\n", j->scale, j->tile,
            j->overlap, j->alpha);
    fprintf(f, "  \"note\": \"made from this game folder's own RomFS: it and what is made from it stay on this PC\",\n");
    fprintf(f, "  \"textures\": [");
    for (int k = 0; k < j->n; k++) {
        const UpTex *t = &j->t[k];
        if (t->in != 1) continue;
        char out[MAX_PATH], in[MAX_PATH];
        const size_t fl = strlen(t->file);
        snprintf(out, sizeof out, "textures/%.*s/%s.png", (int)(fl >= 8 ? fl - 8 : fl), t->file, t->name);
        upscale_in_rel(t, in, sizeof in);
        fprintf(f, "%s\n    { \"file\": ", n ? "," : "");
        json_str(f, t->file);
        fprintf(f, ", \"name\": ");
        json_str(f, t->name);
        fprintf(f, ", \"format\": \"%s\", \"width\": %u, \"height\": %u, \"out\": ", t->format, t->w, t->h);
        json_str(f, out);
        fprintf(f, ", \"in\": ");
        json_str(f, in);
        fprintf(f, " }");
        in_px += (unsigned long long)t->w * t->h;
        n++;
    }
    fprintf(f, "%s],\n  \"count\": %d,\n  \"pixels_in\": %llu,\n  \"pixels_out\": %llu\n}\n", n ? "\n  " : "", n, in_px,
            in_px * (unsigned long long)j->scale * (unsigned long long)j->scale);
    int ok = fclose(f) == 0;
    if (ok) {
        remove(path);
        ok = rename(tmp, path) == 0;
    }
    if (!ok) remove(tmp);
    return ok;
}

/* A job's pictures, then its job.json (the upscale thread). Each texture's picture: level 0 of the texture in the file the game
   is served for it (hos_romfs_resolve: a mod's file in the game's place is what is upscaled), decoded by the renderer's
   mkwvk_texture_decode and written as an RGBA PNG, in/<file>/<name>.png. A picture whose line of in/sources.txt says it was
   made from the same file (path, size and time) is kept: a later start makes only what changed. Textures with no picture
   (a format the decoder does not take, a file that cannot be read) are left out of the job, which the runner then takes
   whole. With no decoder (the renderer did not load) nothing is written: the next start tries again */
static void upscale_inputs(UpJob *j) {
    const long long t0 = (long long)GetTickCount64();
    char path[MAX_PATH], line[3 * MAX_PATH], rel[MAX_PATH];
    snprintf(path, sizeof path, "%s" UPSCALE_SOURCES, j->dir);
    char *old = read_all(path, 64u << 20, NULL);
    char **lines = NULL;
    int nlines = 0, cap = 0;
    for (char *l = old; l && *l;) {   /* (the lines of the last start, sorted: looked up below) */
        char *next = strchr(l, '\n');
        if (next) *next++ = 0;
        if (*l && *l != '#') {
            if (nlines == cap) {
                cap = cap ? cap * 2 : 256;
                char **m = (char **)realloc(lines, sizeof *m * (size_t)cap);
                if (!m) break;
                lines = m;
            }
            lines[nlines++] = l;
        }
        l = next;
    }
    if (lines) qsort(lines, (size_t)nlines, sizeof *lines, str_cmp);
    UpTex **need = (UpTex **)malloc(sizeof *need * (size_t)(j->n ? j->n : 1));
    int nneed = 0, kept = 0, missing = 0, untaken = 0;
    for (int k = 0; need && k < j->n; k++) {
        UpTex *t = &j->t[k];
        if (!hos_romfs_resolve(t->file, t->path, sizeof t->path))
            snprintf(t->path, sizeof t->path, "%s/%s", hos_romfs_dir ? hos_romfs_dir : ".", t->file);
        fwd(t->path);
        if (!file_stat(t->path, &t->fsize, &t->mtime)) {
            missing++;
            continue;
        }
        upscale_source_line(t, line, sizeof line);
        upscale_in_rel(t, rel, sizeof rel);
        char png[MAX_PATH];
        snprintf(png, sizeof png, "%s%s", j->dir, rel);
        char untaken_line[sizeof line + 2];
        snprintf(untaken_line, sizeof untaken_line, "x\t%s", line);
        const char *key = line, *key_x = untaken_line;
        if (lines && bsearch(&key, lines, (size_t)nlines, sizeof *lines, str_cmp) &&
            GetFileAttributesA(png) != INVALID_FILE_ATTRIBUTES)
            t->in = 1, kept++;
        else if (lines && bsearch(&key_x, lines, (size_t)nlines, sizeof *lines, str_cmp))
            t->in = -1, untaken++;   /* (the decoder did not take it from this file before: not read again) */
        else
            need[nneed++] = t;
    }
    free(lines), free(old);
    mkwvk_texture_decode_fn decode = NULL;
    for (long long waited = 0; nneed && !decode; waited += 100) {   /* (the renderer is loaded by the window's thread) */
        int later = 0;
        decode = rx_texture_decoder(&later);
        if (decode || !later || waited >= UPSCALE_WAIT_MS) break;
        Sleep(100);
    }
    if (nneed && !decode) {
        hos_log_at(HOS_LOG_WARN, "texture packs: %s's upscale: the renderer's texture decoder is not there (the renderer did "
                   "not load): its job is not written, %d of its textures have no picture yet", j->id, nneed);
        free(need);
        return;
    }
    qsort(need, (size_t)nneed, sizeof *need, up_by_file);
    uint8_t *b = NULL;
    size_t bn = 0;
    char b_path[MAX_PATH] = "";
    int made = 0, unread = 0;
    for (int o = 0; o < nneed; o++) {
        UpTex *t = need[o];
        if (strcmp(t->path, b_path)) {
            free(b), b = NULL, bn = 0;
            snprintf(b_path, sizeof b_path, "%s", t->path);
            b = hos_zs_read(t->path, &bn, 1u << 30);
        }
        Level0 l = {t->name, 0, 0, 0, 0, 0, 0, 0, 0};
        if (b) bntx_each(b, bn, bn, find_level0, &l);
        if (!l.found || !l.plain || l.w != t->w || l.h != t->h) {   /* (a mod's file in the game's place, of another size) */
            if (unread++ < 8)
                hos_log_at(HOS_LOG_WARN, "texture packs: %s's upscale: %s has no plain 2D texture %s of %ux%u: it is left out",
                           j->id, t->path, t->name, t->w, t->h);
            continue;
        }
        uint8_t *rgba = (uint8_t *)malloc((size_t)t->w * t->h * 4);
        const int r = rgba ? decode(l.fmt, l.w, l.h, l.gobs, b + l.data, l.size, rgba) : -1;
        if (r != 1) {
            free(rgba);
            if (r == 0) t->in = -1, untaken++;
            else if (unread++ < 8)
                hos_log_at(HOS_LOG_WARN, "texture packs: %s's upscale: %s:%s (format %x) could not be decoded: it is left out",
                           j->id, t->file, t->name, l.fmt);
            continue;
        }
        size_t pn = 0;
        void *png = tdefl_write_image_to_png_file_in_memory_ex(rgba, (int)t->w, (int)t->h, 4, &pn, 3, MZ_FALSE);
        free(rgba);
        upscale_in_rel(t, rel, sizeof rel);
        char out[MAX_PATH];
        snprintf(out, sizeof out, "%s%s", j->dir, rel);
        make_dirs(out);
        if (png && write_whole(out, png, pn)) t->in = 1, made++;
        else if (unread++ < 8)
            hos_log_at(HOS_LOG_WARN, "texture packs: %s's upscale: %s could not be written: %s:%s is left out", j->id, out,
                       t->file, t->name);
        mz_free(png);
    }
    free(b);
    free(need);
    FILE *f = NULL;   /* (in/sources.txt: what each picture there now was made from) */
    snprintf(path, sizeof path, "%s" UPSCALE_SOURCES, j->dir);
    char tmp[MAX_PATH];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    make_dirs(path);
    int ok = (f = fopen(tmp, "wb")) != NULL;
    if (f) fprintf(f, "# file\tname\tserved file's size\tits time\tits path; x first: a format not taken (host/texture_packs.c: "
                   "made from your game, it stays here)\n");
    for (int k = 0; f && k < j->n; k++)
        if (j->t[k].in) {
            upscale_source_line(&j->t[k], line, sizeof line);
            ok &= fprintf(f, "%s%s\n", j->t[k].in < 0 ? "x\t" : "", line) > 0;
        }
    if (f) ok &= fclose(f) == 0;
    if (ok) {
        remove(path);
        ok = rename(tmp, path) == 0;
    }
    if (!ok) remove(tmp);
    int in = 0;
    for (int k = 0; k < j->n; k++) in += j->t[k].in == 1;
    if (!upscale_job(j)) {
        hos_log_at(HOS_LOG_WARN, "texture packs: %s's upscale: its job could not be written in %s", j->id, j->dir);
        return;
    }
    hos_log("texture packs: %s's upscale: its job is written for the launcher's runner (%s" UPSCALE_JOB "): %d textures, "
            "%d pictures made in %.1f s, %d kept from an earlier start%s", j->id, j->dir, in, made,
            ((long long)GetTickCount64() - t0) / 1000.0, kept, in < j->n ? " (the others are left out: below)" : "");
    if (untaken)
        hos_log("texture packs: %s's upscale: %d textures are left out: a format the decoder does not take (float, signed or "
                "16-bit: a pack's image cannot replace them either)", j->id, untaken);
    if (missing || unread)
        hos_log_at(HOS_LOG_WARN, "texture packs: %s's upscale: %d textures are left out: their files could not be read",
                   j->id, missing + unread);
}

static DWORD WINAPI upscale_main(void *arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);   /* (the game's start goes first) */
    for (int i = 0; i < nup_jobs; i++) {
        UpJob *j = &up_jobs[i];
        upscale_inputs(j);
        for (int k = 0; k < j->n; k++) free(j->t[k].file), free(j->t[k].name), free(j->t[k].format);
        free(j->t), free(j->id), free(j->url), free(j->sha256), free(j->format), free(j->alpha);
    }
    free(up_jobs), up_jobs = NULL, nup_jobs = 0;
    return 0;
}

int hos_texture_packs_upscale_wait(unsigned ms) {
    return !up_thread || WaitForSingleObject(up_thread, ms) == WAIT_OBJECT_0;
}

void hos_texture_packs_start(const char *game_dir, const char *cache_dir, const char *const *ids, int n) {
    enum { MOST = 64 };
    char (*roots)[MAX_PATH] = n > 0 ? (char (*)[MAX_PATH])malloc(sizeof *roots * MOST * 2) : NULL;   /* (and the upscales') */
    const char *mods[MOST];
    int own[MOST], up[MOST];   /* (each pack: its own textures folder; an upscale recipe, ModRtUpscale) */
    ModRtUpscale ups[MOST];
    int npacks = 0;
    for (int i = 0; roots && i < n && npacks < MOST; i++) {
        char root[MAX_PATH], tex[MAX_PATH];
        if (!ids[i] || !modrt_content_root(ids[i], PERMISSION, root, sizeof root)) continue;
        fwd(root);
        snprintf(tex, sizeof tex, "%s/textures", root);
        const DWORD at = GetFileAttributesA(tex);
        own[npacks] = at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY);
        up[npacks] = modrt_upscale_recipe(ids[i], &ups[npacks]);   /* (read before: host/mods.c) */
        if (!own[npacks] && !up[npacks]) {
            char recipe[MAX_PATH];   /* (a mod with a render-target recipe alone: host/modapi/recipes.c reads it) */
            snprintf(recipe, sizeof recipe, "%s/recipe.json", root);
            if (GetFileAttributesA(recipe) == INVALID_FILE_ATTRIBUTES)
                hos_log("texture packs: %s asks for " PERMISSION " but has no textures folder", ids[i]);
            continue;
        }
        snprintf(roots[npacks], MAX_PATH, "%s", tex);
        mods[npacks++] = ids[i];
    }
    (void)game_dir;
    if (!npacks || !read_index(cache_dir) || !(picks = (Pick *)calloc((size_t)nix, sizeof *picks))) {   /* (no pack: nothing read) */
        free(roots);
        free(ix), ix = NULL, nix = 0;
        free(ix_text), ix_text = NULL;
        return;
    }
    for (int p = 0; p < npacks; p++) {
        int pngs = 0, used = 0, refused = 0;
        if (up[p]) {   /* (an upscale recipe: its runner's images first, so the mod's own textures win over them) */
            char dir[MAX_PATH], tex[MAX_PATH];
            upscale_dir(cache_dir, mods[p], ups[p].key, dir, sizeof dir);
            snprintf(tex, sizeof tex, "%stextures", dir);
            const DWORD at = GetFileAttributesA(tex);
            if (upscale_done(dir, ups[p].key) && at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY)) {
                walk(tex, "", 0, mods[p], &pngs, &used, &refused);
                hos_log("texture packs: %s's upscale (job %016llx): %d images, %d name a texture of the game", mods[p],
                        (unsigned long long)ups[p].key, pngs, used);
                pngs = used = 0;
            } else {   /* (its job: the pictures and job.json written by the upscale thread, below) */
                const UpJob *j = upscale_collect(dir, mods[p], &ups[p]);
                if (!j) hos_log_at(HOS_LOG_WARN, "texture packs: %s's upscale: out of memory for its job", mods[p]);
                else hos_log("texture packs: %s's upscale is not made on this PC yet: the launcher's runner makes it (%d textures, "
                             "%dx; its job, written once their pictures are: %s" UPSCALE_JOB "), the game's own are drawn until "
                             "then", mods[p], j->n, ups[p].scale, dir);
                if (j && (j->over_side || j->over_most))
                    hos_log("texture packs: %s's upscale: %d of the textures it names are left out: %d would be made over %u a side "
                            "(the game would not use the image), %d are past the job's %llu million pixels", mods[p],
                            j->over_side + j->over_most, j->over_side, TEXTURE_PACK_MAX_SIDE, j->over_most,
                            UPSCALE_MOST_PIXELS / 1000000ull);
            }
        }
        if (!own[p]) continue;
        walk(roots[p], "", 0, mods[p], &pngs, &used, &refused);
        hos_log("texture packs: %s: %d images, %d name a texture of the game%s", mods[p], pngs, used,
                refused ? " (the others are not used: the lines above say why)" : "");
    }
    free(roots);
    /* (the upscale jobs' pictures: read, decoded and written on a thread of their own, off the game's start; nothing without a
       recipe whose job is not done) */
    if (nup_jobs && !(up_thread = CreateThread(NULL, 0, upscale_main, NULL, 0, NULL)))
        hos_log_at(HOS_LOG_WARN, "texture packs: the upscale jobs' thread could not start: their jobs are not written");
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
    if (known) qsort(known, (size_t)nknown, sizeof *known, known_order);
    nknown_sorted = nknown;
    uint8_t *b = NULL;
    size_t bn = 0;
    char b_path[MAX_PATH] = "";
    int from_cache = 0, missing = 0;
    for (int o = 0; o < norder; o++) {
        const Ix *e = &ix[order[o]];
        char path[MAX_PATH];
        if (!hos_romfs_resolve(e->file, path, sizeof path)) snprintf(path, sizeof path, "%s/%s", hos_romfs_dir ? hos_romfs_dir : ".", e->file);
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
    free(known), known = NULL, nknown = cap_known = nknown_sorted = 0;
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
    const size_t il = strlen(repl[i].image);
    const int ktx2 = il >= 5 && !ci_cmp(repl[i].image + il - 5, ".ktx2");
    uint8_t *px = !file ? NULL
                : ktx2  ? ktx2_decode_rgba((const uint8_t *)file, n, max_side, w, h, why, sizeof why)
                        : png_decode_rgba((const uint8_t *)file, n, max_side, w, h, why, sizeof why);
    free(file);
    if (!px) hos_log_at(HOS_LOG_WARN, "texture packs: %s: %s: %s (the game's own texture is drawn)", repl[i].mod, repl[i].image, why);
    return px;
}

void hos_texture_replacement_free(void *pixels) { free(pixels); }
