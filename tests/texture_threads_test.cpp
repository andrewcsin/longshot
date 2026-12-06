// tests/test_texture_threads.py's fixture: the texture cache's table, look-up, views and retirement cut out of
// gpu/vk/vk_texture.cpp, and vk_draw.cpp's texture_view_of, compiled against stand-ins (texture_threads_cut.inc, written by
// the test) with gpu/vk/vk_direct_ctx.cpp, and run on threads. One case a process:
// - one_texture_per_key: 8 threads, each in a Direct context's op, resolve the same 200 texture slots as two view types
//   (texture_view_of, and texture_get beside it), all at once, over 6 rounds of a fresh table: each texture made once, each
//   thread given the same Texture* per slot and the same view per (slot, view type), each view made once;
// - evicted_texture_outlives_inflight_op: a thread in a Direct context's op holds a sampled texture and a render target's (and a
//   view of each) while the present's thread evicts both, as the sweeps do (destroy_later, table_retire), with the GPU past
//   them, and reaps (dead_reap, textures_reap): neither texture is freed, nor its image or view destroyed or pooled, until the
//   op ends; the next reap frees them all; a view the op asks for after the eviction is not made (it would leak). With no op in
//   flight a texture goes at once, as before;
// - copy_upload_beside_sampling: texture_for_copy's upload and another thread's views of the texture never overlap;
// - read_texels_beside_create: texture_read_texels' walk of by_gpu beside another thread's creates at that storage.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <random>
#include <set>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "vk_direct_ctx.h"
#include "flat_map.h"
#include "sieve_evict.h"
#include "tex_btree_get_fast.h"

// ---- what the process frees: the textures a case watches ----
static std::atomic<void*> watched[4];
static std::atomic<int> watched_freed[4];
static void note_freed(void* p) {
    if (!p) return;
    for (int i = 0; i < 4; i++)
        if (watched[i].load(std::memory_order_relaxed) == p) watched_freed[i].fetch_add(1, std::memory_order_relaxed);
}
void operator delete(void* p) noexcept {
    note_freed(p);
    std::free(p);
}
void operator delete(void* p, std::size_t) noexcept {
    note_freed(p);
    std::free(p);
}

[[noreturn]] static void finish(int code) {
    std::fflush(stdout);
    std::_Exit(code);
}
#define CHECK(c, ...)                         \
    do {                                      \
        if (!(c)) {                           \
            std::printf("FAIL: " __VA_ARGS__); \
            std::printf("\n");                \
            finish(1);                        \
        }                                     \
    } while (0)

