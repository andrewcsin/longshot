/* CRC-32 of byte buffers, in both modules (gpu/asm/crc32.S; tests/test_asm_crc32.py). C and C++ */
#ifndef LSASM_CRC32_H
#define LSASM_CRC32_H
#include <stddef.h>
#include <stdint.h>
#include "lsasm.h"

#ifdef __cplusplus
extern "C" {
#endif
/* CRC-32's reflected update (0xEDB88320) over n bytes from c, without the inversions: the standard CRC-32 of a buffer is
   lsasm_crc32(p, n, 0xFFFFFFFF) ^ 0xFFFFFFFF */
LSASM_ABI uint32_t lsasm_crc32(const void* p, size_t n, uint32_t c);
#ifdef __cplusplus
}
#endif
#endif
