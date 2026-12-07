// Game-free call recorder for vk_memory.cpp's scans down the import table (tests/test_import_reach.py). No Vulkan library or
// device, no host mapping, no game data: imports are recorded ranges, never payload bytes, so imports of several GiB cost
// nothing. The types and bodies between the markers are cut out of the source under test.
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
#include <mutex>
#include <vector>
#if HAVE_REACH
#include "gpu/vk/import_reach.h"
#endif
#include "gpu/vk/import_hold.h"   // (pool_lookup's held-retry line names ImportHolds::kGapMs)
#if __has_include("gpu/vk/import_grow.h")   // (import_in_background next to an import, bg_drain: a tree that has it)
#include "gpu/vk/import_grow.h"
static_assert(import_grow::kWhys <= 16, "st_bg_grow_refused, below, counts every Why");
#endif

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
static bool prefetch_on;   // (RX_VK_PREFETCH_CHUNKS=1: read once, at prefetch_chunks' first call)
static const char* getenv(const char* name) { return prefetch_on && !std::strcmp(name, "RX_VK_PREFETCH_CHUNKS") ? "1" : nullptr; }
static int64_t import_now_ms() { return 1000; }

/* TYPES */

// ---- what the extracted bodies use, recorded ----
struct Allocation { uint64_t lo, hi; VkDeviceMemory memory; bool live; };
static std::vector<Allocation> allocations;
static unsigned overlapping_imports;   // (imports made while a live one already held some of the same bytes)
static uint64_t next_handle = 1, reject_lo, reject_hi;
static bool import_pool(uint64_t lo, uint64_t hi, Pool& p) {
    if (lo == reject_lo && hi == reject_hi) return false;
    for (const Allocation& a : allocations)
        if (a.live && a.lo < hi && lo < a.hi) ++overlapping_imports;
    p.lo = lo, p.hi = hi;
    p.memory = reinterpret_cast<VkDeviceMemory>(next_handle);
    p.buffer = reinterpret_cast<VkBuffer>(next_handle);
    p.address = next_handle++ << 40;
    allocations.push_back({lo, hi, p.memory, true});
    return true;
}
static void vkFreeMemory(VkDevice, VkDeviceMemory memory, const VkAllocationCallbacks*) {
    for (Allocation& a : allocations)
        if (a.live && a.memory == memory) a.live = false;
}
static void destroy_import_buffer(VkBuffer) {}
static std::vector<std::array<uint64_t, 3>> table_sets;   // (guest_pages_set calls: lo, hi, address)
static void guest_pages_set(uint64_t lo, uint64_t hi, uint64_t address) { table_sets.push_back({lo, hi, address}); }
static void shadow_free(Pool&) {}
static uint64_t import_chunk() { return chunk_bytes; }
static uint64_t span_bytes;
static uint64_t import_span() { return span_bytes; }   // (RX_VK_IMPORT_SPAN_MB=0: the planned range is the chunks of the binding alone)
static unsigned bg_starts;
static void bg_start() { ++bg_starts; }
static bool mem_check_on() { return false; }   // (RX_VK_MEM_CHECK off: memory_note_gpu_write's hook)
static void mem_check_gpu_only(uint64_t, uint64_t) {}

