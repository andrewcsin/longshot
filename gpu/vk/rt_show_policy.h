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
/// The shader's flags word (rt_show_lamps.comp's pc.flags): bit 0 the fairy is shown, bits 1 and 2 the filter, bit 3 the lights' marks
inline uint32_t lamp_flags(int fairy, LampFilter filter, bool marks = false) { return (fairy == 1 ? 1u : 0u) | static_cast<uint32_t>(filter) << 1 | (marks ? 8u : 0u); }
/// The marks (RX_VK_RT_SHOW_MARKS=1, or `marks=1` in the lamp shadows' control file): each light of the list is drawn as a disc of kMarkPixels pixels' radius at its
/// place, over the picture and whatever stands in front of it (the camera's ray through the pixel passes within that many pixels of the light), in the colour of its
/// kind: 1 a bulb orange, 2 a pane cyan, 3 a glass magenta, 4 a window yellow, 0 a game lamp white (RtLight.quad.z of ours, rt_emitters_policy.h marker_kind). A mark is kMarkValue bright
/// (above the gain's scale: the game's exposure follows the picture)
constexpr float kMarkPixels = 5.0f, kMarkValue = 4.0f;
inline void mark_colour(uint32_t kind, float out[3]) {
    static const float c[5][3] = {{1.0f, 1.0f, 1.0f}, {1.0f, 0.45f, 0.0f}, {0.0f, 1.0f, 1.0f}, {1.0f, 0.0f, 1.0f}, {1.0f, 1.0f, 0.0f}};
    for (int i = 0; i < 3; i++) out[i] = c[kind < 5 ? kind : 0][i] * kMarkValue;
}
/// Whether the camera's ray through a pixel, of direction `dir` (unit) and `pixel_angle` radians a pixel, hits the mark of a light at `to_light` (the vector from the
/// camera to it): in front of the camera, and its distance from the ray under kMarkPixels pixels
inline bool mark_hits(const float to_light[3], const float dir[3], float pixel_angle) {
    const float t = to_light[0] * dir[0] + to_light[1] * dir[1] + to_light[2] * dir[2];
    if (!(t > 0.05f)) return false;
    const float p[3] = {to_light[0] - t * dir[0], to_light[1] - t * dir[1], to_light[2] - t * dir[2]};
    return p[0] * p[0] + p[1] * p[1] + p[2] * p[2] <= (kMarkPixels * pixel_angle * t) * (kMarkPixels * pixel_angle * t);
}
/// A lantern light's ray stops this far (metres) short of the light beyond its radius, or beyond the bounds of the glass or pane it was made from (the light is
/// inside its housing, which is opaque in the scene, and which the radius of its glow may not cover). The lamp shadows' own stop (0.15 m) is the least, for the game's lamps it is all. Chosen here, not the game's
constexpr float kEmitterShadowMargin = 0.1f;
/// `outside`: a radius round the light that its own geometry fills (RtLight.quad.y of ours: a glass's bounds, a pane's): the ray stays outside it too
inline float emitter_stop(float stop_x, float radius, float outside = 0.0f) { return std::max(stop_x, std::max(radius, outside) + kEmitterShadowMargin); }

}  // namespace mkwvk::rt_show
