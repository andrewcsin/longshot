// SPDX-License-Identifier: GPL-3.0-or-later
// What a ray's hit shader needs to turn a hit (an instance of the top level, a triangle, barycentrics) into a texture coordinate and a colour
// texture (vk_rt_hitrec.cpp, shaders/rt_hit_debug.comp; docs/ray-tracing.md, Textured hits): the record an instance gets, the decoding of the game's
// texture coordinate formats, and how many of a draw's indices and vertices a shader may read from the memory the draw names. Nothing of
// Vulkan here, so that tests/test_rt_hitrec.cpp can run it on its own.
//
// The reads. The shader follows device addresses into the game's own vertex and index memory (a range the scene bound with
// gpu_buffer_bind, which names a buffer that holds the whole range). It reads 32-bit words at 4-aligned addresses only (a texture coordinate sits
// at any byte, so one read is one or two words). The words a read touches are the ones that hold its first and last byte: [a & ~3, (a + n - 1 | 3) + 1).
// A buffer's base address is 4-aligned (vk_rt_hitrec.cpp checks it), so a word that holds a byte of the range does not start before the buffer;
// and the counts below are chosen so that no word a read touches ends after the range's end rounded down to a multiple of 4, so it does not
// end after the buffer either. The shader reads index i only when i < 3 * prims and vertex v only when v < vertices, and checks both.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace rt_hitrec {

// ---- the game's texture coordinate formats (NVN's ids; shaders/rt_hit_debug.comp decodes the same five) --------------------------------------
constexpr uint32_t kRG8 = 0x0d, kRG16F = 0x11, kRG16 = 0x12, kRG16SN = 0x13, kRG32F = 0x16;

/// A format a coordinate is read in
inline bool uv_format_ok(uint32_t f) { return f == kRG8 || f == kRG16F || f == kRG16 || f == kRG16SN || f == kRG32F; }
/// The bytes a coordinate takes in a vertex (0: not a format of ours)
inline uint32_t uv_bytes(uint32_t f) { return f == kRG8 ? 2u : f == kRG32F ? 8u : uv_format_ok(f) ? 4u : 0u; }

inline float half_to_float(uint32_t h) {
    const uint32_t e = (h >> 10) & 31u, m = h & 1023u;
    float v;
    if (e == 0u) v = std::ldexp(static_cast<float>(m), -24);
    else if (e == 31u) v = m ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
    else v = std::ldexp(static_cast<float>(m | 1024u), static_cast<int>(e) - 25);
    return (h & 0x8000u) ? -v : v;
}
inline float bits_to_float(uint32_t u) {
    float f;
    std::memcpy(&f, &u, sizeof f);
    return f;
}
inline float snorm16(uint32_t u) {
    const float s = static_cast<float>(static_cast<int16_t>(static_cast<uint16_t>(u))) / 32767.0f;
    return s < -1.0f ? -1.0f : s;
}

struct Uv {
    float u = 0, v = 0;
};
struct Rgb {
    float r = 1, g = 1, b = 1;
};
/// A vertex colour (RGBA8 UNORM, as the game's attribute 12 is) from its word: red, green, blue (the shader's unpackUnorm4x8)
inline Rgb decode_rgba8(uint32_t w) {
    return {static_cast<float>(w & 0xffu) / 255.0f, static_cast<float>((w >> 8) & 0xffu) / 255.0f, static_cast<float>((w >> 16) & 0xffu) / 255.0f};
}
/// Whether six uniform words may be a coordinate's 2 x 3 matrix (u' = m0 u + m2 v + m4, v' = m1 u + m3 v + m5): finite, of a size a texture is tiled by, not flat
inline bool matrix_usable(const float m[6]) {
    for (int i = 0; i < 6; i++)
        if (!std::isfinite(m[i]) || std::fabs(m[i]) > 4096.0f) return false;
    return std::fabs(m[0] * m[3] - m[1] * m[2]) > 1e-6f;
}
/// What a hit knows beyond the coordinate (hit_uv's `extra`): the coordinate as the stream has it (before the matrix) and the vertex colour
struct Surface {
    Uv raw;
    Rgb vcol;            // (white without a colour: the product with the texture is then the texture)
    bool has_vcol = false;
};
/// A coordinate from the 32-bit words at its address (lo: the first four bytes; hi: the next four, read for RG32F only), as the shader decodes it
/// (GLSL's unpackHalf2x16, unpackUnorm2x16, unpackSnorm2x16, unpackUnorm4x8 and the float bits)
inline Uv decode_uv(uint32_t format, uint32_t lo, uint32_t hi) {
    switch (format) {
    case kRG16F: return {half_to_float(lo & 0xffffu), half_to_float(lo >> 16)};
    case kRG16: return {static_cast<float>(lo & 0xffffu) / 65535.0f, static_cast<float>(lo >> 16) / 65535.0f};
    case kRG16SN: return {snorm16(lo & 0xffffu), snorm16(lo >> 16)};
    case kRG32F: return {bits_to_float(lo), bits_to_float(hi)};
    case kRG8: return {static_cast<float>(lo & 0xffu) / 255.0f, static_cast<float>((lo >> 8) & 0xffu) / 255.0f};
    default: return {};
    }
}

