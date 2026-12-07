// tests/test_sampler_threads.py's fixture: vk_draw.cpp's sampler book (SamplerBook, sampler_room, sampler_retire, samplers_reap,
// sampler_make, sampler_for), cut from the source, on threads, with vk_direct_ctx.cpp's grace epoch. One case a process: argv[1].
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
/* DRAW_KEY */
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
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

namespace mkwvk {
void logf(const char*, ...) {}   // (vk_direct_ctx.cpp's and the cut code's log)
}

namespace fixture {
using namespace mkwvk;   // (compare_op: draw_key.h; the context and its grace epoch: vk_direct_ctx.h)
/* PARAMS */
/* ENUMS */
struct {
    VkDevice device{};
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceFeatures features{};
    bool custom_border_color = false;
} dev;
std::atomic<uint64_t> generation{1};   // (sampler_registrations_generation: a registration or a retirement moved it)
std::atomic<uint64_t> frame_no{1};
uint64_t mix(uint64_t a, uint64_t b) { return (a ^ b) * 0x9e3779b97f4a7c15ull; }
uint64_t texture_frame_no() { return frame_no.load(); }
bool sampler_cache_on() { return true; }
uint64_t sampler_registrations_generation() { return generation.load(); }
uint32_t sampler_slot_version(int) { return 1; }
uint32_t anisotropy_row() { return 0; }
float upscale_lod_bias() { return 0.0f; }
/// 300 parameter sets: each id its own sampler, by its base level
bool sampler_of(int id, nvn_samp_par* p) {
    if (id < 0) return false;
    *p = {};
    p->minf = NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR, p->magf = NVN_MAG_FILTER_LINEAR;
    p->aniso = 1, p->lod_min = (float)id / 64.0f, p->lod_max = 1000.0f;
    return true;
}
const char* getenv(const char*) { return nullptr; }
bool env_on(const char*) { return false; }
// (the recordings' timeline: the GPU is always past every recording, so only the grace epoch keeps a retired sampler)
std::atomic<uint64_t> timeline{1};
uint64_t vk_timeline_completed() { return timeline.load(); }
uint64_t vk_retirement_value() { return timeline.load(); }
void samplers_changed() { generation++; }   // (vk_bank.cpp: moves sampler_registrations_generation)

// ---- the driver: each sampler made, live until destroyed; a use of one destroyed is counted
std::mutex live_mu;
std::unordered_map<VkSampler, bool> live;   // (true: made, not destroyed)
std::atomic<uint64_t> creates{0}, destroys{0}, used_dead{0}, used_unknown{0};
VkResult vkCreateSampler(VkDevice, const VkSamplerCreateInfo*, const VkAllocationCallbacks*, VkSampler* out) {
    const uint64_t n = ++creates;
    *out = reinterpret_cast<VkSampler>(uintptr_t(0x1000 + n));
    std::lock_guard lk(live_mu);
    live[*out] = true;
    return VK_SUCCESS;
}
void vkDestroySampler(VkDevice, VkSampler s, const VkAllocationCallbacks*) {
    if (!s) return;
    std::lock_guard lk(live_mu);
    auto it = live.find(s);
    CHECK(it != live.end() && it->second);   // (destroyed once, and only one made)
    it->second = false;
    destroys++;
}
void use(VkSampler s) {   // (a draw recorded with it)
    std::lock_guard lk(live_mu);
    auto it = live.find(s);
    if (it == live.end()) used_unknown++;
    else if (!it->second) used_dead++;
}
/* ACTUAL */
}  // namespace fixture

using namespace fixture;

