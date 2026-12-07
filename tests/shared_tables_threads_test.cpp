// tests/test_shared_tables_threads.py's fixture: vk_draw.cpp's smaller shared tables (the masked clears' pipelines and failures,
// the history blend's retired images), cut from the source, on threads. One case a process: argv[1].
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "vk_direct_ctx.h"

namespace {
const char* which = "";
}
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL: %s: line %d: %s\n", which, __LINE__, #c); std::exit(1); } } while (0)

struct VmaAllocation_T;
using VmaAllocation = VmaAllocation_T*;

namespace mkwvk {
template <class H> H handle(uint64_t v) { return reinterpret_cast<H>(uintptr_t(v)); }
struct { VkDevice device = handle<VkDevice>(0x1234); } dev;
void logf(const char*, ...) {}
uint64_t mix(uint64_t a, uint64_t b) { return (a ^ b) * 0x9e3779b97f4a7c15ull; }

// ---- the driver: every handle made is live until destroyed; a destroy of one not live is counted
std::mutex live_mu;
std::unordered_set<uint64_t> live;
std::atomic<uint64_t> next_handle{0x10000}, made_n{0}, destroyed_n{0}, bad_destroys{0}, layouts{0}, modules_live{0};
uint64_t make() {
    const uint64_t h = next_handle++;
    std::lock_guard lk(live_mu);
    live.insert(h);
    made_n++;
    return h;
}
void unmake(uint64_t h) {
    std::lock_guard lk(live_mu);
    if (!live.erase(h)) bad_destroys++;
    else destroyed_n++;
}
bool is_live(uint64_t h) {
    std::lock_guard lk(live_mu);
    return live.count(h) != 0;
}

// ---- the masked clears' stand-ins
struct Texture;
struct Targets {
    VkFormat color_format[8]{};
    VkFormat depth_format = VK_FORMAT_UNDEFINED;
    Texture* depth = nullptr;
    int n = 0;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
};
struct BuiltinSpv { const uint32_t* code; size_t size; };
const uint32_t spv_words[8] = {0x07230203, 0x10000, 0, 8, 0, 0, 0, 0};
const uint32_t* CLEAR_VERT_SPV = spv_words;
const uint32_t* CLEAR_U_FRAG_SPV = spv_words;
const uint32_t* CLEAR_I_FRAG_SPV = spv_words;
const uint32_t* CLEAR_F_FRAG_SPV = spv_words;
#define BUILTIN_SPV(words) (::mkwvk::BuiltinSpv{words, sizeof spv_words})
struct IntelDriverGate {   // (vk_draw.cpp's one-driver-call gate: nothing here)
    IntelDriverGate() {}
    ~IntelDriverGate() {}
};
bool depth_aspect(VkFormat) { return false; }
bool has_stencil(VkFormat) { return false; }
thread_local bool driver_refuses = false;   // (the pipeline of the key this thread asks for is not made)
VkResult vkCreatePipelineLayout(VkDevice, const VkPipelineLayoutCreateInfo*, const VkAllocationCallbacks*, VkPipelineLayout* out) {
    layouts++;
    *out = handle<VkPipelineLayout>(make());
    return VK_SUCCESS;
}
VkResult guarded_shader_module(const VkShaderModuleCreateInfo*, VkShaderModule* m) {
    modules_live++;
    *m = handle<VkShaderModule>(make());
    return VK_SUCCESS;
}
void vkDestroyShaderModule(VkDevice, VkShaderModule m, const VkAllocationCallbacks*) {
    modules_live--;
    unmake((uint64_t)(uintptr_t)m);
}
VkResult cached_graphics(const VkGraphicsPipelineCreateInfo*, VkPipeline* out) {
    if (driver_refuses) return *out = VK_NULL_HANDLE, VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *out = handle<VkPipeline>(make());
    return VK_SUCCESS;
}
void vkDestroyPipeline(VkDevice, VkPipeline p, const VkAllocationCallbacks*) { unmake((uint64_t)(uintptr_t)p); }

// ---- the history blend's retired images' stand-ins
void vkDestroyImageView(VkDevice, VkImageView v, const VkAllocationCallbacks*) { unmake((uint64_t)(uintptr_t)v); }
void destroy_image(VkImage image, VmaAllocation) { unmake((uint64_t)(uintptr_t)image); }

/* CLEARS */

/* MASKS */

// ---- the draw path's statistics: the totals draw_stats reads besides the ones cut below
std::atomic<int64_t> st_pipelines{0}, st_pipeline_us{0};
/* STATS */
}  // namespace mkwvk