// ---- the record ------------------------------------------------------------------------------------------------------------------------------
enum Class : uint32_t { kStatic = 1, kSkinned = 2, kTerrain = 3, kMesh = 4 };
/// Why a hit has no texture: the record says (kind 0), or the shader finds it so
enum Why : uint32_t {
    kWhyNoRecord = 0,   // (the instance has no record: a class nobody noted)
    kWhyTerrain,        // (the height-field ground: its colour is an array and a table, not a texture of the draw)
    kWhyMesh,           // (the mesh-shader cards: their coordinates are in records that live a frame)
    kWhyNoUv,           // (the draw has no coordinate at attribute 8 in a format we read)
    kWhyNoColour,       // (the scene knows no colour texture for the geometry)
    kWhyNoSlot,         // (the colour texture cannot be borrowed now: not uploaded, rendered, sparse, a cube, or the table is full or absent)
    kWhyAddress,        // (a stream or the indices are in no buffer, or too short, or the buffer's address is not 4-aligned)
    kWhyRange,          // (the shader: a triangle, a vertex or a coordinate out of range)
    kWhys
};
constexpr uint32_t kNoSlot = 0xffffu;

/// One instance of the top level. std430: shaders/rt_hit_debug.comp's HitRec. Textured (kind 1): the coordinate of vertex v of the hit triangle is the
/// format at vertex_address + (base_vertex + index) * stride, the indices at index_address, 16 or 32 bits; then u' = m0 u + m2 v + m4, v' = m1 u + m3 v + m5
struct Rec {
    uint32_t index[2];    // (the draw's first index, a device address, low word first; 0: none)
    uint32_t vertex[2];   // (the stream's first byte of the coordinate at vertex 0 of the stream: its address + the coordinate's place; 0: none)
    uint32_t stride;      // (bytes from a vertex to the next)
    uint32_t vertices;    // (vertices of the stream whose coordinate may be read: v < vertices, v counted from the stream's first vertex)
    uint32_t prims;       // (triangles whose three indices may be read)
    uint32_t base_vertex; // (added to every index)
    uint32_t flags;       // (below)
    uint32_t slot;        // (the bindless table's slot of the colour texture; kNoSlot: none)
    float m[6];           // (the coordinate's 2 x 3 matrix)
    uint32_t program[2];  // (the lit draw's program key where the geometry has one, low word first: tells which programs a picture's pixels belong to; 0: not known)
    uint32_t xflags;      // (kXVcol, kXMatrix)
    uint32_t spare;
    uint32_t vcol[2];     // (attribute 12 of the stream's vertex 0, an RGBA8 colour: its address; read when kXVcol is set)
    uint32_t vcol_stride; // (bytes from a vertex's colour to the next's)
    uint32_t vcol_vertices;   // (vertices whose colour may be read: v < vcol_vertices, v counted as for the coordinate, base_vertex added)
};
static_assert(sizeof(Rec) == 96 && alignof(Rec) == 4, "shaders/rt_hit_debug.comp's HitRec (std430: four uvec2, eleven uints, six floats)");

// xflags: the base colour's parts beyond the colour texture that the record carries (docs/ray-tracing.md, Textured hits)
constexpr uint32_t kXVcol = 1;     // (the lit draw's fragment stage loads attribute 12's x, y and z, which is an RGBA8 colour in the draw's vertices: vcol is the stream)
constexpr uint32_t kXMatrix = 2;   // (m is the lit draw's own: the vertex stage's uniform words 0 to 5, a static draw's coordinate matrix)

// flags: bits 0..3 kind (0: nothing, 1: textured, 2: the coordinate alone), bit 4: 32-bit indices, bits 8..15 the coordinate's format, bits 16..19 why (kinds 0 and 2), bits 20..23 class
constexpr uint32_t kKindNone = 0, kKindTextured = 1, kKindUvOnly = 2;   // (uv only: the coordinate is known, the colour texture is not: why says why)
inline uint32_t flags_of(uint32_t kind, bool wide, uint32_t format, uint32_t why, uint32_t cls) {
    return (kind & 15u) | (wide ? 16u : 0u) | ((format & 255u) << 8) | ((why & 15u) << 16) | ((cls & 15u) << 20);
}
inline uint32_t kind_of(const Rec& r) { return r.flags & 15u; }
inline bool wide_of(const Rec& r) { return (r.flags & 16u) != 0; }
inline uint32_t format_of(const Rec& r) { return (r.flags >> 8) & 255u; }
inline uint32_t why_of(const Rec& r) { return (r.flags >> 16) & 15u; }
inline uint32_t class_of(const Rec& r) { return (r.flags >> 20) & 15u; }

