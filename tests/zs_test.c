/* host/zs.c's streamed read of a .zs file the .nup wraps in a zstd frame of its own: unwrapped as it streams (nothing of
   it decoded whole in memory), the same bytes as the whole read. Built and run by rust/crates/game-files (romfs.rs,
   the_host_streams_a_wrapped_zs) with host/romfs.c and the vendored zstd decoder, on the synthetic .nup's index.

       zs_test <index> */
#include "../host/romfs.h"
#include "../host/romfs_index.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zstd.h"

const char *hos_romfs_dir = "/no/such/romfs";
HosRomfsIndex *hos_romfs_index;
void hos_log(const char *fmt, ...);
void hos_log(const char *fmt, ...) { (void)fmt; }
int MoveFileExA(const char *from, const char *to, unsigned flags);
int MoveFileExA(const char *from, const char *to, unsigned flags) { (void)from, (void)to, (void)flags; return 0; }   /* (hos_zs_write's: not called) */
int hos_zs_romfs_stream(const char *rel, int (*fn)(void *arg, const uint8_t *piece, size_t n), void *arg);

typedef struct { uint8_t *b; size_t n; uint64_t most_decoded; } Got;
static int take(void *arg, const uint8_t *piece, size_t n) {
    Got *g = (Got *)arg;
    g->b = (uint8_t *)realloc(g->b, g->n + n);
    memcpy(g->b + g->n, piece, n);
    g->n += n;
    const uint64_t now = hos_romfs_decoded_bytes();
    if (now > g->most_decoded) g->most_decoded = now;
    return 1;
}

int main(int argc, char **argv) {
    char why[512];
    if (argc != 2 || !(hos_romfs_index = hos_romfs_index_open(argv[1], why, sizeof why))) return 2;
    Got g = {NULL, 0, 0};
    if (!hos_zs_romfs_stream("Pack/Wrapped.zs", take, &g)) { fprintf(stderr, "FAIL streamed\n"); return 1; }
    if (g.most_decoded) { fprintf(stderr, "FAIL the wrapped file decoded whole (%llu bytes)\n", (unsigned long long)g.most_decoded); return 1; }
    /* (the whole read: the .nup's frame unwrapped by romfs.c, the file's own frame decoded here) */
    size_t zn = 0, n = 0;
    uint8_t *z = hos_romfs_read("Pack/Wrapped.zs", &zn, 1u << 30), *whole = (uint8_t *)malloc(g.n + 1);
    ZSTD_DCtx *ctx = ZSTD_createDCtx();
    ZSTD_inBuffer ib = {z, zn, 0};
    ZSTD_outBuffer ob = {whole, g.n + 1, 0};
    const size_t r = z ? ZSTD_decompressStream(ctx, &ob, &ib) : 1;
    n = ob.pos;
    if (r || n != g.n || memcmp(whole, g.b, n)) { fprintf(stderr, "FAIL not the whole read's bytes\n"); return 1; }
    printf("ok %zu bytes\n", n);
    return 0;
}