static std::vector<GuestPool> guest_pools;
static std::map<uint64_t, Pool> imported;
static std::deque<std::map<uint64_t, Pool>::node_type> retired_pools, evicted_pools;
static Pool* last_pool;
static Pool* pool_cache[4096];
static std::atomic<uint64_t> pools_gen{1};
static void update_bind_stamp_fast() {}   // (the read spans' stamp: tests/test_ubo_ssbo_fast.py)
static std::mutex pools_mu, bg_mu;
static std::condition_variable bg_cv, bg_done_cv;
static std::deque<std::pair<uint64_t, uint64_t>> bg_queue;
static std::map<uint64_t, uint64_t> bg_inflight;
struct DeadImport { uint64_t lo, bytes; };
static std::deque<DeadImport> dead_imports;
static void memory_gpu_writes_note(uint64_t, uint64_t) {}
[[maybe_unused]] static int ec_kind;
static void early_in_place_write(uint64_t, uint64_t, uint64_t) {}
static std::vector<std::pair<uint64_t, Pool>> bg_ready;
static int64_t st_bg_waits, st_prefetch_sent, st_prefetch_used, st_prefetch_dropped, st_async_sent, st_async_copies;
static int64_t st_async_bytes, st_async_reused, st_async_late, st_async_unread;   // (async_copy_binding's, in the log line)
static int64_t st_bg_grow_sent, st_bg_grown, st_bg_grow_refused[16];   // (import_grow.h's, in the same line: kWhys of them)
static uint64_t bg_current = UINT64_MAX;   // (the background's import being made: none here, no thread)
static int grow_env = -1;   // (RX_VK_ASYNC_GROW as a case sets it; -1 unset. Read once, by async_grow_on)
static int env_on_or(const char* name, int def) { return grow_env >= 0 && !std::strcmp(name, "RX_VK_ASYNC_GROW") ? grow_env : def; }
static bool async_copy_late(uint64_t, uint64_t) { return false; }   // (no write-back or late capture here: tests/test_async_copy.py)
static ImportHolds import_holds;   // (ranges the driver refused not long ago; the clock is import_now_ms's)
static std::mutex import_holds_mu;
static std::vector<Pool*> mirror_wanted, sparse_wanted;
static uint64_t mem_rec_value = 7, mem_completed = 6, mirror_epoch = 10;
// (bg_drain over a mirror: a recording open, gpu_buffer_bind's lookups; mirror_fits asked before anything is retired, as the
// budget answers it; mirror_make made, or refused by the driver all the same, and counted; the mirrored ranges published. A
// tree without the drain's mirrors leaves them unused)
[[maybe_unused]] static bool mirror_upload, drain_may_mirror, mirror_room = true, driver_room = true;
[[maybe_unused]] static int mirrors_made, cap_publishes, fits_asked;
[[maybe_unused]] static bool mirror_on() { return true; }
[[maybe_unused]] static bool mirror_fits(uint64_t, uint64_t, uint64_t) { return ++fits_asked, mirror_room; }
[[maybe_unused]] static bool mirror_make(Pool& p) {
    ++mirrors_made;
    const bool made = mirror_room && driver_room;
    p.mstate = made ? Pool::MIRROR_ON : Pool::MIRROR_NONE;
    return made;
}
[[maybe_unused]] static void publish_cap_ranges() { ++cap_publishes; }
[[maybe_unused]] static int64_t st_bg_mirrored, st_bg_mirror_refused, st_bg_mirror_failed, st_bg_later, st_bg_wait_later;
static int failures;
[[maybe_unused]] static std::atomic<int64_t> st_imports_made{0}, st_imports_refused{0}, st_imports_held{0};   // (pool_lookup's attempts, #859)
static thread_local bool import_cooling;
static thread_local VkResult import_result = VK_SUCCESS;
static Pool* pool_lookup(uint64_t, uint64_t);
static void retire_pool(std::map<uint64_t, Pool>::iterator);

/* ACTUAL */

static void reset() {
    imported.clear(), retired_pools.clear(), evicted_pools.clear(), bg_ready.clear(), bg_queue.clear(), bg_inflight.clear();
    allocations.clear(), table_sets.clear(), mirror_wanted.clear();
    mirror_upload = drain_may_mirror = false, mirror_room = driver_room = true, mirrors_made = cap_publishes = fits_asked = 0;
    st_bg_mirror_refused = st_bg_mirror_failed = 0;
    overlapping_imports = bg_starts = 0;
    span_bytes = 0;
    last_pool = nullptr;
    std::fill(std::begin(pool_cache), std::end(pool_cache), nullptr);
    guest_pools = {{base, base + 8 * GiB}};
#if HAVE_REACH
    live_reach = {};
#endif
}
static unsigned live_allocations() {
    unsigned n = 0;
    for (const Allocation& a : allocations) n += a.live;
    return n;
}
#if HAVE_REACH
static void reach_counts_the_table() {   // (live_reach is exactly the spans in `imported`)
    import_reach::Reach r;
    for (const auto& [lo, p] : imported) r.add(p.hi - p.lo);
    check(std::equal(std::begin(r.count), std::end(r.count), std::begin(live_reach.count)) && r.top == live_reach.top,
          "live_reach does not count exactly the imports in the table");
}
#else
static void reach_counts_the_table() {}
#endif

