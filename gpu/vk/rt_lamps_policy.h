// The lamp shadows' pure rules (vk_rt_lamps.cpp, docs/ray-tracing.md, Lamp shadows): which descriptor set a patched program takes, whether the
// device can bind it, and the rays' instance mask. Nothing of Vulkan here, so that tests/rt_lamp_spirv_test.cpp can run them without it.
#pragma once

#include <cstdint>

namespace rt_lamps {

/// The set after the game's own (0), global illumination's and the reflections' when the program has them
inline uint32_t set_index(bool after_gi, uint32_t refl_set) { return 1u + (after_gi ? 1u : 0u) + (refl_set ? 1u : 0u); }

/// A program that takes set `set` binds sets 0 .. set: the device's maxBoundDescriptorSets must be above it
inline bool sets_fit(uint32_t set, uint32_t max_bound) { return set < max_bound; }

/// The rays' instance mask: without opacity micromaps (cuts false) the cut classes would hit as whole triangles, so they go, unless the
/// rays test the cut-outs' baked bits themselves (alpha: rt::scene_alpha(), the ALPHA build of the function); a mask that leaves
/// nothing is the solid world and the characters
inline uint32_t ray_mask(uint32_t mask, bool cuts, bool alpha, uint32_t cut_classes, uint32_t solid) {
    if (cuts || alpha) return mask;
    const uint32_t m = mask & ~cut_classes;
    return m ? m : solid;
}

/// Which full-size colour target is the scene's: a frame's lit draws vote for the target they go into, and the one with the most is
/// the next frame's. The first one drawn into is not it everywhere: in Kakariko three lit draws go into another full-size target first
struct SceneVotes {
    struct Vote {
        void* target = nullptr;
        uint32_t id = 0;
        int draws = 0;
    };
    Vote votes[4];

    /// A lit draw into `target` (the texture, and its id); a frame's fifth target is not counted
    void count(void* target, uint32_t id) {
        for (Vote& v : votes)
            if (v.target == target || !v.target) {
                v.target = target, v.id = id, v.draws++;
                return;
            }
    }

    /// The target most draws went into (the earlier one of two with as many); null: none was counted
    const Vote* best() const {
        const Vote* most = nullptr;
        for (const Vote& v : votes)
            if (v.draws > (most ? most->draws : 0)) most = &v;
        return most;
    }
};

}   // namespace rt_lamps
