// Pure policy helpers for NVN2 memory pool flags on PC discrete-memory GPUs (gpu/vk/vk_memory.cpp).
// tests/test_pool_flags.py
#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>

namespace pool_flags_policy {

// NVNmemoryPoolFlags bits from gpu/render/nvn_api.h:
//   NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS = 0x1
//   NVN_MEMORY_POOL_FLAGS_PHYSICAL      = 0x100
constexpr uint32_t kCpuNoAccess = 0x1u;
constexpr uint32_t kPhysical = 0x100u;

// A pool marked CPU_NO_ACCESS or PHYSICAL is never CPU-mapped by the game after initialization
// (except explicit host writes via nvn_gpu_write such as packaged textures, which are forwarded
// separately). On PC it does not need eager submit-time captures or GPU-to-CPU write-backs.
inline bool is_gpu_only(uint32_t flags) {
    return (flags & (kCpuNoAccess | kPhysical)) != 0;
}

// True iff [lo, hi) is non-empty and completely covered by known GPU-only pools in a sorted
// GuestPool sequence (elements have .lo, .hi, .nvn_flags), with no gaps or CPU-accessible pools.
template <class PoolRange>
inline bool range_all_gpu_only(uint64_t lo, uint64_t hi, const PoolRange& pools) {
    if (lo >= hi || pools.empty()) return false;
    auto it = std::upper_bound(pools.begin(), pools.end(), lo,
                               [](uint64_t a, const auto& p) { return a < p.lo; });
    while (it != pools.begin() && std::prev(it)->hi > lo) --it;
    uint64_t pos = lo;
    for (; it != pools.end() && it->lo < hi; ++it) {
        if (it->hi <= lo) continue;
        if (!is_gpu_only(it->nvn_flags)) return false;
        if (it->lo <= pos && it->hi > pos) pos = it->hi;
    }
    return pos >= hi;
}

} // namespace pool_flags_policy