// ---- how much of a draw's memory a shader may read -------------------------------------------------------------------------------------------
/// The end of the words a read of `n` bytes at `a` touches
constexpr uint64_t words_end(uint64_t a, uint64_t n) { return ((a + n - 1) | 3ull) + 1; }
/// Where no word of a read may end: the range's end rounded down to a multiple of 4
constexpr uint64_t floor_end(uint64_t a, uint64_t bytes) { return (a + bytes) & ~3ull; }

/// Triangles of a draw whose three indices (16 or 32 bits, `unit` bytes each) may be read: the range is [a, a + count * unit)
inline uint32_t safe_prims(uint64_t a, uint32_t unit, uint32_t count) {
    uint64_t prims = count / 3u;
    const uint64_t limit = floor_end(a, static_cast<uint64_t>(count) * unit);
    while (prims && words_end(a + (prims * 3 - 1) * unit, unit) > limit) prims--;
    return static_cast<uint32_t>(prims);
}
/// Vertices whose coordinate (`elem` bytes at `offset` in the vertex) may be read, counted from the stream's first vertex: the range is [a, a + bytes)
inline uint32_t safe_vertices(uint64_t a, uint64_t bytes, uint32_t stride, uint32_t offset, uint32_t elem) {
    if (!stride || !elem) return 0;
    const uint64_t limit = floor_end(a, bytes);
    uint64_t first = a + offset + elem;   // (one past the last byte of vertex 0's coordinate)
    if (first - 1 >= limit) return 0;      // (its words would end after the limit)
    // the last byte of vertex v is a + offset + elem - 1 + v * stride, and must be below limit (limit is a multiple of 4: then its words end by it)
    const uint64_t most = (limit - first) / stride + 1;
    return static_cast<uint32_t>(most > 0xffffffffull ? 0xffffffffull : most);
}

/// What the scene knows of a draw when it places an instance of it
struct Inputs {
    uint32_t cls = kStatic;
    uint64_t index_address = 0;   // (the draw's first index as this recording binds it; 0: in no buffer)
    uint32_t index_unit = 0;      // (2 or 4)
    uint32_t count = 0;           // (indices)
    uint32_t base_vertex = 0;
    uint64_t vertex_address = 0;  // (the coordinates' stream's first byte; 0: in no buffer)
    uint64_t vertex_bytes = 0;
    uint32_t stride = 0, offset = 0, format = 0;
    bool has_uv = false;          // (the draw has a coordinate in a format of ours)
    bool has_colour = false;      // (the scene has a colour texture for the geometry)
    uint32_t slot = kNoSlot;      // (its bindless slot, kNoSlot when it cannot be borrowed)
    float m[6] = {1, 0, 0, 1, 0, 0};
    bool matrix_from_lit = false; // (m is the lit draw's)
    uint64_t program = 0;         // (the draw's program key)
    bool has_vcol = false;        // (the draw has the colour stream below, and its fragment stage loads three components of it)
    uint64_t vcol_address = 0, vcol_bytes = 0;   // (attribute 12's stream: its first byte, as this recording binds it, and the bound size; 0: in no buffer)
    uint32_t vcol_stride = 0, vcol_offset = 0;
};
inline Rec no_texture(uint32_t why, uint32_t cls) {
    Rec r{};
    r.flags = flags_of(0, false, 0, why, cls);
    r.slot = kNoSlot;
    return r;
}
/// A draw's record: textured when everything is there; the coordinate alone (kind 2) when the colour texture is missing; else kind 0, with the first
/// reason that applies
inline Rec make_base(const Inputs& in);
inline Rec make(const Inputs& in) {
    Rec r = make_base(in);
    if (kind_of(r) != kKindNone) {
        if (in.has_vcol && in.vcol_address && in.vcol_stride) {
            const uint32_t n = safe_vertices(in.vcol_address, in.vcol_bytes, in.vcol_stride, in.vcol_offset, 4);
            const uint64_t va = in.vcol_address + in.vcol_offset;
            if (n) r.vcol[0] = static_cast<uint32_t>(va), r.vcol[1] = static_cast<uint32_t>(va >> 32), r.vcol_stride = in.vcol_stride, r.vcol_vertices = n, r.xflags |= kXVcol;
        }
        if (in.matrix_from_lit) r.xflags |= kXMatrix;
    }
    r.program[0] = static_cast<uint32_t>(in.program), r.program[1] = static_cast<uint32_t>(in.program >> 32);
    return r;
}
inline Rec make_base(const Inputs& in) {
    if (in.cls == kTerrain) return no_texture(kWhyTerrain, in.cls);
    if (in.cls == kMesh) return no_texture(kWhyMesh, in.cls);
    if (!in.has_uv || !uv_format_ok(in.format)) return no_texture(kWhyNoUv, in.cls);
    if (!in.index_address || !in.vertex_address || (in.index_unit != 2 && in.index_unit != 4)) return no_texture(kWhyAddress, in.cls);
    const uint32_t prims = safe_prims(in.index_address, in.index_unit, in.count);
    const uint32_t vertices = safe_vertices(in.vertex_address, in.vertex_bytes, in.stride, in.offset, uv_bytes(in.format));
    if (!prims || !vertices) return no_texture(kWhyAddress, in.cls);
    Rec r{};
    const uint64_t ia = in.index_address, va = in.vertex_address + in.offset;
    r.index[0] = static_cast<uint32_t>(ia), r.index[1] = static_cast<uint32_t>(ia >> 32);
    r.vertex[0] = static_cast<uint32_t>(va), r.vertex[1] = static_cast<uint32_t>(va >> 32);
    r.stride = in.stride, r.vertices = vertices, r.prims = prims, r.base_vertex = in.base_vertex;
    const bool colour = in.has_colour && in.slot != kNoSlot;
    r.flags = flags_of(colour ? kKindTextured : kKindUvOnly, in.index_unit == 4, in.format, colour ? 0u : in.has_colour ? kWhyNoSlot : kWhyNoColour, in.cls);
    r.slot = colour ? in.slot : kNoSlot;
    std::memcpy(r.m, in.m, sizeof r.m);
    return r;
}

