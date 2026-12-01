// (longshot) Fast-path helpers for gpu/vk/vk_memory.cpp mirror syncs and dirty-page walks (RX_VK_MEMSYNC_FAST).
//
// Plain C++ with no Vulkan headers or locks so tests/test_vk_memsync_fast.py compiles and checks it standalone.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace mkwvk::memsync_fast {

inline constexpr uint64_t kPageShift = 12;
inline constexpr uint64_t kRegionShift = 9;
inline constexpr uint64_t kRegionPages = uint64_t{1} << kRegionShift;   // 512 pages = 2 MB
inline constexpr uint64_t kSubShift = 6;
inline constexpr uint64_t kSubPages = uint64_t{1} << kSubShift;         // 64 pages = 256 KB
inline constexpr uint64_t kSubsPerRegion = kRegionPages / kSubPages;    // 8 sub-regions per 2 MB region
inline constexpr uint64_t kSubMask = kSubsPerRegion - 1;

/// Acquire-load of a generation slot updated concurrently across replay/recording threads.
inline uint64_t load_gen_acq(const uint64_t& slot) {
    return std::atomic_ref<uint64_t>(const_cast<uint64_t&>(slot)).load(std::memory_order_acquire);
}

/// Monotonic release-max update of a generation slot; skips any store when the slot is already >= g.
inline void bump_gen_rel(uint64_t& slot, uint64_t g) {
    std::atomic_ref<uint64_t> ref(slot);
    uint64_t cur = ref.load(std::memory_order_relaxed);
    while (cur < g && !ref.compare_exchange_weak(cur, g, std::memory_order_release, std::memory_order_relaxed)) {}
}
inline void bump_gen_rel(std::atomic<uint64_t>& ref, uint64_t g) {
    uint64_t cur = ref.load(std::memory_order_relaxed);
    while (cur < g && !ref.compare_exchange_weak(cur, g, std::memory_order_release, std::memory_order_relaxed)) {}
}

/// One 64-byte cache line holding the max write generation for each of the 8 x 256 KB sub-regions in a 2 MB region.
struct alignas(64) SubRegionBlock {
    uint64_t gen[kSubsPerRegion]{};
};
static_assert(sizeof(SubRegionBlock) == 64);

/// Hierarchical 64-page (256 KB) max-generation summary matching the coarse 2 MB region_gen vector.
/// Allocated lazily on first active use so static RX_VK_MEMSYNC_FAST=0 pays zero memory or stamp overhead.
/// Stamps executed while disabled (e.g. during a HOS_AB mode-0 phase) raise `untracked_gen` so
/// `usable(synced_gen)` safely disables sub-region skipping until `synced_gen >= untracked_gen`.
struct SubRegionTable {
    std::vector<SubRegionBlock> blocks;
    std::atomic<bool> ready{false};
    std::atomic<uint64_t> untracked_gen{0};

    explicit SubRegionTable(size_t num_regions = 0)
        : blocks(num_regions), ready(num_regions > 0) {}

    void ensure(size_t num_regions) {
        if (ready.load(std::memory_order_acquire)) return;
        blocks.resize(num_regions);
        ready.store(true, std::memory_order_release);
    }

    void resize(size_t num_regions) {
        blocks.resize(num_regions);
        ready.store(num_regions > 0, std::memory_order_release);
    }

    size_t size() const { return ready.load(std::memory_order_acquire) ? blocks.size() : 0; }

    void note_untracked(uint64_t g) { bump_gen_rel(untracked_gen, g); }

    bool usable(uint64_t synced_gen) const {
        return ready.load(std::memory_order_acquire) &&
               synced_gen >= untracked_gen.load(std::memory_order_acquire);
    }

    void bump_page(uint64_t page, uint64_t g) {
        if (!ready.load(std::memory_order_acquire)) return;
        const uint64_t r = page >> kRegionShift;
        if (r >= blocks.size()) return;
        bump_gen_rel(blocks[r].gen[(page >> kSubShift) & kSubMask], g);
    }

    void bump_region(uint64_t region, uint64_t g) {
        if (!ready.load(std::memory_order_acquire)) return;
        if (region >= blocks.size()) return;
        SubRegionBlock& b = blocks[region];
        for (uint64_t s = 0; s < kSubsPerRegion; ++s) bump_gen_rel(b.gen[s], g);
    }

    uint64_t load(uint64_t region, uint64_t sub) const {
        return load_gen_acq(blocks[region].gen[sub]);
    }

    bool clean(uint64_t region, uint64_t sub, uint64_t synced_gen) const {
        return load(region, sub) <= synced_gen;
    }

    static constexpr uint64_t region_end_page(uint64_t page, uint64_t end_page) {
        return std::min(end_page, ((page >> kRegionShift) + 1) << kRegionShift);
    }

    static constexpr uint64_t sub_end_page(uint64_t page, uint64_t end_page) {
        return std::min(end_page, ((page >> kSubShift) + 1) << kSubShift);
    }
};

/// Single-entry cache for cap_bufs.find(e.gen) within one mirror_sync/cap_pages_over pass (where cap_bufs is immutable).
/// Caches negative hits (retired captures) too so repeated stale entries skip tree lookups.
template <class ValueT>
struct GenBufCache {
    uint64_t gen = 0;
    ValueT* ptr = nullptr;

    void reset() {
        gen = 0;
        ptr = nullptr;
    }

    template <class MapT>
    ValueT* find(uint64_t g, MapT& map) {
        if (!g) return nullptr;
        if (g == gen) return ptr;
        auto it = map.find(g);
        gen = g;
        ptr = (it != map.end()) ? &it->second : nullptr;
        return ptr;
    }
};

