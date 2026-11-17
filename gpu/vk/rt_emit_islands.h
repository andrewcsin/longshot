// A draw's triangles split into islands (vk_rt_emitters.cpp, vk_rt_emit.cpp): the lanterns' glass is one batched draw, several lanterns in one mesh (the door's
// four lattice lanterns: program a1c74226a51fb7ce, one instance under three lanterns of 80, 62 and 64 triangles), so a rule by the whole draw's bounds never fits. Triangles
// that share a vertex place (to a millimetre) are one island; each island is its own shape: its surface (area, winding normal, centroid) and its bounds. Pure, with no Vulkan
// in it: tests/test_rt_emitters.py builds and runs it.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numeric>
#include <unordered_map>
#include <vector>

#include "rt_emitters_policy.h"

namespace mkwvk::rt_emitters {

constexpr float kWeld = 0.001f;         // (metres: vertices closer than this are one place)
constexpr uint32_t kIslandsMax = 64;    // (islands a draw gives; the rest are left out)
constexpr uint32_t kDrawTrisMax = 4096; // (triangles a draw may have for the split: kPaneTrisMax is for one island)

inline uint64_t weld_key(const float p[3]) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (int i = 0; i < 3; i++) {
        const uint64_t q = static_cast<uint64_t>(static_cast<int64_t>(std::llround(static_cast<double>(p[i]) / kWeld)));
        h = (h ^ q) * 0x100000001b3ull;
        h ^= h >> 31;
    }
    return h;
}

/// The island of each triangle of `world` (nine floats each, in the world), numbered by the first triangle that has it; returns how many
inline uint32_t split_islands(const std::vector<float>& world, std::vector<uint32_t>& island_of) {
    const size_t tris = world.size() / 9;
    island_of.assign(tris, 0);
    std::vector<uint32_t> parent(tris * 3);
    std::iota(parent.begin(), parent.end(), 0u);
    const auto find = [&](uint32_t x) {
        while (parent[x] != x) x = parent[x] = parent[parent[x]];
        return x;
    };
    std::unordered_map<uint64_t, uint32_t> at;
    for (size_t v = 0; v < tris * 3; v++) {
        const auto it = at.emplace(weld_key(&world[v * 3]), static_cast<uint32_t>(v));
        if (!it.second) parent[find(static_cast<uint32_t>(v))] = find(it.first->second);
    }
    for (size_t t = 0; t < tris; t++) {   // (the three vertices of a triangle are one island)
        parent[find(static_cast<uint32_t>(t * 3 + 1))] = find(static_cast<uint32_t>(t * 3));
        parent[find(static_cast<uint32_t>(t * 3 + 2))] = find(static_cast<uint32_t>(t * 3));
    }
    std::unordered_map<uint32_t, uint32_t> number;
    for (size_t t = 0; t < tris; t++) {
        const uint32_t root = find(static_cast<uint32_t>(t * 3));
        island_of[t] = number.emplace(root, static_cast<uint32_t>(number.size())).first->second;
    }
    return static_cast<uint32_t>(number.size());
}

