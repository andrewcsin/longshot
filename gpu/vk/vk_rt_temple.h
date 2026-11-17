// The path-traced mode inside a building: shadow-only shells left out of the light's rays, the models seen inside kept (rt_temple_policy.h; docs/ray-tracing.md, "Inside a building"). The words shell=, roofkeep=
// (RX_VK_RT_PT_CTL; RX_VK_RT_SHELL, RX_VK_RT_ROOFKEEP at the start). Both default 0: the estimate of being inside and the status line run with the mode, the rules only on request. Hooks in the scene and the path mode are single marked lines.
#pragma once

#include <cstdint>

#include "rt_temple_policy.h"
#include "vk_rt_scene_big.h"

namespace mkwvk::rt::temple {

/// Whether the kept class (rt_kept_policy.h) is wanted for the shell rule (shell=1 only): the camera's models kept or drawn carry their own class, so that leaving the shadow-only bits out loses none of them
bool keptclass();
/// The scene, for a camera-drawn solid model it places (not skinned, not terrain, 1500 triangles or more): its geometry and matrix, for the estimate of being inside
void note_model(uint64_t key, const big::Geom& g, const float m[12]);
/// The scene, once a frame (the control file read every 30 presents, the estimate decided, the status every 600): the camera's place. Returns true when preload marking is due now (the scene marks the remembered models)
bool frame(const float eye[3], bool eye_valid, bool path_mode, uint64_t presents);
/// The path mode, where it fills the rays' instance mask: the mask it chose, and the one the rays get (only the default 0x9f is changed)
uint32_t ray_mask(uint32_t chosen);
/// For the lamp agent's pane rays, which start at a pane's outer face: the mask to use (0x17 with shell=1, else 0x9f), with the start offset outward of 0.03 m so that the pane and its inner layer are not met
uint32_t light_ray_mask();

}  // namespace mkwvk::rt::temple
