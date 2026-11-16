// The lamp shadows' pure rules (vk_rt_lamps.cpp, docs/ray-tracing.md, Lamp shadows): which descriptor set a patched program takes, whether the
// device can bind it, and the rays' instance mask. Nothing of Vulkan here, so that tests/rt_lamp_spirv_test.cpp can run them without it.
#pragma once

#include <cstdint>

namespace rt_lamps {

/// The set after the game's own (0), global illumination's and the reflections' when the program has them
inline uint32_t set_index(bool after_gi, uint32_t refl_set) { return 1u + (after_gi ? 1u : 0u) + (refl_set ? 1u : 0u); }

/// A program that takes set `set` binds sets 0 .. set: the device's maxBoundDescriptorSets must be above it
inline bool sets_fit(uint32_t set, uint32_t max_bound) { return set < max_bound; }

/// The rays' instance mask: without opacity micromaps (cuts false) the cut classes would hit as whole triangles, so they go; a mask
/// that leaves nothing is the solid world and the characters
inline uint32_t ray_mask(uint32_t mask, bool cuts, uint32_t cut_classes, uint32_t solid) {
    if (cuts) return mask;
    const uint32_t m = mask & ~cut_classes;
    return m ? m : solid;
}

}   // namespace rt_lamps
