"""RX_VK_MEMSYNC_FAST (gpu/vk/memsync_fast.h): hierarchical 64-page sub-region summary, GenBufCache, SmallCapRuns, and parity checks.

Compiles gpu/vk/memsync_fast.h standalone with stub Vulkan types, tests:
  - 64-page (256 KB) sub-region skipping vs full linear scan, region_full whole-region stamps,
    partial/unaligned pool bounds, 256 MB chunk boundaries, and monotonic bump_gen_rel;
  - SmallCapRuns sorted VkBuffer iteration parity vs std::map, contiguous copy coalescing,
    overflow guards, and capacity reuse across clear();
  - GenBufCache positive and negative caching;
  - 500 randomized mirror_sync rounds comparing fast path 1:1 against legacy std::map + coarse scan;
  - MUST_FAIL broken variants proving regressions in sub-region updates, alignment, sorting, and coalescing fail;
  - Static source wiring in gpu/vk/memsync_fast.h, gpu/vk/switches.def, gpu/vk/vk_memory.cpp, and tests/test_hos_ab.py.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from compiler_command import compiler_command, parse_compiler  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]

MUST_FAIL = (
    "skip_subregion_bump_in_stamp_page",
    "skip_subregion_bump_in_region_full",
    "broken_subregion_end_alignment",
    "broken_usable_ignores_untracked_gen",
    "broken_small_cap_unsorted",
    "broken_coalesce_ignore_src_gap",
)

TEST_CPP = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <unordered_map>
#include <utility>
#include <vector>

#include "memsync_fast.h"

using namespace mkwvk::memsync_fast;

struct VkBufferCopy {
    uint64_t srcOffset = 0;
    uint64_t dstOffset = 0;
    uint64_t size = 0;
};
using VkBuffer = uintptr_t;

struct FakeCapBuf {
    VkBuffer buffer = 0;
    uint64_t last_use = 0;
};
struct FakeCapEntry {
    uint64_t gen = 0;
    uint32_t slot = 0;
};

static int failures = 0;
#define CHECK(cond, msg)                                                                        \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::fprintf(stderr, "FAIL:%d: %s (%s)\n", __LINE__, #cond, (msg));                 \
            failures++;                                                                         \
            return;                                                                             \
        }                                                                                       \
    } while (0)

struct FakeMem {
    static constexpr uint64_t kChunkPages = 4096;   // smaller chunk size in unit test to cross chunk boundaries easily
    uint64_t num_regions = 0;
    int mode = 1;
    bool ab_possible = false;
    uint64_t gen_now = 1;
    std::vector<uint64_t> region_gen;
    std::vector<uint64_t> region_full;
    SubRegionTable subregion_gen;
    std::vector<std::unique_ptr<uint64_t[]>> gen_chunks;
    std::vector<FakeCapEntry> cap_entries;
    std::map<uint64_t, FakeCapBuf> cap_bufs;
    std::unordered_map<uint64_t, uint64_t> prot_pages;

    explicit FakeMem(uint64_t regions, int initial_mode = 1, bool ab = false)
        : num_regions(regions),
          mode(initial_mode),
          ab_possible(ab),
          region_gen(regions, 0),
          region_full(regions, 0),
          gen_chunks((regions * kRegionPages + kChunkPages - 1) / kChunkPages),
          cap_entries(regions * kRegionPages) {
        if (initial_mode != 0) subregion_gen.ensure(regions);
    }

    void set_mode(int new_mode) {
        if (new_mode != 0) {
            subregion_gen.ensure(num_regions);
            if (mode == 0) subregion_gen.note_untracked(gen_now);
        }
        mode = new_mode;
    }

    uint64_t page_gen(uint64_t p) const {
        const auto& c = gen_chunks[p / kChunkPages];
        return std::max(c ? load_gen_acq(c[p % kChunkPages]) : uint64_t{0}, load_gen_acq(region_full[p / kRegionPages]));
    }

    void stamp_page(uint64_t p, uint64_t g) {
        if (p >= num_regions * kRegionPages) return;
        gen_now = std::max(gen_now, g);
        auto& c = gen_chunks[p / kChunkPages];
        if (!c) {
            c.reset(new uint64_t[kChunkPages]);
            std::fill(c.get(), c.get() + kChunkPages, uint64_t{0});
        }
        std::atomic_ref<uint64_t>(c[p % kChunkPages]).store(g, std::memory_order_release);
        if (mode != 0) {
            subregion_gen.ensure(num_regions);
            subregion_gen.bump_page(p, g);
        } else if (ab_possible) {
            subregion_gen.note_untracked(g);
        }
        bump_gen_rel(region_gen[p / kRegionPages], g);
    }

    void stamp_range(uint64_t p0, uint64_t p1, uint64_t g) {
        gen_now = std::max(gen_now, g);
        for (uint64_t p = p0; p <= p1;) {
            if (p % kRegionPages == 0 && p + kRegionPages - 1 <= p1) {
                const uint64_t r = p / kRegionPages;
                bump_gen_rel(region_full[r], g);
                if (mode != 0) {
                    subregion_gen.ensure(num_regions);
                    subregion_gen.bump_region(r, g);
                } else if (ab_possible) {
                    subregion_gen.note_untracked(g);
                }
                bump_gen_rel(region_gen[r], g);
                p += kRegionPages;
                continue;
            }
            stamp_page(p++, g);
        }
    }
};

static bool copies_eq(const std::vector<VkBufferCopy>& a, const std::vector<VkBufferCopy>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].srcOffset != b[i].srcOffset || a[i].dstOffset != b[i].dstOffset || a[i].size != b[i].size)
            return false;
    }
    return true;
}

static void test_subregion_skip_and_edges() {
    FakeMem mem(16);   // 16 * 512 = 8192 pages, crosses 2 chunks of 4096 pages
    mem.stamp_page(512 + 3 * kSubPages + 17, 10);

    CHECK(mem.subregion_gen.clean(1, 0, 9), "subregion 0 should be clean");
    CHECK(mem.subregion_gen.clean(1, 2, 9), "subregion 2 should be clean");
    CHECK(!mem.subregion_gen.clean(1, 3, 9), "subregion 3 should be dirty");
    CHECK(mem.subregion_gen.clean(1, 3, 10), "subregion 3 clean at gen 10");
    CHECK(mem.subregion_gen.clean(1, 7, 9), "subregion 7 should be clean");

    // Monotonicity: stamping older gen must not lower subregion_gen
    mem.subregion_gen.bump_page(512 + 3 * kSubPages + 17, 5);
    CHECK(mem.subregion_gen.load(1, 3) == 10, "bump_gen_rel must remain monotonic");

    // Partial/unaligned range spanning chunk boundary (page 4090..4110) and region_full in region 9 (4608..5119)
    mem.stamp_page(4095, 11);
    mem.stamp_page(4096, 12);
    mem.stamp_range(9 * kRegionPages, 10 * kRegionPages - 1, 15);   // whole region 9 with null or active chunk

    std::vector<std::pair<uint64_t, uint64_t>> fast_dirty, ref_dirty;
    walk_dirty_pages(500, 5200, 9, mem.region_gen, mem.region_full, mem.subregion_gen, mem.gen_chunks, FakeMem::kChunkPages, true,
                     [&](uint64_t p, uint64_t pg) {
                         fast_dirty.push_back({p, pg});
                         return true;
                     });
    walk_dirty_pages(500, 5200, 9, mem.region_gen, mem.region_full, mem.subregion_gen, mem.gen_chunks, FakeMem::kChunkPages, false,
                     [&](uint64_t p, uint64_t pg) {
                         ref_dirty.push_back({p, pg});
                         return true;
                     });
    CHECK(fast_dirty == ref_dirty, "hierarchical walk must match linear walk across chunk and region_full boundaries");
    CHECK(fast_dirty.size() == 3 + kRegionPages, "expected 3 individual pages + 512 region_full pages");

    // Early stop test
    uint64_t count = 0;
    walk_dirty_pages(0, 8192, 9, mem.region_gen, mem.region_full, mem.subregion_gen, mem.gen_chunks, FakeMem::kChunkPages, true,
                     [&](uint64_t, uint64_t) {
                         ++count;
                         return count < 2;
                     });
    CHECK(count == 2, "walk_dirty_pages must stop immediately when callback returns false");
}

static void test_small_cap_runs_and_coalescing() {
    SmallCapRuns<VkBuffer, VkBufferCopy> fast;
    std::map<VkBuffer, std::vector<VkBufferCopy>> ref;

    const VkBuffer b1 = 0x3000, b2 = 0x1000, b3 = 0x2000;
    const std::vector<std::pair<VkBuffer, VkBufferCopy>> ops = {
        {b1, {0, 4096, 4096}},
        {b1, {4096, 8192, 4096}},     // contiguous -> merges to {0, 4096, 8192}
        {b2, {8192, 0, 4096}},        // earlier buffer handle -> sorts before b1
        {b1, {16384, 12288, 4096}},   // src gap -> must NOT merge
        {b3, {0, 16384, 4096}},       // middle buffer handle -> inserts between b2 and b1
        {b3, {4096, 20480, 4096}},    // contiguous -> merges
        {b2, {12288, 8192, 4096}},    // dst gap -> must NOT merge
    };
    for (const auto& [buf, c] : ops) {
        append_copy(fast.get_or_add(buf), c);
        append_copy(ref[buf], c);
    }
    CHECK(fast.size() == ref.size(), "SmallCapRuns buffer count mismatch");
    size_t idx = 0;
    for (const auto& [buf, rs] : ref) {
        const auto& e = fast.entries[idx++];
        CHECK(e.buf == buf, "SmallCapRuns must iterate in sorted VkBuffer order matching std::map");
        CHECK(copies_eq(e.copies, rs), "SmallCapRuns coalesced copies mismatch");
    }

    // Reuse after clear() with fewer buffers and reverse insertion order
    const auto cap_before = fast.entries[0].copies.capacity();
    fast.clear();
    ref.clear();
    append_copy(fast.get_or_add(b1), {100, 200, 64});
    append_copy(ref[b1], {100, 200, 64});
    CHECK(fast.size() == 1 && fast.entries[0].buf == b1 && copies_eq(fast.entries[0].copies, ref[b1]), "reuse after clear");
    CHECK(fast.entries[0].copies.capacity() >= cap_before, "vector capacity should be preserved across clear()");

    // Overflow guard check
    std::vector<VkBufferCopy> ov;
    append_copy(ov, {UINT64_MAX - 8, 0, 8});
    append_copy(ov, {0, 8, 8});
    CHECK(ov.size() == 2, "overflow-adjacent regions must not wrap or merge");
}

static void test_gen_buf_cache() {
    std::map<uint64_t, FakeCapBuf> bufs;
    bufs[10] = {0xAA, 0};
    bufs[20] = {0xBB, 0};

    GenBufCache<FakeCapBuf> cache;
    CHECK(cache.find(0, bufs) == nullptr, "gen 0 must return nullptr");
    auto* p1 = cache.find(10, bufs);
    CHECK(p1 && p1->buffer == 0xAA, "find(10)");
    auto* p2 = cache.find(10, bufs);
    CHECK(p2 == p1, "cache hit on gen 10");
    CHECK(cache.find(99, bufs) == nullptr, "retired gen 99 miss");
    CHECK(cache.find(99, bufs) == nullptr, "retired gen 99 negative cache hit");
    auto* p3 = cache.find(20, bufs);
    CHECK(p3 && p3->buffer == 0xBB, "find(20)");
    cache.reset();
    CHECK(cache.gen == 0 && cache.ptr == nullptr, "reset clears state");
}

static void test_randomized_mirror_sync_parity() {
    std::mt19937_64 rng(0x8c57113ull);
    FakeMem mem(16);
    uint64_t gen = 1;
    std::vector<VkBuffer> bufs = {0x11000, 0x22000, 0x33000, 0x44000};
    SmallCapRuns<VkBuffer, VkBufferCopy> fast_cap;
    std::vector<VkBufferCopy> fast_runs;

    for (int round = 0; round < 500; ++round) {
        // Stamp scattered pages, small runs, or full 2 MB regions
        const int ops = 1 + (int)(rng() % 12);
        for (int k = 0; k < ops; ++k) {
            ++gen;
            const uint64_t p0 = rng() % (mem.num_regions * kRegionPages);
            const uint64_t len = (rng() % 20 == 0) ? (kRegionPages + (rng() % kRegionPages)) : (1 + (rng() % 24));
            const uint64_t p1 = std::min(mem.num_regions * kRegionPages - 1, p0 + len - 1);
            mem.stamp_range(p0, p1, gen);
            if (rng() % 3 != 0) {
                const VkBuffer buf = bufs[rng() % bufs.size()];
                mem.cap_bufs[gen] = {buf, 0};
                uint32_t slot = 0;
                for (uint64_t p = p0; p <= p1; ++p) mem.cap_entries[p] = {gen, slot++};
                if (mem.cap_bufs.size() > 6) mem.cap_bufs.erase(mem.cap_bufs.begin());
            }
            if (rng() % 10 == 0) mem.prot_pages[p0] = gen;
        }

        const uint64_t lo = (rng() % (mem.num_regions * kRegionPages - 64)) << kPageShift;
        const uint64_t span_pages = 1 + (rng() % 2200);
        const uint64_t hi = std::min(mem.num_regions * kRegionPages << kPageShift, lo + (span_pages << kPageShift) + (rng() & 4095));
        const uint64_t synced_gen = (gen > 10 && rng() % 5 != 0) ? (gen - (rng() % 10)) : 0;
        const uint64_t start_page = lo >> kPageShift;
        const uint64_t end_page = (hi + 4095) >> kPageShift;

        // Fast path
        fast_cap.clear();
        fast_runs.clear();
        GenBufCache<FakeCapBuf> cache;
        std::vector<std::pair<uint64_t, uint64_t>> fast_dirty;
        uint64_t run_lo = 0, run_hi = 0;
        walk_dirty_pages(start_page, end_page, synced_gen, mem.region_gen, mem.region_full, mem.subregion_gen,
                         mem.gen_chunks, FakeMem::kChunkPages, true, [&](uint64_t page, uint64_t pg) {
                             fast_dirty.push_back({page, pg});
                             auto pit = mem.prot_pages.find(page);
                             if (pit != mem.prot_pages.end() && pit->second >= synced_gen) return true;
                             const FakeCapEntry e = mem.cap_entries[page];
                             FakeCapBuf* cb = (e.gen && e.gen == pg) ? cache.find(e.gen, mem.cap_bufs) : nullptr;
                             if (cb) {
                                 const uint64_t ga = std::max(page << kPageShift, lo);
                                 const uint64_t gb = std::min((page + 1) << kPageShift, hi);
                                 append_copy(fast_cap.get_or_add(cb->buffer),
                                             {(uint64_t)e.slot * 4096 + (ga - (page << kPageShift)), ga - lo, gb - ga});
                                 return true;
                             }
                             const uint64_t a = std::max(page << kPageShift, lo) - lo;
                             const uint64_t b = std::min((page + 1) << kPageShift, hi) - lo;
                             if (run_hi == a && run_hi) run_hi = b;
                             else {
                                 if (run_hi) fast_runs.push_back({run_lo, run_lo, run_hi - run_lo});
                                 run_lo = a, run_hi = b;
                             }
                             return true;
                         });
        if (run_hi) fast_runs.push_back({run_lo, run_lo, run_hi - run_lo});

        // Legacy reference path
        std::vector<std::pair<uint64_t, uint64_t>> ref_dirty;
        std::map<VkBuffer, std::vector<VkBufferCopy>> ref_cap;
        std::vector<VkBufferCopy> ref_runs;
        uint64_t r_lo = 0, r_hi = 0;
        for (uint64_t page = start_page; page < end_page;) {
            if (mem.region_gen[page / kRegionPages] <= synced_gen) {
                page = std::min(end_page, (page / kRegionPages + 1) * kRegionPages);
                continue;
            }
            const uint64_t pg = mem.page_gen(page);
            if (pg > synced_gen) {
                ref_dirty.push_back({page, pg});
                auto pit = mem.prot_pages.find(page);
                if (pit != mem.prot_pages.end() && pit->second >= synced_gen) {
                    page++;
                    continue;
                }
                bool from_cap = false;
                const FakeCapEntry e = mem.cap_entries[page];
                if (e.gen && e.gen == pg) {
                    auto b = mem.cap_bufs.find(e.gen);
                    if (b != mem.cap_bufs.end()) {
                        const uint64_t ga = std::max(page << kPageShift, lo);
                        const uint64_t gb = std::min((page + 1) << kPageShift, hi);
                        append_copy(ref_cap[b->second.buffer],
                                    {(uint64_t)e.slot * 4096 + (ga - (page << kPageShift)), ga - lo, gb - ga});
                        from_cap = true;
                    }
                }
                if (!from_cap) {
                    const uint64_t a = std::max(page << kPageShift, lo) - lo;
                    const uint64_t b = std::min((page + 1) << kPageShift, hi) - lo;
                    if (r_hi == a && r_hi) r_hi = b;
                    else {
                        if (r_hi) ref_runs.push_back({r_lo, r_lo, r_hi - r_lo});
                        r_lo = a, r_hi = b;
                    }
                }
            }
            page++;
        }
        if (r_hi) ref_runs.push_back({r_lo, r_lo, r_hi - r_lo});

        CHECK(fast_dirty == ref_dirty, "dirty pages mismatch in randomized parity round");
        CHECK(copies_eq(fast_runs, ref_runs), "live runs mismatch in randomized parity round");
        CHECK(fast_cap.size() == ref_cap.size(), "cap_runs size mismatch in randomized parity round");
        size_t idx = 0;
        for (const auto& [buf, rs] : ref_cap) {
            const auto& e = fast_cap.entries[idx++];
            CHECK(e.buf == buf && copies_eq(e.copies, rs), "cap_runs buffer/copies mismatch in randomized parity round");
        }
    }
}

static void test_static_mode_zero_no_alloc_or_writes() {
    FakeMem mem(16, /*initial_mode=*/0, /*ab=*/false);
    CHECK(mem.subregion_gen.blocks.empty() && mem.subregion_gen.blocks.capacity() == 0,
          "static mode 0 must not allocate SubRegionTable");
    CHECK(!mem.subregion_gen.ready.load(std::memory_order_acquire), "static mode 0 table must remain unready");

    mem.stamp_page(512 + 3 * kSubPages + 5, 10);
    mem.stamp_range(4 * kRegionPages, 5 * kRegionPages - 1, 11);

    CHECK(mem.subregion_gen.blocks.empty() && mem.subregion_gen.blocks.capacity() == 0,
          "stamping in static mode 0 must not allocate SubRegionTable");
    CHECK(mem.subregion_gen.untracked_gen.load(std::memory_order_acquire) == 0,
          "stamping in static mode 0 without HOS_AB must not write untracked_gen");
    CHECK(!mem.subregion_gen.usable(0) && !mem.subregion_gen.usable(11),
          "unallocated SubRegionTable must never report usable");

    std::vector<std::pair<uint64_t, uint64_t>> walk_dirty, ref_dirty;
    walk_dirty_pages(0, 16 * kRegionPages, 0, mem.region_gen, mem.region_full, mem.subregion_gen, mem.gen_chunks,
                     FakeMem::kChunkPages, mem.subregion_gen.usable(0),
                     [&](uint64_t p, uint64_t pg) {
                         walk_dirty.push_back({p, pg});
                         return true;
                     });
    for (uint64_t p = 0; p < 16 * kRegionPages; ++p) {
        const uint64_t pg = mem.page_gen(p);
        if (pg > 0) ref_dirty.push_back({p, pg});
    }
    CHECK(walk_dirty == ref_dirty && walk_dirty.size() == 1 + kRegionPages,
          "walk_dirty_pages on unallocated SubRegionTable must still match reference scan");
}

static void test_hos_ab_flip_parity() {
    std::mt19937_64 rng(0x51a7ab01ull);
    FakeMem mem(16, /*initial_mode=*/0, /*ab=*/true);
    CHECK(mem.subregion_gen.blocks.capacity() == 0, "HOS_AB starting at mode 0 must not allocate until flip to 1");

    // Stamp during initial mode-0 phase before ever activating mode 1.
    mem.stamp_page(1024 + 2 * kSubPages + 3, 2);
    mem.stamp_range(6 * kRegionPages, 7 * kRegionPages - 1, 3);
    CHECK(mem.subregion_gen.blocks.capacity() == 0, "mode-0 stamps before first 0->1 flip must not allocate");
    CHECK(mem.subregion_gen.untracked_gen.load(std::memory_order_acquire) == 3, "mode-0 stamps under HOS_AB must raise untracked_gen");

    // Flip 0 -> 1: stale synced_gen (< 3) must NOT use subregions; after syncing to gen_now, subregions become usable.
    mem.set_mode(1);
    CHECK(mem.subregion_gen.size() == 16, "0->1 flip must lazily allocate SubRegionTable");
    CHECK(!mem.subregion_gen.usable(0), "synced_gen=0 must fall back after mode-0 stamps");
    CHECK(!mem.subregion_gen.usable(2), "synced_gen=2 must fall back after gen-3 mode-0 stamp");
    CHECK(mem.subregion_gen.usable(3), "synced_gen=3 >= untracked_gen=3 may use subregions");

    std::vector<uint64_t> pool_synced = {0, 0, 0, 0};
    uint64_t gen = 3;
    for (int round = 0; round < 300; ++round) {
        if (round % 7 == 0) mem.set_mode(mem.mode == 0 ? 1 : 0);

        const int ops = 1 + (int)(rng() % 8);
        for (int k = 0; k < ops; ++k) {
            ++gen;
            const uint64_t p0 = rng() % (mem.num_regions * kRegionPages);
            const uint64_t len = (rng() % 12 == 0) ? (kRegionPages + (rng() % kRegionPages)) : (1 + (rng() % 16));
            const uint64_t p1 = std::min(mem.num_regions * kRegionPages - 1, p0 + len - 1);
            mem.stamp_range(p0, p1, gen);
        }

        const size_t pidx = (size_t)(rng() % pool_synced.size());
        const uint64_t synced = pool_synced[pidx];
        const uint64_t start_page = rng() % (mem.num_regions * kRegionPages - 64);
        const uint64_t end_page = std::min(mem.num_regions * kRegionPages, start_page + 1 + (rng() % 2500));

        std::vector<std::pair<uint64_t, uint64_t>> fast_dirty, ref_dirty;
        if (mem.mode != 0) {
            walk_dirty_pages(start_page, end_page, synced, mem.region_gen, mem.region_full, mem.subregion_gen,
                             mem.gen_chunks, FakeMem::kChunkPages, mem.subregion_gen.usable(synced),
                             [&](uint64_t p, uint64_t pg) {
                                 fast_dirty.push_back({p, pg});
                                 return true;
                             });
        } else {
            walk_dirty_pages(start_page, end_page, synced, mem.region_gen, mem.region_full, mem.subregion_gen,
                             mem.gen_chunks, FakeMem::kChunkPages, false,
                             [&](uint64_t p, uint64_t pg) {
                                 fast_dirty.push_back({p, pg});
                                 return true;
                             });
        }
        for (uint64_t p = start_page; p < end_page; ++p) {
            const uint64_t pg = mem.page_gen(p);
            if (pg > synced) ref_dirty.push_back({p, pg});
        }
        CHECK(fast_dirty == ref_dirty, "dirty pages mismatch across HOS_AB 0<->1 flips");

        // Simulate memory_end_submission advancing synced_gen for most pools, leaving pool 0 stale longer.
        if (pidx != 0 || (round % 23 == 0)) pool_synced[pidx] = gen;
    }

    mem.set_mode(1);
    ++gen;
    mem.stamp_page(4096 + 5 * kSubPages + 9, gen);
    pool_synced[1] = gen - 1;
    CHECK(mem.subregion_gen.usable(pool_synced[1]),
          "pool synced after 0->1 transition must re-enable subregion skipping");
}

int main() {
    test_subregion_skip_and_edges();
    test_small_cap_runs_and_coalescing();
    test_gen_buf_cache();
    test_randomized_mirror_sync_parity();
    test_static_mode_zero_no_alloc_or_writes();
    test_hos_ab_flip_parity();
    if (failures) return 1;
    std::printf("PASS: memsync_fast C++ parity & boundary checks passed\n");
    return 0;
}
"""


