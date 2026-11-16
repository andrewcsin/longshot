// The Ray tracing: view row's own pictures (vk_rt_show.cpp, rt_views.h): the traced AO, the traced sun visibility and the direct light of the
// game's lamps, each written over the scene's colour as a picture of its own. Three hooks, called from vk_rt_mask.cpp's mask_after_draw
// (one load each unless one of the three views is shown), and one accessor of vk_rt_lamps.cpp.
#pragma once

#include "vk_rt.h"

namespace mkwvk::rt {

/// The lamp shadows' rules as vk_rt_lamps.cpp has them now (its switches, and its control file while the lamp shadows are on): where a ray
/// starts and stops, the instance mask it takes (the cut classes already taken out where the device has no opacity micromaps), and the
/// fairy's rule (RX_VK_RT_LAMPS_FAIRY). The Lamps picture traces with these
struct LampRules {
    float bias[4];     // (metres; per metre from the camera; per metre of the ray; the most)
    float stop[3];     // (metres short of the lamp; share of the ray short of it; the longest ray)
    uint32_t mask;
    int fairy;
    int marks;   // (RX_VK_RT_SHOW_MARKS, or the control file's `marks=`: the Lamps picture marks every light of the list: rt_show_policy.h kMarkPixels)
};
LampRules lamp_rules();

/// The light mask's draw (mask_after_draw's combine, before its pass runs): the mask and the depth taken for this frame's pictures
void show_note_mask(const DrawTargets& at, uint64_t depth_gen);
/// After every draw (mask_after_draw's start): after the fog's composite of the world, the picture the row asks for is written over
/// the scene's colour, as the scene part's debug picture is (vk_rt_scene.cpp scene_after_draw)
void show_after_draw(VkCommandBuffer cmd, const Program& p, const DrawTargets& at);

}  // namespace mkwvk::rt
