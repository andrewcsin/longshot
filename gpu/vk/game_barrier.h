// (longshot) Which barrier the replay records for the game's nvnCommandBufferBarrier, from its NVN bits alone (vk_replay.cpp
// NOP_BARRIER; the barrier itself: vk_texture.cpp game_fragment_barrier). No Vulkan, no switch and no global here:
// tests/test_game_barrier.py includes this header and runs every combination of the bits through it.
//
// What each bit asks for (gpu/render/nvn_api.h NVNbarrierBits; the Maxwell methods each becomes are named in suyu's
// gpu/third_party/suyu/video_core/maxwell_3d_regs.h: wait_for_idle 0x110, fragment_barrier 0xDE0, tiled_cache_barrier
// 0xF7C, the texture and shader cache invalidations):
//   ORDER_PRIMITIVES (0x1)           later work of every stage waits for all earlier work (wait_for_idle)
//   ORDER_FRAGMENTS (0x2)            later fragment work waits for earlier fragment work (fragment_barrier); later geometry
//                                    work may start before it is done
//   ORDER_FRAGMENTS_TILED (0x4)      the same, for the fragments of one tile of the tiled cache (tiled_cache_barrier)
//   ORDER_INDIRECT_DATA (0x8)        later indirect arguments and command fetch wait for all earlier work
//   INVALIDATE_TEXTURE (0x10)        the texture cache dropped: later texture reads see what earlier work wrote
//   INVALIDATE_SHADER (0x20)         the shader caches dropped: code, constants and global (storage) memory
//   INVALIDATE_TEXTURE_DESCRIPTOR (0x40), INVALIDATE_ZCULL (0x80)
// A barrier whose bits are only ORDER_FRAGMENTS, ORDER_FRAGMENTS_TILED and INVALIDATE_TEXTURE asks for nothing past "later
// fragments see what earlier work wrote": Vulkan's barrier from every earlier write to the fragment-side stages (the same one
// a draw pass after draw passes starts with, vk_texture.cpp pass_start_barrier). Every other bit, an unknown one and no bit
// at all keep the full barrier (all commands to all commands), as every barrier of the game's had before.
#pragma once

#include <cstdint>

#include "../render/nvn_api.h"   // (NVN's constants: C)

namespace game_barrier {

enum class Kind { Full, Fragments };

/// The bits a fragments-only barrier may hold
constexpr uint32_t kFragmentBits =
    NVN_BARRIER_ORDER_FRAGMENTS_BIT | NVN_BARRIER_ORDER_FRAGMENTS_TILED_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT;

/// The barrier the game's bits ask for: Fragments when they are a non-empty set of kFragmentBits, else Full
constexpr Kind kind(int32_t bits) {
    const uint32_t b = (uint32_t)bits;
    return b != 0 && (b & ~kFragmentBits) == 0 ? Kind::Fragments : Kind::Full;
}

} // namespace game_barrier
