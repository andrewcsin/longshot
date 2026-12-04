// The counts and sizes a recording or the game's memory hands the replay, bounded before any of them sizes a buffer, a
// loop or a Vulkan call (the renderer process plan's section 9, rows 6 and 7). With the renderer in its own process a
// hijacked game writes these; in one process they are the host's, and a sane game never fails them.
#pragma once
#include "../render/rx_nvn.h"
#include <cstdint>

namespace mkwvk {

enum DrawBad { kDrawOk = 0, kDrawCount, kDrawFirst, kDrawInstance, kDrawIndexType, kDrawIndirect };

/// A draw's arguments (DrawArgs, vk_draw.h: a template so the check needs no Vulkan): a negative count, first vertex or
/// base instance became a count of ~4 billion or a first past every buffer once cast to Vulkan's unsigned; an index type
/// past NVN's three read as 32-bit; an indirect draw's count or stride negative, its stride not a multiple of 4 (Vulkan's
/// rule) or so large that the records' span is past any buffer.
template <class D>
inline DrawBad draw_args_check(const D& d) {
    if (d.indexed && (d.itype < 0 || d.itype > 2)) return kDrawIndexType;
    if (d.indirect) {
        const int records = d.max, stride = d.stride;
        if (records < 0 || stride < 0 || stride % 4 || stride > (1 << 16)) return kDrawIndirect;
        return kDrawOk;
    }
    if (d.mesh) return kDrawOk;   // (its groups are clamped and batched where they are used: vk_draw.cpp)
    if (d.count < 0) return kDrawCount;
    if (!d.indexed && d.first < 0) return kDrawFirst;
    if (d.base_instance < 0) return kDrawInstance;
    return kDrawOk;
}

constexpr uint32_t kTexMaxSide = 1u << 16;        // (NVN's largest is 16384; a buffer texture's width is its own)
constexpr uint32_t kTexMaxBufferTexels = 1u << 27;
constexpr uint32_t kTexMaxLevels = 17;
constexpr uint64_t kTexMaxBytes = 4ull << 30;     // (no texture of the game's is 4 GB: the console has 12 GB in all)

/// Whether a texture's description is one the layout and the uploads may be built from: its sides, depth, levels and
/// samples within NVN's own limits
inline bool tex_desc_sane(const nvn_texdesc& d) {
    if (d.target == 10) return d.width <= kTexMaxBufferTexels;   // (NVN_TEXTURE_TARGET_BUFFER: one level, whatever levels says)
    if (d.width > kTexMaxSide || d.height > kTexMaxSide || d.depth > kTexMaxSide) return false;
    if (d.levels > kTexMaxLevels) return false;
    return d.samples == 0 || d.samples == 1 || d.samples == 2 || d.samples == 4 || d.samples == 8 || d.samples == 16;
}

/// The layout of a texture the record names, built here from its description (host/nvn_layout.c, the renderer's own copy:
/// gpu/vk/nvn_layout.cpp), never the host's nvn_tex.L: the same arithmetic in one process, and with the renderer in its
/// own a layout the game cannot choose. False (and L all zero) when the description is not sane or its storage too large.
inline bool tex_layout_of(const nvn_texdesc& d, nvn_texlayout& L) {
    L = nvn_texlayout{};
    if (!tex_desc_sane(d)) return false;
    nvn_tex_layout(&d, &L);
    if (L.size > kTexMaxBytes || L.layer_size > L.size) {
        L = nvn_texlayout{};
        return false;
    }
    return true;
}

/// A compute program's workgroup and shared memory from its control section (vk_shader.cpp parse_code, +0x58 and +0x64), capped
/// at the device's limits: each side at maxComputeWorkGroupSize, their product at maxComputeWorkGroupInvocations (the largest
/// side shrunk first), the shared memory at maxComputeSharedMemorySize. A pipeline past them is invalid, and the translator
/// sized its arrays by them. True when anything was capped.
inline bool compute_caps(uint32_t local[3], uint32_t& shared, const uint32_t max_size[3], uint32_t max_invocations,
                         uint32_t max_shared) {
    bool capped = false;
    for (int i = 0; i < 3; i++) {
        if (!local[i]) local[i] = 1;
        if (max_size[i] && local[i] > max_size[i]) local[i] = max_size[i], capped = true;
    }
    while (max_invocations && (uint64_t)local[0] * local[1] * local[2] > max_invocations) {
        int big = 0;
        for (int i = 1; i < 3; i++)
            if (local[i] > local[big]) big = i;
        local[big] = local[big] / 2 ? local[big] / 2 : 1;
        capped = true;
    }
    if (max_shared && shared > max_shared) shared = max_shared, capped = true;
    return capped;
}

}  // namespace mkwvk
