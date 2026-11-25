// SPDX-License-Identifier: GPL-3.0-or-later
// Game-free Vulkan compute fixture for gpu/vk/host_shaders/astc_decoder.comp: the real compiled ASTC_DECODER_COMP_SPV, through
// the interface the renderer gives it (the swizzled blocks as a storage buffer, a push-constant block, a storage image view of
// an R8G8B8A8_UNORM image), against the CPU decoder gpu/vk/texdecode/astc.cpp, which equals ARM's astcenc byte for byte
// (tests/texdecode_astc_vectors.vec holds astcenc's answers for 4,694 blocks). Equality is exact: no tolerance.
//   1. every block of the vector file, in its footprint, in the linear and the sRGB decode mode, with a table of how many blocks
//      of each class (footprint, partitions, dual plane, colour endpoint modes, void extent, weight grid against the footprint,
//      weight quantization level) are equal, one step off and further off;
//   2. whole levels of those blocks: layers, edge blocks clipped, GOB blocks of 1, 2 and 4 GOBs;
//   3. the hand-built blocks of astc_hand_blocks.h (every footprint, odd sizes, void extents, illegal blocks, 1 to 4 partitions,
//      two weight planes, a weight grid as big as the footprint, LDR colour modes 0, 4, 6, 8, 10, 12, 13).
// An illegal block, and an HDR void extent, decode to transparent black, the renderer's colour (upload_inner's texdecode call);
// a partition with an HDR endpoint mode to magenta, as texdecode and astcenc do.
// Then the one-pass converter (the same source built with ASTC_TO_BC3: ASTC_BC3_COMP_SPV, gpu/vk/astc_convert.h) and the image
// encoder (BC3_ENCODER_COMP_SPV), through the interfaces the renderer gives them, on the same levels:
//   4. the converter's tile (its kTexels mode: each BC block's 16 texels as the encode half reads them) against texdecode with no
//      tolerance: the vector levels in both decode modes, the whole levels, the hand-built levels, the edge rule included;
//   5. its BC3 blocks (kBc3) byte for byte the blocks of the same module fed texdecode's decode as a separate pass (kFromTexels),
//      and decoded by the BC3 decoder below (the format's definition: the alpha ramps and the colour thirds exact) to within the
//      stated PSNR of the exact decode, per footprint, on the vector levels and on synthetic gradients, flats and edges;
//   6. tile edges: every footprint, levels of 1 x 1 up to sizes past two tiles in odd steps, 1 and 3 layers, both tile classes,
//      the output buffer untouched before and after the level's blocks;
//   7. the image encoder (an RGBA8 image region, the source's offset, layer and edge): within the same floors, and the encode
//      half's promises (one colour within the table's error, two colours on the 5:6:5 grid and alpha 0/255 exact, the alpha
//      ramps within half a step).
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#else
#include <dlfcn.h>
#endif

#include "astc_convert.h"
#include "astc_hand_blocks.h"
#include "host_shaders/astc_bc3_comp_spv.h"
#include "host_shaders/astc_decoder_comp_spv.h"
#include "host_shaders/bc3_encoder_comp_spv.h"
#include "host_shaders/astc_texels_comp_spv.h"
#include "host_shaders/bc3_texels_comp_spv.h"
#include "host_shaders/bc3_texels_fast_comp_spv.h"
#include "texdecode/texdecode.h"

#define CHECK(x)                                                                                                      \
    do {                                                                                                              \
        if (!(x)) {                                                                                                   \
            std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x);                                                       \
            std::exit(1);                                                                                             \
        }                                                                                                             \
    } while (0)

// The PSNR floors (dB) the converter's BC3 (and the image encoder's) must reach against the exact decode in every footprint: colour,
// alpha, the worst block (99: exact). Set 2026-11-24 half a dB or so under what lavapipe measured, the lowest footprint of each case
// (colour, alpha, worst): vectors 25.66 (5x5), 43.05 (10x5), 12.17 (6x6); gradients 43.99 (12x12), 62.15 (10x8), 38.46 (5x5);
// flats 51.90, exact, 49.89 (every footprint); edges 28.49 (5x5, where a BC block meets three colours), exact, 11.75 (5x5). The
// vectors are astcenc's test blocks, close to noise, so their figures are low for any BC encoder
#define BC3_FLOOR_VECTORS 25.0, 42.5, 11.5
#define BC3_FLOOR_GRADIENTS 43.5, 61.5, 38.0
#define BC3_FLOOR_FLATS 51.5, 99.0, 49.5
#define BC3_FLOOR_EDGES 27.5, 99.0, 11.0

namespace {

using mkwvk::texdecode::Rgba8;

constexpr std::array<std::array<uint32_t, 2>, 14> kFootprints = {{
    {4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6}, {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12},
}};
/// The renderer's colour for an illegal block (vk_texture.cpp's texdecode call)
constexpr Rgba8 kErrorTransparent{0, 0, 0, 0};

/// The shader's push constants, in the order of its block: what vk_texture.cpp's AstcPush is
struct AstcPush {
    uint32_t block_dims[2];
    uint32_t layer_stride;
    uint32_t block_size;
    uint32_t x_shift;
    uint32_t block_height;
    uint32_t block_height_mask;
    uint32_t native_tiling;
    uint32_t blocks_x;
    uint32_t blocks_y;
    uint32_t srgb;   // the sRGB decode mode (the shader ignores it until it has one)
};

uint64_t fnv(const uint8_t* p, size_t n) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}
uint64_t le64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | p[i];
    return v;
}

// ---- the vector file (scripts/texdecode_astc_gen.cpp): "ASTCVEC1", a count, then 36 bytes a block: footprint w, h, a flag byte
// (bit 0 / 1: astcenc called the block illegal in the linear / sRGB mode), a kind, 16 block bytes, two FNV-1a sums (linear, sRGB)
struct Vector {
    uint32_t bw, bh;
    uint8_t flags, kind;
    uint8_t block[16];
    uint64_t sum[2];
};

#ifdef _WIN32
std::vector<Vector> load_vectors(const wchar_t* path) {
    FILE* f = _wfopen(path, L"rb");
#else
std::vector<Vector> load_vectors(const char* path) {
    FILE* f = std::fopen(path, "rb");
#endif
    if (!f) {
#ifdef _WIN32
        std::perror("opening vector file");
#else
        std::perror(path);
#endif
        std::exit(2);
    }
    std::vector<uint8_t> v;
    uint8_t buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) v.insert(v.end(), buf, buf + n);
    std::fclose(f);
    CHECK(v.size() >= 12 && !std::memcmp(v.data(), "ASTCVEC1", 8));
    const uint32_t count = v[8] | v[9] << 8 | v[10] << 16 | (uint32_t)v[11] << 24;
    CHECK(v.size() == 12 + (size_t)count * 36);
    std::vector<Vector> out(count);
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* r = &v[12 + (size_t)i * 36];
        out[i].bw = r[0], out[i].bh = r[1], out[i].flags = r[2], out[i].kind = r[3];
        std::memcpy(out[i].block, r + 4, 16);
        out[i].sum[0] = le64(r + 20), out[i].sum[1] = le64(r + 28);
    }
    return out;
}

// ---- what a block is: its class, parsed here from the specification's block layout (not from either decoder), for the table
struct BlockClass {
    uint32_t bw = 0, bh = 0;
    int kind = 0;               // 0 legal, 1 constant-colour void extent, 2 illegal (also an HDR void extent), 3 HDR endpoint mode
    uint32_t parts = 0;
    bool dual = false;
    int cem[4] = {-1, -1, -1, -1};
    uint32_t grid_w = 0, grid_h = 0;
    uint32_t wlevels = 0;       // weight quantization: the number of levels (2 .. 32)
};

uint32_t bits_of(const uint8_t* b, uint32_t pos, uint32_t n) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < n; i++) v |= (uint32_t)((b[(pos + i) >> 3] >> ((pos + i) & 7)) & 1u) << i;
    return v;
}

/// the bits of n values of a weight range of `levels` levels as an integer sequence
uint32_t ise_bits(uint32_t n, uint32_t levels) {
    static const uint32_t kLv[12] = {2, 3, 4, 5, 6, 8, 10, 12, 16, 20, 24, 32};
    static const uint32_t kBits[12] = {1, 0, 2, 0, 1, 3, 1, 2, 4, 2, 3, 5};
    static const uint32_t kKind[12] = {0, 1, 0, 2, 1, 0, 2, 1, 0, 2, 1, 0};   // 1 trit, 2 quint
    for (int i = 0; i < 12; i++) {
        if (kLv[i] != levels) continue;
        return n * kBits[i] + (kKind[i] == 1 ? (8 * n + 4) / 5 : kKind[i] == 2 ? (7 * n + 2) / 3 : 0);
    }
    return 0;
}

BlockClass classify(const uint8_t* b, uint32_t bw, uint32_t bh, bool decoded_ok) {
    BlockClass c;
    c.bw = bw, c.bh = bh;
    const uint32_t mode = bits_of(b, 0, 11);
    if ((mode & 0x1FF) == 0x1FC) {
        c.kind = ((mode & 0x200) || !decoded_ok) ? 2 : 1;
        return c;
    }
    uint32_t base_quant = (mode >> 4) & 1, H = (mode >> 9) & 1, D = (mode >> 10) & 1;
    const uint32_t A = (mode >> 5) & 3;
    uint32_t x = 0, y = 0;
    bool legal = true;
    if (mode & 3) {
        base_quant |= (mode & 3) << 1;
        uint32_t B = (mode >> 7) & 3;
        switch ((mode >> 2) & 3) {
            case 0: x = B + 4, y = A + 2; break;
            case 1: x = B + 8, y = A + 2; break;
            case 2: x = A + 2, y = B + 8; break;
            default:
                B &= 1;
                if (mode & 0x100) x = B + 2, y = A + 2;
                else x = A + 2, y = B + 6;
        }
    } else {
        base_quant |= ((mode >> 2) & 3) << 1;
        if (((mode >> 2) & 3) == 0) legal = false;
        const uint32_t B = (mode >> 9) & 3;
        switch ((mode >> 7) & 3) {
            case 0: x = 12, y = A + 2; break;
            case 1: x = A + 2, y = 12; break;
            case 2: x = A + 6, y = B + 6, D = 0, H = 0; break;
            default:
                if (mode & 0x20) x = 10, y = 6;
                else x = 6, y = 10;
                D = 0, H = 0;
        }
    }
    if (!legal || base_quant < 2) {
        c.kind = 2;
        return c;
    }
    static const uint32_t kLevels[12] = {2, 3, 4, 5, 6, 8, 10, 12, 16, 20, 24, 32};
    c.grid_w = x, c.grid_h = y, c.dual = D != 0;
    c.wlevels = kLevels[(base_quant - 2) + 6 * H];
    c.parts = bits_of(b, 11, 2) + 1;
    if (c.parts == 1) {
        c.cem[0] = (int)bits_of(b, 13, 4);
    } else {
        const uint32_t wbits = ise_bits(x * y * (D + 1), c.wlevels);
        const uint32_t cls = bits_of(b, 23, 2);
        if (cls == 0) {
            for (uint32_t i = 0; i < c.parts; i++) c.cem[i] = (int)bits_of(b, 25, 4);
        } else {
            const uint32_t extra_n = c.parts == 2 ? 2 : c.parts == 3 ? 5 : 8;
            const int at = 128 - (int)wbits - (int)extra_n;   // (right under the weights; the plane selector is under these)
            if (at < 29) {
                c.kind = 2;
                return c;
            }
            uint32_t cem = (bits_of(b, (uint32_t)at, extra_n) << 6 | bits_of(b, 23, 6)) >> 2;
            uint32_t flags[4], m[4];
            for (uint32_t i = 0; i < c.parts; i++, cem >>= 1) flags[i] = cem & 1;
            for (uint32_t i = 0; i < c.parts; i++, cem >>= 2) m[i] = cem & 3;
            for (uint32_t i = 0; i < c.parts; i++) c.cem[i] = (int)(((cls - (flags[i] ? 0 : 1)) << 2) | m[i]);
        }
    }
    c.kind = decoded_ok ? 0 : 2;
    for (uint32_t i = 0; i < c.parts; i++) {
        const int e = c.cem[i];
        if (e == 2 || e == 3 || e == 7 || e == 11 || e == 14 || e == 15) c.kind = 3;
    }
    return c;
}

std::string describe(const BlockClass& c) {
    char s[200];
    const char* kinds[4] = {"legal", "void extent", "illegal", "HDR endpoint"};
    if (c.kind == 1 || (c.kind == 2 && !c.parts)) {
        std::snprintf(s, sizeof s, "%ux%u %s", c.bw, c.bh, kinds[c.kind]);
    } else {
        std::snprintf(s, sizeof s, "%ux%u %s, %u part%s, %s plane, cem %d/%d/%d/%d, grid %ux%u (%s), %u weight levels", c.bw, c.bh,
                      kinds[c.kind], c.parts, c.parts == 1 ? "" : "s", c.dual ? "two" : "one", c.cem[0], c.cem[1], c.cem[2], c.cem[3],
                      c.grid_w, c.grid_h, c.grid_w == c.bw && c.grid_h == c.bh ? "= footprint" : "smaller", c.wlevels);
    }
    return s;
}

