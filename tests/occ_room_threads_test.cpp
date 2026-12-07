// tests/test_occ_room_threads.py's multi-threaded test for gpu/vk/vk_replay.cpp's occlusion query ring.
// Compiles the real occlusion ring cut from vk_replay.cpp (OCC_RING_INC) against atomic stub pool/timeline.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#define CHECK(ok)                                                                        \
    do {                                                                                 \
        if (!(ok)) {                                                                     \
            std::fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #ok);          \
            std::_Exit(1);                                                               \
        }                                                                                \
    } while (0)

typedef struct VkQueryPool_T* VkQueryPool;
typedef struct VkCommandBuffer_T* VkCommandBuffer;
typedef int VkResult;
typedef struct VkDevice_T* VkDevice;
typedef struct VkBuffer_T* VkBuffer;
typedef struct VmaAllocation_T* VmaAllocation;
#define VK_NULL_HANDLE nullptr
#define VK_SUCCESS 0
#define VK_NOT_READY 1
#define VK_QUERY_RESULT_64_BIT 1
#define VK_QUERY_RESULT_WITH_AVAILABILITY_BIT 4
#define VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 1000314000
#define VK_STRUCTURE_TYPE_DEPENDENCY_INFO 1000314003
#define VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT 0x1000ull
#define VK_PIPELINE_STAGE_2_HOST_BIT 0x4000ull
#define VK_ACCESS_2_TRANSFER_WRITE_BIT 0x1000ull
#define VK_ACCESS_2_HOST_READ_BIT 0x2000ull

struct VkMemoryBarrier2 {
    int sType;
    const void* pNext = nullptr;
    uint64_t srcStageMask = 0, srcAccessMask = 0, dstStageMask = 0, dstAccessMask = 0;
};
struct VkDependencyInfo {
    int sType;
    const void* pNext = nullptr;
    int dependencyFlags = 0;
    uint32_t memoryBarrierCount = 0;
    const VkMemoryBarrier2* pMemoryBarriers = nullptr;
};

struct {
    VkDevice device = nullptr;
    bool occlusion_precise = true;
    struct {
        bool occ_copy = false;
    } policy;
} dev;

struct NvnState {
    bool render_enabled = true, raster_discard = false;
    uint64_t occ_next = 0, occ_first = 0, occ_limit = 0;
    bool occ_on = false, occ_overflow = false, occ_color = false;
    struct {
        uint32_t mask = 0;
    } chmask;
};

struct DrawArgs {
    VkQueryPool occ_pool = VK_NULL_HANDLE;
    uint32_t occ_query = 0;
};

static void logf(const char*, ...) {}
static bool env_on(const char*) { return false; }
static bool occ_queries_on() { return true; }
static void occ_draw_counts(uint64_t out[3]) { out[0] = out[1] = out[2] = 0; }

static std::atomic<uint64_t> done_value{0};
static uint64_t rec_part_next = 0;
static uint64_t completed() { return done_value.load(std::memory_order_acquire); }

struct {
    bool gpu_read(uint64_t, void* d, size_t n) {
        std::memset(d, 0, n);
        return true;
    }
} host_obj, *host = &host_obj;

static int guest_cpu_write(uint64_t, const void*, uint64_t) { return 0; }

// Atomic occupancy bitmap & per-query submission tracking over the 64K ring.
// A query bit stays 1 from reservation until vkResetQueryPool finishes resetting it.
static constexpr uint64_t kRingSize = 1ull << 16;
static std::array<std::atomic<uint8_t>, kRingSize> live_bitmap{};
static std::array<std::atomic<uint64_t>, kRingSize> sent_in{};
static std::atomic<uint64_t> reset_calls{0};
static std::atomic<uint64_t> reset_queries{0};

static void vkResetQueryPool(VkDevice, VkQueryPool, uint32_t first, uint32_t n) {
    const uint64_t done = done_value.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < n; i++) {
        const uint64_t v = sent_in[first + i].load(std::memory_order_acquire);
        if (v > done) {
            std::fprintf(stderr, "FAIL: query %u reset while submission %llu > done %llu\n", first + i,
                         (unsigned long long)v, (unsigned long long)done);
            std::_Exit(1);
        }
    }
    // Widen the race window before marking queries reset/available for reuse.
    std::this_thread::yield();
    for (uint32_t i = 0; i < n; i++) {
        sent_in[first + i].store(0, std::memory_order_release);
        live_bitmap[first + i].store(0, std::memory_order_release);
    }
    reset_calls.fetch_add(1, std::memory_order_relaxed);
    reset_queries.fetch_add(n, std::memory_order_relaxed);
}

static VkResult vkGetQueryPoolResults(VkDevice, VkQueryPool, uint32_t, uint32_t n, size_t, void* data, uint64_t stride, int) {
    for (uint32_t i = 0; i < n; i++) {
        uint64_t* w = (uint64_t*)((char*)data + i * stride);
        w[0] = 0;
        w[1] = 1;
    }
    return VK_SUCCESS;
}