/// Coalesces contiguous buffer copy regions without integer overflow.
template <class CopyT>
inline void append_copy(std::vector<CopyT>& runs, const CopyT& next) {
    if (!runs.empty()) {
        CopyT& last = runs.back();
        if (last.size && next.size && last.size <= UINT64_MAX - last.srcOffset &&
            last.size <= UINT64_MAX - last.dstOffset && next.size <= UINT64_MAX - last.size &&
            next.size <= UINT64_MAX - next.srcOffset && next.size <= UINT64_MAX - next.dstOffset &&
            last.srcOffset + last.size == next.srcOffset && last.dstOffset + last.size == next.dstOffset) {
            last.size += next.size;
            return;
        }
    }
    runs.push_back(next);
}

/// Reusable flat associative container mapping capture BufferT -> coalesced CopyT runs.
/// Maintains entries sorted by std::less<BufferT> for 1:1 parity with std::map iteration order,
/// caches the last-used slot for O(1) consecutive-page hits, and retains inner vector capacities across clear().
template <class BufferT, class CopyT>
struct SmallCapRuns {
    struct Entry {
        BufferT buf{};
        uint64_t tag = 0;   // optional cached VkDeviceAddress for msync_pass_add
        std::vector<CopyT> copies;
    };

    std::vector<Entry> entries;
    size_t count = 0;
    size_t last_idx = SIZE_MAX;

    void clear() {
        for (size_t i = 0; i < count; ++i) {
            entries[i].copies.clear();
            entries[i].tag = 0;
        }
        count = 0;
        last_idx = SIZE_MAX;
    }

    Entry& get_or_add_entry(BufferT buf) {
        if (last_idx < count && entries[last_idx].buf == buf) {
            return entries[last_idx];
        }
        const std::less<BufferT> less_fn{};
        size_t lo = 0, hi = count;
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            if (less_fn(entries[mid].buf, buf)) lo = mid + 1;
            else hi = mid;
        }
        if (lo < count && entries[lo].buf == buf) {
            last_idx = lo;
            return entries[lo];
        }
        if (count == entries.size()) {
            entries.emplace_back();
        }
        if (lo < count) {
            // Move the pre-allocated idle slot from `count` down to `lo` so inner vector capacity is preserved.
            Entry recycled = std::move(entries[count]);
            for (size_t i = count; i > lo; --i) entries[i] = std::move(entries[i - 1]);
            entries[lo] = std::move(recycled);
        }
        entries[lo].buf = buf;
        entries[lo].tag = 0;
        entries[lo].copies.clear();
        ++count;
        last_idx = lo;
        return entries[lo];
    }

    std::vector<CopyT>& get_or_add(BufferT buf) {
        return get_or_add_entry(buf).copies;
    }

    bool empty() const { return count == 0; }
    size_t size() const { return count; }
    const Entry* begin() const { return entries.data(); }
    const Entry* end() const { return entries.data() + count; }
    Entry* begin() { return entries.data(); }
    Entry* end() { return entries.data() + count; }
};

/// Walks [start_page, end_page) invoking `on_dirty(page, pg)` for every page whose generation > `synced_gen`.
/// When `use_subregions` is true, checks 64-page sub-regions and hoists chunk/region_full pointers per 2 MB region.
/// `on_dirty` must return true to continue or false to stop early.
template <class ChunkVecT, class Fn>
inline void walk_dirty_pages(uint64_t start_page, uint64_t end_page, uint64_t synced_gen,
                             const std::vector<uint64_t>& region_gen, const std::vector<uint64_t>& region_full,
                             const SubRegionTable& subregions, const ChunkVecT& gen_chunks, uint64_t chunk_pages,
                             bool use_subregions, Fn&& on_dirty) {
    const uint64_t max_pages = (uint64_t)region_gen.size() * kRegionPages;
    end_page = std::min(end_page, max_pages);
    if (start_page >= end_page) return;
    const uint64_t chunk_mask = chunk_pages - 1;
    const bool sub_active = use_subregions && subregions.size() >= region_gen.size();
    for (uint64_t page = start_page; page < end_page;) {
        const uint64_t r = page >> kRegionShift;
        const uint64_t r_end = SubRegionTable::region_end_page(page, end_page);
        if (load_gen_acq(region_gen[r]) <= synced_gen) {
            page = r_end;
            continue;
        }
        const uint64_t rfull = load_gen_acq(region_full[r]);
        const uint64_t chunk_idx = page / chunk_pages;
        const uint64_t* chunk = (chunk_idx < gen_chunks.size()) ? gen_chunks[chunk_idx].get() : nullptr;
        if (!sub_active) {
            for (; page < r_end; ++page) {
                const uint64_t cg = chunk ? load_gen_acq(chunk[page & chunk_mask]) : uint64_t{0};
                const uint64_t pg = cg > rfull ? cg : rfull;
                if (pg > synced_gen && !on_dirty(page, pg)) return;
            }
            continue;
        }
        if (!chunk && rfull <= synced_gen) {
            page = r_end;
            continue;
        }
        while (page < r_end) {
            const uint64_t sub = (page >> kSubShift) & kSubMask;
            const uint64_t s_end = SubRegionTable::sub_end_page(page, r_end);
            if (subregions.clean(r, sub, synced_gen)) {
                page = s_end;
                continue;
            }
            if (!chunk) {
                for (; page < s_end; ++page)
                    if (!on_dirty(page, rfull)) return;
                continue;
            }
            for (; page < s_end; ++page) {
                const uint64_t cg = load_gen_acq(chunk[page & chunk_mask]);
                const uint64_t pg = cg > rfull ? cg : rfull;
                if (pg > synced_gen && !on_dirty(page, pg)) return;
            }
        }
    }
}

} // namespace mkwvk::memsync_fast
