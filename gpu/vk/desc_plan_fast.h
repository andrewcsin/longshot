#pragma once
// Precompiled per-Program descriptor plans and L1 256x2 MRU cache for build_descriptors (vk_draw.cpp).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>
#include <vector>

#include "flat_map.h"
#include "vk_internal.h"
#include "vk_shader.h"
#include "vk_state.h"

namespace mkwvk::desc_plan_fast {

constexpr size_t kL1Sets = 256;
constexpr size_t kL1Ways = 2;

enum class OpKind : uint8_t {
    UniformBuffer,
    SsboMiss,
    SsboSimTurf,
    Ssbo,
    TexelBuffer,
    ImageBuffer,
    Tex,
    TexTable,
    Image,
};

enum class PatchKind : uint8_t {
    Buf,
    Img,
    View,
};

enum class C2Source : uint8_t {
    None = 0,
    Tex = 1,
    Samp = 2,
    Img = 3,
};

// PlanOp::flags bits (scoped by OpKind)
enum : uint8_t {
    // Ssbo / SsboSimTurf / SsboMiss
    kSsboWritten = 1u << 0,
    kSsboMemoEligible = 1u << 1,
    kSsboCanMemo = 1u << 2,
    kSsboC0Fast = 1u << 3,
    kSsboTableEntry = 1u << 4,
    kSsboPtrTable0x880 = 1u << 5,
    kSsboNativeGlobalBounds = 1u << 6,

