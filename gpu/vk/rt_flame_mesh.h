// SPDX-License-Identifier: GPL-3.0-or-later
// A flame the game draws as a mesh (the torch's program a2debe06673a442c: 30 triangles of one instance) as a light (docs/ray-tracing.md, The flame as a mesh, with its colour measured). Ours, not #727's.
//
// Two rules, apart from Vulkan so that they are tested without a game:
//  - the geometry: the triangles the draw's own vertex stage puts in the world this frame (emit::flame_mesh runs the stage in the interpreter, rt_spv_vm.h); this header checks them and makes the emitter's list;
//  - the colour: what the draw adds to the picture. A flame program's fragment stage is a ramp over a density that is a function of the screen (a refraction buffer, noise textures, a soft-particle depth), so no
//    point of the mesh can be asked for its colour: the picture says it. The scene's colour is copied before the draw and compared after it (shaders/rt_flame_measure.comp), and the mean of what the draw added
//    over the pixels it changed is the flame's emission record. The numbers of that reduction are here too (fixed point, so that the GPU adds them with integer atomics), and a CPU version for the tests.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace mkwvk::rt_flame_mesh {

constexpr uint32_t kTrisMax = 64;      // (triangles of a flame's mesh that are lights: the torch's is 30)
constexpr float kSizeMax = 5.0f;       // (metres: a mesh larger than this on its longest side is not a flame)
constexpr float kAreaMin = 1e-6f;      // (square metres: a triangle smaller than this is none: the stage collapses the mesh to its centre when the camera is within a metre of it)
constexpr float kPlaceMax = 1.0e5f;    // (a world place beyond 100 km is no reading)

// The reduction (shaders/rt_flame_measure.comp has the same numbers)
constexpr float kChange = 1.0e-4f;     // (a pixel is the draw's when one of its channels rose by more than this)
constexpr float kScale = 256.0f;       // (fixed point: the sums count 1/256 of a unit)
constexpr float kClamp = 8.0f;         // (one pixel adds at most this to a sum: 921,600 pixels of 8 x 256 is under the 32 bits of the sum)
constexpr uint32_t kMinPixels = 4;     // (fewer pixels changed than this: the flame is not in the picture, no record)

enum class Why : uint32_t { kOk = 0, kNoVertices, kNotFinite, kFarPlace, kTooLarge, kNoTriangle, kCount };
inline const char* why_name(Why w) {
    static const char* const names[static_cast<size_t>(Why::kCount)] = {"ok", "no vertices read", "a place that is not finite", "a place beyond 100 km", "larger than 5 m", "no triangle of any area"};
    return names[static_cast<size_t>(w)];
}

/// The mesh as the emitter list takes it: nine floats a triangle, the mean of the triangles' centres (by area), the sum of their areas and the longest side of the box
struct Mesh {
    std::vector<float> tris;
    float centre[3]{};
    float area = 0.0f, extent = 0.0f;
    uint32_t used = 0, dropped = 0;   // (triangles kept; degenerate or over the cap)
};

inline float area_of(const float* a, const float* b, const float* c) {
    const float u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    const float n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
    return 0.5f * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
}

