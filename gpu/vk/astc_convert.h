// (longshot) The one-pass ASTC to BC3 converter's interface (host_shaders/astc_decoder.comp built with ASTC_TO_BC3, and
// host_shaders/bc3_encoder.comp for an image region): its push constants and the tile a workgroup takes. Shared by the
// renderer and tests/astc_decoder_gpu.cpp. Plain code, no Vulkan.
#pragma once

#include <cstdint>

namespace mkwvk::astc_convert {

/// The converter's push constants, in the order of the shader's block: the decoder's eleven (vk_texture.cpp's AstcPush), then its own
struct Push {
    uint32_t block_dims[2], layer_stride, block_size, x_shift, block_height, block_height_mask, native_tiling;
    uint32_t blocks_x, blocks_y;
    uint32_t srgb;
    uint32_t width, height;   // the level in texels: the decode is clipped there, and the encode repeats its last column and row
    uint32_t tile_w, tile_h;  // ASTC blocks a workgroup's tile spans: tile_of(...).gx, .gy
    uint32_t out_offset;      // where the level's (first layer's) BC3 blocks start in the output buffer, in 16-byte blocks
    uint32_t mode;            // kBc3, or one of the fixture's two
};
static_assert(sizeof(Push) == 68);   // (Vulkan guarantees 128 bytes of push constants)
/// Push::mode. The renderer uses kBc3 only; the others are the fixture's (tests/astc_decoder_gpu.cpp)
constexpr uint32_t kBc3 = 0;
constexpr uint32_t kTexels = 1;      // each BC block's 16 texels as the encode half reads them (four 16-byte words a block), not encoded
constexpr uint32_t kFromTexels = 2;  // the tile filled from RGBA8 texels in the input buffer (w x h a layer), not decoded, then encoded

/// bc3_encoder.comp's push constants: the region (width x height texels from src_x, src_y, layers from src_layer) of the source
/// image to BC3, into the output buffer from out_offset 16-byte blocks; dispatch ceil(columns / 8) x ceil(rows / 8) x layers
struct ImagePush {
    int32_t src_x, src_y;
    uint32_t src_layer, width, height, out_offset;
};
static_assert(sizeof(ImagePush) == 24);

/// bc3_encoder.comp built with BC3_FROM_TEXELS (the two-step route's encode, RX_VK_ASTC_BC_SPLIT): a level's texels (width x height
/// a layer, packed RGBA8 words from in_offset words: what astc_decoder.comp built with ASTC_TO_TEXELS stored, at its Push::out_offset)
/// to BC3 blocks from out_offset 16-byte blocks; dispatch ceil(columns / 8) x ceil(rows / 8) x layers
struct TexelsPush {
    uint32_t in_offset, width, height, out_offset;
};
static_assert(sizeof(TexelsPush) == 16 && sizeof(TexelsPush) <= sizeof(Push));   // (the converter's layout holds it)

constexpr uint32_t kLanes = 64;         // the converter's workgroup
constexpr uint32_t kTileSmall = 1600;   // texels of the small class's tile (specialization constant 0): footprints of 25 texels or fewer
constexpr uint32_t kTileLarge = 2560;   // and of the others
/// The shader's own shared memory beside the tile: the decoder's s_buf, 16 x 65 words
constexpr uint32_t kDecoderShared = 16 * 65 * 4;

/// A workgroup's tile: gx x gy ASTC blocks (gx * gy decode lanes), cap the class's tile size (the pipeline to use)
struct Tile {
    uint32_t gx = 0, gy = 0, cap = 0;
};

/// The rule the table below holds: among the tiles of at most kLanes ASTC blocks whose texel sides are whole BC blocks, fit the
/// class's cap and are within 2:1, the most blocks; then the fewest encode rounds; then the squarer; then the narrower
constexpr Tile tile_rule(uint32_t bw, uint32_t bh) {
    Tile best{};
    const uint32_t cap = bw * bh <= 25 ? kTileSmall : kTileLarge;
    long best_key[4] = {-1, 0, 0, 0};
    for (uint32_t gx = 1; gx <= kLanes; gx++)
        for (uint32_t gy = 1; gx * gy <= kLanes; gy++) {
            const uint32_t w = gx * bw, h = gy * bh;
            if (w % 4 || h % 4 || w * h > cap || w > 2 * h || h > 2 * w) continue;
            const uint32_t blocks = (w / 4) * (h / 4);
            const long key[4] = {(long)(gx * gy), -(long)((blocks + kLanes - 1) / kLanes), -(long)(w > h ? w - h : h - w), -(long)w};
            bool better = false;
            for (int i = 0; i < 4; i++) {
                if (key[i] != best_key[i]) {
                    better = key[i] > best_key[i];
                    break;
                }
            }
            if (better) {
                for (int i = 0; i < 4; i++) best_key[i] = key[i];
                best = {gx, gy, cap};
            }
        }
    return best;
}

/// The tile of an ASTC footprint (bw x bh texels a block); {0, 0, 0} for one ASTC has not
constexpr Tile tile_of(uint32_t bw, uint32_t bh) {
    struct Row { uint8_t bw, bh, gx, gy; };
    constexpr Row kTiles[14] = {
        {4, 4, 8, 8}, {5, 4, 8, 8}, {5, 5, 8, 8}, {6, 5, 8, 8}, {6, 6, 8, 8}, {8, 5, 8, 8}, {8, 6, 5, 10},
        {8, 8, 5, 8}, {10, 5, 4, 12}, {10, 6, 4, 10}, {10, 8, 4, 8}, {10, 10, 4, 6}, {12, 10, 5, 4}, {12, 12, 4, 4},
    };
    for (const Row& r : kTiles)
        if (r.bw == bw && r.bh == bh) return {r.gx, r.gy, bw * bh <= 25 ? kTileSmall : kTileLarge};
    return {};
}

constexpr bool tiles_hold() {
    constexpr uint32_t kFootprints[14][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6},
                                             {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};
    for (const auto& f : kFootprints) {
        const Tile t = tile_of(f[0], f[1]), r = tile_rule(f[0], f[1]);
        if (t.gx != r.gx || t.gy != r.gy || t.cap != r.cap || !t.gx) return false;
        if ((t.gx * f[0]) % 4 || (t.gy * f[1]) % 4 || t.gx * t.gy > kLanes || t.gx * f[0] * t.gy * f[1] > t.cap) return false;
        // (every Vulkan device gives a workgroup 16,384 bytes of shared memory)
        if (t.cap * 4 + kDecoderShared > 16384) return false;
    }
    return true;
}
static_assert(tiles_hold(), "the tile table is the rule, every tile is whole BC blocks and fits the guaranteed shared memory");

}  // namespace mkwvk::astc_convert
