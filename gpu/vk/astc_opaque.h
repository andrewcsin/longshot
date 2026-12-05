// (longshot) Whether a texture's ASTC blocks are all opaque, read from their colour endpoints without decoding their texels
// (texdecode::astc_block_opaque): a big ASTC texture kept as BC whose blocks all are can be BC1 (4 bits a texel) rather than
// BC3 (8), half the VRAM, its alpha being 255 everywhere (vk_texture.cpp, RX_VK_ASTC_BC1). tests/test_astc_opaque.py
//
// A block counts as opaque only when every texel's alpha decodes to 255 whatever its weights: an LDR void extent of alpha 255,
// or every partition's two endpoint alphas at 255. An error block and an HDR mode count as not opaque.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "texdecode/texdecode.h"

namespace astc_opaque {

/// All 16 bytes zero: no block an encoder writes (a reserved mode), the padding of a layout between its levels and layers
inline bool block_zero(const uint8_t* b) {
    uint64_t lo, hi;
    std::memcpy(&lo, b, 8);
    std::memcpy(&hi, b + 8, 8);
    return (lo | hi) == 0;
}

/// `bytes` of a texture's storage, whole blocks of footprint bw x bh (16 bytes each) and the zero padding between them: no
/// block that is not opaque (`any` set where one opaque was seen). Stops at the first that is not. A part of a storage, read
/// on its own (vk_texture.cpp reads a large one on several threads)
inline bool blocks_scan(const uint8_t* p, size_t bytes, uint32_t bw, uint32_t bh, bool& any) {
    for (size_t at = 0; at + 16 <= bytes; at += 16) {
        if (block_zero(p + at)) continue;
        if (!mkwvk::texdecode::astc_block_opaque(p + at, bw, bh)) return false;
        any = true;
    }
    return true;
}

/// The whole of a storage: every block opaque, and one at least
inline bool blocks_opaque(const uint8_t* p, size_t bytes, uint32_t bw, uint32_t bh) {
    bool any = false;
    return blocks_scan(p, bytes, bw, bh, any) && any;
}

} // namespace astc_opaque
