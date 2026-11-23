/* The synthetic game's host: host/romfs.c's one call into host/zs.c (which needs the game's host around it), the same
   as host/zs.c's: a zstd-stored file of the .nup decoded at its open, by third_party/zstd's decoder (the compile builds
   it into every game, and gives a file of this name its headers). */
#include <stddef.h>
#include "zstd.h"

size_t hos_zs_frame(void *dst, size_t cap, const void *src, size_t n) {
    const size_t got = ZSTD_decompress(dst, cap, src, n);
    return ZSTD_isError(got) ? (size_t)-1 : got;
}