namespace {
void one_sampler_per_key() {
    dev.props.limits.maxSamplerAllocationCount = 4000;   // (room for every one: none retired)
    constexpr int kThreads = 6, kCalls = 10000, kSets = 300;
    std::vector<std::vector<VkSampler>> got(kThreads, std::vector<VkSampler>(kSets, VK_NULL_HANDLE));
    std::atomic<bool> go{false};
    std::vector<std::thread> ts;
    for (int t = 0; t < kThreads; t++)
        ts.emplace_back([&, t] {
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            uint64_t x = 0x9e3779b97f4a7c15ull * (uint64_t)(t + 1);
            for (int i = 0; i < kCalls; i++) {
                x ^= x << 13, x ^= x >> 7, x ^= x << 17;
                const int id = (int)(x % kSets);
                const VkSampler s = sampler_make(id, false, false);
                CHECK(s);
                CHECK(!got[t][id] || got[t][id] == s);
                got[t][id] = s;
                use(s);
            }
        });
    go.store(true, std::memory_order_release);
    for (auto& t : ts) t.join();
    CHECK(sampler_book.made.size() == kSets && sampler_book.keys.size() == kSets);
    CHECK(creates.load() == kSets && destroys.load() == 0 && used_dead.load() == 0 && used_unknown.load() == 0);
    for (int id = 0; id < kSets; id++) {
        VkSampler first = VK_NULL_HANDLE;
        for (int t = 0; t < kThreads; t++) {
            if (!got[t][id]) continue;
            if (!first) first = got[t][id];
            CHECK(got[t][id] == first);
        }
    }
}

void retire_while_making() {
    dev.props.limits.maxSamplerAllocationCount = 256;   // (room 192, retiring from 144: 300 sets keep retiring)
    constexpr int kMakers = 5, kCalls = 6000, kSets = 300;
    std::atomic<bool> go{false};
    std::atomic<int> makers_left{kMakers};
    std::atomic<uint64_t> made_ok{0};
    std::vector<std::thread> ts;
    for (int t = 0; t < kMakers; t++)
        ts.emplace_back([&, t] {
            DirectCtx* c = ctx_new();   // (a drawing thread's Direct context: its ops hold what a retirement took out)
            {
                CtxBind bind(*c);
                while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
                uint64_t x = 0x9e3779b97f4a7c15ull * (uint64_t)(t + 1);
                for (int i = 0; i < kCalls; i++) {
                    x ^= x << 13, x ^= x >> 7, x ^= x << 17;
                    const int id = (int)(x % kSets);
                    CtxOp op(ctx());
                    const VkSampler s = (i & 1) ? sampler_for(id, false, false) : sampler_make(id, false, false);
                    if (!s) continue;   // (no room: the draw waits for a later present)
                    made_ok++;
                    use(s);
                    std::this_thread::yield();   // (a retirement and its reap may come now)
                    use(s);
                }
            }
            ctx_free(c);
            makers_left--;
        });
    std::thread retirer([&] {   // (forces retirements as a full book does, and reaps, the GPU always past)
        while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
        while (makers_left.load() > 0) {
            {
                std::lock_guard lk(sampler_mu);
                sampler_retire();
                timeline++;
                samplers_reap(vk_timeline_completed());
            }
            std::this_thread::yield();
        }
    });
    go.store(true, std::memory_order_release);
    for (auto& t : ts) t.join();
    retirer.join();
    CHECK(made_ok.load() > 0);
    CHECK(used_dead.load() == 0 && used_unknown.load() == 0);
    {   // (no op left: every retired sampler is destroyed at the next reap)
        std::lock_guard lk(sampler_mu);
        samplers_reap(vk_timeline_completed());
        CHECK(sampler_book.retired.empty());
        CHECK(creates.load() == destroys.load() + sampler_book.made.size());
    }
}
}  // namespace

int main(int argc, char** argv) {
    const std::string c = argc > 1 ? argv[1] : "";
    which = argv[argc > 1 ? 1 : 0];
    dev.props.limits.maxSamplerLodBias = 16, dev.props.limits.maxSamplerAnisotropy = 16;
    if (c == "one_sampler_per_key") one_sampler_per_key();
    else if (c == "retire_while_making") retire_while_making();
    else return std::fprintf(stderr, "no case %s\n", c.c_str()), 2;
    std::printf("PASS: %s\n", c.c_str());
    return 0;
}
