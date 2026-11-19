/* (longshot) The game's files for the host's own readers: host/oot_romfs.h */
#include "oot_romfs.h"
#include <stdio.h>
#include <stdlib.h>
#include "zstd.h"   /* (third_party/zstd: nx2/build.py's ZSTD_HOST) */

extern const char *hos_romfs_dir;   /* (host/nn_fs.c) */
int hos_mods_romfs(const char *rel, char *out, size_t cap);   /* (host/mods.c) */
int heart_sarc_find(const uint8_t *d, size_t n, const char *name, size_t *start, size_t *end);   /* (host/oot_heart_containers.c) */

uint8_t *romfs_read_path(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");   /* (a UTF-8 path: the game's code page is UTF-8, tests/test_utf8_paths.py) */
    if (!f) return NULL;
    uint8_t *d = NULL;
    long len = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    if (len > 0 && len < (1L << 30) && !fseek(f, 0, SEEK_SET) && (d = malloc((size_t)len)) && fread(d, 1, (size_t)len, f) != (size_t)len)
        free(d), d = NULL;
    fclose(f);
    *n = d ? (size_t)len : 0;
    return d;
}

static int romfs_host_path(const char *rel, char *path, size_t cap) {
    if (hos_mods_romfs(rel, path, cap)) return 1;
    return hos_romfs_dir && (size_t)snprintf(path, cap, "%s/%s", hos_romfs_dir, rel) < cap;
}

uint8_t *romfs_read(const char *rel, size_t *n) {
    char path[1024];
    return romfs_host_path(rel, path, sizeof path) ? romfs_read_path(path, n) : NULL;
}

int romfs_exists(const char *rel) {
    char path[1024];
    FILE *f = romfs_host_path(rel, path, sizeof path) ? fopen(path, "rb") : NULL;
    if (f) fclose(f);
    return f != NULL;
}

uint8_t *romfs_unzstd(const uint8_t *src, size_t n, const struct ZSTD_DDict_s *ddict, size_t *out_n) {
    const unsigned long long size = ZSTD_getFrameContentSize(src, n);
    if (size == ZSTD_CONTENTSIZE_UNKNOWN || size == ZSTD_CONTENTSIZE_ERROR || size == 0 || size > (1ull << 30)) return NULL;
    uint8_t *out = malloc((size_t)size);
    ZSTD_DCtx *dctx = out ? ZSTD_createDCtx() : NULL;
    const size_t got = dctx ? (ddict ? ZSTD_decompress_usingDDict(dctx, out, (size_t)size, src, n, ddict)
                                     : ZSTD_decompressDCtx(dctx, out, (size_t)size, src, n)) : 0;
    if (dctx) ZSTD_freeDCtx(dctx);
    if (!dctx || ZSTD_isError(got) || got != size) {
        free(out);
        return NULL;
    }
    *out_n = (size_t)size;
    return out;
}

struct ZSTD_DDict_s *romfs_dict(const char *name) {
    size_t n = 0, packed_n = 0, s = 0, e = 0;
    uint8_t *file = romfs_read("Pack/ZsDic.pack.zs", &n), *pack = file ? romfs_unzstd(file, n, NULL, &packed_n) : NULL;
    free(file);
    ZSTD_DDict *dd = pack && heart_sarc_find(pack, packed_n, name, &s, &e) ? ZSTD_createDDict(pack + s, e - s) : NULL;
    free(pack);
    return dd;
}
