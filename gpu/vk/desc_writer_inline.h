#pragma once
// Wave 26A (RX_VK_DESC_WRITER_INLINE): zero-growth-check / zero-steady-state-alloc descriptor staging
// for build_descriptors() and DescWriter (gpu/vk/vk_draw.cpp).
//
// Pre-computes exact / tight upper bounds (DescBuildPlan) from Program descriptor lists once before the
// stage loops, reserves DescWriter's stable backing buffers (bufs, imgs, views, writes) once, and writes
// all per-descriptor outputs through stack-inline pointer-bump cursors (InlineCursorBuf) with reusable TLS
// OverflowScratch fallback and a single memcpy-backed assign() commit at build completion.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <type_traits>
#include <vector>

#include "vk_internal.h"

namespace mkwvk::desc_writer_inline {

inline constexpr size_t kInlineWrites = 32;
inline constexpr size_t kInlineBufs = 48;
inline constexpr size_t kInlineImgs = 48;
inline constexpr size_t kInlineViews = 16;
inline constexpr size_t kInlineUbos = 24;
inline constexpr size_t kInlineDepths = 16;
inline constexpr size_t kInlineFp = 64;
inline constexpr size_t kInlineSampled = 48;
inline constexpr size_t kInlineTable = 128;

[[gnu::always_inline]] inline bool checked_add(size_t a, size_t b, size_t& out) noexcept {
    if (a > std::numeric_limits<size_t>::max() - b) return false;
    out = a + b;
    return true;
}

template <typename T>
[[gnu::always_inline]] inline bool count_fits(size_t n) noexcept {
    return n <= (static_cast<size_t>(std::numeric_limits<ptrdiff_t>::max()) / sizeof(T));
}

struct DescBuildPlan {
    size_t nwrite = 0;
    size_t nbuf = 0;
    size_t nimg = 0;
    size_t nview = 0;
    size_t nubo = 0;
    size_t ndepth = 0;
    size_t nfp = 0;
    size_t nsampled = 0;
    bool ok = true;
};

template <class ProgramT>
inline bool compute_program_counts(const ProgramT& p, size_t& nbuf, size_t& nimg, size_t& nview) noexcept {
    nbuf = 0;
    nimg = 0;
    nview = 0;
    for (const auto& st : p.stages) {
        const auto& info = st.info;
        for (const auto& d : info.constant_buffer_descriptors) {
            if (!checked_add(nbuf, static_cast<size_t>(d.count), nbuf)) return false;
        }
        for (const auto& d : info.storage_buffers_descriptors) {
            if (!checked_add(nbuf, static_cast<size_t>(d.count), nbuf)) return false;
        }
        for (const auto& d : info.texture_buffer_descriptors) {
            if (!checked_add(nview, static_cast<size_t>(d.count), nview)) return false;
        }
        for (const auto& d : info.image_buffer_descriptors) {
            if (!checked_add(nview, static_cast<size_t>(d.count), nview)) return false;
        }
        for (const auto& d : info.texture_descriptors) {
            if (!checked_add(nimg, static_cast<size_t>(d.count), nimg)) return false;
        }
        for (const auto& d : info.image_descriptors) {
            if (!checked_add(nimg, static_cast<size_t>(d.count), nimg)) return false;
        }
    }
    return true;
}

template <class ProgramT>
inline DescBuildPlan compute_plan(const ProgramT& p, bool ubo_delta_safe, bool fp_on, size_t nbuf, size_t nimg,
                                  size_t nview) noexcept {
    DescBuildPlan plan;
    plan.nbuf = nbuf;
    plan.nimg = nimg;
    plan.nview = nview;
    plan.ndepth = nimg;
    plan.nsampled = nimg;
    for (const auto& st : p.stages) {
        const auto& info = st.info;
        if (!checked_add(plan.nwrite, info.constant_buffer_descriptors.size(), plan.nwrite) ||
            !checked_add(plan.nwrite, info.storage_buffers_descriptors.size(), plan.nwrite) ||
            !checked_add(plan.nwrite, info.texture_buffer_descriptors.size(), plan.nwrite) ||
            !checked_add(plan.nwrite, info.image_buffer_descriptors.size(), plan.nwrite) ||
            !checked_add(plan.nwrite, info.texture_descriptors.size(), plan.nwrite) ||
            !checked_add(plan.nwrite, info.image_descriptors.size(), plan.nwrite)) {
            plan.ok = false;
            return plan;
        }
        if (ubo_delta_safe) {
            for (const auto& d : info.constant_buffer_descriptors) {
                if (!checked_add(plan.nubo, static_cast<size_t>(d.count), plan.nubo)) {
                    plan.ok = false;
                    return plan;
                }
            }
        }
    }
    if (fp_on) {
        if (!checked_add(nview, nimg, plan.nfp)) {
            plan.ok = false;
            return plan;
        }
    }
    if (!count_fits<VkWriteDescriptorSet>(plan.nwrite) || !count_fits<VkDescriptorBufferInfo>(plan.nbuf) ||
        !count_fits<VkDescriptorImageInfo>(plan.nimg) || !count_fits<VkBufferView>(plan.nview) ||
        !count_fits<uint64_t>(plan.nfp)) {
        plan.ok = false;
        return plan;
    }
    return plan;
}

// Flat pointer-bump staging buffer: stack storage for the common case, lazy reusable TLS vector on overflow.
// The constructor leaves inline_buf_ uninitialized to avoid redundant per-draw stack zeroing.
template <typename T, size_t kInlineCap>
struct InlineCursorBuf {
    static_assert(std::is_trivially_copyable_v<T> && std::is_trivially_destructible_v<T>);

