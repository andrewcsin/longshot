// (longshot) RX_VK_DRAW_OVERHEAD_LEAN (vk_draw.cpp draw(), bind_descriptors_lean(), begin_pass()):
// Zero-L1d-bloat inline guards and O(1) descriptor/pass fast paths with =check parity verification.
#pragma once

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

#include <vulkan/vulkan.h>

namespace mkwvk::draw_overhead_lean {

/// Parses RX_VK_DRAW_OVERHEAD_LEAN: unset/empty -> 1 (on), "check"/"2" -> 2, "0"/"off"/"false"/"no" -> 0, else 1.
inline int parse_mode(const char* e) noexcept {
    if (!e || !*e) return 1;
    if (std::strcmp(e, "check") == 0 || std::strcmp(e, "2") == 0) return 2;
    auto eq_ci = [](const char* a, const char* b) noexcept {
        while (*a && *b) {
            if (std::tolower(static_cast<unsigned char>(*a)) != static_cast<unsigned char>(*b)) return false;
            ++a;
            ++b;
        }
        return *a == '\0' && *b == '\0';
    };
    if (std::strcmp(e, "0") == 0 || eq_ci(e, "off") || eq_ci(e, "false") || eq_ci(e, "no")) return 0;
    return 1;
}

/// Stack-only conditional RAII wrapper for ProfScopeHot so disabled profiling avoids TLS and clock reads.
template <typename ScopeT>
struct LeanScopeGuard {
    alignas(ScopeT) unsigned char storage[sizeof(ScopeT)];
    bool active;

    template <typename... Args>
    [[gnu::always_inline]] explicit LeanScopeGuard(bool on, Args&&... args) noexcept : active(on) {
        if (on) [[unlikely]] {
            ::new (static_cast<void*>(storage)) ScopeT(static_cast<Args&&>(args)...);
        }
    }

    [[gnu::always_inline]] ~LeanScopeGuard() noexcept {
        if (active) [[unlikely]] {
            std::launder(reinterpret_cast<ScopeT*>(storage))->~ScopeT();
        }
    }

