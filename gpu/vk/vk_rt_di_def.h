// The lantern lights, the deferred way (vk_rt_di_def.cpp, rt_di_policy.h, shaders/rt_di_def.comp and rt_di_def_up.comp, docs/ray-tracing.md, Lantern lights in the picture): a pass on the
// guide buffers (vk_rt_guides.h) at the fog's composite. Ours, not #727's. vk_rt_di.cpp decides the way and calls it.
#pragma once

#include "rt_di_policy.h"
#include "vk_rt_guides.h"

namespace mkwvk::rt::di::def {

/// The pass for this frame (it ends the render pass that is open), at the scene's size or half (div 1 or 2), the highlights at `spec` times; *lights is set to the grid's count
/// (read after the frame's lights are made: 0 and Why::kNoLights: no pass). Why::kNone: the scene's colour has the lights now
rt_di::Why run(VkCommandBuffer cmd, const DrawTargets& at, const guides::Images& guides, int div, float spec, int fallback, float mid, float cut, float floor, uint32_t* lights);

/// The pixel counts the pass made a few frames ago (what it lit, what had no guide; the sky left out), for the status line
rt_di::Pixels pixels();

}  // namespace mkwvk::rt::di::def
