// SPDX-License-Identifier: GPL-3.0-or-later
// A terrain patch's holes, as rays see them (vk_rt_holes.cpp, shaders/rt_terrain_holes.comp, shaders/rt_alpha.glsl's kind 4; docs/ray-tracing.md, The ground's holes): the parts that are
// arithmetic. Nothing of Vulkan here, so that tests/test_rt_terrain_holes.cpp can run it on its own.
//
// The rule (read from the SPIR-V of the lit ground programs c47fca91e9571382 and de97d1daff5eb7a7 and of the holes' stages 9be36373b6c47567, 58ad8db34a72f9ec and 52338f7121fadc93,
// the same words in all): the fragment is discarded where max(red, green) of the patch's map at the nearest texel is over 0.501860797 (the map is RGBA8 UNORM: the bytes 128 and over;
// the red is the material id, so ids 128 and over are holes, and green over 128 is a second hole mask). The map's coordinate is the world's (x, z) through two scales and offsets of
// the fragment stage's block 9 (floats 20, 22, 23 and 32, 34, 35: u = (x c9[20] + c9[22]) c9[32] + c9[34], v = (z c9[20] + c9[23]) c9[32] + c9[35]), an affine map of the world's place:
// the patch's vertices are our own world positions (rt_scene_terrain.comp), so the map coordinate of any point of a triangle is the matrix applied to the point, the same
// interpolation of the three corners' coordinates (a triangle's vertices at the grid's morphed places, the map at their world places).
// A micro-triangle of the bits (level 3 to 5, rt_hit_math.h) is open only where the map is a hole at all four of its sample points (its centre and its three corners): the bits err
// towards solid by at most one micro-triangle, and the exact test (a candidate in a covered cell looks at the texel) takes that error away.
#pragma once

#include <cmath>
#include <cstdint>

namespace rt_terrain_holes {

constexpr float kThreshold = 0.501860797405242919921875f;

/// Whether a map texel (its red and green bytes) is a hole: the game's compare, on UNORM values
inline bool is_hole(uint32_t red, uint32_t green) {
    const float r = static_cast<float>(red) / 255.0f, g = static_cast<float>(green) / 255.0f;
    return (r > g ? r : g) > kThreshold;
}

/// The map coordinate of a world place: u = m0 x + m2 z + m4, v = m1 x + m3 z + m5 (vk_rt_scene.cpp's Cut::m, as holes_note makes it)
struct Uv {
    float u, v;
};
inline Uv map_uv(const float m[6], float x, float z) { return {m[0] * x + m[2] * z + m[4], m[1] * x + m[3] * z + m[5]}; }

/// The nearest texel of a map `size` wide and high, clamped to its edge (the bake's sampler; the exact test in the shader clamps the same way)
inline uint32_t texel_of(float coordinate, uint32_t size) {
    const float t = std::floor(coordinate * static_cast<float>(size));
    return t < 0.0f ? 0u : t >= static_cast<float>(size) ? size - 1u : static_cast<uint32_t>(t);
}

/// The four places of micro-triangle (cx, cy, upright) of a triangle at `level`, as barycentrics (u, v) of the corners 1 and 2: the centre first, then the micro-triangle's corners.
/// The cell and its direction are rt_hit::centre_of's (the shader has the same lines)
struct Samples {
    float u[4], v[4];
};
inline Samples samples_of(uint32_t cx, uint32_t cy, bool upright, uint32_t level) {
    uint32_t iu = cx, iv = cy;
    if (!upright) iu++, iv++;
    const float s = 1.0f / static_cast<float>(1u << level), d = upright ? s : -s;
    const float ax = static_cast<float>(iu) * s, ay = static_cast<float>(iv) * s;
    Samples r{};
    r.u[1] = ax, r.v[1] = ay;
    r.u[2] = ax + d, r.v[2] = ay;
    r.u[3] = ax, r.v[3] = ay + d;
    r.u[0] = (r.u[1] + r.u[2] + r.u[3]) / 3.0f, r.v[0] = (r.v[1] + r.v[2] + r.v[3]) / 3.0f;
    return r;
}

/// The bit of a micro-triangle (set: solid): any of its four sample places solid. solid_at(x, z): whether the map is not a hole at the world place. The triangle's corners
/// are world places (x, z) [3][2]
template <class SolidAt>
inline bool bit_of(const float corner[3][2], const Samples& s, SolidAt&& solid_at) {
    for (uint32_t k = 0; k < 4; k++) {
        const float w0 = 1.0f - s.u[k] - s.v[k];
        if (solid_at(w0 * corner[0][0] + s.u[k] * corner[1][0] + s.v[k] * corner[2][0], w0 * corner[0][1] + s.u[k] * corner[1][1] + s.v[k] * corner[2][1])) return true;
    }
    return false;
}

}   // namespace rt_terrain_holes
