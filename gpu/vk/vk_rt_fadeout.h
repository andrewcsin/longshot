// What the game's cut-out programs discard beyond their texture's alpha, read from their SPIR-V (rt_fade_spirv.h), for the rays (docs/ray-tracing.md, "Cut-outs that fade out"; rt_fade_rule.h's rule).
// RX_VK_RT_ALPHA_FADEOUT=0|1 (default 0) and the control file's `fadeout=0|1` (RX_VK_RT_ALPHA_CTL) say whether an instance whose model the game mostly discards is taken by no ray. With 0 and no scene probe set
// nothing is evaluated: a cut-out draw costs one flag read. With a probe (RX_VK_RT_SCENE_BIG, _WHO or _CTL) the share is evaluated and told on the instance's line, with 0 it changes nothing.
#pragma once

#include <cstdint>
#include <vector>

#include "vk_rt.h"
#include "vk_rt_scene_big.h"

namespace mkwvk::rt::fadeout {

/// What a cut-out draw's program discards beyond the alpha, as the draw has it
struct Facts {
    float share = -1.0f, at_nearest = -1.0f, at_farthest = -1.0f;   // (0 all drawn to 1 nothing drawn; -1: the program is not read or has no extra term)
    bool hidden = false;                                            // (the rule left it out of every ray)
    const char* words = nullptr;                                    // (what the discard reads: lives as long as the program's record)
};

/// A program translated in this run (vk_progcache.cpp): a fragment stage of the cut family is read once now (it has no place in the cache file until the next start)
void program_translated(const Program& p, const std::vector<std::vector<uint32_t>>& spirv);

/// A camera-pass cut-out draw was noted: its facts. Evaluated only with the switch on or a scene probe set; `key` is the geometry's key, `g` its geometry, `m` the object's 3 x 4 matrix with its origin
Facts note(const NvnState& s, const Program& p, uint64_t key, const rt::big::Geom& g, const float m[12]);

/// The frame's top level was made: every 600 frames (while anything was evaluated) the line says what was drawn
void tick();

}  // namespace mkwvk::rt::fadeout