// (Pool::direct_write_value, the GPU's writes in place by submission: a tree without it, --source, compiles and fails the checks
// that read it)
template <class P> static void set_direct_write(P& p, uint64_t v) {
    if constexpr (requires { p.direct_write_value; }) p.direct_write_value = v;
}
template <class P> static uint64_t direct_write(const P& p) {
    if constexpr (requires { p.direct_write_value; }) return p.direct_write_value;
    else return 0;
}

// The merge escape leaves a 4 GiB import A over the 16 MiB chunk C inside it: a state the source allows today
// (pool_lookup: "would take in ... pools: left overlapping"); and a game pool above 1 GiB, imported whole, is another
static Pool* large_over_small() {
    reset();
    Pool* c = pool_of(base + GiB, 4096);
    check(c && c->lo == base + GiB && c->hi == base + GiB + chunk_bytes, "the first binding's chunk");
    Pool* a = pool_of(base, 4 * GiB);
    check(a && a != c && a->lo == base && a->hi == base + 4 * GiB, "a 4 GiB binding imported whole");
    check(imported.size() == 2 && overlapping_imports == 1, "the source's merge escape left the large import over the small one");
    reach_counts_the_table();
    return a;
}
// The same table, put in directly (no lookup, so no prefetch_chunks call reads RX_VK_PREFETCH_CHUNKS before the case sets it)
static void put(uint64_t lo, uint64_t hi) {
    Pool p;
    check(import_pool(lo, hi, p), "fixture import");
#if HAVE_REACH
    imported_add(p);
#else
    imported.emplace(p.lo, p);
#endif
}

