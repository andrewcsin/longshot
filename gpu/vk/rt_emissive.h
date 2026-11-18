// The emissive triangles of the lights we make, for the path mode to aim a ray at (docs/ray-tracing.md, Emission and openings, Emissive triangles; shaders/rt_lights_emissive.glsl reads what this
// writes; tests/test_rt_emissive.py). The pure part, with no Vulkan in it.
//
// WHY. The path mode takes no light list: a surface that glows adds its emission, and a path that lands on one picks it up. At night only 0.5 to 1.3 % of the bounce rays land on a glowing surface, so a
// street is lit by almost nothing. Aiming a ray at a POINT of a real emissive triangle is emission as well (it is what a light list stood for, made of the surface itself), and it needs nothing there to
// hit, so a bulb, which is in no instance, is sampled all the same.
//
// WHAT. For every light the grid holds (rt_light_grid.h: panes, lantern glass, bulbs) its real triangles in world space, outward by the draw's winding, a way to choose one by area in O(1), and what the
// surface emits. Where it lives: in the light grid's buffer, after the pane region (no new binding). With P = the header's word 7 (the pane region's first word) and C = the grid's capacity
// ((header word 4 - 8) / 20), the region starts at word E = P + C * kPaneLightWords:
//   E + 0 .. 15        header: [0] lights (the grid's count: the records are in the grid's own numbering), [1] triangles, [2] the slots' bits' first word (relative to E), [3] the light records' first word,
//                      [4] the triangles' first word, [5] total area (a float's bits), [6] triangles left out (the pool's end), [7] lights with a slot, [8..15] zero
//   E + 16 ..          the SLOT BITS: kSlotWords (128) words, bit s of the material slots set when a light listed here is the surface of material slot s: "this surface is sampled directly", so that a diffuse
//                      bounce that lands on it must not add its emission a second time (the record's alpha is the path agent's: 0 to 3; the custom index's free bits would be read as a slot by every reader
//                      that clamps it to 4095; so the flag is a bit here, per slot)
//   then               the LIGHT RECORDS, kLightWords (16) words each, the grid light's number i at E + [3] + 16 i:
//                      [0] first triangle (a number in the triangle list), [1] triangle count, [2] material slot (0xffffffff: none), [3] flags (below), [4..6] emission rgb (what a point of it radiates,
//                      the scene's linear colour: for a light with a slot only a fallback, the slot's record or measured mean is the value a hit or the pixel itself uses), [7] area (m2, the triangles'
//                      sum), [8..10] centre (the area-weighted centroid), [11] bounds radius, [12..14] the mean normal (unit, area-weighted; 0 for a closed object), [15] kind (0 bulb, 1 pane, 2 glass, 3 window)
//   then               the TRIANGLES, kTriWords (12) words each: v0.xyz, area; v1.xyz, alias probability (a float); v2.xyz, alias (a triangle number WITHIN the light, as bits). The vertices are in the
//                      winding the draw's front face says, so that cross(v1 - v0, v2 - v0) points out of the surface.
//   at [8]             the CELL LISTS ([9] words, the grid's index list's length, laid out as it is: the cell the grid's rt_grid_cell gives, whose indices start at word x of the grid's index list, has its list at
//                      [8] + (x - the index list's first word)): at most kCellMax light numbers, those that are ON and have triangles and are not wholly behind a one-sided pane's plane, by what they weigh in
//                      the cell (power over the squared distance of the cell's nearest point plus the area), the heaviest first; the first word holds the count in its high 16 bits and the light's number in
//                      the low 16. A few uniform draws among a list that short find the lights that matter; the grid's own list (stand-in lights, up to 24 a cell, most of them off or behind) is not it
// THE ALIAS TABLE (Vose): a triangle is chosen by one uniform number to pick an entry k = floor(u0 n) and a second to take k (u1 < prob[k]) or its alias: O(1), exact, a pdf of area / total area, and
// the point inside it uniform by the usual square-root mapping, so the pdf of a point is 1 / the light's area whichever triangle holds it. A CDF would be a search (log n) for the same thing; the
// tables are built once per light, and the lights are static (a moving one is read again as today).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "rt_emitters_policy.h"

