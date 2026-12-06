// The imports' table read by several Direct contexts while another thread retires, evicts, drops and imports again:
// vk_memory.cpp's own pool_of, imported_add/imported_take, gpu_buffer_bind (its memos and its path without the lock),
// retire_pool, retired_import_drop, import_evict and the reaps of dead_imports and evicted_pools, cut out by
// tests/test_import_buffer_binding.py into import_threads_types.inc and import_threads_actual.inc. The grace epoch is the real
// gpu/vk/vk_direct_ctx.cpp. An import here is a stand-in: a buffer id in a registry that knows its guest range and whether it
// was destroyed; the GPU is always past everything (mem_completed), so only the grace epoch keeps an import alive.
// Cases, one a process:
// - bind_while_retiring: 3 threads, each in its own Direct context and an op around each 8 bindings, bind random ranges of 16
//   game pools while a fourth retires, evicts, drops and reaps them (the binders import them again): every binding is a live
//   buffer whose guest start plus the offset is the address asked, until the op ends.
// - retired_import_outlives_inflight_op: an op holds two bindings; another thread retires one pool and drops its import, evicts
//   the other and reaps: neither buffer nor the evicted Pool goes before the op ends, and no lookup memo still names the evicted
//   Pool; after the op, both go, and the next binding of those addresses is a new import.
// - mirror_epoch_moves_mid_bind: the path without the lock compares a mirror's sync with submission E and the next one begins
//   before it remembers the binding: the same binding in E + 1 syncs the mirror again, no memo hands out E's.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "vk_direct_ctx.h"
#include "import_reach.h"

using VkBuffer = uint64_t;
using VkDeviceMemory = uint64_t;
using VkDeviceAddress = uint64_t;
using VmaAllocation = void*;
struct VkMemoryRequirements { uint64_t size, alignment; uint32_t memoryTypeBits; };   // (Pool::shadow_req)
constexpr VkBuffer VK_NULL_HANDLE = 0;
#include "settings_stand_in.h"   // (settings_start(): the mirrors' heat cap, Pool::heat_of)

