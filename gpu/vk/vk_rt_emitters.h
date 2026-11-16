// Emitter lights (docs/ray-tracing.md, Emitter lights): lights of our own for what the game draws as glowing and gives no lamp: the lanterns' bulbs (an
// unlit ball the game blends into the scene, rt_emitters_policy.h has the rule and the numbers). They join the game's lamps in rt::lights()
// (vk_rt_lights.cpp), as sphere records marked as ours, and are shown in the Ray tracing: view row's Lamps picture (RX_VK_RT_SHOW_LAMPS=emitters).
// RX_VK_RT_EMITTERS=<0|1> (1 by default when RX_VK_RT_LIGHTS is on), RX_VK_RT_EMITTER_GAIN (the start of the Ray tracing: lantern light row, F5 / F6), _CUTOFF, _RANGE, _KEEP, _MAX, _LIST, RX_VK_RT_BULB_RADIUS, RX_VK_RT_GLOW.
#pragma once

#include <vector>

#include "rt_emitters_policy.h"
#include "vk_rt.h"
#include "vk_shader.h"

namespace mkwvk::rt::emitters {

/// The switches, read once
const rt_emitters::Tuning& tuning();
inline bool wanted() { return tuning().on; }
/// RX_VK_RT_EMITTER_GAIN: the Ray tracing: lantern light row's start (1 unset), as a gain; tuning().gain is 1, the row's gain is applied in pick (rt_emitter_gain.h)
float start_gain();

/// A draw into the scene's colour (vk_rt_scene.cpp scene_note_draw, before it is recorded): a light when it is a bulb. Called with the switch on only
void draw(const NvnState& s, const Program& p, const DrawArgs& d);

/// The scene's camera at `frame` (vk_rt_scene.cpp scene_tlas): another area (the camera jumped, or frames passed with no scene) lets every light go
void camera(const float eye[3], uint64_t frame);

/// The lights for the passes' list, `slots` at most, the ones that matter most to a camera at `eye`, as records; the game's lamps tell which bulbs
/// have a lamp of their own
void pick(const float eye[3], uint32_t slots, const std::vector<rt_lights::Lamp>& lamps, std::vector<rt_lights::GpuLight>& out);
/// How many lights are held
uint32_t held();
/// The full list of the held lights is told every n-th frame (RX_VK_RT_EMITTER_LIST; the lamp shadows' control file's `list=<n>`; 0: never), with what becomes of each:
/// given to the passes, left out for want of a slot, a game lamp of its own, merged (rt_emitters_report.h)
void set_list_every(uint32_t frames);

}   // namespace mkwvk::rt::emitters