/// equal / one step off / further off, in blocks and in texels, and the largest step
struct Tally {
    uint64_t blocks = 0, equal = 0, one = 0, more = 0, texels = 0, t_equal = 0, t_one = 0, t_more = 0;
    uint32_t largest = 0;
    void add(int worst, uint32_t texel_count, uint32_t eq, uint32_t one_step, uint32_t far_off, uint32_t largest_step) {
        blocks++;
        (worst == 0 ? equal : worst == 1 ? one : more)++;
        texels += texel_count, t_equal += eq, t_one += one_step, t_more += far_off;
        largest = std::max(largest, largest_step);
    }
};

struct Table {
    std::map<std::string, Tally> rows;
    std::map<std::string, Tally> combos;   // footprint, partitions, plane, colour modes, grid, levels: for finding what fails
    uint64_t failed = 0;
    std::vector<std::string> first_failures;
    uint32_t kind_failures[4] = {};   // (the first few failing blocks of each kind are described)
    Tally total;

    void add(const BlockClass& c, const uint8_t* gpu, const uint8_t* want, uint32_t texels, const char* mode, uint32_t block_index) {
        int worst = 0;
        uint32_t eq = 0, one = 0, far_off = 0, largest = 0;
        uint32_t first_texel = 0, first_diff = 0;
        for (uint32_t t = 0; t < texels; t++) {
            uint32_t d = 0;
            for (int ch = 0; ch < 4; ch++)
                d = std::max(d, (uint32_t)std::abs((int)gpu[4 * t + ch] - (int)want[4 * t + ch]));
            if (d == 0) eq++;
            else if (d == 1) one++;
            else far_off++;
            if (d && !first_diff) first_texel = t, first_diff = d;
            largest = std::max(largest, d);
        }
        worst = far_off ? 2 : one ? 1 : 0;
        char key[160];
        auto put = [&](const char* fmt, auto... args) {
            std::snprintf(key, sizeof key, fmt, args...);
            rows[key].add(worst, texels, eq, one, far_off, largest);
        };
        total.add(worst, texels, eq, one, far_off, largest);
        put("%s footprint %ux%u", mode, c.bw, c.bh);
        put("%s kind %s", mode, c.kind == 0 ? "legal" : c.kind == 1 ? "void extent" : c.kind == 2 ? "illegal" : "HDR endpoint mode");
        if (c.parts && c.kind == 0) {   // (the classes of legal blocks: an illegal one or one with an HDR mode has its own kind)
            put("%s legal, partitions %u", mode, c.parts);
            put("%s legal, weight planes %u", mode, c.dual ? 2u : 1u);
            put("%s legal, weight grid %s", mode, c.grid_w == c.bw && c.grid_h == c.bh ? "= footprint" : "smaller than footprint");
            put("%s legal, weight levels %2u", mode, c.wlevels);
            std::set<int> seen;
            for (uint32_t i = 0; i < c.parts; i++)
                if (seen.insert(c.cem[i]).second) put("%s legal, colour endpoint mode %2d (any partition)", mode, c.cem[i]);
            char combo[200];
            std::snprintf(combo, sizeof combo, "%s %ux%u P%u %s cem %d/%d/%d/%d grid %s levels %u", mode, c.bw, c.bh, c.parts,
                          c.dual ? "dual" : "single", c.cem[0], c.cem[1], c.cem[2], c.cem[3],
                          c.grid_w == c.bw && c.grid_h == c.bh ? "direct" : "scaled", c.wlevels);
            combos[combo].add(worst, texels, eq, one, far_off, largest);
        }
        if (worst == 2) {
            failed++;
            if (kind_failures[c.kind]++ < 3) {
                char s[400];
                std::snprintf(s, sizeof s, "  %s block %u: %s; first texel off is %u: gpu %u,%u,%u,%u, texdecode %u,%u,%u,%u (step %u)", mode,
                              block_index, describe(c).c_str(), first_texel, gpu[4 * first_texel], gpu[4 * first_texel + 1],
                              gpu[4 * first_texel + 2], gpu[4 * first_texel + 3], want[4 * first_texel], want[4 * first_texel + 1],
                              want[4 * first_texel + 2], want[4 * first_texel + 3], first_diff);
                first_failures.push_back(s);
            }
        }
    }

    void print(bool with_combos) const {
        auto line = [](const std::string& name, const Tally& t) {
            std::printf("  %-62s %6llu blocks: %6llu equal %6llu one step %6llu further (largest step %3u)\n", name.c_str(),
                        (unsigned long long)t.blocks, (unsigned long long)t.equal, (unsigned long long)t.one,
                        (unsigned long long)t.more, t.largest);
        };
        std::printf("per-class table (a block is as far off as its worst texel; one step = 1 in an 8-bit channel):\n");
        for (const auto& [name, t] : rows) line(name, t);
        line("ALL", total);
        std::printf("  texels: %llu, equal %llu (%.2f%%), one step %llu (%.2f%%), further %llu (%.3f%%)\n", (unsigned long long)total.texels,
                    (unsigned long long)total.t_equal, 100.0 * (double)total.t_equal / (double)std::max<uint64_t>(1, total.texels),
                    (unsigned long long)total.t_one, 100.0 * (double)total.t_one / (double)std::max<uint64_t>(1, total.texels),
                    (unsigned long long)total.t_more, 100.0 * (double)total.t_more / (double)std::max<uint64_t>(1, total.texels));
        if (with_combos) {
            std::printf("classes of legal blocks with blocks further than one step off (footprint, partitions, planes, modes, grid, levels):\n");
            std::vector<std::pair<std::string, Tally>> bad;
            for (const auto& [name, t] : combos)
                if (t.more) bad.emplace_back(name, t);
            std::sort(bad.begin(), bad.end(), [](const auto& a, const auto& b) { return a.second.more > b.second.more; });
            for (size_t i = 0; i < bad.size() && i < 25; i++) line(bad[i].first, bad[i].second);
        }
        for (const std::string& s : first_failures) std::printf("%s\n", s.c_str());
    }
};

#define VK_APIS(X)                                                                                                    \
    X(vkCreateInstance)                                                                                               \
    X(vkDestroyInstance)                                                                                              \
    X(vkEnumerateInstanceLayerProperties)                                                                             \
    X(vkEnumerateInstanceExtensionProperties)                                                                         \
    X(vkEnumeratePhysicalDevices)                                                                                     \
    X(vkGetPhysicalDeviceProperties)                                                                                  \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                                       \
    X(vkGetPhysicalDeviceMemoryProperties)                                                                            \
    X(vkGetPhysicalDeviceFeatures)                                                                                    \
    X(vkCreateDevice)                                                                                                 \
    X(vkDestroyDevice)                                                                                                \
    X(vkGetDeviceQueue)                                                                                               \
    X(vkCreateShaderModule)                                                                                           \
    X(vkDestroyShaderModule)                                                                                          \
    X(vkCreateDescriptorSetLayout)                                                                                    \
    X(vkDestroyDescriptorSetLayout)                                                                                   \
    X(vkCreatePipelineLayout)                                                                                         \
    X(vkDestroyPipelineLayout)                                                                                        \
    X(vkCreateComputePipelines)                                                                                       \
    X(vkDestroyPipeline)                                                                                              \
    X(vkCreateDescriptorPool)                                                                                         \
    X(vkDestroyDescriptorPool)                                                                                        \
    X(vkAllocateDescriptorSets)                                                                                       \
    X(vkUpdateDescriptorSets)                                                                                         \
    X(vkResetDescriptorPool)                                                                                          \
    X(vkCreateBuffer)                                                                                                 \
    X(vkDestroyBuffer)                                                                                                \
    X(vkGetBufferMemoryRequirements)                                                                                  \
    X(vkBindBufferMemory)                                                                                             \
    X(vkCreateImage)                                                                                                  \
    X(vkDestroyImage)                                                                                                 \
    X(vkGetImageMemoryRequirements)                                                                                   \
    X(vkBindImageMemory)                                                                                              \
    X(vkCreateImageView)                                                                                              \
    X(vkDestroyImageView)                                                                                             \
    X(vkAllocateMemory)                                                                                               \
    X(vkFreeMemory)                                                                                                   \
    X(vkMapMemory)                                                                                                    \
    X(vkUnmapMemory)                                                                                                  \
    X(vkCreateCommandPool)                                                                                            \
    X(vkDestroyCommandPool)                                                                                           \
    X(vkAllocateCommandBuffers)                                                                                       \
    X(vkResetCommandBuffer)                                                                                           \
    X(vkBeginCommandBuffer)                                                                                           \
    X(vkEndCommandBuffer)                                                                                             \
    X(vkCmdBindPipeline)                                                                                              \
    X(vkCmdBindDescriptorSets)                                                                                        \
    X(vkCmdPushConstants)                                                                                             \
    X(vkCmdDispatch)                                                                                                  \
    X(vkCmdPipelineBarrier)                                                                                           \
    X(vkCmdCopyImageToBuffer)                                                                                         \
    X(vkCmdCopyBufferToImage)                                                                                         \
    X(vkCreateFence)                                                                                                  \
    X(vkDestroyFence)                                                                                                 \
    X(vkResetFences)                                                                                                  \
    X(vkQueueSubmit)                                                                                                  \
    X(vkWaitForFences)

#define DECLARE_VK(n) PFN_##n n = nullptr;
VK_APIS(DECLARE_VK)
#undef DECLARE_VK

// ---- a level as the renderer binds it: the blocks in Switch 2 block-linear storage, GOB blocks 2^tile_h GOBs high, the layers
// layer_stride bytes apart
struct Level {
    uint32_t bw = 0, bh = 0, w = 0, h = 0, layers = 1, bx = 0, by = 0, tile_h = 0;
    std::vector<uint8_t> linear;   // bx * by * layers blocks, row-major
    std::vector<uint8_t> swz;
    AstcPush push{};
};

uint32_t swizzle_offset(uint32_t bx_bytes, uint32_t by, bool native_tiling) {
    uint32_t swizzle = ((bx_bytes & 32u) << 3u) | ((by & 6u) << 5u) | ((bx_bytes & 16u) << 1u) | ((by & 1u) << 4u) | (bx_bytes & 15u);
    if (native_tiling) {
        const uint32_t diff = ((swizzle >> 5u) ^ (swizzle >> 6u)) & 1u;
        swizzle ^= (diff << 5u) | (diff << 6u);
    }
    return swizzle;
}

Level make_level(uint32_t bw, uint32_t bh, uint32_t w, uint32_t h, uint32_t layers, uint32_t tile_h, bool native, bool srgb,
                 std::vector<uint8_t> linear) {
    Level l;
    l.bw = bw, l.bh = bh, l.w = w, l.h = h, l.layers = layers, l.tile_h = tile_h;
    l.bx = (w + bw - 1) / bw, l.by = (h + bh - 1) / bh;
    CHECK(linear.size() == (size_t)l.bx * l.by * layers * 16);
    l.linear = std::move(linear);
    const uint32_t mask = (1u << tile_h) - 1u, x_shift = 9u + tile_h;
    const uint32_t gobs_x = (l.bx * 16u + 63u) / 64u, gob_rows = (l.by + 7u) / 8u;
    const uint32_t block_size = gobs_x * (512u << tile_h);
    const uint32_t layer_stride = ((gob_rows + mask) >> tile_h) * block_size;
    l.swz.assign((size_t)layer_stride * layers, 0);
    for (uint32_t z = 0; z < layers; z++)
        for (uint32_t y = 0; y < l.by; y++)
            for (uint32_t x = 0; x < l.bx; x++) {
                const uint32_t gob_y = y >> 3u;
                const uint32_t off = z * layer_stride + (gob_y >> tile_h) * block_size + ((gob_y & mask) << 9u) +
                                     (((x << 4u) >> 6u) << x_shift) + swizzle_offset(x << 4u, y, native);
                CHECK(off + 16u <= l.swz.size());
                std::memcpy(&l.swz[off], &l.linear[((size_t)z * l.by * l.bx + (size_t)y * l.bx + x) * 16], 16);
            }
    if (native) {   // the layout the renderer binds is texdecode's block-linear layout
        CHECK(mkwvk::texdecode::block_linear_size(16, l.bx, l.by, 1, tile_h, 0) == layer_stride);
        std::vector<uint8_t> one(layer_stride);
        for (uint32_t z = 0; z < layers; z++) {
            CHECK(mkwvk::texdecode::swizzle(one, std::span<const uint8_t>(&l.linear[(size_t)z * l.bx * l.by * 16], (size_t)l.bx * l.by * 16),
                                            16, l.bx, l.by, 1, tile_h, 0));
            CHECK(!std::memcmp(one.data(), &l.swz[(size_t)z * layer_stride], layer_stride));
        }
    }
    l.push.block_dims[0] = bw, l.push.block_dims[1] = bh;
    l.push.layer_stride = layer_stride;
    l.push.block_size = block_size;
    l.push.x_shift = x_shift;
    l.push.block_height = tile_h;
    l.push.block_height_mask = mask;
    l.push.native_tiling = native ? 1u : 0u;
    l.push.blocks_x = l.bx, l.push.blocks_y = l.by;
    l.push.srgb = srgb ? 1u : 0u;
    return l;
}

/// texdecode's answer for the level: w * h * layers RGBA texels, an illegal block transparent black
std::vector<uint8_t> reference(const Level& l) {
    std::vector<uint8_t> rgba((size_t)l.w * l.h * l.layers * 4);
    CHECK(mkwvk::texdecode::astc_decode(l.linear, l.w, l.h, l.layers, l.bw, l.bh, l.push.srgb != 0, rgba, kErrorTransparent) >= 0);
    return rgba;
}