    LeanScopeGuard(const LeanScopeGuard&) = delete;
    LeanScopeGuard& operator=(const LeanScopeGuard&) = delete;
};

struct CheckStats {
    uint64_t checks = 0;
    uint64_t fast_skips = 0;
    uint64_t mismatches = 0;
};

[[gnu::always_inline]] inline bool prof_hot_needed(bool static_prof_on, int prof_full_val,
                                                   bool perf_measure_val) noexcept {
    return static_prof_on || prof_full_val != 0 || perf_measure_val;
}

[[gnu::always_inline]] inline bool stats_tick_needed(bool has_stats_dir, int gp_table_loads,
                                                     uint32_t& tick_div) noexcept {
    if (has_stats_dir) return true;
    return gp_table_loads != 0 && ((++tick_div & 4095u) == 0);
}

[[gnu::always_inline]] inline bool mesh_indirect_convert_needed(bool mesh, uint64_t indirect) noexcept {
    return mesh && indirect != 0;
}

[[gnu::always_inline]] inline bool scene_draw_ubo_ready(uint64_t ubo0_addr, uint64_t ubo0_size) noexcept {
    return ubo0_addr != 0 && ubo0_size >= 0x230u;
}

[[gnu::always_inline]] inline bool temporal_note_scene_needed(bool env_active, int opts_dlss, int opts_framegen,
                                                              bool reshade_depth_req) noexcept {
    return env_active || opts_dlss != 0 || opts_framegen != 0 || reshade_depth_req;
}

[[gnu::always_inline]] inline bool fsr3_note_scene_needed(bool env_fsr3_active, int opts_dlss, int opts_framegen,
                                                          int fsr3_row_val) noexcept {
    return env_fsr3_active || opts_dlss == fsr3_row_val || opts_framegen != 0;
}

[[gnu::always_inline]] inline bool skin_check_needed(bool env_skin_active, int opts_dlss, int opts_framegen,
                                                     int off_row_val) noexcept {
    return env_skin_active || (opts_dlss != 0 && opts_dlss != off_row_val) || opts_framegen != 0;
}

[[gnu::always_inline]] inline bool hidden_depth_draw_needed(int hidden_mode, bool has_skinned_depth,
                                                            bool tracker_active) noexcept {
    return hidden_mode != 0 && (has_skinned_depth || tracker_active);
}

/// Legacy linear scan across descriptor writes for any null sampler in COMBINED_IMAGE_SAMPLER bindings.
inline bool legacy_has_null_sampler(const VkWriteDescriptorSet* writes, size_t count) noexcept {
    for (size_t i = 0; i < count; ++i) {
        const VkWriteDescriptorSet& w = writes[i];
        if (w.descriptorType != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) continue;
        for (uint32_t k = 0; k < w.descriptorCount; ++k) {
            if (!w.pImageInfo[k].sampler) return true;
        }
    }
    return false;
}

/// Lean descriptor word comparison/update with hoisted type dispatch and write-only-on-change stores.
/// Returns 1 if all words already matched, 0 if updated in place, or -1 if [o, end) size does not match.
[[gnu::always_inline]] inline int words_same_store_lean(const VkWriteDescriptorSet& w, uint64_t* o,
                                                        const uint64_t* end) noexcept {
    const uint64_t header = (static_cast<uint64_t>(w.descriptorType) << 32) | w.dstBinding;
    const uint32_t count = w.descriptorCount;
    if (w.pBufferInfo) {
        if (static_cast<size_t>(end - o) != 1u + static_cast<size_t>(count) * 3u) return -1;
        bool same = true;
        if (o[0] != header) {
            o[0] = header;
            same = false;
        }
        uint64_t* p = o + 1;
        const VkDescriptorBufferInfo* b = w.pBufferInfo;
        for (uint32_t k = 0; k < count; ++k, p += 3) {
            const uint64_t v0 = reinterpret_cast<uintptr_t>(b[k].buffer);
            const uint64_t v1 = b[k].offset;
            const uint64_t v2 = b[k].range;
            if (p[0] != v0) { p[0] = v0; same = false; }
            if (p[1] != v1) { p[1] = v1; same = false; }
            if (p[2] != v2) { p[2] = v2; same = false; }
        }
        return same ? 1 : 0;
    }
    if (w.pImageInfo) {
        if (static_cast<size_t>(end - o) != 1u + static_cast<size_t>(count) * 2u) return -1;
        bool same = true;
        if (o[0] != header) {
            o[0] = header;
            same = false;
        }
        uint64_t* p = o + 1;
        const VkDescriptorImageInfo* img = w.pImageInfo;
        for (uint32_t k = 0; k < count; ++k, p += 2) {
            const uint64_t v0 = reinterpret_cast<uintptr_t>(img[k].sampler);
            const uint64_t v1 = reinterpret_cast<uintptr_t>(img[k].imageView);
            if (p[0] != v0) { p[0] = v0; same = false; }
            if (p[1] != v1) { p[1] = v1; same = false; }
        }
        return same ? 1 : 0;
    }
    if (w.pTexelBufferView) {
        if (static_cast<size_t>(end - o) != 1u + static_cast<size_t>(count)) return -1;
        bool same = true;
        if (o[0] != header) {
            o[0] = header;
            same = false;
        }
        uint64_t* p = o + 1;
        const VkBufferView* tv = w.pTexelBufferView;
        for (uint32_t k = 0; k < count; ++k) {
            const uint64_t v0 = reinterpret_cast<uintptr_t>(tv[k]);
            if (p[k] != v0) { p[k] = v0; same = false; }
        }
        return same ? 1 : 0;
    }
    if (static_cast<size_t>(end - o) != 1u) return -1;
    if (o[0] == header) return 1;
    o[0] = header;
    return 0;
}

/// Fast O(1) comparison of Pass targets against current Targets (common n == 1 fast path).
[[gnu::always_inline]] inline bool pass_targets_eq(const VkImageView* pass_color, int pass_n, VkImageView pass_depth,
                                                   uint32_t pass_w, uint32_t pass_h, const VkImageView* at_color,
                                                   int at_n, VkImageView at_depth, uint32_t at_w,
                                                   uint32_t at_h) noexcept {
    if (pass_depth != at_depth || pass_n != at_n || pass_w != at_w || pass_h != at_h) return false;
    if (at_n == 1) return pass_color[0] == at_color[0];
    if (at_n <= 0) return true;
    for (int i = 0; i < at_n; ++i) {
        if (pass_color[i] != at_color[i]) return false;
    }
    return true;
}

} // namespace mkwvk::draw_overhead_lean
