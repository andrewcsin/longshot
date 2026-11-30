"""The textures' pools' spare blocks (gpu/vk/texture_block_reserve.h, vk_vma.cpp's block reserve, RX_VK_TEXTURE_BLOCK_RESERVE).

A texture whose pool has no room makes VMA make a block, a vkAllocateMemory on the replay thread: 2-115 ms on an RX 6800 with
AMD's Windows driver, 15-47 of them as an area came in. So a thread of its own keeps a few whole blocks spare in each textures'
pool, and a texture that finds no room frees one and takes its block. No GPU or game:

- the rules (texture_block_reserve.h) compiled alone: how many by the card and by the switch, when the thread makes one, when
  they all go, when a texture takes one;
- the block reserve's section cut out of vk_vma.cpp unmodified and run on its thread against a stand-in VMA that keeps and frees
  blocks as VmaBlockVector::Allocate and ::Free do (an explicit block size: an emptied block is kept when the pool has no other
  empty one and the heap is within its budget). Checked: the spares are made off the main thread; a burst of textures takes
  them and makes no block on the main thread; one more makes its block as before; the thread makes them again once no texture
  has come for a while; a texture over a block, the heap at its budget or a compaction pass open takes none; nothing is freed
  while a pass is open; the count past 90% of the allowance lets them all go once the pass ends, and none is made again soon;
  the close stops the thread with every spare freed;
- the source: create_image tries the blocks and the spares before the block-making path, which stays as it was; the pools'
  figures leave the spares out (kept_only, a compaction's start); the budget takes them off the count and the arbiter's ask
  lets them go; the compaction ignores a move it finds no texture for; the window's close stops the thread; the switch's row.

python -I -B tests/test_texture_block_reserve.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"

RULES = r"""
#include "texture_block_reserve.h"
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace texture_block_reserve;
constexpr uint64_t MB = 1ull << 20, GB = 1ull << 30;
static bool is(Sizes s, uint32_t large, uint32_t small) { return s.large == large && s.small == small; }
int main() {
    // (by the card: none on an integrated GPU or under 8 GB; an 8 GB card reports 8176-8188 MB, a 12 GB one 12272, a 16 GB one
    // 16368: an RX 6800 took 218 spares across six areas with 24 + 12, the small pool's never below 11)
    CHECK(is(by_card(16 * GB, true), 0, 0) && !by_card(16 * GB, true).any());
    CHECK(is(by_card(4 * GB, false), 0, 0) && is(by_card(6 * GB, false), 0, 0) && is(by_card(7 * GB, false), 0, 0));
    CHECK(is(by_card(8176 * MB, false), 2, 1) && is(by_card(8188 * MB, false), 2, 1) && is(by_card(10 * GB, false), 2, 1));
    CHECK(is(by_card(12272 * MB, false), 12, 4) && is(by_card(12 * GB, false), 12, 4) && is(by_card(14 * GB, false), 12, 4));
    CHECK(is(by_card(16368 * MB, false), 24, 8) && is(by_card(16 * GB, false), 24, 8) && is(by_card(24 * GB, false), 24, 8));
    // (the switch: unset, empty or not a number is the card's; 0 none; n and a third as many small, rounded up; 64 at most)
    CHECK(is(sizes(nullptr, 16 * GB, false), 24, 8) && is(sizes("", 16 * GB, false), 24, 8));
    CHECK(is(sizes("0", 16 * GB, false), 0, 0) && !sizes("0", 16 * GB, false).any());
    CHECK(is(sizes("1", 16 * GB, false), 1, 1) && is(sizes("3", 6 * GB, false), 3, 1) && is(sizes("24", 16 * GB, false), 24, 8));
    CHECK(is(sizes("4", 16 * GB, true), 4, 2));   // (set, it is what it says: an integrated GPU too)
    CHECK(is(sizes("1000", 16 * GB, false), 64, 22));
    CHECK(is(sizes("abc", 16 * GB, false), 24, 8) && is(sizes("-1", 16 * GB, false), 24, 8) && is(sizes("4x", 6 * GB, false), 0, 0));
    // (the quiet a refill waits for: the whole of it from half the spares up, a little under half, none under a quarter)
    CHECK(quiet_needed(24, 24) == kQuietMs && quiet_needed(12, 24) == kQuietMs && quiet_needed(11, 24) == kQuickMs);
    CHECK(quiet_needed(6, 24) == kQuickMs && quiet_needed(5, 24) == 0 && quiet_needed(0, 24) == 0);
    CHECK(quiet_needed(1, 2) == kQuietMs && quiet_needed(0, 2) == 0 && quiet_needed(1, 4) == kQuickMs && kQuickMs < kQuietMs);
    // (the thread makes one: short of want, the pool quiet, rested, no compaction run, the count with the missing ones under 90%)
    const uint64_t allowed = 15 * GB, block = 32 * MB, low = 8 * GB;
    CHECK(refill(0, 4, low, allowed, block, false, kQuietMs, kRestMs));
    CHECK(refill(3, 4, low, allowed, block, false, UINT64_MAX, UINT64_MAX));
    CHECK(!refill(4, 4, low, allowed, block, false, UINT64_MAX, UINT64_MAX) && !refill(5, 4, low, allowed, block, false, UINT64_MAX, UINT64_MAX));
    CHECK(!refill(0, 0, low, allowed, block, false, UINT64_MAX, UINT64_MAX));
    CHECK(!refill(0, 4, low, 0, block, false, UINT64_MAX, UINT64_MAX));          // (no allowance known)
    CHECK(!refill(0, 4, low, allowed, 0, false, UINT64_MAX, UINT64_MAX));
    CHECK(!refill(0, 4, low, allowed, block, true, UINT64_MAX, UINT64_MAX));     // (a compaction run under way)
    CHECK(!refill(3, 4, low, allowed, block, false, kQuietMs - 1, UINT64_MAX));  // (a texture made in the pool just now)
    CHECK(!refill(1, 4, low, allowed, block, false, kQuickMs - 1, UINT64_MAX) && refill(1, 4, low, allowed, block, false, kQuickMs, UINT64_MAX));
    CHECK(refill(0, 4, low, allowed, block, false, 0, UINT64_MAX));             // (none left: at once, a texture coming or not)
    CHECK(!refill(0, 4, low, allowed, block, false, UINT64_MAX, kRestMs - 1));   // (they went a moment ago)
    const uint64_t line = allowed / 10 * 9;
    CHECK(refill(0, 4, line - 4 * block, allowed, block, false, UINT64_MAX, UINT64_MAX));
    CHECK(!refill(0, 4, line - 4 * block + 1, allowed, block, false, UINT64_MAX, UINT64_MAX));   // (the four would cross the line)
    CHECK(refill(3, 4, line - block, allowed, block, false, UINT64_MAX, UINT64_MAX));
    // (they all go past the line, where the budget's rules begin to take textures; and making them never takes the count there)
    CHECK(!release(line, allowed) && release(line + 1, allowed) && !release(line + 1, 0));
    for (uint64_t used = line - 8 * block; used < line + 8 * block; used += block / 4)
        CHECK(!(refill(3, 4, used, allowed, block, false, UINT64_MAX, UINT64_MAX) && release(used + block, allowed)));
    // (a texture takes one: no room, one there, the image within a block (0: not known), no pass open, within VMA's budget)
    CHECK(take(true, 1, 8 * MB, block, false, false) && take(true, 4, block, block, false, false) && take(true, 1, 0, block, false, false));
    CHECK(!take(false, 4, 8 * MB, block, false, false));
    CHECK(!take(true, 0, 8 * MB, block, false, false));
    CHECK(!take(true, 4, block + 1, block, false, false));
    CHECK(!take(true, 4, 8 * MB, block, true, false));
    CHECK(!take(true, 4, 8 * MB, block, false, true));
    std::printf("texture block reserve: the rules ok\n");
}
"""

FIXTURE = r"""
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "texture_block_reserve.h"
#include "vram_size_class.h"

