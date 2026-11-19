// The helper drawing of the values for the later ray tracing renderers (map_editor_file.h: RtLight, Beam, an emissive mark's blur and beam), as
// pure functions: the emitting face of a shape box, the direction a beam points in, a bundle of lines opening by the spread angle, and the outline
// of a light's source. The editor draws what they make with Dear ImGui's draw lists; nothing here is read by the game's renderer.
// tests/test_editor_rt_geom.cpp checks them on hand-computed cases. No Vulkan, no ImGui.
//
// THE EMITTING FACE, a guess and said so in the panel: of a shape's box, the face with the largest area (the two largest half sizes span it), its
// normal the box's own positive axis along the smallest half size. A flat window pane or a sign has one clear answer; a thin box that is nearly
// square, or a round bulb (a box round a sphere: all three sides alike), has no true one, and `side` (front, back, both) is how the author says which.
#pragma once

#include "map_editor_file.h"
#include "vk_editor_geom.h"

namespace mkwvk::editor_geom {

namespace me = mkwvk::map_editor;

constexpr float kDefaultBeamLength = 5.0f;   // metres drawn when the reach is 0 (the physical falloff has no end)
constexpr float kDegrees = 3.14159265358979f / 180.0f;

/// A flat emitting rectangle: its centre, the unit normal it faces, two unit axes in its plane and its half sizes along them
struct EmitFace {
    V centre, normal = {0, 1, 0}, u = {1, 0, 0}, v = {0, 0, 1};
    float hu = 0, hv = 0;
    bool near_square = false;   // its two sides within 10 %: the choice among the box's faces is weak
    bool cube_like = false;     // all three half sizes within 10 % of each other: no face is more than a guess (a bulb)
};

/// The largest face of a box (its axes in the box's own order for the plane; the normal along the smallest half size, positive)
inline EmitFace emit_face(const Obb& b) {
    const float h[3] = {b.half.x, b.half.y, b.half.z};
    int k = 0;
    for (int i = 1; i < 3; i++)
        if (h[i] < h[k]) k = i;
    const int i = (k + 1) % 3, j = (k + 2) % 3;
    const int first = std::min(i, j), second = std::max(i, j);
    EmitFace f;
    f.centre = b.center, f.normal = b.axis[k], f.u = b.axis[first], f.v = b.axis[second], f.hu = h[first], f.hv = h[second];
    const float big = std::max(f.hu, f.hv), small = std::min(f.hu, f.hv);
    f.near_square = big > 0 && small >= 0.9f * big;
    const float mx = std::max(h[0], std::max(h[1], h[2])), mn = std::min(h[0], std::min(h[1], h[2]));
    f.cube_like = mx > 0 && mn >= 0.9f * mx;
    return f;
}

/// The same face seen from the other side: the normal reversed, the axes kept
inline EmitFace flipped(EmitFace f) { return f.normal = mul(f.normal, -1.0f), f; }

struct BeamDirection {
    V dir;
    bool sun_missing = false;   // the mode asked for the sun and the scene has none known: the normal is used
};

/// Where a beam points from a face: the normal; or the normal tilted by `tilt[0]` degrees toward the face's u axis and `tilt[1]` toward its v axis
/// (azimuth and elevation: n cos a cos b + u sin a cos b + v sin b, a unit vector); or the sun's direction (the way its light travels) when the scene has one
inline BeamDirection beam_direction(const EmitFace& f, me::EmitMode mode, const float tilt[2], const V* sun) {
    BeamDirection out;
    out.dir = f.normal;
    if (mode == me::EmitMode::kTilted) {
        const float a = tilt[0] * kDegrees, b = tilt[1] * kDegrees;
        out.dir = normalized(add(add(mul(f.normal, std::cos(a) * std::cos(b)), mul(f.u, std::sin(a) * std::cos(b))), mul(f.v, std::sin(b))), f.normal);
    } else if (mode == me::EmitMode::kSun) {
        if (sun && length(*sun) > 1e-6f) out.dir = normalized(*sun, f.normal);
        else out.sun_missing = true;
    }
    return out;
}

/// The lines of a beam: from each corner of the face along `dir` for `length`, from the centre along `dir`, and, when the spread is not 0, eight
/// lines from the centre at the spread angle to `dir` around it (90: all in the face's plane's side: every direction of the half space)
inline std::vector<Polyline> beam_lines(const EmitFace& f, V dir, float spread_degrees, float length) {
    dir = normalized(dir, f.normal);
    std::vector<Polyline> out;
    const float su[4] = {-1, 1, 1, -1}, sv[4] = {-1, -1, 1, 1};
    for (int k = 0; k < 4; k++) {
        const V from = add(f.centre, add(mul(f.u, su[k] * f.hu), mul(f.v, sv[k] * f.hv)));
        out.push_back({{from, add(from, mul(dir, length))}, false});
    }
    out.push_back({{f.centre, add(f.centre, mul(dir, length))}, false});
    const float s = std::min(std::max(spread_degrees, 0.0f), me::kMaxSpread) * kDegrees;
    if (s > 0.5f * kDegrees) {
        const V up = std::fabs(dir.y) > 0.9f ? V{1, 0, 0} : V{0, 1, 0};
        const V p = normalized(cross(dir, up), {1, 0, 0}), q = cross(dir, p);
        for (int k = 0; k < 8; k++) {
            const float t = 0.785398163397448f * (float)k;
            const V ring = add(mul(p, std::cos(t)), mul(q, std::sin(t)));
            out.push_back({{f.centre, add(f.centre, mul(add(mul(dir, std::cos(s)), mul(ring, std::sin(s))), length))}, false});
        }
    }
    return out;
}

/// A beam's drawn length: its reach, or 5 m for the physical falloff
inline float beam_length(float reach) { return reach > 0 ? reach : kDefaultBeamLength; }

/// The outline of a point light's source (a sphere: three circles) or a spot's (a disc facing along its axis); a size of 0 is a point: nothing but a
/// tiny cross is drawn by the caller
inline std::vector<Polyline> source_outline(me::LightKind kind, V centre, V axis, float size, int segments = 32) {
    if (!(size > 0)) return {};
    if (kind == me::LightKind::kSpot) {
        V a, b;
        rect_axes_from_normal(axis, 0.0f, &a, &b);
        return {circle(centre, a, b, size, segments)};
    }
    return sphere_circles(centre, size, segments);
}

}  // namespace mkwvk::editor_geom
