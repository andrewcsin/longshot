// (longshot) A texture of the game's BNTX files, level 0, made RGBA8 on the CPU: the upscale runner's input picture
// (host/texture_packs.c writes it for an upscale recipe's job, assets/modding/docs/textures.md#upscale-recipes). Looked up by name
// (mkwvk_texture_decode, gpu/vk/vk_api.h): it needs no Vulkan and no mkwvk_init, and runs on the caller's thread.
//
// Nothing here is new decoding: the Switch 2's block-linear layout is suyu's UnswizzleTexture (video_core/textures/
// decoders.cpp, with the Switch 2 GOB swizzle, as unswizzle_upload in vk_texture.cpp), ASTC is suyu's DecompressSerial (the
// renderer's own CPU path, astc_on_cpu) and BC1 to BC5 and BC7 are bcdec's (third_party/bcdec). The values are as stored: no
// colour space conversion, so an sRGB texture's picture holds its bytes, as a pack's image for it would.
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "vk_api.h"
#include "video_core/textures/astc.h"
#include "video_core/textures/decoders.h"

#define BCDEC_IMPLEMENTATION
#define BCDEC_STATIC
/* (bcdec is vendored unmodified: its static BC6H functions go unused here, since BC6H is refused) */
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "../../third_party/bcdec/bcdec.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace {

enum Kind { NONE, PLAIN, BC1, BC2, BC3, BC4, BC5, BC7, ASTC };
struct Form {
    Kind kind = NONE;
    uint32_t bw = 1, bh = 1, bpb = 0;   // (a block's pixels across and down, its bytes)
    bool bgra = false;                  // (PLAIN: B8G8R8A8)
};

// nn::gfx's image formats as the BRTI has them: channels << 8 | type (1 unorm, 6 unorm sRGB; signed, integer and float types
// are not taken: a pack's image cannot stand for them either, assets/modding/docs/textures.md)
Form form_of(uint32_t format) {
    const uint32_t channels = format >> 8, type = format & 0xFF;
    if (type != 1 && type != 6) return {};
    switch (channels) {
    case 0x02: return {PLAIN, 1, 1, 1};          // R8
    case 0x09: return {PLAIN, 1, 1, 2};          // R8G8
    case 0x0B: return {PLAIN, 1, 1, 4};          // R8G8B8A8
    case 0x0C: return {PLAIN, 1, 1, 4, true};    // B8G8R8A8
    case 0x1A: return {BC1, 4, 4, 8};
    case 0x1B: return {BC2, 4, 4, 16};
    case 0x1C: return {BC3, 4, 4, 16};
    case 0x1D: return {BC4, 4, 4, 8};
    case 0x1E: return {BC5, 4, 4, 16};
    case 0x20: return {BC7, 4, 4, 16};
    default: break;
    }
    if (channels >= 0x2D && channels <= 0x3A) {   // ASTC 4x4 to 12x12, in nn::gfx's order
        static const uint8_t sizes[14][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6},
                                             {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};
        const uint8_t* s = sizes[channels - 0x2D];
        return {ASTC, s[0], s[1], 16};
    }
    return {};
}

}  // namespace

extern "C"
#ifdef _WIN32
__declspec(dllexport)
#else
__attribute__((visibility("default")))
#endif
int mkwvk_texture_decode(uint32_t format, uint32_t width, uint32_t height, uint32_t block_height_log2, const void* data,
                         uint64_t size, uint8_t* rgba) {
    const Form f = form_of(format);
    if (f.kind == NONE) return 0;
    if (!data || !rgba || !width || !height || width > 16384 || height > 16384 || block_height_log2 > 5) return -1;
    // (the level's bytes in the block-linear layout: whole GOBs (64 bytes x 8 rows) across, whole blocks of 2^bh GOBs down)
    const uint64_t cols = (width + f.bw - 1) / f.bw, rows = (height + f.bh - 1) / f.bh;
    const uint64_t gobs_x = (cols * f.bpb + 63) / 64, block_rows = 8ull << block_height_log2;
    const uint64_t need = gobs_x * (512ull << block_height_log2) * ((rows + block_rows - 1) / block_rows);
    if (size < need) return -1;
    std::vector<uint8_t> linear;
    try {
        linear.resize((size_t)(cols * rows * f.bpb));
    } catch (...) {
        return -1;
    }
    Tegra::Texture::UnswizzleTexture(std::span<uint8_t>(linear), std::span<const uint8_t>((const uint8_t*)data, (size_t)need),
                                     f.bpb, (uint32_t)cols, (uint32_t)rows, 1, block_height_log2, 0, 0);
    if (f.kind == ASTC) {
        Tegra::Texture::ASTC::DecompressSerial(std::span<const uint8_t>(linear), width, height, 1, f.bw, f.bh,
                                               std::span<uint8_t>(rgba, (size_t)width * height * 4));
        return 1;
    }
    if (f.kind == PLAIN) {
        for (uint64_t i = 0, n = (uint64_t)width * height; i < n; i++) {
            const uint8_t* s = &linear[i * f.bpb];
            uint8_t* d = rgba + i * 4;
            if (f.bpb == 1) d[0] = d[1] = d[2] = s[0], d[3] = 255;
            else if (f.bpb == 2) d[0] = s[0], d[1] = s[1], d[2] = 0, d[3] = 255;
            else if (f.bgra) d[0] = s[2], d[1] = s[1], d[2] = s[0], d[3] = s[3];
            else std::memcpy(d, s, 4);
        }
        return 1;
    }
    // (BC: each 4x4 block decoded, then what of it lies inside the texture copied)
    uint8_t px[4 * 4 * 4];
    for (uint64_t by = 0; by < rows; by++)
        for (uint64_t bx = 0; bx < cols; bx++) {
            const uint8_t* b = &linear[(by * cols + bx) * f.bpb];
            switch (f.kind) {
            case BC1: bcdec_bc1(b, px, 16); break;
            case BC2: bcdec_bc2(b, px, 16); break;
            case BC3: bcdec_bc3(b, px, 16); break;
            case BC7: bcdec_bc7(b, px, 16); break;
            case BC4: {   // (one channel: grey, opaque)
                uint8_t r[16];
                bcdec_bc4(b, r, 4);
                for (int i = 0; i < 16; i++) px[i * 4] = px[i * 4 + 1] = px[i * 4 + 2] = r[i], px[i * 4 + 3] = 255;
                break;
            }
            case BC5: {   // (two: red and green, blue 0, opaque)
                uint8_t rg[32];
                bcdec_bc5(b, rg, 8);
                for (int i = 0; i < 16; i++)
                    px[i * 4] = rg[i * 2], px[i * 4 + 1] = rg[i * 2 + 1], px[i * 4 + 2] = 0, px[i * 4 + 3] = 255;
                break;
            }
            default: return 0;
            }
            for (uint32_t y = 0; y < 4 && by * 4 + y < height; y++) {
                const uint64_t x0 = bx * 4, n = width - x0 < 4 ? width - x0 : 4;
                std::memcpy(rgba + ((by * 4 + y) * width + x0) * 4, px + y * 16, (size_t)n * 4);
            }
        }
    return 1;
}
