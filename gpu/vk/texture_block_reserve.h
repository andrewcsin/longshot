// (longshot) The textures' pools' spare blocks (vk_vma.cpp, RX_VK_TEXTURE_BLOCK_RESERVE): the rules, apart from Vulkan so that
// tests/test_texture_block_reserve.py can run them.
//
// A texture whose pool has no room makes VMA make a block: a vkAllocateMemory on the replay thread. On an RX 6800 (AMD's Windows
// driver 26.10.1) an image made where a block had room took 0.01-0.1 ms, one that made its block 2-115 ms (5-20 mostly), and an
// area entered made 15-47 of them (the textures' pool from 24 to 39 blocks at one load, 40 to 87 at another): stutters of 120-530 ms.
// So a thread of its own keeps a few whole blocks in each textures' pool, each held by one allocation of the block's size (a
// spare). A texture that finds no room in the blocks frees a spare and takes its block, which VMA keeps empty for it
// (VmaBlockVector::Free keeps the one empty block it has), and the thread makes another while no texture is being made.
#pragma once

#include <cstdint>
#include <cstdlib>

#include "vram_compact.h"

namespace texture_block_reserve {

/// The spare blocks of each pool: the large textures' (vk_vma.cpp texture_pool) and the small ones' (texture_small_pool)
struct Sizes {
    uint32_t large = 0, small = 0;
    bool any() const { return large || small; }
};

/// The heaps from which a card has spares, more, and the most: a little under 8, 12 and 16 GiB, as an 8 GB card reports
/// 8176-8188 MB, a 12 GB one 12272-12288 and a 16 GB one 16368
inline constexpr uint64_t kSomeHeap = 15ull << 29;   // (7.5 GiB)
inline constexpr uint64_t kMoreHeap = 23ull << 29;   // (11.5 GiB)
inline constexpr uint64_t kMostHeap = 15ull << 30;   // (15 GiB)
inline constexpr uint32_t kMaxBlocks = 64;           // (the switch's most, a pool)

/// By the card: 24 large and 8 small from 16 GB (1 GB of 32 MB blocks), 12 and 4 from 12 GB, 2 and 1 from 8 GB, none under it
/// or on an integrated GPU (its heap is the PC's RAM, which the game needs too: as for the blocks made at the start,
/// vram_compact::blocks_at_start). An RX 6800 (16 GB) across six areas took 218 spares with 24 + 12 and had the small pool's
/// down to 11 of 12 at most; with 4 + 2 the large ones were gone within each area's first frames
inline Sizes by_card(uint64_t heap, bool integrated) {
    if (integrated || heap < kSomeHeap) return {};
    if (heap < kMoreHeap) return {2, 1};
    if (heap < kMostHeap) return {12, 4};
    return {24, 8};
}

/// RX_VK_TEXTURE_BLOCK_RESERVE as the environment has it: unset (or not a number) is by_card; 0 none; n is n large and a third
/// as many small (rounded up), n at most kMaxBlocks
inline Sizes sizes(const char* env, uint64_t heap, bool integrated) {
    if (!env || !*env) return by_card(heap, integrated);
    char* end = nullptr;
    const long n = std::strtol(env, &end, 10);
    if (end == env || *end || n < 0) return by_card(heap, integrated);
    const uint32_t large = n > (long)kMaxBlocks ? kMaxBlocks : (uint32_t)n;
    return {large, (large + 2) / 3};
}

/// The time with no texture made in a pool after which the thread makes its next spare there: a spare is made under VMA's lock
/// of the pool (VmaBlockVector::Allocate holds it through vkAllocateMemory), and a texture made there meanwhile waits for it.
/// The fewer are left, the shorter: under half kQuickMs, under a quarter none. A texture that waits for a spare being made waits
/// for what is left of one vkAllocateMemory, and with none left the next texture with no room would make the block itself, the
/// whole of it, in the frame: so as an area comes in (texture after texture, with no 100 ms between them) the spares are made
/// again between them instead of running out
inline constexpr uint64_t kQuietMs = 100, kQuickMs = 20;
inline uint64_t quiet_needed(uint32_t have, uint32_t want) {
    if ((uint64_t)have * 2 >= want) return kQuietMs;
    return (uint64_t)have * 4 >= want ? kQuickMs : 0;
}
/// And the time after the spares were let go (the count near the allowance) before any is made again
inline constexpr uint64_t kRestMs = 30000;

/// Whether the thread makes one more spare in a pool that has `have` of `want`: not while a compaction run is under way (it gives
/// the pool's blocks back), not until the pool has been quiet for quiet_needed and kRestMs have passed since the spares were let go,
/// and only while the driver's count with the spares still missing stays under the line where the spares are let go (pressed:
/// 90% of the allowance), so that making them never takes the count there. Not with no allowance known
inline bool refill(uint32_t have, uint32_t want, uint64_t used, uint64_t allowed, uint64_t block, bool compacting, uint64_t quiet_ms,
                   uint64_t since_release_ms) {
    if (have >= want || !allowed || !block || compacting) return false;
    if (quiet_ms < quiet_needed(have, want) || since_release_ms < kRestMs) return false;
    return !vram_compact::pressed(used + (uint64_t)(want - have) * block, allowed);
}

/// Whether every spare goes now: the driver's count past 90% of its allowance (vram_compact::pressed), where the texture budget's
/// rules begin to take textures; the arbiter's ask (mem_account.h) lets them go too
inline bool release(uint64_t used, uint64_t allowed) { return vram_compact::pressed(used, allowed); }

/// Whether an image the pool's blocks have no room for (out_of_room: VMA's VK_ERROR_OUT_OF_DEVICE_MEMORY with
/// VMA_ALLOCATION_CREATE_NEVER_ALLOCATE_BIT) takes a spare's block: one is there, the image fits a block (image_bytes, 0: not
/// known), no compaction pass is open (its moves may name a spare, which is not freed until the pass ends, as the reaper's
/// images are not), and the heap is within VMA's budget (over it, VMA's Free destroys the block it empties instead of keeping it)
inline bool take(bool out_of_room, uint32_t have, uint64_t image_bytes, uint64_t block, bool pass_open, bool over_budget) {
    return out_of_room && have && image_bytes <= block && !pass_open && !over_budget;
}

}   // namespace texture_block_reserve