#define VK_NULL_HANDLE nullptr
#define VK_MAX_MEMORY_HEAPS 16
enum VkResult { VK_SUCCESS = 0, VK_ERROR_OUT_OF_DEVICE_MEMORY = -2 };
enum { VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU = 1, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU = 2 };
enum { VMA_MEMORY_USAGE_UNKNOWN = 0, VMA_ALLOCATION_CREATE_NEVER_ALLOCATE_BIT = 2 };
constexpr uint64_t kMB = 1ull << 20, kGB = 1ull << 30;

// ---- a stand-in VMA: pools of whole blocks of an explicit size, as VmaBlockVector keeps them ----
struct PoolM;
struct Alloc { PoolM* pool; size_t block; uint64_t size; bool spare; };
struct Block { uint64_t used = 0; int allocs = 0; bool alive = true; };
struct PoolM { uint64_t block; std::vector<Block> blocks; };
typedef PoolM* VmaPool;
typedef Alloc* VmaAllocation;
typedef int* VmaAllocator;
struct Img { int id; };
typedef Img* VkImage;
struct VkImageCreateInfo { uint64_t bytes; };
struct VkMemoryRequirements { uint64_t size, alignment; uint32_t memoryTypeBits; };
struct VmaAllocationCreateInfo { uint32_t flags; int usage; VmaPool pool; void* pUserData; float priority; };
struct Tiers { float textures = 0.25f; };
static const Tiers& memory_tiers() { static const Tiers t; return t; }
struct VmaAllocationInfo { uint32_t memoryType; };
struct VmaStatistics { uint32_t blockCount; };
struct VmaBudget { uint64_t usage, budget; };
struct ImageNeed { VkMemoryRequirements mr; const VkMemoryRequirements* get() { return &mr; } };
static struct {
    struct { uint32_t memoryTypeCount = 1; struct { uint32_t heapIndex = 0; } memoryTypes[1]; } memory;
    struct { int deviceType = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU; } props;
} dev;
static int the_vma;
static VmaAllocator vma = &the_vma;
static std::mutex vma_mu;   // (VMA's lock of a pool: held through a block's making, as VmaBlockVector::Allocate holds it)
static std::thread::id main_id;
static std::atomic<int> made_on_main{0}, made_elsewhere{0}, deleted{0}, spares_live{0}, freed_in_pass{0};
static std::atomic<uint64_t> budget_bytes{16 * kGB}, test_used{1 * kGB};
static std::atomic<int> block_ms{3};   // (what making a block costs)
static std::list<Img> images;
static std::string log_text;
static std::mutex log_mu;