namespace mkwvk {

// ---- Vulkan, VMA and NVN as the cut code names them ----
using VkImage = uint64_t;
using VkImageView = uint64_t;
using VkBuffer = uint64_t;
using VkDeviceMemory = uint64_t;
using VkDeviceSize = uint64_t;
using VkDevice = int;
using VmaAllocation = void*;
using VkImageAspectFlags = uint32_t;
using VkImageUsageFlags = uint32_t;
using VkImageCreateFlags = uint32_t;
constexpr uint64_t VK_NULL_HANDLE = 0;
enum VkFormat { VK_FORMAT_UNDEFINED = 0, VK_FORMAT_R8G8B8A8_UNORM = 37 };
enum VkImageType { VK_IMAGE_TYPE_1D, VK_IMAGE_TYPE_2D, VK_IMAGE_TYPE_3D };
enum VkImageLayout { VK_IMAGE_LAYOUT_UNDEFINED = 0, VK_IMAGE_LAYOUT_GENERAL = 1 };
enum VkSampleCountFlagBits { VK_SAMPLE_COUNT_1_BIT = 1 };
enum VkImageViewType { VK_IMAGE_VIEW_TYPE_2D = 1, VK_IMAGE_VIEW_TYPE_2D_ARRAY = 5 };
enum VkResult { VK_SUCCESS = 0, VK_ERROR_OUT_OF_HOST_MEMORY = -1, VK_ERROR_OUT_OF_DEVICE_MEMORY = -2 };
constexpr VkImageAspectFlags VK_IMAGE_ASPECT_COLOR_BIT = 1;
struct VkSparseImageMemoryRequirements {};
struct PackImage;
struct nvn_texdesc {
    int target = 1, format = 0x25;
    uint32_t width = 64, height = 64, depth = 1, levels = 1;
    int samples = 1;
    uint32_t stride = 0, flags = 0;
};
struct nvn_texlayout {
    uint32_t tileH = 4, tileD = 0;
    uint64_t size = 0x1000, layer_size = 0x1000;
};
struct nvn_tex {
    uint64_t gpu = 0;
    nvn_texdesc d;
    nvn_texlayout L;
    uint64_t serial = 0;
    bool output_preview = false;
    bool as_target = false;   // (the stand-in create's: a render target's image, which goes to the target pool)
};
struct nvn_view {
    bool set_format = false, set_target = false;
    int format = 0, target = 0;
};
constexpr int NVN_TEXTURE_TARGET_1D = 0, NVN_TEXTURE_TARGET_2D = 1, NVN_TEXTURE_TARGET_3D = 2, NVN_TEXTURE_TARGET_1D_ARRAY = 3,
              NVN_TEXTURE_TARGET_2D_ARRAY = 5, NVN_TEXTURE_TARGET_CUBEMAP = 6, NVN_TEXTURE_TARGET_CUBEMAP_ARRAY = 7,
              NVN_TEXTURE_TARGET_RECTANGLE = 8, NVN_TEXTURE_TARGET_BUFFER = 9;
enum class ViewUse { Sample, Attachment, Storage };
inline bool nvn_tex_is_linear(const nvn_texdesc*) { return false; }
struct NVNcopyRegion {
    int xoffset = 0, yoffset = 0, zoffset = 0, width = 4, height = 4, depth = 1;
};
struct Host {   // (the host's calls the cut code makes: guest memory, here none, and the layouts' numbers)
    uint32_t (*tex_linear_stride)(const nvn_texdesc*);
    uint64_t (*gpu_guest)(uint64_t);
    uint64_t (*tex_level_offset)(const nvn_texdesc*, unsigned);
    void (*tex_level_tiles)(const nvn_texdesc*, unsigned, unsigned*, unsigned*);
    bool (*gpu_write)(uint64_t, const void*, uint64_t);
    bool (*gpu_read)(uint64_t, void*, uint64_t);
};
static uint32_t stride_of(const nvn_texdesc*) { return 0; }
static Host host_v{&stride_of, [](uint64_t) -> uint64_t { return 0; }, [](const nvn_texdesc*, unsigned) -> uint64_t { return 0; },
                   [](const nvn_texdesc*, unsigned, unsigned* th, unsigned* td) { *th = *td = 0; },
                   [](uint64_t, const void*, uint64_t) { return true; },
                   [](uint64_t, void* p, uint64_t n) { return std::memset(p, 0, n), true; }};
static Host* host = &host_v;
static void guest_cpu_wrote(uint64_t, uint64_t) {}
static void memory_stamp(uint64_t, uint64_t) {}
struct VkFormatInfo {
    VkFormat format;
    bool astc;
};
static VkFormatInfo vk_format(int) { return {VK_FORMAT_R8G8B8A8_UNORM, false}; }
static int nvn_block_size(int, int* bw, int* bh) { return *bw = *bh = 1, 4; }
static uint32_t format_class(VkFormat, int, int bpb, bool) { return 0x40000u | (uint32_t)bpb; }
#define PROF_HOT(x) ((void)0)

static std::mutex log_mu;
static std::string log_text;
#define logf fixture_logf   // (not <cmath>'s logf)
static void logf(const char* f, ...) {
    char line[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(line, sizeof line, f, ap);
    va_end(ap);
    std::lock_guard lk(log_mu);
    log_text += line, log_text += "\n";
}
static bool env_on(const char*) { return false; }
static bool env_value_off(const char*) { return false; }
static int fast_mode = 1;
static int tex_btree_fast_cur_mode() { return fast_mode; }
std::atomic<uint64_t> chk_checks{0}, chk_hits{0}, chk_tex_get_hits{0}, chk_mismatches{0};
static int burst_minimum() { return 0; }
static int bursts_logged;
static std::vector<std::string> burst_lines;
[[maybe_unused]] static uint64_t burst_count, st_pool_reused, st_pool_resized, st_pool_made;
struct TexStream {
    uint64_t rec_value = 0;
};
static TexStream& tstream() {
    static TexStream s;
    return s;
}
std::atomic<uint32_t> epoch{0};
static struct {
    VkDevice device = 1;
} dev;

// ---- what the stand-ins made and destroyed ----
static std::atomic<uint64_t> next_handle{1000};
static std::atomic<int> created{0}, views_made{0}, touches{0};
static std::mutex gone_mu_fixture;
static std::multiset<uint64_t> destroyed;   // (images and views: destroyed, given to the reaper or to the target pool)
static void spin_us(int us) {   // (sleep_for is a millisecond and more on Windows)
    const auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(us);
    while (std::chrono::steady_clock::now() < end) {}
}
static void destroyed_one(uint64_t h) {
    if (!h) return;
    std::lock_guard lk(gone_mu_fixture);
    destroyed.insert(h);
}
static size_t destroyed_count(uint64_t h) {
    std::lock_guard lk(gone_mu_fixture);
    return destroyed.count(h);
}
static void vkDestroyImageView(VkDevice, VkImageView v, const void*) { destroyed_one(v); }
// (cut: struct Texture; the cache's key; tex_mu, TexRead, TexWrite; the table and its retirement; the dead queue)
#include "texture_threads_cut1.inc"

// ---- what the cut code calls: the stand-ins ----
static uint64_t pool_cap() { return 1; }
std::atomic<uint64_t> dead_pooled_n{0};
static void pool_put(Dead& d) {   // (a render target's image into the target pool: gone from its texture for good)
    destroyed_one(d.image);
    for (auto& kv : d.view_map) destroyed_one(kv.second);
    d.view_map.clear();
}
static struct {
    bool in_pass = false;
} compact;
static void destroy_image_later(VkImage image, VmaAllocation, std::vector<VkImageView> views, VkBuffer, VmaAllocation,
                                std::vector<VkDeviceMemory>) {
    destroyed_one(image);
    for (VkImageView v : views) destroyed_one(v);
}
static void forget_gpu(Texture* tex) {   // (vk_texture.cpp's also leaves the GPU-written lists: none here)
    auto [a, b] = by_gpu.equal_range(tex->gpu);
    for (auto it = a; it != b; ++it)
        if (it->second == tex) {
            by_gpu.erase(it);
            break;
        }
}
static Texture* create(const Key& key, const nvn_tex* t, VkFormat vf, bool, int, int, int, bool as_target) {
    created.fetch_add(1);
    spin_us(20);   // (a real one takes a while: the window two threads' first looks would both fall into)
    auto x = std::make_unique<Texture>();
    x->gpu = t->gpu, x->format = vf, x->width = t->d.width, x->height = t->d.height;
    x->image = next_handle.fetch_add(1);
    x->allocation = reinterpret_cast<VmaAllocation>((uintptr_t)x->image);
    x->id = (uint32_t)x->image;
    x->pool_key = as_target ? x->image : 0;
    x->bytes = 1 << 16;
    total_bytes += x->bytes;
    Texture* p = x.get();
    table_add(key, std::move(x));
    return p;
}
static Texture* texture_touch(Texture* tex, bool) {
    std::lock_guard tk(tex->mu);
    touches.fetch_add(1, std::memory_order_relaxed);
    tex->uploaded = true, tex->checked_epoch = epoch;
    return tex;
}
// (texture_for_copy's: an upload, which while it runs owns the texture's contents. `uploading` is the texture an upload is in)
using Ranges = std::vector<std::pair<uint64_t, uint64_t>>;
static std::atomic<Texture*> uploading{nullptr};
static std::atomic<int> uploads{0};
static bool is_bc1(const Texture&) { return false; }
static bool is_bc5(const Texture&) { return false; }
static bool bc_remake(Texture&) { return false; }
static bool upload(Texture& tex, const Ranges*) {
    uploading = &tex;
    spin_us(30);
    tex.image_empty = false;
    uploading = nullptr;
    uploads.fetch_add(1);
    return true;
}

// (cut: destroy_later; cached_image_view; texture_get and its quick touch; the generations; dead_reap)
#include "texture_threads_cut2.inc"

static bool texture_touch_quick(Texture* tex, bool for_sampling) { return texture_touch_quick_inline(tex, for_sampling); }
static VkImageView texture_view(Texture* tex, const nvn_tex*, const nvn_view*, VkImageViewType type, ViewUse use,
                                VkFormat* format_out = nullptr, VkFormat = VK_FORMAT_UNDEFINED) {
    if (format_out) *format_out = VK_FORMAT_R8G8B8A8_UNORM;
    return cached_image_view(tex, (uint64_t)type << 8 | (uint64_t)use, [&](VkResult* result) -> VkImageView {
        views_made.fetch_add(1);
        spin_us(5);
        *result = VK_SUCCESS;
        return next_handle.fetch_add(1);
    });
}


}  // namespace mkwvk

using namespace mkwvk;

static std::vector<nvn_tex> descs;   // (texture slot i: descs[i])

namespace mkwvk {
static uint32_t texture_slot_version(int) { return 1; }
static uint64_t texture_pack_generation() { return 0; }
static bool texture_of(int slot, nvn_tex* t, nvn_view*, bool* has_view) {
    if (slot < 0 || (size_t)slot >= descs.size()) return false;
    *t = descs[(size_t)slot], *has_view = false;
    return true;
}
static unsigned view_level(const nvn_view*) { return 0; }
static unsigned image_level(const Texture*, unsigned) { return 0; }
}  // namespace mkwvk

#include "texture_threads_view_of.inc"

// ---- the cases ----
static nvn_tex desc_of(int i, bool target) {
    nvn_tex t;
    t.gpu = 0x100000000ull + (uint64_t)i * 0x10000;
    t.d.width = 64 + (uint32_t)(i % 7) * 16;
    t.as_target = target;
    return t;
}

/// Every texture out of the table, as a present's sweep would let them go (no op is in flight: they go at once)
static void clear_table() {
    TexWrite table;
    std::unordered_set<Texture*> gone;
    for (auto& kv : textures) {
        destroy_later(*kv.second, UINT64_MAX);
        forget_gpu(kv.second.get());
        gone.insert(kv.second.get());
    }
    table_retire(gone);
    dead_reap(UINT64_MAX);
    textures_reap();
}

static int one_texture_per_key() {
    constexpr int kSlots = 200, kThreads = 8, kRounds = 6;
    descs.clear();
    for (int i = 0; i < kSlots; i++) descs.push_back(desc_of(i, false));
    const VkImageViewType kinds[2] = {VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY};
    for (int round = 0; round < kRounds; round++) {
        created = 0, views_made = 0;
        // (what each thread was given: per slot its texture, per slot and view type its view)
        std::vector<std::vector<Texture*>> got_tex(kThreads, std::vector<Texture*>(kSlots));
        std::vector<std::vector<Texture*>> got_get(kThreads, std::vector<Texture*>(kSlots));
        std::vector<std::vector<VkImageView>> got_view(kThreads, std::vector<VkImageView>(kSlots * 2));
        std::atomic<int> ready{0};
        std::atomic<bool> go{false};
        std::vector<std::thread> threads;
        for (int k = 0; k < kThreads; k++)
            threads.emplace_back([&, k] {
                DirectCtx* c = ctx_new();
                {
                    CtxBind bind(*c);
                    CtxOp op(*c);
                    std::vector<int> order(kSlots * 2);
                    for (int i = 0; i < kSlots * 2; i++) order[(size_t)i] = i;
                    std::mt19937 rng((unsigned)(k * 7919 + round));
                    std::shuffle(order.begin(), order.end(), rng);
                    ready++;
                    while (!go.load()) {}
                    for (int pass = 0; pass < 3; pass++)
                        for (int n : order) {
                            const int slot = n / 2, kind = n % 2;
                            Texture* tex = nullptr;
                            const VkImageView v = texture_view_of((uint32_t)slot, kinds[kind], ViewUse::Sample,
                                                                  VK_FORMAT_UNDEFINED, &tex);
                            CHECK(v && tex, "round %d thread %d: slot %d resolved to nothing", round, k, slot);
                            CHECK(!got_view[(size_t)k][(size_t)n] || got_view[(size_t)k][(size_t)n] == v,
                                  "round %d thread %d: slot %d's view changed", round, k, slot);
                            got_view[(size_t)k][(size_t)n] = v, got_tex[(size_t)k][(size_t)slot] = tex;
                            got_get[(size_t)k][(size_t)slot] = texture_get(&descs[(size_t)slot], true);
                        }
                }
                ctx_free(c);
            });
        while (ready.load() < kThreads) {}
        go = true;
        for (auto& t : threads) t.join();
        CHECK(created.load() == kSlots, "round %d: %d textures made for %d descriptors", round, created.load(), kSlots);
        CHECK(views_made.load() == kSlots * 2, "round %d: %d views made for %d (slot, view type)", round, views_made.load(),
              kSlots * 2);
        CHECK(textures.size() == (size_t)kSlots && by_gpu.size() == (size_t)kSlots, "round %d: the table holds %zu (%zu by storage)",
              round, textures.size(), by_gpu.size());
        for (int k = 1; k < kThreads; k++)
            for (int s = 0; s < kSlots; s++) {
                CHECK(got_tex[(size_t)k][(size_t)s] == got_tex[0][(size_t)s] && got_get[(size_t)k][(size_t)s] == got_tex[0][(size_t)s],
                      "round %d: slot %d is another texture on thread %d", round, s, k);
                for (int kind = 0; kind < 2; kind++)
                    CHECK(got_view[(size_t)k][(size_t)(s * 2 + kind)] == got_view[0][(size_t)(s * 2 + kind)],
                          "round %d: slot %d view type %d is another view on thread %d", round, s, kind, k);
            }
        clear_table();
        CHECK(textures.empty() && retired_textures.empty(), "round %d: the table not emptied", round);
    }
    return 0;
}

static int evicted_texture_outlives_inflight_op() {
    descs = {desc_of(0, false), desc_of(1, true), desc_of(2, false)};
    // (made on this thread, the present's, as a draw of the replay's would)
    Texture* t[2] = {texture_get(&descs[0], true), texture_get(&descs[1], false)};
    CHECK(t[0] && t[1] && t[1]->pool_key, "the textures were not made");
    const VkImage image[2] = {t[0]->image, t[1]->image};
    for (int i = 0; i < 2; i++) watched[i] = t[i];
    std::atomic<int> step{0};   // (1: the op holds them; 2: they were evicted and reaped; 3: the op ended)
    VkImageView view[2] = {};
    std::thread holder([&] {
        DirectCtx* c = ctx_new();
        {
            CtxBind bind(*c);
            {
                CtxOp op(*c);
                for (int i = 0; i < 2; i++) {
                    Texture* got = nullptr;
                    view[i] = texture_view_of((uint32_t)i, VK_IMAGE_VIEW_TYPE_2D, ViewUse::Sample, VK_FORMAT_UNDEFINED, &got);
                    CHECK(got == t[i] && view[i], "the op did not find texture %d", i);
                }
                step = 1;
                while (step.load() != 2) std::this_thread::yield();
                for (int i = 0; i < 2; i++) {   // (what the op holds is still there to record)
                    CHECK(!watched_freed[i].load() && t[i]->image == image[i], "texture %d was freed under the op", i);
                    CHECK(!destroyed_count(image[i]) && !destroyed_count(view[i]), "texture %d's image or view went under the op", i);
                    // (a view asked for now, of a texture out of the table, would be destroyed by nothing: none is made)
                    const int made = views_made.load();
                    CHECK(!texture_view(t[i], &descs[(size_t)i], nullptr, VK_IMAGE_VIEW_TYPE_2D_ARRAY, ViewUse::Storage) &&
                              views_made.load() == made,
                          "a view of retired texture %d was made under the op (nothing would destroy it)", i);
                }
            }
            step = 3;
        }
        ctx_free(c);
    });
    while (step.load() != 1) std::this_thread::yield();
    {   // (the present: both evicted with the GPU past them, as dead_targets_sweep lets textures go, then the reaps)
        TexWrite table;
        std::unordered_set<Texture*> gone;
        for (Texture* x : t) destroy_later(*x, UINT64_MAX), forget_gpu(x), gone.insert(x);
        table_retire(gone);
        dead_reap(UINT64_MAX);
        textures_reap();
        CHECK(textures.size() == 0 && retired_textures.size() == 2, "the evicted textures are not waiting for the op (%zu waiting)",
              retired_textures.size());
    }
    for (int i = 0; i < 2; i++)
        CHECK(!watched_freed[i].load() && !destroyed_count(image[i]) && !destroyed_count(view[i]),
              "texture %d (or its image or view) went while an op held it", i);
    step = 2;
    while (step.load() != 3) std::this_thread::yield();
    holder.join();
    {   // (the next present: the op is over)
        TexWrite table;
        dead_reap(UINT64_MAX);
        textures_reap();
    }
    for (int i = 0; i < 2; i++) {
        CHECK(watched_freed[i].load() == 1, "texture %d not freed once the op ended (%d)", i, watched_freed[i].load());
        CHECK(destroyed_count(image[i]) == 1 && destroyed_count(view[i]) == 1, "texture %d's image or view not given back once",
              i);
    }
    // (no op in flight: a texture goes at once, as before the contexts)
    Texture* alone = texture_get(&descs[2], true);
    const VkImage alone_image = alone->image;
    watched[2] = alone;
    {
        TexWrite table;
        std::unordered_set<Texture*> gone{alone};
        destroy_later(*alone, UINT64_MAX), forget_gpu(alone);
        table_retire(gone);
        dead_reap(UINT64_MAX);
    }
    CHECK(watched_freed[2].load() == 1 && destroyed_count(alone_image) == 1, "with no op in flight a texture did not go at once");
    return 0;
}

static int copy_upload_beside_sampling() {
    descs = {desc_of(0, false)};
    Texture* tex = texture_get(&descs[0], true);
    CHECK(tex, "the texture was not made");
    constexpr int kRounds = 1500;
    std::atomic<bool> go{false};
    std::atomic<int> overlaps{0};
    std::thread copier([&] {   // (a copy into it: filled from memory first, texture_for_copy)
        while (!go.load()) {}
        for (int i = 0; i < kRounds; i++) {
            {
                std::lock_guard tk(tex->mu);
                tex->image_empty = true;   // (made again, its upload not run yet: texture_for_copy uploads it)
            }
            CHECK(texture_for_copy(tex), "texture_for_copy failed");
        }
    });
    std::thread sampler([&] {   // (a draw's sampling: views of it, each a new one, made under its mu as cached_image_view does)
        while (!go.load()) {}
        for (int i = 0; i < kRounds; i++)
            cached_image_view(tex, 0x1000 + (uint64_t)i, [&](VkResult* result) -> VkImageView {
                if (uploading.load() == tex) overlaps.fetch_add(1);
                spin_us(10);
                if (uploading.load() == tex) overlaps.fetch_add(1);
                *result = VK_SUCCESS;
                return next_handle.fetch_add(1);
            });
    });
    go = true;
    copier.join(), sampler.join();
    CHECK(uploads.load() == kRounds, "%d uploads for %d copies", uploads.load(), kRounds);
    CHECK(!overlaps.load(), "a view was made %d times while texture_for_copy's upload ran", overlaps.load());
    return 0;
}

static int read_texels_beside_create() {
    constexpr int kMade = 3000, kWrites = 3000;
    descs.clear();
    for (int i = 0; i < kMade + 1; i++) {   // (one storage, a description each: as many textures at one address)
        nvn_tex t = desc_of(0, false);
        t.d.width = 16 + (uint32_t)i;
        descs.push_back(t);
    }
    texture_get(&descs[0], true);
    std::atomic<bool> go{false};
    std::thread maker([&] {
        while (!go.load()) {}
        for (int i = 1; i <= kMade; i++) CHECK(texture_get(&descs[(size_t)i], true), "texture %d not made", i);
    });
    std::thread writer([&] {   // (WriteTexels at that storage: every texture there marked as the CPU's again)
        uint8_t texels[4 * 4 * 4] = {};
        const NVNcopyRegion region;
        while (!go.load()) {}
        for (int i = 0; i < kWrites; i++) texture_read_texels(&descs[0], 0, 0, &region, texels, 0, 0, true);
    });
    go = true;
    maker.join(), writer.join();
    {
        TexRead table;
        CHECK(by_gpu.count(descs[0].gpu) == (size_t)kMade + 1, "%zu textures at the storage for %d made", by_gpu.count(descs[0].gpu),
              kMade + 1);
        for (auto [a, b] = by_gpu.equal_range(descs[0].gpu); a != b; ++a) {
            std::lock_guard tk(a->second->mu);
            a->second->gpu_written = true;
        }
    }
    uint8_t texels[4 * 4 * 4] = {};
    const NVNcopyRegion region;
    texture_read_texels(&descs[0], 0, 0, &region, texels, 0, 0, true);
    TexRead table;
    for (auto [a, b] = by_gpu.equal_range(descs[0].gpu); a != b; ++a)
        CHECK(!a->second->gpu_written, "a texture at the storage was not marked by WriteTexels");
    return 0;
}

#undef logf
namespace mkwvk {
void logf(const char* f, ...) {   // (vk_direct_ctx.cpp's)
    char line[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(line, sizeof line, f, ap);
    va_end(ap);
    std::lock_guard lk(log_mu);
    log_text += line, log_text += "\n";
}
}  // namespace mkwvk

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string c = argv[1];
    if (c == "one_texture_per_key") one_texture_per_key();
    else if (c == "evicted_texture_outlives_inflight_op") evicted_texture_outlives_inflight_op();
    else if (c == "copy_upload_beside_sampling") copy_upload_beside_sampling();
    else if (c == "read_texels_beside_create") read_texels_beside_create();
    else return 2;
    std::printf("PASS: %s\n", c.c_str());
    finish(0);
}