namespace mkwvk {
void logf(const char*, ...) {}   // (vk_direct_ctx.cpp's, and the cut code's)

#include "import_threads_types.inc"

// ---- the registry of stand-in imports: a buffer's guest range, made under pools_mu, destroyed by the reaps ----
constexpr uint64_t kMaxIds = 1u << 20;
struct Made {
    std::atomic<uint64_t> lo{0}, hi{0};
    std::atomic<int> state{0};   // (0: never made, 1: live, 2: destroyed)
};
Made* made = new Made[kMaxIds];
std::atomic<uint64_t> next_id{1};
std::atomic<int> failures{0};
std::mutex fail_mu;
std::string first_failure;
void fail(const std::string& why) {
    if (failures.fetch_add(1) == 0) {
        std::lock_guard lk(fail_mu);
        first_failure = why;
    }
}
void destroy(uint64_t id, const char* what) {
    if (!id || id >= kMaxIds) return fail(std::string(what) + ": not an id made here");
    int live = 1;
    if (!made[id].state.compare_exchange_strong(live, 2)) fail(std::string(what) + ": destroyed twice or never made");
}

// ---- the stand-ins the cut code calls ----
struct Device { int device = 0; } dev;
void destroy_import_buffer(VkBuffer b) { destroy(b, "import buffer"); }
void vkFreeMemory(int, VkDeviceMemory m, const void*) { destroy(m, "import memory"); }
std::mutex pools_mu;
std::atomic<uint64_t> pools_gen{1};
std::atomic<uint64_t> guest_pools_gen{1};
std::atomic<uint64_t> mem_completed{0};
std::atomic<uint64_t> g_bind_stamp_fast{1};
std::map<uint64_t, Pool> imported;
import_reach::Reach live_reach;
Pool* pool_cache[4096];
std::deque<std::map<uint64_t, Pool>::node_type> retired_pools, evicted_pools;
std::deque<DeadImport> dead_imports;
uint64_t dead_import_bytes = 0, evicted_import_bytes = 0;
uint64_t st_retired_imports_freed = 0, st_retired_import_bytes_freed = 0;
uint64_t mirror_epoch = 3;
std::vector<Pool*> mirror_wanted, sparse_wanted;
std::unordered_map<uint64_t, std::pair<int64_t, int>> direct_by_pool;
std::unordered_map<uint64_t, uint64_t> direct_bytes_by_pool;
int64_t st_async_copies = 0, st_sparse_past = 0, st_sparse_in_place = 0;
thread_local void* tl_span_out = nullptr;
struct MemCtx { LastPool last_pool; };   // (vk_memory.cpp's, its pool_of memo alone)
TLS_OBJECT(mcx, MemCtx)
struct MemStream { uint64_t mem_rec_value = 0; bool mirror_upload = false; std::vector<WriteBack> writebacks; };
STREAM_OBJECT(mstream, MemStream)
bool mirrors = false;   // (off: imports alone, a binding is the pool's own buffer; mirror_epoch_moves_mid_bind turns them on)
bool mirror_on() { return mirrors; }
bool span_fast = true;   // (RX_VK_DESC_SPAN_FAST; off where a case needs the path without the lock behind the bind memo)
bool desc_span_fast_on() { return span_fast; }
void texture_gpu_wrote(uint64_t, uint64_t) {}
bool wb_leave_out(uint64_t, uint64_t, std::vector<std::pair<uint64_t, uint64_t>>&) { return false; }
bool wb_skips_log() { return false; }
void wb_skip_note(uint64_t, uint64_t) {}
void maybe_populate_read_span(Pool&, uint64_t, uint64_t, uint64_t, VkBuffer, const MemStream&, bool = false, uint64_t = 0, uint64_t = 0) {}
void note_in_place_read(bool = false) {}
void note_direct_write(Pool&, uint64_t, uint64_t, uint64_t) {}
void shadow_forget(Pool&, uint64_t, uint64_t) {}
void shadow_free(Pool&) {}
void guest_pages_set(uint64_t, uint64_t, uint64_t) {}
int64_t import_now_ms() { return 1000; }
// (asked after the lock-free path compared the mirror's sync with the submission: the next submission begins here when
// epoch_hook is set, as memory_begin_submission on another thread would)
bool epoch_hook = false;
bool sparse_has(const Pool&, uint64_t, uint64_t) {
    if (epoch_hook) epoch_hook = false, mirror_epoch++;
    return true;
}
bool sparse_none(const Pool&, uint64_t, uint64_t) { return false; }
bool sparse_gaps_outside_pools(const Pool&, uint64_t, uint64_t) { return false; }
void sparse_touch(Pool&, uint64_t, uint64_t) {}
void sparse_want(Pool&, uint64_t, uint64_t) {}
bool mirror_make(Pool&) { return false; }
int syncs = 0;
void mirror_sync(Pool& p) { syncs++, p.synced_epoch = mirror_epoch; }
void publish_cap_ranges() {}
bool import_in_background(uint64_t, uint64_t) { return false; }
BufferRef stream_copy(const uint8_t*, uint64_t) { return {}; }
struct Host {
    const uint8_t* (*gpu_ptr)(uint64_t, uint64_t*);
    uint64_t (*gpu_guest)(uint64_t);
};
Host* host = nullptr;   // (addresses below 1 TB only: the host is never asked)

std::map<uint64_t, Pool>::iterator imported_add(const Pool& p);   // (the cut code's, below)
// ---- the game's pools, and pool_lookup: an import of the whole game pool holding the range (pools_mu held) ----
constexpr int kGamePools = 16;
constexpr uint64_t kGameBase = 0x10000000, kGameStride = 0x200000, kGameSize = 0x100000;
uint64_t game_lo(int i) { return kGameBase + (uint64_t)i * kGameStride; }
Pool* pool_lookup(uint64_t guest, uint64_t size) {
    if (guest < kGameBase) return nullptr;
    const uint64_t i = (guest - kGameBase) / kGameStride;
    if (i >= (uint64_t)kGamePools || guest + size > game_lo((int)i) + kGameSize) return nullptr;
    if (auto it = imported.find(game_lo((int)i)); it != imported.end()) return &it->second;
    const uint64_t b = next_id.fetch_add(2);
    if (b + 1 >= kMaxIds) {
        fail("out of stand-in ids");
        return nullptr;
    }
    Pool p;
    p.lo = game_lo((int)i), p.hi = p.lo + kGameSize;
    p.buffer = b, p.memory = b + 1, p.address = 0x7000000000ull + p.lo;
    for (uint64_t id : {b, b + 1}) {
        made[id].lo.store(p.lo), made[id].hi.store(p.hi);
        made[id].state.store(1);
    }
    return &imported_add(p)->second;
}

#include "import_threads_actual.inc"

/// One binding checked inside the caller's op: a live buffer that maps the guest address asked
void bind_checked(uint64_t guest, uint64_t size) {
    const BufferRef r = gpu_buffer_bind(guest, size, false);
    if (!r.buffer || r.buffer >= kMaxIds) return fail("a binding inside a game pool came back empty: " + std::to_string(guest));
    const Made& m = made[r.buffer];
    if (m.state.load() != 1) return fail("a binding's buffer was destroyed while the op that bound it went on");
    if (m.lo.load() + r.offset != guest || r.offset + size > m.hi.load() - m.lo.load())
        return fail("a binding's buffer and offset do not map the guest address asked");
}

int bind_while_retiring() {
    std::atomic<bool> stop{false};
    std::vector<std::thread> binders;
    std::atomic<uint64_t> binds{0};
    for (int t = 0; t < 3; t++)
        binders.emplace_back([&, t] {
            DirectCtx* c = ctx_new();
            {
                CtxBind bound(*c);
                std::mt19937_64 rng(77 + t);
                while (!stop.load(std::memory_order_relaxed) && !failures.load()) {
                    CtxOp op(*c);
                    for (int k = 0; k < 8; k++) {
                        const int i = (int)(rng() % kGamePools);
                        const uint64_t off = (rng() % (kGameSize / 256)) * 256;
                        const uint64_t size = 16 + rng() % std::min<uint64_t>(4096, kGameSize - off - 16);
                        bind_checked(game_lo(i) + off, size);
                    }
                    binds += 8;
                }
            }
            ctx_free(c);
        });
    std::thread retirer([&] {
        std::mt19937_64 rng(5);
        mem_completed = UINT64_MAX / 2;   // (the GPU past everything: only the grace epoch keeps an import)
        for (int round = 0; round < 20000 && !failures.load(); round++) {
            {
                std::lock_guard lk(pools_mu);
                const auto it = imported.find(game_lo((int)(rng() % kGamePools)));
                if (it != imported.end()) {
                    if (rng() & 1) retire_pool(it);
                    else import_evict(it, 1);
                }
                for (auto& nh : retired_pools)
                    if (nh.mapped().memory) retired_import_drop(nh.mapped(), 1);
                dead_imports_reap();
                evicted_pools_reap();
            }
            if (round % 64 == 0) std::this_thread::yield();
        }
        stop = true;
    });
    retirer.join();
    for (std::thread& b : binders) b.join();
    {   // (every op over: whatever was taken out goes now, once)
        std::lock_guard lk(pools_mu);
        dead_imports_reap();
        evicted_pools_reap();
        if (!dead_imports.empty() || !evicted_pools.empty()) fail("taken out, and kept after every op ended");
    }
    if (failures.load()) {
        std::printf("FAIL bind_while_retiring: %s (%d failures, %llu bindings)\n", first_failure.c_str(), failures.load(),
                    (unsigned long long)binds.load());
        return 1;
    }
    std::printf("PASS bind_while_retiring: %llu bindings, %zu pools retired\n", (unsigned long long)binds.load(), retired_pools.size());
    return 0;
}

int retired_import_outlives_inflight_op() {
    const uint64_t a = game_lo(2) + 0x100, b = game_lo(5) + 0x2000;
    DirectCtx* c = ctx_new();
    BufferRef ra{}, rb{};
    {
        CtxBind bound(*c);
        {
            CtxOp op(*c);
            ra = gpu_buffer_bind(a, 64, false), rb = gpu_buffer_bind(b, 4096, false);
            if (!ra.buffer || !rb.buffer) fail("the bindings came back empty");
            std::thread([&] {   // (another thread: b's pool evicted, a's retired and its import dropped, both reaped)
                std::lock_guard lk(pools_mu);
                mem_completed = UINT64_MAX / 2;
                import_evict(imported.find(game_lo(5)), 1);   // (first: retire_pool empties the whole memo)
                if (std::count(std::begin(pool_cache), std::end(pool_cache), &evicted_pools.back().mapped()))
                    fail("the lookups' shared memo (pool_cache) still holds an evicted pool, whose node the reap frees");
                retire_pool(imported.find(game_lo(2)));
                retired_import_drop(retired_pools.back().mapped(), 1);
                dead_imports_reap();
                evicted_pools_reap();
            }).join();
            if (made[ra.buffer].state.load() != 1 || made[ra.buffer + 1].state.load() != 1)
                fail("a retired pool's import was freed while an op that bound it went on");
            if (made[rb.buffer].state.load() != 1 || evicted_pools.size() != 1 || evicted_pools.front().mapped().buffer != rb.buffer)
                fail("an evicted pool was freed while an op that bound it went on");
        }
        std::thread([&] {   // (the op over: the next reaps free both)
            std::lock_guard lk(pools_mu);
            dead_imports_reap();
            evicted_pools_reap();
        }).join();
        if (made[ra.buffer].state.load() != 2 || made[ra.buffer + 1].state.load() != 2 || made[rb.buffer].state.load() != 2 ||
            !evicted_pools.empty() || !dead_imports.empty())
            fail("taken out, and not freed once the op ended");
        CtxOp op(*c);   // (the context's memos: the pools left the table, so these are new imports)
        const BufferRef na = gpu_buffer_bind(a, 64, false), nb = gpu_buffer_bind(b, 4096, false);
        if (!na.buffer || na.buffer == ra.buffer || made[na.buffer].state.load() != 1 || !nb.buffer || nb.buffer == rb.buffer ||
            made[nb.buffer].state.load() != 1)
            fail("a binding after the pools left the table came from a memo of the old import");
    }
    ctx_free(c);
    if (failures.load()) {
        std::printf("FAIL retired_import_outlives_inflight_op: %s\n", first_failure.c_str());
        return 1;
    }
    std::printf("PASS retired_import_outlives_inflight_op\n");
    return 0;
}

/// The lock-free path compared a mirror's sync with submission E, then the next submission began before it remembered the
/// binding: what it remembers holds for E only, so the same binding in E + 1 syncs the mirror again instead of a memo handing
/// out the mirror as it was synced for E
int mirror_epoch_moves_mid_bind() {
    const uint64_t a = game_lo(3) + 0x40;
    mstream().mirror_upload = true;
    span_fast = false;   // (else the span memo serves the third binding before the path without the lock)
    BufferRef r = gpu_buffer_bind(a, 64, false);   // (imported; no mirror yet)
    {
        std::lock_guard lk(pools_mu);   // (its mirror made, as mirror_make does: pools_gen moves)
        Pool& p = imported.find(game_lo(3))->second;
        p.mstate = Pool::MIRROR_ON, p.mirror = next_id.fetch_add(1), p.synced_epoch = mirror_epoch;
        mirrors = true;
        pools_gen.fetch_add(1);
    }
    r = gpu_buffer_bind(a, 32, false);   // (under the lock: the mirror, and the context's lock-free memo of the pool)
    Pool& p = imported.find(game_lo(3))->second;
    if (r.buffer != p.mirror) fail("a mirrored pool's binding is not its mirror");
    epoch_hook = true;
    r = gpu_buffer_bind(a, 128, false);   // (lock-free: its sync matched E, then E + 1 began)
    if (r.buffer != p.mirror || epoch_hook) fail("the binding did not take the path without the lock");
    const int before = syncs;
    r = gpu_buffer_bind(a, 128, false);   // (the same binding in E + 1)
    if (syncs != before + 1 || p.synced_epoch != mirror_epoch)
        fail("a binding remembered for one submission was handed out in the next one without its mirror's sync");
    if (failures.load()) {
        std::printf("FAIL mirror_epoch_moves_mid_bind: %s\n", first_failure.c_str());
        return 1;
    }
    std::printf("PASS mirror_epoch_moves_mid_bind\n");
    return 0;
}

} // namespace mkwvk

int main(int argc, char** argv) {
    const std::string mode = argc == 2 ? argv[1] : "";
    if (mode == "bind_while_retiring") return mkwvk::bind_while_retiring();
    if (mode == "retired_import_outlives_inflight_op") return mkwvk::retired_import_outlives_inflight_op();
    if (mode == "mirror_epoch_moves_mid_bind") return mkwvk::mirror_epoch_moves_mid_bind();
    std::printf("unknown case %s\n", mode.c_str());
    return 2;
}