/// The shapes of a draw's islands (at most kIslandsMax), grouped: islands whose boxes lie within `gap` times the larger one's half-diagonal of each other are ONE shape (a lantern's
/// glass arrives as several flat islands, one a side, or one a lattice field: together they are the lantern; a window of several fields is one pane). `gap` 0: no grouping. Each
/// shape has its surface by the winding `ccw` (the area, the area-weighted normal sum and the centroid of all its triangles: a closed group's normals cancel, a window's add up) and its
/// bounds (the box's centre and the farthest vertex from it), and the number of islands it holds
inline std::vector<PaneDraw> island_shapes(const std::vector<float>& world, bool ccw, float gap = 0.0f) {
    std::vector<uint32_t> island_of;
    const uint32_t n = split_islands(world, island_of);
    // (each island's box)
    std::vector<std::array<float, 6>> ibox(n, {1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f});
    for (size_t t = 0; t < island_of.size(); t++)
        for (int k = 0; k < 9; k++) {
            auto& b = ibox[island_of[t]];
            b[static_cast<size_t>(k % 3)] = std::min(b[static_cast<size_t>(k % 3)], world[t * 9 + static_cast<size_t>(k)]);
            b[static_cast<size_t>(3 + k % 3)] = std::max(b[static_cast<size_t>(3 + k % 3)], world[t * 9 + static_cast<size_t>(k)]);
        }
    // (the groups: a union of islands that touch, by their boxes; the pairs are tried for up to 256 islands)
    std::vector<uint32_t> group(n);
    std::iota(group.begin(), group.end(), 0u);
    const auto root = [&](uint32_t x) {
        while (group[x] != x) x = group[x] = group[group[x]];
        return x;
    };
    if (gap > 0.0f && n > 1 && n <= 256) {
        const auto half = [&](const std::array<float, 6>& b) {
            return 0.5f * std::sqrt((b[3] - b[0]) * (b[3] - b[0]) + (b[4] - b[1]) * (b[4] - b[1]) + (b[5] - b[2]) * (b[5] - b[2]));
        };
        for (uint32_t i = 0; i < n; i++)
            for (uint32_t j = i + 1; j < n; j++) {
                float d2 = 0;
                for (size_t k = 0; k < 3; k++) {
                    const float g = std::max({ibox[i][k] - ibox[j][k + 3], ibox[j][k] - ibox[i][k + 3], 0.0f});
                    d2 += g * g;
                }
                const float reach = gap * std::max(half(ibox[i]), half(ibox[j]));
                if (d2 <= reach * reach) group[root(i)] = root(j);
            }
    }
    std::unordered_map<uint32_t, uint32_t> number;   // (a group's root -> its shape's index, by the first island that has it)
    std::vector<uint32_t> shape_of(n);
    for (uint32_t i = 0; i < n; i++) shape_of[i] = number.emplace(root(i), static_cast<uint32_t>(number.size())).first->second;
    std::vector<PaneDraw> out(std::min<size_t>(number.size(), kIslandsMax));
    std::vector<std::array<float, 6>> box(out.size(), {1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f});
    std::vector<uint32_t> pieces(out.size(), 0);
    for (uint32_t i = 0; i < n; i++)
        if (shape_of[i] < out.size()) pieces[shape_of[i]]++;
    for (PaneDraw& d : out) d.surface.ccw = ccw;
    for (size_t t = 0; t < island_of.size(); t++) {
        const uint32_t i = shape_of[island_of[t]];
        if (i >= out.size()) continue;
        const float* v = &world[t * 9];
        out[i].surface.add(v, v + 3, v + 6);
        for (int k = 0; k < 9; k++) box[i][static_cast<size_t>(k % 3)] = std::min(box[i][static_cast<size_t>(k % 3)], v[k]), box[i][static_cast<size_t>(3 + k % 3)] = std::max(box[i][static_cast<size_t>(3 + k % 3)], v[k]);
    }
    for (size_t i = 0; i < out.size(); i++) {
        out[i].surface.finish();
        out[i].pieces = pieces[i];
        for (int k = 0; k < 3; k++) out[i].bound_centre[k] = 0.5f * (box[i][static_cast<size_t>(k)] + box[i][static_cast<size_t>(3 + k)]);
    }
    for (size_t t = 0; t < island_of.size(); t++) {
        const uint32_t i = shape_of[island_of[t]];
        if (i >= out.size()) continue;
        for (int k = 0; k < 3; k++) {
            const float* p = &world[t * 9 + static_cast<size_t>(k) * 3];
            const float dx = p[0] - out[i].bound_centre[0], dy = p[1] - out[i].bound_centre[1], dz = p[2] - out[i].bound_centre[2];
            out[i].bound_radius = std::max(out[i].bound_radius, std::sqrt(dx * dx + dy * dy + dz * dz));
        }
    }
    // (each flat shape's islands as rectangles in the shape's plane, for the shadow ray of `panes=point`: the plane's basis from the shape's normal, an island's vertices' extent on it, its centre's
    // height the mean of its vertices'; the area is the island's triangles'. The largest kPatchesMax by area are kept, the rest counted)
    struct Rect {
        float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f}, height = 0, area = 0, sum[3] = {0, 0, 0};   // (sum: the island's own area-weighted normals, for its flatness)
        uint32_t verts = 0;
    };
    std::vector<Rect> rect(n);
    for (size_t t = 0; t < island_of.size(); t++) {   // (every island's own flatness, whatever its shape: the rectangles below are for the flat shapes)
        const float* a = &world[t * 9];
        const float e1[3] = {a[3] - a[0], a[4] - a[1], a[5] - a[2]}, e2[3] = {a[6] - a[0], a[7] - a[1], a[8] - a[2]};
        float c[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        if (!ccw) c[0] = -c[0], c[1] = -c[1], c[2] = -c[2];
        Rect& r = rect[island_of[t]];
        for (int k = 0; k < 3; k++) r.sum[k] += 0.5f * c[k];
    }
    std::vector<std::array<float, 9>> basis(out.size());   // (n, u, v)
    std::vector<bool> flat(out.size(), false);
    for (size_t i = 0; i < out.size(); i++) {
        const Surface& sf = out[i].surface;
        const float nlen = std::sqrt(sf.sum[0] * sf.sum[0] + sf.sum[1] * sf.sum[1] + sf.sum[2] * sf.sum[2]);
        if (!(sf.area > 0.0f) || !(nlen / sf.area >= kFlat)) continue;
        flat[i] = true;
        float* b = basis[i].data();
        for (int k = 0; k < 3; k++) b[k] = sf.sum[k] / nlen;
        float up[3] = {0, 1, 0};
        if (std::fabs(b[1]) > 0.95f) up[0] = 1, up[1] = 0;
        float u[3] = {up[1] * b[2] - up[2] * b[1], up[2] * b[0] - up[0] * b[2], up[0] * b[1] - up[1] * b[0]};
        const float ul = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        for (int k = 0; k < 3; k++) b[3 + k] = u[k] / ul;
        b[6] = b[1] * b[5] - b[2] * b[4], b[7] = b[2] * b[3] - b[0] * b[5], b[8] = b[0] * b[4] - b[1] * b[3];
    }
    for (size_t t = 0; t < island_of.size(); t++) {
        const uint32_t i = shape_of[island_of[t]];
        if (i >= out.size() || !flat[i]) continue;
        Rect& r = rect[island_of[t]];
        const float* b = basis[i].data();
        for (int k = 0; k < 3; k++) {
            const float* p = &world[t * 9 + static_cast<size_t>(k) * 3];
            const float su = p[0] * b[3] + p[1] * b[4] + p[2] * b[5], sv = p[0] * b[6] + p[1] * b[7] + p[2] * b[8];
            r.lo[0] = std::min(r.lo[0], su), r.hi[0] = std::max(r.hi[0], su), r.lo[1] = std::min(r.lo[1], sv), r.hi[1] = std::max(r.hi[1], sv);
            r.height += p[0] * b[0] + p[1] * b[1] + p[2] * b[2], r.verts++;
        }
        const float* a = &world[t * 9];
        const float e1[3] = {a[3] - a[0], a[4] - a[1], a[5] - a[2]}, e2[3] = {a[6] - a[0], a[7] - a[1], a[8] - a[2]};
        const float cx = e1[1] * e2[2] - e1[2] * e2[1], cy = e1[2] * e2[0] - e1[0] * e2[2], cz = e1[0] * e2[1] - e1[1] * e2[0];
        r.area += 0.5f * std::sqrt(cx * cx + cy * cy + cz * cz);
    }
    // (a shape's best pane: the most planar of its islands of at least kPaneAreaMin: cloth that billows may hold a plane, a facade merged round a corner holds its planes)
    for (uint32_t isl = 0; isl < n; isl++) {
        const uint32_t i = shape_of[isl];
        const Rect& r = rect[isl];
        if (i >= out.size() || r.area < kPaneAreaMin) continue;
        const float flat = std::sqrt(r.sum[0] * r.sum[0] + r.sum[1] * r.sum[1] + r.sum[2] * r.sum[2]) / r.area;
        out[i].pane_flat = std::max(out[i].pane_flat, flat);
    }
    for (size_t i = 0; i < out.size(); i++) {
        if (!flat[i]) continue;
        std::vector<Patch> list;
        for (uint32_t isl = 0; isl < n; isl++) {
            if (shape_of[isl] != i || rect[isl].verts == 0) continue;
            const Rect& r = rect[isl];
            const float* b = basis[i].data();
            Patch k;
            const float cu = 0.5f * (r.lo[0] + r.hi[0]), cv = 0.5f * (r.lo[1] + r.hi[1]), h = r.height / static_cast<float>(r.verts);
            const float hu = std::max(0.5f * (r.hi[0] - r.lo[0]), 0.01f), hv = std::max(0.5f * (r.hi[1] - r.lo[1]), 0.01f);
            for (int c = 0; c < 3; c++) k.c[c] = b[c] * h + b[3 + c] * cu + b[6 + c] * cv, k.u[c] = b[3 + c] * hu, k.v[c] = b[6 + c] * hv;
            k.area = r.area;
            list.push_back(k);
        }
        std::stable_sort(list.begin(), list.end(), [](const Patch& a, const Patch& c) { return a.area > c.area; });
        out[i].n_patches = static_cast<uint32_t>(std::min<size_t>(list.size(), kPatchesMax));
        out[i].patches_dropped = static_cast<uint32_t>(list.size() - out[i].n_patches);
        for (uint32_t k = 0; k < out[i].n_patches; k++) out[i].patches[k] = list[k];
    }
    // (each shape's real triangles for the path mode to aim a ray at (rt_emissive.h): in the world, outward by the winding, the largest kTrisPerLight by area; shared with the cache of islands)
    for (size_t i = 0; i < out.size(); i++) {
        std::vector<std::pair<float, size_t>> by_area;   // (area, the triangle's first float)
        for (size_t t = 0; t < island_of.size(); t++) {
            if (shape_of[island_of[t]] != i) continue;
            const float* a = &world[t * 9];
            const float e1[3] = {a[3] - a[0], a[4] - a[1], a[5] - a[2]}, e2[3] = {a[6] - a[0], a[7] - a[1], a[8] - a[2]};
            const float cx = e1[1] * e2[2] - e1[2] * e2[1], cy = e1[2] * e2[0] - e1[0] * e2[2], cz = e1[0] * e2[1] - e1[1] * e2[0];
            by_area.push_back({0.5f * std::sqrt(cx * cx + cy * cy + cz * cz), t * 9});
        }
        if (by_area.size() > kTrisPerLight) {
            std::stable_sort(by_area.begin(), by_area.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
            out[i].tris_dropped = static_cast<uint32_t>(by_area.size() - kTrisPerLight);
            by_area.resize(kTrisPerLight);
        }
        auto tris = std::make_shared<std::vector<float>>();
        tris->reserve(by_area.size() * 9);
        for (const auto& x : by_area) {
            const float* a = &world[x.second];
            const int order[3] = {0, ccw ? 1 : 2, ccw ? 2 : 1};   // (a clockwise draw's triangles are turned: the normal is out of the front face)
            for (const int k : order)
                for (int c = 0; c < 3; c++) tris->push_back(a[k * 3 + c]);
        }
        out[i].tris = std::move(tris);
    }
    return out;
}

}  // namespace mkwvk::rt_emitters
