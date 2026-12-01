#pragma once
// Per-thread L2-resident 128 KB (512 sets x 4 ways x 64 B) non-wiping MRU memo for sampled texture descriptors
// (both direct and handle-table descriptors in vk_draw.cpp):
// - Way-0 MRU swap promotion on hit so steady-state hits touch 1 cache line instead of 4.
// - Non-wiping reg_gen validation: entries stay valid across unrelated texture registrations and verify slot_ver
//   only when e.reg_seen != st.reg_gen (updating e.reg_seen on match); gen_tag bumps only on samp_gen changes.
// - What is stored is what the caller bound, after its depth-comparison guard (vk_draw.cpp guard_depth_comparison: a
//   function of the view, keyed here by handle, view type and is_depth): a hit gives the same binding back.

#include <cstdint>
#include <cstring>

#include "vk_internal.h"
#include "vk_shader.h"
#include "vk_state.h"
#include "vk_texture.h"

namespace mkwvk::tex_table_fast {

constexpr size_t kSets = 512;
constexpr size_t kWays = 4;

inline constexpr uint8_t kOutDepth = 1u << 0;
inline constexpr uint8_t kOutDummy = 1u << 1;

[[gnu::always_inline]] inline uint8_t pack_key_flags(VkImageViewType vt, bool is_depth, bool defer_ok) {
    return (uint8_t)(0x80u | ((uint8_t)vt & 7u) | (is_depth ? 8u : 0u) | (defer_ok ? 16u : 0u));
}

[[gnu::always_inline]] inline uint32_t set_index(uint32_t handle) {
    return ((handle * 0x9E3779B1u) >> 23) & (uint32_t)(kSets - 1);
}

[[gnu::always_inline]] inline uint32_t c2_read_word(const NvnState& s, int stage, uint32_t offset) {
    if ((unsigned)stage >= (unsigned)kNvnStages || offset + 4 > 0xA00u || (offset & 7u)) return 0;
    if (offset >= 0x568u && offset < 0x568u + 8u * 128u) return (uint32_t)s.samp[stage][(offset - 0x568u) >> 3];
    if (offset >= 0x168u && offset < 0x168u + 8u * 128u) return (uint32_t)s.tex[stage][(offset - 0x168u) >> 3];
    if (offset >= 0x120u && offset < 0x120u + 8u * 9u) return (uint32_t)s.img[stage][(offset - 0x120u) >> 3];
    if (offset >= 0x20u && offset < 0x20u + 8u * 32u) return (uint32_t)s.tex[stage][(offset - 0x20u) >> 3];
    return 0;
}

[[gnu::always_inline]] inline bool c2_can_read(int ns, const Shader::TextureDescriptor& d) {
    return (unsigned)ns < (unsigned)kNvnStages && d.handle_program == ~0U && d.cbuf_index == 2 &&
           d.size_shift < 32u && (!d.shift_single_word || d.shift_left < 32u) &&
           (!d.has_secondary ||
            (d.secondary_cbuf_index == 2 && d.shift_left < 32u && d.secondary_shift_left < 32u));
}

[[gnu::always_inline]] inline uint32_t c2_handle_of(const NvnState& s, int ns, const Shader::TextureDescriptor& d,
                                                      uint32_t k) {
    const uint32_t step = 1u << d.size_shift;
    uint32_t h = c2_read_word(s, ns, d.cbuf_offset + k * step);
    if (d.has_secondary) {
        h = (h << d.shift_left) | (c2_read_word(s, ns, d.secondary_cbuf_offset + k * step) << d.secondary_shift_left);
    } else if (d.shift_single_word) {
        h <<= d.shift_left;
    }
    return h;
}

struct Entry {
    VkSampler sampler;
    VkImageView view;
    Texture* tex;
    uint64_t destroy_gen;
    uint64_t reg_seen;
    uint32_t handle;
    uint32_t gen_tag;
    uint32_t slot_ver;
    uint32_t tex_epoch;
    uint32_t tex_id;
    uint8_t key_flags;
    uint8_t out_flags;
    uint8_t pad[2];
};
static_assert(sizeof(Entry) == 64);

struct State {
    uint64_t reg_gen;
    uint64_t samp_gen;
    uint32_t gen_tag;
    uint32_t slot0_ver;
    VkSampler zero_sampler[2];
    alignas(64) Entry ways[kSets][kWays];
    uint8_t next_victim[kSets];
};
static_assert(sizeof(((State*)nullptr)->ways) == 128u * 1024u);

struct HitResult {
    VkDescriptorImageInfo img;
    Texture* sampled_tex;
    Texture* depth_tex;
    uint64_t fp_word;
    uint32_t tex_id;
    bool fp_dummy;
    bool nonzero_dummy;
    bool has_raw_view;
};

struct PeekResult {
    bool hit;
    VkDescriptorImageInfo img;
    Texture* tex;
    bool depth_img;
    uint64_t fp_word;
    bool fp_dummy;
    bool nonzero_dummy;
    uint32_t tex_epoch;
};

template <typename SlotVerFn>
[[gnu::noinline]] inline void sync_samp_slow(State& st, uint64_t reg_gen, uint64_t samp_gen,
                                             SlotVerFn&& slot_ver_fn) {
    st.gen_tag++;
    if (st.gen_tag == 0) {
        std::memset(st.ways, 0, sizeof st.ways);
        st.gen_tag = 1;
    }
    st.reg_gen = reg_gen;
    st.samp_gen = samp_gen;
    st.slot0_ver = slot_ver_fn(0);
    st.zero_sampler[0] = VK_NULL_HANDLE;
    st.zero_sampler[1] = VK_NULL_HANDLE;
}

template <typename SlotVerFn>
[[gnu::always_inline]] inline void sync_generations(State& st, uint64_t reg_gen, uint64_t samp_gen,
                                                    SlotVerFn&& slot_ver_fn) {
    if (st.gen_tag == 0 || st.samp_gen != samp_gen) [[unlikely]] {
        sync_samp_slow(st, reg_gen, samp_gen, slot_ver_fn);
    } else if (st.reg_gen != reg_gen) [[unlikely]] {
        st.reg_gen = reg_gen;
        st.slot0_ver = slot_ver_fn(0);
    }
}

template <typename SlotVerFn, typename StillResolvedFn, typename SampFn, typename TouchFn>
[[gnu::always_inline]] inline bool lookup(State& st, uint32_t handle, VkImageViewType vt, bool is_depth, bool defer_ok,
                                          uint32_t build_tex_epoch, uint64_t cur_destroy_gen,
                                          bool exact_stale, VkImageView dummy_view, HitResult& out,
                                          SlotVerFn&& slot_ver_fn, StillResolvedFn&& still_resolved_fn,
                                          SampFn&& samp_fn, TouchFn&& touch_fn) {
    if (handle == 0) {
        VkSampler zs = st.zero_sampler[is_depth ? 1 : 0];
        if (!zs) {
            zs = samp_fn(0, is_depth, false);
            if (!zs) return false;
            st.zero_sampler[is_depth ? 1 : 0] = zs;
        }
        out.img = {zs, dummy_view, VK_IMAGE_LAYOUT_GENERAL};
        out.sampled_tex = nullptr;
        out.depth_tex = nullptr;
        out.fp_word = ((uint64_t)st.slot0_ver << 20);
        out.tex_id = 0;
        out.fp_dummy = true;
        out.nonzero_dummy = false;
        out.has_raw_view = false;
        return true;
    }
    const uint8_t kf = pack_key_flags(vt, is_depth, defer_ok);
    const uint32_t set = set_index(handle);
    for (uint8_t w = 0; w < kWays; w++) {
        Entry& e = st.ways[set][w];
        if (e.handle == handle && e.gen_tag == st.gen_tag && e.key_flags == kf) {
            if (e.reg_seen != st.reg_gen) [[unlikely]] {
                if (e.slot_ver != slot_ver_fn((int)(handle & 0xFFFFFu))) {
                    e.gen_tag = 0;
                    return false;
                }
                e.reg_seen = st.reg_gen;
            }
            if (e.destroy_gen != cur_destroy_gen) [[unlikely]] {
                if ((e.out_flags & kOutDummy) == 0 && exact_stale && e.tex_id != 0 &&
                    still_resolved_fn(e.tex_id, e.destroy_gen, cur_destroy_gen)) {
                    e.destroy_gen = cur_destroy_gen;
                } else {
                    e.gen_tag = 0;
                    return false;
                }
            }
            if (w > 0) {
                Entry tmp = st.ways[set][0];
                st.ways[set][0] = e;
                st.ways[set][w] = tmp;
            }
            Entry& hit = st.ways[set][0];
            if (hit.out_flags & kOutDummy) {
                out.img = {hit.sampler, dummy_view, VK_IMAGE_LAYOUT_GENERAL};
                out.sampled_tex = nullptr;
                out.depth_tex = nullptr;
                out.fp_word = ((uint64_t)hit.slot_ver << 20) | (handle & 0xFFFFFu);
                out.tex_id = 0;
                out.fp_dummy = false;
                out.nonzero_dummy = true;
                out.has_raw_view = false;
                return true;
            }
            if (hit.tex && hit.tex_epoch != build_tex_epoch) touch_fn(st, hit, build_tex_epoch, defer_ok);
            const bool depth_img = (hit.out_flags & kOutDepth) != 0;
            out.img = {hit.sampler, hit.view,
                       depth_img ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL};
            out.sampled_tex = (hit.tex && hit.tex->gpu_written) ? hit.tex : nullptr;
            out.depth_tex = depth_img ? hit.tex : nullptr;
            out.fp_word = ((uint64_t)hit.slot_ver << 20) | (handle & 0xFFFFFu);
            out.tex_id = hit.tex_id;
            out.fp_dummy = false;
            out.nonzero_dummy = false;
            out.has_raw_view = true;
            return true;
        }
    }
    return false;
}

template <typename SlotVerFn, typename StillResolvedFn>
inline PeekResult peek(const State& st, uint32_t handle, VkImageViewType vt, bool is_depth, bool defer_ok,
                       uint64_t cur_destroy_gen, bool exact_stale, VkImageView dummy_view, SlotVerFn&& slot_ver_fn,
                       StillResolvedFn&& still_resolved_fn) {
    PeekResult r{};
    if (handle == 0) {
        VkSampler zs = st.zero_sampler[is_depth ? 1 : 0];
        if (!zs) return r;
        r.hit = true;
        r.img = {zs, dummy_view, VK_IMAGE_LAYOUT_GENERAL};
        r.tex = nullptr;
        r.depth_img = false;
        r.fp_word = ((uint64_t)st.slot0_ver << 20);
        r.fp_dummy = true;
        r.nonzero_dummy = false;
        return r;
    }
    const uint8_t kf = pack_key_flags(vt, is_depth, defer_ok);
    const uint32_t set = set_index(handle);
    for (uint8_t w = 0; w < kWays; w++) {
        const Entry& e = st.ways[set][w];
        if (e.handle == handle && e.gen_tag == st.gen_tag && e.key_flags == kf) {
            if (e.reg_seen != st.reg_gen && e.slot_ver != slot_ver_fn((int)(handle & 0xFFFFFu))) {
                return r;
            }
            if (e.destroy_gen != cur_destroy_gen) {
                if ((e.out_flags & kOutDummy) != 0 || !exact_stale || e.tex_id == 0 ||
                    !still_resolved_fn(e.tex_id, e.destroy_gen, cur_destroy_gen)) {
                    return r;
                }
            }
            if (e.out_flags & kOutDummy) {
                r.hit = true;
                r.img = {e.sampler, dummy_view, VK_IMAGE_LAYOUT_GENERAL};
                r.tex = nullptr;
                r.depth_img = false;
                r.fp_word = ((uint64_t)e.slot_ver << 20) | (handle & 0xFFFFFu);
                r.fp_dummy = false;
                r.nonzero_dummy = true;
                return r;
            }
            const bool depth_img = (e.out_flags & kOutDepth) != 0;
            r.hit = true;
            r.img = {e.sampler, e.view,
                     depth_img ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL};
            r.tex = e.tex;
            r.tex_epoch = e.tex_epoch;
            r.depth_img = depth_img;
            r.fp_word = ((uint64_t)e.slot_ver << 20) | (handle & 0xFFFFFu);
            r.fp_dummy = false;
            r.nonzero_dummy = false;
            return r;
        }
    }
    return r;
}

[[gnu::noinline]] inline void store(State& st, uint32_t handle, VkImageViewType vt, bool is_depth, bool defer_ok,
                                    VkSampler sampler, VkImageView raw_view, Texture* tex, bool depth_img,
                                    uint64_t destroy_gen, uint64_t reg_seen, uint32_t slot_ver,
                                    uint32_t tex_epoch) {
    if (!handle || !sampler) return;
    const bool is_dummy = (raw_view == VK_NULL_HANDLE);
    if (is_dummy && tex != nullptr) return;
    const uint8_t kf = pack_key_flags(vt, is_depth, defer_ok);
    const uint32_t set = set_index(handle);
    uint8_t w = (uint8_t)kWays;
    for (uint8_t probe = 0; probe < kWays; probe++) {
        const Entry& cur = st.ways[set][probe];
        if (cur.gen_tag != st.gen_tag || (cur.handle == handle && cur.key_flags == kf)) {
            w = probe;
            break;
        }
    }
    if (w == kWays) {
        uint8_t v = st.next_victim[set];
        if (v < 1 || v >= kWays) v = 1;
        w = v;
        st.next_victim[set] = (uint8_t)((size_t)v + 1u >= kWays ? 1u : (unsigned)v + 1u);
    }
    if (w > 0) {
        st.ways[set][w] = st.ways[set][0];
    }
    Entry& e = st.ways[set][0];
    e.sampler = sampler;
    e.view = is_dummy ? VK_NULL_HANDLE : raw_view;
    e.tex = is_dummy ? nullptr : tex;
    e.destroy_gen = destroy_gen;
    e.reg_seen = reg_seen;
    e.handle = handle;
    e.gen_tag = st.gen_tag;
    e.slot_ver = slot_ver;
    e.tex_epoch = tex_epoch;
    e.tex_id = (tex && !is_dummy) ? tex->id : 0;
    e.key_flags = kf;
    e.out_flags = is_dummy ? kOutDummy : (depth_img ? kOutDepth : (uint8_t)0);
    e.pad[0] = 0;
    e.pad[1] = 0;
}

} // namespace mkwvk::tex_table_fast
