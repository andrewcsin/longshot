// Lantern lights (docs/ray-tracing.md, Lantern lights): a light for each instance of a geometry whose lit draws are the lanterns' program family, made
// from the glow parameters its material carries (rt_emitters_policy.h has the derivation and where the place comes from). They join the game's lamps
// in rt::lights() (vk_rt_lights.cpp), as sphere records marked as ours, and are shown in the Ray tracing: view row's Lamps picture.
// RX_VK_RT_EMITTERS=<0|1> (1 by default when RX_VK_RT_LIGHTS is on). RX_VK_RT_EMITTERS_LOG=<n>: the first n family draws, refused family draws and
// placed instances told in full, with the candidate blocks' words (off by default).
#pragma once

#include <vector>

#include "rt_emitters_policy.h"
#include "vk_rt.h"
#include "vk_shader.h"

namespace mkwvk::rt::emitters {

/// The switches, read once: RX_VK_RT_EMITTERS (with the lamp list read), RX_VK_RT_EMITTER_GAIN, _CUTOFF, _RANGE, _KEEP, _MAX
const rt_emitters::Tuning& tuning();
inline bool wanted() { return tuning().on; }

/// A lit draw of a material with a slot (vk_rt_scene.cpp material_note, after emission_note): records the glow of geometry `geo` when the fragment stage
/// `fs` is the lanterns' family. `last_scale`: the scale #727's last emission job for the slot had (the record's rgb is that times the mask's mean),
/// null when it has had none. Called with the switch on only
void glow(uint64_t geo, const NvnState& s, const Program& p, const Stage& fs, uint32_t slot, const float* last_scale);

/// An instance of geometry `geo` placed in the scene's top level with matrix m (3 x 4, row major): a light when the geometry's glow is known
void place(uint64_t geo, const float* m);

/// A lit draw the scene refused to take (its reason's name; the draw's instances and index count): counted, and told when it is of the family
void refused(const NvnState& s, const Program& p, const char* why, uint32_t instances, int32_t count);

/// The lights for the passes' list, `slots` at most, the ones that matter most to a camera at `eye` (rt_emitters_policy.h List::pick), as records
void pick(const float eye[3], uint32_t slots, std::vector<rt_lights::GpuLight>& out);
/// How many lights are held
uint32_t held();

}   // namespace mkwvk::rt::emitters
