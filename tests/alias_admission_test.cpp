// Authored game-free model for vk_memory.cpp's admission (tests/test_alias_admission.py). Imports are recorded ranges (no payload,
// no Vulkan, no game). The fixture models the GPU independently of the code under test: an operation's recorded work reaches every
// live import (the page table) in the current handoff epoch, and a handoff completes all of it. The one invariant checked at every
// import: no live memory over the same bytes was reached by work in the current epoch (two imports of the same bytes read stale
// data within a submission on MoltenVK). The bodies between the markers are cut out of the source under test.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include "gpu/vk/import_reach.h"
#include "gpu/vk/span_segments.h"   // (SegMem's planning sits in the admission excerpt: tests/test_segmented_domains.py tests it)

namespace mkwvk {
static unsigned checks;
static void check(bool ok, const char* what) {
    ++checks;
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); std::exit(1); }
}
using VmaAllocation = void*;
constexpr uint64_t GiB = 1ull << 30, MiB = 1ull << 20, base = 0x1000000000ull, chunk_bytes = 16 * MiB;
struct { VkDevice device{}; bool external_memory_host = true; } dev;
struct Host {
    uint8_t* (*gpu_ptr)(uint64_t, uint64_t*);
    uint64_t (*gpu_guest)(uint64_t);
};
static uint8_t* gpu_ptr(uint64_t, uint64_t*) { return nullptr; }
static uint64_t gpu_guest(uint64_t gpu) { return gpu; }
static Host host_value{gpu_ptr, gpu_guest}, *host = &host_value;
static void logf(const char*, ...) {}
static int64_t import_now_ms() { return 1000; }
static bool env_on(const char*) { return false; }
#if HAVE_ADMISSION
enum class DemandClass : uint8_t { Gather, Uniform, Texel, Storage };
struct BufferDemand { uint64_t gpu = 0, size = 0; DemandClass cls = DemandClass::Gather; bool written = false; };
enum class Admit : uint8_t { Ready, Handoff, Split };
struct AdmissionStats { int64_t ops = 0, planned = 0, handoffs = 0, reused = 0, guarded = 0, debts_settled = 0, wait_ns = 0; };
Admit memory_admit(const BufferDemand* d, size_t n);   // (vk_internal.h's declaration)
#endif

/* TYPES */

// ---- the GPU model and the recorded imports ----
struct Allocation { uint64_t lo, hi; bool live; uint64_t reached; VkDeviceMemory memory; };
static std::vector<Allocation> allocations;
static uint64_t epoch = 1;             // (the fixture's own handoff epochs)
static unsigned violations, imports, largest_ok = 1;
static uint64_t next_handle = 1, cap_bytes = UINT64_MAX;
static bool import_pool(uint64_t lo, uint64_t hi, Pool& p) {
    if (hi - lo > cap_bytes) largest_ok = 0;
    for (const Allocation& a : allocations)
        if (a.live && a.reached == epoch && a.lo < hi && lo < a.hi) ++violations;
    p.lo = lo, p.hi = hi;
    p.memory = reinterpret_cast<VkDeviceMemory>(next_handle);
    p.buffer = reinterpret_cast<VkBuffer>(next_handle);
    p.address = next_handle << 40;
    allocations.push_back({lo, hi, true, 0, p.memory});
    ++next_handle, ++imports;
    return true;
}
template<class T> static void destroy_import(T& p) {
    for (Allocation& a : allocations)
        if (a.live && a.memory == p.memory) a.live = false;
    p.buffer = VK_NULL_HANDLE, p.memory = VK_NULL_HANDLE;
}
static void guest_pages_set(uint64_t, uint64_t, uint64_t) {}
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
static std::mutex pools_mu, bg_mu;
static std::condition_variable bg_cv, bg_done_cv;
static std::map<uint64_t, uint64_t> bg_inflight;
static std::vector<std::pair<uint64_t, Pool>> bg_ready;
static int64_t st_bg_waits, st_prefetch_sent, st_prefetch_used, st_prefetch_dropped;
static std::vector<Pool*> mirror_wanted;
static std::vector<Pool*> sparse_wanted;   // (main's #250: pools a binding found a sparse block with no memory in)
static int trims_waiting;   // (vk_memory.cpp's mirrors_trim count, which the admission's excerpt declares and adds to)
static uint64_t mem_rec_value = 7, mirror_epoch = 10, max_import_size = UINT64_MAX, align = 16384;
static std::atomic<bool> par_active{false};
static int failures;
static thread_local bool import_cooling;
static thread_local VkResult import_result = VK_SUCCESS;
static Pool* pool_lookup(uint64_t, uint64_t);
static void retire_pool(std::map<uint64_t, Pool>::iterator);
#if !HAVE_ADMISSION
static bool alias_isolation;   // (the base has none: the fixture's model alone)
#endif

/* ACTUAL */