/// Does the shader store through an unsigned-integer image (a SPIR-V OpTypeImage whose sampled type is an integer: then the
/// view is R8G8B8A8_UINT) or through a float one (the view is R8G8B8A8_UNORM)?
bool shader_stores_uint() {
    const size_t n = sizeof(ASTC_DECODER_COMP_SPV) / 4;
    std::set<uint32_t> ints;
    std::vector<uint32_t> sampled;
    for (size_t i = 5; i < n;) {
        const uint32_t op = ASTC_DECODER_COMP_SPV[i] & 0xFFFF, len = ASTC_DECODER_COMP_SPV[i] >> 16;
        CHECK(len && i + len <= n);
        if (op == 21) ints.insert(ASTC_DECODER_COMP_SPV[i + 1]);
        if (op == 25) sampled.push_back(ASTC_DECODER_COMP_SPV[i + 2]);
        i += len;
    }
    CHECK(!sampled.empty());
    for (uint32_t s : sampled)
        if (ints.count(s)) return true;
    return false;
}


std::atomic<int> validation_errors{0};

std::string lower_str(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

uint32_t find_memory_type(const VkPhysicalDeviceMemoryProperties& props, uint32_t bits, VkMemoryPropertyFlags required) {
    for (uint32_t i = 0; i < props.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & required) == required) return i;
    return UINT32_MAX;
}

struct Buf {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    void* ptr = nullptr;
};

struct Gpu {
    void* loader = nullptr;
    VkInstance instance{};
    VkDevice device{};
    VkQueue queue{};
    VkPhysicalDeviceMemoryProperties mem{};
    VkDescriptorSetLayout set_layout{};
    VkPipelineLayout pipe_layout{};
    VkPipeline pipeline{};
    VkDescriptorPool pool{};
    VkDescriptorSet set{};
    VkCommandPool cmd_pool{};
    VkCommandBuffer cmd{};
    VkFence fence{};
    VkDebugUtilsMessengerEXT messenger{};
    PFN_vkDestroyDebugUtilsMessengerEXT destroy_messenger = nullptr;
    bool uint_view = false;
    // (the converter: binding 0 the blocks, 1 the output; a pipeline for each tile class, specialization constant 0 its tile's
    // texels. The image encoder: binding 0 the RGBA8 image's UINT view, 1 the output)
    VkDescriptorSetLayout conv_set_layout{}, enc_set_layout{};
    VkPipelineLayout conv_layout{}, enc_layout{};
    VkPipeline conv_small{}, conv_large{}, enc_pipe{};
    VkDescriptorSet conv_set{}, enc_set{};
    // (the two-step route, RX_VK_ASTC_BC_SPLIT: the decoder built with ASTC_TO_TEXELS, the encode half reading its texels ([0] the
    // converter's, [1] the cheaper one); the converter's layout, two storage buffers, as the renderer binds them)
    VkPipeline split_dec{}, split_enc[2]{};
    VkDescriptorPool split_pool{};

