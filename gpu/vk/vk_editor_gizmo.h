// The map editor's move handle, as pure maths (vk_editor_lights.cpp draws and drives it; tests/test_editor_gizmo.cpp checks it on hand-computed
// cases): where along an axis line the mouse ray comes closest (the drag), the drag's state with its fine mode, a world displacement turned into
// the offset of a light in its fixing frame, the world axes of that frame, and yaw and pitch as the two numbers of a direction. No Vulkan, no
// ImGui.
#pragma once

#include <algorithm>
#include <cmath>

#include "vk_editor_geom.h"

namespace mkwvk::editor_gizmo {

namespace eg = editor_geom;
using eg::V;

/// The parameter t of the point P + t A of an axis line that is nearest to the ray O + s D (the closest point between two lines). false when
/// the ray runs along the axis (no one nearest point)
inline bool axis_param(V o, V d, V p, V a, float* t) {
    const V w0 = eg::sub(o, p);
    const float dd = eg::dot(d, d), da = eg::dot(d, a), aa = eg::dot(a, a), d_w = eg::dot(d, w0), a_w = eg::dot(a, w0);
    const float denom = dd * aa - da * da;
    if (!(std::fabs(denom) > 1e-9f * dd * aa) || !std::isfinite(denom)) return false;
    *t = (dd * a_w - da * d_w) / denom;
    return std::isfinite(*t);
}

/// How far a point (x, y) is from the segment (ax, ay) to (bx, by), in the same units
inline float point_segment_distance(float x, float y, float ax, float ay, float bx, float by) {
    const float dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
    float u = len2 > 0 ? ((x - ax) * dx + (y - ay) * dy) / len2 : 0.0f;
    u = std::min(std::max(u, 0.0f), 1.0f);
    const float px = ax + u * dx - x, py = ay + u * dy - y;
    return std::sqrt(px * px + py * py);
}

/// A drag along one axis: begun at a mouse ray, then updated with each later ray; the distance moved along the axis is the change of the
/// nearest parameter, times 0.1 in fine mode. Changing the mode in mid-drag keeps what has been moved and goes on from there.
constexpr float kFineScale = 0.1f;
struct DragSession {
    bool active = false;
    V axis = {1, 0, 0};   // unit
    V origin = {0, 0, 0}; // where the axis line passes at the start
    float anchor = 0;     // the nearest parameter at the start (or at the last change of mode)
    float moved = 0;      // the distance moved before the anchor
    bool fine = false;

    /// false when the ray runs along the axis
    bool begin(V ray_o, V ray_d, V axis_origin, V axis_dir, bool fine_mode) {
        float t;
        *this = DragSession{};
        if (!axis_param(ray_o, ray_d, axis_origin, axis_dir, &t)) return false;
        active = true, axis = eg::normalized(axis_dir, {1, 0, 0}), origin = axis_origin, anchor = t, fine = fine_mode;
        return true;
    }
    /// The distance along the axis from where the drag began. false when the ray runs along the axis (the distance stays)
    bool update(V ray_o, V ray_d, bool fine_mode, float* distance) {
        float t;
        if (!active || !axis_param(ray_o, ray_d, origin, axis, &t)) return false;
        const float scale = fine ? kFineScale : 1.0f;
        if (fine_mode != fine) moved += (t - anchor) * scale, anchor = t, fine = fine_mode;
        *distance = moved + (t - anchor) * (fine ? kFineScale : 1.0f);
        return true;
    }
};

/// The linear part of a light's fixing frame: the world displacement of one unit along each of its local axes (the object's turn and scale,
/// and the bone's rest pose when there is one), as three columns
inline void frame_columns(const eg::Pose& pose, const eg::RotationConv& rot, const float* bone, V cols[3]) {
    const V zero = eg::place_point(pose, rot, bone, {0, 0, 0});
    cols[0] = eg::sub(eg::place_point(pose, rot, bone, {1, 0, 0}), zero);
    cols[1] = eg::sub(eg::place_point(pose, rot, bone, {0, 1, 0}), zero);
    cols[2] = eg::sub(eg::place_point(pose, rot, bone, {0, 0, 1}), zero);
}

/// The world axes of the fixing frame, unit
inline void frame_axes(const eg::Pose& pose, const eg::RotationConv& rot, const float* bone, V axes[3]) {
    V c[3];
    frame_columns(pose, rot, bone, c);
    axes[0] = eg::normalized(c[0], {1, 0, 0}), axes[1] = eg::normalized(c[1], {0, 1, 0}), axes[2] = eg::normalized(c[2], {0, 0, 1});
}

/// The change of a light's offset in its fixing frame that moves it by a world displacement D: the solution of (columns) x = D. false when
/// the frame is flat (a scale of 0)
inline bool local_delta_for_world(const eg::Pose& pose, const eg::RotationConv& rot, const float* bone, V d, V* out) {
    V c[3];
    frame_columns(pose, rot, bone, c);
    const float det = eg::dot(c[0], eg::cross(c[1], c[2]));
    if (!(std::fabs(det) > 1e-12f) || !std::isfinite(det)) return false;
    // (Cramer's rule: x_i is the determinant with column i replaced by D, over the determinant)
    out->x = eg::dot(d, eg::cross(c[1], c[2])) / det;
    out->y = eg::dot(c[0], eg::cross(d, c[2])) / det;
    out->z = eg::dot(c[0], eg::cross(c[1], d)) / det;
    return true;
}

/// The offset in a light's fixing frame that puts it at a world point (the inverse of eg::place_point): the solution of (columns) x = P - frame origin.
/// false when the frame is flat. How a light fixed to an object is made at a point picked in the world.
inline bool local_for_world_point(const eg::Pose& pose, const eg::RotationConv& rot, const float* bone, V world, V* out) {
    return local_delta_for_world(pose, rot, bone, eg::sub(world, eg::place_point(pose, rot, bone, {0, 0, 0})), out);
}

constexpr float kRadToDeg = 57.2957795130823f;

/// Yaw (about the up axis) and pitch (above the horizontal), degrees, of a direction: the inverse of sl_direction's
/// (cos pitch sin yaw, sin pitch, cos pitch cos yaw). A direction straight up or down has yaw 0.
inline void yaw_pitch_of(V dir, float* yaw, float* pitch) {
    const V d = eg::normalized(dir, {0, -1, 0});
    *pitch = std::asin(std::min(std::max(d.y, -1.0f), 1.0f)) * kRadToDeg;
    *yaw = (std::fabs(d.x) < 1e-7f && std::fabs(d.z) < 1e-7f) ? 0.0f : std::atan2(d.x, d.z) * kRadToDeg;
}
inline V direction_of_yaw_pitch(float yaw, float pitch) {
    const float y = yaw / kRadToDeg, p = pitch / kRadToDeg;
    return {std::cos(p) * std::sin(y), std::sin(p), std::cos(p) * std::cos(y)};
}

}  // namespace mkwvk::editor_gizmo
