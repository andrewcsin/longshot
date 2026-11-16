// The rules of the Ray tracing: view row's own pictures (vk_rt_show.cpp, shaders/rt_show_term.comp and rt_show_lamps.comp, docs/ray-tracing.md,
// Ray tracing: view): what each shows and the scale it is shown at. Nothing of Vulkan here, so that tests/test_rt_views.py can build
// and run these rules without the game. The shaders have the same arithmetic written the same way.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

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
constexpr uint32_t kTypeSphere = 2, kTypeFairy = 100, kTypeArea = 200;   // (an area emitter is ours: rt_emitters_policy.h)
inline bool lamp_shown(uint32_t type, int fairy) { return type <= kTypeSphere || type == kTypeArea || (type == kTypeFairy && fairy == 1); }

/// The Lamps picture's scale: rt_light_radiance is colour * attenuation * max(N . L, 0) / pi, and the picture shows pi times the sum,
/// so a pixel of 1 (times RX_VK_RT_DEBUG_GAIN) is a lamp's colour at its full attenuation straight on to the surface
constexpr float kLampScale = 3.14159265f;

/// A lamp's term at a pixel for the picture, from rt_light_radiance's value and the visibility of the ray (1 clear, 0 blocked)
inline float lamp_term(float radiance, float visibility) { return radiance * visibility * kLampScale; }

/// Which lamps the Lamps picture shows (RX_VK_RT_SHOW_LAMPS, read once): the game's and the lantern lights (rt_emitters_policy.h) together (the default),
/// the game's alone, or the lantern lights alone
enum LampFilter : int { kShowAll = 0, kShowGame = 1, kShowEmitters = 2 };
inline LampFilter lamp_filter_from(const char* text) {
    if (text && std::strcmp(text, "game") == 0) return kShowGame;
    if (text && std::strcmp(text, "emitters") == 0) return kShowEmitters;
    return kShowAll;   // ("all", unset, or anything else)
}
/// Whether the filter leaves a lamp out; `emitter`: it is a lantern light (RtLight.origin)
inline bool lamp_skipped(LampFilter filter, bool emitter) { return (filter == kShowGame && emitter) || (filter == kShowEmitters && !emitter); }
/// The shader's flags word (rt_show_lamps.comp's pc.flags): bit 0 the fairy is shown, bits 1 and 2 the filter
inline uint32_t lamp_flags(int fairy, LampFilter filter) { return (fairy == 1 ? 1u : 0u) | static_cast<uint32_t>(filter) << 1; }
/// A lantern light's ray stops this far (metres) short of the light beyond its radius: the light is inside its housing, which the radius of its glow may
/// not cover. The lamp shadows' own stop (0.15 m) is the least, for the game's lamps it is all. Chosen here, not the game's
constexpr float kEmitterShadowMargin = 0.1f;
inline float emitter_stop(float stop_x, float radius) { return std::max(stop_x, radius + kEmitterShadowMargin); }

}  // namespace mkwvk::rt_show
