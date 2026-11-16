// Authored game-free model for what vk_memory.cpp's admission (memory_admit) leaves in the page table and the import table
// (tests/test_admission_coverage.py). Imports are recorded ranges (no payload, no Vulkan, no game), as in
// tests/segmented_domains_test.cpp; the page table is the list of guest_pages_set's writes. The cap and the chunk are this
// fixture's variables. Checked: no byte the page table reached before an operation's admission is unreachable after it (design
// 5.5: page-table reach keeps memory live; the fixture's handoff completes within the operation); the page table points every page
// at the live import over it; a view across a segment's cut is never one memory; and a background import is never published over
// bytes a memory retired in the same handoff epoch holds, nor across a domain. The bodies between the markers are cut out of the
// source under test.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "gpu/vk/import_reach.h"
#include "gpu/vk/span_segments.h"

namespace mkwvk {
static unsigned checks;
static void check(bool ok, const char* what) {
    ++checks;
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); std::exit(1); }
}
using VmaAllocation = void*;
constexpr uint64_t GiB = 1ull << 30, MiB = 1ull << 20, base = 0x1000000000ull;
static uint64_t chunk_bytes = 16 * MiB;
struct { VkDevice device{}; bool external_memory_host = true; } dev;
struct Host {
    uint8_t* (*gpu_ptr)(uint64_t, uint64_t*);
    uint64_t (*gpu_guest)(uint64_t);
};
static uint8_t* gpu_ptr(uint64_t, uint64_t*) { return nullptr; }
static uint64_t gpu_guest(uint64_t gpu) { return gpu; }
static Host host_value{gpu_ptr, gpu_guest}, *host = &host_value;
static std::vector<std::string> logged_lines;
static void logf(const char* f, ...) {
    char line[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(line, sizeof line, f, ap);
    va_end(ap);
    logged_lines.push_back(line);
}
static int64_t import_now_ms() { return 1000; }
static bool env_on(const char*) { return false; }
/* INTERFACE */

/* TYPES */

// ---- the GPU model and the recorded imports ----
struct Allocation { uint64_t lo, hi; bool live; uint64_t reached; VkDeviceMemory memory; };
static std::vector<Allocation> allocations;
static uint64_t epoch = 1;             // (the fixture's own handoff epochs)
static unsigned violations, imports, oversize;
static uint64_t next_handle = 1, align = 16384, max_import_size = UINT64_MAX;
static bool import_pool(uint64_t lo, uint64_t hi, Pool& p) {
    if (hi - lo > max_import_size) {   // (the driver refuses an import over its cap; counted: the code under test asked for one)
        ++oversize;
        return false;
    }
    for (const Allocation& a : allocations)
        if (a.live && a.reached == epoch && a.lo < hi && lo < a.hi) ++violations;
    p.lo = lo, p.hi = hi;
    p.memory = reinterpret_cast<VkDeviceMemory>(next_handle);
    p.buffer = reinterpret_cast<VkBuffer>(next_handle);
    p.address = next_handle << 44;
    allocations.push_back({lo, hi, true, 0, p.memory});
    ++next_handle, ++imports;
    return true;
}
template<class T> static void destroy_import(T& p) {
    for (Allocation& a : allocations)
        if (a.live && a.memory == p.memory) a.live = false;
    p.buffer = VK_NULL_HANDLE, p.memory = VK_NULL_HANDLE;
}
struct TableRun { uint64_t lo, hi, address; };
static std::vector<TableRun> table;   // (every guest_pages_set, in order: the page table's writes)
static void guest_pages_set(uint64_t lo, uint64_t hi, uint64_t address) { table.push_back({lo, hi, address}); }
static void shadow_free(Pool&) {}
static uint64_t import_chunk() { return chunk_bytes; }
static uint64_t import_span() { return 0; }
static void prefetch_chunks(uint64_t, uint64_t, uint64_t) {}

static std::vector<GuestPool> guest_pools;
static std::map<uint64_t, Pool> imported;
static std::deque<std::map<uint64_t, Pool>::node_type> retired_pools, evicted_pools;
static std::deque<DeadImport> dead_imports;
static Pool* last_pool;
static Pool* pool_cache[4096];
static std::atomic<uint64_t> pools_gen{1};
static std::atomic<bool> par_active{false};
static std::mutex pools_mu, bg_mu;
static std::condition_variable bg_cv, bg_done_cv;
static std::map<uint64_t, uint64_t> bg_inflight;
static std::vector<std::pair<uint64_t, Pool>> bg_ready;
static int64_t st_bg_waits, st_prefetch_sent, st_prefetch_used, st_prefetch_dropped;
static std::vector<Pool*> mirror_wanted;
static std::vector<Pool*> sparse_wanted;   // (main's #250: pools a binding found a sparse block with no memory in)
static int trims_waiting;   // (vk_memory.cpp's: retired imports whose mirror each of several new pools still wants: trims_settle)
static uint64_t mem_rec_value = 7, mirror_epoch = 10;
static int failures;
static thread_local bool import_cooling;
static thread_local VkResult import_result = VK_SUCCESS;
static Pool* pool_lookup(uint64_t, uint64_t);
static void retire_pool(std::map<uint64_t, Pool>::iterator);

/* ACTUAL */
/* SETTLE */

static void reset(bool isolation, uint64_t cap) {
    imported.clear(), retired_pools.clear(), evicted_pools.clear(), dead_imports.clear(), bg_ready.clear();
    allocations.clear(), table.clear(), logged_lines.clear();
    epoch = 1, violations = imports = oversize = 0, max_import_size = cap, chunk_bytes = 16 * MiB, align = 16384;
    st_prefetch_dropped = 0;
    last_pool = nullptr;
    std::fill(std::begin(pool_cache), std::end(pool_cache), nullptr);
    guest_pools = {{base, base + 256 * GiB}};
    live_reach = {};
    alias_isolation = isolation;
    par_active = false;
    alias_epoch = 1, alias_dirty = false, admitting = false;
    admit_debt.clear(), admit_ranges.clear();
    admit_st = {};
    seg_domains.clear();
    st_seg_straddles = 0;
    mirror_wanted.clear(), trims_waiting = 0;
}
static void record_work() {   // (an operation recorded: every live import is reachable through the page table in this epoch)
    for (Allocation& a : allocations)
        for (const auto& [lo, p] : imported)
            if (a.live && a.memory == p.memory) a.reached = epoch;
}
struct Want { uint64_t lo, n; int cls; bool written; };   // (cls: DemandClass order)
static unsigned handoffs;
static void handoff() {   // (the replay's handoff: the fixture's GPU completes everything, as recording_wait does)
    ++handoffs, ++epoch;
    memory_admit_after_handoff();
}
// One operation of the replay: its buffers admitted, a handoff when asked, each bound as the binding paths bind it, its work recorded
static bool op(std::initializer_list<Want> wants, bool bind = true) {
    std::vector<BufferDemand> d;
    for (const Want& w : wants) d.push_back({w.lo, w.n, (DemandClass)w.cls, w.written});
    if (memory_admit(d.data(), d.size()) == Admit::Handoff) handoff();
    bool all = true;
    if (bind)
        for (const Want& w : wants) all &= pool_of(w.lo, w.n) != nullptr;
    record_work();
    return all;
}
// A give-back of an idle import (imports_give_back), modelled by the real retire_pool: its page-table entries 0, and kept, with
// alias_ref, until its work is done
static void give_back(uint64_t lo) {
    const auto it = imported.find(lo);
    check(it != imported.end(), "fixture: no import to give back there");
    retire_pool(it);
}
// A background import made (bg_main's import_pool), waiting in bg_ready for bg_drain: the fixture's import model, made in the
// background thread before anything reached it (no violation counted at the import: what counts is where it is published)
static void background(uint64_t lo, uint64_t hi) {
    Pool p;
    p.lo = lo, p.hi = hi;
    p.memory = reinterpret_cast<VkDeviceMemory>(next_handle);
    p.buffer = reinterpret_cast<VkBuffer>(next_handle);
    p.address = next_handle << 44;
    p.prefetched = true;
    allocations.push_back({lo, hi, true, 0, p.memory});
    ++next_handle;
    bg_ready.push_back({lo, std::move(p)});
}
// A live import's VRAM mirror made (mirror_on: a discrete GPU, or RX_VK_MIRROR=1), holding what the GPU wrote there and nowhere else
static void mirrored(uint64_t lo) {
    Pool& p = imported.at(lo);
    p.mstate = Pool::MIRROR_ON, p.mirror = reinterpret_cast<VkBuffer>(next_handle++);
}
// mirror_make's inheritance, as the source has it (the driver checks these very tests are in mirror_make): a new pool's mirror is
// made, and what the GPU wrote into each retired pool's mirror over it, still pending, is copied in; that retired pool's wait ends
// there unless it is trimmed (then each of its parts takes its own, and trims_settle ends the wait)
static std::vector<std::pair<uint64_t, uint64_t>> inherited;   // (the retired pool's lo, the new pool's lo)
static void mirror_made(Pool& p) {
    p.mstate = Pool::MIRROR_ON, p.mirror = reinterpret_cast<VkBuffer>(next_handle++);
    for (auto& nh : retired_pools) {
        Pool& r = nh.mapped();
        if (!r.inherit_pending || r.mstate != Pool::MIRROR_ON || !r.mirror || r.hi <= p.lo || r.lo >= p.hi) continue;
        inherited.push_back({r.lo, p.lo});
        if (!r.trimmed) r.inherit_pending = false;
    }
}
static bool inherits(uint64_t from, uint64_t to) {
    return std::find(inherited.begin(), inherited.end(), std::pair<uint64_t, uint64_t>{from, to}) != inherited.end();
}
static Pool* retired_at(uint64_t lo) {
    for (auto& nh : retired_pools)
        if (nh.mapped().lo == lo) return &nh.mapped();
    return nullptr;
}
static bool wanted(const Pool& p) {
    return p.mstate == Pool::MIRROR_WANTED && std::find(mirror_wanted.begin(), mirror_wanted.end(), &p) != mirror_wanted.end();
}

// The page table as its writes left it, in order: the runs that point somewhere now
static std::vector<TableRun> table_now() {
    std::vector<TableRun> now;
    for (const TableRun& t : table) {
        std::vector<TableRun> next;
        for (const TableRun& r : now) {   // (what the write leaves of each run)
            if (r.hi <= t.lo || t.hi <= r.lo) { next.push_back(r); continue; }
            if (r.lo < t.lo) next.push_back({r.lo, t.lo, r.address});
            if (t.hi < r.hi) next.push_back({t.hi, r.hi, r.address + (t.hi - r.lo)});
        }
        if (t.address) next.push_back(t);
        now = std::move(next);
    }
    std::sort(now.begin(), now.end(), [](const TableRun& a, const TableRun& b) { return a.lo < b.lo; });
    return now;
}
// The bytes of [lo, hi) the page table points somewhere
static uint64_t mapped(const std::vector<TableRun>& now, uint64_t lo, uint64_t hi) {
    uint64_t n = 0;
    for (const TableRun& t : now) n += t.lo < hi && lo < t.hi ? std::min(hi, t.hi) - std::max(lo, t.lo) : 0;
    return n;
}
// Every byte the page table reached before is reached after (design 5.5: no byte reachable before an admission is left without memory)
static bool still_reached(const std::vector<TableRun>& before) {
    const std::vector<TableRun> now = table_now();
    bool ok = true;
    for (const TableRun& r : before)
        if (mapped(now, r.lo, r.hi) != r.hi - r.lo) {
            std::fprintf(stderr, "reached before, now not (all of it): %#llx..%#llx\n", (unsigned long long)r.lo, (unsigned long long)r.hi);
            ok = false;
        }
    return ok;
}
// The live imports disjoint, and the page table exactly them: every run inside one live import at its address, every live import's
// pages all pointing at it
static bool table_is_live() {
    uint64_t prev_hi = 0;
    for (const auto& [lo, p] : imported) {
        if (p.lo < prev_hi) return false;
        prev_hi = p.hi;
    }
    const std::vector<TableRun> now = table_now();
    for (const TableRun& t : now) {
        auto it = imported.upper_bound(t.lo);
        if (it == imported.begin()) return false;
        --it;
        if (!(it->second.lo <= t.lo && t.hi <= it->second.hi && t.address == it->second.address + (t.lo - it->second.lo))) return false;
    }
    for (const auto& [lo, p] : imported)
        if (mapped(now, p.lo, p.hi) != p.hi - p.lo) return false;
    return true;
}
// A live import across one of a domain's cuts (one memory where a view is never one), or across a domain's edge
static bool crosses_cut() {
    for (const auto& [lo, p] : imported)
        for (const SegDomain& d : seg_domains) {
            if ((p.lo < d.lo && d.lo < p.hi) || (p.lo < d.hi && d.hi < p.hi)) return true;
            for (uint64_t c : d.cuts)
                if (p.lo < c && c < p.hi) return true;
        }
    return false;
}
// A live import over bytes a memory retired, evicted or queued dead in the current handoff epoch holds (alias_ref): two memories
// over the same bytes within one epoch, the stale read alias isolation exists to prevent
static bool epoch_overlap() {
    for (const auto& [lo, p] : imported) {
        for (const auto* queue : {&retired_pools, &evicted_pools})
            for (const auto& nh : *queue) {
                const Pool& r = nh.mapped();
                if (r.alias_ref == alias_epoch && r.memory != p.memory && r.lo < p.hi && p.lo < r.hi) return true;
            }
        for (const DeadImport& d : dead_imports)
            if (d.alias_ref == alias_epoch && d.lo < p.hi && p.lo < d.hi) return true;
    }
    return false;
}

static void run(const char* only) {
    const auto want = [only](const char* name) { return !only || !std::strcmp(only, name); };
    constexpr uint64_t cap = 41747087360ull;   // (MoltenVK 1.4.2, M4 Max: min(maxMemoryAllocationSize, maxBufferSize))
    const uint64_t L = base + GiB;             // (a domain's start, with guest memory below it)
    if (want("merge-table")) {   // Two live imports X, Y of 768 MiB side by side; one operation binds 4 MiB across their seam, at the
        reset(true, cap);        // real cap: the page table reaches X's and Y's bytes after
        handoffs = 0;
        op({{base, 768 * MiB, 3, false}});
        op({{base + 768 * MiB, 768 * MiB, 3, false}});
        const std::vector<TableRun> before = table_now();
        check(mapped(before, base, base + 1536 * MiB) == 1536 * MiB && imported.size() == 2, "fixture: X and Y imported and mapped");
        check(op({{base + 766 * MiB, 4 * MiB, 3, false}}), "the view across the seam is not bound");
        check(handoffs == 1 && violations == 0 && oversize == 0, "the seam's import was made over reached memory, or not handed off once");
        check(still_reached(before), "a byte the page table reached before the admission is unreachable after it (merge past 1 GiB)");
        check(table_is_live(), "the page table is not the live imports");
    }
    if (want("cohort-table")) {   // The same with a 1 GiB cap: the union passes it, so the operation's own import is a cohort (the imports
        reset(true, GiB);         // it needs, none here) and X, Y are retired; their bytes outside it are imported again with it
        handoffs = 0;
        op({{base, 768 * MiB, 3, false}});
        op({{base + 768 * MiB, 768 * MiB, 3, false}});
        const std::vector<TableRun> before = table_now();
        check(op({{base + 766 * MiB, 4 * MiB, 3, false}}), "the view across the seam is not bound");
        check(handoffs == 1 && violations == 0 && oversize == 0, "the cohort was imported over reached memory, over the cap, or not handed off once");
        check(still_reached(before), "a byte the page table reached before the admission is unreachable after it (cohort)");
        check(table_is_live(), "the page table is not the live imports");
        check(pool_of(base, 4096) != nullptr && pool_of(base + 1536 * MiB - 4096, 4096) != nullptr, "X's or Y's bytes do not bind after the cohort");
        check(handoffs == 1, "binding X's or Y's bytes after the cohort needed another handoff");
    }
    if (want("merge-mirror")) {   // (review N1) The same seam at the real cap: no import the admission makes is larger than mirror_make
        reset(true, cap);         // mirrors (MIRROR_MAX: past it a pool's mirror is refused, and on a discrete GPU every binding in it
        handoffs = 0;             // reads host memory): X's and Y's bytes stay mapped as a cohort and the leftovers of X and Y
        op({{base, 768 * MiB, 3, false}});
        op({{base + 768 * MiB, 768 * MiB, 3, false}});
        const std::vector<TableRun> before = table_now();
        check(op({{base + 766 * MiB, 4 * MiB, 3, false}}), "the view across the seam is not bound");
        uint64_t largest = 0;
        for (const auto& [lo, p] : imported) largest = std::max(largest, p.hi - p.lo);
        check(largest <= MIRROR_MAX, "an admission merged imports past 1 GiB, a pool mirror_make refuses a mirror");
        check(handoffs == 1 && violations == 0 && oversize == 0 && still_reached(before) && table_is_live(),
              "the seam's imports were made over reached memory, not handed off once, or left a byte unmapped");
    }
    if (want("segment-table")) {   // A domain [L, L+208M) at a 100 MiB cap: cuts at L+8M and L+108M. Its first two segments are given
        reset(true, 100 * MiB);    // back, a binding imports the chunk [L, L+16M) across the first cut, and an operation binds in the
        handoffs = 0;              // second segment only: the segment retires that chunk, and its bytes in the first segment stay reached
        op({{L, 208 * MiB, 3, false}}, false);
        check(seg_domains.size() == 1 && seg_domains[0].cuts == std::vector<uint64_t>({L + 8 * MiB, L + 108 * MiB}), "fixture: the domain's cuts");
        give_back(L), give_back(L + 8 * MiB);
        handoff();
        check(pool_of(L + 4 * MiB, 4096) != nullptr && imported.count(L) && imported.at(L).hi == L + 16 * MiB, "fixture: the chunk across the cut");
        record_work();
        const std::vector<TableRun> before = table_now();
        check(op({{L + 50 * MiB, 4096, 3, false}}), "the view in the second segment is not bound");
        check(violations == 0 && oversize == 0, "a segment was imported over reached memory or over the cap");
        check(still_reached(before), "a byte the page table reached before the admission is unreachable after it (segment)");
        check(table_is_live() && !crosses_cut() && seg_invariants() == nullptr, "the page table is not the live imports, or one crosses a cut");
    }
    if (want("segment-rest")) {   // (review N2) A chunk X = [L+96M, L+112M) across the cut at L+108M (made by a binding once the
        reset(true, 100 * MiB);   // second and third segments were given back); an operation binds in the second segment, which
        handoffs = 0;             // retires X: X's 4 MiB in the third segment stay mapped as a leftover clipped at the cut, not as
        op({{L, 208 * MiB, 3, false}}, false);   // that whole 100 MiB segment no demand needs
        give_back(L + 8 * MiB), give_back(L + 108 * MiB);
        handoff();
        check(pool_of(L + 100 * MiB, 4096) != nullptr && imported.count(L + 96 * MiB) && imported.at(L + 96 * MiB).hi == L + 112 * MiB,
              "fixture: the chunk across the cut");
        record_work();
        const std::vector<TableRun> before = table_now();
        check(op({{L + 50 * MiB, 4096, 3, false}}), "the view in the second segment is not bound");
        check(mapped(table_now(), L + 112 * MiB, L + 208 * MiB) == 0,
              "a segment no demand needs was imported whole to keep a crossing import's bytes mapped");
        check(imported.count(L + 108 * MiB) && imported.at(L + 108 * MiB).hi == L + 112 * MiB,
              "the crossing import's bytes in the third segment are not one import clipped at the cut");
        check(violations == 0 && oversize == 0 && still_reached(before) && table_is_live() && !crosses_cut() && seg_invariants() == nullptr,
              "imported over reached memory, left a byte unmapped, or one import crosses a cut");
    }
    if (want("domain-edge")) {   // A live import X = [L-16M, L+16M) across a domain's lower edge holds a view R1 across that edge; the
        reset(true, 100 * MiB);  // same operation binds R2 in the domain's first segment. R1 is admitted with the domain, and binds
        handoffs = 0;
        op({{L, 192 * MiB, 3, false}}, false);
        check(seg_domains.size() == 1 && seg_domains[0].cuts == std::vector<uint64_t>({L + 92 * MiB}), "fixture: the domain's cut");
        give_back(L);
        handoff();
        check(pool_of(L - 4096, 8192) != nullptr && imported.count(L - 16 * MiB) && imported.at(L - 16 * MiB).hi == L + 16 * MiB,
              "fixture: the import across the domain's edge");
        record_work();
        const std::vector<TableRun> before = table_now();
        const int64_t guarded = admit_st.guarded;
        check(op({{L - 4096, 8192, 3, false}, {L + 50 * MiB, 4096, 3, false}}), "a view admitted with the operation was refused at its binding");
        check(admit_st.guarded == guarded && admit_debt.empty(), "the guard refused a binding the admission planned");
        check(violations == 0 && oversize == 0, "imported over reached memory or over the cap");
        check(still_reached(before), "a byte the page table reached before the admission is unreachable after it (domain edge)");
        check(table_is_live() && !crosses_cut() && seg_invariants() == nullptr, "the page table is not the live imports, or one crosses a cut");
    }
    if (want("covered-straddle")) {   // A live chunk X = [L, L+16M) across the cut at L+8M (made by a binding once the segments were
        reset(true, 100 * MiB);       // given back) holds a view R across that cut. Admitted, R is never one memory: either the cut
        handoffs = 0;                 // moved off it and it binds in one segment, or it straddles and is refused (its pieces bind)
        op({{L, 208 * MiB, 3, false}}, false);
        give_back(L), give_back(L + 8 * MiB);
        handoff();
        check(pool_of(L + 4 * MiB, 4096) != nullptr && imported.count(L) && imported.at(L).hi == L + 16 * MiB, "fixture: the chunk across the cut");
        record_work();
        const std::vector<TableRun> before = table_now();
        const uint64_t R = L + 8 * MiB - 4096;
        op({{R, 8192, 3, false}}, false);
        const int64_t straddles = st_seg_straddles;
        Pool* const p = pool_of(R, 8192);
        check(seg_straddles(R, R + 8192) ? p == nullptr && st_seg_straddles == straddles + 1 : p != nullptr,
              "a view across a segment's cut was bound as one memory (a live import across the cut)");
        check(violations == 0 && oversize == 0, "imported over reached memory or over the cap");
        check(still_reached(before), "a byte the page table reached before the admission is unreachable after it (straddle)");
        check(table_is_live() && !crosses_cut() && seg_invariants() == nullptr, "the page table is not the live imports, or one crosses a cut");
    }
    if (want("mirror-cohort")) {   // (review open item 1) Mirrors on: X has a VRAM mirror. The seam's cohort retires X; X's bytes go to
        reset(true, cap);          // two new imports, the cohort and X's leftover. Each takes its share of what the GPU wrote into X's
        handoffs = 0, inherited.clear();   // mirror, whichever's mirror is made first; X's mirror goes once both have their own
        op({{base, 768 * MiB, 3, false}});
        op({{base + 768 * MiB, 768 * MiB, 3, false}});
        mirrored(base);
        check(op({{base + 766 * MiB, 4 * MiB, 3, false}}), "the view across the seam is not bound");
        check(imported.count(base) && imported.at(base).hi == base + 752 * MiB && imported.count(base + 752 * MiB),
              "fixture: the cohort and X's leftover");
        Pool& cohort = imported.at(base + 752 * MiB);
        Pool& rest = imported.at(base);
        const bool rest_wanted = wanted(rest);
        mirror_made(cohort);   // (the cohort is the operation's: bound first)
        mirror_made(rest);
        check(inherits(base, cohort.lo) && inherits(base, rest.lo),
              "only the first successor inherited the retired import's GPU-only mirror data");
        check(rest_wanted, "the leftover of a mirrored import does not want a mirror of its own");
        trims_settle();
        const Pool* x = retired_at(base);
        check(x && !x->inherit_pending && !x->trimmed && trims_waiting == 0, "the retired import's mirror was not let go once each successor had its own");
    }
    if (want("mirror-segments")) {   // (review open item 1) Mirrors on: a chunk X across the cut at L+108M has a mirror; the operation
        reset(true, 100 * MiB);      // needs both segments X crosses, and each takes its share of X's mirror
        handoffs = 0, inherited.clear();
        op({{L, 208 * MiB, 3, false}}, false);
        give_back(L + 8 * MiB), give_back(L + 108 * MiB);
        handoff();
        check(pool_of(L + 100 * MiB, 4096) != nullptr && imported.count(L + 96 * MiB), "fixture: the chunk across the cut");
        mirrored(L + 96 * MiB);
        record_work();
        check(op({{L + 50 * MiB, 4096, 3, false}, {L + 150 * MiB, 4096, 3, false}}), "the views in both segments are not bound");
        check(imported.count(L + 8 * MiB) && imported.count(L + 108 * MiB), "fixture: both segments imported");
        mirror_made(imported.at(L + 8 * MiB));
        mirror_made(imported.at(L + 108 * MiB));
        check(inherits(L + 96 * MiB, L + 8 * MiB) && inherits(L + 96 * MiB, L + 108 * MiB),
              "only the first segment over a retired import inherited its GPU-only mirror data");
        trims_settle();
        const Pool* x = retired_at(L + 96 * MiB);
        check(x && !x->inherit_pending && !x->trimmed && trims_waiting == 0, "the retired import's mirror was not let go once each segment had its own");
    }
    if (want("mirror-off")) {   // Mirrors off (Apple Silicon's default): the same cohort marks nothing and wants no mirror
        reset(true, cap);
        op({{base, 768 * MiB, 3, false}});
        op({{base + 768 * MiB, 768 * MiB, 3, false}});
        check(op({{base + 766 * MiB, 4 * MiB, 3, false}}), "the view across the seam is not bound");
        bool marked = false;
        for (auto& nh : retired_pools) marked |= nh.mapped().trimmed || nh.mapped().inherit_pending;
        check(!marked && trims_waiting == 0 && mirror_wanted.empty(), "with mirrors off an admission marked a retired import or wanted a mirror");
    }
    if (want("bg-epoch")) {   // An idle import is given back after work reached it (alias_ref: this epoch); a background import of the
        reset(true, cap);     // same bytes waits; the next admission's bg_drain must not publish it in this epoch
        handoffs = 0;
        op({{base, 4096, 3, false}});
        give_back(base);
        check(!retired_pools.empty() && retired_pools.back().mapped().alias_ref == alias_epoch, "fixture: the given-back import's epoch");
        background(base, base + 16 * MiB);
        op({{base + GiB, 4096, 3, false}});
        check(!epoch_overlap(), "a background import was published over bytes a memory retired in this epoch holds");
        check(table_is_live() && st_prefetch_dropped == 1, "the background import was not dropped, or the page table is not the live imports");
    }
    if (want("bg-domain")) {   // A background chunk across a domain's cut, after its segments were given back (another epoch): not
        reset(true, 100 * MiB);   // published (a domain's bytes are its segments')
        handoffs = 0;
        op({{L, 208 * MiB, 3, false}}, false);
        give_back(L), give_back(L + 8 * MiB);
        handoff();
        background(L, L + 16 * MiB);
        op({{base, 4096, 3, false}});
        check(!crosses_cut(), "a background import was published across a domain's cut");
        check(table_is_live() && st_prefetch_dropped == 1, "the background import was not dropped, or the page table is not the live imports");
    }
    if (want("bg-elsewhere")) {   // Off alias isolation (Windows, Linux) a background import over no live import is published as before
        reset(false, cap);
        background(base, base + 16 * MiB);
        check(pool_of(base + 32 * MiB, 4096) != nullptr, "a binding off alias isolation did not import");
        check(imported.count(base) && imported.at(base).hi == base + 16 * MiB && st_prefetch_dropped == 0 && admit_st.ops == 0,
              "off alias isolation the background import was not published as before");
        check(table_is_live(), "the page table is not the live imports");
    }
    std::printf("PASS %s: %u admission-coverage checks\n", only ? only : "all", checks);
}
} // namespace mkwvk
int main(int argc, char** argv) { mkwvk::run(argc > 1 ? argv[1] : nullptr); }