    // 0: ready, 1: failed, 2: unavailable
    int open(const char* requested) {
#ifdef _WIN32
        HMODULE lib = LoadLibraryW(L"vulkan-1.dll");
        auto symbol = [&](const char* name) { return lib ? reinterpret_cast<void*>(GetProcAddress(lib, name)) : nullptr; };
        loader = lib;
#else
        loader = dlopen("libvulkan.so.1", RTLD_NOW);
        auto symbol = [&](const char* name) { return loader ? dlsym(loader, name) : nullptr; };
#endif
        if (!loader) return unavailable("Vulkan loader unavailable");
        bool api_ready = true;
#define LOAD_VK(n) n = reinterpret_cast<PFN_##n>(symbol(#n)); api_ready = api_ready && (n != nullptr);
        VK_APIS(LOAD_VK)
#undef LOAD_VK
        auto gip = reinterpret_cast<PFN_vkGetInstanceProcAddr>(symbol("vkGetInstanceProcAddr"));
        if (!api_ready || !gip) return unavailable("required Vulkan entry points unavailable");

        uint32_t nl = 0, ne = 0;
        CHECK(vkEnumerateInstanceLayerProperties(&nl, nullptr) == VK_SUCCESS);
        std::vector<VkLayerProperties> layers_list(nl);
        CHECK(vkEnumerateInstanceLayerProperties(&nl, layers_list.data()) == VK_SUCCESS);
        CHECK(vkEnumerateInstanceExtensionProperties(nullptr, &ne, nullptr) == VK_SUCCESS);
        std::vector<VkExtensionProperties> extensions(ne);
        CHECK(vkEnumerateInstanceExtensionProperties(nullptr, &ne, extensions.data()) == VK_SUCCESS);
        bool validation = false, debug_utils = false;
        for (const auto& l : layers_list)
            if (std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0) validation = true;
        for (const auto& e : extensions)
            if (std::strcmp(e.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0) debug_utils = true;
        const char* layer_name = "VK_LAYER_KHRONOS_validation";
        const char* ext_name = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        VkDebugUtilsMessengerCreateInfoEXT db{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        db.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        db.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                         VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        db.pfnUserCallback = [](VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                const VkDebugUtilsMessengerCallbackDataEXT* data, void*) -> VkBool32 {
            if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
                validation_errors.fetch_add(1, std::memory_order_relaxed);
                std::fprintf(stderr, "validation: %s\n", data->pMessage);
            }
            return VK_FALSE;
        };
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ici.pApplicationInfo = &app;
        if (validation) ici.enabledLayerCount = 1, ici.ppEnabledLayerNames = &layer_name;
        if (validation && debug_utils) ici.enabledExtensionCount = 1, ici.ppEnabledExtensionNames = &ext_name, ici.pNext = &db;
        const VkResult ir = vkCreateInstance(&ici, nullptr, &instance);
        if (ir == VK_ERROR_INCOMPATIBLE_DRIVER || ir == VK_ERROR_INITIALIZATION_FAILED) return unavailable("no compatible Vulkan driver");
        CHECK(ir == VK_SUCCESS);
        if (validation && debug_utils) {
            auto create_messenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(gip(instance, "vkCreateDebugUtilsMessengerEXT"));
            destroy_messenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(gip(instance, "vkDestroyDebugUtilsMessengerEXT"));
            if (create_messenger && destroy_messenger) CHECK(create_messenger(instance, &db, nullptr, &messenger) == VK_SUCCESS);
        }

        uint32_t nd = 0;
        CHECK(vkEnumeratePhysicalDevices(instance, &nd, nullptr) == VK_SUCCESS);
        std::vector<VkPhysicalDevice> gpus(nd);
        if (nd) CHECK(vkEnumeratePhysicalDevices(instance, &nd, gpus.data()) == VK_SUCCESS);
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        VkPhysicalDeviceProperties chosen{};
        uint32_t queue_family = UINT32_MAX;
        const std::string want = requested ? lower_str(requested) : std::string{};
        for (VkPhysicalDevice cand : gpus) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(cand, &props);
            if (!want.empty() && lower_str(props.deviceName).find(want) == std::string::npos) continue;
            uint32_t nq = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(cand, &nq, nullptr);
            std::vector<VkQueueFamilyProperties> qf(nq);
            vkGetPhysicalDeviceQueueFamilyProperties(cand, &nq, qf.data());
            uint32_t q_pick = UINT32_MAX;
            for (uint32_t q = 0; q < nq; ++q)
                if ((qf[q].queueFlags & VK_QUEUE_COMPUTE_BIT) && (qf[q].queueFlags & VK_QUEUE_TRANSFER_BIT)) {
                    q_pick = q;
                    break;
                }
            if (q_pick == UINT32_MAX) continue;
            if (physical == VK_NULL_HANDLE || (want.empty() && props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU &&
                                               chosen.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)) {
                physical = cand, chosen = props, queue_family = q_pick;
            }
        }
        if (physical == VK_NULL_HANDLE) {
            if (requested) {
                std::fprintf(stderr, "FAIL: requested Vulkan device '%s' not found\n", requested);
                return 1;
            }
            return unavailable("no Vulkan compute physical device found");
        }
        std::printf("Device: %s\n", chosen.deviceName);
        // (not "validation: ...": run_vulkan_fixtures.py takes a line that starts so for a validation error, as the callback prints them)
        std::printf("Khronos validation layer: %s\n", validation ? (messenger ? "enabled" : "enabled; debug utils unavailable") : "unavailable");

        const float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qci.queueFamilyIndex = queue_family, qci.queueCount = 1, qci.pQueuePriorities = &prio;
        VkPhysicalDeviceFeatures supported{}, enabled{};
        vkGetPhysicalDeviceFeatures(physical, &supported);
        enabled.shaderStorageImageWriteWithoutFormat = supported.shaderStorageImageWriteWithoutFormat;   // (a float store to an image
        // with no format qualifier, what the shader did before it stored through an unsigned view, needs it)
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        dci.queueCreateInfoCount = 1, dci.pQueueCreateInfos = &qci, dci.pEnabledFeatures = &enabled;
        CHECK(vkCreateDevice(physical, &dci, nullptr, &device) == VK_SUCCESS);
        vkGetDeviceQueue(device, queue_family, 0, &queue);
        vkGetPhysicalDeviceMemoryProperties(physical, &mem);

        VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        smci.codeSize = sizeof(ASTC_DECODER_COMP_SPV), smci.pCode = ASTC_DECODER_COMP_SPV;
        VkShaderModule shader{};
        CHECK(vkCreateShaderModule(device, &smci, nullptr, &shader) == VK_SUCCESS);
        const VkDescriptorSetLayoutBinding bindings[2] = {
            {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        };
        VkDescriptorSetLayoutCreateInfo dslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dslci.bindingCount = 2, dslci.pBindings = bindings;
        CHECK(vkCreateDescriptorSetLayout(device, &dslci, nullptr, &set_layout) == VK_SUCCESS);
        const VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(AstcPush)};
        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        plci.setLayoutCount = 1, plci.pSetLayouts = &set_layout, plci.pushConstantRangeCount = 1, plci.pPushConstantRanges = &pcr;
        CHECK(vkCreatePipelineLayout(device, &plci, nullptr, &pipe_layout) == VK_SUCCESS);
        VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT, cpci.stage.module = shader, cpci.stage.pName = "main";
        cpci.layout = pipe_layout;
        CHECK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpci, nullptr, &pipeline) == VK_SUCCESS);
        vkDestroyShaderModule(device, shader, nullptr);
        const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.maxSets = 3, dpci.poolSizeCount = 2, dpci.pPoolSizes = sizes;
        CHECK(vkCreateDescriptorPool(device, &dpci, nullptr, &pool) == VK_SUCCESS);
        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dsai.descriptorPool = pool, dsai.descriptorSetCount = 1, dsai.pSetLayouts = &set_layout;
        CHECK(vkAllocateDescriptorSets(device, &dsai, &set) == VK_SUCCESS);
        make_converter();
        VkCommandPoolCreateInfo cmdpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        cmdpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, cmdpci.queueFamilyIndex = queue_family;
        CHECK(vkCreateCommandPool(device, &cmdpci, nullptr, &cmd_pool) == VK_SUCCESS);
        VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cbai.commandPool = cmd_pool, cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, cbai.commandBufferCount = 1;
        CHECK(vkAllocateCommandBuffers(device, &cbai, &cmd) == VK_SUCCESS);
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        CHECK(vkCreateFence(device, &fci, nullptr, &fence) == VK_SUCCESS);
        uint_view = shader_stores_uint();
        std::printf("the shader stores through an %s view of the image\n", uint_view ? "R8G8B8A8_UINT" : "R8G8B8A8_UNORM");
        return 0;
    }

    int unavailable(const char* why) {
        std::printf("SKIP: %s\n", why);
        return 2;
    }

    VkPipeline compute_pipeline(const uint32_t* code, size_t bytes, VkPipelineLayout layout, const VkSpecializationInfo* spec) {
        VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        smci.codeSize = bytes, smci.pCode = code;
        VkShaderModule shader{};
        CHECK(vkCreateShaderModule(device, &smci, nullptr, &shader) == VK_SUCCESS);
        VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT, cpci.stage.module = shader, cpci.stage.pName = "main";
        cpci.stage.pSpecializationInfo = spec;
        cpci.layout = layout;
        VkPipeline pipe{};
        CHECK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpci, nullptr, &pipe) == VK_SUCCESS);
        vkDestroyShaderModule(device, shader, nullptr);
        return pipe;
    }

    void make_converter() {
        using namespace mkwvk::astc_convert;
        const VkDescriptorSetLayoutBinding cb[2] = {
            {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        };
        const VkDescriptorSetLayoutBinding eb[2] = {
            {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        };
        VkDescriptorSetLayoutCreateInfo dslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dslci.bindingCount = 2, dslci.pBindings = cb;
        CHECK(vkCreateDescriptorSetLayout(device, &dslci, nullptr, &conv_set_layout) == VK_SUCCESS);
        dslci.pBindings = eb;
        CHECK(vkCreateDescriptorSetLayout(device, &dslci, nullptr, &enc_set_layout) == VK_SUCCESS);
        VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        plci.setLayoutCount = 1, plci.pSetLayouts = &conv_set_layout, plci.pushConstantRangeCount = 1, plci.pPushConstantRanges = &pcr;
        CHECK(vkCreatePipelineLayout(device, &plci, nullptr, &conv_layout) == VK_SUCCESS);
        pcr.size = sizeof(ImagePush);
        plci.pSetLayouts = &enc_set_layout;
        CHECK(vkCreatePipelineLayout(device, &plci, nullptr, &enc_layout) == VK_SUCCESS);
        for (const uint32_t cap : {kTileSmall, kTileLarge}) {
            const VkSpecializationMapEntry entry{0, 0, sizeof(uint32_t)};
            const VkSpecializationInfo spec{1, &entry, sizeof cap, &cap};
            (cap == kTileSmall ? conv_small : conv_large) = compute_pipeline(ASTC_BC3_COMP_SPV, sizeof(ASTC_BC3_COMP_SPV), conv_layout, &spec);
        }
        enc_pipe = compute_pipeline(BC3_ENCODER_COMP_SPV, sizeof(BC3_ENCODER_COMP_SPV), enc_layout, nullptr);
        split_dec = compute_pipeline(ASTC_TEXELS_COMP_SPV, sizeof(ASTC_TEXELS_COMP_SPV), conv_layout, nullptr);
        split_enc[0] = compute_pipeline(BC3_TEXELS_COMP_SPV, sizeof(BC3_TEXELS_COMP_SPV), conv_layout, nullptr);
        split_enc[1] = compute_pipeline(BC3_TEXELS_FAST_COMP_SPV, sizeof(BC3_TEXELS_FAST_COMP_SPV), conv_layout, nullptr);
        const VkDescriptorPoolSize sizes[1] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4}};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.maxSets = 2, dpci.poolSizeCount = 1, dpci.pPoolSizes = sizes;
        CHECK(vkCreateDescriptorPool(device, &dpci, nullptr, &split_pool) == VK_SUCCESS);
        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dsai.descriptorPool = pool, dsai.descriptorSetCount = 1, dsai.pSetLayouts = &conv_set_layout;
        CHECK(vkAllocateDescriptorSets(device, &dsai, &conv_set) == VK_SUCCESS);
        dsai.pSetLayouts = &enc_set_layout;
        CHECK(vkAllocateDescriptorSets(device, &dsai, &enc_set) == VK_SUCCESS);
    }

    void submit_and_wait() {
        CHECK(vkEndCommandBuffer(cmd) == VK_SUCCESS);
        CHECK(vkResetFences(device, 1, &fence) == VK_SUCCESS);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1, si.pCommandBuffers = &cmd;
        CHECK(vkQueueSubmit(queue, 1, &si, fence) == VK_SUCCESS);
        CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 60000000000ull) == VK_SUCCESS);
    }
    void begin() {
        CHECK(vkResetCommandBuffer(cmd, 0) == VK_SUCCESS);
        VkCommandBufferBeginInfo cbbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        CHECK(vkBeginCommandBuffer(cmd, &cbbi) == VK_SUCCESS);
    }
    void to_host(VkPipelineStageFlags from) {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, from, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }

    /// The converter over a level as the renderer binds it (its swizzled blocks; in kFromTexels mode `texels`, w x h x layers RGBA8,
    /// in the input buffer instead), its whole grid in one dispatch; large: the large class's pipeline whatever the footprint.
    /// Returns the words of the level's blocks: 4 a BC3 block, 16 a block in kTexels mode. The output buffer's words before and
    /// after them must stay as they were (0xEEEEEEEE): `guards` counts those that did not
    std::vector<uint32_t> convert(const Level& l, uint32_t mode, const std::vector<uint8_t>* texels, bool large, uint64_t& guards) {
        using namespace mkwvk::astc_convert;
        const Tile t = tile_of(l.bw, l.bh);
        CHECK(t.gx);
        const uint32_t cols = (l.w + 3) / 4, rows = (l.h + 3) / 4, per = mode == kTexels ? 16u : 4u, pre = 3;
        const size_t blocks = (size_t)cols * rows * l.layers, out_words = (pre + blocks + 2) * per;
        const std::vector<uint8_t>& input = mode == kFromTexels ? *texels : l.swz;
        const size_t in_bytes = (input.size() + 15) & ~(size_t)15;
        Buf in = make_buf(in_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        std::memset(in.ptr, 0, in_bytes);
        std::memcpy(in.ptr, input.data(), input.size());
        Buf out = make_buf(out_words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        std::memset(out.ptr, 0xEE, out_words * 4);
        VkDescriptorBufferInfo bi[2] = {{in.buffer, 0, mode == kFromTexels ? in_bytes : l.swz.size()}, {out.buffer, 0, out_words * 4}};
        VkWriteDescriptorSet writes[2]{};
        for (int i = 0; i < 2; i++) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, writes[i].dstSet = conv_set, writes[i].dstBinding = (uint32_t)i;
            writes[i].descriptorCount = 1, writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, writes[i].pBufferInfo = &bi[i];
        }
        vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
        Push pc{};
        std::memcpy(&pc, &l.push, sizeof l.push);   // (the decoder's eleven words first)
        pc.width = l.w, pc.height = l.h, pc.tile_w = t.gx, pc.tile_h = t.gy, pc.out_offset = pre, pc.mode = mode;
        begin();
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, large || t.cap == kTileLarge ? conv_large : conv_small);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, conv_layout, 0, 1, &conv_set, 0, nullptr);
        vkCmdPushConstants(cmd, conv_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vkCmdDispatch(cmd, (l.bx + t.gx - 1) / t.gx, (l.by + t.gy - 1) / t.gy, l.layers);
        to_host(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        submit_and_wait();
        const uint32_t* w = static_cast<const uint32_t*>(out.ptr);
        for (size_t i = 0; i < out_words; i++)
            if ((i < pre * per || i >= (pre + blocks) * per) && w[i] != 0xEEEEEEEEu) guards++;
        std::vector<uint32_t> result(w + pre * per, w + (pre + blocks) * per);
        free_buf(out);
        free_buf(in);
        return result;
    }

    /// The two steps (RX_VK_ASTC_BC_SPLIT) over a level as the renderer binds it, in one submission as the renderer records a run: the
    /// decoder built with ASTC_TO_TEXELS storing the level's texels (packed words, w x h a layer) from `pre` words of a texel buffer,
    /// a barrier, then the encode half `enc` (0 the converter's, 1 the cheaper) reading them into BC3 blocks from `pre` blocks of an
    /// output buffer. Returns the texels and the blocks' words; the words of either buffer around them must stay as they were
    /// (0xEEEEEEEE): `guards` counts those that did not
    struct Split { std::vector<uint32_t> texels, blocks; };
    Split split(const Level& l, int enc, uint64_t& guards) {
        using namespace mkwvk::astc_convert;
        const uint32_t cols = (l.w + 3) / 4, rows = (l.h + 3) / 4, pre = 7;
        const size_t texels = (size_t)l.w * l.h * l.layers, blocks = (size_t)cols * rows * l.layers;
        const size_t tex_words = pre + texels + 5, out_words = (pre + blocks + 2) * 4;
        Buf in = make_buf(l.swz.size(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        std::memcpy(in.ptr, l.swz.data(), l.swz.size());
        Buf mid = make_buf(tex_words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        Buf out = make_buf(out_words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        std::memset(mid.ptr, 0xEE, tex_words * 4);
        std::memset(out.ptr, 0xEE, out_words * 4);
        // (a set a step: the decode's blocks and texels, the encode's texels and blocks)
        VkDescriptorSet sets[2] = {};
        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        VkDescriptorSetLayout layouts[2] = {conv_set_layout, conv_set_layout};
        dsai.descriptorPool = split_pool, dsai.descriptorSetCount = 2, dsai.pSetLayouts = layouts;
        CHECK(vkAllocateDescriptorSets(device, &dsai, sets) == VK_SUCCESS);
        const VkDescriptorBufferInfo bi[4] = {{in.buffer, 0, l.swz.size()}, {mid.buffer, 0, tex_words * 4}, {mid.buffer, 0, tex_words * 4},
                                              {out.buffer, 0, out_words * 4}};
        VkWriteDescriptorSet writes[4]{};
        for (int i = 0; i < 4; i++) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, writes[i].dstSet = sets[i / 2], writes[i].dstBinding = (uint32_t)(i % 2);
            writes[i].descriptorCount = 1, writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, writes[i].pBufferInfo = &bi[i];
        }
        vkUpdateDescriptorSets(device, 4, writes, 0, nullptr);
        Push pc{};
        std::memcpy(&pc, &l.push, sizeof l.push);   // (the decoder's eleven words first)
        pc.width = l.w, pc.height = l.h, pc.out_offset = pre;
        const TexelsPush tp{pre, l.w, l.h, pre};
        begin();
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, split_dec);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, conv_layout, 0, 1, &sets[0], 0, nullptr);
        vkCmdPushConstants(cmd, conv_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vkCmdDispatch(cmd, (l.bx + 7u) / 8u, (l.by + 7u) / 8u, l.layers);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        if (enc >= 0) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, split_enc[enc]);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, conv_layout, 0, 1, &sets[1], 0, nullptr);
            vkCmdPushConstants(cmd, conv_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof tp, &tp);
            vkCmdDispatch(cmd, (cols + 7) / 8, (rows + 7) / 8, l.layers);
        }
        to_host(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        submit_and_wait();
        const uint32_t* t = static_cast<const uint32_t*>(mid.ptr);
        const uint32_t* o = static_cast<const uint32_t*>(out.ptr);
        for (size_t i = 0; i < tex_words; i++)
            if ((i < pre || i >= pre + texels) && t[i] != 0xEEEEEEEEu) guards++;
        for (size_t i = 0; i < out_words; i++)
            if ((i < pre * 4 || i >= (pre + blocks) * 4 || enc < 0) && o[i] != 0xEEEEEEEEu) guards++;
        Split r{std::vector<uint32_t>(t + pre, t + pre + texels), enc >= 0 ? std::vector<uint32_t>(o + pre * 4, o + (pre + blocks) * 4)
                                                                         : std::vector<uint32_t>()};
        CHECK(vkResetDescriptorPool(device, split_pool, 0) == VK_SUCCESS);
        free_buf(out);
        free_buf(mid);
        free_buf(in);
        return r;
    }

    /// The image encoder over a w x h region at (sx, sy) of layers [layer0, layer0 + layers) of an iw x ih x il RGBA8 image holding
    /// `image` (iw x ih x il texels), as the renderer would run it on a decoded texture's UINT view; returns the region's BC3 words
    std::vector<uint32_t> encode_image(const std::vector<uint8_t>& image, uint32_t iw, uint32_t ih, uint32_t il, int32_t sx, int32_t sy,
                                       uint32_t layer0, uint32_t w, uint32_t h, uint32_t layers, uint64_t& guards) {
        using namespace mkwvk::astc_convert;
        CHECK(image.size() == (size_t)iw * ih * il * 4);
        const uint32_t cols = (w + 3) / 4, rows = (h + 3) / 4, pre = 5;
        const size_t blocks = (size_t)cols * rows * layers, out_words = (pre + blocks + 2) * 4;
        Buf up = make_buf(image.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        std::memcpy(up.ptr, image.data(), image.size());
        Buf out = make_buf(out_words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        std::memset(out.ptr, 0xEE, out_words * 4);
        VkImageCreateInfo imci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        imci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;   // (as a decoded ASTC texture: UNORM, viewed as UINT for storage)
        imci.imageType = VK_IMAGE_TYPE_2D, imci.format = VK_FORMAT_R8G8B8A8_UNORM;
        imci.extent = {iw, ih, 1u}, imci.mipLevels = 1u, imci.arrayLayers = il;
        imci.samples = VK_SAMPLE_COUNT_1_BIT, imci.tiling = VK_IMAGE_TILING_OPTIMAL;
        imci.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        imci.sharingMode = VK_SHARING_MODE_EXCLUSIVE, imci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImage img{};
        CHECK(vkCreateImage(device, &imci, nullptr, &img) == VK_SUCCESS);
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(device, img, &req);
        uint32_t type = find_memory_type(mem, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type == UINT32_MAX) type = find_memory_type(mem, req.memoryTypeBits, 0);
        CHECK(type != UINT32_MAX);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size, mai.memoryTypeIndex = type;
        VkDeviceMemory img_mem{};
        CHECK(vkAllocateMemory(device, &mai, nullptr, &img_mem) == VK_SUCCESS);
        CHECK(vkBindImageMemory(device, img, img_mem, 0) == VK_SUCCESS);
        VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        ivci.image = img, ivci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY, ivci.format = VK_FORMAT_R8G8B8A8_UINT;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, il};
        VkImageView view{};
        CHECK(vkCreateImageView(device, &ivci, nullptr, &view) == VK_SUCCESS);
        VkDescriptorImageInfo dii{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorBufferInfo dbi{out.buffer, 0, out_words * 4};
        VkWriteDescriptorSet writes[2]{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, writes[0].dstSet = enc_set, writes[0].dstBinding = 0;
        writes[0].descriptorCount = 1, writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, writes[0].pImageInfo = &dii;
        writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, writes[1].dstSet = enc_set, writes[1].dstBinding = 1;
        writes[1].descriptorCount = 1, writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, writes[1].pBufferInfo = &dbi;
        vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
        begin();
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = img, barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, il};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, il};
        region.imageExtent = {iw, ih, 1u};
        vkCmdCopyBufferToImage(cmd, up.buffer, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        const ImagePush pc{sx, sy, layer0, w, h, pre};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, enc_pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, enc_layout, 0, 1, &enc_set, 0, nullptr);
        vkCmdPushConstants(cmd, enc_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vkCmdDispatch(cmd, (cols + 7) / 8, (rows + 7) / 8, layers);
        to_host(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        submit_and_wait();
        const uint32_t* wds = static_cast<const uint32_t*>(out.ptr);
        for (size_t i = 0; i < out_words; i++)
            if ((i < pre * 4 || i >= (pre + blocks) * 4) && wds[i] != 0xEEEEEEEEu) guards++;
        std::vector<uint32_t> result(wds + pre * 4, wds + (pre + blocks) * 4);
        vkDestroyImageView(device, view, nullptr);
        vkDestroyImage(device, img, nullptr);
        vkFreeMemory(device, img_mem, nullptr);
        free_buf(out);
        free_buf(up);
        return result;
    }

    Buf make_buf(VkDeviceSize size, VkBufferUsageFlags usage) {
        Buf b;
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size, bci.usage = usage, bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        CHECK(vkCreateBuffer(device, &bci, nullptr, &b.buffer) == VK_SUCCESS);
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, b.buffer, &req);
        const uint32_t type = find_memory_type(mem, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        CHECK(type != UINT32_MAX);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size, mai.memoryTypeIndex = type;
        CHECK(vkAllocateMemory(device, &mai, nullptr, &b.memory) == VK_SUCCESS);
        CHECK(vkBindBufferMemory(device, b.buffer, b.memory, 0) == VK_SUCCESS);
        CHECK(vkMapMemory(device, b.memory, 0, size, 0, &b.ptr) == VK_SUCCESS);
        return b;
    }
    void free_buf(Buf& b) {
        vkUnmapMemory(device, b.memory);
        vkDestroyBuffer(device, b.buffer, nullptr);
        vkFreeMemory(device, b.memory, nullptr);
    }

    /// Decode the level's swizzled blocks with the shader into an image of w x h x layers and read it back
    std::vector<uint8_t> decode(const Level& l) {
        Buf in = make_buf(l.swz.size(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        std::memcpy(in.ptr, l.swz.data(), l.swz.size());
        const size_t out_bytes = (size_t)l.w * l.h * l.layers * 4;
        Buf rb = make_buf(out_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        std::memset(rb.ptr, 0x5A, out_bytes);

        // (R8G8B8A8_UNORM and MUTABLE_FORMAT, as the renderer's decoded textures: the storage view is UNORM or UINT)
        VkImageCreateInfo imci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        imci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        imci.imageType = VK_IMAGE_TYPE_2D, imci.format = VK_FORMAT_R8G8B8A8_UNORM;
        imci.extent = {l.w, l.h, 1u}, imci.mipLevels = 1u, imci.arrayLayers = l.layers;
        imci.samples = VK_SAMPLE_COUNT_1_BIT, imci.tiling = VK_IMAGE_TILING_OPTIMAL;
        imci.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        imci.sharingMode = VK_SHARING_MODE_EXCLUSIVE, imci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImage image{};
        CHECK(vkCreateImage(device, &imci, nullptr, &image) == VK_SUCCESS);
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(device, image, &req);
        uint32_t type = find_memory_type(mem, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type == UINT32_MAX) type = find_memory_type(mem, req.memoryTypeBits, 0);
        CHECK(type != UINT32_MAX);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size, mai.memoryTypeIndex = type;
        VkDeviceMemory image_mem{};
        CHECK(vkAllocateMemory(device, &mai, nullptr, &image_mem) == VK_SUCCESS);
        CHECK(vkBindImageMemory(device, image, image_mem, 0) == VK_SUCCESS);
        VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        ivci.image = image, ivci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        ivci.format = uint_view ? VK_FORMAT_R8G8B8A8_UINT : VK_FORMAT_R8G8B8A8_UNORM;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, l.layers};
        VkImageView view{};
        CHECK(vkCreateImageView(device, &ivci, nullptr, &view) == VK_SUCCESS);

        VkDescriptorBufferInfo dbi{in.buffer, 0, l.swz.size()};
        VkDescriptorImageInfo dii{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet writes[2]{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, writes[0].dstSet = set, writes[0].dstBinding = 0;
        writes[0].descriptorCount = 1, writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, writes[0].pBufferInfo = &dbi;
        writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, writes[1].dstSet = set, writes[1].dstBinding = 1;
        writes[1].descriptorCount = 1, writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, writes[1].pImageInfo = &dii;
        vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);

        CHECK(vkResetCommandBuffer(cmd, 0) == VK_SUCCESS);
        VkCommandBufferBeginInfo cbbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        CHECK(vkBeginCommandBuffer(cmd, &cbbi) == VK_SUCCESS);
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image, barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, l.layers};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_layout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd, pipe_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(AstcPush), &l.push);
        vkCmdDispatch(cmd, (l.bx + 7u) / 8u, (l.by + 7u) / 8u, l.layers);
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL, barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, l.layers};
        region.imageExtent = {l.w, l.h, 1u};
        vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buffer, 1, &region);
        CHECK(vkEndCommandBuffer(cmd) == VK_SUCCESS);
        CHECK(vkResetFences(device, 1, &fence) == VK_SUCCESS);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1, si.pCommandBuffers = &cmd;
        CHECK(vkQueueSubmit(queue, 1, &si, fence) == VK_SUCCESS);
        CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 60000000000ull) == VK_SUCCESS);
        std::vector<uint8_t> out(out_bytes);
        std::memcpy(out.data(), rb.ptr, out_bytes);

        vkDestroyImageView(device, view, nullptr);
        vkDestroyImage(device, image, nullptr);
        vkFreeMemory(device, image_mem, nullptr);
        free_buf(rb);
        free_buf(in);
        return out;
    }

    void close() {
        if (!loader) return;
        if (device) {
            vkDestroyFence(device, fence, nullptr);
            vkDestroyCommandPool(device, cmd_pool, nullptr);
            vkDestroyDescriptorPool(device, pool, nullptr);
            vkDestroyPipeline(device, pipeline, nullptr);
            vkDestroyPipelineLayout(device, pipe_layout, nullptr);
            vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
            for (VkPipeline p : {conv_small, conv_large, enc_pipe, split_dec, split_enc[0], split_enc[1]})
                if (p) vkDestroyPipeline(device, p, nullptr);
            if (split_pool) vkDestroyDescriptorPool(device, split_pool, nullptr);
            if (conv_layout) vkDestroyPipelineLayout(device, conv_layout, nullptr);
            if (enc_layout) vkDestroyPipelineLayout(device, enc_layout, nullptr);
            if (conv_set_layout) vkDestroyDescriptorSetLayout(device, conv_set_layout, nullptr);
            if (enc_set_layout) vkDestroyDescriptorSetLayout(device, enc_set_layout, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (messenger && destroy_messenger) destroy_messenger(instance, messenger, nullptr);
        if (instance) vkDestroyInstance(instance, nullptr);
#ifdef _WIN32
        FreeLibrary(static_cast<HMODULE>(loader));
#else
        dlclose(loader);
#endif
        loader = nullptr;
    }
};

// ---- the cases

/// Compare two RGBA buffers exactly; prints the first few differing texels; returns how many texels differ
uint64_t compare(const char* label, const std::vector<uint8_t>& got, const std::vector<uint8_t>& want, const Level& l) {
    CHECK(got.size() == want.size());
    uint64_t bad = 0;
    for (size_t i = 0; i < got.size(); i += 4) {
        if (!std::memcmp(&got[i], &want[i], 4)) continue;
        if (bad++ < 1) {
            const size_t t = i / 4;
            const uint32_t x = (uint32_t)(t % l.w), y = (uint32_t)(t / l.w % l.h), z = (uint32_t)(t / ((size_t)l.w * l.h));
            std::fprintf(stderr, "MISMATCH %s %ux%u at (%u,%u) layer %u, block (%u,%u): gpu=(%u,%u,%u,%u) texdecode=(%u,%u,%u,%u)\n", label,
                         l.bw, l.bh, x, y, z, x / l.bw, y / l.bh, got[i], got[i + 1], got[i + 2], got[i + 3], want[i], want[i + 1], want[i + 2],
                         want[i + 3]);
        }
    }
    return bad;
}


// ---- the converter's checks (sections 4 to 7)

/// The texel of an RGBA8 level (w x h x layers) at (x, y) of layer z
const uint8_t* texel_at(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h, uint32_t x, uint32_t y, uint32_t z) {
    return &rgba[(((size_t)z * h + y) * w + x) * 4];
}

/// The converter's kTexels output against the exact decode: each BC block's 16 words must be the level's texels at the block's
/// texel positions, a position past the last column or row read at that column or row. Returns the texels that differ; ok_blocks
/// (when given) gets, per ASTC block of layer 0, whether all its texels were right
uint64_t check_tile(const char* label, const std::vector<uint32_t>& got, const std::vector<uint8_t>& want, const Level& l,
                    std::vector<uint8_t>* ok_blocks = nullptr) {
    const uint32_t cols = (l.w + 3) / 4, rows = (l.h + 3) / 4;
    CHECK(got.size() == (size_t)cols * rows * l.layers * 16);
    if (ok_blocks) ok_blocks->assign((size_t)l.bx * l.by, 1);
    uint64_t bad = 0;
    for (uint32_t z = 0; z < l.layers; z++)
        for (uint32_t by = 0; by < rows; by++)
            for (uint32_t bx = 0; bx < cols; bx++)
                for (uint32_t k = 0; k < 16; k++) {
                    const uint32_t x = std::min(bx * 4 + k % 4, l.w - 1), y = std::min(by * 4 + k / 4, l.h - 1);
                    const uint8_t* e = texel_at(want, l.w, l.h, x, y, z);
                    const uint32_t word = got[(((size_t)z * rows + by) * cols + bx) * 16 + k];
                    const uint32_t expect = e[0] | e[1] << 8 | e[2] << 16 | (uint32_t)e[3] << 24;
                    if (word == expect) continue;
                    if (ok_blocks && z == 0) (*ok_blocks)[(size_t)(y / l.bh) * l.bx + x / l.bw] = 0;
                    if (bad++ < 1)
                        std::fprintf(stderr, "MISMATCH %s %ux%u level %ux%u: BC block (%u,%u) layer %u texel %u (level %u,%u): tile=%08x "
                                     "texdecode=%08x\n", label, l.bw, l.bh, l.w, l.h, bx, by, z, k, x, y, word, expect);
                }
    return bad;
}

// A BC3 block decoded from the format's definition: the alpha block (eight values when a0 > a1, else six and 0 and 255; the
// ramps exact) and the colour block in the four-colour mode BC3 always decodes (5:6:5 widened by repeating the top bits, the
// thirds exact)
void bc3_decode(const uint32_t w[4], float out[16][4]) {
    const uint32_t a0 = w[0] & 255, a1 = (w[0] >> 8) & 255;
    float ap[8];
    ap[0] = (float)a0, ap[1] = (float)a1;
    if (a0 > a1) {
        for (int k = 2; k < 8; k++) ap[k] = ((8 - k) * ap[0] + (k - 1) * ap[1]) / 7.0f;
    } else {
        for (int k = 2; k < 6; k++) ap[k] = ((6 - k) * ap[0] + (k - 1) * ap[1]) / 5.0f;
        ap[6] = 0, ap[7] = 255;
    }
    const uint64_t abits = (uint64_t)w[0] >> 16 | (uint64_t)w[1] << 16;
    float p[4][3];
    for (int e = 0; e < 2; e++) {
        const uint32_t c = e ? w[2] >> 16 : w[2] & 0xFFFF, r = c >> 11, g = (c >> 5) & 63, b = c & 31;
        p[e][0] = (float)(r << 3 | r >> 2), p[e][1] = (float)(g << 2 | g >> 4), p[e][2] = (float)(b << 3 | b >> 2);
    }
    for (int k = 0; k < 3; k++) p[2][k] = (2 * p[0][k] + p[1][k]) / 3.0f, p[3][k] = (p[0][k] + 2 * p[1][k]) / 3.0f;
    for (int i = 0; i < 16; i++) {
        const uint32_t ci = (w[3] >> (2 * i)) & 3;
        for (int k = 0; k < 3; k++) out[i][k] = p[ci][k];
        out[i][3] = ap[(abits >> (3 * i)) & 7];
    }
}

/// Squared errors of BC3 blocks (cols x rows x layers, 4 words each) against the exact texels (w x h x layers), colour and alpha
struct Psnr {
    double sse_colour = 0, sse_alpha = 0, worst_block = 0;
    uint64_t texels = 0;
    void add(const std::vector<uint32_t>& blocks, const std::vector<uint8_t>& want, uint32_t w, uint32_t h, uint32_t layers) {
        const uint32_t cols = (w + 3) / 4, rows = (h + 3) / 4;
        CHECK(blocks.size() == (size_t)cols * rows * layers * 4);
        for (uint32_t z = 0; z < layers; z++)
            for (uint32_t by = 0; by < rows; by++)
                for (uint32_t bx = 0; bx < cols; bx++) {
                    float d[16][4];
                    bc3_decode(&blocks[(((size_t)z * rows + by) * cols + bx) * 4], d);
                    double block = 0;
                    uint32_t n = 0;
                    for (uint32_t k = 0; k < 16; k++) {
                        const uint32_t x = bx * 4 + k % 4, y = by * 4 + k / 4;
                        if (x >= w || y >= h) continue;
                        const uint8_t* e = texel_at(want, w, h, x, y, z);
                        for (int c = 0; c < 3; c++) {
                            const double diff = d[k][c] - e[c];
                            sse_colour += diff * diff, block += diff * diff;
                        }
                        sse_alpha += (d[k][3] - e[3]) * (d[k][3] - e[3]);
                        texels++, n++;
                    }
                    worst_block = std::max(worst_block, block / (3.0 * n));
                }
    }
    static double db(double mse) { return mse <= 0 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse); }
    double colour() const { return db(sse_colour / (3.0 * (double)std::max<uint64_t>(1, texels))); }
    double alpha() const { return db(sse_alpha / (double)std::max<uint64_t>(1, texels)); }
    double worst() const { return db(worst_block); }
};

/// A legal one-partition LDR block with a 3 x 3 weight grid (32 weight levels: 45 bits, the specification wants 24 to 96) and RGBA
/// endpoints (colour mode 12, 8-bit values: 64 bits): the decoder fills the block bilinearly from the grid. e0 and e1 are the
/// endpoints (weight 0 and 31), w the grid's weights, row by row. Endpoints whose RGB sum falls are swapped and the weights turned,
/// so blue contraction never applies
hand::Block ramp_block(uint8_t e0[4], uint8_t e1[4], uint32_t w[9]) {
    if (e1[0] + e1[1] + e1[2] < e0[0] + e0[1] + e0[2]) {
        for (int c = 0; c < 4; c++) std::swap(e0[c], e1[c]);
        for (int i = 0; i < 9; i++) w[i] = 31 - w[i];
    }
    hand::Block blk;
    hand::set_bits(blk, 0, 11, hand::encode_block_mode(3, 3, 7, true, false));   // (3 x 3 grid; range 7 with the high bit: 32 levels)
    hand::set_bits(blk, 11, 2, 0);                                                  // (one partition)
    hand::set_bits(blk, 13, 4, 12);                                                 // (colour mode 12: RGBA direct)
    const uint8_t v[8] = {e0[0], e1[0], e0[1], e1[1], e0[2], e1[2], e0[3], e1[3]};
    for (int i = 0; i < 8; i++) hand::set_bits(blk, 17 + 8 * i, 8, v[i]);
    for (uint32_t i = 0; i < 9; i++)   // (the weights from the top bit down, each value's lowest bit first)
        for (uint32_t k = 0; k < 5; k++) hand::set_bits(blk, 127 - (5 * i + k), 1, (w[i] >> k) & 1);
    return blk;
}

std::vector<uint8_t> synthetic_blocks(int kind, uint32_t bw, uint32_t bh, uint32_t w, uint32_t h, uint32_t layers);
/// A synthetic level is what it says: no illegal block; gradients smooth (no step over 6 between neighbours) yet never flat (a
/// layer's texels span 64 or more in some channel, the faint third layer 8); flats one colour a layer; edges two colours or more
void check_synthetic(int kind, const Level& l, const std::vector<uint8_t>& rgba) {
    std::vector<uint8_t> scratch(rgba.size());
    CHECK(mkwvk::texdecode::astc_decode(l.linear, l.w, l.h, l.layers, l.bw, l.bh, false, scratch, mkwvk::texdecode::kErrorMagenta) == 0);
    for (uint32_t z = 0; z < l.layers; z++) {
        int lo[4] = {255, 255, 255, 255}, hi[4] = {}, step = 0;
        std::set<uint32_t> colours;
        for (uint32_t y = 0; y < l.h; y++)
            for (uint32_t x = 0; x < l.w; x++) {
                const uint8_t* t = texel_at(rgba, l.w, l.h, x, y, z);
                colours.insert(t[0] | t[1] << 8 | t[2] << 16 | (uint32_t)t[3] << 24);
                for (int c = 0; c < 4; c++) {
                    lo[c] = std::min(lo[c], (int)t[c]), hi[c] = std::max(hi[c], (int)t[c]);
                    if (x) step = std::max(step, std::abs((int)t[c] - (int)texel_at(rgba, l.w, l.h, x - 1, y, z)[c]));
                    if (y) step = std::max(step, std::abs((int)t[c] - (int)texel_at(rgba, l.w, l.h, x, y - 1, z)[c]));
                }
            }
        const int span = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], hi[3] - lo[3]});
        if (kind == 0) CHECK(step <= 6 && span >= (z % 3 == 2 ? 8 : 64));
        if (kind == 1) CHECK(colours.size() == 1);
        if (kind == 2) CHECK(colours.size() >= 2);
    }
}

