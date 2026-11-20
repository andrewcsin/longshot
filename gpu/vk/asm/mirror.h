/* A mirror sync's walk over the page write generations, in the Vulkan back end (gpu/vk/asm/mirror.S;
   tests/test_asm_mirror.py). C and C++ */
#ifndef LSASM_MIRROR_H
#define LSASM_MIRROR_H
#include <stdint.h>
#include "../../asm/lsasm.h"

#ifdef __cplusplus
extern "C" {
#endif
/* The first page in [page, end) written after synced, or end, over gpu/vk/vk_memory.cpp's tables (512 pages a region,
   65536 a chunk): a region whose region_gen is synced or older is passed over whole; a page's generation is the larger of
   its chunk's entry (0 with no chunk) and its region's region_full. Reads no entry past the region and page ends */
LSASM_ABI uint64_t lsasm_mirror_next(const uint64_t* region_gen, const uint64_t* region_full, uint64_t* const* chunks,
                                     uint64_t page, uint64_t end, uint64_t synced);
#ifdef __cplusplus
}
#endif
#endif
