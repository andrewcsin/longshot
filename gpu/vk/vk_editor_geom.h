// The map editor's geometry, as pure functions (vk_editor.cpp and vk_editor_lights.cpp draw what they make; tests/test_editor_geom.cpp
// checks them with hand-computed cases): an oriented box of a placed object from its transform and its model's bound, a ray against
// boxes, the outline of a rectangle light, a spot's cone, a sphere's three circles, and the maths that places a light on an object or
// on one of its bones. No Vulkan, no ImGui.
//
// WHAT THE FILES DO NOT SAY, and so is a parameter here with every candidate (the editor switches it live; a run in the game picks it):
//   - the order of the three angles of a placement's Rotate (RotationConv: the six orders of the products, and the sign of the angles),
//   - whether a baked rectangle's two extents are half sizes or whole sizes (RectConv::whole_extent),
//   - the sign of a baked rectangle's normal, axis_u x axis_v (RectConv::flip_normal).
// The space is the game's: Y up, positions in metres. A rotation matrix R is applied to column vectors, v' = R v.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "map_editor.h"

namespace mkwvk::editor_geom {

using V = map_editor::Vec3;

inline V add(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V sub(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V mul(V a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V cross(V a, V b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float length(V a) { return std::sqrt(dot(a, a)); }
inline V normalized(V a, V otherwise = {0, 1, 0}) {
    const float l = length(a);
    return l > 1e-20f && std::isfinite(l) ? mul(a, 1.0f / l) : otherwise;
}
inline V from(const float* p) { return {p[0], p[1], p[2]}; }

/// 3x3, row-major: m[row * 3 + col]
struct Mat3 {
    float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    V column(int c) const { return {m[c], m[3 + c], m[6 + c]}; }
    V apply(V v) const {
        return {m[0] * v.x + m[1] * v.y + m[2] * v.z, m[3] * v.x + m[4] * v.y + m[5] * v.z, m[6] * v.x + m[7] * v.y + m[8] * v.z};
    }
};
inline Mat3 operator*(const Mat3& a, const Mat3& b) {
    Mat3 r;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) r.m[i * 3 + j] = a.m[i * 3] * b.m[j] + a.m[i * 3 + 1] * b.m[3 + j] + a.m[i * 3 + 2] * b.m[6 + j];
    return r;
}

/// The right-handed rotation by `a` radians about an axis (0 x, 1 y, 2 z)
inline Mat3 rotation_about(int axis, float a) {
    const float c = std::cos(a), s = std::sin(a);
    Mat3 r;
    if (axis == 0) r = {{1, 0, 0, 0, c, -s, 0, s, c}};
    else if (axis == 1) r = {{c, 0, s, 0, 1, 0, -s, 0, c}};
    else r = {{c, -s, 0, s, c, 0, 0, 0, 1}};
    return r;
}

/// The product of the three axis rotations in the order named: kZYX is Rz * Ry * Rx, so a vector is turned about x first
enum class RotOrder { kXYZ, kXZY, kYXZ, kYZX, kZXY, kZYX };
constexpr int kRotOrders = 6;
inline const char* rot_order_name(RotOrder o) {
    static const char* const names[kRotOrders] = {"XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX"};
    return names[(int)o];
}
inline bool rot_order_from(const std::string& s, RotOrder* out) {
    for (int i = 0; i < kRotOrders; i++)
        if (s == rot_order_name((RotOrder)i)) return *out = (RotOrder)i, true;
    return false;
}

/// The defaults of what the files do not say: ONE named constant each, a one-line change when a run or the numbers settle it
constexpr RotOrder kDefaultRotOrder = RotOrder::kZYX;
constexpr bool kDefaultRotNegate = false;

struct RotationConv {
    RotOrder order = kDefaultRotOrder;
    bool negate = kDefaultRotNegate;   // the angles' sign (the other handedness)
};

/// The rotation a placement's Rotate (x, y, z in radians) makes under a convention
inline Mat3 rotation_from(const float rotate[3], const RotationConv& c) {
    static const int axes[kRotOrders][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    const float sign = c.negate ? -1.0f : 1.0f;
    const int* a = axes[(int)c.order];
    return rotation_about(a[0], sign * rotate[a[0]]) * rotation_about(a[1], sign * rotate[a[1]]) * rotation_about(a[2], sign * rotate[a[2]]);
}

struct Pose {
    float position[3] = {0, 0, 0}, rotation[3] = {0, 0, 0}, scale[3] = {1, 1, 1};
};

/// The world point of a point in an object's model space: position + R (scale * q)
inline V object_point(const Pose& p, const RotationConv& c, V q) {
    const V s = {q.x * p.scale[0], q.y * p.scale[1], q.z * p.scale[2]};
    return add(from(p.position), rotation_from(p.rotation, c).apply(s));
}

/// A bone's rest pose, 3x4 row by row (the model reader's `world`)
inline V bone_point(const float bone[12], V q) {
    return {bone[0] * q.x + bone[1] * q.y + bone[2] * q.z + bone[3], bone[4] * q.x + bone[5] * q.y + bone[6] * q.z + bone[7],
            bone[8] * q.x + bone[9] * q.y + bone[10] * q.z + bone[11]};
}
/// A direction through a bone's rest pose: its 3x3 part, whose scale does not count
inline V bone_direction(const float bone[12], V d) {
    const V x = {bone[0], bone[4], bone[8]}, y = {bone[1], bone[5], bone[9]}, z = {bone[2], bone[6], bone[10]};
    return add(add(mul(normalized(x, {1, 0, 0}), d.x), mul(normalized(y, {0, 1, 0}), d.y)), mul(normalized(z, {0, 0, 1}), d.z));
}

/// A point given in an object's frame (an offset), or in one of its bones' (the offset through the bone's rest pose first), in the world.
/// `bone` is NULL for the object's own frame
inline V place_point(const Pose& p, const RotationConv& c, const float* bone, V local) {
    return object_point(p, c, bone ? bone_point(bone, local) : local);
}
/// A direction in the same frames, in the world (unit)
inline V place_direction(const Pose& p, const RotationConv& c, const float* bone, V local) {
    const V d = bone ? bone_direction(bone, local) : local;
    return normalized(rotation_from(p.rotation, c).apply(d), {0, -1, 0});
}

// ============================ boxes ============================

struct Obb {
    V center;
    V axis[3];   // unit
    V half;      // along each axis, >= 0
};

/// The box of an object: its model's bound (min and max in the model space) under the placement's transform
inline Obb object_obb(const Pose& p, const RotationConv& c, const float bmin[3], const float bmax[3]) {
    const Mat3 r = rotation_from(p.rotation, c);
    const V centre_m = {(bmin[0] + bmax[0]) * 0.5f, (bmin[1] + bmax[1]) * 0.5f, (bmin[2] + bmax[2]) * 0.5f};
    Obb b;
    b.center = object_point(p, c, centre_m);
    for (int i = 0; i < 3; i++) b.axis[i] = r.column(i);
    b.half = {std::fabs(p.scale[0]) * (bmax[0] - bmin[0]) * 0.5f, std::fabs(p.scale[1]) * (bmax[1] - bmin[1]) * 0.5f,
              std::fabs(p.scale[2]) * (bmax[2] - bmin[2]) * 0.5f};
    return b;
}

inline float obb_volume(const Obb& b) { return 8.0f * b.half.x * b.half.y * b.half.z; }

/// The eight corners: bit 0 of the index is the x side, bit 1 y, bit 2 z (0 minus, 1 plus)
inline std::array<V, 8> obb_corners(const Obb& b) {
    std::array<V, 8> out;
    const float h[3] = {b.half.x, b.half.y, b.half.z};
    for (int i = 0; i < 8; i++) {
        V p = b.center;
        for (int k = 0; k < 3; k++) p = add(p, mul(b.axis[k], (i >> k & 1) ? h[k] : -h[k]));
        out[(size_t)i] = p;
    }
    return out;
}

/// The twelve edges of a box as pairs of corner indices (obb_corners)
inline const std::array<std::array<int, 2>, 12>& obb_edges() {
    static const std::array<std::array<int, 2>, 12> e = {{{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}}};
    return e;
}

/// The ray against one box (the slab method in the box's frame). true with the distances along the ray where it enters and leaves (the
/// entry is negative when the origin is inside); dir need not be unit, the distances are in its units
inline bool ray_obb(V origin, V dir, const Obb& b, float* t_enter, float* t_exit) {
    float lo = -INFINITY, hi = INFINITY;
    const V rel = sub(origin, b.center);
    const float h[3] = {b.half.x, b.half.y, b.half.z};
    for (int i = 0; i < 3; i++) {
        const float o = dot(b.axis[i], rel), d = dot(b.axis[i], dir);
        if (std::fabs(d) < 1e-12f) {
            if (std::fabs(o) > h[i]) return false;   // (parallel to the slab and outside it)
            continue;
        }
        float t0 = (-h[i] - o) / d, t1 = (h[i] - o) / d;
        if (t0 > t1) std::swap(t0, t1);
        lo = std::max(lo, t0), hi = std::min(hi, t1);
        if (lo > hi) return false;
    }
    if (!std::isfinite(lo) || !std::isfinite(hi) || hi < 0) return false;   // (a box behind the origin)
    return *t_enter = lo, *t_exit = hi, true;
}

/// Whether a point is inside a box (on its surface counts as inside)
inline bool point_in_obb(V p, const Obb& b) {
    const V rel = sub(p, b.center);
    return std::fabs(dot(b.axis[0], rel)) <= b.half.x && std::fabs(dot(b.axis[1], rel)) <= b.half.y && std::fabs(dot(b.axis[2], rel)) <= b.half.z;
}

/// The longest side of a box (twice its largest half size)
inline float longest_side(const Obb& b) { return 2.0f * std::max(b.half.x, std::max(b.half.y, b.half.z)); }

struct BoxHit {
    size_t index = 0;
    float t = 0;   // the distance along the ray to the box's surface
};

/// Every box the ray enters from outside within max_t (the ray's units), the nearest first; of two at the same distance (within 1e-4 of it)
/// the smaller box first, then the lower index. A box the origin is inside of is ignored (the camera is in a room: its walls are not what
/// is meant), and so is one with a non-positive size.
inline std::vector<BoxHit> pick_boxes(V origin, V dir, const std::vector<Obb>& boxes, float max_t) {
    std::vector<BoxHit> out;
    for (size_t i = 0; i < boxes.size(); i++) {
        const Obb& b = boxes[i];
        if (!(b.half.x > 0 && b.half.y > 0 && b.half.z > 0)) continue;
        float t0, t1;
        if (!ray_obb(origin, dir, b, &t0, &t1) || t0 < 0 || t0 > max_t) continue;
        out.push_back({i, t0});
    }
    std::sort(out.begin(), out.end(), [&](const BoxHit& a, const BoxHit& b) {
        if (std::fabs(a.t - b.t) > 1e-4f * (1.0f + std::min(a.t, b.t))) return a.t < b.t;
        const float va = obb_volume(boxes[a.index]), vb = obb_volume(boxes[b.index]);
        return va != vb ? va < vb : a.index < b.index;
    });
    return out;
}

/// The nearest of them, or nothing
inline std::optional<BoxHit> pick_box(V origin, V dir, const std::vector<Obb>& boxes, float max_t) {
    const std::vector<BoxHit> all = pick_boxes(origin, dir, boxes, max_t);
    if (all.empty()) return std::nullopt;
    return all.front();
}

/// Click-through: a click at the place of the one before steps to the next hit behind the one that was taken, round to the first after
/// the last; a click elsewhere (or when the one taken is not among the hits any more) takes the first. `ids` names the hits, nearest first.
struct ClickCycle {
    bool has = false;
    float x = 0, y = 0;
    uint64_t taken = 0;
};
constexpr float kSamePlacePixels = 4.0f;
inline size_t cycle_choice(const std::vector<uint64_t>& ids, ClickCycle* c, float x, float y) {
    if (ids.empty()) return c->has = false, 0;
    size_t pick = 0;
    if (c->has && std::fabs(c->x - x) <= kSamePlacePixels && std::fabs(c->y - y) <= kSamePlacePixels)
        for (size_t k = 0; k < ids.size(); k++)
            if (ids[k] == c->taken) {
                pick = (k + 1) % ids.size();
                break;
            }
    c->has = true, c->x = x, c->y = y, c->taken = ids[pick];
    return pick;
}

// ============================ a model's shape boxes ============================

/// A box in a model's space: a centre, three unit axes and the half sizes along them (a shape's box in its bone's space, taken to the model's)
struct ModelBox {
    V center = {0, 0, 0};
    V axis[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    V half = {0, 0, 0};
};

/// The box of a shape in the model's space: the file's centre and half sizes (extent) in the space of the bone the shape hangs on, carried through
/// that bone's rest pose (3x4, row by row; NULL: the model's own space: a skinned shape, whose box is the model's)
inline ModelBox shape_box_in_model(const float center[3], const float extent[3], const float* bone) {
    ModelBox b;
    if (!bone) return b.center = from(center), b.half = from(extent), b;
    b.center = bone_point(bone, from(center));
    const V col[3] = {{bone[0], bone[4], bone[8]}, {bone[1], bone[5], bone[9]}, {bone[2], bone[6], bone[10]}};
    const float e[3] = {extent[0], extent[1], extent[2]};
    float h[3];
    for (int i = 0; i < 3; i++) b.axis[i] = normalized(col[i], b.axis[i]), h[i] = e[i] * length(col[i]);
    return b.half = {h[0], h[1], h[2]}, b;
}

/// A model's box under a placement: the centre through the placement, each axis turned by the rotation (and bent by the scale, then unit again), the
/// half sizes by the scale's length along it. Exact for a uniform scale and for axes along the model's
inline Obb model_box_to_world(const Pose& p, const RotationConv& c, const ModelBox& m) {
    const Mat3 r = rotation_from(p.rotation, c);
    Obb b;
    b.center = object_point(p, c, m.center);
    const float h[3] = {m.half.x, m.half.y, m.half.z};
    float out[3];
    for (int i = 0; i < 3; i++) {
        const V scaled = {m.axis[i].x * p.scale[0], m.axis[i].y * p.scale[1], m.axis[i].z * p.scale[2]};
        b.axis[i] = normalized(r.apply(scaled), r.column(i));
        out[i] = h[i] * length(scaled);
    }
    return b.half = {out[0], out[1], out[2]}, b;
}

/// How far a point is from a box's surface (0 inside)
inline float distance_to_obb(V p, const Obb& b) {
    const V rel = sub(p, b.center);
    const float h[3] = {b.half.x, b.half.y, b.half.z};
    float sum = 0;
    for (int i = 0; i < 3; i++) {
        const float over = std::fabs(dot(b.axis[i], rel)) - h[i];
        if (over > 0) sum += over * over;
    }
    return std::sqrt(sum);
}

struct PointPick {
    bool found = false;
    size_t index = 0;        // into the boxes
    bool inside = false;     // the point is in that box (else it is the nearest within the tolerance)
    float distance = 0;
};

/// Which box a world point belongs to: of the boxes that hold it (each with `slack` more on every side) the smallest by volume (the lower index
/// of equals); if none holds it, the nearest within `tolerance` of its surface. A box with a side that is not positive (a degenerate shape) is
/// ignored. Nothing: not found
inline PointPick pick_by_point(const std::vector<Obb>& boxes, V p, float slack, float tolerance) {
    PointPick out;
    float best_volume = 0, best_distance = 0;
    for (size_t i = 0; i < boxes.size(); i++) {
        const Obb& b = boxes[i];
        if (!(b.half.x > 1e-4f && b.half.y > 1e-4f && b.half.z > 1e-4f)) continue;
        Obb s = b;
        s.half = {b.half.x + slack, b.half.y + slack, b.half.z + slack};
        if (!point_in_obb(p, s)) continue;
        const float volume = obb_volume(b);
        if (!out.found || !out.inside || volume < best_volume) out.found = out.inside = true, out.index = i, best_volume = volume, out.distance = distance_to_obb(p, b);
    }
    if (out.found) return out;
    for (size_t i = 0; i < boxes.size(); i++) {
        const Obb& b = boxes[i];
        if (!(b.half.x > 1e-4f && b.half.y > 1e-4f && b.half.z > 1e-4f)) continue;
        const float d = distance_to_obb(p, b), volume = obb_volume(b);
        if (d > tolerance) continue;
        if (!out.found || d < best_distance - 1e-6f || (std::fabs(d - best_distance) <= 1e-6f && volume < best_volume)) out.found = true, out.index = i, best_distance = d, best_volume = volume, out.distance = d;
    }
    return out;
}

// ============================ rectangles, cones, spheres ============================

/// What a baked rectangle's numbers mean, when the files do not say (docs/map-data.md)
constexpr bool kDefaultRectWhole = false;
constexpr bool kDefaultRectFlip = false;
struct RectConv {
    bool whole_extent = kDefaultRectWhole;   // the two extents are whole sizes (the corners at +-extent/2), else half sizes (at +-extent)
    bool flip_normal = kDefaultRectFlip;     // the normal is -(u x v), else u x v
};

inline V rect_normal(V u, V v, const RectConv& c) {
    const V n = normalized(cross(u, v), {0, 1, 0});
    return c.flip_normal ? mul(n, -1.0f) : n;
}

/// The corners of a rectangle light in order around it (a closed outline): centre +-u*e0 +-v*e1, e being the extent (half the extent
/// when the extents are whole sizes)
inline std::array<V, 4> rect_corners(V centre, V u, V v, const float extent[2], const RectConv& c) {
    const float k = c.whole_extent ? 0.5f : 1.0f;
    const V a = mul(u, extent[0] * k), b = mul(v, extent[1] * k);
    return {add(add(centre, a), b), sub(add(centre, b), a), sub(sub(centre, a), b), sub(add(centre, a), b)};
}

/// Two unit vectors at right angles to each other and to n: the axes of a rectangle light whose only given is its normal, turned about
/// the normal by roll degrees
inline void rect_axes_from_normal(V n, float roll_degrees, V* u, V* v) {
    n = normalized(n, {0, -1, 0});
    const V up = std::fabs(n.y) > 0.99f ? V{1, 0, 0} : V{0, 1, 0};
    const V u0 = normalized(cross(up, n), {1, 0, 0});
    const V v0 = cross(n, u0);
    const float a = roll_degrees * 3.14159265358979f / 180.0f, c = std::cos(a), s = std::sin(a);
    *u = add(mul(u0, c), mul(v0, s));
    *v = sub(mul(v0, c), mul(u0, s));
}

struct Polyline {
    std::vector<V> points;
    bool closed = false;
};

/// A circle of radius r about a centre in the plane spanned by the unit vectors a and b
inline Polyline circle(V centre, V a, V b, float r, int segments) {
    Polyline p;
    p.closed = true;
    for (int i = 0; i < segments; i++) {
        const float t = 6.28318530717959f * (float)i / (float)segments;
        p.points.push_back(add(centre, add(mul(a, r * std::cos(t)), mul(b, r * std::sin(t)))));
    }
    return p;
}

/// A spot's cone: four spokes from the apex to the rim and the rim, at `length` along the axis, of the outer angle (degrees, the cone's
/// half angle, at most 89)
inline std::vector<Polyline> cone_lines(V apex, V axis, float outer_degrees, float length, int rim_segments = 24) {
    axis = normalized(axis, {0, -1, 0});
    const float angle = std::min(std::max(outer_degrees, 0.0f), 89.0f) * 3.14159265358979f / 180.0f;
    const V up = std::fabs(axis.y) > 0.99f ? V{1, 0, 0} : V{0, 1, 0};
    const V a = normalized(cross(up, axis), {1, 0, 0}), b = cross(axis, a);
    const float r = length * std::tan(angle);
    const V base = add(apex, mul(axis, length));
    std::vector<Polyline> out;
    for (int k = 0; k < 4; k++) {
        const float t = 1.57079632679490f * (float)k;
        out.push_back({{apex, add(base, add(mul(a, r * std::cos(t)), mul(b, r * std::sin(t))))}, false});
    }
    out.push_back(circle(base, a, b, r, rim_segments));
    return out;
}

/// A sphere as its three great circles (the planes xy, yz and zx)
inline std::vector<Polyline> sphere_circles(V centre, float r, int segments = 32) {
    return {circle(centre, {1, 0, 0}, {0, 1, 0}, r, segments), circle(centre, {0, 1, 0}, {0, 0, 1}, r, segments),
            circle(centre, {0, 0, 1}, {1, 0, 0}, r, segments)};
}

}  // namespace mkwvk::editor_geom
