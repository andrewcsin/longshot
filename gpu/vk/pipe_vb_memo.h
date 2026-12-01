#pragma once
// Wave 5C (RX_VK_PIPE_VB_FAST):
// 1. L1-resident 256-slot direct-mapped PipeMemo (with TLS sidecar vs_loads_mask and (vinput_gen, vs_loads_mask) -> vinput_sig caches).
// 2. Pipeline-masked sparse vertex buffer binding (PipeEntry::stream_mask + zero_used, state_vb_dirty_take, CmdBound::vb_bound_mask).

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>

#include "draw_key.h"
#include "vk_internal.h"
#include "vk_shader.h"
#include "vk_state.h"

namespace mkwvk::pipe_vb_memo {

constexpr size_t kPipeMemoSlots = 256;
constexpr size_t kLoadsSlots = 64;
constexpr size_t kVinputSlots = 64;

struct LoadsSlot {
    const Program* p;
    uint64_t prog_key;
    uint16_t mask;
    uint8_t valid;
};

struct VinputSlot {
    uint64_t gen;
    uint64_t sig;
    uint16_t mask;
    uint8_t valid;
};

struct MemoEntry {
    const Program* p;
    uint64_t rt_sig;
    uint64_t vinput_sig;
    uint64_t non_eds3_sig;
    void* pe;
    uint32_t topo_and_meta;
};

struct CheckVb {
    VkBuffer b[16];
    VkDeviceSize o[16], z[16], s[16];
    uint16_t bound_mask;
    uint16_t known_mask;
    uint64_t stamp;
    uint64_t reset_seq;
};

struct State {
    LoadsSlot loads_cache[kLoadsSlots];
    VinputSlot vinput_cache[kVinputSlots];
    MemoEntry memo[kPipeMemoSlots];
    CheckVb check_vb;
};

struct PipeMemoKey {
    const Program* p;
    uint64_t rt_sig;
    uint64_t vinput_sig;
    uint64_t non_eds3_sig;
    uint32_t topo_and_meta;
    uint32_t slot;
};

inline const Shader::Info* vertex_info_of(const Program& p) {
    for (const Stage& st : p.stages)
        if (st.vk_stage == VK_SHADER_STAGE_VERTEX_BIT) return &st.info;
    return p.stages.empty() ? nullptr : &p.stages[0].info;
}

inline uint64_t compute_rt_pipe_sig(int n, uint32_t samples, VkFormat depth_format, bool has_depth,
                                    const VkFormat* color_format) {
    uint64_t h = mix((uint64_t)(uint32_t)n, (uint64_t)samples);
    h = mix(h, ((uint64_t)depth_format << 1) | (has_depth ? 1ull : 0ull));
    for (int i = 0; i < n && i < 8; i++) h = mix(h, (uint64_t)color_format[i]);
    return h;
}

[[gnu::always_inline]] inline uint16_t vs_loads_mask_of(State& st, const Program& p) {
    const uint32_t idx = (uint32_t)(((uintptr_t)&p * 0x9e3779b97f4a7c15ull) >> 58) & (uint32_t)(kLoadsSlots - 1);
    LoadsSlot& slot = st.loads_cache[idx];
    if (slot.valid && slot.p == &p && slot.prog_key == p.key) return slot.mask;
    uint16_t mask = 0;
    if (const Shader::Info* vs = vertex_info_of(p)) {
        for (uint32_t i = 0; i < 16; i++)
            if (vs->loads.Generic(i)) mask |= uint16_t(1u << i);
    }
    slot = {&p, p.key, mask, 1};
    return mask;
}

[[gnu::always_inline]] inline uint64_t vinput_sig_of(State& st, const Program& p, const NvnState& s,
                                                       uint64_t vinput_gen) {
    if (p.mesh || p.fallback) return 0;
    const uint16_t loads = vs_loads_mask_of(st, p);
    const uint32_t idx = (uint32_t)(mix(vinput_gen, loads) >> 58) & (uint32_t)(kVinputSlots - 1);
    VinputSlot& slot = st.vinput_cache[idx];
    if (slot.valid && slot.gen == vinput_gen && slot.mask == loads) return slot.sig;
    uint64_t sig = 0x9e3779b97f4a7c15ull;
    for (int i = 0; i < 16; i++)
        if ((loads >> i) & 1u) sig = mix(sig, ((uint64_t)s.vattr[i] << 8) | (uint64_t)(i < s.nvattr));
    for (int i = 0; i < 16; i++) sig = mix(sig, (uint64_t)s.vstream[i].divisor);
    if (sig == 0) sig = 1;
    slot = {vinput_gen, sig, loads, 1};
    return sig;
}

template <class TargetsT, class TargetWmFn>
[[gnu::always_inline]] inline uint64_t non_eds3_sig_of(const Program& p, const NvnState& s, const TargetsT& at,
                                                       bool eds3_blend, bool eds3_polygon, bool eds3_clamp,
                                                       bool eds3_a2c, TargetWmFn&& wm_fn) {
    if (eds3_blend && eds3_polygon && eds3_clamp && eds3_a2c) return 0;
    const uint64_t eds3_bits = (eds3_blend ? 1ull : 0ull) | (eds3_polygon ? 2ull : 0ull) |
                               (eds3_clamp ? 4ull : 0ull) | (eds3_a2c ? 8ull : 0ull);
    uint64_t h = mix(0x517cc1b727220a95ull, eds3_bits);
    if (!eds3_blend) {
        uint64_t write_masks = 0;
        for (int i = 0; i < at.n && i < 8; i++) {
            write_masks |= (uint64_t)wm_fn(p, s, i) << (4 * i);
            uint64_t bl = 0;
            if ((s.color.blend_en >> i) & 1u) std::memcpy(&bl, &s.blend[i], 8);
            h = mix(h, bl);
        }
        h = mix(h, (write_masks << 8) | (uint64_t)s.color.blend_en);
    }
    if (!eds3_polygon) h = mix(h, (uint64_t)s.poly.mode);
    if (!eds3_clamp) h = mix(h, (uint64_t)s.depth_clamp);
    if (!eds3_a2c) h = mix(h, (uint64_t)s.ms.a2c);
    return h ? h : 1;
}

[[gnu::always_inline]] inline uint32_t pack_topo_meta(const Program& p, VkPrimitiveTopology topo) {
    const uint32_t tc = (uint32_t)topology_class(topo) & 3u;
    const uint32_t flags = (p.mesh ? 4u : 0u) | (p.fallback ? 8u : 0u) | 16u;
    const uint32_t kfold = (uint32_t)(p.key ^ (p.key >> 16) ^ (p.key >> 32) ^ (p.key >> 48)) & 0xFFFFu;
    return tc | flags | (kfold << 16);
}

[[gnu::always_inline]] inline uint32_t memo_slot_index(const Program* p, uint64_t rt_sig, uint64_t vinput_sig,
                                                       uint64_t non_eds3_sig, uint32_t topo_and_meta) {
    uint64_t h = (uint64_t)(uintptr_t)p * 0x9e3779b97f4a7c15ull;
    h ^= rt_sig ^ (vinput_sig * 0xbf58476d1ce4e5b9ull) ^ non_eds3_sig ^
         ((uint64_t)topo_and_meta * 0x94d049bb133111ebull);
    return (uint32_t)((h ^ (h >> 32)) >> 24) & (uint32_t)(kPipeMemoSlots - 1);
}

template <class PipeEntryT, class TargetsT, class TargetWmFn>
[[gnu::always_inline]] inline PipeEntryT* memo_lookup(State& st, const Program& p, const NvnState& s, const TargetsT& at,
                                                      VkPrimitiveTopology topo, uint64_t vinput_gen,
                                                      bool eds3_blend, bool eds3_polygon, bool eds3_clamp,
                                                      bool eds3_a2c, TargetWmFn&& wm_fn, PipeMemoKey& out_key) {
    if ((unsigned)at.n > 8u) {
        out_key.p = nullptr;
        return nullptr;
    }
    const uint64_t rt_sig = at.rt_pipe_sig;
    const uint64_t vinput_sig = vinput_sig_of(st, p, s, vinput_gen);
    const uint64_t non_eds3_sig =
        non_eds3_sig_of(p, s, at, eds3_blend, eds3_polygon, eds3_clamp, eds3_a2c, wm_fn);
    const uint32_t meta = pack_topo_meta(p, topo);
    const uint32_t slot = memo_slot_index(&p, rt_sig, vinput_sig, non_eds3_sig, meta);
    out_key = {&p, rt_sig, vinput_sig, non_eds3_sig, meta, slot};
    const MemoEntry& e = st.memo[slot];
    if (e.p == &p && e.rt_sig == rt_sig && e.vinput_sig == vinput_sig &&
        e.non_eds3_sig == non_eds3_sig && e.topo_and_meta == meta) {
        return static_cast<PipeEntryT*>(e.pe);
    }
    return nullptr;
}

template <class PipeEntryT>
[[gnu::always_inline]] inline void memo_store(State& st, const PipeMemoKey& key, PipeEntryT* pe) {
    if (!key.p || !pe) return;
    st.memo[key.slot] = {key.p, key.rt_sig, key.vinput_sig, key.non_eds3_sig, pe, key.topo_and_meta};
}

inline void compute_vertex_stream_mask(const Program& p, const NvnState& s, uint16_t* stream_mask_out,
                                       bool* zero_used_out) {
    uint16_t mask = 0;
    bool zero = false;
    if (!p.mesh && !p.fallback) {
        if (const Shader::Info* vs = vertex_info_of(p)) {
            for (uint32_t i = 0; i < 16; i++) {
                if (!vs->loads.Generic(i)) continue;
                const nvn_va_st a = *reinterpret_cast<const nvn_va_st*>(&s.vattr[i]);
                const VkFormat f = (int)i < s.nvattr ? vertex_format(a.fmt) : VK_FORMAT_UNDEFINED;
                if (f == VK_FORMAT_UNDEFINED || a.stream >= 15) zero = true;
                else mask |= uint16_t(1u << a.stream);
            }
        }
    }
    *stream_mask_out = mask;
    *zero_used_out = zero;
}

template <class KeptVertexT, class StampFn, class BindFn>
[[gnu::always_inline]] inline bool resolve_one_vb_slot(uint32_t b, const NvnState& s, uint64_t vstamp,
                                                       KeptVertexT kept_vb[16], VkBuffer zero_buffer,
                                                       StampFn&& stamp_fn, BindFn&& bind_fn,
                                                       VkBuffer& vb_b, VkDeviceSize& vb_o,
                                                       VkDeviceSize& vb_z, VkDeviceSize& vb_s) {
    vb_b = zero_buffer;
    vb_o = 0;
    vb_z = 65536;
    vb_s = 0;
    if (b >= 15 || !s.vbuf[b].address) return true;
    const uint64_t vb_addr = s.vbuf[b].address;
    const uint64_t vb_size = std::max<uint64_t>(s.vbuf[b].size, 1);
    BufferRef r;
    if (vertex_bind_reuse(vb_addr, vb_size, vstamp, kept_vb[b].addr, kept_vb[b].size, kept_vb[b].stamp,
                          kept_vb[b].ok)) {
        r = kept_vb[b].ref;
    } else {
        r = bind_fn(vb_addr, vb_size, false);
        kept_vb[b] = {vb_addr, vb_size, stamp_fn(), r, r ? 1 : 0};
    }
    if (!r) return false;
    vb_b = r.buffer;
    vb_o = r.offset;
    vb_z = s.vbuf[b].size ? s.vbuf[b].size : VK_WHOLE_SIZE;
    vb_s = s.vstream[b].stride;
    return true;
}

template <class CmdBoundT, class KeptVertexT, class StampFn, class BindFn, class CmdBindFn, class OnBindFn>
inline bool bind_vertex_streams_fast(VkCommandBuffer cmd, const NvnState& s, uint16_t vb_dirty, uint64_t vstamp,
                                     uint16_t stream_mask, bool zero_used, CmdBoundT& cb, KeptVertexT kept_vb[16],
                                     VkBuffer zero_buffer, StampFn&& stamp_fn, BindFn&& bind_fn,
                                     CmdBindFn&& cmd_bind_fn, OnBindFn&& on_bind_fn) {
    cb.vb_bound_mask &= (uint16_t)~vb_dirty;
    if (vstamp != cb.vb_stamp) {
        cb.vb_bound_mask &= uint16_t(1u << 15);
        cb.vb_stamp = vstamp;
    }
    const uint16_t need_mask = (uint16_t)(stream_mask | (zero_used ? (1u << 15) : 0u));
    const uint16_t todo = (uint16_t)(need_mask & ~cb.vb_bound_mask);
    if (!todo) return true;

    VkBuffer vbufs[16];
    VkDeviceSize voffs[16], vsizes[16], vstrides[16];
    uint16_t emit_mask = 0;
    uint16_t resolved_ok_mask = 0;
    bool complete = true;

    uint16_t rem = todo;
    while (rem) {
        const uint32_t b = (uint32_t)std::countr_zero(rem);
        rem &= (uint16_t)(rem - 1u);
        VkBuffer vb_b;
        VkDeviceSize vb_o, vb_z, vb_s;
        const bool ok = resolve_one_vb_slot(b, s, vstamp, kept_vb, zero_buffer, stamp_fn, bind_fn,
                                            vb_b, vb_o, vb_z, vb_s);
        if (ok) resolved_ok_mask |= uint16_t(1u << b);
        else complete = false;
        const bool same_as_cmd = ((cb.vb_known_mask >> b) & 1u) && cb.vb.b[b] == vb_b && cb.vb.o[b] == vb_o &&
                                 cb.vb.z[b] == vb_z && cb.vb.s[b] == vb_s;
        if (!same_as_cmd) {
            vbufs[b] = vb_b;
            voffs[b] = vb_o;
            vsizes[b] = vb_z;
            vstrides[b] = vb_s;
            emit_mask |= uint16_t(1u << b);
            cb.vb.b[b] = vb_b;
            cb.vb.o[b] = vb_o;
            cb.vb.z[b] = vb_z;
            cb.vb.s[b] = vb_s;
            cb.vb_known_mask |= uint16_t(1u << b);
        }
    }
    uint16_t emit_rem = emit_mask;
    while (emit_rem) {
        const uint32_t first = (uint32_t)std::countr_zero(emit_rem);
        const uint32_t count = (uint32_t)std::countr_one((uint32_t)(emit_rem >> first));
        on_bind_fn();
        cmd_bind_fn(cmd, first, count, vbufs + first, voffs + first, vsizes + first, vstrides + first);
        emit_rem &= (uint16_t)~(((1u << count) - 1u) << first);
    }
    if (stamp_fn() == vstamp) {
        cb.vb_bound_mask |= resolved_ok_mask;
    } else {
        cb.vb_bound_mask &= uint16_t(1u << 15);
        cb.vb_stamp = 0;
    }
    return complete;
}

template <class KeptVertexT, class StampFn, class BindFn>
inline void check_vb_shadow_step(CheckVb& cv, const NvnState& s, uint16_t vb_dirty, uint64_t vstamp,
                                 uint64_t cb_reset_seq, uint16_t stream_mask, bool zero_used,
                                 KeptVertexT kept_vb[16], VkBuffer zero_buffer, StampFn&& stamp_fn, BindFn&& bind_fn) {
    if (cv.reset_seq != cb_reset_seq) {
        cv.bound_mask = 0;
        cv.known_mask = 0;
        cv.stamp = 0;
        cv.reset_seq = cb_reset_seq;
    }
    cv.bound_mask &= (uint16_t)~vb_dirty;
    if (vstamp != cv.stamp) {
        cv.bound_mask &= uint16_t(1u << 15);
        cv.stamp = vstamp;
    }
    const uint16_t need_mask = (uint16_t)(stream_mask | (zero_used ? (1u << 15) : 0u));
    const uint16_t todo = (uint16_t)(need_mask & ~cv.bound_mask);
    if (!todo) return;
    uint16_t resolved_ok_mask = 0;
    uint16_t rem = todo;
    while (rem) {
        const uint32_t b = (uint32_t)std::countr_zero(rem);
        rem &= (uint16_t)(rem - 1u);
        VkBuffer vb_b;
        VkDeviceSize vb_o, vb_z, vb_s;
        const bool ok = resolve_one_vb_slot(b, s, vstamp, kept_vb, zero_buffer, stamp_fn, bind_fn,
                                            vb_b, vb_o, vb_z, vb_s);
        if (ok) resolved_ok_mask |= uint16_t(1u << b);
        cv.b[b] = vb_b;
        cv.o[b] = vb_o;
        cv.z[b] = vb_z;
        cv.s[b] = vb_s;
        cv.known_mask |= uint16_t(1u << b);
    }
    if (stamp_fn() == vstamp) {
        cv.bound_mask |= resolved_ok_mask;
    } else {
        cv.bound_mask &= uint16_t(1u << 15);
        cv.stamp = 0;
    }
}

template <class CmdBoundT, class LogFn>
inline void check_vb_parity(const CheckVb& cv, const CmdBoundT& cb, uint16_t stream_mask, bool zero_used,
                            uint64_t prog_key, uint64_t& mismatches, LogFn&& log_fn) {
    const uint16_t need_mask = (uint16_t)(stream_mask | (zero_used ? (1u << 15) : 0u));
    for (uint32_t b = 0; b < 16; b++) {
        if (!((need_mask >> b) & 1u)) continue;
        if (!cb.vb_valid || cv.b[b] != cb.vb.b[b] || cv.o[b] != cb.vb.o[b] ||
            cv.z[b] != cb.vb.z[b] || cv.s[b] != cb.vb.s[b]) {
            if (mismatches++ < 20)
                log_fn(b, prog_key, cv.b[b], cv.o[b], cv.z[b], cv.s[b],
                       cb.vb.b[b], cb.vb.o[b], cb.vb.z[b], cb.vb.s[b]);
            break;
        }
    }
}

} // namespace mkwvk::pipe_vb_memo
