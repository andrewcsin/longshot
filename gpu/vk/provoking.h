// (longshot, ProvokingFirst: reports/2026-11-14-provoking-first.md) NVN, as OpenGL, takes a primitive's flat-interpolated values
// (and the layer and viewport a vertex stage writes) from its LAST vertex. LS asks Vulkan for the same with VK_EXT_provoking_vertex
// (vk_draw.cpp's pipelines, VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT, where the device has provokingVertexLast). A device without
// it draws them from Vulkan's default, the FIRST vertex. MoltenVK is one: Metal's [[flat]] takes the first vertex, and MoltenVK
// offers the last only through a private Metal call it is not built with (MVK_USE_METAL_PRIVATE_API, MVKDevice.mm:763, :3573-3582
// at v1.4.2). There a pipeline whose rasterized result depends on the provoking vertex draws other values than on every other
// platform, for every topology.
//
// This header holds what the CPU decides: which draws depend on it (need), how a draw is classed for the frame statistics
// (Topo, Kind), with no GPU work. A device with provokingVertexLast is never asked anything here.
#pragma once
#include <bitset>
#include <cstdint>

namespace provoking {

/// Why a pipeline's rasterized result depends on its primitives' provoking vertex (bits)
enum Need : uint8_t {
    kFlat = 1,    // the fragment stage reads a flat-interpolated generic the last stage before rasterization writes
    kLayer = 2,   // the last stage before rasterization writes the layer, the viewport index or the viewport mask
};

/// Asked of draws only on a device without provokingVertexLast; a device with it draws what LS asks and is never counted
constexpr bool counted(bool provoking_last, uint8_t need) { return !provoking_last && need != 0; }

/// What a draw's primitives are, as draw() gives them to Vulkan (NVN's polygons are fans; its quads are draw()'s own triangle
/// lists, which IndirectQuads orders)
enum class Topo : uint8_t {
    Points, Lines, LineStrip, Tris, TriStrip, TriFan, LinesAdj, LineStripAdj, TrisAdj, TriStripAdj, Patches, Quads, N
};
/// How it is drawn
enum class Kind : uint8_t {
    Direct,         // vkCmdDraw, vkCmdDrawIndexed (or DrawIdDirect's one-record indirect form of them)
    Indirect,       // vkCmdDraw(Indexed)Indirect of the game's records
    Count,          // with a count buffer (CountDraws' rewrite, or the driver's count draw)
    MeshFallback,   // the mesh fallback's vertex draw of its records (no mesh shaders)
    Mesh,           // native mesh shaders
    N
};
constexpr int kTopos = (int)Topo::N, kKinds = (int)Kind::N;

/// The Vulkan topology (VkPrimitiveTopology's number, 0-10) as Topo; quads: draw() drew an NVN quad draw (a triangle list it made)
constexpr Topo topo_of(uint32_t vk_topology, bool quads) {
    if (quads) return Topo::Quads;
    switch (vk_topology) {
    case 0: return Topo::Points;
    case 1: return Topo::Lines;
    case 2: return Topo::LineStrip;
    case 3: return Topo::Tris;
    case 4: return Topo::TriStrip;
    case 5: return Topo::TriFan;
    case 6: return Topo::LinesAdj;
    case 7: return Topo::LineStripAdj;
    case 8: return Topo::TrisAdj;
    case 9: return Topo::TriStripAdj;
    default: return Topo::Patches;
    }
}
constexpr Kind kind_of(bool mesh, bool fallback, bool indirect, bool count) {
    return mesh ? (fallback ? Kind::MeshFallback : Kind::Mesh) : count ? Kind::Count : indirect ? Kind::Indirect : Kind::Direct;
}
constexpr const char* topo_name(Topo t) {
    constexpr const char* names[] = {"points", "lines", "line strips", "triangles", "triangle strips", "fans", "lines with adjacency",
                                     "line strips with adjacency", "triangles with adjacency", "triangle strips with adjacency",
                                     "patches", "quads"};
    return (int)t < kTopos ? names[(int)t] : "?";
}
constexpr const char* kind_name(Kind k) {
    constexpr const char* names[] = {"direct", "indirect", "count", "mesh fallback", "mesh"};
    return (int)k < kKinds ? names[(int)k] : "?";
}

/// The last stage before rasterization, by Vulkan stage bit (VERTEX 0x1, TESSELLATION_EVALUATION 0x4, GEOMETRY 0x8, MESH 0x80):
/// the geometry stage over the tessellation evaluation stage over the vertex or mesh stage. Its rank, -1 for any other stage
constexpr int raster_rank(uint32_t vk_stage) {
    return vk_stage == 0x8 ? 2 : vk_stage == 0x4 ? 1 : vk_stage == 0x1 || vk_stage == 0x80 ? 0 : -1;
}

/// need for a fragment stage's flat inputs and the last stage's outputs: flat (bit i: generic i is flat-interpolated and read by the
/// fragment stage) against stored (bit i: the last stage writes generic i), and whether the last stage writes the layer, viewport
/// index or viewport mask
constexpr uint8_t need(uint32_t flat, uint32_t stored, bool layer) {
    return (uint8_t)(((flat & stored) ? kFlat : 0) | (layer ? kLayer : 0));
}
/// An adjacency topology (drawn without a geometry stage, its adjacency vertices are not rasterized)
constexpr bool adjacency(Topo t) {
    return t == Topo::LinesAdj || t == Topo::LineStripAdj || t == Topo::TrisAdj || t == Topo::TriStripAdj;
}


/// The 32 generics a varying mask (Shader::VaryingState::mask: an attribute a bit, generic i's four components at bits 32 + 4i to
/// 35 + 4i, IR::Attribute::Generic0X = 32) holds any component of, generic i at bit i
inline uint32_t generics(const std::bitset<512>& m) {
    uint32_t out = 0;
    for (uint32_t part = 0; part < 2; part++) {
        const uint64_t w = ((m >> (32 + 64 * part)) & std::bitset<512>(~0ull)).to_ullong();
        for (uint32_t g = 0; g < 16; g++) out |= (uint32_t)(((w >> (4 * g)) & 0xFu) != 0) << (16 * part + g);
    }
    return out;
}
} // namespace provoking
