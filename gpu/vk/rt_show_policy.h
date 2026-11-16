// The rules of the Ray tracing: view row's own pictures (vk_rt_show.cpp, shaders/rt_show_term.comp and rt_show_lamps.comp, docs/ray-tracing.md,
// Ray tracing: view): what each shows and the scale it is shown at. Nothing of Vulkan here, so that tests/test_rt_views.py can build
// and run these rules without the game. The shaders have the same arithmetic written the same way.
#pragma once

#include <algorithm>
#include <cstdint>

namespace mkwvk::rt_show {

/// The AO picture's value: the light mask's r after the mask part wrote the traced AO into it (the strength, power and deep occlusion
/// applied as the lighting takes it), 0 occluded to 1 open
inline float ao_term(float mask_r) { return std::min(std::max(mask_r, 0.0f), 1.0f); }

/// The sun picture's value: the product the sun's light is multiplied with, the mask's g * b * a, 0 in shadow to 1 lit
inline float sun_term(float mask_g, float mask_b, float mask_a) { return std::min(std::max(mask_g * mask_b * mask_a, 0.0f), 1.0f); }

/// The sky in both pictures (the depth buffer's 1), as the mask part's own pictures show it
constexpr float kSkyTerm = 1.0f;

/// The record types of the game's lamp list the lamp shadows trace (vk_rt_lamps.cpp, shaders/rt_lamp_visibility.frag): a point (0), a
/// spot (1), a sphere (2), and the fairy (100) only with RX_VK_RT_LAMPS_FAIRY=1; the volume types above 100 are not traced (and type 5
/// is no light). The Lamps picture shows these and no others, each with its shadow
constexpr uint32_t kTypeSphere = 2, kTypeFairy = 100;
inline bool lamp_shown(uint32_t type, int fairy) { return type <= kTypeSphere || (type == kTypeFairy && fairy == 1); }

/// The Lamps picture's scale: rt_light_radiance is colour * attenuation * max(N . L, 0) / pi, and the picture shows pi times the sum,
/// so a pixel of 1 (times RX_VK_RT_DEBUG_GAIN) is a lamp's colour at its full attenuation straight on to the surface
constexpr float kLampScale = 3.14159265f;

/// A lamp's term at a pixel for the picture, from rt_light_radiance's value and the visibility of the ray (1 clear, 0 blocked)
inline float lamp_term(float radiance, float visibility) { return radiance * visibility * kLampScale; }

}  // namespace mkwvk::rt_show
