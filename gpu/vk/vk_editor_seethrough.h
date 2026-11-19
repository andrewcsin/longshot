// Surfaces that write no depth (water, translucent glass and other blended materials, decals), the pure part. The depth point of a click lies on what is BEHIND them, so the editor also
// tests the cursor's ray against their triangles: the nearest hit IN FRONT of the solid point is the surface under the cursor; a second click at the same place steps to the next hit
// behind, and finally to the solid surface (then round again). The classes are the host's (host/oot_model_class.h), never names; a class the filters switch off is not a candidate.
// tests/test_editor_seethrough.cpp.
#pragma once

#include <cmath>
#include <vector>

#include "vk_editor_filter.h"

namespace mkwvk::editor_seethrough {

namespace ef = editor_filter;

/// The material classes that write no depth: water, decals, translucent (blended) surfaces
inline bool is_seethrough_class(int material_class) { return material_class == ef::kWater || material_class == ef::kDecal || material_class == ef::kTranslucent; }

/// Whether a shape can be the surface under the cursor by this rule: a see-through class that the filters leave on
inline bool candidate(const ef::Filters& f, int object_class, int material_class, bool emissive) {
    return is_seethrough_class(material_class) && ef::shape_shown(f, object_class, material_class, emissive);
}

constexpr float kInFront = 0.01f;   // metres: a hit this much nearer than the solid point is in front of it (a decal lies on its wall: within this it is the wall's own)

/// A shape's box may be FLAT (a water plane's box has no height: the file's bounds are exactly flat): it is usable all the same, inflated by a margin so that a ray enters it. false only for a
/// negative or non-finite half size (a box that is not there)
inline bool usable_half(float hx, float hy, float hz) { return hx >= 0 && hy >= 0 && hz >= 0 && std::isfinite(hx) && std::isfinite(hy) && std::isfinite(hz); }
constexpr float kBoxMargin = 0.05f;   // metres, added to each half size

/// The hits (their distances along the ray) in front of the solid point, nearest first, as indexes into `ts`. A negative solid distance means the sky: every hit counts
inline std::vector<int> in_front(const std::vector<float>& ts, float solid_t) {
    std::vector<int> idx;
    for (size_t i = 0; i < ts.size(); i++)
        if (solid_t < 0 || ts[i] < solid_t - kInFront) idx.push_back((int)i);
    for (size_t a = 1; a < idx.size(); a++)   // (insertion sort by distance: a handful of hits)
        for (size_t b = a; b > 0 && ts[(size_t)idx[b]] < ts[(size_t)idx[b - 1]]; b--) std::swap(idx[b], idx[b - 1]);
    return idx;
}

/// The click cycle at one place: the step is 0 for a new place, then one more each click at the same place; step `count` is the solid surface
struct Cycle {
    float x = -1e9f, y = -1e9f;
    int step = -1;   // -1: no click yet
};
constexpr float kSamePlace = 4.0f;   // pixels

inline bool same_place(const Cycle& c, float x, float y) { return c.step >= 0 && std::fabs(c.x - x) <= kSamePlace && std::fabs(c.y - y) <= kSamePlace; }

/// A click at (x, y) with `count` see-through hits in front of the solid point: the step it takes (0 .. count; count is the solid surface), the cycle updated
inline int advance(Cycle* c, float x, float y, int count) {
    const int next = same_place(*c, x, y) ? (c->step + 1) % (count + 1) : 0;
    c->x = x, c->y = y, c->step = next;
    return next;
}

/// The step the hover shows at (x, y): the one the last click there took, else the first
inline int shown_step(const Cycle& c, float x, float y, int count) { return same_place(c, x, y) && c.step <= count ? c.step : 0; }

}  // namespace mkwvk::editor_seethrough
