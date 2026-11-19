// Drawing a surface's triangles through the draw lists (vk_editor_lights.cpp): a triangle in the world is carried to clip space with the camera's matrix, CLIPPED against the near plane
// (a triangle that crosses the camera's plane must not smear across the screen), and its pieces projected to window pixels. Pure (tests/test_editor_surface_draw.cpp). No Vulkan, no ImGui.
#pragma once

#include <cmath>
#include <vector>

#include "map_editor.h"

namespace mkwvk::editor_surface {

struct P2 {
    float x, y;
};
struct Clip {
    double x, y, z, w;
};

/// A world point in clip space: the matrix is row-major, applied to column vectors (map_editor.h)
inline Clip to_clip(const map_editor::Mat4& m, const float p[3]) {
    const float* a = m.m;
    return {a[0] * (double)p[0] + a[1] * (double)p[1] + a[2] * (double)p[2] + a[3], a[4] * (double)p[0] + a[5] * (double)p[1] + a[6] * (double)p[2] + a[7],
            a[8] * (double)p[0] + a[9] * (double)p[1] + a[10] * (double)p[2] + a[11], a[12] * (double)p[0] + a[13] * (double)p[1] + a[14] * (double)p[2] + a[15]};
}

constexpr double kNearW = 1e-3;   // a clip point with w below this is behind or at the camera's plane

/// The window pixel of a clip point (w > 0): through the picture's rectangle, with the depth convention's flip of y
inline P2 to_pixel(const Clip& c, const mkwvk::PresentRect& rect, bool flip_y) {
    const double nx = c.x / c.w, ny = c.y / c.w;
    const double u = 0.5 * nx + 0.5, v = flip_y ? 0.5 - 0.5 * ny : 0.5 * ny + 0.5;
    return {(float)(rect.x + u * rect.w), (float)(rect.y + v * rect.h)};
}

/// A triangle (three world points) clipped against the plane w = kNearW and projected: 0 to 4 pixel points of the polygon that remains (3 when it is wholly in front, 0 when wholly behind)
inline int clip_triangle(const map_editor::Mat4& m, const float tri[9], const mkwvk::PresentRect& rect, bool flip_y, P2 out[4]) {
    Clip in[3] = {to_clip(m, tri), to_clip(m, tri + 3), to_clip(m, tri + 6)};
    Clip poly[4];
    int n = 0;
    for (int i = 0; i < 3; i++) {
        const Clip& a = in[i];
        const Clip& b = in[(i + 1) % 3];
        const bool ain = a.w > kNearW, bin = b.w > kNearW;
        if (ain) poly[n++] = a;
        if (ain != bin) {   // (the edge crosses the plane: the crossing point)
            const double t = (kNearW - a.w) / (b.w - a.w);
            poly[n++] = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, kNearW};
        }
    }
    for (int i = 0; i < n; i++) out[i] = to_pixel(poly[i], rect, flip_y);
    return n;
}

/// A segment (two world points) clipped against the near plane: false when wholly behind; else its two pixel ends
inline bool clip_segment(const map_editor::Mat4& m, const float a[3], const float b[3], const mkwvk::PresentRect& rect, bool flip_y, P2* pa, P2* pb) {
    Clip ca = to_clip(m, a), cb = to_clip(m, b);
    const bool ain = ca.w > kNearW, bin = cb.w > kNearW;
    if (!ain && !bin) return false;
    if (!ain || !bin) {
        const double t = (kNearW - ca.w) / (cb.w - ca.w);
        const Clip x = {ca.x + (cb.x - ca.x) * t, ca.y + (cb.y - ca.y) * t, ca.z + (cb.z - ca.z) * t, kNearW};
        if (!ain) ca = x;
        else cb = x;
    }
    *pa = to_pixel(ca, rect, flip_y), *pb = to_pixel(cb, rect, flip_y);
    return true;
}

/// A polygon's area in pixels (shoelace), for the tests and to skip slivers
inline float polygon_area(const P2* p, int n) {
    double s = 0;
    for (int i = 0; i < n; i++) s += (double)p[i].x * p[(i + 1) % n].y - (double)p[(i + 1) % n].x * p[i].y;
    return (float)std::fabs(0.5 * s);
}

}  // namespace mkwvk::editor_surface
