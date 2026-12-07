// (longshot) The GPU's clock on the Steam Deck (vk_gpu_clock.cpp; the rules: gpu_clock.h): amdgpu's stable power state, asked
// by an amdgpu context of the renderer's own and held while the game runs.
#pragma once

#include <atomic>
#include <cstdint>

namespace mkwvk {

/// (RX_VK_GPU_CLOCK=adaptive: gpu_clock.h Adapt) on while the state follows the game's waits: they are timed only then
extern std::atomic<bool> gpu_clock_adapting;
/// (the same) the game's waits for the GPU so far, ns (vk_replay.cpp game_wait, game_skip_tail_wait)
extern std::atomic<int64_t> gpu_clock_wait_ns;
inline void gpu_clock_waited(int64_t ns) { gpu_clock_wait_ns.fetch_add(ns, std::memory_order_relaxed); }

/// Once, after the device is made: when RX_VK_GPU_CLOCK asks for it, read the device's power level and, where gpu_clock::choose
/// says so, hold amdgpu's stable power state until the game ends (Linux; elsewhere nothing); adaptive: the state then follows
/// the game's waits for the GPU (gpu_clock.h Adapt) on a thread of its own. drm: the device has VK_EXT_physical_device_drm,
/// which says which render node is its own. One log line either way on an AMD GPU when asked; adaptive, one at each change
void gpu_clock_device_created(bool drm);

} // namespace mkwvk
