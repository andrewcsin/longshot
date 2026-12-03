/* The GPU-visible ranges' sort (host/asm/ranges.S): host/nvdrv.c hos_gpu_guest_ranges' sort by start. C and C++ */
#ifndef HOST_ASM_RANGES_H
#define HOST_ASM_RANGES_H

#include <stddef.h>
#include <stdint.h>
#include "../../gpu/asm/lsasm.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The n [lo, hi] pairs sorted by lo, ascending (unsigned), stable (equal ones keep their order); tmp: room for n pairs */
LSASM_ABI void lsasm_sort_ranges(uint64_t (*ranges)[2], uint64_t (*tmp)[2], size_t n);

#ifdef __cplusplus
}
#endif
#endif
