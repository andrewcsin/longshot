// The map editor's camera flight to a selected thing (a click on a row of any list, the F key), as pure logic (tests/test_editor_fly.cpp): where the camera ends up (the thing fills a
// sensible part of the picture, seen from the camera's present side, never from inside the thing's own box), the easing (about a third of a second, not a cut), whether the thing is
// further from Link than the game is likely to draw scenery, and when F may act. The host sets the pose (MkwVkHost.editor_camera). No Vulkan, no ImGui.
#pragma once

#include <algorithm>
#include <cmath>

#include "vk_editor_geom.h"

namespace mkwvk::editor_fly {

namespace eg = editor_geom;
using V = eg::V;

constexpr float kFlightSeconds = 0.35f;        // about a third of a second
constexpr float kFarFromLinkMetres = 120.0f;   // a plain starting number: beyond it the game may not draw the scenery around the target (to be measured: docs/development.md)
constexpr float kClearance = 0.3f;             // the end pose is at least this far outside the thing's own box

struct Pose {
    V eye, target;
};

inline float ease(float t) {   // smoothstep: reaches 1 at t = 1 and stays
    t = std::min(std::max(t, 0.0f), 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline Pose lerp(const Pose& a, const Pose& b, float t) {
    const float k = ease(t);
    return {eg::add(a.eye, eg::mul(eg::sub(b.eye, a.eye), k)), eg::add(a.target, eg::mul(eg::sub(b.target, a.target), k))};
}

/// The distance at which a sphere of `radius` fills `fill` (0 to 1) of the picture's height with a vertical field of view of `fov_y_degrees`
inline float frame_distance(float radius, float fov_y_degrees, float fill) {
    const float half = std::tan(0.5f * fov_y_degrees * 3.14159265358979f / 180.0f);
    return radius / (std::max(fill, 0.05f) * std::max(half, 1e-3f));
}

/// Where the camera goes for a thing whose world box is `box`: looking at its centre, on the side of the thing the camera is on now (straight back from the centre toward the eye),
/// at the framing distance but not nearer than `min_distance` (a piece or a light: close; a house: further back), and pushed out until it is outside the box
inline Pose end_pose(const eg::Obb& box, V eye_now, float fov_y_degrees, float fill, float min_distance) {
    const V target = box.center;
    const float radius = std::max(eg::length({box.half.x, box.half.y, box.half.z}), 0.05f);
    float d = std::max(min_distance, frame_distance(radius, fov_y_degrees, fill));
    V dir = eg::normalized(eg::sub(eye_now, target), V{0.0f, 0.3f, 1.0f});
    V eye = eg::add(target, eg::mul(dir, d));
    for (int i = 0; i < 40 && (eg::point_in_obb(eye, box) || eg::distance_to_obb(eye, box) < kClearance); i++) d += radius, eye = eg::add(target, eg::mul(dir, d));
    return {eye, target};
}

/// Whether `target` is further from Link than the game is likely to draw scenery around it; `distance` the metres
inline bool far_from_link(V target, V link, float* distance) {
    const float d = eg::length(eg::sub(target, link));
    if (distance) *distance = d;
    return d > kFarFromLinkMetres;
}

/// F frames the selection, except while a text field of the panel has the keyboard
inline bool frame_key_allowed(bool text_field_has_keyboard) { return !text_field_has_keyboard; }

struct Flight {
    Pose from, to;
    float t = 0;
    bool active = false;
};

inline void start(Flight* f, const Pose& from, const Pose& to) { f->from = from, f->to = to, f->t = 0, f->active = true; }

/// One frame of `dt` seconds: the pose to set; false when no flight is under way. The last step is exactly the end pose
inline bool step(Flight* f, float dt, Pose* out) {
    if (!f->active) return false;
    f->t += dt / kFlightSeconds;
    if (f->t >= 1.0f) f->active = false, *out = f->to;
    else *out = lerp(f->from, f->to, f->t);
    return true;
}

}  // namespace mkwvk::editor_fly