def fail(what):
    raise SystemExit("FAIL: " + what)


def check_source_wiring():
    hdr = ROOT / "gpu/vk/memsync_fast.h"
    if not hdr.is_file():
        fail("gpu/vk/memsync_fast.h is missing")
    htext = hdr.read_text(encoding="utf-8")
    for sym in ("SubRegionTable", "GenBufCache", "SmallCapRuns", "walk_dirty_pages", "append_copy"):
        if sym not in htext:
            fail(f"gpu/vk/memsync_fast.h missing {sym}")

    defs = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    if "SW(RX_VK_MEMSYNC_FAST," not in defs:
        fail("gpu/vk/switches.def missing RX_VK_MEMSYNC_FAST")

    mem = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    for needle in (
        '#include "memsync_fast.h"',
        'host->ab_value("RX_VK_MEMSYNC_FAST"',
        "host && host->ab_value",
        "memsync_fast::SubRegionTable subregion_gen;",
        "ensure_subregion_table()",
        "subregion_gen.usable(",
        "subregion_gen.note_untracked(",
        "subregion_gen.bump_page(",
        "subregion_gen.bump_region(",
        "RX_VK_MEMSYNC_FAST=check",
        "100000",
    ):
        if needle not in mem:
            fail(f"gpu/vk/vk_memory.cpp missing expected wiring: {needle!r}")
    if "subregion_gen(kPages" in mem:
        fail("gpu/vk/vk_memory.cpp must allocate subregion_gen lazily, not at static init")

    ab_test = (ROOT / "tests/test_hos_ab.py").read_text(encoding="utf-8")
    if '"RX_VK_MEMSYNC_FAST": "gpu/vk/vk_memory.cpp"' not in ab_test:
        fail("tests/test_hos_ab.py WIRED missing RX_VK_MEMSYNC_FAST")


