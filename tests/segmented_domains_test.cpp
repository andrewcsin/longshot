// Authored game-free model for vk_memory.cpp's segmented domains (SegMem, tests/test_segmented_domains.py). Imports are recorded
// ranges (no payload, no Vulkan, no game), as in tests/alias_admission_test.cpp. The cap and the import alignment are this
// fixture's variables (max_import_size, align): the real 41,747,087,360-byte cap of MoltenVK 1.4.2 on an M4 Max, and small ones.
// Checked at every import: no live memory over the same bytes was reached by work in the current handoff epoch, and no import is
// larger than the device takes as one memory. The bodies between the markers are cut out of the source under test; the cuts are
// compared with span_segments::plan's own (tests/test_span_segments.py checks the planner against brute force).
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
#if HAVE_SEGMENTS
#include "gpu/vk/span_segments.h"
#endif

namespace mkwvk {
static unsigned checks;
static void check(bool ok, const char* what) {
    ++checks;
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); std::exit(1); }
}
using VmaAllocation = void*;
constexpr uint64_t GiB = 1ull << 30, MiB = 1ull << 20, base = 0x1000000000ull;
static uint64_t chunk_bytes = 16 * MiB;
struct { VkDevice device{}; bool external_memory_host = true; VkPhysicalDeviceVulkan12Features vk12{}; } dev;
// (the device address of a buffer the fixture made: its handle << 44, as import_pool below gives an import's; counted)
static unsigned bda_queries;
static VkDeviceAddress vkGetBufferDeviceAddress(VkDevice, const VkBufferDeviceAddressInfo* info) {
    ++bda_queries;
    return reinterpret_cast<uint64_t>(info->buffer) << 44;
}
struct Host {
    uint8_t* (*gpu_ptr)(uint64_t, uint64_t*);
    uint64_t (*gpu_guest)(uint64_t);
};
// (the host's map of a virtual pool's GPU addresses, 1 TB and up: one window [virtual_lo, virtual_lo + virtual_n) at guest
// virtual_guest when a case sets it, nothing otherwise; below 1 TB a GPU address is the guest address and is not asked)
static uint64_t virtual_lo, virtual_n, virtual_guest;
static uint8_t virtual_byte;
static uint8_t* gpu_ptr(uint64_t gpu, uint64_t* avail) {
    if (gpu < virtual_lo || gpu - virtual_lo >= virtual_n) return nullptr;
    *avail = virtual_n - (gpu - virtual_lo);
    return &virtual_byte;
}
static uint64_t gpu_guest(uint64_t gpu) {
    return gpu >= virtual_lo && gpu - virtual_lo < virtual_n ? virtual_guest + (gpu - virtual_lo) : gpu;
}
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
struct BufferRef {
    VkBuffer buffer = VK_NULL_HANDLE;
    uint64_t offset = 0, size = 0;
    VkDeviceAddress address = 0;
    explicit operator bool() const { return buffer != VK_NULL_HANDLE; }
};
struct ParLock { bool on = true; explicit ParLock(bool = true) {} };
#if HAVE_ADMISSION
/* INTERFACE */
#endif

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
static int trims_waiting;   // (vk_memory.cpp's mirrors_trim count, which the admission's excerpt declares and adds to)
static uint64_t mem_rec_value = 7, mirror_epoch = 10;
static int failures;
static thread_local bool import_cooling;
static thread_local VkResult import_result = VK_SUCCESS;
static Pool* pool_lookup(uint64_t, uint64_t);
static void retire_pool(std::map<uint64_t, Pool>::iterator);
static BufferRef gpu_buffer_bind(uint64_t gpu, uint64_t size, bool written);
#if !HAVE_ADMISSION
static bool alias_isolation;   // (the base has none: the fixture's model alone)
#endif

/* ACTUAL */