using namespace mkwvk;

namespace {
/// 4 threads x 10,000 masked clears over 64 keys, the keys of index 7 never made by the driver: one pipeline a key, the same
/// on every thread; a pipeline made twice by two threads at once destroyed once, never the kept one; one layout; no module left
void clear_failures_threads() {
    constexpr int kThreads = 4, kCalls = 10000, kKeys = 64;
    std::vector<std::vector<VkPipeline>> got(kThreads, std::vector<VkPipeline>(kKeys, VK_NULL_HANDLE));
    std::atomic<bool> go{false};
    std::vector<std::thread> ts;
    for (int t = 0; t < kThreads; t++)
        ts.emplace_back([&, t] {
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            uint64_t x = 0x9e3779b97f4a7c15ull * (uint64_t)(t + 1);
            for (int i = 0; i < kCalls; i++) {
                x ^= x << 13, x ^= x >> 7, x ^= x << 17;
                const int k = (int)(x % kKeys);
                Targets at;
                at.n = 8;
                for (int c = 0; c < 8; c++) at.color_format[c] = VK_FORMAT_R8G8B8A8_UNORM;
                const int index = k % 8;
                driver_refuses = index == 7;
                const VkPipeline pl = clear_pipeline(at, index, (uint32_t)(k / 8) % 15 + 1, 0);
                if (index == 7) {
                    CHECK(!pl);
                    continue;
                }
                CHECK(pl && is_live((uint64_t)(uintptr_t)pl));
                CHECK(!got[t][k] || got[t][k] == pl);
                got[t][k] = pl;
            }
        });
    go.store(true, std::memory_order_release);
    for (auto& t : ts) t.join();
    CHECK(bad_destroys.load() == 0 && modules_live.load() == 0 && layouts.load() == 1);
    size_t kept = 0;
    for (int k = 0; k < kKeys; k++) {
        VkPipeline first = VK_NULL_HANDLE;
        for (int t = 0; t < kThreads; t++)
            if (got[t][k]) {
                if (!first) first = got[t][k];
                CHECK(got[t][k] == first);
            }
        kept += first != VK_NULL_HANDLE;
    }
    CHECK(clear_pipes.size() == kept && kept == kKeys - kKeys / 8);
    for (const auto& kv : clear_pipes) CHECK(is_live((uint64_t)(uintptr_t)kv.second));
    CHECK(clear_failures.size() == kKeys / 8);   // (the refused keys' tries, the made ones' gone)
    for (const auto& kv : clear_failures) CHECK(kv.second.tries >= 1);
}

/// 4 threads x 10,000 history images retired and reaped at once (the frame moving): each retired image and view destroyed
/// once, none lost, the last reap leaves none
void mask_old_threads() {
    constexpr int kThreads = 4, kCalls = 10000;
    std::atomic<uint64_t> frame{1000}, retired{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> ts;
    for (int t = 0; t < kThreads; t++)
        ts.emplace_back([&, t] {
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            for (int i = 0; i < kCalls; i++) {
                if ((i + t) % 3) {
                    VkImage image = handle<VkImage>(make());
                    VmaAllocation mem = nullptr;
                    VkImageView view = handle<VkImageView>(make());
                    mask_retire(image, mem, view, frame.load());
                    CHECK(!image && !view);
                    retired += 2;
                } else {
                    mask_reap(frame.fetch_add(1) + 1);
                }
            }
        });
    go.store(true, std::memory_order_release);
    for (auto& t : ts) t.join();
    mask_reap(frame.load() + 1000);
    CHECK(bad_destroys.load() == 0);
    CHECK(destroyed_n.load() == retired.load() && made_n.load() == retired.load());
    CHECK(mask_old.empty());
}

/// 2 threads x 2,000 recordings, each counting into its own context and flushed at its end, while a third reads the totals:
/// they only grow, and once every recording has ended they are the sums of both threads' counts
void draw_stats_threads() {
    constexpr int kThreads = 2, kRecordings = 2000;
    std::atomic<bool> go{false};
    std::atomic<int> left{kThreads};
    int64_t want[2][13] = {};
    std::vector<std::thread> ts;
    for (int t = 0; t < kThreads; t++)
        ts.emplace_back([&, t] {
            DirectCtx* c = ctx_new();   // (a drawing thread's own context: its counts are its own until flushed)
            {
                CtxBind bind(*c);
                while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
                int64_t* w = want[t];
                for (int r = 0; r < kRecordings; r++) {
                    DrawStats& st = dcx().stats;
                    const int draws = 1 + (r * 7 + t) % 50;
                    for (int d = 0; d < draws; d++) {
                        st.draws++, w[0]++;
                        if (d % 3 == 0) st.mesh++, w[1]++;
                        if (d % 5 == 0) st.skipped++, w[2]++;
                        if (d % 7 == 0) st.dispatches++, w[3]++;
                        if (d % 11 == 0) st.pending_skips++, w[4]++;
                        if (d % 13 == 0) st.waits++, w[5]++, st.wait_ms += 0.5;
                        if (d % 17 == 0) st.clears++, w[6]++;
                        if (d % 19 == 0) st.masked_clears++, w[7]++;
                        if (d % 2 == 0) st.passes++, w[8]++;
                    }
                    draw_stats_flush(dcx().stats);   // (the recording's end: draw_flush_recording)
                }
            }
            ctx_free(c);
            left--;
        });
    std::thread reader([&] {
        int64_t last[8] = {};
        while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
        while (left.load() > 0) {
            int64_t v[8];
            double ms, pms;
            draw_stats(&v[0], &v[1], &v[2], &v[3]);
            draw_stats2(&v[4], &v[5], &pms);
            draw_stats3(&v[6], &v[7], &ms);
            for (int i = 0; i < 8; i++) {
                CHECK(v[i] >= last[i]);
                last[i] = v[i];
            }
        }
    });
    go.store(true, std::memory_order_release);
    for (auto& t : ts) t.join();
    reader.join();
    int64_t sum[9] = {};
    for (int t = 0; t < kThreads; t++)
        for (int i = 0; i < 9; i++) sum[i] += want[t][i];
    int64_t draws, skipped, dispatches, pipes, passes, mesh, pending, waits, clears, masked;
    double pms, wait_ms;
    draw_stats(&draws, &skipped, &dispatches, &pipes);
    draw_stats2(&passes, &mesh, &pms);
    draw_stats3(&pending, &waits, &wait_ms);
    clear_stats(&clears, &masked);
    CHECK(draws == sum[0] && mesh == sum[1] && skipped == sum[2] && dispatches == sum[3] && pending == sum[4]);
    CHECK(waits == sum[5] && clears == sum[6] && masked == sum[7] && passes == sum[8]);
    CHECK(wait_ms == 0.5 * (double)sum[5]);
}
}  // namespace

int main(int argc, char** argv) {
    const std::string c = argc > 1 ? argv[1] : "";
    which = argv[argc > 1 ? 1 : 0];
    if (c == "clear_failures_threads") clear_failures_threads();
    else if (c == "mask_old_threads") mask_old_threads();
    else if (c == "draw_stats_threads") draw_stats_threads();
    else return std::fprintf(stderr, "no case %s\n", c.c_str()), 2;
    std::printf("PASS: %s\n", c.c_str());
    return 0;
}