static void vkCmdCopyQueryPoolResults(VkCommandBuffer, VkQueryPool, uint32_t, uint32_t, VkBuffer, uint64_t, uint64_t, int) {}
static void vkCmdPipelineBarrier2(VkCommandBuffer, const VkDependencyInfo*) {}

#define STREAM_OBJECT(name, ...)                     \
    __VA_ARGS__& name() {                            \
        static thread_local __VA_ARGS__ object;      \
        return object;                               \
    }

static void state_gens_fresh(NvnState&, uint64_t*) {}

#include OCC_RING_INC

static void clear_pool_state() {
    for (uint64_t i = 0; i < kOccPool; i++) {
        live_bitmap[i].store(0, std::memory_order_relaxed);
        sent_in[i].store(0, std::memory_order_relaxed);
    }
    occ_freeing.clear();
    occ_live.clear();
    occ_resetting.clear();
    occ_next_all = 0;
    occ_seq.store(0, std::memory_order_relaxed);
    done_value.store(0, std::memory_order_relaxed);
    reset_calls.store(0, std::memory_order_relaxed);
    reset_queries.store(0, std::memory_order_relaxed);
}

static void case_ranges_never_overlap() {
    clear_pool_state();
    occ_pool = (VkQueryPool)1;

    constexpr int kWorkers = 6;
    constexpr int kIters = 400;
    std::atomic<int> workers_done{0};
    std::atomic<uint64_t> next_val{1};
    std::atomic<uint64_t> total_reserved{0};
    std::atomic<uint64_t> total_used{0};
    std::atomic<uint64_t> max_seq{0};

    std::thread reaper([&] {
        while (workers_done.load(std::memory_order_acquire) < kWorkers) {
            const uint64_t target = next_val.load(std::memory_order_acquire);
            uint64_t cur = done_value.load(std::memory_order_relaxed);
            if (cur < target) done_value.store(target, std::memory_order_release);
            occ_collect();
            std::this_thread::yield();
        }
        done_value.store(next_val.load(std::memory_order_acquire) + 1000, std::memory_order_release);
        for (int i = 0; i < 64; i++) occ_collect();
    });

    std::vector<std::thread> workers;
    for (int t = 0; t < kWorkers; t++) {
        workers.emplace_back([&, t] {
            uint64_t prev_seq = 0;
            for (int iter = 0; iter < kIters; iter++) {
                // Mix full kOccBuffer reservations with smaller chunks so wrap-arounds and shrinks both get exercised.
                const uint64_t chunk = (iter % 3 == 0) ? kOccBuffer : ((iter + t) % 4 == 0 ? 1024 : 512);
                OccRange r{};
                for (int spin = 0; spin < 200000; spin++) {
                    r = occ_reserve(chunk);
                    if (r.limit > r.first) break;
                    if (spin > 1000) std::this_thread::sleep_for(std::chrono::microseconds(50));
                    else std::this_thread::yield();
                }
                CHECK(r.limit > r.first && r.limit - r.first == chunk);

                const uint64_t val = next_val.fetch_add(1, std::memory_order_acq_rel);
                for (uint64_t q = r.first; q < r.limit; q++) {
                    const uint64_t idx = q % kOccPool;
                    const uint8_t prev = live_bitmap[idx].exchange(1, std::memory_order_acq_rel);
                    if (prev != 0) {
                        std::fprintf(stderr, "FAIL: thread %d overlap/unreset query %llu (idx %llu)\n", t,
                                     (unsigned long long)q, (unsigned long long)idx);
                        std::_Exit(1);
                    }
                    CHECK(sent_in[idx].load(std::memory_order_acquire) == 0);
                }

                // Use either the full chunk or a partial prefix, exercising shrink/retire.
                const uint64_t used = (iter % 5 == 0) ? (chunk / 2) : chunk;
                for (uint64_t q = r.first; q < r.first + used; q++) {
                    sent_in[q % kOccPool].store(val, std::memory_order_release);
                }
                // Unused tail queries were never sent to GPU; release their bitmap bits before shrinking.
                for (uint64_t q = r.first + used; q < r.limit; q++) {
                    live_bitmap[q % kOccPool].store(0, std::memory_order_release);
                }

                // Also stress occ_slot_next concurrently across threads.
                const uint64_t seq = occ_slot_next(0x10000 + ((uint64_t)((t + iter) & 7) << 4));
                CHECK(seq > 0);
                if (iter == kIters - 1) prev_seq = seq;

                occ_release(r, used, val);
                total_reserved.fetch_add(chunk, std::memory_order_relaxed);
                total_used.fetch_add(used, std::memory_order_relaxed);
            }
            uint64_t cur_max = max_seq.load(std::memory_order_relaxed);
            while (prev_seq > cur_max && !max_seq.compare_exchange_weak(cur_max, prev_seq)) {}
            workers_done.fetch_add(1, std::memory_order_release);
        });
    }

    for (auto& w : workers) w.join();
    reaper.join();

    {
        std::lock_guard lk(occ_mu);
        CHECK(occ_live.empty());
        CHECK(occ_resetting.empty());
        CHECK(occ_freeing.empty());
    }
    for (uint64_t i = 0; i < kOccPool; i++) {
        CHECK(live_bitmap[i].load(std::memory_order_acquire) == 0);
        CHECK(sent_in[i].load(std::memory_order_acquire) == 0);
    }
    CHECK(reset_queries.load(std::memory_order_relaxed) == total_used.load(std::memory_order_relaxed));
    CHECK(occ_seq.load(std::memory_order_relaxed) >= (uint64_t)(kWorkers * kIters));
    std::printf("PASS: ranges_never_overlap (%llu queries reserved, %llu used and reset, %llu resets)\n",
                (unsigned long long)total_reserved.load(), (unsigned long long)total_used.load(),
                (unsigned long long)reset_calls.load());
    std::fflush(stdout);
}