// (a model of the real gpu_buffer_bind, tested on its own elsewhere: a virtual pool's address translated by the host, then the
// imported pool holding the range, at its offset; its mirror when it has one on, as the real one binds it; a written binding
// marked (the real one's texture_gpu_wrote, note_direct_write and write-back). No device address: the real one returns none, so a
// piece's address is gpu_span_bind's own work)
static unsigned binds, written_marks;
static bool fixture_guest(uint64_t gpu, uint64_t size, uint64_t* guest) {   // (the real binders' translation above 1 TB)
    *guest = gpu;
    if (gpu < (1ull << 40)) return true;
    uint64_t avail = 0;
    if (!host->gpu_ptr(gpu, &avail) || avail < size) return false;
    *guest = host->gpu_guest(gpu);
    return true;
}
static BufferRef gpu_buffer_bind(uint64_t gpu, uint64_t size, bool written) {
    uint64_t guest = 0;
    if (!fixture_guest(gpu, size, &guest)) return {};
    std::lock_guard lk(pools_mu);
    ++binds;
    Pool* p = pool_of(guest, size);
    if (!p) return {};
    if (written) ++written_marks;
    return {p->mstate == Pool::MIRROR_ON && p->mirror ? p->mirror : p->buffer, guest - p->lo, size, 0};
}
// (and of the real gpu_buffer: the import itself at its offset, with its device address; nothing synced, marked or remembered)
static unsigned buffers;
static BufferRef gpu_buffer(uint64_t gpu, uint64_t size) {
    uint64_t guest = 0;
    if (!fixture_guest(gpu, size, &guest)) return {};
    std::lock_guard lk(pools_mu);
    ++buffers;
    Pool* p = pool_of(guest, size);
    return p ? BufferRef{p->buffer, guest - p->lo, size, p->address + (guest - p->lo)} : BufferRef{};
}

#if HAVE_SEGMENTS
/* SPAN */
#endif

static void reset(bool isolation, uint64_t cap) {
    imported.clear(), retired_pools.clear(), evicted_pools.clear(), dead_imports.clear(), bg_ready.clear();
    allocations.clear(), table.clear(), logged_lines.clear();
    epoch = 1, violations = imports = oversize = 0, max_import_size = cap, chunk_bytes = 16 * MiB, align = 16384;
    last_pool = nullptr;
    std::fill(std::begin(pool_cache), std::end(pool_cache), nullptr);
    guest_pools = {{base, base + 256 * GiB}};
#if HAVE_REACH
    live_reach = {};
#endif
    alias_isolation = isolation;
    par_active = false;
#if HAVE_ADMISSION
    alias_epoch = 1, alias_dirty = false, admitting = false;
    admit_debt.clear(), admit_ranges.clear();
    admit_st = {};
#endif
    binds = written_marks = buffers = bda_queries = 0;
    virtual_lo = virtual_n = virtual_guest = 0;
    dev.vk12.bufferDeviceAddress = VK_TRUE;
#if HAVE_SEGMENTS
    seg_domains.clear(), admit_domains.clear();
    seg_commit();   // (an empty table committed: what it publishes is the source's own, gpu_span_any's count 0 where it has one)
    st_seg_straddles = 0;
#endif
}
static void record_work() {   // (an operation recorded: every live import is reachable through the page table in this epoch)
    for (Allocation& a : allocations)
        for (const auto& [lo, p] : imported)
            if (a.live && a.memory == p.memory) a.reached = epoch;
}
struct Want { uint64_t lo, n; int cls; bool written; };   // (cls: span_segments::ConsumerClass / DemandClass order)
static unsigned handoffs;
// One operation of the replay: its buffers admitted (where the source has admission), a handoff when asked (the fixture's GPU
// completes everything, as recording_wait does), each bound as the binding paths bind it, its work recorded
static bool op(std::initializer_list<Want> wants, bool bind = true) {
#if HAVE_ADMISSION
    std::vector<BufferDemand> d;
    for (const Want& w : wants) d.push_back({w.lo, w.n, (DemandClass)w.cls, w.written});
    if (memory_admit(d.data(), d.size()) == Admit::Handoff) {
        ++handoffs, ++epoch;
        memory_admit_after_handoff();
    }
#endif
    bool all = true;
    if (bind)
        for (const Want& w : wants) all &= pool_of(w.lo, w.n) != nullptr;
    record_work();
    return all;
}
static unsigned overlapping_live() {   // (pairs of live memories over the same bytes, whatever their epoch)
    unsigned n = 0;
    for (size_t i = 0; i < allocations.size(); i++)
        for (size_t j = i + 1; j < allocations.size(); j++)
            n += allocations[i].live && allocations[j].live && allocations[i].lo < allocations[j].hi && allocations[j].lo < allocations[i].hi;
    return n;
}
static unsigned live_in(uint64_t lo, uint64_t hi) {
    unsigned n = 0;
    for (const Allocation& a : allocations) n += a.live && a.lo < hi && lo < a.hi;
    return n;
}