namespace mkwvk::rt_emissive {

constexpr uint32_t kHeadWords = 16, kSlotWords = 128, kLightWords = 16, kTriWords = 12;
constexpr uint32_t kNoSlot = 0xffffffffu;
constexpr uint32_t kCellMax = 8;   // (the lights a grid cell lists for the path mode, the ones that weigh most there)
constexpr uint32_t kTrisMax = 32768;   // (triangles the pool holds: 1.5 MB; the rest are counted)
enum Flags : uint32_t {
    kOneSided = 1,    // (a pane: it radiates from its front side only)
    kHasSlot = 2,     // (the surface has a material slot with an emission record: read it)
    kTwoSided = 32,   // (a flame's quad: both sides radiate, with no cosine at the emitter: a thin sheet that stands for a volume)
    kHasSky = 128,    // (a glass pane whose sky is MEASURED: `emission` is the colour that was behind its draw (the dome's), the radiance that arrives from outside; else the shader reads the sky term)
    kSunPasses = 256,   // (ours: the pane's opening lets the sun's RAY pass (the instances of its object block have the pass mask, rt_sunpass.h), so the far-face term keeps no sun of its own: the sun is counted once, by the ray)
    kBothFaces = 64,  // (an opaque glass pane of the glass set: it radiates to the face the receiver is on, with the cosine of that face: which side is outdoors is the shader's test)
    kEstimate = 4,    // (the surface's record is an ESTIMATE (the folded colour times the pane share, or a flame's coverage), not a texture's mean: the status counts the light that comes of them)
    kGuess = kEstimate,   // (the name it had)
    kBulb = 8,        // (the emission is the game's own drawn colour of an unlit ball, in no instance)
    kClosed = 16,     // (a closed object: radiates from every side)
};

/// The pool's size in bytes for a grid of `capacity` lights (after the pane region), with the cell lists' room (as long as the grid's largest index list)
inline uint64_t region_bytes(uint32_t capacity, uint32_t index_max = 1u << 19) {
    return (static_cast<uint64_t>(kHeadWords) + kSlotWords + static_cast<uint64_t>(capacity) * kLightWords + static_cast<uint64_t>(kTrisMax) * kTriWords + index_max) * 4;
}

/// Vose's alias method over `n` weights (areas): prob[k] in 0..1 and alias[k]; a pick of k uniform then a coin against prob[k] gives each i with probability w[i] / sum
inline void alias_build(const float* w, uint32_t n, float* prob, uint32_t* alias) {
    double total = 0;
    for (uint32_t i = 0; i < n; i++) total += std::max(w[i], 0.0f);
    std::vector<double> scaled(n);
    std::vector<uint32_t> small, large;
    for (uint32_t i = 0; i < n; i++) {
        scaled[i] = total > 0 ? std::max(w[i], 0.0f) * n / total : 1.0;
        alias[i] = i, prob[i] = 1.0f;
        (scaled[i] < 1.0 ? small : large).push_back(i);
    }
    while (!small.empty() && !large.empty()) {
        const uint32_t s = small.back(), l = large.back();
        small.pop_back();
        prob[s] = static_cast<float>(scaled[s]), alias[s] = l;
        scaled[l] = scaled[l] + scaled[s] - 1.0;
        if (scaled[l] < 1.0) large.pop_back(), small.push_back(l);
    }
    // (what is left holds the rounding: probability 1)
}

/// The 80 triangles of a ball (an icosahedron cut once, as the lanterns' bulbs are), outward, round `centre` with radius r; nine floats each
inline void icosphere(const float centre[3], float r, std::vector<float>& out) {
    const float t = (1.0f + std::sqrt(5.0f)) * 0.5f;
    float v[12][3] = {{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0}, {0, -1, t}, {0, 1, t}, {0, -1, -t}, {0, 1, -t}, {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}};
    static const int f[20][3] = {{0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11}, {1, 5, 9}, {5, 11, 4}, {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
                                 {3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8}, {3, 8, 9}, {4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1}};
    for (auto& p : v) {
        const float l = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
        for (float& c : p) c /= l;
    }
    const auto mid = [](const float a[3], const float b[3], float m[3]) {
        for (int i = 0; i < 3; i++) m[i] = 0.5f * (a[i] + b[i]);
        const float l = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
        for (int i = 0; i < 3; i++) m[i] /= l;
    };
    const auto put = [&](const float a[3], const float b[3], const float c[3]) {
        for (const float* p : {a, b, c})
            for (int i = 0; i < 3; i++) out.push_back(centre[i] + r * p[i]);
    };
    for (const auto& tri : f) {
        float ab[3], bc[3], ca[3];
        const float *a = v[tri[0]], *b = v[tri[1]], *c = v[tri[2]];
        mid(a, b, ab), mid(b, c, bc), mid(c, a, ca);
        put(a, ab, ca), put(ab, b, bc), put(ca, bc, c), put(ab, bc, ca);
    }
}

/// The 80 triangles of an ellipsoid at `centre` with the horizontal semi-axis `a` (x and z) and the vertical `h` (y): a flame's proxy (a flame burns upward)
inline void ellipsoid(const float centre[3], float a, float h, std::vector<float>& out) {
    const float origin[3] = {0, 0, 0};
    const size_t first = out.size();
    icosphere(origin, 1.0f, out);
    for (size_t i = first; i + 3 <= out.size(); i += 3) out[i] = centre[0] + a * out[i], out[i + 1] = centre[1] + h * out[i + 1], out[i + 2] = centre[2] + a * out[i + 2];
}
/// The area of triangles of nine floats each
inline float triangles_area(const std::vector<float>& t) {
    double area = 0;
    for (size_t i = 0; i + 9 <= t.size(); i += 9) {
        const float* p = &t[i];
        const float u[3] = {p[3] - p[0], p[4] - p[1], p[5] - p[2]}, v[3] = {p[6] - p[0], p[7] - p[1], p[8] - p[2]};
        const float c[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
        area += 0.5 * std::sqrt(static_cast<double>(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]));
    }
    return static_cast<float>(area);
}

/// What a light is for the cell lists: where it is, its area, power (the luminance of what it emits, the stand-in colour where the slot's record is not known here) and whether it has triangles
struct Info {
    float centre[3]{}, normal[3]{}, area = 0, power = 0;
    bool one_sided = false, has_tris = false;
};
/// What a light weighs for the receivers of a cell (a box lo..hi): 0 when it is off, has no triangle or lies wholly behind a one-sided pane's plane; else power * area / (d2 + area), d the distance
/// from the light's centre to the box's nearest point (an upper bound for any receiver in it). 0 under `cut`
inline float listing_weight(const Info& l, const float lo[3], const float hi[3], float cut) {
    if (!l.has_tris || !(l.power > 0.0f) || !(l.area > 0.0f)) return 0.0f;
    float d2 = 0;
    for (int k = 0; k < 3; k++) {
        const float g = l.centre[k] < lo[k] ? lo[k] - l.centre[k] : l.centre[k] > hi[k] ? l.centre[k] - hi[k] : 0.0f;
        d2 += g * g;
    }
    if (l.one_sided && (l.normal[0] != 0.0f || l.normal[1] != 0.0f || l.normal[2] != 0.0f)) {
        bool front = false;
        for (int c = 0; c < 8 && !front; c++) {
            const float p[3] = {c & 1 ? hi[0] : lo[0], c & 2 ? hi[1] : lo[1], c & 4 ? hi[2] : lo[2]};
            front = (p[0] - l.centre[0]) * l.normal[0] + (p[1] - l.centre[1]) * l.normal[1] + (p[2] - l.centre[2]) * l.normal[2] > 0.0f;
        }
        if (!front) return 0.0f;
    }
    const float w = l.power * l.area / (d2 + l.area);
    return w >= cut ? w : 0.0f;
}

/// What a light adds to the pool: its triangles (world, outward, nine floats each), what it emits and what it is
struct Source {
    const std::vector<float>* tris = nullptr;
    uint32_t slot = kNoSlot, flags = 0, kind = 0;
    float emission[3]{};
    float power = 0;   // (the luminance the cell lists weigh the light by when it is more than its emission's: a window pane passes the sun and the sky, which its record does not hold)
};

/// The built region: the words (for the grid's buffer, from word E) and what it holds
struct Built {
    std::vector<uint32_t> words;
    uint32_t lights = 0, triangles = 0, left_out = 0, with_slot = 0;
    uint32_t with_mean = 0, with_estimate = 0, bulbs = 0, flames = 0, no_record = 0, sprites = 0;   // (the lights by what they radiate by: a record that is a texture's mean, a record that is an estimate, a bulb's drawn colour, a flame's estimate, and surfaces with no record: not in the list)
    float area = 0;
    float area_by_kind[4]{};
    uint32_t tris_by_kind[4]{}, lights_by_kind[4]{};
    uint32_t cells = 0, cells_capped = 0, cells_hist[kCellMax + 1]{};
    uint64_t cells_cut = 0;   // (candidates the cap of kCellMax left out, over all cells: what the cap cut)   // (the cell lists: cells, those whose list was cut at kCellMax, and how many have 0 .. kCellMax lights)
    float cells_mean = 0;
    std::vector<float> list_power;   // (per light: Source::power, the cell lists' weight of a window)
};

inline void put_float(std::vector<uint32_t>& w, size_t at, float f) { std::memcpy(&w[at], &f, 4); }

/// The region for the grid's lights in their numbers (a light with no triangles has a record of a count 0: nothing to aim at). Over kTrisMax triangles the last lights lose theirs (counted)
inline Built build(const std::vector<Source>& lights) {
    Built out;
    out.lights = static_cast<uint32_t>(lights.size());
    const size_t light_at = kHeadWords + kSlotWords;
    size_t tri_at = light_at + lights.size() * kLightWords;
    out.words.assign(tri_at, 0u);
    out.list_power.assign(lights.size(), 0.0f);
    uint32_t tri_number = 0;
    // (over kTrisMax triangles the lights that keep theirs are the strongest, not the last in key order: by the luminance of what they radiate times their area, so that a pane of a window is not lost to a wall's
    // flat islands and which lights are cut does not change with the order they were made in)
    std::vector<uint8_t> kept(lights.size(), 1);
    {
        uint64_t all = 0;
        for (const Source& s : lights) all += s.tris ? s.tris->size() / 9 : 0;
        if (all > kTrisMax) {
            std::vector<std::pair<double, size_t>> order;
            for (size_t i = 0; i < lights.size(); i++) {
                if (!lights[i].tris || lights[i].tris->empty()) continue;
                double area = 0;
                for (size_t t = 0; t + 9 <= lights[i].tris->size(); t += 9) {
                    const float* v = &(*lights[i].tris)[t];
                    const float e1[3] = {v[3] - v[0], v[4] - v[1], v[5] - v[2]}, e2[3] = {v[6] - v[0], v[7] - v[1], v[8] - v[2]};
                    const float c[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
                    area += 0.5 * std::sqrt(static_cast<double>(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]));
                }
                const double l = 0.2126 * lights[i].emission[0] + 0.7152 * lights[i].emission[1] + 0.0722 * lights[i].emission[2];
                order.emplace_back(-(l > 0.0 ? l : 1e-6) * area, i);
            }
            std::sort(order.begin(), order.end());
            uint64_t used = 0;
            std::fill(kept.begin(), kept.end(), static_cast<uint8_t>(0));
            for (const auto& o : order) {
                const uint64_t n = lights[o.second].tris->size() / 9;
                if (used + n > kTrisMax) continue;
                used += n, kept[o.second] = 1;
            }
            for (size_t i = 0; i < lights.size(); i++)
                if (!lights[i].tris || lights[i].tris->empty()) kept[i] = 1;
        }
    }
    for (size_t i = 0; i < lights.size(); i++) {
        const Source& s = lights[i];
        const size_t rec = light_at + i * kLightWords;
        const uint32_t kind = s.kind < 4 ? s.kind : 0;
        out.list_power[i] = s.power;
        out.words[rec + 0] = tri_number, out.words[rec + 2] = s.slot, out.words[rec + 3] = s.flags, out.words[rec + 15] = kind;
        for (int c = 0; c < 3; c++) put_float(out.words, rec + 4 + static_cast<size_t>(c), s.emission[c]);
        out.lights_by_kind[kind]++;
        if (s.flags & kTwoSided) out.sprites++;   // (a flame's quad: its record is evaluated every frame)
        else if (s.flags & kBulb) (s.flags & kEstimate ? out.flames : out.bulbs)++;   // (a flame with a slot is a flame: its record is its texture's mean colour)
        else if (s.flags & kHasSlot) (s.flags & kEstimate ? out.with_estimate : out.with_mean)++;
        else out.no_record++;
        if (s.slot != kNoSlot && s.slot < kSlotWords * 32) out.words[kHeadWords + s.slot / 32] |= 1u << (s.slot % 32), out.with_slot++;
        const uint32_t n = s.tris ? static_cast<uint32_t>(s.tris->size() / 9) : 0;
        if (n == 0) continue;
        if (!kept[i] || tri_number + n > kTrisMax) {
            out.left_out += n;
            continue;
        }
        std::vector<float> area(n);
        double total = 0, cx[3] = {0, 0, 0}, nsum[3] = {0, 0, 0};
        for (uint32_t t = 0; t < n; t++) {
            const float* v = &(*s.tris)[t * 9];
            const float e1[3] = {v[3] - v[0], v[4] - v[1], v[5] - v[2]}, e2[3] = {v[6] - v[0], v[7] - v[1], v[8] - v[2]};
            const float c[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
            area[t] = 0.5f * std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
            total += area[t];
            for (int k = 0; k < 3; k++) cx[k] += area[t] * (v[k] + v[3 + k] + v[6 + k]) / 3.0, nsum[k] += 0.5 * c[k];
        }
        std::vector<float> prob(n);
        std::vector<uint32_t> alias(n);
        alias_build(area.data(), n, prob.data(), alias.data());
        out.words.resize(tri_at + static_cast<size_t>(n) * kTriWords);
        for (uint32_t t = 0; t < n; t++) {
            const float* v = &(*s.tris)[t * 9];
            uint32_t* w = &out.words[tri_at + static_cast<size_t>(t) * kTriWords];
            for (int k = 0; k < 3; k++) put_float(out.words, tri_at + t * kTriWords + static_cast<size_t>(k), v[k]), put_float(out.words, tri_at + t * kTriWords + 4 + static_cast<size_t>(k), v[3 + k]),
                put_float(out.words, tri_at + t * kTriWords + 8 + static_cast<size_t>(k), v[6 + k]);
            put_float(out.words, tri_at + t * kTriWords + 3, area[t]), put_float(out.words, tri_at + t * kTriWords + 7, prob[t]);
            w[11] = alias[t];
        }
        const double inv = total > 0 ? 1.0 / total : 0.0;
        float centre[3];
        for (int k = 0; k < 3; k++) centre[k] = static_cast<float>(cx[k] * inv);
        float radius = 0;
        for (uint32_t t = 0; t < n; t++)
            for (int q = 0; q < 3; q++) {
                const float* v = &(*s.tris)[t * 9 + static_cast<size_t>(q) * 3];
                const float d[3] = {v[0] - centre[0], v[1] - centre[1], v[2] - centre[2]};
                radius = std::max(radius, std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
            }
        put_float(out.words, rec + 7, static_cast<float>(total));
        for (int k = 0; k < 3; k++) put_float(out.words, rec + 8 + static_cast<size_t>(k), centre[k]);
        put_float(out.words, rec + 11, radius);
        const double nl = std::sqrt(nsum[0] * nsum[0] + nsum[1] * nsum[1] + nsum[2] * nsum[2]);
        for (int k = 0; k < 3; k++) put_float(out.words, rec + 12 + static_cast<size_t>(k), (s.flags & kClosed) || !(nl > 1e-9) ? 0.0f : static_cast<float>(nsum[k] / nl));
        out.words[rec + 1] = n;
        tri_at += static_cast<size_t>(n) * kTriWords;
        tri_number += n;
        out.area += static_cast<float>(total), out.area_by_kind[kind] += static_cast<float>(total), out.tris_by_kind[kind] += n;
    }
    out.triangles = tri_number;
    out.words[0] = out.lights, out.words[1] = tri_number, out.words[2] = kHeadWords, out.words[3] = kHeadWords + kSlotWords, out.words[4] = static_cast<uint32_t>(light_at + lights.size() * kLightWords);
    put_float(out.words, 5, out.area);
    out.words[6] = out.left_out, out.words[7] = out.with_slot;
    return out;
}

/// What the records say each light is, for the cell lists (the stand-in colour in the record is the power's proxy)
inline std::vector<Info> infos_of(const Built& b) {
    std::vector<Info> out(b.lights);
    const size_t rec = static_cast<size_t>(kHeadWords + kSlotWords);
    for (uint32_t i = 0; i < b.lights; i++) {
        const size_t r = rec + static_cast<size_t>(i) * kLightWords;
        const auto f = [&](size_t k) {
            float v;
            std::memcpy(&v, &b.words[r + k], 4);
            return v;
        };
        Info& o = out[i];
        o.has_tris = b.words[r + 1] != 0;
        o.area = f(7);
        for (int c = 0; c < 3; c++) o.centre[c] = f(8 + static_cast<size_t>(c)), o.normal[c] = f(12 + static_cast<size_t>(c));
        o.one_sided = (b.words[r + 3] & kOneSided) != 0;
        o.power = std::max(0.2126f * f(4) + 0.7152f * f(5) + 0.0722f * f(6), i < b.list_power.size() ? b.list_power[i] : 0.0f);
    }
    return out;
}

/// The cell lists (header word 8): `cells` are the grid's cells in the order of its table's buckets, each with its box and the grid's index segment (first, count); the list of a cell goes to the same
/// place in a copy of the index list, `index_words` long. Appended to the region
struct CellBox {
    float lo[3], hi[3];
    uint32_t first, count;
};
/// The candidates of a cell are ALL the lights of the list (`grid_indices` is only the index list's size and where each cell's segment is: the stand-in ranges say nothing here), ranked by the light's own
/// weight: its record's power times its area over the squared distance (plus the area) to the cell's nearest point; a light under `cut` there, off, with no triangle or behind a pane is no candidate. The
/// cap is kCellMax by that measure, and what it cut is counted. A cell's segment is at least kCellMax words (the grid pads it)
constexpr float kListCut = 0.02f;   // (the weight under which a light is not worth a ray in a cell: the cutoff the stand-in lights have too)
inline void append_cells(Built& b, const std::vector<CellBox>& cells, const std::vector<uint32_t>& grid_indices, float cut) {
    const std::vector<Info> info = infos_of(b);
    std::vector<uint32_t> list(grid_indices.size(), 0u);
    std::vector<float> reach2(info.size(), 0.0f);   // (the squared distance beyond which a light weighs under `cut`: power * area / cut - area; none without a cut)
    for (size_t i = 0; i < info.size(); i++) reach2[i] = cut > 0.0f ? std::max(info[i].power * info[i].area / cut - info[i].area, 0.0f) : 1.0e30f;
    double sum = 0;
    for (const CellBox& c : cells) {
        std::vector<std::pair<float, uint32_t>> ranked;
        for (uint32_t light = 0; light < info.size(); light++) {
            const Info& l = info[light];
            if (!l.has_tris || !(l.power > 0.0f) || !(l.area > 0.0f)) continue;
            float d2 = 0;
            for (int k = 0; k < 3; k++) {
                const float g = l.centre[k] < c.lo[k] ? c.lo[k] - l.centre[k] : l.centre[k] > c.hi[k] ? l.centre[k] - c.hi[k] : 0.0f;
                d2 += g * g;
            }
            if (d2 > reach2[light]) continue;   // (too far: under the cut)
            const float w = listing_weight(l, c.lo, c.hi, cut);
            if (w > 0.0f) ranked.push_back({w, light});
        }
        std::stable_sort(ranked.begin(), ranked.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
        const uint32_t n = static_cast<uint32_t>(std::min<size_t>(ranked.size(), kCellMax));
        b.cells++, b.cells_hist[n]++, sum += n;
        if (ranked.size() > kCellMax) b.cells_capped++, b.cells_cut += ranked.size() - kCellMax;
        for (uint32_t k = 0; k < n && c.first + k < list.size(); k++) list[c.first + k] = ranked[k].second | (k == 0 ? n << 16 : 0u);
    }
    b.cells_mean = b.cells ? static_cast<float>(sum / b.cells) : 0.0f;
    b.words[8] = static_cast<uint32_t>(b.words.size()), b.words[9] = static_cast<uint32_t>(list.size());
    b.words.insert(b.words.end(), list.begin(), list.end());
}

/// The point of light `i` a pair of random numbers per step picks (the shader's rt_emissive_sample: the same arithmetic): xi.x picks the alias entry, xi.y the coin, xi.z and xi.w the point.
/// false: the light has no triangle. area is the light's total area (the pdf of the point is 1 / area)
inline bool sample(const Built& b, uint32_t i, const float xi[4], float point[3], float normal[3], float* area) {
    if (i >= b.lights) return false;
    const size_t rec = static_cast<size_t>(kHeadWords + kSlotWords) + static_cast<size_t>(i) * kLightWords;
    const uint32_t first = b.words[rec], count = b.words[rec + 1];
    if (count == 0) return false;
    float total;
    std::memcpy(&total, &b.words[rec + 7], 4);
    const uint32_t k = std::min(static_cast<uint32_t>(xi[0] * static_cast<float>(count)), count - 1);
    const size_t base = b.words[4];   // (the triangles' first word)
    const auto tri = [&](uint32_t t) { return base + static_cast<size_t>(first + t) * kTriWords; };
    float prob;
    std::memcpy(&prob, &b.words[tri(k) + 7], 4);
    const uint32_t pick = xi[1] < prob ? k : b.words[tri(k) + 11];
    float v[9];
    const size_t at = tri(pick);
    for (int c = 0; c < 3; c++) std::memcpy(&v[c], &b.words[at + static_cast<size_t>(c)], 4), std::memcpy(&v[3 + c], &b.words[at + 4 + static_cast<size_t>(c)], 4), std::memcpy(&v[6 + c], &b.words[at + 8 + static_cast<size_t>(c)], 4);
    const float r = std::sqrt(xi[2]), u = 1.0f - r, w = xi[3] * r, t = r - w;   // (barycentrics: (u, t, w), uniform over the triangle)
    for (int c = 0; c < 3; c++) point[c] = u * v[c] + t * v[3 + c] + w * v[6 + c];
    const float e1[3] = {v[3] - v[0], v[4] - v[1], v[5] - v[2]}, e2[3] = {v[6] - v[0], v[7] - v[1], v[8] - v[2]};
    const float c[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
    const float l = std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
    for (int k2 = 0; k2 < 3; k2++) normal[k2] = l > 0 ? c[k2] / l : 0.0f;
    *area = total;
    return true;
}

}  // namespace mkwvk::rt_emissive
