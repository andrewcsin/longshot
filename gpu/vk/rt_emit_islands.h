// A draw's triangles split into islands (vk_rt_emitters.cpp, vk_rt_emit.cpp): the lanterns' glass is one batched draw, several lanterns in one mesh (the door's
// four lattice lanterns: program a1c74226a51fb7ce, one instance under three lanterns of 80, 62 and 64 triangles), so a rule by the whole draw's bounds never fits. Triangles
// that share a vertex place (to a millimetre) are one island; each island is its own shape: its surface (area, winding normal, centroid) and its bounds. Pure, with no Vulkan
// in it: tests/test_rt_emitters.py builds and runs it.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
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

/// The shapes of a draw's islands (at most kIslandsMax): each one's surface by the winding `ccw`, and its bounds (the box's centre and the farthest vertex from it)
inline std::vector<PaneDraw> island_shapes(const std::vector<float>& world, bool ccw) {
    std::vector<uint32_t> island_of;
    const uint32_t n = split_islands(world, island_of);
    std::vector<PaneDraw> out(std::min(n, kIslandsMax));
    std::vector<std::array<float, 6>> box(out.size(), {1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f});
    for (PaneDraw& d : out) d.surface.ccw = ccw;
    for (size_t t = 0; t < island_of.size(); t++) {
        const uint32_t i = island_of[t];
        if (i >= out.size()) continue;
        const float* v = &world[t * 9];
        out[i].surface.add(v, v + 3, v + 6);
        for (int k = 0; k < 9; k++) box[i][static_cast<size_t>(k % 3)] = std::min(box[i][static_cast<size_t>(k % 3)], v[k]), box[i][static_cast<size_t>(3 + k % 3)] = std::max(box[i][static_cast<size_t>(3 + k % 3)], v[k]);
    }
    for (size_t i = 0; i < out.size(); i++) {
        out[i].surface.finish();
        for (int k = 0; k < 3; k++) out[i].bound_centre[k] = 0.5f * (box[i][static_cast<size_t>(k)] + box[i][static_cast<size_t>(3 + k)]);
    }
    for (size_t t = 0; t < island_of.size(); t++) {
        const uint32_t i = island_of[t];
        if (i >= out.size()) continue;
        for (int k = 0; k < 3; k++) {
            const float* p = &world[t * 9 + static_cast<size_t>(k) * 3];
            const float dx = p[0] - out[i].bound_centre[0], dy = p[1] - out[i].bound_centre[1], dz = p[2] - out[i].bound_centre[2];
            out[i].bound_radius = std::max(out[i].bound_radius, std::sqrt(dx * dx + dy * dy + dz * dz));
        }
    }
    return out;
}

}  // namespace mkwvk::rt_emitters