/// Synthetic levels of ASTC blocks (bw x bh, w x h x 3 layers): kind 0 gradients (a smooth ramp a layer, colour, colour and alpha,
/// a faint one), 1 flats (one colour a layer: opaque, half and fully transparent), 2 edges (void extents in stripes and checks of
/// three colours, alpha 255, 0 and 128: sharp edges wherever the ASTC grid is not the BC grid)
std::vector<uint8_t> synthetic_blocks(int kind, uint32_t bw, uint32_t bh, uint32_t w, uint32_t h, uint32_t layers) {
    const uint32_t bx = (w + bw - 1) / bw, by = (h + bh - 1) / bh;
    std::vector<uint8_t> out((size_t)bx * by * layers * 16);
    for (uint32_t z = 0; z < layers; z++)
        for (uint32_t j = 0; j < by; j++)
            for (uint32_t i = 0; i < bx; i++) {
                hand::Block blk;
                if (kind == 0) {
                    static const uint8_t kFrom[3][4] = {{10, 40, 220, 255}, {200, 30, 60, 20}, {120, 128, 110, 255}};
                    static const uint8_t kTo[3][4] = {{250, 200, 30, 255}, {40, 230, 90, 240}, {136, 140, 120, 255}};
                    static const float kDir[3][2] = {{1.0f, 0.15f}, {0.6f, 0.8f}, {0.1f, 1.0f}};
                    const float* dir = kDir[z % 3];
                    const float span = dir[0] * (float)(w - 1) + dir[1] * (float)(h - 1);
                    float sc[9];   // (the ramp's position at each grid point: the block's corners, edges' middles and centre)
                    for (int c = 0; c < 9; c++) {
                        const float x = (float)i * bw + (float)(c % 3) * (bw - 1) / 2.0f, y = (float)j * bh + (float)(c / 3) * (bh - 1) / 2.0f;
                        sc[c] = std::clamp((dir[0] * x + dir[1] * y) / span, 0.0f, 1.0f);
                    }
                    const float lo = *std::min_element(sc, sc + 9), hi = *std::max_element(sc, sc + 9);
                    uint8_t e0[4], e1[4];
                    for (int c = 0; c < 4; c++) {
                        e0[c] = (uint8_t)std::lround(kFrom[z % 3][c] + (kTo[z % 3][c] - kFrom[z % 3][c]) * lo);
                        e1[c] = (uint8_t)std::lround(kFrom[z % 3][c] + (kTo[z % 3][c] - kFrom[z % 3][c]) * hi);
                    }
                    uint32_t wt[9];
                    for (int c = 0; c < 9; c++) wt[c] = hi > lo ? (uint32_t)std::lround(31.0f * (sc[c] - lo) / (hi - lo)) : 0;
                    blk = ramp_block(e0, e1, wt);
                } else if (kind == 1) {
                    static const uint16_t kFlat[3][4] = {{0x3A3A, 0x9C9C, 0xD1D1, 0xFFFF}, {0xF0F0, 0x2020, 0x6464, 0x8080}, {0x5555, 0x5555, 0x5555, 0}};
                    const uint16_t* c = kFlat[z % 3];
                    blk = hand::make_void_extent(c[0], c[1], c[2], c[3]);
                } else {
                    static const uint16_t kEdge[3][4] = {{0xFFFF, 0x1010, 0x1010, 0xFFFF}, {0x0000, 0x0000, 0x0000, 0x0000}, {0x2020, 0xE0E0, 0x8080, 0x8080}};
                    const uint32_t pick = z == 0 ? i % 3 : z == 1 ? (i + j) % 2 : (i / 2 + j) % 3;
                    const uint16_t* c = kEdge[pick];
                    blk = hand::make_void_extent(c[0], c[1], c[2], c[3]);
                }
                std::memcpy(&out[(((size_t)z * by + j) * bx + i) * 16], blk.b, 16);
            }
    return out;
}

