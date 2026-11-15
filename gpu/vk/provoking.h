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

// ---- (the fix for direct draws) A direct draw whose pipeline depends on the provoking vertex, on a device without
// provokingVertexLast, is drawn as the list Vulkan would assemble from it, each primitive's vertices rotated so that its LAST vertex
// (NVN's, Vulkan's LAST mode) comes first: Vulkan's default FIRST mode then takes NVN's vertex. A rotation is cyclic, so each
// triangle keeps its winding (front face, culling); a line is reversed. The primitives and their order are the draw's own.

/// Whether draw() draws t as such a list: triangles, strips, fans, lines and line strips, and the four adjacency topologies, whose
/// adjacency vertices are left out as Vulkan rasterizes them without a geometry stage (draw() converts none with one). Not points
/// (one vertex), patches (the tessellator's output order is implementation-defined) or quads (draw()'s own triangles, which
/// IndirectQuads orders)
constexpr bool convertible(Topo t) {
    return t == Topo::Tris || t == Topo::TriStrip || t == Topo::TriFan || t == Topo::Lines || t == Topo::LineStrip || adjacency(t);
}
/// The list t is drawn as: VkPrimitiveTopology's number (3 TRIANGLE_LIST, 1 LINE_LIST)
constexpr uint32_t list_topology(Topo t) {
    return t == Topo::Lines || t == Topo::LineStrip || t == Topo::LinesAdj || t == Topo::LineStripAdj ? 1u : 3u;
}
/// The most indices convert writes for n positions (a strip's or fan's n - 2 triangles take 3 each)
constexpr uint64_t list_bound(uint64_t n) { return 3 * n; }
/// The index that restarts a draw of 8-, 16- or 32-bit indices (itype 0, 1, 2): Vulkan's, all ones
constexpr uint32_t restart_value(int itype) { return itype == 0 ? 0xFFu : itype == 1 ? 0xFFFFu : 0xFFFFFFFFu; }
/// (the fix for the mesh fallback) Its vertex draw takes one record a corner, its primitives' corners in the mesh program's order;
/// drawn indexed through this static list instead, position j reads record rotation(corners, j): each triangle's corners
/// {2, 0, 1} (its last first, the winding kept), each line's {1, 0}. Points (1 corner) as they are
constexpr uint32_t rotation(uint32_t corners, uint32_t j) {
    return corners == 3 ? j - j % 3 + (j % 3 == 0 ? 2u : j % 3 - 1) : corners == 2 ? j ^ 1u : j;
}

/// Positions [0, n) of a draw of topology t as the list with each primitive's last vertex first. src(i): the index at position i
/// (the game's index, or i itself for a draw without indices). restart: a position whose index is restart_value ends the run of
/// primitives before it and starts a new one after it, as Vulkan's primitive restart (draw() enables it for indexed strips, fans and
/// the adjacency topologies, dynamic_state). out(v): each index in order. Returns how many were written. Vulkan's primitives, k
/// counted from a run's first position, and their LAST-mode provoking vertex (VK_EXT_provoking_vertex; OpenGL's table 13.2):
///   triangles  (3k, 3k+1, 3k+2) last 3k+2                            -> (3k+2, 3k, 3k+1)
///   strip      even (k, k+1, k+2), odd (k, k+2, k+1) last k+2      -> even (k+2, k, k+1), odd (k+2, k+1, k)
///   fan        (k+1, k+2, 0) last k+2                                -> (k+2, 0, k+1)
///   lines      (2k, 2k+1) last 2k+1                                  -> (2k+1, 2k)
///   line strip (k, k+1) last k+1                                     -> (k+1, k)
///   lines adj  (4k+1, 4k+2) last 4k+2                                -> (4k+2, 4k+1)
///   strip adj  (k+1, k+2) last k+2                                   -> (k+2, k+1)
///   tris adj   (6k, 6k+2, 6k+4) last 6k+4                            -> (6k+4, 6k, 6k+2)
///   tristrip adj even (2k, 2k+2, 2k+4), odd (2k+2, 2k, 2k+4) last 2k+4 -> even (2k+4, 2k, 2k+2), odd (2k+4, 2k+2, 2k)
template <class Src, class Out>
uint64_t convert(Topo t, uint32_t n, Src&& src, bool restart, uint32_t restart_value, Out&& out) {
    uint64_t written = 0;
    const auto emit = [&](uint32_t v) { out(v), written++; };
    const auto run = [&](uint32_t b, uint32_t m) {   // (positions [b, b + m): one run of primitives)
        const auto s = [&](uint32_t k) { return src(b + k); };
        switch (t) {
        case Topo::Tris:
            for (uint32_t k = 0; k + 3 <= m; k += 3) emit(s(k + 2)), emit(s(k)), emit(s(k + 1));
            break;
        case Topo::TriStrip:
            for (uint32_t k = 0; k + 3 <= m; k++)
                if (k % 2 == 0) emit(s(k + 2)), emit(s(k)), emit(s(k + 1));
                else emit(s(k + 2)), emit(s(k + 1)), emit(s(k));
            break;
        case Topo::TriFan:
            for (uint32_t k = 0; k + 3 <= m; k++) emit(s(k + 2)), emit(s(0)), emit(s(k + 1));
            break;
        case Topo::Lines:
            for (uint32_t k = 0; k + 2 <= m; k += 2) emit(s(k + 1)), emit(s(k));
            break;
        case Topo::LineStrip:
            for (uint32_t k = 0; k + 2 <= m; k++) emit(s(k + 1)), emit(s(k));
            break;
        case Topo::LinesAdj:
            for (uint32_t k = 0; k + 4 <= m; k += 4) emit(s(k + 2)), emit(s(k + 1));
            break;
        case Topo::LineStripAdj:
            for (uint32_t k = 0; k + 4 <= m; k++) emit(s(k + 2)), emit(s(k + 1));
            break;
        case Topo::TrisAdj:
            for (uint32_t k = 0; k + 6 <= m; k += 6) emit(s(k + 4)), emit(s(k)), emit(s(k + 2));
            break;
        case Topo::TriStripAdj:
            for (uint32_t k = 0; 2 * (uint64_t)k + 6 <= m; k++)
                if (k % 2 == 0) emit(s(2 * k + 4)), emit(s(2 * k)), emit(s(2 * k + 2));
                else emit(s(2 * k + 4)), emit(s(2 * k + 2)), emit(s(2 * k));
            break;
        default:
            break;
        }
    };
    uint32_t start = 0;
    for (uint32_t i = 0; restart && i < n; i++)
        if (src(i) == restart_value) {
            run(start, i - start);
            start = i + 1;
        }
    run(start, n - start);
    return written;
}
} // namespace provoking
