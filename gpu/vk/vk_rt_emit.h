// The emission census of the ray tracing scene (docs/ray-tracing.md, Emission census): which draws into the scene's colour emit light of their
// own (a glowing material that the game's lamp list has no lamp for), found by reading each fragment program once (rt_emit_spirv.h) and
// folding what it emits with the draw's own words. RX_VK_RT_EMIT_CENSUS=<n> reads every n-th frame; off, the hooks in vk_rt_scene.cpp cost
// one load (on()). It changes nothing.
#pragma once

#include <cstdlib>
#include <vector>

#include "rt_emit_policy.h"
#include "vk_rt.h"
#include "vk_shader.h"

namespace mkwvk::rt::emit {

inline uint32_t every() {
    static const uint32_t n = rt_emit::every_from(getenv("RX_VK_RT_EMIT_CENSUS"));
    return n;
}
inline bool on() { return every() != 0; }

/// A draw into the scene's colour, before it is recorded. Only the sampled frames do anything
void draw(const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at);

/// A program translated in this run (its code is in no file yet): read at once, so that a draw of it finds it
void program(const Program& p, const std::vector<std::vector<uint32_t>>& spirv);

}  // namespace mkwvk::rt::emit
