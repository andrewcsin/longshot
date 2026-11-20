/* longshot_ts: the game's TypeScript compiler (host/ts/src/lib.rs): oxc 0.157.0's parser, transformer and code generator,
   a static library linked into the game (scripts/longshot_ts.py builds it; nx2/build.py links it when it is there and
   defines LONGSHOT_TS). host/modapi/ts.c is its one caller. Thread-safe: each call has its own state. */
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Compiles one module, src[0..len) (UTF-8, no NUL), named filename (its path in the mod's folder, "src/main.ts": the
   source map's "sources" and the errors name it). is_tsx: TSX (also when filename ends in .tsx). TypeScript when filename
   ends in .ts, .mts, .cts or .tsx, else JavaScript; a module either way.
   1: *out the JavaScript (*out_len bytes, a NUL after them), and when map is not NULL *map its source map's JSON
   (*map_len bytes). 0: *err "<filename>:<line>:<col>: <message>" (or "<filename>: <message>"), and the others NULL.
   Every pointer returned is freed with lsts_free. out, out_len, map_len and err may be NULL when not wanted */
int lsts_transform(const char *src, size_t len, const char *filename, int is_tsx, char **out, size_t *out_len,
                   char **map, size_t *map_len, char **err);

/* frees what lsts_transform returned (NULL: nothing) */
void lsts_free(char *p);

/* the compiler and its options, a static string ("longshot_ts 1 (oxc 0.157.0; ...)"): part of the cache's key */
const char *lsts_version(void);

#ifdef __cplusplus
}
#endif
