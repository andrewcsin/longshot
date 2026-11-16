// The sun probes (docs/ray-tracing.md, Big geometry, RX_VK_RT_SCENE_WHO): for up to eight points of the picture, the mask part's own sun ray (its parameters block, its surface from the
// depth, its start offset, length and instance mask) traced on the GPU, every candidate taken as solid, and what it hit read back and told as the report's line for that instance. Ours,
// not #727's: one hook line in vk_rt_mask.cpp after the rays' dispatch, one in the scene's present. Nothing runs or is made unless a point is asked for.
#pragma once

#include "vk_rt.h"

namespace mkwvk::rt::who {

/// The mask part's rays have been dispatched with this parameters block and depth; every 120 frames, when there are points, the probes are traced into cmd (outside a render pass)
void run(VkCommandBuffer cmd, VkBuffer params, VkImageView depth, VkAccelerationStructureKHR tlas, uint32_t width, uint32_t height);

/// Once a present: an answer that has come is told
void present();

}  // namespace mkwvk::rt::who
