// (longshot) The sparse mirrors' binds kept out of the frames (vk_memory.cpp, RX_VK_MIRROR_SPARSE), apart from Vulkan so that
// tests/test_sparse_smooth.py can run them.
//
// RX 6800, Windows 11, AMD 26.10.1: an area's arrival spent ~65 ms of the replay's time in vkQueueBindSparse (in the driver's
// NtGdiDdDDIUpdateGpuVirtualAddress, dev.present_mu held), one bind for each new mirror; and 2-8 s after it, frames of 40-110 ms
// with the replay idle and the GPU's queue waiting on the binds' timeline, one right after "171 mirrors given back (1475 MB)":
// the idle sweep gave back every mirror past kLongIdle at once, the spares' unbinding of all of them went in one bind, and every
// submission of recordings waited for the latest bind, that unbinding too, though nothing the GPU runs after it reaches a freed
// mirror's buffer. So:
//   - a submission waits for the binds that give memory (a new mirror's blocks, a block wanted again, a released block's
//     unbinding), not for a freed mirror's: RX_VK_SPARSE_UNBIND_ASYNC=0 waits for every one, as before (needed_after); a
//     spare's next bind waits for its unbinding on the queue (spare_wait);
//   - the idle sweep gives back RX_VK_MIRROR_GIVE_BACK_MB (kGiveBackMb) of long-idle mirrors at most, the rest at the next
//     sweeps; mirrors given back for room are never held (give_back_now);
//   - the new mirrors made at a submission's start have their blocks bound together, up to RX_VK_SPARSE_BIND_BATCH_MB
//     (kBindBatchMb) a bind (bind_batch_flush).
#pragma once

#include <algorithm>
#include <cstdint>

namespace sparse_smooth {

/// The long-idle mirrors one sweep gives back at most, in MB, where RX_VK_MIRROR_GIVE_BACK_MB does not say (0 there: no cap)
constexpr uint64_t kGiveBackMb = 256;
/// The new mirrors' blocks one bind takes at most, in MB, where RX_VK_SPARSE_BIND_BATCH_MB does not say (0 there: each
/// mirror's own bind, as before)
constexpr uint64_t kBindBatchMb = 64;

/// Whether an idle mirror goes at this sweep: one for room always (a wanted mirror waits for that room); one idle past the long
/// limit while the sweep has given back less than `cap` bytes of those (0: no cap), so the first of them always goes
inline bool give_back_now(bool for_room, bool long_idle, uint64_t given, uint64_t cap) {
    if (for_room) return true;
    return long_idle && (!cap || given < cap);
}

/// Whether the new mirrors' binds collected so far (`pending` bytes, cap > 0) go to the driver before one of `adding` bytes
/// joins them. A mirror larger than the cap is bound alone
inline bool bind_batch_flush(uint64_t pending, uint64_t adding, uint64_t cap) {
    return pending && pending + adding > cap;
}

/// The value a bind leaves for the submissions of recordings to wait for: the value it signals when work after it may reach
/// what it binds or unbinds (`needed`), else the one before (`all`: every bind, as before)
inline uint64_t needed_after(uint64_t needed_before, uint64_t signaled, bool needed, bool all) {
    return needed || all ? std::max(needed_before, signaled) : needed_before;
}

/// The value on the binds' timeline a bind into a spare waits for first: the spare's unbinding (`after`) while the GPU has
/// not reached it (`done`); 0: none
inline uint64_t spare_wait(uint64_t after, uint64_t done) {
    return after > done ? after : 0;
}

} // namespace sparse_smooth
