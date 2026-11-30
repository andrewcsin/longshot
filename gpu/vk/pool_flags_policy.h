// Pure policy helpers for NVN2 memory pool flags on PC discrete-memory GPUs (gpu/vk/vk_memory.cpp).
// tests/test_pool_flags.py
#pragma once

#include <algorithm>
#include <cstdint>

namespace pool_flags_policy {

// NVNmemoryPoolFlags bits from gpu/render/nvn_api.h:
//   NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS = 0x1
//   NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED  = 0x2
//   NVN_MEMORY_POOL_FLAGS_CPU_CACHED    = 0x4
//   NVN_MEMORY_POOL_FLAGS_PHYSICAL      = 0x100
constexpr uint32_t kCpuNoAccess = 0x1u;

// Only CPU_NO_ACCESS pools are inaccessible to the guest CPU (PHYSICAL pools such as
// 0x104 = CPU_CACHED | PHYSICAL can still be mapped via nvnMemoryPoolMap). On PC,
// CPU_NO_ACCESS pools skip eager submit-time captures and GPU-to-CPU write-backs,
// while explicit host writes via nvn_gpu_write are forwarded separately.
inline bool is_gpu_only(uint32_t flags) {
    return (flags & kCpuNoAccess) != 0;
}

// Sets each pool's .reach to the largest .hi of it and every pool before it, in a sequence sorted by .lo: the host's
// pools may overlap, so a long pool can cover an address past shorter ones that start after it (range_all_gpu_only).
template <class PoolRange>
inline void set_reach(PoolRange& pools) {
    uint64_t reach = 0;
    for (auto& p : pools) p.reach = reach = std::max(reach, p.hi);
}

// True iff [lo, hi) is non-empty and completely covered by known GPU-only pools in a sorted
// GuestPool sequence (elements have .lo, .hi, .nvn_flags and set_reach's .reach), with no gaps or CPU-accessible pools.
template <class PoolRange>
inline bool range_all_gpu_only(uint64_t lo, uint64_t hi, const PoolRange& pools) {
    if (lo >= hi || pools.empty()) return false;
    // (the first pool whose reach passes lo: every one before it ends at or before lo; one after it may still be a long
    // pool that started before a short one, [0, 100) before [10, 20) for [40, 50))
    auto it = std::partition_point(pools.begin(), pools.end(), [lo](const auto& p) { return p.reach <= lo; });
    uint64_t pos = lo;
    for (; it != pools.end() && it->lo < hi; ++it) {
        if (it->hi <= lo) continue;
        if (!is_gpu_only(it->nvn_flags)) return false;
        if (it->lo <= pos && it->hi > pos) pos = it->hi;
    }
    return pos >= hi;
}

} // namespace pool_flags_policy
