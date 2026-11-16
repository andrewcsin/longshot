// Global illumination's hit: the game's colour and our lights (RX_VK_RT_GI_HIT; shaders/rt_gi_hit.glsl, rt_gi_trace.comp -DGIHIT, docs/ray-tracing.md, Bounce light's hit). Ours, not #727's.
// Behind a switch, off by default: a ray of #727's GI that ends on the top level at a place neither the frame before's picture nor the camera's memory shows is lit by the picture's blurred colour
// times the instance's mean albedo. With this on it is lit by the instance's own base colour at the hit (the records of RX_VK_RT_HIT=1 and the bindless table, rt_refl_buf_hit.glsl) and the
// light grid's lights at the hit, the heaviest with a shadow ray: a lantern's light then bounces. The pass has its own pipelines (one for each build the scene needs), made when first wanted.
//   RX_VK_RT_GI_HIT=0|1|2|lite   off (default); on; on without the one-texture guess; on without the recipe (the one texture, the cards, the ground: the cheaper pass, on the exact-test build only)
//   RX_VK_RT_GI_HITLIGHTS=0|1    the grid's lights at the hit (1)         RX_VK_RT_GI_HITRAYS=<0..4>  shadow rays a hit, the heaviest lights first (1)
//   RX_VK_RT_GI_HITOPS=<n>       the most ops of a residual it runs (128)   RX_VK_RT_GI_HITLOD=<x>     the texture's level bias (0)
// and RX_VK_RT_GI_CTL's words hit=0|1|2, hitlights=0|1, hitrays=<n>, hitops=<n>, hitlod=<x>, live.
#pragma once

#include "vk_rt.h"

namespace mkwvk::rt::gihit {

/// The switch is not 0 (read once)
bool wanted();
/// RX_VK_RT_GI_HIT=lite
bool lite();
/// The build's code for this device and scene: alpha (no micromaps, RX_VK_RT_ALPHA), exact (the cut-outs' texture test), full (micromaps and position fetch), fetch (position fetch); null where
/// there is none (a lite build only exists for exact with fetch)
const uint32_t* shader(bool alpha, bool exact, bool full, bool fetch, size_t* words);

/// What a frame's pass binds after the build's own bindings, in order: the records, the residuals, the block, the lights' list, the grid, the counters
struct Frame {
    VkBuffer records = VK_NULL_HANDLE, resids = VK_NULL_HANDLE, extra = VK_NULL_HANDLE, lights = VK_NULL_HANDLE, grid = VK_NULL_HANDLE, counts = VK_NULL_HANDLE;
    VkDeviceSize extra_offset = 0, lights_range = VK_WHOLE_SIZE, grid_range = VK_WHOLE_SIZE;
    static constexpr int kBindings = 6;
};
/// Everything the pass needs is there this frame (nothing null: a missing lights' list or grid is a zeroed buffer of ours, the block says so), the block written, the lights uploaded into cmd, the
/// counters cleared on a frame that counts. False: the plain pass this frame; what is missing is said once, and again when it changes. Outside a render pass
bool prepare(VkCommandBuffer cmd, uint64_t now, Frame& out);
/// The descriptor types of the six bindings, in order
const VkDescriptorType* binding_types();
/// After the frame's passes: the counters of a frame counted before are read, the status line every 600 frames
void after(uint64_t now);
/// A word of RX_VK_RT_GI_CTL; true when it is one of ours (hit=, hitlights=, hitrays=, hitops=, hitlod=)
bool ctl_word(const char* word);

}   // namespace mkwvk::rt::gihit