    T inline_buf_[kInlineCap];
    T* base_;
    T* cur_;
    T* end_;

    InlineCursorBuf() noexcept : base_(nullptr), cur_(nullptr), end_(nullptr) {}

    template <typename ScratchFn>
    [[gnu::always_inline]] inline bool prepare(size_t max_count, ScratchFn&& get_vec) noexcept {
        if (!count_fits<T>(max_count)) return false;
        if (max_count <= kInlineCap) {
            base_ = inline_buf_;
            cur_ = inline_buf_;
            end_ = inline_buf_ + max_count;
            return true;
        }
        return prepare_slow(max_count, get_vec());
    }

    [[gnu::noinline]] bool prepare_slow(size_t max_count, std::vector<T>& overflow_vec) noexcept {
        if (!count_fits<T>(max_count) || max_count > overflow_vec.max_size()) return false;
        if (overflow_vec.size() < max_count) {
            overflow_vec.resize(max_count);
        }
        base_ = overflow_vec.data();
        cur_ = base_;
        end_ = base_ + max_count;
        return true;
    }

    [[gnu::always_inline]] inline void push(const T& v) noexcept { *cur_++ = v; }

    [[gnu::always_inline]] inline size_t size() const noexcept { return static_cast<size_t>(cur_ - base_); }
    [[gnu::always_inline]] inline size_t capacity() const noexcept { return static_cast<size_t>(end_ - base_); }
    [[gnu::always_inline]] inline bool empty() const noexcept { return cur_ == base_; }
    [[gnu::always_inline]] inline const T* data() const noexcept { return base_; }
    [[gnu::always_inline]] inline T* data() noexcept { return base_; }

    [[gnu::always_inline]] inline void commit(std::vector<T>& dst) const { dst.assign(base_, cur_); }
};

template <typename UboEntryT, typename DepthSampleT, typename TextureT>
struct Scratch {
    std::vector<VkWriteDescriptorSet> writes;
    std::vector<VkDescriptorBufferInfo> bufs;
    std::vector<VkDescriptorImageInfo> imgs;
    std::vector<VkBufferView> views;
    std::vector<UboEntryT> ubo_entries;
    std::vector<DepthSampleT> depth_samples;
    std::vector<uint64_t> fp;
    std::vector<const TextureT*> sampled;
    std::vector<uint32_t> table;
};

struct EmptyStage {};

template <typename UboEntryT, typename DepthSampleT, typename TextureT>
struct Stage {
    using ScratchType = Scratch<UboEntryT, DepthSampleT, TextureT>;

    InlineCursorBuf<VkWriteDescriptorSet, kInlineWrites> writes;
    InlineCursorBuf<VkDescriptorBufferInfo, kInlineBufs> bufs;
    InlineCursorBuf<VkDescriptorImageInfo, kInlineImgs> imgs;
    InlineCursorBuf<VkBufferView, kInlineViews> views;
    InlineCursorBuf<UboEntryT, kInlineUbos> ubo_entries;
    InlineCursorBuf<DepthSampleT, kInlineDepths> depth_samples;
    InlineCursorBuf<uint64_t, kInlineFp> fp;
    InlineCursorBuf<const TextureT*, kInlineSampled> sampled;
    InlineCursorBuf<uint32_t, kInlineTable> table;

    VkDescriptorBufferInfo* out_bufs_base = nullptr;
    VkDescriptorImageInfo* out_imgs_base = nullptr;
    VkBufferView* out_views_base = nullptr;

