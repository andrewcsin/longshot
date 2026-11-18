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

// ---- one measurement for all the measured draws of a run (the batch) ----
constexpr uint32_t kJobsMax = 16;   // (measured draws of one batch: a run of consecutive measured draws shares one copy and one reduction)

/// A rectangle of the picture in fractions of its width and height (x right, y down: the image's rows)
struct Rect {
    float x0 = 1.0f, y0 = 1.0f, x1 = 0.0f, y1 = 0.0f;
    bool empty() const { return !(x1 > x0) || !(y1 > y0); }
};
inline bool overlap(const Rect& a, const Rect& b) { return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1; }
inline void join(Rect& a, const Rect& b) { a.x0 = std::min(a.x0, b.x0), a.y0 = std::min(a.y0, b.y0), a.x1 = std::max(a.x1, b.x1), a.y1 = std::max(a.y1, b.y1); }

/// The mesh's rectangle on the picture (the triangles' vertices through the world-to-clip matrix, row major), `pad` fractions of the picture added, clipped to the picture; empty when no vertex is in front of the camera
inline Rect screen_rect(const std::vector<float>& tris, const float vp[16], float pad) {
    Rect r;
    for (size_t t = 0; t + 3 <= tris.size(); t += 3) {
        const float* p = &tris[t];
        float c[4];
        for (int i = 0; i < 4; i++) c[i] = vp[4 * i] * p[0] + vp[4 * i + 1] * p[1] + vp[4 * i + 2] * p[2] + vp[4 * i + 3];
        if (!(c[3] > 0.05f)) continue;
        const float x = c[0] / c[3] * 0.5f + 0.5f, y = 0.5f - c[1] / c[3] * 0.5f;
        r.x0 = std::min(r.x0, x), r.x1 = std::max(r.x1, x), r.y0 = std::min(r.y0, y), r.y1 = std::max(r.y1, y);
    }
    if (r.empty() && !(r.x1 >= r.x0 && r.y1 >= r.y0)) return Rect{};
    r.x0 = std::max(r.x0 - pad, 0.0f), r.y0 = std::max(r.y0 - pad, 0.0f), r.x1 = std::min(r.x1 + pad, 1.0f), r.y1 = std::min(r.y1 + pad, 1.0f);
    return r;
}

/// One measured draw of a batch: its rectangle, its projected area and the pixels it must change to replace its record
struct Job {
    Rect rect;
    float area = 0.0f;
    uint32_t need = 0;
};
/// The jobs whose rectangles overlap are one group (a flame's body and its glow stand at one place: their pixels cannot be told apart, the group's rise is shared between them by their areas): the groups' rectangles
/// are disjoint, so a pixel belongs to at most one
struct Groups {
    uint32_t count = 0;
    uint32_t group_of[kJobsMax]{}, need[kJobsMax]{};
    Rect rect[kJobsMax];
    float area[kJobsMax]{}, share[kJobsMax]{};   // (share: by job, its area over its group's)
};
inline Groups group_jobs(const Job* jobs, uint32_t n) {
    Groups g;
    uint32_t id[kJobsMax];
    Rect r[kJobsMax];
    for (uint32_t i = 0; i < n && i < kJobsMax; i++) id[i] = i, r[i] = jobs[i].rect;
    for (bool again = true; again;) {   // (merged until no two groups' rectangles overlap)
        again = false;
        for (uint32_t i = 0; i < n; i++)
            for (uint32_t j = i + 1; j < n; j++)
                if (id[i] != id[j] && overlap(r[id[i]], r[id[j]])) {
                    const uint32_t from = id[j], to = id[i];
                    join(r[to], r[from]);
                    for (uint32_t k = 0; k < n; k++)
                        if (id[k] == from) id[k] = to;
                    again = true;
                }
    }
    uint32_t number[kJobsMax];
    std::fill(std::begin(number), std::end(number), ~0u);
    for (uint32_t i = 0; i < n && i < kJobsMax; i++) {
        if (number[id[i]] == ~0u) number[id[i]] = g.count, g.rect[g.count] = r[id[i]], g.count++;
        const uint32_t k = number[id[i]];
        g.group_of[i] = k, g.need[k] += jobs[i].need, g.area[k] += jobs[i].area;
    }
    for (uint32_t i = 0; i < n && i < kJobsMax; i++) {
        const uint32_t k = g.group_of[i];
        uint32_t members = 0;
        for (uint32_t j = 0; j < n; j++) members += g.group_of[j] == k ? 1u : 0u;
        g.share[i] = g.area[k] > 0.0f ? jobs[i].area / g.area[k] : 1.0f / static_cast<float>(members);
    }
    return g;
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