static uint64_t heap_usage() {   // (under vma_mu)
    uint64_t n = 0;
    extern PoolM large, small;
    for (PoolM* p : {&large, &small})
        for (const Block& b : p->blocks) n += b.alive ? p->block : 0;
    return n;
}
PoolM large{32 * kMB}, small{32 * kMB};
static VkResult place(PoolM* p, uint64_t size, bool never, bool spare, VmaAllocation* out) {
    std::lock_guard lk(vma_mu);
    if (size > p->block) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    for (size_t i = 0; i < p->blocks.size(); i++) {
        Block& b = p->blocks[i];
        if (b.alive && p->block - b.used >= size) {
            b.used += size, b.allocs++;
            *out = new Alloc{p, i, size, spare};
            return VK_SUCCESS;
        }
    }
    if (never) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    std::this_thread::sleep_for(std::chrono::milliseconds(block_ms.load()));   // (vkAllocateMemory, under the pool's lock)
    (std::this_thread::get_id() == main_id ? made_on_main : made_elsewhere)++;
    p->blocks.push_back({size, 1, true});
    *out = new Alloc{p, p->blocks.size() - 1, size, spare};
    return VK_SUCCESS;
}
static VkResult vmaCreateImage(VmaAllocator, const VkImageCreateInfo* ci, const VmaAllocationCreateInfo* ai, VkImage* image,
                               VmaAllocation* a, void*) {
    const VkResult r = place(ai->pool, ci->bytes, ai->flags & VMA_ALLOCATION_CREATE_NEVER_ALLOCATE_BIT, false, a);
    *image = nullptr;
    if (r == VK_SUCCESS) images.push_back({(int)images.size()}), *image = &images.back();
    return r;
}
static VkResult vmaAllocateMemory(VmaAllocator, const VkMemoryRequirements* mr, const VmaAllocationCreateInfo* ai, VmaAllocation* a, void*) {
    if (mr->alignment != 1 || mr->memoryTypeBits != UINT32_MAX || mr->size != ai->pool->block) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    const VkResult r = place(ai->pool, mr->size, ai->flags & VMA_ALLOCATION_CREATE_NEVER_ALLOCATE_BIT, true, a);
    if (r == VK_SUCCESS) spares_live++;
    return r;
}
extern bool compact_in_pass;
extern std::mutex reap_mu;
static void vmaFreeMemory(VmaAllocator, VmaAllocation a) {   // (VmaBlockVector::Free: one emptied block kept, within budget)
    {
        std::lock_guard rk(reap_mu);
        if (compact_in_pass) freed_in_pass++;
    }
    std::lock_guard lk(vma_mu);
    PoolM* p = a->pool;
    Block& b = p->blocks[a->block];
    const bool had_empty = std::any_of(p->blocks.begin(), p->blocks.end(), [](const Block& x) { return x.alive && !x.allocs; });
    const bool over = heap_usage() >= budget_bytes.load();
    b.used -= a->size, b.allocs--;
    if (!b.allocs && (had_empty || over)) b.alive = false, deleted++;
    if (a->spare) spares_live--;
    delete a;
}
static void vmaGetAllocationInfo(VmaAllocator, VmaAllocation, VmaAllocationInfo* info) { info->memoryType = 0; }
static void vmaGetHeapBudgets(VmaAllocator, VmaBudget* b) {
    std::lock_guard lk(vma_mu);
    b[0].usage = heap_usage(), b[0].budget = budget_bytes.load();
}
static void vmaGetPoolStatistics(VmaAllocator, VmaPool p, VmaStatistics* st) {
    std::lock_guard lk(vma_mu);
    st->blockCount = (uint32_t)std::count_if(p->blocks.begin(), p->blocks.end(), [](const Block& b) { return b.alive; });
}
static bool image_requirements(const VkImageCreateInfo& ci, VkMemoryRequirements* mr) { return mr->size = ci.bytes, true; }
static bool vram_usage(uint64_t* used, uint64_t* allowed) { return *used = test_used.load(), *allowed = 15 * kGB, true; }
static uint64_t device_local_heap_bytes() { return 16 * kGB; }
#define logf fixture_logf
static void logf(const char* f, ...) {
    char line[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(line, sizeof line, f, ap);
    va_end(ap);
    std::lock_guard lk(log_mu);
    log_text += line, log_text += "\n";
}
#define SetThreadDescription(t, name) ((void)0)
#define GetCurrentThread() 0
static const char* reserve_env = "4";   // (4 + 2: the card's 24 + 8 take longer to make here)
static const char* test_getenv(const char* name) { return !std::strcmp(name, "RX_VK_TEXTURE_BLOCK_RESERVE") ? reserve_env : nullptr; }
#define getenv test_getenv

// (vk_vma.cpp's, as it has them)
const uint64_t kImageBlock = 32ull << 20;
VmaPool texture_pool = &large, texture_small_pool = &small;
std::atomic<uint64_t> spare_block_bytes[2]{};
std::mutex reap_mu;
std::condition_variable reap_done_cv;
int reaping = 0;
bool compact_in_pass = false, pass_waiting = false;
std::atomic<bool> compact_running{false};
VmaPool textures_pool() { return texture_pool; }   // (textures_pools_ahead's: the pools are made already here)

/* RESERVE */

[[noreturn]] static void finish(int code) { std::fflush(stdout); std::_Exit(code); }   // (the thread is detached)
#define CHECK(c, what) do { if (!(c)) { std::printf("FAIL: %s\n", what); finish(1); } } while (0)
static bool until(int ms, bool (*done)()) {
    for (int i = 0; i < ms; i++) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return done();
}
static uint64_t held(int i) { return spare_block_bytes[i].load() / (32 * kMB); }
static bool full() { return held(0) == 4 && held(1) == 2; }
static bool none() { return held(0) == 0 && held(1) == 0; }
static bool gone() { return none() && spares_live == 0 && st_spares_let_go == 6; }   // (their bytes, their blocks, the count)
/// create_image's two steps for a pool with spares: the blocks and the spares, else the block-making path as before
static bool make(Spares* s, uint64_t bytes, bool* in_frame = nullptr) {
    VkImageCreateInfo ci{bytes};
    VmaAllocationCreateInfo ai{0, VMA_MEMORY_USAGE_UNKNOWN, texture_pool, nullptr};
    VkImage image = nullptr;
    VmaAllocation a = nullptr;
    s->made_at.store(steady_ns(), std::memory_order_relaxed);
    const bool busy = s->making.load();
    if (spares_create(*s, ci, ai, image, a, nullptr)) {
        if (busy || s->making.load()) st_waited_spare++;
        return true;
    }
    const int before = made_on_main.load();
    const bool none_left = !s->bytes->load();
    const bool ok = vmaCreateImage(vma, &ci, &ai, &image, &a, nullptr) == VK_SUCCESS;
    // (create_image counts them so, a block made in the frame by the pool's blocks)
    if (busy || s->making.load()) st_waited_spare++;
    else if (made_on_main.load() > before) st_made_in_frame++, st_made_none_left += none_left;
    if (!ok) st_past_pools++;
    if (in_frame) *in_frame = made_on_main.load() > before;
    return ok;
}
int main(int argc, char** argv) {
    main_id = std::this_thread::get_id();
    if (argc > 1 && !std::strcmp(argv[1], "off")) {   // (RX_VK_TEXTURE_BLOCK_RESERVE=0: no thread, no spares, nothing tried)
        reserve_env = "0";
        CHECK(!spares_of(texture_pool) && !spares_of(texture_small_pool), "with RX_VK_TEXTURE_BLOCK_RESERVE=0 a pool has spares");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(!made_elsewhere && !spares_live && block_reserve_bytes() == 0, "with RX_VK_TEXTURE_BLOCK_RESERVE=0 a spare was made");
        CHECK(log_text.find("keep no spare blocks") != std::string::npos, "RX_VK_TEXTURE_BLOCK_RESERVE=0 is not logged");
        block_reserve_close();   // (no thread: at once)
        std::printf("texture block reserve, off: ok\n");
        finish(0);
    }
    Spares* s = spares_of(texture_pool);
    CHECK(s && spares_of(texture_small_pool) && !spares_of(nullptr), "the textures' pools have no spares");
    CHECK(log_text.find("keep spare blocks, made on a thread of their own: 4 of 32 MB (large), 2 of 32 MB (small)") != std::string::npos,
          "the reserve's start is not logged");
    CHECK(until(3000, full), "the thread did not make 4 + 2 spares");
    CHECK(made_on_main == 0 && made_elsewhere == 6 && spares_live == 6, "the spares were not made off the main thread, one block each");
    CHECK(block_reserve_bytes() == 6 * 32 * kMB, "the spares' bytes are not counted");
    // (a burst: 16 textures of 8 MB, four blocks' worth, the thread kept from making more (a compaction run): the spares' blocks,
    // no block made on the main thread)
    compact_running = true;
    for (int i = 0; i < 16; i++) CHECK(make(s, 8 * kMB), "a texture was not made");
    CHECK(made_on_main == 0 && st_spares_taken == 4 && held(0) == 0, "the burst made a block on the main thread, or took no spares");
    CHECK(deleted == 0, "a spare's block was destroyed instead of kept for the texture");
    bool in_frame = false;
    CHECK(make(s, 8 * kMB, &in_frame) && in_frame && made_on_main == 1 && st_made_in_frame == 1 && st_made_none_left == 1,
          "with no spare left the texture's block was not made as before");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(held(0) == 0 && made_elsewhere == 6, "a spare was made while a compaction run was under way");
    // (the run over: none left, so the thread makes them again at once, off the main thread)
    compact_running = false;
    CHECK(until(3000, full) && made_on_main == 1 && made_elsewhere == 10, "the thread did not make the spares again");
    // (a burst longer than the spares, a texture every 2 ms, never 100 ms quiet: the thread makes them again between the
    // textures once they run low, and the main thread makes (almost) no block of its own)
    {
        const int main_before = made_on_main.load(), ahead_before = made_elsewhere.load();
        for (int i = 0; i < 4 * 3; i++) CHECK(make(s, 8 * kMB), "a texture was not made");   // (the last block's room, then 2 more)
        for (int i = 0; i < 32; i++) {
            CHECK(make(s, 8 * kMB), "a texture was not made");
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(made_elsewhere - ahead_before >= 4, "the thread made no spare in the middle of a burst");
        CHECK(made_on_main - main_before <= 2, "a burst longer than the spares made its blocks on the main thread");
        CHECK(until(3000, full), "the thread did not make the spares again after the burst");
    }
    // (no spare for an image over a block; nor with VMA's heap at its budget, where Free would destroy the block it empties)
    VkImage image = nullptr;
    VmaAllocation a = nullptr;
    CHECK(!spares_create(*s, VkImageCreateInfo{33 * kMB}, VmaAllocationCreateInfo{0, 0, texture_pool, nullptr}, image, a, nullptr) &&
          held(0) == 4, "an image over a block took a spare");
    for (int i = 0; i < 3; i++) CHECK(make(s, 8 * kMB), "a texture was not made");   // (the pool's last room)
    const uint64_t budget = budget_bytes.load();
    budget_bytes = 1 * kMB;
    CHECK(!spares_create(*s, VkImageCreateInfo{32 * kMB}, VmaAllocationCreateInfo{0, 0, texture_pool, nullptr}, image, a, nullptr) &&
          held(0) == 4, "a texture took a spare with the heap at VMA's budget");
    budget_bytes = budget;
    // (a compaction pass open: no spare taken, none freed, even with the count past 90%; they go once it ends)
    {
        std::lock_guard rk(reap_mu);
        compact_in_pass = true;
    }
    CHECK(!spares_create(*s, VkImageCreateInfo{32 * kMB}, VmaAllocationCreateInfo{0, 0, texture_pool, nullptr}, image, a, nullptr) &&
          held(0) == 4, "a texture took a spare with a compaction pass open");
    test_used = 14 * kGB;   // (past 90% of 15 GB)
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    CHECK(full() && freed_in_pass == 0, "a spare was freed while a compaction pass was open");
    {
        std::lock_guard rk(reap_mu);
        compact_in_pass = false;
    }
    CHECK(until(3000, gone) && st_spares_let_go == 6, "the count past 90% did not let the spares go");
    // (and none made again soon, the count back down or not)
    test_used = 1 * kGB;
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK(none() && spares_live == 0, "a spare was made again right after they went");
    CHECK(freed_in_pass == 0 && reaping == 0, "a free was left counted in reaping");
    block_reserve_close();
    CHECK(spare_done, "the close did not stop the thread");
    std::printf("texture block reserve, on its thread: ok\n");
    finish(0);
}
"""


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit(where + " no longer has: " + needle)


def before(where, text, first, then):
    if not text.index(first) < text.index(then):
        raise SystemExit("%s: %s is no longer before %s" % (where, first, then))


def reserve_section(vma):
    start = vma.index("// ---- (longshot) The textures' pools' spare blocks (texture_block_reserve.h")
    close = block(vma, "void block_reserve_close() {")
    return vma[start:vma.index(close) + len(close)]


def check_source():
    vma = (VK / "vk_vma.cpp").read_text(encoding="utf-8")
    tex = (VK / "vk_texture.cpp").read_text(encoding="utf-8")
    main = (VK / "vk_main.cpp").read_text(encoding="utf-8")
    image = block(vma, "bool create_image(const VkImageCreateInfo& ci")
    # (a textures' pool with spares: its blocks and the spares first, then the path that makes a block, as it was)
    need("vk_vma.cpp: create_image()", image,
         ["Spares* const spare = textures ? spares_of(pool) : nullptr;",
          "if (spare) spare->made_at.store(steady_ns(), std::memory_order_relaxed);",
          "if (spare && spares_create(*spare, ci, pai, image, allocation, need)) {",
          "(pool != target_image_pool || target_pool_takes(ci, need)) && vmaCreateImage(vma, &ci, &pai, &image, &allocation,",
          # (what the log line counts: a block made in the frame after all, with none left; a wait for a spare being made;
          # one over a block, outside the pools)
          "if (spare && (busy || spare->making.load(std::memory_order_relaxed))) st_waited_spare++;",
          "else if (spare && pool_blocks(pool) > blocks) st_made_in_frame++, st_made_none_left += none_left;",
          "if (spare) st_past_pools++;"])
    before("vk_vma.cpp: create_image()", image, "spares_create(*spare", "target_pool_takes(ci, need)) && vmaCreateImage")
    create = block(vma, "bool spares_create(Spares& s")
    need("vk_vma.cpp: spares_create()", create,
         ["ai.flags |= VMA_ALLOCATION_CREATE_NEVER_ALLOCATE_BIT;", "texture_block_reserve::take(true,",
          "compact_in_pass || pass_waiting", "heap_over_budget(s.heap)", "reaping++;", "vmaFreeMemory(vma, spare);"])
    for first, then in (("texture_block_reserve::take(", "vmaFreeMemory(vma, spare);"), ("reaping++;", "vmaFreeMemory(vma, spare);"),
                        ("vmaFreeMemory(vma, spare);", "if (!--reaping) reap_done_cv.notify_all();")):
        before("vk_vma.cpp: spares_create()", create, first, then)
    need("vk_vma.cpp: spares_free_all()", block(vma, "int spares_free_all("),
         ["if (compact_in_pass || pass_waiting) return -1;", "reaping++;", "if (!--reaping) reap_done_cv.notify_all();"])
    need("vk_vma.cpp: spare_make()", block(vma, "VmaAllocation spare_make("),
         ["mr.size = s.block, mr.alignment = 1, mr.memoryTypeBits = UINT32_MAX;", "ai.pool = s.pool;", "vmaAllocateMemory("])
    need("vk_vma.cpp: spare_thread()", block(vma, "void spare_thread()"),
         ["texture_block_reserve::release(used, allowed)", "texture_block_reserve::refill(", "texture_block_reserve::quiet_needed(",
          "s.making.store(true, std::memory_order_relaxed);",
          "compact_running.load(std::memory_order_relaxed)", "spares_free_all(lk);\n    spare_done = true;"])
    need("vk_vma.cpp: spares_start()", block(vma, "bool spares_start()"),
         ['getenv("RX_VK_TEXTURE_BLOCK_RESERVE"), device_local_heap_bytes(), dev.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU',
          "spares[0].pool = texture_pool, spares[0].block = kImageBlock,",
          "spares[1].pool = texture_small_pool, spares[1].block = vram_size_class::kSmallBlockBytes,"])
    # (the pools' figures leave the spares out: kept_only and a compaction's start see the textures' blocks alone)
    usage = block(vma, "bool textures_pool_usage(")
    need("vk_vma.cpp: textures_pool_usage()", usage, ["spare_block_bytes[0].load(", "spare_block_bytes[1].load("])
    need("vk_vma.cpp: image_compact_begin()", block(vma, "bool image_compact_begin("),
         ["spare_block_bytes[0].load(", "compact_running.store(true, std::memory_order_relaxed);"])
    need("vk_vma.cpp: compact_over()", block(vma, "bool compact_over("), ["compact_running.store(false, std::memory_order_relaxed);"])
    # (the budget takes them off the count as it does the blocks' free space, and the arbiter's ask lets them go)
    frame = block(tex, "void texture_frame(uint64_t completed)")
    need("vk_texture.cpp: texture_frame()", frame, ["reclaim += block_reserve_bytes();"])
    before("vk_texture.cpp: texture_frame()", frame, "reclaim += block_reserve_bytes();", "const uint64_t pressure = used - std::min(used, reclaim);")
    registered = block(tex, "const bool account_registered = [] {")
    at = registered.index('add({"block reserve",')
    need("vk_texture.cpp: the block reserve's pool", registered[at:at + 400],
         ["r.held[VRAM] = r.reuse[VRAM] = block_reserve_bytes();", "}, 1,", "block_reserve_release();", "return 0;"])
    # (a spare is no texture's: a move the compaction finds no texture for is ignored, and VMA leaves its block alone)
    step = block(tex, "void compact_step(uint64_t completed)")
    need("vk_texture.cpp: compact_step()", step,
         ["Texture* t = f == by_allocation.end() ? nullptr : f->second;", "bool ok = t && t->image", "image_compact_ignore(i);"])
    need("vk_main.cpp: mkwvk_close_asked()", block(main, "void mkwvk_close_asked(void) {"), ["block_reserve_close();"])
    need("gpu/vk/switches.def", (VK / "switches.def").read_text(encoding="utf-8"), ["SW(RX_VK_TEXTURE_BLOCK_RESERVE, hw, int,"])
    return reserve_section(vma)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    section = check_source()
    with tempfile.TemporaryDirectory(prefix="texture-block-reserve-") as tmp:
        tmp = Path(tmp)
        flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(VK)]
        (tmp / "rules.cpp").write_text(RULES, encoding="utf-8")
        subprocess.run([args.cxx, *flags, str(tmp / "rules.cpp"), "-o", str(tmp / "rules")], check=True)
        subprocess.run([str(tmp / "rules")], check=True)
        (tmp / "reserve.cpp").write_text(FIXTURE.replace("/* RESERVE */", section), encoding="utf-8")
        subprocess.run([args.cxx, *flags, "-O1", "-pthread", "-Wno-unused-function", "-Wno-missing-field-initializers",
                        str(tmp / "reserve.cpp"), "-o", str(tmp / "reserve")], check=True)
        for case in ([], ["off"]):
            subprocess.run([str(tmp / "reserve"), *case], check=True, timeout=60)


if __name__ == "__main__":
    main()