static void reset(bool isolation) {
    imported.clear(), retired_pools.clear(), evicted_pools.clear(), dead_imports.clear(), bg_ready.clear();
    allocations.clear();
    epoch = 1, violations = imports = 0, largest_ok = 1, cap_bytes = UINT64_MAX, max_import_size = UINT64_MAX;
    last_pool = nullptr;
    std::fill(std::begin(pool_cache), std::end(pool_cache), nullptr);
    guest_pools = {{base, base + 64 * GiB}};
#if HAVE_REACH
    live_reach = {};
#endif
    alias_isolation = isolation;
#if HAVE_ADMISSION
    alias_epoch = 1, alias_dirty = false, admitting = false;
    admit_debt.clear(), admit_ranges.clear();
    admit_st = {};
#endif
}
static void record_work() {   // (an operation recorded: every live import is reachable through the page table in this epoch)
    for (Allocation& a : allocations)
        for (const auto& [lo, p] : imported)
            if (a.live && a.memory == p.memory) a.reached = epoch;
}
// One operation of the replay: its buffers admitted (where the source has admission), a handoff when asked (the fixture's GPU
// completes everything, as recording_wait does), each bound as the binding paths bind it, its work recorded
static unsigned handoffs;
static bool op(std::initializer_list<std::pair<uint64_t, uint64_t>> ranges) {
#if HAVE_ADMISSION
    std::vector<BufferDemand> d;
    for (const auto& [lo, n] : ranges) d.push_back({lo, n, DemandClass::Gather, false});
    if (memory_admit(d.data(), d.size()) == Admit::Handoff) {
        ++handoffs, ++epoch;
        memory_admit_after_handoff();
    }
#endif
    bool all = true;
    for (const auto& [lo, n] : ranges) all &= pool_of(lo, n) != nullptr;
    record_work();
    return all;
}
static unsigned live_overlapping(uint64_t lo, uint64_t hi) {
    unsigned n = 0;
    for (const Allocation& a : allocations) n += a.live && a.lo < hi && lo < a.hi;
    return n;
}

static void run(const char* only) {
    const auto want = [only](const char* name) { return !only || !std::strcmp(only, name); };
    if (want("growth")) {   // An operation whose binding straddles an import's end: the growth waits for a handoff, never two
        reset(true);        // memories over the same bytes in one epoch; the old import stays alive until its work is done
        handoffs = 0;
        check(op({{base + MiB, 4096}}), "first operation bound");
        check(op({{base + chunk_bytes - 4096, 8192}}), "a straddling binding bound after its admission");
        check(violations == 0, "an import over memory recorded work still reaches was made in the same handoff epoch");
        check(handoffs == 1, "the growth was not handed off exactly once");
        check(live_overlapping(base, base + 2 * chunk_bytes) == 2 && retired_pools.size() == 1,
              "the replaced import was not kept alive (retired) until its submissions are done");
    }
    if (want("covered")) {   // A range a live import already holds: no import, no handoff, no wait
        reset(true);
        handoffs = 0;
        check(op({{base + MiB, 4096}}), "first operation bound");
        const unsigned before = imports;
        check(op({{base + 2 * MiB, 64 * 1024}, {base + 3 * MiB, 4096}}), "covered operation bound");
        check(imports == before && handoffs == 0 && violations == 0, "a covered range was imported again or handed off");
    }
    if (want("cohort")) {   // A=[0,32G) and B=[16,48G), each within the device's 41,747,087,360 bytes, their union not; different
        reset(true);        // operations: two cohorts with a handoff between, never one memory over the 48 GiB, never two overlapping
        handoffs = 0;
        cap_bytes = max_import_size = 41747087360ull;
        check(op({{base, 32 * GiB}}), "A bound");
        check(op({{base + 16 * GiB, 32 * GiB}}), "B bound");
        check(largest_ok && violations == 0, "the cohorts imported past the cap or overlapped within one epoch");
        check(handoffs == 1, "the cohort change was not handed off exactly once");
        check(op({{base, 32 * GiB}}), "A again, after B");
        check(largest_ok && violations == 0 && handoffs == 2, "A again: one more handoff, still one memory per byte");
    }
#if HAVE_ADMISSION
    if (want("guard")) {   // A binding path no resolver admitted: its growth is held back (no import), a debt the next admission settles
        reset(true);
        handoffs = 0;
        check(op({{base + MiB, 4096}}), "first operation bound");
        record_work();
        check(pool_of(base + chunk_bytes - 4096, 8192) == nullptr && violations == 0 && admit_debt.size() == 1,
              "an unadmitted growth was made, or not owed");
        check(op({{base + 5 * MiB, 4096}}) && handoffs == 1 && admit_debt.empty() && violations == 0,
              "the next admission did not settle the debt with a handoff");
        check(pool_of(base + chunk_bytes - 4096, 8192) != nullptr, "the owed range is bound after the debt was settled");
    }
    if (want("elsewhere")) {   // Off alias isolation (Windows, Linux): nothing is planned, and growth is pool_lookup's own as before
        reset(false);
        handoffs = 0;
        check(op({{base + MiB, 4096}}) && op({{base + chunk_bytes - 4096, 8192}}), "operations bound");
        check(handoffs == 0 && admit_st.ops == 0 && admit_debt.empty() && imports == 2 && retired_pools.size() == 1,
              "off alias isolation the binding paths' growth changed");
    }
#endif
    std::printf("PASS %s: %u admission checks\n", only ? only : "all", checks);
}
} // namespace mkwvk
int main(int argc, char** argv) { mkwvk::run(argc > 1 ? argv[1] : nullptr); }