    template <typename WriterT, typename ScratchFn>
    inline bool prepare(const DescBuildPlan& plan, WriterT& out, bool fp_on, bool reserve_writes,
                        ScratchFn&& get_scratch) {
        if (!plan.ok) return false;
        if (!count_fits<UboEntryT>(plan.nubo) || !count_fits<DepthSampleT>(plan.ndepth) ||
            !count_fits<const TextureT*>(plan.nsampled)) {
            return false;
        }
        if (reserve_writes && plan.nwrite > out.writes.capacity()) {
            out.writes.reserve(plan.nwrite);
        }
        out_bufs_base = out.bufs.data();
        out_imgs_base = out.imgs.data();
        out_views_base = out.views.data();
        if (!writes.prepare(plan.nwrite, [&]() -> auto& { return get_scratch().writes; }) ||
            !bufs.prepare(plan.nbuf, [&]() -> auto& { return get_scratch().bufs; }) ||
            !imgs.prepare(plan.nimg, [&]() -> auto& { return get_scratch().imgs; }) ||
            !views.prepare(plan.nview, [&]() -> auto& { return get_scratch().views; }) ||
            !ubo_entries.prepare(plan.nubo, [&]() -> auto& { return get_scratch().ubo_entries; }) ||
            !depth_samples.prepare(plan.ndepth, [&]() -> auto& { return get_scratch().depth_samples; }) ||
            !fp.prepare(fp_on ? plan.nfp : 0, [&]() -> auto& { return get_scratch().fp; }) ||
            !sampled.prepare(plan.nsampled, [&]() -> auto& { return get_scratch().sampled; })) {
            return false;
        }
        return true;
    }

    template <typename WriterT>
    inline void commit(WriterT& out, std::vector<uint64_t>* fp_out, std::vector<const TextureT*>& sampled_out) const {
        writes.commit(out.writes);
        bufs.commit(out.bufs);
        imgs.commit(out.imgs);
        views.commit(out.views);
        depth_samples.commit(out.depth_samples);
        ubo_entries.commit(out.ubo_entries);
        if (fp_out) fp.commit(*fp_out);
        sampled.commit(sampled_out);
    }

    // (an array pointer's index from its base, for mismatch messages: SIZE_MAX for null)
    template <typename T>
    static size_t index_in(const T* ptr, const T* base) noexcept {
        if (!ptr) return std::numeric_limits<size_t>::max();
        return static_cast<size_t>(reinterpret_cast<uintptr_t>(ptr) - reinterpret_cast<uintptr_t>(base)) / sizeof(T);
    }

