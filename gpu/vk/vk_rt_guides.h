// The guide buffers (vk_rt_guides.cpp, rt_guide_policy.h, rt_guide_spirv.h, docs/ray-tracing.md, Guide buffers): what the game's lit draws write beside their colour, for a deferred pass
// (the lantern lights', vk_rt_di_def.cpp) and, later, a denoiser or DLSS Ray Reconstruction. Ours, not #727's: the hooks in vk_progcache.cpp, vk_draw.cpp and vk_rt.h are marked.
#pragma once

#include "vk_rt.h"

namespace mkwvk::rt::guides {

/// The guides are on: RX_VK_RT_GUIDES, else when a consumer wants them (the lantern lights' deferred way); and a ray tracing part is on at all. Read once
bool on();

/// This frame's guide images (rt_guide_policy.h has what each holds), in the general layout, the scene's size. valid: a lit draw into the scene wrote (or could have written) them this
/// frame, so they were cleared this frame and every pixel no patched program drew reads "no guide"; the images are the last made until then, which a consumer must not read
struct Images {
    bool valid = false;
    VkImage normal_image = VK_NULL_HANDLE, albedo_image = VK_NULL_HANDLE, specular_image = VK_NULL_HANDLE;
    VkImageView normal = VK_NULL_HANDLE, albedo = VK_NULL_HANDLE, specular = VK_NULL_HANDLE;
    /// (ours, the emission guide: rt_guide_emission.h) R11G11B10, the program's own emission term at the pixel, 0 where no patched program stored one this frame
    VkImage emission_image = VK_NULL_HANDLE;
    VkImageView emission = VK_NULL_HANDLE;
    /// (ours: the late layers' marker, RGBA8 of the scene's size: a pixel a blended draw of a lit program stored into this frame has a flags byte over 0 in the alpha; it holds nothing else)
    VkImage mark_image = VK_NULL_HANDLE;
    VkImageView mark = VK_NULL_HANDLE;
    /// (ours: the same for the blended lit draws that are surface layers (rt_guide_policy.h surface_layer): the late rule scales the mode's colour by their change as a ratio)
    VkImageView mark_surface = VK_NULL_HANDLE;
    /// (ours: the same for the depth-writing alpha layers, class 2 of rt_guide_policy.h surface_class)
    VkImageView mark_writing = VK_NULL_HANDLE;
    uint32_t width = 0, height = 0;
};
Images frame_images();
/// (ours) The blended lit draws since the last call, by program and class, most draws first, as a text ("" when none)
std::string surface_programs();

}  // namespace mkwvk::rt::guides