static void run(const char* only) {
    const auto want = [only](const char* name) { return !only || !std::strcmp(only, name); };
    if (want("span")) {
        reset();
        const uint64_t edge = base + 3 * chunk_bytes;
        guest_pools = {{edge - chunk_bytes, edge + chunk_bytes}};
        put(base, edge);
        span_bytes = 64 * MiB;
        Pool* next = pool_lookup(edge + 4096, 128);
        check(next && next->lo == edge && next->hi == edge + chunk_bytes,
              "a speculative span reimported a live neighbour for a 128-byte binding");
        check(imported.size() == 2 && overlapping_imports == 0, "the neighbouring import must stay live");
        Pool* both = pool_lookup(edge - 128, 256);
        check(both && both->lo == base && both->hi == edge + chunk_bytes && imported.size() == 1,
              "a binding that actually crosses the edge must still merge both imports");
        reset();
        guest_pools = {{edge - chunk_bytes, edge + chunk_bytes}};
        put(base, edge);
        span_bytes = 64 * MiB;
        reject_lo = edge; reject_hi = edge + chunk_bytes;
        Pool* fallback = pool_lookup(edge + 4096, 128);
        check(fallback && fallback->lo == base && fallback->hi == reject_hi,
              "driver rejection of the narrow import must retry the distinct wider range");
        reject_lo = reject_hi = 0;
        reach_counts_the_table();
    }
    if (want("lookup")) {   // A lookup in A's range 2 GiB past C: the scan must not stop at C and import the same bytes again. (pool_lookup itself:
        // pool_of's caches hold A from the binding that made it and would answer before the table is looked at)
        Pool* a = large_over_small();
        const size_t before = allocations.size();
        Pool* hit = pool_lookup(base + 3 * GiB, 4096);
        check(hit == a, "a lookup behind a small import missed the 4 GiB import covering it");
        check(allocations.size() == before && overlapping_imports == 1, "the bytes of a live import above 1 GiB were imported again");
        reach_counts_the_table();
    }
    if (want("query")) {   // The informational query reaches A past C
        large_over_small();
        check(memory_guest_imported(base + 3 * GiB, base + 3 * GiB + 4096) == 1, "memory_guest_imported missed a live import above 1 GiB");
    }
    if (want("note")) {   // The GPU-write note reaches A past C
        Pool* a = large_over_small();
        check(!a->gpu_only, "fixture: A starts with no GPU-only data");
        memory_note_gpu_write(base + 3 * GiB, 4096);
        check(a->gpu_only, "memory_note_gpu_write missed a live import above 1 GiB (its mirror could be given back)");
    }
    if (want("drain")) {   // An import the background thread finished, inside A: dropped, not published over A
        large_over_small();
        Pool b;
        check(import_pool(base + 3 * GiB, base + 3 * GiB + chunk_bytes, b), "fixture background import");
        b.prefetched = true;
        bg_ready.push_back({b.lo, b});
        const size_t tables = imported.size();
        bg_drain();
        check(imported.size() == tables && live_allocations() == 2, "a background import inside a live import above 1 GiB was published");
        reach_counts_the_table();
    }
    if (want("takein") || want("takein-written") || want("takein-off") || want("takein-wanted")) {
        // A grown import drained over two live ones it holds whole (import_in_background grew a binding's chunks over them):
        // both taken in and retired, the table disjoint and its reach counted, the page table at the new import, and it is as
        // recently bound as they were (not idle at once: imports_give_back) and as written in place. One whose mirror is wanted
        // (none made: the table at guest memory already): taken in anywhere, the new pool's wanted in its place. Dropped, both
        // left as they are: one the GPU wrote through its mirror since the range was sent, or RX_VK_ASYNC_GROW=0 (only the import
        // at its own start, as before growth)
        const bool written = want("takein-written"), off = want("takein-off"), wanted = want("takein-wanted");
        if (off) grow_env = 0;
        reset();
        put(base, base + chunk_bytes);
        put(base + chunk_bytes, base + 2 * chunk_bytes);
        imported.find(base)->second.last_value = 5;
        imported.find(base + chunk_bytes)->second.last_value = 6;
        set_direct_write(imported.find(base + chunk_bytes)->second, 4);
        imported.find(base + chunk_bytes)->second.direct_write_epoch = 9;
        imported.find(base + chunk_bytes)->second.gpu_written = written;
        if (wanted) {
            Pool& w = imported.find(base + chunk_bytes)->second;
            w.mstate = Pool::MIRROR_WANTED;
            mirror_wanted.push_back(&w);
        }
        Pool b;
        check(import_pool(base, base + 3 * chunk_bytes, b), "fixture background import");
        b.prefetched = true;
        bg_ready.push_back({b.lo, b});
        const int64_t dropped = st_prefetch_dropped;
        bg_drain();
        reach_counts_the_table();
        if (written || off) {
            check(imported.size() == 2 && retired_pools.empty() && live_allocations() == 2 && st_prefetch_dropped == dropped + 1,
                  written ? "a grown import over one the GPU wrote through its mirror was taken in (the copy served meanwhile "
                            "missed its bytes, and its mirror's wait to be inherited may end before the new pool is bound)"
                          : "with RX_VK_ASYNC_GROW=0 a background import took in one past its own start");
        } else {
            check(imported.size() == 1 && retired_pools.size() == 2, "the grown import did not take in the two it holds");
            const Pool& p = imported.begin()->second;
            check(p.lo == base && p.hi == base + 3 * chunk_bytes, "the grown import's range");
            check(p.last_value == 6, "the grown import is idle at once: the pools it took in were bound at 5 and 6");
            check(direct_write(p) == 4, "the grown import forgot the GPU's write in place in a pool it took in");
            check(p.direct_write_epoch == 9, "the grown import forgot the mirror epoch of a write in place in a pool it took in "
                                             "(mirror_make would build a mirror from guest memory that write has yet to reach)");
            check(!table_sets.empty() && table_sets.back()[0] == base && table_sets.back()[1] == base + 3 * chunk_bytes &&
                      table_sets.back()[2] == p.address, "the page table does not point at the grown import");
            check(!mirrors_made, "the drain made a mirror where none was made before");
            if (wanted)
                check(p.mstate == Pool::MIRROR_WANTED && mirror_wanted.size() == 1 && mirror_wanted[0] == &p,
                      "a grown import over one whose mirror was wanted is not wanted in its place: the range stays in system "
                      "memory where it was to get its mirror at the next submission");
            else
                check(p.mstate == Pool::MIRROR_NONE && mirror_wanted.empty(), "a grown import over none mirrored is wanted");
        }
    }
    if (want("takein-mirrored") || want("takein-mirror-refused") || want("takein-mirror-written") || want("takein-mirror-driver")) {
        // The same over one with its mirror made: the page table points shaders at that mirror. Not at a binding (or with no
        // recording open) the drain cannot make the new pool's: kept for a later drain, both left as they are, nothing freed.
        // At a binding, in a recording: taken in and its mirror made at once (the old one kept to inherit: retire_pool), the
        // mirrored ranges published. Its mirror would not fit (over the budget): dropped, the mirror and the page table's
        // entries left as they are (BeanBot's L1 on #3412: retired first, the table pointed at guest memory the game's threads
        // write). This part wrote one in place (mirror_make's guard, as a binding's): kept for a later part. The driver
        // refusing the VRAM all the same, the one thing mirror_fits cannot ask: wanted, made at the next submission's start
        const bool refused = want("takein-mirror-refused"), written_now = want("takein-mirror-written"),
                   driver = want("takein-mirror-driver");
        reset();
        put(base, base + chunk_bytes);
        put(base + chunk_bytes, base + 2 * chunk_bytes);
        Pool& m = imported.find(base + chunk_bytes)->second;
        m.mstate = Pool::MIRROR_ON;
        m.direct_write_epoch = written_now ? mirror_epoch : 9;
        Pool b;
        check(import_pool(base, base + 3 * chunk_bytes, b), "fixture background import");
        b.prefetched = true;
        bg_ready.push_back({b.lo, b});
        const int64_t dropped = st_prefetch_dropped, later = st_bg_later;
        // (neither; a binding's lookup with no recording open; a recording open, outside a binding's lookups)
        const bool at_binding[3] = {false, true, false}, recording[3] = {false, false, true};
        for (int k = 0; k < 3; k++) {
            drain_may_mirror = at_binding[k], mirror_upload = recording[k];
            bg_drain();
            check(imported.size() == 2 && retired_pools.empty() && live_allocations() == 3 && bg_ready.size() == 1 &&
                      st_prefetch_dropped == dropped && st_bg_later == later + k + 1 && !mirrors_made,
                  "a grown import over one with a mirror was taken in, or dropped, where its mirror could not be made: the new "
                  "pool would have none, and the page table point shaders at guest memory the game's threads write meanwhile");
        }
        drain_may_mirror = mirror_upload = true;
        mirror_room = !refused, driver_room = !driver;
        bg_drain();
        reach_counts_the_table();
        if (refused || written_now) {
            const bool kept = imported.size() == 2 && retired_pools.empty() && m.mstate == Pool::MIRROR_ON && !mirrors_made &&
                              mirror_wanted.empty() && !cap_publishes;
            check(kept, refused ? "a grown import was taken in over a mirror whose new one would not fit: the old mirror retired "
                                  "and the page table pointed at guest memory the game's threads write meanwhile"
                                : "a grown import was taken in over a mirror this part wrote in place: no mirror can be made "
                                  "for it in this part, and the page table would point at guest memory meanwhile");
            if (refused)
                check(bg_ready.empty() && live_allocations() == 2 && st_prefetch_dropped == dropped + 1 && st_bg_mirror_refused == 1,
                      "a grown import over a mirror whose new one would not fit was not dropped (and counted)");
            else
                check(bg_ready.size() == 1 && live_allocations() == 3 && st_bg_later == later + 4 && fits_asked == 0,
                      "a grown import over a mirror this part wrote in place was not kept for a later part");
        } else {
            check(imported.size() == 1 && retired_pools.size() == 2 && bg_ready.empty() && live_allocations() == 3,
                  "at a binding, a grown import over one with a mirror was not taken in");
            const Pool& p = imported.begin()->second;
            check(p.lo == base && p.hi == base + 3 * chunk_bytes, "the grown import's range");
            bool inherits = false;
            for (const auto& nh : retired_pools)
                if (nh.mapped().lo == base + chunk_bytes) inherits = nh.mapped().inherit_pending && nh.mapped().mstate == Pool::MIRROR_ON;
            check(inherits, "the mirror the grown import took in is not kept for its new mirror to inherit (retire_pool)");
            if (driver) {
                check(mirrors_made == 1 && fits_asked == 1 && st_bg_mirror_failed == 1, "fixture: the mirror asked for once");
                check(p.mstate == Pool::MIRROR_WANTED && mirror_wanted.size() == 1 && mirror_wanted[0] == &p && !cap_publishes,
                      "a grown import over a mirror whose own could not be made now is not wanted: it would stay in system memory");
            } else {
                check(mirrors_made == 1 && p.mstate == Pool::MIRROR_ON && mirror_wanted.empty() && cap_publishes == 1,
                      "at a binding, a grown import over a mirror did not get its own at once (or the mirrored ranges were not "
                      "published for the submit's capture)");
            }
        }
    }
#if __has_include("gpu/vk/import_grow.h")
    if (want("grow") || want("grow-off")) {   // import_in_background, a read binding across an import's end into the next chunk
        // Sent grown over the import, [base, base + 2 chunks); refused, and left to the synchronous path, over one with a
        // mirror, one written in place by a submission not done yet, one the GPU wrote past its copy, or past 64 MB, or with
        // RX_VK_ASYNC_GROW=0. To a range held after the driver refused it: served its copy, nothing sent. A binding next to no
        // import: sent as before
        const bool off = want("grow-off");
        if (off) grow_env = 0;
        using W = import_grow::Why;
        const auto refused = [](W w) { return st_bg_grow_refused[(int)w]; };
        // (an import [base, top), a read binding across its end. import_span stays reset()'s 0, RX_VK_IMPORT_SPAN_MB=0: the
        // synchronous plan's span is no cap on growth)
        const auto send = [](uint64_t top, auto&& before) {
            reset();
            import_holds = {};
            put(base, top);
            before(imported.find(base)->second);
            return import_in_background(top - 64, 128);
        };
        const auto nothing = [](Pool&) {};
        const uint64_t one = base + chunk_bytes;
        if (off) {
            check(!send(one, nothing) && bg_queue.empty() && refused(W::kOff) == 1,
                  "with RX_VK_ASYNC_GROW=0 a binding next to an import was sent to the background");
        } else {
            check(send(one, nothing) && bg_queue.size() == 1 && bg_queue[0].first == base &&
                      bg_queue[0].second == base + 2 * chunk_bytes && bg_inflight.count(base) && st_bg_grow_sent == 1,
                  "a binding across an import's end was not sent grown over it");
            // (with a mirror, made or wanted: sent grown, as over one with none. The drain takes it in where it can make the
            // new pool's mirror: takein-mirrored)
            check(send(one, [](Pool& p) { p.mstate = Pool::MIRROR_ON; }) && bg_queue.size() == 1 &&
                      bg_queue[0].second == base + 2 * chunk_bytes,
                  "a binding next to an import with a mirror was not sent grown over it");
            check(send(one, [](Pool& p) { p.mstate = Pool::MIRROR_WANTED; }) && bg_queue.size() == 1,
                  "a binding next to an import whose mirror is wanted was not sent grown over it");
            // (with a mirror whose new one would not fit: not sent, left to the synchronous path. Sent, the drain would drop it
            // and the next binding there send it again, an import in the driver each time (the cold review of the L1 fix on
            // #3412). Twice: neither sends)
            for (int k = 0; k < 2; k++)
                check(!send(one, [](Pool& p) { p.mstate = Pool::MIRROR_ON, mirror_room = false; }) && bg_queue.empty() &&
                          bg_inflight.empty() && refused(W::kNoRoom) == k + 1,
                      "a binding next to an import with a mirror whose new one would not fit was sent: the drain drops it, and "
                      "the next binding sends it again");
            check(!send(one, [](Pool& p) { set_direct_write(p, mem_rec_value); }) && bg_queue.empty() &&
                      refused(W::kWriting) == 1,
                  "a binding next to an import the GPU writes in place, in a submission not done, was sent: its copy reads guest "
                  "memory before that write");
            check(send(one, [](Pool& p) { set_direct_write(p, mem_completed); }) && bg_queue.size() == 1,
                  "a binding next to an import written in place by a submission the GPU is past was refused");
            check(!send(one, [](Pool& p) { p.gpu_only = true; }) && refused(W::kGpuOnly) == 1,
                  "a binding next to an import with GPU-only bytes was sent");
            check(send(one, [](Pool&) { import_holds.deny_for(base, base + 2 * chunk_bytes, import_now_ms()); }) &&
                      bg_queue.empty() && bg_inflight.empty() && refused(W::kHeld) == 1,
                  "a binding grown to a range the driver refused not long ago was sent (the background's import is held at "
                  "once), or not served its copy (the synchronous path's plan is the same range, held: it binds nothing)");
            // (the same over a mirror whose new one would not fit: held first, its copy served, nothing sent; the cold review of
            // 30764c4be on #3412)
            check(send(one, [](Pool& p) {
                      p.mstate = Pool::MIRROR_ON, mirror_room = false;
                      import_holds.deny_for(base, base + 2 * chunk_bytes, import_now_ms());
                  }) && bg_queue.empty() && bg_inflight.empty() && refused(W::kHeld) == 2,
                  "a held range over a mirror with no room was left to the synchronous path, which holds the same range: the "
                  "binding got nothing, where its copy could be served");
            check(!send(base + 4 * chunk_bytes, nothing) && bg_queue.empty() && refused(W::kTooLarge) == 1,
                  "a binding across a 64 MB import's end was sent grown to 80 MB: the background holds the import gate for it");
            reset();   // (next to no import, span 0: the binding's chunk, as before growth)
            const int64_t grown = st_bg_grow_sent;
            check(import_in_background(base + 5 * chunk_bytes + 16, 64) && bg_queue.size() == 1 &&
                      bg_queue[0].first == base + 5 * chunk_bytes && bg_queue[0].second == base + 6 * chunk_bytes &&
                      st_bg_grow_sent == grown,
                  "a binding next to no import was not sent as its chunk");
        }
    }
    if (want("takein-off-start")) {   // RX_VK_ASYNC_GROW=0: the import at its own start is still taken in, as before growth
        grow_env = 0;
        reset();
        put(base, base + chunk_bytes);
        Pool b;
        check(import_pool(base, base + 2 * chunk_bytes, b), "fixture background import");
        b.prefetched = true;
        bg_ready.push_back({b.lo, b});
        bg_drain();
        check(imported.size() == 1 && imported.begin()->second.hi == base + 2 * chunk_bytes && retired_pools.size() == 1,
              "with RX_VK_ASYNC_GROW=0 a background import did not take in the smaller one at its own start");
        reach_counts_the_table();
    }
#endif
    if (want("merge-epoch")) {   // pool_lookup's merge of two imports a binding crosses keeps what is known of their writes in place
        // (direct_write_epoch is mirror_make's guard: a pool written in place this part gets no mirror made from guest memory
        // before that write lands; the merged pool keeps it, as the pool written kept it)
        reset();
        put(base, base + chunk_bytes);
        put(base + chunk_bytes, base + 2 * chunk_bytes);
        Pool& written = imported.find(base + chunk_bytes)->second;
        written.direct_write_epoch = mirror_epoch;
        set_direct_write(written, 4);
        Pool* both = pool_lookup(base + chunk_bytes - 64, 128);
        check(both && both->lo == base && both->hi == base + 2 * chunk_bytes && imported.size() == 1, "the binding's merge");
        check(both && both->direct_write_epoch == mirror_epoch,
              "pool_lookup's merge forgot a write in place this part: mirror_make would make the merged pool's mirror from guest "
              "memory that write has yet to reach");
        check(both && direct_write(*both) == 4, "pool_lookup's merge forgot the GPU's write in place in a pool it took in");
    }
    if (want("background")) {   // A read binding inside A is covered: nothing goes to the background importer
        large_over_small();
        check(!import_in_background(base + 3 * GiB, 4096) && bg_queue.empty() && !bg_starts,
              "import_in_background sent an import for bytes a live import above 1 GiB holds");
    }
    if (want("prefetch")) {   // RX_VK_PREFETCH_CHUNKS=1: the chunk just above A is imported, and its neighbour below, inside A, is not sent
        reset();
        prefetch_on = true;
        put(base + GiB, base + GiB + chunk_bytes);
        put(base, base + 4 * GiB);
        reach_counts_the_table();
        Pool* d = pool_lookup(base + 4 * GiB + 64, 64);
        check(d && d->lo == base + 4 * GiB && d->hi == base + 4 * GiB + chunk_bytes && overlapping_imports == 1,
              "the chunk above the 4 GiB import, imported on its own");
        check(bg_queue.size() == 1 && bg_queue[0].first == base + 4 * GiB + chunk_bytes && st_prefetch_sent == 1,
              "prefetch_chunks sent a chunk a live import above 1 GiB holds");
        reach_counts_the_table();
    }
    if (want("retire")) {   // Retirement takes the span out: the bound comes back down once the large import leaves
        large_over_small();
        retire_pool(imported.find(base));
        reach_counts_the_table();
        check(imported.size() == 1, "fixture: A retired");
#if HAVE_REACH
        check(live_reach.bound() == 32 * MiB, "the reach of the table did not shrink to the 16 MiB chunk left");
#endif
        // Disjoint chunks again: a lookup two chunks above C stops at C (its own reach) and imports its chunk
        Pool* far = pool_lookup(base + GiB + 2 * chunk_bytes, 4096);
        check(far && far->lo == base + GiB + 2 * chunk_bytes && imported.size() == 2, "a disjoint chunk after the large import left");
        reach_counts_the_table();
    }
#if HAVE_REACH
    if (want("header")) {   // The header alone: classes, bound, the stop rule, removal of what was never added
        import_reach::Reach r;
        check(r.bound() == 1 && import_reach::beyond(r, 0, 1), "an empty table reaches nothing");
        r.add(4096); r.add(16 * MiB); r.add(41747087360ull);   // (a 38.9 GiB import: one device's max_import_size)
        check(r.bound() == 64 * GiB, "the bound of a 41,747,087,360-byte import is 64 GiB");
        check(!import_reach::beyond(r, base, base + 41747087360ull) && import_reach::beyond(r, base, base + 64 * GiB),
              "the stop rule at the largest import's end");
        check(!import_reach::beyond(r, base + 8, base), "an address below the start is never beyond");
        r.remove(41747087360ull);
        check(r.bound() == 32 * MiB, "the bound after the largest import left");
        r.remove(3 * GiB);   // (never added: ignored)
        check(r.bound() == 32 * MiB, "removing a span never added lowered the bound");
        r.add(UINT64_MAX);
        check(r.bound() == UINT64_MAX && !import_reach::beyond(r, 0, UINT64_MAX - 1), "a span of class 64: the scan never stops early");
    }
#endif
    std::printf("PASS %s: %u import-reach checks\n", only ? only : "all", checks);
}
} // namespace mkwvk
int main(int argc, char** argv) { mkwvk::run(argc > 1 ? argv[1] : nullptr); }
