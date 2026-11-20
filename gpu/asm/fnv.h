/* FNV-1a 64 over byte buffers, in both modules (gpu/asm/fnv.S; tests/test_asm_fnv.py). C and C++ */
#ifndef LSASM_FNV_H
#define LSASM_FNV_H
#include <stddef.h>
#include <stdint.h>
#include "lsasm.h"

#define LSASM_FNV1A64_BASIS 0xcbf29ce484222325ull   /* (FNV-1a 64's offset basis: the usual first h) */

#ifdef __cplusplus
extern "C" {
#endif
/* FNV-1a 64 over n bytes from h: h = (h ^ byte) * 0x100000001b3 */
LSASM_ABI uint64_t lsasm_fnv1a64(const void* p, size_t n, uint64_t h);
/* The same over 8-byte little-endian words while 8 bytes remain, then over the bytes left (not FNV-1a's bytes: another hash) */
LSASM_ABI uint64_t lsasm_fnv1a64_words(const void* p, size_t n, uint64_t h);
#ifdef __cplusplus
}
#endif
#endif