def apply_broken_variant(hdr_text, variant):
    if variant == "skip_subregion_bump_in_stamp_page":
        old = "bump_gen_rel(blocks[r].gen[(page >> kSubShift) & kSubMask], g);"
        assert hdr_text.count(old) == 1
        return hdr_text.replace(old, "(void)g;")
    if variant == "skip_subregion_bump_in_region_full":
        old = "for (uint64_t s = 0; s < kSubsPerRegion; ++s) bump_gen_rel(b.gen[s], g);"
        assert hdr_text.count(old) == 1
        return hdr_text.replace(old, "(void)b; (void)g;")
    if variant == "broken_subregion_end_alignment":
        old = "return std::min(end_page, ((page >> kSubShift) + 1) << kSubShift);"
        assert hdr_text.count(old) == 1
        return hdr_text.replace(old, "return std::min(end_page, ((page >> kSubShift) + 2) << kSubShift);")
    if variant == "broken_usable_ignores_untracked_gen":
        old = "synced_gen >= untracked_gen.load(std::memory_order_acquire);"
        assert hdr_text.count(old) == 1
        return hdr_text.replace(old, "((void)synced_gen, true);")
    if variant == "broken_small_cap_unsorted":
        old = "if (less_fn(entries[mid].buf, buf)) lo = mid + 1;\n            else hi = mid;"
        assert hdr_text.count(old) == 1
        return hdr_text.replace(old, "(void)mid; (void)less_fn; lo = count; break;")
    if variant == "broken_coalesce_ignore_src_gap":
        old = "last.srcOffset + last.size == next.srcOffset && last.dstOffset + last.size == next.dstOffset"
        assert hdr_text.count(old) == 1
        return hdr_text.replace(old, "last.dstOffset + last.size == next.dstOffset")
    fail("unknown variant: " + variant)