/// The mesh of `count` vertices' world places (three floats each, in the order the draw's primitives take them: a list of triangles, or a strip when `strip`). Not a light when no place is wrong and some
/// triangle has an area; a place that is wrong makes the whole reading wrong (a vertex stage that was run on words it does not know)
inline Why build(const std::vector<float>& places, uint32_t count, bool strip, Mesh& out) {
    out = Mesh{};
    if (count < 3 || places.size() < static_cast<size_t>(count) * 3) return Why::kNoVertices;
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (uint32_t i = 0; i < count; i++)
        for (int c = 0; c < 3; c++) {
            const float v = places[static_cast<size_t>(i) * 3 + static_cast<size_t>(c)];
            if (!std::isfinite(v)) return Why::kNotFinite;
            if (std::fabs(v) > kPlaceMax) return Why::kFarPlace;
            lo[c] = std::min(lo[c], v), hi[c] = std::max(hi[c], v);
        }
    const float ex = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});
    if (!(ex <= kSizeMax)) return Why::kTooLarge;
    out.extent = ex;
    const uint32_t triangles = strip ? count - 2 : count / 3;
    double sum[3] = {0, 0, 0};
    for (uint32_t t = 0; t < triangles; t++) {
        const uint32_t i0 = strip ? t : t * 3, i1 = strip ? t + 1 + (t & 1u) : t * 3 + 1, i2 = strip ? t + 2 - (t & 1u) : t * 3 + 2;
        const float* a = &places[static_cast<size_t>(i0) * 3];
        const float* b = &places[static_cast<size_t>(i1) * 3];
        const float* c = &places[static_cast<size_t>(i2) * 3];
        const float ar = area_of(a, b, c);
        if (!(ar >= kAreaMin) || out.used >= kTrisMax) {
            out.dropped++;
            continue;
        }
        for (const float* p : {a, b, c})
            for (int k = 0; k < 3; k++) out.tris.push_back(p[k]);
        for (int k = 0; k < 3; k++) sum[k] += static_cast<double>(ar) * (a[k] + b[k] + c[k]) / 3.0;
        out.area += ar, out.used++;
    }
    if (out.used == 0) return Why::kNoTriangle;
    for (int k = 0; k < 3; k++) out.centre[k] = static_cast<float>(sum[k] / static_cast<double>(out.area));
    return Why::kOk;
}

/// The mesh's projected area on the screen in pixels (the triangles' areas summed, front and back layers both: only ratios of it are used), from the world-to-clip matrix (row major) and the picture's size; a
/// triangle with a vertex behind the camera is left out
inline float projected_area_px(const std::vector<float>& tris, const float vp[16], float width, float height) {
    double sum = 0;
    for (size_t t = 0; t + 9 <= tris.size(); t += 9) {
        float sx[3], sy[3];
        bool ok = true;
        for (int k = 0; k < 3 && ok; k++) {
            const float* p = &tris[t + static_cast<size_t>(k) * 3];
            float c[4];
            for (int i = 0; i < 4; i++) c[i] = vp[4 * i] * p[0] + vp[4 * i + 1] * p[1] + vp[4 * i + 2] * p[2] + vp[4 * i + 3];
            if (!(c[3] > 0.05f)) ok = false;
            else sx[k] = (c[0] / c[3] * 0.5f + 0.5f) * width, sy[k] = (c[1] / c[3] * 0.5f + 0.5f) * height;
        }
        if (!ok) continue;
        sum += 0.5 * std::fabs(static_cast<double>((sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0])));
    }
    return static_cast<float>(sum);
}

/// The colour the draw added, over the pixels it changed: the sums the GPU keeps (fixed point, red, green, blue, the pixels counted)
struct Sums {
    uint32_t s[4]{};
};
inline void add_pixel(Sums& sums, const float before[3], const float after[3]) {
    float d[3];
    bool changed = false;
    for (int c = 0; c < 3; c++) {
        d[c] = std::min(std::max(after[c] - before[c], 0.0f), kClamp);
        if (d[c] > kChange) changed = true;
    }
    if (!changed) return;
    for (int c = 0; c < 3; c++) sums.s[c] += static_cast<uint32_t>(d[c] * kScale);
    sums.s[3]++;
}
/// The mean colour from the sums, false when too few pixels changed: the record is off
inline bool mean_of(const Sums& sums, float rgb[3]) {
    rgb[0] = rgb[1] = rgb[2] = 0.0f;
    if (sums.s[3] < kMinPixels) return false;
    for (int c = 0; c < 3; c++) rgb[c] = static_cast<float>(sums.s[c]) / (kScale * static_cast<float>(sums.s[3]));
    return true;
}

}  // namespace mkwvk::rt_flame_mesh