/// A hit's coordinate by the record, in a memory of words (what the shader does: indices, then the three corners' coordinates, the barycentrics
/// b1, b2 of the corners 1 and 2, the matrix). `read(address)` is the 32-bit word at a 4-aligned address; false: out of range, no texture
template <class Read>
inline bool hit_uv(const Rec& r, uint32_t prim, float b1, float b2, Read&& read, Uv* out, Surface* extra = nullptr) {
    if (kind_of(r) == kKindNone || prim >= r.prims) return false;
    const uint32_t unit = wide_of(r) ? 4u : 2u, format = format_of(r);
    const uint64_t ia = r.index[0] | static_cast<uint64_t>(r.index[1]) << 32, va = r.vertex[0] | static_cast<uint64_t>(r.vertex[1]) << 32;
    const auto at = [&](uint64_t a, uint32_t n) {   // (n bytes, at most 4, at any byte: the word that holds the first, and the next only when the value runs into it)
        const uint32_t lo = read(a & ~3ull), s = static_cast<uint32_t>(a & 3u) * 8u;
        return s && s / 8u + n > 4u ? (lo >> s) | (read((a & ~3ull) + 4) << (32u - s)) : lo >> s;
    };
    const bool colours = (r.xflags & kXVcol) != 0 && extra;
    const uint64_t ca = r.vcol[0] | static_cast<uint64_t>(r.vcol[1]) << 32;
    Uv corner[3];
    Rgb tint[3];
    for (uint32_t k = 0; k < 3; k++) {
        const uint64_t i = static_cast<uint64_t>(prim) * 3 + k;
        uint32_t index = at(ia + i * unit, unit);
        if (!wide_of(r)) index &= 0xffffu;
        const uint64_t v = static_cast<uint64_t>(r.base_vertex) + index;
        if (v >= r.vertices) return false;
        const uint64_t a = va + v * r.stride;
        const uint32_t lo = at(a, format == kRG8 ? 2u : 4u), hi = format == kRG32F ? at(a + 4, 4u) : 0u;
        corner[k] = decode_uv(format, lo, hi);
        if (colours) {
            if (v >= r.vcol_vertices) return false;
            tint[k] = decode_rgba8(at(ca + v * r.vcol_stride, 4u));
        }
    }
    const float w0 = 1.0f - b1 - b2;
    const float u = w0 * corner[0].u + b1 * corner[1].u + b2 * corner[2].u, v = w0 * corner[0].v + b1 * corner[1].v + b2 * corner[2].v;
    if (!std::isfinite(u) || !std::isfinite(v)) return false;
    if (extra) {
        extra->raw = {u, v};
        extra->has_vcol = colours;
        extra->vcol = {};
        if (colours)
            extra->vcol = {w0 * tint[0].r + b1 * tint[1].r + b2 * tint[2].r, w0 * tint[0].g + b1 * tint[1].g + b2 * tint[2].g, w0 * tint[0].b + b1 * tint[1].b + b2 * tint[2].b};
    }
    out->u = r.m[0] * u + r.m[2] * v + r.m[4];
    out->v = r.m[1] * u + r.m[3] * v + r.m[5];
    return std::isfinite(out->u) && std::isfinite(out->v);
}

}   // namespace rt_hitrec