def build_and_run(cxx_cmd, headers, tmp_dir, name, hdr_text):
    d = Path(tmp_dir) / name
    d.mkdir()
    (d / "memsync_fast.h").write_text(hdr_text, encoding="utf-8")
    cpp = d / "test.cpp"
    exe = d / ("test.exe" if sys.platform == "win32" else "test")
    cpp.write_text(TEST_CPP, encoding="utf-8")
    cmd = [*cxx_cmd, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(d)]
    if headers:
        cmd += ["-I", headers]
    cmd += [str(cpp), "-o", str(exe)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        fail(f"compile failed ({name}):\n{r.stdout}{r.stderr}")
    env = os.environ.copy()
    extra_paths = [str(Path(shutil.which(tok) or tok).resolve().parent) for tok in cxx_cmd if tok and not tok.startswith("-")]
    if extra_paths:
        env["PATH"] = os.pathsep.join(extra_paths) + os.pathsep + env.get("PATH", "")
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=120, env=env)


def resolve_cxx(explicit_cxx):
    if explicit_cxx:
        cmd = parse_compiler(explicit_cxx)
    else:
        cmd = compiler_command("CXX", "c++", "g++", "clang++")
        if (not cmd or not cmd[0]) and os.name == "nt":
            mingw = os.environ.get("LONGSHOT_MINGW", "").strip()
            if mingw and (Path(mingw) / "bin" / "clang++.exe").is_file():
                cmd = [str(Path(mingw) / "bin" / "clang++.exe")]
    if not cmd or not cmd[0] or not (os.path.isfile(cmd[0]) or shutil.which(cmd[0])):
        fail(f"no C++ compiler {explicit_cxx or os.environ.get('CXX') or 'c++/g++/clang++'!r} (set CXX or pass --cxx)")
    return cmd


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--cxx", default=None)
    p.add_argument("--headers", default=None)
    args = p.parse_args()

    cxx_cmd = resolve_cxx(args.cxx)

    check_source_wiring()
    hdr_text = (ROOT / "gpu/vk/memsync_fast.h").read_text(encoding="utf-8")

    with tempfile.TemporaryDirectory(prefix="memsync-fast-") as tmp:
        r = build_and_run(cxx_cmd, args.headers, tmp, "valid", hdr_text)
        if r.returncode or "PASS:" not in r.stdout:
            fail(f"valid test failed:\n{r.stdout}{r.stderr}")
        print(r.stdout.strip())

        for variant in MUST_FAIL:
            broken_hdr = apply_broken_variant(hdr_text, variant)
            rb = build_and_run(cxx_cmd, args.headers, tmp, variant, broken_hdr)
            if rb.returncode == 0:
                fail(f"broken variant {variant!r} unexpectedly passed!")
            print(f"broken variant {variant}: caught ({rb.stderr.strip().splitlines()[0]})")

    print("PASS: RX_VK_MEMSYNC_FAST source wiring, C++ parity tests, and broken-variant traps passed")


if __name__ == "__main__":
    main()