#if HAVE_SEGMENTS
// The live imports in [lo, hi), ascending: segments when the domain is planned
static std::vector<std::pair<uint64_t, uint64_t>> live_ranges(uint64_t lo, uint64_t hi) {
    std::vector<std::pair<uint64_t, uint64_t>> out;
    for (const auto& [start, p] : imported)
        if (p.lo < hi && lo < p.hi) out.push_back({p.lo, p.hi});
    return out;
}
// The segments the domain [L, H) must have: span_segments::plan's own, from the same demands and previous cuts
static span_segments::Plan oracle(uint64_t L, uint64_t H, std::initializer_list<Want> wants, std::vector<uint64_t> previous = {}) {
    std::vector<span_segments::Demand> d;
    for (const Want& w : wants) {
        const uint64_t lo = std::max(w.lo, L), hi = std::min(w.lo + w.n, H);
        if (lo < hi) d.push_back({lo, hi, (span_segments::ConsumerClass)w.cls, w.written});
    }
    return span_segments::plan(L, H, max_import_size, std::max<uint64_t>(align, 16384), d, previous);
}
// The page table as its writes left it, in order: the runs that point somewhere now (a retired import's run zeroed, a later one over
// an earlier one replacing it)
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
    return now;
}
// The domain's segments as imported: each [lo, hi) exactly a segment of cuts, at most the cap, adjacent; and the page table as it
// is now: every page of each segment points at that segment's own memory, at its offset
static void check_segments(uint64_t L, uint64_t H, const std::vector<uint64_t>& cuts, const char* what) {
    const auto live = live_ranges(L, H);
    if (live.size() != cuts.size() + 1) {
        for (const auto& [lo, hi] : live) std::fprintf(stderr, "live %#llx..%#llx\n", (unsigned long long)lo, (unsigned long long)hi);
        for (uint64_t c : cuts) std::fprintf(stderr, "cut %#llx\n", (unsigned long long)c);
    }
    check(live.size() == cuts.size() + 1, what);
    const std::vector<TableRun> now = table_now();
    uint64_t at = L;
    for (size_t j = 0; j < live.size(); j++) {
        const uint64_t hi = j < cuts.size() ? cuts[j] : H;
        check(live[j].first == at && live[j].second == hi && hi - at <= max_import_size, "a segment not as the planner cut it, or over the cap");
        const Pool& p = imported.at(at);
        uint64_t covered = 0;
        for (const TableRun& t : now)
            if (t.lo < hi && at < t.hi) {
                check(t.lo >= at && t.hi <= hi && t.address == p.address + (t.lo - at), "a segment's pages point at another memory");
                covered += t.hi - t.lo;
            }
        check(covered == hi - at, "a segment's pages do not all point at its own memory");
        at = hi;
    }
    check(seg_invariants() == nullptr, "the segmented domains' invariants (design 2.3) do not hold");
}
#endif