/// The vector blocks of one footprint, as a level 32 blocks wide with no clipping (the last row repeats the first block)
Level vector_level(const std::vector<Vector>& vectors, uint32_t bw, uint32_t bh, bool srgb, std::vector<uint32_t>& index) {
    index.clear();
    for (uint32_t i = 0; i < vectors.size(); i++)
        if (vectors[i].bw == bw && vectors[i].bh == bh) index.push_back(i);
    CHECK(!index.empty());
    const uint32_t bx = 32, by = ((uint32_t)index.size() + bx - 1) / bx;
    std::vector<uint8_t> blocks((size_t)bx * by * 16);
    for (size_t k = 0; k < (size_t)bx * by; k++) std::memcpy(&blocks[k * 16], vectors[index[k < index.size() ? k : 0]].block, 16);
    return make_level(bw, bh, bx * bw, by * bh, 1, 1, true, srgb, std::move(blocks));
}

/// The vector file against astcenc's own answers, on the CPU: texdecode equals astcenc on every legal vector block (so it is a
/// reference), and the file has every footprint
void check_vectors_cpu(const std::vector<Vector>& vectors) {
    std::set<uint32_t> footprints;
    uint64_t legal = 0;
    for (const Vector& v : vectors) {
        footprints.insert(v.bw << 8 | v.bh);
        for (int mode = 0; mode < 2; mode++) {
            uint8_t out[12 * 12 * 4];
            const bool ok = mkwvk::texdecode::astc_decode_block(v.block, v.bw, v.bh, mode == 1, out, mkwvk::texdecode::kErrorMagenta);
            const bool astcenc_bad = v.flags >> mode & 1;
            CHECK(ok != astcenc_bad);
            CHECK(fnv(out, v.bw * v.bh * 4) == v.sum[mode]);
            legal += !astcenc_bad;
        }
    }
    CHECK(footprints.size() == 14);
    CHECK(legal > vectors.size());
}

/// the hand-built blocks mean what they were built to: the two illegal ones are illegal, the rest decode to something not black
void check_hand_blocks_cpu() {
    uint64_t texels = 0;
    for (const auto& fp : kFootprints) {
        const uint32_t bw = fp[0], bh = fp[1], w = bw * 4 + 3, h = bh * 3 + 1, bx = (w + bw - 1) / bw, by = (h + bh - 1) / bh;
        const std::vector<uint8_t> blocks = hand::image_blocks(bw, bh, bx, by, 0);
        std::vector<uint8_t> rgba((size_t)w * h * 4);
        const int64_t bad = mkwvk::texdecode::astc_decode(blocks, w, h, 1, bw, bh, false, rgba, mkwvk::texdecode::kErrorMagenta);
        CHECK(bad == 2);   // (blocks 2 and 3)
        uint8_t one[12 * 12 * 4];
        for (uint32_t i = 4; i < bx * by; i++)
            CHECK(mkwvk::texdecode::astc_decode_block(&blocks[(size_t)i * 16], bw, bh, false, one));
        texels += (uint64_t)w * h;
    }
    CHECK(texels > 0);
}

/// The synthetic levels (sections 5 and 7) are legal and what they say, every footprint, on the CPU
void check_synthetic_cpu() {
    for (const auto& fp : kFootprints)
        for (int kind = 0; kind < 3; kind++) {
            const Level l = make_level(fp[0], fp[1], 102, 75, 3, 1, true, false, synthetic_blocks(kind, fp[0], fp[1], 102, 75, 3));
            check_synthetic(kind, l, reference(l));
        }
}

int run_cpu_only(const std::vector<Vector>& vectors) {
    CHECK(sizeof(ASTC_DECODER_COMP_SPV) >= 20u && sizeof(ASTC_DECODER_COMP_SPV) % 4u == 0u && ASTC_DECODER_COMP_SPV[0] == 0x07230203u);
    CHECK(sizeof(ASTC_BC3_COMP_SPV) >= 20u && sizeof(ASTC_BC3_COMP_SPV) % 4u == 0u && ASTC_BC3_COMP_SPV[0] == 0x07230203u);
    CHECK(sizeof(BC3_ENCODER_COMP_SPV) >= 20u && sizeof(BC3_ENCODER_COMP_SPV) % 4u == 0u && BC3_ENCODER_COMP_SPV[0] == 0x07230203u);
    (void)shader_stores_uint();
    check_vectors_cpu(vectors);
    check_hand_blocks_cpu();
    check_synthetic_cpu();
    // the level builder's layout is texdecode's block-linear one
    std::vector<uint8_t> blocks(8 * 9 * 3 * 16, 7);
    (void)make_level(5, 5, 40, 45, 3, 2, true, false, blocks);
    std::printf("PASS: the vectors (%zu blocks) equal astcenc on the CPU, the hand-built and synthetic blocks mean what they were built "
                "to, SPIR-V valid (%zu, %zu and %zu bytes); GPU execution not requested\n",
                vectors.size(), sizeof(ASTC_DECODER_COMP_SPV), sizeof(ASTC_BC3_COMP_SPV), sizeof(BC3_ENCODER_COMP_SPV));
    return 0;
}

