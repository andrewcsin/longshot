"""The late pages' fix's stamp blocks at their budget (gpu/vk/vk_memory.cpp, RX_VK_LATE_STAMPS_RECLAIM): only a pool's death
let a block go, so the 64 MB filled within an area or two (with the blocks made ahead) and stayed full, and every late page
in a block not made by then made its capture wait, for the rest of the session. With the switch, at the budget the blocks
no capture found a late page in for kStampIdle recordings, and that no fix not done yet reads, are let go by value (as
stamps_drop_unused lets them go) for a late page's own block; the blocks made ahead fill it as before and let none go.

The stamps' declarations, stamp_room, stamp_block_make, stamp_blocks_around, late_stamps_ahead_on and stamp_blocks_reclaim
(with LatePage and late_pages) are taken from the source as they are and run with stand-ins for the buffers:
  - filled to the budget, the next block is refused while no block is idle for kStampIdle recordings (made, or a late page
    found in it since);
  - once some are idle they are let go (dead_stamps, by value: the recording now), counted in the budget until stamps_reap
    destroys them once their recording is done (the buffers never pass it: the new block waits for that), and the new block
    is made from a buffer of its own and starts as any block (since 0, in stamp_unfilled, no stamp address: its first
    capture waits);
  - too few idle to make room within the budget: none let go; and none while the room of blocks let go before is
    coming;
  - no look again before a block can be idle (stamp_reclaim_next), and one each recording while an idle block is kept for
    a fix;
  - a block a late page's fix reads before it is done (not recorded, or recorded and not done) is never let go;
  - the blocks made ahead fill the budget as before (stamp_block_make's ahead) and never look, idle blocks or not, while
    a late page's own block at the full budget, in the same recording, does (an idle block a capture could still merge
    from is not let go for a block made ahead, nor before the budget is full);
  - a pool's death (stamps_drop_unused) lets its blocks go by value, counted in the budget until destroyed as the idle
    ones (off: given back at once, as before); a live pool's blocks stay;
  - a held present's recording, older than the parts replayed past it (memory_recording_value, cut too): the blocks
    let go then wait for the newest recording begun (a pool's death's too, with the switch; off: as before);
  - a write-back stamping a block (stamp_address's use, memory_end_submission's call) dates it as a late page found in it,
    by the newest recording begun: not idle for kStampIdle recordings from then (a capture taken before that write-back
    is done may merge from its stamps); a lookup without the use, or the switch at 0, leaves its age alone;
  - a block last used after the GPU's progress at the newest capture taken (stamp_taken_done, late_fix_build's) is kept
    however idle, looked at again in the next recording;
  - RX_VK_LATE_STAMPS_RECLAIM=0: nothing let go, the blocks ahead fill the budget, the block after is refused (as before).
Then broken copies of the same source that must fail: a reused block keeping its old since and buffer, a block with a fix
pending let go, such a block not looked at again for a whole idle time, the next look put off past the oldest block's
idle time, the switch ignored (at the budget, or for a write-back's stamp), a block a write-back
stamps not dated by it or dated by a held present's older recording, blocks let go one recording after their last use,
the budget not given back, blocks let go though too few to make room, blocks let
go out of the budget before they are destroyed, a dead pool's blocks out of it before then, their room not given back when
they are, the blocks made ahead letting idle blocks go at the full budget or made as a late page's own, a late page's
own block taken as made ahead, more let go while room is coming, blocks let go
(idle, or a dead pool's) dated by a held present's older recording, a block made dated by it, the newest recording not
kept. A timing of the looks is printed, not checked.

late_fix_build, late_fix_pipe_ready and late_fix_emit are read as text: each late page's block is marked in use before any
block is made (a page found late only at the replay: its block made again if let go), the
switch's line is logged with the fix's own at the start, and the summary line counts the blocks let go. The end to end case
(a late page at the budget, through late_fix_build) is tests/test_late_fix_build.py's (aa).

python -I -B tests/test_late_stamps_reclaim.py [--cxx g++] [--no-broken]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include "gpu/vk/compat/longshot_env.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <set>
#include <unordered_map>
#include <vector>
#define CHECK(ok) do { if (!(ok)) { std::fprintf(stderr, "failed line %d: %s\n", __LINE__, #ok); std::exit(1); } } while (0)
using VkBuffer = uintptr_t;
using VkDevice = uintptr_t;
using VkDeviceAddress = uint64_t;
using VkBufferUsageFlags = uint32_t;
struct VmaAllocationT {};
using VmaAllocation = VmaAllocationT*;
constexpr uintptr_t VK_NULL_HANDLE = 0;
constexpr uint32_t VK_BUFFER_USAGE_TRANSFER_DST_BIT = 1, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT = 2,
                   VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT = 4;
constexpr int VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO = 0;
constexpr uint64_t kPageShift = 12;   // (vk_memory.cpp's: a stamp block's pages, StampBlock::page_since)
struct VkBufferDeviceAddressInfo {
    int sType;
    VkBuffer buffer = 0;
};
struct Dev { VkDevice device = 7; } dev;
VmaAllocationT one_alloc;
uint64_t buffers_made = 0;   // (buffers: handles from 0x1000 up, each one's device address the handle << 32)
bool create_device_buffer(uint64_t size, VkBufferUsageFlags, VkBuffer& buffer, VmaAllocation& allocation, bool = false) {
    CHECK(size == 1ull << 16);
    buffer = (VkBuffer)(0x1000 + buffers_made++);
    allocation = &one_alloc;
    return true;
}
uint64_t vkGetBufferDeviceAddress(VkDevice, const VkBufferDeviceAddressInfo* info) { return (uint64_t)info->buffer << 32; }
uint64_t buffers_destroyed = 0;
void destroy_buffer(VkBuffer, VmaAllocation) { buffers_destroyed++; }
void logf(const char*, ...) {}
struct Pool { uint64_t lo = 0, hi = 0; VkBuffer shadow = VK_NULL_HANDLE; };   // (vk_memory.cpp's, the fields read here)
std::map<uint64_t, Pool> imported;   // (the pools alive: stamps_drop_unused's)
uint64_t mem_rec_value = 0, mem_completed = 0, mem_rec_high = 0;
@MRV@
@DECLS@
std::vector<StampBlock> spare_blocks;   // (a broken copy's: blocks kept to be used again)
@HEAD@
@DROP@
@MAKE@
@AHEAD_ON@
@AROUND@
@LATE@

constexpr uint64_t kBlocks = kStampMax / kStampBlock;
uint64_t key_of(uint64_t guest) { return guest >> kStampShift; }
void reset() {
    stamp_blocks.clear(), stamp_pools.clear(), stamp_unfilled.clear(), dead_stamps.clear(), late_pages.clear();
    stamp_bytes = 0, st_lf_reclaimed = 0, stamp_reclaim_next = 0, mem_rec_value = mem_completed = mem_rec_high = 0, imported.clear();
    stamp_dying = 0, stamp_short_value = 0, buffers_destroyed = 0, stamp_let_go.clear();
    stamp_taken_done = UINT64_MAX;   // (every capture taken: the cases below but (10) are of the blocks' age)
}
void consistent() {   // (the budget's count and the pools' counts are the blocks'; the ones let go counted until destroyed)
    CHECK(stamp_bytes == stamp_blocks.size() * kStampBlock && stamp_bytes + stamp_dying <= kStampMax);
    uint64_t dying = 0;
    for (const DeadStamp& d : dead_stamps) dying += d.counted ? kStampBlock : 0;
    CHECK(dying == stamp_dying);
    std::unordered_map<uint64_t, int> pools;
    for (const auto& [key, b] : stamp_blocks) pools[b.pool]++;
    CHECK(pools.size() == stamp_pools.size());
    for (const auto& [lo, n] : pools) CHECK(stamp_pools.count(lo) && stamp_pools.at(lo) == n);
}
void fill(const Pool& a, uint64_t at) {   // (every block of a, made at recording at and filled by late_fix_emit)
    mem_rec_value = at;
    Pool p = a;
    for (uint64_t g = a.lo; g < a.hi; g += kStampBlock) stamp_block_make(p, g);
    stamp_unfilled.clear();
    for (auto& [key, b] : stamp_blocks) b.since = at + 1;
}
void found_late(uint64_t key) { stamp_blocks.at(key).late = mem_rec_value; }   // (late_fix_build's lookup of a late page's block)
void done_with(uint64_t v) {   // (the recordings to v done, the next one begun: late_fix_reap's stamps_reap)
    mem_rec_value = std::max(mem_rec_value, v + 1), mem_completed = v;
    stamps_reap();
}

int main() {
    const bool on = late_stamps_reclaim_on();
    CHECK(on == !std::getenv("RX_VK_LATE_STAMPS_RECLAIM"));
    CHECK(kStampIdle == 1024 && kBlocks == 1024);
    Pool a{0x4000000000ull, 0x4000000000ull + kStampMax, 0x51};   // (64 MB: every block of it fills the budget)
    Pool b{0x5000000000ull, 0x5000000000ull + (16ull << 20), 0x52};
    // (1) filled to the budget: the next block refused while none is idle for kStampIdle recordings
    reset();
    fill(a, 5000);
    CHECK(stamp_blocks.size() == kBlocks && stamp_bytes == kStampMax && stamp_pools.at(a.lo) == (int)kBlocks);
    consistent();
    mem_rec_value = 5001;
    stamp_block_make(b, b.lo);
    CHECK(!stamp_blocks.count(key_of(b.lo)) && dead_stamps.empty() && st_lf_reclaimed == 0);
    CHECK(stamp_reclaim_next == (on ? 5000 + kStampIdle : 0));   // (no look again before a block can be idle)
    mem_rec_value = 5500;   // (late pages found in every block but the first three of a)
    for (uint64_t g = a.lo + 3 * kStampBlock; g < a.hi; g += kStampBlock) found_late(key_of(g));
    mem_rec_value = 5000 + kStampIdle - 1;
    stamp_block_make(b, b.lo);
    CHECK(!stamp_blocks.count(key_of(b.lo)) && dead_stamps.empty() && st_lf_reclaimed == 0);   // (made 1023 recordings ago)
    CHECK(stamp_blocks.size() == kBlocks);
    // (2) once idle, the three let go by value and the new block made, from a buffer of its own, starting as any block
    mem_rec_value = 5000 + kStampIdle;
    const VkBuffer old[3] = {stamp_blocks.at(key_of(a.lo)).buf, stamp_blocks.at(key_of(a.lo + kStampBlock)).buf,
                             stamp_blocks.at(key_of(a.lo + 2 * kStampBlock)).buf};
    stamp_block_make(b, b.lo);
    if (!on) {   // (as before: nothing let go, the block refused, its late page's captures wait)
        CHECK(!stamp_blocks.count(key_of(b.lo)) && dead_stamps.empty() && st_lf_reclaimed == 0 && stamp_unfilled.empty());
        CHECK(stamp_blocks.size() == kBlocks && stamp_bytes == kStampMax);
    } else {
        CHECK(st_lf_reclaimed == 3 && dead_stamps.size() == 3);
        for (const DeadStamp& d : dead_stamps)
            CHECK(d.value == mem_rec_value && d.counted && (d.buf == old[0] || d.buf == old[1] || d.buf == old[2]));   // (by value: a
                                                                                                         // write-back recorded before may stamp it)
        for (int i = 0; i < 3; i++) CHECK(!stamp_blocks.count(key_of(a.lo + i * kStampBlock)));
        for (int i = 0; i < 3; i++) CHECK((stamp_let_go.at(key_of(a.lo + i * kStampBlock)) == std::pair{a.lo, a.shadow}));   // (made again for a page
        CHECK(stamp_let_go.size() == 3);                                                       // found at the replay)
        CHECK(stamp_blocks.count(key_of(a.lo + 3 * kStampBlock)));
        // (in the budget until destroyed: the new block waits for that, the buffers never past kStampMax)
        CHECK(!stamp_blocks.count(key_of(b.lo)) && stamp_bytes == kStampMax - 3 * kStampBlock && stamp_dying == 3 * kStampBlock);
        consistent();
        const uint64_t let_go = mem_rec_value;
        done_with(let_go - 1);   // (their recording not done yet: still there, no room, nothing more let go)
        stamp_block_make(b, b.lo);
        CHECK(dead_stamps.size() == 3 && buffers_destroyed == 0 && !stamp_blocks.count(key_of(b.lo)) && st_lf_reclaimed == 3);
        done_with(let_go);
        CHECK(dead_stamps.empty() && stamp_dying == 0 && buffers_destroyed == 3);
        stamp_block_make(b, b.lo);
        const StampBlock& nb = stamp_blocks.at(key_of(b.lo));
        CHECK(nb.since == 0 && nb.late == mem_rec_value && nb.pool == b.lo && nb.shadow == b.shadow);
        CHECK(nb.buf != old[0] && nb.buf != old[1] && nb.buf != old[2]);
        CHECK(stamp_unfilled.size() == 1 && stamp_unfilled[0] == key_of(b.lo));
        CHECK(stamp_address(b, b.lo) == 0);   // (not filled: no write-back stamps it and no fix reads it before late_fix_emit)
        CHECK(stamp_pools.at(a.lo) == (int)kBlocks - 3 && stamp_pools.at(b.lo) == 1 && stamps_in(b));
        consistent();
        stamp_block_make(b, b.lo + kStampBlock), stamp_block_make(b, b.lo + 2 * kStampBlock);   // (two more fit)
        CHECK(stamp_blocks.size() == kBlocks && stamp_bytes == kStampMax);
        stamp_block_make(b, b.lo + 3 * kStampBlock);   // (none idle now: refused, no look before 5500's blocks can be idle)
        CHECK(!stamp_blocks.count(key_of(b.lo + 3 * kStampBlock)) && stamp_reclaim_next == 5500 + kStampIdle && st_lf_reclaimed == 3);
        // (a key let go comes back with a late page: made again, from a new buffer, since 0: its first capture waits again)
        mem_rec_value = 5000 + 2 * kStampIdle;
        for (uint64_t g = a.lo + 4 * kStampBlock; g < a.hi; g += kStampBlock) found_late(key_of(g));
        for (int i = 0; i < 3; i++) found_late(key_of(b.lo + i * kStampBlock));
        stamp_block_make(a, a.lo);
        CHECK(st_lf_reclaimed == 4 && !stamp_blocks.count(key_of(a.lo + 3 * kStampBlock)));   // (the one idle since 5500 went)
        CHECK(!stamp_blocks.count(key_of(a.lo)) && stamp_dying == kStampBlock);
        done_with(mem_rec_value);
        stamp_block_make(a, a.lo);
        const StampBlock& back = stamp_blocks.at(key_of(a.lo));
        CHECK(back.since == 0 && back.pool == a.lo && back.buf != old[0] && back.buf != old[1] && back.buf != old[2]);
        consistent();
    }
    // (3) a block that a late page's fix reads before it is done is never let go, however idle
    reset();
    fill(a, 100);
    mem_rec_value = 100 + 3 * kStampIdle, mem_completed = mem_rec_value - 10;
    for (uint64_t g = a.lo + 4 * kStampBlock; g < a.hi; g += kStampBlock) found_late(key_of(g));
    const uint64_t k0 = key_of(a.lo), k1 = key_of(a.lo + kStampBlock), k2 = key_of(a.lo + 2 * kStampBlock),
                   k3 = key_of(a.lo + 3 * kStampBlock);
    late_pages[1].stamp_key = k0;                                           // (its fix not recorded yet)
    late_pages[2].stamp_key = k1, late_pages[2].fix_value = mem_rec_value - 1;   // (recorded, not done)
    late_pages[3].stamp_key = k2, late_pages[3].fix_value = mem_completed;       // (done)
    late_pages[4].fix_value = 0;                                            // (a snapshot's fix: no stamp block)
    stamp_block_make(b, b.lo);
    if (on) {
        const uint64_t V = mem_rec_value;
        CHECK(stamp_blocks.count(k0) && stamp_blocks.count(k1) && !stamp_blocks.count(k2) && !stamp_blocks.count(k3));
        CHECK(st_lf_reclaimed == 2 && !stamp_blocks.count(key_of(b.lo)) && stamp_dying == 2 * kStampBlock);
        CHECK(stamp_reclaim_next == V + 1);   // (a block kept for its fix: looked at again in the next recording)
        mem_rec_value++;   // (nothing done yet: the room of k2 and k3 coming, nothing more looked at or let go)
        stamp_block_make(b, b.lo);
        CHECK(!stamp_blocks.count(key_of(b.lo)) && st_lf_reclaimed == 2 && stamp_dying == 2 * kStampBlock);
        done_with(V);   // (the recording that let them go done, and with it the recorded fix)
        stamp_block_make(b, b.lo), stamp_block_make(b, b.lo + kStampBlock);   // (their room: full again)
        CHECK(stamp_blocks.count(key_of(b.lo)) && stamp_blocks.size() == kBlocks && stamp_dying == 0 && st_lf_reclaimed == 2);
        stamp_block_make(b, b.lo + 2 * kStampBlock);   // (k1's fix done: let go; k0's not recorded: kept)
        CHECK(stamp_blocks.count(k0) && !stamp_blocks.count(k1) && !stamp_blocks.count(key_of(b.lo + 2 * kStampBlock)));
        CHECK(st_lf_reclaimed == 3);
        done_with(mem_rec_value);
        stamp_block_make(b, b.lo + 2 * kStampBlock);
        CHECK(stamp_blocks.count(key_of(b.lo + 2 * kStampBlock)) && stamp_blocks.size() == kBlocks);
        mem_rec_value++;
        stamp_block_make(b, b.lo + 3 * kStampBlock);   // (k0's fix still not recorded: nothing else idle, refused)
        CHECK(stamp_blocks.count(k0) && !stamp_blocks.count(key_of(b.lo + 3 * kStampBlock)) && st_lf_reclaimed == 3);
        consistent();
    } else {
        CHECK(stamp_blocks.size() == kBlocks && !stamp_blocks.count(key_of(b.lo)) && st_lf_reclaimed == 0);
    }
    // (4) the blocks made ahead fill the budget, as before, and let none go there; a late page's own block at the full
    // budget looks (none idle yet: refused)
    reset();
    mem_rec_value = 50;
    for (int i = 0; i < 5; i++) {   // (5 pools of 16 MB, each made whole ahead: 1280 blocks wanted)
        Pool p{0x6000000000ull + (uint64_t)i * (16ull << 20), 0x6000000000ull + (uint64_t)(i + 1) * (16ull << 20), (VkBuffer)(0x60 + i)};
        stamp_blocks_around(p, p.lo + 0x123000);
    }
    CHECK(stamp_bytes == kStampMax);
    consistent();
    stamp_block_make(b, b.lo);   // (a late page's own block: none idle, refused)
    CHECK(!stamp_blocks.count(key_of(b.lo)) && st_lf_reclaimed == 0);
    if (on) {   // (every block idle now: the blocks made ahead let none go, a capture may merge from them)
        mem_rec_value = 50 + kStampIdle;
        Pool c{0x7000000000ull, 0x7000000000ull + (8ull << 20), 0x70};
        stamp_blocks_around(c, c.lo);
        CHECK(!stamps_in(c) && st_lf_reclaimed == 0 && dead_stamps.empty() && stamp_bytes == kStampMax);
        consistent();
    }
    // (6) at the full budget with an idle block: the blocks made ahead let none go, make none, look not; a late page's own
    // block, in the same recording, looks and lets it go; and none let go while the room of blocks let go before is coming
    if (on) {
        reset();
        mem_rec_value = 50;
        for (int i = 0; i < 3; i++) {   // (3 pools of 16 MB made whole ahead: three quarters)
            Pool p{0x6000000000ull + (uint64_t)i * (16ull << 20), 0x6000000000ull + (uint64_t)(i + 1) * (16ull << 20), (VkBuffer)(0x60 + i)};
            stamp_blocks_around(p, p.lo);
        }
        CHECK(stamp_bytes == kStampMax / 4 * 3);
        mem_rec_value = 60;
        for (int i = 0; i < 256; i++) stamp_block_make(b, b.lo + (uint64_t)i * kStampBlock);   // (late pages' own: the rest)
        CHECK(stamp_bytes == kStampMax);
        mem_rec_value = 50 + kStampIdle;   // (one block made ahead idle, the rest found late since)
        const uint64_t first = key_of(0x6000000000ull);
        for (const auto& [key, blk] : stamp_blocks)
            if (key != first && blk.late == 50) found_late(key);
        Pool c{0x7000000000ull, 0x7000000000ull + (8ull << 20), 0x70};
        stamp_blocks_around(c, c.lo);   // (made ahead at the full budget: none let go, none made, no look)
        CHECK(stamp_blocks.count(first) && dead_stamps.empty() && st_lf_reclaimed == 0 && !stamps_in(c));
        CHECK(stamp_short_value != mem_rec_value && stamp_reclaim_next <= mem_rec_value);
        stamp_block_make(c, c.lo);   // (a late page's own block at the full budget: the idle block makes room there)
        CHECK(st_lf_reclaimed == 1 && !stamp_blocks.count(first) && stamp_dying == kStampBlock && !stamps_in(c));
        consistent();
        const uint64_t let_go = mem_rec_value;
        mem_rec_value = 60 + kStampIdle;   // (b's blocks idle now too, the one let go not destroyed: none let go, room coming)
        stamp_block_make(c, c.lo);
        CHECK(st_lf_reclaimed == 1 && !stamps_in(c) && stamp_dying == kStampBlock && dead_stamps.size() == 1);
        done_with(let_go);
        stamp_block_make(c, c.lo);
        CHECK(stamps_in(c) && stamp_bytes == kStampMax && stamp_dying == 0 && st_lf_reclaimed == 1);
        consistent();
    }
    // (7) a pool's death (stamps_drop_unused): its blocks let go by value and, with the switch, counted in the budget until
    // destroyed, as the idle ones (the buffers never past kStampMax); off, given back at once, as before
    reset();
    fill(a, 7000);
    mem_rec_value = 7001;
    stamp_let_go[key_of(a.lo)] = {a.lo, a.shadow};   // (a block of a let go idle before: dropped with its pool, as main drops the block)
    stamps_drop_unused();   // (a not in imported: gone)
    CHECK(stamp_let_go.empty());
    CHECK(stamp_blocks.empty() && stamp_pools.empty() && stamp_bytes == 0 && dead_stamps.size() == kBlocks);
    CHECK(stamp_dying == (on ? kStampMax : 0) && dead_stamps.front().value == 7001 && dead_stamps.front().counted == on);
    consistent();
    stamp_block_make(b, b.lo);   // (on: no room until they are destroyed, and nothing more let go while it is coming)
    CHECK(stamp_blocks.count(key_of(b.lo)) == (on ? 0u : 1u) && st_lf_reclaimed == 0);
    done_with(7001);
    CHECK(dead_stamps.empty() && stamp_dying == 0 && buffers_destroyed == kBlocks);
    stamp_block_make(b, b.lo);
    CHECK(stamp_blocks.count(key_of(b.lo)) == 1);
    consistent();
    imported[b.lo] = b;   // (a live pool's blocks stay, and its blocks let go stay let go)
    stamp_let_go[key_of(b.lo + kStampBlock)] = {b.lo, b.shadow};
    stamps_drop_unused();
    CHECK(stamp_let_go.size() == 1);
    CHECK(stamp_blocks.count(key_of(b.lo)) == 1 && dead_stamps.empty());
    // (8) a held present's recording goes back to its older value (memory_recording_value) after parts replayed past it,
    // which may stamp a block: the blocks let go then (idle, or a pool's death) wait for the newest recording begun
    reset();
    fill(a, 8000);
    memory_recording_value(8000 + kStampIdle + 3, 0);   // (the parts past the held present)
    memory_recording_value(8000 + kStampIdle, 0);       // (the held present's own)
    CHECK(mem_rec_value == 8000 + kStampIdle && mem_rec_high == 8000 + kStampIdle + 3);
    stamp_block_make(b, b.lo);
    if (on) {
        CHECK(st_lf_reclaimed == kBlocks && dead_stamps.size() == kBlocks);
        for (const DeadStamp& d : dead_stamps) CHECK(d.value == 8000 + kStampIdle + 3);
        done_with(8000 + kStampIdle + 2);   // (the held present done, the newest part not: none destroyed)
        CHECK(buffers_destroyed == 0 && dead_stamps.size() == kBlocks);
        done_with(8000 + kStampIdle + 3);
        CHECK(buffers_destroyed == kBlocks && dead_stamps.empty() && stamp_dying == 0);
        memory_recording_value(8000 + kStampIdle + 9, 0);   // (again: parts past a held present, then its own)
        memory_recording_value(8000 + kStampIdle + 5, 0);
        stamp_block_make(b, b.lo);   // (made while the recording is the older one: its age the newest)
        CHECK(stamp_blocks.count(key_of(b.lo)) == 1 && stamp_blocks.at(key_of(b.lo)).late == 8000 + kStampIdle + 9);
    } else {
        CHECK(st_lf_reclaimed == 0 && dead_stamps.empty());
    }
    reset();
    fill(a, 8000);
    memory_recording_value(8005, 0), memory_recording_value(8001, 0);
    stamps_drop_unused();   // (a pool's death there: on, by the newest too; off, by mem_rec_value, as before)
    CHECK(dead_stamps.size() == kBlocks && dead_stamps.front().value == (on ? 8005u : 8001u));
    // (9) a write-back stamping a block (stamp_address with use: memory_end_submission's call) dates it, by the newest
    // recording begun, as a late page found in it: a capture taken before that write-back is done may merge from its
    // stamps at its take. A lookup without the use, or the switch at 0, leaves its age alone
    reset();
    fill(a, 100);
    memory_recording_value(100 + kStampIdle - 1, 0), memory_recording_value(100 + kStampIdle - 2, 0);   // (a held present's: older)
    CHECK(stamp_address(a, a.lo) != 0 && stamp_blocks.at(key_of(a.lo)).late == 100);
    CHECK(stamp_address(a, a.lo, true) == stamp_blocks.at(key_of(a.lo)).address);
    CHECK(stamp_blocks.at(key_of(a.lo)).late == (on ? 100 + kStampIdle - 1 : 100));
    CHECK(stamp_address(b, b.lo, true) == 0 && stamp_blocks.at(key_of(a.lo + kStampBlock)).late == 100);   // (no block of b's)
    mem_rec_value = 100 + 2 * kStampIdle - 2;   // (idle by then: every block but the one stamped at the newest recording)
    stamp_block_make(b, b.lo);
    if (on) {
        CHECK(st_lf_reclaimed == (int64_t)kBlocks - 1 && stamp_blocks.size() == 1 && stamp_blocks.count(key_of(a.lo)));
        consistent();
    } else {
        CHECK(st_lf_reclaimed == 0 && stamp_blocks.size() == kBlocks);
    }
    // (5) what it costs (printed, not checked): a look over a full budget with none idle; a refusal before the next look;
    // the worst look, every block idle and each read by one of 2000 fixes not recorded yet (one a recording, none let go)
    if (on) {
        using clk = std::chrono::steady_clock;
        reset();
        fill(a, 10);
        for (uint32_t i = 0; i < 2000; i++) late_pages[i].stamp_key = key_of(a.lo) + i % kBlocks;
        mem_rec_value = 20;
        stamp_block_make(b, b.lo);
        CHECK(stamp_reclaim_next == 10 + kStampIdle);
        const auto t0 = clk::now();
        for (int i = 0; i < 1000; i++) stamp_reclaim_next = 0, stamp_block_make(b, b.lo);
        const auto t1 = clk::now();
        for (int i = 0; i < 100000; i++) stamp_block_make(b, b.lo + (uint64_t)(i % 256) * kStampBlock);
        const auto t2 = clk::now();
        mem_rec_value = 10 + kStampIdle;
        for (int i = 0; i < 1000; i++, mem_rec_value++) stamp_block_make(b, b.lo);
        const auto t3 = clk::now();
        CHECK(!stamp_blocks.count(key_of(b.lo)) && st_lf_reclaimed == 0 && stamp_short_value == mem_rec_value - 1);
        std::printf("a look over %llu blocks, none idle: %.2f us; a refusal before the next look: %.1f ns; every block idle and "
                    "read by a fix not recorded (2000 late pages): %.2f us a look\n", (unsigned long long)kBlocks,
                    std::chrono::duration<double, std::micro>(t1 - t0).count() / 1000,
                    std::chrono::duration<double, std::nano>(t2 - t1).count() / 100000,
                    std::chrono::duration<double, std::micro>(t3 - t2).count() / 1000);
    }
    // (10) a block last used after the GPU's progress at the newest capture taken (stamp_taken_done) is kept, however idle:
    // a capture not taken yet may merge from its stamps. Looked at again in the next recording, let go once one is taken
    reset();
    fill(a, 100);
    stamp_taken_done = 99;   // (the newest capture taken was made with 99 done: one made since may read the blocks)
    mem_rec_value = 100 + kStampIdle;
    stamp_block_make(b, b.lo);
    if (on) {
        CHECK(st_lf_reclaimed == 0 && !stamp_blocks.count(key_of(b.lo)) && stamp_reclaim_next == mem_rec_value + 1);
        stamp_taken_done = 100, mem_rec_value++;   // (a capture made with 100 done taken)
        stamp_block_make(b, b.lo);
        CHECK(st_lf_reclaimed == (int64_t)kBlocks);
        consistent();
    } else {
        CHECK(st_lf_reclaimed == 0);
    }
    std::puts(on ? "ok (on)" : "ok (RX_VK_LATE_STAMPS_RECLAIM=0)");
    return 0;
}
'''

# (broken copies: each must fail with the switch on or off)
BROKEN = [
    ("a block used again keeps its old since and buffer",
     [("dead_stamps.push_back({it->second.buf, it->second.alloc, at, true});", "(void)at, spare_blocks.push_back(it->second);"),
      ("StampBlock b;\n    if (!create_device_buffer(",
       "StampBlock b;\n    if (!spare_blocks.empty()) b = spare_blocks.back(), spare_blocks.pop_back();\n    else if (!create_device_buffer(")]),
    ("a block whose fix is pending let go",
     [("{ return std::binary_search(fixing.begin(), fixing.end(), key); }", "{ (void)key; return false; }")]),
    ("a block kept for its fix not looked at again before a whole idle time",
     [("stamp_reclaim_next = kept ? mem_rec_value + 1 : next;", "(void)kept, stamp_reclaim_next = next;")]),
    ("the next look put off past the oldest block's idle time",
     [("else next = std::min(next, b.late + kStampIdle);", "else (void)0;")]),
    ("the switch ignored at the budget",
     [("if (late_stamps_reclaim_on() && !ahead && stamp_bytes + kStampBlock > kStampMax)",
       "if (!ahead && stamp_bytes + kStampBlock > kStampMax)")]),
    ("the blocks made ahead letting idle blocks go at the full budget",
     [("bool stamp_room(bool ahead) {", "bool stamp_room(bool) {\n    const bool ahead = false;")]),
    ("the blocks made ahead made as a late page's own", [("stamp_block_make(p, b, true);", "stamp_block_make(p, b);")]),
    ("a late page's own block taken as made ahead",
     [("uint64_t guest, bool ahead = false) {", "uint64_t guest, bool ahead = true) {")]),
    ("blocks let go one recording after their last use",
     [("if (b.late + kStampIdle <= mem_rec_value && b.late <= stamp_taken_done)",
       "if (b.late < mem_rec_value && b.late <= stamp_taken_done)")]),
    ("blocks let go while a capture made before their last use is not taken",
     [(" && b.late <= stamp_taken_done) idle", ") idle")]),
    ("a block kept for a capture not taken not looked at again before a whole idle time",
     [("next = std::min(next, mem_rec_value + 1);", "next = std::min(next, b.late + 2 * kStampIdle);")]),
    ("the budget not given back",
     [("        stamp_bytes -= kStampBlock;\n        if (--stamp_pools", "        if (--stamp_pools")]),
    ("blocks let go though too few to make room",
     [("if (stamp_bytes - idle.size() * kStampBlock + kStampBlock > kStampMax) {", "if (false) {")]),
    ("blocks let go out of the budget before they are destroyed",
     [("    stamp_dying += idle.size() * kStampBlock;\n", "")]),
    ("their room not given back when they are destroyed",
     [("        if (dead_stamps.front().counted) stamp_dying -= kStampBlock;\n", "")]),
    ("idle blocks let go dated by a held present's older recording",
     [("const uint64_t at = std::max(mem_rec_value, mem_rec_high);", "const uint64_t at = mem_rec_value;")]),
    ("a dead pool's blocks dated by a held present's older recording",
     [("counted ? std::max(mem_rec_value, mem_rec_high) : mem_rec_value", "mem_rec_value")]),
    ("a block made dated by a held present's older recording",
     [("b.late = std::max(mem_rec_value, mem_rec_high);", "b.late = mem_rec_value;")]),
    ("the newest recording not kept",
     [("    if (value > mem_rec_high) mem_rec_high = value;\n", "")]),
    ("a dead pool's blocks out of the budget before they are destroyed",
     [("        stamp_dying += counted ? kStampBlock : 0;\n", "")]),

    ("a block a write-back stamps not dated by it",
     [("std::max({it->second.late, mem_rec_value, mem_rec_high})", "it->second.late")]),
    ("a block a write-back stamps dated by a held present's older recording",
     [("std::max({it->second.late, mem_rec_value, mem_rec_high})", "std::max(it->second.late, mem_rec_value)")]),
    ("the switch ignored for a write-back's stamp",
     [("if (use && late_stamps_reclaim_on()) it->second.late", "if (use) it->second.late")]),
    ("a block let go not kept as let go", [("        stamp_let_go[key] = {it->second.pool, it->second.shadow};\n", "")]),
    ("a block let go kept without its shadow", [("{it->second.pool, it->second.shadow};", "{it->second.pool, VkBuffer{}};")]),
    ("a dead pool's blocks let go kept as let go",
     [("return pi == imported.end() || !pi->second.shadow;", "return (void)pi, false;")]),
    ("more let go while room is coming",
     [("if (late_stamps_reclaim_on() && !ahead && stamp_bytes + kStampBlock > kStampMax) stamp_blocks_reclaim();",
       "if (late_stamps_reclaim_on() && !ahead) stamp_blocks_reclaim();")]),
]


def need(text, what, needles):
    for n in needles:
        if n not in text:
            raise SystemExit("%s no longer has: %s" % (what, n))


def fixture(src):
    late = between(src, "struct LateFix {", "wb_cpu_words_fast::Stats st_cw_fast;")
    need(late, "the late pages' declarations", ["bool stamp_blocks_reclaim() {", "void stamps_reap() {"])
    return (FIXTURE
            .replace("@MRV@", block(src, "void memory_recording_value(uint64_t value, uint64_t completed) {"))
            .replace("@DECLS@", between(src, "constexpr unsigned kStampShift = 16;", "void stamps_drop_unused() {"))
            .replace("@HEAD@", between(src, "constexpr uint64_t kStampIdle = 1024;", "void stamp_block_make("))
            .replace("@DROP@", block(src, "void stamps_drop_unused() {"))
            .replace("@MAKE@", block(src, "void stamp_block_make(Pool& p, uint64_t guest, bool ahead = false) {"))
            .replace("@AHEAD_ON@", block(src, "bool late_stamps_ahead_on() {"))
            .replace("@AROUND@", block(src, "void stamp_blocks_around(Pool& p, uint64_t guest) {"))
            .replace("@LATE@", late))


def build(cxx, code, d, name):
    c = os.path.join(d, name + ".cpp")
    exe = os.path.join(d, name + ".exe")
    with open(c, "w", encoding="utf-8") as f:
        f.write(code)
    r = subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT), c, "-o", exe],
                       capture_output=True, text=True)
    return exe, r


def run(exe, off):
    env = {k: v for k, v in os.environ.items() if k not in ("RX_VK_LATE_STAMPS_RECLAIM", "RX_VK_LATE_STAMPS_AHEAD")}
    if off:
        env["RX_VK_LATE_STAMPS_RECLAIM"] = "0"
    return subprocess.run([exe], capture_output=True, text=True, env=env, timeout=120)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    ap.add_argument("--no-broken", action="store_true", help="skip the broken copies")
    a = ap.parse_args()
    src = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    on = block(src, "bool late_stamps_reclaim_on() {")
    need(on, "late_stamps_reclaim_on", ['env_on_or("RX_VK_LATE_STAMPS_RECLAIM", 1)', "RX_VK_LATE_STAMPS_RECLAIM=0"])
    lfb = block(src, "bool late_fix_build(Capture& c) {")
    need(lfb, "late_fix_build", [   # (each late page's block in use before any is made; one found late only at the replay
                                 # made again if let go)
                                 "if (late_stamps_reclaim_on())\n            for (uint32_t i : c.late)\n"
                                 "                if (const auto sb = stamp_blocks.find(((uint64_t)c.pages[i] << kPageShift) >> "
                                 "kStampShift); sb != stamp_blocks.end())\n                    sb->second.late = std::max(mem_rec_value, mem_rec_high);\n"
                                 "        for (uint32_t i : c.late) {",
                                 "remake = sb == stamp_blocks.end() && late_stamps_reclaim_on() && lg != stamp_let_go.end() &&\n"
                                 "                             lg->second == std::pair{p->lo, p->shadow};",
                                 "if (remake && !diffed) stamp_block_make(*p, a);",
                                 # (the capture taken: stamp_blocks_reclaim keeps no block one not taken may read)
                                 "    st_lf_takes++;\n    stamp_taken_done = std::max(stamp_taken_done, c.late_done);"])
    need(block(src, "bool late_fix_pipe_ready() {"), "late_fix_pipe_ready", ["if (ok) late_stamps_reclaim_on();"])
    emit = block(src, "void late_fix_emit() {")
    need(emit, "late_fix_emit's summary line", ["%llu KB), %lld let go idle;", "(long long)st_lf_reclaimed,",
                                                "st_lf_part_fell = st_lf_reclaimed = 0;"])
    reclaim = block(src, "bool stamp_blocks_reclaim() {")
    need(reclaim, "stamp_blocks_reclaim", ["const uint64_t at = std::max(mem_rec_value, mem_rec_high);",
                                           "dead_stamps.push_back({it->second.buf, it->second.alloc, at, true});"])
    need(block(src, "void late_fix_reap() {"), "late_fix_reap", ["    stamps_reap();\n"])   # (the room given back)
    # (the diff write-back's stamp dates its block: its one call, with the use; stamp_address named nowhere else)
    need(block(src, "void memory_end_submission(VkCommandBuffer cmd, uint64_t part) {"), "memory_end_submission",
         ["st = stamp_address(*p, g, true);"])
    if len(re.findall(r"\bstamp_address\s*\(", src)) != 2:
        raise SystemExit("stamp_address: its definition and memory_end_submission's call only (a lookup without the use "
                         "would leave a stamped block's age alone)")
    sw = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    need(sw, "switches.def", ["SW(RX_VK_LATE_STAMPS_RECLAIM, kill, bool,"])
    code = fixture(src)
    failed = False
    with tempfile.TemporaryDirectory(prefix="late-stamps-reclaim-") as d:
        exe, r = build(a.cxx, code, d, "t")
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("compile failed")
        for off in (False, True):
            r = run(exe, off)
            print((r.stdout + r.stderr).strip())
            if r.returncode:
                raise SystemExit("FAIL" + (" (RX_VK_LATE_STAMPS_RECLAIM=0)" if off else ""))
        if not a.no_broken:
            for i, (what, edits) in enumerate(BROKEN):
                bad = code
                for old, new in edits:
                    if bad.count(old) != 1:
                        raise SystemExit("broken copy %r: %r is not in the fixture once" % (what, old))
                    bad = bad.replace(old, new)
                exe, r = build(a.cxx, bad, d, "broken%d" % i)
                if r.returncode:
                    print("broken copy %r did not compile:\n%s" % (what, r.stdout + r.stderr))
                    failed = True
                    continue
                res = [run(exe, off) for off in (False, True)]
                caught = [x for x in res if x.returncode]
                line = caught[0].stderr.strip().splitlines()[-1] if caught and caught[0].stderr.strip() else ""
                print("broken copy %r: %s%s" % (what, "caught" if caught else "NOT CAUGHT", (" (" + line + ")") if line else ""))
                failed |= not caught
    if failed:
        raise SystemExit("FAIL: a broken copy passed")
    print("ok: test_late_stamps_reclaim")


if __name__ == "__main__":
    main()