static void run(const char* only) {
    const auto want = [only](const char* name) { return !only || !std::strcmp(only, name); };
    constexpr uint64_t cap = 41747087360ull;   // (MoltenVK 1.4.2, M4 Max: min(maxMemoryAllocationSize, maxBufferSize))
    if (want("segments")) {   // One operation binds A=[0,32G) (storage) and B=[16,48G) (vertex: gathered when cut) at once: 48 GiB,
        reset(true, cap);     // connected, past the cap. Segments as span_segments cuts them, each one memory, none over the cap
        handoffs = 0;
        const Want a{base, 32 * GiB, 3, true}, b{base + 16 * GiB, 32 * GiB, 0, false};
#if HAVE_CONTRACT
        check(!gpu_span_any() && seg_live_domains == 0, "gpu_span_any is not 0 before any domain");
#endif
        op({a, b});   // (admitted where the source has admission; then each bound as the binding paths bind it)
        // (whatever the source: B, the gather, one memory; never two live memories over the same bytes; nothing over the cap)
        check(pool_of(b.lo, b.n) != nullptr, "the 32 GiB gather is not bound as one memory");
        check(oversize == 0 && violations == 0 && overlapping_live() == 0,
              "an import over the cap, or two live memories over the same bytes");
#if HAVE_SEGMENTS
        const span_segments::Plan p = oracle(base, base + 48 * GiB, {a, b});
        check(p.ok() && seg_domains.size() == 1 && seg_domains[0].lo == base && seg_domains[0].hi == base + 48 * GiB &&
              seg_domains[0].cuts == p.cuts, "the domain's cuts are not span_segments::plan's");
        check_segments(base, base + 48 * GiB, p.cuts, "the 48 GiB domain is not its planned segments");
        check(handoffs == 0, "the first segments needed a handoff");
#if HAVE_CONTRACT
        check(gpu_span_any() && seg_live_domains == 1, "gpu_span_any is not 1 after the segments");
#endif
        // (a view inside one segment binds as any other; one across a cut is never one memory: refused, not owed, counted. A, the
        // storage view, is across the cut: the planner kept the gather whole)
        check(pool_of(base + GiB, 64 * MiB) != nullptr, "a view inside a segment did not bind");
        const uint64_t c = p.cuts[0];
        const int64_t straddles = st_seg_straddles;
        check(straddles >= 1 && pool_of(c - MiB, 2 * MiB) == nullptr && admit_debt.empty() && st_seg_straddles == straddles + 1 &&
              oversize == 0, "a view across a cut was bound as one memory, owed to an admission, or not counted");
        // (gpu_span_bind: its pieces, one per segment, ascending and adjacent, each its segment's buffer at its offset, with that
        // buffer's device address though the binding returned none)
        const SpanRef s = gpu_span_bind(c - MiB, 2 * MiB, false);
        check(s && s.count == 2 && s.guest == c - MiB && s.size == 2 * MiB, "gpu_span_bind did not give a view's two pieces");
        const Pool& left = std::prev(imported.upper_bound(c - 1))->second;
        const Pool& right = imported.at(c);
        check(s.at(0).guest == c - MiB && s.at(0).size == MiB && s.at(0).buffer == left.buffer && s.at(0).offset == c - MiB - left.lo &&
              s.at(0).address == left.address + (c - MiB - left.lo), "the first piece is not its segment's");
        check(s.at(1).guest == c && s.at(1).size == MiB && s.at(1).buffer == right.buffer && s.at(1).offset == 0 &&
              s.at(1).address == right.address, "the second piece is not its segment's");
        const SpanRef one = gpu_span_bind(base + GiB, 4096, false);
        check(one && one.count == 1 && one.at(0).buffer == imported.at(base).buffer && one.at(0).offset == GiB &&
              one.at(0).guest == base + GiB && one.at(0).address == imported.at(base).address + GiB,
              "a view inside one segment is not one piece, the ordinary binding with its address");
        check(gpu_span_pieces(c - MiB, 2 * MiB) == 2 && gpu_span_pieces(base + GiB, 4096) == 1, "gpu_span_pieces disagrees");
        SpanLayout layout;
        check(gpu_span_layout(c - MiB, 2 * MiB, &layout) && layout.lo == base && layout.hi == base + 48 * GiB && layout.cuts == p.cuts,
              "gpu_span_layout does not give the domain and its cuts");
#endif
    }
#if HAVE_SEGMENTS
    if (want("extra")) {   // The priced extra segment (SegPlan revision 2): an indexed draw's 32 GiB index extent [8, 40) GiB in a
        reset(true, cap);  // 48 GiB storage domain: three segments, the gather never cut, as the planner prices it
        const Want s{base, 48 * GiB, 3, false}, g{base + 8 * GiB, 32 * GiB, 0, false};
        op({s, g}, false);
        const span_segments::Plan p = oracle(base, base + 48 * GiB, {s, g});
        check(p.ok() && p.extra == 1 && p.cuts.size() == 2 && p.cuts[1] == base + 40 * GiB, "the oracle's priced extra segment");
        check_segments(base, base + 48 * GiB, p.cuts, "the extra segment was not imported as planned");
        check(oversize == 0 && violations == 0 && pool_of(base + 8 * GiB, 32 * GiB) != nullptr, "the 32 GiB gather is not one memory");
    }
    if (want("small")) {   // An injected small cap: 96 MiB, 16 MiB chunks, three views over 256 MiB in one operation
        reset(true, 96 * MiB);
        const Want a{base, 100 * MiB, 3, true}, b{base + 90 * MiB, 80 * MiB, 1, false}, c{base + 160 * MiB, 96 * MiB, 2, false};
        op({a, b, c}, false);
        check(oversize == 0 && violations == 0, "the small-cap domain imported over the cap, or overlapped");
        const span_segments::Plan p = oracle(base, base + 256 * MiB, {a, b, c});
        check(p.ok() && p.cuts.size() >= 2, "the small-cap oracle");
        check_segments(base, base + 256 * MiB, p.cuts, "the small-cap domain is not its planned segments");
    }
    if (want("grow-kept")) {   // The domain grows past its end, connected to it, after recorded work reached it: its cuts and live
        reset(true, 96 * MiB);   // segments kept, the new segment beside them imported at once (it is over no memory: no handoff)
        handoffs = 0;
        const Want a{base, 160 * MiB, 3, false};
        op({a}, false);
        const std::vector<uint64_t> first = seg_domains.at(0).cuts;
        record_work();
        const unsigned before = imports;
        const Want b{base + 144 * MiB, 112 * MiB, 3, false};   // (to 256 MiB)
        op({a, b}, false);
        const span_segments::Plan p = oracle(base, base + 256 * MiB, {a, b}, first);
        bool kept = true;
        for (uint64_t c : first) kept &= std::find(p.cuts.begin(), p.cuts.end(), c) != p.cuts.end();
        check(p.ok() && kept && p.moved == 0 && seg_domains.size() == 1 && seg_domains[0].cuts == p.cuts, "the grown domain's cuts");
        check(handoffs == 0 && violations == 0 && oversize == 0 && retired_pools.empty() && imports == before + 1,
              "a growth over no live memory was handed off, or remade a kept segment");
        check_segments(base, base + 256 * MiB, p.cuts, "the grown domain is not its planned segments");
    }
    if (want("growth")) {   // The domain grows so that its last live segment changes (5.3): the cut that can stay stays, the new
        reset(true, 96 * MiB);   // segments over the old one wait for a handoff, the old one kept until its work is done
        handoffs = 0;
        const Want a{base, 160 * MiB, 3, false};
        op({a}, false);
        const std::vector<uint64_t> first = seg_domains.at(0).cuts;
        record_work();
        const Want b{base + 144 * MiB, 64 * MiB, 3, false};   // (to 208 MiB, a chunk's end: three segments, the last one cut anew)
        op({a, b}, false);
        const span_segments::Plan p = oracle(base, base + 208 * MiB, {a, b}, first);
        bool kept = true;
        for (uint64_t c : first) kept &= std::find(p.cuts.begin(), p.cuts.end(), c) != p.cuts.end();
        check(p.ok() && kept && p.moved == 0 && p.cuts.size() == 2 && seg_domains.size() == 1 && seg_domains[0].cuts == p.cuts,
              "the grown domain's cuts are not the planner's, or a cut moved that could stay");
        check(handoffs == 1 && violations == 0 && oversize == 0, "the grown domain was imported over reached memory, or not handed off once");
        check_segments(base, base + 208 * MiB, p.cuts, "the grown domain is not its planned segments");
        check(!retired_pools.empty() && overlapping_live() > 0, "the replaced segment was not kept alive until its work was done");
    }
    if (want("moved")) {   // A cut that moves (the real cap): a written 2 GiB gather across the 48 GiB domain's cut costs more than a
        reset(true, cap);  // handoff, so the cut moves past it; the segments change after the handoff, a new cut generation
        handoffs = 0;
        const Want s{base, 48 * GiB, 3, false};
        op({s}, false);
        const std::vector<uint64_t> first = seg_domains.at(0).cuts;
        const uint64_t gen = seg_domains.at(0).cut_gen;
        check(pool_of(base, 4096) != nullptr, "the first segment bound");
        record_work();
        const Want g{first.at(0) - GiB, 2 * GiB, 0, true};
        op({s, g}, false);
        const span_segments::Plan p = oracle(base, base + 48 * GiB, {s, g}, first);
        check(p.ok() && p.moved == 1 && seg_domains.at(0).cuts == p.cuts && seg_domains.at(0).cut_gen != gen,
              "the moved cut is not the planner's, or its generation was not changed");
        check(handoffs == 1 && violations == 0 && oversize == 0, "the cut moved over reached memory without a handoff");
        check_segments(base, base + 48 * GiB, p.cuts, "the moved domain is not its planned segments");
        check(pool_of(g.lo, g.n) != nullptr, "the view the cut moved for is not one memory");
    }
    if (want("frozen")) {   // While a parallel replay's workers run (par_active), the segment set does not change: the only import
        reset(true, 96 * MiB);   // path there is a binding, which binds a segment or refuses a straddle (design 2.3 item 4, 5.4)
        op({{base, 192 * MiB, 3, false}}, false);
        record_work();
        std::vector<std::pair<uint64_t, uint64_t>> before = live_ranges(base, base + 192 * MiB);
        par_active = true;
        const uint64_t c = seg_domains.at(0).cuts.at(0);
        check(pool_of(c - 4096, 8192) == nullptr && pool_of(base + 4096, 4096) != nullptr, "a straddle bound, or a segment not");
        check(live_ranges(base, base + 192 * MiB) == before && seg_invariants() == nullptr, "the segments changed while workers ran");
        par_active = false;
    }
    if (want("refused")) {   // A domain span_segments cannot cut (more than 4096 segments at a 16 KiB cap): said, never silent
        reset(true, 16384);
        chunk_bytes = 16384;
        op({{base, 128 * MiB, 3, false}}, false);
        bool said = false;
        for (const std::string& l : logged_lines) said |= l.find("could not be planned") != std::string::npos;
        check(said && seg_domains.empty() && oversize == 0, "a refused domain was imported over the cap or not reported");
#if HAVE_CONTRACT
        check(!gpu_span_any(), "a refused domain counted as live");
#endif
    }
    // ---- (C0) the consumer contract (vk_internal.h; docs/segmented-binding.md): what SegBind, SegXfer and TexelDesc code against ----
    if (want("any")) {   // gpu_span_any: the live domains' count, published where the domain set changes (seg_commit)
#if HAVE_CONTRACT
        reset(true, 96 * MiB);
        check(!gpu_span_any() && seg_live_domains == 0, "gpu_span_any is not 0 before any domain");
        op({{base, 160 * MiB, 3, false}}, false);
        check(gpu_span_any() && seg_live_domains == 1 && seg_domains.size() == 1, "gpu_span_any is not 1 after one domain's segments");
        op({{base + GiB, 160 * MiB, 3, false}}, false);   // (a second domain, disjoint from the first: not taken in)
        check(gpu_span_any() && seg_live_domains == 2 && seg_domains.size() == 2, "two disjoint domains are not counted as two");
        op({{base, GiB + 160 * MiB, 3, false}}, false);   // (one operation over both: one domain takes both in, and they retire)
        check(gpu_span_any() && seg_live_domains == 1 && seg_domains.size() == 1 && seg_domains[0].lo == base &&
              seg_domains[0].hi == base + GiB + 160 * MiB, "the merged domain did not retire the two it took in, or is not counted once");
        check(violations == 0 && oversize == 0, "the merged domain's segments overlapped reached memory, or passed the cap");
        seg_domains.clear();   // (the fixture's retirement: production keeps a domain for the run, as gpu_span_any's contract says)
        seg_commit();
        check(!gpu_span_any() && seg_live_domains == 0, "gpu_span_any is not 0 after the domain retired");
#else
        check(false, "the source has no gpu_span_any (the C0 contract)");
#endif
    }
    if (want("span")) {   // gpu_span: gpu_buffer's flavour of gpu_span_bind, the same pieces, nothing bound or marked, all or none
#if HAVE_CONTRACT
        reset(true, 96 * MiB);
        op({{base, 160 * MiB, 3, false}}, false);
        const uint64_t c = seg_domains.at(0).cuts.at(0);
        const unsigned b0 = binds, m0 = written_marks, f0 = buffers;
        const SpanRef s = gpu_span(c - MiB, 2 * MiB);
        check(s && s.count == 2 && s.guest == c - MiB && s.size == 2 * MiB, "gpu_span did not give a view's two pieces");
        check(binds == b0 && written_marks == m0 && buffers == f0 + 2,
              "gpu_span went through gpu_buffer_bind (a binding's mirror sync and written marks), or not through gpu_buffer once a piece");
        const SpanRef w = gpu_span_bind(c - MiB, 2 * MiB, true);
        check(written_marks == m0 + 2, "gpu_span_bind with written made no written mark a piece (the fixture's model)");
        bool same = w.count == s.count;
        for (uint32_t i = 0; same && i < s.count; i++)
            same = s.at(i).guest == w.at(i).guest && s.at(i).size == w.at(i).size && s.at(i).buffer == w.at(i).buffer &&
                   s.at(i).offset == w.at(i).offset && s.at(i).address == w.at(i).address && s.at(i).address != 0;
        check(same, "gpu_span's pieces are not gpu_span_bind's (guest, size, buffer, offset, address)");
        const SpanRef one = gpu_span(base + MiB, 4096);
        const BufferRef g = gpu_buffer(base + MiB, 4096);
        check(one.count == 1 && one.at(0).buffer == g.buffer && one.at(0).offset == g.offset && one.at(0).address == g.address &&
              one.at(0).guest == base + MiB && one.at(0).size == 4096, "a view inside one segment is not gpu_buffer's own result");
        retire_pool(imported.find(c));   // (the second segment gone and not admitted again: a view across the cut is all or none)
        check(!gpu_span(c - MiB, 2 * MiB) && !gpu_span_bind(c - MiB, 2 * MiB, false), "a view across the cut gave part of its pieces");
#else
        check(false, "the source has no gpu_span (the C0 contract)");
#endif
    }
    if (want("address")) {   // Every piece's device address is its own buffer's, though gpu_buffer_bind returns none (review P2-3)
#if HAVE_CONTRACT
        reset(true, 96 * MiB);
        op({{base, 160 * MiB, 3, false}}, false);
        const uint64_t c = seg_domains.at(0).cuts.at(0);
        Pool& left = std::prev(imported.upper_bound(c - 1))->second;
        Pool& right = imported.at(c);
        check(left.address && right.address && gpu_buffer_bind(c - MiB, MiB, false).address == 0, "the fixture's model");
        right.mirror = reinterpret_cast<VkBuffer>(next_handle++);   // (its mirror on: that segment's binding is the mirror)
        right.mstate = Pool::MIRROR_ON;
        const uint64_t mirror_address = reinterpret_cast<uint64_t>(right.mirror) << 44;
        const SpanRef s = gpu_span_bind(c - MiB, 2 * MiB, false);
        check(s.count == 2 && s.at(0).buffer == left.buffer && s.at(0).address == left.address + (c - MiB - left.lo) &&
              s.at(1).buffer == right.mirror && s.at(1).offset == 0 && s.at(1).address == mirror_address,
              "a piece's address is not its own buffer's (the import's, or the mirror's it binds)");
        const SpanRef in_mirror = gpu_span_bind(c + 4096, 4096, false);
        check(in_mirror.count == 1 && in_mirror.at(0).buffer == right.mirror && in_mirror.at(0).address == mirror_address + 4096,
              "the one-piece path's address is not its binding's");
        const SpanRef g = gpu_span(c - MiB, 2 * MiB);
        check(g.count == 2 && g.at(1).buffer == right.buffer && g.at(1).address == right.address, "gpu_span took the mirror");
        dev.vk12.bufferDeviceAddress = VK_FALSE;   // (no device addresses in use: every piece's address 0, as documented)
        const SpanRef off = gpu_span_bind(c - MiB, 2 * MiB, false), goff = gpu_span(c - MiB, 2 * MiB);
        check(off.count == 2 && goff.count == 2 && !off.at(0).address && !off.at(1).address && !goff.at(0).address &&
              !goff.at(1).address, "a piece has a device address with bufferDeviceAddress off");
        right.mirror = VK_NULL_HANDLE, right.mstate = Pool::MIRROR_NONE;
#else
        check(false, "the source's pieces carry no device address of their own (the C0 contract)");
#endif
    }
    if (want("restamp")) {   // A segment imported again with its cut kept: cut_gen stays, SpanLayout::bind_stamp changes (P2-3)
#if HAVE_CONTRACT
        reset(true, 96 * MiB);
        const Want a{base, 160 * MiB, 3, false};
        op({a}, false);
        const uint64_t c = seg_domains.at(0).cuts.at(0);
        SpanLayout before, after;
        check(gpu_span_layout(c - MiB, 2 * MiB, &before) && before.bind_stamp == gpu_bind_stamp(), "the layout's stamp");
        const SpanRef first = gpu_span_bind(c - MiB, 2 * MiB, false);
        retire_pool(imported.find(c));   // (given back while idle, as imports_give_back does, or remade by a growth)
        op({a}, false);                  // (admitted again: the cut kept, the segment imported anew)
        const SpanRef again = gpu_span_bind(c - MiB, 2 * MiB, false);
        check(gpu_span_layout(c - MiB, 2 * MiB, &after) && after.cuts == before.cuts && after.cut_gen == before.cut_gen,
              "the cut moved, or its generation changed, when only a segment was imported again");
        check(first.count == 2 && again.count == 2 && again.at(1).buffer != first.at(1).buffer &&
              again.at(1).address != first.at(1).address, "the segment was not imported again");
        check(after.bind_stamp != before.bind_stamp && after.bind_stamp == gpu_bind_stamp(),
              "a piece's buffer changed with the cuts kept and SpanLayout::bind_stamp did not: keyed on cut_gen alone it stays stale");
        check(violations == 0 && oversize == 0, "the segment's new import overlapped reached memory, or passed the cap");
#else
        check(false, "the source's layout has no bind stamp (the C0 contract)");
#endif
    }
    if (want("virtual")) {   // A virtual pool's address (1 TB and up): every piece's guest is the translated one (review P3.2)
        reset(true, 96 * MiB);
        op({{base, 160 * MiB, 3, false}}, false);
        const uint64_t c = seg_domains.at(0).cuts.at(0);
        virtual_lo = 1ull << 41, virtual_n = 160 * MiB, virtual_guest = base;   // (the domain's bytes, seen through a virtual pool)
        const uint64_t v = virtual_lo + MiB, vc = virtual_lo + (c - base);
        const SpanRef one = gpu_span_bind(v, 4096, false);
        check(one.count == 1 && one.guest == v, "a one-piece view through a virtual address did not bind, or its range is not as asked");
        check(one.at(0).guest == base + MiB, "the one-piece path's guest is the caller's virtual address, not the guest address");
        check(one.at(0).buffer == imported.at(base).buffer && one.at(0).offset == MiB, "the one-piece path's binding");
        const SpanRef two = gpu_span_bind(vc - MiB, 2 * MiB, false);
        check(two.count == 2 && two.guest == vc - MiB && two.at(0).guest == c - MiB && two.at(1).guest == c,
              "the pieces of a virtual address's view are not at their guest addresses");
#if HAVE_CONTRACT
        const SpanRef g1 = gpu_span(v, 4096), g2 = gpu_span(vc - MiB, 2 * MiB);
        check(g1.count == 1 && g1.guest == v && g1.at(0).guest == base + MiB && g2.count == 2 && g2.at(0).guest == c - MiB &&
              g2.at(1).guest == c, "gpu_span's pieces of a virtual address's view are not at their guest addresses");
#endif
    }
#endif
#if HAVE_ADMISSION
    if (want("elsewhere")) {   // Off alias isolation (Windows, Linux): no admission, no domain; the binding paths are as they were
        reset(false, cap);
        op({{base, 32 * GiB, 3, false}, {base + 16 * GiB, 32 * GiB, 0, false}}, false);
        check(admit_st.ops == 0 && imports == 0, "off alias isolation an admission planned something");
#if HAVE_SEGMENTS
        check(seg_domains.empty(), "off alias isolation a domain was made");
#endif
#if HAVE_CONTRACT
        check(!gpu_span_any(), "off alias isolation gpu_span_any is true");
#endif
    }
#endif
    std::printf("PASS %s: %u segmented-domain checks\n", only ? only : "all", checks);
}
} // namespace mkwvk
int main(int argc, char** argv) { mkwvk::run(argc > 1 ? argv[1] : nullptr); }
