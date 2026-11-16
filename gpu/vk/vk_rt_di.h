// The lantern lights as direct light in the final picture (RX_VK_RT bit 32, vk_rt_di.cpp, docs/ray-tracing.md, Lantern lights in the picture): for every pixel of the scene
// the diffuse irradiance of the lights we make (the light grid: bulbs, glass, panes), each with one traced shadow ray, added to global illumination's added term, which the lit
// programs read (rt_gi_spirv.h) and multiply with the albedo. Ours, not #727's: three hook lines in vk_rt_gi.cpp call it (the image the added term needs, the pass, the present).
#pragma once

#include "vk_rt.h"

namespace mkwvk::rt::di {

/// Bit 32 is on (and bit 4 with it: rt_di_policy.h gate). One load after the first call
bool wanted();
/// The pass wants global illumination's added image to exist even when its own strength (RX_VK_RT_GI_ADD) is 0: bit 32 is on and the control file's `di=` says on
bool wants_added();

/// What global illumination hands over after its upsample (vk_rt_gi.cpp compute): the frame's view and depth, and the image the lit programs read as the added term
struct Frame {
    const View* view = nullptr;
    VkImageView depth = VK_NULL_HANDLE;
    VkImage added_image = VK_NULL_HANDLE;
    VkImageView added_view = VK_NULL_HANDLE;
    bool gi_added = false;   // (global illumination wrote the added image this frame: the term is added to it; else the term alone)
};
/// The pass and its upsample, recorded into cmd outside a render pass (its descriptors disturbed by the caller's guard), after the upsample of global illumination
void inject(VkCommandBuffer cmd, const Frame& frame);

/// Once a frame, at the game's present (vk_rt_gi.cpp gi_present): the control file is read, the status line comes every 600 frames
void present();

}  // namespace mkwvk::rt::di