static void case_begin_end_buffer_threads() {
    clear_pool_state();
    occ_pool = (VkQueryPool)1;

    constexpr int kWorkers = 6;
    constexpr int kIters = 250;
    std::atomic<int> workers_done{0};
    std::atomic<uint64_t> next_val{1};
    std::atomic<uint64_t> total_used{0};

    std::thread reaper([&] {
        while (workers_done.load(std::memory_order_acquire) < kWorkers) {
            done_value.store(next_val.load(std::memory_order_acquire), std::memory_order_release);
            occ_collect();
            std::this_thread::yield();
        }
        done_value.store(next_val.load(std::memory_order_acquire) + 1000, std::memory_order_release);
        for (int i = 0; i < 64; i++) occ_collect();
    });

    std::vector<std::thread> workers;
    for (int t = 0; t < kWorkers; t++) {
        workers.emplace_back([&, t] {
            for (int iter = 0; iter < kIters; iter++) {
                NvnState s;
                const uint64_t val = next_val.fetch_add(1, std::memory_order_acq_rel);
                for (int spin = 0; spin < 200000; spin++) {
                    occ_begin_buffer(s, val, UINT64_MAX);
                    if (s.occ_limit > s.occ_next) break;
                    occ_end_buffer(s);
                    if (spin > 1000) std::this_thread::sleep_for(std::chrono::microseconds(50));
                    else std::this_thread::yield();
                }
                CHECK(s.occ_limit > s.occ_next && s.occ_limit - s.occ_next == kOccBuffer);

                const uint64_t first = s.occ_next;
                const uint64_t limit = s.occ_limit;
                for (uint64_t q = first; q < limit; q++) {
                    const uint64_t idx = q % kOccPool;
                    if (live_bitmap[idx].exchange(1, std::memory_order_acq_rel) != 0) {
                        std::fprintf(stderr, "FAIL: begin_end overlap query %llu\n", (unsigned long long)q);
                        std::_Exit(1);
                    }
                    CHECK(sent_in[idx].load(std::memory_order_acquire) == 0);
                }

                occ_counter_reset(s, val);
                const int draws_n = 16 + ((t + iter) % 32);
                for (int d = 0; d < draws_n; d++) {
                    DrawArgs da;
                    occ_take(s, da);
                    CHECK(da.occ_pool == occ_pool);
                    sent_in[da.occ_query].store(val, std::memory_order_release);
                }
                const OccRun run = occ_close(s, true);
                CHECK(run.first == first && run.n == (uint64_t)draws_n);

                for (uint64_t q = s.occ_next; q < limit; q++) {
                    live_bitmap[q % kOccPool].store(0, std::memory_order_release);
                }
                {
                    std::lock_guard lk(occ_mu);
                    occ_freeing.push_back({run.first, run.n, std::max(val, occ_freeing.empty() ? 0 : occ_freeing.back().value)});
                }
                occ_end_buffer(s);
                total_used.fetch_add((uint64_t)draws_n, std::memory_order_relaxed);
            }
            workers_done.fetch_add(1, std::memory_order_release);
        });
    }

    for (auto& w : workers) w.join();
    reaper.join();

    {
        std::lock_guard lk(occ_mu);
        CHECK(occ_live.empty());
        CHECK(occ_resetting.empty());
        CHECK(occ_freeing.empty());
    }
    for (uint64_t i = 0; i < kOccPool; i++) {
        CHECK(live_bitmap[i].load(std::memory_order_acquire) == 0);
        CHECK(sent_in[i].load(std::memory_order_acquire) == 0);
    }
    CHECK(reset_queries.load(std::memory_order_relaxed) == total_used.load(std::memory_order_relaxed));
    std::printf("PASS: begin_end_buffer_threads (%llu queries used and reset)\n",
                (unsigned long long)total_used.load());
}

int main() {
    case_ranges_never_overlap();
    case_begin_end_buffer_threads();
    return 0;
}
