// Lantern lights (docs/ray-tracing.md, Lantern lights): a light for each lit draw of the lanterns' program family, made from the glow parameters its
// material carries (rt_emitters_policy.h has the derivation). They join the game's lamps in rt::lights() (vk_rt_lights.cpp), as sphere records
// marked as ours, and are shown in the Ray tracing: view row's Lamps picture. RX_VK_RT_EMITTERS=<0|1> (1 by default when RX_VK_RT_LIGHTS is on).
#pragma once

#include <vector>

#include "rt_emitters_policy.h"
#include "vk_rt.h"

namespace mkwvk::rt::emitters {

/// The switches, read once: RX_VK_RT_EMITTERS (with the lamp list read), RX_VK_RT_EMITTER_GAIN, _CUTOFF, _RANGE, _KEEP
const rt_emitters::Tuning& tuning();
inline bool wanted() { return tuning().on; }

/// A lit draw of the scene (vk_rt_scene.cpp's material_note, beside the textured hits' hook): a light when its fragment stage is the lanterns' family.
/// The object's matrix is read from the draw's object block as the scene's instances take it. Called with the switch on only
void lit_draw(const NvnState& s, const Program& p);

/// The lights for the passes' list, `slots` at most, the ones that matter most to a camera at `eye` (rt_emitters_policy.h List::pick), as records
void pick(const float eye[3], uint32_t slots, std::vector<rt_lights::GpuLight>& out);
/// How many lights are held
uint32_t held();

}   // namespace mkwvk::rt::emitters