    // Tex / TexTable / Image / TexelBuffer / ImageBuffer
    kTexIsDepth = 1u << 0,
    kImgIsWritten = 1u << 0,
    kTexelStorage = 1u << 0,
    kTexDeferOk = 1u << 1,
    kTexIsPtr = 1u << 2,
    kHandleC2Fast = 1u << 3,
    kHandleHasSec = 1u << 4,
    kHandleShiftSingle = 1u << 5,
};

// (the dynamic build's entry, DescWriter::UboEntry: the trailing fields are RX_VK_DESC_SPAN_FAST's unchanged-UBO skip,
// update_ubo_descriptors, stamped per build by execute_plan as build_descriptors stamps them)
struct UboEntry {
    uint32_t write_idx;
    uint32_t buf_idx;
    uint8_t nvn_stage;
    uint8_t slot;
    uint8_t st_index;
    uint64_t addr, size, ub_gen, bind_stamp, cap_view;
    VkDescriptorBufferInfo cached;
};

struct WritePatch {
    uint32_t write_idx;
    uint32_t offset;
    PatchKind kind;
};

struct PlanOp {
    OpKind kind;
    uint8_t nvn_stage;
    uint8_t cbuf_index;
    uint8_t sec_cbuf_index;
    uint16_t st_index;
    uint16_t desc_index;
    uint32_t k;
    uint32_t cbuf_off;
    uint32_t sec_cbuf_off;
    uint32_t slot_or_prog;
    uint8_t flags;
    uint8_t ssbo_or_vt;
    uint8_t c2_src;
    uint8_t sec_c2_src;
    uint8_t c2_slot;
    uint8_t sec_c2_slot;
    uint8_t shift_left;
    uint8_t sec_shift_left;
    VkFormat image_fmt;
};

struct DescPlan {
    const Program* prog = nullptr;
    uint64_t key = 0;
    uint64_t variant = 0;
    uint64_t plan_id = 0;
    uint32_t nbuf = 0;
    uint32_t nimg = 0;
    uint32_t nview = 0;
    uint32_t nssbo = 0;
    uint32_t nfp = 0;
    bool ubo_delta_safe = false;
    bool push = false;
    bool has_tex = false;
    std::vector<VkWriteDescriptorSet> writes_tpl;
    std::vector<WritePatch> patches;
    std::vector<UboEntry> ubo_entries_tpl;
    std::vector<PlanOp> ops;
};

struct L1Entry {
    const Program* ptr;
    uint64_t key;
    uint64_t variant;
    uint32_t plan_idx;
    uint32_t pad;
};
static_assert(sizeof(L1Entry) == 32);

struct alignas(64) L1Set {
    L1Entry ways[kL1Ways];
};
static_assert(sizeof(L1Set) == 64);

struct State {
    L1Set l1[kL1Sets]{};
    std::vector<DescPlan> plans;
    FlatMap<uint64_t, uint32_t> by_prog;
    std::vector<uint32_t> table_scratch;
    uint64_t next_plan_id = 1;
    uint64_t last_plan_id = 0;
    const void* last_bufs_ptr = nullptr;
    const void* last_imgs_ptr = nullptr;
    const void* last_views_ptr = nullptr;
    uint64_t local_hits = 0;
    uint64_t local_tpl_reuses = 0;
};

inline constexpr uint32_t kSsboTable[kNvnStages] = {0x110, 0x510, 0x410, 0x210, 0x310, 0, 0x670, 0x770};

inline void c2_classify(int ns, uint32_t offset, uint8_t& src, uint8_t& slot) {
    src = (uint8_t)C2Source::None;
    slot = 0;
    if ((unsigned)ns >= (unsigned)kNvnStages || offset + 4 > 0xA00u || (offset & 7u)) return;
    if (offset >= 0x568u && offset < 0x568u + 8u * 128u) {
        src = (uint8_t)C2Source::Samp;
        slot = (uint8_t)((offset - 0x568u) >> 3);
    } else if (offset >= 0x168u && offset < 0x168u + 8u * 128u) {
        src = (uint8_t)C2Source::Tex;
        slot = (uint8_t)((offset - 0x168u) >> 3);
    } else if (offset >= 0x120u && offset < 0x120u + 8u * 9u) {
        src = (uint8_t)C2Source::Img;
        slot = (uint8_t)((offset - 0x120u) >> 3);
    } else if (offset >= 0x20u && offset < 0x20u + 8u * 32u) {
        src = (uint8_t)C2Source::Tex;
        slot = (uint8_t)((offset - 0x20u) >> 3);
    }
}

[[gnu::always_inline]] inline uint32_t c2_read_classified(const NvnState& s, uint8_t ns, uint8_t src, uint8_t slot) {
    switch ((C2Source)src) {
    case C2Source::Tex: return (uint32_t)s.tex[ns][slot];
    case C2Source::Samp: return (uint32_t)s.samp[ns][slot];
    case C2Source::Img: return (uint32_t)s.img[ns][slot];
    default: return 0u;
    }
}

[[gnu::always_inline]] inline uint32_t c2_handle_op(const NvnState& s, const PlanOp& op) {
    uint32_t h = c2_read_classified(s, op.nvn_stage, op.c2_src, op.c2_slot);
    if (op.flags & kHandleHasSec) {
        const uint32_t b = c2_read_classified(s, op.nvn_stage, op.sec_c2_src, op.sec_c2_slot);
        h = (h << op.shift_left) | (b << op.sec_shift_left);
    } else if (op.flags & kHandleShiftSingle) {
        h <<= op.shift_left;
    }
    return h;
}

template <typename D>
inline void fill_handle_op(PlanOp& op, int ns, const D& d, uint32_t k) {
    op.cbuf_index = (uint8_t)std::min<uint32_t>(d.cbuf_index, 255u);
    const uint32_t step = d.size_shift < 32u ? (1u << d.size_shift) : 0u;
    op.cbuf_off = d.cbuf_offset + k * step;
    op.slot_or_prog = d.handle_program;
    if (d.handle_program != ~0U || (unsigned)ns >= (unsigned)kNvnStages || d.cbuf_index != 2 || d.size_shift >= 32u) {
        return;
    }
    if constexpr (requires { d.has_secondary; }) {
        if (d.has_secondary) {
            if (d.secondary_cbuf_index != 2 || d.shift_left >= 32u || d.secondary_shift_left >= 32u) return;
            op.flags |= kHandleC2Fast | kHandleHasSec;
            op.sec_cbuf_index = (uint8_t)std::min<uint32_t>(d.secondary_cbuf_index, 255u);
            op.sec_cbuf_off = d.secondary_cbuf_offset + k * step;
            op.shift_left = (uint8_t)d.shift_left;
            op.sec_shift_left = (uint8_t)d.secondary_shift_left;
            c2_classify(ns, op.cbuf_off, op.c2_src, op.c2_slot);
            c2_classify(ns, op.sec_cbuf_off, op.sec_c2_src, op.sec_c2_slot);
            return;
        }
        if (d.shift_single_word) {
            if (d.shift_left >= 32u) return;
            op.flags |= kHandleC2Fast | kHandleShiftSingle;
            op.shift_left = (uint8_t)d.shift_left;
            c2_classify(ns, op.cbuf_off, op.c2_src, op.c2_slot);
            return;
        }
    }
    op.flags |= kHandleC2Fast;
    c2_classify(ns, op.cbuf_off, op.c2_src, op.c2_slot);
}

inline uint32_t l1_index(const Program* ptr, uint64_t key, uint64_t variant) {
    uint64_t h = (uint64_t)(uintptr_t)ptr;
    h = (h >> 4) * 0x9E3779B97F4A7C15ull ^ key ^ (variant * 0xBF58476D1CE4E5B9ull);
    h ^= h >> 32;
    return (uint32_t)(h & (kL1Sets - 1));
}

inline void l1_invalidate(State& st, const Program* ptr, uint64_t key, uint64_t variant) {
    if (!ptr) return;
    const uint32_t set_idx = l1_index(ptr, key, variant);
    L1Set& set = st.l1[set_idx];
    for (size_t w = 0; w < kL1Ways; w++) {
        if (set.ways[w].ptr == ptr && set.ways[w].key == key && set.ways[w].variant == variant) {
            set.ways[w] = L1Entry{};
        }
    }
}

template <typename ViewTypeFn, typename ImageFmtFn, typename UboSafeFn, typename StoragePtrFn>
inline void compile_plan(const Program& p, uint64_t plan_id, DescPlan& out, ViewTypeFn&& view_type_fn,
                         ImageFmtFn&& image_fmt_fn, UboSafeFn&& ubo_safe_fn, StoragePtrFn&& storage_ptr_fn) {
    out.prog = &p;
    out.key = p.key;
    out.variant = p.variant;
    out.plan_id = plan_id;
    out.nbuf = 0;
    out.nimg = 0;
    out.nview = 0;
    out.nssbo = 0;
    out.nfp = 0;
    out.ubo_delta_safe = ubo_safe_fn(p);
    out.push = p.push;
    out.has_tex = false;
    out.writes_tpl.clear();
    out.patches.clear();
    out.ubo_entries_tpl.clear();
    out.ops.clear();

    uint32_t binding = 0;
    auto push_write = [&](VkDescriptorType type, uint32_t count, PatchKind pkind, uint32_t offset) -> uint32_t {
        const uint32_t wi = (uint32_t)out.writes_tpl.size();
        VkWriteDescriptorSet w{};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstBinding = binding++;
        w.descriptorCount = count;
        w.descriptorType = type;
        out.writes_tpl.push_back(w);
        out.patches.push_back({wi, offset, pkind});
        return wi;
    };

    for (size_t si = 0; si < p.stages.size(); si++) {
        const Stage& st = p.stages[si];
        const Shader::Info& info = st.info;
        const int ns = st.nvn_stage;
        const uint8_t ns_u8 = (uint8_t)std::clamp(ns, 0, kNvnStages - 1);

        // 1. Constant buffers
        for (size_t di = 0; di < info.constant_buffer_descriptors.size(); di++) {
            const auto& d = info.constant_buffer_descriptors[di];
            const uint32_t first = out.nbuf;
            const uint32_t wi = push_write(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, d.count, PatchKind::Buf, first);
            for (uint32_t k = 0; k < d.count; k++) {
                const uint32_t buf_idx = out.nbuf++;
                const uint32_t slot = d.index + k;
                if (out.ubo_delta_safe && slot >= 3 && slot < 3 + 16) {
                    out.ubo_entries_tpl.push_back({wi, buf_idx, (uint8_t)ns, (uint8_t)slot, (uint8_t)si});
                }
                PlanOp op{};
                op.kind = OpKind::UniformBuffer;
                op.nvn_stage = ns_u8;
                op.st_index = (uint16_t)si;
                op.desc_index = (uint16_t)di;
                op.k = k;
                op.slot_or_prog = slot;
                out.ops.push_back(op);
            }
        }

        // 2. Storage buffers
        for (size_t di = 0; di < info.storage_buffers_descriptors.size(); di++) {
            const auto& d = info.storage_buffers_descriptors[di];
            const uint32_t first = out.nbuf;
            push_write(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, d.count, PatchKind::Buf, first);
            out.nssbo += d.count;
            const bool is_sim_turf = Shader::IsSimTurfStorage(d);
            const bool is_ptr_0x880 = (d.cbuf_index == 0 && d.cbuf_offset == 0x880 && d.count == 3);
            const bool sm_eligible = !d.is_written && !is_sim_turf && !is_ptr_0x880;
            const bool can_memo = !info.native_global_bounds || d.count > 1 || d.cbuf_index == 0;
            const uint32_t orig_off = Shader::SimTurfStorageOrig(d);
            for (uint32_t k = 0; k < d.count; k++) {
                out.nbuf++;
                const uint32_t off = orig_off + k * 16;
                PlanOp op{};
                op.nvn_stage = ns_u8;
                op.cbuf_index = (uint8_t)std::min<uint32_t>(d.cbuf_index, 255u);
                op.st_index = (uint16_t)si;
                op.desc_index = (uint16_t)di;
                op.k = k;
                op.cbuf_off = off;
                op.slot_or_prog = d.cbuf_offset;
                if (d.count == 1 && d.cbuf_index == 0 && d.cbuf_offset == 0xff0) {
                    op.kind = OpKind::SsboMiss;
                } else {
                    op.kind = is_sim_turf ? OpKind::SsboSimTurf : OpKind::Ssbo;
                    if (d.is_written) op.flags |= kSsboWritten;
                    if (sm_eligible) op.flags |= kSsboMemoEligible;
                    if (can_memo) op.flags |= kSsboCanMemo;
                    if (d.count > 1) op.flags |= kSsboTableEntry;
                    if (is_ptr_0x880) op.flags |= kSsboPtrTable0x880;
                    if (info.native_global_bounds) op.flags |= kSsboNativeGlobalBounds;
                    if ((unsigned)ns < (unsigned)kNvnStages && d.cbuf_index == 0) {
                        const uint32_t base = kSsboTable[ns];
                        if (base != 0 && off >= base && off + 16u <= base + 256u && ((off - base) & 15u) == 0) {
                            op.flags |= kSsboC0Fast;
                            op.ssbo_or_vt = (uint8_t)((off - base) >> 4);
                        }
                    }
                }
                out.ops.push_back(op);
            }
        }

        // 3. Texture buffers
        for (size_t di = 0; di < info.texture_buffer_descriptors.size(); di++) {
            const auto& d = info.texture_buffer_descriptors[di];
            const uint32_t first = out.nview;
            push_write(VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, d.count, PatchKind::View, first);
            out.nfp += d.count;
            for (uint32_t k = 0; k < d.count; k++) {
                out.nview++;
                PlanOp op{};
                op.kind = OpKind::TexelBuffer;
                op.nvn_stage = ns_u8;
                op.st_index = (uint16_t)si;
                op.desc_index = (uint16_t)di;
                op.k = k;
                fill_handle_op(op, ns, d, k);
                out.ops.push_back(op);
            }
        }

        // 4. Image buffers
        for (size_t di = 0; di < info.image_buffer_descriptors.size(); di++) {
            const auto& d = info.image_buffer_descriptors[di];
            const uint32_t first = out.nview;
            push_write(VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, d.count, PatchKind::View, first);
            out.nfp += d.count;
            for (uint32_t k = 0; k < d.count; k++) {
                out.nview++;
                PlanOp op{};
                op.kind = OpKind::ImageBuffer;
                op.nvn_stage = ns_u8;
                op.st_index = (uint16_t)si;
                op.desc_index = (uint16_t)di;
                op.k = k;
                op.flags |= kTexelStorage;
                fill_handle_op(op, ns, d, k);
                out.ops.push_back(op);
            }
        }

        // 5. Sampled textures
        if (!info.texture_descriptors.empty()) out.has_tex = true;
        const bool defer_ok = (st.vk_stage != VK_SHADER_STAGE_COMPUTE_BIT);
        const bool frag = (st.vk_stage == VK_SHADER_STAGE_FRAGMENT_BIT);
        for (size_t di = 0; di < info.texture_descriptors.size(); di++) {
            const auto& d = info.texture_descriptors[di];
            const uint32_t first = out.nimg;
            push_write(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, d.count, PatchKind::Img, first);
            out.nfp += d.count;
            const VkImageViewType vt = view_type_fn(d.type);
            const bool is_table = (d.handle_program != ~0U && d.count > 1);
            if (is_table) {
                out.nimg += d.count;
                PlanOp op{};
                op.kind = OpKind::TexTable;
                op.nvn_stage = ns_u8;
                op.st_index = (uint16_t)si;
                op.desc_index = (uint16_t)di;
                op.k = d.count;
                op.slot_or_prog = d.handle_program;
                op.ssbo_or_vt = (uint8_t)vt;
                if (d.is_depth) op.flags |= kTexIsDepth;
                if (defer_ok) op.flags |= kTexDeferOk;
                out.ops.push_back(op);
            } else {
                for (uint32_t k = 0; k < d.count; k++) {
                    out.nimg++;
                    PlanOp op{};
                    op.kind = OpKind::Tex;
                    op.nvn_stage = ns_u8;
                    op.st_index = (uint16_t)si;
                    op.desc_index = (uint16_t)di;
                    op.k = k;
                    op.ssbo_or_vt = (uint8_t)vt;
                    if (d.is_depth) op.flags |= kTexIsDepth;
                    if (defer_ok) op.flags |= kTexDeferOk;
                    if (frag && storage_ptr_fn(info, d, k)) {
                        op.flags |= kTexIsPtr;
                    } else {
                        fill_handle_op(op, ns, d, k);
                    }
                    out.ops.push_back(op);
                }
            }
        }

        // 6. Storage images
        for (size_t di = 0; di < info.image_descriptors.size(); di++) {
            const auto& d = info.image_descriptors[di];
            const uint32_t first = out.nimg;
            push_write(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, d.count, PatchKind::Img, first);
            out.nfp += d.count;
            const VkImageViewType vt = view_type_fn(d.type);
            const VkFormat fmt = image_fmt_fn(d.format);
            for (uint32_t k = 0; k < d.count; k++) {
                out.nimg++;
                PlanOp op{};
                op.kind = OpKind::Image;
                op.nvn_stage = ns_u8;
                op.st_index = (uint16_t)si;
                op.desc_index = (uint16_t)di;
                op.k = k;
                op.ssbo_or_vt = (uint8_t)vt;
                op.image_fmt = fmt;
                if (d.is_written) op.flags |= kImgIsWritten;
                fill_handle_op(op, ns, d, k);
                out.ops.push_back(op);
            }
        }
    }
}

template <typename ViewTypeFn, typename ImageFmtFn, typename UboSafeFn, typename StoragePtrFn>
[[gnu::noinline]] inline const DescPlan& get_plan_slow(State& st, const Program& p, uint32_t set_idx,
                                                        ViewTypeFn&& view_type_fn, ImageFmtFn&& image_fmt_fn,
                                                        UboSafeFn&& ubo_safe_fn, StoragePtrFn&& storage_ptr_fn) {
    const uint64_t prog_key = (uint64_t)(uintptr_t)&p;
    uint32_t plan_idx = 0;
    if (auto* slot = st.by_prog.find(prog_key)) {
        plan_idx = slot->second;
        DescPlan& existing = st.plans[plan_idx];
        if (existing.prog != &p || existing.key != p.key || existing.variant != p.variant) {
            l1_invalidate(st, existing.prog, existing.key, existing.variant);
            compile_plan(p, st.next_plan_id++, existing, view_type_fn, image_fmt_fn, ubo_safe_fn, storage_ptr_fn);
        } else {
            st.local_hits++;
        }
    } else {
        plan_idx = (uint32_t)st.plans.size();
        st.plans.emplace_back();
        compile_plan(p, st.next_plan_id++, st.plans.back(), view_type_fn, image_fmt_fn, ubo_safe_fn, storage_ptr_fn);
        st.by_prog[prog_key] = plan_idx;
    }
    L1Set& set = st.l1[set_idx];
    set.ways[1] = set.ways[0];
    set.ways[0] = {&p, p.key, p.variant, plan_idx, 0};
    return st.plans[plan_idx];
}

template <typename ViewTypeFn, typename ImageFmtFn, typename UboSafeFn, typename StoragePtrFn>
[[gnu::always_inline]] inline const DescPlan& get_plan(State& st, const Program& p, ViewTypeFn&& view_type_fn,
                                                       ImageFmtFn&& image_fmt_fn, UboSafeFn&& ubo_safe_fn,
                                                       StoragePtrFn&& storage_ptr_fn) {
    const uint32_t set_idx = l1_index(&p, p.key, p.variant);
    L1Set& set = st.l1[set_idx];
    L1Entry& w0 = set.ways[0];
    if (w0.ptr == &p && w0.key == p.key && w0.variant == p.variant) {
        st.local_hits++;
        return st.plans[w0.plan_idx];
    }
    L1Entry& w1 = set.ways[1];
    if (w1.ptr == &p && w1.key == p.key && w1.variant == p.variant) {
        std::swap(w0, w1);
        st.local_hits++;
        return st.plans[w0.plan_idx];
    }
    return get_plan_slow(st, p, set_idx, view_type_fn, image_fmt_fn, ubo_safe_fn, storage_ptr_fn);
}

[[gnu::always_inline]] inline bool prepare_writes(State& st, const DescPlan& plan,
                                                  std::vector<VkWriteDescriptorSet>& writes,
                                                  const VkDescriptorBufferInfo* bp,
                                                  const VkDescriptorImageInfo* ip, const VkBufferView* vp) {
    if (st.last_plan_id == plan.plan_id && plan.push && writes.size() == plan.writes_tpl.size() &&
        st.last_bufs_ptr == bp && st.last_imgs_ptr == ip && st.last_views_ptr == vp) {
        return true;
    }
    writes.resize(plan.writes_tpl.size());
    if (!plan.writes_tpl.empty()) {
        std::memcpy(writes.data(), plan.writes_tpl.data(), plan.writes_tpl.size() * sizeof(VkWriteDescriptorSet));
        VkWriteDescriptorSet* wp = writes.data();
        for (const WritePatch& pt : plan.patches) {
            switch (pt.kind) {
            case PatchKind::Buf: wp[pt.write_idx].pBufferInfo = bp + pt.offset; break;
            case PatchKind::Img: wp[pt.write_idx].pImageInfo = ip + pt.offset; break;
            case PatchKind::View: wp[pt.write_idx].pTexelBufferView = vp + pt.offset; break;
            }
        }
    }
    st.last_plan_id = plan.plan_id;
    st.last_bufs_ptr = bp;
    st.last_imgs_ptr = ip;
    st.last_views_ptr = vp;
    return false;
}

template <typename Writer, typename SampledVec, typename WrittenVec, typename Ops>
inline bool execute_plan(const NvnState& s, const Program& p, State& st_state, const DescPlan& plan, Writer& out,
                         std::vector<uint64_t>& fp_out, bool& fp_dummy_out, SampledVec& sampled_out,
                         WrittenVec& written_out, bool fp_on, Ops&& ops) {
    using TexturePtr = typename std::remove_reference_t<Ops>::TexturePtr;
    out.ubo_delta_safe = plan.ubo_delta_safe;
    out.depth_samples.clear();
    fp_out.clear();
    fp_dummy_out = false;
    sampled_out.clear();
    written_out.clear();
    if (fp_on) fp_out.reserve(plan.nfp);

    out.bufs.resize(plan.nbuf);
    out.imgs.resize(plan.nimg);
    out.views.resize(plan.nview);
    VkDescriptorBufferInfo* bp = out.bufs.data();
    VkDescriptorImageInfo* const ip_base = out.imgs.data();
    VkDescriptorImageInfo* ip = ip_base;
    VkBufferView* vp = out.views.data();
    const bool reused = prepare_writes(st_state, plan, out.writes, bp, ip_base, vp);
    if (reused) st_state.local_tpl_reuses++;

    UboEntry* ue = nullptr;
    UboEntry* ue_end = nullptr;
    if (plan.ubo_delta_safe && !plan.ubo_entries_tpl.empty()) {
        out.ubo_entries.resize(plan.ubo_entries_tpl.size());
        std::memcpy(out.ubo_entries.data(), plan.ubo_entries_tpl.data(),
                    plan.ubo_entries_tpl.size() * sizeof(UboEntry));
        ue = out.ubo_entries.data();
        ue_end = ue + out.ubo_entries.size();
        ops.begin_ubo_entries();   // (the UBO generation and capture view, read once before the first uniform_range)
    } else {
        out.ubo_entries.clear();
    }

    auto fp_note = [&](uint32_t handle) {
        if (fp_on) {
            const uint32_t slot = handle & 0xFFFFFu;
            fp_out.push_back((uint64_t)ops.texture_slot_version((int)slot) << 20 | slot);
            fp_dummy_out |= (handle == 0);
        }
    };

    for (const PlanOp& op : plan.ops) {
        switch (op.kind) {
        case OpKind::UniformBuffer: {
            const VkDescriptorBufferInfo bi = ops.uniform_range(s, p.stages[op.st_index], op.slot_or_prog);
            if (ue != ue_end && ue->buf_idx == (uint32_t)(bp - out.bufs.data())) ops.stamp_ubo_entry(s, *ue++, bi);
            *bp++ = bi;
            break;
        }
        case OpKind::SsboMiss: {
            ops.ssbo_sync_stage(op.st_index);
            *bp++ = ops.miss_binding(p.key);
            break;
        }
        case OpKind::SsboSimTurf: {
            ops.ssbo_sync_stage(op.st_index);
            const Stage& st = p.stages[op.st_index];
            const uint64_t a = ops.stage_cbuf_word(s, st, 0, op.cbuf_off) |
                               (uint64_t)ops.stage_cbuf_word(s, st, 0, op.cbuf_off + 4) << 32;
            const VkDescriptorBufferInfo g = ops.sim_turf_binding(p, st, op, a);
            if (g.buffer) {
                *bp++ = g;
                break;
            }
            const uint64_t addr = ops.stage_cbuf_word(s, st, op.cbuf_index, op.cbuf_off) |
                                  (uint64_t)ops.stage_cbuf_word(s, st, op.cbuf_index, op.cbuf_off + 4) << 32;
            const uint64_t size = ops.stage_cbuf_word(s, st, op.cbuf_index, op.cbuf_off + 8);
            *bp++ = ops.ssbo_slow(s, p, op, addr, size);
            break;
        }
        case OpKind::Ssbo: {
            ops.ssbo_sync_stage(op.st_index);
            uint64_t addr = 0, size = 0;
            if (op.flags & kSsboC0Fast) {
                const nvn_p_bind_buf& e = s.ssbo[op.nvn_stage][op.ssbo_or_vt];
                addr = e.addr;
                size = (uint32_t)e.size;
            } else {
                const Stage& st = p.stages[op.st_index];
                addr = ops.stage_cbuf_word(s, st, op.cbuf_index, op.cbuf_off) |
                       (uint64_t)ops.stage_cbuf_word(s, st, op.cbuf_index, op.cbuf_off + 4) << 32;
                size = ops.stage_cbuf_word(s, st, op.cbuf_index, op.cbuf_off + 8);
            }
            VkDescriptorBufferInfo memo_buf{};
            if (ops.try_ssbo_memo(p, op, addr, size, memo_buf)) {
                *bp++ = memo_buf;
                break;
            }
            *bp++ = ops.ssbo_slow(s, p, op, addr, size);
            break;
        }
        case OpKind::TexelBuffer:
        case OpKind::ImageBuffer: {
            const bool storage = (op.flags & kTexelStorage) != 0;
            const uint32_t handle =
                (op.flags & kHandleC2Fast)
                    ? c2_handle_op(s, op)
                    : (storage ? ops.handle_of(s, p.stages[op.st_index],
                                               p.stages[op.st_index].info.image_buffer_descriptors[op.desc_index],
                                               op.k)
                               : ops.handle_of(s, p.stages[op.st_index],
                                               p.stages[op.st_index].info.texture_buffer_descriptors[op.desc_index],
                                               op.k));
            fp_note(handle);
            *vp++ = ops.texel_view(handle, storage);
            break;
        }
        case OpKind::Tex: {
            ops.tex_sync_stage(op.st_index);
            const uint32_t handle =
                (op.flags & kTexIsPtr)
                    ? 0u
                    : ((op.flags & kHandleC2Fast)
                           ? c2_handle_op(s, op)
                           : ops.handle_of(s, p.stages[op.st_index],
                                           p.stages[op.st_index].info.texture_descriptors[op.desc_index], op.k));
            const VkImageViewType vt = (VkImageViewType)op.ssbo_or_vt;
            const bool is_depth = (op.flags & kTexIsDepth) != 0;
            const bool defer_ok = (op.flags & kTexDeferOk) != 0;
            const VkImageView dummy = ops.dummy_view(vt, is_depth);
            if (ops.try_tex_memo(handle, vt, is_depth, defer_ok, dummy, fp_on, fp_out, fp_dummy_out, sampled_out,
                                 out.depth_samples, (size_t)(ip - ip_base), *ip)) {
                ip++;
                break;
            }
            const uint32_t pre_slot_ver = ops.texture_slot_version((int)(handle & 0xFFFFFu));
            fp_note(handle);
            TexturePtr tex = nullptr;
            VkImageView raw_view = ops.sample_tex_view(handle, vt, defer_ok, &tex);
            ops.guard_depth_comparison(raw_view, tex, is_depth, false, p.key, op.k);
            const bool depth_img = raw_view && ops.is_depth_tex(tex);
            if (raw_view && tex && ops.tex_gpu_written(tex)) sampled_out.push_back(tex);
            if (depth_img) out.depth_samples.push_back({tex, (size_t)(ip - ip_base)});
            const VkImageView view = raw_view ? raw_view : dummy;
            if (!raw_view && handle != 0) ops.note_dummy_tex();
            const VkSampler samp = ops.sampler_for((int)(handle >> 20), is_depth, ops.tex_one_level(tex));
            *ip++ = {samp, view,
                     depth_img ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL};
            ops.store_tex_memo(handle, vt, is_depth, defer_ok, samp, raw_view, tex, depth_img, pre_slot_ver);
            break;
        }
        case OpKind::TexTable: {
            const Stage& st = p.stages[op.st_index];
            const VkImageViewType vt = (VkImageViewType)op.ssbo_or_vt;
            const bool is_depth = (op.flags & kTexIsDepth) != 0;
            const bool defer_ok = (op.flags & kTexDeferOk) != 0;
            const VkImageView dummy = ops.dummy_view(vt, is_depth);
            st_state.table_scratch.resize(op.k);
            ops.stage_handles(s, st, op.slot_or_prog, op.k, st_state.table_scratch.data(), p.key);
            uint32_t prev_handle = 0;
            VkImageView prev_view = VK_NULL_HANDLE;
            TexturePtr prev_tex = nullptr;
            bool have_prev = false;
            for (uint32_t k = 0; k < op.k; k++) {
                const uint32_t handle = st_state.table_scratch[k];
                fp_note(handle);
                TexturePtr tex = nullptr;
                VkImageView view = VK_NULL_HANDLE;
                if (have_prev && handle == prev_handle) {
                    view = prev_view;
                    tex = prev_tex;
                } else {
                    view = ops.sample_tex_view(handle, vt, defer_ok, &tex);
                    ops.guard_depth_comparison(view, tex, is_depth, true, p.key, k);
                    prev_handle = handle;
                    prev_view = view;
                    prev_tex = tex;
                    have_prev = true;
                }
                if (k + 1 == op.k && view) ops.note_table_last(p, k, tex);
                const bool depth_img = view && ops.is_depth_tex(tex);
                if (view && tex && ops.tex_gpu_written(tex)) sampled_out.push_back(tex);
                if (depth_img) out.depth_samples.push_back({tex, (size_t)(ip - ip_base)});
                if (!view) {
                    view = dummy;
                    if (handle != 0) ops.note_dummy_tex();
                }
                const VkSampler samp = ops.sampler_for((int)(handle >> 20), is_depth, ops.tex_one_level(tex));
                *ip++ = {samp, view,
                         depth_img ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL};
            }
            break;
        }
        case OpKind::Image: {
            const uint32_t handle =
                (op.flags & kHandleC2Fast)
                    ? c2_handle_op(s, op)
                    : ops.handle_of(s, p.stages[op.st_index],
                                    p.stages[op.st_index].info.image_descriptors[op.desc_index], op.k);
            fp_note(handle);
            const VkImageViewType vt = (VkImageViewType)op.ssbo_or_vt;
            const bool is_written = (op.flags & kImgIsWritten) != 0;
            TexturePtr tex = nullptr;
            uint32_t level = 0;
            VkImageView view = ops.storage_img_view(handle, vt, op.image_fmt, &tex, &level);
            ops.on_storage_image(p, handle, op.image_fmt, is_written, tex, level, view, written_out);
            if (view && tex) sampled_out.push_back(tex);
            if (!view && ops.need_dummy_storage_img()) view = ops.dummy_view(vt, false);
            *ip++ = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
            break;
        }
        }
    }
    return reused;
}

} // namespace mkwvk::desc_plan_fast