    template <typename WriterT>
    inline bool verify_parity(const WriterT& legacy, const std::vector<uint64_t>* legacy_fp,
                              const std::vector<const TextureT*>& legacy_sampled, char* msg_buf,
                              size_t msg_cap) const noexcept {
        auto fail_msg = [&](const char* fmt, size_t idx, size_t a, size_t b) {
            if (msg_buf && msg_cap) std::snprintf(msg_buf, msg_cap, fmt, idx, a, b);
            return false;
        };
        // (a staged write's array pointer is the Mode-1 one, stage.out_*_base + index: the base must be the writer's
        // vector that commit fills in place, and the index the legacy write's)
        if (out_bufs_base != legacy.bufs.data() || out_imgs_base != legacy.imgs.data() ||
            out_views_base != legacy.views.data())
            return fail_msg("staged base differs from the writer's arrays (bufs %zu, imgs %zu, views %zu)",
                            out_bufs_base != legacy.bufs.data(), out_imgs_base != legacy.imgs.data(),
                            out_views_base != legacy.views.data());
        if (writes.size() != legacy.writes.size())
            return fail_msg("writes size mismatch at %zu: fast=%zu legacy=%zu", 0, writes.size(), legacy.writes.size());
        for (size_t i = 0; i < writes.size(); i++) {
            const VkWriteDescriptorSet& a = writes.data()[i];
            const VkWriteDescriptorSet& b = legacy.writes[i];
            if (a.sType != b.sType || a.pNext != b.pNext || a.dstSet != b.dstSet || a.dstBinding != b.dstBinding ||
                a.dstArrayElement != b.dstArrayElement || a.descriptorCount != b.descriptorCount ||
                a.descriptorType != b.descriptorType) {
                return fail_msg("write[%zu] mismatch (type=%zu vs %zu)", i, static_cast<size_t>(a.descriptorType),
                                static_cast<size_t>(b.descriptorType));
            }
            if (a.pBufferInfo != b.pBufferInfo)
                return fail_msg("write[%zu] buffer info at %zu vs %zu", i, index_in(a.pBufferInfo, out_bufs_base),
                                index_in(b.pBufferInfo, legacy.bufs.data()));
            if (a.pImageInfo != b.pImageInfo)
                return fail_msg("write[%zu] image info at %zu vs %zu", i, index_in(a.pImageInfo, out_imgs_base),
                                index_in(b.pImageInfo, legacy.imgs.data()));
            if (a.pTexelBufferView != b.pTexelBufferView)
                return fail_msg("write[%zu] texel view at %zu vs %zu", i, index_in(a.pTexelBufferView, out_views_base),
                                index_in(b.pTexelBufferView, legacy.views.data()));
        }
        if (bufs.size() != legacy.bufs.size())
            return fail_msg("bufs size mismatch at %zu: fast=%zu legacy=%zu", 0, bufs.size(), legacy.bufs.size());
        for (size_t i = 0; i < bufs.size(); i++) {
            const VkDescriptorBufferInfo& a = bufs.data()[i];
            const VkDescriptorBufferInfo& b = legacy.bufs[i];
            if (a.buffer != b.buffer || a.offset != b.offset || a.range != b.range) {
                return fail_msg("buf[%zu] mismatch (offset=%zu vs %zu)", i, static_cast<size_t>(a.offset),
                                static_cast<size_t>(b.offset));
            }
        }
        if (imgs.size() != legacy.imgs.size())
            return fail_msg("imgs size mismatch at %zu: fast=%zu legacy=%zu", 0, imgs.size(), legacy.imgs.size());
        for (size_t i = 0; i < imgs.size(); i++) {
            const VkDescriptorImageInfo& a = imgs.data()[i];
            const VkDescriptorImageInfo& b = legacy.imgs[i];
            if (a.sampler != b.sampler || a.imageView != b.imageView || a.imageLayout != b.imageLayout) {
                return fail_msg("img[%zu] mismatch (layout=%u vs %u)", i, static_cast<size_t>(a.imageLayout),
                                static_cast<size_t>(b.imageLayout));
            }
        }
        if (views.size() != legacy.views.size())
            return fail_msg("views size mismatch at %zu: fast=%zu legacy=%zu", 0, views.size(), legacy.views.size());
        for (size_t i = 0; i < views.size(); i++) {
            if (views.data()[i] != legacy.views[i]) {
                return fail_msg("view[%zu] mismatch (%zu vs %zu)", i, 0, 0);
            }
        }
        if (depth_samples.size() != legacy.depth_samples.size())
            return fail_msg("depth_samples size mismatch at %zu: fast=%zu legacy=%zu", 0, depth_samples.size(),
                            legacy.depth_samples.size());
        for (size_t i = 0; i < depth_samples.size(); i++) {
            const DepthSampleT& a = depth_samples.data()[i];
            const DepthSampleT& b = legacy.depth_samples[i];
            if (a.tex != b.tex || a.img_index != b.img_index) {
                return fail_msg("depth_sample[%zu] mismatch (idx=%zu vs %zu)", i, a.img_index, b.img_index);
            }
        }
        if (ubo_entries.size() != legacy.ubo_entries.size())
            return fail_msg("ubo_entries size mismatch at %zu: fast=%zu legacy=%zu", 0, ubo_entries.size(),
                            legacy.ubo_entries.size());
        for (size_t i = 0; i < ubo_entries.size(); i++) {
            const UboEntryT& a = ubo_entries.data()[i];
            const UboEntryT& b = legacy.ubo_entries[i];
            if (a.write_idx != b.write_idx || a.buf_idx != b.buf_idx || a.nvn_stage != b.nvn_stage ||
                a.slot != b.slot || a.st_index != b.st_index || a.addr != b.addr || a.size != b.size ||
                a.ub_gen != b.ub_gen || a.bind_stamp != b.bind_stamp || a.cap_view != b.cap_view ||
                a.cached.buffer != b.cached.buffer || a.cached.offset != b.cached.offset ||
                a.cached.range != b.cached.range) {
                return fail_msg("ubo_entry[%zu] mismatch (write=%zu vs %zu)", i, a.write_idx, b.write_idx);
            }
        }
        if (legacy_fp) {
            if (fp.size() != legacy_fp->size())
                return fail_msg("fp size mismatch at %zu: fast=%zu legacy=%zu", 0, fp.size(), legacy_fp->size());
            for (size_t i = 0; i < fp.size(); i++) {
                if (fp.data()[i] != (*legacy_fp)[i]) {
                    return fail_msg("fp[%zu] mismatch (%zu vs %zu)", i, 0, 0);
                }
            }
        }
        if (sampled.size() != legacy_sampled.size())
            return fail_msg("sampled size mismatch at %zu: fast=%zu legacy=%zu", 0, sampled.size(),
                            legacy_sampled.size());
        for (size_t i = 0; i < sampled.size(); i++) {
            if (sampled.data()[i] != legacy_sampled[i]) {
                return fail_msg("sampled[%zu] mismatch (%zu vs %zu)", i, 0, 0);
            }
        }
        return true;
    }
};

} // namespace mkwvk::desc_writer_inline