int run_gpu(const std::vector<Vector>& vectors, const char* device, bool print_table) {
    check_vectors_cpu(vectors);
    check_hand_blocks_cpu();
    check_synthetic_cpu();
    Gpu gpu;
    const int opened = gpu.open(device);
    if (opened) {
        gpu.close();
        return opened == 2 ? 0 : 1;
    }
    bool failed = false;

    // 1. the vectors, per footprint and decode mode
    Table table;
    uint64_t decodes = 0, exact = 0;
    for (const auto& fp : kFootprints) {
        const uint32_t bw = fp[0], bh = fp[1];
        for (int mode = 0; mode < 2; mode++) {
            std::vector<uint32_t> index;
            const Level l = vector_level(vectors, bw, bh, mode == 1, index);
            const std::vector<uint8_t> got = gpu.decode(l), want = reference(l);
            for (size_t k = 0; k < index.size(); k++) {
                const uint32_t bxk = (uint32_t)(k % l.bx), byk = (uint32_t)(k / l.bx);
                uint8_t g[12 * 12 * 4], r[12 * 12 * 4];
                for (uint32_t t = 0; t < bw * bh; t++) {
                    const size_t at = ((size_t)(byk * bh + t / bw) * l.w + bxk * bw + t % bw) * 4;
                    std::memcpy(g + 4 * t, &got[at], 4);
                    std::memcpy(r + 4 * t, &want[at], 4);
                }
                uint8_t scratch[12 * 12 * 4];
                const bool ok = mkwvk::texdecode::astc_decode_block(vectors[index[k]].block, bw, bh, mode == 1, scratch, kErrorTransparent);
                table.add(classify(vectors[index[k]].block, bw, bh, ok), g, r, bw * bh, mode ? "sRGB  " : "linear", index[k]);
                decodes++;
                exact += !std::memcmp(g, r, (size_t)bw * bh * 4);
            }
        }
    }
    if (exact != decodes) {
        std::printf("FAIL: %llu of %llu astcenc vector block decodes differ on the GPU\n", (unsigned long long)(decodes - exact),
                    (unsigned long long)decodes);
        table.print(true);
        failed = true;
    } else {
        if (print_table) table.print(false);
        std::printf("PASS: %llu astcenc vector block decodes bit-exact on the GPU, 14 footprints, linear and sRGB\n", (unsigned long long)decodes);
    }

    // 2. whole levels made of vector blocks (kept, with the hand-built ones of 3, for the converter's sections)
    std::vector<Level> kept_levels;
    {
        uint64_t levels = 0, bad = 0;
        for (const auto& fp : kFootprints) {
            const uint32_t bw = fp[0], bh = fp[1];
            for (int variant = 0; variant < 4; variant++) {
                const uint32_t tile_h = variant == 0 ? 0 : variant == 1 ? 1 : 2, w = 29, h = 13, layers = 3;
                const bool srgb = variant == 1 || variant == 3;
                const uint32_t bx = (w + bw - 1) / bw, by = (h + bh - 1) / bh;
                std::vector<uint8_t> blocks;
                uint32_t at = variant * 5u;
                for (uint32_t n = 0; n < bx * by * layers; n++) {
                    while (vectors[at].bw != bw || vectors[at].bh != bh) at = (at + 1) % (uint32_t)vectors.size();
                    blocks.insert(blocks.end(), vectors[at].block, vectors[at].block + 16);
                    at = (at + 7) % (uint32_t)vectors.size();
                }
                const Level l = make_level(bw, bh, w, h, layers, tile_h, true, srgb, std::move(blocks));
                bad += compare(srgb ? "level sRGB" : "level linear", gpu.decode(l), reference(l), l);
                kept_levels.push_back(l);
                levels++;
            }
        }
        // a binding that ends early: the blocks it does not hold decode as zero blocks (illegal: the error colour)
        for (int srgb = 0; srgb < 2; srgb++) {
            const uint32_t bw = 5, bh = 5, w = 40, h = 40;
            std::vector<uint8_t> blocks;
            std::vector<uint32_t> index;
            const Level full = vector_level(vectors, bw, bh, srgb != 0, index);
            blocks.assign(full.linear.begin(), full.linear.begin() + 8 * 8 * 16);
            Level l = make_level(bw, bh, w, h, 1, 0, true, srgb != 0, blocks);
            l.swz.resize(512);   // (the second GOB of the row, blocks 4..7, is not there)
            for (uint32_t y = 0; y < 8; y++) std::memset(&l.linear[((size_t)y * 8 + 4) * 16], 0, 4 * 16);
            bad += compare("short binding", gpu.decode(l), reference(l), l);
            kept_levels.push_back(l);
            levels++;
        }
        if (bad) {
            std::printf("FAIL: %llu texels of %llu whole levels differ from texdecode\n", (unsigned long long)bad, (unsigned long long)levels);
            failed = true;
        } else {
            std::printf("PASS: %llu whole levels bit-exact against texdecode: layers, edge blocks, GOB tiles, a short binding\n",
                        (unsigned long long)levels);
        }
    }

    // 3. the hand-built blocks (Longshot #2194's cases)
    {
        uint64_t levels = 0, bad = 0;
        for (size_t d = 0; d < kFootprints.size(); d++) {
            const uint32_t bw = kFootprints[d][0], bh = kFootprints[d][1], w = bw * 4 + 3, h = bh * 3 + 1;
            const uint32_t bx = (w + bw - 1) / bw, by = (h + bh - 1) / bh;
            struct Variant { bool native, srgb; uint32_t tile_h; };
            for (const Variant v : {Variant{false, false, 0}, Variant{true, false, 0}, Variant{true, true, 0}, Variant{true, true, 2}}) {
                const Level l = make_level(bw, bh, w, h, 1, v.tile_h, v.native, v.srgb,
                                           hand::image_blocks(bw, bh, bx, by, (uint32_t)d * 2u + (v.native ? 1u : 0u)));
                bad += compare(v.srgb ? "hand sRGB" : "hand linear", gpu.decode(l), reference(l), l);
                kept_levels.push_back(l);
                levels++;
            }
        }
        if (bad) {
            std::printf("FAIL: %llu texels of %llu hand-built levels differ from texdecode\n", (unsigned long long)bad, (unsigned long long)levels);
            failed = true;
        } else {
            std::printf("PASS: %llu hand-built levels bit-exact against texdecode: void extents, illegal blocks, 1-4 partitions, two planes, grids\n",
                        (unsigned long long)levels);
        }
    }


    // 4.-7. the one-pass converter (and the image encoder), on the same levels and more
    {
        using namespace mkwvk::astc_convert;
        uint64_t guards = 0, tile_bad = 0, tile_levels = 0, differ = 0, bc3_levels = 0, bc3_blocks = 0;
        std::map<std::string, Psnr> psnr;   // (by case and footprint)
        // (the two steps, RX_VK_ASTC_BC_SPLIT, on the same levels: their texels against the exact decode, no tolerance; their BC3 with
        // the converter's encode half byte-equal to the converter's; with the cheaper one, within the same floors)
        uint64_t split_guards = 0, split_texels_bad = 0, split_levels = 0, split_differ = 0;
        std::map<std::string, Psnr> psnr_fast;
        /// tile (kTexels) against the exact decode; BC3 (kBc3) against the same module fed the exact decode (kFromTexels); the two
        /// steps beside them (not for the large class's second run of a small footprint: the steps have no tile)
        auto run_level = [&](const char* label, const Level& l, const std::vector<uint8_t>& want, bool large,
                             std::vector<uint8_t>* ok, Psnr* into, Psnr* into_fast = nullptr) {
            tile_bad += check_tile(label, gpu.convert(l, kTexels, nullptr, large, guards), want, l, ok);
            tile_levels++;
            const std::vector<uint32_t> one = gpu.convert(l, kBc3, nullptr, large, guards);
            const std::vector<uint32_t> two = gpu.convert(l, kFromTexels, &want, large, guards);
            uint64_t d = 0;
            for (size_t b = 0; b < one.size() / 4; b++) d += std::memcmp(&one[b * 4], &two[b * 4], 16) != 0;
            if (d && !differ)
                std::fprintf(stderr, "MISMATCH %s %ux%u level %ux%u x%u: %llu BC3 blocks differ from the separate pass's\n", label, l.bw,
                             l.bh, l.w, l.h, l.layers, (unsigned long long)d);
            differ += d, bc3_levels++, bc3_blocks += one.size() / 4;
            if (into) into->add(one, want, l.w, l.h, l.layers);
            if (!large) {
                const Gpu::Split full = gpu.split(l, 0, split_guards), fast = gpu.split(l, 1, split_guards);
                uint64_t bad = 0;
                for (size_t i = 0; i < full.texels.size(); i++) {
                    const uint8_t* e = &want[i * 4];
                    const uint32_t expect = e[0] | e[1] << 8 | e[2] << 16 | (uint32_t)e[3] << 24;
                    bad += full.texels[i] != expect || fast.texels[i] != expect;
                }
                if (bad && !split_texels_bad)
                    std::fprintf(stderr, "MISMATCH %s %ux%u level %ux%u x%u: %llu texels of the two steps' decode differ from texdecode\n", label,
                                 l.bw, l.bh, l.w, l.h, l.layers, (unsigned long long)bad);
                uint64_t sd = 0;
                for (size_t b = 0; b < one.size() / 4; b++) sd += std::memcmp(&one[b * 4], &full.blocks[b * 4], 16) != 0;
                if (sd && !split_differ)
                    std::fprintf(stderr, "MISMATCH %s %ux%u level %ux%u x%u: %llu BC3 blocks of the two steps differ from the converter's\n",
                                 label, l.bw, l.bh, l.w, l.h, l.layers, (unsigned long long)sd);
                split_texels_bad += bad, split_differ += sd, split_levels++;
                if (into_fast) into_fast->add(fast.blocks, want, l.w, l.h, l.layers);
            }
            return one;
        };
        auto key = [](const char* what, uint32_t bw, uint32_t bh) {
            char k[64];
            std::snprintf(k, sizeof k, "%s %2ux%-2u", what, bw, bh);
            return std::string(k);
        };

        // 4 and 5 on the vectors: each vector block's texels in the tile, per footprint and decode mode
        uint64_t decodes = 0, exact = 0;
        for (const auto& fp : kFootprints) {
            for (int mode = 0; mode < 2; mode++) {
                std::vector<uint32_t> index;
                const Level l = vector_level(vectors, fp[0], fp[1], mode == 1, index);
                std::vector<uint8_t> ok;
                run_level(mode ? "vectors sRGB" : "vectors linear", l, reference(l), false, &ok, &psnr[key("vectors", fp[0], fp[1])],
                          &psnr_fast[key("vectors", fp[0], fp[1])]);
                for (size_t k = 0; k < index.size(); k++) decodes++, exact += ok[k];
            }
        }
        if (exact != decodes || tile_bad) {
            std::printf("FAIL: %llu of %llu astcenc vector block decodes differ in the one-pass converter's tile\n",
                        (unsigned long long)(decodes - exact), (unsigned long long)decodes);
            failed = true;
        } else {
            std::printf("PASS: %llu astcenc vector block decodes bit-exact in the one-pass converter's tile, 14 footprints, linear and sRGB\n",
                        (unsigned long long)decodes);
        }
        // 4 and 5 on the whole and the hand-built levels
        {
            const uint64_t before = tile_bad, levels_before = tile_levels;
            for (const Level& l : kept_levels) run_level(l.push.srgb ? "level sRGB" : "level linear", l, reference(l), false, nullptr, nullptr);
            if (tile_bad != before) {
                std::printf("FAIL: %llu texels of %llu whole and hand-built levels differ in the converter's tile\n",
                            (unsigned long long)(tile_bad - before), (unsigned long long)(tile_levels - levels_before));
                failed = true;
            } else {
                std::printf("PASS: %llu whole and hand-built levels bit-exact in the converter's tile, the edge rule included\n",
                            (unsigned long long)(tile_levels - levels_before));
            }
        }
        // 6. tile edges: every footprint, sizes from 1 x 1 to past two tiles, 1 and 3 layers, both tile classes
        {
            const uint64_t before = tile_bad, levels_before = tile_levels;
            uint32_t at = 3;
            for (const auto& fp : kFootprints) {
                const uint32_t bw = fp[0], bh = fp[1];
                const Tile t = tile_of(bw, bh);
                const uint32_t tw = t.gx * bw, th = t.gy * bh;
                const uint32_t sizes[][2] = {{1, 1}, {2, 3}, {3, 1}, {bw + 1, bh + 2}, {4, 4}, {7, 5}, {tw - 1, th + 1},
                                             {tw + 1, th - 1}, {tw, th}, {2 * tw + 3, 2 * th - 5}, {3 * tw - 1, 9}};
                int n = 0;
                for (const auto& sz : sizes)
                    for (uint32_t layers : {1u, 3u})
                        for (int cls = 0; cls < (t.cap == kTileSmall ? 2 : 1); cls++, n++) {
                            const uint32_t w = sz[0], h = sz[1], bx = (w + bw - 1) / bw, by = (h + bh - 1) / bh;
                            std::vector<uint8_t> blocks;
                            for (uint32_t k = 0; k < bx * by * layers; k++) {
                                while (vectors[at].bw != bw || vectors[at].bh != bh) at = (at + 1) % (uint32_t)vectors.size();
                                blocks.insert(blocks.end(), vectors[at].block, vectors[at].block + 16);
                                at = (at + 5) % (uint32_t)vectors.size();
                            }
                            const Level l = make_level(bw, bh, w, h, layers, (uint32_t)n % 3, true, n % 2 == 1, std::move(blocks));
                            run_level(cls ? "edge, large class" : "edge", l, reference(l), cls == 1, nullptr, nullptr);
                        }
            }
            if (tile_bad != before || guards) {
                std::printf("FAIL: tile edges: %llu texels differ in %llu levels; %llu output words written outside the levels' blocks\n",
                            (unsigned long long)(tile_bad - before), (unsigned long long)(tile_levels - levels_before), (unsigned long long)guards);
                failed = true;
            } else {
                std::printf("PASS: %llu tile-edge levels: every footprint, 1x1 to past two tiles, 1 and 3 layers, both tile classes, "
                            "nothing written around them\n", (unsigned long long)(tile_levels - levels_before));
            }
        }
        // 5 and 7 on synthetic levels: gradients, flats, edges; then the image encoder on the same exact decode, a region of a
        // larger image (other texels around it, other layers before and after)
        uint64_t image_levels = 0, image_same = 0, image_blocks = 0, image_guards = 0, image_moved = 0;
        std::map<std::string, Psnr> image_psnr;
        static const char* const kKinds[3] = {"gradients", "flats", "edges"};
        for (const auto& fp : kFootprints) {
            const uint32_t bw = fp[0], bh = fp[1], w = 102, h = 75, layers = 3;   // (not whole BC blocks either way: the edge rule)
            for (int kind = 0; kind < 3; kind++) {
                const Level l = make_level(bw, bh, w, h, layers, 1, true, false, synthetic_blocks(kind, bw, bh, w, h, layers));
                const std::vector<uint8_t> want = reference(l);
                check_synthetic(kind, l, want);
                const std::vector<uint32_t> one = run_level(kKinds[kind], l, want, false, nullptr, &psnr[key(kKinds[kind], bw, bh)],
                                                            &psnr_fast[key(kKinds[kind], bw, bh)]);
                const uint32_t iw = w + 9, ih = h + 5, il = layers + 2, sx = 5, sy = 3;
                std::vector<uint8_t> image((size_t)iw * ih * il * 4);
                uint32_t st = 12345u + (uint32_t)kind;
                for (uint8_t& b : image) st ^= st << 13, st ^= st >> 17, st ^= st << 5, b = (uint8_t)st;
                for (uint32_t z = 0; z < layers; z++)
                    for (uint32_t y = 0; y < h; y++)
                        std::memcpy(&image[(((size_t)(z + 1) * ih + y + sy) * iw + sx) * 4], texel_at(want, w, h, 0, y, z), (size_t)w * 4);
                const std::vector<uint32_t> enc = gpu.encode_image(image, iw, ih, il, (int32_t)sx, (int32_t)sy, 1, w, h, layers, image_guards);
                image_psnr[key(kKinds[kind], bw, bh)].add(enc, want, w, h, layers);
                // (the same region as an image of its own: the same blocks, so nothing outside the region was read)
                image_moved += enc != gpu.encode_image(want, w, h, layers, 0, 0, 0, w, h, layers, image_guards);
                for (size_t b = 0; b < enc.size() / 4; b++) image_same += !std::memcmp(&enc[b * 4], &one[b * 4], 16);
                image_blocks += enc.size() / 4, image_levels++;
            }
        }
        if (differ) {
            std::printf("FAIL: %llu of %llu BC3 blocks from the converter differ from the same encode half fed texdecode's decode\n",
                        (unsigned long long)differ, (unsigned long long)bc3_blocks);
            failed = true;
        } else {
            std::printf("PASS: %llu levels of BC3 from the converter byte-equal to the same encode half fed texdecode's decode as a separate pass\n",
                        (unsigned long long)bc3_levels);
        }
        // the floors: colour, alpha and worst-block PSNR (dB) every footprint's level must reach, against the exact decode
        struct Floor { const char* what; double colour, alpha, worst; };
        static const Floor kFloors[] = {{"vectors", BC3_FLOOR_VECTORS}, {"gradients", BC3_FLOOR_GRADIENTS}, {"flats", BC3_FLOOR_FLATS},
                                        {"edges", BC3_FLOOR_EDGES}};
        auto below = [&](const std::map<std::string, Psnr>& table, const char* who) {
            int n = 0;
            for (const auto& [name, v] : table)
                for (const Floor& f : kFloors)
                    if (name.rfind(f.what, 0) == 0 && (v.colour() < f.colour || v.alpha() < f.alpha || v.worst() < f.worst)) {
                        if (n++ < 6)
                            std::printf("  %s %s: colour %.2f dB, alpha %.2f, worst block %.2f (floors %.1f, %.1f, %.1f)\n", who, name.c_str(),
                                        v.colour(), v.alpha(), v.worst(), f.colour, f.alpha, f.worst);
                    }
            return n;
        };
        const int low = below(psnr, "converter"), low_image = below(image_psnr, "image encoder");
        if (print_table || low || low_image) {
            std::printf("BC3 against the exact decode (dB): case, colour, alpha, worst block; the image encoder's beside it\n");
            for (const auto& [name, v] : psnr) {
                const Psnr& im = image_psnr.count(name) ? image_psnr[name] : v;
                std::printf("  %-16s %6.2f %6.2f %6.2f   %6.2f %6.2f %6.2f\n", name.c_str(), v.colour(), v.alpha(), v.worst(), im.colour(),
                            im.alpha(), im.worst());
            }
        }
        if (low) {
            std::printf("FAIL: BC3 below the stated PSNR floors in %d cases\n", low);
            failed = true;
        } else {
            std::printf("PASS: BC3 within the stated PSNR of the exact decode on %zu footprint cases: vectors, gradients, flats, edges, 14 footprints\n",
                        psnr.size());
        }
        // 7. the encode half's promises, through the image encoder
        int promises = 0;
        {
            // one colour a block, every value in every channel: within the table's error (4/3 for 5 bits, 2/3 for 6), alpha exact
            const uint32_t w = 64 * 4, h = 4 * 4;
            std::vector<uint8_t> t((size_t)w * h * 4);
            for (uint32_t y = 0; y < h; y++)
                for (uint32_t x = 0; x < w; x++) {
                    const uint32_t k = (y / 4) * 64 + x / 4;
                    uint8_t* q = &t[((size_t)y * w + x) * 4];
                    q[0] = (uint8_t)k, q[1] = (uint8_t)(255 - k), q[2] = (uint8_t)(k * 7), q[3] = (uint8_t)k;
                }
            const std::vector<uint32_t> b = gpu.encode_image(t, w, h, 1, 0, 0, 0, w, h, 1, image_guards);
            float worst[4] = {};
            for (uint32_t i = 0; i < b.size() / 4; i++) {
                float d[16][4];
                bc3_decode(&b[i * 4], d);
                const uint8_t* q = &t[((size_t)(i / 64) * 4 * w + (i % 64) * 4) * 4];
                for (int c = 0; c < 4; c++) worst[c] = std::max(worst[c], std::fabs(d[0][c] - q[c]));
            }
            promises += worst[0] <= 4.0f / 3 + 1e-3f && worst[2] <= 4.0f / 3 + 1e-3f && worst[1] <= 2.0f / 3 + 1e-3f && worst[3] == 0;
            // two colours on the 5:6:5 grid in a block, alpha 0 and 255 only: exact
            const uint32_t w2 = 32, h2 = 32;
            std::vector<uint8_t> t2((size_t)w2 * h2 * 4);
            uint32_t st = 99;
            auto rnd = [&] { st ^= st << 13, st ^= st >> 17, st ^= st << 5; return st; };
            std::vector<uint32_t> c565(64 * 2);
            for (auto& c : c565) c = rnd() & 0xFFFF;
            for (uint32_t y = 0; y < h2; y++)
                for (uint32_t x = 0; x < w2; x++) {
                    const uint32_t blk = (y / 4) * 8 + x / 4, c = c565[blk * 2 + (x + 3 * y + blk) % 2];
                    const uint32_t r = c >> 11, g = (c >> 5) & 63, bl = c & 31;
                    uint8_t* q = &t2[((size_t)y * w2 + x) * 4];
                    q[0] = (uint8_t)(r << 3 | r >> 2), q[1] = (uint8_t)(g << 2 | g >> 4), q[2] = (uint8_t)(bl << 3 | bl >> 2);
                    q[3] = (x ^ y) & 1 ? 255 : 0;
                }
            Psnr two;
            two.add(gpu.encode_image(t2, w2, h2, 1, 0, 0, 0, w2, h2, 1, image_guards), t2, w2, h2, 1);
            promises += two.sse_colour == 0 && two.sse_alpha == 0;
            // alpha: 0, 255 and values between (the six-value block) within half a step, 0 and 255 exact; a smooth ramp (eight values)
            std::vector<uint8_t> t3((size_t)64 * 64 * 4);
            std::vector<uint32_t> lo(256), span(256);
            for (uint32_t blk = 0; blk < 256; blk++) lo[blk] = 40 + rnd() % 120, span[blk] = 5 + rnd() % 40;
            for (uint32_t y = 0; y < 64; y++)
                for (uint32_t x = 0; x < 64; x++) {
                    const uint32_t blk = (y / 4) * 16 + x / 4, i = (y % 4) * 4 + x % 4;
                    uint8_t* q = &t3[((size_t)y * 64 + x) * 4];
                    q[0] = q[1] = q[2] = 128;
                    q[3] = blk < 128 ? (i == 0 ? 0 : i == 5 ? 255 : (uint8_t)(lo[blk] + rnd() % (span[blk] + 1))) : (uint8_t)(lo[blk] + span[blk] * i / 15);
                }
            const std::vector<uint32_t> b3 = gpu.encode_image(t3, 64, 64, 1, 0, 0, 0, 64, 64, 1, image_guards);
            int bad = 0;
            for (uint32_t blk = 0; blk < 256; blk++) {
                float d[16][4];
                bc3_decode(&b3[blk * 4], d);
                for (uint32_t i = 0; i < 16; i++) {
                    const float want = t3[((size_t)((blk / 16) * 4 + i / 4) * 64 + (blk % 16) * 4 + i % 4) * 4 + 3];
                    const float step = blk < 128 ? span[blk] / 5.0f : span[blk] / 7.0f;
                    bad += std::fabs(d[i][3] - want) > step / 2 + 0.01f || ((want == 0 || want == 255) && d[i][3] != want);
                }
            }
            promises += bad == 0;
        }
        if (low_image || image_guards || image_moved || promises != 3) {
            std::printf("FAIL: the image encoder: %d cases below the floors, %llu words written outside its blocks, %llu regions not as "
                        "their own image, %d of 3 promises kept\n", low_image, (unsigned long long)image_guards,
                        (unsigned long long)image_moved, promises);
            failed = true;
        } else {
            std::printf("PASS: the image encoder within the same floors on %llu levels, regions of larger images and their layers, and the encode half's promises\n",
                        (unsigned long long)image_levels);
        }
        std::printf("(the image encoder's blocks equal to the converter's: %llu of %llu)\n", (unsigned long long)image_same,
                    (unsigned long long)image_blocks);
        // 8. the two steps (RX_VK_ASTC_BC_SPLIT): the decoder built with ASTC_TO_TEXELS, then the encode half from its buffer
        const int low_fast = below(psnr_fast, "two steps, cheaper encode half");
        if (print_table || low_fast) {
            std::printf("BC3 of the two steps' cheaper encode half against the exact decode (dB): case, colour, alpha, worst block\n");
            for (const auto& [name, v] : psnr_fast) std::printf("  %-16s %6.2f %6.2f %6.2f\n", name.c_str(), v.colour(), v.alpha(), v.worst());
        }
        if (split_texels_bad || split_differ || split_guards || low_fast) {
            std::printf("FAIL: the two steps: %llu texels not texdecode's, %llu BC3 blocks not the converter's, %llu words written outside "
                        "their texels or blocks, %d cases of the cheaper encode half below the floors\n", (unsigned long long)split_texels_bad,
                        (unsigned long long)split_differ, (unsigned long long)split_guards, low_fast);
            failed = true;
        } else {
            std::printf("PASS: the two steps on %llu levels: their texels bit-exact against texdecode, their BC3 byte-equal to the "
                        "converter's, nothing written around either; the cheaper encode half within the floors on %zu footprint cases\n",
                        (unsigned long long)split_levels, psnr_fast.size());
        }
    }

    gpu.close();
    if (validation_errors.load() != 0) {
        std::fprintf(stderr, "FAIL: %d Vulkan validation error(s)\n", validation_errors.load());
        return 1;
    }
    if (failed) return 1;
    std::printf("PASS: the GPU ASTC decoder and the one-pass converter equal astcenc and texdecode on the GPU\n");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    int vectors_arg = 0;
    const char* device = nullptr;
    bool gpu = false, table = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--gpu")) gpu = true;
        else if (!std::strcmp(argv[i], "--device") && i + 1 < argc) gpu = true, device = argv[++i];
        else if (!std::strcmp(argv[i], "--cpu-only")) gpu = false;
        else if (!std::strcmp(argv[i], "--table")) table = true;
        else if (!vectors_arg) vectors_arg = i;
        else {
            std::fprintf(stderr, "usage: %s vectors.vec [--cpu-only | --gpu [--device NAME_SUBSTRING]] [--table]\n", argv[0]);
            return 2;
        }
    }
    if (!vectors_arg) {
        std::fprintf(stderr, "usage: %s vectors.vec [--cpu-only | --gpu [--device NAME_SUBSTRING]] [--table]\n", argv[0]);
        return 2;
    }
#ifdef _WIN32
    int wide_argc = 0;
    wchar_t** wide_argv = CommandLineToArgvW(GetCommandLineW(), &wide_argc);
    if (!wide_argv || wide_argc != argc) {
        std::fprintf(stderr, "FAIL: could not read Windows command line arguments\n");
        if (wide_argv) LocalFree(wide_argv);
        return 2;
    }
    const std::vector<Vector> vectors = load_vectors(wide_argv[vectors_arg]);
    LocalFree(wide_argv);
#else
    const std::vector<Vector> vectors = load_vectors(argv[vectors_arg]);
#endif
    return gpu ? run_gpu(vectors, device, table) : run_cpu_only(vectors);
}
