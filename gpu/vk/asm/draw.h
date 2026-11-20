/* A draw's state compares in the Vulkan back end (gpu/vk/asm/draw.S; tests/test_asm_draw.py): gpu/vk/vk_draw.cpp's checks
   of a draw's inputs against the draw before's. C and C++ */
#ifndef LSASM_DRAW_H
#define LSASM_DRAW_H
#include <stddef.h>
#include <stdint.h>
#include "../../asm/lsasm.h"

#ifdef __cplusplus
extern "C" {
#endif
/* 1 when the n bytes at a and b are the same (memcmp's 0), 0 otherwise */
LSASM_ABI int lsasm_same_bytes(const void* a, const void* b, size_t n);
/* 1 when a[i] == b[i] for every i < n, compared as floats (-0 equals 0; a NaN equals nothing), 0 otherwise */
LSASM_ABI int lsasm_same_f32(const float* a, const float* b, size_t n);
/* Bit i set where a[k][i] != b[k][i] for any k of the four, for i < n (at most 64) */
LSASM_ABI uint64_t lsasm_diff_mask64x4(const uint64_t* const a[4], const uint64_t* const b[4], size_t n);
/* vk_draw.cpp vertex_set_same's 16 streams (its stamp and on are the caller's): 1 when every used stream (address not 0,
   not the 16th) has the kept address, stride and size (0 kept as 1), and every other one has address and stride 0 kept */
LSASM_ABI int lsasm_vertex_set_same(const uint64_t addr[16], const uint64_t size[16], const uint32_t stride[16],
                                    const uint64_t caddr[16], const uint64_t csize[16], const uint32_t cstride[16]);
#ifdef __cplusplus
}
#endif
#endif
